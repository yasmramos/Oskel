# End-to-end test for a runtime error in an AOT binary: `oskel build` must
# succeed, the generated binary must run the program up to the failing
# instruction, report the same message the VM reports and exit with the same
# code (70), never reaching the instruction after it.
#
# Registered by CMakeLists.txt on every host the AOT backend targets. Expects:
#   -DOSKEL_EXE=<path to the oskel executable>
#   -DOSKEL_SCRIPT=<the .oskl file to build>
#   -DOSKEL_TEST_NAME=<the CTest name, used for a unique output path>
#   -DOSKEL_EXPECTED_EXIT=<the runtime-error code the VM also uses>

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKEL_SCRIPT OR NOT DEFINED OSKEL_TEST_NAME OR NOT DEFINED OSKEL_EXPECTED_EXIT)
  message(FATAL_ERROR "aot_runtime_error.cmake requires OSKEL_EXE, OSKEL_SCRIPT, OSKEL_TEST_NAME and OSKEL_EXPECTED_EXIT")
endif()

# The link mode is the caller's: the default is the host's own, and a test that
# pins the hosted image passes `-DOSKEL_BUILD_MODE=hosted`. Every build below
# takes the same flag, so the four images stay comparable.
set(build_mode_args "")
if(DEFINED OSKEL_BUILD_MODE)
  set(build_mode_args "--mode" "${OSKEL_BUILD_MODE}")
endif()

# Match the host's executable suffix, so the binary is written and launched
# under the name the platform expects (see build_binary.cmake).
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows")
  set(exe_suffix ".exe")
else()
  set(exe_suffix "")
endif()
# The output path embeds the test name (see build_binary.cmake): parallel tests
# share `CMAKE_CURRENT_BINARY_DIR`, so a fixed name would collide.
set(out "${CMAKE_CURRENT_BINARY_DIR}/${OSKEL_TEST_NAME}${exe_suffix}")
file(REMOVE "${out}")

execute_process(
  COMMAND "${OSKEL_EXE}" build "${OSKEL_SCRIPT}" -o "${out}" --source-snippet
          ${build_mode_args}
  RESULT_VARIABLE build_exit
  OUTPUT_VARIABLE build_stdout
  ERROR_VARIABLE build_stderr
)
if(NOT build_exit EQUAL 0)
  message(FATAL_ERROR
    "oskel build exited ${build_exit}\n--- stdout ---\n${build_stdout}\n"
    "--- stderr ---\n${build_stderr}")
endif()

# The reference is the development VM: same stderr text, same exit code.
set(vm_expected "${OSKEL_EXPECTED_EXIT}")
execute_process(
  COMMAND "${OSKEL_EXE}" "${OSKEL_SCRIPT}"
  RESULT_VARIABLE vm_exit
  OUTPUT_VARIABLE vm_stdout
  ERROR_VARIABLE vm_stderr
)
if(NOT vm_exit EQUAL vm_expected)
  message(FATAL_ERROR "the VM exited ${vm_exit}, expected ${vm_expected}")
endif()

execute_process(
  COMMAND "${out}"
  RESULT_VARIABLE run_exit
  OUTPUT_VARIABLE run_stdout
  ERROR_VARIABLE run_stderr
)
if(NOT run_exit EQUAL OSKEL_EXPECTED_EXIT)
  message(FATAL_ERROR
    "the generated binary exited ${run_exit}, expected ${OSKEL_EXPECTED_EXIT}\n"
    "--- stdout ---\n${run_stdout}\n--- stderr ---\n${run_stderr}")
endif()
if(NOT run_stdout STREQUAL vm_stdout)
  message(FATAL_ERROR
    "the generated binary disagrees with the VM on stdout\n"
    "--- vm ---\n${vm_stdout}\n--- binary ---\n${run_stdout}")
endif()
# The expected wording is the caller's: a fixture pins its own message, so one
# harness serves every runtime error and a new fixture never has to fork it.
if(DEFINED OSKEL_EXPECTED_MESSAGE)
  set(expected_message "${OSKEL_EXPECTED_MESSAGE}")
else()
  set(expected_message "chr\\(\\) code point is a surrogate")
endif()
if(NOT run_stderr MATCHES "${expected_message}")
  message(FATAL_ERROR
    "the generated binary does not report the expected error:\n"
    "--- expected (regex) ---\n${expected_message}\n--- stderr ---\n${run_stderr}")
endif()

# PHASE 7g.3: the binary must name the source position, like the VM does, so a
# runtime error is locatable without a debugger. The reference is the VM's own
# report, which the harness already ran: `FILE:LINE:COL:` there,
# `oskel: FILE:LINE:COL:` here.
if(NOT vm_stderr STREQUAL "")
  string(REGEX MATCH "^[:\n]*([^:\n]*):([0-9]+):([0-9]+):" vm_position "${vm_stderr}")
  if(vm_position)
    set(vm_line "${CMAKE_MATCH_2}")
    set(vm_col "${CMAKE_MATCH_3}")
    get_filename_component(vm_file "${OSKEL_SCRIPT}" NAME)
    if(NOT run_stderr MATCHES "oskel: .*${vm_file}:${vm_line}:${vm_col}:")
      message(FATAL_ERROR
        "the generated binary does not name the failing position "
        "(${vm_file}:${vm_line}:${vm_col}):\n--- stderr ---\n${run_stderr}")
    endif()
  endif()
endif()

# PHASE 7g.3: the binary's `stack trace:` must match the VM's frame for frame,
# including the order, the call sites and a deep trace's `... N more ...` line.
# The VM prefixes each site with the source path; the binary omits it, so strip
# it before comparing. The caller still passes the expected names so a missing
# marker is reported clearly.
function(oskel_snippet_block text out)
  # The message before the snippet can wrap on a narrow console, so start at the
  # guide line -- a line of spaces ending in `|` -- rather than after the first
  # newline. Without the anchor a wrapped VM message would leak into the block.
  string(REGEX MATCH "\n[ ]+\\|\n" guide "${text}")
  if(guide STREQUAL "")
    set(${out} "" PARENT_SCOPE)
    return()
  endif()
  string(FIND "${text}" "${guide}" start)
  math(EXPR start "${start} + 1")
  string(SUBSTRING "${text}" ${start} -1 block)
  string(FIND "${block}" "stack trace:" stop)
  if(NOT stop EQUAL -1)
    string(SUBSTRING "${block}" 0 ${stop} block)
  endif()
  string(STRIP "${block}" block)
  set(${out} "${block}" PARENT_SCOPE)
endfunction()

function(oskel_trace_block text out)
  string(FIND "${text}" "stack trace:\n" pos)
  if(pos EQUAL -1)
    set(${out} "" PARENT_SCOPE)
    return()
  endif()
  math(EXPR start "${pos} + 13")
  string(SUBSTRING "${text}" ${start} -1 trace)
  string(STRIP "${trace}" trace)
  set(${out} "${trace}" PARENT_SCOPE)
endfunction()

if(DEFINED OSKEL_EXPECTED_TRACE)
  oskel_trace_block("${run_stderr}" run_trace)
  if(run_trace STREQUAL "")
    message(FATAL_ERROR
      "the generated binary has no stack trace:\n--- stderr ---\n${run_stderr}")
  endif()
  string(REPLACE "," ";" expected_frames "${OSKEL_EXPECTED_TRACE}")
  foreach(frame ${expected_frames})
    if(NOT run_stderr MATCHES "at ${frame} \\(")
      message(FATAL_ERROR
        "the generated binary stack trace is missing '${frame}':\n"
        "--- stderr ---\n${run_stderr}")
    endif()
  endforeach()
  oskel_trace_block("${vm_stderr}" vm_trace)
  string(REGEX REPLACE "\\([^()]*:([0-9]+):([0-9]+)\\)" "(\\1:\\2)" vm_trace "${vm_trace}")
  if(NOT run_trace STREQUAL vm_trace)
    message(FATAL_ERROR
      "the generated binary stack trace disagrees with the VM\n"
      "--- vm ---\n${vm_trace}\n--- binary ---\n${run_trace}")
  endif()
endif()

# PHASE 7g.3 increment 4: the binary quotes the failing line and points at the
# column, exactly like the VM. The first line (the position) differs by the
# `oskel: ` prefix, so compare everything after it up to `stack trace:`.
oskel_snippet_block("${run_stderr}" run_snippet)
oskel_snippet_block("${vm_stderr}" vm_snippet)
if(run_snippet STREQUAL "")
  message(FATAL_ERROR
    "the generated binary printed no source snippet:\n--- stderr ---\n${run_stderr}")
endif()
if(NOT run_snippet STREQUAL vm_snippet)
  message(FATAL_ERROR
    "the generated binary source snippet disagrees with the VM\n"
    "--- vm ---\n${vm_snippet}\n--- binary ---\n${run_snippet}")
endif()

# The side table is the default; `--inline-source-positions` keeps the older
# before-each-instruction stores. Both must report the same position, snippet
# and trace, and they must not emit the same image (a flag that silently did
# nothing would leave one of the two paths untested).
set(inline_out "${CMAKE_CURRENT_BINARY_DIR}/${OSKEL_TEST_NAME}-inline${exe_suffix}")
file(REMOVE "${inline_out}")
execute_process(
  COMMAND "${OSKEL_EXE}" build "${OSKEL_SCRIPT}" -o "${inline_out}"
          --inline-source-positions --source-snippet ${build_mode_args}
  RESULT_VARIABLE inline_build_exit
  OUTPUT_VARIABLE inline_build_stdout
  ERROR_VARIABLE inline_build_stderr
)
if(NOT inline_build_exit EQUAL 0)
  message(FATAL_ERROR
    "oskel build --inline-source-positions exited ${inline_build_exit}\n"
    "--- stderr ---\n${inline_build_stderr}")
endif()
execute_process(
  COMMAND "${inline_out}"
  RESULT_VARIABLE inline_exit
  OUTPUT_VARIABLE inline_stdout
  ERROR_VARIABLE inline_stderr
)
if(NOT inline_exit EQUAL OSKEL_EXPECTED_EXIT)
  message(FATAL_ERROR
    "the inline-position binary exited ${inline_exit}, expected ${OSKEL_EXPECTED_EXIT}")
endif()
if(NOT inline_stdout STREQUAL run_stdout OR NOT inline_stderr STREQUAL run_stderr)
  message(FATAL_ERROR
    "the inline-position binary disagrees with the side-table one\n"
    "--- table stderr ---\n${run_stderr}\n--- inline stderr ---\n${inline_stderr}")
endif()
file(SHA256 "${out}" table_hash)
file(SHA256 "${inline_out}" inline_hash)
if(table_hash STREQUAL inline_hash)
  message(FATAL_ERROR "--inline-source-positions did not change the image")
endif()

# The default omits the embedded source text: the position and the trace stay
# exact, but the image does not carry a copy of the failing line. The opt-in
# `--source-snippet` is what the comparison above used, so this block pins the
# default independently.
if(DEFINED OSKEL_CHECK_NO_SNIPPET)
  set(plain "${CMAKE_CURRENT_BINARY_DIR}/${OSKEL_TEST_NAME}-plain${exe_suffix}")
  file(REMOVE "${plain}")
  execute_process(
    COMMAND "${OSKEL_EXE}" build "${OSKEL_SCRIPT}" -o "${plain}" ${build_mode_args}
    RESULT_VARIABLE plain_build_exit
    OUTPUT_VARIABLE plain_build_stdout
    ERROR_VARIABLE plain_build_stderr
  )
  if(NOT plain_build_exit EQUAL 0)
    message(FATAL_ERROR
      "oskel build (default, no snippet) exited ${plain_build_exit}\n"
      "--- stderr ---\n${plain_build_stderr}")
  endif()
  execute_process(
    COMMAND "${plain}"
    RESULT_VARIABLE plain_exit
    OUTPUT_VARIABLE plain_stdout
    ERROR_VARIABLE plain_stderr
  )
  if(NOT plain_exit EQUAL OSKEL_EXPECTED_EXIT)
    message(FATAL_ERROR
      "the no-snippet binary exited ${plain_exit}, expected ${OSKEL_EXPECTED_EXIT}")
  endif()
  if(plain_stderr MATCHES "\n[ ]+\\|\n")
    message(FATAL_ERROR
      "the default build still embeds a source snippet:\n${plain_stderr}")
  endif()
  # The Windows path carries a drive colon, so the file part cannot exclude
  # every colon.
  if(NOT plain_stderr MATCHES "oskel: .*:[0-9]+:[0-9]+:")
    message(FATAL_ERROR
      "the no-snippet binary lost the source position:\n${plain_stderr}")
  endif()
  oskel_trace_block("${plain_stderr}" plain_trace)
  oskel_trace_block("${run_stderr}" snippet_trace)
  if(NOT plain_trace STREQUAL snippet_trace)
    message(FATAL_ERROR
      "the no-snippet binary changed the stack trace\n"
      "--- snippet ---\n${snippet_trace}\n--- plain ---\n${plain_trace}")
  endif()
  file(SHA256 "${plain}" plain_hash)
  file(SHA256 "${out}" snippet_hash)
  if(plain_hash STREQUAL snippet_hash)
    message(FATAL_ERROR "the default build did not omit the source snippet")
  endif()
endif()

# `--no-source-positions` is the escape hatch that reproduces the frozen
# freestanding image byte for byte (AGENTS.md). It must drop the position from
# the report *and* change the emitted bytes -- a flag that silently did nothing
# would leave the frozen-image guarantee untested.
if(DEFINED OSKEL_CHECK_NO_POSITIONS)
  set(frozen "${CMAKE_CURRENT_BINARY_DIR}/${OSKEL_TEST_NAME}-frozen${exe_suffix}")
  file(REMOVE "${frozen}")
  execute_process(
    COMMAND "${OSKEL_EXE}" build "${OSKEL_SCRIPT}" -o "${frozen}"
            --no-source-positions ${build_mode_args}
    RESULT_VARIABLE frozen_build_exit
    OUTPUT_VARIABLE frozen_build_stdout
    ERROR_VARIABLE frozen_build_stderr
  )
  if(NOT frozen_build_exit EQUAL 0)
    message(FATAL_ERROR
      "oskel build --no-source-positions exited ${frozen_build_exit}\n"
      "--- stderr ---\n${frozen_build_stderr}")
  endif()
  execute_process(
    COMMAND "${frozen}"
    RESULT_VARIABLE frozen_exit
    OUTPUT_VARIABLE frozen_stdout
    ERROR_VARIABLE frozen_stderr
  )
  if(NOT frozen_exit EQUAL OSKEL_EXPECTED_EXIT)
    message(FATAL_ERROR
      "the frozen binary exited ${frozen_exit}, expected ${OSKEL_EXPECTED_EXIT}")
  endif()
  if(frozen_stderr MATCHES "oskel: .*:[0-9]+:")
    message(FATAL_ERROR
      "--no-source-positions still names a position:\n${frozen_stderr}")
  endif()
  if(frozen_stderr MATCHES "stack trace:")
    message(FATAL_ERROR
      "--no-source-positions still prints a stack trace:\n${frozen_stderr}")
  endif()
  if(frozen_stderr MATCHES "\n[ ]+\\|\n")
    message(FATAL_ERROR
      "--no-source-positions still prints a source snippet:\n${frozen_stderr}")
  endif()
  if(NOT frozen_stderr MATCHES "oskel: ")
    message(FATAL_ERROR
      "the frozen binary lost the position but not the tool prefix:\n"
      "${frozen_stderr}")
  endif()
  # Compare the bytes, not the file size: a PE image pads every section to
  # FileAlignment, so dropping the position data can leave the size unchanged
  # even though the content differs (the Windows runners hit exactly that).
  file(SHA256 "${out}" debug_hash)
  file(SHA256 "${frozen}" frozen_hash)
  if(debug_hash STREQUAL frozen_hash)
    message(FATAL_ERROR "--no-source-positions did not change the image")
  endif()
endif()
