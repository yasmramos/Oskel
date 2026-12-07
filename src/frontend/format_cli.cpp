// The command line behind `oskel-fmt` and `oskel fmt`. The layout lives in
// `format.cpp`; this file owns the arguments, the file I/O and the exit codes.

#include <cerrno>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include "core/errors.h"
#include "frontend/cli_internal.h"
#include "frontend/format.h"

namespace oskel_fmt {
namespace {

std::string usage(const std::string& program) {
  return "usage: " + program +
         " [--check] <file.oskl>...\n"
         "       " +
         program +
         " -                 read standard input, write standard output\n"
         "\n"
         "  --check    report the files that would change; write nothing\n"
         "  -h, --help print this help and stop\n"
         "  --version  print the version and stop\n";
}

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

int runCommand(const std::vector<std::string>& args, const std::string& program) {
#ifdef _WIN32
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
#endif

  const std::string help = usage(program);
  bool check = false;
  std::vector<std::string> paths;

  for (size_t index = 0; index < args.size(); ++index) {
    const std::string& argument = args[index];
    if (argument == "-h" || argument == "--help") {
      std::cout << help;
      return 0;
    }
    if (argument == "--version") {
      std::cout << program << " " << kVersion << "\n";
      return 0;
    }
    if (argument == "--check") {
      check = true;
      continue;
    }
    if (argument == "--") {
      for (++index; index < args.size(); ++index) paths.push_back(args[index]);
      break;
    }
    if (!argument.empty() && argument[0] == '-' && argument != "-") {
      std::cerr << program << ": unknown option '" << argument << "'\n" << help;
      return 2;
    }
    paths.push_back(argument);
  }

  if (paths.empty()) {
    std::cerr << program << ": no input file\n" << help;
    return 2;
  }

  bool different = false;
  for (const std::string& path : paths) {
    std::string source;
    if (path == "-") {
      if (check) {
        std::cerr << program << ": --check cannot be used with standard input\n";
        return 2;
      }
      source = readStdin();
    } else if (!readFile(path, source)) {
      std::cerr << program << ": cannot read '" << path << "': " << std::strerror(errno) << "\n";
      return 2;
    }

    std::string formatted;
    try {
      formatted = formatSource(source);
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
      std::cerr << program << ": cannot write '" << path << "': " << std::strerror(errno) << "\n";
      return 74;
    }
  }

  return check && different ? 1 : 0;
}

}  // namespace oskel_fmt
