#pragma once

#include <filesystem>
#include <functional>
#include <string>

namespace lzp {

struct DecodeOptions {
  std::filesystem::path outPath;
  // When empty the package with the most shards is decoded. A self-extracting
  // executable sets this so it always restores its own payload.
  std::string packageId;
};

struct DecodeReport {
  int totalShards = 0;
  int corruptShards = 0;
  int repairedSegments = 0;
  int failedSegments = 0;
};

// Scans `shardDir`, groups shards by PackageId, verifies header and payload
// CRCs, reconstructs damaged segments with Cauchy RS and writes the restored
// file to `opt.outPath`. If any segment cannot be recovered the partial output
// is removed and `failedSegments` is non-zero.
DecodeReport Decode(const std::filesystem::path& shardDir,
                    const DecodeOptions& opt,
                    std::function<void(float progress, std::string stage)> onProgress);

}  // namespace lzp
