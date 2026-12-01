#include "lzp/sfx.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <vector>

#include "lzp/crc32.hpp"

namespace lzp {
namespace {

// Footer layout (little-endian):
//
//   0   Magic         u32  "SFX1"
//   4   Version       u16
//   6   Reserved      u16
//   8   PackageId     8 bytes, ASCII hex without terminator
//  16   OriginalSize  u64
//  24   NameLength    u32
//  28   OriginalName  NameLength UTF-8 bytes
//  28+N FooterSize    u32  total footer bytes including CRC
//  32+N FooterCrc32   u32  CRC of bytes [0, 32+N)
inline constexpr size_t kFixedPrefix = 28;
inline constexpr size_t kTrailingFields = 8;
inline constexpr size_t kMinFooterSize = kFixedPrefix + kTrailingFields;

void SetError(std::string* error, std::string message) {
  if (error != nullptr) {
    *error = std::move(message);
  }
}

void Put16(uint8_t* p, uint16_t value) {
  p[0] = static_cast<uint8_t>(value & 0xFFu);
  p[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
}

void Put32(uint8_t* p, uint32_t value) {
  p[0] = static_cast<uint8_t>(value & 0xFFu);
  p[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
  p[2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
  p[3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
}

void Put64(uint8_t* p, uint64_t value) {
  for (int i = 0; i < 8; ++i) {
    p[i] = static_cast<uint8_t>((value >> (8 * i)) & 0xFFu);
  }
}

uint16_t Get16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0]) |
         static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8);
}

uint32_t Get32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t Get64(const uint8_t* p) {
  uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    value |= static_cast<uint64_t>(p[i]) << (8 * i);
  }
  return value;
}

bool IsHexDigit(char value) {
  return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f') ||
         (value >= 'A' && value <= 'F');
}

bool IsValidPackageId(const std::string& package) {
  return package.size() == 8 &&
         std::all_of(package.begin(), package.end(), IsHexDigit);
}

}  // namespace

std::vector<uint8_t> SerializeSfxFooter(const SfxInfo& info) {
  if (!IsValidPackageId(info.packageId)) {
    throw std::invalid_argument(
        "ArkPack: SFX package id must be 8 hex characters");
  }
  if (info.originalName.size() > kSfxMaxNameBytes) {
    throw std::invalid_argument("ArkPack: SFX original file name is too long");
  }

  const size_t nameLength = info.originalName.size();
  const size_t footerSize = kFixedPrefix + nameLength + kTrailingFields;
  if (footerSize > kSfxMaxFooterBytes) {
    throw std::invalid_argument("ArkPack: SFX footer exceeds the size limit");
  }

  std::vector<uint8_t> footer(footerSize, 0);
  Put32(footer.data(), kSfxMagic);
  Put16(footer.data() + 4, kSfxVersion);
  Put16(footer.data() + 6, 0);
  std::memcpy(footer.data() + 8, info.packageId.data(), 8);
  Put64(footer.data() + 16, info.originalSize);
  Put32(footer.data() + 24, static_cast<uint32_t>(nameLength));
  if (nameLength > 0) {
    std::memcpy(footer.data() + kFixedPrefix, info.originalName.data(),
                nameLength);
  }
  Put32(footer.data() + kFixedPrefix + nameLength,
        static_cast<uint32_t>(footerSize));

  const uint32_t crc = Crc32(std::span<const uint8_t>(
      footer.data(), footerSize - kTrailingFields + 4));
  Put32(footer.data() + footerSize - 4, crc);
  return footer;
}

bool DeserializeSfxFooter(std::span<const uint8_t> footer, SfxInfo& out,
                          std::string* error) {
  if (footer.size() < kMinFooterSize) {
    SetError(error, "SFX footer is truncated");
    return false;
  }
  if (Get32(footer.data()) != kSfxMagic) {
    SetError(error, "SFX footer magic mismatch");
    return false;
  }
  if (Get16(footer.data() + 4) != kSfxVersion) {
    SetError(error, "unsupported SFX footer version");
    return false;
  }

  const size_t nameLength = Get32(footer.data() + 24);
  if (nameLength > kSfxMaxNameBytes) {
    SetError(error, "SFX footer name length is out of range");
    return false;
  }
  const size_t expectedSize = kFixedPrefix + nameLength + kTrailingFields;
  if (footer.size() != expectedSize) {
    SetError(error, "SFX footer length mismatch");
    return false;
  }
  if (Get32(footer.data() + kFixedPrefix + nameLength) != expectedSize) {
    SetError(error, "SFX footer size field mismatch");
    return false;
  }

  const uint32_t storedCrc = Get32(footer.data() + footer.size() - 4);
  const uint32_t actualCrc =
      Crc32(footer.first(footer.size() - 4));
  if (storedCrc != actualCrc) {
    SetError(error, "SFX footer CRC mismatch");
    return false;
  }

  std::string package(reinterpret_cast<const char*>(footer.data() + 8), 8);
  if (!IsValidPackageId(package)) {
    SetError(error, "SFX footer package id is invalid");
    return false;
  }

  out.packageId = std::move(package);
  out.originalSize = Get64(footer.data() + 16);
  out.originalName.assign(
      reinterpret_cast<const char*>(footer.data() + kFixedPrefix), nameLength);
  return true;
}

bool ReadSfxFooterFile(const std::filesystem::path& executable, SfxInfo& out,
                       std::string* error) {
  std::error_code ec;
  const auto fileSize = std::filesystem::file_size(executable, ec);
  if (ec) {
    SetError(error, "cannot stat executable: " + executable.string() + ": " +
                        ec.message());
    return false;
  }
  if (fileSize < kMinFooterSize) {
    SetError(error, "executable is too small to contain an SFX footer");
    return false;
  }

  std::ifstream file(executable, std::ios::binary);
  if (!file) {
    SetError(error, "cannot open executable for reading: " +
                        executable.string());
    return false;
  }

  std::array<uint8_t, kTrailingFields> tail{};
  file.seekg(static_cast<std::streamoff>(fileSize - kTrailingFields),
             std::ios::beg);
  file.read(reinterpret_cast<char*>(tail.data()),
            static_cast<std::streamsize>(tail.size()));
  if (file.gcount() != static_cast<std::streamsize>(tail.size())) {
    SetError(error, "short read while locating the SFX footer");
    return false;
  }

  const uint32_t footerSize = Get32(tail.data());
  if (footerSize < kMinFooterSize || footerSize > kSfxMaxFooterBytes ||
      footerSize > fileSize) {
    SetError(error, "SFX footer size is out of range");
    return false;
  }

  file.seekg(static_cast<std::streamoff>(fileSize - footerSize),
             std::ios::beg);
  std::vector<uint8_t> footer(footerSize);
  file.read(reinterpret_cast<char*>(footer.data()),
            static_cast<std::streamsize>(footer.size()));
  if (file.gcount() != static_cast<std::streamsize>(footer.size())) {
    SetError(error, "short read while reading the SFX footer");
    return false;
  }

  return DeserializeSfxFooter(footer, out, error);
}

bool AppendSfxFooter(const std::filesystem::path& templateExe,
                     const std::filesystem::path& outputExe,
                     const SfxInfo& info, std::string* error) {
  std::error_code ec;
  if (std::filesystem::exists(outputExe, ec) &&
      std::filesystem::equivalent(templateExe, outputExe, ec) && !ec) {
    SetError(error, "SFX output must differ from the template executable");
    return false;
  }

  std::vector<uint8_t> footer;
  try {
    footer = SerializeSfxFooter(info);
  } catch (const std::exception& exception) {
    SetError(error, exception.what());
    return false;
  }

  std::ifstream input(templateExe, std::ios::binary);
  if (!input) {
    SetError(error, "cannot open SFX template: " + templateExe.string());
    return false;
  }
  std::ofstream output(outputExe, std::ios::binary | std::ios::trunc);
  if (!output) {
    SetError(error, "cannot create SFX output: " + outputExe.string());
    return false;
  }

  std::vector<char> buffer(1u << 20);
  while (input) {
    input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const auto count = input.gcount();
    if (count > 0) {
      output.write(buffer.data(), count);
    }
  }
  if (input.bad()) {
    SetError(error, "failed while reading SFX template");
    return false;
  }

  output.write(reinterpret_cast<const char*>(footer.data()),
               static_cast<std::streamsize>(footer.size()));
  output.close();
  if (!output) {
    SetError(error, "failed while writing SFX output");
    return false;
  }
  return true;
}

}  // namespace lzp
