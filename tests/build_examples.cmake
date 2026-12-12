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
#
# It asserts, for each file, that `oskel build` exits 0 and writes the binary.
# It does not run the images: several examples are interactive and
# `full.oskl` prints a wall clock, so the reference output is the VM's, which
# `examples.<name>` already pins.

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKEL_EXAMPLES)
  message(FATAL_ERROR "build_examples.cmake requires OSKEL_EXE and OSKEL_EXAMPLES")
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

if(built EQUAL 0)
  message(FATAL_ERROR "OSKEL_EXAMPLES was empty; the guard would pass on nothing")
endif()
message(STATUS "built ${built} example(s) with oskel build")
