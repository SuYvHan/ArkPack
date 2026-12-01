#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <string>

namespace lzp {

struct EncodeOptions {
  int zstdLevel = 15;
  int segmentSizeMB = 64;  // raw bytes per segment
  int k = 8;
  int m = 2;
  int shardTargetMB = 90;  // hard upper bound for each shard file
  std::string fakeExtension = ".zip";
  int compressWorkers = 0;  // 0 = automatic (hardware concurrency)
  // Optional cooperative cancellation flag. When it becomes true the pipeline
  // stops between segment/stripe/shard steps and Encode throws
  // std::runtime_error("ArkPack: encode cancelled").
  std::atomic<bool>* cancelFlag = nullptr;
};

// Three-stage pipeline: compress segments -> Cauchy RS encode -> write shards.
// Throws std::exception on I/O or codec failure.
void Encode(const std::filesystem::path& src,
            const std::filesystem::path& outDir,
            const EncodeOptions& opt,
            std::function<void(float progress, std::string stage)> onProgress);

}  // namespace lzp
