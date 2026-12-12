# Fails when a bound method exists in one engine and not the others.
#
# The method vocabulary lives in `include/native/methods.h`. The backends that
# emit a body cannot share code, but they must agree on the *set* of names:
#   * the WebAssembly table (`kMethodEntries` in `src/frontend/native/wasm.cpp`)
#     is pinned at compile time by a `static_assert` in that file;
#   * the x86-64 display tables are generated from the vocabulary, so they
#     cannot drift;
#   * the VM's four binders are hand-written `if (name == "...")` chains, and
#     nothing in C++ can see them. This check reads them and compares the sets,
#     which is how a method added to the vocabulary without a VM binder (or the
#     other way round) is caught.
#
# A name may belong to several owners (`contains`, `indexOf`, `clear`, `clone`,
# `reversed`), so the comparison is per owner, not per name.
#
# Usage: cmake -DROOT=<repository root> -P tests/check_method_parity.cmake

if(NOT DEFINED ROOT)
  get_filename_component(ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
endif()

set(vocabulary "${ROOT}/include/native/methods.h")
set(vm_source "${ROOT}/src/runtime/builtins.cpp")
foreach(f IN ITEMS "${vocabulary}" "${vm_source}")
  if(NOT EXISTS "${f}")
    message(FATAL_ERROR "'${f}' does not exist")
  endif()
endforeach()

# --- the vocabulary --------------------------------------------------------
file(READ "${vocabulary}" vocab_text)
string(REGEX MATCHALL "\\{\"[A-Za-z]+\", Owner::(Array|Map|String|Range)," vocab_matches "${vocab_text}")
if(NOT vocab_matches)
  message(FATAL_ERROR "no method entries found in '${vocabulary}'")
endif()

set(vocab_array "")
set(vocab_map "")
set(vocab_string "")
set(vocab_range "")
foreach(m IN LISTS vocab_matches)
  string(REGEX REPLACE "\\{\"([A-Za-z]+)\", Owner::([A-Za-z]+),.*" "\\1;\\2" pair "${m}")
  list(GET pair 0 name)
  list(GET pair 1 owner)
  if(owner STREQUAL "Array")
    list(APPEND vocab_array "${name}")
  elseif(owner STREQUAL "Map")
    list(APPEND vocab_map "${name}")
  elseif(owner STREQUAL "String")
    list(APPEND vocab_string "${name}")
  elseif(owner STREQUAL "Range")
    list(APPEND vocab_range "${name}")
  else()
    message(FATAL_ERROR "unknown owner '${owner}' in '${vocabulary}'")
  endif()
endforeach()
foreach(list IN ITEMS vocab_array vocab_map vocab_string vocab_range)
  list(REMOVE_DUPLICATES ${list})
  list(SORT ${list})
endforeach()

# --- the VM's binders ------------------------------------------------------
# Each binder is `bool bindX(...)`; its body is every `name == "..."` up to the
# next top-level `bool `.
file(READ "${vm_source}" vm_text)
set(binder_names "")
foreach(binder IN ITEMS bindArray bindString bindMap bindRange)
  string(FIND "${vm_text}" "bool ${binder}(" start)
  if(start EQUAL -1)
    message(FATAL_ERROR "'${binder}' not found in '${vm_source}'")
  endif()
  string(SUBSTRING "${vm_text}" ${start} -1 rest)
  string(FIND "${rest}" "\nbool " next_start)
  if(NOT next_start EQUAL -1)
    string(SUBSTRING "${rest}" 0 ${next_start} body)
  else()
    set(body "${rest}")
  endif()
  string(REGEX MATCHALL "name == \"([A-Za-z]+)\"" body_matches "${body}")
  if(NOT body_matches)
    message(FATAL_ERROR "'${binder}' compares no method name")
  endif()
  set(names "")
  foreach(m IN LISTS body_matches)
    string(REGEX REPLACE "name == \"([A-Za-z]+)\"" "\\1" name "${m}")
    list(APPEND names "${name}")
  endforeach()
  list(REMOVE_DUPLICATES names)
  list(SORT names)
  set(binder_names "${names}")
  if(binder STREQUAL "bindArray")
    set(vm_array "${binder_names}")
  elseif(binder STREQUAL "bindString")
    set(vm_string "${binder_names}")
  elseif(binder STREQUAL "bindMap")
    set(vm_map "${binder_names}")
  elseif(binder STREQUAL "bindRange")
    set(vm_range "${binder_names}")
  endif()
endforeach()

set(problems "")
foreach(owner IN ITEMS array map string range)
  if(NOT "${vocab_${owner}}" STREQUAL "${vm_${owner}}")
    set(missing "")
    foreach(name IN LISTS vocab_${owner})
      if(NOT name IN_LIST vm_${owner})
        list(APPEND missing "${name}")
      endif()
    endforeach()
    set(extra "")
    foreach(name IN LISTS vm_${owner})
      if(NOT name IN_LIST vocab_${owner})
        list(APPEND extra "${name}")
      endif()
    endforeach()
    string(REPLACE ";" ", " missing "${missing}")
    string(REPLACE ";" ", " extra "${extra}")
    list(APPEND problems
      "${owner}: in native/methods.h but not bound by the VM: [${missing}]; bound by the VM but not in native/methods.h: [${extra}]")
  endif()
endforeach()

if(problems)
  string(REPLACE ";" "\n  " problems "${problems}")
  message(FATAL_ERROR
    "the method vocabulary and the VM binders disagree:\n  ${problems}")
endif()

message(STATUS "method vocabulary and VM binders agree")
