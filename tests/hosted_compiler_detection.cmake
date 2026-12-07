# Checks that a hosted build without `$CC` probes the host toolchain instead of
# hardcoding one compiler. The fake `cc`/`clang` scripts only record that they
# were selected and then delegate the real link to `$OSKEL_REAL_CC`.
#
# Expects:
#   -DOSKEL_EXE=<path to the oskel executable>
#   -DOSKEL_TEST_NAME=<CTest name, used for the output paths>
#   -DOSKEL_REAL_CC=<the real host C compiler the wrappers delegate to>

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKEL_TEST_NAME OR NOT DEFINED OSKEL_REAL_CC)
  message(FATAL_ERROR
    "hosted_compiler_detection.cmake requires OSKEL_EXE, OSKEL_TEST_NAME "
    "and OSKEL_REAL_CC")
endif()

set(work "${CMAKE_CURRENT_BINARY_DIR}/${OSKEL_TEST_NAME}")
file(REMOVE_RECURSE "${work}")
file(MAKE_DIRECTORY "${work}")
file(WRITE "${work}/hello.oskl" "print(\"ok\");\n")

function(write_wrapper directory name marker)
  file(WRITE "${directory}/${name}"
    "#!/bin/sh\n"
    "printf '%s\\n' '${name}' > '${marker}'\n"
    "PATH=/usr/bin:/bin exec \"${OSKEL_REAL_CC}\" \"$@\"\n")
  file(CHMOD "${directory}/${name}"
    PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
endfunction()

function(run_build path_value cc_value output)
  execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env
            "PATH=${path_value}"
            "CC=${cc_value}"
            "${OSKEL_EXE}" build "${work}/hello.oskl" --mode hosted -o "${output}"
    RESULT_VARIABLE build_exit
    OUTPUT_VARIABLE build_stdout
    ERROR_VARIABLE build_stderr
  )
  if(NOT build_exit EQUAL 0)
    message(FATAL_ERROR
      "hosted build failed (exit ${build_exit})\n--- stdout ---\n${build_stdout}\n"
      "--- stderr ---\n${build_stderr}")
  endif()
  if(NOT EXISTS "${output}")
    message(FATAL_ERROR "hosted build did not write ${output}")
  endif()
endfunction()

function(expect_compiler directory name output marker)
  file(MAKE_DIRECTORY "${directory}")
  write_wrapper("${directory}" "${name}" "${marker}")
  run_build("${directory}" "" "${output}")
  file(READ "${marker}" selected)
  string(STRIP "${selected}" selected)
  if(NOT selected STREQUAL "${name}")
    message(FATAL_ERROR
      "expected the ${name} wrapper to be selected, got '${selected}'")
  endif()
endfunction()

# `cc` is the POSIX default and must win over the other candidates.
expect_compiler("${work}/bin-cc" "cc" "${work}/with-cc" "${work}/cc.marker")

# Without `cc`, the probe must fall through to `clang`.
expect_compiler("${work}/bin-clang" "clang" "${work}/with-clang" "${work}/clang.marker")

# `$CC` remains an explicit override even when `cc` is on PATH.
file(MAKE_DIRECTORY "${work}/bin-override")
write_wrapper("${work}/bin-override" "cc" "${work}/ignored.marker")
file(WRITE "${work}/override" "#!/bin/sh\nprintf '%s\\n' override > '${work}/override.marker'\nPATH=/usr/bin:/bin exec \"${OSKEL_REAL_CC}\" \"$@\"\n")
file(CHMOD "${work}/override" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
run_build("${work}/bin-override" "${work}/override" "${work}/with-override")
file(READ "${work}/override.marker" selected)
string(STRIP "${selected}" selected)
if(NOT selected STREQUAL "override")
  message(FATAL_ERROR "expected the CC override, got '${selected}'")
endif()
