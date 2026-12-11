# Documentation comments are compile-time metadata: two sources with the same
# token stream and different doc text must produce the same `.oskc` image. The
# same path and line count are used so nothing but the doc text changes.

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKELC_EXE OR NOT DEFINED WORK_DIR)
  message(FATAL_ERROR "OSKEL_EXE, OSKELC_EXE and WORK_DIR are required")
endif()
file(MAKE_DIRECTORY "${WORK_DIR}")
set(source "${WORK_DIR}/same.oskl")

file(WRITE "${source}" "/// First doc.\nfn f(): int { return 1; }\n")
execute_process(COMMAND "${OSKELC_EXE}" -c "${source}" -o "${WORK_DIR}/first.oskc"
  RESULT_VARIABLE rc1 ERROR_VARIABLE err1)
if(NOT rc1 EQUAL 0)
  message(FATAL_ERROR "first compile failed (${rc1}): ${err1}")
endif()

file(WRITE "${source}" "/// Second doc.\nfn f(): int { return 1; }\n")
execute_process(COMMAND "${OSKELC_EXE}" -c "${source}" -o "${WORK_DIR}/second.oskc"
  RESULT_VARIABLE rc2 ERROR_VARIABLE err2)
if(NOT rc2 EQUAL 0)
  message(FATAL_ERROR "second compile failed (${rc2}): ${err2}")
endif()

execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files
  "${WORK_DIR}/first.oskc" "${WORK_DIR}/second.oskc"
  RESULT_VARIABLE same ERROR_QUIET)
if(NOT same EQUAL 0)
  message(FATAL_ERROR "the doc comment leaked into the .oskc image")
endif()

# The docs query did read the text, so the two models differ.
execute_process(COMMAND "${OSKEL_EXE}" --docs-json "${source}"
  RESULT_VARIABLE rc3 OUTPUT_VARIABLE second ERROR_VARIABLE err3)
if(NOT rc3 EQUAL 0)
  message(FATAL_ERROR "docs query failed (${rc3}): ${err3}")
endif()
file(WRITE "${source}" "/// First doc.\nfn f(): int { return 1; }\n")
execute_process(COMMAND "${OSKEL_EXE}" --docs-json "${source}"
  RESULT_VARIABLE rc4 OUTPUT_VARIABLE first ERROR_VARIABLE err4)
if(NOT rc4 EQUAL 0)
  message(FATAL_ERROR "docs query failed (${rc4}): ${err4}")
endif()
if(first STREQUAL second)
  message(FATAL_ERROR "the docs query ignored the doc comment")
endif()
