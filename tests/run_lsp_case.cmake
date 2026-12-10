# Drives oskel-lsp over a scripted JSON-RPC session (tests/lsp_session.py).
# The session needs a real pair of pipes, so it is a Python script; a host
# without Python 3 skips the check, the same policy as `check_icons.cmake`.
find_package(Python3 COMPONENTS Interpreter)
if(NOT Python3_Interpreter_FOUND)
  message(STATUS "oskel.lsp_cli: Python 3 is not available, skipping the LSP check")
  return()
endif()

set(lsp_env)
if(DEFINED OSKEL_LIB_DIR AND NOT OSKEL_LIB_DIR STREQUAL "")
  if(APPLE)
    list(APPEND lsp_env "DYLD_LIBRARY_PATH=${OSKEL_LIB_DIR}")
  elseif(UNIX)
    list(APPEND lsp_env "LD_LIBRARY_PATH=${OSKEL_LIB_DIR}")
  endif()
endif()

execute_process(
  COMMAND "${CMAKE_COMMAND}" -E env ${lsp_env}
          "${Python3_EXECUTABLE}" "${SOURCE_DIR}/lsp_session.py" "${OSKEL_LSP}"
  RESULT_VARIABLE result)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "oskel-lsp session failed (exit ${result})")
endif()
