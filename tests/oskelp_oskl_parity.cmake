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

  # The command line beyond the unknown options above: a valued option with no
  # value, a positional argument a command does not take, a second name or
  # filter, the `--` separator (an unknown option to the hand-written commands,
  # an unexpected argument to the project ones, forwarded by `run`), and the
  # two commands whose reference words a stray option differently.
  step("new no directory" "${root}" ${command} new)
  step("new two directories" "${root}" ${command} new one two)
  step("new separator" "${root}" ${command} new -- x)
  step("build positional" "${root}/app2" ${command} build extra)
  step("build separator" "${root}/app2" ${command} build -- x)
  step("build missing value" "${root}/app2" ${command} build --target)
  step("run separator" "${root}/app2" ${command} run -- --help)
  step("run short option" "${root}/app2" ${command} run -x)
  step("check native" "${root}/app2" ${command} check --native)
  step("tree native" "${root}/app2" ${command} tree --native)
  step("test two filters" "${root}/app2" ${command} test one two)
  step("bench two filters" "${root}/app2" ${command} bench one two)
  step("yank no name" "${root}" ${command} yank)
  step("yank no version" "${root}" ${command} yank util)
  step("yank two names" "${root}" ${command} yank util other --version 0.1.0)
  step("update two names" "${root}/app2" ${command} update one two)
  step("publish positional" "${root}/app2" ${command} publish extra)
  step("outdated short option" "${root}/app2" ${command} outdated -x)
  step("clean positional" "${root}/app2" ${command} clean extra)
  step("metadata iterations" "${root}/app2" ${command} metadata --iterations 2)
  step("unknown command" "${root}" ${command} nope)
  # `-h`/`--help` is the whole command: it prints the help and stops, so it is
  # compared for every command that takes it.
  foreach(help_command new init add remove publish yank update outdated
                       build run check test bench metadata tree clean)
    step("help ${help_command}" "${root}/app2" ${command} ${help_command} --help)
  endforeach()

  # The manifest warnings the reference prints and the loader ignored: an
  # unknown `[package]` key, an unknown dependency key and an unknown section.
  file(WRITE "${root}/app2/oskel.toml"
       "[package]\nname = \"app2\"\nversion = \"0.1.0\"\nentry = \"src/app2/main.oskl\"\nauthors = [\"A <a@b.c>\"]\nfoo = \"bar\"\n\n[dependencies]\nutil = { path = \"../util\", extra = 1 }\n\n[extra]\nthing = 1\n")
  step("warnings metadata" "${root}/app2" ${command} metadata)
  step("warnings tree" "${root}/app2" ${command} tree)
  step("warnings build" "${root}/app2" ${command} build)

  # The dependency shapes: a table is a path dependency and `path` is required,
  # its `version` is a full semver pin, the key is the package's identity, and
  # anything that is neither a string nor a table is rejected.
  file(WRITE "${root}/app2/oskel.toml"
       "[package]\nname = \"app2\"\nversion = \"0.1.0\"\nentry = \"src/app2/main.oskl\"\n\n[dependencies]\nutil = { version = \"^0.2\" }\n")
  step("dependency needs path" "${root}/app2" ${command} build)
  file(WRITE "${root}/app2/oskel.toml"
       "[package]\nname = \"app2\"\nversion = \"0.1.0\"\nentry = \"src/app2/main.oskl\"\n\n[dependencies]\nutil = { path = \"../util\", version = \"^0.1\" }\n")
  step("dependency version requirement" "${root}/app2" ${command} build)
  file(WRITE "${root}/app2/oskel.toml"
       "[package]\nname = \"app2\"\nversion = \"0.1.0\"\nentry = \"src/app2/main.oskl\"\n\n[dependencies]\nutil = { path = \"../util\", version = \"9.9.9\" }\n")
  step("dependency version mismatch" "${root}/app2" ${command} build)
  step("new other" "${root}" ${command} new other --name other --vcs none)
  file(WRITE "${root}/app2/oskel.toml"
       "[package]\nname = \"app2\"\nversion = \"0.1.0\"\nentry = \"src/app2/main.oskl\"\n\n[dependencies]\nutil = { path = \"../other\" }\n")
  step("dependency name mismatch" "${root}/app2" ${command} build)
  file(WRITE "${root}/app2/oskel.toml"
       "[package]\nname = \"app2\"\nversion = \"0.1.0\"\nentry = \"src/app2/main.oskl\"\n\n[dependencies]\nutil = 1\n")
  step("dependency not a table" "${root}/app2" ${command} build)

  # `authors` is the one key the reference validates.
  file(WRITE "${root}/app2/oskel.toml"
       "[package]\nname = \"app2\"\nversion = \"0.1.0\"\nentry = \"src/app2/main.oskl\"\nauthors = \"solo\"\n")
  step("authors not an array" "${root}/app2" ${command} build)
  file(WRITE "${root}/app2/oskel.toml"
       "[package]\nname = \"app2\"\nversion = \"0.1.0\"\nentry = \"src/app2/main.oskl\"\n\n[dependencies]\nutil = \"^0.2\"\n")

  # A dependency whose modules are not under `src/<name>/`: the reference
  # reports the directory it cannot read and exits 1, not 66.
  file(RENAME "${root}/util/src/util" "${root}/util/src/util.moved")
  step("missing package dir" "${root}/app2" ${command} build)
  file(RENAME "${root}/util/src/util.moved" "${root}/util/src/util")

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
