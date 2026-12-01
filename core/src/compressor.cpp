#include "lzp/compressor.hpp"

#include <zstd.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <string_view>

namespace lzp {
namespace {

bool HasPrefix(std::span<const uint8_t> data,
               std::initializer_list<uint8_t> prefix) {
  if (data.size() < prefix.size()) {
    return false;
  }
  size_t index = 0;
  for (const uint8_t byte : prefix) {
    if (data[index++] != byte) {
      return false;
    }
  }
  return true;
}

bool HasAsciiAt(std::span<const uint8_t> data, size_t offset,
                std::string_view text) {
  if (data.size() < offset + text.size()) {
    return false;
  }
  return std::memcmp(data.data() + offset, text.data(), text.size()) == 0;
}

void ReportZstdError(const char* operation, size_t code) {
  std::fprintf(stderr, "ArkPack: %s failed: %s\n", operation,
               ZSTD_getErrorName(code));
}

struct CCtxDeleter {
  void operator()(ZSTD_CCtx* context) const noexcept { ZSTD_freeCCtx(context); }
};

bool SetZstdParam(ZSTD_CCtx* context, ZSTD_cParameter parameter, int value) {
  const size_t code = ZSTD_CCtx_setParameter(context, parameter, value);
  if (ZSTD_isError(code)) {
    ReportZstdError("ZSTD_CCtx_setParameter", code);
    return false;
  }
  return true;
}

}  // namespace

double EstimateEntropyBitsPerByte(std::span<const uint8_t> sample) {
  if (sample.empty()) {
    return 0.0;
  }

  constexpr size_t kMaxSamples = 256u * 1024u;
  std::array<uint64_t, 256> histogram{};
  size_t samples = 0;

  if (sample.size() <= kMaxSamples) {
    for (const uint8_t byte : sample) {
      ++histogram[byte];
    }
    samples = sample.size();
  } else {
    const size_t stride = sample.size() / kMaxSamples;
    for (size_t i = 0; i < sample.size() && samples < kMaxSamples; i += stride) {
      ++histogram[sample[i]];
      ++samples;
    }
  }

  if (samples == 0) {
    return 0.0;
  }

  double entropy = 0.0;
  for (const uint64_t count : histogram) {
    if (count == 0) {
      continue;
    }
    const double p = static_cast<double>(count) / static_cast<double>(samples);
    entropy -= p * std::log2(p);
  }
  return entropy;
}

bool Compressor::ShouldSkipCompression(std::span<const uint8_t> sample) {
  if (sample.size() < 4) {
    return false;
  }

  if (HasPrefix(sample, {0xFF, 0xD8, 0xFF})) {  // JPEG
    return true;
  }
  if (HasPrefix(sample, {0x89, 0x50, 0x4E, 0x47})) {  // PNG
    return true;
  }
  if (HasPrefix(sample, {0x50, 0x4B, 0x03, 0x04}) ||  // ZIP
      HasPrefix(sample, {0x50, 0x4B, 0x05, 0x06}) ||
      HasPrefix(sample, {0x50, 0x4B, 0x07, 0x08})) {
    return true;
  }
  if (HasAsciiAt(sample, 4, "ftyp")) {  // MP4 / MOV
    return true;
  }
  if (HasPrefix(sample, {0x37, 0x7A, 0xBC, 0xAF, 0x27, 0x1C})) {  // 7z
    return true;
  }

  // Additional formats that are already compressed.
  if (HasPrefix(sample, {0x1F, 0x8B})) {                          // gzip
    return true;
  }
  if (HasPrefix(sample, {0xFD, 0x37, 0x7A, 0x58, 0x5A, 0x00})) {  // xz
    return true;
  }
  if (HasPrefix(sample, {0x42, 0x5A, 0x68})) {                    // bzip2
    return true;
  }
  if (HasPrefix(sample, {0x52, 0x61, 0x72, 0x21, 0x1A, 0x07})) {  // rar
    return true;
  }
  if (HasPrefix(sample, {0x1A, 0x45, 0xDF, 0xA3})) {              // mkv/webm
    return true;
  }
  if (HasPrefix(sample, {0x66, 0x4C, 0x61, 0x43})) {              // flac
    return true;
  }
  if (HasPrefix(sample, {0x28, 0xB5, 0x2F, 0xFD})) {              // zstd
    return true;
  }

  if (sample.size() >= 64u * 1024u &&
      EstimateEntropyBitsPerByte(sample) >= 7.90) {
    return true;
  }
  return false;
}

std::vector<uint8_t> Compressor::Compress(std::span<const uint8_t> input,
                                          int level, int nbWorkers) {
  if (input.empty()) {
    return {};
  }

  std::unique_ptr<ZSTD_CCtx, CCtxDeleter> context(ZSTD_createCCtx());
  if (!context) {
    std::fprintf(stderr, "ArkPack: ZSTD_createCCtx failed\n");
    return {};
  }

  if (!SetZstdParam(context.get(), ZSTD_c_compressionLevel, level) ||
      !SetZstdParam(context.get(), ZSTD_c_contentSizeFlag, 1) ||
      !SetZstdParam(context.get(), ZSTD_c_checksumFlag, 0)) {
    return {};
  }

  if (nbWorkers > 1) {
    const size_t code =
        ZSTD_CCtx_setParameter(context.get(), ZSTD_c_nbWorkers, nbWorkers);
    if (ZSTD_isError(code)) {
      // Some zstd builds (e.g. distro packages) omit multithread support.
      // Degrade to single-threaded compression instead of failing outright.
      static std::once_flag warn_once;
      std::call_once(warn_once, [code, nbWorkers] {
        std::fprintf(stderr,
                     "ArkPack: zstd multithreading unavailable (%s); "
                     "nbWorkers=%d ignored\n",
                     ZSTD_getErrorName(code), nbWorkers);
      });
    }
  }

  std::vector<uint8_t> output(ZSTD_compressBound(input.size()));
  const size_t produced =
      ZSTD_compress2(context.get(), output.data(), output.size(), input.data(),
                     input.size());
  if (ZSTD_isError(produced)) {
    ReportZstdError("ZSTD_compress2", produced);
    return {};
  }

  output.resize(produced);
  return output;
}

std::vector<uint8_t> Compressor::Decompress(std::span<const uint8_t> input,
                                            size_t rawSize) {
  if (input.empty()) {
    std::fprintf(stderr, "ArkPack: ZSTD_decompress failed: empty input\n");
    return {};
  }

  // A one-byte scratch buffer keeps ZSTD_decompress happy for rawSize == 0.
  std::vector<uint8_t> output(std::max<size_t>(rawSize, 1));
  const size_t produced = ZSTD_decompress(output.data(), output.size(),
                                          input.data(), input.size());
  if (ZSTD_isError(produced)) {
    ReportZstdError("ZSTD_decompress", produced);
    return {};
  }
  if (produced != rawSize) {
    std::fprintf(stderr,
                 "ArkPack: ZSTD_decompress size mismatch: expected %zu, got %zu\n",
                 rawSize, produced);
    return {};
  }

  output.resize(produced);
  return output;
}

}  // namespace lzp
