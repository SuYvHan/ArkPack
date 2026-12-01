#pragma once

#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include "lzp/format.hpp"

namespace lzp {

struct ShardFile {
  LzpShardHeader header;
  std::vector<uint8_t> payload;
};

// Writes Header | Payload | PayloadCrc32. PayloadSize and HeaderCrc32 are
// filled in automatically. Payload must fit the 100 MB cloud limit.
bool WriteShardFile(const std::filesystem::path& path,
                    const LzpShardHeader& header,
                    std::span<const uint8_t> payload,
                    std::string* error = nullptr);

// Reads and validates a shard: header CRC, structure, file size, payload CRC.
// Any failure (including CRC mismatch) is reported as corruption.
bool ReadShardFile(const std::filesystem::path& path, ShardFile& out,
                   std::string* error = nullptr);

}  // namespace lzp
