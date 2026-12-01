# The VM cannot execute `asm fn`: calling one must report the limitation, not
# "undefined variable" and not a crash. The fixture's first call is `touch`.

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKEL_SCRIPT)
  message(FATAL_ERROR "asm_vm_trap.cmake requires OSKEL_EXE and OSKEL_SCRIPT")
endif()

execute_process(
  COMMAND "${OSKEL_EXE}" "${OSKEL_SCRIPT}"
  RESULT_VARIABLE run_exit
  OUTPUT_VARIABLE run_stdout
  ERROR_VARIABLE run_stderr
)
if(run_exit EQUAL 0)
  message(FATAL_ERROR "the VM unexpectedly ran an asm function\n--- stdout ---\n${run_stdout}")
endif()
if(NOT run_stderr MATCHES "asm function 'touch' requires a native build")
  message(FATAL_ERROR
    "the VM did not report the asm limitation\n--- stderr ---\n${run_stderr}")
endif()
