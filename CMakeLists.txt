# The generator (Ninja) is a configure-time choice, so it is pinned in
# CMakePresets.json (`cmake --preset ninja`) and never selected here: CMake has
# already picked one before it reads this file.

cmake_minimum_required(VERSION 3.15)

project(oskel VERSION 0.7.0 LANGUAGES CXX)

# `std.thread` uses std::thread in the development VM. CMake adds -pthread where
# the platform needs it; the AOT images do not link this target.
find_package(Threads REQUIRED)

# `include/version.h` is the version the binary prints; CMake's project version
# names the packages and the release tag. They must agree, so the configure step
# fails loudly when they drift instead of shipping a binary whose `--version`
# disagrees with its own package name. The direct build scripts (build.sh,
# build.bat) read only the header, so the header is the value that must match.
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/include/version.h" _oskel_version_line
  REGEX "#define[ \t]+OSKEL_VERSION[ \t]+\"")
string(REGEX MATCH "\"([0-9]+\\.[0-9]+\\.[0-9]+)\"" _oskel_version_match "${_oskel_version_line}")
set(OSKEL_HEADER_VERSION "${CMAKE_MATCH_1}")
if(NOT OSKEL_HEADER_VERSION STREQUAL PROJECT_VERSION)
  message(FATAL_ERROR
    "version drift: include/version.h says '${OSKEL_HEADER_VERSION}' but "
    "CMakeLists.txt says '${PROJECT_VERSION}'; update both to the same value")
endif()

# The Oskel `oskelp` prints its own VERSION constant, so it must follow the
# header the C++ binaries print.
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/tools/oskelp/src/oskelp/main.oskl"
  _oskelp_version_line REGEX "const VERSION =")
string(REGEX MATCH "\"([0-9]+\\.[0-9]+\\.[0-9]+)\"" _oskelp_version_match
  "${_oskelp_version_line}")
set(OSKELP_OSKL_VERSION "${CMAKE_MATCH_1}")
if(NOT OSKELP_OSKL_VERSION STREQUAL PROJECT_VERSION)
  message(FATAL_ERROR
    "version drift: tools/oskelp/src/oskelp/main.oskl says "
    "'${OSKELP_OSKL_VERSION}' but CMakeLists.txt says '${PROJECT_VERSION}'; "
    "update both to the same value")
endif()

file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/tools/oskeldoc/src/oskeldoc/main.oskl"
  _oskeldoc_version_line REGEX "const VERSION =")
string(REGEX MATCH "\"([0-9]+\\.[0-9]+\\.[0-9]+)\"" _oskeldoc_version_match
  "${_oskeldoc_version_line}")
set(OSKELDOC_OSKL_VERSION "${CMAKE_MATCH_1}")
if(NOT OSKELDOC_OSKL_VERSION STREQUAL PROJECT_VERSION)
  message(FATAL_ERROR
    "version drift: tools/oskeldoc/src/oskeldoc/main.oskl says "
    "'${OSKELDOC_OSKL_VERSION}' but CMakeLists.txt says '${PROJECT_VERSION}'; "
    "update both to the same value")
endif()

set(CMAKE_CXX_STANDARD 17)

# The hosted link is a C link, but this project enables only CXX. The Visual
# Studio generator used by the artifacts workflow does not populate
# CMAKE_C_COMPILER, so the C++ driver is the fallback; it links the C runtime
# just the same. The Windows test helper needs a real path to derive
# `vcvarsall.bat`, which is why an empty value is not good enough there.
if(CMAKE_C_COMPILER)
  set(OSKEL_HOSTED_CC "${CMAKE_C_COMPILER}")
else()
  set(OSKEL_HOSTED_CC "${CMAKE_CXX_COMPILER}")
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The project enables only CXX, so `CMAKE_C_COMPILER` is empty unless the caller
# sets it. The hosted link drives a C toolchain; the C++ compiler links the same
# object and is always identified, so fall back to it when no C compiler was
# requested. Passing a bare `cl` here would leave the test without the MSVC
# environment and fail with "'cl' is not recognized".
if(CMAKE_C_COMPILER)
  set(OSKEL_HOSTED_CC "${CMAKE_C_COMPILER}")
else()
  set(OSKEL_HOSTED_CC "${CMAKE_CXX_COMPILER}")
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

if(MSVC)
  # `/bigobj` is required by `src/runtime/ffi.cpp`: the typed `dispatch`
  # instantiates one function per 3^N class sequence, and at the
  # eight-eightbyte bound MSVC's default object format runs out of sections
  # (C1128). The `/wd` entries are the warnings MSVC's /W4 reports on shapes
  # the codebase uses deliberately (shadowing in large visitors, unused local
  # test helpers, generated unreachable linter branches); /WX still catches
  # unused variables and the other warnings that matter.
  set(OSKEL_WARNINGS /W4 /bigobj /wd4456 /wd4457 /wd4458 /wd4459 /wd4505 /wd4702)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
  # Match the 8 MiB main-thread stack Linux and macOS give by default. The
  # recursive-descent parser and the compiler's AST walk each hold a DepthGuard
  # (see src/frontend/parser.cpp and src/frontend/compiler.cpp) sized for that
  # budget; Windows' 1 MiB default would let a deeply nested source overflow the
  # stack before the guard fires, turning a clean compile error into a crash.
  set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} /STACK:8388608")
else()
  set(OSKEL_WARNINGS -Wall -Wextra)
endif()

# Turn compiler warnings into errors so they cannot accumulate. Off by default
# (a newer compiler must not break a user's local build); CI turns it on for
# every platform so a warning cannot land on one runner while the others stay
# green. MSVC uses /WX on top of the /W4 warning set already in
# OSKEL_WARNINGS; GCC, Clang and AppleClang use -Werror.
option(OSKEL_WERROR "Treat compiler warnings as errors" OFF)
if(OSKEL_WERROR)
  if(MSVC)
    list(APPEND OSKEL_WARNINGS /WX)
  else()
    list(APPEND OSKEL_WARNINGS -Werror)
  endif()
endif()

# Testing aid: run the cycle collector at every safe point instead of only when
# enough objects were allocated. Slow; meant for sanitizer runs.
option(OSKEL_GC_STRESS "Collect cycles at every safe point (testing only)" OFF)
if(OSKEL_GC_STRESS)
  add_compile_definitions(OSKEL_GC_STRESS)
endif()

# --------------------------------------------------------------------------- sources
# The engine is split across three directories, and the directory a file lives
# in *is* its classification — there is no hand-maintained list to forget:
#
#   src/core/      shared vocabulary with no engine state: Value, the cycle
#                  collector, diagnostics plumbing, the platform layer.
#   src/frontend/  everything a compiler needs: lexer, parser, bytecode
#                  compiler, module resolver and the whole AOT backend.
#   src/runtime/   the interpreter: VM, JIT, builtins, operators, FFI marshalling.
#
# `oskelc` links core + frontend and never runtime, so the shipped compiler
# cannot carry an interpreter (DEVELOPMENT.md §2, toolchain boundary).
file(GLOB_RECURSE OSKEL_CORE_SOURCES CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/src/core/*.cpp")
file(GLOB_RECURSE OSKEL_FRONTEND_SOURCES CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/src/frontend/*.cpp")
file(GLOB_RECURSE OSKEL_RUNTIME_SOURCES CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/*.cpp")

# The C ABI is a separate library over the front end; it must not land in the
# compiler's own archive, where every tool would carry it unused.
list(REMOVE_ITEM OSKEL_FRONTEND_SOURCES
  "${CMAKE_CURRENT_SOURCE_DIR}/src/frontend/frontend_c.cpp")

# The entry points are not part of any library.
set(OSKEL_MAIN "${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp")
set(OSKEL_COMPILER_MAIN "${CMAKE_CURRENT_SOURCE_DIR}/src/oskelc.cpp")
set(OSKEL_LINKER_MAIN "${CMAKE_CURRENT_SOURCE_DIR}/src/oskelld.cpp")

# Configure-time guard, the inverse of the old one: a `.cpp` dropped straight
# into `src/` belongs to no library and would be compiled by nothing, or — worse
# — could be added to the front end by accident. Every source must be in one of
# the three directories, so the classification cannot be skipped.
file(GLOB OSKEL_STRAY_SOURCES CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")
list(REMOVE_ITEM OSKEL_STRAY_SOURCES "${OSKEL_MAIN}" "${OSKEL_COMPILER_MAIN}"
  "${OSKEL_LINKER_MAIN}")
if(OSKEL_STRAY_SOURCES)
  foreach(stray IN LISTS OSKEL_STRAY_SOURCES)
    file(RELATIVE_PATH shown "${CMAKE_CURRENT_SOURCE_DIR}" "${stray}")
    message(SEND_ERROR
      "'${shown}' is not in src/core, src/frontend or src/runtime; move it into "
      "the directory that matches what it is (DEVELOPMENT.md §2)")
  endforeach()
  message(FATAL_ERROR
    "every source under src/ must be classified by its directory")
endif()

# --------------------------------------------------------------------------- library
# Two static libraries: the front end (core + compiler, everything a compiler
# needs) and the runtime on top of it. `oskel_lib` keeps its name for the tests,
# which drive the VM; `oskelc` links `oskel_frontend` alone.
add_library(oskel_frontend STATIC ${OSKEL_CORE_SOURCES} ${OSKEL_FRONTEND_SOURCES})
target_include_directories(oskel_frontend PUBLIC src include)
target_compile_options(oskel_frontend PRIVATE ${OSKEL_WARNINGS})

# `ui_runtime.cpp` looks for the bundled UI libraries in the build tree while
# running from a checkout, and beside the executable after `cmake --install`.
set(OSKEL_UI_BUILD_DIR "${CMAKE_CURRENT_BINARY_DIR}/ui")
target_compile_definitions(oskel_frontend PRIVATE
  OSKEL_UI_LIBDIR_BUILD="${OSKEL_UI_BUILD_DIR}")
# `Platform::lookupSymbol` resolves `extern "C"` declarations with `dlsym`
# (PHASE 6.6). Empty on platforms that fold libdl into libc (glibc 2.34+,
# Windows), so linking it unconditionally is safe and portable.
target_link_libraries(oskel_frontend PUBLIC ${CMAKE_DL_LIBS})
# The C ABI library is shared, so the front end it links into must be PIC.
set_target_properties(oskel_frontend PROPERTIES POSITION_INDEPENDENT_CODE ON)

# The seam Oskel tooling calls: the front end behind a C ABI (tooling
# migration, docs/tooling-migration.md). A tool written in Oskel links this
# library instead of a C++ type, so the compiler can change behind it without a
# second parser.
add_library(oskel_frontend_c SHARED
  "${CMAKE_CURRENT_SOURCE_DIR}/src/frontend/frontend_c.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/tools/lsp_completion.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/tools/lsp_project.cpp")
target_link_libraries(oskel_frontend_c PRIVATE oskel_frontend)
target_include_directories(oskel_frontend_c PUBLIC include)
target_include_directories(oskel_frontend_c PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tools")
target_compile_options(oskel_frontend_c PRIVATE ${OSKEL_WARNINGS})
set_target_properties(oskel_frontend_c PROPERTIES
  OUTPUT_NAME "oskel-frontend"
  WINDOWS_EXPORT_ALL_SYMBOLS ON
  POSITION_INDEPENDENT_CODE ON)
if(WIN32)
  # Windows has no `lib` prefix; keep the DLL name identical under MSVC and
  # MinGW so the installer and the hosted link agree.
  set_target_properties(oskel_frontend_c PROPERTIES PREFIX "")
endif()
if(APPLE)
  # The image carries `@loader_path`; an absolute install name would ignore it
  # and point back at the build tree after packaging.
  set_target_properties(oskel_frontend_c PROPERTIES INSTALL_NAME_DIR "@rpath")
endif()

add_library(oskel_lib STATIC ${OSKEL_RUNTIME_SOURCES})
target_link_libraries(oskel_lib PUBLIC oskel_frontend Threads::Threads)
target_compile_options(oskel_lib PRIVATE ${OSKEL_WARNINGS})

# Struct-by-value FFI is lowered for both x86-64 ABIs: System V passes up to two
# eightbytes in registers, Microsoft x64 passes a 1/2/4/8-byte aggregate in one
# integer register and every other size by reference with an `sret` return. The
# compiler rejects the declaration elsewhere and the test is skipped.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
  set(OSKEL_FFI_STRUCT_BY_VALUE TRUE)
else()
  set(OSKEL_FFI_STRUCT_BY_VALUE FALSE)
endif()

# A callback is a C function pointer. Both x86-64 ABIs have a descriptor stub:
# System V (Linux/macOS) and Microsoft x64 (Windows). The arm64 development
# engine still rejects the declaration, so the tests are skipped there.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
  set(OSKEL_FFI_CALLBACKS TRUE)
else()
  set(OSKEL_FFI_CALLBACKS FALSE)
endif()

# A callback is a C function pointer. The VM emits a closure stub per
# registration whose body boxes the C arguments and calls the Oskel closure;
# the AOT backend does the same, following the target's C ABI (System V on
# Linux/macOS x86-64, Microsoft x64 on Windows). `qsort` invokes the comparator
# from libc, so the VM is the reference where it can run the fixture.
function(oskel_add_hosted_callback_tests)
  set(extra ${ARGN})
  add_test(NAME oskel.build_hosted_extern_callback
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_TEST_NAME=oskel.build_hosted_extern_callback"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_callback.oskl"
      ${extra}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
  # Registration and invocation are separate extern calls, so the callback
  # runs after the program has allocated again: the body must resume from
  # the program's current arena cursor, not the one at registration.
  add_test(NAME oskel.build_hosted_extern_callback_stored
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_TEST_NAME=oskel.build_hosted_extern_callback_stored"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_callback_stored.oskl"
      "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/callback_helper.c"
      "-DOSKEL_EXPECTED_OUTPUT=stored callback ok"
      "-DOSKEL_VM_PRELOAD=ON"
      ${extra}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_helper.cmake")
  # Seven arguments fill the six GPRs and the first stack slot; eight reach
  # the second. The body reads both from its caller's frame. Win64 uses the
  # same positional rule with four GPRs and a 32-byte shadow space.
  add_test(NAME oskel.build_hosted_extern_callback_many_args
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_TEST_NAME=oskel.build_hosted_extern_callback_many_args"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_callback_many_args.oskl"
      "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/callback_many_args_helper.c"
      "-DOSKEL_EXPECTED_OUTPUT=many args callback ok"
      ${extra}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_helper.cmake")
  # C invokes this callback from an `atexit` handler after the chunk
  # returns; the root epilogue publishes the final arena state for it.
  add_test(NAME oskel.build_hosted_extern_callback_exit
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_TEST_NAME=oskel.build_hosted_extern_callback_exit"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_callback_exit.oskl"
      "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/callback_exit_helper.c"
      "-DOSKEL_EXPECTED_OUTPUT=late callback 1"
      "-DOSKEL_VM_PRELOAD=ON"
      ${extra}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_helper.cmake")
  # Every scalar return class the marshalling supports, including a
  # `cstring` (a copy in the arena) and an opaque `ptr`.
  add_test(NAME oskel.build_hosted_extern_callback_returns
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_TEST_NAME=oskel.build_hosted_extern_callback_returns"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_callback_returns.oskl"
      "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/callback_returns_helper.c"
      "-DOSKEL_EXPECTED_OUTPUT=callback returns ok"
      ${extra}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_helper.cmake")
  # A callback may return a struct by value: the register class (8- and
  # 16-byte structs, INTEGER and SSE eightbytes) and class MEMORY (through
  # the hidden `sret` pointer). The fixture links its own C helper and also
  # runs the VM with that helper preloaded, so the two engines are compared
  # on the same input (BACKLOG §6 item 28).
  add_test(NAME oskel.build_hosted_extern_callback_struct
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_TEST_NAME=oskel.build_hosted_extern_callback_struct"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_callback_struct.oskl"
      "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/callback_struct_helper.c"
      "-DOSKEL_EXPECTED_OUTPUT=callback struct return ok"
      "-DOSKEL_VM_PRELOAD=ON"
      ${extra}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_helper.cmake")
  # A callback may take a struct by value (PHASE 7f.13): the register class
  # (8- and 16-byte structs, INTEGER/SSE eightbytes, a `cstring` field) and
  # class MEMORY on the incoming stack. The VM runs the same helper preloaded.
  add_test(NAME oskel.build_hosted_extern_callback_struct_param
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_TEST_NAME=oskel.build_hosted_extern_callback_struct_param"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_callback_struct_param.oskl"
      "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/callback_struct_param_helper.c"
      "-DOSKEL_EXPECTED_OUTPUT=callback struct param ok"
      "-DOSKEL_VM_PRELOAD=ON"
      ${extra}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_helper.cmake")
  # Twelve registrations fill two 4096-byte pages (eight 512-byte slots each).
  # The fixture checks that the stubs share pages and that the first and last
  # callbacks still run after the page was made writable and executable again.
  add_test(NAME oskel.build_hosted_extern_callback_pool
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_TEST_NAME=oskel.build_hosted_extern_callback_pool"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_callback_pool.oskl"
      "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/callback_pool_helper.c"
      "-DOSKEL_EXPECTED_OUTPUT=callback pool ok"
      "-DOSKEL_VM_PRELOAD=ON"
      ${extra}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_helper.cmake")
endfunction()

# A struct larger than 16 bytes is class MEMORY on System V (passed on the stack,
# returned through a hidden pointer); Microsoft x64 has no class MEMORY but uses
# its own by-reference rule. The descriptor stub expresses both, so the
# declaration is accepted wherever the stub exists. This must mirror
# `OSKEL_FFI_MEMORY_STRUCTS` in `include/ffi_types.h`.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
  set(OSKEL_FFI_MEMORY_STRUCTS TRUE)
else()
  set(OSKEL_FFI_MEMORY_STRUCTS FALSE)
endif()

# A C variadic call goes through the development engine's descriptor stub, which
# is emitted for both x86-64 ABIs; elsewhere the declaration is rejected at
# compile time and the test that exercises it is skipped. This mirrors
# `OSKEL_FFI_VARIADIC` in `include/ffi_types.h`.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
  set(OSKEL_FFI_VARIADIC TRUE)
else()
  set(OSKEL_FFI_VARIADIC FALSE)
endif()

# --------------------------------------------------------------------------- binaries
# `oskel`: the development engine. Links the runtime on top of the front end, so
# it can run bytecode on the VM and host the REPL.
add_executable(oskel "${OSKEL_MAIN}")
target_link_libraries(oskel PRIVATE oskel_lib)
target_compile_options(oskel PRIVATE ${OSKEL_WARNINGS})

# `dlsym(RTLD_DEFAULT)` only sees the executable's own symbols when they are in
# its dynamic symbol table. Exporting them is what makes an `extern "C"` to a
# symbol the host program itself defines resolve in the development engine.
if(NOT WIN32)
  set_target_properties(oskel PROPERTIES ENABLE_EXPORTS ON)
endif()

# --------------------------------------------------------------------------- SDL3 (optional)
# `std/internal/sdl.oskl` binds SDL3's window, renderer and event surface. The
# module is always installed; the engine loads the bundled library lazily when
# the program asks for an `SDL_*` symbol, so a program that does not import
# `std.ui` never pays for SDL3.
#
# A static SDL3 is linked into the engine (it cannot be `dlopen`ed); a shared
# one is copied beside the build so `ui_runtime.cpp` finds it in a checkout, and
# installed under `lib/oskel/ui` for the released engine.
option(OSKEL_ENABLE_SDL3 "Enable SDL3 for the standard UI backend" ON)
set(OSKEL_SDL3_FOUND FALSE)
if(OSKEL_ENABLE_SDL3)
  find_package(SDL3 QUIET)
  if(SDL3_FOUND)
    set(OSKEL_SDL3_FOUND TRUE)
    get_target_property(_sdl3_type SDL3::SDL3 TYPE)
    if(_sdl3_type STREQUAL "STATIC_LIBRARY")
      target_link_libraries(oskel PRIVATE SDL3::SDL3)
      set_target_properties(oskel PROPERTIES ENABLE_EXPORTS ON)
      if(WIN32)
        set(_sdl3_bundle_name "SDL3.lib")
      else()
        set(_sdl3_bundle_name "libSDL3.a")
      endif()
      add_custom_command(TARGET oskel POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${OSKEL_UI_BUILD_DIR}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:SDL3::SDL3>"
                "${OSKEL_UI_BUILD_DIR}/${_sdl3_bundle_name}"
        VERBATIM)
      install(FILES "$<TARGET_FILE:SDL3::SDL3>" DESTINATION lib/oskel/ui
              RENAME "${_sdl3_bundle_name}")
    else()
      add_custom_command(TARGET oskel POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${OSKEL_UI_BUILD_DIR}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:SDL3::SDL3>"
                "${OSKEL_UI_BUILD_DIR}/$<TARGET_FILE_NAME:SDL3::SDL3>"
        VERBATIM)
      if(UNIX AND NOT APPLE)
        # The linked image records SDL's SONAME (`libSDL3.so.0`), not the
        # versioned file the target names. Give the bundle the names both the
        # loader and `-lSDL3` look for.
        add_custom_command(TARGET oskel POST_BUILD
          COMMAND ${CMAKE_COMMAND} -E rm -f
                  "${OSKEL_UI_BUILD_DIR}/libSDL3.so.0"
                  "${OSKEL_UI_BUILD_DIR}/libSDL3.so"
          COMMAND ${CMAKE_COMMAND} -E create_symlink
                  "$<TARGET_FILE_NAME:SDL3::SDL3>"
                  "${OSKEL_UI_BUILD_DIR}/libSDL3.so.0"
          COMMAND ${CMAKE_COMMAND} -E create_symlink
                  "libSDL3.so.0" "${OSKEL_UI_BUILD_DIR}/libSDL3.so"
          VERBATIM)
      endif()
      if(WIN32)
        add_custom_command(TARGET oskel POST_BUILD
          COMMAND ${CMAKE_COMMAND} -E copy_if_different
                  "$<TARGET_LINKER_FILE:SDL3::SDL3>"
                  "${OSKEL_UI_BUILD_DIR}/$<TARGET_LINKER_FILE_NAME:SDL3::SDL3>"
          VERBATIM)
        install(FILES "$<TARGET_FILE:SDL3::SDL3>" DESTINATION lib/oskel/ui)
        install(FILES "$<TARGET_LINKER_FILE:SDL3::SDL3>" DESTINATION lib/oskel/ui)
      elseif(UNIX AND NOT APPLE)
        install(FILES "$<TARGET_FILE:SDL3::SDL3>" DESTINATION lib/oskel/ui
                RENAME "libSDL3.so.0")
        install(FILES "$<TARGET_FILE:SDL3::SDL3>" DESTINATION lib/oskel/ui
                RENAME "libSDL3.so")
      else()
        install(FILES "$<TARGET_FILE:SDL3::SDL3>" DESTINATION lib/oskel/ui)
      endif()
    endif()
    message(STATUS "SDL3 found: std.internal.sdl enabled in the development engine")
  else()
    message(STATUS "SDL3 not found: std.internal.sdl tests skipped (set OSKEL_ENABLE_SDL3=OFF to silence)")
  endif()
endif()

# --------------------------------------------------------------------------- SQLite3 (optional)
# `std/sqlite.oskl` binds SQLite3's C API through
# `std/internal/sqlite_bindings.oskl`. The module is always installed; the
# engine links SQLite3 when CMake finds it, so the development VM can resolve
# the `sqlite3_*` symbols through `Platform::lookupSymbol`. A program that does
# not import `std.sqlite` never touches the library. A native binary needs
# `oskel build --mode hosted --link-lib sqlite3`.
option(OSKEL_ENABLE_SQLITE "Enable SQLite3 for std.sqlite" ON)
set(OSKEL_SQLITE_FOUND FALSE)
if(OSKEL_ENABLE_SQLITE)
  find_package(SQLite3 QUIET)
  if(SQLite3_FOUND)
    set(OSKEL_SQLITE_FOUND TRUE)
    if(UNIX AND NOT APPLE)
      # The engine resolves the symbols with `dlsym(RTLD_DEFAULT)`; a library
      # nothing references at link time would otherwise be dropped by
      # `--as-needed`, and the symbols would be absent from the process.
      target_link_libraries(oskel PRIVATE "-Wl,--no-as-needed" SQLite::SQLite3)
    else()
      target_link_libraries(oskel PRIVATE SQLite::SQLite3)
    endif()
    # The VM reaches the symbols through the platform lookup (on Windows a
    # static SQLite is in the executable, so its symbols must be exported).
    set_target_properties(oskel PROPERTIES ENABLE_EXPORTS ON)
    if(WIN32)
      add_custom_command(TARGET oskel POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:SQLite::SQLite3>"
                "$<TARGET_FILE_DIR:oskel>"
        VERBATIM)
    endif()
    message(STATUS "SQLite3 found: std.sqlite enabled in the development engine")
  else()
    message(STATUS "SQLite3 not found: std.sqlite runtime tests skipped (set OSKEL_ENABLE_SQLITE=OFF to silence)")
  endif()
endif()

# --------------------------------------------------------------------------- PostgreSQL (optional)
# `std/database/postgres.oskl` binds libpq through
# `std/internal/postgres_bindings.oskl`. The module is always installed; the
# engine links libpq when CMake finds it, so the development VM can resolve the
# `PQ*` symbols through `Platform::lookupSymbol`. A program that does not import
# the driver never touches the library. A native binary needs
# `oskel build --mode hosted --link-lib pq`.
option(OSKEL_ENABLE_POSTGRES "Enable libpq for std.database.postgres" ON)
set(OSKEL_POSTGRES_FOUND FALSE)
if(OSKEL_ENABLE_POSTGRES)
  find_package(PostgreSQL QUIET)
  if(PostgreSQL_FOUND)
    set(OSKEL_POSTGRES_FOUND TRUE)
    if(UNIX AND NOT APPLE)
      # Same reason as SQLite3: `dlsym(RTLD_DEFAULT)` only sees a library that
      # is actually loaded, and `--as-needed` would drop an unreferenced one.
      target_link_libraries(oskel PRIVATE "-Wl,--no-as-needed" PostgreSQL::PostgreSQL)
    elseif(APPLE)
      target_link_libraries(oskel PRIVATE PostgreSQL::PostgreSQL)
    endif()
    # Windows is deliberately not linked: the VM loads `libpq.dll` on demand
    # in `lookupSymbol`, and linking the import library would make every copy
    # of `oskel.exe` require the DLL at startup -- including the forwarding
    # tests that run it with no compiler.
    set_target_properties(oskel PROPERTIES ENABLE_EXPORTS ON)
    if(WIN32)
      # The imported target names `libpq.lib`; the DLL the VM loads is beside
      # it (or under `bin`), so copy the DLL when the install layout has one.
      get_filename_component(_oskel_pg_root "${PostgreSQL_INCLUDE_DIR}" DIRECTORY)
      file(GLOB _oskel_libpq_dlls
        "${_oskel_pg_root}/bin/libpq.dll"
        "${_oskel_pg_root}/lib/libpq.dll")
      foreach(_dll IN LISTS _oskel_libpq_dlls)
        add_custom_command(TARGET oskel POST_BUILD
          COMMAND ${CMAKE_COMMAND} -E copy_if_different
                  "${_dll}" "$<TARGET_FILE_DIR:oskel>"
          VERBATIM)
      endforeach()
    endif()
    message(STATUS "PostgreSQL found: std.database.postgres enabled in the development engine")
  else()
    message(STATUS "PostgreSQL not found: std.database.postgres runtime tests skipped (set OSKEL_ENABLE_POSTGRES=OFF to silence)")
  endif()
endif()
set(OSKEL_TEST_POSTGRES_URL "" CACHE STRING
  "PostgreSQL URL for the std.database.postgres runtime tests (unset skips them)")

# --------------------------------------------------------------------------- Skia (optional)
# `std/internal/skia.oskl` is the raster backend for `std.ui`. The checked-in
# module needs no Skia to compile; building the C++ shim needs Skia headers and
# a built library.
#
# Two inputs are accepted, in this order:
#
#   1. an imported `unofficial::skia::skia` target from vcpkg (the release
#      artifacts use the static vcpkg triplet, so the shim is self-contained);
#   2. the older `OSKEL_SKIA_DIR` + `OSKEL_SKIA_LIB` pair for a hand-built Skia.
#
# When either is present CMake builds `skia_shim` into `build/ui`, which is the
# directory `ui_runtime.cpp` searches while running from a checkout. The
# installed engine finds the same file under `lib/oskel/ui`.
set(OSKEL_SKIA_DIR "" CACHE PATH
    "Skia root with include/core/SkSurface.h (enables the UI backend)")
set(OSKEL_SKIA_LIB "" CACHE FILEPATH
    "Path to libskia.a or libskia.so (enables the UI backend)")
set(OSKEL_SKIA_TARGET "" CACHE STRING
    "Imported Skia target, e.g. unofficial::skia::skia (enables the UI backend)")
if(WIN32)
  # MSVC links system libraries by name; the POSIX `-l` spellings are invalid.
  set(OSKEL_SKIA_LIBS "" CACHE STRING
      "Extra link arguments for the Skia shim")
else()
  set(OSKEL_SKIA_LIBS "-lpthread -ldl -lm" CACHE STRING
      "Extra link arguments for the Skia shim")
endif()
if(OSKEL_SKIA_DIR AND NOT OSKEL_SKIA_LIB)
  foreach(_skia_candidate
      "${OSKEL_SKIA_DIR}/out/Release/libskia.a"
      "${OSKEL_SKIA_DIR}/out/Release-x64/libskia.a"
      "${OSKEL_SKIA_DIR}/out/Release/libskia.so"
      "${OSKEL_SKIA_DIR}/out/Release-x64/libskia.so"
      "${OSKEL_SKIA_DIR}/out/Release/skia.lib"
      "${OSKEL_SKIA_DIR}/out/Release-x64/skia.lib")
    if(EXISTS "${_skia_candidate}")
      set(OSKEL_SKIA_LIB "${_skia_candidate}" CACHE FILEPATH
          "Path to libskia.a or libskia.so (enables the UI backend)" FORCE)
      break()
    endif()
  endforeach()
endif()
if(NOT OSKEL_SKIA_TARGET AND NOT OSKEL_SKIA_DIR AND NOT OSKEL_SKIA_LIB)
  find_package(unofficial-skia CONFIG QUIET)
  if(TARGET unofficial::skia::skia)
    set(OSKEL_SKIA_TARGET "unofficial::skia::skia")
  endif()
endif()
set(OSKEL_SKIA_FOUND FALSE)
if(OSKEL_SKIA_TARGET)
  if(NOT TARGET "${OSKEL_SKIA_TARGET}")
    message(FATAL_ERROR
      "OSKEL_SKIA_TARGET '${OSKEL_SKIA_TARGET}' is not an imported target")
  endif()
  set(OSKEL_SKIA_FOUND TRUE)
elseif(OSKEL_SKIA_DIR AND OSKEL_SKIA_LIB)
  set(OSKEL_SKIA_FOUND TRUE)
endif()

# `oskelc`: the host compiler. Sources in, a native image out; it links the front
# end alone, so the shipped compiler carries neither the VM nor the JIT
# (DEVELOPMENT.md §2). `tests/check_compiler_boundary.cmake` keeps the include
# graph clean and `oskelc_has_no_vm` proves the link stays clean.
add_executable(oskelc "${OSKEL_COMPILER_MAIN}")
target_link_libraries(oskelc PRIVATE oskel_frontend)
target_compile_options(oskelc PRIVATE ${OSKEL_WARNINGS})

# `oskelld`: the project's own linker (PHASE 10.1). The linker core lives in
# `src/frontend/native/link.cpp`, so this is a thin third entry point over the
# front end: it carries no interpreter, and `oskel build --linker own` calls the
# same code in process.
add_executable(oskelld "${OSKEL_LINKER_MAIN}")
target_link_libraries(oskelld PRIVATE oskel_frontend)
target_compile_options(oskelld PRIVATE ${OSKEL_WARNINGS})

install(TARGETS oskel oskelc oskelld RUNTIME DESTINATION bin)

# --------------------------------------------------------------------------- bindgen
# The binding generator: a C header in, an Oskel `extern "C"` module out. It is
# a standalone executable that does not link the engine's runtime (it only
# writes text), so it can be built and shipped on its own. Its sources live
# under `tools/`, outside the three `src/` globs, so the generator never ends up
# inside `oskel`.
add_library(bindgen_lib STATIC "${CMAKE_CURRENT_SOURCE_DIR}/tools/bindgen.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/tools/cxxbind.cpp")
target_include_directories(bindgen_lib PUBLIC include src)
target_compile_options(bindgen_lib PRIVATE ${OSKEL_WARNINGS})

add_executable(bindgen "${CMAKE_CURRENT_SOURCE_DIR}/tools/bindgen_main.cpp")
target_link_libraries(bindgen PRIVATE bindgen_lib)
target_compile_options(bindgen PRIVATE ${OSKEL_WARNINGS})

install(TARGETS bindgen RUNTIME DESTINATION bin)

# --------------------------------------------------------------------------- UI runtime
# Build the Skia bridge when a Skia root is available. The generated module
# stays in the build tree; the checked-in `std/internal/skia.oskl` is the
# module the compiler installs, and `cxxbind.generate` keeps the two identical.
if(OSKEL_SKIA_FOUND)
  if(NOT OSKEL_SKIA_TARGET)
    if(NOT EXISTS "${OSKEL_SKIA_DIR}/include/core/SkSurface.h")
      message(FATAL_ERROR
        "OSKEL_SKIA_DIR does not contain include/core/SkSurface.h: ${OSKEL_SKIA_DIR}")
    endif()
    if(NOT EXISTS "${OSKEL_SKIA_LIB}")
      message(FATAL_ERROR "OSKEL_SKIA_LIB does not exist: ${OSKEL_SKIA_LIB}")
    endif()
  endif()

  set(OSKEL_SKIA_GENERATED_DIR "${OSKEL_UI_BUILD_DIR}/generated")
  set(OSKEL_SKIA_SHIM_CPP "${OSKEL_SKIA_GENERATED_DIR}/skia_shim.cpp")
  add_custom_command(
    OUTPUT "${OSKEL_SKIA_SHIM_CPP}" "${OSKEL_SKIA_GENERATED_DIR}/skia_shim.h"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${OSKEL_SKIA_GENERATED_DIR}"
    COMMAND $<TARGET_FILE:bindgen>
            --cxx "${CMAKE_CURRENT_SOURCE_DIR}/bindings/skia/skia.oskelbind"
            --shim "${OSKEL_SKIA_GENERATED_DIR}"
            -o "${OSKEL_SKIA_GENERATED_DIR}/skia.oskl"
    DEPENDS bindgen
            "${CMAKE_CURRENT_SOURCE_DIR}/bindings/skia/skia.oskelbind"
    VERBATIM)

  add_library(skia_shim SHARED "${OSKEL_SKIA_SHIM_CPP}")
  # `extern "C"` alone does not export a symbol from a Windows DLL. The shim
  # has no macro in the generated source, so let CMake write the `.def`.
  set_target_properties(skia_shim PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
  if(WIN32)
    # The facade initializes COM before it asks DirectWrite for the default
    # typeface; without it the manager is null and `measureText` reads 0.
    # Skia's GDI font manager calls Uniscribe's `ScriptItemize`/`ScriptShape`/
    # `ScriptFreeCache`, which live in `usp10`; the vcpkg export does not carry
    # it, so the link fails with LNK2019 on the artifact path alone.
    target_link_libraries(skia_shim PRIVATE ole32 usp10)
  endif()
  target_include_directories(skia_shim PRIVATE
    "${OSKEL_SKIA_GENERATED_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/bindings/skia")
  if(OSKEL_SKIA_TARGET)
    target_link_libraries(skia_shim PRIVATE "${OSKEL_SKIA_TARGET}")
    # A vcpkg prefix keeps every dependency's headers beside `skia/`, and the
    # Skia port's usage requirements name only its own tree. The facade's Linux
    # font-manager port header (`include/ports/SkFontMgr_fontconfig.h`) includes
    # `<fontconfig/fontconfig.h>`, which the fontconfig port installs at the
    # prefix root -- without this the shim cannot compile on Linux.
    # `CMAKE_PREFIX_PATH` is a CMake list, but the environment variable of the
    # same name uses the platform path separator, and CMake does not copy it
    # into the variable. Read both and normalize the Unix form.
    set(_skia_prefixes "${CMAKE_PREFIX_PATH}")
    if(DEFINED ENV{CMAKE_PREFIX_PATH})
      list(APPEND _skia_prefixes "$ENV{CMAKE_PREFIX_PATH}")
    endif()
    if(UNIX)
      string(REPLACE ":" ";" _skia_prefixes "${_skia_prefixes}")
    endif()
    list(REMOVE_DUPLICATES _skia_prefixes)
    foreach(_skia_prefix IN LISTS _skia_prefixes)
      if(_skia_prefix AND EXISTS "${_skia_prefix}/include")
        target_include_directories(skia_shim PRIVATE "${_skia_prefix}/include")
      endif()
    endforeach()
  else()
    target_include_directories(skia_shim PRIVATE "${OSKEL_SKIA_DIR}")
    if(WIN32)
      separate_arguments(OSKEL_SKIA_LINK_ARGS NATIVE_COMMAND "${OSKEL_SKIA_LIBS}")
    else()
      separate_arguments(OSKEL_SKIA_LINK_ARGS UNIX_COMMAND "${OSKEL_SKIA_LIBS}")
    endif()
    target_link_libraries(skia_shim PRIVATE "${OSKEL_SKIA_LIB}" ${OSKEL_SKIA_LINK_ARGS})
  endif()
  if(APPLE)
    target_link_options(skia_shim PRIVATE "-Wl,-rpath,@loader_path")
  elseif(UNIX)
    target_link_options(skia_shim PRIVATE "-Wl,-rpath,$ORIGIN")
  endif()
  if(UNIX AND NOT APPLE AND CMAKE_BUILD_TYPE MATCHES "^(Release|MinSizeRel|RelWithDebInfo)$")
    # Static Skia carries its object debug information into the shared bridge;
    # the shipped file is the machine code only. Apple's strip rejects a dylib
    # whose static archive references symbols through an indirect symbol table.
    add_custom_command(TARGET skia_shim POST_BUILD
      COMMAND "${CMAKE_STRIP}" "$<TARGET_FILE:skia_shim>"
      VERBATIM)
  endif()
  set_target_properties(skia_shim PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${OSKEL_UI_BUILD_DIR}"
    RUNTIME_OUTPUT_DIRECTORY "${OSKEL_UI_BUILD_DIR}"
    ARCHIVE_OUTPUT_DIRECTORY "${OSKEL_UI_BUILD_DIR}")
  foreach(_config Debug Release RelWithDebInfo MinSizeRel)
    set_target_properties(skia_shim PROPERTIES
      LIBRARY_OUTPUT_DIRECTORY_${_config} "${OSKEL_UI_BUILD_DIR}"
      RUNTIME_OUTPUT_DIRECTORY_${_config} "${OSKEL_UI_BUILD_DIR}"
      ARCHIVE_OUTPUT_DIRECTORY_${_config} "${OSKEL_UI_BUILD_DIR}")
  endforeach()

  install(TARGETS skia_shim
    LIBRARY DESTINATION lib/oskel/ui
    RUNTIME DESTINATION lib/oskel/ui
    ARCHIVE DESTINATION lib/oskel/ui)
  if(OSKEL_SKIA_LIB MATCHES "\\.(so|dylib|dll)$")
    install(FILES "${OSKEL_SKIA_LIB}" DESTINATION lib/oskel/ui)
  endif()
  message(STATUS "Skia found: std.ui native backend enabled")
else()
  message(STATUS "Skia not found: std.ui native backend not built")
endif()

# --------------------------------------------------------------------------- oskelp
# The project and package manager. The implementation is the Oskel program in
# `tools/oskelp/src/oskelp/`; this executable is only the bootstrap that finds
# `oskel` and that source tree and runs the VM on it. It links no engine code,
# and it works on every host the engine runs on (the Oskel source is not an
# x86-64 AOT image).
add_executable(oskelp "${CMAKE_CURRENT_SOURCE_DIR}/tools/oskelp_launcher.cpp")
target_compile_options(oskelp PRIVATE ${OSKEL_WARNINGS})

file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/tools/oskelp/src" _oskelp_source)
target_compile_definitions(oskelp PRIVATE
  "OSKELP_BUILD_SOURCE_DIR=\"${_oskelp_source}\"")

# `std::filesystem` needs an extra library on GCC 8; modern toolchains fold it
# into libstdc++.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 9)
  target_link_libraries(oskelp PRIVATE stdc++fs)
endif()

install(TARGETS oskelp RUNTIME DESTINATION bin)
# The launcher reads the Oskel implementation from `../share/oskelp/src`, the
# same relative convention `oskel` uses for `share/oskel/std`.
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/tools/oskelp/src/"
  DESTINATION share/oskelp/src
  FILES_MATCHING PATTERN "*.oskl")

# --------------------------------------------------------------------------- oskeldoc
# The documentation generator. Like `oskelp`, the implementation is Oskel and
# this executable is only the bootstrap: it finds `oskel` and the source tree
# and runs the VM on it, so the tool works on every host the engine runs on
# (the Oskel source is not an x86-64 AOT image).
add_executable(oskeldoc "${CMAKE_CURRENT_SOURCE_DIR}/tools/oskeldoc_launcher.cpp")
target_compile_options(oskeldoc PRIVATE ${OSKEL_WARNINGS})
file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/tools/oskeldoc/src" _oskeldoc_source)
target_compile_definitions(oskeldoc PRIVATE
  "OSKELDOC_BUILD_SOURCE_DIR=\"${_oskeldoc_source}\"")
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 9)
  target_link_libraries(oskeldoc PRIVATE stdc++fs)
endif()
install(TARGETS oskeldoc RUNTIME DESTINATION bin)
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/tools/oskeldoc/src/"
  DESTINATION share/oskeldoc/src
  FILES_MATCHING PATTERN "*.oskl")

# --------------------------------------------------------------------------- oskelint
# The linter. Unlike `bindgen` and `oskelp` it links the engine, but only for one
# question: `builtinNames()` constructs a `VM` and reads `globals()`, so the rule
# uses the names `registerBuiltins` actually installs instead of a second list
# that would drift. It never runs a program, so `oskelc` (which must not carry
# the interpreter) is untouched. Its sources live under `tools/`, outside the
# `src/*.cpp` glob, so it is never pulled into `oskel` or `oskelc`.
add_library(oskelint_lib STATIC "${CMAKE_CURRENT_SOURCE_DIR}/tools/oskelint.cpp"
                             "${CMAKE_CURRENT_SOURCE_DIR}/tools/toml.cpp")
target_include_directories(oskelint_lib PUBLIC include src)
target_link_libraries(oskelint_lib PUBLIC oskel_lib)
target_compile_options(oskelint_lib PRIVATE ${OSKEL_WARNINGS})

add_executable(oskelint "${CMAKE_CURRENT_SOURCE_DIR}/tools/oskelint_main.cpp")
target_link_libraries(oskelint PRIVATE oskelint_lib)
target_compile_options(oskelint PRIVATE ${OSKEL_WARNINGS})

install(TARGETS oskelint RUNTIME DESTINATION bin)

# --------------------------------------------------------------------------- oskel-fmt
# The formatter. Its layout (`src/frontend/format.cpp`) is part of the front
# end, because it consumes the compiler's own token stream; this executable is
# only the command line. It links no VM and no AOT backend.
add_executable(oskel-fmt "${CMAKE_CURRENT_SOURCE_DIR}/tools/oskel_fmt_main.cpp")
target_link_libraries(oskel-fmt PRIVATE oskel_frontend)
target_compile_options(oskel-fmt PRIVATE ${OSKEL_WARNINGS})

install(TARGETS oskel-fmt RUNTIME DESTINATION bin)

# --------------------------------------------------------------------------- oskel-lsp
# The language server. It speaks JSON-RPC over stdin/stdout, publishes the
# front-end compiler's diagnostics and formats with the `oskel-fmt` core, so an
# editor sees the same errors and the same layout as the CLI. It links the front
# end only: no VM, no JIT and no AOT backend.
add_executable(oskel-lsp "${CMAKE_CURRENT_SOURCE_DIR}/tools/oskel_lsp_main.cpp"
                         "${CMAKE_CURRENT_SOURCE_DIR}/tools/lsp_completion.cpp"
                         "${CMAKE_CURRENT_SOURCE_DIR}/tools/lsp_project.cpp"
                         "${CMAKE_CURRENT_SOURCE_DIR}/tools/lsp_json.cpp")
target_include_directories(oskel-lsp PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tools")
target_link_libraries(oskel-lsp PRIVATE oskel_frontend)
target_compile_options(oskel-lsp PRIVATE ${OSKEL_WARNINGS})

# The Oskel implementation of the server. It links the C ABI shared library
# and is built with the hosted backend. On the platforms where that image can
# run it is installed as `oskel-lsp`; the C++ server stays the fallback on
# arm64, where the hosted backend has no x86-64 image to execute.
set(OSKEL_LSP_OSKL_ENABLED FALSE)
if((WIN32 OR CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$") AND
   NOT CMAKE_CXX_FLAGS MATCHES "-fsanitize")
  set(OSKEL_LSP_OSKL_ENABLED TRUE)
  set(OSKEL_LSP_OSKL_BINARY
    "${CMAKE_CURRENT_BINARY_DIR}/oskel-lsp-oskl${CMAKE_EXECUTABLE_SUFFIX}")
  set(OSKEL_LSP_OSKL_SOURCE
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/lsp/src/oskel_lsp/main.oskl")
  set(OSKEL_LSP_HOST_CC "${CMAKE_C_COMPILER}")
  if(OSKEL_LSP_HOST_CC STREQUAL "")
    set(OSKEL_LSP_HOST_CC "${CMAKE_CXX_COMPILER}")
  endif()
  add_custom_command(
    OUTPUT "${OSKEL_LSP_OSKL_BINARY}"
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKELC=$<TARGET_FILE:oskelc>"
      "-DOSKEL_SOURCE=${OSKEL_LSP_OSKL_SOURCE}"
      "-DOSKEL_OUTPUT=${OSKEL_LSP_OSKL_BINARY}"
      "-DOSKEL_LIB_DIR=$<TARGET_FILE_DIR:oskel_frontend_c>"
      "-DOSKEL_CC=${OSKEL_LSP_HOST_CC}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_lsp_oskl.cmake"
    DEPENDS oskel oskelc oskel_frontend_c "${OSKEL_LSP_OSKL_SOURCE}"
    VERBATIM)
  if(WIN32)
    # The Visual Studio generator puts the DLL in the configuration directory
    # while the custom command writes the image at the build root. The loader
    # searches the executable's directory, so keep the pair together.
    add_custom_command(
      OUTPUT "${OSKEL_LSP_OSKL_BINARY}"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:oskel_frontend_c>"
        "${CMAKE_CURRENT_BINARY_DIR}/$<TARGET_FILE_NAME:oskel_frontend_c>"
      APPEND)
  endif()
  add_custom_target(oskel_lsp_oskl ALL DEPENDS "${OSKEL_LSP_OSKL_BINARY}")
  # The image and the ABI library travel together: the rpath baked into the
  # image is `$ORIGIN` (or `@loader_path` on macOS), so the loader finds the
  # library beside the executable after install, not only in the build tree.
  install(PROGRAMS "${OSKEL_LSP_OSKL_BINARY}" DESTINATION bin
    RENAME "oskel-lsp${CMAKE_EXECUTABLE_SUFFIX}")
  install(TARGETS oskel_frontend_c
    RUNTIME DESTINATION bin
    LIBRARY DESTINATION bin
    ARCHIVE DESTINATION lib)
else()
  install(TARGETS oskel-lsp RUNTIME DESTINATION bin)
endif()

# The standard library ships next to the binary: `standardLibraryDir` looks for
# `../share/oskel/std` relative to the executable, so `import std.math` resolves
# after `make install` and not only when running from the source tree.
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/std" DESTINATION share/oskel
  FILES_MATCHING PATTERN "*.oskl")

# --------------------------------------------------------------------------- icons
# `assets/make-icons.py` is the single source of every icon (PNG, `.ico`,
# `.icns`, SVG); `tests/check_icons.cmake` re-renders and fails on a stale file.
# Windows embeds the `.ico` in each shipped executable, so Explorer, the taskbar
# and the `.oskl` association show the mark without a separate resource, and
# installs it beside the binaries for the installer to reference.
if(WIN32)
  set(OSKEL_ICON_PATH "${CMAKE_CURRENT_SOURCE_DIR}/assets/oskel.ico")
  configure_file("${CMAKE_CURRENT_SOURCE_DIR}/packaging/windows/oskel.rc.in"
                 "${CMAKE_CURRENT_BINARY_DIR}/oskel.rc" @ONLY)
  # The script names the icon by path, which CMake cannot see: without this the
  # resource would keep the previous image after the generator re-rendered it.
  set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/oskel.rc" PROPERTIES
                              OBJECT_DEPENDS "${OSKEL_ICON_PATH}")
  foreach(_oskel_icon_target oskel oskelc oskelld oskelp bindgen oskelint oskel-fmt oskel-lsp)
    if(TARGET ${_oskel_icon_target})
      target_sources(${_oskel_icon_target} PRIVATE
                     "${CMAKE_CURRENT_BINARY_DIR}/oskel.rc")
    endif()
  endforeach()
  install(FILES "${OSKEL_ICON_PATH}" DESTINATION bin)
endif()

# --------------------------------------------------------------------------- tests
include(CTest)

if(BUILD_TESTING)

  # Registers one script in CTest; the expected exit code comes from the
  # first-line `// expect-exit: N` comment, defaulting to 0.
  function(oskel_add_script_test name script)
    set(expected 0)
    set(expected_message "")
    # A fixture declares its expectations in the leading comment block, so the
    # same script documents why it fails and the runner can check it.
    file(STRINGS "${script}" header_lines LIMIT_COUNT 3)
    foreach(line IN LISTS header_lines)
      if(line MATCHES "^[ \t]*//")
        string(REGEX MATCH "expect-exit:[ \t]*([0-9]+)" declared_exit "${line}")
        if(declared_exit)
          set(expected "${CMAKE_MATCH_1}")
        endif()
        string(REGEX MATCH "expect-message:[ \t]*(.+)$" declared_message "${line}")
        if(declared_message)
          set(expected_message "${CMAKE_MATCH_1}")
        endif()
      endif()
    endforeach()
    add_test(NAME "${name}"
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${script}"
        "-DEXPECTED_EXIT=${expected}"
        "-DEXPECTED_MESSAGE=${expected_message}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_oskel_case.cmake")
  endfunction()

  # Registers one C++ test. The test file is `tests/<name>.cpp`; it links
  # against `oskel_lib` so it does not repeat the source list.
  # Run from the repository root so a test can read fixtures by their path
  # relative to the root (e.g. `tests/modules/util.oskl`).
  function(oskel_add_cpp_test name)
    add_executable(${name} "${CMAKE_CURRENT_SOURCE_DIR}/tests/${name}.cpp")
    target_link_libraries(${name} PRIVATE oskel_lib)
    target_compile_options(${name} PRIVATE ${OSKEL_WARNINGS})
    add_test(NAME ${name} COMMAND ${name}
      WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
  endfunction()

  # --- GoogleTest unit suite (tests/unit/*.cpp) ---
  # New C++ unit tests use GoogleTest: a failed check prints the file, the
  # line, the expectation and both values, and nothing is compiled out in
  # Release. The assert-based suites above stay where they are; a file moves
  # here when it is migrated.
  option(OSKEL_GTEST "Build the GoogleTest unit suite (fetches GoogleTest when it is missing)" ON)
  if(OSKEL_GTEST)
    find_package(GTest QUIET)
    if(NOT GTest_FOUND)
      include(FetchContent)
      set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
      set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
      set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
      FetchContent_Declare(googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG v1.15.2
        GIT_SHALLOW TRUE)
      FetchContent_MakeAvailable(googletest)
    endif()
    file(GLOB OSKEL_GTEST_SOURCES CONFIGURE_DEPENDS
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/*.cpp")
    add_executable(oskel_gtest ${OSKEL_GTEST_SOURCES})
    target_link_libraries(oskel_gtest PRIVATE oskel_lib GTest::gtest_main)
    target_compile_options(oskel_gtest PRIVATE ${OSKEL_WARNINGS})
    add_test(NAME oskel.gtest COMMAND oskel_gtest
      WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
  endif()

  # The numbered test files carry a topic number; two files cannot share one.
  add_test(NAME oskel.test_names
    COMMAND ${CMAKE_COMMAND} "-DROOT=${CMAKE_CURRENT_SOURCE_DIR}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_test_names.cmake")

  # `tests/fuzz/gen_program.py` prints well-typed programs from a grammar, so a
  # rejection or a crash is a compiler bug rather than a bad input. Every seed
  # must compile, run, and print the same thing under the AOT backend; the
  # second half needs an image this host can execute.
  set(OSKEL_GENERATED_NATIVE OFF)
  if((WIN32 OR CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$") AND
     NOT CMAKE_CXX_FLAGS MATCHES "-fsanitize")
    set(OSKEL_GENERATED_NATIVE ON)
  endif()
  add_test(NAME oskel.generated_programs
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL=$<TARGET_FILE:oskel>"
      "-DROOT=${CMAKE_CURRENT_SOURCE_DIR}"
      "-DSEEDS=40"
      "-DNATIVE=${OSKEL_GENERATED_NATIVE}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_generated_programs.cmake")

  # --- C++ tests (one line each) ---
  oskel_add_cpp_test(compiler_test)
  oskel_add_cpp_test(lexer_test)
  oskel_add_cpp_test(format_test)
  oskel_add_cpp_test(docs_test)
  oskel_add_cpp_test(annotations_test)
  add_executable(frontend_c_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/frontend_c_test.cpp")
  target_link_libraries(frontend_c_test PRIVATE oskel_frontend_c)
  target_compile_options(frontend_c_test PRIVATE ${OSKEL_WARNINGS})
  add_test(NAME frontend_c_test COMMAND frontend_c_test
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$" AND
     NOT CMAKE_CXX_FLAGS MATCHES "-fsanitize")
    add_test(NAME oskel.frontend_c_spike
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKELC=$<TARGET_FILE:oskelc>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tools/lsp/spike/check.oskl"
        "-DOSKEL_LIB_DIR=$<TARGET_FILE_DIR:oskel_frontend_c>"
        "-DOSKEL_LIB_NAME=oskel-frontend"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_frontend_c_spike.cmake")
  endif()
  add_executable(lsp_json_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/lsp_json_test.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/lsp_json.cpp")
  target_include_directories(lsp_json_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tools")
  target_compile_options(lsp_json_test PRIVATE ${OSKEL_WARNINGS})
  add_test(NAME lsp_json_test COMMAND lsp_json_test
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
  add_test(NAME oskel.check_json
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL=$<TARGET_FILE:oskel>"
      "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/check_json_case"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_check_json_case.cmake")
  add_test(NAME oskel.fmt_cli
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_FMT=$<TARGET_FILE:oskel-fmt>"
      "-DOSKEL=$<TARGET_FILE:oskel>"
      "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/fmt"
      "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/fmt_case"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_fmt_case.cmake")
  # The corpus a contributor edits stays formatted. This is the gate, so a pull
  # request that leaves a file unformatted fails the suite instead of review.
  add_test(NAME oskel.fmt_corpus
    COMMAND $<TARGET_FILE:oskel-fmt> --check std examples tools/oskelp/src
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
  add_test(NAME oskel.lsp_cli
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_LSP=$<TARGET_FILE:oskel-lsp>"
      "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_lsp_case.cmake")
  if(OSKEL_LSP_OSKL_ENABLED)
    add_test(NAME oskel.lsp_oskl
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_LSP=${OSKEL_LSP_OSKL_BINARY}"
        "-DOSKEL_LIB_DIR=$<TARGET_FILE_DIR:oskel_frontend_c>"
        "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_lsp_case.cmake")
    set(OSKEL_LSP_INSTALL_CONFIG)
    if(CMAKE_CONFIGURATION_TYPES)
      set(OSKEL_LSP_INSTALL_CONFIG "-DOSKEL_CONFIG=$<CONFIG>")
    endif()
    add_test(NAME oskel.lsp_install
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_BUILD_DIR=${CMAKE_BINARY_DIR}"
        "-DOSKEL_INSTALL_DIR=${CMAKE_CURRENT_BINARY_DIR}/lsp-install"
        "-DOSKEL_EXE_SUFFIX=${CMAKE_EXECUTABLE_SUFFIX}"
        ${OSKEL_LSP_INSTALL_CONFIG}
        "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_lsp_install_case.cmake")
  endif()
  oskel_add_cpp_test(module_test)
  oskel_add_cpp_test(vm_test)
  oskel_add_cpp_test(jit_test)
  oskel_add_cpp_test(value_test)
  oskel_add_cpp_test(repl_test)
  oskel_add_cpp_test(liveness_test)
  oskel_add_cpp_test(register_plan_test)
  oskel_add_cpp_test(codegen_test)
  oskel_add_cpp_test(parse_float_test)
  oskel_add_cpp_test(mathlib_test)
  oskel_add_cpp_test(arena_test)
  oskel_add_cpp_test(elf_test)
  oskel_add_cpp_test(arm64_codegen_test)
  oskel_add_cpp_test(arm64_object_test)
  oskel_add_cpp_test(arm64_lower_test)
  oskel_add_cpp_test(arm64_runtime_test)
  oskel_add_cpp_test(object_test)
  oskel_add_cpp_test(link_test)
  oskel_add_cpp_test(link_pe_test)
  add_test(NAME oskel.aot_unwind
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_aot_unwind.cmake"
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
  oskel_add_cpp_test(link_macho_test)
  oskel_add_cpp_test(link_macho_arm64_test)
  oskel_add_cpp_test(archive_test)
  if(APPLE)
    add_test(NAME oskel.build_hosted_own_macos
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_hosted_own_macos"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_hello.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_own_macos.cmake")
  endif()

  # PHASE 10.3a: the own linker emits a PE32+ image on Windows. The fixture is
  # a plain `print`, so the test exercises the UCRT imports and the generated
  # `_start` end to end.
  if(WIN32)
    add_test(NAME oskel.build_hosted_own_windows
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_hosted_own_windows"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_link_windows.oskl"
        "-DOSKEL_EXPECTED_OUTPUT=windows own linker"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_own_windows.cmake")
    # PHASE 10.3b.3: `_start` obtains argc/argv with `__getmainargs`; the
    # quoted argument with a space survives as one element.
    add_test(NAME oskel.build_hosted_own_windows_args
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_hosted_own_windows_args"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_link_windows_args.oskl"
        "-DOSKEL_EXPECTED_OUTPUT=2 <one><two words>"
        "-DOSKEL_ARGS=one;two words"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_own_windows.cmake")
    # The hosted arena grows with the UCRT's `malloc`, a different thunk from the
    # freestanding `VirtualAlloc` one, so the same allocation-heavy fixture runs
    # here too.
    add_test(NAME oskel.build_hosted_own_windows_arena_growth
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_hosted_own_windows_arena_growth"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_arena_growth.oskl"
        "-DOSKEL_EXPECTED_OUTPUT=arena 19999900000 200000 abcd 449985000 30000"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_own_windows.cmake")
  endif()
  oskel_add_cpp_test(pe_test)
  oskel_add_cpp_test(lower_test)
  oskel_add_cpp_test(bytecode_io_test)
  oskel_add_cpp_test(freestanding_test)
  oskel_add_cpp_test(bare_metal_test)
  # The boot cases finish in 6-11 s on every runner. A hung emulator used to
  # burn the 1500 s default and turn one QEMU regression into a 25-minute job,
  # so the test carries its own ceiling.
  set_tests_properties(bare_metal_test PROPERTIES TIMEOUT 300)

  # `lookupSymbol` must find a DLL loaded after startup on Windows and a symbol
  # the executable itself defines on POSIX. The Windows path loads the DLL CMake
  # builds beside it; the POSIX path looks up a C function in the test binary.
  add_executable(platform_lookup_test
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/platform_lookup_test.cpp")
  target_link_libraries(platform_lookup_test PRIVATE oskel_lib)
  target_compile_options(platform_lookup_test PRIVATE ${OSKEL_WARNINGS})
  if(WIN32)
    add_library(oskel_lookup_test_dll SHARED
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/platform_lookup_dll.cpp")
    add_dependencies(platform_lookup_test oskel_lookup_test_dll)
    add_test(NAME platform_lookup_test
      COMMAND platform_lookup_test "$<TARGET_FILE:oskel_lookup_test_dll>"
      WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
  else()
    # The test defines its own C symbol and looks it up through the same
    # `dlsym(RTLD_DEFAULT)` path; `ENABLE_EXPORTS` puts it in the dynamic
    # symbol table.
    set_target_properties(platform_lookup_test PROPERTIES ENABLE_EXPORTS ON)
    add_test(NAME platform_lookup_test
      COMMAND platform_lookup_test
      WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
  endif()

  # The binding generator is a standalone tool, not part of `oskel_lib`, so its
  # unit test links `bindgen_lib` directly instead of the helper above.
  add_executable(bindgen_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/bindgen_test.cpp")
  target_link_libraries(bindgen_test PRIVATE bindgen_lib)
  target_compile_options(bindgen_test PRIVATE ${OSKEL_WARNINGS})
  add_test(NAME bindgen_test COMMAND bindgen_test
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

  # The linter's unit test links `oskelint_lib`, which pulls the engine for
  # `builtinNames()` (a `VM` is built and its globals read; no program runs).
  add_executable(oskelint_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/oskelint_test.cpp")
  target_link_libraries(oskelint_test PRIVATE oskelint_lib)
  target_compile_options(oskelint_test PRIVATE ${OSKEL_WARNINGS})
  add_test(NAME oskelint_test COMMAND oskelint_test
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

  # End-to-end: the tool itself on a real file, so the CLI wiring (argument
  # parsing, the exit codes, the formatted line) is covered too.
  add_test(NAME oskelint.cli
    COMMAND ${CMAKE_COMMAND}
      "-DOSKELINT_EXE=$<TARGET_FILE:oskelint>"
      "-DOSKELINT_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_builtin_shadow.oskl"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_oskelint_cli.cmake")

  # The tree is lint-clean: every `.oskl` under `std/`, `examples/` and the
  # Oskel package manager, on every platform the suite runs on. The rule that
  # accumulates is `var-never-reassigned`; `builtin-shadow` is advisory because
  # the standard library names wrappers after the builtins they expose.
  add_test(NAME oskelint.clean_tree
    COMMAND ${CMAKE_COMMAND}
      "-DOSKELINT_EXE=$<TARGET_FILE:oskelint>"
      "-DROOT=${CMAKE_CURRENT_SOURCE_DIR}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_oskelint_clean.cmake")

  # End-to-end: run the `bindgen` binary on a header, then feed the generated
  # module back to `oskel -c`, so the tool and the compiler cannot drift apart.
  add_test(NAME bindgen.end_to_end
    COMMAND ${CMAKE_COMMAND}
      "-DBINDGEN_EXE=$<TARGET_FILE:bindgen>"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DBINDGEN_HEADER=${CMAKE_CURRENT_SOURCE_DIR}/tests/bindgen/sample.h"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_bindgen_case.cmake")

  # `--target` selects the C data model for `long`/`wchar_t`; the module it
  # produces must still compile.
  add_test(NAME bindgen.target
    COMMAND ${CMAKE_COMMAND}
      "-DBINDGEN_EXE=$<TARGET_FILE:bindgen>"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DBINDGEN_HEADER=${CMAKE_CURRENT_SOURCE_DIR}/tests/bindgen/target.h"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_bindgen_target.cmake")

  # The Skia bridge needs a real Skia root for the shim and the pixel test.
  # Both are opt-in: a checkout without Skia still runs the generator half.
  # The cache variables are declared above, outside `BUILD_TESTING`, because
  # they also build the UI runtime that a release ships.

  # `--cxx` generates the module, the C header and the C++ shim. The generation
  # and `oskel -c` half runs everywhere; the shim compile plus VM/AOT execution
  # is Linux-only (LD_PRELOAD, hosted AOT).
  add_test(NAME cxxbind.generate
    COMMAND ${CMAKE_COMMAND}
      "-DBINDGEN_EXE=$<TARGET_FILE:bindgen>"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DCXX_COMPILER=${CMAKE_CXX_COMPILER}"
      "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
      "-DBUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}/cxxbind-generate"
      "-DRUN_RUNTIME=OFF"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_cxxbind_case.cmake")
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
     CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    add_test(NAME cxxbind.end_to_end
      COMMAND ${CMAKE_COMMAND}
        "-DBINDGEN_EXE=$<TARGET_FILE:bindgen>"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DCXX_COMPILER=${CMAKE_CXX_COMPILER}"
        "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DBUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}/cxxbind-end-to-end"
        "-DRUN_RUNTIME=ON"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_cxxbind_case.cmake")
  endif()

  if(OSKEL_SKIA_FOUND AND
     (CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32 OR
      CMAKE_SYSTEM_NAME STREQUAL "Darwin"))
    set(OSKEL_TEST_SDL3_LIBRARY "")
    set(OSKEL_TEST_SDL3_LINK_LIBRARY "")
    if(TARGET SDL3::SDL3)
      set(OSKEL_TEST_SDL3_LIBRARY "$<TARGET_FILE:SDL3::SDL3>")
      set(OSKEL_TEST_SDL3_LINK_LIBRARY "$<TARGET_LINKER_FILE:SDL3::SDL3>")
    endif()
    # The hosted AOT image is x86-64. The VM half still runs on arm64 macOS;
    # the native half is skipped there because Rosetta is not a test dependency.
    set(OSKEL_SKIA_AOT_RUNNABLE OFF)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
      set(OSKEL_SKIA_AOT_RUNNABLE ON)
    endif()
    set(OSKEL_SKIA_TEST_ARGS
      "-DSKIA_DIR=${OSKEL_SKIA_DIR}"
      "-DSKIA_LIB=${OSKEL_SKIA_LIB}"
      "-DSKIA_LIBS=${OSKEL_SKIA_LIBS}"
      "-DRUN_AOT=${OSKEL_SKIA_AOT_RUNNABLE}")
    if(TARGET skia_shim)
      list(APPEND OSKEL_SKIA_TEST_ARGS
        "-DSKIA_SHIM=$<TARGET_FILE:skia_shim>"
        "-DSKIA_SHIM_LINK=$<TARGET_LINKER_FILE:skia_shim>")
    endif()
    add_test(NAME cxxbind.skia
      COMMAND ${CMAKE_COMMAND}
        "-DBINDGEN_EXE=$<TARGET_FILE:bindgen>"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DCXX_COMPILER=${CMAKE_CXX_COMPILER}"
        "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DBUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}/cxxbind-skia"
        ${OSKEL_SKIA_TEST_ARGS}
        "-DSDL3_FOUND=${OSKEL_SDL3_FOUND}"
        "-DSDL3_LIBRARY=${OSKEL_TEST_SDL3_LIBRARY}"
        "-DSDL3_LINK_LIBRARY=${OSKEL_TEST_SDL3_LINK_LIBRARY}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_skia_case.cmake")
  endif()

  # End-to-end: the real binary through new/check/build/run/test, a path
  # dependency, --locked, a cycle, a failing test, clean and init. The AOT
  # backend only runs on an x86-64 host (Linux, Windows and Intel macOS), so
  # the native half of the test is gated the same way as the `oskel build`
  # fixtures.
  if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32 OR
      CMAKE_SYSTEM_NAME STREQUAL "Darwin") AND
     CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    set(OSKELP_AOT_RUNNABLE ON)
  else()
    set(OSKELP_AOT_RUNNABLE OFF)
  endif()
  add_test(NAME oskelp.end_to_end
    COMMAND ${CMAKE_COMMAND}
      "-DOSKELP_EXE=$<TARGET_FILE:oskelp>"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
      "-DOSKEL_AOT_RUNNABLE=${OSKELP_AOT_RUNNABLE}"
      "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/oskelp-e2e"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_oskelp_case.cmake")

  # Documentation comments are a front-end feature and both entry points are
  # portable, so these run on every platform the engine builds on. The first
  # pins the JSON model `oskeldoc` consumes; the second proves the comment is
  # erased before the `.oskc` image and never changes the bytecode.
  add_test(NAME oskel.docs_json
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/docs_json"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/docs_json.cmake")

  # The user annotations model: every `@interface` with its defaults resolved
  # and every use with its arguments folded, so a processor can read what the
  # parser validated instead of parsing Oskel again.
  add_test(NAME oskel.annotations_json
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKELC=$<TARGET_FILE:oskelc>"
      "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/annotations_json"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/annotations_json.cmake")

  add_test(NAME oskel.docs_erasure
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
      "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/docs_erasure"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/docs_erasure.cmake")

  # The tool itself: the launcher runs the Oskel implementation on the VM, so
  # this is portable and runs on every platform the engine builds on.
  add_test(NAME oskeldoc.end_to_end
    COMMAND ${CMAKE_COMMAND}
      "-DOSKELDOC_EXE=$<TARGET_FILE:oskeldoc>"
      "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
      "-DOSKEL_EXPECTED_VERSION=${PROJECT_VERSION}"
      "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/oskeldoc-e2e"
      "-DFIXTURE=tests/docs/docs_sample.oskl"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_oskeldoc_case.cmake"
      WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

  # `docs/std` is the checked-in tree of the standard library's own doc
  # comments. The test re-renders it and compares every page, so a comment
  # edited without regenerating fails, and so does a page no module produces.
  # Regenerate with `./build/oskeldoc --out docs/std std`.
  add_test(NAME std_docs
    COMMAND ${CMAKE_COMMAND}
      "-DOSKELDOC_EXE=$<TARGET_FILE:oskeldoc>"
      "-DROOT=${CMAKE_CURRENT_SOURCE_DIR}"
      "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/std-docs"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_std_docs.cmake"
      WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

  add_test(NAME version_consistency_oskeldoc
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_EXE=$<TARGET_FILE:oskeldoc>"
      "-DOSKEL_EXPECTED_VERSION=${PROJECT_VERSION}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_version.cmake")

  # The Oskel implementation's own suite, run through the bootstrap launcher.
  # `run_oskelp_case` exercises the same binary end to end; this test keeps the
  # module-level suite (`manifest`, `arguments`, `lockfile`, `registry`,
  # `workspace`, `cache`) in the main run.
  add_test(NAME oskelp.oskl_suite
    COMMAND "$<TARGET_FILE:oskelp>" test
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/tools/oskelp")
  # `oskelp test` writes its per-test runner under `<package>/target/tests` and
  # removes it again, so two runs of the suite in one tree delete each other's
  # files: the loser reports `oskel: cannot read file` and then a failing
  # `remove`. The two suites share the directory, so they must not overlap.
  set_tests_properties(oskelp.oskl_suite PROPERTIES RESOURCE_LOCK oskelp_target)

  # The same suite through a hosted AOT image, so the implementation stays
  # buildable by the compiler it drives. Skipped where the x86-64 image cannot
  # run.
  add_test(NAME oskelp.oskl_native
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_TEST_NAME=oskelp.oskl_native"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
      "-DPROJECT_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tools/oskelp"
      "-DAOT_RUNNABLE=${OSKELP_AOT_RUNNABLE}"
      "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/oskelp-oskl-native"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_oskelp_oskl.cmake")
  set_tests_properties(oskelp.oskl_native PROPERTIES RESOURCE_LOCK oskelp_target)

  # End-to-end: the complete `examples/ledger` project. It runs the demo and
  # the project's tests, exercises the file-backed commands, and compares the
  # native trial balance with the VM's when the AOT backend can run here.
  add_test(NAME oskelp.example_ledger
    COMMAND ${CMAKE_COMMAND}
      "-DOSKELP_EXE=$<TARGET_FILE:oskelp>"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
      "-DOSKEL_AOT_RUNNABLE=${OSKELP_AOT_RUNNABLE}"
      "-DEXAMPLE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/examples/ledger"
      "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/example-ledger"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_example_ledger.cmake")

  # End-to-end: the complete `examples/osklog` project. It runs the project's
  # unit tests, builds the CLI and compares the native queries with the VM's.
  add_test(NAME oskelp.example_osklog
    COMMAND ${CMAKE_COMMAND}
      "-DOSKELP_EXE=$<TARGET_FILE:oskelp>"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
      "-DOSKEL_AOT_RUNNABLE=${OSKELP_AOT_RUNNABLE}"
      "-DOSKEL_TEST_NAME=oskelp.example_osklog"
      "-DOSKEL_CC=${OSKEL_HOSTED_CC}"
      "-DEXAMPLE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/examples/osklog"
      "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/example-osklog"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_example_osklog.cmake")
  set_tests_properties(oskelp.example_osklog PROPERTIES TIMEOUT 600)

  # End-to-end: the complete `examples/baremetal-hello` project. It checks and
  # tests the project through `oskelp`, builds the multiboot image and, when
  # QEMU is available, boots it and checks the serial report.
  add_test(NAME oskelp.example_baremetal
    COMMAND ${CMAKE_COMMAND}
      "-DOSKELP_EXE=$<TARGET_FILE:oskelp>"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
      "-DEXAMPLE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/examples/baremetal-hello"
      "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/example-baremetal"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_example_baremetal.cmake")
  set_tests_properties(oskelp.example_baremetal PROPERTIES TIMEOUT 180)

  # --- REPL scripted test (clear) ---
  add_test(NAME repl.clear
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DREPL_INPUT=${CMAKE_CURRENT_SOURCE_DIR}/tests/repl/clear.in"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_repl_case.cmake")

  # --- REPL scripted test (declarations and expressions) ---
  add_test(NAME repl.entries
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DREPL_INPUT=${CMAKE_CURRENT_SOURCE_DIR}/tests/repl/entries.in"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_repl_entries.cmake")

  # --- Compiler boundary check (DEVELOPMENT.md toolchain boundary) ---
  # Every source `oskelc` compiles: core plus front end.
  add_test(NAME compiler_boundary
    COMMAND ${CMAKE_COMMAND}
      -DROOT=${CMAKE_CURRENT_SOURCE_DIR}
      "-DFRONTEND_SOURCES=${OSKEL_CORE_SOURCES};${OSKEL_FRONTEND_SOURCES}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_compiler_boundary.cmake")

  # --- The VS Code extension matches the language ---
  # The grammar keeps its own keyword/type/builtin lists, so it rots whenever the
  # language grows a word. The check derives the vocabulary from the lexer, the
  # type names in `ast.h` and the builtin registry, and also rejects syntax the
  # lexer never produces. It reads the repository only, so it runs everywhere.
  add_test(NAME vscode_grammar
    COMMAND ${CMAKE_COMMAND}
      -DROOT=${CMAKE_CURRENT_SOURCE_DIR}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_vscode_grammar.cmake")

  # --- The VS Code snippets compile ---
  # The grammar check proves the extension does not highlight a word the
  # language lacks; this one proves the snippets do not emit one. Each body is
  # expanded the way VS Code expands it and fed to the compiler with `-c`, so a
  # snippet that drifts (a `defer` without a block, a `case` label that is not a
  # literal) fails the suite instead of shipping.
  add_test(NAME vscode_snippets
    COMMAND ${CMAKE_COMMAND}
      -DROOT=${CMAKE_CURRENT_SOURCE_DIR}
      -DOSKEL=$<TARGET_FILE:oskel>
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_vscode_snippets.cmake")

  # --- The VS Code extension reports the compiler's own diagnostics ---
  # `editors/vscode` is no longer declaration-only: on save it runs `oskel -c`
  # and publishes the output as editor diagnostics. The parser that turns the
  # compiler's stderr into a range is pure text in, plain objects out (it does
  # not import `vscode`), so `node --test` drives it without an editor, and
  # `node --check` covers the file that does import it. Node is not a build
  # dependency of the engine, so the check skips where it is absent.
  add_test(NAME vscode_diagnostics
    COMMAND ${CMAKE_COMMAND}
      -DROOT=${CMAKE_CURRENT_SOURCE_DIR}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_vscode_diagnostics.cmake")

  # --- The NetBeans module matches the language and the VS Code extension ---
  # `editors/netbeans` is a second editor for the same grammar. Building it needs
  # the NetBeans harness, so it is not part of this suite; what is checked here
  # is everything that drifts silently: the grammar copy is byte for byte the VS
  # Code one, the MIME type agrees across the Java sources, the resolver and the
  # layer, every code template expands to code the compiler accepts, the template
  # set covers every VS Code snippet, and the module's NetBeans-free classes are
  # compiled and run against the real compiler (the diagnostics parser is fed the
  # compiler's own caret, which pins the UTF-8 column to the character column).
  # The last step needs a JDK; without one the check reports the skip and the
  # remaining assertions still run.
  add_test(NAME netbeans_module
    COMMAND ${CMAKE_COMMAND}
      -DROOT=${CMAKE_CURRENT_SOURCE_DIR}
      -DOSKEL=$<TARGET_FILE:oskel>
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_netbeans_module.cmake")

  # --- The language reference's sections agree with themselves ---
  # `docs/language.md` numbers every section and nothing else reads those
  # numbers, so a duplicate, a section left under the wrong chapter, a `§N.M`
  # reference to a heading that does not exist and a table-of-contents anchor
  # that dropped the heading's `(partial)` all ship silently. The check
  # re-derives the numbers from the headings and tests those four cases; it is
  # standard-library Python and reads the repository only, so it runs everywhere.
  add_test(NAME docs_sections
    COMMAND ${CMAKE_COMMAND}
      -DROOT=${CMAKE_CURRENT_SOURCE_DIR}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_docs_sections.cmake")

  # Python's `zstandard` is the reference implementation: our frames must
  # decode there, and its frames must decode here.
  add_test(NAME oskel.zstd_interop_python
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_OURS=${CMAKE_CURRENT_SOURCE_DIR}/tests/zstd_interop_ours.oskl"
      "-DOSKEL_THEIRS=${CMAKE_CURRENT_SOURCE_DIR}/tests/zstd_interop_theirs.oskl"
      "-DOSKEL_CHECK=${CMAKE_CURRENT_SOURCE_DIR}/tests/check_zstd_interop.py"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_zstd_interop.cmake")
  # The encoder's frames must decode in the reference implementation, and the
  # compressible inputs must really shrink.
  add_test(NAME oskel.zstd_encoder_interop_python
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/zstd_encode_interop.oskl"
      "-DOSKEL_CHECK=${CMAKE_CURRENT_SOURCE_DIR}/tests/check_zstd_encoder_interop.py"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_zstd_encoder_interop.cmake")
  # Python's `xml.etree` is the reference for the XML layer: the same document
  # must produce the same tree, and our serialisation must parse back to it.
  add_test(NAME oskel.xml_interop_python
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/xml_interop.oskl"
      "-DOSKEL_CHECK=${CMAKE_CURRENT_SOURCE_DIR}/tests/check_xml_interop.py"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_xml_interop.cmake")
  # Python's `tarfile` is the reference for the archive layer: our archives
  # must read there, and its archives must read here.
  add_test(NAME oskel.tar_interop_python
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_OURS=${CMAKE_CURRENT_SOURCE_DIR}/tests/tar_interop_ours.oskl"
      "-DOSKEL_THEIRS=${CMAKE_CURRENT_SOURCE_DIR}/tests/tar_interop_theirs.oskl"
      "-DOSKEL_CHECK=${CMAKE_CURRENT_SOURCE_DIR}/tests/check_tar_interop.py"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_tar_interop.cmake")
  # Python's `zipfile` is the reference for the archive layer: our archives
  # must read there, and its archives must read here.
  add_test(NAME oskel.zip_interop_python
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_OURS=${CMAKE_CURRENT_SOURCE_DIR}/tests/zip_interop_ours.oskl"
      "-DOSKEL_THEIRS=${CMAKE_CURRENT_SOURCE_DIR}/tests/zip_interop_theirs.oskl"
      "-DOSKEL_CHECK=${CMAKE_CURRENT_SOURCE_DIR}/tests/check_zip_interop.py"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_zip_interop.cmake")
  # The encoder's streams are decoded by Python's gzip/zlib, an independent
  # implementation: a round trip through our own decoder cannot see a bitstream
  # that is valid only to us.
  add_test(NAME oskel.compress_interop_python
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/compress_interop.oskl"
      "-DOSKEL_CHECK=${CMAKE_CURRENT_SOURCE_DIR}/tests/check_compress_interop.py"
      "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_compress_interop.cmake")

  # --- The icons match their generator, and every package ships them ---
  # `assets/make-icons.py` renders the PNGs, the Windows `.ico`, the macOS
  # `.icns` and the editor's SVGs from one piece of geometry. An asset edited by
  # hand, or a packaging script that stops installing it, is invisible until the
  # platform that builds it fails, so the check re-renders and also reads the
  # installer, the Linux/macOS scripts and the editor manifest. It needs Python 3
  # and reads the repository only, so it runs on every runner.
  add_test(NAME icons
    COMMAND ${CMAKE_COMMAND}
      -DROOT=${CMAKE_CURRENT_SOURCE_DIR}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_icons.cmake")

  # --- The backlog dashboard matches its generator ---
  # `docs/BACKLOG.md` opens with the count of active items per priority and per
  # area. It is rendered by `tools/backlog_dashboard.py`; a hand edit or a new
  # item that was not re-rendered makes the table lie about where the work is,
  # so the check regenerates it and compares. It also fails on an active item
  # without a `[P0]`..`[P3]` tag, which the backlog header promises.
  add_test(NAME backlog_dashboard
    COMMAND ${CMAKE_COMMAND}
      -DROOT=${CMAKE_CURRENT_SOURCE_DIR}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_backlog_dashboard.cmake")

  # --- The backlog's item numbers are unambiguous ---
  # A `§N #M` reference resolves in the active list first and in the closed
  # index after it, so a number answered by both files (or twice inside one
  # section) makes the reference ambiguous, and a renumbering sweep leaves the
  # stale ones behind. `tools/backlog_numbers.py` checks all three.
  add_test(NAME backlog_numbers
    COMMAND ${CMAKE_COMMAND}
      -DROOT=${CMAKE_CURRENT_SOURCE_DIR}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_backlog_numbers.cmake")

  # --- `oskelc` links no interpreter ---
  # The include graph is checked above; this one checks the *archive* `oskelc`
  # links, not the linked binary: an unreferenced runtime object sitting in
  # `liboskel_frontend.a` never reaches the executable, so a symbol check on the
  # binary cannot see it. `nm` is a POSIX tool, so the test is skipped where it
  # is absent.
  add_test(NAME oskelc_has_no_vm
    COMMAND ${CMAKE_COMMAND}
      "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
      "-DOSKELD_EXE=$<TARGET_FILE:oskelld>"
      "-DFRONTEND_ARCHIVE=$<TARGET_FILE:oskel_frontend>"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_oskelc_no_vm.cmake")

  # --- `oskel` links no AOT backend ---
  # The mirror of `oskelc_has_no_vm`: the development engine runs the VM, and
  # `oskel build` starts `oskelc` instead of lowering bytecode itself. `CodeGen`
  # stays out of the list on purpose -- the JIT and the FFI trampoline share the
  # assembler -- but the lowering, the object writers and the linkers must not
  # be linked in. `nm` is a POSIX tool, so the test is skipped where it is
  # absent.
  add_test(NAME oskel_has_no_aot_backend
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_oskel_no_aot.cmake")

  # --- Every builtin exists in both engines ---
  # A builtin registered by `registerBuiltins` but not seeded into the AOT chunk
  # runs in the VM and fails `oskel build`. Each engine is self-consistent, so
  # only a check that reads both registries can see the gap (AGENTS.md: "VM/AOT
  # parity is part of every feature"). The names that are VM-only on purpose are
  # listed in the script and tracked in BACKLOG §6 item 25.
  add_test(NAME builtin_parity
    COMMAND ${CMAKE_COMMAND}
      -DROOT=${CMAKE_CURRENT_SOURCE_DIR}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_builtin_parity.cmake")

  # --- Every bound method exists in every engine ---
  # The vocabulary is `include/native/methods.h`; the WebAssembly table is
  # pinned to it by a `static_assert` and the x86-64 display tables are
  # generated from it, but the VM's four binders are code, so only a check that
  # reads them can see a method added on one side only.
  add_test(NAME method_parity
    COMMAND ${CMAKE_COMMAND}
      -DROOT=${CMAKE_CURRENT_SOURCE_DIR}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_method_parity.cmake")

  # --- Every runtime message is spelled once ---
  # A runtime error is observable through `pcall`, so the three engines must
  # word it identically (AGENTS.md). The text lives in
  # `include/native/messages.h`; a quoted copy in an engine is how the wording
  # drifted before.
  add_test(NAME message_parity
    COMMAND ${CMAKE_COMMAND}
      -DROOT=${CMAKE_CURRENT_SOURCE_DIR}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_message_parity.cmake")

  # --- The builtin catalogue and the three engines ---
  # `include/native/builtins.h` is the single name list; every engine writes
  # those names by hand, and a name added to one engine only is a run-time
  # failure on the other (WebAssembly seeds a missing builtin as a trap).
  add_test(NAME builtin_catalogue
    COMMAND ${CMAKE_COMMAND}
      -DROOT=${CMAKE_CURRENT_SOURCE_DIR}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_builtin_catalogue.cmake")

  # --- `oskelc --dump-liveness` is a front-end-only query ---
  add_test(NAME dump_liveness
    COMMAND ${CMAKE_COMMAND}
      -DOSKELC=$<TARGET_FILE:oskelc>
      -DROOT=${CMAKE_CURRENT_SOURCE_DIR}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/dump_liveness.cmake")

  # --- Version consistency: `oskel --version` matches the declared version ---
  add_test(NAME version_consistency
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_EXPECTED_VERSION=${PROJECT_VERSION}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_version.cmake")

  # `oskelc` prints the same version from the same header; a hard-coded literal
  # in `src/oskelc.cpp` would otherwise ship unnoticed.
  add_test(NAME version_consistency_oskelc
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_EXE=$<TARGET_FILE:oskelc>"
      "-DOSKEL_EXPECTED_VERSION=${PROJECT_VERSION}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_version.cmake")

  add_test(NAME version_consistency_oskelld
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_EXE=$<TARGET_FILE:oskelld>"
      "-DOSKEL_EXPECTED_VERSION=${PROJECT_VERSION}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_version.cmake")

  # --- Installed layout: `std/` ships with the binary and resolves ---
  add_test(NAME install_stdlib
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
      "-DOSKEL_BUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
      "-DOSKEL_EXE_SUFFIX=${CMAKE_EXECUTABLE_SUFFIX}"
      "-DOSKEL_EXPECT_UI=${OSKEL_SKIA_FOUND}"
      "-DOSKEL_UI_TEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/cxxbind/skia_ui_test.oskl"
      "-DOSKEL_PIXEL=${CMAKE_CURRENT_SOURCE_DIR}/tests/cxxbind/pixel.png"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/21_std_math.oskl"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/install_stdlib.cmake")

  # --- SDL3 bindings (`std/internal/sdl.oskl`) ---
  # The module is always installed; these tests need the development engine to
  # have SDL3 loaded, which CMake arranges above when it finds the library.
  # `run_sdl_case.cmake` sets SDL_VIDEODRIVER=dummy, so no display is needed.
  # The hosted fixture runs on x86-64 Linux, Windows and Intel macOS; the
  # macOS arm64 runner has no x86-64 AOT image to execute.
  add_test(NAME sdl.bindgen
    COMMAND ${CMAKE_COMMAND}
      "-DBINDGEN=$<TARGET_FILE:bindgen>"
      "-DHEADER=${CMAKE_CURRENT_SOURCE_DIR}/bindings/sdl/sdl3_subset.h"
      "-DMODULE=${CMAKE_CURRENT_SOURCE_DIR}/std/internal/sdl.oskl"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_sdl_bindings.cmake")
  if(OSKEL_SDL3_FOUND)
    add_test(NAME sdl.bindings
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/sdl_bindings.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_sdl_case.cmake")
    if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32 OR
        CMAKE_SYSTEM_NAME STREQUAL "Darwin") AND
       CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
      set(OSKEL_TEST_SDL3_LIBRARY_DIR "")
      if(TARGET SDL3::SDL3)
        set(OSKEL_TEST_SDL3_LIBRARY_DIR
            "$<TARGET_LINKER_FILE_DIR:SDL3::SDL3>")
      endif()
      add_test(NAME oskel.build_hosted_sdl
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_hosted_sdl"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/sdl_bindings.oskl"
          "-DCXX_COMPILER=${CMAKE_CXX_COMPILER}"
          "-DSDL3_LIBRARY_DIR=${OSKEL_TEST_SDL3_LIBRARY_DIR}"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_sdl.cmake")
    endif()
  endif()

  # --- Hosted TCP sockets (`std/internal/net.oskl` / `net.windows.oskl`) ---
  # The binding is `extern "C"` over the host, so the hosted AOT image needs a C
  # toolchain. The loopback fixture needs no external network and no thread.
  if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME STREQUAL "Darwin"
      OR CMAKE_SYSTEM_NAME STREQUAL "Windows") AND
     CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    add_test(NAME oskel.build_hosted_net_sockets
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_hosted_net_sockets"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/131_net_sockets.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
    set_tests_properties(oskel.build_hosted_net_sockets PROPERTIES TIMEOUT 60)
  endif()
  # The asynchronous half parks in `entry.wait`: `poll(2)` on POSIX and
  # `WSAPoll` on Windows, so the same fixture runs on all three platforms.
  if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME STREQUAL "Darwin"
      OR CMAKE_SYSTEM_NAME STREQUAL "Windows") AND
     CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    add_test(NAME oskel.build_hosted_net_async
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_hosted_net_async"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/134_net_async.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
    set_tests_properties(oskel.build_hosted_net_async PROPERTIES TIMEOUT 60)
  endif()

  # --- Hosted link: probe the host toolchain instead of hardcoding one ---
  if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME STREQUAL "Darwin") AND
     CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    add_test(NAME oskel.hosted_compiler_detection
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.hosted_compiler_detection"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_REAL_CC=${OSKEL_HOSTED_CC}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted_compiler_detection.cmake")
    set_tests_properties(oskel.hosted_compiler_detection PROPERTIES TIMEOUT 60)
  endif()

  # --- `std.http.client`: the transport half over `std.internal.net` ---
  # Same hosted requirement and the same C toolchain; the fixture plays both
  # ends of a loopback connection, so it needs no external server.
  if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME STREQUAL "Darwin"
      OR CMAKE_SYSTEM_NAME STREQUAL "Windows") AND
     CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    add_test(NAME oskel.build_hosted_http_client
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_hosted_http_client"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/132_http_client.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
    # The ASan build compiles the fixture and runs both engines; measured at
    # about 50 s on a warm local cache, so 60 s is too close to the wall.
    set_tests_properties(oskel.build_hosted_http_client PROPERTIES TIMEOUT 180)
  endif()

  # --- SQLite3 bindings (`std/internal/sqlite_bindings.oskl`) ---
  # The generated module and the public wrapper compile on every platform; the
  # runtime tests need the development engine linked against SQLite3.
  add_test(NAME sqlite.bindgen
    COMMAND ${CMAKE_COMMAND}
      "-DBINDGEN=$<TARGET_FILE:bindgen>"
      "-DHEADER=bindings/sqlite/sqlite3_subset.h"
      "-DMODULE=${CMAKE_CURRENT_SOURCE_DIR}/std/internal/sqlite_bindings.oskl"
      "-DWORKING_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_sqlite_bindings.cmake")
  add_test(NAME postgres.bindgen
    COMMAND ${CMAKE_COMMAND}
      "-DBINDGEN=$<TARGET_FILE:bindgen>"
      "-DHEADER=bindings/postgres/libpq_subset.h"
      "-DMODULE=${CMAKE_CURRENT_SOURCE_DIR}/std/internal/postgres_bindings.oskl"
      "-DWORKING_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_postgres_bindings.cmake")
  if(OSKEL_SQLITE_FOUND)
    # `80_std_sqlite` is registered by the script glob below; this is the
    # hosted AOT parity run. It needs an x86-64 host and a C toolchain; the
    # Windows runner has no SQLite3 package, so the block stays on Linux and
    # macOS. `oskel.build_sqlite_freestanding` still runs on Windows.
    if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME STREQUAL "Darwin") AND
       CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
      add_test(NAME oskel.build_hosted_sqlite
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_hosted_sqlite"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/80_std_sqlite.oskl"
          "-DC_COMPILER=${CMAKE_C_COMPILER}"
          "-DCXX_COMPILER=${CMAKE_CXX_COMPILER}"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_sqlite.cmake")
      # `std.database` over the SQLite driver: the same VM/AOT parity, with the
      # standard API exercising prepare/bind/step/transaction on the hosted
      # image.
      add_test(NAME oskel.build_hosted_database
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_hosted_database"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/107_std_database.oskl"
          "-DC_COMPILER=${CMAKE_C_COMPILER}"
          "-DCXX_COMPILER=${CMAKE_CXX_COMPILER}"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_sqlite.cmake")
    endif()
  endif()

  # `std.database` over the PostgreSQL driver: the same VM/AOT parity. It needs
  # libpq, an x86-64 host and a live server named by OSKEL_TEST_POSTGRES_URL;
  # without the URL the fixture prints its skip and the test is not registered
  # here (the VM copy stays in the glob and skips).
  if(OSKEL_POSTGRES_FOUND AND OSKEL_TEST_POSTGRES_URL)
    if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME STREQUAL "Darwin") AND
       CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
      add_test(NAME oskel.build_hosted_postgres
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_hosted_postgres"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/108_std_postgres.oskl"
          "-DC_COMPILER=${CMAKE_C_COMPILER}"
          "-DCXX_COMPILER=${CMAKE_CXX_COMPILER}"
          "-DPostgreSQL_LIBRARY=${PostgreSQL_LIBRARY}"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_postgres.cmake")
      set_tests_properties(oskel.build_hosted_postgres PROPERTIES
        ENVIRONMENT "OSKEL_TEST_POSTGRES_URL=${OSKEL_TEST_POSTGRES_URL}")
    endif()
  endif()

  # The freestanding image has no host, so a used `std.sqlite` symbol must fail
  # with the dedicated message and exit 65, never emit a mis-compiled image.
  if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32) AND
     CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    add_test(NAME oskel.build_sqlite_freestanding
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_sqlite_freestanding"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_sqlite_freestanding.oskl"
        "-DEXPECTED_MESSAGE=memcpy|sqlite3_"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
  endif()

  # The standard database layer is portable; only its SQLite driver is hosted.
  # WebAssembly has no host either, so the same fixture must be refused by the
  # module target with its own message.
  add_test(NAME oskel.build_database_rejects_wasm
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_TEST_NAME=oskel.build_database_rejects_wasm"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_database_freestanding.oskl"
      "-DOSKEL_TARGET=wasm32-freestanding-wasm"
      "-DEXPECTED_MESSAGE=memcpy|sqlite3_"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

  # A freestanding image has no host: the same fixture is refused there too.
  if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32) AND
     CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    add_test(NAME oskel.build_database_freestanding
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_database_freestanding"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_database_freestanding.oskl"
        "-DEXPECTED_MESSAGE=memcpy|sqlite3_"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
  endif()

  # libpq is a host surface too. A used `PQ*` symbol must be refused on a
  # freestanding image and on WebAssembly, with exit 65 and the symbol named.
  if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32) AND
     CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    add_test(NAME oskel.build_postgres_freestanding
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_postgres_freestanding"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_postgres_freestanding.oskl"
        "-DEXPECTED_MESSAGE=PQconnectdb|PQfinish|PQstatus|PQsetClientEncoding|PQexecParams"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
  endif()
  add_test(NAME oskel.build_postgres_rejects_wasm
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_TEST_NAME=oskel.build_postgres_rejects_wasm"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_postgres_freestanding.oskl"
      "-DOSKEL_TARGET=wasm32-freestanding-wasm"
      "-DEXPECTED_MESSAGE=PQconnectdb|PQfinish|PQstatus|PQsetClientEncoding|PQexecParams"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

  # PHASE 10.3f: the arm64 macOS destination. Its lowering, object writer and
  # Mach-O linker are portable, so the image builds on every host -- which is
  # what the byte comparison below pins -- while only an arm64 macOS runner can
  # execute it. macOS has no freestanding image, so the mode is reported rather
  # than silently replaced, exactly as it is for x86-64 macOS.
  # `tests/cross_targets.cmake` covers the four containers one host emits from
  # `native_build_hello.oskl`; the arm64 lowering binds a narrower surface, so
  # it gets its own fixture and script.
  add_test(NAME oskel.cross_targets_arm64
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_TEST_NAME=oskel.cross_targets_arm64"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_arm64.oskl"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cross_targets_arm64.cmake")
  add_test(NAME oskelc.parity_arm64
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_TEST_NAME=oskelc.parity_arm64"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_arm64.oskl"
      "-DOSKEL_TARGET=aarch64-macos-aapcs64"
      "-DOSKEL_LINKER=own"
      "-DOSKEL_NO_RUN=1"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/oskelc_parity.cmake")
  add_test(NAME oskel.build_rejects_arm64_freestanding
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_TEST_NAME=oskel.build_rejects_arm64_freestanding"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_arm64.oskl"
      "-DOSKEL_TARGET=aarch64-macos-aapcs64"
      "-DOSKEL_BUILD_MODE=freestanding"
      "-DEXPECTED_MESSAGE=no freestanding backend for target aarch64-macos-aapcs64"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
  # The execution gate is the arm64 macOS runner, the same way
  # `oskel.build_hosted_own_macos` is for the x86-64 image on an Intel one.
  # Both linkers are covered: the host C compiler (the default) and the
  # project's own Mach-O writer, because a user can ask for either.
  # The arm64 Linux destination is the arm64 half made testable off Apple
  # Silicon: the same lowering and the same ELF-closing link, but the object is
  # ELF64 and the image runs under `qemu-aarch64`. It executes on an x86-64
  # runner, so a break in the arm64 lowering fails the suite in minutes instead
  # of waiting for the one macOS runner that can execute a macOS image. It is
  # registered where the cross toolchain and the emulator are both present.
  find_program(OSKEL_AARCH64_CC NAMES aarch64-linux-gnu-gcc)
  find_program(OSKEL_QEMU_AARCH64 NAMES qemu-aarch64 qemu-aarch64-static)
  if(OSKEL_AARCH64_CC AND OSKEL_QEMU_AARCH64)
    add_test(NAME oskel.build_arm64_linux
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_arm64_linux"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_arm64.oskl"
        "-DOSKEL_TARGET=aarch64-linux-aapcs64"
        "-DOSKEL_BUILD_MODE=hosted"
        "-DOSKEL_EMULATOR=${OSKEL_QEMU_AARCH64}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")
  endif()
  if(APPLE AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)$")
    add_test(NAME oskel.build_arm64
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_arm64"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_arm64.oskl"
        "-DOSKEL_TARGET=aarch64-macos-aapcs64"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")
    add_test(NAME oskel.build_arm64_own
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_arm64_own"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_arm64.oskl"
        "-DOSKEL_TARGET=aarch64-macos-aapcs64"
        "-DOSKEL_LINKER=own"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")
  endif()

  # `export fn` (PHASE 10.5) marks a function a C caller reaches in a library
  # build. The wrapper that turns a C call into an Oskel call is not emitted
  # yet, so `oskel build` reports it and exits 65 instead of exporting a symbol
  # with the internal convention, which a C compiler would call wrongly.
  # A freestanding image is a closed binary with no host and no linker, so an
  # `export fn` has nowhere to put a C caller: the build reports it and exits 65
  # instead of exporting a symbol with the internal calling convention, which a C
  # compiler would call wrongly. The hosted library build is
  # `oskel.build_library`.
  # Pin a freestanding target: macOS has no freestanding host target and
  # defaults `oskel build` to hosted, where an `export fn` is a valid library.
  add_test(NAME oskel.build_rejects_freestanding_export_fn
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_TEST_NAME=oskel.build_rejects_freestanding_export_fn"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/aot/export_fn_not_lowered.oskl"
      "-DOSKEL_TARGET=x86_64-linux-sysv"
      "-DEXPECTED_MESSAGE=export fn 'add' needs a hosted library build"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

  # `std.thread` has a hosted thread entry (PHASE 15.2a). The freestanding
  # image still has no host, so a used thread builtin must fail with a dedicated
  # message and exit 65, never emit a half-working image.
  if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32) AND
     CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    add_test(NAME oskel.build_thread_requires_vm
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_thread_requires_vm"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/aot/thread_requires_vm.oskl"
        "-DEXPECTED_MESSAGE=std[.]thread requires a hosted binary"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
  endif()

  # `std.collections.concurrent` imports `std.thread`, so a freestanding image
  # must refuse the facade by the thread module's own message instead of
  # reaching a half-bound mutex or channel symbol.
  if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32) AND
     CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    add_test(NAME oskel.build_concurrent_collections_requires_vm
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_concurrent_collections_requires_vm"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/aot/concurrent_collections_requires_vm.oskl"
        "-DEXPECTED_MESSAGE=std[.]thread requires a hosted binary"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
  endif()

  # `std.os.process` declares `getenv`/`system` and runs the host shell, so a
  # freestanding or WebAssembly image has nothing to bind. Both must be refused
  # by module name -- never by whichever symbol the lowerer reaches first, which
  # reads like a typo -- and exit 65 without writing an image.
  if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32) AND
     CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    add_test(NAME oskel.build_process_requires_host
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_process_requires_host"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/aot/process_needs_host.oskl"
        "-DEXPECTED_MESSAGE=std[.]os[.]process requires a hosted binary"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
  endif()
  add_test(NAME oskel.build_process_rejects_wasm
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_TEST_NAME=oskel.build_process_rejects_wasm"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/aot/process_needs_host.oskl"
      "-DOSKEL_TARGET=wasm32-freestanding-wasm"
      "-DEXPECTED_MESSAGE=std[.]os[.]process is unavailable on WebAssembly"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

  # The hosted base surface: start/startWith/join/isAlive/currentId/pause/yield
  # must match the VM byte for byte, including a worker that starts a worker.
  if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME STREQUAL "Darwin" OR WIN32) AND
     CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    add_test(NAME oskel.build_hosted_thread
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_hosted_thread"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_thread.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
    set_tests_properties(oskel.build_hosted_thread PROPERTIES TIMEOUT 60)

    # `memSize()` in a hosted image: libc `sysconf` on POSIX and
    # `GlobalMemoryStatusEx` on Windows, against the VM's own platform layer.
    # The freestanding half is `oskel.build_binary_native_build_memsize`.
    add_test(NAME oskel.build_hosted_memsize
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_hosted_memsize"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_memsize.oskl"
        "-DOSKEL_BUILD_MODE=hosted"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # A fatal error inside a function, in a hosted image. The trace walk reads
    # the frame chain from rbp, and the root chunk's prologue saves its
    # callee-saved registers before it establishes rbp: in a hosted image the
    # word it leaves at `[rbp]` is the loader's r15, so the walk used to
    # dereference a data address and fault (exit 139) instead of reporting the
    # position and the trace with exit 70. The freestanding image hid it
    # because its r15 is zero on entry.
    add_test(NAME oskel.build_runtime_error_hosted
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_runtime_error_hosted"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/aot_runtime_error_in_function.oskl"
        "-DOSKEL_BUILD_MODE=hosted"
        "-DOSKEL_EXPECTED_EXIT=70"
        "-DOSKEL_EXPECTED_MESSAGE=array index 5 out of range"
        "-DOSKEL_EXPECTED_TRACE=pick"
        "-DOSKEL_CHECK_NO_POSITIONS=1"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/aot_runtime_error.cmake")

    # `Mutex` (PHASE 15.2b) is a real OS mutex: four workers contend for one
    # critical section and the total is exact, which a lost update would break.
    add_test(NAME oskel.build_hosted_thread_mutex
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_hosted_thread_mutex"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_thread_mutex.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
    set_tests_properties(oskel.build_hosted_thread_mutex PROPERTIES TIMEOUT 60)

    # `Channel` (PHASE 15.2c) is a real OS queue: a bounded channel makes a
    # worker park on a full queue and the main thread park on an empty one, so
    # the drained total is exact and a lost wake-up would hang or lose values.
    add_test(NAME oskel.build_hosted_thread_channel
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_hosted_thread_channel"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_thread_channel.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
    set_tests_properties(oskel.build_hosted_thread_channel PROPERTIES TIMEOUT 60)

    # `ConcurrentMap` and `BlockingQueue` are plain Oskel over `Mutex`,
    # `Condition` and closures. Four workers increment one counter through a
    # locked `update`; the exact total and the bounded queue's total catch a
    # lost update or a lost wake-up on the hosted backend.
    add_test(NAME oskel.build_hosted_concurrent_collections
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_hosted_concurrent_collections"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_concurrent_collections.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
    set_tests_properties(oskel.build_hosted_concurrent_collections PROPERTIES TIMEOUT 60)

    # The linked, priority, rendezvous and delay queues are the second half of
    # `std.collections.concurrent`; a separate process keeps the image's fixed
    # 64-slot mutex table from being exhausted by the older fixture's queues.
    add_test(NAME oskel.build_hosted_blocking_collections
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_hosted_blocking_collections"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_blocking_collections.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
    set_tests_properties(oskel.build_hosted_blocking_collections PROPERTIES TIMEOUT 60)

    # `Atomic`, `Condition`, `RwLock` and `thread.scope` (PHASE 15.3) are plain
    # Oskel over the mutex and channel surface, so the hosted image must agree
    # with the VM and a signal/broadcast must wake the parked workers.
    add_test(NAME oskel.build_hosted_thread_sync
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_hosted_thread_sync"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_thread_sync.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
    set_tests_properties(oskel.build_hosted_thread_sync PROPERTIES TIMEOUT 60)

    # `Mutex.with` calls `pcall`; two workers catching at once must not share one
    # handler. The hosted runtime keeps it in a host TLS key.
    add_test(NAME oskel.build_hosted_thread_pcall
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_hosted_thread_pcall"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_thread_pcall.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
    set_tests_properties(oskel.build_hosted_thread_pcall PROPERTIES TIMEOUT 60)

    # The collector's contract with several workers (BACKLOG §8 item 7): four
    # workers build and drop cyclic garbage while publishing maps through a
    # channel, and the main thread keeps what it receives, so the shared
    # registry and the deferred destruction list are exercised concurrently.
    # The hosted image has no collector, so the exact totals are the shared
    # contract; the VM half runs through the `tests/*.oskl` glob.
    add_test(NAME oskel.build_hosted_thread_gc
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_hosted_thread_gc"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/89_std_thread_gc.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
    set_tests_properties(oskel.build_hosted_thread_gc PROPERTIES TIMEOUT 60)
  endif()

  # Cross-compilation is the AOT backend's headline property: one host emits
  # every container with no C compiler, SDK or target sysroot. The test also
  # pins the short `--target` aliases to their canonical names byte for byte,
  # checks determinism and the static Linux image, and runs the image of the
  # host's own target against the VM. It is registered on every host because
  # only the *execution* half depends on the host's architecture.
  add_test(NAME oskel.cross_targets
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_TEST_NAME=oskel.cross_targets"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_hello.oskl"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cross_targets.cmake")
  set_tests_properties(oskel.cross_targets PROPERTIES TIMEOUT 180)

  # --- `oskel build`: compile to a native binary and run it (PHASE 7d/7e) ---
  # The AOT backend has a Linux and a Windows target. One fixture list drives
  # both: every case builds for the host's target and runs the image, and the
  # runner (`tests/build_binary.cmake`) is portable. Keeping a single list is the
  # point -- the Windows side used to register two cases against Linux's ten, and
  # a Windows-only stack overflow slipped through that gap.
  if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32) AND
     CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    add_test(NAME oskel.build_binary
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_binary"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_hello.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # Every example must also compile for the native target, not only run on the
    # VM: `examples.<name>` runs the interpreter, so an example that relies on a
    # construct the AOT backend rejects shipped unnoticed (`full.oskl` read a
    # never-assigned global from a closure). `tui_editor.oskl` is excluded: it
    # reads the terminal through `extern "C"`, so it is a hosted-only program and
    # its VM test is the only portable coverage.
    #
    file(GLOB oskel_aot_examples CONFIGURE_DEPENDS
      "${CMAKE_CURRENT_SOURCE_DIR}/examples/*.oskl")
    list(FILTER oskel_aot_examples EXCLUDE REGEX "tui_editor[.]oskl$")
    add_test(NAME oskel.build_examples
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_EXAMPLES=${oskel_aot_examples}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_examples.cmake")

    # The UI examples are outside that glob: they import `std.ui.window`, so
    # they need SDL3 and the Skia shim to run and cannot be built for a
    # freestanding target. Nothing compiled them, so a tutorial example could
    # stop parsing unnoticed; the front end needs neither library.
    file(GLOB oskel_ui_examples CONFIGURE_DEPENDS
      "${CMAKE_CURRENT_SOURCE_DIR}/examples/ui/*.oskl")
    add_test(NAME oskel.check_ui_examples
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_EXAMPLES=${oskel_ui_examples}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_ui_examples.cmake")

    # `std.test` is ordinary Oskel, so the framework itself must compile and
    # agree with the VM. The fixture covers suites, hooks, `pcall`-based
    # failures and the assertions, without comparing an error string whose
    # AOT form is deliberately bare.
    add_test(NAME oskel.build_binary_std_test
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_binary_std_test"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_std_test.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `oskelc` and `oskel build` are one compiler behind two entry points: the
    # same fixture is compiled by each, the images must be byte for byte
    # identical, and the compiler's image must agree with the VM. This is the
    # guard that keeps `oskel build` a thin alias instead of a fork.
    add_test(NAME oskelc.parity
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskelc.parity"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_hello.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/oskelc_parity.cmake")

    # `--deps-file` is what a build cache watches: the root source first, then
    # every module the program read, standard library modules included.
    add_test(NAME oskelc.deps_file
      COMMAND ${CMAKE_COMMAND}
        "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/oskelc_deps_file"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/oskelc_deps_file.cmake")

    # The `.oskc` image is lossless: a program written to an image, run on the
    # VM and lowered to a binary must agree with the source on both. The two
    # binaries are compared byte for byte, which is what proves the image kept
    # everything the lowerer reads.
    add_test(NAME oskelc.oskc_parity
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskelc.oskc_parity"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_oskc_parity.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/oskc_parity.cmake")

    # The same round trip on a real program: closures, collections and string
    # formatting, so a field the format carries but the small fixture never
    # exercises (an upvalue, a map constant) cannot break silently.
    add_test(NAME oskelc.oskc_parity_full
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskelc.oskc_parity_full"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_oskc_full.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/oskc_parity.cmake")

    # The UI requirement must survive the round trip too. A program that imports
    # `std.ui.window` records SDL and Skia in the image header, and both paths
    # must then agree: build, or refuse with exit 65 and the same message. A
    # regression that dropped the bits would let the image path emit a
    # freestanding binary that cannot open a window while the source path
    # refused it.
    add_test(NAME oskelc.oskc_ui_requirement
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_oskc_ui.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/oskc_requirement.cmake")

    # The same round trip for the socket requirement: the image records that a
    # host is needed, so the image path must refuse a freestanding build with
    # the same message the source path prints.
    add_test(NAME oskelc.oskc_net_requirement
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_net_freestanding.oskl"
        "-DOSKEL_BUILD_MODE=freestanding"
        "-DEXPECTED_MESSAGE=std\\.internal\\.net requires a hosted binary"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/oskc_requirement.cmake")

    # The same round trip through the public client module: the image must
    # record the requirement that `std.http.client` inherited from the binding,
    # or a `.oskc` written by `oskelc -c` would build freestanding while the
    # source path refused it.
    add_test(NAME oskelc.oskc_http_client_requirement
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/132_http_client.oskl"
        "-DOSKEL_BUILD_MODE=freestanding"
        "-DEXPECTED_MESSAGE=std\\.internal\\.net requires a hosted binary"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/oskc_requirement.cmake")
    # `--strict-types` (BACKLOG item 43): the signature rule the language is
    # migrating to. Strict is the default and the fixture carries the
    # `loose-types` marker, so the flag must ignore the marker and reject it
    # while a plain run accepts it.
    add_test(NAME oskelc.strict_types
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskelc.strict_types"
        "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/strict_types.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/strict_types.cmake")

    # The same rule on the development engine, plus the two flags: the marker
    # opts a file out, `--strict-types` ignores it and `--loose-types` accepts
    # an unmarked file (BACKLOG item 43).
    add_test(NAME oskel.type_rule
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_type_rule_case.cmake")

    # An unknown type name names the imports the pre-scan probed, and the error
    # of a probe that could not parse its module (BACKLOG item 17).
    add_test(NAME oskel.import_diagnostic
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_import_diagnostic_case.cmake")

    # The flagship example must also build and agree with the VM, so the AOT
    # backend is exercised by a real program (a lexer, a parser and an
    # evaluator), not only by the small fixture above.
    add_test(NAME oskel.build_binary_calc
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_binary_calc"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/examples/calc.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The floating-point example builds too, so the numeric paths of the backend
    # (float arithmetic, comparisons, modulo) are checked against the VM by a
    # real program.
    add_test(NAME oskel.build_binary_mandelbrot
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_binary_mandelbrot"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/examples/mandelbrot.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `std.math` declares ten `native fn` host bindings. An unused declaration
    # must not fail the build (PHASE 7f.1), and `sqrt` resolves from a curated
    # stub that matches the VM bit for bit.
    add_test(NAME oskel.build_binary_math
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_binary_math"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_math.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The shape of the original gap: `import std.math` with only its pure Oskel
    # members used. Before 7f.1 the declarations alone failed the build.
    add_test(NAME oskel.build_binary_math_pure
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_binary_math_pure"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_math_pure.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The numeric conversions, checked against the VM here because the script
    # tests that cover them (`tests/26_float_double.oskl`) only run on the
    # hosted engine. A boxed `Float` is stored widened to binary64, so the
    # `double`/`float`/`int` builtins must not widen it a second time.
    add_test(NAME oskel.build_binary_conversions
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_binary_conversions"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_conversions.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The shortest round-trip formatter over the whole double range, including
    # the subnormals, the non-finite spellings and a repeated pass that catches
    # leaked scratch state. The WASM backend has its own registration; the AOT
    # path was previously covered only indirectly by `native_build_math.oskl`.
    add_test(NAME oskel.build_binary_double_format
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_binary_double_format"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_double_format.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `+` on two arrays concatenates them; the hosted engine builds a fresh
    # array and leaves both operands unchanged. Checked against the VM here
    # because the script test that covers array concatenation
    # (`tests/06_operators.oskl`) only runs on the hosted engine, so the AOT
    # backend used to reject the pair at runtime.
    add_test(NAME oskel.build_binary_array_concat
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_array_concat"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_array_concat.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The arena is a bump region: when it runs out, `oskel_alloc` maps a fresh
    # chunk (`oskel_arena_grow`) instead of failing. The fixture allocates ~8 MiB
    # across an array, a concatenation loop and a map, so a fixed 1 MiB region
    # reports "out of memory"; it also pins the allocator's contract that only
    # rax and r10/r11 are clobbered, because a helper that reads its operands
    # after an allocation (string concatenation) crashed the first time the slow
    # path ran.
    add_test(NAME oskel.build_binary_arena_growth
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_arena_growth"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_arena_growth.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `arr.push`/`arr.pop` are bound methods: the receiver is captured, `push`
    # returns the array and `pop` the removed item. Checked against the VM here
    # because the script tests that cover them only run on the hosted engine,
    # so the AOT backend used to answer `arr.push` with "value has no such
    # member".
    add_test(NAME oskel.build_binary_array_methods
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_binary_array_methods"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_array_methods.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The in-place and query array methods (PHASE 7c.3e): `shift`, `unshift`,
    # `insert`, `removeAt`, `contains`, `indexOf` and `clear`. Same binding
    # mechanism as `push`/`pop`, so the receiver is captured and the call
    # mutates or scans it; the backend used to answer each with "value has no
    # such member". Checked against the VM, so both the return value and the
    # mutation are pinned.
    add_test(NAME oskel.build_binary_array_methods_inplace
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_binary_array_methods_inplace"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_array_methods_inplace.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The exact wording of the guards that assemble their message at run time
    # (`array index 9 out of range (length 3)`, `loadByte() index 9 is out of
    # range`, `insert() index out of range (length 3)`, ...). Each one used to
    # trap with a bare "index out of range", so a program that printed the
    # caught message differed between the engines; the fixture catches every
    # error with `pcall` and prints its text, so a word, a space or a number
    # that drifts fails the comparison against the VM.
    add_test(NAME oskel.build_binary_error_messages
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_binary_error_messages"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_error_messages.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The allocating array methods (PHASE 7c.3f): `slice`, `concat`, `reversed`
    # and `clone`. Each returns a new array and leaves the receiver untouched,
    # so the backend must allocate a fresh header plus items block. Checked
    # against the VM, so the returned arrays and the receiver's immutability are
    # pinned.
    add_test(NAME oskel.build_binary_array_methods_alloc
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_binary_array_methods_alloc"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_array_methods_alloc.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The bound range methods (PHASE 7c.3l): `r.toArray()` and `r.contains(x)`.
    # `emitMemberGet` only knew a range's `.length`, so the backend answered
    # both with "value has no such member". `toArray` materialises the range
    # (half-open or closed, either direction) and refuses a span over ten
    # million items with the hosted message; `contains` is the method form of
    # `x in r`. The `.length` saturation is pinned here too: a span wider than
    # INT64_MAX reports INT64_MAX on both engines instead of overflowing.
    add_test(NAME oskel.build_binary_range_methods
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_binary_range_methods"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_range_methods.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The bound string methods: `upper`, `lower`, `trim`/`trimStart`/`trimEnd`,
    # `contains`, `startsWith`, `endsWith`, `indexOf`, `substr`, `reversed` and
    # `repeat`. Same binding mechanism as `arr.push`, so the receiver is
    # captured and each call returns a fresh string or a query result; the
    # backend used to answer each with "value has no such member". Checked
    # against the VM, so the Unicode case mapping, the code-point indexing and
    # the byte-exact result are all pinned.
    add_test(NAME oskel.build_binary_string_methods
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_binary_string_methods"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_string_methods.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `join` is linear (BACKLOG §6 item 36). The AOT and WASM bodies used to
    # append each part with a fresh concatenation, so a 20 000-part join
    # allocated ~2 GB and took 2.5 s / 22 s against 22 ms in the VM. The fixture
    # pins both halves: the large join and the separators, multibyte parts and
    # non-string items that one exact-size allocation has to get right.
    add_test(NAME oskel.build_binary_join_large
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_binary_join_large"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_join_large.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # A method call allocates nothing (BACKLOG §6 item 35). `xs.push(i)` used to
    # bind a closure over a fresh heap cell before every call; the lowerer now
    # recognises the `GETTABLE`+`CALL` pair and calls the method body directly.
    # The fixture walks every selector of the four families, the shapes around
    # the fusion (a receiver that is an expression, a call in a branch or a loop
    # condition, a nested call in the argument list) and the unfused ones -- a
    # method read as a value still binds a closure, and a class method reached
    # through a map still runs.
    add_test(NAME oskel.build_binary_bound_call
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_binary_bound_call"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_bound_call.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `sort`/`sorted` (PHASE 7c.3j): the only collection methods whose comparator
    # is arbitrary program code, so the AOT body calls back through `oskel_call`
    # from inside a bottom-up stable merge sort. Checked against the VM, so the
    # default order, the stability on equal keys, the receiver mutation of
    # `sort` versus the fresh array of `sorted`, and the strong guarantee (a
    # raising comparator leaves the receiver untouched) are all pinned.
    add_test(NAME oskel.build_binary_sort_methods
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_binary_sort_methods"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_sort_methods.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The bound map methods (PHASE 7c.3g), the map twin of the array methods
    # above. Same binding mechanism as `arr.push`, so the receiver is captured
    # and the call mutates or scans it; the backend used to answer each with
    # "value has no such member". Checked against the VM, so both the return
    # value and the mutation are pinned.
    add_test(NAME oskel.build_binary_map_methods
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_binary_map_methods"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_map_methods.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The AOT map's lazy hash index (BACKLOG §6 item 6). `map.get` used to be a
    # linear scan, so a loop over a large map was O(n²); the fixture exercises
    # 2000 keys, misses, delete, clone, merge and clear against the VM.
    add_test(NAME oskel.build_binary_map_hash
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_binary_map_hash"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_map_hash.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `repr`/`str` of a function value (BACKLOG §6.22). The VM renders
    # `<fn name>` for a user function and `<native fn name>` for a native one,
    # bound methods included; the AOT backend used to render the bare literal
    # `<fn>`. The closure now carries a `display` pointer to a static
    # `AotString`, so the name survives and the fixture compares both engines
    # byte for byte.
    add_test(NAME oskel.build_binary_function_repr
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_binary_function_repr"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_function_repr.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `**` with a float/double operand or a negative exponent (PHASE 7c.1d.2).
    # It used to lower only for int/int with a non-negative exponent; every
    # other numeric pair failed with the unsupported-operand error, so a program
    # the VM accepted did not run under `oskel build`. The float path shares the
    # embedded musl `pow` with the `pow` builtin and follows the hosted
    # `makeNumeric` type rule; the binary must agree with the VM, `type` included.
    add_test(NAME oskel.build_binary_pow
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_binary_pow"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_pow.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # A recursive program with a non-trivial frame checks the process stack the
    # loader hands the binary: the AOT runtime has no call-depth guard, so the
    # reserve must be large enough for the recursion the VM accepts. The
    # fixture is sized to overflow a 1 MiB reserve (the Windows default) and
    # pass with the 8 MiB the emitter sets, so this is the regression guard for
    # `kPeStackReserve` -- on Windows, where the two platforms used to differ.
    add_test(NAME oskel.build_binary_deep_recursion
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_binary_deep_recursion"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_deep_recursion.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The remaining public builtins (PHASE 7c.5b.5) -- `range`, `assertEq` and
    # `exit` -- build and agree with the VM. `assertEq` exercises the shared
    # comparison and the recursive repr; `exit` ends the program before the
    # statement after it, which the fixture asserts by leaving it unreachable.
    add_test(NAME oskel.build_binary_builtins
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_builtins"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_builtins.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # Compound bitwise assignment (`&=`, `|=`, `^=`, `<<=`, `>>=`): no new
    # opcode, only the existing BAND/BOR/BXOR/SHL/SHR behind the `GET; op; SET`
    # shape the arithmetic compounds already use. The fixture covers a
    # variable, an index and a member target and the expression value, so the
    # binary must agree with the VM byte for byte.
    add_test(NAME oskel.build_binary_compound_ops
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_compound_ops"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_compound_ops.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # Error values (PHASE 7c.5c): `error(message, code?)`, `isError`, `type`,
    # `.message`/`.code`, structural equality, `print`/`repr` and interpolation
    # must agree with the VM. This is what makes value-based `try`/`catch` work
    # in a native binary (`$isError` now sees a real error tag).
    add_test(NAME oskel.build_binary_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_error"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_error.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # A runtime error message is observable through `pcall`, so the two engines
    # must word it the same way. This pins the messages without a dynamic tail
    # exactly (`string index must be an integer`, `map keys must be strings`,
    # `range membership requires an integer`) and the fixed prefix of the ones
    # that quote a type or member name (BACKLOG §6 item 25).
    add_test(NAME oskel.build_binary_runtime_error_messages
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_runtime_error_messages"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_runtime_error_messages.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `switch`, `defer` and `struct` lower in AOT but no earlier fixture
    # exercised them: `switch` on an int, a string and a range, `defer` in LIFO
    # order across nested scopes, and `struct` with typed/untyped fields,
    # nesting, a struct return type and structural equality. All of it stays on
    # the portable surface, so the VM and the binary must agree byte for byte.
    add_test(NAME oskel.build_binary_control_flow
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_control_flow"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_control_flow.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The link mode is a deployment choice, not language syntax (PHASE 7f.3).
    # `--mode freestanding` must behave exactly like the default (self-contained,
    # agrees with the VM), `--mode hosted` links against libc and must agree with
    # the VM too (7f.4), and an unknown mode must be a usage error that names the
    # valid ones.
    add_test(NAME oskel.build_mode
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_CC=${OSKEL_HOSTED_CC}"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_hello.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_mode.cmake")

    # The hosted prelude reaches the position through `lseek`/`_lseeki64` and
    # opens an append stream with `O_APPEND`/`_O_APPEND`; the freestanding
    # fixture above covers the syscall/kernel32 path.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32)
      add_test(NAME oskel.build_fs_hosted
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_fs_hosted"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_fs.oskl"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")

      # `std.os.process` reaches the host through `getenv` and `system`; the
      # hosted image must reproduce the VM's exit codes and quoting.
      add_test(NAME oskel.build_process_hosted
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_process_hosted"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_process.oskl"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")

      # `Buffer.ptrAt`/`Span.ptr` are the explicit unsafe boundary: C writes
      # through the borrowed address and the buffer sees the bytes. The runner
      # skips the VM reference because the host registry is not uniform.
      add_test(NAME oskel.build_hosted_mem_ptr_at
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_hosted_mem_ptr_at"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_mem_ptr_at.oskl"
          "-DOSKEL_EXPECTED_OUTPUT=ptrAt ok"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
    endif()

    # A scalar `extern "C"` declaration resolves through the system linker in
    # the hosted mode (PHASE 7f.5): the backend emits a marshalling thunk per
    # symbol, seeds it as a function and lets the host C compiler resolve the
    # name. These fixtures cover the full System V AMD64 surface (structs,
    # callbacks and a C variadic), so they stay Linux x86-64 only; Windows has
    # its own positional-ABI fixtures below, and the callback fixtures are
    # registered on every x86-64 hosted target. The same fixture must still fail
    # the freestanding build (that backend has no host), which
    # `oskel.build_extern_error` checks.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      add_test(NAME oskel.build_hosted_extern
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_hosted_extern"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_hosted.oskl"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
      # An opaque `ptr` return (PHASE 7f.6b) is boxed as a `Void` handle whose
      # payload is the address, and a NULL becomes nil -- the hosted engine's
      # own rule. `getenv`/`malloc` hand one out and `memset` takes it back, so
      # the fixture proves the address is real rather than a synthetic token.
      add_test(NAME oskel.build_hosted_extern_ptr_return
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_hosted_extern_ptr_return"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_ptr_return.oskl"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
      # A struct crossing the boundary by value (PHASE 7f.7) goes through the
      # same thunk machinery, so the hosted binary must agree with the VM there
      # too: `div`/`ldiv` return one and `cabs` takes one.
      add_test(NAME oskel.build_hosted_extern_struct
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_hosted_extern_struct"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_struct.oskl"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
      # The project's own linker (PHASE 10.1) closes the hosted object without a
      # C toolchain. Each fixture is linked three ways -- in process, through
      # `--emit-object` + `oskelld`, and through `oskelc` -- and every output
      # must match the VM byte for byte.
      foreach(own_fixture
          native_build_hello
          native_build_arena_growth
          native_build_extern_hosted
          native_build_extern_ptr_return
          native_build_extern_struct)
        add_test(NAME oskel.build_hosted_own_${own_fixture}
          COMMAND ${CMAKE_COMMAND}
            "-DOSKEL_TEST_NAME=oskel.build_hosted_own_${own_fixture}"
            "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
            "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
            "-DOSKELD_EXE=$<TARGET_FILE:oskelld>"
            "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/${own_fixture}.oskl"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_own.cmake")
      endforeach()
      # PHASE 10.4: the archive writer. One object becomes a library, and the
      # executable is linked from that library alone -- the link seeds `main`,
      # so the member is pulled in even though no other object asks for it.
      add_test(NAME oskel.build_archive
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_archive"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKELD_EXE=$<TARGET_FILE:oskelld>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_hello.oskl"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_archive.cmake")
      # A shared library no system library provides: `--link-lib` is what makes
      # the symbol resolve, so this exercises the SONAME lookup and the
      # `.dynsym` check instead of libm (which the linker detects on its own).
      add_library(oskel_link_lib_helper SHARED
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/link_lib_helper.cpp")
      set_target_properties(oskel_link_lib_helper PROPERTIES
        OUTPUT_NAME oskel_link_lib_helper
        SOVERSION 1)
      # The fixture is loaded into a plain emitted binary (`LD_LIBRARY_PATH`)
      # and preloaded into the VM (`LD_PRELOAD`). An instrumented copy would
      # drag the sanitizer runtime into a process that did not start with it,
      # which ASan rejects ("runtime does not come first in initial library
      # list"). Keep the C ABI fixture uninstrumented; the linker and the VM
      # are what the sanitizer job is testing.
      if(CMAKE_CXX_FLAGS MATCHES "-fsanitize")
        target_compile_options(oskel_link_lib_helper PRIVATE -fno-sanitize=all)
        target_link_options(oskel_link_lib_helper PRIVATE -fno-sanitize=all)
      endif()
      add_test(NAME oskel.build_hosted_own_link_lib
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_hosted_own_link_lib"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
          "-DOSKELD_EXE=$<TARGET_FILE:oskelld>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_link_lib.oskl"
          "-DOSKEL_LINK_LIB=oskel_link_lib_helper"
          "-DOSKEL_LIBRARY_PATH=$<TARGET_FILE_DIR:oskel_link_lib_helper>"
          "-DOSKEL_EXPECTED_OUTPUT=link-lib ok"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_own.cmake")
      # PHASE 10.2: a second object (`--link-object`, `oskelld` with several
      # inputs, `-r` and an `ar` archive). The helper is a plain C-ABI object;
      # its long member name in the archive exercises the `//` table.
      add_library(oskel_link_obj_helper OBJECT
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/link_obj_helper.cpp")
      if(CMAKE_CXX_FLAGS MATCHES "-fsanitize")
        # The object is linked into a plain emitted binary, which does not
        # carry the sanitizer runtime.
        target_compile_options(oskel_link_obj_helper PRIVATE -fno-sanitize=all)
      endif()
      find_program(OSKEL_AR NAMES ar llvm-ar)
      if(NOT OSKEL_AR)
        set(OSKEL_AR "")
      endif()
      add_test(NAME oskel.build_hosted_own_link_obj
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_hosted_own_link_obj"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
          "-DOSKELD_EXE=$<TARGET_FILE:oskelld>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_link_obj.oskl"
          "-DOSKEL_HELPER_OBJECT=$<TARGET_OBJECTS:oskel_link_obj_helper>"
          "-DOSKEL_EXPECTED_OUTPUT=42"
          "-DOSKEL_AR=${OSKEL_AR}"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_own_multi.cmake")
      # PHASE 10.2b: .rodata, .data and .bss, including a pointer table whose
      # entries are R_X86_64_64 relocations against .rodata section symbols.
      # The second helper is -fPIC, so its globals travel through the GOT.
      add_library(oskel_link_data_helper OBJECT
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/link_data_helper.cpp")
      set_target_properties(oskel_link_data_helper PROPERTIES
        POSITION_INDEPENDENT_CODE OFF)
      target_compile_options(oskel_link_data_helper PRIVATE -fno-pie)
      add_library(oskel_link_data_pic_helper OBJECT
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/link_data_helper.cpp")
      set_target_properties(oskel_link_data_pic_helper PROPERTIES
        POSITION_INDEPENDENT_CODE ON)
      target_compile_options(oskel_link_data_pic_helper PRIVATE -fPIC)
      if(CMAKE_CXX_FLAGS MATCHES "-fsanitize")
        target_compile_options(oskel_link_data_helper PRIVATE -fno-sanitize=all)
        target_compile_options(oskel_link_data_pic_helper PRIVATE -fno-sanitize=all)
      endif()
      add_test(NAME oskel.build_hosted_own_link_data
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_hosted_own_link_data"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
          "-DOSKELD_EXE=$<TARGET_FILE:oskelld>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_link_data.oskl"
          "-DOSKEL_HELPER_OBJECT=$<TARGET_OBJECTS:oskel_link_data_helper>"
          "-DOSKEL_EXPECTED_OUTPUT=data ok 8 9 0 alpha beta"
          "-DOSKEL_AR=${OSKEL_AR}"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_own_multi.cmake")
      add_test(NAME oskel.build_hosted_own_link_data_pic
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_hosted_own_link_data_pic"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
          "-DOSKELD_EXE=$<TARGET_FILE:oskelld>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_link_data.oskl"
          "-DOSKEL_HELPER_OBJECT=$<TARGET_OBJECTS:oskel_link_data_pic_helper>"
          "-DOSKEL_EXPECTED_OUTPUT=data ok 8 9 0 alpha beta"
          "-DOSKEL_AR=${OSKEL_AR}"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_own_multi.cmake")
      # A class-MEMORY struct (larger than two eightbytes) is stack-passed and
      # `sret`-returned, a shape no libc symbol exercises: the fixture links a
      # small C helper of its own.
      #
      # The compiler only *accepts* such a declaration when the development
      # engine has the descriptor stub (`OSKEL_FFI_MEMORY_STRUCTS`, mirroring
      # `OSKEL_FFI_MEMORY_STRUCTS` in `include/ffi_types.h`); without it the
      # build fails by design with the "needs the x86-64 FFI trampoline"
      # message, so the test has to be gated on the same flag.
      if(OSKEL_FFI_MEMORY_STRUCTS)
        add_test(NAME oskel.build_hosted_extern_memory_struct
          COMMAND ${CMAKE_COMMAND}
            "-DOSKEL_TEST_NAME=oskel.build_hosted_extern_memory_struct"
            "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
            "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_memory_struct.oskl"
            "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/memory_struct_helper.c"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_helper.cmake")
      endif()
      # A struct field may itself be a struct (PHASE 7f.18). The helper covers
      # the register class (`Line`) and class MEMORY (`Record`), both directions.
      if(OSKEL_FFI_STRUCT_BY_VALUE)
        add_test(NAME oskel.build_hosted_extern_nested_struct
          COMMAND ${CMAKE_COMMAND}
            "-DOSKEL_TEST_NAME=oskel.build_hosted_extern_nested_struct"
            "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
            "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_nested_struct.oskl"
            "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/nested_struct_helper.c"
            "-DOSKEL_VM_PRELOAD=ON"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_helper.cmake")
      endif()
      # Microsoft x64 passes a 1/2/4/8-byte aggregate in one integer register and
      # every other size by reference, with an `sret` return. No libc symbol
      # exercises both directions, so the fixture links its own helper.
      if(WIN32)
        add_test(NAME oskel.build_hosted_extern_struct_win64
          COMMAND ${CMAKE_COMMAND}
            "-DOSKEL_TEST_NAME=oskel.build_hosted_extern_struct_win64"
            "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
            "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_struct_win64.oskl"
            "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/win64_struct_helper.c"
            "-DOSKEL_EXPECTED_OUTPUT=win64 ffi struct by value ok"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_helper.cmake")
      endif()
      # The seventh and eighth integer arguments do not fit the six System V
      # GPRs, so the thunk spills them to the outgoing stack area; a
      # register-class struct that no longer fits is passed wholly on the stack.
      # No libc symbol exercises those shapes, so the fixture links its own C
      # helper. It needs only the hosted link mode.
      add_test(NAME oskel.build_hosted_extern_many_args
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_hosted_extern_many_args"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_many_args.oskl"
          "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/many_args_helper.c"
          "-DOSKEL_EXPECTED_OUTPUT=ffi many args ok"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_helper.cmake")
      # `export fn` makes the object a library (PHASE 10.5): one C entry point
      # per export plus `oskel_module_init`, and no `main`. A C program links it
      # and calls every class the compiler accepts, so the object container, the
      # symbols, the ABI and the state that survives between calls are all
      # exercised end to end.
      add_test(NAME oskel.build_library
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_library"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/export_fn_library.oskl"
          "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/export_fn_caller.c"
          "-DOSKEL_EXPECTED_OUTPUT=export_fn library ok"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_library.cmake")
      # The same library closed into a shared library (PHASE 10.5): the object
      # is position independent, the host compiler links it with `-shared` and
      # the C caller reaches it through the soname. Linux is the execution gate.
      add_test(NAME oskel.build_library_shared
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_library_shared"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/export_fn_library.oskl"
          "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/export_fn_caller.c"
          "-DOSKEL_EXPECTED_OUTPUT=export_fn library ok"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_library_shared.cmake")
      # The generated header (PHASE 10.5): the C caller includes it instead of
      # restating the prototypes, so a type the generator mapped wrongly fails
      # to compile and the literal check names the missing line.
      add_test(NAME oskel.build_library_header
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_library_header"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/export_fn_library.oskl"
          "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/export_fn_header_caller.c"
          "-DOSKEL_EMIT_HEADER=export_fn_header.h"
          "-DOSKEL_EXPECTED_HEADER="int add(int arg0, int arg1);|double scale(double arg0, double arg1);|bool isPositive(int arg0);|void noop(void);|const char* ident(const char* arg0);|int addr(void* arg0);|int bump(void);|void oskel_module_init(void);|OSKEL_EXPORT_FN_HEADER_H""
          "-DOSKEL_EXPECTED_OUTPUT=export_fn header ok"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_library.cmake")
      if(OSKEL_FFI_CALLBACKS)
        oskel_add_hosted_callback_tests()
      endif()
      # The stub page must be read+execute, never writable+executable. The
      # helper reads /proc/self/maps, so this fixture stays Linux-only.
      if(OSKEL_FFI_CALLBACKS)
        add_test(NAME oskel.build_hosted_extern_callback_wx
          COMMAND ${CMAKE_COMMAND}
            "-DOSKEL_TEST_NAME=oskel.build_hosted_extern_callback_wx"
            "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
            "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_callback_wx.oskl"
            "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/callback_wx_helper.c"
            "-DOSKEL_EXPECTED_OUTPUT=callback stub wx ok"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_helper.cmake")
      endif()
      add_test(NAME oskel.build_hosted_extern_callback_nested_struct
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_hosted_extern_callback_nested_struct"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_callback_nested_struct.oskl"
          "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/nested_struct_helper.c"
          "-DOSKEL_EXPECTED_OUTPUT=ffi nested struct ok"
          "-DOSKEL_VM_PRELOAD=ON"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_helper.cmake")
      # The callback thunk allocates an executable page with VirtualAlloc and
      # flips it with VirtualProtect/FlushInstructionCache. The own linker must
      # know every one of those kernel32 imports; the host `cl` path resolves
      # them through its default libraries, so only this test covers it.
      if(WIN32)
        add_test(NAME oskel.build_hosted_own_windows_callback
          COMMAND ${CMAKE_COMMAND}
            "-DOSKEL_TEST_NAME=oskel.build_hosted_own_windows_callback"
            "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
            "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_callback_nested_struct.oskl"
            "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/nested_struct_helper.c"
            "-DOSKEL_EXPECTED_OUTPUT=ffi nested struct ok"
            "-DOSKEL_LINKER=own"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_helper.cmake")
      endif()
      # A struct in a C variadic's fixed prefix is placed by the ordinary struct
      # path on both engines (PHASE 7f.14), and only the tail is walked at run
      # time. The helper reads the struct and the tail, so a misplaced eightbyte
      # is a wrong number rather than a silent pass.
      if(NOT WIN32)
        add_test(NAME oskel.build_hosted_variadic_struct_prefix
          COMMAND ${CMAKE_COMMAND}
            "-DOSKEL_TEST_NAME=oskel.build_hosted_variadic_struct_prefix"
            "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
            "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_variadic_prefix.oskl"
            "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/variadic_prefix_helper.c"
            "-DOSKEL_EXPECTED_OUTPUT=variadic struct prefix ok"
            "-DOSKEL_VM_PRELOAD=ON"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_helper.cmake")
        # The prefix has to stay in the registers, because the tail's outgoing
        # area is reserved below the fixed frame. A prefix that spills is a
        # build error that names the rule, not the generic "no stub" message.
        add_test(NAME oskel.build_variadic_prefix_spill_error
          COMMAND ${CMAKE_COMMAND}
            "-DOSKEL_TEST_NAME=oskel.build_variadic_prefix_spill_error"
            "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
            "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/errors/variadic_prefix_spill.oskl"
            "-DOSKEL_BUILD_MODE=hosted"
            "-DEXPECTED_MESSAGE=must keep its fixed prefix in the integer and SSE registers"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
      endif()
      # A C variadic is walked at run time by the thunk (PHASE 7f.5): the tail
      # continues the GPR/SSE allocation after the fixed prefix, spills to the
      # outgoing stack area and sets `%al` to the vector-register count. The
      # reference is the VM, whose descriptor stub lowers the same tail, so the
      # test is gated on the VM capability.
      if(OSKEL_FFI_VARIADIC)
        add_test(NAME oskel.build_hosted_extern_variadic
          COMMAND ${CMAKE_COMMAND}
            "-DOSKEL_TEST_NAME=oskel.build_hosted_extern_variadic"
            "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
            "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_variadic.oskl"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
      endif()
      # A variadic with a mixed fixed prefix. System V assigns the integer and
      # SSE classes independently, so this is the reference the Win64
      # positional path must match; the helper returns a sum, so a wrong
      # register is a wrong number. The helper harness does not run the VM.
      add_test(NAME oskel.build_hosted_extern_variadic_mixed
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_hosted_extern_variadic_mixed"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_variadic_mixed.oskl"
          "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/variadic_mixed_helper.c"
          "-DOSKEL_EXPECTED_OUTPUT=ffi variadic mixed ok"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_helper.cmake")
    endif()

    # `std.clib` itself is registered outside this x86-64 block, because it also
    # covers the macOS image (see the note after the block).

    # macOS uses the same System V thunks as Linux but a Mach-O object and
    # libSystem. The image is x86-64, so an arm64 host builds it but does not
    # run it (that would need Rosetta); the link and `otool -L` still prove the
    # Mach-O relocation and the libSystem dependency.
    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
      set(OSKEL_MACOS_SKIP_RUN 0)
      if(NOT CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "x86_64|amd64")
        set(OSKEL_MACOS_SKIP_RUN 1)
      endif()
      add_test(NAME oskel.build_hosted_extern_macos
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_hosted_extern_macos"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_CC=${OSKEL_HOSTED_CC}"
          "-DOSKEL_SKIP_RUN=${OSKEL_MACOS_SKIP_RUN}"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_hosted.oskl"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
      # The System V variadic walk is shared with Linux; this fixture proves the
      # Mach-O object and the libSystem link carry it too. On an arm64 host the
      # x86-64 image is built and linked but not run, so the expected output is
      # used instead of the VM (the Linux fixture already pins VM parity).
      add_test(NAME oskel.build_hosted_extern_variadic_macos
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_hosted_extern_variadic_macos"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_CC=${OSKEL_HOSTED_CC}"
          "-DOSKEL_SKIP_RUN=${OSKEL_MACOS_SKIP_RUN}"
          "-DOSKEL_EXPECTED_OUTPUT=ffi variadic aot ok"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_variadic.oskl"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
      # Callbacks follow the same System V shape on x86-64 macOS. The arm64
      # development engine still rejects the declaration, so the fixtures are
      # registered only where the stub exists.
      if(OSKEL_FFI_CALLBACKS)
        oskel_add_hosted_callback_tests(
          "-DOSKEL_CC=${OSKEL_HOSTED_CC}"
          "-DOSKEL_SKIP_RUN=${OSKEL_MACOS_SKIP_RUN}")
      endif()
    endif()

    # Windows x86-64 has the same hosted link, but the Microsoft x64 ABI:
    # argument positions select the registers, a 1/2/4/8-byte struct travels in
    # one GPR, a larger one by reference, and a callback uses the Win64 thunk.
    if(WIN32)
      add_test(NAME oskel.build_hosted_extern_windows
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_hosted_extern_windows"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_CC=${OSKEL_HOSTED_CC}"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_hosted_windows.oskl"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
      # A C variadic is walked at run time by the thunk (PHASE 7f.10): on
      # Win64 the tail continues the argument-position allocation, so a float
      # in a register position goes in both the SSE and the integer register,
      # and position four onward spills to the outgoing stack area after the
      # shadow space. The Windows VM's symbol lookup does not resolve the
      # fixture's `snprintf`, so the fixture asserts its own expectations and
      # the binary's final line is the contract.
      add_test(NAME oskel.build_hosted_extern_variadic_windows
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_hosted_extern_variadic_windows"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_CC=${OSKEL_HOSTED_CC}"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_variadic.oskl"
          "-DOSKEL_EXPECTED_OUTPUT=ffi variadic aot ok"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
      # A variadic with a mixed fixed prefix is the shape that pins the
      # positional Win64 assignment: the fixed double must be in xmm1 (and
      # rdx) and the tail double in xmm3 (and r9), not in xmm0/xmm1. The
      # helper is compiled by the same `cl` the hosted link drives.
      add_test(NAME oskel.build_hosted_extern_variadic_mixed_windows
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_hosted_extern_variadic_mixed_windows"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_CC=${OSKEL_HOSTED_CC}"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern_variadic_mixed.oskl"
          "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/variadic_mixed_helper.c"
          "-DOSKEL_EXPECTED_OUTPUT=ffi variadic mixed ok"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_helper.cmake")
      if(OSKEL_FFI_CALLBACKS)
        oskel_add_hosted_callback_tests()
      endif()
      # A library object (PHASE 10.5) is a COFF `IMAGE_FILE_MACHINE_AMD64`
      # object whose `.data` holds the state block; the `REL32` against the
      # section symbol is what the PE linker resolves, so the Windows runner is
      # the execution gate for the Win64 side.
      add_test(NAME oskel.build_library_windows
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_library_windows"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_CC=${OSKEL_HOSTED_CC}"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/export_fn_library.oskl"
          "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/export_fn_caller.c"
          "-DOSKEL_EXPECTED_OUTPUT=export_fn library ok"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_library.cmake")
      # The DLL half of the shared-library build: `cl /LD` or a mingw `-shared`,
      # with the exports named on the link line because a COFF object does not
      # mark them.
      add_test(NAME oskel.build_library_shared_windows
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_library_shared_windows"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_CC=${OSKEL_HOSTED_CC}"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/export_fn_library.oskl"
          "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/export_fn_caller.c"
          "-DOSKEL_EXPECTED_OUTPUT=export_fn library ok"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_library_shared.cmake")
      # The generated header (PHASE 10.5): the C caller includes it instead of
      # restating the prototypes, so a type the generator mapped wrongly fails
      # to compile and the literal check names the missing line.
      add_test(NAME oskel.build_library_header_windows
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_library_header_windows"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_CC=${OSKEL_HOSTED_CC}"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/export_fn_library.oskl"
          "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/export_fn_header_caller.c"
          "-DOSKEL_EMIT_HEADER=export_fn_header.h"
          "-DOSKEL_EXPECTED_HEADER="int add(int arg0, int arg1);|double scale(double arg0, double arg1);|bool isPositive(int arg0);|void noop(void);|const char* ident(const char* arg0);|int addr(void* arg0);|int bump(void);|void oskel_module_init(void);|OSKEL_EXPORT_FN_HEADER_H""
          "-DOSKEL_EXPECTED_OUTPUT=export_fn header ok"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_library.cmake")
    endif()

    # The call-site checks (arity and argument types) are compile-time metadata:
    # a program that passes them must build and agree with the VM byte for byte,
    # proving the checks are erased and never change the emitted code.
    add_test(NAME oskel.build_binary_call_checks
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_call_checks"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_call_checks.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # A wrong arity through a function value (PHASE 7c.5b.6). A direct
    # call is rejected at compile time, so the runtime guard is only reachable
    # through a value; `pcall` turns its message into a comparable value, which
    # pins the wording on both engines instead of only the exit code.
    add_test(NAME oskel.build_binary_arity
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_arity"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_arity.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The operator edge cases settled in BACKLOG §13 items 1-3: `-INT64_MIN`
    # wrapping, `2 ** -1` yielding a double, and a shift count outside 0..63
    # raising. Reached through function values so the compiler cannot fold the
    # operands, and wrapped in `pcall` so the message is compared too.
    add_test(NAME oskel.build_binary_operators
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_operators"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_operators.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The inline integer fast path of the AOT backend: `ADD`/`SUB`/`MUL` and
    # the six comparisons are emitted inline for two ints and fall back to the
    # helper otherwise, and `JMP_IF_FALSE`/`JMP_IF_TRUE` inline the truthiness
    # rule. Both halves must agree with the VM, including the wrapping
    # arithmetic and the mixed/string/bool operand pairs the helper still owns.
    add_test(NAME oskel.build_binary_int_fast_path
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_int_fast_path"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_int_fast_path.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # An `int` constant the `LOADK` immediately before the consumer defines is
    # folded into the inline fast path: the `LOADK` is not emitted at all, so
    # `x + 1` costs an immediate instead of two stores, two loads and a tag
    # check. The fixture pins the shapes that must NOT fold (a `double` operand
    # that reaches the helper, an interpolated part of a concat chain) and the
    # ones that must (both operand positions, an `imm32`-wide constant, one
    # beyond it, a negative one, and the wrapping product).
    add_test(NAME oskel.build_binary_int_const_operand
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_int_const_operand"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_int_const_operand.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The same fold, extended to every scalar type and to the consumers that
    # read a single value: `return <const>`, `map.key = <const>`,
    # `arr[i] = <const>`, a constant moved into a local and a global
    # initializer. A constant in an argument window or an interpolation keeps
    # its slot, which the fixture also covers.
    add_test(NAME oskel.build_binary_typed_constants
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_typed_constants"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_typed_constants.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `x as T` (item 43d) lowers to `type(v) == "T"` plus a `panic`, so it is
    # front-end only: the VM, the image and the module must print the same text,
    # the raised message included.
    add_test(NAME oskel.build_binary_any_cast
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_any_cast"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_any_cast.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # PHASE 14.1: a proto that cannot publish anything hands the arena cursor
    # back on return. The static half blocks on `SETGLOBAL`/`SETUPVAL`/
    # `CLOSURE`/`SETTABLE` and on a `CALL` to user code; the epilogue still
    # checks the result's tag, so a returned string or array keeps the arena.
    # The fixture covers both halves against the VM.
    add_test(NAME oskel.build_binary_arena_scope
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_arena_scope"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_arena_scope.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # PHASE 14.1, the growth half: a frame that outgrows its chunk keeps the
    # chunk it grew into and restarts it from its base, so a handler that builds
    # a large temporary costs one chunk instead of one per call. The mark is
    # tested against the current chunk's `[base, end)` and never against another
    # chunk's base: `mmap` hands out addresses downward, so a plain ordering
    # check rewound into the old chunk and mapped a fresh one on every call.
    # `OSKEL_RUN_LIMIT_KB` is the assertion the output cannot make -- 120 calls
    # that each build ~1.4 MB of text stay under 48 MiB only if the chunk is
    # reused, and a regression reports "out of memory" (exit 70) instead of
    # growing until the runner swaps.
    add_test(NAME oskel.build_binary_arena_reuse
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_arena_reuse"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_arena_reuse.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")
    if(UNIX AND NOT APPLE)
      add_test(NAME oskel.build_binary_arena_reuse_limit
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_TEST_NAME=oskel.build_binary_arena_reuse_limit"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_arena_reuse.oskl"
          "-DOSKEL_RUN_LIMIT_KB=49152"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")
    endif()

    # The explicit arena scope (BACKLOG §6 item 49): `arenaMark`/`arenaRelease`
    # hand a block's temporaries back in one store, which is what a streaming
    # loop needs -- the static frame rewind refuses a body that stores into a
    # container declared outside it. `OSKEL_RUN_LIMIT_KB` is the assertion the
    # output cannot make: 200 iterations that each build ~1.4 MB of text stay
    # under 48 MiB only if every release hands its block back, and a regression
    # reports "out of memory" (exit 70) instead of growing until the runner
    # swaps. The VM is the value reference (its pair is a no-op).
    add_test(NAME oskel.build_binary_arena_release
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_arena_release"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_arena_release.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")
    if(UNIX AND NOT APPLE)
      add_test(NAME oskel.build_binary_arena_release_limit
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_TEST_NAME=oskel.build_binary_arena_release_limit"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_arena_release.oskl"
          "-DOSKEL_RUN_LIMIT_KB=49152"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")
    endif()

    # The **implicit** arena mark (BACKLOG §6 item 49, the compiler half): a
    # loop whose iteration provably keeps its allocations to itself is compiled
    # with the `arenaMark`/`arenaRelease` pair the source never spells out. The
    # fixture pairs an eligible streaming loop with the shapes that must refuse
    # the mark -- a string assigned to a variable declared outside the loop, a
    # `for` step that keeps its value in the loop variable, a `push` -- because
    # a wrong *acceptance* frees a live string instead of just wasting memory.
    add_test(NAME oskel.build_binary_arena_loop_scope
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_arena_loop_scope"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_arena_loop_scope.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")
    if(UNIX AND NOT APPLE)
      # The assertion the output cannot make: 200 iterations that each build
      # ~1.4 MB of text stay under 48 MiB only when the release runs -- without
      # it the garbage alone is ~81 MB and the allocator reports "out of memory"
      # (exit 70). The fixture stays under 8 MiB when the mark is emitted.
      add_test(NAME oskel.build_binary_arena_loop_scope_limit
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_TEST_NAME=oskel.build_binary_arena_loop_scope_limit"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_arena_loop_scope.oskl"
          "-DOSKEL_RUN_LIMIT_KB=49152"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")
    endif()

    # The collection access rules settled in BACKLOG §13 items 4-6: a missing
    # map key reads as `nil` (indexing and member alike), `has` says false,
    # writing adds the key, and an out-of-range *array* index still raises.
    add_test(NAME oskel.build_binary_map_access
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_map_access"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_map_access.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `std.json` is plain Oskel over the portable primitive surface, so it must
    # build to a native binary and agree with the VM. The fixture is the guard
    # that keeps the module on the portable primitive surface.
    add_test(NAME oskel.build_binary_json
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_json"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_json.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `std.toml` is the manifest and lockfile format `oskelp` reads and writes.
    # It is plain Oskel over the portable primitive surface, so the native
    # binary must agree with the VM; the fixture is the guard that keeps it
    # there.
    add_test(NAME oskel.build_binary_toml
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_toml"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_toml.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # PHASE 14.2: the loop register promotion. The fixture covers a promoted
    # counter, a mixed int/double body (only the counter is promoted), a
    # counter captured by a closure, break/continue and a nested loop, and
    # compares the native output with the VM byte for byte.
    add_test(NAME oskel.build_binary_loop_registers
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_loop_registers"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_loop_registers.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # PHASE 14.2b: the same promotion over an `int` global. The loop keeps the
    # value in a register and publishes the global table once at the exit label,
    # so every way out of the loop -- the condition, a `break`, the loop ending
    # -- leaves the table holding what the loop computed. A global a closure
    # writes with a string, or one a call inside the loop reads, stays on the
    # table and has to agree with the VM all the same.
    add_test(NAME oskel.build_binary_loop_globals
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_loop_globals"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_loop_globals.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # PHASE 14.7: a `for-in` over an array walks it by index inline; the fixture
    # also pins that every other iterable stays on the generic helper.
    add_test(NAME oskel.build_binary_for_in
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_for_in"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_for_in.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # PHASE 14.5: a signature that is all `int` takes its arguments in
    # registers and returns the payload in one; the fixture also pins the
    # functions that must stay on the generic path (`double`, `any`).
    add_test(NAME oskel.build_binary_scalar_entry
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_scalar_entry"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_scalar_entry.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # PHASE 14.4: the direct call. A `CALL` through a global the chunk assigns
    # exactly once goes to the function's entry instead of `oskel_call`; the
    # fixture pins the cases that must keep the generic path (a reassigned
    # global, a function held in a local) against the VM.
    add_test(NAME oskel.build_binary_direct_call
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_direct_call"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_direct_call.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The application stdlib modules -- hashing, UUIDs, URLs, network
    # addresses, CLI parsing, logging, semantic versions, glob patterns and
    # terminal styling -- are plain Oskel over the portable primitive surface,
    # so each fixture must build to a native binary and agree with the VM byte
    # for byte.
    foreach(std_module cli database glob hash http ini log net rand regex semver stats terminal typed_map_keys url uuid)
      add_test(NAME oskel.build_binary_${std_module}
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_TEST_NAME=oskel.build_binary_${std_module}"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_${std_module}.oskl"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")
    endforeach()

    # `std.datetime` is plain Oskel over the portable primitive surface, plus
    # the `time()` builtin the AOT runtime binds as the `now` handle (a syscall,
    # libc, a Win32 call or the CMOS RTC, one per target). The fixture is the
    # guard that keeps the module on the portable primitive surface, and it
    # proves the wall clock works on every AOT path.
    add_test(NAME oskel.build_binary_datetime
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_datetime"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_datetime.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    add_test(NAME oskel.build_binary_compress
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_compress"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_compress.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    add_test(NAME oskel.build_binary_zstd
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_zstd"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_zstd.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    add_test(NAME oskel.build_binary_tar
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_tar"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_tar.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    add_test(NAME oskel.build_binary_encoding
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_encoding"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_encoding.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    add_test(NAME oskel.build_binary_xml
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_xml"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_xml.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    add_test(NAME oskel.build_binary_zip
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_zip"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_zip.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `std.date` is the class wrapper over `std.datetime`, so it must build and
    # agree with the VM too.
    add_test(NAME oskel.build_binary_date
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_date"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_date.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `std.ui` is plain Oskel over the portable primitive surface: the widget
    # tree, layout, display list and hit testing must agree with the VM.
    add_test(NAME oskel.build_binary_ui
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The reactive layer is pure Oskel too: signals, computed values, effects
    # and widget bindings must agree with the VM.
    add_test(NAME oskel.build_binary_ui_reactive
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_reactive"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_reactive.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `Input` soft-wraps at a space or, for one long word, at a character
    # boundary; the visual rows, caret and selection must match under AOT.
    add_test(NAME oskel.build_binary_ui_input_wrap
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_input_wrap"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_input_wrap.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # A wheel over an overflowing `Input` scrolls its viewport without moving
    # the caret; the next edit brings the caret back into view.
    add_test(NAME oskel.build_binary_ui_input_wheel
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_input_wheel"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_input_wheel.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # A virtualized List builds only the rows inside its Scroll viewport; the
    # row builder, the range propagation and the scrolled hit test must match
    # the VM.
    add_test(NAME oskel.build_binary_ui_virtual_list
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_virtual_list"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_virtual_list.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # A higher zIndex paints later and wins the pointer in an Overlay, a
    # StackLayout and a plain layout; equal values keep insertion order.
    add_test(NAME oskel.build_binary_ui_z_order
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_z_order"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_z_order.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # A virtualized Table builds one cell array per visible row and a TreeView
    # paints only the rows inside its Scroll viewport; both must match the VM.
    add_test(NAME oskel.build_binary_ui_virtual_views
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_virtual_views"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_virtual_views.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # Ids survive a relayout, type and predicate searches cover overlays, and
    # `scrollIntoView` moves the ancestor Scroll by exactly enough.
    add_test(NAME oskel.build_binary_ui_query
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_query"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_query.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The classic widget layer (`Divider`, `Badge`, `ProgressBar`, `Switch`,
    # `Radio`, `RadioGroup`, `Tabs`, `Expander`, `Rating`, `Card` and
    # `FormField`) is plain Oskel over the same portable surface, so the VM and
    # `oskel build` must agree on layout, display list and interaction.
    add_test(NAME oskel.build_binary_ui_widgets
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_widgets"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_widgets.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The accessibility tree carries roles, values, state and bounds for the
    # widgets that opted in, and stays in paint order.
    add_test(NAME oskel.build_binary_ui_accessibility
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_accessibility"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_accessibility.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # A FormField marks a required label, shows a help line and replaces it
    # with a validation error; the display list must match on the VM and AOT.
    add_test(NAME oskel.build_binary_ui_form_field
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_form_field"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_form_field.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The floating-point slider and the sortable table are plain Oskel over
    # the same portable surface, so their display list, pointer, keyboard and
    # sorting behaviour must agree on the VM and under `oskel build`.
    add_test(NAME oskel.build_binary_ui_controls
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_controls"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_controls.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # A click captures from the root to the target and bubbles back; a handler
    # stops the walk, and a custom kind uses the same routing.
    add_test(NAME oskel.build_binary_ui_events
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_events"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_events.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The hierarchical tree is plain Oskel over the same portable surface:
    # its flattening, expansion, display list and keyboard behaviour must
    # agree on the VM and under `oskel build`.
    add_test(NAME oskel.build_binary_ui_tree
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_tree"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_tree.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The breadcrumb trail uses the same portable surface: its measured width,
    # display list and keyboard behaviour must agree on the VM and under
    # `oskel build`.
    add_test(NAME oskel.build_binary_ui_breadcrumb
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_breadcrumb"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_breadcrumb.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # CenterLayout, SplitLayout, Chip, Pagination, Stepper and Alert stay on
    # the portable surface, so the extra layout/widget fixture must agree on
    # the VM and under `oskel build`.
    add_test(NAME oskel.build_binary_ui_extra
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_extra"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_extra.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The first widget batch (`Toolbar`, `Icon`, `IconButton`, `Link`,
    # `ToggleButton`, `SegmentedControl`, `Avatar`, `Skeleton`, `EmptyState`
    # and `StatusBar`) is plain Oskel over the same portable surface.
    add_test(NAME oskel.build_binary_ui_batch1
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_batch1"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_batch1.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The second batch (`Calendar`, `DatePicker`, `ColorPicker`, `FilePicker`,
    # `CodeEditor` and `Combobox`) rides the same portable surface.
    add_test(NAME oskel.build_binary_ui_batch2
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_batch2"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_batch2.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The third batch (`Accordion`, `Timeline`, `Drawer` and
    # `CommandPalette`) stays on the same portable surface.
    add_test(NAME oskel.build_binary_ui_batch3
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_batch3"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_batch3.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The fourth batch (`MenuBar`, the two sliders, `Rating`, `RadioGroup`,
    # `Stepper`, `Tabs`, `Pagination`, `Expander`, `TreeView`, `Alert`,
    # `FormField` and `Image`) closes the visual coverage of the widget set.
    add_test(NAME oskel.build_binary_ui_batch4
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_batch4"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_batch4.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The layout gallery composes `FlexLayout`, `GridLayout`, `StackLayout`,
    # `CenterLayout`, `SplitLayout` and `Overlay` on one page.
    add_test(NAME oskel.build_binary_ui_layout_gallery
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_layout_gallery"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_layout_gallery.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `BorderLayout`, `DockLayout`, `FlowLayout` and `AspectRatioLayout` are
    # plain Oskel over the same portable surface.
    add_test(NAME oskel.build_binary_ui_layout_containers
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_layout_containers"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_layout_containers.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # A window-level font family/file rides the display list unchanged.
    add_test(NAME oskel.build_binary_ui_font
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_font"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_font.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `Carousel` swaps one child at a time and wraps its previous/next
    # controls on the portable surface.
    add_test(NAME oskel.build_binary_ui_carousel
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_carousel"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_carousel.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `OtpInput` filters digits, stops at its length and draws one box per
    # digit on the portable surface.
    add_test(NAME oskel.build_binary_ui_otp_input
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_otp_input"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_otp_input.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `SearchField` adds a clear control and a search callback to `TextField`;
    # the editing and focus paths stay on the portable surface.
    add_test(NAME oskel.build_binary_ui_search_field
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_search_field"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_search_field.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `PasswordField` masks its value until the reveal control is clicked; the
    # text, editing and focus paths stay on the portable surface.
    add_test(NAME oskel.build_binary_ui_password_field
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_password_field"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_password_field.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `NumberField` adds minus/plus steppers to `TextField` and commits only
    # whole integers; the editing and focus paths stay on the portable surface.
    add_test(NAME oskel.build_binary_ui_number_field
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_number_field"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_number_field.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `SplitButton` composes a primary button with an action menu; selection,
    # dismissal and focus stay on the portable surface.
    add_test(NAME oskel.build_binary_ui_split_button
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_split_button"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_split_button.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `DateRangePicker` composes two `DatePicker`s and keeps the range ordered
    # on the portable surface.
    add_test(NAME oskel.build_binary_ui_date_range_picker
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_date_range_picker"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_date_range_picker.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `TagInput` composes `Chip`s and a `TextField` and keeps its tag list
    # deduplicated on the portable surface.
    add_test(NAME oskel.build_binary_ui_tag_input
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_tag_input"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_tag_input.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `Dialog` wraps `Modal` with a message and a caller-supplied button row;
    # the confirm helper is a facade function over the same portable surface.
    add_test(NAME oskel.build_binary_ui_dialog
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_dialog"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_dialog.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `TimePicker` extends `TextField` with a validated `HH:MM` value and
    # minute stepping, all on the portable surface.
    add_test(NAME oskel.build_binary_ui_time_picker
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_time_picker"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_time_picker.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `ContextMenu` opens a `Menu` at a pointer position and clamps it to the
    # viewport; selection and outside dismissal stay on the portable surface.
    add_test(NAME oskel.build_binary_ui_context_menu
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_context_menu"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_context_menu.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `Popover` anchors a content surface to a widget, flips when the preferred
    # side does not fit and closes on an outside click; it stays on the same
    # portable surface as the rest of the widget layer.
    add_test(NAME oskel.build_binary_ui_popover
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_popover"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_popover.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `TransferList` moves picked items between two `List`s with buttons.
    add_test(NAME oskel.build_binary_ui_transfer_list
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_transfer_list"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_transfer_list.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `Sparkline` scales samples into a line or a row of bars over the same
    # portable display list, so the VM and the compiled image agree.
    add_test(NAME oskel.build_binary_ui_sparkline
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_sparkline"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_sparkline.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The browser event bridge is pure Oskel over the same portable surface:
    # its event codes, focus, text editing and pointer dispatch must agree on
    # the VM and under `oskel build`.
    add_test(NAME oskel.build_binary_ui_browser
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_browser"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_browser.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # Ctrl+C/Ctrl+X go through the clipboard protocol and Ctrl+V is left to
    # the host; the bridge must print the same lines under `oskel build`.
    add_test(NAME oskel.build_binary_ui_clipboard
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_clipboard"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_clipboard.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # Text-field undo/redo is pure Oskel over the portable surface: the history,
    # the shortcuts and selection restoration must agree under `oskel build`.
    add_test(NAME oskel.build_binary_ui_undo
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_undo"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_undo.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # Word-wise caret movement and deletion are pure Oskel too; the same
    # boundaries must hold under `oskel build`.
    add_test(NAME oskel.build_binary_ui_word
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_word"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_word.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # Ctrl+Home/End and Shift+Up/Down/PageUp/PageDown are pure Oskel too; the
    # document ends and the row/page selection must agree under `oskel build`.
    add_test(NAME oskel.build_binary_ui_navigation
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_navigation"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_navigation.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The application widgets (Select, TabView, Spinner, Modal, Toast and
    # Tooltip) are plain Oskel over the same portable surface, so their layout,
    # display list and pointer behaviour must agree with the VM.
    add_test(NAME oskel.build_binary_ui_application
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_application"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_application.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `std.ui.animation` is pure Oskel over the portable surface: easing,
    # tweens and the `Animated` wrapper must agree on the VM and under
    # `oskel build`.
    add_test(NAME oskel.build_binary_ui_animation
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_animation"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_animation.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `std.ui.layout.FlexLayout` is plain Oskel over the same portable surface:
    # its measured sizes, placed frames and interaction surface must agree on
    # the VM and under `oskel build`.
    add_test(NAME oskel.build_binary_ui_layout
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_ui_layout"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_layout.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `std.path` is plain Oskel over the portable primitive surface, so it must
    # build to a native binary and agree with the VM. The fixture is the guard
    # that keeps the module on the portable primitive surface.
    add_test(NAME oskel.build_binary_path
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_path"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_path.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `random()`/`seed()` are implemented in the AOT backend as `mt19937_64` in
    # machine code, with the same reduction formulas as the VM (PHASE 7c.5b.6).
    # The fixture reseeds every stream, because only a seeded sequence is
    # reproducible across the two engines: the VM seeds from `std::random_device`
    # and a native binary from the standard's default seed (BACKLOG §6 item 25).
    add_test(NAME oskel.build_binary_random
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_random"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_random.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `pcall` is the only way to recover from a `panic` raised inside a function
    # chosen at run time (BACKLOG §6 item 4): the AOT runtime reports a failure
    # by exiting, so the builtin installs a handler the error sink jumps back
    # into. The fixture exercises a success, a caught failure, a nested catch and
    # a closure, and must agree with the VM line for line.
    add_test(NAME oskel.build_binary_pcall
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_pcall"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_pcall.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # Every fixed-arity builtin rejects a call with the wrong argument count,
    # like the VM (BACKLOG §6 item 25). Without the guard the AOT builtin read
    # its operand from an argument window nobody wrote, so `type()` returned a
    # garbage name and `chr(65, 1)` returned "A" while the VM raised. `pcall`
    # turns each raised error into `{ok, value, error}`, so the fixture can
    # assert the failure end to end and still agree with the VM line for line.
    add_test(NAME oskel.build_binary_builtin_arity
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_builtin_arity"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_builtin_arity.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # An in-capacity array store and `push` are written inline (PHASE 14.8). The
    # fixture pins the growth boundary, a negative index that stays negative
    # after the adjustment, the length bump and `push` returning its receiver.
    add_test(NAME oskel.build_binary_array_store
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_array_store"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_array_store.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The callback-taking array methods -- `map`, `filter`, `each`, `find`,
    # `any`, `all` (PHASE 7c.3h). They are the first emitted helpers that call
    # back into the program through `oskel_call`, so the callback runs real
    # Oskel code inside the helper. The fixture pins the whole surface,
    # including `each` returning the receiver and `find` returning nil.
    add_test(NAME oskel.build_binary_array_callbacks
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_array_callbacks"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_array_callbacks.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The folding array methods -- `reduce`, `sum`, `join` (PHASE 7c.3h).
    # `reduce` is the first emitted helper that hands its callback two values,
    # so the fixture pins the argument-window ordering; `sum` pins the all-int
    # fast path and its switch to a double, and `join` pins the `toString`
    # rendering of both the items and the separator.
    add_test(NAME oskel.build_binary_array_folds
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_array_folds"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_array_folds.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `std.collections` is plain Oskel over the portable primitive surface, so
    # it must build to a native binary and agree with the VM. The fixture is the
    # guard that keeps the module on the portable primitive surface.
    add_test(NAME oskel.build_binary_collections
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_collections"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_collections.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The collection classes (`Stack`, `Queue`, `Deque`, `Set`, `Bag`,
    # `PriorityQueue`, `LruCache`, `RingBuffer`, `LinkedList`, `SortedSet`,
    # `SortedMap`, `MultiMap`, `Trie`, `UnionFind`, `BitSet`) are plain Oskel
    # over arrays, maps and closures, so the AOT backend must reproduce every
    # line. The fixture is the guard that keeps the classes on the portable
    # surface.
    add_test(NAME oskel.build_binary_collection_classes
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_collection_classes"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_collection_classes.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The array, hash-map and hash-set class modules are portable too.
    add_test(NAME oskel.build_binary_collection_containers
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_collection_containers"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_collection_containers.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The `Map` update surface, the bulk `ArrayList` operations and the
    # conventional `ArrayDeque`/`LinkedQueue`/`LinkedStack` spellings are
    # portable too.
    add_test(NAME oskel.build_binary_collection_aliases
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_collection_aliases"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_collection_aliases.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `std.strings` is plain Oskel over the portable primitive surface, so it
    # must build to a native binary and agree with the VM. The fixture pins
    # slicing, code-point indices and the padding/shortening arithmetic.
    add_test(NAME oskel.build_binary_strings
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_strings"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_strings.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `std.csv` is plain Oskel over the portable primitive surface, so its
    # RFC 4180 reader and writer must build to a native binary and agree with
    # the VM. The fixture pins quoting, embedded newlines, the header helpers
    # and a table large enough to exercise the writer's chunked assembly.
    add_test(NAME oskel.build_binary_csv
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_csv"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_csv.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `std.sql` is plain Oskel over the portable primitive surface, so its
    # tokenizer, statement splitter, quoting and named-parameter binder must
    # build to a native binary and agree with the VM. The fixture pins the
    # token positions, the dialect's quoting rules and SQLite's numbering.
    add_test(NAME oskel.build_binary_sql
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_sql"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_sql.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `std.bytes` is plain Oskel over arrays and code points, so the UTF-8,
    # hexadecimal, Base64 and fixed-width codecs must build to a native binary
    # and agree with the VM.
    add_test(NAME oskel.build_binary_bytes
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_bytes"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_bytes.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `parseIntAt`/`parseDoubleAt` scan a number from a byte offset, so a
    # numeric field costs no substring allocation. The AOT binary must match
    # the VM byte for byte, including the failure messages.
    add_test(NAME oskel.build_binary_parse_at
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_parse_at"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_parse_at.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `std.mem` is plain Oskel over the portable pointer handles (`buffer`,
    # `loadByte`, `storeByte`, `cstring`, `cstr`, `byteLen`, `free`), so the
    # owned Buffer, borrowed Span and CString layer must build to a native
    # binary and agree with the VM.
    add_test(NAME oskel.build_binary_mem
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_mem"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_mem.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `std.decimal` is a pure-Oskel BigDecimal over arrays and strings, so its
    # arbitrary-precision arithmetic must build to a native binary and agree
    # with the VM.
    add_test(NAME oskel.build_binary_decimal
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_decimal"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_decimal.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `std.io` is plain Oskel over strings, and its readers and writers are
    # ordinary classes (maps with closures), so it must build to a native binary
    # and agree with the VM. The fixture also pins that an instance travels
    # through a function.
    add_test(NAME oskel.build_binary_io
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_io"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_io.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # Regression for the string-builder corruption: `oskel_sb_append_escaped`
    # kept its loop index in r13, the arena cursor (`kAotArenaCursor`, entry.h),
    # and pushed/popped it around the allocating `oskel_sb_append`, so a
    # collection whose rendered text crossed the builder's 64-byte initial
    # capacity came out garbled. This fixture renders arrays and maps of strings
    # well past that size; the harness compares the binary with the VM byte for
    # byte, so the corruption cannot come back silently.
    add_test(NAME oskel.build_binary_string_repr
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_string_repr"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_string_repr.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # A `class` (PHASE 6.8) is sugar the parser erases into a map plus closures
    # capturing `self`, so the AOT backend lowers it with no backend work. The
    # fixture is the guard that keeps the desugaring on the portable primitive
    # surface, so `class` stays identical on the VM and in a native binary.
    add_test(NAME oskel.build_binary_classes
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_classes"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_classes.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `interface`/`trait` declarations (PHASE 12.1) are compile-time contracts:
    # the parser validates each `implements` method and emits no bytecode, so
    # the AOT backend runs the class desugaring unchanged.
    add_test(NAME oskel.build_binary_interfaces
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_interfaces"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_interfaces.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `extends`/`super` (PHASE 12.1) are parser desugaring over maps and
    # closures too, including an imported parent, an inherited interface
    # default and a class module. The native binary must match the VM output.
    add_test(NAME oskel.build_binary_class_inheritance
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_class_inheritance"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_class_inheritance.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # An `enum` (PHASE 6.9) is compile-time metadata too: a declaration emits
    # nothing and a member folds to a `LOADK`, so the fixture proves the VM and
    # a native binary agree on every form (`Color.RED`, bare `case RED`).
    add_test(NAME oskel.build_binary_enum
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_enum"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/62_enum.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # An imported enum is compile-time metadata too: the compiler registers it
    # from the module's declarations, so the qualified, short, aliased and
    # selective forms all fold to the same `LOADK`. The fixture proves the VM
    # and a native binary agree on the cross-module forms.
    add_test(NAME oskel.build_binary_enum_import
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_enum_import"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/63_enum_import.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    add_test(NAME oskel.build_binary_enum_wildcard
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_enum_wildcard"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/64_enum_wildcard.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `async fn` / `await` (PHASE 11.1) add no opcode and no builtin: a future is
    # a map the compiler builds with `NEWTABLE`/`SETTABLE`, and `await` reads it
    # with `GETTABLE` plus a `panic` call. The fixture proves the VM and a
    # native binary agree on the payload, recursion, methods and error values.
    add_test(NAME oskel.build_binary_async
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_async"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/65_async.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # An async function crosses a module boundary as an ordinary closure, so the
    # importer's `await` reads the same future map. The fixture awaits an
    # exported async function both qualified and through an alias.
    add_test(NAME oskel.build_binary_async_modules
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_async_modules"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/119_async_modules.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The scheduler (PHASE 11.2.2) is ordinary Oskel over maps and arrays, so
    # the VM, a native binary and WASM must produce the same task order.
    add_test(NAME oskel.build_binary_async_scheduler
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_async_scheduler"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_async_scheduler.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # A top-level `await` (PHASE 11.2.4a) needs no backend support: it is the
    # same helper call the compiler emits inside an async function.
    add_test(NAME oskel.build_binary_async_top_level
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_async_top_level"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_async_top_level.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # PHASE 11.2.3: the state-machine splitter adds no opcode either. The same
    # fixture runs on the VM and in a native binary, so a suspension that only
    # works in one backend cannot pass.
    add_test(NAME oskel.build_binary_async_suspend
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_async_suspend"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/129_async_suspend.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # PHASE 11.2.3b: the shapes the continuation splitter rejected (loops,
    # `switch`, `defer` and `try` across an `await`, a ternary branch) now
    # suspend like any other expression, on all three engines.
    add_test(NAME oskel.build_binary_async_suspend_b
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_async_suspend_b"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/130_async_suspend_b.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # PHASE 11.2.5b: cancellation and the cooperative timer. Both live in the
    # generated scheduler prelude, so the binary and the module must agree with
    # the VM line for line; `native_build_async_cancel.oskl` prints every
    # cancellation shape and `126_async_sleep.oskl` the timer's ordering.
    add_test(NAME oskel.build_binary_async_cancel
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_async_cancel"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_async_cancel.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    add_test(NAME oskel.build_binary_async_sleep
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_async_sleep"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/126_async_sleep.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # PHASE 11.2.6: async lambdas, Future chaining and the join/all/race
    # combinators are all ordinary closures over the same prelude, so the VM,
    # the native binary and WASM must print the same lines.
    add_test(NAME oskel.build_binary_async_surface
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_async_surface"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/127_async_surface.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # PHASE 11.2.6c: the drain loop parks in the `entry.wait` handle instead of
    # spinning on `clock()`. The fixture asserts the wake order, that the sleep
    # really waited and that the loop ran a handful of steps rather than
    # thousands, and it drives `awaitReady` through a real file handle -- the
    # descriptor half of the same hook, which the binary marshals itself.
    add_test(NAME oskel.build_binary_async_event_loop
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_async_event_loop"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_async_event_loop.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The same fixture in hosted mode: on Windows the file handle is a CRT
    # descriptor, so the wait helper maps it with `_get_osfhandle` before
    # `WaitForMultipleObjects`; Linux and macOS use `poll(2)` in both modes.
    if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32 OR
        CMAKE_SYSTEM_NAME STREQUAL "Darwin") AND
       CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
      add_test(NAME oskel.build_hosted_async_event_loop
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_hosted_async_event_loop"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_async_event_loop.oskl"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
      set_tests_properties(oskel.build_hosted_async_event_loop PROPERTIES TIMEOUT 60)
    endif()

    # The pointer builtins (BACKLOG §6 item 25): `cstring`/`cstr`/`buffer`/
    # `byteLen`/`loadByte`/`storeByte`/`intToPtr`/`ptrToInt`/`free` are opaque
    # handles an `AotPtr` in the arena backs, so every target emits them. The
    # fixture compares the binary with the VM byte for byte.
    add_test(NAME oskel.build_binary_pointers
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_pointers"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_pointers.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `readFile`/`writeFile`/`fileExists` are written against the prelude's
    # `open`/`readFd`/`writeFd`/`close` handles, so the syscall (Linux) or
    # kernel32 (Windows) difference stays in the prelude. Every target with a
    # file system emits them; bare metal rejects them by name.
    add_test(NAME oskel.build_binary_files
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_files"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_files.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # Streaming file handles behind `std.fs.File` (PHASE 7g): open/read/write/
    # seek/close, append, and the whole-file helpers. The fixture uses the same
    # path in both runs, so `writeText` truncates the file before each one.
    add_test(NAME oskel.build_binary_fs
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_fs"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_fs.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `clock()` reads the `entry.monotonic` handle and subtracts the origin the
    # chunk captured at entry, so it reports elapsed time. Every target backs it,
    # and only the shape is compared: the two runs happen at different times.
    add_test(NAME oskel.build_binary_clock
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_clock"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_clock.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `std.os`/`std.sys` are facades over builtins every target seeds:
    # `platform()`/`arch()` are compile-time names, `time()`/`clock()` read the
    # prelude handles, and `exit` is the shared process exit. The fixture keeps
    # the VM and the binary on the same names.
    add_test(NAME oskel.build_binary_os_sys
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_os_sys"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_os_sys.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `args()` reads the array the entry point builds from `(argc, argv)`, and
    # every prelude but bare metal's provides one: the Linux `_start` reads the
    # initial stack and the Windows entry point parses the command line with
    # `__getmainargs`. The same fixture runs on both, so the Windows quoting
    # rules (an argument with a space) are compared with the VM's.
    add_test(NAME oskel.build_binary_args
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_args"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_args.oskl"
        "-DOSKEL_ARGS=alpha;beta;two words"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")
    # A bare-metal boot has no command line, so the build must reject `args()`
    # by name instead of leaving it as the "read but never assigned" a typo
    # produces.
    add_test(NAME oskel.build_args_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_args_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_args_error.oskl"
        "-DOSKEL_TARGET=x86_64-freestanding-sysv"
        "-DEXPECTED_MESSAGE=args\\(\\) needs a process argument vector"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    # Dynamic FFI needs a host loader at run time (BACKLOG §20 item 10), and a
    # native image has none: its C symbols are link-time relocations, which is
    # what an `extern "C"` declaration produces. Every target rejects it -- the
    # hosted mode too -- and the message names the builtin the program read, so
    # a typo and a missing feature stay distinguishable. The second fixture
    # binds through `cfn` alone, so the two names are covered separately.
    foreach(dyn_mode "")
      set(mode_suffix "")
      set(mode_args "")
      if(NOT dyn_mode STREQUAL "")
        set(mode_suffix "_${dyn_mode}")
        set(mode_args "-DOSKEL_BUILD_MODE=${dyn_mode}")
      endif()
      # A hosted image seeds `dlopen`/`dlsym`, so only a freestanding target
      # rejects the loader; the `cfn` fixture below covers the hosted half.
      set(dyn_expected "dlopen\\(\\) needs a host dynamic loader")
      add_test(NAME "oskel.build_dyn_ffi${mode_suffix}_error"
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_dyn_ffi${mode_suffix}_error"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_dyn_ffi.oskl"
          ${mode_args}
          "-DEXPECTED_MESSAGE=${dyn_expected}"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
    endforeach()
    add_test(NAME oskel.build_dyn_ffi_wasm_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_dyn_ffi_wasm_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_dyn_ffi.oskl"
        "-DOSKEL_TARGET=wasm32-freestanding-wasm"
        "-DEXPECTED_MESSAGE=dlopen\\(\\) needs a host dynamic loader"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
    # The happy path of the loader: a hosted image opens the running process
    # and resolves a symbol, and the answers must match the VM's.
    add_test(NAME oskel.build_hosted_dyn_ffi_loader
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_hosted_dyn_ffi_loader"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_dyn_ffi_loader.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")

    # A freestanding image has no loader, so `cfn` keeps the loader's refusal
    # there: it is the same missing feature, named by the builtin the program
    # read.
    add_test(NAME oskel.build_dyn_ffi_cfn_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_dyn_ffi_cfn_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_dyn_ffi_cfn.oskl"
        "-DEXPECTED_MESSAGE=cfn\\(\\) needs a host dynamic loader"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    # `cfn` with a literal prototype, in a hosted image: the thunk is built at
    # compile time and the address only has to be matched to it at run time, so
    # the calls must answer exactly what the VM answers. The fixture covers two
    # distinct prototypes (the dispatch table), a reuse of one of them, a
    # callable stored in an array and a C variadic (the tail walk plus `al`).
    add_test(NAME oskel.build_hosted_cfn
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_hosted_cfn"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_cfn.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")

    # `std.ffi` is the named layer over those three builtins, so it inherits
    # the same limit: a program that imports it is a development-engine
    # program. The fixture pins the refusal on every target and on WASM, so a
    # user meets the dedicated message instead of the generic "read but never
    # assigned" a typo produces.
    # The module captures all three names, so a freestanding image meets the
    # loader's refusal first.
    add_test(NAME oskel.build_std_ffi_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_std_ffi_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_std_ffi.oskl"
        "-DEXPECTED_MESSAGE=dlopen\\(\\) needs a host dynamic loader"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
    # A hosted image backs all three, so the module's `resolve` (which passes
    # its prototype to `cfn` as a variable) must answer what the VM answers.
    add_test(NAME oskel.build_hosted_std_ffi
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_hosted_std_ffi"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_std_ffi.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
    add_test(NAME oskel.build_std_ffi_wasm_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_std_ffi_wasm_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_std_ffi.oskl"
        "-DOSKEL_TARGET=wasm32-freestanding-wasm"
        "-DEXPECTED_MESSAGE=dlopen\\(\\) needs a host dynamic loader"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    # The field-type check runs in the compiler, so `oskel build` rejects a
    # mistyped field assignment exactly as the VM does, with the same message
    # and exit 65, and writes no binary (PHASE 6.8).
    add_test(NAME oskel.build_class_field_type_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_class_field_type_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/errors/class_field_type_self.oskl"
        "-DEXPECTED_MESSAGE=cannot assign 'string' to 'int' in field 'x' of class 'Point'"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    # A method reassignment and the forgotten-field check both live in the
    # compiler, so `oskel build` rejects them exactly as the VM does, with the
    # same message and exit 65, and writes no binary (PHASE 6.8.1).
    add_test(NAME oskel.build_class_method_reassign_type_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_class_method_reassign_type_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/errors/class_method_reassign_type.oskl"
        "-DEXPECTED_MESSAGE=cannot assign 'int' to method 'get' of class 'Point'"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
    add_test(NAME oskel.build_class_method_reassign_arity_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_class_method_reassign_arity_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/errors/class_method_reassign_arity.oskl"
        "-DEXPECTED_MESSAGE=a replacement for method 'get' of class 'Point' must take 0 parameters, got 1"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
    # A cast names one runtime type and one test, so an unknown name, a nullable
    # and a union are rejected by the parser (item 43d).
    add_test(NAME oskel.build_cast_not_runtime_type
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_cast_not_runtime_type"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/errors/cast_not_runtime_type.oskl"
        "-DEXPECTED_MESSAGE='Foo' is not a runtime type"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
    add_test(NAME oskel.build_cast_nullable
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_cast_nullable"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/errors/cast_nullable.oskl"
        "-DEXPECTED_MESSAGE=a cast names one runtime type; use 'match' to handle a nullable"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
    add_test(NAME oskel.build_cast_union
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_cast_union"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/errors/cast_union.oskl"
        "-DEXPECTED_MESSAGE=a cast names one runtime type; use 'match' to handle a union"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    add_test(NAME oskel.build_class_uninitialized_field_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_class_uninitialized_field_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/errors/class_uninitialized_field.oskl"
        "-DEXPECTED_MESSAGE=field 'timeout' of class 'Config' is declared 'int' but 'init' never assigns it"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
    add_test(NAME oskel.build_class_compound_init_field_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_class_compound_init_field_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/errors/class_compound_init_field.oskl"
        "-DEXPECTED_MESSAGE=field 'n' of class 'Counter' is declared 'int' but 'init' only updates it in place"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    # A labeled `break`/`continue` is resolved in the compiler, so `oskel build`
    # rejects an unknown label, a label on a non-loop and a labeled jump out of
    # a `defer` body with the VM's message and exit 65, and writes no binary.
    add_test(NAME oskel.build_label_unknown_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_label_unknown_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/errors/label_unknown.oskl"
        "-DEXPECTED_MESSAGE=unknown loop label 'nope'"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
    add_test(NAME oskel.build_label_not_loop_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_label_not_loop_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/errors/label_not_loop.oskl"
        "-DEXPECTED_MESSAGE=a label must precede a loop"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
    add_test(NAME oskel.build_label_break_in_defer_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_label_break_in_defer_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/errors/label_break_in_defer.oskl"
        "-DEXPECTED_MESSAGE='break' is not allowed inside a 'defer' block"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
    add_test(NAME oskel.build_label_double_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_label_double_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/errors/label_double.oskl"
        "-DEXPECTED_MESSAGE=a loop may have only one label"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    # The hardened `class` surface must stay on the portable primitive surface,
    # so this fixture proves field defaults, method replacement and the
    # initializer check all build and agree with the VM (PHASE 6.8.1).
    add_test(NAME oskel.build_binary_class_hardening
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_binary_class_hardening"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/60_class_hardening.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # The VM suite runs every `tests/*.oskl` fixture; this list is the subset
    # that also compiles to a native image and must agree with the VM. It used
    # to be curated by hand, so a fixture the AOT backend silently diverged on
    # was not covered: a sweep of the unregistered scripts found three
    # (`44_range_length`, `58_classes`, `61_class_field_typo`) whose binary
    # exited 70 while the VM passed, and nothing failed. Registering the whole
    # agreeing set is the gate. The scripts that are deliberately absent are
    # named in `docs/BACKLOG.md` §19 #1 with the reason (host-only modules, the
    # freestanding `extern "C"` refusals and one compile-error fixture).
    set(oskel_aot_parity_fixtures
      01_basics 02_strings 03_control 04_functions 05_collections 07_scope
      08_constants 09_lambdas 10_closure_scopes 11_cycles 12_float_map_keys 13_modules
      14_switch 15_defer 16_types 17_nullability 18_structs 19_native_fn
      20_variadic 22_slicing 24_error_type 25_try_catch 27_void 28_ffi_types
      30_ffi_ptr 34_unions 35_must_use 36_deprecated 111_deprecated_modules 112_logical_assign 37_do_while 113_slice_step
      38_braceless_bodies 39_for_in_parens 40_for_in_key_value 41_float_literal_range 42_double_format 43_cyclic_equality
      44_range_length 45_int_conversion 46_string_pad 47_deep_container_teardown 48_int64_min 49_const_overflow
      50_path_nul 51_int_string_bases 52_unicode_case 55_std_json 56_std_datetime 57_std_path
      58_classes 115_std_collections 59_std_strings 61_class_field_typo 116_std_io 117_enum_switch
      118_std_fs 66_std_os_sys 67_std_bytes 68_std_decimal 69_interfaces 120_interfaces_modules
      121_interfaces_modules_namespace 122_interfaces_modules_qualified 123_interfaces_modules_wildcard 70_try_defer 71_async_cancel 124_async_errors
      125_async_scheduler 128_async_surface_names 72_async_top_level 135_std_csv
      73_async_event_loop 136_std_hash
      74_std_uuid 75_std_url 76_std_cli 77_std_log 78_std_semver 79_std_terminal
      81_incdec 82_deep_recursion 83_annotations 84_class_inheritance 137_class_inheritance_modules 138_std_net
      85_std_http 139_std_mem 92_generics 93_std_regex 99_bound_method_cache 100_map_index_threshold 101_std_sql 104_std_sql_builder 102_shared_method_table native_build_ctor native_build_cli native_build_hash native_build_http native_build_http_cookie_mime native_build_log native_build_log_file
      native_build_net native_build_regex native_build_semver native_build_shared_methods native_build_string_iteration native_build_terminal native_build_url native_build_uuid native_build_dispatch_ic native_build_field_ic native_build_range_iter
      103_lambda_inference native_build_concat_chain 105_language_features 106_labeled_loops
      109_annotations_import 110_union_narrowing union_member_common 147_module_public 149_match 150_match_expr
      151_imported_struct 154_unicode_whitespace 158_std_collection_advanced 159_override
      160_std_collection_containers 161_std_collection_aliases member_builtin_surface statement_terminator native_build_memsize
      163_std_skip_list 164_std_navigable 165_std_tree_multimap 166_std_collection_extras native_build_arm64
    )
    if(NOT WIN32)
      # `poll` answers a bad descriptor with zero ready descriptors, while the
      # Windows wait maps a CRT descriptor and reports the VM's invalid-input
      # error; that half is `oskel.build_runtime_error_wait_invalid`.
      list(APPEND oskel_aot_parity_fixtures native_build_wait_invalid_posix)
    endif()
    foreach(oskel_parity_fixture IN LISTS oskel_aot_parity_fixtures)
      add_test(NAME oskel.build_binary_${oskel_parity_fixture}
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_binary_${oskel_parity_fixture}"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/${oskel_parity_fixture}.oskl"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")
    endforeach()

    # `input()` reads standard input on every AOT target now, so the harness
    # feeds the same file to the VM and the image. The freestanding case covers
    # the syscall/kernel32 line reader; the hosted one the CRT descriptor.
    add_test(NAME oskel.build_binary_input
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_binary_input"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_input.oskl"
        "-DOSKEL_STDIN=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_input.stdin"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")
    if(NOT WIN32)
      add_test(NAME oskel.build_hosted_input
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_hosted_input"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_input.oskl"
          "-DOSKEL_STDIN=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_input.stdin"
          "-DOSKEL_BUILD_MODE=hosted"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")
    endif()

    # An `extern "C"` symbol is a host binding the AOT backend cannot resolve
    # (the FFI lowering is PHASE 7f), so `oskel build` must fail with the
    # dedicated message and write no binary.
    add_test(NAME oskel.build_extern_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_extern_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_extern.oskl"
        "-DEXPECTED_MESSAGE=extern \"C\" symbol 'getpid' cannot be resolved by the AOT backend"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
    # A UI program selects the hosted link mode automatically, so an explicit
    # `--mode freestanding` is the remaining rejection: it must fail with the
    # dedicated message and write no binary. The fixture imports the module, so
    # it also pins that the mode is chosen from the program, not from a flag.
    add_test(NAME oskel.build_sdl_freestanding_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_sdl_freestanding_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_sdl_freestanding.oskl"
        "-DOSKEL_BUILD_MODE=freestanding"
        "-DEXPECTED_MESSAGE=std\\.ui requires a hosted binary"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
    # `std.internal.net` is `extern "C"` over the host C library, so each
    # destination that cannot carry it refuses by name, with exit 65 and no
    # binary: freestanding has no C library, WebAssembly has no socket import,
    # and Windows still needs the Winsock binding (BACKLOG §6 item 40).
    add_test(NAME oskel.build_net_freestanding_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_net_freestanding_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_net_freestanding.oskl"
        "-DOSKEL_BUILD_MODE=freestanding"
        "-DEXPECTED_MESSAGE=std\\.internal\\.net requires a hosted binary"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
    add_test(NAME oskel.build_net_wasm_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_net_wasm_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_net_freestanding.oskl"
        "-DOSKEL_TARGET=wasm32-freestanding-wasm"
        "-DEXPECTED_MESSAGE=std\\.internal\\.net is unavailable on WebAssembly"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
    # `std.clib` is a hosted binding, so a freestanding image and WebAssembly --
    # the two destinations with no C library -- refuse it by name. macOS and
    # Windows carry it now that the accessor is a builtin, and their images are
    # exercised by `oskel.build_clib_hosted` below.
    add_test(NAME oskel.build_clib_freestanding_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_clib_freestanding_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_clib_freestanding.oskl"
        "-DOSKEL_BUILD_MODE=freestanding"
        "-DEXPECTED_MESSAGE=std\\.clib requires a hosted binary"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
    add_test(NAME oskel.build_clib_wasm_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_clib_wasm_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_clib_freestanding.oskl"
        "-DOSKEL_TARGET=wasm32-freestanding-wasm"
        "-DEXPECTED_MESSAGE=std\\.clib is unavailable on WebAssembly"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    # `std.http.client` is the public module over the same binding, and it must
    # inherit the refusal: importing the client has to load `std.internal.net`
    # and record the requirement, or a destination without a host would emit a
    # binary the lowerer cannot fill. These three pin that inheritance through
    # the client module rather than the binding.
    add_test(NAME oskel.build_http_client_freestanding_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_http_client_freestanding_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/132_http_client.oskl"
        "-DOSKEL_BUILD_MODE=freestanding"
        "-DEXPECTED_MESSAGE=std\\.internal\\.net requires a hosted binary"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")
    add_test(NAME oskel.build_http_client_wasm_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_http_client_wasm_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/132_http_client.oskl"
        "-DOSKEL_TARGET=wasm32-freestanding-wasm"
        "-DEXPECTED_MESSAGE=std\\.internal\\.net is unavailable on WebAssembly"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    # `--link-lib` without `--mode hosted`, and a name that is not a library
    # name, are usage errors (exit 64), not silently accepted flags.
    add_test(NAME oskel.build_link_lib_usage_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_sdl_freestanding.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_usage_error.cmake")
    # `--emit-header` needs a library build beside it, and a valued option
    # without a value is a usage error; neither may write a file.
    add_test(NAME oskel.build_emit_header_usage
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/export_fn_library.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_emit_header_usage.cmake")
    # `oskel build` starts `oskelc`: a successful build produces a runnable
    # binary, a compile error keeps the compiler's exit code, and a missing
    # compiler is named instead of failing silently.
    add_test(NAME oskel.build_forwards
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/examples/hello.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/oskel_build_forwards.cmake")
    # A `native fn` the AOT backend has no stub for fails the same way, with a
    # message that says `native fn` rather than `extern "C"` (PHASE 7f.1).
    add_test(NAME oskel.build_native_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_native_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_native_error.oskl"
        "-DEXPECTED_MESSAGE=native fn 'getpid' cannot be resolved by the AOT backend"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    # A qualified access to a module's native export
    # (`modules.hostclock.getpid()`) reads the module table with `GETTABLE`, so
    # before PHASE 7f.2 the lowerer could not see the use and emitted a binary
    # that faulted at run time. The compiler now records the use, so the build
    # must fail with the same dedicated message.
    add_test(NAME oskel.build_native_qualified_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_TEST_NAME=oskel.build_native_qualified_error"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_qualified_error.oskl"
        "-DEXPECTED_MESSAGE=native fn 'getpid' cannot be resolved by the AOT backend"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    # A runtime error in a generated binary must behave exactly like the VM:
    # the same stderr text and the same exit code (70), with no recovery. The
    # fixture also runs on the VM as an ordinary script (oskel.aot_runtime_error
    # below), which is the reference this test compares against.
    add_test(NAME oskel.build_runtime_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_runtime_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/aot_runtime_error.oskl"
        "-DOSKEL_EXPECTED_EXIT=70"
        "-DOSKEL_CHECK_NO_POSITIONS=1"
        "-DOSKEL_CHECK_NO_SNIPPET=1"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/aot_runtime_error.cmake")

    if(WIN32)
      # A descriptor `_get_osfhandle` rejects is the VM's invalid-input error,
      # not the bare-metal "target cannot wait" wording. The POSIX half of the
      # same hook is `oskel.build_binary_native_build_wait_invalid_posix`.
      add_test(NAME oskel.build_runtime_error_wait_invalid
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_runtime_error_wait_invalid"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/aot/wait_invalid_windows.oskl"
          "-DOSKEL_BUILD_MODE=hosted"
          "-DOSKEL_EXPECTED_EXIT=70"
          "-DOSKEL_EXPECTED_MESSAGE=wait\\(\\) needs a file system"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/aot_runtime_message.cmake")
    endif()

    # A parameter's annotation is not a proof: a call through a value
    # (`let g = f; g("s")`) reaches the body with any type, so a slot seeded
    # from a declared `int` parameter is not provably an int. The fixture
    # copies the parameter into a local the loop promotes to a callee-saved
    # register; the promotion used to read it as an unboxed int and computed a
    # number instead of reporting the operand error the VM reports.
    add_test(NAME oskel.build_runtime_error_param_annotation
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_runtime_error_param_annotation"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/aot_param_annotation.oskl"
        "-DOSKEL_EXPECTED_EXIT=70"
        "-DOSKEL_EXPECTED_MESSAGE=unsupported operand types for '\\+'"
        "-DOSKEL_EXPECTED_TRACE=loop"
        "-DOSKEL_CHECK_NO_POSITIONS=1"
        "-DOSKEL_CHECK_NO_SNIPPET=1"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/aot_runtime_error.cmake")

    # A column above 255 forces the side table's 6-byte encoding (delta u16,
    # line u16, column u16). The report must still name the real column, not
    # the byte-truncated one a 5-byte row would carry.
    add_test(NAME oskel.build_runtime_error_wide_column
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_runtime_error_wide_column"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/aot_runtime_error_wide.oskl"
        "-DOSKEL_EXPECTED_EXIT=70"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/aot_runtime_error.cmake")

    # A fatal error inside a function also prints the call chain the VM prints.
    # The fixture catches the same error once with `pcall` before raising it for
    # real, so the trace must not retain the abandoned frames.
    add_test(NAME oskel.build_stack_trace
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_stack_trace"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_stack_trace.oskl"
        "-DOSKEL_EXPECTED_EXIT=70"
        "-DOSKEL_EXPECTED_TRACE=inner,middle,outer"
        "-DOSKEL_CHECK_NO_POSITIONS=1"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/aot_runtime_error.cmake")

    # A deep trace keeps the VM's bounded shape: innermost ten, `... N more ...`,
    # outermost ten. The exact comparison against the VM's stderr pins the order
    # and the call sites, not merely the presence of a few names.
    add_test(NAME oskel.build_stack_trace_deep
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_stack_trace_deep"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_stack_trace_deep.oskl"
        "-DOSKEL_EXPECTED_EXIT=70"
        "-DOSKEL_EXPECTED_TRACE=f"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/aot_runtime_error.cmake")

    # The source snippet must put the caret at the VM's display column, not its
    # byte column: the fixture puts a two-byte `é` before the failing call.
    add_test(NAME oskel.build_source_snippet
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_source_snippet"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_source_snippet.oskl"
        "-DOSKEL_EXPECTED_EXIT=70"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/aot_runtime_error.cmake")

    # A read of a global before the assignment that fills it must fail at run
    # time with the hosted engine's wording and exit 70, not read the seeded slot
    # as `nil` (BACKLOG §6 item 30). The fixture's assignment exists, so the
    # program compiles and the failure is the runtime one the VM raises.
    # `panic` reports its argument's text like the VM: an error value is its
    # message, not the literal word. A fatal fixture pins the wording on each
    # backend, because `pcall` is VM/AOT-only and cannot carry it to WASM.
    add_test(NAME oskel.build_panic_message
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_panic_message"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_panic_message.oskl"
        "-DOSKEL_EXPECTED_EXIT=70"
        "-DOSKEL_EXPECTED_MESSAGE=boom from a value"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/aot_runtime_error.cmake")

    add_test(NAME oskel.build_unset_global
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_unset_global"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_unset_global.oskl"
        "-DOSKEL_EXPECTED_EXIT=70"
        "-DOSKEL_EXPECTED_MESSAGE=undefined variable 'first'"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/aot_runtime_error.cmake")

    # The same read whose only assignment sits in a function that is never
    # called: the assignment exists in the program, so the read still compiles,
    # and the slot is unset at run time. This is why the analysis runs across
    # every proto and not just the root chunk.
    add_test(NAME oskel.build_unset_global_unreached
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_unset_global_unreached"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_unset_global_fn.oskl"
        "-DOSKEL_EXPECTED_EXIT=70"
        "-DOSKEL_EXPECTED_MESSAGE=undefined variable 'later'"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/aot_runtime_error.cmake")

    # The other side of the check: `nil` is an assignable value, and a read after
    # an assignment reads the value. Both keep the unchecked `globalGet`; a
    # regression that checked every read would fail the first case.
    add_test(NAME oskel.build_global_nil
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_global_nil"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_global_nil.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # `asm fn` (PHASE 11): the AOT backend is the only engine that executes the
    # body, so the fixture is built and run against a golden output instead of
    # the VM. The privileged instruction fixture is never called; building it
    # exercises the emitters a user process cannot execute.
    # The fixture reads its arguments from the System V registers and calls
    # `getpid` through a Linux syscall, so it executes on Linux only. The
    # assembler itself is exercised on Windows by `build_asm_privileged`
    # (which never calls its body) and by `build_asm_bad_mnemonic`.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      add_test(NAME oskel.build_asm
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_asm"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_asm.oskl"
          "-DOSKEL_EXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_expected.txt"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_case.cmake")

      # The same fixture through `.oskc` (the current version carries the bodies): write
      # the image, build from it, and run it against the same golden output.
      add_test(NAME oskel.build_asm_oskc
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_asm_oskc"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_asm.oskl"
          "-DOSKEL_EXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_expected.txt"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_oskc_roundtrip.cmake")

      # PHASE 13.8: a struct parameter (register and class MEMORY), a struct
      # return (register and hidden `sret`), a callback parameter and a C
      # variadic. The `.oskc` round trip also pins the variadic flag the image
      # now carries for an `asm fn`.
      add_test(NAME oskel.build_asm_aggregates
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_asm_aggregates"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_asm_aggregates.oskl"
          "-DOSKEL_EXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_aggregates_expected.txt"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_case.cmake")

      add_test(NAME oskel.build_asm_aggregates_oskc
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_asm_aggregates_oskc"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_asm_aggregates.oskl"
          "-DOSKEL_EXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_aggregates_expected.txt"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_oskc_roundtrip.cmake")
    endif()

    add_test(NAME oskel.build_asm_privileged
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_asm_privileged"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_privileged.oskl"
        "-DOSKEL_EXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_privileged.expected"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_case.cmake")

    add_test(NAME oskel.build_asm_bad_mnemonic
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_asm_bad_mnemonic"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_bad_mnemonic.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_bad_mnemonic.cmake")

    add_test(NAME oskel.build_asm_frame
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_asm_frame"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_frame.oskl"
        "-DEXPECTED_MESSAGE=the body must not write rbp or rsp"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    add_test(NAME oskel.build_asm_frame32
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_asm_frame32"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_frame32.oskl"
        "-DEXPECTED_MESSAGE=the body must not write rbp or rsp"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    add_test(NAME oskel.build_asm_high_byte
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_asm_high_byte"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_high_byte.oskl"
        "-DEXPECTED_MESSAGE=high-byte register 'ah' cannot be used with 'r8b'"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    add_test(NAME oskel.build_asm_high_byte_spl
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_asm_high_byte_spl"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_high_byte_spl.oskl"
        "-DEXPECTED_MESSAGE=high-byte register 'ah' cannot be used with 'spl'"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    add_test(NAME oskel.build_asm_high_byte_mem
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_asm_high_byte_mem"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_high_byte_mem.oskl"
        "-DEXPECTED_MESSAGE=memory operand whose base or index needs a REX prefix"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    add_test(NAME oskel.build_asm_high_byte_mem_store
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_asm_high_byte_mem_store"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_high_byte_mem_store.oskl"
        "-DEXPECTED_MESSAGE=memory operand whose base or index needs a REX prefix"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    add_test(NAME oskel.build_asm_high_byte_index
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_asm_high_byte_index"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_high_byte_index.oskl"
        "-DEXPECTED_MESSAGE=memory operand whose base or index needs a REX prefix"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    add_test(NAME oskel.build_asm_mem_width_mismatch
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_asm_mem_width_mismatch"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_mem_width_mismatch.oskl"
        "-DEXPECTED_MESSAGE=explicit memory width does not match 'al'"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    add_test(NAME oskel.build_asm_mem_width_imm
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_asm_mem_width_imm"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_mem_width_imm.oskl"
        "-DEXPECTED_MESSAGE=does not fit in an 8-bit field"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    add_test(NAME oskel.build_asm_mem_width_lea
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_asm_mem_width_lea"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_mem_width_lea.oskl"
        "-DEXPECTED_MESSAGE=an explicit memory width is only supported on a 'mov' memory operand"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    add_test(NAME oskel.build_asm_mem_base32
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_asm_mem_base32"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_mem_base32.oskl"
        "-DEXPECTED_MESSAGE=a memory operand's base must be a 64-bit register"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    add_test(NAME oskel.build_asm_sse_gpr
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_asm_sse_gpr"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_sse_gpr.oskl"
        "-DEXPECTED_MESSAGE='xmm0' is an xmm register; this instruction needs a general-purpose register"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    add_test(NAME oskel.build_asm_sse_mix
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_asm_sse_mix"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_sse_mix.oskl"
        "-DEXPECTED_MESSAGE='rax' is not an xmm register"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    add_test(NAME oskel.build_asm_sse_movq
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_asm_sse_movq"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_sse_movq.oskl"
        "-DEXPECTED_MESSAGE=the supported 'movq' forms are xmm, r64 and r64, xmm"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    add_test(NAME oskel.build_asm_sse_base
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_asm_sse_base"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_sse_base.oskl"
        "-DEXPECTED_MESSAGE='xmm1' is an xmm register; this instruction needs a general-purpose register"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    add_test(NAME oskel.build_asm_mem_index32
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_asm_mem_index32"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_mem_index32.oskl"
        "-DEXPECTED_MESSAGE=a memory operand's index must be a 64-bit register"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    add_test(NAME oskel.build_asm_mem_index_rsp
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_asm_mem_index_rsp"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_mem_index_rsp.oskl"
        "-DEXPECTED_MESSAGE=rsp/r12 cannot be an index register"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    add_test(NAME oskel.build_asm_mem_index_scale
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_asm_mem_index_scale"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_mem_index_scale.oskl"
        "-DEXPECTED_MESSAGE=index scale must be 1, 2, 4 or 8"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    # Labels and branches (PHASE 16.1). The fixture uses no syscall, so it runs
    # wherever a freestanding x86-64 image can run: Linux and Windows. The macOS
    # runners are arm64 and cannot execute it, and the three rejection fixtures
    # are build-only, so they are registered everywhere.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32)
      add_test(NAME oskel.build_asm_branches
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_asm_branches"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_asm_branches.oskl"
          "-DOSKEL_EXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_branches_expected.txt"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_case.cmake")

      # The same fixture through `.oskc`: a label definition and a label operand
      # must survive the image, or a branch would build from source and break
      # from the image.
      add_test(NAME oskel.build_asm_branches_oskc
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_asm_branches_oskc"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKELC_EXE=$<TARGET_FILE:oskelc>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_asm_branches.oskl"
          "-DOSKEL_EXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_branches_expected.txt"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_oskc_roundtrip.cmake")
    endif()

    add_test(NAME oskel.build_asm_label_unknown
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_asm_label_unknown"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_label_unknown.oskl"
        "-DEXPECTED_MESSAGE=unknown label '@missing'"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    add_test(NAME oskel.build_asm_label_duplicate
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_asm_label_duplicate"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_label_duplicate.oskl"
        "-DEXPECTED_MESSAGE=duplicate label '@again'"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    add_test(NAME oskel.build_asm_label_as_data
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_asm_label_as_data"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_label_as_data.oskl"
        "-DEXPECTED_MESSAGE=a label is only the target of a jump"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

# A library object (PHASE 10.5) is a Mach-O `MH_OBJECT` with the state block in
# `__DATA,__data`; the C caller links it through libSystem. macOS is outside the
# x86-64 gate above, so its registration lives here instead of beside the Linux
# and Windows ones, where it was written but never reached. The Linux fixture
# pins the run and every value; an arm64 host stops after the link, because
# running the x86-64 image needs Rosetta.
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)$")
    set(oskel_library_skip_run 1)
  else()
    set(oskel_library_skip_run 0)
  endif()
  add_test(NAME oskel.build_library_macos
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_TEST_NAME=oskel.build_library_macos"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_CC=${OSKEL_HOSTED_CC}"
      "-DOSKEL_SKIP_RUN=${oskel_library_skip_run}"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/export_fn_library.oskl"
      "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/export_fn_caller.c"
      "-DOSKEL_EXPECTED_OUTPUT=export_fn library ok"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_library.cmake")
  # The same library as a `libexpfn.dylib`: `-dynamiclib` closes the object and
  # the caller reaches it through an rpath. An arm64 host stops after the link.
  add_test(NAME oskel.build_library_shared_macos
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_TEST_NAME=oskel.build_library_shared_macos"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_CC=${OSKEL_HOSTED_CC}"
      "-DOSKEL_SKIP_RUN=${oskel_library_skip_run}"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/export_fn_library.oskl"
      "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/export_fn_caller.c"
      "-DOSKEL_EXPECTED_OUTPUT=export_fn library ok"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_library_shared.cmake")
      # The generated header (PHASE 10.5): the C caller includes it instead of
      # restating the prototypes, so a type the generator mapped wrongly fails
      # to compile and the literal check names the missing line.
      add_test(NAME oskel.build_library_header_macos
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_library_header_macos"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_CC=${OSKEL_HOSTED_CC}"
      "-DOSKEL_SKIP_RUN=${oskel_library_skip_run}"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/export_fn_library.oskl"
          "-DOSKEL_HELPER=${CMAKE_CURRENT_SOURCE_DIR}/tests/hosted/export_fn_header_caller.c"
          "-DOSKEL_EMIT_HEADER=export_fn_header.h"
          "-DOSKEL_EXPECTED_HEADER="int add(int arg0, int arg1);|double scale(double arg0, double arg1);|bool isPositive(int arg0);|void noop(void);|const char* ident(const char* arg0);|int addr(void* arg0);|int bump(void);|void oskel_module_init(void);|OSKEL_EXPORT_FN_HEADER_H""
          "-DOSKEL_EXPECTED_OUTPUT=export_fn header ok"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_library.cmake")
endif()

# A builtin is a global, so a declaration with a builtin's name replaces it
    # (language.md §4.2). `collectGlobals` pre-assigns the builtin slots first,
    # so the user's assignment reuses that slot: the value read back is the
    # user's, not the builtin's. A backend that allocated a second slot would
    # keep the builtin reachable and disagree with the VM.
    add_test(NAME oskel.build_builtin_shadow
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_builtin_shadow"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_builtin_shadow.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_binary.cmake")

    # Calling a shadowed builtin reaches the shadowing value, so a non-function
    # callee fails at run time with the VM's wording and exit code -- never by
    # falling back to the builtin the name used to hold.
    add_test(NAME oskel.build_builtin_shadow_error
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_builtin_shadow_error"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_builtin_shadow_error.oskl"
        "-DOSKEL_EXPECTED_EXIT=70"
        "-DOSKEL_EXPECTED_MESSAGE=cannot call a value of type"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/aot_runtime_error.cmake")

  endif()

  # `std.clib` is `extern "C"` over the host C library plus the
  # `cErrno()`/`cSetErrno()` builtins, which bind the accessor the target's C
  # library names: `__errno_location` on glibc and musl, `__error` on macOS and
  # `_errno` on the UCRT. It sits outside the x86-64 block above because the
  # macOS image is part of the contract; the fixture compares the VM and the
  # hosted image byte for byte, so both must read the same slot after the same
  # failed call and `setErrno` must write the slot the accessor reads.
  if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME STREQUAL "Darwin" OR
      WIN32) AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    set(OSKEL_CLIB_CC "")
    set(OSKEL_CLIB_SKIP_RUN 0)
    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
      # The image is x86-64, so an arm64 host builds it but cannot run it
      # without Rosetta; the link and `otool -L` still prove the Mach-O
      # relocation against libSystem.
      set(OSKEL_CLIB_CC "${OSKEL_HOSTED_CC}")
      if(NOT CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "x86_64|amd64")
        set(OSKEL_CLIB_SKIP_RUN 1)
      endif()
    elseif(WIN32)
      set(OSKEL_CLIB_CC "${OSKEL_HOSTED_CC}")
    endif()
    add_test(NAME oskel.build_clib_hosted
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_clib_hosted"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_CC=${OSKEL_CLIB_CC}"
        "-DOSKEL_SKIP_RUN=${OSKEL_CLIB_SKIP_RUN}"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_clib.oskl"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_hosted_extern.cmake")
  endif()

  # The VM trap is platform-independent: the VM never executes the body, so it
  # reports the limitation on every host. Kept outside the x86-64 guard because
  # the front end and the trap are portable.
  add_test(NAME oskel.asm_vm_trap
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_asm.oskl"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_vm_trap.cmake")

  # --- WebAssembly backend (PHASE 9) ---
  # The WASM target is platform-independent: the module runs on any host with a
  # WebAssembly engine, so these tests are not behind the x86-64 guard above.
  # They need Node (the host for the two imports the module declares); where
  # Node is absent the tests are skipped, like `vscode_diagnostics`.
  find_program(OSKEL_NODE_EXE NAMES node nodejs)

  # `asm fn` is x86-64 machine code; WebAssembly has no inline assembly, so a
  # used one must be a clean build failure. This needs no Node: it only checks
  # that `oskel build --target wasm32-freestanding-wasm` rejects the fixture.
  add_test(NAME oskel.build_wasm_asm_reject
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_TEST_NAME=oskel.build_wasm_asm_reject"
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_asm.oskl"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_wasm_reject.cmake")

  if(OSKEL_NODE_EXE)
    # An *unused* `asm fn` is harmless on WebAssembly: the declaration binds
    # nil and the body is never referenced, so the module must agree with the
    # VM. A used one is rejected by `oskel.build_wasm_asm_reject`.
    add_test(NAME oskel.build_wasm_asm_unused
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_asm_unused"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/asm_parse.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # Class equality is structural over the declared fields, with the class
    # name as the identity and the method table ignored. The module must agree
    # with the VM byte for byte.
    add_test(NAME oskel.build_wasm_classes
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_classes"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm_classes.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The union member rule is a compile-time check with no runtime part, so the
    # module it accepts has to run exactly like the VM: a class union, `length`
    # on `string | array`, an error half and a `match` that narrows.
    add_test(NAME oskel.build_wasm_union_member
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_union_member"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/union_member_common.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # A `cstring`/`ptr` export has no JavaScript handle to receive, so the
    # WebAssembly wrapper is refused instead of mis-compiled.
    add_test(NAME oskel.build_wasm_exports_rejects_cstring
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_exports_rejects_cstring"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/aot/export_fn_wasm_cstring.oskl"
        "-DOSKEL_TARGET=wasm32-freestanding-wasm"
        "-DEXPECTED_MESSAGE=parameter type 'cstring' cannot cross the WebAssembly boundary"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_error.cmake")

    # `export fn` becomes a host-callable WASM function for every scalar
    # signature; the VM still runs the same declarations as ordinary code.
    add_test(NAME oskel.build_wasm_exports
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_exports"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm_exports.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm_exports.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_exports.cmake")

    # The transcendental builtins are `oskel.*` imports in the WASM backend.
    add_test(NAME oskel.build_wasm_math_builtins
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_math_builtins"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm_math_builtins.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The promoted loop over a global is an x86-64 backend decision; the module
    # has no such promotion, and the fixture proves the two agree.
    add_test(NAME oskel.build_wasm_loop_globals
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_loop_globals"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_loop_globals.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The errors `pcall` can observe are assembled at run time, so they carry
    # the same type, index, length and field name as the VM.
    add_test(NAME oskel.build_wasm_errors
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_errors"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm_errors.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_errors_wasi
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_errors_wasi"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm_errors.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm_wasi.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `std.fs`/`std.fs.dir` reach the host's `oskel.fs*` imports. The Node
    # adapter uses `node:fs`; the WASI adapter resolves the guest path to a
    # preopen. Both must produce the VM's output byte for byte.
    add_test(NAME oskel.build_wasm_fs
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_fs"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm_fs.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWASM_ARGS=node"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_fs_wasi
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_fs_wasi"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm_fs.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm_wasi.cjs"
        "-DWASM_ARGS=wasi"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `memSize()` is a host import: the Node runner reports the machine's total
    # physical memory, while WASI has no such query and reports 0.
    add_test(NAME oskel.build_wasm_memsize
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_memsize"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm_memsize.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_memsize_wasi
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_memsize_wasi"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm_memsize.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm_wasi.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_memsize_host
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_memsize_host"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm_memsize_host.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `match` is compile-time sugar over existing opcodes, so the module must
    # agree with the VM byte for byte on both runners.
    add_test(NAME oskel.build_wasm_match
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_match"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/149_match.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_match_wasi
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_match_wasi"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/149_match.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm_wasi.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_match_expr
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_match_expr"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/150_match_expr.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_match_expr_wasi
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_match_expr_wasi"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/150_match_expr.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm_wasi.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `input` and `args` are host imports: the runner feeds the same argument
    # vector and stdin to the VM and the module.
    add_test(NAME oskel.build_wasm_args
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_args"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm_args.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        "-DWASM_ARGS=one;two words"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_input
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_input"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm_input.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        "-DWASM_STDIN=${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_input.txt"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The same two modules through the WASI adapter: `args` comes from the
    # adapter's argument vector and `input` reads `wasi_snapshot_preview1` fd 0.
    add_test(NAME oskel.build_wasm_args_wasi
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_args_wasi"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm_args.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm_wasi.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        "-DWASM_ARGS=one;two words"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_input_wasi
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_input_wasi"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm_input.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm_wasi.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        "-DWASM_STDIN=${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_input.txt"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `pcall` catches a runtime error through the host's `oskel.fail` import.
    add_test(NAME oskel.build_wasm_pcall
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_pcall"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm_pcall.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_pcall_fatal
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_pcall_fatal"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm_pcall_fatal.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        "-DWASM_EXPECTED_EXIT=70"
        "-DWASM_EXPECTED_MESSAGE=pcall.*expects a function"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The same module through the WASI-backed adapter: streams and clocks go
    # through `fd_write`/`clock_time_get`, not Node's process streams.
    add_test(NAME oskel.build_wasm_wasi_host
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_wasi_host"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm_wasi.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_pcall_wasi
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_pcall_wasi"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm_pcall.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm_wasi.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `interface`/`trait` and `implements` are compile-time validation over the
    # same class desugaring, so the WASM module must agree with the VM.
    add_test(NAME oskel.build_wasm_interfaces
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_interfaces"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_interfaces.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `extends`/`super` are compile-time desugaring, so the WASM module must
    # agree with the VM on the inherited fields, overrides and class modules.
    add_test(NAME oskel.build_wasm_class_inheritance
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_class_inheritance"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_class_inheritance.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # An `enum` (PHASE 6.9) is compile-time metadata: a member folds to
    # `LOADK`, so the WASM module must agree with the VM byte for byte on
    # auto-numbering, explicit values, `switch` and a shadowed bare member.
    add_test(NAME oskel.build_wasm_enum
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_enum"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/62_enum.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # An imported enum keeps its type across a module boundary, so the WASM
    # resolver must load the module and fold its members exactly like the VM.
    add_test(NAME oskel.build_wasm_enum_import
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_enum_import"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/63_enum_import.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `async fn` / `await` (PHASE 11.1) lower to the same map operations the
    # backend already binds, so the WASM module must agree with the VM byte for
    # byte on the payload, recursion, methods and error values.
    add_test(NAME oskel.build_wasm_async
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_async"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/65_async.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_async_modules
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_async_modules"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/119_async_modules.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_async_scheduler
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_async_scheduler"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_async_scheduler.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_async_top_level
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_async_top_level"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_async_top_level.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `label: loop` with a nested `break`/`continue` is resolved in the compiler,
    # so the module must produce the same jumps the VM does.
    add_test(NAME oskel.build_wasm_labeled_loops
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_labeled_loops"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/106_labeled_loops.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # One program that exercises every feature `std` does not use:
    # `@interface`, generics, `do`/`while`, `spawn`/`await`, `?.` and `!!`.
    # The module must agree with the VM.
    add_test(NAME oskel.build_wasm_language_features
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_language_features"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/105_language_features.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_async_suspend
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_async_suspend"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/129_async_suspend.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_async_suspend_b
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_async_suspend_b"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/130_async_suspend_b.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_async_cancel
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_async_cancel"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_async_cancel.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_async_sleep
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_async_sleep"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/126_async_sleep.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_async_surface
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_async_surface"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/127_async_surface.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The timer half of the event loop: the WASM host parks in `oskel.sleep`
    # instead of spinning on `clock()`. The descriptor half stays a clean
    # failure on this target.
    #
    # The budget is a smoke check that the module really parked, not a timing
    # assertion: the module asks for the *remaining* time to the earliest
    # deadline, so the total the host sees is the real elapsed window, and an
    # arm64 runner coalesced the three windows into 71ms of `sleep` calls
    # instead of the nominal 240ms while every behavioural assertion of the
    # fixture (order, step bound) still held. The fixture's own `parked` and
    # `deadline steps` lines are the real guard; this only fails a module that
    # never asked the host to sleep at all.
    add_test(NAME oskel.build_wasm_async_event_loop
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_async_event_loop"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_async_event_loop_wasm.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        "-DWASM_REQUIRE_SLEEP_MS=40"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The WASM module reports a runtime error without the VM's position prefix,
    # so the harness checks the exit code and the message text instead.
    add_test(NAME oskel.build_wasm_panic_message
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_panic_message"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_panic_message.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        "-DWASM_EXPECTED_EXIT=70"
        "-DWASM_EXPECTED_MESSAGE=runtime error: boom from a value"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `range` takes one or two bounds: `range(5)` starts at 0. The fixture also
    # pins `assertEq` and `exit`, so a wrong arity check in the WASM builtin
    # cannot pass unnoticed.
    add_test(NAME oskel.build_wasm_builtins
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_builtins"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_builtins.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `push` and `pop` are bound method closures that capture their receiver,
    # so a detached method still mutates the same array.
    add_test(NAME oskel.build_wasm_array_methods
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_array_methods"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_array_methods.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `shift`, `unshift`, `insert`, `removeAt`, `contains`, `indexOf` and
    # `clear` mutate or scan the captured receiver in place.
    add_test(NAME oskel.build_wasm_array_methods_inplace
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_array_methods_inplace"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_array_methods_inplace.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `slice`, `concat`, `reversed` and `clone` allocate a fresh array and
    # leave the receiver untouched.
    add_test(NAME oskel.build_wasm_array_methods_alloc
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_array_methods_alloc"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_array_methods_alloc.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `map`, `filter`, `each`, `find`, `any`, `all` and `reduce` call back into
    # the program through the dispatcher.
    add_test(NAME oskel.build_wasm_array_callbacks
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_array_callbacks"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_array_callbacks.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `reduce`, `sum` and `join`, the folds over the captured receiver.
    add_test(NAME oskel.build_wasm_array_folds
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_array_folds"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_array_folds.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `sort`/`sorted`, including stability and a comparator that returns a
    # non-bool. `pcall` is still VM-only, so the strong-guarantee case lives in
    # the AOT fixture only.
    add_test(NAME oskel.build_wasm_sort_methods
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_sort_methods"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm_sort_methods.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The map twin of the array methods: `keys`, `values`, `entries`, `has`,
    # `get`, `set`, `delete`, `merge`, `clone` and `clear`, all receiver-bound.
    add_test(NAME oskel.build_wasm_map_methods
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_map_methods"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_map_methods.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `std.datetime` is deterministic apart from `time()`/`clock()`, which the
    # fixture only observes through stable predicates, so the module must agree
    # with the VM byte for byte too.
    add_test(NAME oskel.build_wasm_datetime
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_datetime"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_datetime.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_compress
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_compress"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_compress.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        "-DWASM_VM_TIMEOUT=180"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_zstd
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_zstd"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_zstd.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_tar
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_tar"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_tar.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_encoding
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_encoding"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_encoding.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_xml
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_xml"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_xml.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_zip
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_zip"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_zip.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_date
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_date"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_date.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `std.collections` is pure Oskel over arrays, maps, slicing and closures,
    # so the WASM backend must reproduce it without a special case.
    add_test(NAME oskel.build_wasm_collections
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_collections"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_collections.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The collection classes are pure Oskel too, so the WASM backend must
    # reproduce them without a special case.
    add_test(NAME oskel.build_wasm_collection_classes
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_collection_classes"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_collection_classes.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The AVL trees, graph algorithms and sorted bags are portable too, so the
    # advanced fixture runs on the module without a special case.
    add_test(NAME oskel.build_wasm_collection_advanced
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_collection_advanced"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/158_std_collection_advanced.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The array, hash-map and hash-set class modules are portable too.
    add_test(NAME oskel.build_wasm_collection_containers
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_collection_containers"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_collection_containers.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The `Map` update surface, bulk `ArrayList` operations and conventional
    # collection spellings are portable too.
    add_test(NAME oskel.build_wasm_collection_aliases
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_collection_aliases"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_collection_aliases.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The navigation contracts and their ordered implementations are pure
    # Oskel too, so the module must reproduce the VM output.
    add_test(NAME oskel.build_wasm_navigable
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_navigable"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/164_std_navigable.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `TreeMultiMap` is a TreeMap of value arrays and a pure Oskel class, so the
    # module must reproduce the VM output including its NavigableMap surface.
    add_test(NAME oskel.build_wasm_tree_multimap
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_tree_multimap"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/165_std_tree_multimap.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `Bimap`, `TrieMap`, `Multiset` and `TreeMultiSet` are pure Oskel over the
    # portable surface, so the module must reproduce the VM output.
    add_test(NAME oskel.build_wasm_collection_extras
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_collection_extras"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/166_std_collection_extras.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `std.strings` is pure Oskel over indexing, slicing, `len` and closures, so
    # the WASM backend must reproduce it without a special case.
    add_test(NAME oskel.build_wasm_strings
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_strings"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_strings.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `std.csv` is pure Oskel over strings, arrays and `std.io.StringWriter`,
    # so the WASM backend must reproduce the reader and writer without a
    # special case.
    add_test(NAME oskel.build_wasm_csv
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_csv"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_csv.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `std.sql` is pure Oskel over strings, arrays and `std.bytes`, so the WASM
    # backend must reproduce the tokenizer, the splitter and the binder
    # without a special case.
    add_test(NAME oskel.build_wasm_sql
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_sql"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_sql.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `std.bytes` is pure Oskel over arrays and code points, so the UTF-8,
    # hexadecimal, Base64 and fixed-width codecs must also match the VM in a
    # WebAssembly module.
    add_test(NAME oskel.build_wasm_bytes
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_bytes"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_bytes.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The same parse-at fixture on WebAssembly: the range parsers and the
    # method selectors must agree with the VM and the native image.
    add_test(NAME oskel.build_wasm_parse_at
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_parse_at"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_parse_at.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `std.mem` is pure Oskel over the pointer builtins, so its Buffer, Span
    # and CString surface must also match the VM in a WebAssembly module.
    add_test(NAME oskel.build_wasm_mem
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_mem"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_mem.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The explicit arena scope (BACKLOG §6 item 49) on the module: its cursor
    # is one mutable global, so `arenaMark`/`arenaRelease` must reclaim there
    # too. The shapes and the sizes are the same as the AOT fixture's now that
    # the module renders a container in one allocation (BACKLOG §6 item 50).
    add_test(NAME oskel.build_wasm_arena_release
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_arena_release"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm_arena_release.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # A container renders into one allocation, so `str`/`repr` are linear in
    # the rendered size (BACKLOG §6 item 50). The module appended with `concat`
    # per item, which re-copied the accumulator every time: 20 000 integers took
    # 7.7 s and 40 000 ran it out of memory, so this fixture fails on a
    # regressed module by running out of memory rather than by being slow.
    add_test(NAME oskel.build_wasm_str_repr_large
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_str_repr_large"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm_str_repr_large.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `std.decimal` is pure Oskel over arrays and strings, so its
    # arbitrary-precision arithmetic must also match the VM in WebAssembly.
    add_test(NAME oskel.build_wasm_decimal
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_decimal"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_decimal.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `std.ui` and `std.ui.layout` are pure Oskel over the portable surface, so
    # the FlexLayout fixture must also match the VM on the module.
    add_test(NAME oskel.build_wasm_ui_layout
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_layout"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_layout.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `Input` soft wrapping is pure Oskel, so the module must agree with the VM.
    add_test(NAME oskel.build_wasm_ui_input_wrap
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_input_wrap"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_input_wrap.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The same wheel path on the WebAssembly module.
    add_test(NAME oskel.build_wasm_ui_input_wheel
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_input_wheel"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_input_wheel.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The floating-point slider and the sortable table use the same portable
    # surface, so the controls fixture must also match the VM on the module.
    add_test(NAME oskel.build_wasm_ui_controls
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_controls"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_controls.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_events
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_events"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_events.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The tree uses the same portable surface, so its fixture must also match
    # the VM on the WebAssembly module.
    add_test(NAME oskel.build_wasm_ui_tree
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_tree"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_tree.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_accessibility
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_accessibility"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_accessibility.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_form_field
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_form_field"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_form_field.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The breadcrumb trail must also match the VM on the WebAssembly module.
    add_test(NAME oskel.build_wasm_ui_breadcrumb
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_breadcrumb"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_breadcrumb.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The extra layouts and widgets must also match the VM on the module.
    add_test(NAME oskel.build_wasm_ui_extra
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_extra"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_extra.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_batch1
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_batch1"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_batch1.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_batch2
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_batch2"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_batch2.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_batch3
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_batch3"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_batch3.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_batch4
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_batch4"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_batch4.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_layout_gallery
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_layout_gallery"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_layout_gallery.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_layout_containers
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_layout_containers"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_layout_containers.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_font
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_font"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_font.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_dialog
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_dialog"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_dialog.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_context_menu
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_context_menu"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_context_menu.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_popover
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_popover"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_popover.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_sparkline
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_sparkline"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_sparkline.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The browser event bridge must also match the VM on the module.
    add_test(NAME oskel.build_wasm_ui_carousel
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_carousel"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_carousel.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_otp_input
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_otp_input"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_otp_input.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_search_field
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_search_field"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_search_field.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_password_field
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_password_field"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_password_field.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_transfer_list
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_transfer_list"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_transfer_list.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_number_field
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_number_field"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_number_field.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_split_button
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_split_button"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_split_button.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_date_range_picker
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_date_range_picker"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_date_range_picker.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_tag_input
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_tag_input"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_tag_input.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_time_picker
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_time_picker"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_time_picker.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_browser
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_browser"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_browser.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The clipboard protocol must also match the VM on the WebAssembly module.
    add_test(NAME oskel.build_wasm_ui_clipboard
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_clipboard"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_clipboard.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # Text-field undo/redo must also match the VM on the WebAssembly module.
    add_test(NAME oskel.build_wasm_ui_undo
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_undo"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_undo.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # Word-wise editing must also match the VM on the WebAssembly module.
    add_test(NAME oskel.build_wasm_ui_word
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_word"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_word.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # Keyboard navigation must also match the VM on the WebAssembly module.
    add_test(NAME oskel.build_wasm_ui_navigation
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_navigation"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_navigation.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The JavaScript Canvas host is plain code: a fake Canvas 2D context
    # checks frame capture, drawing and the pointer path without a browser.
    add_test(NAME oskel.build_wasm_ui_host
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_host"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/examples/ui/browser/main.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm_ui_host.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_ui_host.cmake")

    # The browser gallery mirrors the native application-widget demo; this
    # checks its display list and the button that opens the modal.
    add_test(NAME oskel.build_wasm_ui_gallery_host
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_gallery_host"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/examples/ui/browser/gallery.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm_ui_gallery.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_ui_host.cmake")

    # The application widgets must also match the VM on the module.
    add_test(NAME oskel.build_wasm_ui_application
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_application"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_application.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The animation module uses only the portable surface, so its fixture must
    # also match the VM on the WebAssembly module.
    add_test(NAME oskel.build_wasm_ui_animation
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_animation"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_animation.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The reactive layer is portable too; the module must match the VM.
    add_test(NAME oskel.build_wasm_ui_reactive
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_reactive"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_reactive.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The virtualized List is portable Oskel; its row builder and visible range
    # must match the VM on the module too.
    add_test(NAME oskel.build_wasm_ui_virtual_list
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_virtual_list"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_virtual_list.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_z_order
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_z_order"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_z_order.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_virtual_views
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_virtual_views"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_virtual_views.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    add_test(NAME oskel.build_wasm_ui_query
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_ui_query"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_ui_query.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The same application stdlib fixtures on the module: each must agree with
    # the VM, so the three engines share one set of expectations.
    foreach(std_module cli database glob hash http ini log net rand regex semver stats terminal typed_map_keys url uuid)
      add_test(NAME oskel.build_wasm_${std_module}
        COMMAND ${CMAKE_COMMAND}
          "-DOSKEL_TEST_NAME=oskel.build_wasm_${std_module}"
          "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
          "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_${std_module}.oskl"
          "-DNODE_EXE=${OSKEL_NODE_EXE}"
          "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
          "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")
    endforeach()

    # The media-type and cookie helpers are portable too, and `CookieJar`
    # uses `time()` for `Max-Age`; the module must agree with the VM.
    add_test(NAME oskel.build_wasm_http_cookie_mime
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_http_cookie_mime"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_http_cookie_mime.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The bound string methods (`upper`, `trim`, `split`, `replace`,
    # `padStart`, ...) over ASCII and multibyte UTF-8. The fixture is the same
    # one the AOT backend compares with the VM, so both backends share the
    # expectations.
    add_test(NAME oskel.build_wasm_string_methods
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_string_methods"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_string_methods.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The cast is front-end only (`type`, `EQ`, `ADD`, `panic`), so the module
    # must agree with the VM byte for byte, its failure messages included.
    add_test(NAME oskel.build_wasm_any_cast
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_any_cast"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_any_cast.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # Untyped lambda parameters (`xs.filter(n => ...)`, `let f = n => ...`): the
    # same fixture the AOT backend compares with the VM, so the module shares the
    # expectations.
    add_test(NAME oskel.build_wasm_lambda_inference
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_lambda_inference"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/103_lambda_inference.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `join` is linear (BACKLOG §6 item 36) in the module too: the same fixture
    # the AOT backend compares with the VM, so both backends share the
    # expectations, including a 20 MB result.
    add_test(NAME oskel.build_wasm_join_large
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_join_large"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_join_large.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The same fixture on the module, so the three engines share the expectations
    # (the WebAssembly backend still binds a closure per call; item 39 tracks it).
    add_test(NAME oskel.build_wasm_bound_call
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_bound_call"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_bound_call.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The bound range methods (`toArray`, `contains`) and the saturated
    # `.length` of a span wider than INT64_MAX. The error cases stay in the
    # AOT fixture because `pcall` is VM-only.
    add_test(NAME oskel.build_wasm_range_methods
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_range_methods"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm_range_methods.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # Pointer handles (`cstring`, `buffer`, `cstr`, `byteLen`, `loadByte`,
    # `storeByte`, `intToPtr`, `ptrToInt`, `free`) in linear memory. The happy
    # paths live here; the error paths are pinned by `build_wasm_errors`.
    add_test(NAME oskel.build_wasm_pointers
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_pointers"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_wasm_pointers.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # Runtime tree-shaking (PHASE 9.4): a program that never reads a bound
    # method must not carry the method helpers or the Unicode case tables, and
    # a static member read must keep the helper it needs. The fixture is
    # generated by the script so it does not enter the VM's script glob.
    add_test(NAME oskel.build_wasm_tree_shake
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_tree_shake.cmake")

    # `std.io` is pure Oskel over strings and classes (maps with closures), so
    # the WASM backend must reproduce it without a special case.
    add_test(NAME oskel.build_wasm_io
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_io"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_io.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `std.toml` is pure Oskel too, so the WASM module reproduces it without a
    # special case.
    add_test(NAME oskel.build_wasm_toml
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_toml"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_toml.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # `std.math` exercises the shared shortest round-trip formatter through
    # `PI`, `E` and `sqrt`, including the scientific and subnormal forms.
    add_test(NAME oskel.build_wasm_math
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_math"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_math.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # The shortest round-trip formatter itself, over the whole double range.
    add_test(NAME oskel.build_wasm_double_format
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_TEST_NAME=oskel.build_wasm_double_format"
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/native_build_double_format.oskl"
        "-DNODE_EXE=${OSKEL_NODE_EXE}"
        "-DWASM_RUNNER=${CMAKE_CURRENT_SOURCE_DIR}/tests/run_wasm.cjs"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/wasm_case.cmake")

    # A mis-lowered loop must fail the test, not hang the suite: the Node run
    # gets a hard timeout in `wasm_case.cmake`, and CTest bounds the driver.
    set_tests_properties(oskel.build_wasm oskel.build_wasm_builtins
      oskel.build_wasm_array_methods oskel.build_wasm_array_methods_inplace
      oskel.build_wasm_array_methods_alloc oskel.build_wasm_array_callbacks
      oskel.build_wasm_array_folds oskel.build_wasm_sort_methods
      oskel.build_wasm_map_methods oskel.build_wasm_datetime
      oskel.build_wasm_collections oskel.build_wasm_strings
      oskel.build_wasm_string_methods oskel.build_wasm_range_methods
      oskel.build_wasm_any_cast oskel.build_wasm_pointers oskel.build_wasm_async
      oskel.build_wasm_async_modules oskel.build_wasm_async_scheduler
      oskel.build_wasm_async_suspend oskel.build_wasm_async_suspend_b
      oskel.build_wasm_async_surface oskel.build_wasm_async_event_loop
      oskel.build_wasm_io oskel.build_wasm_math
      oskel.build_wasm_double_format oskel.build_wasm_tree_shake
      oskel.build_wasm_hash oskel.build_wasm_uuid oskel.build_wasm_url
      oskel.build_wasm_net
      oskel.build_wasm_cli oskel.build_wasm_log oskel.build_wasm_semver
      oskel.build_wasm_regex
      oskel.build_wasm_terminal oskel.build_wasm_math_builtins
      oskel.build_wasm_errors oskel.build_wasm_errors_wasi
      oskel.build_wasm_pcall oskel.build_wasm_pcall_fatal
      oskel.build_wasm_args oskel.build_wasm_input
      oskel.build_wasm_args_wasi oskel.build_wasm_input_wasi
      oskel.build_wasm_wasi_host oskel.build_wasm_pcall_wasi
      PROPERTIES TIMEOUT 120)
  endif()

  # --- FileCheck-style front-end tests ---
  # Each case carries `// RUN:` and `// CHECK:` directives; the runner feeds the
  # command's combined output to the matcher, so a diagnostic's wording is
  # pinned where it is produced. Python is the only dependency; the family is
  # skipped where it is absent.
  find_package(Python3 COMPONENTS Interpreter QUIET)
  if(Python3_Interpreter_FOUND)
    file(GLOB OSKEL_FILECHECK_CASES CONFIGURE_DEPENDS
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/filecheck/*.oskl")
    foreach(case IN LISTS OSKEL_FILECHECK_CASES)
      get_filename_component(name "${case}" NAME_WE)
      add_test(NAME "filecheck.${name}"
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/filecheck/filecheck.py"
          --oskel "$<TARGET_FILE:oskel>"
          --oskelc "$<TARGET_FILE:oskelc>"
          "${case}"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    endforeach()
  endif()

  # --- arm64 fixture arity ---
  # `tests/arm64_runtime_test.cpp` compiles its execution half only on an Apple
  # Silicon host, so a call that loses its description argument is a build
  # error on one runner out of eight. The check reads the source instead, so
  # every platform sees it.
  if(Python3_Interpreter_FOUND)
    add_test(NAME arm64_fixtures
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_arm64_fixtures.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/arm64_runtime_test.cpp"
      WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    # A slice pasted at the end of a phase instead of its numeric place is a
    # plan that reads out of order; the numbering is checked, not reviewed.
    add_test(NAME development_plan
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_development_plan.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/DEVELOPMENT.md"
      WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
  endif()

  # --- Fuzzing harnesses (tests/fuzz) ---
  # With clang the harnesses link libFuzzer; with any other compiler they build
  # as standalone drivers over the corpus, so the code path stays compiled and
  # a seed is still executed on every platform.
  option(OSKEL_FUZZ "Build the lexer/parser fuzz harnesses" OFF)
  if(OSKEL_FUZZ)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
      foreach(harness lexer parser)
        add_executable(fuzz_${harness} "${CMAKE_CURRENT_SOURCE_DIR}/tests/fuzz/fuzz_${harness}.cpp")
        target_link_libraries(fuzz_${harness} PRIVATE oskel_frontend)
        target_compile_options(fuzz_${harness} PRIVATE
          -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer -g)
        target_link_options(fuzz_${harness} PRIVATE -fsanitize=fuzzer,address,undefined)
        add_test(NAME fuzz.${harness}.smoke
          COMMAND fuzz_${harness} -runs=200 "${CMAKE_CURRENT_SOURCE_DIR}/tests/fuzz/corpus")
      endforeach()
    else()
      message(STATUS "OSKEL_FUZZ: clang is not the compiler, building the standalone drivers")
      foreach(harness lexer parser)
        add_executable(fuzz_${harness}_standalone
          "${CMAKE_CURRENT_SOURCE_DIR}/tests/fuzz/fuzz_${harness}.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/tests/fuzz/standalone_main.cpp")
        target_compile_definitions(fuzz_${harness}_standalone PRIVATE OSKEL_FUZZ_STANDALONE)
        target_link_libraries(fuzz_${harness}_standalone PRIVATE oskel_frontend)
        add_test(NAME fuzz.${harness}.corpus
          COMMAND fuzz_${harness}_standalone "${CMAKE_CURRENT_SOURCE_DIR}/tests/fuzz/corpus")
      endforeach()
    endif()
  endif()

  # --- Benchmark regression check (opt-in) ---
  # Times are machine-specific, so the baseline is generated on the machine that
  # runs the check (`tests/bench_regression.py --write-baseline`) and the test
  # stays off by default.
  option(OSKEL_BENCH_REGRESSION "Register the benchmark regression check" OFF)
  if(OSKEL_BENCH_REGRESSION AND Python3_Interpreter_FOUND)
    add_test(NAME oskel.bench_regression
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/bench_regression.py"
        --oskel "$<TARGET_FILE:oskel>"
        --baseline "${CMAKE_CURRENT_SOURCE_DIR}/tests/bench/baseline.json"
        --max-regression 25
      WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
  endif()

  # --- .oskl script tests (auto-detected) ---
  file(GLOB oskel_tests CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.oskl"
  )
  foreach(script IN LISTS oskel_tests)
    get_filename_component(name "${script}" NAME_WE)
    # `sdl_bindings` needs SDL3 loaded and the dummy video driver; it is
    # registered above with its own runner, and skipped when the build has no
    # SDL3.
    if(name STREQUAL "sdl_bindings")
      continue()
    endif()
    # `native_build_wasm_fs` drives the file surface on the VM and the module
    # in one harness run (the VM is the reference output), so the plain VM
    # runner would run it a second time against the same directory.
    if(name STREQUAL "native_build_wasm_fs")
      continue()
    endif()
    # `native_build_wasm_input` reads stdin; the plain VM runner has no input
    # file, so the WASM harness runs both engines with `WASM_STDIN` instead.
    if(name STREQUAL "native_build_wasm_input")
      continue()
    endif()
    # `std.sqlite` needs SQLite3 linked into the development engine; a build
    # without the library must skip the runtime fixture, not fail it.
    if((name STREQUAL "80_std_sqlite" OR name STREQUAL "107_std_database") AND NOT OSKEL_SQLITE_FOUND)
      continue()
    endif()
    # The PostgreSQL driver has the same shape: without libpq the VM cannot
    # resolve the `PQ*` symbols, so the runtime fixture is skipped instead of
    # failing at load. With libpq but no `OSKEL_TEST_POSTGRES_URL` the script
    # prints its skip and passes.
    if(name STREQUAL "108_std_postgres" AND NOT OSKEL_POSTGRES_FOUND)
      continue()
    endif()
    # `native_build_sqlite_freestanding` is a `oskel build` rejection fixture,
    # not a VM test: running it would need SQLite3 loaded.
    if(name STREQUAL "native_build_sqlite_freestanding")
      continue()
    endif()
    if(name STREQUAL "native_build_postgres_freestanding")
      continue()
    endif()
    # The same for the standard database layer's hosted driver.
    if(name STREQUAL "native_build_database_freestanding")
      continue()
    endif()
    # `native_build_sdl_freestanding` is a `oskel build` rejection fixture, not
    # a VM test: running it would try to open a window (and needs SDL3 loaded).
    if(name STREQUAL "native_build_sdl_freestanding")
      continue()
    endif()
    # `native_build_wasm_pcall_fatal` asserts that a non-function first
    # argument is *not* caught, so it exits 70; it is driven by
    # `oskel.build_wasm_pcall_fatal`, not by the script runner.
    if(name STREQUAL "native_build_wasm_pcall_fatal")
      continue()
    endif()
    # `native_build_wait_invalid_posix` pins the POSIX `poll` contract; on
    # Windows the same descriptor is a runtime error, covered by
    # `oskel.build_runtime_error_wait_invalid` instead.
    if(name STREQUAL "native_build_wait_invalid_posix" AND WIN32)
      continue()
    endif()
    # `native_build_oskc_ui` imports `std.ui.window` only to make the compiler
    # load the UI modules, so the `.oskc` header records their requirement. It
    # is driven by `tests/oskc_requirement.cmake`, which compares the source
    # and image paths; running it on the VM would need SDL3 and a video driver.
    if(name STREQUAL "native_build_oskc_ui")
      continue()
    endif()
    # `native_build_net_freestanding` is a `oskel build` rejection fixture: the
    # socket binding needs a host, so the VM would have to open a listener (and
    # on Windows it could not resolve the POSIX symbols at all).
    if(name STREQUAL "native_build_net_freestanding")
      continue()
    endif()
    # `std.clib` is the same shape: its fixture is the input of the two
    # refusals, and the VM would resolve `strerror` when the module loads even
    # though the file is never meant to run there. The parity fixture
    # (`native_build_clib`) is a hosted program, so it is not in this list: the
    # `oskel.build_clib_hosted` case runs it on the VM and as a hosted image.
    if(name STREQUAL "native_build_clib_freestanding")
      continue()
    endif()
    # FFI callbacks need the x86-64 closure stub; skip the callback test when
    # this build does not emit one (the feature reports a clear error then).
    if(name STREQUAL "32_ffi_callback" AND NOT OSKEL_FFI_CALLBACKS)
      continue()
    endif()
    # A dynamic C variadic needs the same x86-64 descriptor stub, so the
    # variadic half of `90_dyn_ffi` is its own fixture and is skipped where the
    # signature is refused (arm64). Everything else in `90_dyn_ffi` runs
    # everywhere.
    if(name STREQUAL "91_dyn_ffi_variadic" AND NOT OSKEL_FFI_VARIADIC)
      continue()
    endif()
    # Struct-by-value FFI needs the System V AMD64 ABI; see the capability above.
    if((name STREQUAL "31_ffi_struct" OR name STREQUAL "native_build_extern_struct") AND
       NOT OSKEL_FFI_STRUCT_BY_VALUE)
      continue()
    endif()
    # The class-MEMORY fixture binds functions from `tests/hosted/`, which the
    # VM cannot resolve (its host registry knows libc, not the test helper). It
    # is covered end-to-end by `oskel.build_hosted_extern_memory_struct`.
    if(name STREQUAL "native_build_extern_memory_struct")
      continue()
    endif()
    # The nested-struct fixture binds the same kind of private helper.
    if(name STREQUAL "native_build_extern_nested_struct")
      continue()
    endif()
    if(name STREQUAL "native_build_extern_callback_nested_struct")
      continue()
    endif()
    # The many-args fixture binds a helper too; the VM has no registry entry for
    # those symbols, so it is covered by `oskel.build_hosted_extern_many_args`.
    if(name STREQUAL "native_build_extern_many_args")
      continue()
    endif()
    # The Win64 struct fixture binds a helper the VM cannot resolve; the
    # Windows-only `oskel.build_hosted_extern_struct_win64` links it.
    if(name STREQUAL "native_build_extern_struct_win64")
      continue()
    endif()
    # The mixed variadic fixture binds a helper the VM cannot resolve; its
    # hosted tests (`..._variadic_mixed` and the Windows twin) are the coverage.
    if(name STREQUAL "native_build_extern_variadic_mixed")
      continue()
    endif()
    # `native_build_asm` calls an `asm fn`, which the VM cannot execute (it
    # seeds a trap); `asm_bad_mnemonic` and `asm_frame` are `oskel build`
    # rejection fixtures. All three are driven by their own runners.
    # `asm_parse` and `asm_privileged`
    # stay in the glob: they only declare asm functions and never call one, so
    # the VM runs them and covers the parser on every platform.
    # `native_build_asm_branches` calls one too, and the three
    # `asm_label_*` fixtures are rejections. Every label case is therefore
    # driven by its own runner.
    if(name STREQUAL "native_build_asm" OR name STREQUAL "native_build_asm_aggregates"
       OR name STREQUAL "asm_bad_mnemonic"
       OR name STREQUAL "asm_frame" OR name STREQUAL "asm_frame32"
       OR name STREQUAL "asm_high_byte" OR name STREQUAL "asm_high_byte_spl"
       OR name STREQUAL "asm_high_byte_mem" OR name STREQUAL "asm_high_byte_mem_store"
       OR name STREQUAL "asm_high_byte_index" OR name STREQUAL "asm_mem_width_mismatch"
       OR name STREQUAL "asm_mem_width_imm" OR name STREQUAL "asm_mem_width_lea"
       OR name STREQUAL "asm_mem_base32"
       OR name STREQUAL "asm_sse_gpr" OR name STREQUAL "asm_sse_mix"
       OR name STREQUAL "asm_sse_movq" OR name STREQUAL "asm_sse_base"
       OR name STREQUAL "asm_mem_index32" OR name STREQUAL "asm_mem_index_rsp"
       OR name STREQUAL "asm_mem_index_scale"
       OR name STREQUAL "native_build_asm_branches"
       OR name STREQUAL "asm_label_unknown" OR name STREQUAL "asm_label_duplicate"
       OR name STREQUAL "asm_label_as_data")
      continue()
    endif()
    # `native_build_input` reads standard input, so the glob would block
    # waiting for a terminal. `oskel.build_binary_input` and
    # `oskel.build_hosted_input` feed the same file to the VM and the image.
    if(name STREQUAL "native_build_input")
      continue()
    endif()
    # `xml_interop` parses a document from standard input; without one the
    # run is a failure, so `oskel.xml_interop_python` is its coverage.
    if(name STREQUAL "xml_interop")
      continue()
    endif()
    # `native_build_link_lib` binds a symbol only the helper shared library
    # provides, so the VM would need it preloaded. The own-linker test is the
    # coverage: it preloads the library into the VM and sets `LD_LIBRARY_PATH`
    # for the linked binary.
    if(name STREQUAL "native_build_link_lib")
      continue()
    endif()
    # `native_build_link_obj` binds a helper object the VM cannot resolve;
    # `oskel.build_hosted_own_link_obj` is the coverage.
    if(name STREQUAL "native_build_link_obj")
      continue()
    endif()
    # `native_build_link_data` binds a helper object with .data/.bss the VM
    # cannot resolve; `oskel.build_hosted_own_link_data` is the coverage.
    if(name STREQUAL "native_build_link_data")
      continue()
    endif()
    # A struct in a C variadic's fixed prefix binds a helper the VM cannot
    # resolve on its own; the hosted test runs both engines with the helper
    # preloaded.
    if(name STREQUAL "native_build_variadic_prefix")
      continue()
    endif()
    # The stored/many-args/returns/struct callback fixtures bind helpers the VM
    # cannot resolve on its own; their hosted tests are the coverage, and the
    # stored, exit and struct ones also run the VM with the helper preloaded.
    if(name STREQUAL "native_build_extern_callback_stored" OR
       name STREQUAL "native_build_extern_callback_exit" OR
       name STREQUAL "native_build_extern_callback_wx" OR
       name STREQUAL "native_build_extern_callback_many_args" OR
       name STREQUAL "native_build_extern_callback_returns" OR
       name STREQUAL "native_build_extern_callback_struct" OR
       name STREQUAL "native_build_extern_callback_struct_param" OR
       name STREQUAL "native_build_extern_callback_pool")
      continue()
    endif()
    # The qsort callback fixture needs the x86-64 closure stub in the
    # development engine; the hosted test is gated on the same flag.
    if(name STREQUAL "native_build_extern_callback" AND NOT OSKEL_FFI_CALLBACKS)
      continue()
    endif()
    # The two `native fn` rejection fixtures are inputs for
    # `tests/build_error.cmake`. They are build-only on purpose: the VM resolves
    # a `native fn` from the builtin registry, so the symbol has to be a VM
    # builtin to run there -- and since BACKLOG §6 item 25 every VM builtin is
    # also seeded in AOT, which is exactly what makes the rejection
    # unreachable for one. `lower_test` covers the message and
    # `native_build_extern.oskl` covers the VM-runnable shape.
    if(name STREQUAL "native_build_native_error" OR
       name STREQUAL "native_build_qualified_error")
      continue()
    endif()
    # `native_build_extern` is an input for `tests/build_error.cmake`. It also
    # runs on the VM as an ordinary script, but only where the host resolves
    # its `extern "C"` symbol (`getpid`/`memset`): on Windows the VM cannot
    # bind it, so the script is skipped there. The hosted fixture binds the same
    # libc symbols, so it is skipped there for the same reason.
    if((name STREQUAL "native_build_extern" OR
        name STREQUAL "native_build_extern_hosted" OR
        name STREQUAL "native_build_extern_ptr_return" OR
        name STREQUAL "native_build_mem_ptr_at") AND WIN32)
      continue()
    endif()
    # The variadic fixture uses `snprintf`, which the VM's Windows symbol lookup
    # does not resolve; its Windows hosted twin covers the native shape.
    if(name STREQUAL "native_build_extern_variadic" AND WIN32)
      continue()
    endif()
    # C variadics need the x86-64 descriptor stub; the declaration is rejected
    # at compile time elsewhere, so the test is skipped.
    if((name STREQUAL "53_ffi_variadic" OR name STREQUAL "native_build_extern_variadic") AND
       NOT OSKEL_FFI_VARIADIC)
      continue()
    endif()
    # Win32 `extern "C"` symbols live in kernel32.dll, which only exists on
    # Windows; elsewhere `lookupSymbol` cannot resolve them, so skip.
    if(name STREQUAL "114_ffi_win32" AND NOT WIN32)
      continue()
    endif()
    # The unset-global fixtures are inputs for the AOT runtime-error harness:
    # they exit 70 by design, so the VM glob (which expects 0) must skip them.
    # `native_build_global_nil` is the passing counterpart and stays in the glob.
    # `native_build_builtin_shadow_error` is skipped for the same reason: it
    # exits 70 on purpose, while its passing counterpart stays in the glob.
    if(name STREQUAL "native_build_unset_global" OR
       name STREQUAL "native_build_unset_global_fn" OR
       name STREQUAL "native_build_builtin_shadow_error")
      continue()
    endif()
    oskel_add_script_test("oskel.${name}" "${script}")
  endforeach()

  # `json_large` pins that `len(s)` and `s[i]` are linear: it parses a ~17 KB
  # document, which finishes in milliseconds when the code-point table is
  # cached and takes tens of seconds when each access rescans the text. The cap
  # is what turns that regression into a failure instead of a slow suite.
  if(TEST oskel.json_large)
    set_tests_properties(oskel.json_large PROPERTIES TIMEOUT 30)
  endif()

  # The PostgreSQL fixture reads its server from the environment; the URL is a
  # configure-time input so CI and a developer select the same server.
  if(OSKEL_POSTGRES_FOUND AND OSKEL_TEST_POSTGRES_URL)
    set_tests_properties(oskel.108_std_postgres PROPERTIES
      ENVIRONMENT "OSKEL_TEST_POSTGRES_URL=${OSKEL_TEST_POSTGRES_URL}")
  endif()

  # A blocking loopback test must fail, not hang, when a platform refuses a
  # socket call. The hosted parity test has the same cap. Windows does not
  # register the fixture at all (the POSIX binding is not available there).
  # The concurrent collection fixture parks a producer and a consumer on each
  # other; a lost wake-up must fail, not hang the suite.
  if(TEST oskel.native_build_concurrent_collections)
    set_tests_properties(oskel.native_build_concurrent_collections PROPERTIES TIMEOUT 60)
  endif()
  if(NOT WIN32)
    set_tests_properties(oskel.131_net_sockets PROPERTIES TIMEOUT 60)
    set_tests_properties(oskel.134_net_async PROPERTIES TIMEOUT 60)
    # The round-trip fixture blocks a worker and the main thread on each other
    # by design; a hang must fail the suite, not stall it.
    set_tests_properties(oskel.133_http_client_roundtrip PROPERTIES TIMEOUT 60)
  endif()

  # --- Script arguments (`args()`) ---
  # `args()` is the arguments that follow the script name, not the script name
  # itself (like Lua's `arg` table, unlike C's argv). The runner passes extra
  # arguments after the script path, which the CLI treats as script arguments.
  add_test(NAME oskel.args
    COMMAND ${CMAKE_COMMAND}
      "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
      "-DOSKEL_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/args/args.oskl"
      "-DOSKEL_ARGS=one two three"
      -DEXPECTED_EXIT=0
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_oskel_case.cmake")

  # `native_build_fs.oskl` is run by three tests (the VM glob, the
  # freestanding build and the hosted build) and they all use the same relative
  # fixture paths in the build directory. Serialize them so a parallel `ctest`
  # cannot delete a file while another run reads it.
  foreach(test_name oskel.native_build_fs oskel.build_binary_fs
                    oskel.build_fs_hosted)
    if(TEST "${test_name}")
      set_tests_properties("${test_name}" PROPERTIES
        RESOURCE_LOCK oskel_fs_fixture)
    endif()
  endforeach()

  # --- examples/*.oskl (auto-detected) ---
  file(GLOB oskel_examples CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/examples/*.oskl"
  )
  foreach(script IN LISTS oskel_examples)
    get_filename_component(name "${script}" NAME_WE)
    # `tui_editor` is a POSIX-only interactive program (it drives the terminal
    # through `extern "C"` and reads from `/tmp`); it is registered separately
    # for UNIX below, and skipped here so Windows stays green.
    if(name STREQUAL "tui_editor")
      continue()
    endif()
    oskel_add_script_test("examples.${name}" "${script}")
  endforeach()

  # --- examples/tui_editor.oskl (UNIX only) ---
  # The terminal editor needs `stty`, `isatty` and `read`; on a non-tty stdin it
  # runs its deterministic self-test, which is what CTest executes here.
  if(UNIX)
    oskel_add_script_test("examples.tui_editor"
      "${CMAKE_CURRENT_SOURCE_DIR}/examples/tui_editor.oskl")
  endif()

  # --- tests/errors/*.oskl (auto-detected) ---
  file(GLOB oskel_error_tests CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/errors/*.oskl"
  )
  foreach(script IN LISTS oskel_error_tests)
    get_filename_component(name "${script}" NAME_WE)
    # `extern_struct_too_large` asserts the *rejection* of a class-MEMORY struct,
    # which only holds where the descriptor stub is unavailable; where it is
    # available the declaration compiles and the rejection case is gone.
    if(name STREQUAL "extern_struct_too_large" AND OSKEL_FFI_MEMORY_STRUCTS)
      continue()
    endif()
    # A variadic prefix that spills is a *build* limitation of the AOT backend;
    # the VM marshals the shape, so it is registered as a build-only test
    # instead of a script test.
    if(name STREQUAL "variadic_prefix_spill")
      continue()
    endif()
    # The limit fixture opens a real loopback socket through `std.internal.net`,
    # which a Windows VM cannot resolve at all.
    if(name STREQUAL "http_client_limit" AND WIN32)
      continue()
    endif()
    oskel_add_script_test("oskel.errors.${name}" "${script}")
  endforeach()

  # --- tests/check/*.oskl: run under `-c` (compile only, never execute) ---
  # `-c` must run the whole compiler (types and imports included) and print
  # nothing; the runner checks the exit code and that stdout is empty.
  file(GLOB oskel_check_tests CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/check/*.oskl"
  )
  foreach(script IN LISTS oskel_check_tests)
    get_filename_component(name "${script}" NAME_WE)
    # A class-MEMORY struct only compiles where the descriptor stub is
    # available; elsewhere the same declaration is a compile error.
    if(name STREQUAL "ffi_memory_struct" AND NOT OSKEL_FFI_MEMORY_STRUCTS)
      continue()
    endif()
    # A callback that returns a struct needs the by-value struct marshalling
    # (and, for a struct over 16 bytes, the descriptor stub); elsewhere the same
    # declaration is a compile error.
    if(name STREQUAL "ffi_callback_struct_return" AND NOT OSKEL_FFI_CALLBACKS)
      continue()
    endif()
    set(expected 0)
    # The whole leading comment block, like `oskel_add_script_test`: a
    # `oskel: loose-types` marker may sit above the `expect-*` lines.
    file(STRINGS "${script}" header_lines LIMIT_COUNT 4)
    foreach(line IN LISTS header_lines)
      if(line MATCHES "^[ \t]*//")
        string(REGEX MATCH "expect-exit:[ \t]*([0-9]+)" declared_exit "${line}")
        if(declared_exit)
          set(expected "${CMAKE_MATCH_1}")
        endif()
      endif()
    endforeach()
    add_test(NAME "oskel.check.${name}"
      COMMAND ${CMAKE_COMMAND}
        "-DOSKEL_EXE=$<TARGET_FILE:oskel>"
        "-DOSKEL_SCRIPT=${script}"
        "-DEXPECTED_EXIT=${expected}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_check_case.cmake")
  endforeach()

  # `OSKEL_GC_STRESS` collects at every safe point instead of when enough
  # objects were allocated. These two build a structure one object at a time
  # (~200k), so a collection per safe point is quadratic in the object count and
  # each takes minutes. The label lets the stress job run the rest of the suite
  # (`ctest -LE gc-stress-slow`) instead of dropping the stress run entirely. It
  # is set unconditionally so a rename breaks every configure, not just the
  # stress job.
  set_tests_properties(oskel.11_cycles oskel.47_deep_container_teardown
    PROPERTIES LABELS "gc-stress-slow")

  # The AOT parity run of the same two fixtures is quadratic for the same
  # reason: `build_binary.cmake` executes the script in the VM first, to capture
  # the output the native image must reproduce. Only the VM variants carried the
  # label, so the stress job timed out on the `47` build at 1500 s. They exist
  # only where the AOT backend does, hence the guard.
  foreach(gc_stress_slow_fixture IN ITEMS 11_cycles 47_deep_container_teardown)
    if(TEST "oskel.build_binary_${gc_stress_slow_fixture}")
      set_tests_properties("oskel.build_binary_${gc_stress_slow_fixture}"
        PROPERTIES LABELS "gc-stress-slow")
    endif()
  endforeach()

  # `native_build_compress` builds a 100 000-byte stream one object at a time,
  # so a collection at every safe point is quadratic there too.
  foreach(gc_stress_slow_test IN ITEMS oskel.native_build_compress
      oskel.build_binary_compress oskel.build_wasm_compress)
    if(TEST "${gc_stress_slow_test}")
      set_tests_properties("${gc_stress_slow_test}" PROPERTIES LABELS "gc-stress-slow")
    endif()
  endforeach()

endif()
