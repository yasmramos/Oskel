# Builds the browser UI example for WebAssembly and drives the JavaScript host
# with a fake Canvas 2D context.
#
# Expects:
#   -DOSKEL_EXE=<path to oskel>
#   -DOSKEL_SCRIPT=<the .oskl file>
#   -DOSKEL_TEST_NAME=<CTest name, used for the module path>
#   -DNODE_EXE=<path to node>
#   -DWASM_RUNNER=<path to tests/run_wasm_ui_host.cjs>
#   -DWORK_DIR=<directory for the temporary module>

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKEL_SCRIPT OR NOT DEFINED OSKEL_TEST_NAME
   OR NOT DEFINED NODE_EXE OR NOT DEFINED WASM_RUNNER OR NOT DEFINED WORK_DIR)
  message(FATAL_ERROR
    "wasm_ui_host.cmake requires OSKEL_EXE, OSKEL_SCRIPT, OSKEL_TEST_NAME, NODE_EXE, WASM_RUNNER and WORK_DIR")
endif()

set(module "${WORK_DIR}/${OSKEL_TEST_NAME}.wasm")
file(REMOVE "${module}")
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
execute_process(
  COMMAND "${NODE_EXE}" "${WASM_RUNNER}" "${module}"
  RESULT_VARIABLE run_exit
  OUTPUT_VARIABLE run_stdout
  ERROR_VARIABLE run_stderr
  TIMEOUT 60
)
if(NOT run_exit EQUAL 0)
  message(FATAL_ERROR
    "the browser host check exited ${run_exit}\n--- stdout ---\n${run_stdout}\n"
    "--- stderr ---\n${run_stderr}")
endif()
if(NOT run_stdout MATCHES "ui host ok")
  message(FATAL_ERROR "the browser host check did not report success\n--- stdout ---\n${run_stdout}")
endif()
