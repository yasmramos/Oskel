// `oskelp`: bootstrap for the Oskel implementation of the project manager.
//
// The implementation lives in `tools/oskelp/src/oskelp/*.oskl`. This executable
// only locates the engine and that source tree, then replaces itself with
// `oskel --no-jit <main.oskl> <args...>`. Keeping the bootstrap this small is
// deliberate: there is one implementation of the tool, written in Oskel.

#include "tool_launcher.h"

int main(int argc, char** argv) {
#ifdef OSKELP_BUILD_SOURCE_DIR
  const oskel_tool_launcher::Config config{"oskelp", "OSKELP_SOURCE_DIR", OSKELP_BUILD_SOURCE_DIR,
                                           "oskelp/main.oskl"};
#else
  const oskel_tool_launcher::Config config{"oskelp", "OSKELP_SOURCE_DIR", nullptr,
                                           "oskelp/main.oskl"};
#endif
  return oskel_tool_launcher::run(argc, argv, config);
}
