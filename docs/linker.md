# The Oskel own linker (PHASE 10)

`oskel build` closes an AOT image in one of two ways. The **freestanding** mode
writes the whole ELF/PE image itself, with no libc and no linker. The
**hosted** mode used to hand a relocatable object to the host C compiler
(`cc`/`cl`). PHASE 10 replaces that second dependency with the project's own
linker, so a hosted image needs no external toolchain either.

The core lives in `include/native/link.h` and `src/frontend/native/`, inside
`oskel_frontend` (so `oskelc` and `oskelld` carry no interpreter;
`tests/check_oskelc_no_vm.cmake`).

| file | object format | output |
|------|---------------|--------|
| `link.cpp` | ELF64 | non-PIE `ET_EXEC` (Linux), `-r` `ET_REL` |
| `pe_link.cpp` | COFF `IMAGE_FILE_MACHINE_AMD64` | PE32+ (Windows), `-r` COFF |
| `macho.cpp` | Mach-O | non-PIE `MH_EXECUTE` (macOS), `-r` `MH_OBJECT` |
| `codesign.h` | Mach-O | ad-hoc code signature |

The three containers are **separate linkers**, not a generic abstraction: the
object format, the loader contract and the entry prelude differ.

## Entry points

- `oskel build <file> --mode hosted --linker own`
- `oskelc <file> --mode hosted --linker own`
- `oskelld <input>... [-o <out>] [options]`

All three call `linkHostedExecutable`, so they cannot drift.
`tests/build_hosted_own.cmake` compares their images byte for byte and against
the VM's output. `--linker own` is opt-in; `host` stays the default. The
freestanding path is emitted by the backend and never goes through the linker,
so its bytes are unchanged.

The linker core is host-independent: a Linux host can close a hosted Windows
PE or macOS Mach-O with `--target windows-x64` or `--target macos-x64`, and
`tests/cross_targets.cmake` builds every container from one host. The one
cross-link that still needs target state is the hosted Linux image, whose
symbols are checked against the target libc; a freestanding Linux image needs
nothing.

## `oskelld`

```
usage:
  oskelld <input>... [-o <out>] [options]
  link objects and `ar` archives into a hosted executable

options:
  -h, --help                 show this help
  -v, --version              show the version
  -o, --output <file>        output path (default: a.out)
  -r, --relocatable          combine the inputs into a new ET_REL object
  --emit-archive             pack the inputs into a library archive
  --target <name>            target (default: the host); linux-x64,
                             windows-x64 or macos-x64 (canonical names too)
  --link-lib <name>          shared library to link (repeatable), e.g. SDL3
  -L, --library-path <dir>   where to find lib<name>.so (repeatable)
```

Inputs are relocatable objects (`oskel build --mode hosted --emit-object`) or
System V/GNU `ar` archives. An archive member is pulled in only when it defines
a still-undefined symbol; a thin archive is rejected. `-r` leaves external
symbols undefined, so `--link-lib`/`-L` apply only to an executable link.

An executable link seeds `main`, the symbol the generated `_start` calls, so
`oskelld libprogram.a -o program` links a program whose only object lives in an
archive. Without the seed no object would ever request `main` and the archive
would contribute nothing; `-r` passes no seed and keeps leaving every symbol
undefined.

`oskel build` also accepts `--emit-object` (write the relocatable object
instead of linking), `--link-object <file>` (repeatable, merge a pre-built
object through either linker) and `--link-lib <name>` / `-L <dir>`.

### Libraries (`--emit-archive`)

`oskelld --emit-archive <objects> -o libfoo.a` packs relocatable objects into
the container a linker consumes as one library:

| target | container | index |
|--------|-----------|-------|
| `x86_64-linux-sysv` | System V/GNU `ar` | `/` symbol index (big-endian) |
| `x86_64-macos-sysv` | System V/GNU `ar` | `/` symbol index (big-endian) |
| `x86_64-windows-win64` | MSVC `.lib` | both linker members |

The symbol index is what lets `ld`/`cl` pull a member in by name without a
separate `ranlib`/`lib` step; the own linker ignores it and scans each member
own symbol table instead, so one file serves both. A long member name goes to
the `//` table (`name/\n` for `ar`, `name` + NUL for `.lib`) and the header
references it as `/N`. Members are stored with a fixed mode and a zero
timestamp/uid/gid, so two runs over the same objects are byte-identical.

A library is only as useful as the symbols its members export, and today the
emitted object exports `main` alone: `--emit-archive` packages objects, while
a C-callable export surface (`export fn`) is still to come (BACKLOG §6).

## Targets

`--target` selects the container; `isOwnLinkerTarget` pins the matrix:

| target | executable | `-r` |
|--------|------------|------|
| `x86_64-linux-sysv` | ELF64 `ET_EXEC` | `ET_REL` |
| `x86_64-windows-win64` | PE32+ | COFF |
| `x86_64-macos-sysv` | `MH_EXECUTE` | `MH_OBJECT` |

An unsupported target is reported, never emitted. The output is deterministic:
no timestamp, no build id, stable symbol order, so two builds are byte for byte
identical (`tests/build_hosted_own.cmake`).

## ELF64 (Linux)

`linkHostedExecutable` emits a non-PIE `ET_EXEC` at `0x400000` with four
`PT_LOAD` segments, `PT_INTERP` (`/lib64/ld-linux-x86-64.so.2`), a SysV `.hash`
(glibc accepts it; `.gnu.hash` is not used), a `.dynsym`/`.dynstr` of the
undefined symbols, a standard PLT and `.got.plt`, and a `.dynamic` naming
`libc.so.6` (plus `libm.so.6` when a symbol is only there, and one `DT_NEEDED`
per `--link-lib`). Binding is eager (`DT_BIND_NOW` + `DT_FLAGS=DF_BIND_NOW`), so
no resolver runs. The linker supplies the canonical `_start`
(`xor ebp,ebp; ...; call *__libc_start_main`), so libc is initialised before the
program's first `malloc`.

The symbol check is at **link time**, not run time: the linker reads the
`.dynsym` of `libc.so.6`, `libm.so.6` and every `--link-lib` library (found
through `-L`, `LIBRARY_PATH`, `LD_LIBRARY_PATH` and the system defaults) and
reports an undefined name with exit 65. A library's `DT_SONAME` becomes its
`DT_NEEDED`, so `--link-lib SDL3` records `libSDL3.so.0`, not the dev symlink.

Supported relocations: `R_X86_64_64`, `R_X86_64_32`, `R_X86_64_32S`,
`R_X86_64_PLT32`, `R_X86_64_PC32`, `R_X86_64_GOTPCREL`, `R_X86_64_GOTPCRELX`
and `R_X86_64_REX_GOTPCRELX`. `PLT32` goes to a PLT entry and `PC32` to a
`R_X86_64_GLOB_DAT` GOT slot; a `GOTPCREL` reference to a defined symbol gets a
local GOT slot filled at link time, one to an undefined symbol uses the dynamic
GOT.

`parseObject` merges every `.text*`/`.rodata*`/`.data*`/`.bss*` section (so
GCC's `.text.unlikely`, `.rodata.str1.1` and `.data.rel.ro` land in the right
output section) and reads `.rela.data`/`.rela.rodata`. A relocation may name a
`STT_SECTION` symbol, which is how a string literal or pointer table refers to
`.rodata`; the section offset and the addend are combined. `.data`/`.bss` join
the RW `PT_LOAD` (`p_filesz` ends before `.bss`, `p_memsz` covers it). `.tbss`/
`.tdata`, `.init_array`/`.fini_array`, `.gcc_except_table` and `.eh_frame` are
ignored (TLS and the C++ runtime are not supported); a symbol defined there is
reported by name.

## PE32+ (Windows)

`linkWindowsExecutable` parses COFF `IMAGE_FILE_MACHINE_AMD64` objects, merges
`.text*`/`.rdata*`/`.data*`/`.bss*`, resolves `REL32`/`ADDR64`/`ADDR32`/
`ADDR32NB` and emits a non-PIE PE32+. Undefined runtime symbols become imports
from `ucrtbase.dll` and `kernel32.dll`; the import table has one descriptor per
DLL, an ILT/IAT per DLL and a `jmp [rip + IAT]` thunk per import. A generated
`_start` calls `main(0, NULL)` and then `ExitProcess`.

- **`-r`**: `linkRelocatableCoff` merges objects into a new COFF object:
  defined symbols at their merged offsets, local symbols renamed uniquely,
  section symbols with their aux record, and section-symbol relocations
  retargeted to the output section symbol with the addend adjusted.
- **Archives**: `expandCoffArchives` reads MSVC `.lib` files (first and second
  linker members skipped, `//` long names and `/N` references resolved); a
  short import object is rejected with a dedicated message.
- **`args()`**: `_start` calls `msvcrt.dll`'s `__getmainargs` and passes
  `(argc, argv)` to the Windows `main` wrapper, which moves `rcx`/`rdx` to the
  chunk's `rdi`/`rsi`.
- **Unwind**: a `.pdata`/`.xdata` input is loaded as read-only data; the
  exception directory (index 3) points at the `.pdata` RVA and size. The AOT
  image emits its own `.pdata`/`.xdata` for the lowered chunk functions, the
  `main` wrapper and every runtime helper that uses the shared
  `prologue`/`epilogue` (a helper with a different prologue is left out rather
  than described wrongly).
- **TLS**: a `.tls` input's initial data is loaded and, when it defines
  `_tls_used`, the TLS directory (index 9) points at that
  `IMAGE_TLS_DIRECTORY`.
- **CRT init**: the `.CRT$XL*` callback sections are concatenated in name order
  and bounded by the linker-defined `__xl_a`/`__xl_z`.

## Mach-O (macOS)

`linkMachOExecutable` closes one `MH_OBJECT` into a non-PIE `MH_EXECUTE` with
`__TEXT`/`__DATA`/`__LINKEDIT` and the load commands `LC_MAIN`,
`LC_LOAD_DYLINKER` (`/usr/lib/dyld`), `LC_LOAD_DYLIB` (`libSystem`),
`LC_SYMTAB`, `LC_DYSYMTAB`, `LC_DYLD_INFO_ONLY`, `LC_FUNCTION_STARTS`,
`LC_BUILD_VERSION`, `LC_UUID` and `LC_CODE_SIGNATURE`. A call import becomes a
`__stubs` entry and a non-lazy `__got` bind; `__const` is carried through.

- **Bind stream**: `LC_DYLD_INFO_ONLY`'s bind stream is dyld opcodes, not a byte
  blob. `SET_SEGMENT_AND_OFFSET_ULEB` is `0x70` with the segment index in the
  low nibble (`0x72` for `__DATA`). `0x32` there is `SET_DYLIB_SPECIAL_IMM`,
  which consumes no ULEB and desynchronises every following instruction, so
  `link_macho_test` walks the stream the way dyld does and requires it to reach
  `DONE` at the exact end with one `DO_BIND` per import.
- **Function starts**: `LC_FUNCTION_STARTS` is built from symbols, not from an
  object-level table. Every lowered function becomes a local `__text` `N_SECT`
  symbol in the object (`oskel_fnN`); `-r` keeps the locals first, and the
  executable rebuilds the ULEB128 start table and the `LC_DYSYMTAB`
  local/extdef/undef ranges from them. An object's `__text` `addr` is 0, so an
  object-level table could not name the first function (a zero delta is the
  terminator).
- **Compact unwind**: the object writes `__LD,__compact_unwind` for the bodies a
  `RBP_FRAME` encoding describes exactly (`push rbp; mov rbp, rsp[; sub rsp,
  N]` with no callee-saved pushes; the root chunk and helpers that save
  registers are left out rather than described wrongly). Each entry's
  `functionAddress` is a **local** relocation, so `r_symbolnum` names a
  *section ordinal* (1, `__text`) and the field holds the function's
  `__text`-relative offset. A symbol index there makes the linker read section
  2, 3, ... as the target. The
  linker reads it and synthesises `__TEXT,__unwind_info` (version 1, a two-level
  index with a sentinel and one regular second-level page). A fixed-width
  Mach-O name field need not be NUL-terminated (`__compact_unwind` is exactly
  16 bytes), so section names are read with a bounded `fixedString`.
- **Code signature**: the image closes with an `LC_CODE_SIGNATURE` over a
  `CS_SuperBlob` holding a SHA-256 CodeDirectory (version `0x20400`, `CS_ADHOC`,
  the `execSegBase`/`execSegLimit`/`execSegFlags` triple) plus an empty
  requirements blob. The signature's offset is its own `codeLimit`, so the
  layout settles in one pass and no region is patched after hashing.
  `codesign --verify --strict` recomputes every page hash on macOS CI.
- **`-r`**: `linkRelocatableMachO` combines objects into a new `MH_OBJECT`.
- **ARM64** (PHASE 10.3f) has the container halves and the runtime prelude:
  `buildRelocatableObject` emits an `MH_OBJECT` with `CPU_TYPE_ARM64` and the
  four AArch64 relocation shapes, `linkMachOExecutable` emits an `MH_EXECUTE`
  with 12-byte `adrp`/`ldr`/`br` stubs and `BRANCH26`/`UNSIGNED` relocations,
  and `arm64::emitRuntimePrelude` emits `oskel_write`/`oskel_exit` over
  libSystem plus an entry that writes a message. The scalar lowering and
  `print` are the next piece, so no arm64 Oskel program is runnable yet;
  `PAGE21`/`PAGEOFF12`, arm64 compact unwind and arm64 `-r` are rejected.

## Diagnostics and exit codes

A link error is reported by name and the process exits **65**; a usage error
exits **64**; a write failure exits **74**. `oskel build` prints the same
lowering/link messages and never writes a mis-compiled binary.

## Testing

- `link_test` — ELF64: header, segments, `PT_INTERP`, dynamic table, PLT/GOT,
  relocations, symbol check.
- `link_pe_test` — PE32+: headers, sections, imports, `.pdata`/`.tls`, `-r`,
  archives.
- `link_macho_test` — Mach-O: load commands, container structure, bind stream,
  data import, `LC_FUNCTION_STARTS`, `__unwind_info`, code signature.
- `link_macho_arm64_test` — arm64 `MH_OBJECT`/`MH_EXECUTE` structure (header,
  `adrp`/`ldr`/`br` stub, `bl`, `LC_FUNCTION_STARTS`, signature); not executed.
- `archive_test` — the archive writer: `ar`/`.lib` container, `/` symbol
  index, `//` long-name table, determinism, and a link from the archive alone.
- `oskel.build_archive` — `--emit-object` → `--emit-archive` → `oskelld lib.a`
  → run, compared with the VM.
- `oskel.build_hosted_own`, `oskel.build_hosted_own_windows`,
  `oskel.build_hosted_own_macos` — end to end, compared with the VM. The macOS
  one runs the image on `macos-15-intel` and checks `otool -l`/`unwinddump`.

## Limitations

- A runnable image is x86-64 only; the arm64 container is structural until the
  arm64 emitter lands.
- TLS and the C++ runtime are not supported on ELF; a symbol defined in an
  ignored section is reported by name.
- The Mach-O executable link takes one object (use `-r` to combine several).
- Writable data is emitted for every x86-64 object and placed by every linker:
  ELF `.data` in the RW `PT_LOAD`, COFF `.data` in a writable PE section,
  Mach-O `__DATA,__data` after `__got` in the `__DATA` segment. The reference
  names one local symbol at the base of the block (`oskel_data`) and carries
  its offset in the field, because neither COFF nor Mach-O has an addend slot:
  the linker reads the field and adds it, so a `lea` into the middle of the
  block resolves without a second symbol. The arm64 Mach-O writer still
  rejects a block -- data there needs an ADRP/PAGEOFF12 pair it does not emit
  -- and so does the Mach-O `-r` merge, which would have to rename each
  object's `oskel_data`. Nothing lowers a program with writable state yet, so
  neither gap is reachable (BACKLOG section 6 item 28).
- `-r` does not carry `__compact_unwind` into a combined Mach-O object yet.
