# Proves the `.oskc` path honours the host requirement the image records.
#
# A requirement is selected by the modules a program imported, which is the
# compiler's knowledge, not the chunk's: the Skia bindings use the ambiguous
# `oskel_` prefix, and the socket binding uses the plain libc names (`socket`,
# `send`, ...), so the chunk alone cannot say whether it needs the shim or a
# host. The writer therefore records the requirement bits in the header, and
# this test is what keeps the two paths honest.
#
# It compares the source path and the image path for the same program. Both
# must agree on the exit code and on the diagnostic:
#
#   - when the destination can host it, both build and both binaries match;
#   - when it cannot, both fail with exit 65 and the same message.
#
# A regression that dropped the bits would let the image path emit a binary the
# source path refused -- a divergence this test turns into a failure.
#
# Expects:
#   -DOSKEL_EXE=<path to the oskel executable>
#   -DOSKELC_EXE=<path to the oskelc executable>
#   -DOSKEL_SCRIPT=<the .oskl file to build>
#   -DOSKEL_BUILD_MODE=<optional `--mode`; both invocations use it, so the
#                       verdict does not depend on the host platform's default>
#   -DEXPECTED_MESSAGE=<optional regex the refusal must match, on both paths>

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKELC_EXE OR NOT DEFINED OSKEL_SCRIPT)
  message(FATAL_ERROR
    "oskc_requirement.cmake requires OSKEL_EXE, OSKELC_EXE and OSKEL_SCRIPT")
endif()

if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows")
  set(exe_suffix ".exe")
else()
  set(exe_suffix "")
endif()

get_filename_component(name "${OSKEL_SCRIPT}" NAME_WE)
set(image "${CMAKE_CURRENT_BINARY_DIR}/${name}.oskc")
set(from_source "${CMAKE_CURRENT_BINARY_DIR}/${name}-src${exe_suffix}")
set(from_image "${CMAKE_CURRENT_BINARY_DIR}/${name}-img${exe_suffix}")
file(REMOVE "${image}" "${from_source}" "${from_image}")

set(mode_args "")
if(DEFINED OSKEL_BUILD_MODE AND NOT OSKEL_BUILD_MODE STREQUAL "")
  set(mode_args "--mode" "${OSKEL_BUILD_MODE}")
endif()
set(target_args "")
if(DEFINED OSKEL_TARGET AND NOT OSKEL_TARGET STREQUAL "")
  set(target_args "--target" "${OSKEL_TARGET}")
endif()

execute_process(
  COMMAND "${OSKELC_EXE}" -c "${OSKEL_SCRIPT}" -o "${image}"
  RESULT_VARIABLE bytecode_exit
  ERROR_VARIABLE bytecode_stderr
)
if(NOT bytecode_exit EQUAL 0)
  message(FATAL_ERROR
    "oskelc -c exited ${bytecode_exit}\n--- stderr ---\n${bytecode_stderr}")
endif()
if(NOT EXISTS "${image}")
  message(FATAL_ERROR "oskelc -c did not create '${image}'")
endif()

execute_process(
  COMMAND "${OSKELC_EXE}" "${OSKEL_SCRIPT}" ${mode_args} ${target_args}
          -o "${from_source}"
  RESULT_VARIABLE source_exit
  ERROR_VARIABLE source_stderr
)
execute_process(
  COMMAND "${OSKELC_EXE}" "${image}" ${mode_args} ${target_args}
          -o "${from_image}"
  RESULT_VARIABLE image_exit
  ERROR_VARIABLE image_stderr
)

if(NOT source_exit EQUAL image_exit)
  message(FATAL_ERROR
    "the source and .oskc paths disagree on the host requirement\n"
    "  source exit: ${source_exit}\n  image exit:  ${image_exit}\n"
    "--- source stderr ---\n${source_stderr}\n"
    "--- image stderr ---\n${image_stderr}")
endif()
if(NOT source_stderr STREQUAL image_stderr)
  message(FATAL_ERROR
    "the source and .oskc paths print different diagnostics\n"
    "--- source stderr ---\n${source_stderr}\n"
    "--- image stderr ---\n${image_stderr}")
endif()

# Without the runtime both refuse (exit 65) and write no binary. With it, both
# build and the binaries are the same file -- the image kept everything the
# lowerer reads.
if(source_exit EQUAL 0)
  if(NOT EXISTS "${from_source}" OR NOT EXISTS "${from_image}")
    message(FATAL_ERROR "both paths reported success but one wrote no binary")
  endif()
  execute_process(
    COMMAND "${CMAKE_COMMAND}" -E compare_files "${from_source}" "${from_image}"
    RESULT_VARIABLE compare_exit)
  if(NOT compare_exit EQUAL 0)
    message(FATAL_ERROR
      "the binaries built from source and from the .oskc image differ")
  endif()
elseif(NOT source_exit EQUAL 65)
  message(FATAL_ERROR
    "expected a clean refusal (exit 65), got ${source_exit}\n"
    "--- stderr ---\n${source_stderr}")
endif()

if(DEFINED EXPECTED_MESSAGE AND NOT EXPECTED_MESSAGE STREQUAL "" AND
   NOT source_stderr MATCHES "${EXPECTED_MESSAGE}")
  message(FATAL_ERROR
    "the refusal does not match '${EXPECTED_MESSAGE}'\n"
    "--- stderr ---\n${source_stderr}")
endif()
