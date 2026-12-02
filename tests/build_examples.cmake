cmake_minimum_required(VERSION 3.20)

# End-to-end guard: every example in `examples/` must compile with `oskel build`.
#
# The suite runs each example on the VM (`examples.<name>`, registered by
# `oskel_add_script_test`), but nothing built them for the native target, so an
# example could rely on a construct the AOT backend rejects and still ship:
# `examples/full.oskl` declared a closure that read a local before it existed,
# which the compiler resolves to a global the chunk never assigns, and
# `oskel build` refused the whole file with "global 'b' is read but never
# assigned" while the VM ran it happily (the closure was never called).
#
# Registered by CMakeLists.txt on every host the AOT backend targets. Expects:
#   -DOSKEL_EXE=<path to the oskel executable>
#   -DOSKEL_EXAMPLES=<semicolon-separated list of .oskl files>
#   -DOSKEL_BUILD_MODE=<optional `--mode` value; the default is freestanding>
#   -DOSKEL_ARGV_EXAMPLES=<optional names, without `.oskl`, that call `args()`>
#   -DOSKEL_EXPECT_NO_ARGV=<optional ON when this target has no argument vector>
#   -DOSKEL_NO_ARGV_MESSAGE=<the documented refusal, required with the above>
#
# It asserts, for each file, that `oskel build` exits 0 and writes the binary.
# It does not run the images: several examples are interactive and
# `full.oskl` prints a wall clock, so the reference output is the VM's, which
# `examples.<name>` already pins.
#
# The argument vector is the one builtin a target can genuinely lack: the
# freestanding Windows image has no command line (PHASE 10.3b), so `args()` is
# refused there by name. On such a target the guard *pins* the refusal -- the
# build must fail with the documented message and write no binary -- instead of
# skipping the example, and it fails the day the refusal stops happening, so the
# exception cannot outlive the gap it records.

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKEL_EXAMPLES)
  message(FATAL_ERROR "build_examples.cmake requires OSKEL_EXE and OSKEL_EXAMPLES")
endif()
if(OSKEL_EXPECT_NO_ARGV AND NOT DEFINED OSKEL_NO_ARGV_MESSAGE)
  message(FATAL_ERROR "OSKEL_EXPECT_NO_ARGV needs OSKEL_NO_ARGV_MESSAGE")
endif()

# The output keeps the host's executable suffix, the same way `build_binary.cmake`
# derives it: `cmake -P` does not populate `CMAKE_EXECUTABLE_SUFFIX`.
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows")
  set(exe_suffix ".exe")
else()
  set(exe_suffix "")
endif()

set(mode_args "")
if(DEFINED OSKEL_BUILD_MODE AND NOT OSKEL_BUILD_MODE STREQUAL "")
  set(mode_args "--mode" "${OSKEL_BUILD_MODE}")
endif()

set(built 0)
set(pinned 0)
foreach(script IN LISTS OSKEL_EXAMPLES)
  get_filename_component(name "${script}" NAME_WE)
  set(out "${CMAKE_CURRENT_BINARY_DIR}/example_build_${name}${exe_suffix}")
  file(REMOVE "${out}")
  execute_process(
    COMMAND "${OSKEL_EXE}" build "${script}" ${mode_args} -o "${out}"
    RESULT_VARIABLE build_exit
    OUTPUT_VARIABLE build_stdout
    ERROR_VARIABLE build_stderr
  )

  set(refuses FALSE)
  if(OSKEL_EXPECT_NO_ARGV AND name IN_LIST OSKEL_ARGV_EXAMPLES)
    set(refuses TRUE)
  endif()

  if(refuses)
    if(NOT build_exit EQUAL 65)
      message(FATAL_ERROR
        "'${name}' calls args() and this target has no argument vector, so the "
        "build must be refused with exit 65; it exited ${build_exit}. If the "
        "argument vector landed for this target (PHASE 10.3b), drop it from "
        "OSKEL_ARGV_EXAMPLES.\n--- stderr ---\n${build_stderr}")
    endif()
    if(NOT build_stderr MATCHES "${OSKEL_NO_ARGV_MESSAGE}")
      message(FATAL_ERROR
        "the refusal for '${name}' does not match '${OSKEL_NO_ARGV_MESSAGE}':"
        "\n--- stderr ---\n${build_stderr}")
    endif()
    if(EXISTS "${out}")
      message(FATAL_ERROR "oskel build wrote '${out}' despite the refusal")
    endif()
    math(EXPR pinned "${pinned} + 1")
    continue()
  endif()

  if(NOT build_exit EQUAL 0)
    message(FATAL_ERROR
      "oskel build failed for '${script}' with exit ${build_exit}\n"
      "--- stdout ---\n${build_stdout}\n--- stderr ---\n${build_stderr}")
  endif()
  if(NOT EXISTS "${out}")
    message(FATAL_ERROR "oskel build did not create '${out}' for '${script}'")
  endif()
  math(EXPR built "${built} + 1")
endforeach()

if(built EQUAL 0 AND pinned EQUAL 0)
  message(FATAL_ERROR "OSKEL_EXAMPLES was empty; the guard would pass on nothing")
endif()
message(STATUS "built ${built} example(s) with oskel build; pinned ${pinned} refusal(s)")
