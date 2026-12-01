#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#include "lzp/decoder.hpp"
#include "lzp/sfx.hpp"
#include "lzp/version.hpp"

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace {

struct Options {
  std::filesystem::path shardDir;
  std::filesystem::path outPath;
  std::string packageId;
  bool quiet = false;
  bool help = false;
};

std::filesystem::path SelfPath(const char* argv0) {
#ifdef _WIN32
  std::vector<wchar_t> buffer(32768);
  const DWORD length =
      GetModuleFileNameW(nullptr, buffer.data(),
                         static_cast<DWORD>(buffer.size()));
  if (length > 0) {
    return std::filesystem::path(std::wstring(buffer.data(), length));
  }
  return std::filesystem::path(argv0);
#else
  std::error_code ec;
  const auto path = std::filesystem::read_symlink("/proc/self/exe", ec);
  if (!ec) {
    return path;
  }
  return std::filesystem::path(argv0);
#endif
}

bool StdinIsTerminal() {
#ifdef _WIN32
  return _isatty(_fileno(stdin)) != 0;
#else
  return isatty(fileno(stdin)) != 0;
#endif
}

// Keeps only the last path component so a crafted footer cannot escape the
// extraction directory.
std::string SafeFileName(const std::string& name) {
  if (name.empty()) {
    return {};
  }
  const size_t separator = name.find_last_of("/\\");
  std::string base =
      separator == std::string::npos ? name : name.substr(separator + 1);
  if (base == "." || base == "..") {
    return {};
  }
  return base;
}

void PrintUsage() {
  std::cout
      << "ArkPack self-extracting archive " << lzp::kVersion << "\n\n"
      << "Usage: arkpack_sfx [--dir <shard-dir>] [--out <file>]\n"
      << "               [--select <package-id>] [--quiet]\n\n"
      << "Without arguments the executable restores the package embedded in\n"
      << "its footer from the directory containing the executable.\n";
}

bool ParseArgs(int argc, char** argv, Options& options) {
  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    auto requireValue = [&](std::string& value) {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "arkpack_sfx: %s needs a value\n", argument.c_str());
        return false;
      }
      value = argv[++i];
      return true;
    };

    if (argument == "--help" || argument == "-h") {
      options.help = true;
      return true;
    }
    if (argument == "--quiet" || argument == "-q") {
      options.quiet = true;
      continue;
    }
    if (argument == "--dir") {
      std::string value;
      if (!requireValue(value)) {
        return false;
      }
      options.shardDir = value;
      continue;
    }
    if (argument == "--out") {
      std::string value;
      if (!requireValue(value)) {
        return false;
      }
      options.outPath = value;
      continue;
    }
    if (argument == "--select") {
      if (!requireValue(options.packageId)) {
        return false;
      }
      continue;
    }

    std::fprintf(stderr, "arkpack_sfx: unknown argument: %s\n", argument.c_str());
    return false;
  }
  return true;
}

void WaitForEnter() {
  if (!StdinIsTerminal()) {
    return;
  }
  std::printf("Press Enter to exit...");
  std::fflush(stdout);
  std::string line;
  std::getline(std::cin, line);
}

}  // namespace

int main(int argc, char** argv) {
  Options options;
  if (!ParseArgs(argc, argv, options)) {
    PrintUsage();
    return 2;
  }
  if (options.help) {
    PrintUsage();
    return 0;
  }

  const auto executable = SelfPath(argc > 0 ? argv[0] : "arkpack_sfx");
  if (options.shardDir.empty()) {
    options.shardDir = executable.parent_path();
    if (options.shardDir.empty()) {
      options.shardDir = std::filesystem::current_path();
    }
  }

  lzp::SfxInfo info;
  std::string footerError;
  const bool hasFooter =
      lzp::ReadSfxFooterFile(executable, info, &footerError);

  if (options.packageId.empty() && hasFooter) {
    options.packageId = info.packageId;
  }

  if (!hasFooter && !options.quiet) {
    std::fprintf(stderr, "arkpack_sfx: no embedded package (%s); scanning %s\n",
                 footerError.c_str(), options.shardDir.string().c_str());
  }

  if (options.outPath.empty()) {
    std::string name = hasFooter ? SafeFileName(info.originalName) : std::string();
    if (name.empty()) {
      name = options.packageId.empty() ? "restored.bin"
                                       : "restored_" + options.packageId + ".bin";
    }
    options.outPath = options.shardDir / name;
  }

  lzp::DecodeOptions decodeOptions;
  decodeOptions.outPath = options.outPath;
  decodeOptions.packageId = options.packageId;

  int lastPercent = -1;
  const auto progress = [&options, &lastPercent](float value,
                                                 std::string stage) {
    if (options.quiet) {
      return;
    }
    const int percent = static_cast<int>(value * 100.0f);
    if (percent != lastPercent) {
      lastPercent = percent;
      std::printf("\r%-10s %3d%%", stage.c_str(), percent);
      std::fflush(stdout);
    }
  };

  try {
    std::printf("ArkPack self-extracting archive %s\n",
                std::string(lzp::kVersion).c_str());
    std::printf("shards : %s\n", options.shardDir.string().c_str());
    std::printf("output : %s\n", options.outPath.string().c_str());

    const lzp::DecodeReport report =
        lzp::Decode(options.shardDir, decodeOptions, progress);

    if (!options.quiet) {
      std::printf("\n");
    }
    std::printf(
        "shards: %d, corrupt: %d, repaired segments: %d, failed segments: %d\n",
        report.totalShards, report.corruptShards, report.repairedSegments,
        report.failedSegments);

    if (report.failedSegments != 0) {
      std::fprintf(stderr, "arkpack_sfx: restore failed: %d segment(s) lost\n",
                   report.failedSegments);
      if (argc == 1) {
        WaitForEnter();
      }
      return 1;
    }

    std::printf("restored %s\n", options.outPath.string().c_str());
    if (argc == 1) {
      WaitForEnter();
    }
    return 0;
  } catch (const std::exception& exception) {
    std::fprintf(stderr, "\narkpack_sfx: %s\n", exception.what());
    if (argc == 1) {
      WaitForEnter();
    }
    return 1;
  }
}
