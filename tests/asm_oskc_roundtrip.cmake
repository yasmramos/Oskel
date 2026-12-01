# Proves the `.oskc` round trip carries `asm fn` bodies (PHASE 13).
#
# The VM cannot execute a body, so this runner does not compare with a VM run:
# it writes the image with `oskelc -c`, builds a binary from that image with
# `oskelc <image>`, runs it, and compares its stdout with the same golden file
# the source build uses. A serializer that dropped the body would fail here
# even though the source path still worked.

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKELC_EXE OR NOT DEFINED OSKEL_SCRIPT
   OR NOT DEFINED OSKEL_EXPECTED OR NOT DEFINED OSKEL_TEST_NAME)
  message(FATAL_ERROR
    "asm_oskc_roundtrip.cmake requires OSKEL_EXE, OSKELC_EXE, OSKEL_SCRIPT, "
    "OSKEL_EXPECTED and OSKEL_TEST_NAME")
endif()

if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows")
  set(exe_suffix ".exe")
else()
  set(exe_suffix "")
endif()
set(image "${CMAKE_CURRENT_BINARY_DIR}/${OSKEL_TEST_NAME}.oskc")
set(out "${CMAKE_CURRENT_BINARY_DIR}/${OSKEL_TEST_NAME}${exe_suffix}")
file(REMOVE "${image}" "${out}")

execute_process(
  COMMAND "${OSKELC_EXE}" -c "${OSKEL_SCRIPT}" -o "${image}"
  RESULT_VARIABLE compile_exit
  OUTPUT_VARIABLE compile_stdout
  ERROR_VARIABLE compile_stderr
)
if(NOT compile_exit EQUAL 0)
  message(FATAL_ERROR
    "oskelc -c exited ${compile_exit}\n--- stdout ---\n${compile_stdout}\n"
    "--- stderr ---\n${compile_stderr}")
endif()
if(NOT EXISTS "${image}")
  message(FATAL_ERROR "oskelc -c did not create '${image}'")
endif()

execute_process(
  COMMAND "${OSKELC_EXE}" "${image}" -o "${out}"
  RESULT_VARIABLE build_exit
  OUTPUT_VARIABLE build_stdout
  ERROR_VARIABLE build_stderr
)
if(NOT build_exit EQUAL 0)
  message(FATAL_ERROR
    "oskelc <image> exited ${build_exit}\n--- stdout ---\n${build_stdout}\n"
    "--- stderr ---\n${build_stderr}")
endif()

execute_process(
  COMMAND "${out}"
  RESULT_VARIABLE run_exit
  OUTPUT_VARIABLE run_stdout
  ERROR_VARIABLE run_stderr
)
if(NOT run_exit EQUAL 0)
  message(FATAL_ERROR
    "the image-built binary exited ${run_exit}\n--- stdout ---\n${run_stdout}\n"
    "--- stderr ---\n${run_stderr}")
endif()

file(READ "${OSKEL_EXPECTED}" expected_stdout)
if(NOT run_stdout STREQUAL expected_stdout)
  message(FATAL_ERROR
    "the image-built binary disagrees with the golden output\n"
    "--- expected ---\n${expected_stdout}\n--- binary ---\n${run_stdout}")
endif()
