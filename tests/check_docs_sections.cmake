# Guards the language reference's numbering.
#
# `docs/language.md` numbers every section, and nothing else in the tree reads
# those numbers, so they drift silently: a section appended at the end of the
# file landed after `## 13` and read as a subsection of the error chapter, a
# renumbering left `§12.32` naming two sections, a reference pointed at `§4.5`,
# which no heading ever used, and a table-of-contents entry dropped the
# `(partial)` its heading carries and stopped scrolling anywhere.
#
# `tests/docs_sections.py` re-derives the numbers from the headings and checks
# the four cases above. It is standard-library Python and reads the repository
# only, so it runs on every runner; a host without Python 3 skips it, the way
# the icon and Node checks do.
#
# Usage: cmake -DROOT=<repository root> -P tests/check_docs_sections.cmake

if(NOT DEFINED ROOT)
  get_filename_component(ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
endif()

find_package(Python3 COMPONENTS Interpreter)
if(NOT Python3_Interpreter_FOUND)
  message(STATUS "check_docs_sections: Python 3 is not available, skipping the section check")
  return()
endif()

set(checker "${ROOT}/tests/docs_sections.py")
if(NOT EXISTS "${checker}")
  message(FATAL_ERROR "check_docs_sections: ${checker} is missing")
endif()

execute_process(
  COMMAND "${Python3_EXECUTABLE}" "${checker}" "${ROOT}"
  RESULT_VARIABLE status
  OUTPUT_VARIABLE output
  ERROR_VARIABLE error)
if(NOT status EQUAL 0)
  message(FATAL_ERROR "check_docs_sections: the language reference is inconsistent\n${output}${error}")
endif()
message(STATUS "${output}")
