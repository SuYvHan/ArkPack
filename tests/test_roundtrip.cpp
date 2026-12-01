#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "bounded_queue.hpp"
#include "lzp/decoder.hpp"
#include "lzp/encoder.hpp"

namespace {

std::atomic<int> g_checks{0};
std::atomic<int> g_failures{0};

void Check(bool condition, const char* expression, const char* file, int line) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expression);
  }
}

#define CHECK(condition) \
  Check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

// ---------------------------------------------------------------------------
// Minimal MD5 (RFC 1321) so the test can validate restored content.
// ---------------------------------------------------------------------------

uint32_t RotateLeft(uint32_t value, uint32_t count) {
  return (value << count) | (value >> (32 - count));
}

class Md5 {
 public:
  void Update(const uint8_t* data, size_t length) {
    totalBits_ += static_cast<uint64_t>(length) * 8;
    while (length > 0) {
      const size_t space = sizeof(buffer_) - bufferLen_;
      const size_t take = std::min(length, space);
      std::memcpy(buffer_ + bufferLen_, data, take);
      bufferLen_ += take;
      data += take;
      length -= take;
      if (bufferLen_ == sizeof(buffer_)) {
        Transform(buffer_);
        bufferLen_ = 0;
      }
    }
  }

  std::string HexDigest() {
    const uint64_t bitCount = totalBits_;
    buffer_[bufferLen_++] = 0x80;
    if (bufferLen_ > 56) {
      while (bufferLen_ < 64) {
        buffer_[bufferLen_++] = 0;
      }
      Transform(buffer_);
      bufferLen_ = 0;
    }
    while (bufferLen_ < 56) {
      buffer_[bufferLen_++] = 0;
    }
    for (int i = 0; i < 8; ++i) {
      buffer_[56 + i] =
          static_cast<uint8_t>((bitCount >> (8 * i)) & 0xFFu);
    }
    Transform(buffer_);

    const uint32_t state[4] = {a_, b_, c_, d_};
    static constexpr char kHex[] = "0123456789abcdef";
    std::string digest;
    digest.reserve(32);
    for (int i = 0; i < 4; ++i) {
      for (int j = 0; j < 4; ++j) {
        const uint8_t byte =
            static_cast<uint8_t>((state[i] >> (8 * j)) & 0xFFu);
        digest.push_back(kHex[byte >> 4]);
        digest.push_back(kHex[byte & 0x0Fu]);
      }
    }
    return digest;
  }

 private:
  void Transform(const uint8_t block[64]) {
    uint32_t words[16];
    for (int i = 0; i < 16; ++i) {
      words[i] = static_cast<uint32_t>(block[i * 4]) |
                 (static_cast<uint32_t>(block[i * 4 + 1]) << 8) |
                 (static_cast<uint32_t>(block[i * 4 + 2]) << 16) |
                 (static_cast<uint32_t>(block[i * 4 + 3]) << 24);
    }

    static constexpr uint32_t kTable[64] = {
        0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu, 0xf57c0fafu,
        0x4787c62au, 0xa8304613u, 0xfd469501u, 0x698098d8u, 0x8b44f7afu,
        0xffff5bb1u, 0x895cd7beu, 0x6b901122u, 0xfd987193u, 0xa679438eu,
        0x49b40821u, 0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau,
        0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u, 0x21e1cde6u,
        0xc33707d6u, 0xf4d50d87u, 0x455a14edu, 0xa9e3e905u, 0xfcefa3f8u,
        0x676f02d9u, 0x8d2a4c8au, 0xfffa3942u, 0x8771f681u, 0x6d9d6122u,
        0xfde5380cu, 0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
        0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u, 0xd9d4d039u,
        0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u, 0xf4292244u, 0x432aff97u,
        0xab9423a7u, 0xfc93a039u, 0x655b59c3u, 0x8f0ccc92u, 0xffeff47du,
        0x85845dd1u, 0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u,
        0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u};
    static constexpr uint32_t kShift[64] = {
        7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
        5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
        4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
        6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};

    uint32_t a = a_;
    uint32_t b = b_;
    uint32_t c = c_;
    uint32_t d = d_;

    for (int i = 0; i < 64; ++i) {
      uint32_t f = 0;
      int g = 0;
      if (i < 16) {
        f = (b & c) | (~b & d);
        g = i;
      } else if (i < 32) {
        f = (d & b) | (~d & c);
        g = (5 * i + 1) % 16;
      } else if (i < 48) {
        f = b ^ c ^ d;
        g = (3 * i + 5) % 16;
      } else {
        f = c ^ (b | ~d);
        g = (7 * i) % 16;
      }
      const uint32_t temp = d;
      d = c;
      c = b;
      b = b + RotateLeft(a + f + kTable[i] + words[g], kShift[i]);
      a = temp;
    }

    a_ += a;
    b_ += b;
    c_ += c;
    d_ += d;
  }

  uint32_t a_ = 0x67452301u;
  uint32_t b_ = 0xefcdab89u;
  uint32_t c_ = 0x98badcfeu;
  uint32_t d_ = 0x10325476u;
  uint64_t totalBits_ = 0;
  uint8_t buffer_[64] = {};
  size_t bufferLen_ = 0;
};

std::string Md5File(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    throw std::runtime_error("cannot open for md5: " + path.string());
  }
  Md5 md5;
  std::vector<uint8_t> buffer(1u << 20);
  while (input) {
    input.read(reinterpret_cast<char*>(buffer.data()),
               static_cast<std::streamsize>(buffer.size()));
    const auto count = input.gcount();
    if (count > 0) {
      md5.Update(buffer.data(), static_cast<size_t>(count));
    }
  }
  return md5.HexDigest();
}

// ---------------------------------------------------------------------------

class TempDir {
 public:
  TempDir() {
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    path_ = std::filesystem::temp_directory_path() /
            ("lzp_roundtrip_" + std::to_string(stamp));
    std::filesystem::create_directories(path_);
  }
  ~TempDir() {
    std::error_code error;
    std::filesystem::remove_all(path_, error);
  }
  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

uint32_t NextRandom(uint32_t& state) {
  state ^= state << 13;
  state ^= state >> 17;
  state ^= state << 5;
  return state;
}

void GenerateSource(const std::filesystem::path& path, uint64_t totalSize) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) {
    throw std::runtime_error("cannot create test source");
  }

  constexpr size_t kChunk = 1u << 20;
  const std::string text =
      "LZP three stage pipeline: compress, cauchy reed solomon, write. ";
  std::vector<uint8_t> buffer(kChunk);
  uint32_t state = 0xC0FFEEu;

  uint64_t written = 0;
  size_t chunkIndex = 0;
  while (written < totalSize) {
    const size_t count = static_cast<size_t>(
        std::min<uint64_t>(kChunk, totalSize - written));
    if (chunkIndex % 3 == 0) {
      for (size_t i = 0; i < count; ++i) {
        buffer[i] = static_cast<uint8_t>(text[(i + written) % text.size()]);
      }
    } else {
      for (size_t i = 0; i < count; ++i) {
        buffer[i] = static_cast<uint8_t>(NextRandom(state) & 0xFFu);
      }
    }
    output.write(reinterpret_cast<const char*>(buffer.data()),
                 static_cast<std::streamsize>(count));
    written += count;
    ++chunkIndex;
  }
  output.close();
  if (!output) {
    throw std::runtime_error("failed to write test source");
  }
}

std::vector<std::filesystem::path> ListShards(
    const std::filesystem::path& dir) {
  std::vector<std::filesystem::path> files;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    if (entry.is_regular_file() &&
        entry.path().extension() == ".zip") {
      files.push_back(entry.path());
    }
  }
  std::sort(files.begin(), files.end());
  return files;
}

void MoveFiles(const std::vector<std::filesystem::path>& files,
               const std::filesystem::path& destination) {
  for (const auto& file : files) {
    std::filesystem::rename(file, destination / file.filename());
  }
}

void RestoreFiles(const std::vector<std::filesystem::path>& files,
                  const std::filesystem::path& sourceDir,
                  const std::filesystem::path& shardDir) {
  for (const auto& file : files) {
    std::filesystem::rename(sourceDir / file.filename(), shardDir / file.filename());
  }
}

void TestBoundedQueue() {
  lzp::BoundedQueue<int> queue(1);
  CHECK(queue.Push(7));
  queue.Close();
  const auto first = queue.Pop();
  CHECK(first.has_value() && *first == 7);
  CHECK(!queue.Pop().has_value());
  CHECK(!queue.Push(8));
}

void TestRoundtrip() {
  constexpr uint64_t kSourceSize = 200ull * 1024ull * 1024ull;

  TempDir temp;
  const auto source = temp.path() / "source.bin";
  const auto shardDir = temp.path() / "shards";
  const auto restored = temp.path() / "restored.bin";
  const auto failedOutput = temp.path() / "failed.bin";
  const auto backup = temp.path() / "backup";
  std::filesystem::create_directories(shardDir);
  std::filesystem::create_directories(backup);

  GenerateSource(source, kSourceSize);
  CHECK(std::filesystem::file_size(source) == kSourceSize);

  // MD5 implementation sanity check on a known vector.
  {
    Md5 md5;
    const char* text = "abc";
    md5.Update(reinterpret_cast<const uint8_t*>(text), 3);
    CHECK(md5.HexDigest() == "900150983cd24fb0d6963f7d28e17f72");
  }

  const std::string sourceMd5 = Md5File(source);

  lzp::EncodeOptions options;
  options.zstdLevel = 1;
  options.segmentSizeMB = 32;
  options.k = 8;
  options.m = 2;
  options.shardTargetMB = 90;
  options.fakeExtension = ".zip";
  options.compressWorkers = 2;

  int progressCalls = 0;
  std::atomic<int> progressCounter{0};
  lzp::Encode(source, shardDir, options,
              [&progressCounter](float progress, std::string stage) {
                CHECK(progress >= 0.0f && progress <= 1.0f);
                CHECK(!stage.empty());
                ++progressCounter;
              });
  progressCalls = progressCounter.load();
  CHECK(progressCalls > 0);

  auto shards = ListShards(shardDir);
  CHECK(shards.size() == 70);  // 7 segments x (8 data + 2 parity)
  for (const auto& shard : shards) {
    CHECK(std::filesystem::file_size(shard) <
          100ull * 1024ull * 1024ull);
  }

  // Case 1: lose M shards at random -> recoverable.
  uint32_t state = 0x1234ABCDu;
  std::vector<std::filesystem::path> lost;
  lost.push_back(shards[NextRandom(state) % shards.size()]);
  do {
    const auto candidate = shards[NextRandom(state) % shards.size()];
    if (candidate != lost.front()) {
      lost.push_back(candidate);
      break;
    }
  } while (true);
  MoveFiles(lost, backup);

  const auto report = lzp::Decode(
      shardDir, lzp::DecodeOptions{.outPath = restored, .packageId = {}},
      [](float progress, std::string stage) {
        CHECK(progress >= 0.0f && progress <= 1.0f);
        CHECK(!stage.empty());
      });

  CHECK(report.totalShards == 68);
  CHECK(report.corruptShards == 0);
  CHECK(report.failedSegments == 0);
  CHECK(report.repairedSegments >= 1);
  CHECK(report.repairedSegments <= 2);
  CHECK(std::filesystem::exists(restored));
  CHECK(std::filesystem::file_size(restored) == kSourceSize);
  CHECK(Md5File(restored) == sourceMd5);

  RestoreFiles(lost, backup, shardDir);

  // Case 2: lose M+1 shards in the same segment -> must fail.
  std::vector<std::filesystem::path> doomed;
  for (const auto& shard : shards) {
    if (shard.filename().string().find("_0000_") != std::string::npos) {
      doomed.push_back(shard);
      if (doomed.size() == 3) {
        break;
      }
    }
  }
  CHECK(doomed.size() == 3);
  MoveFiles(doomed, backup);

  const auto failedReport = lzp::Decode(
      shardDir, lzp::DecodeOptions{.outPath = failedOutput, .packageId = {}},
      [](float, std::string) {});
  CHECK(failedReport.failedSegments >= 1);
  CHECK(!std::filesystem::exists(failedOutput));

  RestoreFiles(doomed, backup, shardDir);
}

void FlipByte(const std::filesystem::path& path, std::streamoff offset) {
  std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
  if (!file) {
    throw std::runtime_error("cannot open shard for corruption");
  }
  file.seekg(offset);
  char byte = 0;
  file.get(byte);
  byte = static_cast<char>(byte ^ 0x5A);
  file.seekp(offset);
  file.put(byte);
  if (!file) {
    throw std::runtime_error("cannot corrupt shard");
  }
}

void TestStripingAndCorruption() {
  TempDir temp;
  const auto source = temp.path() / "stripe_source.bin";
  const auto shardDir = temp.path() / "stripes";
  const auto restored = temp.path() / "stripe_restored.bin";
  std::filesystem::create_directories(shardDir);

  GenerateSource(source, 10ull * 1024ull * 1024ull);
  const auto sourceMd5 = Md5File(source);

  lzp::EncodeOptions options;
  options.zstdLevel = 1;
  options.segmentSizeMB = 4;
  options.k = 2;
  options.m = 1;
  options.shardTargetMB = 1;  // forces multiple stripes per segment
  options.fakeExtension = ".zip";
  options.compressWorkers = 2;

  lzp::Encode(source, shardDir, options, {});
  auto shards = ListShards(shardDir);
  CHECK(shards.size() >= 12);

  // A shard with a bad payload CRC must be detected and rebuilt.
  FlipByte(shards[3], 64);

  const auto report = lzp::Decode(
      shardDir, lzp::DecodeOptions{.outPath = restored, .packageId = {}}, {});
  CHECK(report.corruptShards == 1);
  CHECK(report.repairedSegments >= 1);
  CHECK(report.failedSegments == 0);
  CHECK(Md5File(restored) == sourceMd5);
}

void TestCancellation() {
  TempDir temp;
  const auto source = temp.path() / "cancel_source.bin";
  const auto shardDir = temp.path() / "cancel_shards";
  GenerateSource(source, 4ull * 1024ull * 1024ull);

  lzp::EncodeOptions options;
  options.zstdLevel = 1;
  options.segmentSizeMB = 1;
  options.k = 2;
  options.m = 1;
  options.compressWorkers = 2;

  std::atomic<bool> cancel{true};
  options.cancelFlag = &cancel;

  bool threw = false;
  try {
    lzp::Encode(source, shardDir, options, {});
  } catch (const std::runtime_error& error) {
    threw = std::string(error.what()).find("cancel") != std::string::npos;
  }
  CHECK(threw);
}

}  // namespace

int main() {
  TestBoundedQueue();
  TestRoundtrip();
  TestStripingAndCorruption();
  TestCancellation();

  std::printf("roundtrip: %d checks, %d failure(s)\n", g_checks.load(),
              g_failures.load());
  return g_failures.load() == 0 ? 0 : 1;
}
