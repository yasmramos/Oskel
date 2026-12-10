# End-to-end test for the `examples/osklog` project.
#
# Copies the project to a scratch directory, then drives `oskelp` through
# check, the unit tests, a native build and the CLI queries. The native and VM
# JSON projections must be byte-identical.
#
# Registered by CMakeLists.txt. Expects:
#   -DOSKELP_EXE=<path to the oskelp executable>
#   -DOSKEL_EXE=<path to the oskel executable>
#   -DOSKELC_EXE=<path to the oskelc executable>
#   -DOSKEL_AOT_RUNNABLE=<ON|OFF>
#   -DEXAMPLE_DIR=<path to examples/osklog>
#   -DWORK_DIR=<scratch directory>

if(NOT DEFINED OSKELP_EXE OR NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKELC_EXE
   OR NOT DEFINED OSKEL_AOT_RUNNABLE OR NOT DEFINED EXAMPLE_DIR
   OR NOT DEFINED WORK_DIR)
  message(FATAL_ERROR
    "run_example_osklog.cmake requires OSKELP_EXE, OSKEL_EXE, OSKELC_EXE, "
    "OSKEL_AOT_RUNNABLE, EXAMPLE_DIR and WORK_DIR")
endif()

if(NOT EXISTS "${OSKELP_EXE}")
  message(FATAL_ERROR "oskelp executable not found: ${OSKELP_EXE}")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
file(COPY "${EXAMPLE_DIR}" DESTINATION "${WORK_DIR}"
  PATTERN "target" EXCLUDE
  PATTERN ".oskel" EXCLUDE)
set(project "${WORK_DIR}/osklog")

include("${CMAKE_CURRENT_LIST_DIR}/hosted_cc.cmake")
if(WIN32)
  oskel_prepare_hosted_cc()
endif()

set(ENV{OSKEL} "${OSKEL_EXE}")
set(ENV{OSKELC} "${OSKELC_EXE}")
unset(ENV{OSKEL_MODULE_ROOT})

set(exe_suffix "")
if(WIN32)
  set(exe_suffix ".exe")
endif()

macro(run_oskelp)
  execute_process(
    COMMAND "${OSKELP_EXE}" ${ARGN}
    WORKING_DIRECTORY "${project}"
    RESULT_VARIABLE run_exit
    OUTPUT_VARIABLE run_out
    ERROR_VARIABLE run_err)
endmacro()

macro(run_native)
  execute_process(
    COMMAND "${project}/target/osklog${exe_suffix}" ${ARGN}
    WORKING_DIRECTORY "${project}"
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

function(require_contains label haystack needle)
  string(FIND "${haystack}" "${needle}" position)
  if(position EQUAL -1)
    message(FATAL_ERROR "${label}: expected '${needle}' in:\n${haystack}")
  endif()
endfunction()

function(require_same label left right)
  string(REPLACE "\r\n" "\n" left "${left}")
  string(REPLACE "\r\n" "\n" right "${right}")
  if(NOT "${left}" STREQUAL "${right}")
    message(FATAL_ERROR
      "${label}: the outputs differ\n"
      "--- left ---\n${left}\n--- right ---\n${right}")
  endif()
endfunction()

macro(run_numeric_case label condition expected)
  run_native(--no-color -c -w "${condition}" samples/numeric.jsonl)
  require_success("${label} native")
  require_contains("${label} native" "${run_out}" "${expected}")
  set(native_numeric "${run_out}")
  run_oskelp(run -- --no-color -c -w "${condition}" samples/numeric.jsonl)
  require_success("${label} VM")
  require_same("${label} VM and native" "${run_out}" "${native_numeric}")
endmacro()

# --- 1. the project compiles and its unit tests pass ------------------------
run_oskelp(check)
require_success("oskelp check")
require_contains("oskelp check" "${run_out}" "checked src/osklog/main.oskl")

run_oskelp(test)
require_success("oskelp test")
require_contains("oskelp test" "${run_out}" "0 failed")

# --- 2. the native binary builds -------------------------------------------
# `args()` reads the process argument vector. The freestanding Windows image
# has no command line (PHASE 10.3b), so the CLI needs the hosted link there;
# Linux keeps the freestanding image and macOS already defaults to hosted.
set(native_mode_args "")
if(WIN32)
  set(native_mode_args --mode hosted)
endif()
run_oskelp(build ${native_mode_args})
require_success("oskelp build")
require_contains("oskelp build" "${run_out}" "built target/")

if(NOT OSKEL_AOT_RUNNABLE)
  message(STATUS "AOT output cannot run on this host; build checked only")
  return()
endif()

# --- 3. the CLI answers the same on the VM and the native binary -----------
run_native(--json -s level,status -w status>=400 samples/access.log)
require_success("native --json")
set(native_json "${run_out}")

run_oskelp(run -- --json -s level,status -w status>=400 samples/access.log)
require_success("VM --json")
require_same("VM and native --json" "${run_out}" "${native_json}")
require_contains("native --json" "${native_json}" "{\"level\":\"warn\",\"status\":404}")

run_native(--no-color -c -w status>=500 samples/access.log)
require_success("native --count")
require_contains("native --count" "${run_out}" "2")
set(native_count "${run_out}")

# The scoped JSON-lines reader reads the tail again by seeking back; CRLF and
# a final line without a newline must not lose or double a record.
file(WRITE "${project}/samples/crlf.jsonl"
  "{\"status\":500}\r\n{\"status\":200}\r\n{\"status\":503}\r\n")
file(WRITE "${project}/samples/last.jsonl"
  "{\"status\":500}\n{\"status\":200}\n{\"status\":503}")
run_native(--no-color -c -w status>=500 samples/crlf.jsonl)
require_success("native CRLF count")
require_contains("native CRLF count" "${run_out}" "2")

run_native(--no-color -c -w status>=500 samples/last.jsonl)
require_success("native last-line count")
require_contains("native last-line count" "${run_out}" "2")

# A long JSONL stream keeps the arena under GC pressure: the fast numeric
# path returns an int without a slice, and the collector used to follow a
# pointer into a free block and read a free-list link as a block size.
string(REPEAT "{\"time\":\"2026-12-08T10:00:02Z\",\"level\":\"debug\",\"status\":500,\"latency_ms\":238.8,\"method\":\"PUT\",\"path\":\"/api/users\",\"msg\":\"unavailable\"}\n" 4000 stress_lines)
file(WRITE "${project}/samples/stress.jsonl" "${stress_lines}")
run_native(--no-color -c -w status>=500 samples/stress.jsonl)
require_success("native stress count")
require_contains("native stress count" "${run_out}" "4000")
set(native_stress "${run_out}")
run_oskelp(run -- --no-color -c -w status>=500 samples/stress.jsonl)
require_success("VM stress count")
require_same("VM and native stress count" "${run_out}" "${native_stress}")

# The integer condition compares the parsed value in place. A double or a
# missing field falls back to the general comparison, so both engines agree.
file(WRITE "${project}/samples/numeric.jsonl"
  "{\"status\":200}\n"
  "{\"status\":404}\n"
  "{\"status\":500}\n"
  "{\"status\":503}\n")
run_numeric_case("numeric equal" "status = 500" "1")
run_numeric_case("numeric not equal" "status != 500" "3")
run_numeric_case("numeric greater" "status > 500" "1")
run_numeric_case("numeric greater equal" "status >= 500" "2")
run_numeric_case("numeric less" "status < 500" "2")
run_numeric_case("numeric less equal" "status <= 500" "3")
run_numeric_case("numeric double equal" "status = 500.0" "1")
run_numeric_case("numeric double greater" "status > 500.5" "1")

# The count path stops at --limit before it scans another line.
run_native(--no-color -c -n 2 -w status>=500 samples/stress.jsonl)
require_success("native count limit")
require_contains("native count limit" "${run_out}" "2")
set(native_limit "${run_out}")
run_oskelp(run -- --no-color -c -n 2 -w status>=500 samples/stress.jsonl)
require_success("VM count limit")
require_same("VM and native count limit" "${run_out}" "${native_limit}")

# A string equality compares the field bytes in place. The escaped value takes
# the decoding fallback, so both paths keep the same answer.
file(WRITE "${project}/samples/strings.jsonl"
  "{\"level\":\"info\",\"msg\":\"plain\"}\n"
  "{\"level\":\"error\",\"msg\":\"a\\u0062\"}\n")
run_native(--no-color -c -w level=info samples/strings.jsonl)
require_success("native string equality")
require_contains("native string equality" "${run_out}" "1")
set(native_string_eq "${run_out}")
run_oskelp(run -- --no-color -c -w level=info samples/strings.jsonl)
require_success("VM string equality")
require_same("VM and native string equality" "${run_out}" "${native_string_eq}")

run_native(--no-color -c -w level!=info samples/strings.jsonl)
require_success("native string inequality")
require_contains("native string inequality" "${run_out}" "1")

run_native(--json -s level -w level=info samples/strings.jsonl)
require_success("native string projection")
require_contains("native string projection" "${run_out}" "{\"level\":\"info\"}")
set(native_string_projection "${run_out}")
run_oskelp(run -- --json -s level -w level=info samples/strings.jsonl)
require_success("VM string projection")
require_same("VM and native string projection" "${run_out}" "${native_string_projection}")

run_native(--no-color -c -w msg=ab samples/strings.jsonl)
require_success("native escaped string equality")
require_contains("native escaped string equality" "${run_out}" "1")
set(native_escaped "${run_out}")
run_oskelp(run -- --no-color -c -w msg=ab samples/strings.jsonl)
require_success("VM escaped string equality")
require_same("VM and native escaped string equality" "${run_out}" "${native_escaped}")

run_native(--no-color -c --stats latency_ms samples/access.log)
require_success("native count with stats")
require_contains("native count with stats" "${run_out}" "10")

run_oskelp(run -- -c -w status>=500 samples/access.log)
require_success("VM --count")
require_same("VM and native --count" "${run_out}" "${native_count}")

run_native(--no-color -c -w level=error --format csv samples/access.csv)
require_success("native CSV count")
require_contains("native CSV count" "${run_out}" "1")

run_native(--stats latency_ms --json samples/access.log)
require_success("native --stats")
require_contains("native --stats" "${run_out}" "\"field\":\"latency_ms\"")
require_contains("native --stats" "${run_out}" "\"count\":10")

run_native(--no-color -c "samples/*.log")
require_success("native glob")
require_contains("native glob" "${run_out}" "14")

run_native(--no-color -e "timeout|unavailable" samples/access.log)
require_success("native --regex")
require_contains("native --regex" "${run_out}" "database timeout")

run_native(--help)
require_success("native --help")
require_contains("native --help" "${run_out}" "Usage: osklog")

run_native(-w status samples/access.log)
require_failure("native malformed --where" 64)
require_contains("native malformed --where" "${run_err}" "expected 'field OP value'")

run_native(-e "[" samples/access.log)
require_failure("native malformed --regex" 64)
require_contains("native malformed --regex" "${run_err}" "invalid --regex")
