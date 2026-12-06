# Builds the Oskel `oskelp` (tools/oskelp) with the AOT backend and runs its
# own suite through that native binary. The bootstrap launcher covers the VM
# path; this test keeps the hosted AOT image buildable and runnable too.
#
# On a host where the x86-64 AOT image cannot run (arm64 macOS), the test
# reports a skip; `oskelp.oskl_suite` still runs the same suite through the VM.
#
# Inputs: OSKEL_EXE, OSKELC_EXE, PROJECT_DIR, AOT_RUNNABLE, WORK_DIR.

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED PROJECT_DIR OR NOT DEFINED WORK_DIR)
  message(FATAL_ERROR "run_oskelp_oskl.cmake needs OSKEL_EXE, PROJECT_DIR and WORK_DIR")
endif()

if(NOT AOT_RUNNABLE)
  message(STATUS "oskelp.oskl_native: skipped (the AOT image cannot run on this host)")
  return()
endif()

set(SOURCE "${PROJECT_DIR}/src/oskelp/main.oskl")
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

set(SUFFIX "")
if(CMAKE_HOST_WIN32)
  set(SUFFIX ".exe")
endif()
set(BINARY "${WORK_DIR}/oskelp-native${SUFFIX}")

# The hosted link drives a C compiler at run time, and on Windows CTest does
# not inherit the MSVC environment from the build step.
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows")
  include("${CMAKE_CURRENT_LIST_DIR}/hosted_cc.cmake")
  oskel_prepare_hosted_cc()
endif()

execute_process(
  COMMAND ${CMAKE_COMMAND} -E env "OSKEL_MODULE_ROOT=${PROJECT_DIR}/src"
          "${OSKEL_EXE}" build --mode hosted "${SOURCE}" -o "${BINARY}"
  RESULT_VARIABLE build_status
  OUTPUT_VARIABLE build_output
  ERROR_VARIABLE build_error)
if(NOT build_status EQUAL 0)
  message(FATAL_ERROR
    "oskel build --mode hosted failed for tools/oskelp (${build_status})\n"
    "${build_output}${build_error}")
endif()

execute_process(
  COMMAND ${CMAKE_COMMAND} -E env "OSKEL=${OSKEL_EXE}" "OSKELC=${OSKELC_EXE}"
          "${BINARY}" test
  WORKING_DIRECTORY "${PROJECT_DIR}"
  RESULT_VARIABLE test_status
  OUTPUT_VARIABLE test_output
  ERROR_VARIABLE test_error)
if(NOT test_status EQUAL 0)
  message(FATAL_ERROR
    "the native oskelp suite failed (${test_status})\n"
    "${test_output}${test_error}")
endif()
if(NOT test_output MATCHES "test result: ok\\.")
  message(FATAL_ERROR "the native oskelp suite did not report success\n${test_output}")
endif()

message(STATUS "oskelp.oskl_native: the native Oskel implementation passes its suite")
