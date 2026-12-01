# End-to-end test for `oskelc --strict-types` (BACKLOG item 43).
#
# The language is migrating to a strongly typed Oskel where `any` is the only
# dynamic type, so a missing annotation must not be read as "dynamic by
# default". Strict is the default and this fixture is written the old way, so it
# carries the file-level marker: the default must accept it *because it opted
# out*, and `--strict-types` must ignore the marker and reject it. The default
# rejecting an unmarked file is pinned by `oskel.errors.fn_missing_param_type`.
#
# Registered by CMakeLists.txt. Expects:
#   -DOSKELC_EXE=<path to the oskelc executable>
#   -DOSKEL_SCRIPT=<the .oskl file to compile>
#   -DOSKEL_TEST_NAME=<the CTest name, used for unique output paths>
#
# It asserts:
#   1. `oskelc --strict-types` exits 65 and names the missing annotation,
#   2. it writes no image,
#   3. `oskelc` without the flag exits 0 and writes the image, because the file
#      asked to be compiled loose.

if(NOT DEFINED OSKELC_EXE OR NOT DEFINED OSKEL_SCRIPT OR NOT DEFINED OSKEL_TEST_NAME)
  message(FATAL_ERROR "strict_types.cmake requires OSKELC_EXE, OSKEL_SCRIPT and OSKEL_TEST_NAME")
endif()

# The output paths embed the test name: parallel tests share
# `CMAKE_CURRENT_BINARY_DIR`, so a fixed name would collide.
set(strict_out "${CMAKE_CURRENT_BINARY_DIR}/${OSKEL_TEST_NAME}.strict.oskc")
set(default_out "${CMAKE_CURRENT_BINARY_DIR}/${OSKEL_TEST_NAME}.default.oskc")
file(REMOVE "${strict_out}" "${default_out}")

execute_process(
  COMMAND "${OSKELC_EXE}" --strict-types "${OSKEL_SCRIPT}" -o "${strict_out}"
  RESULT_VARIABLE strict_exit
  OUTPUT_VARIABLE strict_stdout
  ERROR_VARIABLE strict_stderr
)
if(NOT strict_exit EQUAL 65)
  message(FATAL_ERROR
    "oskelc --strict-types exited ${strict_exit}, expected 65\n--- stdout ---\n"
    "${strict_stdout}\n--- stderr ---\n${strict_stderr}")
endif()
if(NOT strict_stderr MATCHES "needs a type annotation in strict mode")
  message(FATAL_ERROR
    "the strict-mode error does not name the missing annotation:\n--- stderr ---\n"
    "${strict_stderr}")
endif()
if(EXISTS "${strict_out}")
  message(FATAL_ERROR "oskelc wrote '${strict_out}' despite the strict-mode error")
endif()

execute_process(
  COMMAND "${OSKELC_EXE}" "${OSKEL_SCRIPT}" -o "${default_out}"
  RESULT_VARIABLE default_exit
  OUTPUT_VARIABLE default_stdout
  ERROR_VARIABLE default_stderr
)
if(NOT default_exit EQUAL 0)
  message(FATAL_ERROR
    "oskelc without --strict-types exited ${default_exit}, expected 0\n--- stdout ---\n"
    "${default_stdout}\n--- stderr ---\n${default_stderr}")
endif()
if(NOT EXISTS "${default_out}")
  message(FATAL_ERROR "oskelc wrote no image for '${OSKEL_SCRIPT}'")
endif()
