#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>

#include "lzp/ecc.hpp"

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

uint32_t NextRandom(uint32_t& state) {
  state ^= state << 13;
  state ^= state >> 17;
  state ^= state << 5;
  return state;
}

std::vector<uint8_t> MakeBlock(size_t size, uint32_t seed) {
  std::vector<uint8_t> block(size);
  uint32_t state = seed == 0 ? 1u : seed;
  for (auto& byte : block) {
    byte = static_cast<uint8_t>(NextRandom(state) & 0xFFu);
  }
  return block;
}

std::vector<std::vector<uint8_t>> MakeDataBlocks(int k, size_t size,
                                                 uint32_t seed) {
  std::vector<std::vector<uint8_t>> blocks;
  blocks.reserve(static_cast<size_t>(k));
  for (int i = 0; i < k; ++i) {
    blocks.push_back(
        MakeBlock(size, seed + static_cast<uint32_t>(i) * 0x9E3779B9u));
  }
  return blocks;
}

std::vector<int> PickIndices(int total, int count, uint32_t seed) {
  std::vector<int> indices(static_cast<size_t>(total));
  std::iota(indices.begin(), indices.end(), 0);
  uint32_t state = seed == 0 ? 1u : seed;
  for (int i = total - 1; i > 0; --i) {
    const int j = static_cast<int>(NextRandom(state) %
                                   static_cast<uint32_t>(i + 1));
    std::swap(indices[static_cast<size_t>(i)],
              indices[static_cast<size_t>(j)]);
  }
  indices.resize(static_cast<size_t>(count));
  return indices;
}

bool Contains(const std::vector<int>& indices, int value) {
  return std::find(indices.begin(), indices.end(), value) != indices.end();
}

void TestEncodeLayout() {
  constexpr int k = 6;
  constexpr int m = 3;
  constexpr size_t blockSize = 257;
  const auto data = MakeDataBlocks(k, blockSize, 0xA11CEu);

  auto encoded = lzp::EccEncoder::Encode(data, m);
  CHECK(encoded.size() == static_cast<size_t>(k + m));
  for (int i = 0; i < k; ++i) {
    CHECK(encoded[static_cast<size_t>(i)] == data[static_cast<size_t>(i)]);
  }
  for (int i = k; i < k + m; ++i) {
    CHECK(encoded[static_cast<size_t>(i)].size() == blockSize);
  }
}

void TestRecoveryForEveryLossCount() {
  constexpr int k = 6;
  constexpr int m = 3;
  constexpr size_t blockSize = 4096;
  const auto data = MakeDataBlocks(k, blockSize, 0xBEEFu);
  auto encoded = lzp::EccEncoder::Encode(data, m);

  uint32_t seed = 0x1234u;
  for (int lostCount = 1; lostCount <= m; ++lostCount) {
    for (int trial = 0; trial < 5; ++trial) {
      const auto lost = PickIndices(k + m, lostCount, NextRandom(seed));

      std::vector<std::vector<uint8_t>*> blocks(static_cast<size_t>(k + m));
      for (int i = 0; i < k + m; ++i) {
        blocks[static_cast<size_t>(i)] =
            Contains(lost, i) ? nullptr : &encoded[static_cast<size_t>(i)];
      }

      const auto recovered = lzp::EccDecoder::Reconstruct(blocks, k, m);
      CHECK(recovered.size() == static_cast<size_t>(k));
      for (int i = 0; i < k; ++i) {
        CHECK(recovered[static_cast<size_t>(i)] ==
              data[static_cast<size_t>(i)]);
      }
    }
  }
}

void TestParityOnlyLoss() {
  constexpr int k = 4;
  constexpr int m = 3;
  constexpr size_t blockSize = 333;
  const auto data = MakeDataBlocks(k, blockSize, 0xCAFEu);
  auto encoded = lzp::EccEncoder::Encode(data, m);

  std::vector<std::vector<uint8_t>*> blocks(static_cast<size_t>(k + m));
  for (int i = 0; i < k; ++i) {
    blocks[static_cast<size_t>(i)] = &encoded[static_cast<size_t>(i)];
  }
  for (int i = k; i < k + m; ++i) {
    blocks[static_cast<size_t>(i)] = nullptr;
  }

  const auto recovered = lzp::EccDecoder::Reconstruct(blocks, k, m);
  for (int i = 0; i < k; ++i) {
    CHECK(recovered[static_cast<size_t>(i)] == data[static_cast<size_t>(i)]);
  }
}

void TestTooManyLossesThrows() {
  constexpr int k = 4;
  constexpr int m = 2;
  const auto data = MakeDataBlocks(k, 128, 0xDEADu);
  auto encoded = lzp::EccEncoder::Encode(data, m);

  const auto lost = PickIndices(k + m, m + 1, 0x77u);
  std::vector<std::vector<uint8_t>*> blocks(static_cast<size_t>(k + m));
  for (int i = 0; i < k + m; ++i) {
    blocks[static_cast<size_t>(i)] =
        Contains(lost, i) ? nullptr : &encoded[static_cast<size_t>(i)];
  }

  bool threw = false;
  try {
    lzp::EccDecoder::Reconstruct(blocks, k, m);
  } catch (const std::runtime_error&) {
    threw = true;
  }
  CHECK(threw);
}

void TestZeroParity() {
  constexpr int k = 3;
  constexpr size_t blockSize = 64;
  const auto data = MakeDataBlocks(k, blockSize, 0x5A5Au);

  auto encoded = lzp::EccEncoder::Encode(data, 0);
  CHECK(encoded.size() == static_cast<size_t>(k));
  CHECK(encoded == data);

  std::vector<std::vector<uint8_t>*> blocks(static_cast<size_t>(k));
  for (int i = 0; i < k; ++i) {
    blocks[static_cast<size_t>(i)] = &encoded[static_cast<size_t>(i)];
  }
  const auto recovered = lzp::EccDecoder::Reconstruct(blocks, k, 0);
  CHECK(recovered == data);

  blocks[0] = nullptr;
  bool threw = false;
  try {
    lzp::EccDecoder::Reconstruct(blocks, k, 0);
  } catch (const std::runtime_error&) {
    threw = true;
  }
  CHECK(threw);
}

void TestInvalidParameters() {
  const auto twoBlocks = MakeDataBlocks(2, 16, 0x11u);

  bool threw = false;
  try {
    lzp::EccEncoder::Encode({}, 1);
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  CHECK(threw);

  threw = false;
  try {
    lzp::EccEncoder::Encode(twoBlocks, -1);
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  CHECK(threw);

  threw = false;
  try {
    lzp::EccEncoder::Encode({{1, 2, 3}, {4, 5}}, 1);
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  CHECK(threw);

  threw = false;
  try {
    lzp::EccEncoder::Encode({{}, {}}, 1);
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  CHECK(threw);

  // k + m == 256 must be rejected with a striping hint.
  threw = false;
  std::string message;
  try {
    const std::vector<std::vector<uint8_t>> tooMany(
        254, std::vector<uint8_t>(1, 0x42));
    lzp::EccEncoder::Encode(tooMany, 2);
  } catch (const std::invalid_argument& error) {
    threw = true;
    message = error.what();
  }
  CHECK(threw);
  CHECK(message.find("stripe") != std::string::npos);

  // Decoder: wrong number of slots.
  threw = false;
  try {
    lzp::EccDecoder::Reconstruct({}, 2, 1);
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  CHECK(threw);

  // Decoder: inconsistent sizes among present blocks.
  auto a = MakeBlock(16, 1);
  auto b = MakeBlock(17, 2);
  std::vector<std::vector<uint8_t>*> inconsistent = {&a, &b, nullptr};
  threw = false;
  try {
    lzp::EccDecoder::Reconstruct(inconsistent, 2, 1);
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  CHECK(threw);
}

void TestBoundaryKPlusMEquals255() {
  constexpr int k = 250;
  constexpr int m = 5;
  constexpr size_t blockSize = 32;
  const auto data = MakeDataBlocks(k, blockSize, 0xABCDu);

  auto encoded = lzp::EccEncoder::Encode(data, m);
  CHECK(encoded.size() == static_cast<size_t>(k + m));

  const auto lost = PickIndices(k + m, m, 0x9999u);
  std::vector<std::vector<uint8_t>*> blocks(static_cast<size_t>(k + m));
  for (int i = 0; i < k + m; ++i) {
    blocks[static_cast<size_t>(i)] =
        Contains(lost, i) ? nullptr : &encoded[static_cast<size_t>(i)];
  }

  const auto recovered = lzp::EccDecoder::Reconstruct(blocks, k, m);
  CHECK(recovered.size() == static_cast<size_t>(k));
  for (int i = 0; i < k; ++i) {
    CHECK(recovered[static_cast<size_t>(i)] == data[static_cast<size_t>(i)]);
  }
}

}  // namespace

int main() {
  TestEncodeLayout();
  TestRecoveryForEveryLossCount();
  TestParityOnlyLoss();
  TestTooManyLossesThrows();
  TestZeroParity();
  TestInvalidParameters();
  TestBoundaryKPlusMEquals255();

  std::printf("ecc: %d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
