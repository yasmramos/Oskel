# End-to-end test for the native page engine behind `std.ui.webview.WebView`.
#
# `tests/native_build_webview_window.oskl` opens a real window, embeds one inline
# document through `std.internal.webview` and pumps frames, so this harness is
# the only place the toolkit-facing half of the bridge runs: WebKitGTK on Linux,
# WebView2 on Windows, WKWebView on macOS. It asserts
#
#   1. `oskel build --mode hosted` links the bridge beside SDL3 and exits 0,
#   2. the VM and the hosted binary print the same facts -- both run on this
#      machine, so both see the same toolkit,
#   3. the run ends with no view left, which is what says the toolkit window was
#      torn down instead of leaking,
#   4. on Linux, the binary is linked against SDL3 and the bridge, which is what
#      lets the linker resolve the symbols at all.
#
# A machine that cannot open a window prints `video 0`/`window 0`, and one whose
# toolkit is missing prints `engine false`; both are the same shape the VM produces,
# so the parity assertion still holds and a runner without a display is not a
# failure. Under ASan the fixture is excluded (`asan-slow`): it starts a browser
# engine as a child process, which the sanitizer cannot see into anyway.
#
# Expects:
#   -DOSKEL_EXE=<path to the oskel executable>
#   -DOSKEL_SCRIPT=<the .oskl file to build>
#   -DOSKEL_TEST_NAME=<the CTest name, used for a unique output path>
#   -DCXX_COMPILER=<the compiler for the hosted link, optional>
#   -DSDL3_LIBRARY_DIR=<directory holding SDL3's link input, optional>

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKEL_SCRIPT OR NOT DEFINED OSKEL_TEST_NAME)
  message(FATAL_ERROR
    "build_hosted_webview.cmake requires OSKEL_EXE, OSKEL_SCRIPT and OSKEL_TEST_NAME")
endif()

# The bridge names each COM step on stderr when this is set. The harness prints
# stderr only when a run fails, so a toolkit that faults mid-attach reports the
# last step it reached instead of a bare "Access violation"; a passing run is
# unaffected because the trace is discarded with the rest of stderr.
set(ENV{OSKEL_WEBVIEW_TRACE} "1")

if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows")
  set(exe_suffix ".exe")
  set(empty_input "NUL")
else()
  set(exe_suffix "")
  set(empty_input "/dev/null")
endif()
set(out "${CMAKE_CURRENT_BINARY_DIR}/${OSKEL_TEST_NAME}${exe_suffix}")
file(REMOVE "${out}")

if(CXX_COMPILER)
  set(OSKEL_CC "${CXX_COMPILER}")
endif()
include("${CMAKE_CURRENT_LIST_DIR}/hosted_cc.cmake")
oskel_prepare_hosted_cc()

set(sdl3_link_args "")
if(SDL3_LIBRARY_DIR)
  set(sdl3_link_args -L "${SDL3_LIBRARY_DIR}")
endif()

execute_process(
  COMMAND "${OSKEL_EXE}" build "${OSKEL_SCRIPT}" --mode hosted --link-lib SDL3
          ${sdl3_link_args} -o "${out}"
  RESULT_VARIABLE build_exit
  OUTPUT_VARIABLE build_stdout
  ERROR_VARIABLE build_stderr
)
if(NOT build_exit EQUAL 0)
  message(FATAL_ERROR
    "oskel build --mode hosted exited ${build_exit}\n"
    "--- stdout ---\n${build_stdout}\n--- stderr ---\n${build_stderr}")
endif()
if(NOT EXISTS "${out}")
  message(FATAL_ERROR "oskel build --mode hosted did not create '${out}'")
endif()

# No `SDL_VIDEODRIVER=dummy` here: the fixture's whole point is the native window
# behind the driver, and a dummy driver has none. A Linux runner has no display,
# so the harness starts one when the environment has none -- otherwise the Linux
# job would exercise the toolkit load and skip the window, which is the half this
# test exists for. Both engines run on the same server so they see one machine,
# and the server is started directly (`Xvfb`) rather than through `xvfb-run`,
# which needs `xauth`; without one the run still passes, it just reports
# `video 0` and proves only the toolkit load.
set(display_prefix "")
set(xvfb_pid "")
set(xvfb_display "")
if(NOT DEFINED ENVIRONMENT{DISPLAY} AND CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
  find_program(XVFB_EXE Xvfb)
  if(XVFB_EXE)
    foreach(number RANGE 97 107)
      if(NOT EXISTS "/tmp/.X11-unix/X${number}")
        set(xvfb_display ":${number}")
        break()
      endif()
    endforeach()
  endif()
  if(xvfb_display)
    execute_process(
      COMMAND /bin/sh -c "${XVFB_EXE} ${xvfb_display} -screen 0 1024x768x24 >/dev/null 2>&1 & echo $!"
      OUTPUT_VARIABLE xvfb_pid
      OUTPUT_STRIP_TRAILING_WHITESPACE)
    foreach(attempt RANGE 1 50)
      if(EXISTS "/tmp/.X11-unix/X${xvfb_display}")
        break()
      endif()
      execute_process(COMMAND ${CMAKE_COMMAND} -E sleep 0.1)
    endforeach()
    set(display_prefix "${CMAKE_COMMAND}" -E env "DISPLAY=${xvfb_display}")
  else()
    message(STATUS
      "${OSKEL_TEST_NAME}: no $DISPLAY and no Xvfb, the window half is skipped")
  endif()
endif()

execute_process(
  COMMAND ${display_prefix} "${OSKEL_EXE}" "${OSKEL_SCRIPT}"
  INPUT_FILE "${empty_input}"
  RESULT_VARIABLE vm_exit
  OUTPUT_VARIABLE vm_stdout
  ERROR_VARIABLE vm_stderr
)
if(NOT vm_exit EQUAL 0)
  message(FATAL_ERROR
    "the VM failed to run the fixture (exit ${vm_exit})\n"
    "--- stderr ---\n${vm_stderr}")
endif()

execute_process(
  COMMAND ${display_prefix} "${out}"
  INPUT_FILE "${empty_input}"
  RESULT_VARIABLE run_exit
  OUTPUT_VARIABLE run_stdout
  ERROR_VARIABLE run_stderr
)
if(NOT run_exit EQUAL 0)
  message(FATAL_ERROR
    "the hosted binary exited ${run_exit}\n"
    "--- stdout ---\n${run_stdout}\n--- stderr ---\n${run_stderr}")
endif()
if(NOT run_stdout STREQUAL vm_stdout)
  message(FATAL_ERROR
    "the hosted binary disagrees with the VM\n"
    "--- vm ---\n${vm_stdout}\n--- binary ---\n${run_stdout}")
endif()

# Whatever the machine could do, the engine must have ended with no view: a
# crashed toolkit process or a leaked window shows up here rather than as a
# mystery in a later run.
if(NOT run_stdout MATCHES "views-closed 0")
  message(FATAL_ERROR
    "the engine did not end with every view retired\n--- output ---\n${run_stdout}")
endif()

# The hosted image depends on SDL3 and on the bridge; on Linux `ldd` is what
# names both, on macOS `otool -L`. Windows has no equivalent command on the
# runner, so the successful run above is the check there.
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
  execute_process(
    COMMAND ldd "${out}"
    RESULT_VARIABLE ldd_exit
    OUTPUT_VARIABLE ldd_out
    ERROR_VARIABLE ldd_err
  )
  set(ldd_text "${ldd_out}${ldd_err}")
  if(NOT ldd_text MATCHES "SDL3")
    message(FATAL_ERROR "the hosted binary is not linked against SDL3:\n${ldd_text}")
  endif()
  if(NOT ldd_text MATCHES "oskel_webview")
    message(FATAL_ERROR "the hosted binary is not linked against the page engine:\n${ldd_text}")
  endif()
elseif(APPLE)
  execute_process(
    COMMAND otool -L "${out}"
    RESULT_VARIABLE otool_exit
    OUTPUT_VARIABLE otool_out
    ERROR_VARIABLE otool_err
  )
  set(otool_text "${otool_out}${otool_err}")
  if(NOT otool_text MATCHES "SDL3")
    message(FATAL_ERROR "the hosted binary is not linked against SDL3:\n${otool_text}")
  endif()
  if(NOT otool_text MATCHES "oskel_webview")
    message(FATAL_ERROR "the hosted binary is not linked against the page engine:\n${otool_text}")
  endif()
endif()

# A green run used to say nothing about whether a page was actually embedded:
# a machine without the toolkit prints `engine false` and the parity assertion still
# holds, so the job that installs WebKitGTK, the WebView2 runtime or WKWebView
# was proving only that the bridge loads. `OSKEL_REQUIRE_WEBVIEW_ENGINE` is that
# job stating its contract, in the shape `OSKEL_REQUIRE_QEMU` already uses: with
# it set, "this machine cannot embed" is a failure instead of a skip.
set(expect_engine FALSE)
if(DEFINED OSKEL_WEBVIEW_EXPECT_ENGINE AND OSKEL_WEBVIEW_EXPECT_ENGINE)
  set(expect_engine TRUE)
endif()
if(DEFINED ENV{OSKEL_REQUIRE_WEBVIEW_ENGINE} AND
   NOT "$ENV{OSKEL_REQUIRE_WEBVIEW_ENGINE}" STREQUAL "")
  set(expect_engine TRUE)
endif()
if(expect_engine)
  if(NOT vm_stdout MATCHES "engine true")
    message(FATAL_ERROR
      "OSKEL_REQUIRE_WEBVIEW_ENGINE is set, but the VM found no page engine\n"
      "--- stdout ---\n${vm_stdout}\n--- stderr ---\n${vm_stderr}")
  endif()
  if(NOT run_stdout MATCHES "engine true")
    message(FATAL_ERROR
      "OSKEL_REQUIRE_WEBVIEW_ENGINE is set, but the hosted binary found no page engine\n"
      "--- stdout ---\n${run_stdout}\n--- stderr ---\n${run_stderr}")
  endif()
  # The sandbox probe is part of the contract, not a debug line: a run that does
  # not report it cannot say whether the confinement it asked for is the one the
  # toolkit gave it.
  if(NOT run_stdout MATCHES "sandbox-gaps ")
    message(FATAL_ERROR
      "the fixture did not report the sandbox guarantees\n--- stdout ---\n${run_stdout}")
  endif()
endif()

message(STATUS "${OSKEL_TEST_NAME}: ok\n${run_stdout}")

if(xvfb_pid)
  execute_process(COMMAND kill "${xvfb_pid}" OUTPUT_QUIET ERROR_QUIET)
endif()
