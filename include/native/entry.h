#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>

#include "native/codegen.h"

// Freestanding entry point and runtime prelude (PHASE 7c).
//
// A generated binary has no libc and no `_start`: this module appends both to
// the same machine-code buffer the lowering produced, so every `call` resolves
// through the emitter's own labels -- no relocations, no linker.
//
// `_start` is the ELF entry: it reads argc/argv from the initial stack, calls
// the program's entry, and exits with the returned value. The prelude provides
// the syscall wrappers the runtime calls: a `write` that retries on short
// writes, and `exit`.

// Labels the caller creates up front, so a program emitted *before* the
// prelude can already reference them; `emitFreestandingRuntime` binds them.
struct RuntimeHandles {
  CodeGen::Label write;      // long oskel_write(long fd, const char* buf, long len)
  CodeGen::Label exit;       // void oskel_exit(long code)   (never returns)
  CodeGen::Label initArena;  // void oskel_init_arena(void)  (maps the bump region)
  // `long oskel_arena_grow(long size)`: map a fresh chunk of at least `size`
  // bytes and repoint the allocator at it (the cursor/end pair then describes
  // the new chunk). Returns 1 on success and 0 when the target cannot map more
  // memory, which `oskel_alloc` reports as a null allocation. It is what keeps
  // the initial region from being a hard ceiling: a bump allocator cannot
  // reclaim, so growth abandons the exhausted chunk instead of freeing it.
  // Bare metal has no page allocator and always returns 0.
  CodeGen::Label arenaGrow;  // long oskel_arena_grow(long size)
  // `long oskel_time(void)`: whole seconds since the Unix epoch, UTC. It is the
  // wall clock the `time()` builtin reads, and the anchor `std.datetime` builds
  // civil dates on. Each prelude reaches it differently -- a raw syscall on
  // Linux, libc `time` in the hosted mode, kernel32 on Windows, the CMOS RTC on
  // bare metal -- because it is the one value the embedded runtime cannot
  // compute from memory.
  CodeGen::Label now;
  // `long oskel_read(char* buf, long len)`: read one line into `buf` (the
  // terminating newline is consumed, not stored) and return the byte count. It
  // is the input counterpart to `write` and the only prelude-owned channel the
  // `input` builtin reads through. Only the bare-metal prelude binds it -- it
  // drains the IRQ1 keyboard ring buffer, blocking with `hlt` on an empty one --
  // because the bare-metal slice is the one that gives the kernel a keyboard;
  // the other preludes leave the label unbound, and the shared runtime never
  // references it unless `input` was seeded (see `lowerToX64`).
  CodeGen::Label read;
  // `long oskel_mem_size(void)`: the machine's physical memory in bytes, or 0
  // when the target cannot see it. Every prelude binds it, each from its own
  // source -- `sysinfo(2)` on Linux, `GlobalMemoryStatusEx` on Windows (both
  // modes), `sysconf(_SC_PHYS_PAGES) * sysconf(_SC_PAGE_SIZE)` in the hosted
  // POSIX mode, the multiboot map on bare metal -- so `memSize()` answers the
  // same machine property the VM's platform layer reports.
  CodeGen::Label memSize;
  // `long oskel_monotonic(void)`: a monotonically non-decreasing nanosecond
  // counter with an arbitrary origin. `clock()` subtracts the value captured at
  // program start, so what it reports is the elapsed time and not the origin --
  // which is why every target can use its own source (CLOCK_MONOTONIC, libc
  // `clock_gettime`, `GetTickCount64`, the PIT tick counter). Unlike `now` it is
  // never a date, and unlike the hosted `clock()` it does not depend on libm.
  CodeGen::Label monotonic;
  // The file system: `long oskel_open(const char* path, long mode)` (mode 0
  // reads, 1 truncates and creates, 2 creates if needed and appends; -1 on
  // failure), `long oskel_read_fd(long fd, char* buf, long len)`, `long
  // oskel_write_fd(long fd, const char* buf, long len)` (both return the bytes
  // transferred, or a negative value) and `void oskel_close(long fd)`. The
  // runtime's `readFile`/`writeFile`/`fileExists` and the `std.fs.File`
  // primitives are written against these, so the builtins carry no syscall of
  // their own and the Windows prelude keeps the Microsoft ABI in one place. A
  // bare-metal image has no file system, so it binds none of them and the
  // lowerer rejects those builtins by name.
  CodeGen::Label open;
  CodeGen::Label readFd;
  CodeGen::Label writeFd;
  CodeGen::Label close;
  // `long oskel_seek(long fd, long offset, long origin)` and `long
  // oskel_tell(long fd)`: the streaming position of a file handle. `origin` is
  // 0 (start), 1 (current) or 2 (end), the same values `SeekOrigin` maps to.
  // Both return the resulting byte offset, or -1 on failure.
  CodeGen::Label seek;
  CodeGen::Label tell;
  // The directory and metadata half of `std.fs.dir`. `remove`, `rename`,
  // `mkdir`, `rmdir` and `chdir` return 1 on success and 0 on failure.
  // `entry` walks one directory entry by index and returns its basename length,
  // 0 at end of directory and -1 on failure; `std.fs.dir` sorts the names, so
  // the host order does not leak into the program. `stat` fills four 64-bit
  // words at `out` (size, epoch-seconds mtime, isFile, isDir) and returns 1/0.
  // `cwd` writes a NUL-terminated path and returns its length, or -1.
  CodeGen::Label removePath;
  CodeGen::Label renamePath;
  CodeGen::Label mkdirPath;
  CodeGen::Label rmdirPath;
  CodeGen::Label chdirPath;
  CodeGen::Label listEntry;
  CodeGen::Label statPath;
  CodeGen::Label cwd;
  // `long oskel_wait(const long* fds, long count, long timeoutMs)`: how many of
  // the `count` 8-byte descriptors in `fds` are readable, or -1 when the target
  // cannot wait on descriptors at all. A timeout of -1 waits without a bound and
  // 0 only polls, so one call is both the scheduler's timer (`count == 0`) and
  // its I/O park. The async prelude's drain loop is the only caller (PHASE
  // 11.2.6c); the descriptors are file handles the program opened, so the same
  // handle later grows to sockets.
  CodeGen::Label wait;
  // The OS-thread entry the hosted AOT backend needs (PHASE 15.2a). The shared
  // runtime owns the thread record and the value hand-off; these handles cross
  // the host ABI, so the POSIX prelude wraps pthreads and the Windows prelude
  // wraps `CreateThread`/kernel32. `threadCreate` takes the lowering's
  // System V entry point and its argument in rdi/rsi and returns an opaque
  // non-zero handle, or 0 when the OS refused the thread. `threadJoin` blocks
  // on that handle and returns 0 on success. `threadSleep` takes milliseconds.
  CodeGen::Label threadCreate;     // long oskel_thread_create(void* entry, void* arg)
  CodeGen::Label threadJoin;       // long oskel_thread_join(long handle)
  CodeGen::Label threadYield;      // void oskel_thread_yield(void)
  CodeGen::Label threadSleep;      // void oskel_thread_sleep(long ms)
  CodeGen::Label threadCurrentId;  // long oskel_thread_current_id(void)
  // The mutex surface (PHASE 15.2b). The runtime allocates the record and owns
  // the magic word and the id; these handles only touch the storage, which is
  // a `pthread_mutex_t` on POSIX and an `SRWLOCK` on Windows. `mutexInit`
  // prepares the storage in place, so the record needs no host allocator and
  // outlives the thread that created it (the arena is never unmapped).
  CodeGen::Label mutexInit;    // void oskel_mutex_init(void* storage)
  CodeGen::Label mutexLock;    // void oskel_mutex_lock(void* storage)
  CodeGen::Label mutexUnlock;  // void oskel_mutex_unlock(void* storage)
  // The condition-variable surface (PHASE 15.2c). A channel parks a sender on a
  // full queue and a receiver on an empty one, so it needs the wait/signal pair
  // the mutex does not have. `condInit` prepares the storage in place: a
  // `pthread_cond_t` on POSIX, a `CONDITION_VARIABLE` on Windows, which starts
  // life all zero. `condWait` releases the mutex, parks and reacquires it, so
  // the caller always reads its predicate under the lock; the runtime only ever
  // waits in a loop, so a spurious wake-up is harmless. `condBroadcast` wakes
  // every waiter, which is what a send, a receive and a close need -- a signal
  // would wake a receiver when it was a sender that could make progress.
  CodeGen::Label condInit;       // void oskel_cond_init(void* storage)
  CodeGen::Label condWait;       // void oskel_cond_wait(void* storage, void* mutex)
  CodeGen::Label condBroadcast;  // void oskel_cond_broadcast(void* storage)
  // The hosted `pcall` handler is per thread (PHASE 15.2b): `Mutex.with` calls
  // `pcall`, so two workers would otherwise share one hidden global. `tlsInit`
  // creates the host TLS key/index in the slot it is given, `tlsGet` returns
  // this thread's handler and `tlsSet` replaces it. The freestanding target
  // keeps the hidden global: it has no threads.
  CodeGen::Label tlsInit;  // void oskel_tls_init(long* keySlot)
  CodeGen::Label tlsGet;   // void* oskel_tls_get(long* keySlot)
  CodeGen::Label tlsSet;   // void oskel_tls_set(long* keySlot, void* value)
};

template <std::size_t... I>
inline RuntimeHandles makeRuntimeHandles(CodeGen& code, std::index_sequence<I...>) {
  return RuntimeHandles{(static_cast<void>(I), code.newLabel())...};
}

// Every field is a `CodeGen::Label`, so the aggregate initialiser takes one
// label per field and the count comes from the struct, not from a hand-written
// list: a positional initialiser that fell one short value-initialised the tail
// and only failed later, as "binding an unknown label" at the end of codegen.
inline RuntimeHandles newRuntimeHandles(CodeGen& code) {
  static_assert(sizeof(RuntimeHandles) % sizeof(CodeGen::Label) == 0);
  constexpr std::size_t kHandles = sizeof(RuntimeHandles) / sizeof(CodeGen::Label);
  return makeRuntimeHandles(code, std::make_index_sequence<kHandles>{});
}

// The shapes of the `entry.wait` handle (PHASE 11.2.6c). A target with `poll`
// builds the `pollfd` array in the frame and parks there; Windows waits on
// kernel handles with `WaitForMultipleObjects` and sleeps the timer; a target
// with neither reports a descriptor set as unsupported (-1) and spins on the
// monotonic handle for the timer.
void emitPollWaitHelper(CodeGen& code, CodeGen::Label label, bool viaSyscall);
void emitWindowsWaitHelper(CodeGen& code, CodeGen::Label label, bool hosted);
void emitSpinWaitHelper(CodeGen& code, CodeGen::Label label, CodeGen::Label monotonic);

// The generated binary's bump arena (PHASE 7c.1c). `_start` maps a region and
// keeps the allocator state in two registers the runtime owns:
//
//   kAotArenaCursor -- the next free address (grows upward)
//   kAotArenaEnd    -- one past the last usable byte
//
// They are callee-saved registers no helper touches, so a value survives from
// `_start` down through `main` and the chunk to the allocator without a global
// memory word (the generated image has no writable data segment). A helper
// that allocates updates the cursor in place: `r13`/`r14` are the allocator's
// state, not a preserved register, and only `oskel_alloc` and its callers read
// them. The runtime helpers use none of r12-r15, so the arena and the register
// file on the stack never collide.
//
// The pair describes the *current chunk*, not the whole lifetime: when an
// allocation no longer fits, `oskel_alloc` calls `oskel_arena_grow`, which maps
// a new region and repoints both registers at it. The exhausted chunk is
// abandoned -- a bump allocator has no free -- so a program's peak footprint is
// the sum of its chunks, but no fixed region caps how much it can allocate.
//
// The footer every chunk carries at `[kAotArenaEnd]`: its own base address and
// its mapped length. The base is the only way to recover the chunk from the end
// register, and a frame that hands the arena back (PHASE 14.1) needs it: its
// mark may lie in a chunk the frame grew out of, and rewinding the cursor there
// would pair it with a foreign end. The length is what lets `oskel_arena_grow`
// double the next chunk, so a frame that outgrows one chunk converges on a
// chunk large enough for its whole workload instead of mapping one per call.
// The footer sits at `[kAotArenaEnd]`, above the last byte the allocator can
// return, so it is never overwritten.
constexpr X64Reg kAotArenaCursor = X64Reg::R13;
constexpr X64Reg kAotArenaEnd = X64Reg::R14;

// Base of the global table (PHASE 7c.2a): a contiguous array of `AotValue`
// slots the chunk allocates from the arena once at entry. Like the arena
// cursor, it is a callee-saved register no helper touches, so the chunk and
// every frame reach the globals without a writable data segment. The runtime
// helpers use none of r12-r15, so the arena, the global table and the register
// file never collide.
constexpr X64Reg kAotGlobalBase = X64Reg::R15;

// Region `_start` maps for the arena, the offset of the first allocation (so a
// live pointer is never null, which is the allocator's failure value), and the
// smallest chunk `oskel_arena_grow` maps when the region runs out. Growth asks
// for the larger of the request and `kAotArenaChunkSize`, so one big allocation
// (an array whose block doubles past the region) is satisfied with one map
// instead of a series of them. The initial region stays small because a program
// that allocates little should not reserve more: `mmap` and `malloc` are lazy,
// but the commit charge on Windows is not.
constexpr std::int64_t kAotArenaSize = 1 << 20;       // 1 MiB
constexpr std::int64_t kAotArenaChunkSize = 1 << 20;  // 1 MiB
constexpr std::int64_t kAotArenaFirstOffset = 16;
// The footer every chunk carries at `[kAotArenaEnd]`. The base and the length
// are written by the prelude when the chunk is mapped; the rest is filled in by
// `oskel_gc_register_chunk` (PHASE 14.2) once, and by the collector:
//
//   +0   base        the chunk's first byte
//   +8   length      the mapped length
//   +16  prev        the previous chunk's footer, or 0 for the first
//   +24  limit       the last address a block may reach (the page map and the
//                    footer sit above it)
//   +32  freeTop     the highest end of any block on a free list. A rewind
//                    clamps its mark up to it: below that address the bump
//                    cursor would walk over blocks the collector already
//                    linked, so the two disciplines would hand out the same
//                    bytes twice
//   +40  top         the high-water cursor. A chunk's used region is
//                    `[base + kAotArenaFirstOffset, top)`, which is what the
//                    sweep walks: after a rewind the cursor is lower than the
//                    blocks that were already handed out
//   +48  pageMap     the page table the collector builds before marking
//   +56  state       the collector's state block, or 0 before `oskel_gc_init`
//                    has run. The allocator reads it from here rather than from
//                    the global table, because the first allocations build that
//                    table.
constexpr std::int64_t kAotArenaFooterBase = 0;
constexpr std::int64_t kAotArenaFooterLength = 8;
constexpr std::int64_t kAotArenaFooterPrev = 16;
constexpr std::int64_t kAotArenaFooterLimit = 24;
constexpr std::int64_t kAotArenaFooterFreeTop = 32;
constexpr std::int64_t kAotArenaFooterTop = 40;
constexpr std::int64_t kAotArenaFooterPageMap = 48;
constexpr std::int64_t kAotArenaFooterState = 56;
constexpr std::int64_t kAotArenaFooterSize = 64;
// What a chunk reserves past the requested size: the first-allocation offset,
// the footer and alignment slack, so a request of exactly `size` always fits
// between the cursor's start and the footer.
constexpr std::int64_t kAotArenaReserve = kAotArenaFirstOffset + kAotArenaFooterSize + 16;

// Where the line reader behind `input()` takes its bytes. A hosted image and a
// freestanding Linux image read file descriptor 0; a freestanding Windows image
// has no CRT descriptor and asks kernel32 for the standard input handle.
enum class StdinSource { FileDescriptor, WindowsHandle };

// Binds `read`: one line into `buf`, at most `len` bytes, without the newline,
// and -1 at the end of the input. `readFd` is the prelude's `read`/`ReadFile`
// thunk, so the helper is the same code on every target. The caller emits it
// only when the program mentions `input()`, which keeps every other image byte
// for byte.
void emitLineReader(CodeGen& code, CodeGen::Label read, CodeGen::Label readFd, StdinSource source);

// Appends `oskel_write`, `oskel_exit` and `_start` to `code`, binding the
// handles. `programEntry` must be bound at the program's entry; `_start` calls
// it with (argc, argv) and hands its return value to `oskel_exit`. Returns the
// offset of `_start`, which the caller passes to `buildStaticElf` as the entry
// point.
std::uint64_t emitFreestandingRuntime(CodeGen& code, const RuntimeHandles& handles,
                                      CodeGen::Label programEntry);

// Windows x86-64 entry prelude (PHASE 7e). Same contract as
// `emitFreestandingRuntime` -- it binds the same handles and returns the
// offset of the entry point -- but it reaches the system through the Windows
// API instead of Linux syscalls: `oskel_write` marshals to
// `GetStdHandle`+`WriteFile`, `oskel_exit` to `ExitProcess` and
// `oskel_init_arena` to `VirtualAlloc`, all imported from kernel32.dll and
// called with the Microsoft x64 ABI (rcx/rdx/r8/r9 + 32 bytes of shadow space).
// The embedded runtime itself is unchanged: the ABI boundary lives only here.
//
// The entry point has no argc/argv (the loader calls it directly), so the
// program entry is invoked with no arguments -- the lowering's `main` ignores
// them anyway -- and its return value becomes the process exit code.
std::uint64_t emitWindowsRuntime(CodeGen& code, const RuntimeHandles& handles,
                                 CodeGen::Label programEntry);

// Hosted entry prelude (PHASE 7f.4). It provides no `_start`: the C runtime
// does, and it calls the `main` symbol this prelude exports (the lowering's
// program entry, whose shape -- no arguments, an `int` result -- is already a
// valid `main`). The handles reach the system through libc -- `write`, `exit`
// and `malloc` (the initial arena and every growth chunk) -- instead of a raw
// syscall, so the object it belongs to must be linked against the host C
// library. That link is the whole point of the hosted mode: it is what lets an
// `extern "C"` symbol resolve.
//
// Returns the offset of the exported `main`, which the caller may record as the
// program entry; the object's real entry point is the linker's `_start`.
// `exportMain` is false for a library (PHASE 10.5): the object then defines no
// `main`, so a C program can link it without a duplicate symbol, and
// `programEntry` is left unbound.
std::uint64_t emitHostedRuntime(CodeGen& code, const RuntimeHandles& handles,
                                CodeGen::Label programEntry, bool macos, bool exportMain = true);

// Windows hosted entry prelude. Same contract as `emitHostedRuntime` -- it
// exports the program entry as the C `main` and returns its offset -- but the
// host C library is reached with the Microsoft x64 ABI (rcx/rdx/r8/r9 plus 32
// bytes of shadow space) and the UCRT's underscore-prefixed file functions.
// `_write`/`_read`/`_open`/`_close` carry the file system, `malloc` the arena,
// `exit` the process, `time` the wall clock and `GetTickCount64` the monotonic
// counter (the CRT has no `clock_gettime`). The embedded runtime itself keeps
// the lowering's System V convention; only these thunks cross the ABI.
std::uint64_t emitWindowsHostedRuntime(CodeGen& code, const RuntimeHandles& handles,
                                       CodeGen::Label programEntry, bool exportMain = true,
                                       bool sockets = false);
