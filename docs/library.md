# Building a library

`oskel build` produces an executable. The pieces that make a **library** are the
other half, and they are landing one at a time (PHASE 10.4/10.5).

## What exists today

| Piece | Where | Status |
|-------|-------|--------|
| Relocatable object (`--emit-object`) | `buildRelocatableObject` | ELF, COFF, Mach-O x86-64 |
| Static archive (`oskelld --emit-archive`) | `src/frontend/native/archive.cpp` | `ar` and COFF `.lib` |
| Multi-object link (`-r`, several inputs) | `linkRelocatable` | ELF, COFF |
| Writable `.data` in the object | `buildRelocatableObject(..., data)` | ELF, COFF, Mach-O |
| `export fn` in the language | parser, compiler, `Bytecode::exportedFns` | parsed and validated |
| C entry point per `export fn` | — | **not emitted yet** |
| Shared library (`.so`/`.dylib`/`.dll`) | — | planned |

A build that declares an `export fn` stops with a dedicated message and exit
code 65, because the internal calling convention is not a C ABI: exporting it
would produce a symbol a C compiler calls wrongly.

## Why the object needs writable state

While the chunk runs, the global table lives in `r15` and the arena cursor and
end in `r13`/`r14`. A C caller enters a library later, from a stack frame the
program never set up, so those registers hold whatever the caller had. The
library therefore keeps them in a **static block** in `.data`, which is why the
object writer takes a `data` block at all:

```text
oskel_data
  +0   global table pointer
  +8   arena cursor
  +16  arena end
  +24  initialized flag
```

Each entry point, on entry:

1. checks the initialized flag; when it is clear, runs the module body once,
   allocates the arena and the global table, and sets the flag;
2. converts the C arguments into an argument window (the inverse of
   `emitCallbackBody`);
3. loads the closure from its global slot and calls it through `oskel_call`;
4. converts the result to the declared C class;
5. publishes the advanced arena cursor/end back into the block, so the next
   call resumes from the program's current arena.

The callback stub (`oskel_callback_create`) already does 2 and 4 for one call;
a library entry point is the same conversion with the state in a static instead
of a context block, plus step 1.

## The signature surface

An `export fn` parameter or return value is one of:

| Oskel | C | Notes |
|-------|-----|-------|
| `int` | `int64_t` | the only integer width; `int32`/`uint8`… are FFI-only spellings |
| `double` | `double` | |
| `bool` | `bool` | |
| `cstring` | `const char *` | a NUL-terminated byte string |
| `ptr` | `void *` | an opaque handle; `nil` is NULL |
| *(nothing)* | `void` | |

Everything else is rejected at compile time with a message naming the type. The
restriction is deliberate: a `string` needs a length and an ownership rule, an
array or a map needs a representation C does not have, and a struct or a class
needs a layout this ABI does not define. Exporting one would be a promise the
object cannot keep, and the failure would show up as a corrupted caller rather
than an error.

## What a caller will look like

```c
#include "mylib.h"

int main(void) {
    mylib_init();                 /* idempotent; also called by the entries */
    printf("%lld\n", add(2, 3));
    return 0;
}
```

The header is generated from the same signature the compiler validated, so the
two cannot drift: `bindgen` already turns a declaration into Oskel, and the
reverse direction is the natural place for it.

## Not to do

- Do not export the internal convention and document the registers. It compiles
  and even works until the caller's register allocation changes.
- Do not allocate the state block in the caller's frame. A C caller may hold a
  pointer the library returned, so the state must outlive the call.
- Do not free the state when an entry point returns, for the same reason the
  callback page is process-lifetime: C may store what it was handed.
