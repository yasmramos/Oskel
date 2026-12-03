# End-to-end test for the archive writer (PHASE 10.4).
#
# Builds one relocatable object, packs it into a library with
# `oskelld --emit-archive` and links an executable from that library alone:
#
#   1. `--emit-archive` writes a System V/GNU `ar` archive whose member is the
#      object byte for byte;
#   2. two runs over the same object are byte-identical (no timestamp, uid or
#      gid, so a library is reproducible);
#   3. `oskelld lib.a -o prog` links from the archive without any other input,
#      because the executable link seeds `main` -- the symbol the `_start` it
#      writes calls -- and the archive's member is pulled in to satisfy it;
#   4. the linked binary prints exactly what the VM prints.
#
# Expects: -DOSKEL_EXE, -DOSKELD_EXE, -DOSKEL_SCRIPT, -DOSKEL_TEST_NAME.

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKELD_EXE OR NOT DEFINED OSKEL_SCRIPT
   OR NOT DEFINED OSKEL_TEST_NAME)
  message(FATAL_ERROR
    "build_archive.cmake requires OSKEL_EXE, OSKELD_EXE, OSKEL_SCRIPT and "
    "OSKEL_TEST_NAME")
endif()

set(work "${CMAKE_CURRENT_BINARY_DIR}/${OSKEL_TEST_NAME}")
file(REMOVE_RECURSE "${work}")
file(MAKE_DIRECTORY "${work}")
set(object "${work}/program.o")
set(library "${work}/libprogram.a")
set(library_repeat "${work}/libprogram-repeat.a")
set(binary "${work}/program")

# The reference output: the VM runs the same fixture.
execute_process(
  COMMAND "${OSKEL_EXE}" "${OSKEL_SCRIPT}"
  RESULT_VARIABLE vm_exit
  OUTPUT_VARIABLE vm_stdout
  ERROR_VARIABLE vm_stderr
)
if(NOT vm_exit EQUAL 0)
  message(FATAL_ERROR "the VM failed to run the fixture (exit ${vm_exit}):\n${vm_stderr}")
endif()

execute_process(
  COMMAND "${OSKEL_EXE}" build "${OSKEL_SCRIPT}" --mode hosted --emit-object
          -o "${object}"
  RESULT_VARIABLE object_exit
  OUTPUT_VARIABLE object_stdout
  ERROR_VARIABLE object_stderr
)
if(NOT object_exit EQUAL 0 OR NOT EXISTS "${object}")
  message(FATAL_ERROR
    "oskel build --emit-object exited ${object_exit}\n"
    "--- stdout ---\n${object_stdout}\n--- stderr ---\n${object_stderr}")
endif()

function(oskel_archive output)
  execute_process(
    COMMAND "${OSKELD_EXE}" --emit-archive "${object}" -o "${output}"
    RESULT_VARIABLE archive_exit
    OUTPUT_VARIABLE archive_stdout
    ERROR_VARIABLE archive_stderr
  )
  if(NOT archive_exit EQUAL 0 OR NOT EXISTS "${output}")
    message(FATAL_ERROR
      "oskelld --emit-archive exited ${archive_exit}\n"
      "--- stdout ---\n${archive_stdout}\n--- stderr ---\n${archive_stderr}")
  endif()
endfunction()

oskel_archive("${library}")
oskel_archive("${library_repeat}")
execute_process(
  COMMAND "${CMAKE_COMMAND}" -E compare_files "${library}" "${library_repeat}"
  RESULT_VARIABLE compare_exit
)
if(NOT compare_exit EQUAL 0)
  message(FATAL_ERROR "two archives of the same object differ")
endif()

file(READ "${library}" library_header LIMIT 8)
if(NOT library_header STREQUAL "!<arch>\n")
  message(FATAL_ERROR "'${library}' does not start with the !<arch> magic")
endif()

execute_process(
  COMMAND "${OSKELD_EXE}" "${library}" -o "${binary}"
  RESULT_VARIABLE link_exit
  OUTPUT_VARIABLE link_stdout
  ERROR_VARIABLE link_stderr
)
if(NOT link_exit EQUAL 0 OR NOT EXISTS "${binary}")
  message(FATAL_ERROR
    "oskelld exited ${link_exit} linking from the archive\n"
    "--- stdout ---\n${link_stdout}\n--- stderr ---\n${link_stderr}")
endif()

execute_process(
  COMMAND "${binary}"
  RESULT_VARIABLE run_exit
  OUTPUT_VARIABLE run_stdout
  ERROR_VARIABLE run_stderr
)
if(NOT run_exit EQUAL 0)
  message(FATAL_ERROR
    "'${binary}' exited ${run_exit}\n--- stdout ---\n${run_stdout}\n"
    "--- stderr ---\n${run_stderr}")
endif()
if(NOT run_stdout STREQUAL vm_stdout)
  message(FATAL_ERROR
    "the binary linked from the archive disagrees with the VM\n"
    "--- vm ---\n${vm_stdout}\n--- binary ---\n${run_stdout}")
endif()

message(STATUS "${OSKEL_TEST_NAME}: archive, determinism and link-from-archive ok")
