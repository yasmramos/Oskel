# Phase 0 of the tooling migration: build the Oskel spike against the C ABI and
# run it. The spike is not the language server; it proves that an Oskel hosted
# image can call the lexer/parser/checker/formatter through
# `liboskel_frontend_c` without a C++ type crossing the boundary.
#
# Registered only on x86-64 hosts: the hosted image is x86-64, so an arm64
# macOS host cannot link its arm64 dylib into it. The C++ `frontend_c_test`
# still runs everywhere.
#
# Expects:
#   -DOSKEL_EXE=<oskel executable>
#   -DOSKELC=<oskelc executable>
#   -DOSKEL_SCRIPT=<tools/lsp/spike/check.oskl>
#   -DOSKEL_LIB_DIR=<directory holding the shared library and import library>
#   -DOSKEL_LIB_NAME=<library name without lib prefix or suffix>

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKELC OR NOT DEFINED OSKEL_SCRIPT OR
   NOT DEFINED OSKEL_LIB_DIR OR NOT DEFINED OSKEL_LIB_NAME)
  message(FATAL_ERROR
    "run_frontend_c_spike.cmake requires OSKEL_EXE, OSKELC, OSKEL_SCRIPT, "
    "OSKEL_LIB_DIR and OSKEL_LIB_NAME")
endif()

set(out "${CMAKE_CURRENT_BINARY_DIR}/frontend_c_spike")
if(WIN32)
  set(out "${out}.exe")
endif()
file(REMOVE "${out}")

# `oskel build` links through `$CC`. On Windows CTest does not inherit the
# developer prompt, so the shared wrapper prepares it; on POSIX the default
# compiler is enough.
set(cc_env "")
if(WIN32)
  include("${CMAKE_CURRENT_LIST_DIR}/hosted_cc.cmake")
  oskel_prepare_hosted_cc()
  set(cc_env "CC=$ENV{CC}")
  # The loader searches the executable's directory first. The build tree
  # already puts the DLL there; copy it only when the caller points elsewhere.
  if(NOT "${OSKEL_LIB_DIR}" STREQUAL "${CMAKE_CURRENT_BINARY_DIR}")
    file(COPY "${OSKEL_LIB_DIR}/oskel_frontend_c.dll"
         DESTINATION "${CMAKE_CURRENT_BINARY_DIR}")
  endif()
else()
  set(cc_env "CC=$ENV{CC}")
endif()

execute_process(
  COMMAND "${CMAKE_COMMAND}" -E env "OSKELC=${OSKELC}" ${cc_env}
          "${OSKEL_EXE}" build "${OSKEL_SCRIPT}" --mode hosted
          -L "${OSKEL_LIB_DIR}" --link-lib "${OSKEL_LIB_NAME}" -o "${out}"
  RESULT_VARIABLE build_exit
  OUTPUT_VARIABLE build_stdout
  ERROR_VARIABLE build_stderr
)
if(NOT build_exit EQUAL 0)
  message(FATAL_ERROR
    "oskel build --mode hosted exited ${build_exit}\n--- stdout ---\n${build_stdout}\n"
    "--- stderr ---\n${build_stderr}")
endif()
if(NOT EXISTS "${out}")
  message(FATAL_ERROR "oskel build --mode hosted did not create '${out}'")
endif()

set(run_env "")
if(APPLE)
  set(run_env "DYLD_LIBRARY_PATH=${OSKEL_LIB_DIR}:$ENV{DYLD_LIBRARY_PATH}")
elseif(UNIX)
  set(run_env "LD_LIBRARY_PATH=${OSKEL_LIB_DIR}:$ENV{LD_LIBRARY_PATH}")
endif()
execute_process(
  COMMAND "${CMAKE_COMMAND}" -E env ${run_env} "${out}"
  RESULT_VARIABLE run_exit
  OUTPUT_VARIABLE run_stdout
  ERROR_VARIABLE run_stderr
)
if(NOT run_exit EQUAL 0)
  message(FATAL_ERROR
    "the C ABI spike exited ${run_exit}\n--- stdout ---\n${run_stdout}\n"
    "--- stderr ---\n${run_stderr}")
endif()
if(NOT run_stdout MATCHES "\\{\"ok\":true,\"diagnostics\":\\[\\]\\}")
  message(FATAL_ERROR "the C ABI spike did not check a clean source:\n${run_stdout}")
endif()
if(NOT run_stdout MATCHES "\\{\"ok\":true,\"text\":")
  message(FATAL_ERROR "the C ABI spike did not format a source:\n${run_stdout}")
endif()
