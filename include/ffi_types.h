#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <vector>

#include "frontend/ast.h"

// The FFI type vocabulary, classified for the System V AMD64 ABI (PHASE 6.6).
//
// This header is deliberately free of any runtime dependency: the compiler uses
// it to validate an `extern "C"` signature and reject one the marshalling
// cannot honour, and the runtime uses the same tables to build the call. That
// keeps a single source of truth while respecting the toolchain boundary
// (DEVELOPMENT.md §2: `src/frontend/compiler.*` must not pull in the VM or the interpreter).
//
// The ABI passes every integer and pointer in a general-purpose register and
// every floating-point value in an SSE register, so a declaration only needs
// to distinguish those two register classes; `float` and `double` share the
// SSE class but need distinct C++ types to marshal the value.
namespace ffi {

// The register class a declared parameter maps to.
enum class ParamClass {
  Int,       // integer, bool or an unannotated/`any` parameter (GPR)
  Pointer,   // `ptr`/`cstring` (GPR, but marshalled from a handle)
  Float,     // C `float` (SSE)
  Double,    // C `double` (SSE)
  Callback,  // `fn(...): R` (GPR, the trampoline address of a Oskel function)
};

// The class of a declared return type. `Void` produces no value; `Ptr` and
// `CString` produce a Oskel pointer handle; `Struct` produces a map rebuilt from
// the returned registers.
enum class ReturnClass {
  Void,
  Bool,
  Int,
  Float,
  Double,
  Ptr,
  CString,
  Struct,
};

// Largest number of *eightbytes* a signature may pass. A scalar argument or
// return value is one eightbyte; a `struct` counts one per 8 bytes it spans (so
// a 16-byte struct is two). The bound is not an ABI limit: the AOT backend keeps
// the first six integer/pointer eightbytes in the System V argument registers
// and spills the rest to the outgoing stack area, while all eight SSE registers
// stay available. It is the compile-time instantiation budget of the
// development engine's typed `dispatch` (one type sequence per combination of
// `int64_t`/`double`/`float`, so 3^N), which is why it is a constant and not a
// runtime count. Eight covers `SDL_ReadSurfacePixel` (seven) with headroom while
// keeping the template at a few thousand instantiations.
constexpr std::size_t kMaxExternArgs = 8;

// Callback stubs are pooled: one executable page holds this many fixed slots.
// A slot is large enough for the largest generated closure stub, and the page
// is made writable only while a slot is filled, then executable again.
constexpr std::size_t kCallbackStubSlotSize = 512;
constexpr std::size_t kCallbackStubsPerPage = 4096 / kCallbackStubSlotSize;

// Whether a `struct` may cross the C boundary by value. System V passes a
// struct of up to 16 bytes in registers as up to two eightbytes; Microsoft x64
// passes a 1/2/4/8-byte aggregate in one integer register and every other size
// by reference, with a hidden `sret` return pointer. Both are lowered, so the
// declaration is available on every x86-64 host. Scalars stay portable: the
// call goes through a typed function pointer, so the host compiler applies the
// platform ABI.
//
// A macro, not only a `constexpr`, because the tests select which cases to
// compile with `#if` (the preprocessor does not evaluate `constexpr`).
#ifndef OSKEL_FFI_STRUCT_BY_VALUE
#if defined(__x86_64__) || defined(_M_X64)
#define OSKEL_FFI_STRUCT_BY_VALUE 1
#else
#define OSKEL_FFI_STRUCT_BY_VALUE 0
#endif
#endif

constexpr bool kStructByValueSupported = OSKEL_FFI_STRUCT_BY_VALUE != 0;

// Whether an `extern "C"` declaration may be variadic (`fn printf(fmt: cstring,
// ...): int`). The development engine lowers the tail with its own descriptor
// stub on x86-64 (System V and Microsoft x64), so the declaration is available
// wherever that backend runs. A macro, not only a `constexpr`, for the same
// `#if` reason as `OSKEL_FFI_STRUCT_BY_VALUE`.
#ifndef OSKEL_FFI_VARIADIC
#if defined(__x86_64__) || defined(_M_X64)
#define OSKEL_FFI_VARIADIC 1
#else
#define OSKEL_FFI_VARIADIC 0
#endif
#endif

constexpr bool kCVariadicSupported = OSKEL_FFI_VARIADIC != 0;

// Whether a struct larger than 16 bytes (System V class MEMORY) may cross the
// boundary. The register thunks express a struct only as up to two eightbytes,
// so a MEMORY struct — passed on the stack, and returned through a hidden
// `sret` pointer — goes through the descriptor stub instead. Microsoft x64 has
// no class MEMORY, but its own by-reference rule uses the same stub, so the
// declaration is available on every x86-64 host.
#ifndef OSKEL_FFI_MEMORY_STRUCTS
#if defined(__x86_64__) || defined(_M_X64)
#define OSKEL_FFI_MEMORY_STRUCTS 1
#else
#define OSKEL_FFI_MEMORY_STRUCTS 0
#endif
#endif

constexpr bool kMemoryStructsSupported = OSKEL_FFI_MEMORY_STRUCTS != 0;

// Whether a `fn(...): R` callback may cross the boundary. The development
// engine builds a closure stub that re-enters the VM, and the hosted backend
// emits a matching body; both follow the host ABI, so the declaration is
// available on every x86-64 host (System V and Microsoft x64). The arm64
// development engine still rejects it.
#ifndef OSKEL_FFI_CALLBACKS
#if defined(__x86_64__) || defined(_M_X64)
#define OSKEL_FFI_CALLBACKS 1
#else
#define OSKEL_FFI_CALLBACKS 0
#endif
#endif

constexpr bool kCallbacksSupported = OSKEL_FFI_CALLBACKS != 0;

// The optional ABI capabilities of a build, bundled so a caller can ask the
// same validation twice: once for this build, and once with every capability
// on. A rejection by the first and an acceptance by the second means the
// *vocabulary* can express the shape but this build cannot marshal it, which is
// the difference between skipping a declaration and writing it commented out
// (`bindgen` draws exactly that line). The defaults are this build's.
struct AbiCapabilities {
  bool structByValue = kStructByValueSupported;
  bool memoryStructs = kMemoryStructsSupported;
  bool variadic = kCVariadicSupported;
  bool callbacks = kCallbacksSupported;
};

// Every optional capability on: what the full x86-64 surface accepts.
inline constexpr AbiCapabilities kFullAbiCapabilities{true, true, true, true};

// What the AOT backend marshals, independent of how the development engine was
// built. The backend emits its own thunks (`native/runtime.cpp`), so it never
// needs a host FFI library: a class-MEMORY struct travels in the outgoing stack
// area and comes back through an `sret` pointer, and a register-class struct
// goes through the eightbyte buffers. Its thunks follow the target's C ABI:
// System V on Linux and macOS, Microsoft x64 on Windows (scalar/pointer
// classes, a C variadic, a by-value struct and a callback).
//
// A C variadic is lowered too (PHASE 7f.5, 7f.10): the thunk walks the tail at
// run time, promotes each value by its tag, continues the target's register
// allocation after the fixed prefix (independent GPR/SSE counters on System V,
// argument positions on Win64, including the integer duplicate of a floating
// value), spills the overflow to the outgoing stack area and sets `%al` to the
// vector-register count. The declaration is accepted for the AOT destination
// because the backend does not need the development engine's trampolines.
//
// The compiler validates `extern "C"` against the *destination*: `oskel build`
// asks with these capabilities, so a shape the backend can emit is not rejected
// because the development engine happens to run on a different host. The
// interpreter asks with `AbiCapabilities{}`, the build's own.
inline constexpr AbiCapabilities kAotAbiCapabilities{/*structByValue=*/true,
                                                     /*memoryStructs=*/true,
                                                     /*variadic=*/true,
                                                     /*callbacks=*/true};

// The ABI a generated module is meant for. `bindgen` asks with the destination,
// not with the host it happens to run on, so a module generated on Linux for
// Windows does not emit a shape Windows cannot marshal. `Build` keeps the
// host's capabilities, which is the default and the only answer when the
// destination is not known.
enum class FfiAbi { Build, SysVX86_64, Win64, Aapcs64, Wasm };

inline constexpr AbiCapabilities capabilitiesForAbi(FfiAbi abi) {
  switch (abi) {
    case FfiAbi::Build:
      return AbiCapabilities{};
    case FfiAbi::SysVX86_64:
      return kFullAbiCapabilities;
    case FfiAbi::Win64:
      // Scalars, pointers, a C variadic, a by-value struct (1/2/4/8 bytes in
      // one GPR, every other size through a caller-owned copy and an `sret`
      // return) and a callback (PHASE 7f.14).
      return AbiCapabilities{/*structByValue=*/true, /*memoryStructs=*/true,
                             /*variadic=*/true, /*callbacks=*/true};
    case FfiAbi::Aapcs64:
    case FfiAbi::Wasm:
      return AbiCapabilities{/*structByValue=*/false, /*memoryStructs=*/false,
                             /*variadic=*/false, /*callbacks=*/false};
  }
  return AbiCapabilities{};
}

// One field of a struct crossing the C boundary. `type` is an FFI scalar type
// name (the same vocabulary as a parameter annotation) or the name of a struct
// field. A nested struct carries its resolved shape in `fields`; the name in
// `type` stays for diagnostics and for the Oskel declaration the compiler emits.
struct FfiField {
  std::string name;
  std::string type;
  std::vector<FfiField> fields;  // non-empty when the field is a struct
};

// The C memory layout of a small struct, computed from its field declarations.
// The compiler builds one to validate an `extern "C"` signature and the runtime
// builds the same to marshal the value, so a single function is the source of
// truth for both (the compiler never carries ABI logic of its own).
struct StructLayout {
  std::vector<FfiField> fields;
  std::vector<std::size_t> offsets;  // byte offset of each field
  std::vector<std::size_t> sizes;    // byte size of each field
  std::vector<ParamClass> classes;   // register class of each field
  // One entry per field; `fields` is empty for a scalar and the child layout
  // otherwise. The child offsets are relative to the parent field's offset.
  std::vector<StructLayout> nested;
  std::size_t size = 0;              // total size, padded to `alignment`
  std::size_t alignment = 1;
  // System V classification: at most two eightbytes, each `'I'` (INTEGER, a
  // general-purpose register) or `'S'` (SSE, an xmm register). A struct whose
  // size exceeds 16 bytes is class MEMORY: `isMemory` is set, the eightbytes are
  // not classified, and the whole buffer crosses the boundary through the
  // descriptor stub.
  bool isMemory = false;
  char eightbyte[2] = {'I', 'I'};
  int eightbyteCount = 0;
};

// A parameter or return type as written in an `extern "C"` declaration: either
// a scalar (the FFI vocabulary) or a struct (its resolved fields). The compiler
// produces it from the AST, the runtime consumes it, and the AOT backend
// (PHASE 7) will read the same shape off the proto.
struct TypeSpec {
  std::string scalarType;  // scalar spelling when `isStruct` is false ("" = int)
  bool isStruct = false;
  std::vector<FfiField> fields;  // struct shape when `isStruct` is true
  // Callback (PHASE 6.6): a C function pointer. `isCallback` marks it; the
  // signature is stored as scalar type names plus the resolved shape of any
  // struct parameter (PHASE 7f.13). A callback parameter cannot itself be a
  // callback; a struct parameter is one level of scalar fields. A callback
  // crosses the ABI as one GPR (the trampoline address).
  bool isCallback = false;
  std::vector<std::string> callbackParams;
  // The resolved form of each `callbackParams` entry. A callback parameter may
  // be a scalar or a struct by value (PHASE 7f.13); the names stay for
  // diagnostics and the canonical spelling, while these carry the fields the
  // marshalling needs. Parallel to `callbackParams` when non-empty.
  std::vector<TypeSpec> callbackParamSpecs;
  std::string callbackReturn;  // "void" for a callback that returns nothing
  // A callback may return a struct (PHASE 6.6): `callbackReturnsStruct` marks
  // it and `callbackReturnFields` carries the resolved shape, exactly as a
  // struct parameter carries `fields`. A struct field is a scalar (a nested
  // struct is rejected by `buildStructLayout`), so one level suffices.
  bool callbackReturnsStruct = false;
  std::vector<FfiField> callbackReturnFields;
};

// A Oskel `string` and a `cstring` are both a NUL-terminated `const char *` at
// the C boundary, so a declaration may spell a parameter either way. A `string`
// argument is a valid `const char *` (it is NUL-terminated and stays alive for
// the whole call), and `cstring` remains the spelling for a returned pointer,
// which the runtime wraps as an owned handle. `string` is not a valid *return*
// type: a C function returns a `cstring` (see `classifyReturn`).
inline bool isFfiCStringTypeName(const std::string& typeName) {
  return typeName == "cstring" || typeName == "string";
}

// Byte size, alignment and register class of a scalar field type. Returns false
// for a type that cannot be a C struct member (a nested struct, a map, ...).
inline bool scalarFieldLayout(const std::string& typeName, std::size_t& size,
                              std::size_t& alignment, ParamClass& cls) {
  if (typeName.empty() || typeName == "any" || typeName == "int" || typeName == "int32" ||
      typeName == "uint" || typeName == "uint32") {
    size = 4; alignment = 4; cls = ParamClass::Int; return true;
  }
  if (typeName == "int8" || typeName == "uint8" || typeName == "bool") {
    size = 1; alignment = 1; cls = ParamClass::Int; return true;
  }
  if (typeName == "int16" || typeName == "uint16") {
    size = 2; alignment = 2; cls = ParamClass::Int; return true;
  }
  if (typeName == "int64" || typeName == "uint64" || typeName == "size_t") {
    size = 8; alignment = 8; cls = ParamClass::Int; return true;
  }
  if (typeName == "ptr" || isFfiCStringTypeName(typeName)) {
    size = 8; alignment = 8; cls = ParamClass::Pointer; return true;
  }
  if (typeName == "float") { size = 4; alignment = 4; cls = ParamClass::Float; return true; }
  if (typeName == "double") { size = 8; alignment = 8; cls = ParamClass::Double; return true; }
  return false;
}

// Marks every eightbyte of a laid-out struct that contains an integer or
// pointer leaf. `base` shifts the layout into its parent's byte range. A nested
// struct contributes its leaves, not its whole span: a struct of `{ int, double }`
// is IS, and an outer field wrapping it keeps that split.
inline void markIntegerEightbytes(const StructLayout& layout, std::size_t base,
                                  bool anyInteger[2]) {
  for (std::size_t k = 0; k < layout.fields.size(); ++k) {
    const std::size_t fieldBase = base + layout.offsets[k];
    if (!layout.nested[k].fields.empty()) {
      markIntegerEightbytes(layout.nested[k], fieldBase, anyInteger);
      continue;
    }
    if (layout.classes[k] == ParamClass::Float || layout.classes[k] == ParamClass::Double) {
      continue;
    }
    for (std::size_t b = fieldBase; b < fieldBase + layout.sizes[k]; ++b) {
      anyInteger[b / 8] = true;
    }
  }
}

// Computes the C layout of a struct from its fields, following the natural
// alignment of each member. A field whose `fields` is non-empty is a nested
// struct and is laid out recursively; its alignment and size come from the
// child, and its leaves participate in the parent's eightbyte classification.
// On failure it fills `reason` and returns false: an unsupported field type, a
// cycle, an empty struct, or nesting deeper than the marshalling can stage. A
// struct larger than 16 bytes succeeds with `out.isMemory` set (System V class
// MEMORY); the caller decides whether the target can express it.
inline bool buildStructLayout(const std::vector<FfiField>& fields, StructLayout& out,
                              std::string& reason, int depth = 0) {
  out = StructLayout{};
  out.fields = fields;
  if (depth > 32) {
    reason = "a struct nested more than 32 levels deep cannot cross the C boundary";
    return false;
  }
  std::size_t offset = 0;
  std::size_t maxAlignment = 1;
  for (const FfiField& field : fields) {
    std::size_t size = 0;
    std::size_t alignment = 1;
    ParamClass cls = ParamClass::Int;
    StructLayout child;
    if (!field.fields.empty()) {
      if (!buildStructLayout(field.fields, child, reason, depth + 1)) return false;
      size = child.size;
      alignment = child.alignment;
    } else if (!scalarFieldLayout(field.type, size, alignment, cls)) {
      reason = "field '" + field.name + "' has type '" +
               (field.type.empty() ? "unannotated" : field.type) +
               "', which cannot cross the C boundary";
      return false;
    }
    offset = (offset + alignment - 1) / alignment * alignment;
    out.offsets.push_back(offset);
    out.sizes.push_back(size);
    out.classes.push_back(cls);
    out.nested.push_back(std::move(child));
    offset += size;
    if (alignment > maxAlignment) maxAlignment = alignment;
  }
  if (offset == 0) {
    reason = "an empty struct cannot cross the C boundary";
    return false;
  }
  const std::size_t total = (offset + maxAlignment - 1) / maxAlignment * maxAlignment;
  out.size = total;
  out.alignment = maxAlignment;
  if (total > 16) {
    // Class MEMORY: passed on the stack and returned through a hidden pointer.
    // The eightbyte classification below does not apply, so stop here; the
    // caller decides whether the target can express it (see `validateTypeSpec`).
    out.isMemory = true;
    out.eightbyteCount = 0;
    return true;
  }
  out.eightbyteCount = static_cast<int>((total + 7) / 8);
  // An eightbyte is SSE only when every leaf touching it is floating point;
  // an integer/pointer leaf anywhere in it makes the whole eightbyte INTEGER.
  bool anyInteger[2] = {false, false};
  markIntegerEightbytes(out, 0, anyInteger);
  for (int i = 0; i < out.eightbyteCount; ++i) out.eightbyte[i] = anyInteger[i] ? 'I' : 'S';
  return true;
}

// Maps a declared Oskel parameter type to its FFI class. An empty name or `any`
// is treated as C's implicit `int` (the GPR class). Returns false when the type
// cannot cross the C boundary.
inline bool classifyParam(const std::string& typeName, ParamClass& out) {
  if (typeName.empty() || typeName == "any" || typeName == "bool" ||
      isIntegerTypeName(typeName)) {
    out = ParamClass::Int;
    return true;
  }
  if (typeName == "ptr" || isFfiCStringTypeName(typeName)) {
    out = ParamClass::Pointer;
    return true;
  }
  if (typeName == "float") {
    out = ParamClass::Float;
    return true;
  }
  if (typeName == "double") {
    out = ParamClass::Double;
    return true;
  }
  return false;
}

// Maps a declared return type to its FFI class. An empty name is C's implicit
// `int`. Returns false when the type cannot be produced by a C function.
inline bool classifyReturn(const std::string& typeName, ReturnClass& out) {
  if (typeName.empty() || typeName == "any" || isIntegerTypeName(typeName)) {
    out = ReturnClass::Int;
    return true;
  }
  if (typeName == "void") {
    out = ReturnClass::Void;
    return true;
  }
  if (typeName == "bool") {
    out = ReturnClass::Bool;
    return true;
  }
  if (typeName == "float") {
    out = ReturnClass::Float;
    return true;
  }
  if (typeName == "double") {
    out = ReturnClass::Double;
    return true;
  }
  if (typeName == "ptr") {
    out = ReturnClass::Ptr;
    return true;
  }
  if (typeName == "cstring") {
    out = ReturnClass::CString;
    return true;
  }
  return false;
}

// Human-readable reason a type is not marshallable, for a diagnostic. The
// caller prefixes it with the symbol it belongs to.
inline std::string unsupportedTypeMessage(const std::string& typeName, bool isReturn) {
  std::string shown = typeName.empty() ? "unannotated" : "'" + typeName + "'";
  return (isReturn ? "return type " : "parameter type ") + shown +
         " cannot cross the C boundary";
}

// The register shape of a small struct: at most two eightbytes, each INTEGER
// (`I`, a general-purpose register) or SSE (`S`, an xmm register). `None` is a
// scalar, not a struct. The runtime dispatches on this to pick the fixed POD
// type it passes to, or reads the result from, the C function.
enum class StructShape { None, I1, S1, II, SS, IS, SI };

inline StructShape structShapeOf(const StructLayout& layout) {
  if (layout.eightbyteCount == 1) {
    return layout.eightbyte[0] == 'I' ? StructShape::I1 : StructShape::S1;
  }
  const char first = layout.eightbyte[0];
  const char second = layout.eightbyte[1];
  if (first == 'I') return second == 'I' ? StructShape::II : StructShape::IS;
  return second == 'I' ? StructShape::SI : StructShape::SS;
}

// The Microsoft x64 rule for a by-value struct: a 1, 2, 4 or 8-byte aggregate
// travels in one integer register as if it were an integer of that width;
// every other size (16 bytes included) travels by reference to a caller-owned
// copy, and a return of that size goes through a hidden `sret` pointer. This is
// the Win64 counterpart of `structShapeOf` and `StructLayout::isMemory`.
inline bool win64StructInRegister(const StructLayout& layout) {
  return layout.size == 1 || layout.size == 2 || layout.size == 4 ||
         layout.size == 8;
}

// Checks one resolved parameter/return spec against what the marshalling can
// honour. Returns an empty string when the type is fine, or a message naming
// the problem. A scalar goes through `classifyParam`/`classifyReturn`; a struct
// must have a layout `buildStructLayout` accepts.
//
// `caps` is the ABI this check is asked about. The default is this build; pass
// `kFullAbiCapabilities` to ask whether the vocabulary can express the shape at
// all, ignoring what this particular build can marshal.
inline std::string validateTypeSpec(const TypeSpec& spec, bool isReturn,
                                    const AbiCapabilities& caps = AbiCapabilities{}) {
  if (spec.isCallback) {
    // A callback is a C function pointer. It crosses the ABI as one GPR, so it
    // is only meaningful as a parameter: a C function that *returns* a
    // function pointer is not part of the surface this phase supports.
    if (isReturn) {
      return "a callback cannot be a return type";
    }
    if (!caps.callbacks) {
      return "a callback cannot cross the C boundary on this target: it needs the x86-64 FFI "
             "trampoline, which this build does not have";
    }
    auto checkCallbackParam = [&](const TypeSpec& param, const std::string& name) -> std::string {
      if (param.isCallback) {
        return "callback parameter type '" + (name.empty() ? "unannotated" : name) +
               "' cannot be a callback";
      }
      if (param.isStruct) {
        StructLayout layout;
        std::string reason;
        if (!buildStructLayout(param.fields, layout, reason)) return reason;
        if (layout.isMemory) {
          if (!caps.memoryStructs) {
            return "a callback parameter struct of " + std::to_string(layout.size) +
                   " bytes is class MEMORY (> 16 bytes: passed on the stack), which this build "
                   "does not support: it needs the x86-64 FFI trampoline, which this build does "
                   "not have";
          }
        } else if (!caps.structByValue) {
          return "a callback cannot take a struct by value on this target: the marshalling "
                 "does not implement the host x86-64 ABI";
        }
        return "";
      }
      ParamClass ignored;
      if (!classifyParam(param.scalarType, ignored)) {
        return "callback parameter type '" + (name.empty() ? "unannotated" : name) +
               "' cannot cross the C boundary";
      }
      return "";
    };
    const std::size_t callbackParamCount =
        std::max(spec.callbackParams.size(), spec.callbackParamSpecs.size());
    for (std::size_t i = 0; i < callbackParamCount; ++i) {
      const std::string name =
          i < spec.callbackParams.size() ? spec.callbackParams[i] : std::string();
      TypeSpec scalar;
      const TypeSpec* param = nullptr;
      if (i < spec.callbackParamSpecs.size()) {
        param = &spec.callbackParamSpecs[i];
      } else {
        scalar.scalarType = name;
        param = &scalar;
      }
      const std::string problem = checkCallbackParam(*param, name);
      if (!problem.empty()) return problem;
    }
    if (spec.callbackReturnsStruct) {
      StructLayout layout;
      std::string reason;
      if (!buildStructLayout(spec.callbackReturnFields, layout, reason)) return reason;
      if (layout.isMemory) {
        if (!caps.memoryStructs) {
          return "a callback returning a struct of " + std::to_string(layout.size) +
                 " bytes is class MEMORY (> 16 bytes: passed on the stack, returned through a "
                 "hidden pointer), which this build does not support: it needs the x86-64 FFI "
                 "trampoline, which this build does not have";
        }
      } else if (!caps.structByValue) {
        return "a callback cannot return a struct by value on this target: the marshalling "
               "does not implement the host x86-64 ABI";
      }
      return "";
    }
    if (!spec.callbackReturn.empty() && spec.callbackReturn != "void") {
      ReturnClass ignored;
      if (!classifyReturn(spec.callbackReturn, ignored)) {
        return "callback return type '" + spec.callbackReturn + "' cannot cross the C boundary";
      }
    }
    return "";
  }
  if (!spec.isStruct) {
    if (isReturn) {
      ReturnClass ignored;
      if (!classifyReturn(spec.scalarType, ignored)) {
        return unsupportedTypeMessage(spec.scalarType, true);
      }
    } else {
      ParamClass ignored;
      if (!classifyParam(spec.scalarType, ignored)) {
        return unsupportedTypeMessage(spec.scalarType, false);
      }
    }
    return "";
  }
  StructLayout layout;
  std::string reason;
  if (!buildStructLayout(spec.fields, layout, reason)) return reason;
  if (layout.isMemory) {
    // A struct larger than 16 bytes is class MEMORY (passed on the stack,
    // returned through a hidden `sret` pointer). The descriptor stub expresses
    // that; the register thunks cannot.
    if (!caps.memoryStructs) {
      return "a struct of " + std::to_string(layout.size) +
             " bytes is class MEMORY (> 16 bytes: passed on the stack, returned through a hidden "
             "pointer), which this build does not support: it needs the System V AMD64 x86-64 FFI "
             "trampoline, which this build does not have";
    }
    return "";
  }
  if (!caps.structByValue) {
    return "a struct cannot cross the C boundary by value on this target: the register "
           "marshalling implements the System V AMD64 ABI only (the Microsoft x64 ABI passes "
           "a struct larger than 8 bytes through a hidden pointer)";
  }
  return "";
}

// A canonical, comparable spelling of one resolved type spec. Two declarations
// of the same C symbol must resolve to the same spec; this string is the key
// that makes the comparison exact (a scalar by name, a struct by its ordered
// field names and types, a callback by its signature). It is deliberately a
// pure function of the spec: no ABI detail leaks in, so the compiler can detect
// a conflict without knowing the target.
inline std::string canonicalTypeSpec(const TypeSpec& spec) {
  if (spec.isCallback) {
    std::string out = "fn(";
    const std::size_t count = std::max(spec.callbackParams.size(), spec.callbackParamSpecs.size());
    for (std::size_t i = 0; i < count; ++i) {
      if (i != 0) out += ",";
      if (i < spec.callbackParamSpecs.size()) {
        out += canonicalTypeSpec(spec.callbackParamSpecs[i]);
      } else {
        out += spec.callbackParams[i].empty() ? "int" : spec.callbackParams[i];
      }
    }
    out += "):";
    if (spec.callbackReturnsStruct) {
      out += "struct{";
      for (std::size_t i = 0; i < spec.callbackReturnFields.size(); ++i) {
        if (i != 0) out += ",";
        out += spec.callbackReturnFields[i].name;
        out += ":";
        out += spec.callbackReturnFields[i].type.empty() ? "int" : spec.callbackReturnFields[i].type;
      }
      out += "}";
    } else {
      out += spec.callbackReturn.empty() ? "void" : spec.callbackReturn;
    }
    return out;
  }
  if (spec.isStruct) {
    std::string out = "struct{";
    for (std::size_t i = 0; i < spec.fields.size(); ++i) {
      if (i != 0) out += ",";
      out += spec.fields[i].name;
      out += ":";
      out += spec.fields[i].type.empty() ? "int" : spec.fields[i].type;
    }
    out += "}";
    return out;
  }
  return spec.scalarType.empty() ? "int" : spec.scalarType;
}

// The canonical spelling of a whole signature, parameters then return. Two
// `extern "C"` declarations of one symbol agree exactly when these strings are
// equal; the compiler rejects a mismatch instead of letting one silently win.
// The trailing `...` of a C variadic is part of the signature: `printf(a: int)`
// and `printf(a: int, ...)` are different declarations.
inline std::string canonicalSignature(const std::vector<TypeSpec>& params,
                                      const TypeSpec& returnType, bool variadic = false) {
  std::string out = "(";
  for (std::size_t i = 0; i < params.size(); ++i) {
    if (i != 0) out += ",";
    out += canonicalTypeSpec(params[i]);
  }
  if (variadic) out += params.empty() ? "..." : ",...";
  out += ")->";
  out += canonicalTypeSpec(returnType);
  return out;
}

// Checks one `extern "C"` signature against what the marshalling can honour.
// Returns an empty string when the signature is fine, or a message naming the
// first problem. The compiler calls this so an unsupported declaration fails
// at compile time with a clear error instead of at the first call.
//
// `variadic` is true for a C variadic (`fn printf(fmt: cstring, ...): int`).
// Such a declaration goes through the descriptor stub (the register thunks
// cannot express a variable argument list), so it needs `caps.variadic` and is
// not bound by the register budget below; its return must be a scalar. A struct
// in the fixed prefix is allowed and classified exactly as it is in a fixed
// signature, because both marshallers walk the prefix through their ordinary
// path and only the tail is special; a callback there stays refused, because a
// generated function pointer in the prefix would have to outlive the tail walk.
//
// `caps` is the ABI this check is asked about; the default is this build. Pass
// `kFullAbiCapabilities` to ask whether the vocabulary can express the
// signature at all.
inline std::string validateSignature(const std::vector<TypeSpec>& params,
                                     const TypeSpec& returnType, bool variadic = false,
                                     const AbiCapabilities& caps = AbiCapabilities{}) {
  // The bound is on flattened eightbytes, not parameters: a struct contributes
  // one per 8 bytes it spans. The AOT backend keeps the first six GPR
  // eightbytes in registers and spills the rest to the outgoing stack area; a
  // register-class aggregate that does not fit wholly in the remaining
  // registers is passed wholly on the stack, per the System V rule. All eight
  // SSE registers remain available, so an SSE eightbyte never spills at this
  // bound. A variadic call goes through the descriptor stub, which reproduces
  // the stack layout, so the bound does not apply to it.
  std::size_t eightbytes = 0;
  for (const TypeSpec& spec : params) {
    if (spec.isStruct) {
      StructLayout layout;
      std::string reason;
      if (!buildStructLayout(spec.fields, layout, reason)) return reason;
      // A MEMORY struct travels on the stack, not in a register, so it does not
      // consume the register budget the bound below enforces.
      if (!layout.isMemory) eightbytes += static_cast<std::size_t>(layout.eightbyteCount);
    } else {
      eightbytes += 1;
    }
    std::string problem = validateTypeSpec(spec, /*isReturn=*/false, caps);
    if (!problem.empty()) return problem;
  }
  if (variadic) {
    if (!caps.variadic) {
      return "a variadic 'extern \"C\"' declaration needs a marshalling that builds the variable "
             "argument list per call, on the x86-64 ABI, which this destination does not have";
    }
    for (const TypeSpec& spec : params) {
      if (spec.isCallback) {
        return "a variadic 'extern \"C\"' function takes only scalar parameters before the '...'";
      }
    }
    if (returnType.isStruct) {
      return "a variadic 'extern \"C\"' function must return a scalar";
    }
    return validateTypeSpec(returnType, /*isReturn=*/true, caps);
  }
  if (eightbytes > kMaxExternArgs) {
    return "an 'extern' function may pass at most " + std::to_string(kMaxExternArgs) +
           " register-sized values (a struct counts one per 8 bytes)";
  }
  return validateTypeSpec(returnType, /*isReturn=*/true, caps);
}

// A C prototype spelled as text, which is what `cfn()` takes at run time
// (`"double(double,double)"`) instead of an `extern "C"` declaration the
// compiler can read. It resolves to the same `TypeSpec` vector a declaration
// produces, so a dynamically bound function is validated and marshalled by
// exactly the code a static one is: `parseSignature` builds the shape and the
// caller hands it to `validateSignature` before the address is bound.
//
// The grammar is the scalar vocabulary and nothing else:
//
//   signature := [type] '(' [params] ')'
//   params    := type (',' type)* [',' '...'] | '...' | 'void'
//
// A signature with no return type (`"(int)"`) returns nothing, which is the
// convenient spelling for a C `void` function. `"int(void)"` is C's "no
// parameters". A struct or a callback needs a declaration the compiler can
// resolve, so it is rejected here with a message that says so: there is no
// layout to build from a bare name.
struct DynamicSignature {
  std::vector<TypeSpec> params;
  TypeSpec returnType;
  bool variadic = false;
};

inline std::string trimSignatureSpace(const std::string& text) {
  std::size_t first = 0;
  while (first < text.size() && std::isspace(static_cast<unsigned char>(text[first]))) ++first;
  std::size_t last = text.size();
  while (last > first && std::isspace(static_cast<unsigned char>(text[last - 1]))) --last;
  return text.substr(first, last - first);
}

// Parses `text` into `out`. Returns false and fills `error` (a phrase that
// follows "the signature is not valid: ") when the text is malformed or names a
// type the FFI scalar vocabulary does not have. The signature is *not* checked
// against the build's ABI here; `validateSignature` does that, so a caller can
// report a shape the target cannot marshal separately from a typo.
inline bool parseSignature(const std::string& text, DynamicSignature& out, std::string& error) {
  out = DynamicSignature{};
  error.clear();
  const std::string signature = trimSignatureSpace(text);
  if (signature.empty()) {
    error = "the signature is empty";
    return false;
  }
  const std::size_t open = signature.find('(');
  if (open == std::string::npos) {
    error = "a C prototype looks like \"double(double,double)\"; there is no '(' in '" + signature +
            "'";
    return false;
  }
  if (signature.back() != ')') {
    error = "'" + signature + "' does not end with ')'";
    return false;
  }
  if (signature.find('(', open + 1) != std::string::npos ||
      signature.find(')', open) != signature.size() - 1) {
    error =
        "a nested '(' or ')' is not part of a dynamic signature; a callback needs an "
        "extern \"C\" declaration";
    return false;
  }

  auto scalarSpec = [](const std::string& name) {
    TypeSpec spec;
    spec.scalarType = name;
    return spec;
  };
  auto checkName = [&](const std::string& name, bool isReturn, const std::string& what) {
    ParamClass paramClass = ParamClass::Int;
    ReturnClass returnClass = ReturnClass::Int;
    const bool known =
        isReturn ? classifyReturn(name, returnClass) : classifyParam(name, paramClass);
    if (known) return true;
    error = what + " '" + name +
            "' is not an FFI scalar (int, int8/16/32/64, uint, uint8/16/32/64, size_t, bool, "
            "float, double, ptr, cstring, string); a struct or callback needs an extern \"C\" "
            "declaration";
    return false;
  };

  // No return type before the '(' means the function returns nothing.
  const std::string returnName = trimSignatureSpace(signature.substr(0, open));
  if (returnName.empty()) {
    out.returnType = scalarSpec("void");
  } else {
    if (!checkName(returnName, /*isReturn=*/true, "return type")) return false;
    out.returnType = scalarSpec(returnName);
  }

  const std::string body = signature.substr(open + 1, signature.size() - open - 2);
  const std::string params = trimSignatureSpace(body);
  if (params.empty()) return true;
  // C's `f(void)` is a function that takes no arguments.
  if (params == "void") return true;

  std::size_t start = 0;
  std::size_t index = 0;
  for (;;) {
    const std::size_t comma = params.find(',', start);
    const std::string token = trimSignatureSpace(
        params.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
    ++index;
    if (token.empty()) {
      error = "parameter " + std::to_string(index) + " is empty";
      return false;
    }
    if (token == "...") {
      if (comma != std::string::npos) {
        error = "'...' must be the last parameter";
        return false;
      }
      out.variadic = true;
      return true;
    }
    if (!checkName(token, /*isReturn=*/false, "parameter type")) return false;
    out.params.push_back(scalarSpec(token));
    if (comma == std::string::npos) return true;
    start = comma + 1;
  }
}

}  // namespace ffi
