#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
#include <string>
#include <vector>

#include "lzp/compressor.hpp"
#include "lzp/crc32.hpp"
#include "lzp/format.hpp"
#include "lzp/shard_io.hpp"
#include "lzp/version.hpp"

namespace {

int g_failures = 0;

void Check(bool condition, const char* what) {
  if (condition) {
    std::cout << "  ok   " << what << '\n';
  } else {
    std::cout << "  FAIL " << what << '\n';
    ++g_failures;
  }
}

std::vector<uint8_t> ReadPrefix(const std::filesystem::path& path,
                                size_t max_bytes) {
  std::ifstream file(path, std::ios::binary);
  std::vector<uint8_t> data(max_bytes);
  if (!file) {
    return {};
  }
  file.read(reinterpret_cast<char*>(data.data()),
            static_cast<std::streamsize>(data.size()));
  const auto read = file.gcount();
  data.resize(read > 0 ? static_cast<size_t>(read) : 0);
  return data;
}

void PrintUsage() {
  std::cout
      << "ArkPack tool " << lzp::kVersion << "\n\n"
      << "Usage:\n"
      << "  arkpack_tool self-test          run built-in core checks\n"
      << "  arkpack_tool header <shard>     inspect an ArkPack shard header\n"
      << "  arkpack_tool entropy <file>     show compressibility heuristics\n"
      << "  arkpack_tool version\n";
}

int RunSelfTest() {
  std::cout << "ArkPack core self-test (format v" << lzp::kFormatVersion << ")\n";

  const std::string text = "123456789";
  const std::span<const uint8_t> text_bytes(
      reinterpret_cast<const uint8_t*>(text.data()), text.size());
  Check(lzp::Crc32(text_bytes) == 0xCBF43926u, "crc32 known vector");
  lzp::Crc32Stream stream;
  stream.Update(text_bytes.first(4));
  stream.Update(text_bytes.subspan(4));
  Check(stream.Finish() == lzp::Crc32(text_bytes), "crc32 incremental");

  lzp::LzpShardHeader header;
  header.SegmentCount = 1;
  header.K = 4;
  header.M = 2;
  header.BlockIndex = 5;
  header.IsParity = 1;
  header.CompressionAlgo = static_cast<uint8_t>(lzp::CompressionAlgo::Zstd);
  header.OriginalSize = 1'000'000;
  header.SegmentRawSize = 1'000'000;
  header.PayloadSize = 512;

  const auto encoded = lzp::SerializeHeader(header);
  lzp::LzpShardHeader decoded;
  std::string error;
  Check(lzp::DeserializeHeader(encoded, decoded, &error), "header roundtrip");
  Check(decoded.K == 4 && decoded.M == 2 && decoded.BlockIndex == 5,
        "header fields preserved");
  Check(lzp::ValidateHeader(decoded, &error), "header validation");

  auto damaged = encoded;
  damaged[20] ^= 0xAA;
  Check(!lzp::DeserializeHeader(damaged, decoded, &error),
        "header corruption detected");

  const auto package_id = lzp::MakePackageId("movie.mkv", 12345, 1700000000);
  Check(package_id.size() == 8, "package id is 8 hex chars");
  Check(lzp::ShardFileName(package_id, 3, 12, "dat") ==
            package_id + "_0003_0012.dat",
        "shard file name format");

  std::vector<uint8_t> source(1u << 20);
  for (size_t i = 0; i < source.size(); ++i) {
    source[i] = static_cast<uint8_t>("LZP-COMPRESSIBLE/"[i % 17]);
  }

  const std::vector<uint8_t> compressed =
      lzp::Compressor::Compress(source, 9, 0);
  Check(!compressed.empty(), "zstd compress");
  Check(compressed.size() < source.size(), "compressible data shrinks");

  const std::vector<uint8_t> restored =
      lzp::Compressor::Decompress(compressed, source.size());
  Check(restored == source, "zstd roundtrip bytes match");

  std::vector<uint8_t> random(1u << 20);
  uint32_t state = 0x12345678u;
  for (auto& byte : random) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    byte = static_cast<uint8_t>(state & 0xFFu);
  }
  Check(lzp::Compressor::ShouldSkipCompression(random),
        "random data detected as incompressible");

  const auto temp_path = std::filesystem::temp_directory_path() /
                         ("arkpack_selftest_" + package_id + ".dat");
  lzp::LzpShardHeader file_header;
  file_header.SegmentCount = 1;
  file_header.K = 1;
  file_header.M = 0;
  file_header.BlockIndex = 0;
  file_header.OriginalSize = source.size();
  file_header.SegmentRawSize = static_cast<uint32_t>(source.size());
  file_header.CompressionAlgo = static_cast<uint8_t>(lzp::CompressionAlgo::Zstd);

  Check(lzp::WriteShardFile(temp_path, file_header, compressed, &error),
        "write shard file");
  lzp::ShardFile read_back;
  Check(lzp::ReadShardFile(temp_path, read_back, &error),
        "read shard file");
  Check(read_back.payload == compressed, "shard payload matches");
  std::error_code ec;
  std::filesystem::remove(temp_path, ec);

  std::cout << (g_failures == 0 ? "self-test PASSED\n" : "self-test FAILED\n");
  return g_failures == 0 ? 0 : 1;
}

int DumpHeader(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    std::cerr << "cannot open: " << path.string() << '\n';
    return 1;
  }

  std::array<uint8_t, lzp::kHeaderSize> bytes{};
  file.read(reinterpret_cast<char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  if (file.gcount() != static_cast<std::streamsize>(bytes.size())) {
    std::cerr << "file is too small to contain an ArkPack header\n";
    return 1;
  }

  lzp::LzpShardHeader header;
  std::string error;
  const bool crc_ok = lzp::DeserializeHeader(bytes, header, &error);

  std::printf("file            : %s\n", path.string().c_str());
  std::printf("magic           : 0x%08X\n", header.Magic);
  std::printf("version         : %u\n", header.Version);
  std::printf("segment         : %u / %u\n", header.SegmentIndex,
              header.SegmentCount);
  std::printf("block index     : %u  (%s)\n", header.BlockIndex,
              header.IsParity ? "parity" : "data");
  std::printf("K / M           : %u / %u\n", header.K, header.M);
  std::printf("compression     : %s\n",
              header.CompressionAlgo == 0 ? "store" : "zstd");
  std::printf("original size   : %llu\n",
              static_cast<unsigned long long>(header.OriginalSize));
  std::printf("segment raw size: %u\n", header.SegmentRawSize);
  std::printf("payload size    : %u\n", header.PayloadSize);

  std::string structural_error;
  const bool valid = lzp::ValidateHeader(header, &structural_error);
  std::printf("header crc      : %s\n", crc_ok ? "ok" : "BAD");
  if (!crc_ok) {
    std::printf("crc detail      : %s\n", error.c_str());
  }
  std::printf("structure       : %s\n", valid ? "ok" : "invalid");
  if (!valid) {
    std::printf("structure detail: %s\n", structural_error.c_str());
  }
  return (crc_ok && valid) ? 0 : 1;
}

int ShowEntropy(const std::filesystem::path& path) {
  const auto data = ReadPrefix(path, 8u * 1024u * 1024u);
  if (data.empty()) {
    std::cerr << "cannot read: " << path.string() << '\n';
    return 1;
  }

  const double entropy = lzp::EstimateEntropyBitsPerByte(data);
  const bool skip = lzp::Compressor::ShouldSkipCompression(data);

  std::printf("file            : %s\n", path.string().c_str());
  std::printf("sampled bytes   : %zu\n", data.size());
  std::printf("entropy         : %.3f bits/byte\n", entropy);
  std::printf("decision        : %s\n",
              skip ? "store (skip zstd)" : "try zstd");
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    PrintUsage();
    return 2;
  }

  const std::string command = argv[1];
  if (command == "self-test") {
    return RunSelfTest();
  }
  if (command == "version") {
    std::cout << "arkpack_tool " << lzp::kVersion << " (format v"
              << lzp::kFormatVersion << ")\n";
    return 0;
  }
  if (command == "header" && argc >= 3) {
    return DumpHeader(argv[2]);
  }
  if (command == "entropy" && argc >= 3) {
    return ShowEntropy(argv[2]);
  }

  PrintUsage();
  return 2;
}
