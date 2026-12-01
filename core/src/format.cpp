#include "lzp/format.hpp"

#include <bit>
#include <cstdio>
#include <cstring>
#include <type_traits>
#include <utility>

#include "lzp/crc32.hpp"

namespace lzp {
namespace {

// Explicit little-endian encoding. Field values are memcpy'd in and out so
// that neither struct padding nor unaligned access can affect the wire format.

template <typename T>
constexpr T ByteSwap(T value) {
  static_assert(std::is_unsigned_v<T>);
  if constexpr (sizeof(T) == 2) {
    return static_cast<T>((value >> 8) | (value << 8));
  } else if constexpr (sizeof(T) == 4) {
    return static_cast<T>(((value & 0x000000FFu) << 24) |
                          ((value & 0x0000FF00u) << 8) |
                          ((value & 0x00FF0000u) >> 8) |
                          ((value & 0xFF000000u) >> 24));
  } else {
    static_assert(sizeof(T) == 8);
    return static_cast<T>(((value & 0x00000000000000FFull) << 56) |
                          ((value & 0x000000000000FF00ull) << 40) |
                          ((value & 0x0000000000FF0000ull) << 24) |
                          ((value & 0x00000000FF000000ull) << 8) |
                          ((value & 0x000000FF00000000ull) >> 8) |
                          ((value & 0x0000FF0000000000ull) >> 24) |
                          ((value & 0x00FF000000000000ull) >> 40) |
                          ((value & 0xFF00000000000000ull) >> 56));
  }
}

template <typename T>
void WriteLE(uint8_t*& cursor, T value) {
  static_assert(std::is_unsigned_v<T>);
  if constexpr (std::endian::native == std::endian::big) {
    value = ByteSwap(value);
  }
  std::memcpy(cursor, &value, sizeof(T));
  cursor += sizeof(T);
}

template <typename T>
T ReadLE(const uint8_t*& cursor) {
  static_assert(std::is_unsigned_v<T>);
  T value{};
  std::memcpy(&value, cursor, sizeof(T));
  cursor += sizeof(T);
  if constexpr (std::endian::native == std::endian::big) {
    value = ByteSwap(value);
  }
  return value;
}

void SetError(std::string* error, std::string message) {
  if (error != nullptr) {
    *error = std::move(message);
  }
}

// Serializes every field except HeaderCrc32's value (written as zero).
std::array<uint8_t, kHeaderSize> SerializeFields(const LzpShardHeader& h) {
  std::array<uint8_t, kHeaderSize> bytes{};
  uint8_t* cursor = bytes.data();

  WriteLE<uint32_t>(cursor, h.Magic);
  WriteLE<uint16_t>(cursor, h.Version);
  *cursor++ = h.SegmentIndex;
  *cursor++ = h.SegmentCount;
  WriteLE<uint32_t>(cursor, h.BlockIndex);
  WriteLE<uint16_t>(cursor, h.K);
  WriteLE<uint16_t>(cursor, h.M);
  *cursor++ = h.IsParity;
  *cursor++ = h.CompressionAlgo;
  WriteLE<uint16_t>(cursor, h.Reserved0);
  WriteLE<uint32_t>(cursor, h.Reserved1);
  WriteLE<uint64_t>(cursor, h.OriginalSize);
  WriteLE<uint32_t>(cursor, h.SegmentRawSize);
  WriteLE<uint32_t>(cursor, h.PayloadSize);
  WriteLE<uint32_t>(cursor, 0u);  // HeaderCrc32 placeholder
  WriteLE<uint32_t>(cursor, h.Reserved2);

  return bytes;
}

void AppendPadded(std::string& out, uint32_t value) {
  char buffer[16];
  const int written = std::snprintf(buffer, sizeof(buffer), "%04u",
                                    static_cast<unsigned>(value));
  if (written > 0) {
    out.append(buffer, static_cast<size_t>(written));
  }
}

}  // namespace

std::array<uint8_t, kHeaderSize> SerializeHeader(
    const LzpShardHeader& header) {
  auto bytes = SerializeFields(header);
  uint8_t* crc_location = bytes.data() + 40;
  WriteLE<uint32_t>(crc_location, ComputeHeaderCrc(header));
  return bytes;
}

bool DeserializeHeader(std::span<const uint8_t> bytes, LzpShardHeader& out,
                       std::string* error) {
  if (bytes.size() < kHeaderSize) {
    SetError(error, "shard header truncated: need 48 bytes, got " +
                        std::to_string(bytes.size()));
    return false;
  }

  const uint8_t* cursor = bytes.data();
  LzpShardHeader h;
  h.Magic = ReadLE<uint32_t>(cursor);
  h.Version = ReadLE<uint16_t>(cursor);
  h.SegmentIndex = *cursor++;
  h.SegmentCount = *cursor++;
  h.BlockIndex = ReadLE<uint32_t>(cursor);
  h.K = ReadLE<uint16_t>(cursor);
  h.M = ReadLE<uint16_t>(cursor);
  h.IsParity = *cursor++;
  h.CompressionAlgo = *cursor++;
  h.Reserved0 = ReadLE<uint16_t>(cursor);
  h.Reserved1 = ReadLE<uint32_t>(cursor);
  h.OriginalSize = ReadLE<uint64_t>(cursor);
  h.SegmentRawSize = ReadLE<uint32_t>(cursor);
  h.PayloadSize = ReadLE<uint32_t>(cursor);
  h.HeaderCrc32 = ReadLE<uint32_t>(cursor);
  h.Reserved2 = ReadLE<uint32_t>(cursor);

  out = h;

  const uint32_t actual = Crc32(bytes.subspan(0, 40));
  if (actual != h.HeaderCrc32) {
    char message[96];
    std::snprintf(message, sizeof(message),
                  "header crc mismatch: stored 0x%08X, computed 0x%08X",
                  h.HeaderCrc32, actual);
    SetError(error, message);
    return false;
  }
  return true;
}

uint32_t ComputeHeaderCrc(const LzpShardHeader& header) {
  const auto bytes = SerializeFields(header);
  return Crc32(std::span<const uint8_t>(bytes.data(), 40));
}

bool ValidateHeader(const LzpShardHeader& h, std::string* error) {
  if (h.Magic != kMagic) {
    SetError(error, "bad magic (not an ArkPack shard)");
    return false;
  }
  if (h.Version != kFormatVersion) {
    SetError(error, "unsupported format version " +
                        std::to_string(h.Version) + " (expected " +
                        std::to_string(kFormatVersion) + ")");
    return false;
  }
  if (h.SegmentCount == 0) {
    SetError(error, "segment count is zero");
    return false;
  }
  if (h.SegmentIndex >= h.SegmentCount) {
    SetError(error, "segment index " + std::to_string(h.SegmentIndex) +
                        " out of range (count " +
                        std::to_string(h.SegmentCount) + ")");
    return false;
  }
  if (h.K == 0) {
    SetError(error, "K must be >= 1");
    return false;
  }
  if (static_cast<unsigned>(h.K) + static_cast<unsigned>(h.M) > kMaxRsTotal) {
    SetError(error, "K + M exceeds 255");
    return false;
  }
  if (h.IsParity > 1) {
    SetError(error, "IsParity must be 0 or 1");
    return false;
  }
  if (h.CompressionAlgo > static_cast<uint8_t>(CompressionAlgo::Zstd)) {
    SetError(error, "unknown compression algorithm " +
                        std::to_string(h.CompressionAlgo));
    return false;
  }

  const uint32_t total_blocks = static_cast<uint32_t>(h.K) + h.M;
  const uint32_t local = h.BlockIndex % total_blocks;
  if (h.IsParity == 0 && local >= h.K) {
    SetError(error, "data block index " + std::to_string(h.BlockIndex) +
                        " maps to a parity slot");
    return false;
  }
  if (h.IsParity == 1 && (h.M == 0 || local < h.K)) {
    SetError(error, "parity block index " + std::to_string(h.BlockIndex) +
                        " maps to a data slot");
    return false;
  }
  return true;
}

std::string MakePackageId(std::string_view original_name,
                          uint64_t original_size, uint64_t timestamp) {
  uint32_t hash = 2166136261u;  // FNV-1a 32-bit
  const auto mix = [&hash](const void* data, size_t size) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) {
      hash ^= bytes[i];
      hash *= 16777619u;
    }
  };

  mix(original_name.data(), original_name.size());

  std::array<uint8_t, 8> buffer{};
  uint8_t* cursor = buffer.data();
  WriteLE<uint64_t>(cursor, original_size);
  mix(buffer.data(), buffer.size());

  cursor = buffer.data();
  WriteLE<uint64_t>(cursor, timestamp);
  mix(buffer.data(), buffer.size());

  char text[9];
  std::snprintf(text, sizeof(text), "%08x", hash);
  return std::string(text);
}

std::string ShardFileName(std::string_view package_id, uint8_t segment_index,
                          uint32_t block_index, std::string_view extension) {
  std::string extension_text(extension);
  if (!extension_text.empty() && extension_text.front() == '.') {
    extension_text.erase(extension_text.begin());
  }

  std::string name;
  name.reserve(package_id.size() + 2 + 4 + 1 + 4 + 1 + extension_text.size());
  name.append(package_id);
  name.push_back('_');
  AppendPadded(name, segment_index);
  name.push_back('_');
  AppendPadded(name, block_index);
  name.push_back('.');
  name.append(extension_text);
  return name;
}

}  // namespace lzp
