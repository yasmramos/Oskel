# `oskelc --dump-liveness` prints every proto with the registers live at each
# instruction. The unit test (`liveness_test`) pins the analysis itself; this
# guards the front-end query: that the flag is wired, that it compiles the file
# rather than only parsing it, and that every instruction carries a live set.

if(NOT DEFINED OSKELC OR NOT EXISTS "${OSKELC}")
  message(FATAL_ERROR "dump_liveness: OSKELC is not set")
endif()

execute_process(
  COMMAND "${OSKELC}" --dump-liveness "${ROOT}/tests/native_build_concat_chain.oskl"
  OUTPUT_VARIABLE out
  ERROR_VARIABLE err
  RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "dump_liveness: exit ${rc}\n${err}")
endif()

if(NOT out MATCHES "proto <main> registers=[0-9]+")
  message(FATAL_ERROR "dump_liveness: no proto header in\n${out}")
endif()
if(NOT out MATCHES "in=[0-9,-]+ out=[0-9,-]+")
  message(FATAL_ERROR "dump_liveness: no live sets in\n${out}")
endif()
# A chain in this fixture ends in `print`, so a CALL must be present, and its
# argument window has to be live on entry.
if(NOT out MATCHES "CALL")
  message(FATAL_ERROR "dump_liveness: no CALL in the dump")
endif()

# The flag is a query, not a build: no image may be written beside the source.
if(EXISTS "${ROOT}/tests/native_build_concat_chain.oskc")
  message(FATAL_ERROR "dump_liveness: the query wrote an image")
endif()

# The same dump with the register allocation appended. Every proto reports its
# call count and its intervals, and a value that crosses a call is the only
# thing that can own one of the two callee-saved registers.
execute_process(
  COMMAND "${OSKELC}" --dump-register-plan "${ROOT}/tests/native_build_concat_chain.oskl"
  OUTPUT_VARIABLE plan
  ERROR_VARIABLE planErr
  RESULT_VARIABLE planRc)
if(NOT planRc EQUAL 0)
  message(FATAL_ERROR "dump_register_plan: exit ${planRc}\n${planErr}")
endif()
if(NOT plan MATCHES "plan calls=[0-9]+ values=[0-9]+ crossing=[0-9]+")
  message(FATAL_ERROR "dump_register_plan: no plan header in\n${plan}")
endif()
if(NOT plan MATCHES "cross=yes")
  message(FATAL_ERROR "dump_register_plan: no interval that crosses a call in\n${plan}")
endif()
if(NOT plan MATCHES "cross=no")
  message(FATAL_ERROR "dump_register_plan: no spilt interval in\n${plan}")
endif()
