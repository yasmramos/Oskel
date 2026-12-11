# Building a library

`oskel build` produces an executable. A **library** is the other half
(PHASE 10.4/10.5): a relocatable object that a C program links and calls.

```sh
oskel build --mode hosted --emit-object -o mylib.o mylib.oskl
cc -o app main.c mylib.o -lm
```

```oskel
export fn add(a: int, b: int): int {
    return a + b;
}
```

`export fn` changes nothing about the function itself: Oskel code calls it like
any other function, and the VM runs it unchanged. It adds one thing — a C entry
point under the function's own name.

## What the object contains

| Piece | Where | Status |
|-------|-------|--------|
| Relocatable object (`--emit-object`) | `buildRelocatableObject` | ELF, COFF, Mach-O x86-64 |
| Static archive (`oskelld --emit-archive`) | `src/frontend/native/archive.cpp` | `ar` and COFF `.lib` |
| Multi-object link (`-r`, several inputs) | `linkRelocatable` | ELF, COFF |
| Writable `.data` in the object | `buildRelocatableObject(..., data)` | ELF, COFF, Mach-O |
| `export fn` in the language | parser, compiler, `Bytecode::exportedFns` | parsed and validated |
| C entry point per `export fn` | `emitCallbackBody`, `AotCallbackSignature::libraryState` | emitted |
| `oskel_module_init` | `lowerToX64` | emitted |
| Shared library (`.so`/`.dylib`/`.dll`) | `linkHostedSharedObject` (`--emit-shared`) | through the host C compiler |
| C header for the exports | `renderExportHeader` (`--emit-header`) | `<file>.h` |

A library object **defines no `main`** — a C program supplies its own — and
exports one symbol per `export fn` plus:

```c
void oskel_module_init(void);
```

It is idempotent and runs the module body (the top-level statements, including
the arena and global-table setup). Every entry point calls it first, so a caller
never has to; calling it explicitly is how a caller surfaces a module-level
failure before the first real call.

`--emit-object` requires `--mode hosted`: a freestanding image is a closed
binary with no host and no linker, so a build that declares an `export fn` there
stops with a dedicated message and exit 65. It must not export the internal
convention, which a C compiler would call wrongly.

## A shared library

`--emit-shared` closes the same object into a shared library (PHASE 10.5):

```sh
oskel build --mode hosted --emit-shared -o libmylib.so mylib.oskl
cc -o app main.c -L. -lmylib -Wl,-rpath,'$ORIGIN'
```

The object the backend writes is already position independent — every
reference is RIP-relative and every libc call goes through a `PLT32`
relocation — so the host C compiler closes it:

| Host | Command |
|------|---------|
| Linux | `$CC -shared -o libx.so obj.o -Wl,-soname,libx.so -pthread -lm` |
| macOS | `$CC -dynamiclib -arch x86_64 -o libx.dylib obj.o -pthread -lm` |
| Windows (MSVC) | `cl /MT /LD obj.o /Fe:x.dll /link /DLL /NOENTRY /IMPLIB:x.lib /EXPORT:<name> ...` |
| Windows (mingw) | `$CC -shared -o x.dll obj.o -Wl,--export-all-symbols -lws2_32` |

The ELF and Mach-O writers export every global symbol, so the exported names
are the object's own. A **COFF object does not mark its exports**, so the
Windows link names each `export fn` and `oskel_module_init` on the command
line (MSVC `/EXPORT:`, mingw `--export-all-symbols`). The Linux link records
the file name as the `SONAME`, which is what a consumer puts in `DT_NEEDED`.

`--emit-shared` requires `--mode hosted` and the host linker: the project's
own linker has no `ET_DYN` writer, no `SONAME` and no GOT-based PIC yet, so
`--linker own` is rejected with a message rather than a broken image. It is
mutually exclusive with `--emit-object`. Without `-o` the name follows the
platform's convention: `lib<stem>.so`, `lib<stem>.dylib` or `<stem>.dll`.

`oskel.build_library_shared` (Linux), `oskel.build_library_shared_macos` and
`oskel.build_library_shared_windows` build the library, link the C caller
against it and run it, so the PIC object, the soname, the export table and the
C ABI are covered end to end.

## The generated header

`--emit-header <file>` writes the C header a caller needs, so nobody retypes
the prototypes by hand. It needs a library build beside it (`--emit-object` or
`--emit-shared`), because a header next to an executable would declare symbols
the image does not have:

```sh
oskel build --mode hosted --emit-shared -o libmylib.so --emit-header mylib.h mylib.oskl
```

```c
#include "mylib.h"

int main(void) {
  oskel_module_init();
  return add(2, 3) == 5 ? 0 : 1;
}
```

The prototypes come from the chunk's own `export fn` list — the same
`Bytecode` the object is lowered from — so the header cannot drift from the
library. The mapping is the compiler's export surface:

| Oskel | C |
|-------|---|
| `int` | `int` (a C `int`, 32-bit) |
| `double` | `double` |
| `bool` | `bool` (`<stdbool.h>` is included) |
| `cstring` | `const char*` |
| `ptr` | `void*` |
| none | `void` |

Parameters are named `arg0`, `arg1`, … because the export list carries types,
not names. The file is guarded (`OSKEL_<FILE>_H`) and wrapped in
`extern "C"` for a C++ consumer, and it declares `oskel_module_init` beside the
exports. `oskel.build_library_header` (Linux), `..._header_windows` and
`..._header_macos` build the object with the header and compile the caller
from it, so a type the generator mapped wrongly fails to compile.

## Why the object needs writable state

While the chunk runs, the global table lives in `r15` and the arena cursor and
end in `r13`/`r14`. A C caller enters a library later, from a stack frame the
program never set up, so those registers hold whatever the caller had. The
library therefore keeps them in a **static block** in `.data` (48 bytes,
`kLibraryStateSize`), which is why the object writer takes a `data` block at
all:

```text
oskel_data
  +0   closure tag      (unused: each export reads its own global slot)
  +8   closure payload
  +16  global table base  -- also the "the body has run" flag
  +24  pointer to the arena state (+32)
  +32  arena cursor
  +40  arena end
```

The layout is deliberately the one a **callback context** has, so an export and
a callback share one body emitter (`emitCallbackBody`) and cannot drift: the
only difference is where the context address comes from — `r10` for a
registration, `lea [rip + oskel_data]` for an export — and the extra first-call
step.

Each entry point, on entry:

1. **stages the C arguments first** (they live in caller-saved registers);
2. checks `+16`; when it is clear, calls `oskel_module_init`, which runs the
   module body once. The body publishes the program state into the block on
   every root exit, which is what fills `+16`, `+24` and the arena words;
3. loads the global base, arena cursor and arena end from the block;
4. boxes each C argument into the argument window (`args[i]` at
   `args - 16*i`, the same shape a callback uses);
5. loads the closure from the export's global slot and calls it through
   `oskel_call`;
6. converts the returned `AotValue` to the declared C class;
7. publishes the advanced arena cursor/end back into the block, so the next
   call resumes from the program's current arena.

Steps 4 and 6 are the callback body unchanged; step 1 must come before step 2
because the module body clobbers every caller-saved register.

## The signature surface

An `export fn` parameter is one of:

| Oskel | C | Notes |
|-------|-----|-------|
| `int` | `int` | a C `int` is 32 bits; the payload is sign-extended |
| `double` | `double` | |
| `bool` | `bool` | 0 or 1 |
| `cstring` | `const char *` | a NUL-terminated byte string |
| `ptr` | `void *` | the address is boxed into a handle Oskel can use |

and the return type is one of `int`, `double`, `bool`, `cstring`, or nothing.

`ptr` is accepted as a **parameter but not as a return**: a `ptr` return would
hand the caller an arena handle, not the address it passed, and a caller that
treated it as a pointer would corrupt memory. A `cstring` has a real C spelling
in both directions, so it stays.

Everything else is rejected at compile time with a message naming the type. The
restriction is deliberate: a `string` needs a length and an ownership rule, an
array or a map needs a representation C does not have, and a struct or a class
needs a layout this ABI does not define. Exporting one would be a promise the
object cannot keep, and the failure would show up as a corrupted caller rather
than an error.

## What a caller looks like

```c
#include <stdio.h>

int add(int a, int b);
void oskel_module_init(void);

int main(void) {
    oskel_module_init();          /* optional: every entry runs it on first call */
    printf("%d\n", add(2, 3));
    return 0;
}
```

The library keeps its state between calls, so a module-level `var counter`
advances across `bump()` calls exactly as it does in the VM. That state is
process-lifetime: it is never freed, because C may hold a pointer the library
returned.

A generated header (the inverse of `bindgen`) is not written yet; the
declarations above are the ones the compiler validated, and
`tests/hosted/export_fn_caller.c` is the reference.

## Not to do

- Do not export the internal convention and document the registers. It compiles
  and even works until the caller's register allocation changes.
- Do not allocate the state block in the caller's frame. A C caller may hold a
  pointer the library returned, so the state must outlive the call.
- Do not free the state when an entry point returns, for the same reason the
  callback page is process-lifetime: C may store what it was handed.
- Do not stage the C arguments after the module init. The body clobbers every
  caller-saved register, so an argument read afterwards is whatever the body
  left there — a `cstring` parameter arrived as garbage and the process
  segfaulted.
