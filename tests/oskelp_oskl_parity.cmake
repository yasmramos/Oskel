# The Oskel `oskelp` (tools/oskelp) against the C++ reference
# (tools/oskelp.cpp): the same workflow must print the same lines and leave the
# same files behind, so the two binaries are interchangeable for the commands
# the Oskel implementation covers.
#
# The Oskel program is built with the AOT backend (`oskel build --mode hosted`),
# which is also what proves it is a real native program; on a host where that
# image cannot run the VM runs the same source instead.
#
# Inputs: OSKEL_EXE, OSKELC_EXE, OSKELP_EXE (the reference), PROJECT_DIR
# (tools/oskelp), AOT_RUNNABLE, WORK_DIR.

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKELP_EXE OR NOT DEFINED PROJECT_DIR)
  message(FATAL_ERROR "oskelp_oskl_parity.cmake needs OSKEL_EXE, OSKELP_EXE and PROJECT_DIR")
endif()

set(SOURCE "${PROJECT_DIR}/src/oskelp/main.oskl")
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

set(SUFFIX "")
if(CMAKE_HOST_WIN32)
  set(SUFFIX ".exe")
endif()

set(ENVIRONMENT "${CMAKE_COMMAND}" -E env
    "OSKEL=${OSKEL_EXE}" "OSKELC=${OSKELC_EXE}")

# The Oskel side: the native image when the host can run it, the VM otherwise.
set(OSKELP_OSKL ${WORK_DIR}/oskelp-oskl${SUFFIX})
if(AOT_RUNNABLE)
  execute_process(
    COMMAND ${CMAKE_COMMAND} -E env "OSKEL_MODULE_ROOT=${PROJECT_DIR}/src"
            "${OSKEL_EXE}" build --mode hosted "${SOURCE}" -o "${OSKELP_OSKL}"
    RESULT_VARIABLE build_status
    OUTPUT_VARIABLE build_output
    ERROR_VARIABLE build_error)
  if(NOT build_status EQUAL 0)
    message(FATAL_ERROR "oskel build --mode hosted failed for tools/oskelp (${build_status})\n${build_output}${build_error}")
  endif()
  set(OSKELP_OSKL_COMMAND "${OSKELP_OSKL}")
else()
  set(OSKELP_OSKL_COMMAND "${CMAKE_COMMAND}" -E env
      "OSKEL_MODULE_ROOT=${PROJECT_DIR}/src" "${OSKEL_EXE}" "${SOURCE}")
endif()

# One step: the command's combined output and its exit code, appended to the
# `record` of the caller. A macro, not a function, because `record` is appended.
macro(step label directory)
  execute_process(
    COMMAND ${ENVIRONMENT} ${ARGN}
    WORKING_DIRECTORY "${directory}"
    RESULT_VARIABLE status
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error)
  string(APPEND record "== ${label}\n${output}${error}rc=${status}\n")
endmacro()

function(replay root out)
  set(command ${ARGN})
  set(record "")
  file(MAKE_DIRECTORY "${root}")
  step("new app" "${root}" ${command} new app --name app --vcs none)
  step("new util" "${root}" ${command} new util --name util --vcs none)
  step("add" "${root}/app" ${command} add util --path ../util)
  file(WRITE "${root}/app/src/app/main.oskl"
       "import { message } from util.greeting;\n\nprint(message(\"dep\"));\n")
  step("tree" "${root}/app" ${command} tree)
  step("build" "${root}/app" ${command} build)
  step("run" "${root}/app" ${command} run)
  step("check" "${root}/app" ${command} check)
  step("test" "${root}/app" ${command} test)
  step("remove" "${root}/app" ${command} remove util)
  step("tree after remove" "${root}/app" ${command} tree)
  step("clean" "${root}/app" ${command} clean)
  step("version" "${root}" ${command} -v)
  # The project's own suite, run by the binary under test: `oskelp` testing
  # `oskelp`.
  file(COPY "${PROJECT_DIR}/" DESTINATION "${root}/oskelp-project"
       PATTERN "target" EXCLUDE PATTERN ".oskel" EXCLUDE)
  step("self test" "${root}/oskelp-project" ${command} test)
  set(${out} "${record}" PARENT_SCOPE)
endfunction()

replay("${WORK_DIR}/reference" reference_log ${OSKELP_EXE})
replay("${WORK_DIR}/oskel" oskel_log ${OSKELP_OSKL_COMMAND})

if(NOT reference_log STREQUAL oskel_log)
  string(REPLACE ";" " " shown_command "${OSKELP_OSKL_COMMAND}")
  message(FATAL_ERROR
    "the two oskelp binaries disagree (Oskel side: ${shown_command})\n"
    "--- reference ---\n${reference_log}\n--- oskel ---\n${oskel_log}")
endif()

# The files each side wrote must match too: the manifest edits, the lockfile,
# the materialised dependencies and the project skeleton.
function(collect_files root out)
  file(GLOB_RECURSE entries RELATIVE "${root}" "${root}/*")
  set(lines "")
  foreach(entry IN LISTS entries)
    if(entry MATCHES "^(reference|oskel)/(app|util)/target/" OR
       entry MATCHES "/target/" OR
       entry MATCHES "^\\.oskel/deps/.*\\.(o|exe)$")
      continue()
    endif()
    if(IS_DIRECTORY "${root}/${entry}")
      string(APPEND lines "d ${entry}\n")
    else()
      file(READ "${root}/${entry}" content)
      string(APPEND lines "f ${entry}\n${content}\n")
    endif()
  endforeach()
  set(${out} "${lines}" PARENT_SCOPE)
endfunction()

collect_files("${WORK_DIR}/reference" reference_files)
collect_files("${WORK_DIR}/oskel" oskel_files)
if(NOT reference_files STREQUAL oskel_files)
  message(FATAL_ERROR "the two oskelp binaries left different files in ${WORK_DIR}")
endif()

message(STATUS "oskelp parity: the Oskel implementation matches the reference")
