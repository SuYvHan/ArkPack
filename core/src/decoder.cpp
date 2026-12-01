#include "lzp/decoder.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <fstream>
#include <limits>
#include <map>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "lzp/compressor.hpp"
#include "lzp/ecc.hpp"
#include "lzp/format.hpp"
#include "lzp/shard_io.hpp"

namespace lzp {
namespace {

std::string ToUtf8(const std::filesystem::path& path) {
  const auto text = path.u8string();
  return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}

struct ParsedName {
  std::string packageId;
  uint8_t segment = 0;
  uint32_t block = 0;
};

bool IsHex(char value) {
  return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f') ||
         (value >= 'A' && value <= 'F');
}

// {packageId}_{seg:04d}_{block:04d}.{ext}
bool ParseShardName(std::string_view filename, ParsedName& out) {
  const size_t dot = filename.find_last_of('.');
  const std::string_view stem =
      dot == std::string_view::npos ? filename : filename.substr(0, dot);

  const size_t last = stem.find_last_of('_');
  if (last == std::string_view::npos || last == 0) {
    return false;
  }
  const size_t previous = stem.find_last_of('_', last - 1);
  if (previous == std::string_view::npos) {
    return false;
  }

  const std::string_view package = stem.substr(0, previous);
  const std::string_view segmentText =
      stem.substr(previous + 1, last - previous - 1);
  const std::string_view blockText = stem.substr(last + 1);
  if (package.size() != 8 || segmentText.empty() || blockText.empty()) {
    return false;
  }
  for (const char character : package) {
    if (!IsHex(character)) {
      return false;
    }
  }

  unsigned segment = 0;
  const auto segmentResult = std::from_chars(
      segmentText.data(), segmentText.data() + segmentText.size(), segment);
  if (segmentResult.ec != std::errc{} ||
      segmentResult.ptr != segmentText.data() + segmentText.size() ||
      segment > 254) {
    return false;
  }

  uint32_t block = 0;
  const auto blockResult =
      std::from_chars(blockText.data(), blockText.data() + blockText.size(),
                      block);
  if (blockResult.ec != std::errc{} ||
      blockResult.ptr != blockText.data() + blockText.size()) {
    return false;
  }

  out.packageId = std::string(package);
  out.segment = static_cast<uint8_t>(segment);
  out.block = block;
  return true;
}

struct Entry {
  std::filesystem::path path;
  uint8_t nameSegment = 0;
  uint32_t nameBlock = 0;
  LzpShardHeader header;
  bool headerOk = false;
  bool corruptCounted = false;
};

bool ReadHeaderOnly(const std::filesystem::path& path,
                    LzpShardHeader& header) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return false;
  }
  std::array<uint8_t, kHeaderSize> bytes{};
  file.read(reinterpret_cast<char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  if (file.gcount() != static_cast<std::streamsize>(bytes.size())) {
    return false;
  }
  std::string error;
  return DeserializeHeader(bytes, header, &error) &&
         ValidateHeader(header, &error);
}

bool SameSegmentMeta(const LzpShardHeader& a, const LzpShardHeader& b) {
  return a.K == b.K && a.M == b.M && a.PayloadSize == b.PayloadSize &&
         a.CompressionAlgo == b.CompressionAlgo &&
         a.SegmentRawSize == b.SegmentRawSize &&
         a.Reserved1 == b.Reserved1;
}

void ReportProgress(const std::function<void(float, std::string)>& callback,
                    float progress, const std::string& stage) {
  if (callback) {
    callback(progress, stage);
  }
}

}  // namespace

DecodeReport Decode(
    const std::filesystem::path& shardDir, const DecodeOptions& opt,
    std::function<void(float progress, std::string stage)> onProgress) {
  DecodeReport report;

  std::map<std::string, std::vector<Entry>> packages;
  std::error_code ec;
  std::filesystem::directory_iterator iterator(shardDir, ec);
  if (ec) {
    throw std::runtime_error("ArkPack: cannot scan shard directory: " +
                             ec.message());
  }

  for (const auto& directoryEntry : iterator) {
    std::error_code fileError;
    if (!directoryEntry.is_regular_file(fileError) || fileError) {
      continue;
    }
    ParsedName parsed;
    if (!ParseShardName(ToUtf8(directoryEntry.path().filename()), parsed)) {
      continue;
    }
    Entry entry;
    entry.path = directoryEntry.path();
    entry.nameSegment = parsed.segment;
    entry.nameBlock = parsed.block;
    packages[parsed.packageId].push_back(std::move(entry));
  }

  if (packages.empty()) {
    throw std::runtime_error("ArkPack: no shard files found in " +
                             shardDir.string());
  }

  // The directory normally contains one package. If several are present,
  // decode the requested package or the largest one (ties resolved by
  // package id ordering).
  auto selected = packages.end();
  if (!opt.packageId.empty()) {
    selected = packages.find(opt.packageId);
    if (selected == packages.end()) {
      throw std::runtime_error("ArkPack: package " + opt.packageId +
                               " not found in " + shardDir.string());
    }
  } else {
    selected = packages.begin();
    for (auto it = packages.begin(); it != packages.end(); ++it) {
      if (it->second.size() > selected->second.size()) {
        selected = it;
      }
    }
  }
  std::vector<Entry> entries = std::move(selected->second);
  report.totalShards = static_cast<int>(entries.size());

  int segmentCount = -1;
  uint64_t originalSize = 0;
  for (auto& entry : entries) {
    entry.headerOk = ReadHeaderOnly(entry.path, entry.header);
    if (!entry.headerOk) {
      ++report.corruptShards;
      entry.corruptCounted = true;
      continue;
    }
    if (entry.header.SegmentIndex != entry.nameSegment ||
        entry.header.BlockIndex != entry.nameBlock) {
      ++report.corruptShards;
      entry.corruptCounted = true;
      entry.headerOk = false;
      continue;
    }
    if (segmentCount < 0) {
      segmentCount = entry.header.SegmentCount;
      originalSize = entry.header.OriginalSize;
    } else if (entry.header.SegmentCount != segmentCount ||
               entry.header.OriginalSize != originalSize) {
      ++report.corruptShards;
      entry.corruptCounted = true;
      entry.headerOk = false;
    }
  }

  if (segmentCount <= 0) {
    throw std::runtime_error("ArkPack: no valid shard headers found");
  }
  (void)originalSize;

  std::map<int, std::vector<Entry*>> bySegment;
  for (auto& entry : entries) {
    bySegment[entry.nameSegment].push_back(&entry);
  }

  std::filesystem::path tempPath = opt.outPath;
  tempPath += ".part";
  if (!opt.outPath.parent_path().empty()) {
    std::filesystem::create_directories(opt.outPath.parent_path(), ec);
    if (ec) {
      throw std::runtime_error("ArkPack: cannot create output directory: " +
                               ec.message());
    }
  }

  std::ofstream output(tempPath, std::ios::binary | std::ios::trunc);
  if (!output) {
    throw std::runtime_error("ArkPack: cannot open output file: " +
                             tempPath.string());
  }

  for (int segmentIndex = 0; segmentIndex < segmentCount; ++segmentIndex) {
    auto found = bySegment.find(segmentIndex);
    if (found == bySegment.end() || found->second.empty()) {
      ++report.failedSegments;
      ReportProgress(onProgress,
                     static_cast<float>(segmentIndex + 1) / segmentCount,
                     "decode");
      continue;
    }

    LzpShardHeader* meta = nullptr;
    for (auto* entry : found->second) {
      if (entry->headerOk) {
        meta = &entry->header;
        break;
      }
    }
    if (meta == nullptr) {
      ++report.failedSegments;
      ReportProgress(onProgress,
                     static_cast<float>(segmentIndex + 1) / segmentCount,
                     "decode");
      continue;
    }

    const int k = static_cast<int>(meta->K);
    const int m = static_cast<int>(meta->M);
    const int stride = k + m;
    const uint32_t blockSize = meta->PayloadSize;
    const uint32_t compressedSize = meta->Reserved1;
    const auto algorithm =
        static_cast<CompressionAlgo>(meta->CompressionAlgo);
    const uint32_t rawSize = meta->SegmentRawSize;

    if (blockSize == 0 || compressedSize == 0 || stride <= 0 ||
        stride > static_cast<int>(kMaxRsTotal)) {
      ++report.failedSegments;
      ReportProgress(onProgress,
                     static_cast<float>(segmentIndex + 1) / segmentCount,
                     "decode");
      continue;
    }

    const auto markCorrupt = [&report](Entry& entry) {
      if (!entry.corruptCounted) {
        ++report.corruptShards;
        entry.corruptCounted = true;
      }
    };

    // Reject headers that disagree with this segment's parameters.
    for (auto* entry : found->second) {
      if (!entry->headerOk) {
        continue;
      }
      if (!SameSegmentMeta(entry->header, *meta)) {
        markCorrupt(*entry);
        entry->headerOk = false;
      }
    }

    const uint64_t bytesPerStripe =
        static_cast<uint64_t>(k) * static_cast<uint64_t>(blockSize);
    uint64_t stripes =
        (static_cast<uint64_t>(compressedSize) + bytesPerStripe - 1) /
        bytesPerStripe;
    if (stripes == 0) {
      stripes = 1;
    }
    const uint64_t slotCount =
        stripes * static_cast<uint64_t>(stride);
    if (stripes > 1'000'000ull || slotCount > 1'000'000ull) {
      ++report.failedSegments;
      ReportProgress(onProgress,
                     static_cast<float>(segmentIndex + 1) / segmentCount,
                     "decode");
      continue;
    }

    std::vector<std::vector<uint8_t>> payloads(
        static_cast<size_t>(slotCount));
    std::vector<bool> present(static_cast<size_t>(slotCount), false);
    bool segmentHadLoss = false;

    for (auto* entry : found->second) {
      if (!entry->headerOk) {
        segmentHadLoss = true;
        continue;
      }
      const LzpShardHeader& header = entry->header;
      const uint32_t local = header.BlockIndex % stride;
      const uint64_t stripe = header.BlockIndex / stride;
      const bool parity = header.IsParity != 0;
      if (stripe >= stripes ||
          parity != (local >= static_cast<uint32_t>(k))) {
        markCorrupt(*entry);
        entry->headerOk = false;
        segmentHadLoss = true;
        continue;
      }

      const size_t slot =
          static_cast<size_t>(stripe) * static_cast<size_t>(stride) +
          static_cast<size_t>(local);
      if (present[slot]) {
        markCorrupt(*entry);
        segmentHadLoss = true;
        continue;
      }

      ShardFile shard;
      std::string error;
      if (!ReadShardFile(entry->path, shard, &error)) {
        markCorrupt(*entry);
        segmentHadLoss = true;
        continue;
      }
      if (!SameSegmentMeta(shard.header, *meta) ||
          shard.header.IsParity != header.IsParity ||
          shard.header.PayloadSize != blockSize ||
          shard.payload.size() != blockSize) {
        markCorrupt(*entry);
        segmentHadLoss = true;
        continue;
      }

      payloads[slot] = std::move(shard.payload);
      present[slot] = true;
    }

    std::vector<uint8_t> compressed;
    const uint64_t totalBytes =
        stripes * static_cast<uint64_t>(k) * blockSize;
    if (totalBytes <= std::numeric_limits<size_t>::max()) {
      compressed.reserve(static_cast<size_t>(totalBytes));
    }

    bool segmentOk = true;
    for (uint64_t stripe = 0; stripe < stripes && segmentOk; ++stripe) {
      std::vector<std::vector<uint8_t>*> blocks(
          static_cast<size_t>(stride), nullptr);
      int missing = 0;
      for (int local = 0; local < stride; ++local) {
        const size_t slot =
            static_cast<size_t>(stripe) * static_cast<size_t>(stride) +
            static_cast<size_t>(local);
        if (present[slot]) {
          blocks[static_cast<size_t>(local)] = &payloads[slot];
        } else {
          ++missing;
        }
      }

      if (missing > m) {
        segmentOk = false;
        break;
      }

      if (missing > 0) {
        segmentHadLoss = true;
        try {
          const auto recovered = EccDecoder::Reconstruct(blocks, k, m);
          for (const auto& block : recovered) {
            compressed.insert(compressed.end(), block.begin(), block.end());
          }
        } catch (const std::exception&) {
          segmentOk = false;
        }
      } else {
        for (int local = 0; local < k; ++local) {
          const size_t slot =
              static_cast<size_t>(stripe) * static_cast<size_t>(stride) +
              static_cast<size_t>(local);
          const auto& block = payloads[slot];
          compressed.insert(compressed.end(), block.begin(), block.end());
        }
      }
    }

    if (!segmentOk || compressed.size() < compressedSize) {
      ++report.failedSegments;
      ReportProgress(onProgress,
                     static_cast<float>(segmentIndex + 1) / segmentCount,
                     "decode");
      continue;
    }

    std::vector<uint8_t> raw;
    if (algorithm == CompressionAlgo::Store) {
      if (compressedSize != rawSize) {
        ++report.failedSegments;
        ReportProgress(onProgress,
                       static_cast<float>(segmentIndex + 1) / segmentCount,
                       "decode");
        continue;
      }
      raw.assign(compressed.begin(),
                 compressed.begin() + compressedSize);
    } else if (algorithm == CompressionAlgo::Zstd) {
      raw = Compressor::Decompress(
          std::span<const uint8_t>(compressed.data(), compressedSize),
          rawSize);
    } else {
      ++report.failedSegments;
      ReportProgress(onProgress,
                     static_cast<float>(segmentIndex + 1) / segmentCount,
                     "decode");
      continue;
    }
    if (raw.size() != rawSize) {
      ++report.failedSegments;
      ReportProgress(onProgress,
                     static_cast<float>(segmentIndex + 1) / segmentCount,
                     "decode");
      continue;
    }

    if (!raw.empty()) {
      output.write(reinterpret_cast<const char*>(raw.data()),
                   static_cast<std::streamsize>(raw.size()));
    }
    if (!output) {
      throw std::runtime_error("ArkPack: failed while writing restored file");
    }

    if (segmentHadLoss) {
      ++report.repairedSegments;
    }
    ReportProgress(onProgress,
                   static_cast<float>(segmentIndex + 1) / segmentCount,
                   "decode");
  }

  output.close();
  if (!output) {
    throw std::runtime_error("ArkPack: failed to flush restored file");
  }

  if (report.failedSegments == 0) {
    std::filesystem::remove(opt.outPath, ec);
    ec.clear();
    std::filesystem::rename(tempPath, opt.outPath, ec);
    if (ec) {
      throw std::runtime_error("ArkPack: cannot finalize output file: " +
                               ec.message());
    }
  } else {
    std::filesystem::remove(tempPath, ec);
  }

  ReportProgress(onProgress, 1.0f, "done");
  return report;
}

}  // namespace lzp
