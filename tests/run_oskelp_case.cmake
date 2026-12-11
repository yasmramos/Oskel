# End-to-end test for `oskelp`, the project and package manager.
#
# It drives the real binary through the workflow a user follows: create a
# project, check it, build it, run the native binary and the VM, run the tests
# and benchmarks, add a path dependency, exercise `--locked`, a dependency
# cycle, a failing test, `clean` and `init`. Every step runs in a scratch
# directory, so the repository is never touched.
#
# Registered by CMakeLists.txt. Expects:
#   -DOSKELP_EXE=<path to the oskelp executable>
#   -DOSKEL_EXE=<path to the oskel executable>
#   -DOSKELC_EXE=<path to the oskelc executable>
#   -DOSKEL_AOT_RUNNABLE=<ON|OFF, whether the AOT backend can run here>
#   -DWORK_DIR=<scratch directory>

if(NOT DEFINED OSKELP_EXE OR NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKELC_EXE
   OR NOT DEFINED OSKEL_AOT_RUNNABLE OR NOT DEFINED WORK_DIR)
  message(FATAL_ERROR
    "run_oskelp_case.cmake requires OSKELP_EXE, OSKEL_EXE, OSKELC_EXE, "
    "OSKEL_AOT_RUNNABLE and WORK_DIR")
endif()

if(NOT EXISTS "${OSKELP_EXE}")
  message(FATAL_ERROR "oskelp executable not found: ${OSKELP_EXE}")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

set(exe_suffix "")
if(WIN32)
  set(exe_suffix ".exe")
endif()

macro(run_oskelp working_dir)
  execute_process(
    COMMAND "${OSKELP_EXE}" ${ARGN}
    WORKING_DIRECTORY "${working_dir}"
    RESULT_VARIABLE run_exit
    OUTPUT_VARIABLE run_out
    ERROR_VARIABLE run_err)
endmacro()

macro(require_success label)
  if(NOT run_exit EQUAL 0)
    message(FATAL_ERROR
      "${label} failed (exit ${run_exit})\n"
      "--- stdout ---\n${run_out}\n--- stderr ---\n${run_err}")
  endif()
endmacro()

macro(require_failure label expected)
  if(run_exit EQUAL 0)
    message(FATAL_ERROR
      "${label} unexpectedly succeeded\n"
      "--- stdout ---\n${run_out}\n--- stderr ---\n${run_err}")
  endif()
  if(NOT "${expected}" STREQUAL "" AND NOT run_exit EQUAL "${expected}")
    message(FATAL_ERROR
      "${label} exited ${run_exit}, expected ${expected}\n"
      "--- stderr ---\n${run_err}")
  endif()
endmacro()

# A `function`, not a `macro`: a macro substitutes its arguments textually and
# re-parses them, so a Windows path in the output (`D:\a\...`) reaches
# `string(FIND)` as an escape sequence and aborts the script. A function passes
# the value through a variable and leaves it intact.
function(require_contains label haystack needle)
  string(FIND "${haystack}" "${needle}" position)
  if(position EQUAL -1)
    message(FATAL_ERROR
      "${label}: expected '${needle}' in:\n${haystack}")
  endif()
endfunction()

function(require_not_contains label haystack needle)
  string(FIND "${haystack}" "${needle}" position)
  if(NOT position EQUAL -1)
    message(FATAL_ERROR
      "${label}: did not expect '${needle}' in:\n${haystack}")
  endif()
endfunction()

function(require_file_contains path needle)
  file(READ "${path}" contents)
  string(FIND "${contents}" "${needle}" position)
  if(position EQUAL -1)
    message(FATAL_ERROR
      "expected '${needle}' in ${path}:\n${contents}")
  endif()
endfunction()

function(require_file_not_contains path needle)
  file(READ "${path}" contents)
  string(FIND "${contents}" "${needle}" position)
  if(NOT position EQUAL -1)
    message(FATAL_ERROR
      "did not expect '${needle}' in ${path}:\n${contents}")
  endif()
endfunction()

# --- 1. `new` creates the layout -------------------------------------------
run_oskelp("${WORK_DIR}" new demo)
require_success("oskelp new demo")

run_oskelp("${WORK_DIR}" new 123bad)
require_failure("oskelp new rejects a digit-leading name" "1")
require_contains("oskelp new rejects a digit-leading name" "${run_err}"
                 "not a valid package name")

run_oskelp("${WORK_DIR}" new my-app --vcs none)
require_success("oskelp new derives a package name from a directory")
require_contains("oskelp new derives a package name" "${run_out}" "package my_app")
if(NOT EXISTS "${WORK_DIR}/my-app/src/my_app/main.oskl")
  message(FATAL_ERROR "oskelp new did not derive 'my_app' from 'my-app'")
endif()

run_oskelp("${WORK_DIR}" new bad-vcs --vcs svn)
require_failure("oskelp new rejects an unknown --vcs" "64")
require_contains("oskelp new rejects an unknown --vcs" "${run_err}"
                 "unknown --vcs 'svn'")

foreach(file oskel.toml .gitignore src/demo/main.oskl src/demo/greeting.oskl tests/smoke.oskl)
  if(NOT EXISTS "${WORK_DIR}/demo/${file}")
    message(FATAL_ERROR "oskelp new did not create '${file}'")
  endif()
endforeach()

# --- 2. `check` compiles without running -----------------------------------
run_oskelp("${WORK_DIR}/demo" check)
require_success("oskelp check")
require_contains("oskelp check" "${run_out}" "checked src/demo/main.oskl")

# --- 3. `build` writes target/<name> ---------------------------------------
run_oskelp("${WORK_DIR}/demo" build)
require_success("oskelp build")
if(NOT EXISTS "${WORK_DIR}/demo/target/demo${exe_suffix}")
  message(FATAL_ERROR "oskelp build did not write target/demo${exe_suffix}")
endif()
if(NOT EXISTS "${WORK_DIR}/demo/oskel.lock")
  message(FATAL_ERROR "oskelp build did not write oskel.lock")
endif()

# --- 4. The native binary and the VM print the same greeting ---------------
if(OSKEL_AOT_RUNNABLE)
  execute_process(
    COMMAND "${WORK_DIR}/demo/target/demo${exe_suffix}"
    WORKING_DIRECTORY "${WORK_DIR}/demo"
    RESULT_VARIABLE native_exit
    OUTPUT_VARIABLE native_out
    ERROR_VARIABLE native_err)
  if(NOT native_exit EQUAL 0)
    message(FATAL_ERROR
      "the built binary failed (exit ${native_exit})\n--- stderr ---\n${native_err}")
  endif()
  require_contains("native binary" "${native_out}" "Hello, world!")
endif()

run_oskelp("${WORK_DIR}/demo" run)
require_success("oskelp run")
require_contains("oskelp run" "${run_out}" "Hello, world!")

# --- 5. `test` runs the tests on both engines ------------------------------
run_oskelp("${WORK_DIR}/demo" test)
require_success("oskelp test")
require_contains("oskelp test" "${run_out}" "test tests/smoke.oskl::greets ... ok")
require_contains("oskelp test" "${run_out}" "test result: ok")

if(OSKEL_AOT_RUNNABLE)
  run_oskelp("${WORK_DIR}/demo" test --native)
  require_success("oskelp test --native")
  require_contains("oskelp test --native" "${run_out}" "test tests/smoke.oskl::greets ... ok")
  require_contains("oskelp test --native" "${run_out}" "test result: ok")
endif()

# --- 5a. A whole-program file is one test selected by its path -------------
file(WRITE "${WORK_DIR}/demo/tests/plain.oskl" [=[
print("plain test");
]=])

run_oskelp("${WORK_DIR}/demo" test plain)
require_success("oskelp test <whole-file filter>")
require_contains("oskelp test <whole-file filter>" "${run_out}"
                 "test tests/plain.oskl ...")
require_contains("oskelp test <whole-file filter>" "${run_out}" "plain test")
require_contains("oskelp test <whole-file filter>" "${run_out}"
                 "1 passed; 0 failed; 1 filtered out")
file(REMOVE "${WORK_DIR}/demo/tests/plain.oskl")

# --- 5b. One `@Test` per function, isolated from a failing sibling ---------
file(WRITE "${WORK_DIR}/demo/tests/attributes.oskl" [=[
@Test
fn passes(): void {
  let value = 1 + 1;
  if (value != 2) {
    panic("arithmetic");
  }
}

@Test
fn fails(): void {
  panic("expected failure");
}

@Test
fn still_runs(): void {
  let value = 2 + 2;
  if (value != 4) {
    panic("arithmetic");
  }
}
]=])

run_oskelp("${WORK_DIR}/demo" test)
require_failure("oskelp test with a failing @Test" "101")
require_contains("oskelp test with a failing @Test" "${run_out}"
                 "test tests/attributes.oskl::passes ... ok")
require_contains("oskelp test with a failing @Test" "${run_out}"
                 "test tests/attributes.oskl::fails ... FAILED")
require_contains("oskelp test with a failing @Test" "${run_out}"
                 "test tests/attributes.oskl::still_runs ... ok")
require_contains("oskelp test with a failing @Test" "${run_out}" "3 passed; 1 failed")

if(OSKEL_AOT_RUNNABLE)
  run_oskelp("${WORK_DIR}/demo" test --native)
  require_failure("oskelp test --native with a failing @Test" "101")
  require_contains("oskelp test --native with a failing @Test" "${run_out}"
                   "test tests/attributes.oskl::passes ... ok")
  require_contains("oskelp test --native with a failing @Test" "${run_out}"
                   "test tests/attributes.oskl::fails ... FAILED")
  require_contains("oskelp test --native with a failing @Test" "${run_out}"
                   "test tests/attributes.oskl::still_runs ... ok")
endif()

# --- 5b2. A filter selects a test by file or by @Test name ----------------
run_oskelp("${WORK_DIR}/demo" test passes)
require_success("oskelp test <filter>")
require_contains("oskelp test <filter>" "${run_out}"
                 "test tests/attributes.oskl::passes ... ok")
require_not_contains("oskelp test <filter>" "${run_out}" "::fails")
require_not_contains("oskelp test <filter>" "${run_out}" "::still_runs")
require_contains("oskelp test <filter>" "${run_out}"
                 "1 passed; 0 failed; 3 filtered out")

run_oskelp("${WORK_DIR}/demo" test smoke)
require_success("oskelp test <file filter>")
require_contains("oskelp test <file filter>" "${run_out}"
                 "test tests/smoke.oskl::greets ... ok")
require_not_contains("oskelp test <file filter>" "${run_out}"
                     "tests/attributes.oskl")
require_contains("oskelp test <file filter>" "${run_out}"
                 "1 passed; 0 failed; 3 filtered out")

run_oskelp("${WORK_DIR}/demo" test does-not-exist)
require_success("oskelp test <no match>")
require_contains("oskelp test <no match>" "${run_out}"
                 "0 passed; 0 failed; 4 filtered out")

run_oskelp("${WORK_DIR}/demo" test one two)
require_failure("oskelp test rejects two filters" "64")
require_contains("oskelp test rejects two filters" "${run_err}"
                 "a single filter is expected")

if(OSKEL_AOT_RUNNABLE)
  run_oskelp("${WORK_DIR}/demo" test passes --native)
  require_success("oskelp test --native <filter>")
  require_contains("oskelp test --native <filter>" "${run_out}"
                   "test tests/attributes.oskl::passes ... ok")
  require_not_contains("oskelp test --native <filter>" "${run_out}" "::fails")
  require_contains("oskelp test --native <filter>" "${run_out}"
                   "1 passed; 0 failed; 3 filtered out")
endif()
file(REMOVE "${WORK_DIR}/demo/tests/attributes.oskl")

# --- 5c. `std.test` is an ordinary program, so `test` runs it whole ---------
file(WRITE "${WORK_DIR}/demo/tests/framework.oskl" [=[
import { run, test, assertEqual } from std.test;

run("framework", () => {
  test("works", () => {
    assertEqual(2, 1 + 1);
  });
});
]=])

run_oskelp("${WORK_DIR}/demo" test)
require_success("oskelp test with std.test")
require_contains("oskelp test with std.test" "${run_out}"
                 "test framework::works ... ok")
require_contains("oskelp test with std.test" "${run_out}" "test result: ok")

run_oskelp("${WORK_DIR}/demo" test framework)
require_success("oskelp test <std.test file filter>")
require_contains("oskelp test <std.test file filter>" "${run_out}"
                 "test tests/framework.oskl ...")
require_contains("oskelp test <std.test file filter>" "${run_out}"
                 "framework::works ... ok")
require_contains("oskelp test <std.test file filter>" "${run_out}"
                 "1 passed; 0 failed; 1 filtered out")

if(OSKEL_AOT_RUNNABLE)
  run_oskelp("${WORK_DIR}/demo" test --native)
  require_success("oskelp test --native with std.test")
  require_contains("oskelp test --native with std.test" "${run_out}"
                   "test framework::works ... ok")
  require_contains("oskelp test --native with std.test" "${run_out}" "test result: ok")
endif()
file(REMOVE "${WORK_DIR}/demo/tests/framework.oskl")

# --- 5d. `bench` times whole programs under benches/ ----------------------
run_oskelp("${WORK_DIR}/demo" bench)
require_success("oskelp bench with no benches")
require_contains("oskelp bench with no benches" "${run_out}"
                 "no benchmarks found under benches")

file(MAKE_DIRECTORY "${WORK_DIR}/demo/benches")
file(WRITE "${WORK_DIR}/demo/benches/arrays.oskl" [=[
var total = 0;
for i in 0..1000 {
  total += i;
}
print("bench sum=${total}");
]=])

run_oskelp("${WORK_DIR}/demo" bench)
require_success("oskelp bench")
require_contains("oskelp bench" "${run_out}" "bench sum=499500")
require_contains("oskelp bench" "${run_out}" "bench benches/arrays.oskl ... ok (")
require_contains("oskelp bench" "${run_out}"
                 "bench result: ok. 1 benchmark; 0 failed")

run_oskelp("${WORK_DIR}/demo" bench arrays)
require_success("oskelp bench <filter>")
require_contains("oskelp bench <filter>" "${run_out}"
                 "bench benches/arrays.oskl ... ok (")
require_contains("oskelp bench <filter>" "${run_out}"
                 "bench result: ok. 1 benchmark; 0 failed")

run_oskelp("${WORK_DIR}/demo" bench does-not-exist)
require_success("oskelp bench <no match>")
require_contains("oskelp bench <no match>" "${run_out}"
                 "bench result: ok. 0 benchmarks; 0 failed; 1 filtered out")

run_oskelp("${WORK_DIR}/demo" bench one two)
require_failure("oskelp bench rejects two filters" "64")
require_contains("oskelp bench rejects two filters" "${run_err}"
                 "a single filter is expected")

run_oskelp("${WORK_DIR}/demo" bench arrays --iterations 0)
require_failure("oskelp bench rejects a zero iteration count" "64")
require_contains("oskelp bench rejects a zero iteration count" "${run_err}"
                 "--iterations expects a positive integer")

run_oskelp("${WORK_DIR}/demo" bench arrays --iterations 2)
require_success("oskelp bench --iterations")
require_contains("oskelp bench --iterations" "${run_out}" "best of 2")
require_contains("oskelp bench --iterations" "${run_out}"
                 "bench result: ok. 1 benchmark; 0 failed")

file(WRITE "${WORK_DIR}/demo/benches/failing.oskl" [=[
panic("bench failure");
]=])
run_oskelp("${WORK_DIR}/demo" bench failing)
require_failure("oskelp bench with a failing benchmark" "101")
require_contains("oskelp bench with a failing benchmark" "${run_out}"
                 "bench benches/failing.oskl ... FAILED")
require_contains("oskelp bench with a failing benchmark" "${run_out}"
                 "bench result: FAILED. 0 benchmarks; 1 failed")
file(REMOVE "${WORK_DIR}/demo/benches/failing.oskl")

if(OSKEL_AOT_RUNNABLE)
  run_oskelp("${WORK_DIR}/demo" bench arrays --native --iterations 2)
  require_success("oskelp bench --native")
  require_contains("oskelp bench --native" "${run_out}"
                   "bench benches/arrays.oskl ... ok (")
  require_contains("oskelp bench --native" "${run_out}" "best of 2")
  require_contains("oskelp bench --native" "${run_out}"
                   "bench result: ok. 1 benchmark; 0 failed")
endif()

# --- 6. `tree` shows the root package --------------------------------------
run_oskelp("${WORK_DIR}/demo" tree)
require_success("oskelp tree")
require_contains("oskelp tree" "${run_out}" "demo v0.1.0")

# --- 7. A path dependency is resolved and materialised ---------------------
run_oskelp("${WORK_DIR}" new utils)
require_success("oskelp new utils")

file(WRITE "${WORK_DIR}/utils/src/utils/text.oskl" [=[
fn shout(text: string): string {
  return text + "!";
}
]=])

file(WRITE "${WORK_DIR}/demo/oskel.toml" [=[
[package]
name = "demo"
version = "0.1.0"
entry = "src/demo/main.oskl"

[dependencies]
]=])

file(WRITE "${WORK_DIR}/demo/src/demo/main.oskl" [=[
import utils.text;

print(utils.text.shout("hello"));
]=])

# `add` edits the manifest, refreshes the lockfile and materialises the tree.
run_oskelp("${WORK_DIR}/demo" add utils --path ../utils)
require_success("oskelp add a path dependency")
require_contains("oskelp add a path dependency" "${run_out}" "added 'utils'")
require_file_contains("${WORK_DIR}/demo/oskel.toml"
                      "utils = { path = \"../utils\" }")
require_file_contains("${WORK_DIR}/demo/oskel.lock" "packages.utils")

run_oskelp("${WORK_DIR}/demo" add utils --path ../utils)
require_success("oskelp add is idempotent")
require_contains("oskelp add is idempotent" "${run_out}" "already present")

run_oskelp("${WORK_DIR}/demo" add wrong --path ../utils)
require_failure("oskelp add a mismatched name" "1")
require_contains("oskelp add a mismatched name" "${run_err}" "is named 'utils'")

run_oskelp("${WORK_DIR}/demo" add demo --path .)
require_failure("oskelp add a self dependency" "1")
require_contains("oskelp add a self dependency" "${run_err}"
                 "cannot depend on itself")

run_oskelp("${WORK_DIR}/demo" add missing --path ../missing)
require_failure("oskelp add a missing path" "1")
require_contains("oskelp add a missing path" "${run_err}" "has no oskel.toml")

run_oskelp("${WORK_DIR}/demo" add utils --path ../utils --version 9.9.9)
require_failure("oskelp add a mismatched version" "1")
require_contains("oskelp add a mismatched version" "${run_err}"
                 "is version '0.1.0'")

run_oskelp("${WORK_DIR}/demo" add utils --path ../utils --version 0.1.0)
require_success("oskelp add an exact version")
require_contains("oskelp add an exact version" "${run_out}" "updated 'utils'")
require_file_contains("${WORK_DIR}/demo/oskel.toml"
                      "version = \"0.1.0\" }")

run_oskelp("${WORK_DIR}/demo" build)
require_success("oskelp build with a path dependency")
if(NOT EXISTS "${WORK_DIR}/demo/.oskel/deps/utils/text.oskl")
  message(FATAL_ERROR "the dependency was not materialised under .oskel/deps")
endif()

if(OSKEL_AOT_RUNNABLE)
  execute_process(
    COMMAND "${WORK_DIR}/demo/target/demo${exe_suffix}"
    WORKING_DIRECTORY "${WORK_DIR}/demo"
    RESULT_VARIABLE dependency_exit
    OUTPUT_VARIABLE dependency_out
    ERROR_VARIABLE dependency_err)
  if(NOT dependency_exit EQUAL 0)
    message(FATAL_ERROR
      "the dependency binary failed (exit ${dependency_exit})\n"
      "--- stderr ---\n${dependency_err}")
  endif()
  require_contains("dependency binary" "${dependency_out}" "hello!")
endif()

# --- 7a. `remove` drops the dependency and refreshes the tree --------------
run_oskelp("${WORK_DIR}/demo" remove utils)
require_success("oskelp remove utils")
require_contains("oskelp remove utils" "${run_out}" "removed 'utils'")
require_file_not_contains("${WORK_DIR}/demo/oskel.toml" "utils = {")
require_file_not_contains("${WORK_DIR}/demo/oskel.lock" "packages.utils")
if(EXISTS "${WORK_DIR}/demo/.oskel/deps/utils")
  message(FATAL_ERROR "oskelp remove left .oskel/deps/utils behind")
endif()

run_oskelp("${WORK_DIR}/demo" remove utils)
require_failure("oskelp remove an absent dependency" "1")
require_contains("oskelp remove an absent dependency" "${run_err}"
                 "is not declared")

run_oskelp("${WORK_DIR}/demo" add --path ../utils)
require_success("oskelp add derives the name")
require_contains("oskelp add derives the name" "${run_out}" "added 'utils'")
require_file_contains("${WORK_DIR}/demo/oskel.toml"
                      "utils = { path = \"../utils\" }")

run_oskelp("${WORK_DIR}/demo" tree)
require_success("oskelp tree with a dependency")
require_contains("oskelp tree with a dependency" "${run_out}" "utils v0.1.0")

# --- 7b. `--manifest-path` runs a project from outside its directory -------
run_oskelp("${WORK_DIR}" remove utils --manifest-path "${WORK_DIR}/demo/oskel.toml")
require_success("oskelp remove --manifest-path")
run_oskelp("${WORK_DIR}" add utils --path utils --manifest-path "${WORK_DIR}/demo/oskel.toml")
require_success("oskelp add --manifest-path")
require_file_contains("${WORK_DIR}/demo/oskel.toml"
                      "utils = { path = \"../utils\" }")
run_oskelp("${WORK_DIR}" build --manifest-path "${WORK_DIR}/demo/oskel.toml")
require_success("oskelp build --manifest-path")

# --- 8. `--locked` refuses a missing or stale lockfile ---------------------
file(REMOVE "${WORK_DIR}/demo/oskel.lock")
run_oskelp("${WORK_DIR}/demo" build --locked)
require_failure("oskelp build --locked without a lockfile" "1")
require_contains("oskelp build --locked without a lockfile" "${run_err}"
                 "requires oskel.lock")

run_oskelp("${WORK_DIR}/demo" build)
require_success("oskelp build writes the lockfile again")

run_oskelp("${WORK_DIR}/demo" build --locked)
require_success("oskelp build --locked with a matching lockfile")

# --- 9. A failing test makes `test` exit 101 -------------------------------
file(WRITE "${WORK_DIR}/demo/tests/failing.oskl" [=[
print("this test fails");
exit(1);
]=])
run_oskelp("${WORK_DIR}/demo" test)
require_failure("oskelp test with a failing test" "101")
require_contains("oskelp test with a failing test" "${run_out}" "FAILED")
file(REMOVE "${WORK_DIR}/demo/tests/failing.oskl")

# --- 10. A dependency cycle is rejected ------------------------------------
run_oskelp("${WORK_DIR}" new a)
require_success("oskelp new a")
run_oskelp("${WORK_DIR}" new b)
require_success("oskelp new b")

# `add` resolves the graph before it writes, so a cycle it would create leaves
# the manifest untouched.
run_oskelp("${WORK_DIR}/a" add b --path ../b)
require_success("oskelp add b to a")
run_oskelp("${WORK_DIR}/b" add a --path ../a)
require_failure("oskelp add a dependency cycle" "1")
require_contains("oskelp add a dependency cycle" "${run_err}"
                 "dependency cycle")
require_file_not_contains("${WORK_DIR}/b/oskel.toml" "a = {")

file(WRITE "${WORK_DIR}/a/oskel.toml" [=[
[package]
name = "a"
version = "0.1.0"
entry = "src/a/main.oskl"

[dependencies]
b = { path = "../b" }
]=])
file(WRITE "${WORK_DIR}/b/oskel.toml" [=[
[package]
name = "b"
version = "0.1.0"
entry = "src/b/main.oskl"

[dependencies]
a = { path = "../a" }
]=])

run_oskelp("${WORK_DIR}/a" build)
require_failure("oskelp build with a dependency cycle" "1")
require_contains("oskelp build with a dependency cycle" "${run_err}"
                 "dependency cycle")

# --- 11. `clean` removes the generated directories -------------------------
run_oskelp("${WORK_DIR}/demo" clean)
require_success("oskelp clean")
if(EXISTS "${WORK_DIR}/demo/target" OR EXISTS "${WORK_DIR}/demo/.oskel")
  message(FATAL_ERROR "oskelp clean left target/ or .oskel/ behind")
endif()

# --- 12. `init` fills an existing directory --------------------------------
file(MAKE_DIRECTORY "${WORK_DIR}/existing")
run_oskelp("${WORK_DIR}" init existing)
require_success("oskelp init existing")
if(NOT EXISTS "${WORK_DIR}/existing/oskel.toml")
  message(FATAL_ERROR "oskelp init did not create oskel.toml")
endif()
if(NOT EXISTS "${WORK_DIR}/existing/src/existing/main.oskl")
  message(FATAL_ERROR "oskelp init did not create src/existing/main.oskl")
endif()

run_oskelp("${WORK_DIR}" init existing)
require_failure("oskelp init refuses an existing oskel.toml" "1")
require_contains("oskelp init refuses an existing oskel.toml" "${run_err}"
                 "already exists")

run_oskelp("${WORK_DIR}" init missing-dir)
require_failure("oskelp init refuses a missing directory" "66")
require_contains("oskelp init refuses a missing directory" "${run_err}"
                 "is not a directory")

# --- 13. `--version` and `--help` ------------------------------------------
run_oskelp("${WORK_DIR}" --version)
require_success("oskelp --version")
require_contains("oskelp --version" "${run_out}" "oskelp")

run_oskelp("${WORK_DIR}" --help)
require_success("oskelp --help")
require_contains("oskelp --help" "${run_out}" "usage:")

# --- 14. The local registry: publish, consume, update, --locked ------------
set(REGISTRY "${WORK_DIR}/registry")
unset(ENV{OSKEL_REGISTRY})

# A registry dependency without OSKEL_REGISTRY fails with the variable name,
# not with the generic "global is read but never assigned".
run_oskelp("${WORK_DIR}" new registry_app)
require_success("oskelp new registry_app")
file(WRITE "${WORK_DIR}/registry_app/src/registry_app/main.oskl" [=[
import utils.text;

print(utils.text.shout("registry"));
]=])
run_oskelp("${WORK_DIR}/registry_app" add utils --version "0.1.0")
require_failure("oskelp add without OSKEL_REGISTRY" "1")
require_contains("oskelp add without OSKEL_REGISTRY" "${run_err}"
                 "OSKEL_REGISTRY")

# Publish 0.1.0 and 0.2.0 into the local registry. The assertions use the
# filesystem, not stdout: `string(FIND` parses escapes in the expanded
# haystack, so a Windows path (`D:\a\...`) would fail with "Invalid character
# escape '\a'".
run_oskelp("${WORK_DIR}/utils" publish --registry "${REGISTRY}")
require_success("oskelp publish 0.1.0")
if(NOT EXISTS "${REGISTRY}/utils/0.1.0/oskel.toml" OR
   NOT EXISTS "${REGISTRY}/utils/0.1.0/src/utils/text.oskl")
  message(FATAL_ERROR "oskelp publish did not copy the manifest and src/")
endif()

run_oskelp("${WORK_DIR}/utils" publish --registry "${REGISTRY}")
require_failure("oskelp publish a duplicate" "1")
require_file_contains("${REGISTRY}/utils/0.1.0/oskel.toml"
                      "version = \"0.1.0\"")

file(READ "${WORK_DIR}/utils/oskel.toml" utils_manifest)
string(REPLACE "version = \"0.1.0\"" "version = \"0.2.0\"" utils_manifest
       "${utils_manifest}")
file(WRITE "${WORK_DIR}/utils/oskel.toml" "${utils_manifest}")
run_oskelp("${WORK_DIR}/utils" publish --registry "${REGISTRY}")
require_success("oskelp publish 0.2.0")

# A path dependency cannot be published: the consumer would resolve it
# relative to the registry copy.
run_oskelp("${WORK_DIR}/demo" publish --registry "${REGISTRY}")
require_failure("oskelp publish with a path dependency" "1")
require_contains("oskelp publish with a path dependency" "${run_err}"
                 "path dependency 'utils'")

# Consume the registry package by version.
set(ENV{OSKEL_REGISTRY} "${REGISTRY}")
run_oskelp("${WORK_DIR}/registry_app" add utils --version "0.1.0")
require_success("oskelp add a registry dependency")
require_contains("oskelp add a registry dependency" "${run_out}"
                 "added 'utils'")
require_file_contains("${WORK_DIR}/registry_app/oskel.toml"
                      "utils = \"0.1.0\"")
require_file_contains("${WORK_DIR}/registry_app/oskel.lock"
                      "source = \"registry+utils@0.1.0\"")
if(NOT EXISTS "${WORK_DIR}/registry_app/.oskel/deps/utils/text.oskl")
  message(FATAL_ERROR "the registry dependency was not materialised")
endif()

run_oskelp("${WORK_DIR}/registry_app" add utils --version "0.1.0")
require_success("oskelp add a registry dependency is idempotent")
require_contains("oskelp add a registry dependency is idempotent" "${run_out}"
                 "already present")

run_oskelp("${WORK_DIR}/registry_app" add utils --version ">=9.0.0")
require_failure("oskelp add an unsatisfiable requirement" "1")
require_file_contains("${WORK_DIR}/registry_app/oskel.toml"
                      "utils = \"0.1.0\"")

run_oskelp("${WORK_DIR}/registry_app" build)
require_success("oskelp build with a registry dependency")
if(OSKEL_AOT_RUNNABLE)
  execute_process(
    COMMAND "${WORK_DIR}/registry_app/target/registry_app${exe_suffix}"
    WORKING_DIRECTORY "${WORK_DIR}/registry_app"
    RESULT_VARIABLE registry_exit
    OUTPUT_VARIABLE registry_out
    ERROR_VARIABLE registry_err)
  if(NOT registry_exit EQUAL 0)
    message(FATAL_ERROR
      "the registry binary failed (exit ${registry_exit})\n"
      "--- stderr ---\n${registry_err}")
  endif()
  require_contains("registry binary" "${registry_out}" "registry!")
endif()

# The lockfile pins 0.1.0: a later 0.2.0 does not upgrade a build.
run_oskelp("${WORK_DIR}/registry_app" build --locked)
require_success("oskelp build --locked with a registry pin")

# A manifest change to 0.2.0 no longer satisfies the pin; --locked fails
# instead of silently upgrading.
file(READ "${WORK_DIR}/registry_app/oskel.toml" registry_manifest)
string(REPLACE "utils = \"0.1.0\"" "utils = \"0.2.0\"" registry_manifest
       "${registry_manifest}")
file(WRITE "${WORK_DIR}/registry_app/oskel.toml" "${registry_manifest}")
run_oskelp("${WORK_DIR}/registry_app" build --locked)
require_failure("oskelp build --locked after a requirement change" "1")
require_contains("oskelp build --locked after a requirement change" "${run_err}"
                 "pins 'utils' at 0.1.0")

# `update` moves the pin and refreshes the materialised tree.
run_oskelp("${WORK_DIR}/registry_app" update utils)
require_success("oskelp update utils")
require_contains("oskelp update utils" "${run_out}"
                 "updated utils 0.1.0 -> 0.2.0")
require_file_contains("${WORK_DIR}/registry_app/oskel.lock"
                      "source = \"registry+utils@0.2.0\"")
run_oskelp("${WORK_DIR}/registry_app" build --locked)
require_success("oskelp build --locked after update")

run_oskelp("${WORK_DIR}/registry_app" update)
require_success("oskelp update everything")
require_contains("oskelp update everything" "${run_out}"
                 "everything is up to date")

# `add` without --version uses the latest release and writes a caret
# requirement. `outdated` then compares the lock with the registry; publishing
# a newer compatible and a newer incompatible release exercises both branches.
run_oskelp("${WORK_DIR}" new latest_app)
require_success("oskelp new latest_app")
run_oskelp("${WORK_DIR}/latest_app" add utils)
require_success("oskelp add without --version")
require_contains("oskelp add without --version" "${run_out}"
                 "added 'utils' (^0.2.0)")
require_file_contains("${WORK_DIR}/latest_app/oskel.toml"
                      "utils = \"^0.2.0\"")
require_file_contains("${WORK_DIR}/latest_app/oskel.lock"
                      "source = \"registry+utils@0.2.0\"")

run_oskelp("${WORK_DIR}/latest_app" outdated)
require_success("oskelp outdated with the latest pin")
require_contains("oskelp outdated with the latest pin" "${run_out}"
                 "All registry dependencies are up to date.")

file(READ "${WORK_DIR}/utils/oskel.toml" utils_manifest)
string(REPLACE "version = \"0.2.0\"" "version = \"0.2.1\"" utils_manifest
       "${utils_manifest}")
file(WRITE "${WORK_DIR}/utils/oskel.toml" "${utils_manifest}")
run_oskelp("${WORK_DIR}/utils" publish --registry "${REGISTRY}")
require_success("oskelp publish 0.2.1")

file(READ "${WORK_DIR}/utils/oskel.toml" utils_manifest)
string(REPLACE "version = \"0.2.1\"" "version = \"0.3.0\"" utils_manifest
       "${utils_manifest}")
file(WRITE "${WORK_DIR}/utils/oskel.toml" "${utils_manifest}")
run_oskelp("${WORK_DIR}/utils" publish --registry "${REGISTRY}")
require_success("oskelp publish 0.3.0")

run_oskelp("${WORK_DIR}/latest_app" outdated)
require_success("oskelp outdated finds a compatible update")
require_contains("oskelp outdated finds a compatible update" "${run_out}"
                 "utils 0.2.0 -> 0.2.1 (^0.2.0)")
require_contains("oskelp outdated finds a compatible update" "${run_out}"
                 "latest 0.3.0 needs a new requirement")

run_oskelp("${WORK_DIR}/latest_app" update utils --precise 0.2.1)
require_success("oskelp update --precise picks an allowed version")
require_file_contains("${WORK_DIR}/latest_app/oskel.lock"
                      "source = \"registry+utils@0.2.1\"")

run_oskelp("${WORK_DIR}/latest_app" outdated)
require_success("oskelp outdated reports the incompatible latest")
require_contains("oskelp outdated reports the incompatible latest" "${run_out}"
                 "utils 0.2.1 (latest 0.3.0 needs a new requirement")

run_oskelp("${WORK_DIR}/latest_app" update utils --precise 0.3.0)
require_failure("oskelp update --precise outside the requirement" "1")
require_contains("oskelp update --precise outside the requirement" "${run_err}"
                 "does not satisfy '^0.2.0'")
require_file_contains("${WORK_DIR}/latest_app/oskel.lock"
                      "source = \"registry+utils@0.2.1\"")

run_oskelp("${WORK_DIR}/latest_app" update utils --precise 0.2.9)
require_failure("oskelp update --precise for a missing version" "1")
require_contains("oskelp update --precise for a missing version" "${run_err}"
                 "has no 'utils' version '0.2.9'")

run_oskelp("${WORK_DIR}/latest_app" update --precise 0.2.1)
require_failure("oskelp update --precise without a package" "64")
require_contains("oskelp update --precise without a package" "${run_err}"
                 "--precise needs a package name")

run_oskelp("${WORK_DIR}/latest_app" update utils --precise nope)
require_failure("oskelp update --precise with a bad version" "64")
require_contains("oskelp update --precise with a bad version" "${run_err}"
                 "is not a semantic version")

run_oskelp("${WORK_DIR}/latest_app" update utils --precise)
require_failure("oskelp update --precise without a value" "64")

# A path dependency has no registry version to pin.
run_oskelp("${WORK_DIR}/demo" update utils --precise 0.1.0)
require_failure("oskelp update --precise on a path dependency" "1")
require_contains("oskelp update --precise on a path dependency" "${run_err}"
                 "is a path dependency")

# A prerelease-only package is not picked implicitly: the caret requirement
# `^<prerelease>` is ambiguous, so the user must name the version.
run_oskelp("${WORK_DIR}" new pre)
require_success("oskelp new pre")
run_oskelp("${WORK_DIR}" new pre_app)
require_success("oskelp new pre_app")
file(READ "${WORK_DIR}/pre/oskel.toml" pre_manifest)
string(REPLACE "version = \"0.1.0\"" "version = \"0.1.0-beta.1\""
       pre_manifest "${pre_manifest}")
file(WRITE "${WORK_DIR}/pre/oskel.toml" "${pre_manifest}")
run_oskelp("${WORK_DIR}/pre" publish --registry "${REGISTRY}")
require_success("oskelp publish a prerelease")
run_oskelp("${WORK_DIR}/pre_app" add pre)
require_failure("oskelp add a prerelease-only package" "1")
require_contains("oskelp add a prerelease-only package" "${run_err}"
                 "pass an explicit version")
run_oskelp("${WORK_DIR}/pre_app" add pre --version "0.1.0-beta.1")
require_success("oskelp add a prerelease with an exact version")
require_file_contains("${WORK_DIR}/pre_app/oskel.toml"
                      "pre = \"0.1.0-beta.1\"")

# A yanked release is hidden from new selections but an existing lockfile pin
# keeps working; --undo restores it.
run_oskelp("${WORK_DIR}" new yank_app)
require_success("oskelp new yank_app")
run_oskelp("${WORK_DIR}/yank_app" add utils --version "^0.2.0")
require_success("oskelp add a version that will be yanked")
require_file_contains("${WORK_DIR}/yank_app/oskel.lock"
                      "source = \"registry+utils@0.2.1\"")

run_oskelp("${WORK_DIR}/yank_app" yank utils --version 0.2.1)
require_success("oskelp yank a published version")
require_contains("oskelp yank a published version" "${run_out}"
                 "yanked utils 0.2.1")
run_oskelp("${WORK_DIR}/yank_app" yank utils --version 0.2.1)
require_success("oskelp yank is idempotent")
require_contains("oskelp yank is idempotent" "${run_out}"
                 "already yanked")

run_oskelp("${WORK_DIR}/yank_app" outdated)
require_success("oskelp outdated reports a yanked pin")
require_contains("oskelp outdated reports a yanked pin" "${run_out}"
                 "utils 0.2.1 (yanked")
require_contains("oskelp outdated reports a yanked pin" "${run_out}"
                 "latest 0.3.0")

run_oskelp("${WORK_DIR}/yank_app" update utils --precise 0.2.1)
require_failure("oskelp update --precise a yanked version" "1")
require_contains("oskelp update --precise a yanked version" "${run_err}"
                 "is yanked")

run_oskelp("${WORK_DIR}/yank_app" check --locked)
require_success("oskelp check --locked keeps a yanked pin")

run_oskelp("${WORK_DIR}" new yank_add)
require_success("oskelp new yank_add")
run_oskelp("${WORK_DIR}/yank_add" add utils --version "^0.2.0")
require_success("oskelp add skips a yanked version")
require_file_contains("${WORK_DIR}/yank_add/oskel.lock"
                      "source = \"registry+utils@0.2.0\"")

run_oskelp("${WORK_DIR}/yank_app" yank utils --version 0.2.1 --undo)
require_success("oskelp yank --undo restores a version")
require_contains("oskelp yank --undo restores a version" "${run_out}"
                 "unyanked utils 0.2.1")
run_oskelp("${WORK_DIR}/yank_app" update utils --precise 0.2.1)
require_success("oskelp update --precise after --undo")

run_oskelp("${WORK_DIR}/yank_app" yank utils --version 0.2.1 --undo)
require_success("oskelp yank --undo is idempotent")
require_contains("oskelp yank --undo is idempotent" "${run_out}"
                 "is not yanked")

run_oskelp("${WORK_DIR}/yank_app" yank utils --version 9.9.9)
require_failure("oskelp yank a missing version" "1")
require_contains("oskelp yank a missing version" "${run_err}"
                 "has no 'utils' version '9.9.9'")

run_oskelp("${WORK_DIR}/yank_app" yank utils)
require_failure("oskelp yank without a version" "64")
require_contains("oskelp yank without a version" "${run_err}"
                 "--version <version> is required")

run_oskelp("${WORK_DIR}/registry_app" update missing)
require_failure("oskelp update an unknown package" "1")
require_contains("oskelp update an unknown package" "${run_err}"
                 "not in the dependency graph")

run_oskelp("${WORK_DIR}/registry_app" tree)
require_success("oskelp tree with a registry dependency")
require_contains("oskelp tree with a registry dependency" "${run_out}"
                 "utils v0.2.0")

# Removing the last registry dependency drops the lock entry.
run_oskelp("${WORK_DIR}/registry_app" remove utils)
require_success("oskelp remove a registry dependency")
require_file_not_contains("${WORK_DIR}/registry_app/oskel.toml" "utils =")
require_file_not_contains("${WORK_DIR}/registry_app/oskel.lock"
                          "packages.utils")
if(EXISTS "${WORK_DIR}/registry_app/.oskel/deps/utils")
  message(FATAL_ERROR
    "oskelp remove left the registry dependency materialised")
endif()

# Without OSKEL_REGISTRY a registry dependency fails with the variable name.
unset(ENV{OSKEL_REGISTRY})
file(READ "${WORK_DIR}/registry_app/oskel.toml" registry_manifest)
string(REPLACE "[dependencies]" "[dependencies]\nutils = \"0.1.0\""
       registry_manifest "${registry_manifest}")
file(WRITE "${WORK_DIR}/registry_app/oskel.toml" "${registry_manifest}")
run_oskelp("${WORK_DIR}/registry_app" build)
require_failure("oskelp build without OSKEL_REGISTRY" "1")
require_contains("oskelp build without OSKEL_REGISTRY" "${run_err}"
                 "OSKEL_REGISTRY")


# --- 15. A `[workspace]` shares one lockfile and one target/ ---------------
set(ENV{OSKEL_REGISTRY} "${REGISTRY}")
file(MAKE_DIRECTORY "${WORK_DIR}/ws")
run_oskelp("${WORK_DIR}/ws" new alpha)
require_success("oskelp new alpha")
run_oskelp("${WORK_DIR}/ws" new beta)
require_success("oskelp new beta")
file(WRITE "${WORK_DIR}/ws/oskel.toml" [=[
[workspace]
members = ["alpha", "beta"]
]=])

run_oskelp("${WORK_DIR}/ws/beta" add alpha --path ../alpha)
require_success("oskelp add a workspace member as a path dependency")
require_file_contains("${WORK_DIR}/ws/beta/oskel.toml"
                      "alpha = { path = \"../alpha\" }")
file(WRITE "${WORK_DIR}/ws/beta/src/beta/main.oskl" [=[
import { message } from alpha.greeting;

print(message("beta"));
]=])

run_oskelp("${WORK_DIR}/ws" build)
require_success("oskelp build every workspace member")
require_contains("oskelp build every workspace member" "${run_out}"
                 "built target/alpha")
require_contains("oskelp build every workspace member" "${run_out}"
                 "built target/beta")
if(NOT EXISTS "${WORK_DIR}/ws/target/alpha${exe_suffix}" OR
   NOT EXISTS "${WORK_DIR}/ws/target/beta${exe_suffix}")
  message(FATAL_ERROR "the workspace binaries are not under the shared target/")
endif()

run_oskelp("${WORK_DIR}/ws" run -p beta)
require_success("oskelp run --package")
require_contains("oskelp run --package" "${run_out}" "Hello, beta!")

run_oskelp("${WORK_DIR}/ws" run)
require_failure("oskelp run in an ambiguous workspace" "1")
require_contains("oskelp run in an ambiguous workspace" "${run_err}"
                 "--package <name>")

run_oskelp("${WORK_DIR}/ws" add utils --version "0.1.0")
require_failure("oskelp add in an ambiguous workspace" "1")
require_contains("oskelp add in an ambiguous workspace" "${run_err}"
                 "--package <name>")

run_oskelp("${WORK_DIR}/ws" add utils -p alpha --version "0.1.0")
require_success("oskelp add a registry dependency to a member")
run_oskelp("${WORK_DIR}/ws" add utils -p beta --version "0.1.0")
require_success("oskelp add the same registry dependency to another member")
if(NOT EXISTS "${WORK_DIR}/ws/oskel.lock")
  message(FATAL_ERROR "the workspace did not write a root oskel.lock")
endif()
require_file_contains("${WORK_DIR}/ws/oskel.lock"
                      "source = \"registry+utils@0.1.0\"")
if(EXISTS "${WORK_DIR}/ws/alpha/oskel.lock" OR
   EXISTS "${WORK_DIR}/ws/beta/oskel.lock")
  message(FATAL_ERROR "a workspace member wrote its own oskel.lock")
endif()
if(NOT EXISTS "${WORK_DIR}/ws/.oskel/deps/utils/text.oskl")
  message(FATAL_ERROR "the workspace did not materialise the registry package")
endif()

run_oskelp("${WORK_DIR}/ws" outdated)
require_success("oskelp outdated in a workspace")
require_contains("oskelp outdated in a workspace" "${run_out}"
                 "utils 0.1.0 (latest 0.3.0")

run_oskelp("${WORK_DIR}/ws" check -p alpha)
require_success("oskelp check --package")
require_contains("oskelp check --package" "${run_out}" "checked alpha:")

run_oskelp("${WORK_DIR}/ws" test)
require_success("oskelp test every workspace member")
require_contains("oskelp test every workspace member" "${run_out}"
                 "2 passed")

file(MAKE_DIRECTORY "${WORK_DIR}/ws/alpha/benches"
     "${WORK_DIR}/ws/beta/benches")
file(WRITE "${WORK_DIR}/ws/alpha/benches/alpha.oskl" [=[
print("alpha bench");
]=])
file(WRITE "${WORK_DIR}/ws/beta/benches/beta.oskl" [=[
print("beta bench");
]=])
run_oskelp("${WORK_DIR}/ws" bench)
require_success("oskelp bench every workspace member")
require_contains("oskelp bench every workspace member" "${run_out}"
                 "bench alpha/benches/alpha.oskl ... ok (")
require_contains("oskelp bench every workspace member" "${run_out}"
                 "bench beta/benches/beta.oskl ... ok (")
require_contains("oskelp bench every workspace member" "${run_out}"
                 "bench result: ok. 2 benchmarks; 0 failed")

run_oskelp("${WORK_DIR}/ws" bench -p alpha)
require_success("oskelp bench --package")
require_contains("oskelp bench --package" "${run_out}"
                 "bench alpha/benches/alpha.oskl ... ok (")
require_not_contains("oskelp bench --package" "${run_out}"
                     "bench beta/benches/beta.oskl")

run_oskelp("${WORK_DIR}/ws" tree)
string(REPLACE "\\" "/" run_out "${run_out}")
require_success("oskelp tree in a workspace")
require_contains("oskelp tree in a workspace" "${run_out}" "workspace ")
require_contains("oskelp tree in a workspace" "${run_out}" "alpha v0.1.0")
require_contains("oskelp tree in a workspace" "${run_out}" "beta v0.1.0")

# --- 15c. `metadata` prints the workspace graph as JSON ---------------------
file(REMOVE_RECURSE "${WORK_DIR}/ws/.oskel/deps")
run_oskelp("${WORK_DIR}/ws" metadata)
require_success("oskelp metadata in a workspace")
require_contains("oskelp metadata in a workspace" "${run_out}" "\"version\": 1")
require_contains("oskelp metadata in a workspace" "${run_out}"
                 "\"workspace_root\":")
require_contains("oskelp metadata in a workspace" "${run_out}"
                 "\"target_directory\":")
require_contains("oskelp metadata in a workspace" "${run_out}"
                 "\"workspace_members\": [\"alpha\", \"beta\"]")
require_contains("oskelp metadata in a workspace" "${run_out}" "\"name\": \"alpha\"")
require_contains("oskelp metadata in a workspace" "${run_out}" "\"name\": \"beta\"")
require_contains("oskelp metadata in a workspace" "${run_out}" "\"kind\": \"bin\"")
require_contains("oskelp metadata in a workspace" "${run_out}" "\"kind\": \"test\"")
require_contains("oskelp metadata in a workspace" "${run_out}" "\"kind\": \"bench\"")
require_contains("oskelp metadata in a workspace" "${run_out}" "\"name\": \"utils\"")
require_contains("oskelp metadata in a workspace" "${run_out}"
                 "\"source\": \"registry+utils@0.1.0\"")
require_contains("oskelp metadata in a workspace" "${run_out}"
                 "\"resolve\": {\n    \"root\": null,")
if(EXISTS "${WORK_DIR}/ws/.oskel/deps")
  message(FATAL_ERROR "oskelp metadata materialised .oskel/deps")
endif()

run_oskelp("${WORK_DIR}/ws" metadata --package alpha)
require_success("oskelp metadata --package")
require_contains("oskelp metadata --package" "${run_out}" "\"root\": \"alpha\"")
require_not_contains("oskelp metadata --package" "${run_out}" "\"name\": \"beta\"")

run_oskelp("${WORK_DIR}/ws" metadata --no-deps)
require_success("oskelp metadata --no-deps")
require_contains("oskelp metadata --no-deps" "${run_out}" "\"resolve\": null")
require_not_contains("oskelp metadata --no-deps" "${run_out}" "registry+utils")
if(EXISTS "${WORK_DIR}/ws/.oskel/deps")
  message(FATAL_ERROR "oskelp metadata --no-deps materialised .oskel/deps")
endif()

run_oskelp("${WORK_DIR}/ws" metadata --no-deps --format-version 1)
require_success("oskelp metadata --format-version 1")
run_oskelp("${WORK_DIR}/ws" metadata --format-version 2)
require_failure("oskelp metadata rejects an unknown format version" "64")
require_contains("oskelp metadata rejects an unknown format version" "${run_err}"
                 "unsupported --format-version")

# The invoked member wins when the command runs inside it.
run_oskelp("${WORK_DIR}/ws/alpha" build)
require_success("oskelp build from a member")
require_contains("oskelp build from a member" "${run_out}" "built target/alpha")
if(EXISTS "${WORK_DIR}/ws/alpha/target")
  message(FATAL_ERROR "a member wrote its own target/")
endif()

run_oskelp("${WORK_DIR}/ws" clean)
require_success("oskelp clean in a workspace")
if(EXISTS "${WORK_DIR}/ws/target" OR EXISTS "${WORK_DIR}/ws/.oskel")
  message(FATAL_ERROR "oskelp clean left the workspace target/ or .oskel/")
endif()

# --- 15a. A root package is the default member -----------------------------
file(MAKE_DIRECTORY "${WORK_DIR}/wsroot")
run_oskelp("${WORK_DIR}" init wsroot --name root)
require_success("oskelp init a root package")
run_oskelp("${WORK_DIR}/wsroot" new member)
require_success("oskelp new a root workspace member")
file(APPEND "${WORK_DIR}/wsroot/oskel.toml"
     "\n[workspace]\nmembers = [\"member\"]\n")

run_oskelp("${WORK_DIR}/wsroot" build)
require_success("oskelp build defaults to the root package")
require_contains("oskelp build defaults to the root package" "${run_out}"
                 "built target/root")
if(EXISTS "${WORK_DIR}/wsroot/target/member${exe_suffix}")
  message(FATAL_ERROR "the root package build also built a member")
endif()
run_oskelp("${WORK_DIR}/wsroot" build -p member)
require_success("oskelp build -p selects a member of a root package workspace")
require_contains("oskelp build -p selects a member of a root package workspace"
                 "${run_out}" "built target/member")

run_oskelp("${WORK_DIR}/wsroot" add utils --version "0.1.0")
require_success("oskelp add defaults to the root package")
require_file_contains("${WORK_DIR}/wsroot/oskel.toml" "utils = \"0.1.0\"")
run_oskelp("${WORK_DIR}/wsroot" add utils -p member --version "0.1.0")
require_success("oskelp add -p edits the member")
require_file_contains("${WORK_DIR}/wsroot/member/oskel.toml" "utils = \"0.1.0\"")

# --- 15b. An invalid workspace is rejected --------------------------------
file(MAKE_DIRECTORY "${WORK_DIR}/badws")
file(WRITE "${WORK_DIR}/badws/oskel.toml" [=[
[workspace]
members = ["missing"]
]=])
run_oskelp("${WORK_DIR}/badws" build)
require_failure("oskelp build with a missing member" "66")
require_contains("oskelp build with a missing member" "${run_err}"
                 "has no oskel.toml")

run_oskelp("${WORK_DIR}/ws/alpha" add beta --version "0.1.0")
require_failure("oskelp add a registry requirement on a member" "1")
require_contains("oskelp add a registry requirement on a member" "${run_err}"
                 "is a workspace member")

# --- 16. One command line for every project command ----------------------
# `check`, `tree`, `metadata` and `clean` accept the same `--locked`,
# `--package`, `--target`, `--mode` and `--manifest-path` as `build` and ignore
# the ones they do not use, so a script can reuse a command line. A valued
# option not listed as valued would leave its value as a positional
# and fail with "unexpected argument".
run_oskelp("${WORK_DIR}/demo" check --mode hosted --target x86_64-linux-gnu)
require_success("oskelp check with an ignored --mode/--target")
run_oskelp("${WORK_DIR}/demo" tree --mode hosted --target x86_64-linux-gnu --locked)
require_success("oskelp tree with an ignored --mode/--target/--locked")
require_contains("oskelp tree with an ignored --mode/--target/--locked" "${run_out}"
                 "demo v0.1.0")
run_oskelp("${WORK_DIR}/demo" metadata --mode hosted --target x86_64-linux-gnu --no-deps)
require_success("oskelp metadata with an ignored --mode/--target")
run_oskelp("${WORK_DIR}/demo" clean --mode hosted --target x86_64-linux-gnu)
require_success("oskelp clean with an ignored --mode/--target")

# --- 17. A build is cached until an input changes -------------------------
# The compiler writes the files it read and `build` keeps a copy of each of them
# beside the binary, so a second build is up to date, an edit rebuilds and an
# mtime-only touch does not. The comparison is on contents: an edit that keeps
# the file's size is still noticed, which a timestamp cache would miss.
run_oskelp("${WORK_DIR}" new cachedemo)
require_success("oskelp new cachedemo")

run_oskelp("${WORK_DIR}/cachedemo" build)
require_success("the first build of a fresh project")
require_contains("the first build of a fresh project" "${run_out}"
                 "built target/cachedemo")
if(NOT EXISTS "${WORK_DIR}/cachedemo/target/.oskelp/cachedemo/manifest")
  message(FATAL_ERROR "oskelp build did not record a cache entry")
endif()

run_oskelp("${WORK_DIR}/cachedemo" build)
require_success("the second build")
require_contains("the second build" "${run_out}" "up to date target/cachedemo")

# A touch changes no content, so the cache stays valid.
file(TOUCH "${WORK_DIR}/cachedemo/src/cachedemo/greeting.oskl")
run_oskelp("${WORK_DIR}/cachedemo" build)
require_success("a build after an mtime-only touch")
require_contains("a build after an mtime-only touch" "${run_out}"
                 "up to date target/cachedemo")

# `Hello, ` -> `Howdy, ` keeps the file the same size.
file(READ "${WORK_DIR}/cachedemo/src/cachedemo/greeting.oskl" cached_greeting)
string(REPLACE "Hello, " "Howdy, " cached_greeting "${cached_greeting}")
file(WRITE "${WORK_DIR}/cachedemo/src/cachedemo/greeting.oskl" "${cached_greeting}")
run_oskelp("${WORK_DIR}/cachedemo" build)
require_success("a build after a same-size edit of a dependency module")
require_contains("a build after a same-size edit of a dependency module" "${run_out}"
                 "built target/cachedemo")
if(OSKEL_AOT_RUNNABLE)
  execute_process(
    COMMAND "${WORK_DIR}/cachedemo/target/cachedemo${exe_suffix}"
    RESULT_VARIABLE cached_exit
    OUTPUT_VARIABLE cached_out
    ERROR_VARIABLE cached_err)
  if(NOT cached_exit EQUAL 0)
    message(FATAL_ERROR
      "the rebuilt binary failed (exit ${cached_exit})\n--- stderr ---\n${cached_err}")
  endif()
  require_contains("the rebuilt binary" "${cached_out}" "Howdy, world!")
endif()

# A different target writes a different image, so the entry cannot be reused.
run_oskelp("${WORK_DIR}/cachedemo" build --target x86_64-windows-win64)
require_success("a build for another target")
require_contains("a build for another target" "${run_out}"
                 "built target/cachedemo.exe")
run_oskelp("${WORK_DIR}/cachedemo" build --target x86_64-windows-win64)
require_success("a second build for another target")
require_contains("a second build for another target" "${run_out}"
                 "up to date target/cachedemo.exe")

# The cache lives under target/, so `clean` removes it with the binaries.
run_oskelp("${WORK_DIR}/cachedemo" clean)
require_success("oskelp clean removes the cache")
if(EXISTS "${WORK_DIR}/cachedemo/target")
  message(FATAL_ERROR "oskelp clean left target/ behind")
endif()
run_oskelp("${WORK_DIR}/cachedemo" build)
require_success("a build after clean")
require_contains("a build after clean" "${run_out}" "built target/cachedemo")

# --- 16. Annotation processors turn the model into generated modules --------
# A package declares its processors in `[annotations]`; every command that
# compiles runs them first, over the model `oskel --annotations-json` produces
# for every module under `src/`. The generated modules land inside `src/`, so
# the compiler imports them like any other module.
set(annotated "${WORK_DIR}/annotated")
file(MAKE_DIRECTORY "${annotated}/src/annotated")
file(MAKE_DIRECTORY "${annotated}/processors")
file(WRITE "${annotated}/oskel.toml" [=[[package]
name = "annotated"
version = "0.1.0"
entry = "src/annotated/main.oskl"

[annotations]
processors = ["processors/routes.oskl"]
]=])
file(WRITE "${annotated}/src/annotated/routes.oskl" [=[@interface Route {
  path: string;
}
]=])
file(WRITE "${annotated}/src/annotated/main.oskl" [=[import { Route } from annotated.routes;
import generated.routes;

@Route(path = "/users")
fn handler(): void {}

@Route(path = "/orders")
fn orders(): void {}

fn main(): void {
  print(routes.handlerRoute());
  print(routes.ordersRoute());
}

main();
]=])
file(WRITE "${annotated}/processors/routes.oskl" [=[// One `<target>Route()` accessor per `@Route` use in the project.
import std.fs;
import std.json;
import std.path as path;

fn generate(modelPath: string, output: string): void {
  let model = json.parse(fs.readText(modelPath));
  let lines = [];
  for module in model["modules"] {
    for use in module["uses"] {
      if (use["annotation"] != "Route") {
        continue;
      }
      var routePath = "";
      for argument in use["arguments"] {
        if (argument["name"] == "path" && type(argument["value"]) == "string") {
          routePath = argument["value"];
        }
      }
      let name = use["target"]["name"];
      lines.push("fn " + name + "Route(): string { return \"" + routePath + "\"; }");
    }
  }
  var text = "// generated by processors/routes.oskl\n";
  for line in lines {
    text = text + line + "\n";
  }
  fs.writeText(path.join(output, "routes.oskl"), text);
}

let argv = args();
if (len(argv) < 2) {
  panic("the processor expects a model file and an output directory");
}
generate(argv[0], argv[1]);
]=])

# The query reports the merged document a processor reads: the package, every
# module's own model and the declaring module of an imported use.
run_oskelp("${annotated}" annotations)
require_success("oskelp annotations")
require_contains("oskelp annotations" "${run_out}" [["package": "annotated"]])
require_contains("oskelp annotations" "${run_out}" [["annotation": "Route"]])
require_contains("oskelp annotations" "${run_out}" [["value": "/users"]])
require_contains("oskelp annotations" "${run_out}" [["module": "annotated.routes"]])
require_contains("oskelp annotations" "${run_out}" [["name": "Route","doc": ""]])
if(EXISTS "${annotated}/src/generated")
  message(FATAL_ERROR "oskelp annotations ran the processors")
endif()
if(NOT EXISTS "${annotated}/target/annotations/annotations.json")
  message(FATAL_ERROR "oskelp annotations did not write the model under target/")
endif()

# `--output` writes the same document.
run_oskelp("${annotated}" annotations --output model.json)
require_success("oskelp annotations --output")
require_file_contains("${annotated}/model.json" [["value": "/orders"]])

# A build runs the processor, compiles the generated module and runs it.
run_oskelp("${annotated}" build)
require_success("building a project with an annotation processor")
require_contains("building a project with an annotation processor" "${run_out}"
                 "built target/annotated")
require_file_contains("${annotated}/src/generated/routes.oskl"
                      [=[fn handlerRoute(): string { return "/users"; }]=])
run_oskelp("${annotated}" run)
require_success("running a project with an annotation processor")
require_contains("running a project with an annotation processor" "${run_out}" "/users")
require_contains("running a project with an annotation processor" "${run_out}" "/orders")
if(OSKEL_AOT_RUNNABLE)
  execute_process(
    COMMAND "${annotated}/target/annotated${exe_suffix}"
    RESULT_VARIABLE annotated_exit
    OUTPUT_VARIABLE annotated_out
    ERROR_VARIABLE annotated_err)
  if(NOT annotated_exit EQUAL 0)
    message(FATAL_ERROR
      "the generated binary failed (exit ${annotated_exit})\n--- stderr ---\n${annotated_err}")
  endif()
  require_contains("the generated binary" "${annotated_out}" "/users")
  require_contains("the generated binary" "${annotated_out}" "/orders")
endif()

# The output directory belongs to the processors: a stale file from an earlier
# run must not survive into the next build.
file(WRITE "${annotated}/src/generated/stale.oskl" "fn stale(): void {}\n")
run_oskelp("${annotated}" build)
require_success("a rebuild refreshes the generated directory")
if(EXISTS "${annotated}/src/generated/stale.oskl")
  message(FATAL_ERROR "a rebuild left a stale generated module behind")
endif()

# The output must stay inside `src/`: that is the only module root, so a module
# written anywhere else could not be imported.
file(READ "${annotated}/oskel.toml" annotated_manifest)
string(REPLACE "[annotations]\nprocessors"
               "[annotations]\noutput = \"target/generated\"\nprocessors"
               annotated_manifest "${annotated_manifest}")
file(WRITE "${annotated}/oskel.toml" "${annotated_manifest}")
run_oskelp("${annotated}" build)
require_failure("an output directory outside src/" "1")
require_contains("an output directory outside src/" "${run_err}"
                 "must be a directory inside 'src/'")
file(WRITE "${annotated}/oskel.toml" [=[[package]
name = "annotated"
version = "0.1.0"
entry = "src/annotated/main.oskl"

[annotations]
processors = ["processors/routes.oskl"]
]=])

# A processor that is missing and one that fails are both reported by name.
file(READ "${annotated}/oskel.toml" annotated_manifest)
string(REPLACE "processors/routes.oskl" "processors/nope.oskl"
               annotated_missing "${annotated_manifest}")
file(WRITE "${annotated}/oskel.toml" "${annotated_missing}")
run_oskelp("${annotated}" build)
require_failure("a missing annotation processor" "1")
require_contains("a missing annotation processor" "${run_err}"
                 "annotation processor 'processors/nope.oskl' does not exist")

file(WRITE "${annotated}/processors/fail.oskl" "panic(\"boom\");\n")
string(REPLACE "processors/routes.oskl" "processors/fail.oskl"
               annotated_failing "${annotated_manifest}")
file(WRITE "${annotated}/oskel.toml" "${annotated_failing}")
run_oskelp("${annotated}" build)
require_failure("a failing annotation processor" "70")
require_contains("a failing annotation processor" "${run_err}"
                 "annotation processor 'processors/fail.oskl' exited with status 70")
file(WRITE "${annotated}/oskel.toml" "${annotated_manifest}")

# A published package carries its processors and its generated sources, and a
# package whose modules a consumer imports must generate inside `src/<name>/`:
# a dependency exposes exactly that directory.
set(annlib "${WORK_DIR}/annlib")
file(MAKE_DIRECTORY "${annlib}/src/annlib")
file(MAKE_DIRECTORY "${annlib}/processors")
file(WRITE "${annlib}/oskel.toml" [=[[package]
name = "annlib"
version = "0.1.0"
entry = "src/annlib/main.oskl"

[annotations]
processors = ["processors/nodes.oskl"]
output = "src/annlib/generated"
]=])
file(WRITE "${annlib}/src/annlib/node.oskl" [=[@interface Node {
  id: int;
}
]=])
file(WRITE "${annlib}/src/annlib/main.oskl" [=[import { Node } from annlib.node;
import annlib.generated.registry;

@Node(id = 7)
fn alpha(): void {}

fn main(): void {
  print(registry.describe());
}

main();
]=])
file(WRITE "${annlib}/processors/nodes.oskl" [=[import std.fs;
import std.json;
import std.path as path;

let argv = args();
let model = json.parse(fs.readText(argv[0]));
var id = 0;
for module in model["modules"] {
  for use in module["uses"] {
    if (use["annotation"] != "Node") {
      continue;
    }
    for argument in use["arguments"] {
      if (argument["name"] == "id" && type(argument["value"]) == "int") {
        id = argument["value"];
      }
    }
  }
}
fs.writeText(path.join(argv[1], "registry.oskl"),
             "fn describe(): string { return \"" + str(id) + "\"; }\n");
]=])

run_oskelp("${annlib}" run)
require_success("running a library package with a processor")
require_contains("running a library package with a processor" "${run_out}" "7")

set(annotations_registry "${WORK_DIR}/registry-annotations")
file(MAKE_DIRECTORY "${annotations_registry}")
set(ENV{OSKEL_REGISTRY} "${annotations_registry}")
run_oskelp("${annlib}" publish)
require_success("publishing a package with an annotation processor")
foreach(file oskel.toml processors/nodes.oskl src/annlib/generated/registry.oskl)
  if(NOT EXISTS "${annotations_registry}/annlib/0.1.0/${file}")
    message(FATAL_ERROR "the published copy is missing '${file}'")
  endif()
endforeach()

# A processor outside the package directory cannot travel with the copy.
file(WRITE "${WORK_DIR}/outside.oskl" "// outside the package\n")
file(READ "${annlib}/oskel.toml" annlib_manifest)
string(REPLACE "processors/nodes.oskl" "../outside.oskl" annlib_outside
               "${annlib_manifest}")
file(WRITE "${annlib}/oskel.toml" "${annlib_outside}")
run_oskelp("${annlib}" publish)
require_failure("publishing a processor outside the package" "1")
require_contains("publishing a processor outside the package" "${run_err}"
                 "must live inside the package directory")
file(WRITE "${annlib}/oskel.toml" "${annlib_manifest}")

run_oskelp("${WORK_DIR}" new consumer)
require_success("oskelp new consumer")
run_oskelp("${WORK_DIR}/consumer" add annlib --version 0.1.0)
require_success("depending on a published package with an annotation processor")
file(WRITE "${WORK_DIR}/consumer/src/consumer/main.oskl" [=[import annlib.generated.registry;

print(annlib.generated.registry.describe());
]=])
run_oskelp("${WORK_DIR}/consumer" run)
require_success("running a consumer of a published generated module")
require_contains("running a consumer of a published generated module" "${run_out}" "7")
unset(ENV{OSKEL_REGISTRY})

# A project without the section is untouched: nothing under target/annotations
# and nothing under src/generated.
run_oskelp("${WORK_DIR}/demo" build)
require_success("a project without annotation processors")
if(EXISTS "${WORK_DIR}/demo/target/annotations")
  message(FATAL_ERROR "a project without [annotations] wrote a model")
endif()

unset(ENV{OSKEL_REGISTRY})

message(STATUS "oskelp end-to-end: all checks passed")
