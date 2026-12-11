# Guards the numbered test-file convention: a number identifies one topic, so
# two files cannot share one. CTest itself does not care (the stem is the test
# name), which is why a collision went unnoticed once: `tests/71_*` had grown to
# nine unrelated fixtures and nothing failed.
#
# A new fixture picks a number that no file in `tests/` uses. The list below is
# the set of collisions that predate the check; it is empty now that the
# duplicate numbers were renumbered, and it must stay empty. It is not removed
# because the check still refuses an entry that stops colliding, so a temporary
# exception cannot go stale.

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

set(known)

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
