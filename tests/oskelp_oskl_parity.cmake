# The Oskel `oskelp` (tools/oskelp) against the C++ reference
# (tools/oskelp.cpp): the same workflow must print the same lines and leave the
# same files behind, so the two binaries are interchangeable for the commands
# the Oskel implementation covers.
#
# The Oskel program is built with the AOT backend (`oskel build --mode hosted`),
# which is also what proves it is a real native program; on a host where that
# image cannot run the VM runs the same source instead.
#
# Two normalisations are deliberate: the workspace root is folded to <ROOT> so
# the two sides can run in different directories, and `\` is folded to `/`
# because the C++ tool prints native separators while the Oskel one always
# prints `/`.
#
# Inputs: OSKEL_EXE, OSKELC_EXE, OSKELP_EXE (the reference), PROJECT_DIR
# (tools/oskelp), AOT_RUNNABLE, WORK_DIR.

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKELP_EXE OR NOT DEFINED PROJECT_DIR)
  message(FATAL_ERROR "oskelp_oskl_parity.cmake needs OSKEL_EXE, OSKELP_EXE and PROJECT_DIR")
endif()

set(SOURCE "${PROJECT_DIR}/src/oskelp/main.oskl")
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

set(SUFFIX "")
if(CMAKE_HOST_WIN32)
  set(SUFFIX ".exe")
endif()

# The Oskel side: the native image when the host can run it, the VM otherwise.
set(OSKELP_OSKL ${WORK_DIR}/oskelp-oskl${SUFFIX})
if(AOT_RUNNABLE)
  # The hosted link drives a C compiler at run time, and on Windows CTest does
  # not inherit the MSVC environment from the build step: reach `cl` through the
  # vcvarsall wrapper the other hosted tests use, or the link fails with
  # "'cl' is not recognized".
  if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows")
    include("${CMAKE_CURRENT_LIST_DIR}/hosted_cc.cmake")
    oskel_prepare_hosted_cc()
  endif()
  execute_process(
    COMMAND ${CMAKE_COMMAND} -E env "OSKEL_MODULE_ROOT=${PROJECT_DIR}/src"
            "${OSKEL_EXE}" build --mode hosted "${SOURCE}" -o "${OSKELP_OSKL}"
    RESULT_VARIABLE build_status
    OUTPUT_VARIABLE build_output
    ERROR_VARIABLE build_error)
  if(NOT build_status EQUAL 0)
    message(FATAL_ERROR "oskel build --mode hosted failed for tools/oskelp (${build_status})\n${build_output}${build_error}")
  endif()
  set(OSKELP_OSKL_COMMAND "${OSKELP_OSKL}")
else()
  # `--no-jit` keeps this record host-independent: without it an x86-64 host
  # runs the tool under the JIT and an arm64 one prints "the JIT is unavailable
  # on this host" on every step, which the reference (a C++ binary) never does.
  set(OSKELP_OSKL_COMMAND "${CMAKE_COMMAND}" -E env
      "OSKEL_MODULE_ROOT=${PROJECT_DIR}/src" "${OSKEL_EXE}" --no-jit "${SOURCE}")
endif()

# One step: the command's combined output and its exit code, appended to the
# `record` of the caller. A macro, not a function, because `record` is appended.
macro(step label directory)
  execute_process(
    COMMAND ${ENVIRONMENT} ${ARGN}
    WORKING_DIRECTORY "${directory}"
    RESULT_VARIABLE status
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error)
  # Fold the separators first: a Windows program that prints a native path
  # (`std::filesystem::path::string()`) would otherwise keep the root in
  # backslash form and miss the substitution below.
  string(REPLACE "\\" "/" output "${output}")
  string(REPLACE "\\" "/" error "${error}")
  string(REPLACE "${RECORD_ROOT}" "<ROOT>" output "${output}")
  string(REPLACE "${RECORD_ROOT}" "<ROOT>" error "${error}")
  # The reference reports a failed directory read with the platform's own text
  # (`std::filesystem`'s `ec.message()`), so the same condition reads
  # "No such file or directory" on Linux and macOS and "The system cannot find
  # the path specified." on Windows. Fold the Windows spelling.
  string(REPLACE "The system cannot find the path specified." "No such file or directory"
                 output "${output}")
  string(REPLACE "The system cannot find the path specified." "No such file or directory"
                 error "${error}")
  # A benchmark reports a wall-clock time, and the two binaries cannot agree on
  # the number: the record keeps only the shape of it. Two decimals are part of
  # the shape, so a formatting change still fails the comparison.
  string(REGEX REPLACE "[(][0-9]+[.][0-9][0-9] ms" "(<time> ms" output "${output}")
  string(REGEX REPLACE "[(][0-9]+[.][0-9][0-9] ms" "(<time> ms" error "${error}")
  string(APPEND record "== ${label}\n${output}${error}rc=${status}\n")
endmacro()

# The manifest version is the first `version = "..."` in the file.
function(bump_version manifest version)
  file(READ "${manifest}" text)
  string(REGEX REPLACE "version = \"[^\"]*\"" "version = \"${version}\"" text "${text}")
  file(WRITE "${manifest}" "${text}")
endfunction()

function(set_requirement manifest requirement)
  file(READ "${manifest}" text)
  string(REPLACE "util = \"^0.1\"" "util = \"${requirement}\"" text "${text}")
  file(WRITE "${manifest}" "${text}")
endfunction()

function(replay root out)
  set(command ${ARGN})
  set(record "")
  set(RECORD_ROOT "${root}")
  set(ENVIRONMENT "${CMAKE_COMMAND}" -E env
      "OSKEL=${OSKEL_EXE}" "OSKELC=${OSKELC_EXE}"
      "OSKEL_REGISTRY=${root}/registry")
  file(MAKE_DIRECTORY "${root}")

  # A path dependency: the dependency is loaded where it lives.
  step("new app" "${root}" ${command} new app --name app --vcs none)
  step("new util" "${root}" ${command} new util --name util --vcs none)
  step("add" "${root}/app" ${command} add util --path ../util)
  step("add again" "${root}/app" ${command} add util --path ../util)
  # An option the command does not declare is rejected before any work runs,
  # with the reference's spelling of the offending argument.
  step("new unknown option" "${root}" ${command} new rejected --bogus)
  step("new package" "${root}" ${command} new rejected2 --package app)
  step("init unknown option" "${root}/app" ${command} init --bogus)
  step("add unknown option" "${root}/app" ${command} add util --bogus)
  step("remove unknown option" "${root}/app" ${command} remove util --bogus)
  step("publish unknown option" "${root}/util" ${command} publish --bogus)
  step("yank unknown option" "${root}" ${command} yank util --version 0.1.1 --bogus)
  step("yank manifest path" "${root}" ${command} yank util --version 0.1.1 --manifest-path oskel.toml)
  step("update unknown option" "${root}/app" ${command} update --bogus)
  step("update package" "${root}/app" ${command} update --package app)
  step("outdated unknown option" "${root}/app" ${command} outdated --bogus)
  step("outdated positional" "${root}/app" ${command} outdated extra)
  step("build unknown option" "${root}/app" ${command} build --bogus)
  step("build native" "${root}/app" ${command} build --native)
  step("build version" "${root}/app" ${command} build -v)
  step("run unknown option" "${root}/app" ${command} run --bogus)
  step("run no-deps" "${root}/app" ${command} run --no-deps)
  step("check unknown option" "${root}/app" ${command} check --bogus)
  step("test unknown option" "${root}/app" ${command} test --bogus)
  step("test iterations" "${root}/app" ${command} test --iterations 2)
  step("bench unknown option" "${root}/app" ${command} bench --bogus)
  step("bench no-deps" "${root}/app" ${command} bench --no-deps)
  step("metadata unknown option" "${root}/app" ${command} metadata --bogus)
  step("metadata native" "${root}/app" ${command} metadata --native)
  step("tree unknown option" "${root}/app" ${command} tree --bogus)
  step("clean unknown option" "${root}/app" ${command} clean --bogus)
  # Beyond the unknown options: a valued option with no value, a positional
  # argument a command does not take, a second name or filter, the `--`
  # separator (an unknown option to the hand-written commands, an unexpected
  # argument to the project ones and forwarded by `run`), and the commands
  # whose reference words a stray option differently.
  step("new no directory" "${root}" ${command} new)
  step("new two directories" "${root}" ${command} new one two)
  step("new separator" "${root}" ${command} new -- x)
  step("build positional" "${root}/app" ${command} build extra)
  step("build separator" "${root}/app" ${command} build -- x)
  step("build missing value" "${root}/app" ${command} build --target)
  step("run separator" "${root}/app" ${command} run -- --help)
  step("run short option" "${root}/app" ${command} run -x)
  step("test two filters" "${root}/app" ${command} test one two)
  step("bench two filters" "${root}/app" ${command} bench one two)
  step("yank no name" "${root}" ${command} yank)
  step("yank no version" "${root}" ${command} yank util)
  step("yank two names" "${root}" ${command} yank util other --version 0.1.0)
  step("update two names" "${root}/app" ${command} update one two)
  step("publish positional" "${root}/app" ${command} publish extra)
  step("outdated short option" "${root}/app" ${command} outdated -x)
  step("clean positional" "${root}/app" ${command} clean extra)
  step("unknown command" "${root}" ${command} nope)
  # `-h`/`--help` is the whole command: it prints the help and stops.
  foreach(help_command new init add remove publish yank update outdated
                       build run check test bench metadata tree clean)
    step("help ${help_command}" "${root}/app" ${command} ${help_command} --help)
  endforeach()

  # The entry guards and the path validations, all of which leave the manifest
  # untouched.
  step("add no name" "${root}/app" ${command} add)
  step("add two names" "${root}/app" ${command} add one two)
  step("remove no name" "${root}/app" ${command} remove)
  step("remove unknown" "${root}/app" ${command} remove nothere)
  step("add self" "${root}/app" ${command} add --path .)
  step("add wrong name" "${root}/app" ${command} add other --path ../util)
  step("add wrong version" "${root}/app" ${command} add util --path ../util --version 9.9.9)
  step("add bad name" "${root}/app" ${command} add 9bad --version ^0.1)
  step("add bad requirement" "${root}/app" ${command} add util --version bogus)
  file(WRITE "${root}/app/src/app/main.oskl"
       "import { message } from util.greeting;\n\nprint(message(\"dep\"));\n")
  step("tree" "${root}/app" ${command} tree)
  step("build" "${root}/app" ${command} build)
  step("run" "${root}/app" ${command} run)
  step("check" "${root}/app" ${command} check)
  step("test" "${root}/app" ${command} test)

  # A benchmark is a whole program and the timed line is the only
  # non-deterministic part, so the fixtures print nothing of their own.
  file(MAKE_DIRECTORY "${root}/app/benches/sub")
  file(WRITE "${root}/app/benches/arrays.oskl"
       "var total = 0;\nvar index = 0;\nwhile (index < 200) {\n  total = total + index;\n  index = index + 1;\n}\n")
  file(WRITE "${root}/app/benches/sub/loop.oskl"
       "var index = 0;\nwhile (index < 20) {\n  index = index + 1;\n}\n")
  step("bench" "${root}/app" ${command} bench)
  step("bench filter" "${root}/app" ${command} bench arrays)
  step("bench iterations" "${root}/app" ${command} bench --iterations 2)
  if(AOT_RUNNABLE)
    # `--native` compiles each benchmark with `oskelc` and times the binary.
    step("bench native" "${root}/app" ${command} bench --native arrays)
  endif()
  step("bench missing" "${root}/app" ${command} bench nothere)
  step("bench bad iterations" "${root}/app" ${command} bench --iterations 0)

  step("remove" "${root}/app" ${command} remove util)
  step("tree after remove" "${root}/app" ${command} tree)
  step("clean" "${root}/app" ${command} clean)
  step("version" "${root}" ${command} -v)
  step("help" "${root}" ${command} --help)

  # A registry dependency: publish, resolve, pin, and the lockfile commands.
  step("new app2" "${root}" ${command} new app2 --name app2 --vcs none)
  step("metadata no deps" "${root}/app2" ${command} metadata --no-deps)
  step("publish 0.1.0" "${root}/util" ${command} publish)
  step("publish again" "${root}/util" ${command} publish)
  step("add version" "${root}/app2" ${command} add util --version "^0.1")
  step("tree registry" "${root}/app2" ${command} tree)
  step("metadata" "${root}/app2" ${command} metadata)
  step("build registry" "${root}/app2" ${command} build)
  step("locked" "${root}/app2" ${command} build --locked)
  step("check locked" "${root}/app2" ${command} check --locked)

  bump_version("${root}/util/oskel.toml" 0.1.1)
  step("publish 0.1.1" "${root}/util" ${command} publish)
  step("outdated" "${root}/app2" ${command} outdated)
  step("update" "${root}/app2" ${command} update)
  step("outdated after update" "${root}/app2" ${command} outdated)

  bump_version("${root}/util/oskel.toml" 0.2.0)
  step("publish 0.2.0" "${root}/util" ${command} publish)
  step("outdated newer" "${root}/app2" ${command} outdated)
  step("update pinned" "${root}/app2" ${command} update)
  step("yank" "${root}" ${command} yank util --version 0.1.1)
  step("outdated yanked" "${root}/app2" ${command} outdated)
  step("update precise" "${root}/app2" ${command} update util --precise 0.2.0)
  step("yank undo" "${root}" ${command} yank util --version 0.1.1 --undo)
  step("yank undo again" "${root}" ${command} yank util --version 0.1.1 --undo)
  step("yank missing" "${root}" ${command} yank util --version 9.9.9)

  # A requirement the lockfile no longer satisfies: `--locked` must refuse.
  set_requirement("${root}/app2/oskel.toml" "^0.2")
  step("locked stale" "${root}/app2" ${command} build --locked)
  step("refresh" "${root}/app2" ${command} build)
  step("locked again" "${root}/app2" ${command} build --locked)

  # A workspace: one `oskel.lock`, one `target/` and one `.oskel/deps` at the
  # root, shared by the members. `--package` selects one, a command run inside
  # a member selects it, and a virtual root carries no package of its own.
  file(MAKE_DIRECTORY "${root}/ws")
  step("ws new app" "${root}/ws" ${command} new wsapp --name wsapp --vcs none)
  step("ws new util" "${root}/ws" ${command} new wsutil --name wsutil --vcs none)
  file(WRITE "${root}/ws/oskel.toml"
       "[workspace]\nmembers = [\"wsapp\", \"wsutil\"]\n")
  file(WRITE "${root}/ws/wsapp/oskel.toml"
       "[package]\nname = \"wsapp\"\nversion = \"0.1.0\"\nentry = \"src/wsapp/main.oskl\"\n\n[dependencies]\nwsutil = { path = \"../wsutil\" }\n")
  file(WRITE "${root}/ws/wsapp/src/wsapp/main.oskl"
       "import { message } from wsutil.greeting;\n\nprint(message(\"workspace\"));\n")
  file(MAKE_DIRECTORY "${root}/ws/wsapp/benches")
  file(WRITE "${root}/ws/wsapp/benches/loop.oskl"
       "var index = 0;\nwhile (index < 20) {\n  index = index + 1;\n}\n")
  step("ws tree" "${root}/ws" ${command} tree)
  step("ws tree member" "${root}/ws" ${command} tree --package wsapp)
  step("ws tree short" "${root}/ws" ${command} tree -p wsapp)
  step("ws build" "${root}/ws" ${command} build)
  step("ws build member" "${root}/ws" ${command} build --package wsapp)
  step("ws run member" "${root}/ws" ${command} run --package wsapp)
  step("ws run ambiguous" "${root}/ws" ${command} run)
  step("ws run unknown" "${root}/ws" ${command} run --package nope)
  step("ws check" "${root}/ws" ${command} check)
  step("ws test" "${root}/ws" ${command} test)
  step("ws bench" "${root}/ws" ${command} bench)
  step("ws metadata" "${root}/ws" ${command} metadata)
  step("ws metadata member" "${root}/ws" ${command} metadata --package wsapp)
  step("ws metadata no deps" "${root}/ws" ${command} metadata --no-deps)
  step("ws invoked tree" "${root}/ws/wsapp" ${command} tree)
  step("ws invoked test" "${root}/ws/wsapp" ${command} test)
  step("ws invoked build" "${root}/ws/wsapp" ${command} build)
  step("ws add member path" "${root}/ws" ${command} add wsutil --package wsapp --path wsutil)
  step("ws add member registry" "${root}/ws" ${command} add wsutil --package wsapp --version "^0.1")
  step("ws remove member" "${root}/ws" ${command} remove wsutil --package wsapp)
  step("ws locked" "${root}/ws" ${command} build --locked)
  step("ws clean" "${root}/ws" ${command} clean)

  # The workspace error paths: a malformed root, a missing member, a member
  # that is itself a workspace, a duplicated name and the reserved root name.
  file(MAKE_DIRECTORY "${root}/ws-bad")
  file(WRITE "${root}/ws-bad/oskel.toml"
       "[workspace]\nmembers = [\"gone\"]\n")
  step("ws missing member" "${root}/ws-bad" ${command} build)
  file(WRITE "${root}/ws-bad/oskel.toml" "[workspace]\nmembers = []\n")
  step("ws empty members" "${root}/ws-bad" ${command} build)
  file(WRITE "${root}/ws-bad/oskel.toml" "[workspace]\nmembers = [\"gone\"]\nextra = 1\n")
  step("ws unknown key" "${root}/ws-bad" ${command} build)

  # Manifest parity: the warnings the reference prints, `authors` as a known
  # key, and the errors a broken dependency reports. Each fixture is its own
  # directory so a failing build cannot disturb the workflow above.
  file(MAKE_DIRECTORY "${root}/warned/src/warned")
  file(WRITE "${root}/warned/oskel.toml"
       "[package]\nname = \"warned\"\nversion = \"0.1.0\"\nentry = \"src/warned/main.oskl\"\nauthors = [\"Ada\"]\nzzz = \"x\"\naaa = \"y\"\n\n[dependencies]\nutil = { path = \"../util\", extra = \"z\" }\n\n[bogus]\nk = 1\n")
  file(WRITE "${root}/warned/src/warned/main.oskl" "")
  step("warned build" "${root}/warned" ${command} build)
  step("warned tree" "${root}/warned" ${command} tree)
  step("warned metadata no deps" "${root}/warned" ${command} metadata --no-deps)
  step("warned clean" "${root}/warned" ${command} clean)
  step("missing manifest path" "${root}" ${command} tree --manifest-path nope/oskel.toml)

  file(MAKE_DIRECTORY "${root}/needs_hollow/src/needs_hollow")
  file(WRITE "${root}/needs_hollow/oskel.toml"
       "[package]\nname = \"needs_hollow\"\nversion = \"0.1.0\"\nentry = \"src/needs_hollow/main.oskl\"\n\n[dependencies]\nhollow = { path = \"../hollow\" }\n")
  file(WRITE "${root}/needs_hollow/src/needs_hollow/main.oskl" "")
  file(MAKE_DIRECTORY "${root}/hollow")
  file(WRITE "${root}/hollow/oskel.toml"
       "[package]\nname = \"hollow\"\nversion = \"0.1.0\"\nentry = \"src/hollow/main.oskl\"\n")
  step("package without src dir" "${root}/needs_hollow" ${command} build)
  file(MAKE_DIRECTORY "${root}/hollow/src")
  file(WRITE "${root}/hollow/src/hollow" "x")
  step("package src is a file" "${root}/needs_hollow" ${command} build)

  file(MAKE_DIRECTORY "${root}/missing_dep/src/missing_dep")
  file(WRITE "${root}/missing_dep/oskel.toml"
       "[package]\nname = \"missing_dep\"\nversion = \"0.1.0\"\nentry = \"src/missing_dep/main.oskl\"\n\n[dependencies]\nnowhere = { path = \"../nowhere\" }\n")
  file(WRITE "${root}/missing_dep/src/missing_dep/main.oskl" "")
  step("missing dependency" "${root}/missing_dep" ${command} build)

  file(MAKE_DIRECTORY "${root}/alt_name/src/alt_name")
  file(WRITE "${root}/alt_name/oskel.toml"
       "[package]\nname = \"alt_name\"\nversion = \"0.1.0\"\nentry = \"src/alt_name/main.oskl\"\n")
  file(WRITE "${root}/alt_name/src/alt_name/main.oskl" "")
  file(MAKE_DIRECTORY "${root}/mismatch/src/mismatch")
  file(WRITE "${root}/mismatch/oskel.toml"
       "[package]\nname = \"mismatch\"\nversion = \"0.1.0\"\nentry = \"src/mismatch/main.oskl\"\n\n[dependencies]\nalt = { path = \"../alt_name\" }\n")
  file(WRITE "${root}/mismatch/src/mismatch/main.oskl" "")
  step("dependency name mismatch" "${root}/mismatch" ${command} build)

  file(MAKE_DIRECTORY "${root}/version_ok/src/version_ok")
  file(WRITE "${root}/version_ok/oskel.toml"
       "[package]\nname = \"version_ok\"\nversion = \"0.1.0\"\nentry = \"src/version_ok/main.oskl\"\n\n[dependencies]\nutil = { path = \"../util\", version = \"0.2.0\" }\n")
  file(WRITE "${root}/version_ok/src/version_ok/main.oskl" "")
  step("dependency version match" "${root}/version_ok" ${command} build)

  file(MAKE_DIRECTORY "${root}/version_bad/src/version_bad")
  file(WRITE "${root}/version_bad/oskel.toml"
       "[package]\nname = \"version_bad\"\nversion = \"0.1.0\"\nentry = \"src/version_bad/main.oskl\"\n\n[dependencies]\nutil = { path = \"../util\", version = \"9.9.9\" }\n")
  file(WRITE "${root}/version_bad/src/version_bad/main.oskl" "")
  step("dependency version mismatch" "${root}/version_bad" ${command} build)

  file(MAKE_DIRECTORY "${root}/bad_name/src/bad_name")
  file(WRITE "${root}/bad_name/oskel.toml"
       "[package]\nname = \"bad-name\"\nversion = \"0.1.0\"\nentry = \"src/bad_name/main.oskl\"\n")
  step("invalid package name" "${root}/bad_name" ${command} tree)

  file(MAKE_DIRECTORY "${root}/default_entry/src/default_entry")
  file(WRITE "${root}/default_entry/oskel.toml"
       "[package]\nname = \"default_entry\"\nversion = \"0.1.0\"\n")
  file(WRITE "${root}/default_entry/src/default_entry/main.oskl" "")
  step("default entry" "${root}/default_entry" ${command} build)

  file(MAKE_DIRECTORY "${root}/empty_entry/src/empty_entry")
  file(WRITE "${root}/empty_entry/oskel.toml"
       "[package]\nname = \"empty_entry\"\nversion = \"0.1.0\"\nentry = \"\"\n")
  step("empty entry" "${root}/empty_entry" ${command} tree)

  file(MAKE_DIRECTORY "${root}/bad_dep_name/src/bad_dep_name")
  file(WRITE "${root}/bad_dep_name/oskel.toml"
       "[package]\nname = \"bad_dep_name\"\nversion = \"0.1.0\"\nentry = \"src/bad_dep_name/main.oskl\"\n\n[dependencies]\nbad-name = \"0.1\"\n")
  file(WRITE "${root}/bad_dep_name/src/bad_dep_name/main.oskl" "")
  step("invalid dependency name" "${root}/bad_dep_name" ${command} build)

  file(MAKE_DIRECTORY "${root}/no_section")
  file(WRITE "${root}/no_section/oskel.toml" "[dependencies]\n")
  step("missing package section" "${root}/no_section" ${command} tree)

  file(MAKE_DIRECTORY "${root}/bad_authors/src/bad_authors")
  file(WRITE "${root}/bad_authors/oskel.toml"
       "[package]\nname = \"bad_authors\"\nversion = \"0.1.0\"\nentry = \"src/bad_authors/main.oskl\"\nauthors = \"Ada\"\n")
  file(WRITE "${root}/bad_authors/src/bad_authors/main.oskl" "")
  step("invalid authors" "${root}/bad_authors" ${command} tree)

  # The project's own suite, run by the binary under test: `oskelp` testing
  # `oskelp`.
  file(COPY "${PROJECT_DIR}/" DESTINATION "${root}/oskelp-project"
       PATTERN "target" EXCLUDE PATTERN ".oskel" EXCLUDE)
  step("self test" "${root}/oskelp-project" ${command} test)
  set(${out} "${record}" PARENT_SCOPE)
endfunction()

replay("${WORK_DIR}/reference" reference_log ${OSKELP_EXE})
replay("${WORK_DIR}/oskel" oskel_log ${OSKELP_OSKL_COMMAND})

if(NOT reference_log STREQUAL oskel_log)
  string(REPLACE ";" " " shown_command "${OSKELP_OSKL_COMMAND}")
  message(FATAL_ERROR
    "the two oskelp binaries disagree (Oskel side: ${shown_command})\n"
    "--- reference ---\n${reference_log}\n--- oskel ---\n${oskel_log}")
endif()

# The files each side wrote must match too: the manifest edits, the lockfile,
# the materialised dependencies, the published registry and the skeleton.
function(collect_files root out)
  file(GLOB_RECURSE entries RELATIVE "${root}" "${root}/*")
  set(lines "")
  foreach(entry IN LISTS entries)
    if(entry MATCHES "(^|/)target/" OR
       entry MATCHES "(^|/)\\.oskel/deps/.*\\.(o|obj|exe)$")
      continue()
    endif()
    if(IS_DIRECTORY "${root}/${entry}")
      string(APPEND lines "d ${entry}\n")
    else()
      file(READ "${root}/${entry}" content)
      string(APPEND lines "f ${entry}\n${content}\n")
    endif()
  endforeach()
  set(${out} "${lines}" PARENT_SCOPE)
endfunction()

collect_files("${WORK_DIR}/reference" reference_files)
collect_files("${WORK_DIR}/oskel" oskel_files)
if(NOT reference_files STREQUAL oskel_files)
  message(FATAL_ERROR "the two oskelp binaries left different files in ${WORK_DIR}")
endif()

message(STATUS "oskelp parity: the Oskel implementation matches the reference")
