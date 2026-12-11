# The tree stays lint-clean. `oskelint` is advisory (exit 0 with warnings), so
# the test reads its stdout: one diagnostic is a regression. `builtin-shadow`
# is off because the standard library deliberately names wrappers after the
# builtins they expose (`std.math.sqrt`, `std.thread.args`); the other two
# rules must stay silent. `tests/` is not linted: a fixture may declare an
# unused local on purpose to exercise a compiler path.
#
# Expects:
#   -DOSKELINT_EXE=<path to the oskelint executable>
#   -DROOT=<source root>

if(NOT DEFINED OSKELINT_EXE OR NOT DEFINED ROOT)
  message(FATAL_ERROR "check_oskelint_clean.cmake requires OSKELINT_EXE and ROOT")
endif()

set(files)
foreach(directory std examples tools/oskelp/src tools/oskeldoc/src)
  file(GLOB_RECURSE found "${ROOT}/${directory}/*.oskl")
  list(APPEND files ${found})
endforeach()
list(LENGTH files file_count)
if(file_count EQUAL 0)
  message(FATAL_ERROR "no .oskl files under ${ROOT}")
endif()

execute_process(
  COMMAND "${OSKELINT_EXE}" --disable builtin-shadow ${files}
  RESULT_VARIABLE lint_exit
  OUTPUT_VARIABLE lint_stdout
  ERROR_VARIABLE lint_stderr)
if(NOT lint_exit EQUAL 0)
  message(FATAL_ERROR
    "oskelint exited ${lint_exit} over the tree\n"
    "--- stdout ---\n${lint_stdout}\n--- stderr ---\n${lint_stderr}")
endif()
if(NOT lint_stdout STREQUAL "")
  message(FATAL_ERROR
    "oskelint reported diagnostics over the tree\n--- stdout ---\n${lint_stdout}")
endif()
