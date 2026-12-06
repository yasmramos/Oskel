# End-to-end test for the `examples/baremetal-hello` project.
#
# Copies the project to a scratch directory, checks and tests it through
# `oskelp`, builds the multiboot image, and boots it under QEMU when the
# emulator is available. QEMU maps a guest exit code N to (N << 1) | 1, so a
# successful kernel leaves QEMU with status 1.
#
# Registered by CMakeLists.txt. Expects:
#   -DOSKELP_EXE=<path to the oskelp executable>
#   -DOSKEL_EXE=<path to the oskel executable>
#   -DOSKELC_EXE=<path to the oskelc executable>
#   -DEXAMPLE_DIR=<path to examples/baremetal-hello>
#   -DWORK_DIR=<scratch directory>

if(NOT DEFINED OSKELP_EXE OR NOT DEFINED OSKEL_EXE OR NOT DEFINED OSKELC_EXE
   OR NOT DEFINED EXAMPLE_DIR OR NOT DEFINED WORK_DIR)
  message(FATAL_ERROR
    "run_example_baremetal.cmake requires OSKELP_EXE, OSKEL_EXE, OSKELC_EXE, "
    "EXAMPLE_DIR and WORK_DIR")
endif()

if(NOT EXISTS "${OSKELP_EXE}")
  message(FATAL_ERROR "oskelp executable not found: ${OSKELP_EXE}")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
file(COPY "${EXAMPLE_DIR}" DESTINATION "${WORK_DIR}"
  PATTERN "target" EXCLUDE
  PATTERN ".oskel" EXCLUDE)
set(project "${WORK_DIR}/baremetal-hello")

set(ENV{OSKEL} "${OSKEL_EXE}")
set(ENV{OSKELC} "${OSKELC_EXE}")

macro(run_oskelp)
  execute_process(
    COMMAND "${OSKELP_EXE}" ${ARGN}
    WORKING_DIRECTORY "${project}"
    RESULT_VARIABLE run_exit
    OUTPUT_VARIABLE run_out
    ERROR_VARIABLE run_err)
endmacro()

macro(require_success label)
  if(NOT run_exit EQUAL 0)
    message(FATAL_ERROR
      "${label} failed (exit ${run_exit})\n"
      "--- stdout ---\n${run_out}\n--- stderr ---\n${run_err}")
  endif()
endmacro()

function(require_contains label haystack needle)
  string(FIND "${haystack}" "${needle}" position)
  if(position EQUAL -1)
    message(FATAL_ERROR "${label}: expected '${needle}' in:\n${haystack}")
  endif()
endfunction()

run_oskelp(check)
require_success("oskelp check")
require_contains("oskelp check" "${run_out}" "checked src/baremetal_hello/main.oskl")

run_oskelp(test)
require_success("oskelp test")
require_contains("oskelp test" "${run_out}" "test result: ok. 1 passed")

run_oskelp(build --target x86_64-freestanding-sysv)
require_success("oskelp build --target x86_64-freestanding-sysv")

set(kernel "${project}/target/baremetal_hello")
if(NOT EXISTS "${kernel}")
  message(FATAL_ERROR "oskelp build did not write target/baremetal_hello")
endif()
file(READ "${kernel}" elf_magic HEX LIMIT 4)
if(NOT elf_magic STREQUAL "7f454c46")
  message(FATAL_ERROR "target/baremetal_hello is not an ELF image (${elf_magic})")
endif()

find_program(QEMU_EXECUTABLE qemu-system-x86_64)
if(QEMU_EXECUTABLE AND NOT WIN32)
  set(serial "${WORK_DIR}/baremetal.serial")
  file(REMOVE "${serial}")
  execute_process(
    COMMAND "${QEMU_EXECUTABLE}"
      -kernel "${kernel}"
      -serial "file:${serial}"
      -display none
      -no-reboot
      -device isa-debug-exit,iobase=0x501,iosize=0x04
    RESULT_VARIABLE qemu_exit
    OUTPUT_VARIABLE qemu_out
    ERROR_VARIABLE qemu_err
    TIMEOUT 60)
  if(NOT qemu_exit EQUAL 1)
    message(FATAL_ERROR
      "the kernel did not exit cleanly (QEMU status ${qemu_exit})\n"
      "--- stdout ---\n${qemu_out}\n--- stderr ---\n${qemu_err}")
  endif()
  if(NOT EXISTS "${serial}")
    message(FATAL_ERROR "QEMU did not write the serial output")
  endif()
  file(READ "${serial}" serial_out)
  require_contains("boot" "${serial_out}" "Oskel bare metal")
  require_contains("boot" "${serial_out}" "platform : freestanding / x86_64")
  require_contains("boot" "${serial_out}" "PIT IRQ0 : clock() advanced")
  require_contains("boot" "${serial_out}" "sum      : 500000500000")
  require_contains("boot" "${serial_out}" "halt")
else()
  message(STATUS "qemu-system-x86_64 not found; boot check skipped")
endif()
