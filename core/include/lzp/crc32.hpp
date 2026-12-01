#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace lzp {

// CRC-32 (IEEE 802.3, polynomial 0xEDB88320), slicing-by-8 implementation.
uint32_t Crc32(std::span<const uint8_t> data, uint32_t seed = 0);

// Incremental CRC-32, useful for streaming payloads.
class Crc32Stream {
 public:
  void Update(std::span<const uint8_t> data);
  uint32_t Finish() const;

 private:
  uint32_t state_ = 0xFFFFFFFFu;
};

}  // namespace lzp
