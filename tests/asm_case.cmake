# End-to-end test for an `asm fn` program (PHASE 11).
#
# The VM cannot execute x86-64 assembly, so this runner does not compare with a
# VM run: it builds the fixture with `oskel build`, runs the binary, compares
# its stdout with a golden file, and (on ELF) asserts the image is static.
#
# Expects:
#   -DOSKEL_EXE=<path to the oskel executable>
#   -DOSKEL_SCRIPT=<the .oskl file to build>
#   -DOSKEL_EXPECTED=<the golden stdout file>
#   -DOSKEL_TEST_NAME=<the CTest name, used for a unique output path>

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKEL_SCRIPT OR NOT DEFINED OSKEL_EXPECTED
   OR NOT DEFINED OSKEL_TEST_NAME)
  message(FATAL_ERROR
    "asm_case.cmake requires OSKEL_EXE, OSKEL_SCRIPT, OSKEL_EXPECTED and OSKEL_TEST_NAME")
endif()

if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows")
  set(exe_suffix ".exe")
else()
  set(exe_suffix "")
endif()
set(out "${CMAKE_CURRENT_BINARY_DIR}/${OSKEL_TEST_NAME}${exe_suffix}")
file(REMOVE "${out}")

execute_process(
  COMMAND "${OSKEL_EXE}" build "${OSKEL_SCRIPT}" -o "${out}"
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

execute_process(
  COMMAND "${out}"
  RESULT_VARIABLE run_exit
  OUTPUT_VARIABLE run_stdout
  ERROR_VARIABLE run_stderr
)
if(NOT run_exit EQUAL 0)
  message(FATAL_ERROR
    "the generated binary exited ${run_exit}\n--- stdout ---\n${run_stdout}\n"
    "--- stderr ---\n${run_stderr}")
endif()

file(READ "${OSKEL_EXPECTED}" expected_stdout)
if(NOT run_stdout STREQUAL expected_stdout)
  message(FATAL_ERROR
    "the generated binary disagrees with the golden output\n"
    "--- expected ---\n${expected_stdout}\n--- binary ---\n${run_stdout}")
endif()

if(UNIX)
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
