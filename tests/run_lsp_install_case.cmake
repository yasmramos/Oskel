# Installs the tree and drives the installed Oskel language server.
#
# This is the packaging gate: the image must find `oskel-frontend` through
# its own rpath (or beside itself on Windows), without `LD_LIBRARY_PATH` or
# `DYLD_LIBRARY_PATH`. It also proves that `oskel-lsp` is the Oskel image on
# the platforms where the hosted backend can run it.

foreach(required OSKEL_BUILD_DIR OSKEL_INSTALL_DIR SOURCE_DIR)
  if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
    message(FATAL_ERROR "run_lsp_install_case: ${required} is not set")
  endif()
endforeach()
if(NOT DEFINED OSKEL_EXE_SUFFIX)
  message(FATAL_ERROR "run_lsp_install_case: OSKEL_EXE_SUFFIX is not set")
endif()

find_package(Python3 COMPONENTS Interpreter)
if(NOT Python3_Interpreter_FOUND)
  message(STATUS "oskel.lsp_install: Python 3 is not available, skipping the LSP check")
  return()
endif()

file(REMOVE_RECURSE "${OSKEL_INSTALL_DIR}")
set(install_command "${CMAKE_COMMAND}" --install "${OSKEL_BUILD_DIR}"
    --prefix "${OSKEL_INSTALL_DIR}")
if(DEFINED OSKEL_CONFIG AND NOT OSKEL_CONFIG STREQUAL "")
  list(APPEND install_command --config "${OSKEL_CONFIG}")
endif()
execute_process(
  COMMAND ${install_command}
  RESULT_VARIABLE install_status
  OUTPUT_VARIABLE install_output
  ERROR_VARIABLE install_error)
if(NOT install_status EQUAL 0)
  message(FATAL_ERROR "oskel.lsp_install: cmake --install failed (${install_status})\n"
                      "${install_output}${install_error}")
endif()

set(lsp "${OSKEL_INSTALL_DIR}/bin/oskel-lsp${OSKEL_EXE_SUFFIX}")
if(NOT EXISTS "${lsp}")
  message(FATAL_ERROR "oskel.lsp_install: ${lsp} was not installed")
endif()

if(WIN32)
  set(abi_library "oskel-frontend.dll")
elseif(APPLE)
  set(abi_library "liboskel-frontend.dylib")
else()
  set(abi_library "liboskel-frontend.so")
endif()
if(NOT EXISTS "${OSKEL_INSTALL_DIR}/bin/${abi_library}")
  message(FATAL_ERROR "oskel.lsp_install: ${abi_library} was not installed beside the server")
endif()

execute_process(
  COMMAND "${CMAKE_COMMAND}" -E env
          --unset=LD_LIBRARY_PATH
          --unset=DYLD_LIBRARY_PATH
          "${Python3_EXECUTABLE}" "${SOURCE_DIR}/lsp_session.py" "${lsp}"
  RESULT_VARIABLE session_status)
if(NOT session_status EQUAL 0)
  message(FATAL_ERROR "oskel.lsp_install: the installed server failed (exit ${session_status})")
endif()
