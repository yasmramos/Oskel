# Pins how `oskel <file>` picks the signature rule (BACKLOG item 43).
#
# The rule is strict by default, a file opts out once with a leading
# `// oskel: loose-types` comment, and the two flags override the file for one
# run: `--strict-types` ignores the marker and `--loose-types` accepts an
# unmarked file. All three are pinned here because the escape is what lets `std`
# and the corpus migrate file by file, so a flag that stopped overriding the
# marker would silently widen or narrow the rule.
#
# Registered by CMakeLists.txt. Expects:
#   -DOSKEL_EXE=<path to the oskel executable>

if(NOT DEFINED OSKEL_EXE)
  message(FATAL_ERROR "run_type_rule_case.cmake requires OSKEL_EXE")
endif()

set(work "${CMAKE_CURRENT_BINARY_DIR}/type_rule")
file(MAKE_DIRECTORY "${work}")
file(WRITE "${work}/marked.oskl"
     "// oskel: loose-types -- the escape this test pins\nfn add(a, b) { return a + b; }\nprint(add(1, 2));\n")
file(WRITE "${work}/unmarked.oskl"
     "fn add(a, b) { return a + b; }\nprint(add(1, 2));\n")
file(WRITE "${work}/annotated.oskl"
     "fn add(a: int, b: int): int { return a + b; }\nprint(add(1, 2));\n")

function(expect_run expected_exit expected_stdout)
  set(args ${ARGN})
  execute_process(
    COMMAND "${OSKEL_EXE}" ${args}
    RESULT_VARIABLE code
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err)
  if(NOT code EQUAL expected_exit)
    message(FATAL_ERROR
      "`oskel ${args}` exited ${code}, expected ${expected_exit}\n"
      "--- stdout ---\n${out}\n--- stderr ---\n${err}")
  endif()
  if(NOT out STREQUAL expected_stdout)
    message(FATAL_ERROR
      "`oskel ${args}` printed '${out}', expected '${expected_stdout}'\n"
      "--- stderr ---\n${err}")
  endif()
  if(expected_exit EQUAL 65 AND NOT err MATCHES "needs a type annotation in strict mode")
    message(FATAL_ERROR
      "`oskel ${args}` failed without naming the missing annotation:\n${err}")
  endif()
endfunction()

# An annotated file needs no escape, and a loose run still accepts it.
expect_run(0 "3\n" "${work}/annotated.oskl")
expect_run(0 "3\n" --loose-types "${work}/annotated.oskl")

# Strict is the default: the unmarked file is rejected, the marked one is not.
expect_run(65 "" "${work}/unmarked.oskl")
expect_run(0 "3\n" "${work}/marked.oskl")

# The flags override the file: strict ignores the marker, loose accepts the
# unmarked file. `-c` runs the same rule, so the marker works under `--check`.
expect_run(65 "" --strict-types "${work}/marked.oskl")
expect_run(0 "3\n" --loose-types "${work}/unmarked.oskl")
expect_run(0 "" -c "${work}/marked.oskl")
expect_run(65 "" -c "${work}/unmarked.oskl")
