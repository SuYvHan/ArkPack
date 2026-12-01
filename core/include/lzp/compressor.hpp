#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace lzp {

// Shannon entropy over a strided sample of up to 256 KiB.
double EstimateEntropyBitsPerByte(std::span<const uint8_t> sample);

class Compressor {
 public:
  // Returns a zstd frame. Returns an empty vector on failure; the zstd error
  // name is printed to stderr. This function never switches to "store":
  // callers must consult ShouldSkipCompression() first.
  static std::vector<uint8_t> Compress(std::span<const uint8_t> input,
                                       int level, int nbWorkers);

  // Allocates exactly rawSize bytes and decompresses. Returns an empty vector
  // on failure (error printed to stderr) or if the decoded size differs from
  // rawSize.
  static std::vector<uint8_t> Decompress(std::span<const uint8_t> input,
                                         size_t rawSize);

  // Magic-number sniffing for already-compressed formats (JPEG, PNG, ZIP,
  // MP4, 7z, ...), plus an entropy guard for near-uniform samples.
  static bool ShouldSkipCompression(std::span<const uint8_t> sample);
};

}  // namespace lzp
