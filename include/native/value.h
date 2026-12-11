#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

// Boxed value of the freestanding AOT runtime (PHASE 7c.1).
//
// The development engine stores a `Value` as a reference-counted, 16-byte
// tagged union that can own heap objects and take part in a cycle collector
// (see `value.h`). None of that can live in a generated binary: there is no
// libc, no `malloc` and no unwinder, and the runtime is a region, not a heap
// (see `native/arena.h`). The AOT runtime therefore has its *own* value type
// that shares the *semantics* of `ops.h` -- what `+` does, what is truthy, how
// two values compare -- but not one line of code with the hosted one.
//
// `AotValue` is two 64-bit words: a tag and a payload. Sixteen bytes is not an
// accident -- it is the smallest size the System V AMD64 ABI passes and returns
// in two registers (rdi:rsi as arguments, rax:rdx as a result), so a register
// file of `AotValue`s costs exactly two loads or stores per value and every
// runtime helper takes and returns a value without touching memory. The layout
// is fixed here, next to the tags, because it is nearly impossible to change
// once machine code depends on it (DEVELOPMENT.md points at LuaJIT's NaN-boxing for
// the same reason).

// Value tags. The names and the ordering mirror the hosted `VType` where a
// kind exists in both worlds, so the two engines agree on what a value *is*.
// `Float` and `Double` carry the IEEE-754 binary64 bit pattern of the value in
// their payload; a `Float` stores a double that holds exactly a binary32 value
// (the hosted engine widens binary32 to binary64 the same way), so rounding it
// back to binary32 is lossless. `Str`'s payload is the address of an
// `AotString` (see below): a string is a pointer, not a value, so `AotValue`
// stays 16 bytes.
enum class AotTag : std::uint64_t {
  Nil = 0,
  Bool = 1,
  Int = 2,
  Float = 3,   // payload is the IEEE-754 binary64 bit pattern of a binary32 value
  Double = 4,  // payload is the IEEE-754 binary64 bit pattern
  Str = 5,     // payload is the address of an `AotString`
  Func = 6,    // payload is the address of an `AotClosure`
  Array = 7,   // payload is the address of an `AotArray`
  Map = 8,     // payload is the address of an `AotMap`
  Range = 9,   // payload is the address of an `AotRange`
  Error = 10,  // payload is the address of an `AotError`
  Ptr = 11,    // payload is the address of an `AotPtr`
  // A global slot nobody has assigned yet. It is distinct from `Nil` because
  // `nil` is a value a program can assign (`var g = nil`), so a cleared slot
  // cannot use `Nil` to mean "unset" without making the two indistinguishable.
  // `oskel_init_globals` seeds every slot with this tag and `GETGLOBAL` fails
  // on it with the hosted engine's "undefined variable '<name>'" (exit 70).
  Unset = 12,
  // A method body stored in a shared class method table (DEVELOPMENT.md PHASE
  // 6.8). It is a `Func` value in every respect except that its receiver is not
  // captured: a `bound_call` hands it the receiver as one trailing argument.
  // The tag never reaches the program -- a shared table is only ever read by
  // the fused `obj.name(...)` call -- but it is a distinct tag so `bound_call`
  // can tell the two apart without aligning code addresses.
  Unbound = 13,
};

// On-image layout of a string: an 8-byte length followed by the bytes. The
// bytes are not NUL-terminated -- a Oskel string can hold an embedded NUL -- so
// every string helper carries the length explicitly, exactly like `std::string`
// and unlike C. A `Str` payload points at the length word, so a helper reads
// the length from `[ptr]` and the first byte from `[ptr + 8]`.
//
// The layout is fixed here for the same reason as `AotValue`: once machine
// code walks strings with `movzx`, the offsets are part of the ABI.
struct AotString {
  std::uint64_t length;
  // The bytes follow immediately; this struct only names the header.
};

constexpr std::size_t kAotStringHeaderSize = sizeof(std::uint64_t);

// On-image layout of a closure (PHASE 7c.2c.1): the code address of the
// function's entry, the number of arguments it expects, then the captured
// cells. A `Func` value's payload points at `code`. From 7c.2c.2 a proto with
// upvalues captures its defining frame's cells: `upvalueCount` says how many
// pointers follow the header, each pointing at a 16-byte `AotValue` cell
// shared with the defining frame (so a write through the closure is visible
// to the frame and to every other closure that captured the same cell).
//
// A bytecode function's machine-code entry follows the *lowering's own*
// convention, not the C ABI: `AotValue entry(AotValue* args, long argc,
// AotClosure* self)`. `args` points at the caller's argument window (the
// caller's R[a+1 .. a+argc]); the callee copies the arguments into its own
// register file, so the caller's window is never aliased. `self` is the
// closure being entered, so `GETUPVAL`/`SETUPVAL` and a nested `CLOSURE` read
// the captured cells through it. This differs from a runtime helper (which
// takes two `AotValue`s in rdi:rsi/rdx:rcx) on purpose: a function has a
// variable argument count, which does not fit the two-register value ABI.
//
// `display` points at a static `AotString` holding the text `repr`/`str` render
// for the value (`"<fn add>"`, `"<native fn array.map>"`, ...), or 0 when the
// closure was built by a path that has no name to show; a null `display` falls
// back to the literal `<fn>`. The text lives in the image, so the closure
// carries one word, never a copy, and the render is a plain append of it.
struct AotClosure {
  std::uint64_t code;          // address of the function's machine code
  std::uint64_t arity;         // number of declared parameters
  std::uint64_t upvalueCount;  // number of captured cells that follow
  std::uint64_t display;       // address of a static `AotString`, or 0
  // The captured cells (pointers to 16-byte `AotValue` slots) follow.
};

constexpr std::size_t kAotClosureHeaderSize = 4 * sizeof(std::uint64_t);
constexpr std::size_t kAotClosureDisplayOffset = 3 * sizeof(std::uint64_t);

// On-image layout of an array (PHASE 7c.3): a live length, a capacity and the
// address of the items block (an array of 16-byte `AotValue`s). The arena never
// frees, so growth allocates a fresh, larger block and copies the items; the
// old block is abandoned. An `Array` payload points at the header, so a helper
// reads the length from `[ptr]` and the first item from `[items]`.
struct AotArray {
  std::uint64_t length;
  std::uint64_t capacity;
  std::uint64_t items;  // address of the items block
};

constexpr std::size_t kAotArrayHeaderSize = 3 * sizeof(std::uint64_t);

// On-image layout of a map (PHASE 7c.3): an insertion-ordered array of entries
// with string keys, matching the hosted `Map` (which keeps insertion order too),
// plus a lazy open-addressing hash index over the entry array. The index is
// built on the first lookup of a map with at least eight entries, so small maps
// keep the cheap linear scan and the insertion order stays the iteration order.
// Each entry is a 24-byte record: the key's `AotString` address, then the
// 16-byte value. `hashCapacity` is zero until the index exists; `hashTable`
// points at `hashCapacity` signed 64-bit entry indices (-1 means empty).
struct AotMap {
  std::uint64_t length;
  std::uint64_t capacity;
  std::uint64_t entries;      // address of the entries block
  std::uint64_t hashCapacity; // slots in the index, a power of two, or 0
  std::uint64_t hashTable;    // address of the index slots
  // Class identity (PHASE 12): the class-name `AotString` address, or 0 for a
  // plain map, and the method table (a map from method name to closure), or 0.
  // Methods live outside `entries`, so iteration, `len` and printing see
  // fields only.
  std::uint64_t className;
  std::uint64_t methods;
};

constexpr std::size_t kAotMapHeaderSize = sizeof(AotMap);
constexpr std::size_t kAotMapClassNameOffset = offsetof(AotMap, className);
constexpr std::size_t kAotMapMethodsOffset = offsetof(AotMap, methods);

// On-image layout of a range (PHASE 7c.4c): two int64 bounds and an inclusive
// flag. A `Range` payload points at the header. `for-in` walks from `start`
// towards `end` (ascending when `start <= end`), inclusive or exclusive.
struct AotRange {
  std::int64_t start;
  std::int64_t end;
  std::uint64_t inclusive;
};

constexpr std::size_t kAotRangeHeaderSize = 3 * sizeof(std::uint64_t);

// On-image layout of an error value (PHASE 7c.5c): the address of the message
// `AotString` and the integer code (0 by default). An `Error` payload points at
// the header. The layout mirrors the hosted `ErrorObj` (a message and a code),
// so `err.message`, `err.code`, `type(err) == "error"` and the rendering agree
// with the development engine. The message is a pointer, so `AotValue` stays
// 16 bytes; the code sits right after it.
struct AotError {
  std::uint64_t message;  // address of an `AotString`
  std::int64_t code;
};

constexpr std::size_t kAotErrorHeaderSize = 2 * sizeof(std::uint64_t);

// On-image layout of a pointer handle (PHASE 7g.2): the kind of handle, the
// address of the bytes it owns, how many bytes those are, and a released flag.
// A `Ptr` payload points at the header. The layout mirrors the hosted `PtrObj`
// so the pointer builtins agree with the development engine: `cstring` owns the
// text plus a terminating NUL, `buffer` owns `length` zero-initialised bytes,
// and a `void *` owns nothing -- it is only the opaque token in `data`. `free`
// sets `released`, so a use afterwards is a reported error rather than a read
// of freed bytes; the arena never reclaims, exactly like the hosted handle.
enum class AotPtrKind : std::uint64_t {
  Void = 0,     // `ptr`: opaque, not dereferenceable
  CString = 1,  // `cstring`: `length` bytes, the last one the NUL
  Buffer = 2,   // owned, writable byte buffer
};

struct AotPtr {
  std::uint64_t kind;      // an `AotPtrKind`
  std::uint64_t data;      // the bytes (Void: the opaque integer token)
  std::uint64_t length;    // bytes owned (a cstring counts its NUL)
  std::uint64_t released;  // 1 once `free` ran
};

constexpr std::size_t kAotPtrHeaderSize = 4 * sizeof(std::uint64_t);

// On-image layout of a string builder (PHASE 7c.4b.2): a growable byte buffer in
// the arena, used to render a collection or function to an `AotString` for
// string interpolation (`"${[1, 2]}"`). `length` is the bytes used, `capacity`
// the bytes allocated and `data` the address of the block. Growth allocates a
// fresh, larger block and copies the bytes; the arena never frees, so the old
// block is abandoned. The builder is a helper's private state, never a `Value`.
struct AotStringBuilder {
  std::uint64_t length;
  std::uint64_t capacity;
  std::uint64_t data;  // address of the bytes block
};

constexpr std::size_t kAotSbHeaderSize = 3 * sizeof(std::uint64_t);

struct AotValue {
  std::uint64_t tag;
  std::uint64_t payload;
};

// --- The layout as offsets -------------------------------------------------
//
// Every offset and size machine code addresses is derived here, from the
// structs above, so a backend never writes the number itself: the x86-64
// runtime (`native/runtime.cpp`), the x86-64 lowering (`native/lower.cpp`), the
// arm64 lowering (`native/arm64_lower.cpp`) and the WebAssembly backend
// (`native/wasm.cpp`) all read these. A backend that spelled `24` or `40` by
// hand is how the WebAssembly map header silently grew a different shape from
// the x86-64 one (five words instead of seven) while both called themselves
// "shared with native/value.h".
//
// The static_asserts at the end pin the numbers. They are an ABI: a deliberate
// layout change updates them in one place and every backend follows; an
// accidental one fails to compile in every translation unit that includes this
// header, which is both engines and their unit tests.
constexpr std::size_t kAotValueSize = sizeof(AotValue);
constexpr std::size_t kAotValueTagOffset = offsetof(AotValue, tag);
constexpr std::size_t kAotValuePayloadOffset = offsetof(AotValue, payload);

constexpr std::size_t kAotStringLengthOffset = offsetof(AotString, length);
constexpr std::size_t kAotStringDataOffset = kAotStringHeaderSize;

constexpr std::size_t kAotClosureCodeOffset = offsetof(AotClosure, code);
constexpr std::size_t kAotClosureArityOffset = offsetof(AotClosure, arity);
constexpr std::size_t kAotClosureUpvalueCountOffset = offsetof(AotClosure, upvalueCount);

constexpr std::size_t kAotArrayLengthOffset = offsetof(AotArray, length);
constexpr std::size_t kAotArrayCapacityOffset = offsetof(AotArray, capacity);
constexpr std::size_t kAotArrayItemsOffset = offsetof(AotArray, items);

constexpr std::size_t kAotMapLengthOffset = offsetof(AotMap, length);
constexpr std::size_t kAotMapCapacityOffset = offsetof(AotMap, capacity);
constexpr std::size_t kAotMapEntriesOffset = offsetof(AotMap, entries);
constexpr std::size_t kAotMapHashCapacityOffset = offsetof(AotMap, hashCapacity);
constexpr std::size_t kAotMapHashTableOffset = offsetof(AotMap, hashTable);

// An entry is the key's `AotString` address followed by the 16-byte value.
constexpr std::size_t kAotMapEntryKeyOffset = 0;
constexpr std::size_t kAotMapEntryValueOffset = sizeof(std::uint64_t);
constexpr std::size_t kAotMapEntrySize = kAotMapEntryValueOffset + sizeof(AotValue);

constexpr std::size_t kAotRangeStartOffset = offsetof(AotRange, start);
constexpr std::size_t kAotRangeEndOffset = offsetof(AotRange, end);
constexpr std::size_t kAotRangeInclusiveOffset = offsetof(AotRange, inclusive);

constexpr std::size_t kAotErrorMessageOffset = offsetof(AotError, message);
constexpr std::size_t kAotErrorCodeOffset = offsetof(AotError, code);

constexpr std::size_t kAotPtrKindOffset = offsetof(AotPtr, kind);
constexpr std::size_t kAotPtrDataOffset = offsetof(AotPtr, data);
constexpr std::size_t kAotPtrLengthOffset = offsetof(AotPtr, length);
constexpr std::size_t kAotPtrReleasedOffset = offsetof(AotPtr, released);

constexpr std::size_t kAotSbLengthOffset = offsetof(AotStringBuilder, length);
constexpr std::size_t kAotSbCapacityOffset = offsetof(AotStringBuilder, capacity);
constexpr std::size_t kAotSbDataOffset = offsetof(AotStringBuilder, data);

static_assert(sizeof(AotValue) == 16,
              "AotValue must be 16 bytes to be passed and returned in two registers");
static_assert(std::is_trivially_copyable<AotValue>::value,
              "AotValue crosses the ABI boundary and must stay trivially copyable");
static_assert(alignof(AotValue) == 8, "AotValue is two naturally aligned 64-bit words");

static_assert(kAotValueSize == 16 && kAotValueTagOffset == 0 && kAotValuePayloadOffset == 8,
              "a value is a 64-bit tag followed by a 64-bit payload");
static_assert(kAotStringHeaderSize == 8 && kAotStringLengthOffset == 0 && kAotStringDataOffset == 8,
              "a string is an 8-byte length followed by the bytes");
static_assert(kAotClosureHeaderSize == 32 && kAotClosureCodeOffset == 0 &&
                  kAotClosureArityOffset == 8 && kAotClosureUpvalueCountOffset == 16 &&
                  kAotClosureDisplayOffset == 24,
              "a closure is code, arity, upvalue count and display, then the cells");
static_assert(kAotArrayHeaderSize == 24 && kAotArrayLengthOffset == 0 &&
                  kAotArrayCapacityOffset == 8 && kAotArrayItemsOffset == 16,
              "an array header is length, capacity and items");
static_assert(kAotMapHeaderSize == 56 && kAotMapLengthOffset == 0 && kAotMapCapacityOffset == 8 &&
                  kAotMapEntriesOffset == 16 && kAotMapHashCapacityOffset == 24 &&
                  kAotMapHashTableOffset == 32 && kAotMapClassNameOffset == 40 &&
                  kAotMapMethodsOffset == 48,
              "a map header is length, capacity, entries, the hash index, class name and "
              "methods -- one shape for every backend");
static_assert(kAotMapEntrySize == 24 && kAotMapEntryKeyOffset == 0 && kAotMapEntryValueOffset == 8,
              "a map entry is an 8-byte key pointer followed by the value");
static_assert(kAotRangeHeaderSize == 24 && kAotRangeStartOffset == 0 && kAotRangeEndOffset == 8 &&
                  kAotRangeInclusiveOffset == 16,
              "a range is start, end and the inclusive flag");
static_assert(kAotErrorHeaderSize == 16 && kAotErrorMessageOffset == 0 && kAotErrorCodeOffset == 8,
              "an error is the message address and the code");
static_assert(kAotPtrHeaderSize == 32 && kAotPtrKindOffset == 0 && kAotPtrDataOffset == 8 &&
                  kAotPtrLengthOffset == 16 && kAotPtrReleasedOffset == 24,
              "a pointer handle is kind, data, length and the released flag");
static_assert(kAotSbHeaderSize == 24 && kAotSbLengthOffset == 0 && kAotSbCapacityOffset == 8 &&
                  kAotSbDataOffset == 16,
              "a string builder is length, capacity and the bytes block");

// Builders used by the tests and by the runtime prelude. They are `constexpr`
// so a caller can name a constant value without a constructor call.
constexpr AotValue aotNil() { return AotValue{static_cast<std::uint64_t>(AotTag::Nil), 0}; }
constexpr AotValue aotBool(bool value) {
  return AotValue{static_cast<std::uint64_t>(AotTag::Bool), value ? 1u : 0u};
}
constexpr AotValue aotInt(std::int64_t value) {
  return AotValue{static_cast<std::uint64_t>(AotTag::Int), static_cast<std::uint64_t>(value)};
}

// The payload of a float/double is the IEEE-754 bit pattern, not the numeric
// value: a runtime helper moves it into an xmm register with `movq` and never
// reinterprets it through an integer ALU, so a signalling NaN or a negative
// zero survives the round trip unchanged. `memcpy` is the portable way to
// reinterpret the bits and is a no-op at `-O2`.
inline std::uint64_t doubleBits(double value) {
  std::uint64_t bits = 0;
  std::memcpy(&bits, &value, sizeof bits);
  return bits;
}
inline AotValue aotDouble(double value) {
  return AotValue{static_cast<std::uint64_t>(AotTag::Double), doubleBits(value)};
}
inline AotValue aotFloat(double value) {
  return AotValue{static_cast<std::uint64_t>(AotTag::Float), doubleBits(value)};
}
