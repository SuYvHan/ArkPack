#include "lzp/shard_io.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <ios>
#include <system_error>
#include <utility>

#include "lzp/crc32.hpp"

namespace lzp {
namespace {

void SetError(std::string* error, std::string message) {
  if (error != nullptr) {
    *error = std::move(message);
  }
}

void Put32LE(uint8_t* p, uint32_t value) {
  p[0] = static_cast<uint8_t>(value & 0xFFu);
  p[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
  p[2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
  p[3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
}

uint32_t Get32LE(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

}  // namespace

bool WriteShardFile(const std::filesystem::path& path,
                    const LzpShardHeader& header,
                    std::span<const uint8_t> payload, std::string* error) {
  if (payload.size() > kMaxShardPayload) {
    SetError(error, "payload exceeds the 100 MB shard limit: " +
                        std::to_string(payload.size()) + " bytes");
    return false;
  }

  LzpShardHeader final_header = header;
  final_header.PayloadSize = static_cast<uint32_t>(payload.size());

  std::string reason;
  if (!ValidateHeader(final_header, &reason)) {
    SetError(error, "invalid shard header: " + reason);
    return false;
  }

  const auto header_bytes = SerializeHeader(final_header);
  const uint32_t payload_crc = Crc32(payload);
  uint8_t trailer[kTrailerSize];
  Put32LE(trailer, payload_crc);

  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file) {
    SetError(error, "cannot open shard for writing: " + path.string());
    return false;
  }

  file.write(reinterpret_cast<const char*>(header_bytes.data()),
             static_cast<std::streamsize>(header_bytes.size()));
  if (!payload.empty()) {
    file.write(reinterpret_cast<const char*>(payload.data()),
               static_cast<std::streamsize>(payload.size()));
  }
  file.write(reinterpret_cast<const char*>(trailer),
             static_cast<std::streamsize>(sizeof(trailer)));

  if (!file) {
    SetError(error, "failed while writing shard: " + path.string());
    return false;
  }
  return true;
}

bool ReadShardFile(const std::filesystem::path& path, ShardFile& out,
                   std::string* error) {
  std::error_code ec;
  const auto file_size = std::filesystem::file_size(path, ec);
  if (ec) {
    SetError(error, "cannot stat shard: " + path.string() + ": " + ec.message());
    return false;
  }
  if (file_size < kHeaderSize + kTrailerSize) {
    SetError(error, "shard too small: " + path.string());
    return false;
  }

  std::ifstream file(path, std::ios::binary);
  if (!file) {
    SetError(error, "cannot open shard: " + path.string());
    return false;
  }

  std::array<uint8_t, kHeaderSize> header_bytes{};
  file.read(reinterpret_cast<char*>(header_bytes.data()),
            static_cast<std::streamsize>(header_bytes.size()));
  if (file.gcount() != static_cast<std::streamsize>(header_bytes.size())) {
    SetError(error, "short read on shard header: " + path.string());
    return false;
  }

  ShardFile parsed;
  std::string reason;
  if (!DeserializeHeader(header_bytes, parsed.header, &reason)) {
    SetError(error, path.string() + ": " + reason);
    return false;
  }
  if (!ValidateHeader(parsed.header, &reason)) {
    SetError(error, path.string() + ": " + reason);
    return false;
  }
  if (parsed.header.PayloadSize > kMaxShardPayload) {
    SetError(error, path.string() + ": payload size out of range");
    return false;
  }

  const uint64_t expected_size = static_cast<uint64_t>(kHeaderSize) +
                                 parsed.header.PayloadSize + kTrailerSize;
  if (file_size != expected_size) {
    SetError(error, path.string() + ": file size mismatch (expected " +
                        std::to_string(expected_size) + ", got " +
                        std::to_string(file_size) + ")");
    return false;
  }

  parsed.payload.resize(parsed.header.PayloadSize);
  if (!parsed.payload.empty()) {
    file.read(reinterpret_cast<char*>(parsed.payload.data()),
              static_cast<std::streamsize>(parsed.payload.size()));
    if (file.gcount() !=
        static_cast<std::streamsize>(parsed.payload.size())) {
      SetError(error, "short read on shard payload: " + path.string());
      return false;
    }
  }

  uint8_t trailer[kTrailerSize];
  file.read(reinterpret_cast<char*>(trailer),
            static_cast<std::streamsize>(sizeof(trailer)));
  if (file.gcount() != static_cast<std::streamsize>(sizeof(trailer))) {
    SetError(error, "short read on shard trailer: " + path.string());
    return false;
  }

  const uint32_t stored_crc = Get32LE(trailer);
  const uint32_t actual_crc = Crc32(parsed.payload);
  if (stored_crc != actual_crc) {
    char message[96];
    std::snprintf(message, sizeof(message),
                  ": payload crc mismatch (stored 0x%08X, computed 0x%08X)",
                  stored_crc, actual_crc);
    SetError(error, path.string() + message);
    return false;
  }

  out = std::move(parsed);
  return true;
}

}  // namespace lzp
