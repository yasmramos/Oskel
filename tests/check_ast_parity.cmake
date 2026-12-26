# The differential gate of the self-hosted parser (docs/selfhost.md).
#
# `oskelc --dump-ast` is the C++ parser's canonical text form and
# `compiler/src/oskelc/main.oskl --dump-ast` is the self-hosted one. The two
# dumps must be byte-identical, exit status included, over every file the port
# claims to parse.
#
# The list is `compiler/tests/ast_corpus.txt` and it grows with the grammar: the
# slice ported today (expression statements -- literals, names, the prefix
# operators, the binary chain, the ternary, calls, member access, indexing and
# grouping) matches these files, and a file the parser cannot parse yet is not
# on it. A file on the list that stops matching fails here, which is the whole
# point: a curated list that is *verified* is a claim, and a file list the
# harness derived itself would be a tautology.
#
# Interface, all from CMakeLists.txt:
#   OSKEL_EXE      the engine (runs the self-hosted program on the VM)
#   OSKELC_EXE     the C++ compiler (writes the reference dump)
#   OSKEL_SOURCE   the repository root, for the corpus and the module root
#   OSKEL_MAIN     the self-hosted entry point, relative to the repository root
#   WORK_DIR       where the two dumps are written

foreach(required OSKEL_EXE OSKELC_EXE OSKEL_SOURCE OSKEL_MAIN WORK_DIR)
  if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
    message(FATAL_ERROR "check_ast_parity: ${required} is not set")
  endif()
endforeach()

set(entry "${OSKEL_SOURCE}/${OSKEL_MAIN}")
if(NOT EXISTS "${entry}")
  message(FATAL_ERROR "check_ast_parity: the self-hosted entry point is missing: ${entry}")
endif()

file(STRINGS "${OSKEL_SOURCE}/compiler/tests/ast_corpus.txt" listed)
set(files)
foreach(relative IN LISTS listed)
  string(STRIP "${relative}" relative)
  if(relative STREQUAL "")
    continue()
  endif()
  if(NOT EXISTS "${OSKEL_SOURCE}/${relative}")
    message(FATAL_ERROR "check_ast_parity: '${relative}' is on the list and does not exist")
  endif()
  list(APPEND files "${OSKEL_SOURCE}/${relative}")
endforeach()
list(LENGTH files file_count)
if(file_count LESS 16)
  message(FATAL_ERROR
    "check_ast_parity: the list holds only ${file_count} files; it grows with the grammar "
    "and never shrinks")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}/${OSKEL_MAIN}")

execute_process(
  COMMAND "${OSKELC_EXE}" --dump-ast ${files}
  OUTPUT_FILE "${WORK_DIR}/reference.dump"
  ERROR_VARIABLE reference_errors
  RESULT_VARIABLE reference_status)
if(NOT reference_status EQUAL 0 AND NOT reference_status EQUAL 65)
  message(FATAL_ERROR "check_ast_parity: the reference exited ${reference_status}\n${reference_errors}")
endif()

execute_process(
  COMMAND ${CMAKE_COMMAND} -E env
    "OSKEL_MODULE_ROOT=${OSKEL_SOURCE}/compiler/src"
    "${OSKEL_EXE}" "${entry}" --dump-ast ${files}
  OUTPUT_FILE "${WORK_DIR}/selfhost.dump"
  ERROR_VARIABLE selfhost_errors
  RESULT_VARIABLE selfhost_status)
if(NOT selfhost_status EQUAL 0 AND NOT selfhost_status EQUAL 65)
  message(FATAL_ERROR
    "check_ast_parity: the self-hosted parser exited ${selfhost_status}\n${selfhost_errors}")
endif()

execute_process(
  COMMAND ${CMAKE_COMMAND} -E compare_files
    "${WORK_DIR}/reference.dump" "${WORK_DIR}/selfhost.dump"
  RESULT_VARIABLE compare_status)
if(NOT compare_status EQUAL 0)
  execute_process(
    COMMAND diff -u "${WORK_DIR}/reference.dump" "${WORK_DIR}/selfhost.dump"
    OUTPUT_VARIABLE difference
    ERROR_QUIET)
  if(difference STREQUAL "")
    set(difference "(the two files differ; run the two dump commands by hand)")
  endif()
  message(FATAL_ERROR "check_ast_parity: the dumps differ:\n${difference}")
endif()

if(NOT reference_status EQUAL selfhost_status)
  message(FATAL_ERROR
    "check_ast_parity: the dumps agree but the exit status does not "
    "(${reference_status} against ${selfhost_status})")
endif()

message(STATUS "check_ast_parity: ${file_count} files identical")
