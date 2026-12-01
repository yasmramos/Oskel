# Verifies that `cmake --install` ships the standard library next to the
# binary and that the installed `oskel` can resolve `import std.math` from an
# unrelated working directory. Guards the CMakeLists install(DIRECTORY std)
# rule and the executable-path lookup in standardLibraryDir().
#
# Registered by CMakeLists.txt; expects:
#   -DOSKEL_SOURCE_DIR=<repository root>
#   -DOSKEL_BUILD_DIR=<cmake build directory>
#   -DOSKEL_EXE_SUFFIX=<CMAKE_EXECUTABLE_SUFFIX, "" or ".exe">
#   -DOSKEL_SCRIPT=<a .oskl file that imports std.math and exits 0>

if(NOT DEFINED OSKEL_SOURCE_DIR OR NOT DEFINED OSKEL_BUILD_DIR OR NOT DEFINED OSKEL_SCRIPT)
  message(FATAL_ERROR "install_stdlib.cmake requires OSKEL_SOURCE_DIR, OSKEL_BUILD_DIR and OSKEL_SCRIPT")
endif()
if(NOT DEFINED OSKEL_EXE_SUFFIX)
  set(OSKEL_EXE_SUFFIX "")
endif()

set(prefix "${CMAKE_CURRENT_BINARY_DIR}/install-prefix")

# Start from a clean prefix: `cmake --install` does not remove files that a
# previous install left behind, so a stale `std/` would mask the regression.
file(REMOVE_RECURSE "${prefix}")

execute_process(
  COMMAND "${CMAKE_COMMAND}" --install "${OSKEL_BUILD_DIR}" --prefix "${prefix}"
  RESULT_VARIABLE install_exit
  OUTPUT_VARIABLE install_out
  ERROR_VARIABLE install_err
)
if(NOT install_exit EQUAL 0)
  message(FATAL_ERROR "install failed (${install_exit})\n${install_out}\n${install_err}")
endif()

if(NOT EXISTS "${prefix}/share/oskel/std/math.oskl")
  message(FATAL_ERROR
    "the installed tree is missing share/oskel/std/math.oskl; the standard "
    "library is not being installed")
endif()

# The host compiler ships beside the engine: a package that shipped only
# `oskel` would leave the AOT product out of the release.
if(NOT EXISTS "${prefix}/bin/oskelc${OSKEL_EXE_SUFFIX}")
  message(FATAL_ERROR
    "the installed tree is missing bin/oskelc${OSKEL_EXE_SUFFIX}; the host "
    "compiler is not being installed")
endif()

# The binding generator ships beside the engine; a packaging format that
# forgot it would drift from the others. `EXISTS` does not append the platform
# executable suffix, so CMake passes it in.
if(NOT EXISTS "${prefix}/bin/bindgen${OSKEL_EXE_SUFFIX}")
  message(FATAL_ERROR
    "the installed tree is missing bin/bindgen${OSKEL_EXE_SUFFIX}; the binding "
    "generator is not being installed")
endif()

# The UI backend is part of the standard library: an installed engine must
# find SDL3 and the Skia shim under lib/oskel/ui, with no environment variable.
if(OSKEL_EXPECT_UI)
  file(GLOB OSKEL_INSTALLED_UI "${prefix}/lib/oskel/ui/*")
  if(NOT OSKEL_INSTALLED_UI)
    message(FATAL_ERROR
      "the installed tree is missing lib/oskel/ui; the UI runtime was not "
      "bundled into the SDK")
  endif()
  if(DEFINED OSKEL_PIXEL AND EXISTS "${OSKEL_PIXEL}")
    file(COPY "${OSKEL_PIXEL}" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}")
  endif()
  execute_process(
    COMMAND "${prefix}/bin/oskel${OSKEL_EXE_SUFFIX}" "${OSKEL_UI_TEST}"
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    RESULT_VARIABLE ui_exit
    OUTPUT_VARIABLE ui_out
    ERROR_VARIABLE ui_err
  )
  if(NOT ui_exit EQUAL 0 OR NOT ui_out MATCHES "skia ui ok")
    message(FATAL_ERROR
      "the installed engine could not run the Skia widget test (exit ${ui_exit})\n"
      "--- stdout ---\n${ui_out}\n--- stderr ---\n${ui_err}")
  endif()
endif()

# Run the installed binary from an unrelated directory, so the working
# directory cannot supply `std/`: only the shipped copy can.
execute_process(
  COMMAND "${prefix}/bin/oskel${OSKEL_EXE_SUFFIX}" "${OSKEL_SCRIPT}"
  WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
  RESULT_VARIABLE run_exit
  OUTPUT_VARIABLE run_out
  ERROR_VARIABLE run_err
)
if(NOT run_exit EQUAL 0)
  message(FATAL_ERROR
    "the installed oskel could not import std.math (exit ${run_exit})\n"
    "--- stdout ---\n${run_out}\n--- stderr ---\n${run_err}")
endif()
