#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace lzp {

// A self-extracting executable is a copy of the SFX binary with a footer
// appended after the last section. The footer is located from the end of the
// file, so appending it never disturbs the executable image.
inline constexpr uint32_t kSfxMagic = 0x31584653u;  // "SFX1" little-endian
inline constexpr uint16_t kSfxVersion = 1;
inline constexpr uint32_t kSfxMaxNameBytes = 4096;
inline constexpr uint32_t kSfxMaxFooterBytes = 64 * 1024;

struct SfxInfo {
  std::string packageId;  // exactly 8 lowercase/uppercase hex characters
  uint64_t originalSize = 0;
  std::string originalName;  // UTF-8 base name of the restored file
};

// Builds the footer bytes, including the trailing CRC-32. Throws
// std::invalid_argument when the package id or file name is malformed.
std::vector<uint8_t> SerializeSfxFooter(const SfxInfo& info);

// Parses a complete footer (magic .. crc). Returns false on a bad magic,
// version, length or CRC mismatch.
bool DeserializeSfxFooter(std::span<const uint8_t> footer, SfxInfo& out,
                          std::string* error = nullptr);

// Reads the footer appended to `executable`. Returns false and fills `error`
// when the file is too small or the footer is missing/corrupted.
bool ReadSfxFooterFile(const std::filesystem::path& executable, SfxInfo& out,
                       std::string* error = nullptr);

// Copies `templateExe` to `outputExe` and appends the footer. The output must
// differ from the template.
bool AppendSfxFooter(const std::filesystem::path& templateExe,
                     const std::filesystem::path& outputExe,
                     const SfxInfo& info, std::string* error = nullptr);

}  // namespace lzp
