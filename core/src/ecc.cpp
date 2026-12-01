#include "lzp/ecc.hpp"

#include <climits>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>

#include "cauchy.h"
#include "galois.h"
#include "jerasure.h"

namespace lzp {
namespace {

constexpr int kWordBits = 8;    // GF(2^8)
constexpr int kMaxBlocks = 255; // K + M <= 255

struct FreeDeleter {
  void operator()(int* pointer) const noexcept { std::free(pointer); }
};

using MatrixPtr = std::unique_ptr<int, FreeDeleter>;

void EnsureGaloisInitialized() {
  static std::once_flag once;
  std::call_once(once, [] {
    if (galois_init_default_field(kWordBits) != 0) {
      throw std::runtime_error(
          "lzp/ecc: failed to initialize GF(2^8) via gf-complete");
    }
  });
}

MatrixPtr MakeCauchyMatrix(int k, int m) {
  EnsureGaloisInitialized();
  MatrixPtr matrix(cauchy_original_coding_matrix(k, m, kWordBits));
  if (!matrix) {
    throw std::runtime_error(
        "lzp/ecc: cauchy_original_coding_matrix failed");
  }
  return matrix;
}

void ValidateDimensions(int k, int m) {
  if (k < 1) {
    throw std::invalid_argument("lzp/ecc: k must be >= 1");
  }
  if (m < 0) {
    throw std::invalid_argument("lzp/ecc: m must be >= 0");
  }
  const int total = k + m;
  if (total > kMaxBlocks) {
    throw std::invalid_argument(
        "lzp/ecc: k+m=" + std::to_string(total) +
        " exceeds 255; stripe the segment into smaller K+M groups");
  }
}

int CheckedBlockSize(size_t size) {
  if (size == 0) {
    throw std::invalid_argument("lzp/ecc: block size must be > 0");
  }
  if (size > static_cast<size_t>(INT_MAX)) {
    throw std::invalid_argument("lzp/ecc: block size exceeds INT_MAX");
  }
  return static_cast<int>(size);
}

char* DataPtr(std::vector<uint8_t>& block) {
  return reinterpret_cast<char*>(block.data());
}

const char* DataPtr(const std::vector<uint8_t>& block) {
  return reinterpret_cast<const char*>(block.data());
}

}  // namespace

std::vector<std::vector<uint8_t>> EccEncoder::Encode(
    const std::vector<std::vector<uint8_t>>& dataBlocks, int m) {
  if (dataBlocks.empty()) {
    throw std::invalid_argument("lzp/ecc: at least one data block is required");
  }
  if (dataBlocks.size() > static_cast<size_t>(kMaxBlocks)) {
    throw std::invalid_argument(
        "lzp/ecc: too many data blocks; stripe the segment");
  }

  const int k = static_cast<int>(dataBlocks.size());
  ValidateDimensions(k, m);

  const int blockSize = CheckedBlockSize(dataBlocks.front().size());
  for (const auto& block : dataBlocks) {
    if (block.size() != static_cast<size_t>(blockSize)) {
      throw std::invalid_argument(
          "lzp/ecc: all data blocks must have the same size");
    }
  }

  if (m == 0) {
    return dataBlocks;  // no parity, but still a k-block result
  }

  MatrixPtr matrix = MakeCauchyMatrix(k, m);

  std::vector<std::vector<uint8_t>> parity(
      static_cast<size_t>(m),
      std::vector<uint8_t>(static_cast<size_t>(blockSize)));
  std::vector<char*> dataPtrs(static_cast<size_t>(k));
  std::vector<char*> codingPtrs(static_cast<size_t>(m));
  for (int i = 0; i < k; ++i) {
    dataPtrs[static_cast<size_t>(i)] =
        const_cast<char*>(DataPtr(dataBlocks[static_cast<size_t>(i)]));
  }
  for (int i = 0; i < m; ++i) {
    codingPtrs[static_cast<size_t>(i)] = DataPtr(parity[static_cast<size_t>(i)]);
  }

  jerasure_matrix_encode(k, m, kWordBits, matrix.get(), dataPtrs.data(),
                         codingPtrs.data(), blockSize);

  std::vector<std::vector<uint8_t>> result;
  result.reserve(static_cast<size_t>(k) + static_cast<size_t>(m));
  result.insert(result.end(), dataBlocks.begin(), dataBlocks.end());
  for (auto& block : parity) {
    result.push_back(std::move(block));
  }
  return result;
}

std::vector<std::vector<uint8_t>> EccDecoder::Reconstruct(
    std::vector<std::vector<uint8_t>*> blocks, int k, int m) {
  ValidateDimensions(k, m);

  if (blocks.size() != static_cast<size_t>(k) + static_cast<size_t>(m)) {
    throw std::invalid_argument(
        "lzp/ecc: expected k+m block slots, got " +
        std::to_string(blocks.size()));
  }

  int missing = 0;
  size_t blockSize = 0;
  bool haveSize = false;
  for (const auto* block : blocks) {
    if (block == nullptr) {
      ++missing;
      continue;
    }
    if (!haveSize) {
      blockSize = block->size();
      haveSize = true;
    } else if (block->size() != blockSize) {
      throw std::invalid_argument(
          "lzp/ecc: present blocks have inconsistent sizes");
    }
  }

  if (missing > m) {
    throw std::runtime_error(
        "lzp/ecc: " + std::to_string(missing) +
        " blocks missing but m=" + std::to_string(m));
  }
  if (!haveSize) {
    throw std::runtime_error("lzp/ecc: all blocks are missing");
  }

  const int size = CheckedBlockSize(blockSize);

  if (missing == 0) {
    std::vector<std::vector<uint8_t>> result;
    result.reserve(static_cast<size_t>(k));
    for (int i = 0; i < k; ++i) {
      result.push_back(*blocks[static_cast<size_t>(i)]);
    }
    return result;
  }

  MatrixPtr matrix = MakeCauchyMatrix(k, m);

  // jerasure writes reconstructed data into data_ptrs[i]; provide scratch
  // buffers for every missing data block. Missing parity blocks also need a
  // destination because jerasure re-encodes erased coding devices.
  std::vector<std::vector<uint8_t>> scratch(
      static_cast<size_t>(k) + static_cast<size_t>(m));
  for (size_t i = 0; i < blocks.size(); ++i) {
    if (blocks[i] == nullptr) {
      scratch[i].assign(blockSize, 0);
    }
  }

  std::vector<char*> dataPtrs(static_cast<size_t>(k));
  std::vector<char*> codingPtrs(static_cast<size_t>(m));
  for (int i = 0; i < k; ++i) {
    const size_t index = static_cast<size_t>(i);
    dataPtrs[index] = blocks[index] ? DataPtr(*blocks[index])
                                    : DataPtr(scratch[index]);
  }
  for (int i = 0; i < m; ++i) {
    const size_t index = static_cast<size_t>(k) + static_cast<size_t>(i);
    codingPtrs[static_cast<size_t>(i)] =
        blocks[index] ? DataPtr(*blocks[index]) : DataPtr(scratch[index]);
  }

  // Explicit erased[] for jerasure: block indices in [0, k+m), terminated
  // by -1. Never rely on automatic detection.
  std::vector<int> erasures;
  erasures.reserve(static_cast<size_t>(missing) + 1);
  for (int i = 0; i < k + m; ++i) {
    if (blocks[static_cast<size_t>(i)] == nullptr) {
      erasures.push_back(i);
    }
  }
  erasures.push_back(-1);

  const int rc =
      jerasure_matrix_decode(k, m, kWordBits, matrix.get(), 0, erasures.data(),
                             dataPtrs.data(), codingPtrs.data(), size);
  if (rc != 0) {
    throw std::runtime_error(
        "lzp/ecc: jerasure_matrix_decode failed (rc=" + std::to_string(rc) +
        ")");
  }

  std::vector<std::vector<uint8_t>> result;
  result.reserve(static_cast<size_t>(k));
  for (int i = 0; i < k; ++i) {
    char* pointer = dataPtrs[static_cast<size_t>(i)];
    result.emplace_back(pointer, pointer + size);
  }
  return result;
}

}  // namespace lzp
