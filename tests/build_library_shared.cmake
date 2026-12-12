# End-to-end test for a shared-library build (PHASE 10.5).
#
# `oskel build --mode hosted --emit-shared` closes the library object into a
# shared library through the host C compiler (`$CC -shared`, `-dynamiclib` or
# `cl /LD`). This driver builds the library, links the C caller against it and
# runs it, so the test covers the position-independent object, the soname (or
# the DLL export table), the exported symbols and the C ABI of every class.
#
# Registered by CMakeLists.txt on Linux x86-64, Windows x86-64 and macOS.
# Expects:
#   -DOSKEL_EXE=<path to the oskel executable>
#   -DOSKEL_SCRIPT=<the .oskl library>
#   -DOSKEL_HELPER=<the C program that calls it>
#   -DOSKEL_TEST_NAME=<the CTest name, used for unique output paths>
#   -DOSKEL_EXPECTED_OUTPUT=<a regex the program's stdout must match>
#   -DOSKEL_SKIP_RUN=<skip running the binary, for an arm64 macOS host>

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKEL_SCRIPT OR NOT DEFINED OSKEL_TEST_NAME OR
   NOT DEFINED OSKEL_HELPER)
  message(FATAL_ERROR
    "build_library_shared.cmake requires OSKEL_EXE, OSKEL_SCRIPT, OSKEL_HELPER and "
    "OSKEL_TEST_NAME")
endif()
if(NOT DEFINED OSKEL_EXPECTED_OUTPUT)
  set(OSKEL_EXPECTED_OUTPUT "export_fn library ok")
endif()

# Everything lives in one directory: a Windows caller finds its DLL beside the
# executable, and the rpath on POSIX points here.
set(dir "${CMAKE_CURRENT_BINARY_DIR}/${OSKEL_TEST_NAME}")
file(REMOVE_RECURSE "${dir}")
file(MAKE_DIRECTORY "${dir}")

if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows")
  set(lib "${dir}/expfn.dll")
elseif(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
  set(lib "${dir}/libexpfn.dylib")
else()
  set(lib "${dir}/libexpfn.so")
endif()

execute_process(
  COMMAND "${OSKEL_EXE}" build "${OSKEL_SCRIPT}" --mode hosted --emit-shared -o "${lib}"
  RESULT_VARIABLE lib_exit
  OUTPUT_VARIABLE lib_out
  ERROR_VARIABLE lib_err
)
if(NOT lib_exit EQUAL 0)
  message(FATAL_ERROR
    "oskel build --emit-shared exited ${lib_exit}\n--- stdout ---\n${lib_out}\n"
    "--- stderr ---\n${lib_err}")
endif()
if(NOT EXISTS "${lib}")
  message(FATAL_ERROR "oskel build --emit-shared did not create '${lib}'")
endif()

if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows")
  include("${CMAKE_CURRENT_LIST_DIR}/hosted_cc.cmake")
  oskel_prepare_hosted_cc()
  set(cc_prepared "$ENV{CC}")
  if(cc_prepared STREQUAL "")
    message(FATAL_ERROR "build_library_shared.cmake found no Windows C compiler")
  endif()
  set(out "${dir}/caller.exe")
  if("$ENV{OSKEL_CC_KIND}" STREQUAL "msvc")
    if(cc_prepared MATCHES "\\.bat$")
      set(cc_link cmd /c call "${cc_prepared}")
    else()
      set(cc_link "${cc_prepared}")
    endif()
    # The DLL link writes the import library beside it (`/IMPLIB:`), so the
    # caller links against that name instead of guessing.
    execute_process(
      COMMAND ${cc_link} /MT "/Fe${out}" "${OSKEL_HELPER}" "${dir}/expfn.lib"
              /link /SUBSYSTEM:CONSOLE libcmt.lib libucrt.lib libvcruntime.lib kernel32.lib
      RESULT_VARIABLE cc_exit
      OUTPUT_VARIABLE cc_out
      ERROR_VARIABLE cc_err
    )
  else()
    # A POSIX-dialect Windows compiler (the mingw cross build). The DLL sits
    # beside the executable, which is where Windows looks first.
    execute_process(
      COMMAND "${cc_prepared}" -o "${out}" "${OSKEL_HELPER}" -L${dir} -lexpfn -lm
      RESULT_VARIABLE cc_exit
      OUTPUT_VARIABLE cc_out
      ERROR_VARIABLE cc_err
    )
  endif()
else()
  find_program(CC_BIN NAMES cc gcc clang REQUIRED)
  set(out "${dir}/caller")
  # The hosted image is always x86-64, so an arm64 macOS host links the same
  # architecture it emitted.
  set(helper_arch "")
  if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    set(helper_arch -arch x86_64)
  endif()
  execute_process(
    COMMAND "${CC_BIN}" ${helper_arch} -o "${out}" "${OSKEL_HELPER}" -L${dir} -lexpfn
            "-Wl,-rpath,${dir}" -lm
    RESULT_VARIABLE cc_exit
    OUTPUT_VARIABLE cc_out
    ERROR_VARIABLE cc_err
  )
endif()
if(NOT cc_exit EQUAL 0)
  message(FATAL_ERROR
    "linking the C caller against the shared library failed (exit ${cc_exit})\n"
    "--- stdout ---\n${cc_out}\n--- stderr ---\n${cc_err}")
endif()

# An arm64 macOS host builds and links the x86-64 program but cannot run it
# without Rosetta, so it stops after the link.
if(NOT DEFINED OSKEL_SKIP_RUN OR NOT OSKEL_SKIP_RUN)
  execute_process(
    COMMAND "${out}"
    RESULT_VARIABLE run_exit
    OUTPUT_VARIABLE run_stdout
    ERROR_VARIABLE run_stderr
  )
  if(NOT run_exit EQUAL 0)
    message(FATAL_ERROR
      "the shared-library caller exited ${run_exit}\n--- stdout ---\n${run_stdout}\n"
      "--- stderr ---\n${run_stderr}")
  endif()
  if(NOT run_stdout MATCHES "${OSKEL_EXPECTED_OUTPUT}")
    message(FATAL_ERROR "the shared-library caller did not report success:\n${run_stdout}")
  endif()
endif()
