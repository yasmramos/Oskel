# Compiles, runs and compares programs printed by `tests/fuzz/gen_program.py`.
#
# A byte-level fuzzer reaches the parser, but almost never a *valid* program: a
# random mutation breaks the syntax long before the compiler's later stages run.
# The generator walks a grammar instead, so every program here is supposed to be
# accepted. A rejection, a crash or a VM/image disagreement is therefore a bug
# in the compiler, and the seed names the input that found it:
#
#   python3 tests/fuzz/gen_program.py --seed <n>
#
# The programs stay on the portable primitive surface and loop only over a
# bounded range, so they terminate and the AOT backend can build them. `NATIVE`
# turns the second half on; it needs an image this host can execute, which is
# why the arm64 macOS runner and the sanitizer jobs run the VM half only.

if(NOT DEFINED OSKEL OR NOT DEFINED ROOT)
  message(FATAL_ERROR "check_generated_programs: pass -DOSKEL=<engine> -DROOT=<root>")
endif()
if(NOT DEFINED SEEDS)
  set(SEEDS 40)
endif()

find_package(Python3 COMPONENTS Interpreter)
if(NOT Python3_Interpreter_FOUND)
  message(STATUS "check_generated_programs: Python 3 is not available, skipping")
  return()
endif()

set(generator "${ROOT}/tests/fuzz/gen_program.py")
if(NOT EXISTS "${generator}")
  message(FATAL_ERROR "check_generated_programs: ${generator} is missing")
endif()

set(work "${CMAKE_CURRENT_BINARY_DIR}/generated-programs")
file(REMOVE_RECURSE "${work}")
file(MAKE_DIRECTORY "${work}")

set(report "")
set(failed 0)
math(EXPR last "${SEEDS} - 1")
foreach(seed RANGE 0 ${last})
  set(source "${work}/seed_${seed}.oskl")

  execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${generator}" --seed ${seed}
    OUTPUT_FILE "${source}"
    RESULT_VARIABLE status)
  if(NOT status EQUAL 0)
    string(APPEND report "  seed ${seed}: the generator exited ${status}\n")
    math(EXPR failed "${failed} + 1")
    continue()
  endif()

  execute_process(
    COMMAND "${OSKEL}" -c "${source}"
    WORKING_DIRECTORY "${work}"
    OUTPUT_QUIET ERROR_VARIABLE error
    RESULT_VARIABLE status)
  if(NOT status EQUAL 0)
    string(APPEND report "  seed ${seed}: 'oskel -c' rejected a generated program\n${error}")
    math(EXPR failed "${failed} + 1")
    continue()
  endif()

  execute_process(
    COMMAND "${OSKEL}" "${source}"
    WORKING_DIRECTORY "${work}"
    OUTPUT_VARIABLE reference ERROR_VARIABLE error
    RESULT_VARIABLE status)
  if(NOT status EQUAL 0)
    string(APPEND report "  seed ${seed}: the VM run exited ${status}\n${error}")
    math(EXPR failed "${failed} + 1")
    continue()
  endif()

  if(NATIVE)
    set(image "${work}/seed_${seed}${CMAKE_EXECUTABLE_SUFFIX}")
    execute_process(
      COMMAND "${OSKEL}" build "${source}" -o "${image}"
      WORKING_DIRECTORY "${work}"
      OUTPUT_QUIET ERROR_VARIABLE error
      RESULT_VARIABLE status)
    if(NOT status EQUAL 0)
      string(APPEND report "  seed ${seed}: 'oskel build' exited ${status}\n${error}")
      math(EXPR failed "${failed} + 1")
      continue()
    endif()
    execute_process(
      COMMAND "${image}"
      OUTPUT_VARIABLE compiled ERROR_VARIABLE error
      RESULT_VARIABLE status)
    if(NOT status EQUAL 0)
      string(APPEND report "  seed ${seed}: the image exited ${status}\n${error}")
      math(EXPR failed "${failed} + 1")
      continue()
    endif()
    if(NOT compiled STREQUAL reference)
      string(APPEND report "  seed ${seed}: the image and the VM printed different output\n")
      math(EXPR failed "${failed} + 1")
    endif()
  endif()
endforeach()

if(failed GREATER 0)
  message(FATAL_ERROR
    "check_generated_programs: ${failed} of ${SEEDS} seeds failed\n${report}\n"
    "Reproduce with: python3 tests/fuzz/gen_program.py --seed <n>")
endif()
message(STATUS "check_generated_programs: ${SEEDS} seeds compiled, ran and agreed")
