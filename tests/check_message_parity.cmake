# Fails when a runtime message is spelled more than once.
#
# A runtime error is observable through `pcall`, so the VM, the x86-64 backend
# and the WebAssembly backend must word the same failure identically, and the
# AOT wording must start with the VM's (AGENTS.md). The text lives in
# `include/native/messages.h`; every engine references the constant. A quoted
# copy of one of those sentences in an engine is how the wording drifted before
# (`hasStringMethods` and its display table disagreed, and a reworded message
# landed on one engine only), so it fails the suite here.
#
# The scan skips comment lines: a comment may *describe* a message, and the
# `// "not given"` style of note is common in this tree.
#
# Usage: cmake -DROOT=<repository root> -P tests/check_message_parity.cmake

if(NOT DEFINED ROOT)
  get_filename_component(ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
endif()
get_filename_component(ROOT "${ROOT}" ABSOLUTE)

set(header "${ROOT}/include/native/messages.h")
set(engines
    "${ROOT}/src/runtime/ops.cpp"
    "${ROOT}/src/runtime/builtins.cpp"
    "${ROOT}/src/frontend/native/runtime.cpp"
    "${ROOT}/src/frontend/native/wasm.cpp")
foreach(f IN ITEMS "${header}" ${engines})
  if(NOT EXISTS "${f}")
    message(FATAL_ERROR "'${f}' does not exist")
  endif()
endforeach()

# clang-format may put the value on the line after the `=`, so the header is
# read as one string with its line breaks folded away before matching.
file(READ "${header}" header_text)
string(REGEX REPLACE "[ \t]*\n[ \t]*" " " header_text "${header_text}")
# A message may contain a semicolon (`cannot index a class instance; use
# .field`), which CMake would read as a list separator: park it behind a
# sentinel while matching and restore it below.
string(REPLACE ";" "__SEMI__" header_text "${header_text}")
string(REGEX MATCHALL "inline constexpr const char\\* [A-Za-z0-9_]+ = \"[^\"]*\"" entries
       "${header_text}")
if(NOT entries)
  message(FATAL_ERROR "no message constants found in '${header}'")
endif()
list(LENGTH entries entry_count)
if(entry_count LESS 100)
  message(FATAL_ERROR
    "only ${entry_count} message constants found in '${header}'; the header is expected to own the whole shared vocabulary")
endif()

# A message may contain a semicolon (`cannot index a class instance; use
# .field`), which CMake would read as a list separator: escape it in the list
# and restore it before the search.
set(values "")
foreach(entry IN LISTS entries)
  string(REGEX MATCH "= \"([^\"]*)\"" quoted "${entry}")
  if(NOT quoted)
    message(FATAL_ERROR "cannot read the value of: ${entry}")
  endif()
  set(value "${CMAKE_MATCH_1}")
  string(REPLACE "__SEMI__" ";" value "${value}")
  string(REPLACE ";" "\\;" value "${value}")
  list(APPEND values "${value}")
endforeach()

# Every engine's code with its comments removed. `file(STRINGS)` cannot be used
# here: it splits a line on `;`, and a message may contain one.
set(nl "\n")
set(problems "")
foreach(engine IN LISTS engines)
  file(READ "${engine}" content)
  string(REPLACE ";" "__SEMI__" content "${content}")
  string(REGEX REPLACE "//[^${nl}]*" "" content "${content}")
  string(REGEX REPLACE "/\\*([^*]|\\*+[^*/])*\\*+/" "" content "${content}")
  string(REPLACE "__SEMI__" ";" content "${content}")
  foreach(value IN LISTS values)
    string(REPLACE "\\;" ";" literal "${value}")
    string(FIND "${content}" "\"${literal}\"" found)
    if(NOT found EQUAL -1)
      file(RELATIVE_PATH shown "${ROOT}" "${engine}")
      list(APPEND problems "${shown}: \"${literal}\"")
    endif()
  endforeach()
endforeach()

if(problems)
  list(LENGTH problems problem_count)
  string(REPLACE ";" "\n  " problems "${problems}")
  message(FATAL_ERROR
    "${problem_count} message(s) are spelled in an engine instead of "
    "include/native/messages.h:\n  ${problems}")
endif()

message(STATUS "${entry_count} runtime messages are spelled once")
