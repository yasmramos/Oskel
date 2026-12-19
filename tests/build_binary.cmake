# End-to-end test for `oskel build` (PHASE 7d/7e): compile a .oskl program to a
# native binary and run it.
#
# Registered by CMakeLists.txt on every host the AOT backend targets (Linux
# x86-64 and Windows x86-64). Expects:
#   -DOSKEL_EXE=<path to the oskel executable>
#   -DOSKEL_SCRIPT=<the .oskl file to build>
#   -DOSKEL_TEST_NAME=<the CTest name, used for a unique output path>
#   -DOSKEL_ARGS=<optional list of script arguments>
#   -DOSKEL_STDIN=<optional file fed to standard input of both runs>
#   -DOSKEL_BUILD_MODE=<optional `--mode` value, e.g. `hosted`>
#   -DOSKEL_TARGET=<optional `--target` value; the caller registers it only
#     where the host can execute the image it names, e.g. the arm64 macOS
#     image on an arm64 runner>
#   -DOSKEL_LINKER=<optional `--linker` value, e.g. `own`>
#   -DOSKEL_RUN_LIMIT_KB=<optional address-space ceiling for the image>
#   -DOSKEL_EMULATOR=<optional command (with its flags) that runs the image,
#     for a destination whose architecture is not the host's: the arm64 Linux
#     image is executed by `qemu-aarch64`, so its output is compared with the
#     VM on an x86-64 runner>
#
# `OSKEL_RUN_LIMIT_KB` runs the image under `ulimit -v`, which turns a memory
# regression into a clean failure: the allocator's `mmap`/`malloc` returns
# nothing and the program reports "out of memory" instead of growing until the
# runner swaps. It is a Linux knob (`ulimit -v` is advisory on macOS), so the
# caller registers it there only. The VM run is never limited: it is the
# reference, not the subject.
#
# `OSKEL_STDIN` is passed to *both* runs, so a fixture that reads `input()` sees
# the same lines in the VM and in the image. `OSKEL_BUILD_MODE` selects the
# link mode; the static-link assertion is skipped for `hosted`, whose binary is
# dynamically linked by construction.
#
# `OSKEL_ARGS` is passed to *both* runs, so a fixture that reads `args()` sees
# the same vector in the VM and in the binary. It is a CMake list (a semicolon
# separates two arguments), which is how a caller writes one. A quoted argument
# with a space survives as one element, which is exactly the case a naive
# tokeniser gets wrong.
#
# It asserts:
#   1. `oskel build` exits 0 and writes the requested output,
#   2. the generated binary runs and prints exactly the VM's output,
#   3. the binary is statically linked (no dynamic dependencies) -- a check the
#      ELF target can make with `ldd` and the PE target cannot, so it is guarded
#      by `UNIX`. The PE is static by construction (kernel32.dll is its only
#      import), so nothing is lost there.

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKEL_SCRIPT OR NOT DEFINED OSKEL_TEST_NAME)
  message(FATAL_ERROR "build_binary.cmake requires OSKEL_EXE, OSKEL_SCRIPT and OSKEL_TEST_NAME")
endif()

# The output keeps the host's executable suffix: the Windows loader appends
# `.exe` when a command names an extension-less path, so the binary must be
# written and launched under the same name the platform expects. The script runs
# under `cmake -P`, where `CMAKE_EXECUTABLE_SUFFIX` is not populated, so the
# suffix is derived from the host name instead.
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows")
  set(exe_suffix ".exe")
else()
  set(exe_suffix "")
endif()
# The output path embeds the test name: every `cmake -P` run shares the same
# `CMAKE_CURRENT_BINARY_DIR`, so a fixed name would make parallel tests (each a
# separate process) clobber one another's binary. The test name is unique.
set(out "${CMAKE_CURRENT_BINARY_DIR}/${OSKEL_TEST_NAME}${exe_suffix}")
file(REMOVE "${out}")

set(mode_args)
if(DEFINED OSKEL_BUILD_MODE)
  set(mode_args --mode "${OSKEL_BUILD_MODE}")
endif()
set(target_args)
if(DEFINED OSKEL_TARGET)
  set(target_args --target "${OSKEL_TARGET}")
endif()
set(linker_args)
if(DEFINED OSKEL_LINKER)
  set(linker_args --linker "${OSKEL_LINKER}")
endif()
set(stdin_args)
if(DEFINED OSKEL_STDIN)
  set(stdin_args INPUT_FILE "${OSKEL_STDIN}")
endif()

execute_process(
  COMMAND "${OSKEL_EXE}" build ${mode_args} ${target_args} ${linker_args}
    "${OSKEL_SCRIPT}" -o "${out}"
  RESULT_VARIABLE build_exit
  OUTPUT_VARIABLE build_stdout
  ERROR_VARIABLE build_stderr
)
if(NOT build_exit EQUAL 0)
  message(FATAL_ERROR
    "oskel build exited ${build_exit}\n--- stdout ---\n${build_stdout}\n"
    "--- stderr ---\n${build_stderr}")
endif()
if(NOT EXISTS "${out}")
  message(FATAL_ERROR "oskel build did not create '${out}'")
endif()

# The reference output is the development VM's: the AOT binary must agree.
execute_process(
  COMMAND "${OSKEL_EXE}" "${OSKEL_SCRIPT}" ${OSKEL_ARGS} ${stdin_args}
  RESULT_VARIABLE vm_exit
  OUTPUT_VARIABLE vm_stdout
)
if(NOT vm_exit EQUAL 0)
  message(FATAL_ERROR "the VM failed to run the fixture (exit ${vm_exit})")
endif()

# A destination whose architecture is not the host's runs through an emulator
# (`qemu-aarch64` for the arm64 Linux image), which the caller names as a
# command plus its flags.
set(run_prefix)
if(DEFINED OSKEL_EMULATOR)
  separate_arguments(run_prefix UNIX_COMMAND "${OSKEL_EMULATOR}")
endif()

if(DEFINED OSKEL_RUN_LIMIT_KB)
  # The ceiling must actually be in force: a shell that ignores `ulimit -v`, or
  # a script mangled on the way in, would run the image unlimited and turn this
  # test into a no-op. `ulimit -v` prints the ceiling back in KB.
  execute_process(
    COMMAND sh -c "ulimit -v ${OSKEL_RUN_LIMIT_KB} || exit 99; ulimit -v"
    RESULT_VARIABLE limit_exit
    OUTPUT_VARIABLE limit_out
    ERROR_VARIABLE limit_err)
  string(STRIP "${limit_out}" limit_out)
  if(NOT limit_exit EQUAL 0 OR NOT limit_out STREQUAL "${OSKEL_RUN_LIMIT_KB}")
    message(FATAL_ERROR
      "the shell did not apply the ${OSKEL_RUN_LIMIT_KB} KB ceiling "
      "(exit ${limit_exit}, 'ulimit -v' answered '${limit_out}')\n${limit_err}")
  endif()
  # `sh -c 'ulimit -v N; exec "$0" "$@"' <image> <args...>`: the shell applies
  # the ceiling to itself, so the image it execs inherits it.
  execute_process(
    COMMAND sh -c "ulimit -v ${OSKEL_RUN_LIMIT_KB} || exit 99; exec \"$0\" \"$@\""
      "${out}" ${OSKEL_ARGS} ${stdin_args}
    RESULT_VARIABLE run_exit
    OUTPUT_VARIABLE run_stdout
    ERROR_VARIABLE run_stderr
  )
else()
  execute_process(
    COMMAND ${run_prefix} "${out}" ${OSKEL_ARGS} ${stdin_args}
    RESULT_VARIABLE run_exit
    OUTPUT_VARIABLE run_stdout
    ERROR_VARIABLE run_stderr
  )
endif()
if(NOT run_exit EQUAL 0)
  message(FATAL_ERROR
    "the generated binary exited ${run_exit}\n--- stdout ---\n${run_stdout}\n"
    "--- stderr ---\n${run_stderr}")
endif()
if(NOT run_stdout STREQUAL vm_stdout)
  message(FATAL_ERROR
    "the generated binary disagrees with the VM\n"
    "--- vm ---\n${vm_stdout}\n--- binary ---\n${run_stdout}")
endif()

# A freestanding ELF binary must not depend on a shared runtime. The PE target
# has no `ldd` and needs none: a PE that imports only kernel32.dll is static by
# construction.
if(UNIX AND NOT OSKEL_BUILD_MODE STREQUAL "hosted")
  execute_process(
    COMMAND ldd "${out}"
    RESULT_VARIABLE ldd_exit
    OUTPUT_VARIABLE ldd_out
    ERROR_VARIABLE ldd_err
  )
  set(ldd_text "${ldd_out}${ldd_err}")
  if(NOT ldd_text MATCHES "not a dynamic executable|statically linked")
    message(FATAL_ERROR "the generated binary is dynamically linked:\n${ldd_text}")
  endif()
endif()
