#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace lzp {

// Cauchy Reed-Solomon over GF(2^8), backed by jerasure.
//
// Block layout convention used by the pipeline:
//   data blocks   -> indices [0, k)
//   parity blocks -> indices [k, k + m)
class EccEncoder {
 public:
  // `dataBlocks` holds k blocks, all with the same non-zero size.
  // Returns k + m blocks: the original k data blocks followed by m parity
  // blocks. Throws std::invalid_argument when parameters are invalid or when
  // k + m > 255 (the caller must stripe the segment).
  static std::vector<std::vector<uint8_t>> Encode(
      const std::vector<std::vector<uint8_t>>& dataBlocks, int m);
};

class EccDecoder {
 public:
  // `blocks` has k + m entries; missing blocks are nullptr. Returns the k
  // recovered data blocks. Throws std::runtime_error when more than m blocks
  // are missing or jerasure fails; std::invalid_argument for malformed input.
  static std::vector<std::vector<uint8_t>> Reconstruct(
      std::vector<std::vector<uint8_t>*> blocks, int k, int m);
};

}  // namespace lzp
