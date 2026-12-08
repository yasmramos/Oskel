# Cross-target build test: one host emits every AOT container.
#
# The AOT backend and the own linker are host-independent: the same source
# builds a Linux ELF, a Windows PE, a macOS Mach-O and a WebAssembly module
# from one machine, with no C compiler, SDK or target sysroot. This test is the
# guard for that property and for the short `--target` aliases.
#
# Expects -DOSKEL_EXE, -DOSKEL_SCRIPT and -DOSKEL_TEST_NAME.

if(NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKEL_SCRIPT OR NOT DEFINED OSKEL_TEST_NAME)
  message(FATAL_ERROR
    "cross_targets.cmake requires OSKEL_EXE, OSKEL_SCRIPT and OSKEL_TEST_NAME")
endif()

set(work "${CMAKE_CURRENT_BINARY_DIR}/${OSKEL_TEST_NAME}")
file(REMOVE_RECURSE "${work}")
file(MAKE_DIRECTORY "${work}")

function(cross_build target output)
  execute_process(
    COMMAND "${OSKEL_EXE}" build --target "${target}" ${ARGN} "${OSKEL_SCRIPT}" -o "${output}"
    RESULT_VARIABLE exit_code
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr)
  if(NOT exit_code EQUAL 0)
    message(FATAL_ERROR
      "oskel build --target ${target} exited ${exit_code}\n"
      "--- stdout ---\n${stdout}\n--- stderr ---\n${stderr}")
  endif()
  if(NOT EXISTS "${output}")
    message(FATAL_ERROR "oskel build --target ${target} did not create '${output}'")
  endif()
endfunction()

function(expect_magic file expected length label)
  file(READ "${file}" head HEX LIMIT ${length})
  if(NOT head STREQUAL expected)
    message(FATAL_ERROR "${label}: '${file}' starts with ${head}, expected ${expected}")
  endif()
endfunction()

function(expect_identical first second label)
  execute_process(
    COMMAND "${CMAKE_COMMAND}" -E compare_files "${first}" "${second}"
    RESULT_VARIABLE exit_code)
  if(NOT exit_code EQUAL 0)
    message(FATAL_ERROR "${label}: '${first}' and '${second}' differ")
  endif()
endfunction()

# The VM's output is the reference for the image the host can run.
execute_process(
  COMMAND "${OSKEL_EXE}" "${OSKEL_SCRIPT}"
  RESULT_VARIABLE vm_exit
  OUTPUT_VARIABLE vm_stdout
  ERROR_VARIABLE vm_stderr)
if(NOT vm_exit EQUAL 0)
  message(FATAL_ERROR "the VM failed to run the fixture (exit ${vm_exit})\n${vm_stderr}")
endif()

# --- Linux ---------------------------------------------------------------
set(linux_out "${work}/app-linux-x64")
cross_build("x86_64-linux-sysv" "${linux_out}" --mode freestanding)
cross_build("linux-x64" "${work}/app-linux-alias" --mode freestanding)
expect_magic("${linux_out}" "7f454c46" 4 "Linux ELF")
expect_identical("${linux_out}" "${work}/app-linux-alias" "the linux-x64 alias")
cross_build("x86_64-linux-sysv" "${work}/app-linux-repeat" --mode freestanding)
expect_identical("${linux_out}" "${work}/app-linux-repeat" "a repeated Linux build")

# --- Windows -------------------------------------------------------------
set(win_out "${work}/app-windows-x64.exe")
cross_build("x86_64-windows-win64" "${win_out}" --mode freestanding)
cross_build("windows-x64" "${work}/app-windows-alias.exe" --mode freestanding)
expect_magic("${win_out}" "4d5a" 2 "Windows PE")
expect_identical("${win_out}" "${work}/app-windows-alias.exe" "the windows-x64 alias")
cross_build("x86_64-windows-win64" "${work}/app-windows-repeat.exe" --mode freestanding)
expect_identical("${win_out}" "${work}/app-windows-repeat.exe" "a repeated Windows build")

# --- macOS ---------------------------------------------------------------
# macOS has no freestanding image: the own linker closes a hosted Mach-O
# against libSystem. It needs no macOS SDK, so a Linux or Windows host can
# emit it too.
set(mac_out "${work}/app-macos-x64")
cross_build("x86_64-macos-sysv" "${mac_out}" --mode hosted --linker own)
cross_build("macos-x64" "${work}/app-macos-alias" --mode hosted --linker own)
expect_magic("${mac_out}" "cffaedfe" 4 "macOS Mach-O")
expect_identical("${mac_out}" "${work}/app-macos-alias" "the macos-x64 alias")
cross_build("x86_64-macos-sysv" "${work}/app-macos-repeat" --mode hosted --linker own)
expect_identical("${mac_out}" "${work}/app-macos-repeat" "a repeated macOS build")

# --- WebAssembly ---------------------------------------------------------
set(wasm_out "${work}/app-wasm32.wasm")
cross_build("wasm32-freestanding-wasm" "${wasm_out}")
cross_build("wasm32" "${work}/app-wasm-alias.wasm")
expect_magic("${wasm_out}" "0061736d" 4 "WebAssembly")
expect_identical("${wasm_out}" "${work}/app-wasm-alias.wasm" "the wasm32 alias")
cross_build("wasm32-freestanding-wasm" "${work}/app-wasm-repeat.wasm")
expect_identical("${wasm_out}" "${work}/app-wasm-repeat.wasm" "a repeated WebAssembly build")

# --- The freestanding image is static ------------------------------------
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
  find_program(LDD_EXE ldd)
  if(LDD_EXE)
    execute_process(
      COMMAND "${LDD_EXE}" "${linux_out}"
      RESULT_VARIABLE ldd_exit
      OUTPUT_VARIABLE ldd_out
      ERROR_VARIABLE ldd_err)
    set(ldd_text "${ldd_out}${ldd_err}")
    if(NOT ldd_text MATCHES "not a dynamic executable|statically linked")
      message(FATAL_ERROR "the Linux image is dynamically linked:\n${ldd_text}")
    endif()
  endif()
endif()

# --- The host's own target runs and agrees with the VM --------------------
string(TOLOWER "${CMAKE_HOST_SYSTEM_PROCESSOR}" host_arch)
set(host_image "")
if(host_arch MATCHES "^(x86_64|amd64)$")
  if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
    set(host_image "${linux_out}")
  elseif(CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows")
    set(host_image "${win_out}")
  elseif(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    set(host_image "${mac_out}")
  endif()
endif()
if(NOT host_image STREQUAL "")
  execute_process(
    COMMAND "${host_image}"
    RESULT_VARIABLE run_exit
    OUTPUT_VARIABLE run_stdout
    ERROR_VARIABLE run_stderr)
  if(NOT run_exit EQUAL 0)
    message(FATAL_ERROR "the host image exited ${run_exit}\n${run_stderr}")
  endif()
  if(NOT run_stdout STREQUAL vm_stdout)
    message(FATAL_ERROR
      "the host image disagrees with the VM\n"
      "--- vm ---\n${vm_stdout}\n--- image ---\n${run_stdout}")
  endif()
endif()

# --- macOS freestanding is a clean refusal -------------------------------
set(reject_out "${work}/app-macos-freestanding")
execute_process(
  COMMAND "${OSKEL_EXE}" build --target macos-x64 --mode freestanding
          "${OSKEL_SCRIPT}" -o "${reject_out}"
  RESULT_VARIABLE reject_exit
  OUTPUT_VARIABLE reject_stdout
  ERROR_VARIABLE reject_stderr)
if(reject_exit EQUAL 0)
  message(FATAL_ERROR "a freestanding macOS build succeeded")
endif()
if(NOT reject_exit EQUAL 65)
  message(FATAL_ERROR
    "a freestanding macOS build exited ${reject_exit}, expected 65\n${reject_stderr}")
endif()
if(NOT reject_stderr MATCHES "no freestanding backend")
  message(FATAL_ERROR
    "the freestanding macOS refusal does not name the reason:\n${reject_stderr}")
endif()
if(EXISTS "${reject_out}")
  message(FATAL_ERROR "the rejected macOS build wrote '${reject_out}'")
endif()

message(STATUS "cross-target builds agree: linux-x64, windows-x64, macos-x64, wasm32")
