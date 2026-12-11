# `oskel --annotations-json` is a front-end query: it parses one module and
# writes the user annotations model as JSON. This test pins the schema a
# processor consumes, the `-o`/stdout equivalence, the `oskelc` twin and the
# usage-error exit codes.

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED WORK_DIR)
  message(FATAL_ERROR "OSKEL_EXE and WORK_DIR are required")
endif()
set(fixture "${CMAKE_CURRENT_LIST_DIR}/annotations/sample.oskl")
if(NOT EXISTS "${fixture}")
  message(FATAL_ERROR "missing fixture ${fixture}")
endif()

execute_process(COMMAND "${OSKEL_EXE}" --annotations-json "${fixture}"
  RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "oskel --annotations-json failed (${rc}): ${err}")
endif()

foreach(needle
    "\"formatVersion\": 1"
    "\"annotations\": ["
    "\"uses\": ["
    "\"name\": \"Route\",\"doc\": \"Routing metadata.\""
    "\"name\": \"level\",\"type\": \"int\",\"default\": {\"type\": \"int\",\"value\": 2}"
    "\"name\": \"weight\",\"type\": \"double\",\"default\": {\"type\": \"double\",\"value\": 0.5}"
    "\"name\": \"note\",\"type\": \"string?\",\"default\": {\"type\": \"nil\",\"value\": null}"
    "\"annotation\": \"Route\""
    "\"target\": {\"kind\": \"function\",\"name\": \"handler\",\"modifiers\": []"
    "\"target\": {\"kind\": \"struct\",\"name\": \"User\""
    "\"target\": {\"kind\": \"class\",\"name\": \"Service\""
    "\"target\": {\"kind\": \"enum\",\"name\": \"Status\""
    "\"kind\": \"function\",\"name\": \"c_call\",\"modifiers\": [\"native\"]"
    "\"kind\": \"function\",\"name\": \"orders\",\"modifiers\": [\"async\"]"
    "\"name\": \"path\",\"type\": \"string\",\"value\": \"/users\""
    "\"name\": \"color\",\"type\": \"int\",\"value\": 1"
    # A use of an annotation another module declares names that module, so a
    # processor can find the fields of a declaration it does not own.
    "\"annotation\": \"Remote\",\"module\": \"remote\""
    "\"name\": \"note\",\"type\": \"string\",\"value\": \"imported\"")
  string(FIND "${out}" "${needle}" pos)
  if(pos EQUAL -1)
    message(FATAL_ERROR "annotations JSON is missing ${needle}")
  endif()
endforeach()

# An imported annotation is declared by its own module, so it is not part of
# this module's `annotations` array (the use says where it came from instead).
string(FIND "${out}" "\"name\": \"Remote\",\"doc\"" importedDecl)
if(NOT importedDecl EQUAL -1)
  message(FATAL_ERROR "annotations JSON lists an imported annotation as a local declaration")
endif()

# A class expands into hidden builders plus its constructor; the builders are
# not declarations a user wrote, so they must not reach the model.
string(FIND "${out}" "$class$" classBuilder)
if(NOT classBuilder EQUAL -1)
  message(FATAL_ERROR "annotations JSON leaks a hidden class builder")
endif()

# `-o` writes exactly the bytes stdout produced.
file(MAKE_DIRECTORY "${WORK_DIR}")
set(written "${WORK_DIR}/sample.json")
execute_process(COMMAND "${OSKEL_EXE}" --annotations-json "${fixture}" -o "${written}"
  RESULT_VARIABLE rc2 ERROR_VARIABLE err2)
if(NOT rc2 EQUAL 0)
  message(FATAL_ERROR "oskel --annotations-json -o failed (${rc2}): ${err2}")
endif()
file(READ "${written}" fromFile)
if(NOT fromFile STREQUAL out)
  message(FATAL_ERROR "-o output differs from stdout")
endif()

# The compiler answers the same model: both drivers call one implementation, so
# a processor can ask either binary and get the same bytes.
if(DEFINED OSKELC)
  execute_process(COMMAND "${OSKELC}" --annotations-json "${fixture}"
    RESULT_VARIABLE rc3 OUTPUT_VARIABLE outC ERROR_VARIABLE errC)
  if(NOT rc3 EQUAL 0)
    message(FATAL_ERROR "oskelc --annotations-json failed (${rc3}): ${errC}")
  endif()
  if(NOT outC STREQUAL out)
    message(FATAL_ERROR "oskelc and oskel answer different models")
  endif()
endif()

# A usage error is 64, a missing file 66 and a parse error 65, never a crash.
execute_process(COMMAND "${OSKEL_EXE}" --annotations-json
  RESULT_VARIABLE rc4 OUTPUT_QUIET ERROR_QUIET)
if(NOT rc4 EQUAL 64)
  message(FATAL_ERROR "no input file should exit 64, got ${rc4}")
endif()

execute_process(COMMAND "${OSKEL_EXE}" --annotations-json "${fixture}" --nope
  RESULT_VARIABLE rc5 OUTPUT_QUIET ERROR_QUIET)
if(NOT rc5 EQUAL 64)
  message(FATAL_ERROR "an unknown option should exit 64, got ${rc5}")
endif()

execute_process(COMMAND "${OSKEL_EXE}" --annotations-json "${WORK_DIR}/missing.oskl"
  RESULT_VARIABLE rc6 OUTPUT_QUIET ERROR_QUIET)
if(NOT rc6 EQUAL 66)
  message(FATAL_ERROR "a missing file should exit 66, got ${rc6}")
endif()

set(broken "${WORK_DIR}/broken.oskl")
file(WRITE "${broken}" "@interface{\n")
execute_process(COMMAND "${OSKEL_EXE}" --annotations-json "${broken}"
  RESULT_VARIABLE rc7 OUTPUT_QUIET ERROR_QUIET)
if(NOT rc7 EQUAL 65)
  message(FATAL_ERROR "a broken source should exit 65, got ${rc7}")
endif()
