# The whole standard library rendered by the hosted image, repeated.
#
# `std_docs` renders `docs/std` with the interpreter because the image faulted
# intermittently on the Intel macOS runner while rendering a whole tree
# (BACKLOG §6 item 72), and a crash there reported a docs problem the docs did
# not have. That left the suite with no witness: the image's other test renders
# one small sample in well under a second, so the fault could reach a release
# with every job green -- the worse failure mode.
#
# This test is the witness, and it is deliberately a *repeat*: the fault is
# intermittent, so one render proves little. Each pass renders the tree with the
# image and compares every page with `docs/std`, which is the interpreter's own
# output -- so the pass also proves the two engines agree byte for byte, the
# property the interpreter swap relies on. A crash names the module, because
# `--verbose` prints each one before rendering it.
#
# Required: OSKELDOC_EXE, OSKEL_EXE, ROOT, REFERENCE, WORK_DIR.
# Optional: REPEATS (default 3), from `-DREPEATS=` or `$OSKEL_DOC_RENDER_REPEATS`.

foreach(required OSKELDOC_EXE OSKEL_EXE ROOT REFERENCE WORK_DIR)
  if(NOT DEFINED ${required})
    message(FATAL_ERROR "${required} is required")
  endif()
endforeach()
if(NOT DEFINED REPEATS OR REPEATS STREQUAL "")
  if(DEFINED ENV{OSKEL_DOC_RENDER_REPEATS} AND
     NOT "$ENV{OSKEL_DOC_RENDER_REPEATS}" STREQUAL "")
    set(REPEATS "$ENV{OSKEL_DOC_RENDER_REPEATS}")
  else()
    set(REPEATS 3)
  endif()
endif()
if(REPEATS LESS 1)
  message(FATAL_ERROR "REPEATS must be at least 1, got '${REPEATS}'")
endif()

# The image asks `oskel` for every module's model, and a test process does not
# inherit the engine beside the build tree.
set(ENV{OSKEL} "${OSKEL_EXE}")
include("${CMAKE_CURRENT_LIST_DIR}/oskeldoc_crash.cmake")

# `-P` runs in the caller's directory, so a relative path would resolve against
# whatever `ctest` had; take it as given.
get_filename_component(ROOT "${ROOT}" ABSOLUTE)
get_filename_component(REFERENCE "${REFERENCE}" ABSOLUTE)
if(NOT IS_DIRECTORY "${REFERENCE}")
  message(FATAL_ERROR "missing reference tree ${REFERENCE}")
endif()
file(GLOB reference_pages RELATIVE "${REFERENCE}" "${REFERENCE}/*.md")
list(LENGTH reference_pages reference_count)
if(reference_count LESS 1)
  message(FATAL_ERROR "${REFERENCE} has no pages; the checked-in tree is wrong")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")
foreach(pass RANGE 1 ${REPEATS})
  set(out_dir "${WORK_DIR}/pass${pass}")
  file(REMOVE_RECURSE "${out_dir}")
  file(MAKE_DIRECTORY "${out_dir}")

  execute_process(
    COMMAND "${OSKELDOC_EXE}" --verbose --out "${out_dir}" std
    WORKING_DIRECTORY "${ROOT}"
    RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
  if(NOT rc EQUAL 0)
    # A crash is the fault this test exists for; name the module it reached and
    # attach the frames, then fail once with all of it.
    string(REGEX MATCHALL "oskeldoc: rendering [A-Za-z0-9_.]+" rendered "${err}")
    list(LENGTH rendered rendered_count)
    set(last_module "none")
    if(rendered_count GREATER 0)
      list(GET rendered -1 last_module)
    endif()
    oskeldoc_crash_trace(crash_trace "${OSKELDOC_EXE}" --verbose --out
      "${out_dir}" std)
    message(FATAL_ERROR
      "pass ${pass} of ${REPEATS}: the image render failed (${rc}).\n"
      "last module named on stderr: ${last_module}\n"
      "--- stderr ---\n${err}\n"
      "--- evidence ---\n${crash_trace}")
  endif()

  file(GLOB produced RELATIVE "${out_dir}" "${out_dir}/*.md")
  list(LENGTH produced produced_count)
  if(NOT produced_count EQUAL reference_count)
    message(FATAL_ERROR
      "pass ${pass} of ${REPEATS}: the image wrote ${produced_count} pages and "
      "${REFERENCE} has ${reference_count}")
  endif()
  foreach(page IN LISTS reference_pages)
    if(NOT EXISTS "${out_dir}/${page}")
      message(FATAL_ERROR
        "pass ${pass} of ${REPEATS}: the image did not write '${page}'")
    endif()
    # Hashes rather than 237 `cmake -E compare_files` spawns: the comparison is
    # still byte-exact and costs a third of the render it guards.
    file(SHA256 "${REFERENCE}/${page}" expected_hash)
    file(SHA256 "${out_dir}/${page}" produced_hash)
    if(NOT expected_hash STREQUAL produced_hash)
      # A hash says "different" and nothing else, which left two CI failures
      # with no way to tell a stale page from a renderer that lost a summary.
      # The first lines of the difference, and the module the image last named,
      # turn the report into evidence.
      set(page_diff "")
      find_program(DIFF_EXE diff)
      if(DIFF_EXE)
        execute_process(
          COMMAND "${DIFF_EXE}" -u "${REFERENCE}/${page}" "${out_dir}/${page}"
          OUTPUT_VARIABLE page_diff ERROR_QUIET)
        string(LENGTH "${page_diff}" diff_length)
        if(diff_length GREATER 4000)
          string(SUBSTRING "${page_diff}" 0 4000 page_diff)
          set(page_diff "${page_diff}\n... (truncated)")
        endif()
      endif()
      string(LENGTH "${err}" err_length)
      if(err_length GREATER 2000)
        math(EXPR err_start "${err_length} - 2000")
        string(SUBSTRING "${err}" ${err_start} -1 err_tail)
      else()
        set(err_tail "${err}")
      endif()
      message(FATAL_ERROR
        "pass ${pass} of ${REPEATS}: the image rendered '${page}' differently "
        "from the interpreter's ${REFERENCE}/${page}\n"
        "--- diff ---\n${page_diff}\n"
        "--- image stderr (tail) ---\n${err_tail}")
    endif()
  endforeach()
endforeach()

message(STATUS "oskeldoc image render: ${REPEATS} pass(es) of ${reference_count} "
  "pages matched ${REFERENCE}")
