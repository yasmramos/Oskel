# `oskeldoc` end to end: the launcher runs the Oskel implementation on the VM,
# the compiler supplies the model and the tool renders it. The fixture carries
# every declaration kind, so a renderer that drops a section fails here.

if(NOT DEFINED OSKELDOC_EXE OR NOT DEFINED WORK_DIR OR NOT DEFINED FIXTURE)
  message(FATAL_ERROR "OSKELDOC_EXE, WORK_DIR and FIXTURE are required")
endif()
if(NOT EXISTS "${FIXTURE}")
  message(FATAL_ERROR "missing fixture ${FIXTURE}")
endif()
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(COMMAND "${OSKELDOC_EXE}" "${FIXTURE}"
  RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "oskeldoc failed (${rc}): ${err}")
endif()

foreach(needle
    "# tests.docs.docs_sample"
    "## Classes"
    "### `Point`"
    "**Since** 0.6.0"
    "**See also**"
    "- `x: int` — The horizontal coordinate."
    "**Methods**"
    "#### `distance(other: Point): double`"
    "- `other` — the point to measure against"
    "**Returns** — the distance, never negative"
    "## Structs"
    "## Enums"
    "- `GREEN` = 5"
    "## Annotations"
    "### `@Route`"
    "## Interfaces"
    "#### `area(): double`"
    "## Functions"
    "### `add(a: int, b: int): int`"
    "## Constants and variables"
    "const")
  string(FIND "${out}" "${needle}" pos)
  if(pos EQUAL -1)
    message(FATAL_ERROR "markdown output is missing ${needle}")
  endif()
endforeach()

# An absolute path names the module by its base name: the directories above a
# file on this machine are not part of the module.
execute_process(COMMAND "${OSKELDOC_EXE}" "${CMAKE_CURRENT_LIST_DIR}/docs/docs_sample.oskl"
  RESULT_VARIABLE rc_abs OUTPUT_VARIABLE out_abs ERROR_VARIABLE err_abs)
if(NOT rc_abs EQUAL 0)
  message(FATAL_ERROR "oskeldoc on an absolute path failed (${rc_abs}): ${err_abs}")
endif()
string(FIND "${out_abs}" "# docs_sample" pos_abs)
if(pos_abs EQUAL -1)
  message(FATAL_ERROR "an absolute input should name the module by its base name")
endif()

# `--format json` re-emits the compiler's model.
execute_process(COMMAND "${OSKELDOC_EXE}" --format json "${FIXTURE}"
  RESULT_VARIABLE rc_json OUTPUT_VARIABLE json ERROR_VARIABLE err_json)
if(NOT rc_json EQUAL 0)
  message(FATAL_ERROR "oskeldoc --format json failed (${rc_json}): ${err_json}")
endif()
foreach(needle
    "\"formatVersion\": 1"
    "\"kind\": \"class\""
    "\"kind\": \"function\""
    "\"name\": \"distance\""
    "\"doc\": \"The color red.\"")
  string(FIND "${json}" "${needle}" pos)
  if(pos EQUAL -1)
    message(FATAL_ERROR "json output is missing ${needle}")
  endif()
endforeach()

# `--format html` renders a semantic page: a section per kind, the tags as a
# definition list and every signature in `<code>`. The prose is escaped, and
# the inline subset (code, bold, links) is converted.
execute_process(COMMAND "${OSKELDOC_EXE}" --format html "${FIXTURE}"
  RESULT_VARIABLE rc_html OUTPUT_VARIABLE out_html ERROR_VARIABLE err_html)
if(NOT rc_html EQUAL 0)
  message(FATAL_ERROR "oskeldoc --format html failed (${rc_html}): ${err_html}")
endif()
foreach(needle
    "<!DOCTYPE html>"
    "<h1>tests.docs.docs_sample</h1>"
    "<section class=\"class\">"
    "<h3><code>Point</code></h3>"
    "<h4>Parameters</h4>"
    "<dl class=\"parameters\">"
    "<h3><code>add(a: int, b: int): int</code></h3>")
  string(FIND "${out_html}" "${needle}" pos)
  if(pos EQUAL -1)
    message(FATAL_ERROR "html output is missing ${needle}")
  endif()
endforeach()

# Backticks need no escape inside a quoted CMake argument, and `\`` is not a
# valid escape at all: CMake leaves the whole argument unparsed, so the fixture
# used to be written with literal backslashes and the assertions below failed.
file(WRITE "${WORK_DIR}/escape.oskl"
  "/// A <script> & `code` **bold**.\nfn f(): void {}\n")
execute_process(COMMAND "${OSKELDOC_EXE}" --format html "${WORK_DIR}/escape.oskl"
  RESULT_VARIABLE rc_escape OUTPUT_VARIABLE out_escape ERROR_VARIABLE err_escape)
if(NOT rc_escape EQUAL 0)
  message(FATAL_ERROR "oskeldoc on the escape fixture failed (${rc_escape}): ${err_escape}")
endif()
string(FIND "${out_escape}" "&lt;script&gt; &amp; <code>code</code> <strong>bold</strong>" pos)
if(pos EQUAL -1)
  message(FATAL_ERROR "html output did not escape the prose")
endif()

# `--out <dir>` writes one page per module; a single input gets no index.
execute_process(COMMAND "${OSKELDOC_EXE}" --out "${WORK_DIR}/out" "${FIXTURE}"
  RESULT_VARIABLE rc_out ERROR_VARIABLE err_out)
if(NOT rc_out EQUAL 0)
  message(FATAL_ERROR "oskeldoc --out failed (${rc_out}): ${err_out}")
endif()
if(NOT EXISTS "${WORK_DIR}/out/tests.docs.docs_sample.md")
  message(FATAL_ERROR "--out did not write the module page")
endif()

# The HTML tree writes `.html` pages and an `index.html` for several modules.
execute_process(COMMAND "${OSKELDOC_EXE}" --format html --out "${WORK_DIR}/html"
    "${FIXTURE}" "${WORK_DIR}/escape.oskl"
  RESULT_VARIABLE rc_html_out ERROR_VARIABLE err_html_out)
if(NOT rc_html_out EQUAL 0)
  message(FATAL_ERROR "oskeldoc --format html --out failed (${rc_html_out}): ${err_html_out}")
endif()
foreach(page tests.docs.docs_sample.html escape.html index.html)
  if(NOT EXISTS "${WORK_DIR}/html/${page}")
    message(FATAL_ERROR "--format html --out did not write ${page}")
  endif()
endforeach()

# A tag that names no parameter is a warning, and `--strict` turns it into a
# failure with exit 1.
file(WRITE "${WORK_DIR}/bad.oskl"
  "/// @param nope not a parameter\n/// @return nothing\nfn f(a: int): void {}\n")
execute_process(COMMAND "${OSKELDOC_EXE}" --strict "${WORK_DIR}/bad.oskl"
  RESULT_VARIABLE rc_bad OUTPUT_QUIET ERROR_VARIABLE err_bad)
if(NOT rc_bad EQUAL 1)
  message(FATAL_ERROR "--strict should exit 1, got ${rc_bad}")
endif()
foreach(needle
    "'@param nope' names no parameter of 'f'"
    "'@return' on 'f', which returns nothing")
  string(FIND "${err_bad}" "${needle}" pos)
  if(pos EQUAL -1)
    message(FATAL_ERROR "--strict did not report ${needle}: ${err_bad}")
  endif()
endforeach()

# Usage errors are 64, and `--version` reports the engine version.
execute_process(COMMAND "${OSKELDOC_EXE}" --bogus "${FIXTURE}"
  RESULT_VARIABLE rc_usage OUTPUT_QUIET ERROR_QUIET)
if(NOT rc_usage EQUAL 64)
  message(FATAL_ERROR "an unknown option should exit 64, got ${rc_usage}")
endif()

if(DEFINED OSKEL_EXPECTED_VERSION)
  execute_process(COMMAND "${OSKELDOC_EXE}" --version
    RESULT_VARIABLE rc_version OUTPUT_VARIABLE version_out ERROR_QUIET)
  if(NOT rc_version EQUAL 0)
    message(FATAL_ERROR "oskeldoc --version failed (${rc_version})")
  endif()
  string(STRIP "${version_out}" version_out)
  if(NOT version_out STREQUAL "Oskel ${OSKEL_EXPECTED_VERSION}")
    message(FATAL_ERROR
      "`oskeldoc --version` printed '${version_out}', expected "
      "'Oskel ${OSKEL_EXPECTED_VERSION}'")
  endif()
endif()
