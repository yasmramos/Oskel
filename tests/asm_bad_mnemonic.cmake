# A mnemonic the x86-64 assembler does not know is a clean build failure with
# the instruction's source position, never a silently mis-encoded binary.

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKEL_SCRIPT OR NOT DEFINED OSKEL_TEST_NAME)
  message(FATAL_ERROR "asm_bad_mnemonic.cmake requires OSKEL_EXE, OSKEL_SCRIPT and OSKEL_TEST_NAME")
endif()

set(out "${CMAKE_CURRENT_BINARY_DIR}/${OSKEL_TEST_NAME}")
file(REMOVE "${out}")

execute_process(
  COMMAND "${OSKEL_EXE}" build "${OSKEL_SCRIPT}" -o "${out}"
  RESULT_VARIABLE build_exit
  OUTPUT_VARIABLE build_stdout
  ERROR_VARIABLE build_stderr
)
if(NOT build_exit EQUAL 65)
  message(FATAL_ERROR "expected exit 65, got ${build_exit}\n--- stderr ---\n${build_stderr}")
endif()
if(NOT build_stderr MATCHES "unknown mnemonic 'foo'")
  message(FATAL_ERROR
    "the diagnostic does not name the unknown mnemonic\n--- stderr ---\n${build_stderr}")
endif()
if(EXISTS "${out}")
  message(FATAL_ERROR "a rejected build left '${out}' behind")
endif()
