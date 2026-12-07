// `oskel-fmt`: the formatter. The layout and the command line live in
// `src/frontend/format.cpp` and `format_cli.cpp`, so `oskel fmt` runs exactly
// the same code; this file only hands over the arguments.

#include <string>
#include <vector>

#include "frontend/format.h"

int main(int argc, char** argv) {
  std::vector<std::string> args(argv + 1, argv + argc);
  return oskel_fmt::runCommand(args, "oskel-fmt");
}
