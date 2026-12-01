#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>

namespace lzp {

inline constexpr uint32_t kMagic = 0x31505A4Cu;  // "LZP1" stored little-endian
inline constexpr uint16_t kFormatVersion = 1;

// On-disk header is a fixed 48 bytes. The first 40 bytes are covered by
// HeaderCrc32; the trailing 4 bytes are reserved and must be zero.
inline constexpr size_t kHeaderSize = 48;
inline constexpr size_t kTrailerSize = 4;

// Segment index/count are 8-bit: a package may hold at most 255 segments.
inline constexpr uint8_t kMaxSegments = 255;
// RS limit: K + M <= 255 over GF(256).
inline constexpr unsigned kMaxRsTotal = 255;

inline constexpr uint32_t kCloudMaxFileSize = 100u * 1024u * 1024u;
inline constexpr uint32_t kMaxShardPayload =
    kCloudMaxFileSize - static_cast<uint32_t>(kHeaderSize + kTrailerSize);

enum class CompressionAlgo : uint8_t {
  Store = 0,
  Zstd = 1,
};

// Wire layout (little-endian, field offsets are asserted below):
//
//   0  Magic            u32
//   4  Version          u16
//   6  SegmentIndex     u8
//   7  SegmentCount     u8
//   8  BlockIndex       u32   stripe*(K+M) + local, where local data is
//                              [0, K) and parity is [K, K+M)
//  12  K                u16
//  14  M                u16
//  16  IsParity         u8    0 = data, 1 = parity
//  17  CompressionAlgo  u8    0 = store, 1 = zstd
//  18  Reserved0        u16
//  20  Reserved1        u32   compressed segment size (pipeline encodes it)
//  24  OriginalSize     u64   total uncompressed size of the original file
//  32  SegmentRawSize   u32   uncompressed size of this segment
//  36  PayloadSize      u32   payload bytes in this shard
//  40  HeaderCrc32      u32   CRC of bytes [0, 40)
//  44  Reserved2        u32
struct LzpShardHeader {
  uint32_t Magic = kMagic;
  uint16_t Version = kFormatVersion;
  uint8_t SegmentIndex = 0;
  uint8_t SegmentCount = 0;
  uint32_t BlockIndex = 0;
  uint16_t K = 0;
  uint16_t M = 0;
  uint8_t IsParity = 0;
  uint8_t CompressionAlgo = 0;
  uint16_t Reserved0 = 0;
  uint32_t Reserved1 = 0;
  uint64_t OriginalSize = 0;
  uint32_t SegmentRawSize = 0;
  uint32_t PayloadSize = 0;
  uint32_t HeaderCrc32 = 0;
  uint32_t Reserved2 = 0;
};

static_assert(std::is_standard_layout_v<LzpShardHeader>);
static_assert(std::is_trivially_copyable_v<LzpShardHeader>);
static_assert(sizeof(LzpShardHeader) == kHeaderSize);
static_assert(offsetof(LzpShardHeader, Magic) == 0);
static_assert(offsetof(LzpShardHeader, Version) == 4);
static_assert(offsetof(LzpShardHeader, SegmentIndex) == 6);
static_assert(offsetof(LzpShardHeader, SegmentCount) == 7);
static_assert(offsetof(LzpShardHeader, BlockIndex) == 8);
static_assert(offsetof(LzpShardHeader, K) == 12);
static_assert(offsetof(LzpShardHeader, M) == 14);
static_assert(offsetof(LzpShardHeader, IsParity) == 16);
static_assert(offsetof(LzpShardHeader, CompressionAlgo) == 17);
static_assert(offsetof(LzpShardHeader, Reserved1) == 20);
static_assert(offsetof(LzpShardHeader, OriginalSize) == 24);
static_assert(offsetof(LzpShardHeader, SegmentRawSize) == 32);
static_assert(offsetof(LzpShardHeader, PayloadSize) == 36);
static_assert(offsetof(LzpShardHeader, HeaderCrc32) == 40);
static_assert(offsetof(LzpShardHeader, Reserved2) == 44);

// Serializes with a freshly computed HeaderCrc32.
std::array<uint8_t, kHeaderSize> SerializeHeader(const LzpShardHeader& header);

// Parses a header. On a CRC mismatch the parsed fields are still written to
// `out` (so callers can inspect a damaged shard) and false is returned.
bool DeserializeHeader(std::span<const uint8_t> bytes, LzpShardHeader& out,
                       std::string* error = nullptr);

uint32_t ComputeHeaderCrc(const LzpShardHeader& header);

// Structural validation only (magic, version, segment/block ranges, K+M).
bool ValidateHeader(const LzpShardHeader& header, std::string* error = nullptr);

std::string MakePackageId(std::string_view original_name, uint64_t original_size,
                          uint64_t timestamp);

// {package}_{seg:04d}_{block:04d}.{ext}
std::string ShardFileName(std::string_view package_id, uint8_t segment_index,
                          uint32_t block_index,
                          std::string_view extension = "dat");

}  // namespace lzp
