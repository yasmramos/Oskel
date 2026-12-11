// `oskeldoc`: bootstrap for the Oskel implementation of the documentation
// generator.
//
// The implementation lives in `tools/oskeldoc/src/oskeldoc/*.oskl`. Like
// `oskelp`, this executable only locates the engine and that source tree, then
// replaces itself with `oskel --no-jit <main.oskl> <args...>`: the tool is
// written once, in Oskel, and runs on every host the VM runs on.

#include "tool_launcher.h"

int main(int argc, char** argv) {
#ifdef OSKELDOC_BUILD_SOURCE_DIR
  const oskel_tool_launcher::Config config{"oskeldoc", "OSKELDOC_SOURCE_DIR",
                                           OSKELDOC_BUILD_SOURCE_DIR, "oskeldoc/main.oskl"};
#else
  const oskel_tool_launcher::Config config{"oskeldoc", "OSKELDOC_SOURCE_DIR", nullptr,
                                           "oskeldoc/main.oskl"};
#endif
  return oskel_tool_launcher::run(argc, argv, config);
}
