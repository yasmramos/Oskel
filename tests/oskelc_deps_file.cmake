# `--deps-file` writes the list of files a build read: the root source first,
# then every module the program loaded -- the project's own modules and the
# standard library modules they pull in. A build cache watches that list, so the
# paths have to be absolute (a cache reads them from any working directory) and
# the list has to be complete (a module it misses is a change it cannot see).
#
# Registered by CMakeLists.txt. Expects:
#   -DOSKELC_EXE=<path to the oskelc executable>
#   -DWORK_DIR=<scratch directory>

if(NOT DEFINED OSKELC_EXE OR NOT DEFINED WORK_DIR)
  message(FATAL_ERROR "oskelc_deps_file.cmake requires OSKELC_EXE and WORK_DIR")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/app.oskl" [=[
import helper;
import std.math;

print(helper.double(21));
print(std.math.sqrt(9.0));
]=])

file(WRITE "${WORK_DIR}/helper.oskl" [=[
fn double(n: int): int {
  return n * 2;
}
]=])

execute_process(
  COMMAND "${OSKELC_EXE}" app.oskl -o app --deps-file app.d
  WORKING_DIRECTORY "${WORK_DIR}"
  RESULT_VARIABLE build_exit
  OUTPUT_VARIABLE build_out
  ERROR_VARIABLE build_err)
if(NOT build_exit EQUAL 0)
  message(FATAL_ERROR
    "oskelc failed (exit ${build_exit})\n--- stderr ---\n${build_err}")
endif()

if(NOT EXISTS "${WORK_DIR}/app.d")
  message(FATAL_ERROR "oskelc did not write the deps file")
endif()

file(READ "${WORK_DIR}/app.d" deps_text)
string(REPLACE "\n" ";" dep_list "${deps_text}")
list(FILTER dep_list EXCLUDE REGEX "^$")

# The root source comes first: the list is positional, so a cache can name the
# entry it built without parsing the paths.
list(GET dep_list 0 first_dep)
if(NOT first_dep MATCHES "app[.]oskl$")
  message(FATAL_ERROR "the first entry is not the root source: '${first_dep}'")
endif()

foreach(expected "helper[.]oskl$" "math[.]oskl$")
  set(found FALSE)
  foreach(dep IN LISTS dep_list)
    if(dep MATCHES "${expected}")
      set(found TRUE)
    endif()
  endforeach()
  if(NOT found)
    message(FATAL_ERROR
      "the deps file does not list ${expected}:\n${deps_text}")
  endif()
endforeach()

foreach(dep IN LISTS dep_list)
  if(NOT IS_ABSOLUTE "${dep}")
    message(FATAL_ERROR "the deps file holds a relative path: '${dep}'")
  endif()
endforeach()

# The option takes a value.
execute_process(
  COMMAND "${OSKELC_EXE}" app.oskl -o app --deps-file
  WORKING_DIRECTORY "${WORK_DIR}"
  RESULT_VARIABLE missing_exit
  OUTPUT_VARIABLE missing_out
  ERROR_VARIABLE missing_err)
if(NOT missing_exit EQUAL 64)
  message(FATAL_ERROR
    "'--deps-file' without a value exited ${missing_exit}, expected 64\n"
    "--- stderr ---\n${missing_err}")
endif()

message(STATUS "oskelc --deps-file: all checks passed")
