#include "runtime/builtins.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "core/util.h"
#include "ffi_marshal.h"
#include "native/messages.h"
#include "native/methods.h"
#include "runtime/runtime.h"
#include "unicode_case.h"
#include "unicode_space.h"

using Args = std::vector<Value>&;
namespace messages = native::messages;

namespace {

template <typename T>
void trackNativeCapture(const Value& fn, const Ref<T>& capture) {
  fn.func().capturedGcNodes.push_back(pinGcNode(capture));
}

const char* hostArchName() {
#if defined(__x86_64__) || defined(_M_X64)
  return "x86_64";
#elif defined(__aarch64__) || defined(__arm64__) || defined(_M_ARM64)
  return "aarch64";
#else
  return "unknown";
#endif
}

// ------------------------------------------------------------ arg checking

[[noreturn]] void arityError(Runtime& in, const std::string& fn, size_t expected, Args args) {
  in.fail(fn + messages::kExpectsFragment + std::to_string(expected) + messages::kArgumentFragment +
          (expected == 1 ? "" : "s") + ", got " + std::to_string(args.size()));
}

void need(Runtime& in, const std::string& fn, Args args, size_t expected) {
  if (args.size() != expected) arityError(in, fn, expected, args);
}

void needBetween(Runtime& in, const std::string& fn, Args args, size_t least, size_t most) {
  if (args.size() < least || args.size() > most) {
    in.fail(fn + messages::kExpectsBetweenFragment + std::to_string(least) + " and " +
            std::to_string(most) + " arguments, got " + std::to_string(args.size()));
  }
}

int64_t wantInt(Runtime& in, const std::string& fn, const Value& value,
                const std::string& what = "argument") {
  if (!value.isInt()) {
    in.fail(fn + "() expects an integer " + what + ", got '" + value.typeName() + "'");
  }
  return value.asInt();
}

double wantNumber(Runtime& in, const std::string& fn, const Value& value,
                  const std::string& what = "argument") {
  if (!value.isNumber()) {
    in.fail(fn + "() expects a number " + what + ", got '" + value.typeName() + "'");
  }
  return value.number();
}

std::string wantString(Runtime& in, const std::string& fn, const Value& value,
                       const std::string& what = "argument") {
  if (!value.isStr()) {
    in.fail(fn + "() expects a string " + what + ", got '" + value.typeName() + "'");
  }
  return value.asStr();
}

// A filesystem path is handed to the OS as a NUL-terminated C string, so a
// string with an embedded NUL would silently truncate: `readFile("a\0b")` would
// open `a`. Reject it instead of operating on a different path than the one the
// program wrote.
std::string wantPath(Runtime& in, const std::string& fn, const Value& value,
                     const std::string& what = "path") {
  std::string path = wantString(in, fn, value, what);
  if (path.find('\0') != std::string::npos) {
    in.fail(fn + "() " + what + " must not contain a NUL byte");
  }
  return path;
}

// A raw address handle (`ptr`): what `dlopen`/`dlsym` return and `cfn`
// consumes. A `cstring` or `buffer` handle is a different kind, so it is
// rejected instead of being read as an address.
int64_t wantAddress(Runtime& in, const std::string& fn, const Value& value) {
  if (!value.isPtr()) {
    in.fail(fn + "() expects a pointer handle, got '" + value.typeName() + "'");
  }
  const PtrObj& pointer = value.ptr();
  if (pointer.kind != PtrKind::Void) {
    in.fail(fn + "() expects a 'ptr' handle, got a '" + value.typeName() + "' handle");
  }
  if (pointer.released) {
    in.fail(fn + "() used a released pointer handle");
  }
  return pointer.address;
}

// A file handle is an opaque `ptr` (PtrKind::Void) whose token is the host
// descriptor. `fsClose` marks it released, so a read/write/seek after close is
// a clear runtime error rather than a use-after-close on the host.
PtrObj& wantFileHandle(Runtime& in, const std::string& fn, const Value& value) {
  if (!value.isPtr()) {
    in.fail(fn + "() expects a file handle, got '" + value.typeName() + "'");
  }
  PtrObj& pointer = value.ptr();
  if (pointer.kind != PtrKind::Void) {
    in.fail(fn + "() expects a file handle, got '" + value.typeName() + "'");
  }
  if (pointer.released) {
    in.fail(fn + "() used a closed file handle");
  }
  return pointer;
}

struct DirectoryNames {
  std::vector<std::string> names;
};

void collectDirectoryName(void* user, const char* name, bool /*isDirectory*/) {
  static_cast<DirectoryNames*>(user)->names.emplace_back(name);
}

// Parses the text of `int(string)` using the same bases the language spells for
// literals (see docs/language.md section 2.3): an explicit `0x`/`0b`/`0o`
// prefix, otherwise decimal. `strtoll`'s base-0 mode would read a bare leading
// zero as octal (`int("010")` -> 8) and reject the `0o` prefix Oskel actually
// uses, so the base is chosen here instead.
int64_t parseIntText(Runtime& in, const std::string& original, const std::string& text) {
  if (text.empty()) in.fail(messages::kCannotConvertAnEmptyStringToInt);
  std::string sign;
  size_t start = 0;
  if (text[0] == '+' || text[0] == '-') {
    sign = text.substr(0, 1);
    start = 1;
  }
  std::string body = text.substr(start);
  int base = 10;
  if (body.size() >= 2 && body[0] == '0') {
    switch (body[1]) {
      case 'x': case 'X': base = 16; body = body.substr(2); break;
      case 'b': case 'B': base = 2; body = body.substr(2); break;
      case 'o': case 'O': base = 8; body = body.substr(2); break;
      default: break;
    }
  }
  const std::string parse = sign + body;
  errno = 0;
  char* end = nullptr;
  long long result = std::strtoll(parse.c_str(), &end, base);
  if (errno == ERANGE || end == parse.c_str() || *end != '\0') {
    in.fail(messages::kCannotConvert + original + "' to int");
  }
  return static_cast<int64_t>(result);
}

// Parses the text of a `float(string)`/`double(string)` conversion. `strtod`
// accepts `inf`/`nan` and also overflows silently (`1e400` becomes `inf`), so
// after parsing we only keep a non-finite result when the text spells it out;
// a silent overflow is a clean error. The accepted spellings are `inf`,
// `infinity` and `nan`, case-insensitive, with an optional sign.
double parseFloatText(Runtime& in, const std::string& original, const std::string& text,
                      const std::string& target) {
  if (text.empty()) in.fail("cannot convert an empty string to " + target);
  errno = 0;
  char* end = nullptr;
  double result = std::strtod(text.c_str(), &end);
  if (end == text.c_str() || *end != '\0') {
    in.fail(messages::kCannotConvert + original + "' to " + target);
  }
  if (std::isinf(result) || std::isnan(result)) {
    std::string lower;
    lower.reserve(text.size());
    for (char c : text) {
      lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    if (!lower.empty() && (lower[0] == '+' || lower[0] == '-')) lower.erase(0, 1);
    if (lower != "inf" && lower != "infinity" && lower != "nan") {
      in.fail(messages::kCannotConvert + original + "' to " + target +
              messages::kUseInfInfOrNanFragment);
    }
  }
  return result;
}

// Extracts a live pointer argument, rejecting a released handle so a
// use-after-free is a clear error instead of undefined behaviour.
PtrObj& wantPtr(Runtime& in, const std::string& fn, const Value& value,
                const std::string& what = "argument") {
  if (!value.isPtr()) {
    in.fail(fn + "() expects a pointer " + what + ", got '" + value.typeName() + "'");
  }
  PtrObj& pointer = value.ptr();
  if (pointer.released) in.fail(fn + "() used a pointer after it was freed");
  return pointer;
}

Value invoke(Runtime& in, const Value& fn, std::vector<Value> args,
             const std::string& who = "callback") {
  if (!fn.isFunc()) {
    in.fail(who + " must be a function, got '" + fn.typeName() + "'");
  }
  return in.call(fn, std::move(args), in.currentLine, in.currentCol);
}

int64_t clampIndex(int64_t index, int64_t length) {
  if (index < 0) index += length;
  if (index < 0) return 0;
  if (index > length) return length;
  return index;
}

// Decode the UTF-8 code point that starts at `index` and report the number of
// bytes it uses through `length`. A truncated sequence is decoded as far as it
// goes, matching the permissive handling used elsewhere.
uint32_t decodeCodePointAt(const std::string& text, size_t index, size_t& length) {
  unsigned char b0 = static_cast<unsigned char>(text[index]);
  auto byteAt = [&](size_t k) {
    return index + k < text.size() ? static_cast<unsigned char>(text[index + k])
                                   : static_cast<unsigned char>(0);
  };
  if (b0 < 0x80) {
    length = 1;
    return b0;
  }
  if ((b0 & 0xE0) == 0xC0) {
    length = 2;
    return ((b0 & 0x1F) << 6) | (byteAt(1) & 0x3F);
  }
  if ((b0 & 0xF0) == 0xE0) {
    length = 3;
    return ((b0 & 0x0F) << 12) | ((byteAt(1) & 0x3F) << 6) | (byteAt(2) & 0x3F);
  }
  if ((b0 & 0xF8) == 0xF0) {
    length = 4;
    return ((b0 & 0x07) << 18) | ((byteAt(1) & 0x3F) << 12) | ((byteAt(2) & 0x3F) << 6) |
           (byteAt(3) & 0x3F);
  }
  length = 1;
  return b0;
}

uint32_t decodeFirstCodePoint(const std::string& ch) {
  size_t length = 0;
  return decodeCodePointAt(ch, 0, length);
}

// True when the code point starting at `index` is Unicode whitespace; `length`
// receives the byte length of the sequence either way.
bool isUnicodeSpaceAt(const std::string& text, size_t index, size_t& length) {
  return isUnicodeSpace(decodeCodePointAt(text, index, length));
}

// Byte index of the first byte of the code point that ends at `end`
// (exclusive). Continuation bytes are skipped backwards, so a multibyte
// character is removed whole.
size_t previousCodePointStart(const std::string& text, size_t end) {
  size_t start = end - 1;
  while (start > 0 && (static_cast<unsigned char>(text[start]) & 0xC0) == 0x80) --start;
  return start;
}

// `trim*` over Unicode White_Space rather than the ASCII set `std::isspace`
// covers. `side` selects which end to strip: -1 start, +1 end, 0 both.
std::string trimUnicode(const std::string& text, int side) {
  size_t begin = 0;
  size_t end = text.size();
  if (side <= 0) {
    size_t length = 0;
    while (begin < end && isUnicodeSpaceAt(text, begin, length)) begin += length;
  }
  if (side >= 0) {
    while (end > begin) {
      size_t start = previousCodePointStart(text, end);
      size_t length = 0;
      if (!isUnicodeSpaceAt(text, start, length)) break;
      end = start;
    }
  }
  return text.substr(begin, end - begin);
}

void sortItems(Runtime& in, std::vector<Value>& items, const Value* comparator,
               const std::string& who) {
  int line = in.currentLine;
  int col = in.currentCol;
  if (comparator != nullptr) {
    std::stable_sort(items.begin(), items.end(), [&](const Value& a, const Value& b) {
      Value result = in.call(*comparator, {a, b}, line, col);
      if (!result.isBool()) in.fail(who + " comparator must return a bool");
      return result.asBool();
    });
  } else {
    std::stable_sort(items.begin(), items.end(), [&](const Value& a, const Value& b) {
      return in.lessThan(a, b, line, col);
    });
  }
}


// --------------------------------------------------------------- array methods

bool bindArray(Runtime&, const ArrayPtr& strongArray, const std::string& name, Value& out) {
  // The vocabulary is `native/methods.h`, the same table the compiler checks a
  // member against and the backends emit from: a name it does not carry must
  // not bind here either, or the VM would accept a member the compiler rejects.
  if (!native::methods::has(native::methods::Owner::Array, name)) return false;
  // Bound methods own their receiver, so a method called on a temporary
  // (`[1, 2].concat(...)`) keeps it alive for the whole call. The only cycle
  // this creates is a method stored inside its own receiver (`a.f = a.push`).
  ArrayPtr array = strongArray;

  if (name == "push") {
    out = makeNative("array.push", [array](Runtime&, Args args) -> Value {
      ArrayPtr self = array;
      for (auto& arg : args) self->items.push_back(arg);
      return Value(self);
    });
    trackNativeCapture(out, array);
    return true;
  }
  if (name == "pop") {
    out = makeNative("array.pop", [array](Runtime& in, Args args) -> Value {
      ArrayPtr self = array;
      need(in, "pop", args, 0);
      if (self->items.empty()) return Value();
      Value value = std::move(self->items.back());
      self->items.pop_back();
      return value;
    });
    trackNativeCapture(out, array);
    return true;
  }
  if (name == "shift") {
    out = makeNative("array.shift", [array](Runtime& in, Args args) -> Value {
      ArrayPtr self = array;
      need(in, "shift", args, 0);
      if (self->items.empty()) return Value();
      Value value = std::move(self->items.front());
      self->items.erase(self->items.begin());
      return value;
    });
    trackNativeCapture(out, array);
    return true;
  }
  if (name == "unshift") {
    out = makeNative("array.unshift", [array](Runtime& in, Args args) -> Value {
      ArrayPtr self = array;
      need(in, "unshift", args, 1);
      self->items.insert(self->items.begin(), args[0]);
      return Value(self);
    });
    trackNativeCapture(out, array);
    return true;
  }
  if (name == "insert") {
    out = makeNative("array.insert", [array](Runtime& in, Args args) -> Value {
      ArrayPtr self = array;
      need(in, "insert", args, 2);
      int64_t index = wantInt(in, "insert", args[0], "index");
      int64_t length = static_cast<int64_t>(self->items.size());
      if (index < 0) index += length;
      if (index < 0 || index > length) {
        in.fail(messages::kInsertIndexOutOfRangeLengthFragment + std::to_string(length) + ")");
      }
      self->items.insert(self->items.begin() + index, args[1]);
      return Value(self);
    });
    trackNativeCapture(out, array);
    return true;
  }
  if (name == "removeAt") {
    out = makeNative("array.removeAt", [array](Runtime& in, Args args) -> Value {
      ArrayPtr self = array;
      need(in, "removeAt", args, 1);
      int64_t index = wantInt(in, "removeAt", args[0], "index");
      int64_t length = static_cast<int64_t>(self->items.size());
      if (index < 0) index += length;
      if (index < 0 || index >= length) {
        in.fail(messages::kRemoveAtIndexOutOfRangeLengthFragment + std::to_string(length) + ")");
      }
      Value value = std::move(self->items[static_cast<size_t>(index)]);
      self->items.erase(self->items.begin() + index);
      return value;
    });
    trackNativeCapture(out, array);
    return true;
  }
  if (name == "slice") {
    out = makeNative("array.slice", [array](Runtime& in, Args args) -> Value {
      ArrayPtr self = array;
      needBetween(in, "slice", args, 0, 2);
      int64_t length = static_cast<int64_t>(self->items.size());
      int64_t start = args.size() > 0 ? wantInt(in, "slice", args[0], "start") : 0;
      int64_t end = args.size() > 1 ? wantInt(in, "slice", args[1], "end") : length;
      start = clampIndex(start, length);
      end = clampIndex(end, length);
      if (end < start) end = start;
      std::vector<Value> items;
      for (int64_t i = start; i < end; ++i) items.push_back(self->items[static_cast<size_t>(i)]);
      return Value(makeArray(std::move(items)));
    });
    trackNativeCapture(out, array);
    return true;
  }
  if (name == "concat") {
    out = makeNative("array.concat", [array](Runtime& in, Args args) -> Value {
      ArrayPtr self = array;
      need(in, "concat", args, 1);
      if (!args[0].isArray()) in.fail(messages::kConcatExpectsAnArray);
      std::vector<Value> items = self->items;
      items.insert(items.end(), args[0].arr().items.begin(), args[0].arr().items.end());
      return Value(makeArray(std::move(items)));
    });
    trackNativeCapture(out, array);
    return true;
  }
  if (name == "join") {
    out = makeNative("array.join", [array](Runtime& in, Args args) -> Value {
      ArrayPtr self = array;
      needBetween(in, "join", args, 0, 1);
      std::string separator = args.empty() ? "" : args[0].toString();
      std::string result;
      for (size_t i = 0; i < self->items.size(); ++i) {
        if (i) result += separator;
        result += self->items[i].toString();
      }
      return Value(std::move(result));
    });
    trackNativeCapture(out, array);
    return true;
  }
  if (name == "sort") {
    out = makeNative("array.sort", [array](Runtime& in, Args args) -> Value {
      ArrayPtr self = array;
      needBetween(in, "sort", args, 0, 1);
      // Sort a copy and commit only on success: `std::stable_sort` permutes the
      // range in place, so a comparator that throws (a runtime error, a stack
      // overflow) would otherwise leave the array partially sorted. Sorting a
      // copy gives the strong guarantee: the array is either fully sorted or
      // unchanged.
      std::vector<Value> items = self->items;
      sortItems(in, items, args.empty() ? nullptr : &args[0], "sort");
      self->items = std::move(items);
      return Value(self);
    });
    trackNativeCapture(out, array);
    return true;
  }
  if (name == "sorted") {
    out = makeNative("array.sorted", [array](Runtime& in, Args args) -> Value {
      ArrayPtr self = array;
      needBetween(in, "sorted", args, 0, 1);
      std::vector<Value> items = self->items;
      sortItems(in, items, args.empty() ? nullptr : &args[0], "sorted");
      return Value(makeArray(std::move(items)));
    });
    trackNativeCapture(out, array);
    return true;
  }
  if (name == "reversed") {
    out = makeNative("array.reversed", [array](Runtime& in, Args args) -> Value {
      ArrayPtr self = array;
      need(in, "reversed", args, 0);
      std::vector<Value> items = self->items;
      std::reverse(items.begin(), items.end());
      return Value(makeArray(std::move(items)));
    });
    trackNativeCapture(out, array);
    return true;
  }
  if (name == "contains") {
    out = makeNative("array.contains", [array](Runtime& in, Args args) -> Value {
      ArrayPtr self = array;
      need(in, "contains", args, 1);
      for (const auto& item : self->items) {
        if (item.equals(args[0])) return Value(true);
      }
      return Value(false);
    });
    trackNativeCapture(out, array);
    return true;
  }
  if (name == "indexOf") {
    out = makeNative("array.indexOf", [array](Runtime& in, Args args) -> Value {
      ArrayPtr self = array;
      need(in, "indexOf", args, 1);
      for (size_t i = 0; i < self->items.size(); ++i) {
        if (self->items[i].equals(args[0])) return Value(static_cast<int64_t>(i));
      }
      return Value(static_cast<int64_t>(-1));
    });
    trackNativeCapture(out, array);
    return true;
  }
  if (name == "map") {
    out = makeNative("array.map", [array](Runtime& in, Args args) -> Value {
      ArrayPtr self = array;
      need(in, "map", args, 1);
      std::vector<Value> result;
      result.reserve(self->items.size());
      for (const auto& item : self->items) result.push_back(invoke(in, args[0], {item}, "map()"));
      return Value(makeArray(std::move(result)));
    });
    trackNativeCapture(out, array);
    return true;
  }
  if (name == "filter") {
    out = makeNative("array.filter", [array](Runtime& in, Args args) -> Value {
      ArrayPtr self = array;
      need(in, "filter", args, 1);
      std::vector<Value> result;
      for (const auto& item : self->items) {
        if (invoke(in, args[0], {item}, "filter()").truthy()) result.push_back(item);
      }
      return Value(makeArray(std::move(result)));
    });
    trackNativeCapture(out, array);
    return true;
  }
  if (name == "reduce") {
    out = makeNative("array.reduce", [array](Runtime& in, Args args) -> Value {
      ArrayPtr self = array;
      needBetween(in, "reduce", args, 1, 2);
      size_t index = 0;
      Value accumulator;
      if (args.size() == 2) {
        accumulator = args[1];
      } else {
        if (self->items.empty()) in.fail(messages::kReduceOfAnEmptyArrayNeedsAnInitialValue);
        accumulator = self->items[0];
        index = 1;
      }
      for (; index < self->items.size(); ++index) {
        accumulator = invoke(in, args[0], {accumulator, self->items[index]}, "reduce()");
      }
      return accumulator;
    });
    trackNativeCapture(out, array);
    return true;
  }
  if (name == "each") {
    out = makeNative("array.each", [array](Runtime& in, Args args) -> Value {
      ArrayPtr self = array;
      need(in, "each", args, 1);
      for (const auto& item : self->items) invoke(in, args[0], {item}, "each()");
      return Value(self);
    });
    trackNativeCapture(out, array);
    return true;
  }
  if (name == "find") {
    out = makeNative("array.find", [array](Runtime& in, Args args) -> Value {
      ArrayPtr self = array;
      need(in, "find", args, 1);
      for (const auto& item : self->items) {
        if (invoke(in, args[0], {item}, "find()").truthy()) return item;
      }
      return Value();
    });
    trackNativeCapture(out, array);
    return true;
  }
  if (name == "any") {
    out = makeNative("array.any", [array](Runtime& in, Args args) -> Value {
      ArrayPtr self = array;
      need(in, "any", args, 1);
      for (const auto& item : self->items) {
        if (invoke(in, args[0], {item}, "any()").truthy()) return Value(true);
      }
      return Value(false);
    });
    trackNativeCapture(out, array);
    return true;
  }
  if (name == "all") {
    out = makeNative("array.all", [array](Runtime& in, Args args) -> Value {
      ArrayPtr self = array;
      need(in, "all", args, 1);
      for (const auto& item : self->items) {
        if (!invoke(in, args[0], {item}, "all()").truthy()) return Value(false);
      }
      return Value(true);
    });
    trackNativeCapture(out, array);
    return true;
  }
  if (name == "sum") {
    out = makeNative("array.sum", [array](Runtime& in, Args args) -> Value {
      ArrayPtr self = array;
      need(in, "sum", args, 0);
      bool allInts = true;
      int64_t intTotal = 0;
      double floatTotal = 0;
      for (const auto& item : self->items) {
        if (!item.isNumber()) in.fail(messages::kSumExpectsAnArrayOfNumbers);
        if (item.isInt() && allInts) {
          intTotal = static_cast<int64_t>(static_cast<uint64_t>(intTotal) +
                                          static_cast<uint64_t>(item.asInt()));
        } else {
          if (allInts) floatTotal = static_cast<double>(intTotal);
          allInts = false;
          floatTotal += item.number();
        }
      }
      return allInts ? Value(intTotal) : Value(floatTotal);
    });
    trackNativeCapture(out, array);
    return true;
  }
  if (name == "clear") {
    out = makeNative("array.clear", [array](Runtime& in, Args args) -> Value {
      ArrayPtr self = array;
      need(in, "clear", args, 0);
      self->items.clear();
      return Value(self);
    });
    trackNativeCapture(out, array);
    return true;
  }
  if (name == "clone") {
    out = makeNative("array.clone", [array](Runtime& in, Args args) -> Value {
      ArrayPtr self = array;
      need(in, "clone", args, 0);
      return Value(makeArray(self->items));
    });
    trackNativeCapture(out, array);
    return true;
  }
  return false;
}

// -------------------------------------------------------------- string methods

// Case mapping works on code points, so an accented letter or a Greek sigma
// is mapped too; a code point with no simple mapping (including one whose full
// mapping expands to several code points) is copied unchanged.
std::string mapCase(const std::string& text, bool upper) {
  std::string out;
  out.reserve(text.size());
  for (size_t i = 0; i < text.size();) {
    size_t length = 0;
    uint32_t codePoint = decodeCodePointAt(text, i, length);
    uint32_t mapped = upper ? toUpperCodePoint(codePoint) : toLowerCodePoint(codePoint);
    if (mapped == codePoint) {
      out.append(text, i, length);
    } else {
      appendUtf8(out, mapped);
    }
    i += length;
  }
  return out;
}

bool bindString(Runtime& in, StringPtr receiver, const std::string& name, Value& out) {
  // The vocabulary is `native/methods.h`, the same table the compiler checks a
  // member against and the backends emit from: a name it does not carry must
  // not bind here either, or the VM would accept a member the compiler rejects.
  if (!native::methods::has(native::methods::Owner::String, name)) return false;
  // The captured object is a RefCounted string; work on its payload directly.
  const std::string& text = receiver->value;
  (void)in;

  if (name == "upper") {
    out = makeNative("string.upper", [text](Runtime& in, Args args) -> Value {
      need(in, "upper", args, 0);
      return Value(mapCase(text, true));
    });
    return true;
  }
  if (name == "lower") {
    out = makeNative("string.lower", [text](Runtime& in, Args args) -> Value {
      need(in, "lower", args, 0);
      return Value(mapCase(text, false));
    });
    return true;
  }
  if (name == "trim") {
    out = makeNative("string.trim", [text](Runtime& in, Args args) -> Value {
      need(in, "trim", args, 0);
      return Value(trimUnicode(text, 0));
    });
    return true;
  }
  if (name == "trimStart") {
    out = makeNative("string.trimStart", [text](Runtime& in, Args args) -> Value {
      need(in, "trimStart", args, 0);
      return Value(trimUnicode(text, -1));
    });
    return true;
  }
  if (name == "trimEnd") {
    out = makeNative("string.trimEnd", [text](Runtime& in, Args args) -> Value {
      need(in, "trimEnd", args, 0);
      return Value(trimUnicode(text, 1));
    });
    return true;
  }
  if (name == "split") {
    out = makeNative("string.split", [text](Runtime& in, Args args) -> Value {
      needBetween(in, "split", args, 0, 1);
      std::vector<Value> items;
      if (args.empty()) {
        // Split on runs of Unicode whitespace, with no leading or trailing
        // empty field, so the separator matches `trim*` exactly.
        size_t i = 0;
        while (i < text.size()) {
          size_t length = 0;
          while (i < text.size() && isUnicodeSpaceAt(text, i, length)) i += length;
          if (i >= text.size()) break;
          size_t start = i;
          while (i < text.size()) {
            size_t charLength = 0;
            if (isUnicodeSpaceAt(text, i, charLength)) break;
            i += charLength;
          }
          items.emplace_back(text.substr(start, i - start));
        }
      } else {
        std::string separator = wantString(in, "split", args[0], "separator");
        if (separator.empty()) {
          for (auto& ch : utf8Chars(text)) items.emplace_back(std::move(ch));
        } else {
          size_t start = 0;
          while (true) {
            size_t found = text.find(separator, start);
            if (found == std::string::npos) {
              items.emplace_back(text.substr(start));
              break;
            }
            items.emplace_back(text.substr(start, found - start));
            start = found + separator.size();
          }
        }
      }
      return Value(makeArray(std::move(items)));
    });
    return true;
  }
  if (name == "lines") {
    out = makeNative("string.lines", [text](Runtime& in, Args args) -> Value {
      need(in, "lines", args, 0);
      std::vector<Value> items;
      std::string current;
      for (char c : text) {
        if (c == '\n') {
          if (!current.empty() && current.back() == '\r') current.pop_back();
          items.emplace_back(current);
          current.clear();
        } else {
          current += c;
        }
      }
      if (!current.empty()) {
        if (current.back() == '\r') current.pop_back();
        items.emplace_back(current);
      }
      return Value(makeArray(std::move(items)));
    });
    return true;
  }
  if (name == "replace") {
    out = makeNative("string.replace", [text](Runtime& in, Args args) -> Value {
      need(in, "replace", args, 2);
      std::string from = wantString(in, "replace", args[0], "search text");
      std::string to = wantString(in, "replace", args[1], "replacement text");
      if (from.empty()) in.fail(messages::kReplaceSearchTextCannotBeEmpty);
      std::string result = text;
      size_t position = 0;
      while ((position = result.find(from, position)) != std::string::npos) {
        result.replace(position, from.size(), to);
        position += to.size();
      }
      return Value(std::move(result));
    });
    return true;
  }
  if (name == "replaceFirst") {
    out = makeNative("string.replaceFirst", [text](Runtime& in, Args args) -> Value {
      need(in, "replaceFirst", args, 2);
      std::string from = wantString(in, "replaceFirst", args[0], "search text");
      std::string to = wantString(in, "replaceFirst", args[1], "replacement text");
      if (from.empty()) in.fail(messages::kReplaceFirstSearchTextCannotBeEmpty);
      size_t position = text.find(from);
      if (position == std::string::npos) return Value(text);
      std::string result = text;
      result.replace(position, from.size(), to);
      return Value(std::move(result));
    });
    return true;
  }
  if (name == "startsWith") {
    out = makeNative("string.startsWith", [text](Runtime& in, Args args) -> Value {
      need(in, "startsWith", args, 1);
      std::string prefix = wantString(in, "startsWith", args[0], "prefix");
      return Value(startsWith(text, prefix));
    });
    return true;
  }
  if (name == "endsWith") {
    out = makeNative("string.endsWith", [text](Runtime& in, Args args) -> Value {
      need(in, "endsWith", args, 1);
      std::string suffix = wantString(in, "endsWith", args[0], "suffix");
      return Value(text.size() >= suffix.size() &&
                   text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0);
    });
    return true;
  }
  if (name == "byteAt") {
    // A byte read runs once per character of a line, so capture the receiver
    // handle rather than copying its text into every bound closure.
    out = makeNative("string.byteAt", [receiver](Runtime& in, Args args) -> Value {
      need(in, "byteAt", args, 1);
      int64_t index = wantInt(in, "byteAt", args[0], "index");
      const std::string& text = receiver->value;
      if (index < 0 || static_cast<size_t>(index) >= text.size()) {
        in.fail(messages::kByteAtIndexOutOfRange);
      }
      return Value(
          static_cast<int64_t>(static_cast<unsigned char>(text[static_cast<size_t>(index)])));
    });
    return true;
  }
  if (name == "byteIndexOf") {
    out = makeNative("string.byteIndexOf", [receiver](Runtime& in, Args args) -> Value {
      needBetween(in, "byteIndexOf", args, 1, 2);
      int64_t byte = wantInt(in, "byteIndexOf", args[0], "byte");
      if (byte < 0 || byte > 255) {
        in.fail(messages::kByteIndexOfByteMustBeIn0255);
      }
      int64_t start = 0;
      if (args.size() == 2) start = wantInt(in, "byteIndexOf", args[1], "start");
      if (start < 0) start = 0;
      const std::string& text = receiver->value;
      if (static_cast<size_t>(start) >= text.size()) return Value(static_cast<int64_t>(-1));
      size_t found = text.find(static_cast<char>(byte), static_cast<size_t>(start));
      if (found == std::string::npos) return Value(static_cast<int64_t>(-1));
      return Value(static_cast<int64_t>(found));
    });
    return true;
  }
  if (name == "byteSlice") {
    out = makeNative("string.byteSlice", [receiver](Runtime& in, Args args) -> Value {
      need(in, "byteSlice", args, 2);
      int64_t start = wantInt(in, "byteSlice", args[0], "start");
      int64_t end = wantInt(in, "byteSlice", args[1], "end");
      const std::string& text = receiver->value;
      const int64_t len = static_cast<int64_t>(text.size());
      if (start < 0) start = 0;
      if (end < 0) end = 0;
      if (start > len) start = len;
      if (end > len) end = len;
      if (end < start) end = start;
      return Value(text.substr(static_cast<size_t>(start), static_cast<size_t>(end - start)));
    });
    return true;
  }
  if (name == "parseIntAt") {
    out = makeNative("string.parseIntAt", [receiver](Runtime& in, Args args) -> Value {
      need(in, "parseIntAt", args, 1);
      int64_t offset = wantInt(in, "parseIntAt", args[0], "offset");
      const std::string& text = receiver->value;
      const int64_t len = static_cast<int64_t>(text.size());
      if (offset < 0 || offset >= len) in.fail(messages::kParseIntAtOffsetOutOfRange);
      std::size_t end = static_cast<std::size_t>(offset);
      if (end < text.size() && (text[end] == '+' || text[end] == '-')) ++end;
      const std::size_t digits = end;
      while (end < text.size() && text[end] >= '0' && text[end] <= '9') ++end;
      if (end == digits) in.fail(messages::kParseIntAtNoDigitsAtOffset);
      const std::string number = text.substr(static_cast<std::size_t>(offset), end - offset);
      errno = 0;
      char* parsedEnd = nullptr;
      long long result = std::strtoll(number.c_str(), &parsedEnd, 10);
      if (errno == ERANGE) in.fail(messages::kCannotConvertThisStringToInt);
      if (parsedEnd != number.c_str() + number.size())
        in.fail(messages::kParseIntAtNoDigitsAtOffset);
      return Value(static_cast<int64_t>(result));
    });
    return true;
  }
  if (name == "parseDoubleAt") {
    out = makeNative("string.parseDoubleAt", [receiver](Runtime& in, Args args) -> Value {
      need(in, "parseDoubleAt", args, 1);
      int64_t offset = wantInt(in, "parseDoubleAt", args[0], "offset");
      const std::string& text = receiver->value;
      const int64_t len = static_cast<int64_t>(text.size());
      if (offset < 0 || offset >= len) in.fail(messages::kParseDoubleAtOffsetOutOfRange);
      std::size_t end = static_cast<std::size_t>(offset);
      if (end < text.size() && (text[end] == '+' || text[end] == '-')) ++end;
      const std::size_t digits = end;
      while (end < text.size() && text[end] >= '0' && text[end] <= '9') ++end;
      if (end == digits) in.fail(messages::kParseDoubleAtNoNumberAtOffset);
      if (end + 1 < text.size() && text[end] == '.' && text[end + 1] >= '0' &&
          text[end + 1] <= '9') {
        end += 2;
        while (end < text.size() && text[end] >= '0' && text[end] <= '9') ++end;
      }
      if (end < text.size() && (text[end] == 'e' || text[end] == 'E')) {
        std::size_t exponent = end + 1;
        if (exponent < text.size() && (text[exponent] == '+' || text[exponent] == '-')) {
          ++exponent;
        }
        const std::size_t exponentDigits = exponent;
        while (exponent < text.size() && text[exponent] >= '0' && text[exponent] <= '9') {
          ++exponent;
        }
        if (exponent != exponentDigits) end = exponent;
      }
      const std::string number = text.substr(static_cast<std::size_t>(offset), end - offset);
      errno = 0;
      char* parsedEnd = nullptr;
      double result = std::strtod(number.c_str(), &parsedEnd);
      if (errno == ERANGE || !std::isfinite(result)) {
        in.fail(messages::kCannotConvertThisStringToDouble);
      }
      if (parsedEnd != number.c_str() + number.size()) {
        in.fail(messages::kParseDoubleAtNoNumberAtOffset);
      }
      return Value(result);
    });
    return true;
  }
  if (name == "contains") {
    out = makeNative("string.contains", [text](Runtime& in, Args args) -> Value {
      need(in, "contains", args, 1);
      std::string needle = wantString(in, "contains", args[0], "text");
      return Value(text.find(needle) != std::string::npos);
    });
    return true;
  }
  if (name == "indexOf") {
    out = makeNative("string.indexOf", [text](Runtime& in, Args args) -> Value {
      need(in, "indexOf", args, 1);
      std::string needle = wantString(in, "indexOf", args[0], "text");
      size_t found = text.find(needle);
      if (found == std::string::npos) return Value(static_cast<int64_t>(-1));
      return Value(utf8Length(text.substr(0, found)));
    });
    return true;
  }
  if (name == "substr") {
    out = makeNative("string.substr", [text](Runtime& in, Args args) -> Value {
      needBetween(in, "substr", args, 1, 2);
      auto chars = utf8Chars(text);
      int64_t length = static_cast<int64_t>(chars.size());
      int64_t start = wantInt(in, "substr", args[0], "start");
      if (start < 0) start += length;
      if (start < 0) start = 0;
      if (start > length) start = length;
      int64_t count = length - start;
      if (args.size() > 1) {
        count = wantInt(in, "substr", args[1], "length");
        if (count < 0) count = 0;
      }
      std::vector<std::string> slice;
      for (int64_t i = start; i < start + count && i < length; ++i) {
        slice.push_back(chars[static_cast<size_t>(i)]);
      }
      return Value(utf8Join(slice));
    });
    return true;
  }
  if (name == "chars") {
    out = makeNative("string.chars", [text](Runtime& in, Args args) -> Value {
      need(in, "chars", args, 0);
      std::vector<Value> items;
      for (auto& ch : utf8Chars(text)) items.emplace_back(std::move(ch));
      return Value(makeArray(std::move(items)));
    });
    return true;
  }
  if (name == "repeat") {
    out = makeNative("string.repeat", [text](Runtime& in, Args args) -> Value {
      need(in, "repeat", args, 1);
      int64_t count = wantInt(in, "repeat", args[0], "count");
      if (count < 0) in.fail(messages::kRepeatCountCannotBeNegative);
      // An empty text repeats to an empty text for any count, so answer it
      // without entering the loop: `"".repeat(INT64_MAX)` would otherwise spin
      // through the full count. The size guard below also skips an empty text
      // (there are no bytes to bound), so this is the only place it is caught.
      if (text.empty() || count == 0) return Value("");
      if (static_cast<uint64_t>(count) > (64ULL * 1024ULL * 1024ULL) / text.size()) {
        in.fail(messages::kRepeatResultIsTooLarge);
      }
      std::string result;
      result.reserve(text.size() * static_cast<size_t>(count));
      for (int64_t i = 0; i < count; ++i) result += text;
      return Value(std::move(result));
    });
    return true;
  }
  if (name == "reversed") {
    out = makeNative("string.reversed", [text](Runtime& in, Args args) -> Value {
      need(in, "reversed", args, 0);
      auto chars = utf8Chars(text);
      std::reverse(chars.begin(), chars.end());
      return Value(utf8Join(chars));
    });
    return true;
  }
  if (name == "padStart" || name == "padEnd") {
    bool atStart = name == "padStart";
    std::string methodName = name;
    out = makeNative("string." + methodName, [text, atStart, methodName](Runtime& in,
                                                                        Args args) -> Value {
      needBetween(in, methodName, args, 1, 2);
      int64_t width = wantInt(in, methodName, args[0], "width");
      std::string fill = args.size() > 1 ? wantString(in, methodName, args[1], "fill") : " ";
      if (fill.empty()) in.fail(methodName + "() fill cannot be empty");
      int64_t current = static_cast<int64_t>(utf8Length(text));
      if (current >= width) return Value(text);
      int64_t keep = width - current;
      if (static_cast<uint64_t>(keep) > 64ULL * 1024ULL * 1024ULL) {
        in.fail(methodName + "() result is too large");
      }
      // Build the padding once and clip it as it is built. Splitting the whole
      // (possibly oversized) padding into code points only to drop the tail
      // would allocate one string per code point; instead repeat the fill while
      // a whole copy fits, then append the first code points of one last copy.
      int64_t fillChars = static_cast<int64_t>(utf8Length(fill));
      std::string padding;
      padding.reserve(static_cast<size_t>(keep) + fill.size());
      int64_t remaining = keep;
      while (remaining >= fillChars) {
        padding += fill;
        remaining -= fillChars;
      }
      if (remaining > 0) {
        auto fillCodePoints = utf8Chars(fill);
        for (int64_t i = 0; i < remaining; ++i) {
          padding += fillCodePoints[static_cast<size_t>(i)];
        }
      }
      return Value(atStart ? padding + text : text + padding);
    });
    return true;
  }
  return false;
}

// ----------------------------------------------------------------- map methods

bool bindMap(Runtime&, const MapPtr& strongMap, const std::string& name, Value& out) {
  // The vocabulary is `native/methods.h`, the same table the compiler checks a
  // member against and the backends emit from: a name it does not carry must
  // not bind here either, or the VM would accept a member the compiler rejects.
  if (!native::methods::has(native::methods::Owner::Map, name)) return false;
  // Bound methods own their receiver, see bindArray above.
  MapPtr map = strongMap;
  if (name == "keys") {
    out = makeNative("map.keys", [map](Runtime& in, Args args) -> Value {
      MapPtr self = map;
      need(in, "keys", args, 0);
      std::vector<Value> items;
      for (const Value& key : self->keys) items.push_back(key);
      return Value(makeArray(std::move(items)));
    });
    trackNativeCapture(out, map);
    return true;
  }
  if (name == "values") {
    out = makeNative("map.values", [map](Runtime& in, Args args) -> Value {
      MapPtr self = map;
      need(in, "values", args, 0);
      std::vector<Value> items;
      for (const auto& entry : self->entries) items.push_back(entry.second);
      return Value(makeArray(std::move(items)));
    });
    trackNativeCapture(out, map);
    return true;
  }
  if (name == "entries") {
    out = makeNative("map.entries", [map](Runtime& in, Args args) -> Value {
      MapPtr self = map;
      need(in, "entries", args, 0);
      std::vector<Value> items;
      for (std::size_t i = 0; i < self->entries.size(); ++i) {
        items.push_back(Value(makeArray({self->keys[i], self->entries[i].second})));
      }
      return Value(makeArray(std::move(items)));
    });
    trackNativeCapture(out, map);
    return true;
  }
  if (name == "has") {
    out = makeNative("map.has", [map](Runtime& in, Args args) -> Value {
      MapPtr self = map;
      need(in, "has", args, 1);
      return Value(self->hasTyped(args[0]));
    });
    trackNativeCapture(out, map);
    return true;
  }
  if (name == "get") {
    out = makeNative("map.get", [map](Runtime& in, Args args) -> Value {
      MapPtr self = map;
      needBetween(in, "get", args, 1, 2);
      const Value* found = self->getTyped(args[0]);
      if (found) return *found;
      return args.size() > 1 ? args[1] : Value();
    });
    trackNativeCapture(out, map);
    return true;
  }
  if (name == "set") {
    out = makeNative("map.set", [map](Runtime& in, Args args) -> Value {
      MapPtr self = map;
      need(in, "set", args, 2);
      self->setTyped(args[0], args[1]);
      in.noteMapMutation();
      return Value(self);
    });
    trackNativeCapture(out, map);
    return true;
  }
  if (name == "delete") {
    out = makeNative("map.delete", [map](Runtime& in, Args args) -> Value {
      MapPtr self = map;
      need(in, "delete", args, 1);
      bool removed = self->eraseTyped(args[0]);
      in.noteMapMutation();
      return Value(removed);
    });
    trackNativeCapture(out, map);
    return true;
  }
  if (name == "clear") {
    out = makeNative("map.clear", [map](Runtime& in, Args args) -> Value {
      MapPtr self = map;
      need(in, "clear", args, 0);
      self->clear();
      in.noteMapMutation();
      return Value(self);
    });
    trackNativeCapture(out, map);
    return true;
  }
  if (name == "merge") {
    out = makeNative("map.merge", [map](Runtime& in, Args args) -> Value {
      MapPtr self = map;
      need(in, "merge", args, 1);
      if (!args[0].isMap()) in.fail(messages::kMergeExpectsAMap);
      MapPtr other = args[0].mapPtr();
      for (std::size_t i = 0; i < other->entries.size(); ++i) {
        self->setCanonical(other->entries[i].first, other->entries[i].second, other->keys[i]);
      }
      in.noteMapMutation();
      return Value(self);
    });
    trackNativeCapture(out, map);
    return true;
  }
  if (name == "clone") {
    out = makeNative("map.clone", [map](Runtime& in, Args args) -> Value {
      MapPtr self = map;
      need(in, "clone", args, 0);
      auto copy = makeMap();
      for (std::size_t i = 0; i < self->entries.size(); ++i) {
        copy->setCanonical(self->entries[i].first, self->entries[i].second, self->keys[i]);
      }
      return Value(std::move(copy));
    });
    trackNativeCapture(out, map);
    return true;
  }
  return false;
}

// --------------------------------------------------------------- range methods

bool bindRange(Runtime& in, RangePtr range, const std::string& name, Value& out) {
  // The vocabulary is `native/methods.h`, the same table the compiler checks a
  // member against and the backends emit from: a name it does not carry must
  // not bind here either, or the VM would accept a member the compiler rejects.
  if (!native::methods::has(native::methods::Owner::Range, name)) return false;
  (void)in;

  if (name == "toArray") {
    out = makeNative("range.toArray", [range](Runtime& in, Args args) -> Value {
      need(in, "toArray", args, 0);
      if (range->length() > 10000000) in.fail(messages::kRangeIsTooLargeToConvertToAnArray);
      std::vector<Value> items;
      if (range->start <= range->end) {
        for (int64_t i = range->start; range->inclusive ? i <= range->end : i < range->end; ++i) {
          items.emplace_back(i);
        }
      } else {
        for (int64_t i = range->start; range->inclusive ? i >= range->end : i > range->end; --i) {
          items.emplace_back(i);
        }
      }
      return Value(makeArray(std::move(items)));
    });
    return true;
  }
  if (name == "contains") {
    out = makeNative("range.contains", [range](Runtime& in, Args args) -> Value {
      need(in, "contains", args, 1);
      Value receiver = Value(range);
      return in.binary(Tok::In, args[0], receiver, in.currentLine, in.currentCol);
    });
    return true;
  }
  return false;
}

}  // namespace

bool bindMethod(Runtime& interp, const Value& receiver, const std::string& name, Value& out) {
  // Every binder captures its receiver by value, so the produced method owns
  // it and stays valid even when the receiver was a temporary.
  if (receiver.isArray()) return bindArray(interp, receiver.arrayPtr(), name, out);
  if (receiver.isStr()) return bindString(interp, receiver.strPtr(), name, out);
  if (receiver.isMap()) return bindMap(interp, receiver.mapPtr(), name, out);
  if (receiver.isRange()) return bindRange(interp, receiver.rangePtr(), name, out);
  return false;
}

// ------------------------------------------------------------------- builtins

void registerBuiltins(Runtime& in) {
  static std::mt19937_64 engine(std::random_device{}());
  static auto startTime = std::chrono::steady_clock::now();

  in.addNative("print", [](Runtime& in, Args args) -> Value {
    std::string text;
    for (size_t i = 0; i < args.size(); ++i) {
      if (i) text.push_back(' ');
      text += args[i].toString();
    }
    text.push_back('\n');
    in.platform().write(Platform::kStdout, text.data(), text.size());
    in.platform().flush(Platform::kStdout);
    return Value();
  });

  in.addNative("write", [](Runtime& in, Args args) -> Value {
    std::string text;
    for (size_t i = 0; i < args.size(); ++i) {
      if (i) text.push_back(' ');
      text += args[i].toString();
    }
    in.platform().write(Platform::kStdout, text.data(), text.size());
    in.platform().flush(Platform::kStdout);
    return Value();
  });

  in.addNative("eprint", [](Runtime& in, Args args) -> Value {
    std::string text;
    for (size_t i = 0; i < args.size(); ++i) {
      if (i) text.push_back(' ');
      text += args[i].toString();
    }
    text.push_back('\n');
    in.platform().writeErr(text.data(), text.size());
    in.platform().flush(Platform::kStderr);
    return Value();
  });

  in.addNative("input", [](Runtime& in, Args args) -> Value {
    needBetween(in, "input", args, 0, 1);
    if (!args.empty()) {
      const std::string prompt = args[0].toString();
      in.platform().write(Platform::kStdout, prompt.data(), prompt.size());
      in.platform().flush(Platform::kStdout);
    }
    std::string line;
    char ch = 0;
    for (;;) {
      if (in.platform().read(Platform::kStdin, &ch, 1) == 0) {
        if (line.empty()) return Value();
        break;
      }
      if (ch == '\n') break;
      line.push_back(ch);
    }
    if (!line.empty() && line.back() == '\r') line.pop_back();
    return Value(std::move(line));
  });

  in.addNative("len", [](Runtime& in, Args args) -> Value {
    need(in, "len", args, 1);
    const Value& value = args[0];
    if (value.isStr()) return Value(value.str().length());
    if (value.isArray()) return Value(value.arr().items.size());
    if (value.isMap()) return Value(value.map().size());
    if (value.isRange()) return Value(value.range().length());
    in.fail("len() is not defined for values of type '" + std::string(value.typeName()) + "'");
  });

  in.addNative("type", [](Runtime& in, Args args) -> Value {
    need(in, "type", args, 1);
    return Value(std::string(args[0].typeName()));
  });

  in.addNative("str", [](Runtime& in, Args args) -> Value {
    need(in, "str", args, 1);
    return Value(args[0].toString());
  });

  // Private helper used by compiler-generated code (interpolation and computed
  // map keys). The `$` makes the name impossible to spell in Oskel source, so a
  // user binding cannot shadow it.
  in.addNative("$str", [](Runtime& in, Args args) -> Value {
    need(in, "$str", args, 1);
    return Value(args[0].toString());
  });

  in.addNative("repr", [](Runtime& in, Args args) -> Value {
    need(in, "repr", args, 1);
    return Value(args[0].repr());
  });

  in.addNative("int", [](Runtime& in, Args args) -> Value {
    need(in, "int", args, 1);
    const Value& value = args[0];
    if (value.isInt()) return value;
    if (value.isBool()) return Value(static_cast<int64_t>(value.asBool() ? 1 : 0));
    if (value.isFloat() || value.isDouble()) {
      double number = value.number();
      if (!std::isfinite(number)) in.fail(messages::kCannotConvertANonFiniteFloatToInt);
      // The upper bound is compared against 2^63 (exclusive), not against
      // 9223372036854775807.0: that literal rounds to 2^63, so a double equal to
      // 2^63 slipped past a `>` check and the cast returned INT64_MIN instead of
      // reporting the overflow.
      if (number < -9223372036854775808.0 || number >= 9223372036854775808.0) {
        in.fail(messages::kFloatIsOutOfTheIntegerRange);
      }
      return Value(static_cast<int64_t>(number));
    }
    if (value.isStr()) {
      std::string text = trim(value.asStr());
      if (text.empty()) in.fail(messages::kCannotConvertAnEmptyStringToInt);
      return Value(parseIntText(in, value.asStr(), text));
    }
    in.fail(messages::kCannotConvert + std::string(value.typeName()) + "' to int");
  });

  in.addNative("float", [](Runtime& in, Args args) -> Value {
    need(in, "float", args, 1);
    const Value& value = args[0];
    if (value.isFloat()) return value;
    if (value.isInt()) return Value::fromFloat(static_cast<float>(value.asInt()));
    if (value.isDouble()) return Value::fromFloat(static_cast<float>(value.asDouble()));
    if (value.isBool()) return Value::fromFloat(value.asBool() ? 1.0f : 0.0f);
    if (value.isStr()) {
      std::string text = trim(value.asStr());
      double result = parseFloatText(in, value.asStr(), text, "float");
      float narrowed = static_cast<float>(result);
      if (std::isinf(narrowed) && !std::isinf(result)) {
        in.fail(messages::kCannotConvert + value.asStr() + "' to float (out of range)");
      }
      return Value::fromFloat(narrowed);
    }
    in.fail(messages::kCannotConvert + std::string(value.typeName()) + "' to float");
  });

  in.addNative("double", [](Runtime& in, Args args) -> Value {
    need(in, "double", args, 1);
    const Value& value = args[0];
    if (value.isDouble()) return value;
    if (value.isFloat() || value.isInt()) return Value(value.number());
    if (value.isBool()) return Value(value.asBool() ? 1.0 : 0.0);
    if (value.isStr()) {
      std::string text = trim(value.asStr());
      double result = parseFloatText(in, value.asStr(), text, "double");
      return Value(result);
    }
    in.fail(messages::kCannotConvert + std::string(value.typeName()) + "' to double");
  });

  // The bit-cast builtins behind `std.mem`'s `f32`/`f64` accessors. A `Float`
  // value holds a binary32 widened to binary64, so `floatBits` narrows first;
  // `doubleBits` reads the binary64 payload as it is.
  in.addNative("doubleBits", [](Runtime& in, Args args) -> Value {
    need(in, "doubleBits", args, 1);
    if (!args[0].isFloat() && !args[0].isDouble()) {
      in.fail("doubleBits() expects a float or double argument, got '" +
              std::string(args[0].typeName()) + "'");
    }
    double number = args[0].number();
    std::uint64_t bits = 0;
    std::memcpy(&bits, &number, sizeof(bits));
    return Value(static_cast<std::int64_t>(bits));
  });

  in.addNative("bitsDouble", [](Runtime& in, Args args) -> Value {
    need(in, "bitsDouble", args, 1);
    std::uint64_t bits = static_cast<std::uint64_t>(wantInt(in, "bitsDouble", args[0]));
    double number = 0;
    std::memcpy(&number, &bits, sizeof(number));
    return Value(number);
  });

  in.addNative("floatBits", [](Runtime& in, Args args) -> Value {
    need(in, "floatBits", args, 1);
    if (!args[0].isFloat() && !args[0].isDouble()) {
      in.fail("floatBits() expects a float or double argument, got '" +
              std::string(args[0].typeName()) + "'");
    }
    float number = static_cast<float>(args[0].number());
    std::uint32_t bits = 0;
    std::memcpy(&bits, &number, sizeof(bits));
    return Value(static_cast<std::int64_t>(bits));
  });

  in.addNative("bitsFloat", [](Runtime& in, Args args) -> Value {
    need(in, "bitsFloat", args, 1);
    std::uint32_t bits = static_cast<std::uint32_t>(wantInt(in, "bitsFloat", args[0]));
    float number = 0;
    std::memcpy(&number, &bits, sizeof(number));
    return Value::fromFloat(number);
  });

  in.addNative("bool", [](Runtime& in, Args args) -> Value {
    need(in, "bool", args, 1);
    return Value(args[0].truthy());
  });

  in.addNative("chr", [](Runtime& in, Args args) -> Value {
    need(in, "chr", args, 1);
    int64_t code = wantInt(in, "chr", args[0]);
    if (code < 0 || code > 0x10FFFF) in.fail(messages::kChrCodePointOutOfRange);
    // A surrogate is not a Unicode scalar value; encoding it would produce
    // CESU-8 (three bytes), which is not valid UTF-8. Reject it so `chr` and a
    // `\uXXXX` escape agree on what a valid code point is.
    if (code >= 0xD800 && code <= 0xDFFF) in.fail(messages::kChrCodePointIsASurrogate);
    std::string text;
    appendUtf8(text, static_cast<uint32_t>(code));
    return Value(std::move(text));
  });

  in.addNative("ord", [](Runtime& in, Args args) -> Value {
    need(in, "ord", args, 1);
    std::string text = wantString(in, "ord", args[0]);
    auto chars = utf8Chars(text);
    if (chars.size() != 1) in.fail(messages::kOrdExpectsASingleCharacter);
    return Value(static_cast<int64_t>(decodeFirstCodePoint(chars[0])));
  });

  in.addNative("floor", [](Runtime& in, Args args) -> Value {
    need(in, "floor", args, 1);
    if (args[0].isInt()) return args[0];
    return Value(std::floor(wantNumber(in, "floor", args[0])));
  });

  in.addNative("ceil", [](Runtime& in, Args args) -> Value {
    need(in, "ceil", args, 1);
    if (args[0].isInt()) return args[0];
    return Value(std::ceil(wantNumber(in, "ceil", args[0])));
  });

  in.addNative("round", [](Runtime& in, Args args) -> Value {
    need(in, "round", args, 1);
    if (args[0].isInt()) return args[0];
    return Value(std::round(wantNumber(in, "round", args[0])));
  });

  in.addNative("sqrt", [](Runtime& in, Args args) -> Value {
    need(in, "sqrt", args, 1);
    double value = wantNumber(in, "sqrt", args[0]);
    if (value < 0) in.fail(messages::kSqrtOfANegativeNumber);
    return Value(std::sqrt(value));
  });

  in.addNative("pow", [](Runtime& in, Args args) -> Value {
    need(in, "pow", args, 2);
    double base = wantNumber(in, "pow", args[0]);
    double exponent = wantNumber(in, "pow", args[1]);
    return Value(std::pow(base, exponent));
  });

  in.addNative("sin", [](Runtime& in, Args args) -> Value {
    need(in, "sin", args, 1);
    return Value(std::sin(wantNumber(in, "sin", args[0])));
  });

  in.addNative("cos", [](Runtime& in, Args args) -> Value {
    need(in, "cos", args, 1);
    return Value(std::cos(wantNumber(in, "cos", args[0])));
  });

  in.addNative("tan", [](Runtime& in, Args args) -> Value {
    need(in, "tan", args, 1);
    return Value(std::tan(wantNumber(in, "tan", args[0])));
  });

  in.addNative("log", [](Runtime& in, Args args) -> Value {
    need(in, "log", args, 1);
    double value = wantNumber(in, "log", args[0]);
    if (value <= 0) in.fail(messages::kLogOfANonPositiveNumber);
    return Value(std::log(value));
  });

  in.addNative("exp", [](Runtime& in, Args args) -> Value {
    need(in, "exp", args, 1);
    return Value(std::exp(wantNumber(in, "exp", args[0])));
  });

  in.addNative("random", [](Runtime& in, Args args) -> Value {
    needBetween(in, "random", args, 0, 2);
    if (args.empty()) {
      // The top 53 bits scaled into [0, 1). A double has a 53-bit significand,
      // so every value this produces is exact, and the algorithm is a stated
      // formula rather than a library's: `std::uniform_real_distribution` is
      // not specified by the standard, so two implementations (libstdc++ on
      // Linux, libc++ on macOS) may disagree. The AOT backend emits this same
      // formula, which is what lets a native binary reproduce the VM's output.
      return Value(static_cast<double>(engine() >> 11) / 9007199254740992.0);
    }
    if (args.size() == 1) {
      int64_t high = wantInt(in, "random", args[0]);
      if (high <= 0) in.fail(messages::kRandomBoundMustBePositive);
      // `next() % high` is uniform up to the bias a modulo always has: at most
      // `high / 2^64`, which is below 2^-32 for any bound a program can ask for.
      // Determinism is the contract here, not cryptographic quality.
      return Value(static_cast<int64_t>(engine() % static_cast<uint64_t>(high)));
    }
    int64_t low = wantInt(in, "random", args[0]);
    int64_t high = wantInt(in, "random", args[1]);
    if (high <= low) in.fail(messages::kRandomNeedsAnUpperBoundGreaterThanTheLowerBound);
    const uint64_t span = static_cast<uint64_t>(high - low);
    return Value(low + static_cast<int64_t>(engine() % span));
  });

  in.addNative("seed", [](Runtime& in, Args args) -> Value {
    need(in, "seed", args, 1);
    engine.seed(static_cast<uint64_t>(wantInt(in, "seed", args[0])));
    return Value();
  });

  in.addNative("clock", [](Runtime& in, Args args) -> Value {
    need(in, "clock", args, 0);
    auto now = std::chrono::steady_clock::now();
    return Value(std::chrono::duration<double>(now - startTime).count());
  });

  // Wall-clock time, unlike `clock` (which is monotonic and relative to the
  // process start). The count is whole seconds since the Unix epoch, UTC: it is
  // the anchor `std.datetime` builds civil dates on, and it is what the AOT
  // backend's `now` handle provides on every target.
  in.addNative("time", [](Runtime& in, Args args) -> Value {
    need(in, "time", args, 0);
    auto now = std::chrono::system_clock::now();
    int64_t seconds = std::chrono::duration_cast<std::chrono::seconds>(
                          now.time_since_epoch())
                          .count();
    return Value(seconds);
  });

  // The host OS and architecture the development engine runs on. A native
  // build returns the compile-time target names instead, so a program can
  // branch on the platform without an FFI call.
  in.addNative("platform", [](Runtime& in, Args args) -> Value {
    need(in, "platform", args, 0);
    return Value(hostPlatformName());
  });

  in.addNative("arch", [](Runtime& in, Args args) -> Value {
    need(in, "arch", args, 0);
    return Value(hostArchName());
  });

  // Total physical memory of the machine, in bytes. Like `time()`, it is a
  // property of the machine rather than of the program, so it comes from the
  // platform and a platform with no view of the machine reports 0. The AOT
  // backend has its own `memSize()` (bare metal only, from the boot loader's
  // memory map), so a program that calls it agrees with the VM on the hosted
  // engine and is rejected, not mis-compiled, elsewhere.
  in.addNative("memSize", [](Runtime& in, Args args) -> Value {
    need(in, "memSize", args, 0);
    return Value(static_cast<int64_t>(in.platform().physicalMemory()));
  });

  // The explicit arena scope (BACKLOG §6 item 49): `arenaMark()` answers a
  // cursor and `arenaRelease(mark)` rewinds to it, so a block hands its
  // temporary values back instead of waiting for a frame or a collection. The
  // VM has no arena -- it reclaims through the cycle collector -- so the mark is
  // `0` and the release is a no-op: the pair is a memory hint for the compiled
  // binary, never an observable value, and a program that prints a mark would
  // already be comparing an address. The argument checks are the AOT guards'
  // counterparts, so both engines word a misuse identically.
  in.addNative("arenaMark", [](Runtime& in, Args args) -> Value {
    need(in, "arenaMark", args, 0);
    return Value(static_cast<int64_t>(0));
  });

  in.addNative("arenaRelease", [](Runtime& in, Args args) -> Value {
    need(in, "arenaRelease", args, 1);
    wantInt(in, "arenaRelease", args[0]);
    return Value();
  });

  in.addNative("assert", [](Runtime& in, Args args) -> Value {
    needBetween(in, "assert", args, 1, 2);
    if (!args[0].truthy()) {
      in.fail(args.size() > 1 ? args[1].toString() : messages::kAssertionFailed);
    }
    return Value();
  });

  in.addNative("assertEq", [](Runtime& in, Args args) -> Value {
    needBetween(in, "assertEq", args, 2, 3);
    if (!args[0].equals(args[1])) {
      std::string message = args.size() > 2 ? args[2].toString() : messages::kAssertionFailed;
      in.fail(message + ": expected " + args[0].repr() + ", got " + args[1].repr());
    }
    return Value();
  });

  in.addNative("panic", [](Runtime& in, Args args) -> Value {
    needBetween(in, "panic", args, 0, 1);
    in.fail(args.empty() ? "panic" : args[0].toString());
  });

  // `pcall(fn, args...)` calls `fn` with the remaining arguments and turns a
  // runtime error into a value instead of aborting the program. The result is
  // a map `{ok, value, error}`: on success `ok` is true, `value` is the return
  // value and `error` is nil; on failure `ok` is false, `value` is nil and
  // `error` is an error value (see `error`/`isError`). This is the value-based
  // error handling of PHASE 6.7: no new opcode, no new syntax, and it stays
  // AOT-friendly (the freestanding runtime reports errors through the same
  // call path).
  //
  // The first argument must be a function: passing anything else is a bug in
  // the caller, so it fails loudly rather than returning `{ok: false}` and
  // hiding the mistake.
  in.addNative("pcall", [](Runtime& in, Args args) -> Value {
    if (args.empty() || !args[0].isFunc()) {
      in.fail(messages::kPcallExpectsAFunctionAsItsFirstArgument);
    }
    Value callee = args[0];
    std::vector<Value> callArgs(args.begin() + 1, args.end());
    const int line = in.currentLine;
    const int col = in.currentCol;
    MapPtr result = makeMap();
    try {
      Value value = in.call(callee, std::move(callArgs), line, col);
      result->set("ok", Value(true));
      result->set("value", std::move(value));
      result->set("error", Value());
    } catch (const RuntimeError& error) {
      // `in.call` has already unwound the VM to the state it had on entry, so
      // the engine is consistent and the program continues normally.
      result->set("ok", Value(false));
      result->set("value", Value());
      result->set("error", makeError(error.message));
    } catch (const std::exception& error) {
      // A host failure (for example `std::bad_alloc` from `buffer(huge)` or
      // `std::length_error` from an oversized `repeat`) is not a RuntimeError,
      // but it must not abort the process either: `VM::call` has already
      // unwound, so turn it into an error value and keep `pcall`'s contract.
      result->set("ok", Value(false));
      result->set("value", Value());
      result->set("error", makeError(error.what()));
    } catch (...) {
      // Nothing may escape `pcall`: an unknown exception still becomes a value
      // so the caller keeps control.
      result->set("ok", Value(false));
      result->set("value", Value());
      result->set("error", makeError("unknown error"));
    }
    return Value(result);
  });

  // `error(message, code?)` builds an error value: a distinct runtime type
  // (`type(err) == "error"`) carrying a message and an integer code (0 by
  // default). It does not raise; to raise, use `panic`. Errors are values, so
  // they are returned, stored, compared and caught with `pcall` like any other
  // value. `err.message` and `err.code` read the two fields, and `${err}` /
  // `print(err)` render the message.
  in.addNative("error", [](Runtime& in, Args args) -> Value {
    needBetween(in, "error", args, 1, 2);
    std::string message = args[0].isStr() ? args[0].asStr() : args[0].toString();
    int64_t code = args.size() > 1 ? wantInt(in, "error", args[1], "code") : 0;
    return makeError(std::move(message), code);
  });

  // `isError(value)` is true only for an error value. It is exact: a user map
  // that happens to have an `ok` field is never mistaken for an error.
  in.addNative("isError", [](Runtime& in, Args args) -> Value {
    need(in, "isError", args, 1);
    return Value(args[0].isError());
  });

  // Private helper for `try`/`catch` (PHASE 6.7.3). Its own `$` name keeps the
  // lowering working even if user code shadows the public `isError`.
  in.addNative("$isError", [](Runtime& in, Args args) -> Value {
    need(in, "$isError", args, 1);
    return Value(args[0].isError());
  });

  in.addNative("exit", [](Runtime& in, Args args) -> Value {
    needBetween(in, "exit", args, 0, 1);
    int code = args.empty() ? 0 : static_cast<int>(wantInt(in, "exit", args[0]));
    in.platform().exit(code);
    std::abort();  // unreachable: Platform::exit never returns (virtual calls lose [[noreturn]])
  });

  in.addNative("args", [](Runtime& in, Args args) -> Value {
    need(in, "args", args, 0);
    std::vector<Value> items;
    for (const auto& arg : in.scriptArgs) items.emplace_back(arg);
    return Value(makeArray(std::move(items)));
  });

  in.addNative("readFile", [](Runtime& in, Args args) -> Value {
    need(in, "readFile", args, 1);
    std::string path = wantPath(in, "readFile", args[0]);
    int fd = in.platform().open(path.c_str(), Platform::OpenMode::Read);
    if (fd == Platform::kInvalidFd) in.fail(messages::kCannotReadFile + path + "'");
    std::string contents;
    char buffer[4096];
    for (;;) {
      const std::size_t n = in.platform().read(fd, buffer, sizeof buffer);
      if (n == 0) break;
      contents.append(buffer, n);
    }
    in.platform().close(fd);
    return Value(std::move(contents));
  });

  in.addNative("writeFile", [](Runtime& in, Args args) -> Value {
    need(in, "writeFile", args, 2);
    std::string path = wantPath(in, "writeFile", args[0]);
    std::string contents = wantString(in, "writeFile", args[1], "contents");
    int fd = in.platform().open(path.c_str(), Platform::OpenMode::Write);
    if (fd == Platform::kInvalidFd) in.fail(messages::kCannotWriteFile + path + "'");
    in.platform().write(fd, contents.data(), contents.size());
    in.platform().close(fd);
    return Value();
  });

  in.addNative("fileExists", [](Runtime& in, Args args) -> Value {
    need(in, "fileExists", args, 1);
    std::string path = wantPath(in, "fileExists", args[0]);
    int fd = in.platform().open(path.c_str(), Platform::OpenMode::Read);
    if (fd == Platform::kInvalidFd) return Value(false);
    in.platform().close(fd);
    return Value(true);
  });

  // Streaming file access for `std.fs`. The handle is an opaque `ptr`; the
  // module owns the `File` class and the free functions, so the low-level
  // names stay out of the everyday surface.
  in.addNative("fsOpen", [](Runtime& in, Args args) -> Value {
    need(in, "fsOpen", args, 2);
    std::string path = wantPath(in, "fsOpen", args[0]);
    std::string mode = wantString(in, "fsOpen", args[1], "mode");
    Platform::OpenMode openMode = Platform::OpenMode::Read;
    std::string verb = "reading";
    if (mode == "r") {
      openMode = Platform::OpenMode::Read;
      verb = "reading";
    } else if (mode == "w") {
      openMode = Platform::OpenMode::Write;
      verb = "writing";
    } else if (mode == "a") {
      openMode = Platform::OpenMode::Append;
      verb = "appending";
    } else {
      in.fail(messages::kFsOpenModeMustBeRWOrA);
    }
    int fd = in.platform().open(path.c_str(), openMode);
    if (fd == Platform::kInvalidFd) {
      in.fail("cannot open file '" + path + "' for " + verb);
    }
    return makePtr(PtrKind::Void, {}, fd);
  });

  in.addNative("fsRead", [](Runtime& in, Args args) -> Value {
    need(in, "fsRead", args, 2);
    PtrObj& handle = wantFileHandle(in, "fsRead", args[0]);
    int64_t count = wantInt(in, "fsRead", args[1], "count");
    if (count == 0) return Value(std::string());
    std::string contents;
    char buffer[4096];
    if (count < 0) {
      for (;;) {
        const std::size_t n = in.platform().read(static_cast<int>(handle.address), buffer,
                                                 sizeof buffer);
        if (n == 0) break;
        contents.append(buffer, n);
      }
    } else {
      while (contents.size() < static_cast<std::size_t>(count)) {
        const std::size_t want = std::min<std::size_t>(
            sizeof buffer, static_cast<std::size_t>(count) - contents.size());
        const std::size_t n =
            in.platform().read(static_cast<int>(handle.address), buffer, want);
        if (n == 0) break;
        contents.append(buffer, n);
      }
    }
    return Value(std::move(contents));
  });

  in.addNative("fsWrite", [](Runtime& in, Args args) -> Value {
    need(in, "fsWrite", args, 2);
    PtrObj& handle = wantFileHandle(in, "fsWrite", args[0]);
    std::string contents = wantString(in, "fsWrite", args[1], "contents");
    in.platform().write(static_cast<int>(handle.address), contents.data(), contents.size());
    return Value(static_cast<int64_t>(contents.size()));
  });

  in.addNative("fsSeek", [](Runtime& in, Args args) -> Value {
    need(in, "fsSeek", args, 3);
    PtrObj& handle = wantFileHandle(in, "fsSeek", args[0]);
    int64_t offset = wantInt(in, "fsSeek", args[1], "offset");
    std::string origin = wantString(in, "fsSeek", args[2], "origin");
    Platform::SeekOrigin whence = Platform::SeekOrigin::Start;
    if (origin == "s") {
      whence = Platform::SeekOrigin::Start;
    } else if (origin == "c") {
      whence = Platform::SeekOrigin::Current;
    } else if (origin == "e") {
      whence = Platform::SeekOrigin::End;
    } else {
      in.fail(messages::kFsSeekOriginMustBeSCOrE);
    }
    if (!in.platform().seek(static_cast<int>(handle.address), offset, whence)) {
      in.fail(messages::kCannotSeekInFile);
    }
    const std::int64_t position = in.platform().tell(static_cast<int>(handle.address));
    if (position < 0) in.fail("cannot read the file position");
    return Value(position);
  });

  in.addNative("fsClose", [](Runtime& in, Args args) -> Value {
    need(in, "fsClose", args, 1);
    PtrObj& handle = wantFileHandle(in, "fsClose", args[0]);
    in.platform().close(static_cast<int>(handle.address));
    handle.released = true;
    return Value();
  });

  in.addNative("fsRemove", [](Runtime& in, Args args) -> Value {
    need(in, "fsRemove", args, 1);
    std::string path = wantPath(in, "fsRemove", args[0]);
    if (!in.platform().remove(path.c_str())) {
      in.fail("cannot remove '" + path + "'");
    }
    return Value();
  });

  in.addNative("fsRename", [](Runtime& in, Args args) -> Value {
    need(in, "fsRename", args, 2);
    std::string from = wantPath(in, "fsRename", args[0], "source path");
    std::string to = wantPath(in, "fsRename", args[1], "destination path");
    if (!in.platform().rename(from.c_str(), to.c_str())) {
      in.fail("cannot rename '" + from + "' to '" + to + "'");
    }
    return Value();
  });

  in.addNative("fsMkdir", [](Runtime& in, Args args) -> Value {
    need(in, "fsMkdir", args, 1);
    std::string path = wantPath(in, "fsMkdir", args[0]);
    if (!in.platform().makeDirectory(path.c_str())) {
      in.fail("cannot create directory '" + path + "'");
    }
    return Value();
  });

  in.addNative("fsRmdir", [](Runtime& in, Args args) -> Value {
    need(in, "fsRmdir", args, 1);
    std::string path = wantPath(in, "fsRmdir", args[0]);
    if (!in.platform().removeDirectory(path.c_str())) {
      in.fail("cannot remove directory '" + path + "'");
    }
    return Value();
  });

  in.addNative("fsList", [](Runtime& in, Args args) -> Value {
    need(in, "fsList", args, 1);
    std::string path = wantPath(in, "fsList", args[0]);
    DirectoryNames names;
    if (!in.platform().listDirectory(path.c_str(), collectDirectoryName, &names)) {
      in.fail("cannot list directory '" + path + "'");
    }
    std::vector<Value> items;
    items.reserve(names.names.size());
    for (std::string& name : names.names) items.emplace_back(std::move(name));
    return Value(makeArray(std::move(items)));
  });

  in.addNative("fsStat", [](Runtime& in, Args args) -> Value {
    need(in, "fsStat", args, 1);
    std::string path = wantPath(in, "fsStat", args[0]);
    Platform::FileInfo info;
    if (!in.platform().fileStat(path.c_str(), info)) {
      in.fail("cannot stat '" + path + "'");
    }
    MapPtr result = makeMap();
    result->set("size", Value(static_cast<int64_t>(info.size)));
    result->set("modified", Value(info.modified));
    result->set("isFile", Value(info.isFile));
    result->set("isDir", Value(info.isDirectory));
    return Value(std::move(result));
  });

  in.addNative("fsCwd", [](Runtime& in, Args args) -> Value {
    need(in, "fsCwd", args, 0);
    char buffer[4096];
    if (!in.platform().currentDirectory(buffer, sizeof buffer)) {
      in.fail(messages::kCannotReadTheCurrentDirectory);
    }
    return Value(std::string(buffer));
  });

  in.addNative("fsChdir", [](Runtime& in, Args args) -> Value {
    need(in, "fsChdir", args, 1);
    std::string path = wantPath(in, "fsChdir", args[0]);
    if (!in.platform().changeDirectory(path.c_str())) {
      in.fail("cannot change to directory '" + path + "'");
    }
    return Value();
  });

  // Dynamic FFI (BACKLOG §20 item 10). `dlopen(path)` opens a shared library
  // and returns an opaque handle; `dlopen()` -- or `dlopen(nil)` -- opens the
  // running process, whose symbols are the ones an `extern "C"` declaration
  // already resolves against. `dlsym(handle, name)` returns the symbol's
  // address as a `ptr`. A failure raises with the loader's own message, so
  // `pcall` can recover and a program can see why instead of getting a nil that
  // hides the difference between "no such library" and "no such symbol".
  in.addNative("dlopen", [](Runtime& in, Args args) -> Value {
    needBetween(in, "dlopen", args, 0, 1);
    std::string path;
    const char* requested = nullptr;
    if (!args.empty() && !args[0].isNil()) {
      path = wantPath(in, "dlopen", args[0], "library path");
      requested = path.c_str();
    }
    void* handle = in.platform().openLibrary(requested);
    if (handle == nullptr) {
      in.fail("dlopen() cannot open " +
              (requested != nullptr ? "'" + path + "'" : std::string("the running process")) +
              ": " + in.platform().libraryError());
    }
    return makePtr(PtrKind::Void, {}, static_cast<int64_t>(reinterpret_cast<intptr_t>(handle)));
  });

  in.addNative("dlsym", [](Runtime& in, Args args) -> Value {
    need(in, "dlsym", args, 2);
    const int64_t handle = wantAddress(in, "dlsym", args[0]);
    std::string symbol = wantString(in, "dlsym", args[1], "symbol");
    if (symbol.empty()) in.fail("dlsym() symbol must not be empty");
    if (symbol.find('\0') != std::string::npos) {
      in.fail("dlsym() symbol must not contain a NUL byte");
    }
    void* address = in.platform().lookupInLibrary(
        reinterpret_cast<void*>(static_cast<intptr_t>(handle)), symbol.c_str());
    if (address == nullptr) {
      in.fail(messages::kDlsymCannotResolve + symbol + "': " + in.platform().libraryError());
    }
    return makePtr(PtrKind::Void, {}, static_cast<int64_t>(reinterpret_cast<intptr_t>(address)));
  });

  // `cfn(address, signature, name?)` turns an address into a callable. The
  // signature is the C prototype the compiler reads from an `extern "C"`
  // declaration (`"double(double,double)"`), so a dynamic call is validated by
  // `validateSignature` and marshalled by the same thunks a static one is.
  // `name` only labels the value in errors and `repr`; it defaults to "cfn".
  in.addNative("cfn", [](Runtime& in, Args args) -> Value {
    needBetween(in, "cfn", args, 2, 3);
    const int64_t address = wantAddress(in, "cfn", args[0]);
    const std::string signature = wantString(in, "cfn", args[1], "signature");
    const std::string name = args.size() > 2 ? wantString(in, "cfn", args[2], "name") : "cfn";
    ffi::DynamicSignature parsed;
    std::string problem;
    if (!ffi::parseSignature(signature, parsed, problem)) {
      in.fail("cfn() signature '" + signature + "' is not valid: " + problem);
    }
    problem = ffi::validateSignature(parsed.params, parsed.returnType, parsed.variadic);
    if (!problem.empty()) {
      in.fail("cfn() signature '" + signature + "' cannot cross the C boundary: " + problem);
    }
    if (address == 0) in.fail("cfn() cannot bind '" + name + "' at address 0");
    return ffi::makeExternNative(in, name, reinterpret_cast<void*>(static_cast<intptr_t>(address)),
                                 parsed.params, parsed.returnType, parsed.variadic);
  });

  in.addNative("range", [](Runtime& in, Args args) -> Value {
    needBetween(in, "range", args, 1, 2);
    int64_t start = 0;
    int64_t end = 0;
    if (args.size() == 1) {
      end = wantInt(in, "range", args[0], "end");
    } else {
      start = wantInt(in, "range", args[0], "start");
      end = wantInt(in, "range", args[1], "end");
    }
    return Value(makeRange(start, end, false));
  });

  // Private helper for range literals (`a..b` / `a..=b`). Keeping the bounds
  // check here gives the same messages::kRangeBoundsMustBeIntegers diagnostic as
  // the interpreter, at the call site's line/column.
  in.addNative("$range", [](Runtime& in, Args args) -> Value {
    need(in, "$range", args, 3);
    if (!args[0].isInt() || !args[1].isInt()) {
      in.fail(messages::kRangeBoundsMustBeIntegers);
    }
    return Value(makeRange(args[0].asInt(), args[1].asInt(), args[2].truthy()));
  });

  // Private helper for `a!!` (PHASE 6.5). Raises when the operand is nil and
  // returns it unchanged otherwise, so a non-null assertion is one call.
  in.addNative("$nonNull", [](Runtime& in, Args args) -> Value {
    need(in, "$nonNull", args, 1);
    if (args[0].isNil()) in.fail(messages::kUnexpectedNilNonNullAssertionFailed);
    return args[0];
  });
  // The async scheduler's idle wait (PHASE 11.2.6c). `$wait(fds, timeoutMs)`
  // blocks until one of the descriptors is readable or the timeout elapses
  // (-1 waits without a bound, 0 only polls) and reports whether one became
  // ready. An item is a file handle or a raw `int` descriptor, so a socket
  // binding can share the hook. An empty set makes it a sleep, which is the
  // timer half of the same call: while the scheduler is parked nothing else can
  // become ready, so "wait for I/O" and "wait for the clock" are one primitive.
  // The answer is a bool rather than the ready handles because the drain loop
  // only asks "may I run again", and a bool keeps the AOT backend from
  // allocating a result array in the middle of a park. The name is
  // compiler-private -- no program can spell it -- and the prelude's drain loop
  // is its only caller.
  in.addNative("$wait", [](Runtime& in, Args args) -> Value {
    need(in, "$wait", args, 2);
    if (!args[0].isArray()) {
      in.fail(messages::kWaitExpectsAnArrayOfFileHandlesOrDescriptors);
    }
    constexpr std::size_t kMaxWaitDescriptors = 64;
    const int64_t timeout = wantInt(in, "$wait", args[1], "timeout");
    const auto& items = args[0].arr().items;
    if (items.size() > kMaxWaitDescriptors) {
      in.fail(messages::kWaitCannotWaitOnMoreThan64Descriptors);
    }
    std::vector<std::int64_t> fds;
    fds.reserve(items.size());
    for (const auto& item : items) {
      // A file handle wraps a descriptor; a socket binding already has the
      // raw descriptor and passes the int directly.
      if (item.isInt()) {
        // A socket handle is a 64-bit SOCKET on Windows; keep the full value.
        fds.push_back(item.asInt());
      } else {
        fds.push_back(wantFileHandle(in, "$wait", item).address);
      }
    }
    // The platform writes one entry per ready descriptor, so the buffer is
    // sized for the whole set even though the answer only reports whether any
    // of them became ready.
    std::vector<std::int64_t> ready(fds.size() + 1);
    const int clamped = timeout < 0 ? -1 : static_cast<int>(std::min<int64_t>(timeout, INT_MAX));
    const int count = in.platform().waitReadable(fds.empty() ? nullptr : fds.data(), fds.size(),
                                                 clamped, ready.data());
    if (count < 0) in.fail("wait() needs a file system");
    return Value(count > 0);
  });
  // Private helper the class desugaring calls to attach a class identity and
  // its method table to the instance map (PHASE 12). Methods live outside
  // `entries`, so iteration, `len` and printing see fields only.
  in.addNative("$setClass", [](Runtime& in, Args args) -> Value {
    need(in, "$setClass", args, 3);
    if (!args[0].isMap()) in.fail(messages::kSetClassExpectsAMapInstance);
    if (!args[1].isStr()) in.fail(messages::kSetClassExpectsAClassNameString);
    if (!args[2].isMap()) in.fail(messages::kSetClassExpectsAMethodMap);
    args[0].map().className = args[1].asStr();
    args[0].map().methods = args[2].mapPtr();
    return Value();
  });

  // Private helper for slice literals (`obj[start:end:step]`). A nil bound
  // means "from the start" / "to the end"; a negative bound counts from the
  // end; a nil step means 1 and a negative step walks backwards. The bounds are
  // clamped to the valid range following Python's rule, so the four forms
  // (`[:]`, `[a:]`, `[:b]`, `[a:b]`, `[::s]`, ...) share one code path.
  // Strings slice by UTF-8 character. Keeping the bounds check here gives the
  // diagnostic at the slice's line/column.
  in.addNative("$slice", [](Runtime& in, Args args) -> Value {
    need(in, "$slice", args, 4);
    // The receiver type is checked first: a value that cannot be sliced is the
    // primary error, so `n["a":"b"]` on an int reports "cannot slice 'int'"
    // rather than complaining about the bound's type.
    if (!args[0].isArray() && !args[0].isStr()) {
      in.fail(std::string("cannot slice a value of type '") + args[0].typeName() + "'");
    }
    // A nil bound is "not given"; an integer is the bound (negative counts
    // from the end). The two are kept distinct so `s[-3:]` is not read as
    // "no start".
    auto bound = [&](const Value& value, const char* what, bool& present) -> int64_t {
      if (value.isNil()) {
        present = false;
        return 0;
      }
      if (!value.isInt()) in.fail(std::string("slice ") + what + " must be an integer");
      present = true;
      return value.asInt();
    };
    bool hasStart = false;
    bool hasEnd = false;
    bool hasStep = false;
    int64_t start = bound(args[1], "start", hasStart);
    int64_t end = bound(args[2], "end", hasEnd);
    int64_t step = bound(args[3], "step", hasStep);
    if (!hasStep) step = 1;
    if (step == 0) in.fail(messages::kSliceStepMustNotBeZero);

    // The selected indices, following Python's slice rule. For a positive step
    // the defaults are `0`/`length`; for a negative step they are `length - 1`
    // and `-1`, and the clamp bounds differ, so a reverse slice stops at index
    // 0 and never wraps.
    auto indices = [&](int64_t length) {
      int64_t lower = step > 0 ? 0 : -1;
      int64_t upper = step > 0 ? length : length - 1;
      auto clamp = [&](int64_t value, bool present, bool isStart) -> int64_t {
        if (!present) {
          if (isStart) return step > 0 ? lower : upper;
          return step > 0 ? upper : lower;
        }
        if (value < 0) value += length;
        if (value < lower) value = lower;
        if (value > upper) value = upper;
        return value;
      };
      int64_t from = clamp(start, hasStart, true);
      int64_t to = clamp(end, hasEnd, false);
      std::vector<int64_t> out;
      if (step > 0) {
        for (int64_t i = from; i < to; i += step) out.push_back(i);
      } else {
        for (int64_t i = from; i > to; i += step) out.push_back(i);
      }
      return out;
    };

    if (args[0].isArray()) {
      const auto& items = args[0].arr().items;
      std::vector<Value> out;
      for (int64_t index : indices(static_cast<int64_t>(items.size()))) {
        out.push_back(items[static_cast<size_t>(index)]);
      }
      return Value(makeArray(std::move(out)));
    }
    if (args[0].isStr()) {
      // The code-point table is built once per string, so slicing a document
      // token by token is linear instead of rescanning the whole text for
      // every slice (the shape that made a JSON parse quadratic).
      const StringObj& str = args[0].str();
      std::string out;
      for (int64_t index : indices(static_cast<int64_t>(str.length()))) {
        out += str.charAt(index);
      }
      return Value(std::move(out));
    }
    in.fail(std::string("cannot slice a value of type '") + args[0].typeName() + "'");
  });

  // ----------------------------------------------------------- FFI pointers
  //
  // A `ptr`/`cstring` is an opaque handle (PHASE 6.6): the program never sees a
  // machine address, only a value it can pass to a `native fn`/`extern "C"`
  // declaration and read back. The host owns the storage. These builtins are
  // the whole marshalling surface available in the development engine; the AOT
  // backend (PHASE 7) lowers the same handles to real C pointers.

  // Builds a C string (`const char *`) from a Oskel string: the bytes plus a
  // terminating NUL, exactly what C expects.
  in.addNative("cstring", [](Runtime& in, Args args) -> Value {
    need(in, "cstring", args, 1);
    std::string text = wantString(in, "cstring", args[0]);
    std::vector<char> bytes(text.begin(), text.end());
    bytes.push_back('\0');
    return makePtr(PtrKind::CString, std::move(bytes));
  });

  // Allocates a zero-initialised byte buffer of `size` bytes and returns a
  // handle to it. This is the owned storage `loadByte`/`storeByte` work on.
  in.addNative("buffer", [](Runtime& in, Args args) -> Value {
    need(in, "buffer", args, 1);
    int64_t size = wantInt(in, "buffer", args[0], "size");
    if (size < 0) in.fail(messages::kBufferSizeMustNotBeNegative);
    return makePtr(PtrKind::Buffer, std::vector<char>(static_cast<size_t>(size), '\0'));
  });

  // The explicit unsafe boundary of `std.mem`: a borrowed `void *` into a
  // buffer at `offset`, for a C call that writes a subrange in place. The
  // returned handle owns nothing, so `free` on it only retires that handle.
  in.addNative("bufferPtrAt", [](Runtime& in, Args args) -> Value {
    need(in, "bufferPtrAt", args, 2);
    PtrObj& pointer = wantPtr(in, "bufferPtrAt", args[0], "value");
    int64_t offset = wantInt(in, "bufferPtrAt", args[1], "offset");
    if (pointer.kind != PtrKind::Buffer) in.fail(messages::kBufferPtrAtNeedsABuffer);
    if (offset < 0 || offset >= static_cast<int64_t>(pointer.bytes.size())) {
      in.fail(messages::kBufferPtrAtOffsetIsOutOfRange);
    }
    auto address = reinterpret_cast<int64_t>(pointer.bytes.data() + offset);
    return makePtr(PtrKind::Void, {}, address);
  });

  // Reads a `cstring`/`buffer` handle back as a Oskel string. A `cstring` stops
  // at the first NUL, like C; a buffer yields all its bytes.
  in.addNative("cstr", [](Runtime& in, Args args) -> Value {
    need(in, "cstr", args, 1);
    PtrObj& pointer = wantPtr(in, "cstr", args[0]);
    const std::vector<char>& bytes = pointer.bytes;
    if (pointer.kind == PtrKind::CString) {
      auto end = bytes.begin();
      while (end != bytes.end() && *end != '\0') ++end;
      return Value(std::string(bytes.begin(), end));
    }
    return Value(std::string(bytes.begin(), bytes.end()));
  });

  // The C library's per-thread error slot: the out-of-band channel every C
  // function reports failure through. `errno` is a macro over a function that
  // returns the slot's address, not a symbol, so no `extern "C"` declaration
  // can reach it; and that function's name differs per C library, so the
  // compiler -- which knows the target -- binds it instead of a module
  // (`std.clib` is the documented surface over these two). The slot is read
  // after a call that failed: C never clears it on success.
  in.addNative("cErrno", [](Runtime& in, Args args) -> Value {
    need(in, "cErrno", args, 0);
    return Value(static_cast<int64_t>(errno));
  });

  // The other direction: a callback that has to tell C it failed returns the
  // error convention its caller documents and leaves the reason here.
  in.addNative("cSetErrno", [](Runtime& in, Args args) -> Value {
    need(in, "cSetErrno", args, 1);
    errno = static_cast<int>(wantInt(in, "cSetErrno", args[0]));
    return Value();
  });

  // Reads a C pointer stored at `offset` inside a `cstring`/`buffer` and copies
  // the NUL-terminated text it points at. This is how an event union exposes a
  // `const char *` field (`SDL_TextInputEvent.text`) to the development engine;
  // the AOT backend lowers the same builtin to a raw load plus `strNew`.
  in.addNative("cstrAt", [](Runtime& in, Args args) -> Value {
    need(in, "cstrAt", args, 2);
    PtrObj& pointer = wantPtr(in, "cstrAt", args[0], "buffer");
    int64_t offset = wantInt(in, "cstrAt", args[1], "offset");
    if (pointer.kind == PtrKind::Void) {
      in.fail(messages::kCstrAtNeedsACstringOrBuffer);
    }
    if (offset < 0 || static_cast<std::size_t>(offset) + 8 > pointer.bytes.size()) {
      in.fail("cstrAt() offset " + std::to_string(offset) + messages::kIsOutOfRangeFragment);
    }
    std::uint64_t address = 0;
    for (int i = 0; i < 8; ++i) {
      address |= static_cast<std::uint64_t>(static_cast<unsigned char>(pointer.bytes[offset + i]))
                 << (8 * i);
    }
    if (address == 0) {
      return Value(std::string());
    }
    return Value(std::string(reinterpret_cast<const char*>(address)));
  });

  // Number of bytes a handle owns: a `cstring` counts up to (not including) the
  // NUL, a buffer counts all its bytes, a `void *` has no size.
  in.addNative("byteLen", [](Runtime& in, Args args) -> Value {
    need(in, "byteLen", args, 1);
    PtrObj& pointer = wantPtr(in, "byteLen", args[0]);
    if (pointer.kind == PtrKind::Void) return Value(static_cast<int64_t>(0));
    size_t length = pointer.bytes.size();
    if (pointer.kind == PtrKind::CString && length > 0 && pointer.bytes.back() == '\0') {
      --length;  // the terminator is not part of the text
    }
    return Value(static_cast<int64_t>(length));
  });

  // Reads one byte (0-255) at `index`. Bounds-checked, so a bad index is a
  // runtime error rather than a wild read.
  in.addNative("loadByte", [](Runtime& in, Args args) -> Value {
    need(in, "loadByte", args, 2);
    PtrObj& pointer = wantPtr(in, "loadByte", args[0], "value");
    int64_t index = wantInt(in, "loadByte", args[1], "index");
    if (pointer.kind == PtrKind::Void) in.fail(messages::kLoadByteNeedsACstringOrBuffer);
    if (index < 0 || static_cast<size_t>(index) >= pointer.bytes.size()) {
      in.fail(messages::kLoadByteIndexFragment + std::to_string(index) +
              messages::kIsOutOfRangeFragment);
    }
    return Value(static_cast<int64_t>(static_cast<unsigned char>(pointer.bytes[index])));
  });

  // Writes one byte (0-255) at `index`. A `cstring` is read-only, like C's
  // `const char *`, so only a buffer accepts a store.
  in.addNative("storeByte", [](Runtime& in, Args args) -> Value {
    need(in, "storeByte", args, 3);
    PtrObj& pointer = wantPtr(in, "storeByte", args[0], "value");
    int64_t index = wantInt(in, "storeByte", args[1], "index");
    int64_t byte = wantInt(in, "storeByte", args[2], "byte");
    if (pointer.kind != PtrKind::Buffer) {
      in.fail(messages::kStoreByteNeedsABufferACstringIsReadOnly);
    }
    if (index < 0 || static_cast<size_t>(index) >= pointer.bytes.size()) {
      in.fail(messages::kStoreByteIndexFragment + std::to_string(index) +
              messages::kIsOutOfRangeFragment);
    }
    if (byte < 0 || byte > 255) in.fail(messages::kStoreByteByteMustBeIn0255);
    pointer.bytes[index] = static_cast<char>(byte);
    return Value();
  });

  // Wraps an integer a native returned (a `size_t`/`void *` token) in a handle,
  // and reads the token back. The token is opaque: the program cannot turn it
  // into a dereferenceable address.
  in.addNative("intToPtr", [](Runtime& in, Args args) -> Value {
    need(in, "intToPtr", args, 1);
    int64_t token = wantInt(in, "intToPtr", args[0], "token");
    return makePtr(PtrKind::Void, {}, token);
  });
  in.addNative("ptrToInt", [](Runtime& in, Args args) -> Value {
    need(in, "ptrToInt", args, 1);
    PtrObj& pointer = wantPtr(in, "ptrToInt", args[0]);
    return Value(pointer.address);
  });

  // Releases the handle's storage. A later use is a runtime error, so a
  // double-free or a use-after-free is caught instead of corrupting memory.
  in.addNative("free", [](Runtime& in, Args args) -> Value {
    need(in, "free", args, 1);
    if (!args[0].isPtr()) {
      in.fail(std::string("free() expects a pointer, got '") + args[0].typeName() + "'");
    }
    PtrObj& pointer = args[0].ptr();
    if (pointer.released) in.fail(messages::kFreeUsedAPointerAfterItWasFreed);
    pointer.released = true;
    pointer.bytes.clear();
    pointer.bytes.shrink_to_fit();
    return Value();
  });

  // ------------------------------------------------------------ threads
  //
  // These names back `std.thread`. They are registered here, beside the other
  // host bindings, so the AOT parity check sees them; the AOT backend rejects
  // the module by name until it grows a thread runtime.
  in.addNative("threadStart", [](Runtime& in, Args args) -> Value {
    need(in, "threadStart", args, 2);
    if (!args[0].isFunc()) {
      in.fail(std::string("threadStart() expects a function, got '") + args[0].typeName() + "'");
    }
    if (!args[1].isArray()) {
      in.fail(std::string("threadStart() expects an argument array, got '") + args[1].typeName() +
              "'");
    }
    const auto& items = args[1].arr().items;
    std::vector<Value> callArgs(items.begin(), items.end());
    return Value(in.threadStart(args[0], std::move(callArgs)));
  });

  in.addNative("threadJoin", [](Runtime& in, Args args) -> Value {
    need(in, "threadJoin", args, 1);
    return in.threadJoin(wantInt(in, "threadJoin", args[0], "thread id"));
  });

  in.addNative("threadIsAlive", [](Runtime& in, Args args) -> Value {
    need(in, "threadIsAlive", args, 1);
    return Value(in.threadIsAlive(wantInt(in, "threadIsAlive", args[0], "thread id")));
  });

  in.addNative("threadYield", [](Runtime& in, Args args) -> Value {
    need(in, "threadYield", args, 0);
    in.threadYield();
    return Value();
  });

  in.addNative("threadSleep", [](Runtime& in, Args args) -> Value {
    need(in, "threadSleep", args, 1);
    in.threadSleep(wantInt(in, "threadSleep", args[0], "milliseconds"));
    return Value();
  });

  in.addNative("threadCurrentId", [](Runtime& in, Args args) -> Value {
    need(in, "threadCurrentId", args, 0);
    return Value(in.threadCurrentId());
  });

  in.addNative("mutexCreate", [](Runtime& in, Args args) -> Value {
    need(in, "mutexCreate", args, 0);
    return Value(in.mutexCreate());
  });

  in.addNative("mutexLock", [](Runtime& in, Args args) -> Value {
    need(in, "mutexLock", args, 1);
    in.mutexLock(wantInt(in, "mutexLock", args[0], "mutex id"));
    return Value();
  });

  in.addNative("mutexUnlock", [](Runtime& in, Args args) -> Value {
    need(in, "mutexUnlock", args, 1);
    in.mutexUnlock(wantInt(in, "mutexUnlock", args[0], "mutex id"));
    return Value();
  });

  in.addNative("channelCreate", [](Runtime& in, Args args) -> Value {
    need(in, "channelCreate", args, 1);
    return Value(in.channelCreate(wantInt(in, "channelCreate", args[0], "capacity")));
  });

  in.addNative("channelSend", [](Runtime& in, Args args) -> Value {
    need(in, "channelSend", args, 2);
    in.channelSend(wantInt(in, "channelSend", args[0], "channel id"), args[1]);
    return Value();
  });

  in.addNative("channelReceive", [](Runtime& in, Args args) -> Value {
    need(in, "channelReceive", args, 1);
    return in.channelReceive(wantInt(in, "channelReceive", args[0], "channel id"));
  });

  in.addNative("channelClose", [](Runtime& in, Args args) -> Value {
    need(in, "channelClose", args, 1);
    in.channelClose(wantInt(in, "channelClose", args[0], "channel id"));
    return Value();
  });
}
