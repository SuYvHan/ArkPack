#include "lzp/crc32.hpp"

#include <array>

namespace lzp {
namespace {

struct CrcTables {
  uint32_t t[8][256];
};

constexpr CrcTables MakeTables() {
  CrcTables tabs{};
  for (uint32_t i = 0; i < 256; ++i) {
    uint32_t c = i;
    for (int k = 0; k < 8; ++k) {
      c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
    }
    tabs.t[0][i] = c;
  }
  for (uint32_t i = 0; i < 256; ++i) {
    for (int k = 1; k < 8; ++k) {
      tabs.t[k][i] =
          (tabs.t[k - 1][i] >> 8) ^ tabs.t[0][tabs.t[k - 1][i] & 0xFFu];
    }
  }
  return tabs;
}

constexpr CrcTables kTables = MakeTables();

inline uint32_t Load32LE(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

uint32_t UpdateState(uint32_t state, std::span<const uint8_t> data) {
  const uint8_t* p = data.data();
  size_t n = data.size();

  while (n >= 8) {
    const uint32_t a = Load32LE(p) ^ state;
    const uint32_t b = Load32LE(p + 4);
    state = kTables.t[7][a & 0xFFu] ^ kTables.t[6][(a >> 8) & 0xFFu] ^
            kTables.t[5][(a >> 16) & 0xFFu] ^ kTables.t[4][(a >> 24) & 0xFFu] ^
            kTables.t[3][b & 0xFFu] ^ kTables.t[2][(b >> 8) & 0xFFu] ^
            kTables.t[1][(b >> 16) & 0xFFu] ^ kTables.t[0][(b >> 24) & 0xFFu];
    p += 8;
    n -= 8;
  }

  while (n-- > 0) {
    state = kTables.t[0][(state ^ *p++) & 0xFFu] ^ (state >> 8);
  }
  return state;
}

}  // namespace

uint32_t Crc32(std::span<const uint8_t> data, uint32_t seed) {
  return UpdateState(seed ^ 0xFFFFFFFFu, data) ^ 0xFFFFFFFFu;
}

void Crc32Stream::Update(std::span<const uint8_t> data) {
  state_ = UpdateState(state_, data);
}

uint32_t Crc32Stream::Finish() const { return state_ ^ 0xFFFFFFFFu; }

}  // namespace lzp
