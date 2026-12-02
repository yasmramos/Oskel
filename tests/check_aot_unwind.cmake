# The Windows AOT image carries a `.pdata`/`.xdata` for the chunk, its
# functions, the `main` wrapper and every runtime helper that uses the shared
# `prologue`/`epilogue`. A program with one function still records far more
# than its source functions, so a shrunken directory means the runtime helpers
# stopped being recorded.
if(NOT OSKEL_EXE)
  message(FATAL_ERROR "OSKEL_EXE not set")
endif()
file(WRITE "aot_unwind.oskl" "fn f(x: int): int {\n  return x;\n}\nprint(f(1));\n")
execute_process(
  COMMAND "${OSKEL_EXE}" build --target x86_64-windows-win64
          -o "aot_unwind.exe" "aot_unwind.oskl"
  RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "oskel build failed (${rc}): ${err}")
endif()
file(READ "aot_unwind.exe" ALL HEX)
# PE32+ optional header at 0x58; the exception directory (index 3) size at
# 0x58 + 112 + 24 + 4, little endian.
math(EXPR off "2 * (0x58 + 112 + 24 + 4)")
string(SUBSTRING "${ALL}" ${off} 8 size_hex)
string(SUBSTRING "${size_hex}" 6 2 b3)
string(SUBSTRING "${size_hex}" 4 2 b2)
string(SUBSTRING "${size_hex}" 2 2 b1)
string(SUBSTRING "${size_hex}" 0 2 b0)
math(EXPR size "0x${b3}${b2}${b1}${b0}" OUTPUT_FORMAT DECIMAL)
if(size LESS 1200)
  message(FATAL_ERROR
    "the AOT image records only ${size} bytes of exception data; the runtime helpers are missing")
endif()
message(STATUS "AOT exception data: ${size} bytes")
