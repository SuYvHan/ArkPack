#include <array>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string_view>
#include <vector>

#include "lzp/compressor.hpp"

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

std::vector<uint8_t> MakePattern(size_t size) {
  constexpr std::string_view pattern = "LZP-COMPRESSOR-TEST-PATTERN/";
  std::vector<uint8_t> data(size);
  for (size_t i = 0; i < size; ++i) {
    data[i] = static_cast<uint8_t>(pattern[i % pattern.size()]);
  }
  return data;
}

std::vector<uint8_t> MakeRandom(size_t size, uint32_t seed) {
  std::vector<uint8_t> data(size);
  uint32_t state = seed;
  for (auto& byte : data) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    byte = static_cast<uint8_t>(state & 0xFFu);
  }
  return data;
}

void TestShouldSkipCompression() {
  const auto jpeg = std::array<uint8_t, 8>{0xFF, 0xD8, 0xFF, 0xE0,
                                           0x00, 0x10, 0x4A, 0x46};
  const auto png = std::array<uint8_t, 8>{0x89, 0x50, 0x4E, 0x47,
                                          0x0D, 0x0A, 0x1A, 0x0A};
  const auto zip = std::array<uint8_t, 8>{0x50, 0x4B, 0x03, 0x04,
                                          0x14, 0x00, 0x00, 0x00};
  const auto mp4 = std::array<uint8_t, 12>{0x00, 0x00, 0x00, 0x18, 'f', 't',
                                           'y',  'p',  'i',  's',  'o', 'm'};
  const auto seven_zip = std::array<uint8_t, 8>{0x37, 0x7A, 0xBC, 0xAF,
                                                0x27, 0x1C, 0x00, 0x04};

  CHECK(lzp::Compressor::ShouldSkipCompression(jpeg));
  CHECK(lzp::Compressor::ShouldSkipCompression(png));
  CHECK(lzp::Compressor::ShouldSkipCompression(zip));
  CHECK(lzp::Compressor::ShouldSkipCompression(mp4));
  CHECK(lzp::Compressor::ShouldSkipCompression(seven_zip));

  const std::string_view text = "hello, this is plain text\n";
  CHECK(!lzp::Compressor::ShouldSkipCompression(
      std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()),
                               text.size())));

  const auto random = MakeRandom(1u << 20, 0x5EEDu);
  CHECK(lzp::Compressor::ShouldSkipCompression(random));
}

void TestRoundTrip() {
  const auto source = MakePattern(1u << 20);

  const auto compressed = lzp::Compressor::Compress(source, 9, 0);
  CHECK(!compressed.empty());
  CHECK(compressed.size() < source.size());
  CHECK(compressed.size() >= 4);
  CHECK(compressed[0] == 0x28 && compressed[1] == 0xB5 &&
        compressed[2] == 0x2F && compressed[3] == 0xFD);

  const auto restored =
      lzp::Compressor::Decompress(compressed, source.size());
  CHECK(restored == source);
}

void TestMultiThreaded() {
  const auto source = MakePattern(2u << 20);

  const auto compressed = lzp::Compressor::Compress(source, 3, 4);
  CHECK(!compressed.empty());

  const auto restored =
      lzp::Compressor::Decompress(compressed, source.size());
  CHECK(restored == source);
}

void TestFailures() {
  const std::vector<uint8_t> garbage(64, 0xAB);
  CHECK(lzp::Compressor::Decompress(garbage, 128).empty());

  const auto source = MakePattern(64u * 1024u);
  const auto compressed = lzp::Compressor::Compress(source, 3, 0);
  CHECK(!compressed.empty());
  CHECK(lzp::Compressor::Decompress(compressed, source.size() + 1).empty());
  CHECK(lzp::Compressor::Decompress({}, 0).empty());
}

}  // namespace

int main() {
  TestShouldSkipCompression();
  TestRoundTrip();
  TestMultiThreaded();
  TestFailures();

  std::printf("compressor: %d checks, %d failure(s)\n", g_checks,
              g_failures);
  return g_failures == 0 ? 0 : 1;
}
