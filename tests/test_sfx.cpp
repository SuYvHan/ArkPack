#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "lzp/crc32.hpp"
#include "lzp/decoder.hpp"
#include "lzp/encoder.hpp"
#include "lzp/sfx.hpp"

#ifndef _WIN32
#include <sys/wait.h>
#endif

namespace {

std::atomic<int> g_checks{0};
std::atomic<int> g_failures{0};

void Check(bool condition, const char* expression, const char* file, int line) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expression);
  }
}

#define CHECK(condition) \
  Check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

class TempDir {
 public:
  TempDir() {
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    path_ = std::filesystem::temp_directory_path() /
            ("arkpack_sfx_" + std::to_string(stamp));
    std::filesystem::create_directories(path_);
  }
  ~TempDir() {
    std::error_code error;
    std::filesystem::remove_all(path_, error);
  }
  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

uint32_t NextRandom(uint32_t& state) {
  state ^= state << 13;
  state ^= state >> 17;
  state ^= state << 5;
  return state;
}

void GenerateSource(const std::filesystem::path& path, uint64_t totalSize) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) {
    throw std::runtime_error("cannot create test source");
  }
  constexpr size_t kChunk = 1u << 20;
  const std::string text =
      "ArkPack self extracting archive: compress, cauchy reed solomon, shard. ";
  std::vector<uint8_t> buffer(kChunk);
  uint32_t state = 0x5EEDu;
  uint64_t written = 0;
  size_t chunkIndex = 0;
  while (written < totalSize) {
    const size_t count = static_cast<size_t>(
        std::min<uint64_t>(kChunk, totalSize - written));
    if (chunkIndex % 2 == 0) {
      for (size_t i = 0; i < count; ++i) {
        buffer[i] = static_cast<uint8_t>(text[(i + written) % text.size()]);
      }
    } else {
      for (size_t i = 0; i < count; ++i) {
        buffer[i] = static_cast<uint8_t>(NextRandom(state) & 0xFFu);
      }
    }
    output.write(reinterpret_cast<const char*>(buffer.data()),
                 static_cast<std::streamsize>(count));
    written += count;
    ++chunkIndex;
  }
  output.close();
  if (!output) {
    throw std::runtime_error("failed to write test source");
  }
}

uint32_t FileCrc(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    throw std::runtime_error("cannot open for crc: " + path.string());
  }
  lzp::Crc32Stream stream;
  std::vector<uint8_t> buffer(1u << 20);
  while (input) {
    input.read(reinterpret_cast<char*>(buffer.data()),
               static_cast<std::streamsize>(buffer.size()));
    const auto count = input.gcount();
    if (count > 0) {
      stream.Update(std::span<const uint8_t>(
          buffer.data(), static_cast<size_t>(count)));
    }
  }
  return stream.Finish();
}

std::vector<std::filesystem::path> ListShards(
    const std::filesystem::path& dir) {
  std::vector<std::filesystem::path> files;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    if (entry.is_regular_file() && entry.path().extension() == ".zip") {
      files.push_back(entry.path());
    }
  }
  std::sort(files.begin(), files.end());
  return files;
}

std::string PackageIdFromShard(const std::filesystem::path& shard) {
  const std::string name = shard.filename().string();
  const size_t underscore = name.find('_');
  if (underscore == std::string::npos || underscore != 8) {
    return {};
  }
  return name.substr(0, underscore);
}

std::string Quote(const std::filesystem::path& path) {
  return "\"" + path.string() + "\"";
}

int RunCommand(const std::string& command) {
  const int status = std::system(command.c_str());
#ifdef _WIN32
  return status;
#else
  if (status == -1) {
    return -1;
  }
  if (WIFEXITED(status)) {
    return WEXITSTATUS(status);
  }
  return 128;
#endif
}

void FlipLastByte(const std::filesystem::path& path) {
  const auto size = std::filesystem::file_size(path);
  if (size == 0) {
    throw std::runtime_error("cannot corrupt empty file");
  }
  std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
  if (!file) {
    throw std::runtime_error("cannot open for corruption");
  }
  char byte = 0;
  file.seekg(static_cast<std::streamoff>(size - 1));
  file.get(byte);
  byte = static_cast<char>(byte ^ 0x5A);
  file.seekp(static_cast<std::streamoff>(size - 1));
  file.put(byte);
  if (!file) {
    throw std::runtime_error("cannot corrupt file");
  }
}

void TestFooterRoundtrip() {
  lzp::SfxInfo info;
  info.packageId = "deadbeef";
  info.originalSize = 123456789;
  info.originalName = "video.mkv";

  const auto footer = lzp::SerializeSfxFooter(info);
  CHECK(footer.size() == 28 + info.originalName.size() + 8);

  lzp::SfxInfo parsed;
  std::string error;
  CHECK(lzp::DeserializeSfxFooter(footer, parsed, &error));
  CHECK(parsed.packageId == info.packageId);
  CHECK(parsed.originalSize == info.originalSize);
  CHECK(parsed.originalName == info.originalName);

  auto damaged = footer;
  damaged.back() ^= 0xFF;
  lzp::SfxInfo rejected;
  CHECK(!lzp::DeserializeSfxFooter(damaged, rejected, &error));
  CHECK(!error.empty());

  auto badPackage = info;
  badPackage.packageId = "xyz";
  bool threw = false;
  try {
    lzp::SerializeSfxFooter(badPackage);
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  CHECK(threw);
}

void TestSfxRestore(const std::filesystem::path& sfxTemplate) {
  TempDir temp;
  const auto source = temp.path() / "source.bin";
  const auto shardDir = temp.path() / "shards";
  const auto backup = temp.path() / "backup";
  std::filesystem::create_directories(shardDir);
  std::filesystem::create_directories(backup);

  constexpr uint64_t kSourceSize = 3ull * 1024ull * 1024ull;
  GenerateSource(source, kSourceSize);
  const uint32_t sourceCrc = FileCrc(source);

  lzp::EncodeOptions options;
  options.zstdLevel = 1;
  options.segmentSizeMB = 1;
  options.k = 4;
  options.m = 2;
  options.shardTargetMB = 2;
  options.fakeExtension = ".zip";
  options.compressWorkers = 2;

  lzp::Encode(source, shardDir, options, {});
  auto shards = ListShards(shardDir);
  CHECK(shards.size() == 3 * (4 + 2));

  const std::string packageId = PackageIdFromShard(shards.front());
  CHECK(packageId.size() == 8);

  // The SFX lives inside the shard directory so the default exe-relative
  // lookup finds the shards.
  const auto sfxCopy = shardDir / "arkpack_sfx_test.exe";
  lzp::SfxInfo info;
  info.packageId = packageId;
  info.originalSize = kSourceSize;
  info.originalName = "original.bin";
  std::string error;
  CHECK(lzp::AppendSfxFooter(sfxTemplate, sfxCopy, info, &error));
#ifndef _WIN32
  std::filesystem::permissions(
      sfxCopy,
      std::filesystem::perms::owner_exec |
          std::filesystem::perms::group_exec |
          std::filesystem::perms::others_exec,
      std::filesystem::perm_options::add);
#endif

  // The footer must be readable back from the produced executable.
  lzp::SfxInfo readBack;
  CHECK(lzp::ReadSfxFooterFile(sfxCopy, readBack, &error));
  CHECK(readBack.packageId == packageId);
  CHECK(readBack.originalName == "original.bin");
  CHECK(readBack.originalSize == kSourceSize);

  // Lose M = 2 shards; the RS code must rebuild them.
  std::filesystem::rename(shards[0], backup / shards[0].filename());
  std::filesystem::rename(shards.back(), backup / shards.back().filename());

  const int status = RunCommand(Quote(sfxCopy) + " --quiet");
  CHECK(status == 0);

  const auto restored = shardDir / "original.bin";
  CHECK(std::filesystem::exists(restored));
  CHECK(std::filesystem::file_size(restored) == kSourceSize);
  CHECK(FileCrc(restored) == sourceCrc);

  // A corrupted footer must be rejected, not silently accepted.
  const auto badSfx = temp.path() / "bad_footer.exe";
  std::filesystem::copy_file(sfxCopy, badSfx);
  FlipLastByte(badSfx);
  lzp::SfxInfo rejected;
  CHECK(!lzp::ReadSfxFooterFile(badSfx, rejected, &error));
  CHECK(!error.empty());
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: arkpack_test_sfx <path-to-arkpack_sfx>\n");
    return 2;
  }

  try {
    TestFooterRoundtrip();
    TestSfxRestore(argv[1]);
  } catch (const std::exception& exception) {
    std::fprintf(stderr, "arkpack_test_sfx: %s\n", exception.what());
    return 1;
  }

  std::printf("sfx: %d checks, %d failure(s)\n", g_checks.load(),
              g_failures.load());
  return g_failures.load() == 0 ? 0 : 1;
}
