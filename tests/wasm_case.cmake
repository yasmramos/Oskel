# End-to-end test for the WebAssembly backend (PHASE 9).
#
# Compiles a .oskl program to a `.wasm` module with
# `oskel build --target wasm32-freestanding-wasm`, runs it under Node with the
# host module (`hosts/wasm/oskel_host.mjs` or the WASI adapter), and compares
# its output with the development VM's, byte for byte.
#
# Expects:
#   -DOSKEL_EXE=<path to the oskel executable>
#   -DOSKEL_SCRIPT=<the .oskl file to build>
#   -DOSKEL_TEST_NAME=<the CTest name, used for unique output paths>
#   -DNODE_EXE=<path to node>
#   -DWASM_RUNNER=<path to tests/run_wasm.cjs>
#   -DWORK_DIR=<directory for the temporary module and outputs>
# Optional:
#   -DWASM_EXPECTED_EXIT=<code the VM and the module must exit with; 0 by default>
#   -DWASM_EXPECTED_MESSAGE=<regex the module's stderr must match; empty means "any">
#   -DWASM_ARGS=<script arguments passed to both the VM and the module>
#   -DWASM_STDIN=<file fed to stdin of both runs>
#   -DWASM_REQUIRE_SLEEP_MS=<minimum host sleep the module must request>

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKEL_SCRIPT OR NOT DEFINED OSKEL_TEST_NAME
   OR NOT DEFINED NODE_EXE OR NOT DEFINED WASM_RUNNER OR NOT DEFINED WORK_DIR)
  message(FATAL_ERROR
    "wasm_case.cmake requires OSKEL_EXE, OSKEL_SCRIPT, OSKEL_TEST_NAME, NODE_EXE, WASM_RUNNER and WORK_DIR")
endif()

if(DEFINED WASM_EXPECTED_EXIT)
  set(expected_exit "${WASM_EXPECTED_EXIT}")
else()
  set(expected_exit 0)
endif()

set(module "${WORK_DIR}/${OSKEL_TEST_NAME}.wasm")
set(vm_stdout "${WORK_DIR}/${OSKEL_TEST_NAME}.vm.out")
set(wasm_stdout "${WORK_DIR}/${OSKEL_TEST_NAME}.wasm.out")
set(wasm_stderr "${WORK_DIR}/${OSKEL_TEST_NAME}.wasm.err")
file(REMOVE "${module}" "${vm_stdout}" "${wasm_stdout}" "${wasm_stderr}")

if(DEFINED WASM_VM_TIMEOUT)
  set(vm_timeout "${WASM_VM_TIMEOUT}")
else()
  set(vm_timeout 60)
endif()
set(vm_options OUTPUT_FILE "${vm_stdout}" TIMEOUT "${vm_timeout}")
if(DEFINED WASM_STDIN AND NOT WASM_STDIN STREQUAL "")
  list(APPEND vm_options INPUT_FILE "${WASM_STDIN}")
endif()
execute_process(
  COMMAND "${OSKEL_EXE}" "${OSKEL_SCRIPT}" ${WASM_ARGS}
  RESULT_VARIABLE vm_exit
  ${vm_options}
)
if(NOT vm_exit EQUAL expected_exit)
  message(FATAL_ERROR
    "the VM exited ${vm_exit}, expected ${expected_exit}")
endif()

execute_process(
  COMMAND "${OSKEL_EXE}" build --target wasm32-freestanding-wasm "${OSKEL_SCRIPT}" -o "${module}"
  RESULT_VARIABLE build_exit
  OUTPUT_VARIABLE build_stdout
  ERROR_VARIABLE build_stderr
)
if(NOT build_exit EQUAL 0)
  message(FATAL_ERROR
    "the WebAssembly build exited ${build_exit}\n--- stdout ---\n${build_stdout}\n"
    "--- stderr ---\n${build_stderr}")
endif()
if(NOT EXISTS "${module}")
  message(FATAL_ERROR "oskel build did not create '${module}'")
endif()

set(wasm_options OUTPUT_FILE "${wasm_stdout}" ERROR_FILE "${wasm_stderr}" TIMEOUT 60)
if(DEFINED WASM_STDIN AND NOT WASM_STDIN STREQUAL "")
  list(APPEND wasm_options INPUT_FILE "${WASM_STDIN}")
endif()
if(DEFINED WASM_REQUIRE_SLEEP_MS AND NOT WASM_REQUIRE_SLEEP_MS STREQUAL "")
  set(ENV{OSKEL_WASM_REQUIRE_SLEEP_MS} "${WASM_REQUIRE_SLEEP_MS}")
endif()
execute_process(
  COMMAND "${NODE_EXE}" "${WASM_RUNNER}" "${module}" ${WASM_ARGS}
  RESULT_VARIABLE wasm_exit
  ${wasm_options}
)
file(READ "${vm_stdout}" vm_text)
file(READ "${wasm_stdout}" wasm_text)
file(READ "${wasm_stderr}" wasm_error_text)
if(NOT wasm_exit EQUAL expected_exit)
  message(FATAL_ERROR
    "the WebAssembly module exited ${wasm_exit}, expected ${expected_exit}\n"
    "--- stdout ---\n${wasm_text}\n"
    "--- stderr ---\n${wasm_error_text}")
endif()
if(NOT wasm_text STREQUAL vm_text)
  message(FATAL_ERROR
    "the WebAssembly module disagrees with the VM\n"
    "--- vm ---\n${vm_text}\n--- wasm ---\n${wasm_text}\n"
    "--- wasm stderr ---\n${wasm_error_text}")
endif()
# The module reports a runtime error without the VM's `FILE:LINE:COL:` prefix,
# so a fatal fixture pins the message itself rather than comparing the streams.
if(DEFINED WASM_EXPECTED_MESSAGE AND NOT WASM_EXPECTED_MESSAGE STREQUAL "")
  if(NOT wasm_error_text MATCHES "${WASM_EXPECTED_MESSAGE}")
    message(FATAL_ERROR
      "the WebAssembly module does not report the expected error\n"
      "--- expected (regex) ---\n${WASM_EXPECTED_MESSAGE}\n"
      "--- stderr ---\n${wasm_error_text}")
  endif()
endif()
