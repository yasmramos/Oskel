// `oskel-fmt`: the formatter. The layout lives in
// `src/frontend/format.cpp` and uses the compiler's own token stream, so this
// file is only the command line and the file I/O.

#include <cerrno>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

#include "core/errors.h"
#include "frontend/cli_internal.h"
#include "frontend/format.h"

namespace {

constexpr const char* kUsage =
    "usage: oskel-fmt [--check] <file.oskl>...\n"
    "       oskel-fmt -                 read standard input, write standard output\n"
    "\n"
    "  --check    report the files that would change; write nothing\n"
    "  -h, --help print this help and stop\n"
    "  --version  print the version and stop\n";

bool readFile(const std::string& path, std::string& out) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return false;
  out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
  return true;
}

bool writeFile(const std::string& path, const std::string& text) {
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file) return false;
  file.write(text.data(), static_cast<std::streamsize>(text.size()));
  return static_cast<bool>(file);
}

std::string readStdin() {
  return std::string(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>());
}

}  // namespace

int main(int argc, char** argv) {
  bool check = false;
  std::vector<std::string> paths;

  for (int index = 1; index < argc; ++index) {
    const std::string argument = argv[index];
    if (argument == "-h" || argument == "--help") {
      std::cout << kUsage;
      return 0;
    }
    if (argument == "--version") {
      std::cout << "oskel-fmt " << kVersion << "\n";
      return 0;
    }
    if (argument == "--check") {
      check = true;
      continue;
    }
    if (argument == "--") {
      for (++index; index < argc; ++index) paths.emplace_back(argv[index]);
      break;
    }
    if (!argument.empty() && argument[0] == '-' && argument != "-") {
      std::cerr << "oskel-fmt: unknown option '" << argument << "'\n" << kUsage;
      return 2;
    }
    paths.push_back(argument);
  }

  if (paths.empty()) {
    std::cerr << "oskel-fmt: no input file\n" << kUsage;
    return 2;
  }

  bool different = false;
  for (const std::string& path : paths) {
    std::string source;
    if (path == "-") {
      if (check) {
        std::cerr << "oskel-fmt: --check cannot be used with standard input\n";
        return 2;
      }
      source = readStdin();
    } else if (!readFile(path, source)) {
      std::cerr << "oskel-fmt: cannot read '" << path << "': " << std::strerror(errno) << "\n";
      return 2;
    }

    std::string formatted;
    try {
      formatted = oskel_fmt::formatSource(source);
    } catch (const CompileError& error) {
      std::cerr << path << ":" << error.line << ":" << error.col << ": " << error.message << "\n";
      return 65;
    }

    if (path == "-") {
      std::cout << formatted;
      continue;
    }
    if (formatted == source) continue;

    different = true;
    if (check) {
      std::cout << path << "\n";
      continue;
    }
    if (!writeFile(path, formatted)) {
      std::cerr << "oskel-fmt: cannot write '" << path << "': " << std::strerror(errno) << "\n";
      return 74;
    }
  }

  return check && different ? 1 : 0;
}
