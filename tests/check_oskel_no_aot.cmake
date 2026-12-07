# Fails when the development engine carries the AOT backend.
#
# `oskel` is the VM: it runs a script, the REPL and a `.oskc` chunk. Producing
# an artifact is `oskelc`'s job, so `oskel build` starts the compiler as a child
# process and this binary must not link the bytecode-to-machine-code lowering,
# the object writers or the linkers.
#
# `CodeGen` is deliberately *not* on the list: the JIT and the FFI trampoline
# emit machine code at run time and share the assembler with the AOT backend.
# What must stay out is the lowering and the containers.
#
# The check is on the binary only. `liboskel_frontend.a` holds the AOT backend
# on purpose -- `oskelc` links it from there -- so the archive is not evidence
# either way; what matters is whether `oskel` pulled those objects in.
#
# Usage: cmake -DOSKEL_EXE=<path to oskel> -P tests/check_oskel_no_aot.cmake

if(NOT DEFINED OSKEL_EXE)
  message(FATAL_ERROR "check_oskel_no_aot.cmake requires OSKEL_EXE")
endif()
if(NOT EXISTS "${OSKEL_EXE}")
  message(FATAL_ERROR "'${OSKEL_EXE}' does not exist")
endif()

# `nm` and `grep` are POSIX tools; the Windows runner uses `dumpbin`, which the
# CI does not require. Skip there instead of failing for a missing tool.
find_program(OSKEL_NM NAMES nm llvm-nm)
if(NOT OSKEL_NM)
  message(STATUS "no nm found: skipping the oskel symbol check")
  return()
endif()

set(forbidden_symbols
  "lowerToX64"
  "lowerToWasm"
  "buildRelocatableObject"
  "emitFreestandingRuntime"
  "emitHostedRuntime"
  "linkHostedExecutable"
  "linkWindowsExecutable"
  "linkRelocatable"
  "runBuildCommand"
)

execute_process(
  COMMAND "${OSKEL_NM}" -C "${OSKEL_EXE}"
  RESULT_VARIABLE nm_exit
  OUTPUT_VARIABLE symbols
  ERROR_VARIABLE nm_error
)
if(NOT nm_exit EQUAL 0)
  message(FATAL_ERROR "'${OSKEL_NM}' failed on '${OSKEL_EXE}': ${nm_error}")
endif()

set(found "")
foreach(symbol IN LISTS forbidden_symbols)
  if(symbols MATCHES "(^|\\n)[^\\n]*${symbol}")
    string(APPEND found "  ${symbol}\n")
  endif()
endforeach()

if(found)
  message(FATAL_ERROR
    "'oskel' carries the AOT backend; the development engine must not:\n${found}"
    "The build lives in 'oskelc': keep the artifact path in cli_emit.cpp and "
    "reach it through runCompiler(), never by calling runBuildCommand().")
endif()
message(STATUS "'oskel' carries no AOT backend")
