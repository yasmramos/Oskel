# Usage errors of `--emit-header` (PHASE 10.5).
#
# The flag writes the C header of a library build, so it is meaningful only
# beside `--emit-object` or `--emit-shared`: a header next to an executable
# would declare symbols the image does not have. Both the missing companion
# flag and a missing value are exit 64 with their own message, and neither
# writes a file.
#
# Expects:
#   -DOSKEL_EXE=<path to the oskel executable>
#   -DOSKEL_SCRIPT=<a .oskl file with `export fn`s>

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKEL_SCRIPT)
  message(FATAL_ERROR "build_emit_header_usage.cmake requires OSKEL_EXE and OSKEL_SCRIPT")
endif()

set(dir "${CMAKE_CURRENT_BINARY_DIR}/oskel.build_emit_header_usage")
file(REMOVE_RECURSE "${dir}")
file(MAKE_DIRECTORY "${dir}")
set(out "${dir}/image")

execute_process(
  COMMAND "${OSKEL_EXE}" build "${OSKEL_SCRIPT}" --mode hosted
          --emit-header "${dir}/only.h" -o "${out}"
  RESULT_VARIABLE no_library_exit
  OUTPUT_VARIABLE no_library_stdout
  ERROR_VARIABLE no_library_stderr
)
if(NOT no_library_exit EQUAL 64)
  message(FATAL_ERROR
    "expected exit 64 for '--emit-header' without a library mode, got ${no_library_exit}\n"
    "--- stderr ---\n${no_library_stderr}")
endif()
if(NOT no_library_stderr MATCHES "'--emit-header' requires '--emit-object' or '--emit-shared'")
  message(FATAL_ERROR
    "the usage error does not name the missing flag:\n${no_library_stderr}")
endif()
if(EXISTS "${dir}/only.h")
  message(FATAL_ERROR "oskel build wrote the header despite the usage error")
endif()

execute_process(
  COMMAND "${OSKEL_EXE}" build "${OSKEL_SCRIPT}" --mode hosted
          --emit-object -o "${out}.o" --emit-header
  RESULT_VARIABLE no_value_exit
  OUTPUT_VARIABLE no_value_stdout
  ERROR_VARIABLE no_value_stderr
)
if(NOT no_value_exit EQUAL 64)
  message(FATAL_ERROR
    "expected exit 64 for a valued option without a value, got ${no_value_exit}\n"
    "--- stderr ---\n${no_value_stderr}")
endif()
if(NOT no_value_stderr MATCHES "option '--emit-header' needs an argument")
  message(FATAL_ERROR "the usage error does not name the option:\n${no_value_stderr}")
endif()
