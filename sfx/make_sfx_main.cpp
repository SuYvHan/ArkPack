#include <cstdio>
#include <exception>
#include <filesystem>
#include <string>

#include "lzp/sfx.hpp"

namespace {

void PrintUsage() {
  std::printf(
      "arkpack_make_sfx - embed a package description into an SFX executable\n\n"
      "Usage:\n"
      "  arkpack_make_sfx --template <arkpack_sfx> --out <file.exe>\n"
      "               --package <8-hex-id> --name <original-name>\n"
      "               [--size <original-bytes>]\n");
}

bool NextValue(int argc, char** argv, int& index, std::string& value) {
  if (index + 1 >= argc) {
    return false;
  }
  value = argv[++index];
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  std::filesystem::path templateExe;
  std::filesystem::path outputExe;
  lzp::SfxInfo info;

  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "--help" || argument == "-h") {
      PrintUsage();
      return 0;
    }
    if (argument == "--template") {
      std::string value;
      if (!NextValue(argc, argv, i, value)) {
        PrintUsage();
        return 2;
      }
      templateExe = value;
      continue;
    }
    if (argument == "--out") {
      std::string value;
      if (!NextValue(argc, argv, i, value)) {
        PrintUsage();
        return 2;
      }
      outputExe = value;
      continue;
    }
    if (argument == "--package") {
      if (!NextValue(argc, argv, i, info.packageId)) {
        PrintUsage();
        return 2;
      }
      continue;
    }
    if (argument == "--name") {
      if (!NextValue(argc, argv, i, info.originalName)) {
        PrintUsage();
        return 2;
      }
      continue;
    }
    if (argument == "--size") {
      std::string value;
      if (!NextValue(argc, argv, i, value)) {
        PrintUsage();
        return 2;
      }
      try {
        info.originalSize = std::stoull(value);
      } catch (const std::exception&) {
        std::fprintf(stderr, "arkpack_make_sfx: invalid --size value\n");
        return 2;
      }
      continue;
    }

    std::fprintf(stderr, "arkpack_make_sfx: unknown argument: %s\n",
                 argument.c_str());
    PrintUsage();
    return 2;
  }

  if (templateExe.empty() || outputExe.empty() || info.packageId.empty() ||
      info.originalName.empty()) {
    PrintUsage();
    return 2;
  }

  std::string error;
  if (!lzp::AppendSfxFooter(templateExe, outputExe, info, &error)) {
    std::fprintf(stderr, "arkpack_make_sfx: %s\n", error.c_str());
    return 1;
  }

  std::printf("created %s (package %s, original %s)\n",
              outputExe.string().c_str(), info.packageId.c_str(),
              info.originalName.c_str());
  return 0;
}
