# Guards the numbered test-file convention: a number identifies one topic, so
# two files cannot share one. CTest itself does not care (the stem is the test
# name), which is why the collision went unnoticed: `tests/71_*` had nine
# unrelated fixtures and nothing failed.
#
# The list below is the collision set as it stands. It shrinks as files are
# renamed; it must never grow. A new fixture picks a number that is not in
# `tests/` and this check stays green. An entry that no longer collides is a
# failure too, so the list cannot go stale.

if(NOT DEFINED ROOT)
  message(FATAL_ERROR "check_test_names.cmake requires -DROOT=<source root>")
endif()

get_filename_component(ROOT_ABS "${ROOT}" ABSOLUTE)
file(GLOB numbered RELATIVE "${ROOT_ABS}/tests" "${ROOT_ABS}/tests/[0-9]*_*.oskl")

set(seen "")
set(duplicates "")
foreach(file IN LISTS numbered)
  string(REGEX MATCH "^([0-9]+)_" _ "${file}")
  set(prefix "${CMAKE_MATCH_1}")
  list(FIND seen "${prefix}" index)
  if(index EQUAL -1)
    list(APPEND seen "${prefix}")
  else()
    list(APPEND duplicates "${file}")
  endif()
endforeach()

# Every file that shares its prefix with an earlier one is a duplicate, and the
# first file of the group is reported too so the message names both sides.
set(colliding "")
foreach(file IN LISTS duplicates)
  string(REGEX MATCH "^([0-9]+)_" _ "${file}")
  set(prefix "${CMAKE_MATCH_1}")
  foreach(other IN LISTS numbered)
    if(other MATCHES "^${prefix}_")
      list(APPEND colliding "${other}")
    endif()
  endforeach()
endforeach()
list(REMOVE_DUPLICATES colliding)
set(colliding_stems "")
foreach(file IN LISTS colliding)
  string(REGEX REPLACE "[.]oskl$" "" stem "${file}")
  list(APPEND colliding_stems "${stem}")
endforeach()

set(known
  "100_map_index_threshold"
  "100_std_zstd"
  "36_deprecated"
  "36_deprecated_modules"
  "36_logical_assign"
  "37_do_while"
  "37_slice_step"
  "54_extern_float_args"
  "54_ffi_win32"
  "58_classes"
  "58_std_collections"
  "62_enum"
  "62_std_io"
  "63_enum_import"
  "63_enum_switch"
  "64_enum_wildcard"
  "64_std_fs"
  "65_async"
  "65_async_modules"
  "69_interfaces"
  "69_interfaces_modules"
  "69_interfaces_modules_namespace"
  "69_interfaces_modules_qualified"
  "69_interfaces_modules_wildcard"
  "71_async_cancel"
  "71_async_errors"
  "71_async_scheduler"
  "71_async_sleep"
  "71_async_surface"
  "71_async_surface_names"
  "71_async_suspend"
  "71_async_suspend_b"
  "71_net_sockets"
  "72_async_top_level"
  "72_http_client"
  "72_http_client_roundtrip"
  "72_net_async"
  "72_std_csv"
  "73_async_event_loop"
  "73_std_hash"
  "84_class_inheritance"
  "84_class_inheritance_modules"
  "84_std_net"
  "85_std_http"
  "85_std_mem"
  "91_dyn_ffi_variadic"
  "91_std_ffi"
  "93_std_regex"
  "93_std_toml"
  "99_bound_method_cache"
  "99_std_compress"
  "99_std_date"
)

set(unexpected "")
foreach(stem IN LISTS colliding_stems)
  list(FIND known "${stem}" index)
  if(index EQUAL -1)
    list(APPEND unexpected "${stem}")
  endif()
endforeach()
set(stale "")
foreach(stem IN LISTS known)
  list(FIND colliding_stems "${stem}" index)
  if(index EQUAL -1)
    list(APPEND stale "${stem}")
  endif()
endforeach()

if(unexpected)
  list(SORT unexpected)
  string(REPLACE ";" "\n  " text "${unexpected}")
  message(FATAL_ERROR
    "a numbered test file reuses an existing number:\n  ${text}\n"
    "Pick a number that no file in tests/ uses.")
endif()
if(stale)
  list(SORT stale)
  string(REPLACE ";" "\n  " text "${stale}")
  message(FATAL_ERROR
    "these files no longer collide, so remove them from the list:\n  ${text}")
endif()
message(STATUS "test names: ${colliding_stems} share a number (documented)")
