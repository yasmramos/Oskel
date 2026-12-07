# End-to-end test for the `oskelint` command-line tool.
#
# Runs the binary on a real file and checks the whole contract: the exit code
# (0, a lint warning is not an error), the formatted diagnostic (file:line:col,
# the message and the rule in brackets) and the rule name. The unit test
# (`oskelint_test`) pins the rule's behaviour; this one pins the CLI around it.
#
# Expects:
#   -DOSKELINT_EXE=<path to the oskelint executable>
#   -DOSKELINT_SCRIPT=<the .oskl file to lint>

if(NOT DEFINED OSKELINT_EXE OR NOT DEFINED OSKELINT_SCRIPT)
  message(FATAL_ERROR "run_oskelint_cli.cmake requires OSKELINT_EXE and OSKELINT_SCRIPT")
endif()

execute_process(
  COMMAND "${OSKELINT_EXE}" "${OSKELINT_SCRIPT}"
  RESULT_VARIABLE lint_exit
  OUTPUT_VARIABLE lint_stdout
  ERROR_VARIABLE lint_stderr
)

# A lint warning must not fail the build: the tool exits 0 so it can sit in a
# CI step without turning every advisory into a red job.
if(NOT lint_exit EQUAL 0)
  message(FATAL_ERROR
    "oskelint exited ${lint_exit}, expected 0\n"
    "--- stdout ---\n${lint_stdout}\n--- stderr ---\n${lint_stderr}")
endif()

# The fixture is the AOT shadow fixture: it declares `var len = 3;` and
# `var len = (x) => 42;`, so the tool must report the shadow twice, in source
# order. Reusing it keeps one definition of "a shadow" for both the compiler
# tests and the linter test.
set(expected_count 2)
string(REGEX MATCHALL "\\[builtin-shadow\\]" found "${lint_stdout}")
list(LENGTH found count)
if(NOT count EQUAL expected_count)
  message(FATAL_ERROR
    "oskelint reported ${count} builtin-shadow diagnostic(s), expected ${expected_count}\n"
    "--- stdout ---\n${lint_stdout}")
endif()

# The formatted line is `path:line:col: warning: 'len' shadows the builtin 'len'
# [builtin-shadow]`. The path is whatever the caller passed, so it is not
# matched; the shape is.
if(NOT lint_stdout MATCHES ":[0-9]+:[0-9]+: warning: 'len' shadows the builtin 'len' \\[builtin-shadow\\]")
  message(FATAL_ERROR
    "oskelint did not print the expected diagnostic shape\n"
    "--- stdout ---\n${lint_stdout}")
endif()

# The same file, through the re-export idiom, must be silent: `std.sys` exports
# its builtins this way, so a false positive here would report the standard
# library against itself.
# Written beside the script's caller, never in the source tree.
set(reexport_file "${CMAKE_CURRENT_BINARY_DIR}/oskelint_cli_reexport.oskl")
file(WRITE "${reexport_file}" "let time = time;\nprint(time);\n")
execute_process(
  COMMAND "${OSKELINT_EXE}" "${reexport_file}"
  RESULT_VARIABLE reexport_exit
  OUTPUT_VARIABLE reexport_stdout
  ERROR_VARIABLE reexport_stderr
)
file(REMOVE "${reexport_file}")
if(NOT reexport_exit EQUAL 0)
  message(FATAL_ERROR "oskelint exited ${reexport_exit} on the re-export idiom, expected 0")
endif()
if(NOT reexport_stdout STREQUAL "")
  message(FATAL_ERROR
    "oskelint reported the re-export idiom, which is not a shadow\n"
    "--- stdout ---\n${reexport_stdout}")
endif()

# An imported class name is a valid annotation: the linter installs the same
# module probes the compiler uses, so it accepts exactly the programs `oskel`
# accepts. Without them the file below fails with "unknown type name".
# Written beside the script's caller, never in the source tree.
set(typed_file "${CMAKE_CURRENT_BINARY_DIR}/oskelint_cli_typed.oskl")
file(WRITE "${typed_file}"
  "import std.http.Request;\n"
  "\n"
  "fn describe(r: Request): string {\n"
  "  return r.method + \" \" + r.target;\n"
  "}\n"
  "\n"
  "print(describe(Request(\"GET\", \"/\")));\n")
execute_process(
  COMMAND "${OSKELINT_EXE}" "${typed_file}"
  RESULT_VARIABLE typed_exit
  OUTPUT_VARIABLE typed_stdout
  ERROR_VARIABLE typed_stderr
)
file(REMOVE "${typed_file}")
if(NOT typed_exit EQUAL 0)
  message(FATAL_ERROR
    "oskelint exited ${typed_exit} on a file annotated with an imported class, expected 0\n"
    "--- stdout ---\n${typed_stdout}\n--- stderr ---\n${typed_stderr}")
endif()
if(NOT typed_stdout STREQUAL "")
  message(FATAL_ERROR
    "oskelint reported a file annotated with an imported class, which is legal\n"
    "--- stdout ---\n${typed_stdout}")
endif()

# `--list-rules` is the tool's contract with a caller that filters diagnostics:
# every rule the walker can emit must be named, one per line.
execute_process(
  COMMAND "${OSKELINT_EXE}" --list-rules
  RESULT_VARIABLE rules_exit
  OUTPUT_VARIABLE rules_stdout
  ERROR_VARIABLE rules_stderr
)
if(NOT rules_exit EQUAL 0)
  message(FATAL_ERROR "oskelint --list-rules exited ${rules_exit}, expected 0")
endif()
string(REPLACE "\n" ";" rules_list "${rules_stdout}")
list(REMOVE_ITEM rules_list "")
set(expected_rules builtin-shadow unused-declaration var-never-reassigned truthy-condition)
if(NOT rules_list STREQUAL expected_rules)
  message(FATAL_ERROR
    "oskelint --list-rules printed ${rules_list}, expected ${expected_rules}")
endif()

# The two new rules on a real file: an unused local and a `var` that is read
# but never reassigned. `kept` is reassigned, so it must stay silent.
set(rules_file "${CMAKE_CURRENT_BINARY_DIR}/oskelint_cli_rules.oskl")
file(WRITE "${rules_file}"
  "fn f(): void {\n"
  "  var kept = 1;\n"
  "  kept = 2;\n"
  "  print(kept);\n"
  "  var never = 3;\n"
  "  print(never);\n"
  "  let unused = 4;\n"
  "}\n")
execute_process(
  COMMAND "${OSKELINT_EXE}" "${rules_file}"
  RESULT_VARIABLE rules_lint_exit
  OUTPUT_VARIABLE rules_lint_stdout
  ERROR_VARIABLE rules_lint_stderr
)
if(NOT rules_lint_exit EQUAL 0)
  message(FATAL_ERROR
    "oskelint exited ${rules_lint_exit} on the new-rule fixture, expected 0\n"
    "--- stdout ---\n${rules_lint_stdout}\n--- stderr ---\n${rules_lint_stderr}")
endif()
string(REGEX MATCHALL "\\[var-never-reassigned\\]" var_found "${rules_lint_stdout}")
list(LENGTH var_found var_count)
if(NOT var_count EQUAL 1)
  message(FATAL_ERROR
    "oskelint reported ${var_count} var-never-reassigned diagnostic(s), expected 1\n"
    "--- stdout ---\n${rules_lint_stdout}")
endif()
string(REGEX MATCHALL "\\[unused-declaration\\]" unused_found "${rules_lint_stdout}")
list(LENGTH unused_found unused_count)
if(NOT unused_count EQUAL 1)
  message(FATAL_ERROR
    "oskelint reported ${unused_count} unused-declaration diagnostic(s), expected 1\n"
    "--- stdout ---\n${rules_lint_stdout}")
endif()
if(NOT rules_lint_stdout MATCHES "'never' is declared 'var' but never reassigned; use 'let' \\[var-never-reassigned\\]")
  message(FATAL_ERROR
    "oskelint did not print the expected var-never-reassigned message\n"
    "--- stdout ---\n${rules_lint_stdout}")
endif()

# `--fix` rewrites the `var` the rule named and deletes the unused declaration
# whose initializer is a literal; `kept` keeps its keyword.
execute_process(
  COMMAND "${OSKELINT_EXE}" --fix "${rules_file}"
  RESULT_VARIABLE fix_exit
  OUTPUT_VARIABLE fix_stdout
  ERROR_VARIABLE fix_stderr
)
if(NOT fix_exit EQUAL 0)
  message(FATAL_ERROR
    "oskelint --fix exited ${fix_exit}, expected 0\n"
    "--- stdout ---\n${fix_stdout}\n--- stderr ---\n${fix_stderr}")
endif()
if(fix_stdout MATCHES "\\[var-never-reassigned\\]")
  message(FATAL_ERROR
    "oskelint --fix left the fixed diagnostic in its output\n"
    "--- stdout ---\n${fix_stdout}")
endif()
if(fix_stdout MATCHES "\\[unused-declaration\\]")
  message(FATAL_ERROR
    "oskelint --fix left a diagnostic whose declaration it removed\n"
    "--- stdout ---\n${fix_stdout}")
endif()
file(READ "${rules_file}" fixed_text)
if(fixed_text MATCHES "let unused = 4;")
  message(FATAL_ERROR
    "oskelint --fix kept a literal-initialized unused declaration\n"
    "--- file ---\n${fixed_text}")
endif()
if(NOT fixed_text MATCHES "let never = 3;")
  message(FATAL_ERROR
    "oskelint --fix did not rewrite the never-reassigned var\n"
    "--- file ---\n${fixed_text}")
endif()
if(NOT fixed_text MATCHES "var kept = 1;")
  message(FATAL_ERROR
    "oskelint --fix rewrote a var that is reassigned\n"
    "--- file ---\n${fixed_text}")
endif()
if(fixed_text MATCHES "var never")
  message(FATAL_ERROR
    "oskelint --fix left the old keyword beside the declaration\n"
    "--- file ---\n${fixed_text}")
endif()

# A second run is a no-op: the fix is idempotent.
execute_process(
  COMMAND "${OSKELINT_EXE}" --fix "${rules_file}"
  RESULT_VARIABLE fix_again_exit
  OUTPUT_VARIABLE fix_again_stdout
  ERROR_VARIABLE fix_again_stderr
)
file(READ "${rules_file}" fixed_again_text)
file(REMOVE "${rules_file}")
if(NOT fix_again_exit EQUAL 0)
  message(FATAL_ERROR "oskelint --fix exited ${fix_again_exit} on the second run, expected 0")
endif()
if(NOT fixed_again_text STREQUAL fixed_text)
  message(FATAL_ERROR
    "oskelint --fix is not idempotent\n"
    "--- first ---\n${fixed_text}\n--- second ---\n${fixed_again_text}")
endif()

# A project turns a rule off in the `[lint]` table of its `oskel.toml`, and the
# nearest manifest wins: the linter walks up from the file's directory, so a
# nested package can differ from its parent. `--enable` overrides the config and
# `--disable` adds to it. A bad config is a usage error (64), never a silent
# run with the default rules.
set(config_dir "${CMAKE_CURRENT_BINARY_DIR}/oskelint_cli_config")
file(MAKE_DIRECTORY "${config_dir}/src")
file(WRITE "${config_dir}/oskel.toml"
  "[package]\n"
  "name = \"lintproj\"\n"
  "version = \"0.1.0\"\n"
  "\n"
  "[lint]\n"
  "disabled = [\"var-never-reassigned\"]\n")
file(WRITE "${config_dir}/src/x.oskl"
  "fn f(): void {\n"
  "  var never = 1;\n"
  "  print(never);\n"
  "  let unused = 2;\n"
  "}\n")

execute_process(
  COMMAND "${OSKELINT_EXE}" "${config_dir}/src/x.oskl"
  RESULT_VARIABLE config_exit
  OUTPUT_VARIABLE config_stdout
  ERROR_VARIABLE config_stderr)
if(NOT config_exit EQUAL 0)
  message(FATAL_ERROR
    "oskelint exited ${config_exit} with a project config, expected 0\n"
    "--- stdout ---\n${config_stdout}\n--- stderr ---\n${config_stderr}")
endif()
if(config_stdout MATCHES "\\[var-never-reassigned\\]")
  message(FATAL_ERROR
    "oskelint ignored the [lint] table of oskel.toml\n"
    "--- stdout ---\n${config_stdout}")
endif()
if(NOT config_stdout MATCHES "\\[unused-declaration\\]")
  message(FATAL_ERROR
    "oskelint dropped a rule the config did not disable\n"
    "--- stdout ---\n${config_stdout}")
endif()

# `--enable` overrides the manifest for one run.
execute_process(
  COMMAND "${OSKELINT_EXE}" --enable var-never-reassigned "${config_dir}/src/x.oskl"
  RESULT_VARIABLE enable_exit
  OUTPUT_VARIABLE enable_stdout
  ERROR_VARIABLE enable_stderr)
if(NOT enable_exit EQUAL 0)
  message(FATAL_ERROR "oskelint --enable exited ${enable_exit}, expected 0")
endif()
if(NOT enable_stdout MATCHES "\\[var-never-reassigned\\]")
  message(FATAL_ERROR
    "oskelint --enable did not override the project config\n"
    "--- stdout ---\n${enable_stdout}")
endif()

# The nearest manifest wins: the nested one disables the other rule, so only
# the `var` diagnostic survives.
file(WRITE "${config_dir}/src/oskel.toml"
  "[package]\n"
  "name = \"nested\"\n"
  "version = \"0.1.0\"\n"
  "\n"
  "[lint]\n"
  "disabled = [\"unused-declaration\"]\n")
execute_process(
  COMMAND "${OSKELINT_EXE}" "${config_dir}/src/x.oskl"
  RESULT_VARIABLE nested_exit
  OUTPUT_VARIABLE nested_stdout
  ERROR_VARIABLE nested_stderr)
if(NOT nested_exit EQUAL 0)
  message(FATAL_ERROR "oskelint exited ${nested_exit} with a nested manifest, expected 0")
endif()
if(nested_stdout MATCHES "\\[unused-declaration\\]")
  message(FATAL_ERROR
    "oskelint used the parent manifest instead of the nearest one\n"
    "--- stdout ---\n${nested_stdout}")
endif()
if(NOT nested_stdout MATCHES "\\[var-never-reassigned\\]")
  message(FATAL_ERROR
    "oskelint lost the rule the nested manifest did not disable\n"
    "--- stdout ---\n${nested_stdout}")
endif()
file(REMOVE "${config_dir}/src/oskel.toml")

# An unknown rule is a configuration error, not a silently ignored line.
file(WRITE "${config_dir}/oskel.toml"
  "[lint]\n"
  "disabled = [\"nope\"]\n")
execute_process(
  COMMAND "${OSKELINT_EXE}" "${config_dir}/src/x.oskl"
  RESULT_VARIABLE bad_config_exit
  OUTPUT_VARIABLE bad_config_stdout
  ERROR_VARIABLE bad_config_stderr)
if(NOT bad_config_exit EQUAL 64)
  message(FATAL_ERROR
    "oskelint exited ${bad_config_exit} on an unknown rule, expected 64\n"
    "--- stderr ---\n${bad_config_stderr}")
endif()
if(NOT bad_config_stderr MATCHES "unknown rule 'nope'")
  message(FATAL_ERROR
    "oskelint did not name the unknown rule\n"
    "--- stderr ---\n${bad_config_stderr}")
endif()

# A `[lint]` table whose `disabled` is not an array is reported the same way.
file(WRITE "${config_dir}/oskel.toml"
  "[lint]\n"
  "disabled = \"var-never-reassigned\"\n")
execute_process(
  COMMAND "${OSKELINT_EXE}" "${config_dir}/src/x.oskl"
  RESULT_VARIABLE bad_shape_exit
  OUTPUT_VARIABLE bad_shape_stdout
  ERROR_VARIABLE bad_shape_stderr)
if(NOT bad_shape_exit EQUAL 64)
  message(FATAL_ERROR
    "oskelint exited ${bad_shape_exit} on a malformed [lint], expected 64\n"
    "--- stderr ---\n${bad_shape_stderr}")
endif()
# `truthy-condition` is opt-in: silent by default, `--enable` turns it on for
# one run, `[lint] enabled` turns it on for the project, and `--disable`
# overrides the manifest again. The previous case left a malformed manifest, so
# start from an empty `[lint]` table.
file(WRITE "${config_dir}/oskel.toml" "[lint]\n")
file(WRITE "${config_dir}/src/truthy.oskl"
  "fn check(xs: array): void {\n"
  "  if (xs) {\n"
  "    print(\"yes\");\n"
  "  }\n"
  "}\n"
  "check([]);\n")
execute_process(
  COMMAND "${OSKELINT_EXE}" "${config_dir}/src/truthy.oskl"
  RESULT_VARIABLE truthy_default_exit
  OUTPUT_VARIABLE truthy_default_stdout
  ERROR_VARIABLE truthy_default_stderr)
if(NOT truthy_default_exit EQUAL 0)
  message(FATAL_ERROR "oskelint exited ${truthy_default_exit} on the opt-in fixture, expected 0")
endif()
if(NOT truthy_default_stdout STREQUAL "")
  message(FATAL_ERROR
    "oskelint reported the opt-in truthy-condition rule without being asked\n"
    "--- stdout ---\n${truthy_default_stdout}")
endif()
execute_process(
  COMMAND "${OSKELINT_EXE}" --enable truthy-condition "${config_dir}/src/truthy.oskl"
  RESULT_VARIABLE truthy_enabled_exit
  OUTPUT_VARIABLE truthy_enabled_stdout
  ERROR_VARIABLE truthy_enabled_stderr)
if(NOT truthy_enabled_exit EQUAL 0)
  message(FATAL_ERROR "oskelint --enable truthy-condition exited ${truthy_enabled_exit}, expected 0")
endif()
if(NOT truthy_enabled_stdout MATCHES "\\[truthy-condition\\]")
  message(FATAL_ERROR
    "oskelint --enable truthy-condition did not report the condition\n"
    "--- stdout ---\n${truthy_enabled_stdout}")
endif()
if(NOT truthy_enabled_stdout MATCHES "always truthy in Oskel")
  message(FATAL_ERROR
    "oskelint did not explain why the condition is always truthy\n"
    "--- stdout ---\n${truthy_enabled_stdout}")
endif()
file(WRITE "${config_dir}/oskel.toml"
  "[lint]\n"
  "enabled = [\"truthy-condition\"]\n")
execute_process(
  COMMAND "${OSKELINT_EXE}" "${config_dir}/src/truthy.oskl"
  RESULT_VARIABLE truthy_manifest_exit
  OUTPUT_VARIABLE truthy_manifest_stdout
  ERROR_VARIABLE truthy_manifest_stderr)
if(NOT truthy_manifest_exit EQUAL 0)
  message(FATAL_ERROR "oskelint exited ${truthy_manifest_exit} with [lint] enabled, expected 0")
endif()
if(NOT truthy_manifest_stdout MATCHES "\\[truthy-condition\\]")
  message(FATAL_ERROR
    "oskelint ignored [lint] enabled = [\"truthy-condition\"]\n"
    "--- stdout ---\n${truthy_manifest_stdout}")
endif()
execute_process(
  COMMAND "${OSKELINT_EXE}" --disable truthy-condition "${config_dir}/src/truthy.oskl"
  RESULT_VARIABLE truthy_disabled_exit
  OUTPUT_VARIABLE truthy_disabled_stdout
  ERROR_VARIABLE truthy_disabled_stderr)
if(NOT truthy_disabled_exit EQUAL 0)
  message(FATAL_ERROR "oskelint --disable truthy-condition exited ${truthy_disabled_exit}, expected 0")
endif()
if(NOT truthy_disabled_stdout STREQUAL "")
  message(FATAL_ERROR
    "oskelint --disable did not override [lint] enabled\n"
    "--- stdout ---\n${truthy_disabled_stdout}")
endif()
file(REMOVE_RECURSE "${config_dir}")

# An unknown rule on the command line is rejected before any file is read.
execute_process(
  COMMAND "${OSKELINT_EXE}" --disable nope "${OSKELINT_SCRIPT}"
  RESULT_VARIABLE bad_rule_exit
  OUTPUT_VARIABLE bad_rule_stdout
  ERROR_VARIABLE bad_rule_stderr)
if(NOT bad_rule_exit EQUAL 64)
  message(FATAL_ERROR
    "oskelint --disable nope exited ${bad_rule_exit}, expected 64\n"
    "--- stderr ---\n${bad_rule_stderr}")
endif()

# `--fix` also deletes a provably unused declaration: a literal, an aggregate
# of literals, a lambda or no initializer has no observable effect. A call is
# not removable, and a multi-line initializer is left alone because the edit
# cannot see where the statement ends.
set(unused_file "${CMAKE_CURRENT_BINARY_DIR}/oskelint_cli_unused.oskl")
file(WRITE "${unused_file}"
  "fn g(): int { return 1; }\n"
  "\n"
  "fn f(): void {\n"
  "  let unused = 1;\n"
  "  let kept = g();\n"
  "  print(kept);\n"
  "  var unusedVar;\n"
  "  let unusedCall = g();\n"
  "  let unusedLambda = () => {\n"
  "    return 1;\n"
  "  };\n"
  "}\n"
  "\n"
  "f();\n")
execute_process(
  COMMAND "${OSKELINT_EXE}" --fix "${unused_file}"
  RESULT_VARIABLE unused_exit
  OUTPUT_VARIABLE unused_stdout
  ERROR_VARIABLE unused_stderr)
if(NOT unused_exit EQUAL 0)
  message(FATAL_ERROR
    "oskelint --fix exited ${unused_exit} on the unused fixture, expected 0\n"
    "--- stdout ---\n${unused_stdout}\n--- stderr ---\n${unused_stderr}")
endif()
file(READ "${unused_file}" unused_text)
if(unused_text MATCHES "let unused = 1;")
  message(FATAL_ERROR
    "oskelint --fix kept a literal-initialized unused declaration\n"
    "--- file ---\n${unused_text}")
endif()
if(unused_text MATCHES "var unusedVar")
  message(FATAL_ERROR
    "oskelint --fix kept an initializer-less unused declaration\n"
    "--- file ---\n${unused_text}")
endif()
string(FIND "${unused_text}" "let kept = g();" kept_position)
if(kept_position EQUAL -1)
  message(FATAL_ERROR
    "oskelint --fix removed a used declaration\n"
    "--- file ---\n${unused_text}")
endif()
string(FIND "${unused_text}" "let unusedCall = g();" call_position)
if(call_position EQUAL -1)
  message(FATAL_ERROR
    "oskelint --fix removed a declaration whose initializer can have a side effect\n"
    "--- file ---\n${unused_text}")
endif()
if(NOT unused_text MATCHES "let unusedLambda = ")
  message(FATAL_ERROR
    "oskelint --fix removed a multi-line declaration it cannot edit safely\n"
    "--- file ---\n${unused_text}")
endif()
if(NOT unused_stdout MATCHES "\\[unused-declaration\\]")
  message(FATAL_ERROR
    "oskelint --fix hid the diagnostics it could not fix\n"
    "--- stdout ---\n${unused_stdout}")
endif()

# A trailing comment belongs to the line, so the declaration is not removed:
# deleting it would delete the comment too.
set(comment_file "${CMAKE_CURRENT_BINARY_DIR}/oskelint_cli_comment.oskl")
file(WRITE "${comment_file}"
  "fn f(): void {\n"
  "  let unused = 1; // keep me\n"
  "}\n")
execute_process(
  COMMAND "${OSKELINT_EXE}" --fix "${comment_file}"
  RESULT_VARIABLE comment_exit
  OUTPUT_VARIABLE comment_stdout
  ERROR_VARIABLE comment_stderr)
file(READ "${comment_file}" comment_text)
file(REMOVE "${comment_file}")
if(NOT comment_exit EQUAL 0)
  message(FATAL_ERROR "oskelint --fix exited ${comment_exit} on the comment fixture")
endif()
if(NOT comment_text MATCHES "let unused = 1; // keep me")
  message(FATAL_ERROR
    "oskelint --fix deleted a line that carried a comment\n"
    "--- file ---\n${comment_text}")
endif()
if(NOT comment_stdout MATCHES "\\[unused-declaration\\]")
  message(FATAL_ERROR
    "oskelint --fix hid the diagnostic of a declaration it did not remove\n"
    "--- stdout ---\n${comment_stdout}")
endif()

# The second run is a no-op.
execute_process(
  COMMAND "${OSKELINT_EXE}" --fix "${unused_file}"
  RESULT_VARIABLE unused_again_exit
  OUTPUT_VARIABLE unused_again_stdout
  ERROR_VARIABLE unused_again_stderr)
file(READ "${unused_file}" unused_again_text)
file(REMOVE "${unused_file}")
if(NOT unused_again_exit EQUAL 0)
  message(FATAL_ERROR "oskelint --fix exited ${unused_again_exit} on the second unused run")
endif()
if(NOT unused_again_text STREQUAL unused_text)
  message(FATAL_ERROR
    "oskelint --fix is not idempotent on the unused fixture\n"
    "--- first ---\n${unused_text}\n--- second ---\n${unused_again_text}")
endif()
