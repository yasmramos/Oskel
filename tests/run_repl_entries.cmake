# Feeds a session of declarations and expressions to the REPL and checks that
# each entry is parsed structurally: an expression is evaluated, and a `let` or
# `fn` declaration is compiled as a program instead of being guessed from a
# keyword list (BACKLOG §3 #17).
# Registered by CMakeLists.txt; expects:
#   -DOSKEL_EXE=<path to the oskel executable>
#   -DREPL_INPUT=<path to the file piped to the REPL>

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED REPL_INPUT)
  message(FATAL_ERROR "run_repl_entries.cmake requires OSKEL_EXE and REPL_INPUT")
endif()

execute_process(
  COMMAND "${OSKEL_EXE}"
  INPUT_FILE "${REPL_INPUT}"
  RESULT_VARIABLE actual_exit
  OUTPUT_VARIABLE repl_stdout
  ERROR_VARIABLE repl_stderr
)

if(NOT actual_exit EQUAL 0)
  message(FATAL_ERROR "REPL exited with ${actual_exit}\n${repl_stdout}\n${repl_stderr}")
endif()

# `x + 1`, `f()` and `y * 3` each print their value; the declarations do not.
foreach(expected "2\n" "5\n" "6\n")
  string(FIND "${repl_stdout}" "${expected}" found)
  if(found EQUAL -1)
    message(FATAL_ERROR "REPL output is missing '${expected}'\n--- stdout ---\n${repl_stdout}\n--- stderr ---\n${repl_stderr}")
  endif()
endforeach()

string(FIND "${repl_stdout}${repl_stderr}" "error" unexpected)
if(NOT unexpected EQUAL -1)
  message(FATAL_ERROR "REPL reported an error for a declaration or expression\n${repl_stdout}\n${repl_stderr}")
endif()
