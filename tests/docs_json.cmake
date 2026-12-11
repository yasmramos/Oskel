# `oskel --docs-json` is a front-end query: it parses one module and writes the
# documentation model as JSON. This test pins the shape `oskeldoc` consumes, the
# `-o`/stdout equivalence and the usage-error exit code.

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED WORK_DIR)
  message(FATAL_ERROR "OSKEL_EXE and WORK_DIR are required")
endif()
set(fixture "${CMAKE_CURRENT_LIST_DIR}/docs/docs_sample.oskl")
if(NOT EXISTS "${fixture}")
  message(FATAL_ERROR "missing fixture ${fixture}")
endif()

execute_process(COMMAND "${OSKEL_EXE}" --docs-json "${fixture}"
  RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "oskel --docs-json failed (${rc}): ${err}")
endif()

foreach(needle
    "\"formatVersion\": 1"
    "\"kind\": \"import\""
    "\"kind\": \"class\""
    "\"name\": \"Point\""
    "\"doc\": \"The horizontal coordinate.\""
    "\"name\": \"distance\""
    "\"doc\": \"Euclidean distance to"
    "\"kind\": \"function\""
    "\"name\": \"add\""
    "\"kind\": \"struct\""
    "\"kind\": \"enum\""
    "\"doc\": \"The color red.\""
    "\"kind\": \"annotation\""
    "\"kind\": \"variable\""
    "\"binding\": \"const\""
    "\"kind\": \"interface\""
    "\"name\": \"Shape\"")
  string(FIND "${out}" "${needle}" pos)
  if(pos EQUAL -1)
    message(FATAL_ERROR "docs JSON is missing ${needle}")
  endif()
endforeach()

# `-o` writes exactly the bytes stdout produced.
file(MAKE_DIRECTORY "${WORK_DIR}")
set(written "${WORK_DIR}/docs_sample.json")
execute_process(COMMAND "${OSKEL_EXE}" --docs-json "${fixture}" -o "${written}"
  RESULT_VARIABLE rc2 ERROR_VARIABLE err2)
if(NOT rc2 EQUAL 0)
  message(FATAL_ERROR "oskel --docs-json -o failed (${rc2}): ${err2}")
endif()
file(READ "${written}" fromFile)
if(NOT fromFile STREQUAL out)
  message(FATAL_ERROR "-o output differs from stdout")
endif()

# A usage error is 64, not a crash.
execute_process(COMMAND "${OSKEL_EXE}" --docs-json
  RESULT_VARIABLE rc3 OUTPUT_QUIET ERROR_QUIET)
if(NOT rc3 EQUAL 64)
  message(FATAL_ERROR "no input file should exit 64, got ${rc3}")
endif()
