# `oskel build` is a forwarder: the engine runs the VM, the compiler produces
# the artifact.
#
# `oskel build <file> ...` starts `oskelc` with the same arguments and returns
# its exit status. Three things have to hold, and each is a way the forwarder
# can break:
#
#   1. A successful build produces a runnable binary (the arguments and the
#      streams reach the child).
#   2. A failing build reports the compiler's own code -- 65 for a compile
#      error -- instead of a generic failure of the engine.
#   3. A missing compiler is named: 69 with a message that says how to point at
#      one. `$OSKELC` names a path that does not exist, and an `oskel` copied
#      away from its `oskelc` with an empty `PATH` covers both lookups.
#
# Expects:
#   -DOSKEL_EXE=<path to the oskel executable>
#   -DOSKEL_SCRIPT=<a .oskl file that builds and prints something>

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKEL_SCRIPT)
  message(FATAL_ERROR "oskel_build_forwards.cmake requires OSKEL_EXE and OSKEL_SCRIPT")
endif()

if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows")
  set(exe_suffix ".exe")
else()
  set(exe_suffix "")
endif()

set(work "${CMAKE_CURRENT_BINARY_DIR}/oskel-build-forwards")
file(REMOVE_RECURSE "${work}")
file(MAKE_DIRECTORY "${work}")

# --- 1. the build itself -------------------------------------------------
set(binary "${work}/forwarded${exe_suffix}")
execute_process(
  COMMAND "${OSKEL_EXE}" build "${OSKEL_SCRIPT}" -o "${binary}"
  RESULT_VARIABLE build_exit
  OUTPUT_VARIABLE build_stdout
  ERROR_VARIABLE build_stderr
)
if(NOT build_exit EQUAL 0)
  message(FATAL_ERROR
    "`oskel build` exited ${build_exit}\n--- stdout ---\n${build_stdout}\n"
    "--- stderr ---\n${build_stderr}")
endif()
if(NOT EXISTS "${binary}")
  message(FATAL_ERROR "`oskel build` did not write '${binary}'")
endif()
execute_process(
  COMMAND "${binary}"
  RESULT_VARIABLE run_exit
  OUTPUT_VARIABLE run_stdout
  ERROR_VARIABLE run_stderr
)
if(NOT run_exit EQUAL 0)
  message(FATAL_ERROR
    "the forwarded binary exited ${run_exit}\n--- stderr ---\n${run_stderr}")
endif()
if(run_stdout STREQUAL "")
  message(FATAL_ERROR "the forwarded binary printed nothing")
endif()

# --- 2. the compiler's exit code is the engine's -------------------------
file(WRITE "${work}/broken.oskl" "fn main() -> int {\n  return ;\n}\n")
execute_process(
  COMMAND "${OSKEL_EXE}" build "${work}/broken.oskl" -o "${work}/broken${exe_suffix}"
  RESULT_VARIABLE broken_exit
  OUTPUT_VARIABLE broken_stdout
  ERROR_VARIABLE broken_stderr
)
if(NOT broken_exit EQUAL 65)
  message(FATAL_ERROR
    "a compile error through `oskel build` exited ${broken_exit}, expected 65\n"
    "--- stderr ---\n${broken_stderr}")
endif()
if(NOT broken_stderr MATCHES "error:")
  message(FATAL_ERROR "the compile error did not reach the engine's stderr:\n${broken_stderr}")
endif()

# --- 3. a missing compiler is named --------------------------------------
execute_process(
  COMMAND "${CMAKE_COMMAND}" -E env "OSKELC=${work}/no-such-oskelc"
    "${OSKEL_EXE}" build "${OSKEL_SCRIPT}" -o "${work}/nope${exe_suffix}"
  RESULT_VARIABLE override_exit
  OUTPUT_VARIABLE override_stdout
  ERROR_VARIABLE override_stderr
)
if(NOT override_exit EQUAL 69)
  message(FATAL_ERROR
    "a bad \$OSKELC exited ${override_exit}, expected 69\n--- stderr ---\n${override_stderr}")
endif()
if(NOT override_stderr MATCHES "no-such-oskelc")
  message(FATAL_ERROR "the bad \$OSKELC is not named in the message:\n${override_stderr}")
endif()

# The same engine, alone: no `oskelc` beside it and an empty `PATH`.
file(COPY "${OSKEL_EXE}" DESTINATION "${work}/alone")
execute_process(
  COMMAND "${CMAKE_COMMAND}" -E env "OSKELC=" "PATH="
    "${work}/alone/oskel${exe_suffix}" build "${OSKEL_SCRIPT}" -o "${work}/alone${exe_suffix}"
  RESULT_VARIABLE alone_exit
  OUTPUT_VARIABLE alone_stdout
  ERROR_VARIABLE alone_stderr
)
if(NOT alone_exit EQUAL 69)
  message(FATAL_ERROR
    "an `oskel` with no compiler exited ${alone_exit}, expected 69\n"
    "--- stderr ---\n${alone_stderr}")
endif()
if(NOT alone_stderr MATCHES "OSKELC")
  message(FATAL_ERROR
    "the message does not say how to name a compiler:\n${alone_stderr}")
endif()

message(STATUS "oskel build forwards to oskelc")
