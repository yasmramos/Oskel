# End-to-end test for a library build (PHASE 10.5).
#
# `oskel build --mode hosted --emit-object` writes an object that exports one C
# entry point per `export fn` plus `oskel_module_init`, and defines no `main`.
# This driver links that object into a C program that calls every export, runs
# it and checks the output -- so the test covers the object container, the
# export symbols, the C ABI of each class and the program state that survives
# between calls.
#
# Registered by CMakeLists.txt on Linux x86-64, Windows x86-64 and Intel macOS.
# Expects:
#   -DOSKEL_EXE=<path to the oskel executable>
#   -DOSKEL_SCRIPT=<the .oskl library>
#   -DOSKEL_HELPER=<the C program that calls it>
#   -DOSKEL_TEST_NAME=<the CTest name, used for unique output paths>
#   -DOSKEL_EXPECTED_OUTPUT=<a regex the program's stdout must match>
#   -DOSKEL_SKIP_RUN=<skip running the binary, for an arm64 macOS host>
#
# Optional (`--emit-header`, PHASE 10.5):
#   -DOSKEL_EMIT_HEADER=<file name of the generated header>
#   -DOSKEL_EXPECTED_HEADER=<literals the header must contain, `|`-separated>
# The header is written into the test's own directory, which is put on the
# include path, so the helper reaches it with `#include "<name>"`.

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKEL_SCRIPT OR NOT DEFINED OSKEL_TEST_NAME OR
   NOT DEFINED OSKEL_HELPER)
  message(FATAL_ERROR
    "build_library.cmake requires OSKEL_EXE, OSKEL_SCRIPT, OSKEL_HELPER and "
    "OSKEL_TEST_NAME")
endif()
if(NOT DEFINED OSKEL_EXPECTED_OUTPUT)
  set(OSKEL_EXPECTED_OUTPUT "export_fn library ok")
endif()

set(dir "${CMAKE_CURRENT_BINARY_DIR}/${OSKEL_TEST_NAME}")
# The executable used to live at this path; a tree built before the header step
# still has that file there.
if(EXISTS "${dir}" AND NOT IS_DIRECTORY "${dir}")
  file(REMOVE "${dir}")
endif()
file(MAKE_DIRECTORY "${dir}")
set(lib_obj "${CMAKE_CURRENT_BINARY_DIR}/${OSKEL_TEST_NAME}-lib.o")
file(REMOVE "${lib_obj}")

set(header_args "")
set(include_args "")
if(DEFINED OSKEL_EMIT_HEADER AND NOT OSKEL_EMIT_HEADER STREQUAL "")
  set(header_file "${dir}/${OSKEL_EMIT_HEADER}")
  file(REMOVE "${header_file}")
  set(header_args --emit-header "${header_file}")
  set(include_args "-I${dir}")
endif()

execute_process(
  COMMAND "${OSKEL_EXE}" build "${OSKEL_SCRIPT}" --mode hosted --emit-object -o "${lib_obj}"
          ${header_args}
  RESULT_VARIABLE obj_exit
  OUTPUT_VARIABLE obj_out
  ERROR_VARIABLE obj_err
)
if(NOT obj_exit EQUAL 0)
  message(FATAL_ERROR
    "oskel build --emit-object exited ${obj_exit}\n--- stdout ---\n${obj_out}\n"
    "--- stderr ---\n${obj_err}")
endif()
if(NOT EXISTS "${lib_obj}")
  message(FATAL_ERROR "oskel build --emit-object did not create '${lib_obj}'")
endif()

# The generated header is checked by literal, so a type the generator mapped
# wrongly fails here with the missing prototype rather than as a link error in
# the helper. The helper's own compile is the second half: it includes the
# header and calls every entry point.
if(header_args)
  if(NOT EXISTS "${header_file}")
    message(FATAL_ERROR "oskel build --emit-header did not create '${header_file}'")
  endif()
  file(READ "${header_file}" header_text)
  # One `-D` value, `|`-separated: a semicolon list would be split by CTest
  # before the script ever sees it.
  string(REPLACE "|" ";" header_needles "${OSKEL_EXPECTED_HEADER}")
  foreach(needle ${header_needles})
    string(FIND "${header_text}" "${needle}" found)
    if(found EQUAL -1)
      message(FATAL_ERROR
        "the generated header is missing '${needle}'\n--- header ---\n${header_text}")
    endif()
  endforeach()
endif()

if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows")
  include("${CMAKE_CURRENT_LIST_DIR}/hosted_cc.cmake")
  oskel_prepare_hosted_cc()
  set(cc_prepared "$ENV{CC}")
  if(cc_prepared STREQUAL "")
    message(FATAL_ERROR "build_library.cmake found no Windows C compiler")
  endif()
  set(out "${CMAKE_CURRENT_BINARY_DIR}/${OSKEL_TEST_NAME}.exe")
  file(REMOVE "${out}")
  if("$ENV{OSKEL_CC_KIND}" STREQUAL "msvc")
    # The object carries no `.drectve` asking for the CRT, so the libraries are
    # named explicitly, exactly like the backend's own hosted link.
    if(cc_prepared MATCHES "\\.bat$")
      set(cc_link cmd /c call "${cc_prepared}")
    else()
      set(cc_link "${cc_prepared}")
    endif()
    execute_process(
      COMMAND ${cc_link} /MT "/Fe${out}" ${include_args} "${OSKEL_HELPER}" "${lib_obj}"
              /link /SUBSYSTEM:CONSOLE libcmt.lib libucrt.lib libvcruntime.lib kernel32.lib
      RESULT_VARIABLE cc_exit
      OUTPUT_VARIABLE cc_out
      ERROR_VARIABLE cc_err
    )
  else()
    # A POSIX-dialect Windows compiler (the mingw cross build): the same command
    # line the hosted link uses.
    execute_process(
      COMMAND ${cc_prepared} -o "${out}" ${include_args} "${OSKEL_HELPER}" "${lib_obj}" -lm
      RESULT_VARIABLE cc_exit
      OUTPUT_VARIABLE cc_out
      ERROR_VARIABLE cc_err
    )
  endif()
else()
  find_program(CC_BIN NAMES cc gcc clang REQUIRED)
  set(out "${dir}/caller")
  file(REMOVE "${out}")
  # The hosted image is always x86-64, so an arm64 macOS host links the same
  # architecture it emitted.
  set(helper_arch "")
  if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    set(helper_arch -arch x86_64)
  endif()
  execute_process(
    COMMAND "${CC_BIN}" ${helper_arch} -o "${out}" ${include_args} "${OSKEL_HELPER}" "${lib_obj}" -lm
    RESULT_VARIABLE cc_exit
    OUTPUT_VARIABLE cc_out
    ERROR_VARIABLE cc_err
  )
endif()
if(NOT cc_exit EQUAL 0)
  message(FATAL_ERROR
    "linking the C caller against the library failed (exit ${cc_exit})\n"
    "--- stdout ---\n${cc_out}\n--- stderr ---\n${cc_err}")
endif()

# An arm64 macOS host builds and links the x86-64 program but cannot run it
# without Rosetta, so it stops after the link (the rule the other hosted drivers
# follow).
if(NOT DEFINED OSKEL_SKIP_RUN OR NOT OSKEL_SKIP_RUN)
  execute_process(
    COMMAND "${out}"
    RESULT_VARIABLE run_exit
    OUTPUT_VARIABLE run_stdout
    ERROR_VARIABLE run_stderr
  )
  if(NOT run_exit EQUAL 0)
    message(FATAL_ERROR
      "the library caller exited ${run_exit}\n--- stdout ---\n${run_stdout}\n"
      "--- stderr ---\n${run_stderr}")
  endif()
  if(NOT run_stdout MATCHES "${OSKEL_EXPECTED_OUTPUT}")
    message(FATAL_ERROR "the library caller did not report success:\n${run_stdout}")
  endif()
endif()
