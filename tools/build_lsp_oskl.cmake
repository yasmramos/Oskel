# Builds the Oskel implementation of `oskel-lsp` as a hosted image.
#
# The server needs the `oskel_frontend_c` shared library and a C compiler for
# the hosted link, exactly like the C ABI spike. The compiler path and the
# library directory are passed by CMake so this script does not guess them.

foreach(required OSKEL_EXE OSKELC OSKEL_SOURCE OSKEL_OUTPUT OSKEL_LIB_DIR OSKEL_CC)
  if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
    message(FATAL_ERROR "build_lsp_oskl: ${required} is not set")
  endif()
endforeach()

include("${CMAKE_CURRENT_LIST_DIR}/../tests/hosted_cc.cmake")
oskel_prepare_hosted_cc()

# The ABI library is installed beside the image, so the loader needs only the
# image's own directory. Windows resolves a DLL there without an rpath.
if(NOT CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows")
  set(rpath "$ORIGIN")
  if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    set(rpath "@loader_path")
  endif()
  string(RANDOM LENGTH 8 ALPHABET "0123456789abcdef" wrapper_suffix)
  set(wrapper "${CMAKE_CURRENT_BINARY_DIR}/oskel-lsp-cc-${wrapper_suffix}.sh")
  file(WRITE "${wrapper}"
    "#!/bin/sh\nexec \"${OSKEL_CC}\" \"$@\" -Wl,-rpath,'${rpath}'\n")
  file(CHMOD "${wrapper}" PERMISSIONS
    OWNER_READ OWNER_WRITE OWNER_EXECUTE
    GROUP_READ GROUP_EXECUTE
    WORLD_READ WORLD_EXECUTE)
  set(ENV{CC} "${wrapper}")
endif()

set(ENV{OSKELC} "${OSKELC}")
execute_process(
  COMMAND "${OSKEL_EXE}" build "${OSKEL_SOURCE}"
          --mode hosted
          -L "${OSKEL_LIB_DIR}"
          --link-lib oskel_frontend_c
          -o "${OSKEL_OUTPUT}"
  RESULT_VARIABLE result
  OUTPUT_VARIABLE output
  ERROR_VARIABLE error)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "oskel-lsp-oskl build failed (${result})\n${output}${error}")
endif()
