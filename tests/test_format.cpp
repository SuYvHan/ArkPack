#include <cstdint>
#include <cstdio>
#include <span>
#include <string>

#include "lzp/format.hpp"

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool condition, const char* expression, const char* file, int line) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expression);
  }
}

#define CHECK(condition) \
  Check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

void TestLittleEndianLayout() {
  lzp::LzpShardHeader header;
  header.Magic = 0x31505A4Cu;
  header.Version = 1;
  header.SegmentIndex = 3;
  header.SegmentCount = 4;
  header.BlockIndex = 0x11223344u;
  header.K = 4;
  header.M = 2;
  header.IsParity = 0;
  header.CompressionAlgo = static_cast<uint8_t>(lzp::CompressionAlgo::Zstd);
  header.OriginalSize = 0x0102030405060708ull;
  header.SegmentRawSize = 0xA1B2C3D4u;
  header.PayloadSize = 0x01020304u;

  const auto bytes = lzp::SerializeHeader(header);
  CHECK(bytes.size() == lzp::kHeaderSize);

  // Magic "LZP1" and version 1, little-endian.
  CHECK(bytes[0] == 0x4C && bytes[1] == 0x5A && bytes[2] == 0x50 &&
        bytes[3] == 0x31);
  CHECK(bytes[4] == 0x01 && bytes[5] == 0x00);
  CHECK(bytes[6] == 3 && bytes[7] == 4);

  // BlockIndex 0x11223344.
  CHECK(bytes[8] == 0x44 && bytes[9] == 0x33 && bytes[10] == 0x22 &&
        bytes[11] == 0x11);
  CHECK(bytes[12] == 4 && bytes[13] == 0);
  CHECK(bytes[14] == 2 && bytes[15] == 0);

  // OriginalSize 0x0102030405060708.
  CHECK(bytes[24] == 0x08 && bytes[25] == 0x07 && bytes[26] == 0x06 &&
        bytes[27] == 0x05);
  CHECK(bytes[28] == 0x04 && bytes[29] == 0x03 && bytes[30] == 0x02 &&
        bytes[31] == 0x01);

  // PayloadSize and HeaderCrc32.
  CHECK(bytes[36] == 0x04 && bytes[37] == 0x03 && bytes[38] == 0x02 &&
        bytes[39] == 0x01);
  const uint32_t stored_crc = static_cast<uint32_t>(bytes[40]) |
                              (static_cast<uint32_t>(bytes[41]) << 8) |
                              (static_cast<uint32_t>(bytes[42]) << 16) |
                              (static_cast<uint32_t>(bytes[43]) << 24);
  CHECK(stored_crc == lzp::ComputeHeaderCrc(header));
}

void TestRoundTrip() {
  lzp::LzpShardHeader header;
  header.SegmentIndex = 2;
  header.SegmentCount = 5;
  header.BlockIndex = 7;
  header.K = 4;
  header.M = 4;
  header.IsParity = 1;
  header.CompressionAlgo = static_cast<uint8_t>(lzp::CompressionAlgo::Zstd);
  header.OriginalSize = 9'000'000'000ull;
  header.SegmentRawSize = 64u * 1024u * 1024u;
  header.PayloadSize = 1234;

  const auto bytes = lzp::SerializeHeader(header);

  lzp::LzpShardHeader decoded;
  std::string error;
  CHECK(lzp::DeserializeHeader(bytes, decoded, &error));
  CHECK(error.empty());
  CHECK(decoded.Magic == lzp::kMagic);
  CHECK(decoded.Version == lzp::kFormatVersion);
  CHECK(decoded.SegmentIndex == 2);
  CHECK(decoded.SegmentCount == 5);
  CHECK(decoded.BlockIndex == 7);
  CHECK(decoded.K == 4);
  CHECK(decoded.M == 4);
  CHECK(decoded.IsParity == 1);
  CHECK(decoded.CompressionAlgo == 1);
  CHECK(decoded.OriginalSize == 9'000'000'000ull);
  CHECK(decoded.SegmentRawSize == 64u * 1024u * 1024u);
  CHECK(decoded.PayloadSize == 1234);
  CHECK(decoded.HeaderCrc32 == lzp::ComputeHeaderCrc(header));
  CHECK(lzp::ValidateHeader(decoded, &error));

  // Truncated input.
  CHECK(!lzp::DeserializeHeader(
      std::span<const uint8_t>(bytes.data(), lzp::kHeaderSize - 1), decoded,
      &error));
  CHECK(!error.empty());

  // Bit flips inside the CRC-protected region must be detected.
  for (const size_t offset : {size_t{0}, size_t{6}, size_t{17}, size_t{24},
                              size_t{36}, size_t{40}}) {
    auto damaged = bytes;
    damaged[offset] ^= 0xFF;
    CHECK(!lzp::DeserializeHeader(damaged, decoded, &error));
  }
}

void TestValidation() {
  lzp::LzpShardHeader valid;
  valid.SegmentCount = 1;
  valid.K = 4;
  valid.M = 2;
  valid.BlockIndex = 0;

  std::string error;
  CHECK(lzp::ValidateHeader(valid, &error));

  const auto expect_invalid = [](lzp::LzpShardHeader candidate) {
    std::string reason;
    CHECK(!lzp::ValidateHeader(candidate, &reason));
    CHECK(!reason.empty());
  };

  auto broken = valid;
  broken.Magic = 0;
  expect_invalid(broken);

  broken = valid;
  broken.Version = 2;
  expect_invalid(broken);

  broken = valid;
  broken.SegmentCount = 0;
  expect_invalid(broken);

  broken = valid;
  broken.SegmentIndex = 1;
  expect_invalid(broken);

  broken = valid;
  broken.K = 0;
  expect_invalid(broken);

  broken = valid;
  broken.K = 200;
  broken.M = 100;
  expect_invalid(broken);

  broken = valid;
  broken.IsParity = 2;
  expect_invalid(broken);

  broken = valid;
  broken.CompressionAlgo = 2;
  expect_invalid(broken);

  broken = valid;
  broken.IsParity = 0;
  broken.BlockIndex = 4;  // local index 4 is a parity slot when K=4, M=2.
  expect_invalid(broken);

  broken = valid;
  broken.IsParity = 1;
  broken.BlockIndex = 0;  // local index 0 is a data slot.
  expect_invalid(broken);

  // A global block index beyond K+M is valid for striped segments.
  broken = valid;
  broken.BlockIndex = 17;
  broken.IsParity = 1;  // 17 % 6 == 5, a parity slot.
  std::string reason;
  CHECK(lzp::ValidateHeader(broken, &reason));

  broken = valid;
  broken.M = 0;
  broken.IsParity = 1;
  broken.BlockIndex = 0;
  expect_invalid(broken);
}

void TestNaming() {
  const auto package =
      lzp::MakePackageId("movie.mkv", 123456789, 1700000000);
  CHECK(package.size() == 8);
  for (const char c : package) {
    CHECK((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
  }
  CHECK(package == lzp::MakePackageId("movie.mkv", 123456789, 1700000000));
  CHECK(package != lzp::MakePackageId("movie.mkv", 123456790, 1700000000));

  CHECK(lzp::ShardFileName("abcdef01", 7, 12, "dat") ==
        "abcdef01_0007_0012.dat");
  CHECK(lzp::ShardFileName("abcdef01", 0, 0, ".bin") ==
        "abcdef01_0000_0000.bin");
}

}  // namespace

int main() {
  TestLittleEndianLayout();
  TestRoundTrip();
  TestValidation();
  TestNaming();

  std::printf("format: %d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
