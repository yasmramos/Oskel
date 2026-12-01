# Rejection test for `asm fn` on the WebAssembly backend (PHASE 11).
#
# WebAssembly has no inline assembly, so a *used* `asm fn` must fail the build
# with exit 65 and a dedicated message -- never emit a module that silently
# diverges. An unused declaration stays harmless and is covered separately.

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKEL_SCRIPT OR NOT DEFINED OSKEL_TEST_NAME)
  message(FATAL_ERROR "asm_wasm_reject.cmake requires OSKEL_EXE, OSKEL_SCRIPT and OSKEL_TEST_NAME")
endif()

set(out "${CMAKE_CURRENT_BINARY_DIR}/${OSKEL_TEST_NAME}.wasm")
file(REMOVE "${out}")

execute_process(
  COMMAND "${OSKEL_EXE}" build "${OSKEL_SCRIPT}" --target wasm32-freestanding-wasm -o "${out}"
  RESULT_VARIABLE build_exit
  OUTPUT_VARIABLE build_stdout
  ERROR_VARIABLE build_stderr
)
if(build_exit EQUAL 0)
  message(FATAL_ERROR
    "oskel build unexpectedly accepted an asm function for WebAssembly\n"
    "--- stdout ---\n${build_stdout}")
endif()
if(NOT build_exit EQUAL 65)
  message(FATAL_ERROR "expected exit 65, got ${build_exit}\n--- stderr ---\n${build_stderr}")
endif()
if(NOT build_stderr MATCHES "asm function '.*' is only available for x86-64 native targets")
  message(FATAL_ERROR
    "the diagnostic does not name the asm limitation\n--- stderr ---\n${build_stderr}")
endif()
if(EXISTS "${out}")
  message(FATAL_ERROR "a rejected WebAssembly build left '${out}' behind")
endif()
