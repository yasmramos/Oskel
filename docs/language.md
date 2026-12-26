# Oskel Language Reference

Language version: **0.8.0**

This guide describes the syntax and semantics of Oskel as implemented by the compiler and the register-based VM included in this repository.

## Implementation status

The language surface this reference documents is implemented on the development engine (`oskel`) in full. The native (AOT) backend and the JIT lag behind it, and the gaps are listed in §16:

| Area | Development engine (`oskel`) | AOT backend (`oskelc` / `oskel build`) |
| --- | --- | --- |
| Language core: functions, closures, control flow, collections | ✅ | ✅ (subset the lowerer covers) |
| Types, nullability, `struct`, `class`, `enum`, variadics, `import`, `switch`, `match`, `defer` (PHASE 6.5/6.8/6.9/6.10.1) | ✅ | ✅ (all are compile-time; `struct`/`class` are erased, `enum` members fold to `LOADK`, `switch`/`defer` lower to existing opcodes) |
| Generic functions and structs (post-1.0, type erasure) | ✅ explicit and inferred type arguments, substituted signature checks | ✅ erased before lowering; no new opcode |
| `async fn` / `await` / `spawn` / `yield` / `cancel` / `sleep` / `awaitReady` (PHASE 11.2.6d) | 🔶 real suspension for straight-line bodies, `if`, loops, `switch`, `defer`, `try` and ternary branches; cancellation, a parking timer, descriptor readiness and asynchronous socket reads | 🔶 same surface (future and task frames are maps built with existing opcodes; the drain loop parks in the `entry.wait` hook, `poll(2)` on Linux/macOS, `WSAPoll` on Windows; `std.internal.net_async` is hosted) |
| `native fn` (PHASE 6.5) | ✅ | 🔶 only for the curated stubs the backend seeds; anything else fails the build (PHASE 7f) |
| FFI with C (PHASE 6.6) | ✅ | 🔶 `--mode hosted` only, because a freestanding image has no host to resolve a symbol against (§16); scalars, `cstring`/`ptr`, structs by value, C variadics and callbacks on x86-64 (PHASE 7f, §4.5) |
| `asm fn` (PHASE 13) | ✅ | 🔶 x86-64 AOT only; the VM traps and WebAssembly rejects a used declaration |
| Safe memory (`std.mem`, PHASE 14.1–14.3) | ✅ `Buffer`/`Span`/`CString`, `Reader`/`Writer`, `f32`/`f64` accessors and the borrowed `ptrAt`/`Span.ptr` boundary | ✅ pure Oskel over the pointer and bit-cast builtins; WebAssembly too |
| Dynamic FFI (`std.ffi`, BACKLOG §6 item 46) | ✅ `dlopen`/`dlsym`/`cfn` and the named layer over them (§12.8.4) | ✅ all three in a **hosted** image (Linux, macOS x86-64, Windows; a `cfn` signature must be a string constant); a freestanding image, WebAssembly and arm64 do not bind the loader (exit 65 / 70) |

| Error values, `pcall`, `try`/`catch`, unions, `@MustUse`, `@Deprecated` (PHASE 6.7) | ✅ | ✅ `error` values, `try`/`catch` and `pcall` (PHASE 7c.5c/7c.5d); a raised error with no active `pcall` exits 70 |
| JIT (PHASE 8) | 🔶 scalar leaf protos and loops over `nil`/`bool`/`int`/`float`/`double` (slices 1-8) | — (never) |

## Table of contents

1. [Execution model](#1-execution-model)
   - [1.1 Program entry point](#11-program-entry-point)
2. [Lexical structure](#2-lexical-structure)
   - [2.1 Comments](#21-comments)
   - [2.2 Identifiers and reserved words](#22-identifiers-and-reserved-words)
   - [2.3 Numbers](#23-numbers)
   - [2.4 Strings](#24-strings)
   - [2.5 Interpolation](#25-interpolation)
   - [2.6 Documentation comments](#26-documentation-comments)
3. [Data types](#3-data-types)
   - [3.1 Truthiness](#31-truthiness)
   - [3.2 Equality](#32-equality)
   - [3.3 Mutability and references](#33-mutability-and-references)
4. [Variables and scope](#4-variables-and-scope)
   - [4.1 Declaration](#41-declaration)
   - [4.2 Block scope](#42-block-scope)
   - [4.3 Assignment](#43-assignment)
   - [4.4 Function declarations](#44-function-declarations)
   - [4.5 Type annotations](#45-type-annotations)
   - [4.6 `struct`](#46-struct)
   - [4.6.1 Generics](#461-generics)
   - [4.7 `class`](#47-class)
   - [4.7.1 `extends` and `super`](#471-extends-and-super)
   - [4.7.2 `interface` and `trait`](#472-interface-and-trait)
   - [4.8 `enum`](#48-enum)
   - [4.9 `async fn`, `await`, `spawn`, `yield`, `cancel` and `sleep` (partial)](#49-async-fn-await-spawn-yield-cancel-and-sleep-partial)
5. [Operators](#5-operators)
   - [5.1 Precedence](#51-precedence)
   - [5.2 Arithmetic](#52-arithmetic)
   - [5.3 Comparison](#53-comparison)
   - [5.4 Equality](#54-equality)
   - [5.5 Logical](#55-logical)
   - [5.6 Bitwise](#56-bitwise)
   - [5.7 Membership](#57-membership)
   - [5.8 Ternary](#58-ternary)
   - [5.8.1 Null-safe operators](#581-null-safe-operators)
   - [5.9 Assignment](#59-assignment)
   - [5.10 Increment and decrement](#510-increment-and-decrement)
6. [Statements](#6-statements)
   - [6.1 Expression statements](#61-expression-statements)
   - [6.2 Blocks](#62-blocks)
   - [6.3 `if` / `else`](#63-if-else)
   - [6.4 `while` and `do`/`while`](#64-while-and-dowhile)
   - [6.5 Classic `for`](#65-classic-for)
   - [6.6 `for ... in`](#66-for-in)
   - [6.7 `break` and `continue`](#67-break-and-continue)
   - [6.8 `return`](#68-return)
   - [6.9 Function declarations](#69-function-declarations)
   - [6.10 `switch`](#610-switch)
   - [6.10.1 `match`](#6101-match)
   - [6.11 `defer`](#611-defer)
7. [Functions and closures](#7-functions-and-closures)
   - [7.1 Declarations and calls](#71-declarations-and-calls)
   - [7.2 Lambdas](#72-lambdas)
   - [7.3 Recursive lambdas](#73-recursive-lambdas)
   - [7.4 Closures](#74-closures)
   - [7.5 Recursion and depth](#75-recursion-and-depth)
   - [7.6 `native fn`](#76-native-fn)
   - [7.6.1 `asm fn`](#761-asm-fn)
   - [7.7 `@MustUse`](#77-mustuse)
   - [7.7.1 `@Deprecated`](#771-deprecated)
   - [7.7.2 `@Public`](#772-public)
   - [7.7.3 `@Override`](#773-override)
   - [7.8 User-defined annotations](#78-user-defined-annotations)
8. [Arrays](#8-arrays)
   - [8.1 Literals and indexes](#81-literals-and-indexes)
   - [8.2 Members](#82-members)
   - [8.3 Array methods](#83-array-methods)
9. [Strings](#9-strings)
   - [9.1 String methods](#91-string-methods)
10. [Maps](#10-maps)
   - [10.1 Literals](#101-literals)
   - [10.2 Access and assignment](#102-access-and-assignment)
   - [10.3 Members and collisions with methods](#103-members-and-collisions-with-methods)
   - [10.4 Map methods](#104-map-methods)
11. [Ranges](#11-ranges)
   - [11.1 Syntax](#111-syntax)
   - [11.2 Operations](#112-operations)
12. [Standard library](#12-standard-library)
   - [12.1 Console and input](#121-console-and-input)
   - [12.2 Types and conversion](#122-types-and-conversion)
   - [12.3 Math](#123-math)
   - [12.4 Randomness and time](#124-randomness-and-time)
   - [12.5 Utilities](#125-utilities)
   - [12.6 Files](#126-files)
   - [12.7 Assertions and control](#127-assertions-and-control)
   - [12.8 FFI pointers](#128-ffi-pointers)
   - [12.8.1 `std.mem` — safe memory buffers](#1281-stdmem-safe-memory-buffers)
   - [12.8.2 `std.thread` — OS threads, mutexes and channels](#1282-stdthread-os-threads-mutexes-and-channels)
   - [12.8.3 `std.clib` — the C error surface](#1283-stdclib-the-c-error-surface)
   - [12.8.4 Dynamic FFI: `dlopen`, `dlsym` and `cfn`](#1284-dynamic-ffi-dlopen-dlsym-and-cfn)
   - [12.9 JSON](#129-json)
   - [12.10 Dates and time](#1210-dates-and-time)
   - [12.11 Paths](#1211-paths)
   - [12.12 Collections](#1212-collections)
   - [12.13 Text](#1213-text)
   - [12.13.1 ASCII character classification](#12131-ascii-character-classification)
   - [12.14 I/O](#1214-io)
   - [12.15 Filesystem](#1215-filesystem)
   - [12.16 Process and system](#1216-process-and-system)
   - [12.17 Bytes and binary codecs](#1217-bytes-and-binary-codecs)
   - [12.18 Exact decimals](#1218-exact-decimals)
   - [12.19 CSV](#1219-csv)
   - [12.20 Hashing](#1220-hashing)
   - [12.21 UUIDs](#1221-uuids)
   - [12.22 URLs](#1222-urls)
   - [12.23 Command-line arguments](#1223-command-line-arguments)
   - [12.24 Logging](#1224-logging)
   - [12.25 Semantic versions](#1225-semantic-versions)
   - [12.26 Terminal styling](#1226-terminal-styling)
   - [12.27 SQLite](#1227-sqlite)
   - [12.28 Network addresses](#1228-network-addresses)
   - [12.28.1 Hosted POSIX TCP sockets](#12281-hosted-posix-tcp-sockets)
   - [12.28.2 Asynchronous socket reads](#12282-asynchronous-socket-reads)
   - [12.29 Testing](#1229-testing)
   - [12.30 HTTP messages](#1230-http-messages)
   - [12.31 HTTP client and server](#1231-http-client-and-server)
   - [12.32 Regular expressions](#1232-regular-expressions)
   - [12.33 TOML](#1233-toml)
   - [12.34 Statistics](#1234-statistics)
   - [12.35 Randomness and sampling](#1235-randomness-and-sampling)
   - [12.36 INI files](#1236-ini-files)
   - [12.37 Glob patterns](#1237-glob-patterns)
   - [12.38 SQL text](#1238-sql-text)
   - [12.39 Database API](#1239-database-api)
   - [12.40 Compression](#1240-compression)
   - [12.41 Zstandard](#1241-zstandard)
   - [12.42 ZIP archives](#1242-zip-archives)
   - [12.43 Tar archives](#1243-tar-archives)
   - [12.44 Text encodings](#1244-text-encodings)
   - [12.45 XML](#1245-xml)
13. [Errors and diagnostics](#13-errors-and-diagnostics)
   - [13.1 Recovering from an error: `pcall`](#131-recovering-from-an-error-pcall)
   - [13.2 Errors as values](#132-errors-as-values)
   - [13.3 Propagating and recovering: `try` and `catch`](#133-propagating-and-recovering-try-and-catch)
14. [REPL](#14-repl)
15. [Command line](#15-command-line)
   - [15.1 Script arguments](#151-script-arguments)
16. [Known limitations](#16-known-limitations)
17. [Complete example](#17-complete-example)
18. [Modules and `import`](#18-modules-and-import)
   - [18.1 The four forms](#181-the-four-forms)
   - [18.2 What a module exports](#182-what-a-module-exports)
   - [18.3 Conflict detection](#183-conflict-detection)
   - [18.4 Module resolution](#184-module-resolution)
   - [18.5 Example](#185-example)
   - [18.6 Class modules](#186-class-modules)
   - [18.7 `export fn`: an entry point for a C caller](#187-export-fn-an-entry-point-for-a-c-caller)
19. [File extensions](#19-file-extensions)
   - [19.1 The `.oskc` image](#191-the-oskc-image)

---

## 1. Execution model

A Oskel program is a UTF-8 text file (extension `.oskl`). The pipeline is:

1. **Lexer**: turns the text into tokens.
2. **Parser**: builds an AST with a recursive-descent parser and operator precedence.
3. **Compiler**: translates the AST to bytecode (41 opcodes today, register-based, under a hard budget of 50).
4. **VM**: executes the bytecode.

The AST is never executed: the `oskel` executable compiles source to bytecode and runs it on the register-based VM. The compiler and the VM implement the whole language surface this reference documents — functions, closures and control flow, collections, the type system with nullability, `struct` and `class` (PHASE 6.5/6.8), FFI with C (PHASE 6.6) and error values with `pcall`, `try`/`catch`, unions and `@MustUse` (PHASE 6.7). The AOT backend (PHASE 7) compiles the same source to a native binary through `oskelc` (also reachable as `oskel build`); §16 lists the host- and target-specific limits.

A program runs in one of two modes. A file with a top-level `fn main` is a
**program**: its top-level statements run first and then `main` is called once
(§1.1). A file without one is a **script** and runs from top to bottom in the
global scope. Simple statements end with `;`. A declaration or a statement with a block (`if`, `while`, `for`, `fn`, `struct`, `class`, `enum`, `interface`, `switch`, `match`) ends at its closing `}`: the brace already terminated it, so a `;` after it is an error. The `;` after an **expression body** (`fn double(n: int): int => n * 2`) is optional, exactly like the brace (design decision D17): nothing else ends the expression, so a program whose next line continues it with `(`, `[` or an operator keeps the `;`, and the formatter always writes it.

```oskel
let a = 1;
if (a == 1) {
  print("one");
}
```

An expression that happens to end in `}` is an ordinary statement and keeps its `;`: `let p = Point { x: 1 };` and `let f = () => { 0 };` are correct.

A file may start with a `#!...` line (shebang); the lexer ignores it.

### 1.1 Program entry point

A file may declare a top-level `fn main`. When it does, the compiler calls it
automatically at the end of the top level, after every global initialiser and
top-level statement, so the program does not write `main();` itself:

```oskel
fn main(): void {
  print("hello");
}
```

`main` takes no parameters or a single `array` parameter, which receives
`args()`:

```oskel
fn main(args: array): void {
  print(len(args));
}
```

The model is dual. A file **without** a top-level `fn main` is a script and its
statements run from top to bottom. A file **with** one runs its top-level
statements first and then `main`, so both styles are valid and can be mixed:

```oskel
print("set up");

fn main(): void {
  print("run");
}
```

The automatic call is skipped when a top-level expression already reads or
calls `main` (an explicit `main();` is the program's own entry point and must
not run twice), when a top-level `let`/`var`/`const` binds the name `main`, and
when the file declares `@Test` functions (the test runner supplies the entry
point). Only the program's own top level calls it: an imported module's
`fn main` is an ordinary function, and a library build (`--emit-object` or
`--emit-shared`) has no entry point, so its `fn main` is not called either.

`main` must be an ordinary function with a body. A `native fn main` and an
`asm fn main` are a compile error, because there is no body to call; a class
named `main` is not an entry point (its constructor is not a function).

---

## 2. Lexical structure

### 2.1 Comments

```oskel
// Line comment

/* Block comment.
   /* Block comments can be nested. */
*/
```

`//` always starts a comment; there is no integer division operator.

### 2.2 Identifiers and reserved words

Identifiers start with an ASCII letter or `_`, and continue with ASCII letters, digits or `_`. They are case-sensitive.

Reserved words:

```text
async  await  break  case   catch  class  const  continue  default  defer  do     else  enum  extern
extends  false  fn     for    if     implements  import in  interface  let  native  nil  return  spawn
struct  super  switch true   trait  try    var    while  yield
```

They cannot be used as names of variables, parameters or unquoted map keys.

The convention is `camelCase` for variables, functions and methods, and the standard library follows it (`startsWith`, `readFile`, `assertEq`).

### 2.3 Numbers

| Form | Example | Value |
| --- | --- | --- |
| Decimal | `123` | `123` |
| Separators | `1_000_000` | `1000000` |
| Hexadecimal | `0x2A` | `42` |
| Binary | `0b101010` | `42` |
| Octal | `0o52` | `42` |
| Double | `1.5`, `0.25` | `1.5`, `0.25` (binary64) |
| Float | `1.5f`, `0.25F` | `1.5`, `0.25` (binary32) |
| Scientific notation | `1.5e3`, `2E-2` | `1500.0`, `0.02` |

- Integers are 64-bit signed. An out-of-range literal is a compile error.
- The `-` sign is a unary operator, not part of the literal. `-9223372036854775808`
  is therefore the one literal whose magnitude (2^63) does not fit a positive
  `int`: the lexer reads the digits as unsigned, and the parser accepts the value
  only directly under a unary minus. Written bare, in any base
  (`9223372036854775808`, `0x8000000000000000`), it is the usual out-of-range
  error.
- A dot is only part of a float when followed by a digit: `1.` is not a valid float; write `1.0`.
- Underscores are ignored inside digits: `1_0` is equivalent to `10`.
- A fractional literal with no suffix is a `double` (binary64); a trailing
  `f`/`F` makes it a `float` (binary32), like Java. The suffix also turns an
  integer-looking literal into a float: `1f` is a `float`.
- A floating-point literal is a compile error only when it is outside the range
  of its type: `1e400` (overflows to infinity) and `1e-400` (underflows to
  zero) are rejected, as is `1e40f`, which is a valid `double` but overflows
  binary32. A representable subnormal is a valid literal, so `4.9e-324` (the
  smallest `double`) and `1e-45f` (the smallest `float`) are accepted.

### 2.4 Strings

Strings are written between double quotes. There are no single quotes or raw strings. They may span several lines:

```oskel
let greeting = "Hello";
let text = "first line
second line";
```

Escape sequences:

| Escape | Meaning |
| --- | --- |
| `\n` | Newline |
| `\t` | Tab |
| `\r` | Carriage return |
| `\0` | Null byte |
| `\\` | Backslash |
| `\"` | Double quote |
| `\$` | Literal dollar sign |
| `\xNN` | Hexadecimal byte (two digits) |
| `\uXXXX` | Unicode code point (four digits, not a lone surrogate) |

A `\uXXXX` escape must name a Unicode scalar value, so the surrogate range
`U+D800`..`U+DFFF` is a compile error. Surrogate pairs are not supported; write
the four-digit escape of the code point itself (`\uXXXX` for `U+0000`..`U+FFFF`).

`\xNN` is a **raw byte**, not a code point: `"\xC3\xA9"` spells `é`, and a byte
that does not form a valid sequence (`"\xFF"`) is kept as that byte. The
language validates the *source*, not the bytes an escape names, because a raw
byte is how a program builds binary data. A string that is not valid UTF-8 is
legal and renders as the bytes it holds.

### 2.5 Interpolation

Inside a string, `${expression}` evaluates an expression and converts it to text:

```oskel
let name = "Ada";
let age = 36;
print("${name} is ${age} years old");
print("2 + 3 = ${2 + 3}");
print("result: ${ {a: 1}.a }");
```

Interpolated expressions may contain strings and nested braces:

```oskel
print("nested: ${"inner ${1 + 1}"}");
```

To write a literal `${`, escape the dollar sign:

```oskel
print("\${not evaluated}"); // ${not evaluated}
```

The braces hold an **expression**, never a statement: `${1;}` is an error
(`expected end of input, found ';'`), because a `;` there would terminate
nothing.

Strings are UTF-8 and **immutable**. Length and index operations work on code points, not bytes.

---

### 2.6 Documentation comments

A comment that starts with `/**` or `///` documents the declaration that
follows it:

```oskel
/** A 2-D point.
 *
 * The origin is `Point(0, 0)`.
 *
 * @since 0.6.0
 */
class Point {
  /// The horizontal coordinate.
  x: int;

  /// Euclidean distance to `other`.
  /// @param other the point to measure against
  /// @return the distance, never negative
  fn distance(other: Point): double {
    let dx = self.x - other.x;
    let dy = self.y - other.y;
    return math.sqrt(dx * dx + dy * dy);
  }
}
```

The body is Markdown. In a `/** ... */` block the leading `*` gutter is removed
and the indentation after it is kept, so an indented code sample survives.
Adjacent `///` lines join into one comment and the single space after `///` is
removed.

A blank line breaks a `///` group. Only the last comment before a declaration
documents it, so an ordinary comment between the doc comment and the
declaration detaches it. A comment that starts after code (`x = 1; /// note`)
is an ordinary comment, and so are `////` and `/**/`.

A doc comment at the top of the file **separated from the first declaration by
a blank line** documents the module itself; a doc comment written directly
above a declaration documents that declaration, first one included.

A doc comment attaches to a module-level `fn`, `class` (and its fields and
methods), `struct` and its fields, `enum` and its members, `@interface` and its
fields, `interface` and its methods, `const`/`let`/`var`, `import` and
`extern "C"` (and each function inside it). The comment before the first
`import` documents the module.

The JavaDoc tags are `@param`/`@arg`, `@return`/`@returns`,
`@raises`/`@throws`, `@since`, `@deprecated`, `@see` and `@example`; an unknown
tag is kept and rendered. `{@link X}`, `{@code X}` and `{@literal X}` are
resolved inline.

The text is compile-time metadata: the bytecode does not carry it, so a program
with or without doc comments compiles to the same image. `oskel --docs-json
<file.oskl>` prints the model and `oskeldoc` renders it; see
[oskeldoc.md](oskeldoc.md).

## 3. Data types

| Type | Values | Notes |
| --- | --- | --- |
| `nil` | `nil` | Absence of a value. |
| `bool` | `true`, `false` | Logical values. |
| `int` | 64-bit signed integers. | Arithmetic wraps around on overflow. |
| `float` | IEEE 754 single-precision floating-point numbers (binary32). | Literal with an `f`/`F` suffix. Can be `inf`, `-inf` or `nan`. |
| `double` | IEEE 754 double-precision floating-point numbers (binary64). | Default for a fractional literal. Can be `inf`, `-inf` or `nan`. |
| `string` | UTF-8 text. | Immutable. |
| `error` | Error values built by `error(message, code?)`. | Immutable. Carries a `message` and an integer `code` (see §13.2). |
| `array` | Ordered sequence of values. | Mutable and by reference. |
| `map` | Collection of string keys. | Preserves insertion order. Mutable and by reference. |
| `function` | Native or user-defined functions. | First-class citizens. |
| `range` | Interval of integers. | Immutable. |
| `ptr` | An opaque pointer handle (`void *`). | `nil` is C's `NULL` (§4.5). |
| `cstring` | A NUL-terminated byte string (`const char *`). | `nil` is C's `NULL`; `str` renders its text. |
| `void` | (no values) | Return type only: a function that produces no value (see §4.5). Maps to C's `void` in the FFI. |

The `type(value)` function returns the name of the type as a string. Three
entries of the vocabulary are not in the table above because they are not
primitive types:

- **A class instance reports its class name.** `type(Point(1, 2))` is `"Point"`,
  not `"map"`: an instance carries its class name and its method table (§4.7).
- **A `struct` value reports `"map"`.** A struct literal *is* a map — it is
  interchangeable with a map literal, it serializes as a map and `clone()`
  accepts it — so a struct has no separate runtime identity (§4.6).
- **`Future` is a static type only.** `async fn` and `await` give the checker a
  `Future<T>`, but at run time a future is a map with a `$future` marker, so
  `type(f)` is `"map"` and the checker rejects reading a future except through
  `await` (§4.9).

The FFI scalar spellings (`int8`..`int64`, `uint8`..`uint64`, `uint`, `size_t`)
are **compile-time only**: the runtime holds an `int64`, so `type()` reports
`"int"` for all of them (§4.5).

### 3.1 Truthiness

Only two values are falsy:

```oskel
false
nil
```

Everything else is truthy, including `0`, `0.0`, `""`, `[]` and `{}`.

```oskel
if (0) {
  print("0 is truthy in Oskel");
}
```

`??` is not truthiness: it falls back only on `nil`, so `0 ?? 5` is `0` and
`"" ?? "x"` is `""`. `0 == false` is `false`; `==` does not coerce.

This is deliberate: `if (x)` is a nil check and never an emptiness or zero
test. `if (items)` is always true, so write `if (len(items) > 0)` when you
mean "not empty". The opt-in `truthy-condition` lint
(`oskelint --enable truthy-condition`) reports a condition that tests a known
non-bool; see [oskelint](oskelint.md#truthy-condition-opt-in).

### 3.2 Equality

- `int`, `float` and `double` are compared numerically: `1 == 1.0` and `1.5f == 1.5` are `true`.
- Strings are compared by content.
- Errors are compared by content (message and code).
- Arrays and maps are compared **structurally**, in depth.
- Class instances compare structurally over their **declared fields**; the
  method table is not part of the comparison. The class name is part of the
  identity, so an instance is never equal to a plain map or to an instance of a
  different class (see §4.7).
- Ranges compare start, end and inclusiveness.
- Functions are compared by identity (the very same function).
- Values of different types (except the numeric types) are not equal: `0 == false` is `false`.

Structural equality terminates even when the values are cyclic. A container
compared against itself is equal, and two self-referential containers are equal
when their contents match once the cycle closes, so a value that contains
itself can be compared safely:

```oskel
let a = [1];
a.push(a);
let b = [1];
b.push(b);
assertEq(a == b, true);
assertEq(a == a, true);
```

### 3.3 Mutability and references

Assigning an array or a map to another variable **does not copy it**: both variables point to the same value.

```oskel
let a = [1];
let b = a;
b.push(2);
print(a); // [1, 2]
```

For a shallow copy use `.clone()`. Strings are immutable, so they behave like values.


---

## 4. Variables and scope

### 4.1 Declaration

```oskel
var counter;           // mutable, initialized to nil
var name = "Oskel";     // mutable binding, initializer optional
let LIMIT = 10;        // immutable binding evaluated at runtime
const MAX = 10 * 2;    // immutable binding folded at compile time
```

| Keyword | Reassignable | Initializer required | Evaluated |
| --- | --- | --- | --- |
| `var` | yes | no (defaults to `nil`) | runtime |
| `let` | no | yes | runtime |
| `const` | no | yes | compile time |

An optional **type annotation** may follow the name: `let x: int = 5`. See
[Type annotations](#46-type-annotations) below.

`var` declares a mutable variable. `let` declares an immutable binding: assigning another value to it later is rejected at compile time by the bytecode compiler. Use `let` by default for values that never change, and `var` only when reassignment is needed.

Immutability is also enforced by the engine, not only by the compiler: `SETGLOBAL` carries the write mode (a fresh declaration versus a later assignment), so the VM rejects an assignment to a `let`/`const` binding at run time. This closes the gap the compiler cannot see — a hand-built `.oskc` chunk, or an assignment that comes from a *different* compilation unit (a module body or a `:load`ed file) that mutates a `let` declared by the main program. Such an assignment is a runtime error (`cannot assign to immutable variable 'x'`) instead of silently rebinding the value.

`const` is also immutable, but its value must be a compile-time constant expression: literals, arithmetic (`+ - * / %`), unary minus, comparisons and boolean operators over other constants, and references to other top-level `const` names (including forward references, which the parser resolves to a fixed point). Top-level `const` declarations are hoisted to the front of the program (in source order), so any statement — including one written before the declaration — may reference the constant. The parser folds each `const` initializer to a literal before the program runs, so uses of the name cost nothing at runtime. If an initializer cannot be folded (for example it calls a function or reads a `var`), the parser reports an error instead of silently falling back to runtime evaluation. Nested blocks fold their `const`s eagerly as well.

An integer `const` initializer whose folded value does not fit an `int` (`+ - *` or `**`) still wraps around — the same result the expression would produce at run time — but the parser prints a **warning** naming the operator, so a value that is almost always a mistake does not pass unnoticed. It is a warning and not an error because the program is valid and would run. A shift that drops high bits (`1 << 63`) is not an arithmetic overflow and does not warn.

### 4.2 Block scope

Every block `{ ... }` creates a new scope. Variables are resolved from the current scope up through the parents.

```oskel
let x = 1;
{
  let x = 2;   // shadows the outer x
  print(x);    // 2
}
print(x);      // 1
```

Redeclaring a name in the same block replaces the previous definition.

**Builtins are globals.** A builtin is not a keyword and lives in no separate
namespace: `print`, `len`, `str` and the rest are globals the engine installs
before the program runs, each holding a native function. They therefore follow
the rule above — a declaration with a builtin's name replaces it for the rest of
the scope:

```oskel
var len = 3;
print(len);      // 3, not the builtin

var print = 5;
print("hi");     // runtime error: cannot call a value of type 'int'
```

The failure is the same one any non-function callee produces, raised at the
point of use rather than at the declaration: the language has no way to tell
`var print = 5;` apart from an ordinary redeclaration, so it does not special-case
the name. This matches the dynamic languages the language is modelled on (Python,
Lua and JavaScript all accept `len = 5` and fail only on the call). A compiler
warning is deliberately *not* emitted: the standard library itself re-exports
builtins this way, and `double`, `int` and `type` are natural variable names. A
lint rule is the right place for that check, not the compiler.

**Re-exporting a builtin.** Because a declaration's initializer is evaluated
before the new binding exists, a builtin can be re-exported under its own name.
This is how `std.sys` surfaces `time`, `clock`, `arch`, `platform` and `exit`:

```oskel
let time = time;   // reads the builtin, then binds the name to it
```

The same idiom works for a value (`var print = print;`), which keeps the builtin
reachable after a later reassignment.

### 4.3 Assignment

Assignment looks the variable up in the current scope and, if it does not exist, in the parent scopes. It does not create new variables:

```oskel
var x = 1;
{
  x = 2; // modifies the outer x
}
print(x); // 2

y = 3; // error: undefined variable 'y'
```

Only a `var` can be assigned after its declaration. Assigning to a `let` or a
`const` is a compile error (§4.1), even from an inner block: shadowing creates a
new binding, it does not make the outer one mutable.

```oskel
let x = 1;
{
  x = 2; // error: cannot assign to immutable variable 'x'
}
```

### 4.4 Function declarations

`fn name(...) { ... }` declarations are hoisted within their block, so they can be called before the line where they appear. This allows recursion and mutual recursion.

`var` and `let` declarations are **not** hoisted: using a variable before its declaration produces an error.

---

### 4.5 Type annotations

A value carries its type at run time, so the value model stays dynamic, but the
signature rule makes types explicit: a named `fn` must spell its parameter and
return types, and `any` is the one dynamic type. A declaration, a parameter or a
return value carries that type annotation, and an annotation is
**compile-time metadata**: the compiler checks it and then erases it, so the
bytecode is identical with or without it and the VM never sees a type.

The declared types do not disappear completely, though: the parameter and return
types of every function travel in a side table of the compiled image
(`.oskc`) and of the in-memory proto, so the AOT backend and the JIT can
specialize on the contract the source wrote instead of re-deriving it. That table
is a *hint*: the VM ignores it, a missing annotation means "unknown" rather than
`any`, and a backend must still prove the value holds the type before it
specializes. Nothing about the program's behaviour changes.

Oskel is strongly typed, with `any` as the only dynamic type, and the signature
rule makes that visible: a named `fn` whose parameter or return type is not
written out is an error, and the message names `any` as the escape for a value
that must stay dynamic. The rule is unconditional: there is no flag and no
file-level marker, and an imported module is compiled under the same rule as the
file that imports it. A lambda is not covered -- it infers its parameter types
(see below).

```oskel
fn add(a, b) { return a + b; }            // error: 'a' needs a type
fn add(a: any, b: any): any { ... }      // ok: `any` is explicit
fn greet(): void { ... }                 // ok: nothing to return
```

A **lambda** is not covered by the rule: it infers its parameter types from
context -- a call argument's callback, or the annotation on the binding it is
assigned to -- and is dynamic when there is none, so it never needs a type
annotation. The parameter is then dynamic, because the language tracks no
collection element type, so the body is checked like an `any` value. An explicit
parameter is still checked against its type.

```oskel
xs.filter(n => n % 2 == 0)     // ok: a callback, the parameter is inferred
let double = n => n * 2        // ok: bound to a variable, so dynamic
let typed = (n: int) => n * 2  // ok: an explicit parameter is checked
fn apply(f) { return f(1); }   // error: a named `fn` still needs types
```

```oskel
let count: int = 5;
let ratio: float = 0.5f;
let precise: double = 0.5;
let title: string = "Oskel";
let ok: bool = true;
let items: array = [1, 2, 3];
let table: map = {a: 1};
let span: range = 0..10;
let failure: error = error("not found", 404);

fn add(a: int, b: int): int {
  return a + b;
}
```

The accepted type names are the primitives reported by `type()`: `nil`, `bool`,
`int`, `float`, `double`, `string`, `error`, `array`, `map`, `function` and
`range`, plus `any`, plus the name of a `struct` (§4.6) or a `class` (§4.7)
declared in the file. A name that is not one of these is a compile error.
`void` is accepted **only as a return type** (see below).

**`void` return type.** A function may be declared `: void` to say it produces
no value. This maps directly to C's `void` in the FFI (PHASE 6.6), so a native
reads like its C declaration: `native fn free(p): void;`. `void` is
compile-time metadata: the function still returns `nil` at run time, so no
opcode and no runtime type is added.

```oskel
fn logLine(msg: string): void {
  print(msg);
}

fn maybeLog(flag: bool): void {
  if (!flag) {
    return;        // bare return: ok
  }
  print("logged");
}
```

`void` is a return type only: it cannot annotate a variable, a parameter or a
struct field. A `void` function cannot `return` a value (use a bare `return;`),
and a `void` expression cannot be used where a value is expected. A binding
initialized from a `void` call stays untyped, like `var x = nil`. Because an
expression body (`fn f(): void => g();`) is an implicit `return`, a `void`
function uses a block body.

**FFI scalar types.** To write a C signature the way C writes it, the FFI
vocabulary (PHASE 6.6) adds pointers and fixed-width/unsigned integers:

| Oskel | C | Notes |
| --- | --- | --- |
| `ptr` | `void *` | Opaque handle. `nil` is NULL. |
| `cstring` | `const char *` | NUL-terminated byte string. `nil` is NULL. Upcasts to `ptr`. |
| `int8` `int16` `int32` `int64` | `int8_t` … `int64_t` | Signed, fixed width. |
| `uint8` `uint16` `uint32` `uint64` | `uint8_t` … `uint64_t` | Unsigned, fixed width. |
| `uint` | `unsigned int` | Unsigned. |
| `size_t` | `size_t` | Unsigned size. |
| `fn(P...): R` | `R (*)(P...)` | C function pointer (callback). Each parameter is a scalar or a struct by value; `R` is a scalar or a struct by value. |

These are **compile-time annotations**: the integer family is erased before the
bytecode (the runtime value is still an `int`) and `type()` keeps reporting the
primitive name. Pointers are the exception: `ptr` and `cstring` are a distinct
runtime value (see **Pointer values** below), because a pointer has to be
recognisable at run time to be marshalled safely. The width and signedness of
the integers are recorded for the FFI marshalling to honour, not for the VM.

```oskel
native fn strlen(s: cstring): size_t;
native fn memcmp(a: ptr, b: ptr, n: size_t): int32;
native fn malloc(n: size_t): ptr;
native fn free(p: ptr): void;

let empty: ptr = nil;      // nil is NULL
```

`nil` is assignable to any pointer (NULL), even without a `?`. A `cstring` is
also a `ptr` (an upcast to `void*`); the reverse needs an explicit cast, so it
is not implicit. The integer family (`int`, the fixed-width types, `uint`,
`size_t`) is mutually assignable at compile time and widens to `float`/`double`,
following the same numeric rule as `int`.

A C function's `const char *` **parameter** may also be spelled `string`: the
engine copies the Oskel string into a NUL-terminated buffer for the call, so its
bytes are a valid `const char *` (`extern fn strlen(s: string): int;`) and a C
function that writes through the pointer cannot mutate the Oskel string. A
`string` is not a valid *return* type — a C function that returns text returns a
`cstring`.

**Pointer values.** A `ptr`/`cstring` is an **opaque handle**, never a machine
address: the program can pass it to a native and read it back, but it can never
dereference an arbitrary location. This keeps Oskel memory-safe and keeps the
allocation visible to the cycle collector. `type()` reports `ptr` for a `void *`
and `cstring` for a C string, and a `cstring` upcasts to `ptr` without losing
its kind. Pointers compare by identity (like functions), not by their contents.
The one controlled exception is `cstrAt(handle, offset)`: it reads a C pointer
already stored in a handle's bytes and copies the string it names, which is how
a union field such as an SDL event's `text` reaches Oskel without exposing a
general dereference operator.

A C function that returns `char *` hands back an allocation the caller owns.
The engine copies the text into the handle, so `cstrSource(handle)` returns the
original address as an opaque `ptr` and the program can give it back to the
allocator the C API documents (`SDL_free`, `free`, ...). The text stays readable
because the handle owns its copy. A `cstring` built from Oskel text owns no C
allocation, so its source is `nil`.

The development engine owns the storage through the handle and exposes it with
these builtins. The naming convention (docs/design-decisions.md D7) is `byte*`
for a byte offset and `XtoY` for a conversion; the spellings in the right-hand
column are deprecated aliases that still compile and warn:

| Builtin | Meaning | Deprecated alias |
| --- | --- | --- |
| `cstring(s)` | Builds a `cstring` from a Oskel string (bytes plus a NUL). | |
| `cstr(p)` | Reads a `cstring`/buffer back as a Oskel string. A `cstring` is NUL-terminated, so the read stops at the first `\0` (an embedded NUL truncates, like C); a buffer is read whole. | |
| `cstrAt(p, offset)` | Reads the 64-bit C pointer stored at `offset` in a `cstring`/buffer and copies the NUL-terminated text it points at. This is the narrow escape for a C struct field such as `SDL_TextInputEvent.text`; the pointer must be one the program already owns. | |
| `cstrSource(p)` | The C allocation a returned `cstring` was copied from, as an opaque `ptr`; `nil` when the handle owns only its copy. The program releases it with the allocator the C API documents. | |
| `buffer(n)` | Allocates `n` zero-initialised bytes and returns a `ptr`. | |
| `bufferPtrAt(p, offset)` | A borrowed `ptr` to byte `offset` of a buffer, for C that writes a subrange in place. The handle owns nothing; `free` on it only retires the handle. | |
| `byteLen(p)` | Bytes the handle owns (`cstring` excludes the NUL; `void *` is 0). This is the *pointer* count; `s.byteLength` (§9.1) is the string one. | |
| `byteLoad(p, i)` | Byte `0..255` at index `i` (bounds-checked). | `loadByte` |
| `byteStore(p, i, b)` | Writes a byte into a buffer (`cstring` is read-only). | `storeByte` |
| `intToPtr(n)` / `ptrToInt(p)` | Wraps and reads the opaque integer token a native returns. | |
| `doubleToBits(x)` / `bitsToDouble(n)` | Reads/writes the binary64 IEEE-754 bit pattern of a `float`/`double` as an `int`. | `doubleBits` / `bitsDouble` |
| `floatToBits(x)` / `bitsToFloat(n)` | Reads/writes the binary32 IEEE-754 bit pattern; the result is a `float`. | `floatBits` / `bitsFloat` |
| `free(p)` | Releases the handle's storage; a later use is a runtime error. | |
| `cErrno()` / `cSetErrno(n)` | Reads and writes the C library's per-thread error slot (`errno`); hosted images only, since the slot belongs to the C library. `std.clib` wraps the pair. | |

```oskel
let greeting = cstring("hi");
print(cstr(greeting));      // hi
print(byteLen(greeting));   // 2

let buf = buffer(4);
byteStore(buf, 0, 65);      // 'A'
print(byteLoad(buf, 0));    // 65
free(buf);
```

The AOT backend lowers the same handle model on every target, and a hosted
build can pass the handle to a real C function (PHASE 7f). The WASM backend
keeps the handle and its bytes inside linear memory.

**FFI is hosted-only under `oskel build`.** The decision (PHASE 7f) is that a
program using `extern "C"` compiles with `oskel build --mode hosted`, which
links it against the host C library so the symbol resolves to the real C
function; the freestanding mode, which is the default, has no host to resolve a
symbol against and reports it (exit 65) instead of emitting a broken binary.
This is deliberate, not a gap to paper over: the freestanding image is
self-contained by construction, and a general `extern "C"` call is exactly the
thing that breaks that property. So the rule is simple — **if a program uses
FFI, build it hosted.** The development engine (`oskel`) is unaffected: it
resolves the symbol through `Platform::lookupSymbol` and runs the same program
either way. When the symbol lives in a third-party library, name it with
`--link-lib` (`--link-lib SDL3` becomes `-lSDL3` for the host linker and a
`DT_NEEDED libSDL3.so.0` for the own one); libc and libm are already linked.

**`extern "C"` blocks.** A C function is declared with `extern` (PHASE 6.6).
Two spellings are accepted and compile to the same thing:

```oskel
extern "C" { fn sqrt(x: float): float; }   // block: explicit ABI
extern fn sqrt(x: float): float;           // single: implicit "C" ABI
```

The single-entry form is sugar for a one-entry block. A third spelling,
`extern "C" fn sqrt(x: float): float;`, still compiles but is **deprecated**
(design decision D13): it reports `'extern "C" fn' is deprecated; write
'extern fn' or an 'extern "C" { }' block`, and the ABI string belongs to the
block form. The block's ABI is a plain string literal and only `"C"` is
supported; the string stays in the grammar as the reserved place a future ABI
would name (D14).
Each entry is a bodyless `fn ...;`; the compiler validates the signature against
the FFI type vocabulary (see §4.5) and records it as compile-time metadata on
the proto, so a declaration emits no bytecode of its own. Declarations are
hoisted, so a function may call one declared later. Like `import`, `struct` and
`native fn`, they are module-level metadata: nesting one is a compile error.

Before a proto runs, the engine resolves each declared name through
`Platform::lookupSymbol` and binds it to a marshalling native. On POSIX the
search is `dlsym(RTLD_DEFAULT)`, which reaches libc, libm and the host program;
on Windows it walks the process image, `kernel32.dll` (the Win32 base API:
`GetTickCount`, `Sleep`, ...) and the C runtime, so a declaration can name a CRT
function or a Win32 one. The call passes its arguments and reads its result
across the host C ABI (System V AMD64 on Linux and x86-64 macOS, Microsoft x64
on Windows) without a host FFI library: integers, bools and pointers travel in
general-purpose registers and `float`/`double` in SSE registers, and the result
is read back at the exact width the declaration named (so a C `int` is not read
as a 64-bit value). A fixed scalar signature is a compile-time thunk; the three
shapes that cannot be one (a C variadic, a class-MEMORY struct and a callback)
use a small x86-64 stub emitted by the engine. A symbol the host cannot resolve
is a clear runtime error, never a wild call.

A C symbol is bound to a single marshalling thunk, so two declarations of the
same name must agree on their signature. A second declaration with a different
signature is a compile error rather than a silent last-wins; the check spans the
whole program, so a conflict between two imported modules is caught too.

```oskel
extern "C" { fn abs(x: int): int; }
extern "C" { fn abs(x: double): double; }  // error: two different signatures
```

```oskel
extern "C" {
  fn strlen(s: cstring): size_t;
  fn sqrt(x: double): double;
  fn free(p: ptr): void;
}

print(sqrt(16.0));         // 4
let n: size_t = strlen("hi");
```

A Oskel `string` is a valid `cstring` argument (`strlen("hi")`), and a parameter
may be spelled `string` directly: the engine copies it into a NUL-terminated
buffer for the call, so its bytes are a valid `const char *` and C writing
through the pointer cannot mutate the Oskel string. A `string` is not a valid
*return* type; a C function returns a `cstring`. A `ptr` argument accepts
`nil` (NULL) and an owned `cstring`/buffer, whose bytes are the address the C
callee receives.

**Structs by value.** A `struct` (see §4.6) can also cross the C boundary, both
as a parameter and as a return value. A struct is a map at runtime, so the
compiler records its field layout from the declaration and the marshalling
moves the bytes across the ABI in registers:

```oskel
struct DivResult {
  quot: int32;
  rem: int32;
}
extern "C" {
  fn div(numerator: int, denominator: int): DivResult;
}

let d = div(17, 5);
print(d.quot);   // 3
print(d.rem);    // 2
```

System V classifies a small struct as up to two **eightbytes**, each INTEGER (a
general-purpose register) or SSE (an xmm register); a `{int; int}` struct comes
back wholly in `rax`, a `{double; double}` in `xmm0`/`xmm1`, and a mixed
`{int; double}` in `rax` + `xmm0`. A struct argument is flattened to the same
eightbytes and passed in the registers the ABI assigns it, so the callee reads
back the exact bytes of the struct.

A struct of **more than 16 bytes** is class MEMORY on System V: it is passed in
the outgoing stack-argument area and returned through a hidden `sret` buffer the
caller supplies in `rdi` (which shifts every integer argument one register
along). The development engine expresses both directions through its x86-64
descriptor stub. Microsoft x64 has no class MEMORY, but it uses the same
by-reference rule for any aggregate that is not 1, 2, 4 or 8 bytes: the caller
passes a pointer to a copy and a return of that size goes through a hidden
`sret` pointer in `rcx`, which shifts every declared argument one position. A
non-x86-64 host (arm64) rejects the declaration at compile time with a clear
message instead of a wrong call. A struct field may be an FFI scalar type (an
integer, `float`/`double`, `ptr`/`cstring` or `bool`) or another struct: the
layout is recursive, and only the leaves have to be scalars. A nested field is
flattened into its parent's bytes, so the eightbyte classes are decided by the
leaves.

Structs by value cross **both x86-64 ABIs**. System V classifies up to two
eightbytes and passes or returns them in the registers it assigns. Microsoft x64
passes a 1/2/4/8-byte aggregate in one integer register and returns it in
`rax`; any other size travels by reference with the hidden `sret` return above.
A host that is not x86-64 rejects the declaration at compile time with
`a struct cannot cross the C boundary by value on this target`. Scalar arguments
and results stay portable: the call goes through a typed function pointer, so
the host compiler applies whichever ABI it targets.

**Callbacks.** A parameter typed `fn(paramTypes): returnType` is a C function
pointer. A Oskel function (or a closure) passed for it is callable from C, and a
callback signature only carries scalar FFI types:

```oskel
extern "C" {
  fn qsort(base: ptr, nmemb: size_t, size: size_t, compar: fn(ptr, ptr): int): void;
  fn memcmp(a: ptr, b: ptr, n: size_t): int;
}

fn ascending(a: ptr, b: ptr): int {
  return memcmp(a, b, 1);
}

let data = buffer(4);
byteStore(data, 0, 50);
byteStore(data, 1, 10);
byteStore(data, 2, 90);
byteStore(data, 3, 30);
qsort(data, 4, 1, ascending);
```

In the development engine the callback is an x86-64 closure stub (System V
AMD64 on Linux and x86-64 macOS, Microsoft x64 on Windows; arm64 rejects a
callback declaration): the stub re-enters the VM with the C arguments boxed as
Oskel values and writes the Oskel result back in the declared C type. The
callback runs while the C function is on the stack, so the stub is alive for the
whole call. The engine keeps the closure stub alive for the process lifetime, so a
callback C stores for a later call -- including one invoked from an `atexit`
handler after the chunk returns -- works in both the development engine and a
compiled binary (BACKLOG §6). The executable stub page is W^X (read+execute,
never writable and executable) and lives until the process exits. `nil` is the
NULL function pointer.

A callback can only be a **parameter**; a C function that returns a function
pointer is not supported. A callback may return a **struct by value** (its
fields are scalars, like a struct parameter): the trampoline serialises the map
the Oskel function returns into the C return storage using the struct's layout,
so C reads the fields back through the registers the ABI assigns. A struct
larger than 16 bytes (class MEMORY) is returned through the hidden `sret`
pointer, which needs the same System V descriptor-stub path as a large struct
argument. A callback may also take a **struct by value** (PHASE 7f.13): the
trampoline rebuilds the map from the C eightbytes, or from the incoming stack
area for a class-MEMORY struct, and the Oskel function receives the same map
shape it would receive from a normal `extern "C"` call. The struct must be
declared before the signature, its fields may be scalars or nested structs
(every leaf must be a scalar), and the callback still may not take
another callback or be variadic. An error raised inside a callback cannot unwind
through the C frame, so the extern call captures it and re-raises it once C
returns: `pcall` catches it like any other runtime error. A struct the callback
returns that does not match the declared shape (not a map, a missing field, a
field of the wrong type) fails the same way. A `cstring` or `ptr` a callback
returns, and a `cstring`/`ptr` field of a struct it returns, stays valid after
the callback returns: C may retain the pointer. The engine keeps the backing
storage alive for the callback's lifetime, just as the AOT backend keeps its
arena copy. The AOT backend (PHASE 7f.8/7f.11/7f.13)
lowers callbacks to generated stubs and never links a host FFI library; it
supports every scalar parameter and return class, a struct parameter by value
(register or MEMORY), and a struct return by value in the return registers or
through the hidden `sret` pointer. A nested struct parameter or return is
supported the same way: the recursive layout is flattened for C and rebuilt
field by field on the Oskel side.

**C variadics.** A trailing bare `...` declares a C variadic function: the named
parameters are the fixed prefix and every extra argument is passed through the
default argument promotions.

```oskel
extern "C" {
  fn snprintf(buf: cstring, size: size_t, fmt: cstring, ...): int;
}

let buf = cstring("          ");
snprintf(buf, 10, "%s-%d", "id", 7);   // "id-7"
```

The `...` must be the last parameter. The spelling is a *bare* `...`, told apart
from the Oskel parameter pack `rest...` (`fn sum(first, rest...)`), which
collects the extra arguments into an array and cannot cross the C boundary — a
`rest...` in an `extern` declaration is a compile error. A variadic call applies
the C default promotions: a `float` argument is passed as a `double`, a `bool`
as an `int`, and a string or pointer as a `const char *`. The compiler checks
only that the fixed prefix is present and that the earlier arguments match; the
trailing arguments are **not** type-checked, because C promotes and consumes
them at run time, so a wrong format is the program's responsibility.

A variadic call always goes through the engine's x86-64 descriptor stub (the
argument count changes per call, so the outgoing register/stack layout is built
each time). The stub follows the host ABI: System V AMD64 on Linux and x86-64
macOS, Microsoft x64 on Windows, where the shadow space, the four-register limit
and the stack-argument slots are laid out accordingly. On a non-x86-64 host the
declaration is rejected at compile time with a clear message. The hosted AOT
backend does not use the engine's stub: it lowers the tail itself on System V
(Linux and macOS) and on Win64 (Windows), where the argument position selects
the register and a floating value is duplicated in the integer register of the
same position. The return type must be a scalar. A declaration that is variadic
and one that is not are
different C types, so declaring one symbol both ways is a compile error (see
above).

**Scope of the boundary.** A C type crosses the boundary when Oskel has a value
that spells it: integers (including a C enum, which *is* an `int`), `float`/
`double`, `bool`, pointers (`ptr`/`cstring`/`string`), a `struct` of scalar
fields, and a `fn(...)` callback. The C types with no Oskel value — `long
double`, `__int128`, an array by value (it decays to a pointer at the ABI, so
`ptr` spells it), a union, a bitfield, and a callback that itself takes a
callback — are out of scope: a declaration that uses one is rejected at compile
time with a clear message instead of a wrong call. The decision is recorded in
`DEVELOPMENT.md` PHASE 6.6; the closed `docs/BACKLOG.md` §7 items keep the
original notes.

**Local inference.** With no annotation, the compiler infers the type from the
initializer when it is a literal or another typed binding, and then checks
later assignments against it:

```oskel
var n = 0;
n = 1;        // ok
n = "text";   // compile error: cannot assign 'string' to 'int' in 'n'
```

A `nil` initializer does **not** pin a type (`var x = nil;` stays untyped), and
an expression whose type is not evident is left unchecked, so inference never
rejects a program that would have run.

**Widening.** Numeric widening follows Java: `int` → `float` → `double`. The
reverse is not implicit; use an explicit conversion.

```oskel
let a: float = 3;      // ok: int widens to float
let b: double = 3;     // ok: int widens to double
let c: double = 1.5f;  // ok: float widens to double
let d: float = 1.5;    // compile error: double does not narrow to float
let e: int = 1.5;      // compile error
```

**Nullability.** A trailing `?` marks a type that also accepts `nil`. Without
it, `nil` is rejected.

```oskel
let maybe: string? = nil;   // ok
let name: string = nil;     // compile error
```

**Null-safe expressions.** Three operators work on nullable values:

| Operator | Form | Result |
| --- | --- | --- |
| Null coalescing | `a ?? b` | `a` unless it is `nil`, in which case `b` |
| Safe access | `a?.b` | `nil` when `a` is `nil`, otherwise `a.b` |
| Non-null assertion | `a!!` | `a`, or a runtime error when `a` is `nil` |

```oskel
let a: string? = nil;
print(a ?? "default");   // "default"
let b: string? = "hi";
print(b ?? "default");   // "hi"

let m: map? = nil;
print(m?.length);        // nil
let m2: map? = {k: 1};
print(m2?.k);            // 1

let s: string? = "ok";
print(s!!);              // "ok"
let t: string? = nil;
print(t!!);              // runtime error
```

Only `nil` triggers the `??` fallback and the `?.` guard: `0`, `false` and `""`
are kept, so this is not truthiness. `??` short-circuits, so its right-hand side
is evaluated only when the left is `nil`. `a?.b` is read-only and cannot be an
assignment target.

These operators add no opcode: `??` and `?.` lower to `EQ`/`JMP_IF_*`/`GETTABLE`
and `!!` to a call to a hidden helper, so the bytecode budget is unchanged
(DEVELOPMENT.md §3).

**Union types.** A type may be a union of alternatives, written with `|`. A
value of the union's type may be any one of the alternatives, and the
annotation is checked like every other type and then erased, so it adds no
opcode.

```oskel
var value: int | string = 1;
value = "text";                 // the other alternative is accepted too

fn load(input: string): int | error {
  return parse(input);          // `parse` already returns the same union
}
```

`nil` is not written as a union member: `int | nil` is the same type as `int?`,
so `nil` folds into the nullability of the whole annotation. That keeps the two
spellings interchangeable, and a `?` alone means exactly the same thing.

```oskel
let a: int | nil = nil;     // same type as `int?`
let b: int | string | nil = nil;
```

Assignment follows the same rule as a single type, applied to each alternative:

- A value fits the union when it fits **at least one** alternative. `int`
  widens to `float`, so `let x: float | string = 1;` is accepted.
- A union source fits the target only when **every** member fits, so a union is
  assignable to a wider union that contains all of its members.
- `nil` needs the union to be nullable (written `| nil` or with a `?`).

```oskel
let x: int | string = 1;                 // ok
let y: float | string = 1;               // ok: int widens to float
let wide: int | string | bool = x;       // ok: every member fits
let bad: int | string = true;            // compile error: bool fits neither
let narrow: int = x;                     // compile error: a union is not one type
```

A union is a compile-time-only construct with **no C representation**, so it is
rejected wherever a type must cross the FFI boundary: `extern "C"` signatures,
`native fn` signatures and struct fields (a struct can be passed by value).
`void` is a return-only type, so it cannot be a union member either.

`catch` produces a union: `e catch d` is either `e` or `d`, so its inferred
type is the union of the two. That is what lets a fallback of a different type
type-check without a cast.

```oskel
fn parse(s: string): int | error { ... }
let recovered = parse(input) catch 0;    // int
```

**Consuming a union.** The type checker narrows a union along the branches of
an `if`, so an alternative can be used where a single type is required. Four
checks prove an alternative, and the branch that proves it sees the narrowed
type:

- `type(x) == "T"` (or `"T" == type(x)`) narrows `x` to `T`; the `else` branch
  gets the union with `T` removed (`int | string` becomes `string` there).
- `type(x) != "T"` swaps the two branches.
- `isError(x)` narrows `x` to `error`; `!isError(x)` and the `else` branch get
  the union with `error` removed.
- `x != nil` drops the `?` (`string?` becomes `string`); `x == nil` is the
  complement.

`&&` narrows both operands in the true branch and `||` both in the false one,
and two checks on the same variable compose. A `then` branch that cannot fall
through (`return`, `break`, `continue`, or an `if` with both branches closed)
keeps its negation in force on the code after the `if`, which is the
guard-clause idiom:

```oskel
fn unwrap(result: int | error): int {
  if (isError(result)) {
    return -1;
  }
  return result + 1;          // result is an int here
}

let value: int | string = pick();
if (type(value) == "string") {
  print(value.upper());       // value is a string here
} else {
  print(value + 1);           // ... and an int here
}
```

The narrowing is compile-time metadata, erased like every annotation: the value
keeps its runtime type and the bytecode is identical with or without it. It is
deliberately conservative. It applies to a **simple variable** (not a member or
an index), only in the branch it proves (and after an `if` whose other branch
cannot fall through), and only in the current function (a closure starts from
the declared types). An assignment to the variable
replaces the narrowed type with the assigned value's, while a compound or
logical assignment (`+=`, `&&=`) drops it. A function call is not assumed to
mutate a captured variable, so narrowing a variable a call can change is a
hint, not a proof; check again after the call when it matters. A `match`
(§6.10.1) dispatches over the alternatives and narrows the subject in each arm;
the checks above remain the way to branch without one.

Use a union when the two alternatives share the operations the caller performs;
when the caller must branch on the alternative, the checks above or an `error`
result model it.

**A member needs every alternative.** That rule is enforced statically: a member
read, call or write on a union is accepted only when **every** alternative
answers it, because the value narrows to one of them at run time and the others
would raise. `string | array` keeps `length` (an `int` on both) and
`error | map` keeps `message`; `r.upper()` on `int | string` is rejected as
`type 'int | string' has no member 'upper'`, and a write to a field one class
lacks fails the same way. An open type is exempt -- a `map` stores keys under
any spelling, `any` is dynamic, and a type this module does not declare is not
guessed at -- and the check is compile-time only, so the bytecode and the
runtime are unchanged. Narrow first (`if (isError(v))`, `match`, or the checked
`v as error` downcast) when the member belongs to one alternative.

**A builtin owner has a fixed surface.** The same check applies to a receiver
whose type is a single builtin: `string`, `array`, `range` and `error` answer
exactly the names the language gives them, so `"x".uppr()`, `xs.pussh(1)` and
`e.msg` are rejected as `type 'string' has no member 'uppr'` where they are
written, instead of failing at run time -- or, in a native build, at build time.
The collection names are the shared table the VM, the native backend and
WebAssembly all bind (`native::methods::kEntries`), so the check cannot accept a
name one engine lacks. A nullable receiver is checked against the type its name
carries (`s?.uppr()` on a `string?` is still a typo), while a `map`, a class, a
struct and `any` stay **open**: a `map` stores any key, a class instance answers
an undeclared read with `nil`, and a type this module does not declare is not
guessed at.

#### Checked downcast (`x as T`)

`any` is the escape hatch, and `x as T` is the checked way back out of it. The
cast asks the engine what the value is, exactly as `match` does, and raises
`cannot cast 'X' to 'T'` when it is not the named type:

```oskel
var boxed: any = "oskel";
print((boxed as string).upper());        // OSKEL: the type is now string
let bad: string = boxed as int;          // runtime error: cannot cast 'string' to 'int'
```

A cast is a **type test, not a conversion**. `1 as double` fails because the
value really is an `int`; `double(1)` is the conversion. The target is one
runtime type name -- the vocabulary `type()` reports (`int`, `float`, `double`,
`bool`, `string`, `error`, `array`, `map`, `function`, `range`) or a class name,
which tests the class the instance was built from. `T?` and `T | U` are
rejected: a cast names one test, and `match` (§6.10.1) is the construct that
handles alternatives.

The check is erased into code, not into a type: it is the same
`type(v) == "T"` comparison `match` builds, so a program behaves identically on
the VM, in a compiled image and in a WebAssembly module, and a failure is an
ordinary runtime error (`pcall` observes it). When the compiler already knows
the value has the target type the test is not emitted at all. A cast does not
replace the annotations of §4.5 -- assigning an `any` to a narrower type is
still accepted without a check -- so write `as` where a wrong assumption should
fail loudly rather than be reinterpreted silently.

---

### 4.6 `struct`

A `struct` is a named, data-only shape: a fixed set of fields with optional
type annotations. It has no methods and no inheritance. A `class` (§4.7) is the
method-carrying form: it is sugar over the same map shape plus closures, so a
`struct` remains the lighter choice when no behaviour is attached. Like
`import`, a `struct` is
**module-level metadata**: it may only be declared at the top level of a file,
and the declaration itself emits no bytecode.

```oskel
struct Point {
  x: int;
  y: int;
}

let p = Point { x: 1, y: 2 };
print(p.x, p.y);   // 1 2
```

A struct value **is a map at runtime**, so everything that works on a map works
on a struct: member access, `in`, `len`, `for ... in`, indexing, and structural
equality. `Point { x: 1, y: 2 }` lowers to the same `NEWTABLE`/`SETTABLE`
sequence as `{x: 1, y: 2}`, so `struct` adds no opcode and the register VM and
the future AOT backend never see a struct type. `type(p)` reports `"map"`.

**Field order does not matter** in a literal, but every declared field must be
present exactly once. The compiler rejects an unknown field (a typo), a missing
field (a key the declaration promises), a duplicate field and a duplicate
struct name. A field annotation is optional; when present, the value is checked
with the same rules as every other annotation (including `int` → `float` →
`double` widening).

A field may be written in **shorthand**: `Point { x, y }` is sugar for
`Point { x: x, y: y }`, taking each value from the variable of the same name in
scope (like Go, JavaScript and Rust). The shorthand and the `name: value` form
mix freely in one literal, and a shorthand value is an ordinary expression, so
it is type-checked exactly like the explicit form.

```oskel
let x = 1;
let y = 2;
let p = Point { x, y };        // Point { x: 1, y: 2 }
let q = Point { x, y: 5 };     // Point { x: 1, y: 5 }
```

```oskel
struct Pair { first; second; }          // untyped fields
let a = Pair { first: 1, second: "x" }; // ok: any value fits

struct Vec { x: float; y: float; }
let v = Vec { x: 1, y: 2.5 };           // ok: int widens to float

let bad1 = Vec { x: 1 };                // error: missing field 'y'
let bad2 = Vec { x: 1, z: 2 };          // error: unknown field 'z'
let bad3 = Vec { x: 1, y: "no" };       // error: cannot assign 'string' to 'float'
```

A struct name is a valid type annotation, and — like a hoisted `fn` — a struct
declared later in the file is visible earlier:

```oskel
fn origin(): Point {
  return Point { x: 0, y: 0 };
}

struct Point { x: int; y: int; }   // visible to `origin`, declared above
```

Because `struct` is a reserved word, the sequence `struct Name` is always a
declaration, so `Name { ... }` is unambiguously a struct literal whenever
`Name` is a struct declared in the file (the literal form takes precedence over
reading `Name` as a variable).

A struct is local to its file: its name is **not** exported by `import`. A
module that builds a struct value exports the map, and the importing file sees
a plain map (it cannot write `Point { ... }` unless it declares its own
`struct Point`). A module that wants to hand out its struct values to importers
therefore exports **constructor functions** rather than the type name:
`std.datetime` (§12.10) declares `struct Date`/`struct DateTime` and exports
`date`/`datetime`, which return the maps.

### 4.6.1 Generics

A `fn` or `struct` may declare **type parameters** after its name. They are
compile-time names the body may use as annotations, and every call or literal
substitutes them. This is **type erasure**, not monomorphization: a generic
function is compiled once, a generic struct value is still a plain map, and no
opcode, VM path or AOT path is specialized per instantiation.

```oskel
fn identity<T>(x: T): T {
  return x;
}

struct Box<T> {
  value: T;
}

let a = identity(1);                 // T inferred as int
let b: string = identity("text");    // T inferred as string
let c = identity<int>(2);            // explicit type argument
let box = Box { value: 7 };          // Box<int>, inferred from the field
let typed: Box<string> = Box<string> { value: "seven" };
```

A **generic function** infers each type argument from the annotated parameter
it appears in. If a type parameter does not appear in any parameter, write it
explicitly:

```oskel
fn empty<T>(): T? {
  return nil;
}

let n: int? = empty<int>();
```

A **generic struct** infers its arguments from its typed fields when the
literal omits them. Every type parameter must be inferable, or the literal must
write the arguments:

```oskel
struct Pair<A, B> { first: A; second: B; }

let p = Pair { first: 1, second: "one" };       // Pair<int, string>
let q = Pair<int, string> { first: 2, second: "two" };
```

The substituted types flow through expressions. `Box { value: 1 }.value` is an
`int`, and a generic function that returns `Box<T>` gives its caller a
`Box<int>` when called with an `int`:

```oskel
fn boxOf<T>(value: T): Box<T> {
  return Box<T> { value: value };
}

let boxed = boxOf(3);
let n: int = boxed.value;   // checked as int
```

The usual annotation rules apply to the substituted signature. A call with
conflicting inference, a missing inference, the wrong number of type
arguments, or an argument that does not fit the substituted parameter is a
compile error:

```oskel
fn same<T>(a: T, b: T): T { return a; }

let ok = same(1, 2);
let bad = same(1, "one");        // error: the arguments disagree
let alsoBad = identity<int>("x"); // error: cannot assign 'string' to 'int'
```

A type parameter is a type name only inside its declaration. It has no bounds,
and the body is compiled once against the parameter names, not once per
instantiation: an operation on a `T` is not re-checked for every call, so it
still relies on the dynamic run-time check. The runtime value remains dynamic,
so a generic container can still hold any value if its annotation says `any`.

Current limits: generic **classes** are not supported, a generic type may not
appear as a member of a union (write a non-generic wrapper or use `any`), and
generic declarations are not exported by `import` (export constructor
functions, like a struct). The AOT backend needs no special case: the
annotations are erased before lowering.

### 4.7 `class`

A `class` is a named shape **with methods**. It is deliberately the smallest
step beyond `struct`, and it is **pure sugar**: the parser rewrites the
declaration into an ordinary top-level constructor function, so a class adds no
AST node, no opcode and no engine code, and the VM and the AOT backend run it
identically (see [§16](#16-known-limitations) for the parity guarantee).

```oskel
class Point {
  x: int;
  y: int;

  fn init(x: int, y: int) {
    self.x = x;
    self.y = y;
  }

  fn lenSquared(): int {
    return self.x * self.x + self.y * self.y;
  }
}

let p = Point(3, 4);        // no `new`
print(p.x, p.y);            // 3 4
print(p.lenSquared());      // 25
```

The design has three hard rules:

- **Instantiation is calling the class name.** There is no `new`, no `Point::new`
  and no separate constructor syntax: `Point(3, 4)` builds an instance. The
  class name is a value of type `function` (it *is* the constructor), so it can
  be passed around and stored like any other function.
- **`self` is explicit.** A method reaches its receiver through `self`, exactly
  as a plain function reaches a parameter; there is no implicit `this`. The name
  `self` is reserved inside a class body (it cannot be a field, a method or a
  parameter).
- **Single inheritance, explicitly requested.** A class may extend one parent
  with `extends` and reach it with `super` (§4.7.1). Without `extends` a class is
  a flat shape, and composition (a field that holds another class's instance)
  remains the alternative. Multiple inheritance is not supported; a class may
  implement several interfaces (§4.7.2).

**The desugaring.** The class above compiles to the equivalent of:

```oskel
fn Point(x: int, y: int) {
  let self = { x: nil, y: nil };
  self.init = (x: int, y: int) => {
    self.x = x;
    self.y = y;
  };
  self.lenSquared = () => {
    return self.x * self.x + self.y * self.y;
  };
  self.init(x, y);   // forward the constructor arguments
  return self;
}
```

Every field becomes a key of the instance map (each starting `nil`), every
method becomes a closure in the instance's method table, and `self` is the local
that those closures capture. A method's declared return type rides on the
desugared lambda, so the body's `return` is still checked even though a lambda
the user writes has no return-annotation position. An instance behaves like a
closed object: member access and `in` see the fields, `len(p)` counts them,
`for ... in` walks them, `type(p)` reports the class name, and instances nest and
live in collections. Indexing (`p["x"]`) and adding an undeclared key are
rejected.

`init` is optional and defines the constructor's parameters: the arguments the
caller writes after the class name are forwarded to `init`, so the arity of
`Point(...)` is the arity `init` declares. Without `init` (and with no parent
that declares one) the fields keep their initial `nil` and the constructor takes
no arguments; a child without `init` inherits the nearest parent `init` and its
parameters (§4.7.1):

```oskel
class Counter {
  n: int;
  fn set(v: int) { self.n = v; }
  fn get(): int { return self.n; }
}
let c = Counter();   // no init: the fields start nil
c.set(41);
print(c.get());      // 41
```

A method returns with `return` like any function; `return self;` makes the call
chainable (`p.scaled(2).scaled(2)`). A method may call another through `self`
(`self.bump()`) and may recurse through `self`.

**Field defaults.** A field may carry a default (`n: int = 5;`). The desugaring
seeds the instance map with it instead of `nil`, so a constant field needs no
line in `init`:

```oskel
class Config {
  port: int = 8080;
  host: string = "localhost";
  fn init() {}
}
print(Config().port);   // 8080
```

A default is evaluated per instance, so mutating one instance never leaks into
the next. `init` still runs after the defaults and may override them.

**Every non-nullable annotated field must end up set.** When a class declares
`init`, the parser checks that every field whose annotation is present and not
nullable is either given a default or assigned as `self.<field> = ...` somewhere
in `init`'s body. A forgotten field would otherwise leave `nil` in a slot the
annotation says is never nil, and the first read would fault far from the
declaration:

```oskel
class Config {
  host: string;
  timeout: int;          // error: 'init' never assigns it
  fn init(host: string) { self.host = host; }
}
```

A plain `=` and `??=` count as setting the field, because `??=` falls back to its
right operand when the field is still `nil`. Every other compound does **not**:
`self.n += 1` reads the field before writing it, so on an unset field it faults
on `nil` — the check reports it rather than letting the constructor crash:

```oskel
class Counter {
  n: int;
  fn init() { self.n += 1; }   // error: reads the field before writing it
}
```

Give such a field a default (`n: int = 0;`) and the compound is fine.

The check is syntactic: it catches a forgotten field, not every path through
`init`. An assignment inside an `if`, a loop or a `switch` counts, and so does a
nullable field left `nil` on purpose. A lambda body inside `init` does **not**
count, because it runs later, if at all — write the field's default instead.

A method is a key of the instance map, so it can be **replaced**, but only by a
function of the declared arity: a method body reads its parameters positionally,
so another arity would be a latent crash. A non-function value is rejected for
the same reason (the method would silently stop being callable):

```oskel
class Counter {
  n: int;
  fn init() { self.n = 0; }
  fn get(): int { return self.n; }
}
let c = Counter();
c.get = () => 42;      // ok: a function of the declared arity
c.get = 5;             // error: a method is a function
c.get = (a) => a;      // error: must take 0 parameters, got 1
```

A method's parameter and return annotations are checked like any function's, and
so is a **field** annotation. An assignment to `self.field` inside a method, or
to `instance.field` through a binding whose type is known (an annotated binding
like `let p: Point = ...`, a plain `let p = Point(...)` whose type the
constructor call gives, a call to a function with a declared return type, or a
field of another instance), is checked against the field's declared type with the
same rule as every other annotation:

```oskel
class Point {
  x: int;
  fn init() { self.x = "oops"; }   // error: cannot assign 'string' to 'int'
}
let p: Point = Point();
p.x = "oops";                      // error: same rule through the binding
```

The check is compile-time metadata only, so it never changes the emitted code
and the AOT backend inherits it. A lambda written inside a method captures that
method's `self`, so its field writes are checked against the same class. Three
cases stay unchecked, by design:

- a field declared without an annotation (`x;`) has no type to enforce;
- a receiver whose type is not known statically — an element of an array or a
  map, or a parameter with no annotation — stays untyped, as everywhere else;
- a compound assignment (`self.x += 1`) has a result type the compiler does not
  track statically.

Writing a key the class never declared (`p.added = ...`) is a runtime error:
the instance is closed over its declared fields, so a typo cannot silently add
a second field while every read of the real one keeps returning its old value.
The compiler still warns when the name is within two edits of a declared field,
to point at the likely typo, and the runtime error names both the class and the
field:

```oskl
class Counter {
  count: int;
  fn init() { self.count = 0; }
}
let c = Counter();
c.cont = 5;    // warning: did you mean 'count'?
               // runtime error: class 'Counter' has no field 'cont'
```

The declared type name itself is validated as a known type (or a declared
struct/class) at parse time.

**Compile-time checks.** The parser rejects, before any bytecode is produced:

- a class declared anywhere but the top level of a module (like `struct`);
- a duplicate class name, and a class whose name collides with a `struct`
  (a class name is also a valid type annotation, so the two would be ambiguous);
- a duplicate field or a duplicate method, and a field and a method that share a
  name (both are keys of the instance map, so one would overwrite the other);
- the reserved name `self` used as a field, a method or a parameter;
- an `init` with a variadic parameter (the constructor forwards its arguments
  one by one, so it cannot pass the collected array);
- an `init` that never assigns a non-nullable annotated field which has no
  default (see above);
- an assignment that replaces a method with a non-function, or with a function
  of the wrong arity.

A class name is a valid type annotation, and — like a hoisted `fn` — a class
declared later in the file is visible earlier:

```oskel
fn area(r: Rect): int { return r.w * r.h; }

class Rect {
  w: int;
  h: int;
  fn init(w: int, h: int) { self.w = w; self.h = h; }
}

let r: Rect = Rect(3, 5);
print(area(r));   // 15
```

Two instances of the same class compare structurally over their declared
fields (§3.2): the method table lives outside the map entries, so the
per-instance method closures never take part in `==`. The class name is part of
the identity, so an instance is never equal to a plain map — the `struct Point`
distinction — or to an instance of a different class, including a subclass
instance against its parent. The identity is the class **name**, so a class of
the same name declared in another module is the same class.

Because a class desugars to a top-level constructor `fn`, its name **is** a
module's public name: a class declared in a module is reachable through the
qualified form, and `geom.Point(3, 4)` calls the constructor (the value is a
`function`). This differs from a `struct`, whose name is not a value and stays
local to its file. A module can still export a plain constructor function
instead when it wants to keep the class itself private.

`class` is a **reserved word** from 0.1.0 on: a variable or function named
`class` no longer parses.

### 4.7.1 `extends` and `super`

A class may extend **one** parent class. The child inherits every parent field
and method, may add its own, and may override a method with one of the same
arity and async-ness. The parent must be declared or imported somewhere in the
module; a class may extend one declared later, because classes are hoisted:

```oskel
class Animal {
  name: string;
  fn init(name: string) { self.name = name; }
  fn speak(): string { return "..."; }
  fn describe(): string { return self.name + ":" + self.speak(); }
}

class Dog extends Animal {
  fn init(name: string) { super(name); }
  fn speak(): string { return "woof"; }
}

class Puppy extends Dog {
  fn speak(): string { return "yip"; }
  fn parentSpeak(): string { return super.speak(); }
}

let a: Animal = Dog("Rex");
print(a.describe());          // Rex:woof
print(Puppy("Bit").describe());   // Bit:yip
print(Puppy("Bit").parentSpeak()); // woof
print(type(Puppy("Bit")));        // Puppy
```

- **`super(...)` runs the parent's `init`.** A child `init` that does not call
  it gets an implicit zero-argument call when the parent's `init` takes no
  arguments. If the parent's `init` takes arguments, the child must call
  `super(...)`; otherwise the compiler reports the missing call. A child
  without `init` inherits the nearest parent `init`, including its parameters,
  so `Puppy("Bit")` forwards the argument through `Dog` to `Animal`.
- **`super.method(...)` reads the parent's method table.** The lookup is
  lexical: in `Puppy`, `super.speak()` calls `Dog.speak` even though
  `Animal.speak` also exists. In `Dog`, the same expression calls
  `Animal.speak`. This makes each level's `super` independent of the dynamic
  type of the receiver.
- **An override must keep the parent's arity and async-ness.** `init` may change
  its parameter list, because it defines the child's constructor signature; an
  ordinary method may not. Overriding an `async fn` with a synchronous method
  (or the reverse) is a compile error.
- **`@Override` asserts that a method overrides something.** A method marked
  `@Override` must override one the parent declares or one an implemented
  interface requires; otherwise the compiler reports it instead of accepting a
  method that is a silent addition (§7.7.3). The annotation is compile-time
  metadata and emits nothing.
- **Fields are inherited, not copied into the child declaration.** A child may
  not redeclare a parent field, and a field may not share a name with a method
  anywhere in the hierarchy: both are keys of the same instance map. Parent
  defaults are evaluated by the parent's builder, then the child's defaults and
  `init` run.
- **The child is assignable to its ancestors and their interfaces.** A class
  instance is still a plain map at run time, but the compiler records the
  declared hierarchy, so `let a: Animal = Dog("Rex")` and
  `let n: Named = Dog("Rex")` are checked. `type(instance)` still reports the
  most-derived class name, and method calls dispatch dynamically.

`super` is only valid inside a class that has a parent, and only in a method or
`init` body. An unknown parent, a cycle (`A extends B`, `B extends A`), a
duplicate field and a bad override are all compile errors. Inheritance is
parser desugaring over the same map-plus-closures shape as a plain class, so the
VM, the AOT backend and WASM run it identically.

**Across modules.** A parent may be imported. A selective import binds the class
by its own name, a qualified import as `alias.Class`, and a class module (a
PascalCase module exporting one class of the same name) binds the class itself:

```oskel
import { Animal } from modules.animals;
import modules.animals as zoo;
import modules.Dog;

class LocalDog extends Animal { /* ... */ }
class QualifiedDog extends zoo.Dog { /* ... */ }
class ModuleDog extends Dog { /* ... */ }
```

The parser reads the imported module's effective class shapes, so the child sees
the parent's fields, methods and `init` signature before the compiler loads the
module. The generated field and method builders stay internal (`$` names), so
they do not become user-visible exports; they are reachable only through the
class the import binds.

A plain `import modules.animals;` binds `animals.Animal` (and
`modules.animals.Animal`), never `Animal` on its own, so `extends Animal` after
it is an error rather than a silent addition: the diagnostic names the modules
the file does import (`class 'Dog' extends unknown class 'Animal' (this file
imports: modules.animals)`). A selective import (`import { Animal } from
modules.animals;`) or a wildcard is what binds the plain name, and the same
rule holds for the interfaces of an `implements` list.

### 4.7.2 `interface` and `trait`


An `interface` declares a **compile-time contract**: a set of method names and
their arities. `trait` is a **deprecated** spelling alias for the same
declaration: it still compiles to the identical contract and reports
`'trait' is deprecated; write 'interface'`, and the keyword is expected to be
released in a future major version. A method may be abstract
(`fn area(): double;`) or carry a default body that an implementing class
inherits when it does not override it. Interfaces add no runtime value and no
bytecode; they exist so a class can state what it provides and the parser can
reject a class that does not:

```oskel
interface Shape {
  fn area(): double;
  fn name(): string;
}

interface Describable {
  fn describe(): string;
}

class Circle implements Shape, Describable {
  r: double;
  fn init(r: double) { self.r = r; }
  fn area(): double { return 3.0 * self.r * self.r; }
  fn name(): string { return "circle"; }
  fn describe(): string { return self.name() + ":" + str(self.area()); }
}
```

`implements` accepts a comma-separated list. Every listed interface must be
declared or imported somewhere in the module (an interface may come after the
class that implements it) and the class must provide every abstract method with
the declared arity. A method inherited from a parent class satisfies the
contract too, so a child of a conforming class conforms without repeating
`implements`; listing an interface again revalidates the inherited methods.

A missing method, a wrong arity, a variadic mismatch or an unknown interface is
a compile error, so the contract cannot drift silently. A default method is
injected into an implementing class that does not override it; two interfaces
that supply different defaults for the same method name are a conflict, and a
default cannot collide with a field of the implementing class.

```oskel
interface Named {
  fn name(): string;
  fn greet(): string { return "Hello " + self.name(); }
}

class Base { fn name(): string { return "base"; } }
class Child extends Base implements Named { }

print(Child().greet());   // Hello base
```

**Across modules.** An interface is a compile-time export of its module. A
selective or wildcard import makes it visible by its own name; a qualified
import makes it visible as `alias.Interface`:

```oskel
import { Shape, Named } from modules.geometry;

class A implements Shape, Named { /* ... */ }
```

A qualified import (`import modules.geometry as geo;`) exposes it as
`geo.Shape` (and `import modules.geometry;` as `modules.geometry.Shape`, or
`geometry.Shape` through the short leaf); a wildcard import
(`import modules.geometry.*;`) exposes it by its own name. The three forms
are alternatives for one module, not a combination: importing the same module
several ways would bind its values repeatedly.

The import binds no runtime value: an interface has no table entry, so a
selective import of one emits no `GETTABLE`/`SETTABLE`. It is still a valid
export name, which is what lets the compiler accept it in the selective list.
A module that imports an interface may itself implement it in a class, but it
does not re-export the interface to its own consumers.

Interfaces are **not** a runtime type. A class instance is still the class
desugaring (a field map plus a method table), and `type(instance)` reports the
class name. Polymorphism is dynamic: a list may hold instances of different
classes and a call dispatches to the receiver's own method table. The compiler
does use the declared hierarchy for assignability, so an instance of a class
that implements an interface (directly or through a parent) can bind to an
annotation naming that interface. Inheritance itself is limited to one parent
class (§4.7.1); an interface contributes method signatures and optional default
bodies, not fields or state.

### 4.8 `enum`

An `enum` declares a **scoped set of integer constants**. The declaration is
compile-time metadata: it emits no bytecode, adds no opcode, and each use folds
to the integer it names, so the VM, the AOT backend and WASM run it identically.

```oskel
enum Color { RED, GREEN, BLUE }
enum Status { OK = 200, NOT_FOUND = 404, SERVER_ERROR }

print(Color.RED);        // 0
print(Color.BLUE);       // 2
print(Status.NOT_FOUND); // 404
print(Status.SERVER_ERROR); // 405
```

**Numbering.** Members start at `0` and continue from the previous one. An
explicit `= <constant>` restarts the sequence; the next member follows it. The
value is a constant expression, so it may use literals, arithmetic, an earlier
member, or an earlier top-level `const`:

```oskel
enum Flags { NONE = 0, READ = 1, WRITE = 2, ALL = READ | WRITE }
enum Signed { A = -1, B, C = A + 10 }
```

A float, a string, a call or a forward reference is rejected at parse time, and
auto-numbering past `INT64_MAX` is an error rather than a wrap-around.

**A member is an `int` value at run time.** `Color.RED + 1` is `1`,
`int(Color.RED)` is `0`, and `Color.RED == 0` is `true`. The enum name exists
only in the type checker, which keeps the annotation meaningful and rejects
mixing unrelated enums.

**`enum` is a type.** The name annotates a binding, a parameter or a return
type, and only the same enum (or `any`/an untyped slot) accepts its value:

```oskel
fn paint(c: Color): string {
  if (c == Color.RED) { return "red"; }
  return "other";
}

let c: Color = Color.GREEN;   // ok
let n: int = Color.GREEN;     // error: an enum value is not an int
let m: int = int(Color.GREEN); // ok: explicit conversion
```

A nullable `Color?` accepts `nil` and a `Color`; a non-nullable `Color` rejects
`nil`. Two different enums are different types even though both are integers at
run time.

**`switch` labels.** A `switch` accepts the qualified form and, when exactly one
enum declares the name, the bare form:

```oskel
fn name(c: Color): string {
  switch (c) {
    case Color.RED: { return "red"; }
    case GREEN:     { return "green"; }   // bare member, one enum owns it
    case BLUE:      { return "blue"; }
  }
  return "?";
}
```

A bare member is also allowed in a constant initializer
(`const FAVORITE = Status.NOT_FOUND;`). Anywhere else the qualified form is
required: a bare member is not a runtime binding. If two enums declare the same
member name, a bare use is an error and the message names the qualified
choices. A declared binding (`let`, `var`, `const`, `fn`, an import alias) with
the same name shadows the member; a mutable binding is not a fixed `case` label.

**Naming.** The enum name is a **namespace**, not a value: `let Color = ...`,
`fn Color()`, a parameter named `Color`, and a `struct`/`class` named `Color` are
rejected. A member name may repeat across enums (`Color.RED`, `Shape.RED`); only
the bare form is ambiguous. `Color` alone (without `.MEMBER`) is an error.

**Scope.** `enum` is top-level only, like `struct` and `class`. A module may
declare and use its own enums, and it **exports** them as compile-time
metadata (not as a value in its module table). An importer names one with a
qualified path, a selective import or a wildcard import:

```oskel
import geom;                  // geom.Color.RED
import geom as g;             // g.Color.RED
import { Color } from geom;   // Color.RED, and bare RED
import geom.*;                // Color.RED, and bare RED
let c: geom.Color = geom.Color.RED;
```

A dotted module path also exposes its short last segment (`import pkg.geom;`
makes `geom.Color` valid beside `pkg.geom.Color`), exactly like the module
binding. An imported enum keeps its own type across the boundary: `geom.Color`
and a local `Color` are different types, and a `switch` over the imported enum
is exhaustive against its members. An imported enum is not a value: `geom.Color`
alone is an error, and a selective or wildcard import binds the enum as a type,
not as a runtime global.

`enum` is a **reserved word** from 0.1.0 on.

---

### 4.9 `async fn`, `await`, `spawn`, `yield`, `cancel` and `sleep` (partial)

> **PHASE 11.2.3 suspends every construct that can contain an `await`; 11.2.4a adds top-level `await`.**
> Calling an `async fn` returns a pending `Future` and enqueues its task;
> `await` parks the current task on the future and resumes it from a `pc`
> dispatch when the future settles, and `yield()` parks it at the back of
> the ready queue. Loops, `switch`, `defer` and `try` may all contain an
> `await`. A top-level `await` is accepted and drains the same queue.
> Deadlock and unhandled-rejection diagnostics are 11.2.4b, the runtime
> `Future` tag is 11.2.5, cancellation plus the cooperative `sleep` are
> 11.2.5b, async lambdas, `then`/`catch` chaining and the
> `joinAll`/`allFutures`/`race` combinators are 11.2.6a, and 11.2.7 makes a
> body that raises reject its future.

An `async fn` is a function whose call returns a `Future`; the declared return
type is the payload type. `await` consumes a future and yields its payload, and
is valid inside an `async fn` or at the top level of a program or module:

```oskel
async fn fetchName(id: int): string {
  yield();
  return "user-" + str(id);
}

async fn greet(id: int): string {
  let name: string = await fetchName(id);
  return "hello, " + name;
}

async fn main(): void {
  let a = spawn greet(7);
  let b = spawn greet(8);
  print(await a);   // hello, user-7
  print(await b);   // hello, user-8
}

```

The top level of a script is not an `async fn`, but it may await directly
(PHASE 11.2.4a). The script already drains its queue before exiting, so this is
a convenience for a script that wants the payload in a top-level binding:

```oskel
let name = await fetchName(7);
print(name);   // user-7
```

- A call returns a **pending** future and enqueues its task. The task runs when
  the scheduler drains the ready queue: at `await`, at `yield()`, or before the
  script exits. `spawn f()` is the explicit enqueue; `await f()` also starts a
  pending future.
- A body that awaits is split into a resumable state machine: the step spills
  its live registers and boxed locals at a pending `await` and resumes from a
  `pc`. `await` on a pending future suspends the current task; the scheduler
  wakes it with the payload when the future settles. `yield()` suspends the
  task and puts it at the back of the ready queue, so another ready task runs
  first.
- Every construct may contain an `await`: straight-line code, `if`, loops,
  `switch`, `defer`, `try` and a ternary branch. `break`, `continue` and
  `return` work across a suspension, and a closure created before the `await`
  keeps sharing its binding after it.
- A body that **raises** -- `panic`, an out-of-range index, a failing builtin --
  rejects its future (PHASE 11.2.7). `await` answers the error value, exactly
  like a body that returned `error(...)`: `isError(await f())` is true,
  `(await f()) catch d` recovers and `f().catch(cb)` chains without a waiter.
  A fire-and-forget task whose rejection nobody observes is reported as
  `async: unhandled rejection: ...` when the script ends.
- `Future` is a built-in type. `let f: Future = fetchName(1);` is valid, and the
  same future may be awaited more than once.
- A call to an async function returns `Future`, so `let n: int = await f();`
  checks the payload. `await` on a value whose static type is neither `Future`
  nor unknown is a compile error.
- `await` is allowed inside an `async fn` and at the **top level** of a program
  or module (PHASE 11.2.4a). It is rejected inside any other function body,
  including a non-async lambda and a non-async function nested in an async one:
  entering a function body resets the async context. A lambda declared with
  `async` is its own async context, so `await`, `spawn` and `yield` work in its
  body. `spawn` and `yield` remain async-function-only; at the top level use
  `await`, which drains the queue.
- An async method is declared with `async fn` inside a class and awaited like
  any other call: `await obj.m()`. A method replacement must match its
  asyncness.
- `async fn init` is rejected: the constructor is called without `await`.
- The compiler treats `Future` as opaque (PHASE 11.2.1): indexing, slicing,
  iterating and reading or assigning a member on a `Future`-typed value are
  compile errors. A local alias, a parameter and a returned future keep the
  type, so only `await` reads the payload. The scheduler methods `cancel`,
  `then` and `catch` are the only members a future exposes (PHASE 11.2.5b and
  11.2.6a).
- At run time a future is a class-tagged map with the private fields `$state`
  (`"pending"`, `"fulfilled"` or `"rejected"`), `$value`, `$error`, `$task`,
  `$waiters` and `$handled`; `type(future)` is `"Future"`. The private names and
  the class tag keep the protocol out of the ordinary member namespace, and
  indexing an `any`-erased future is the class-instance error. A task frame is
  another map with `future`, `step`, `args`, `pc`, `regs`, `locals`, `awaiting`,
  `done`, `enqueued`, `running` and `waiting`; `pc` is the resume point,
  `regs`/`locals` are the spill and `awaiting` is the future it suspended on.
- The feature adds **no opcode and no builtin**: the factory/step split and the
  scheduler are ordinary Oskel over `NEWTABLE`/`SETTABLE`/`GETTABLE`, `CALL`
  and `RETURN`, so the VM, the AOT backend and WASM agree by construction.

#### Cancelling a task and the cooperative timer

`cancel(f)` and `f.cancel()` retire a task and report whether it was still
pending. Cancellation is cooperative: the scheduler is single-threaded, so a
task can only be retired while it is **not running** — before it starts, or
while it is suspended on a future. A task that is already running finishes its
step; a cancelled future settles with the error value
`error("async task cancelled")`, so `await` observes it like any other payload:

```oskel
async fn slow(): int {
  await sleep(50);
  return 1;
}

async fn main(): void {
  let f = slow();
  print(f.cancel());        // true: it had not started
  print(cancel(f));         // false: it is settled, so cancelling is a no-op
  print(isError(await f));  // true
  print((await f).message); // async task cancelled
  print(type(f));           // Future
}

```

| state of `f` | `cancel(f)` |
| --- | --- |
| pending, task never started or still in the ready queue | the task is removed from the queue and never runs; `true` |
| pending, task suspended on another future | the task is removed from that future's waiters; `true` |
| pending, task running (it cancels itself) | the settlement stands and the status the step returns is discarded; `true` |
| settled | no-op; `false` |
| not a `Future` | `panic(error("cancel expects a Future"))` |

A cancellation is deliberate, so it is **not** reported as an unhandled
rejection at the end of the script, and the waiter of a cancelled future
resumes with the cancellation value instead of failing. The free function
`cancel(f)` works on any value, including an `any`-erased future; the method
form needs no static type either, because the factory stores a bound closure in
the future map. That closure is created once with the future, so
`f.cancel == f.cancel` is `true` (a bound array method binds a fresh closure on
every read instead).

`sleep(ms)` is an `async fn`, not a blocking call: it publishes a deadline and
yields, so the other ready tasks keep running. The scheduler's drain loop then
parks the whole process in the host's wait hook until the earliest deadline, so
a sleeping task costs no CPU: the wait itself is the kernel's, not a spin on
`clock()`. One hook serves both halves of the wait -- an empty descriptor set is
the timer, a non-empty one is I/O readiness -- which is what `awaitReady` uses:

```oskel
let f = fsOpen("data.txt", "r");
if await awaitReady(f, 1000) {   // false when the timeout elapses first
  let line = fsRead(f, 4096);
}
```

`awaitReady(f, timeoutMs)` waits until the descriptor behind `f` is readable and
reports whether it became ready; `-1` waits without a bound. `f` is a file
handle or a raw descriptor (an `int`): a POSIX fd, a Windows CRT descriptor
in a hosted image, or a kernel handle in a freestanding one, so a socket
from `std.internal.net` can use the same hook on POSIX. A regular file is always readable, so
it returns at once. The wait is bounded by the platform's timer resolution, so
a very short sleep may round up to the next tick and two short deadlines inside
one tick may wake in either order.

A freestanding or hosted Linux image parks in `poll(2)`. A Windows image waits
on kernel handles with `WaitForMultipleObjects` and parks its timer in `Sleep`.
Bare metal has no descriptor source, so it spins on its monotonic clock for the
timer and reports a descriptor set as a runtime error. A WebAssembly module
parks its timer in the host's `oskel.sleep` import and reports a descriptor set
as unsupported. Neither target has a descriptor source, so the descriptor
bindings there are open by design and a program that needs them belongs on a
hosted target.

```oskel
async fn ticker(): void {
  await sleep(10);
  print("tick");
}

async fn main(): void {
  let t = spawn ticker();
  await t;
}

```

#### Async lambdas, chaining and combinators

A lambda may be declared `async`, before either the parenthesized or the
single-parameter form. Its body is its own async context, so `await`, `spawn`
and `yield` work inside it; a non-async lambda still rejects `await`:

```oskel
let twice = async (x: int) => {
  await sleep(1);
  return x * 2;
};
print(await twice(21));   // 42
```

`future.then(cb)` returns a future for the callback's result. It awaits the
receiver, propagates an error value without calling `cb`, and otherwise calls
`cb` with the payload. If `cb` is an async function (or an async lambda), its
future is flattened, so a chain stays one future per link. `future.catch(cb)`
is the recovery path: it calls `cb` only when the payload is an error value, and
also flattens a future the callback returns. Both methods are bound closures
stored in the future map, so `f.then == f.then` is `true`:

```oskel
let value = inc(1).then((v) => v * 2).then((v) => v + 1);
print(await value);       // 5

let recovered = failing().catch((err) => 99);
print(await recovered);   // 99
```

`joinAll(futures)` awaits every future in order and returns an array with each
result; an error value stays in its slot. `allFutures(futures)` is the alias,
and `race(futures)` starts every task, marks every input handled, and returns
the first settled value (a loser is not cancelled). The short names `join` and
`all` are not used because an unqualified `std.path.join` or
`std.collections.all` import already owns them:

```oskel
let both = await joinAll([inc(1), inc(2)]);   // [2, 3]
let first = await race([inc(5), inc(6)]);     // 6
```

An error value still crosses a future boundary as the payload and can be
inspected with `isError`. `Future` is opaque to the type checker and carries a
runtime tag: an `any`-erased value reports `type(f) == "Future"`, cannot be
indexed, and has no ordinary `state`/`value`/`error` members. A spawned task
that settles with an error and is never awaited reports an unhandled rejection
at the end of the script; a task left waiting on a future that cannot run
reports a deadlock instead of hanging. Asynchronous I/O (a real event loop) is
still open; `sleep` remains the cooperative timer.

**Contract with `std.thread`.** `async fn` and `std.thread` are two different
concurrency models and do not mix. The scheduler is single-threaded: it keeps
its ready queue and task table in ordinary module globals and assumes one thread
owns them. A worker started by `thread.start` shares the global table with the
main thread but has no scheduler of its own, so a worker must not call an
`async fn`, `spawn`, `await`, `yield` or `sleep`. Doing so mutates the shared
scheduler state while the main thread may be draining it, which is an
unsynchronised data race with no defined result. `thread.Mutex` and
`thread.Channel` synchronise the values *you* choose to protect; the runtime's
global-table lock protects a global *slot*, never the array or map behind it,
and never the scheduler. Use `async` for cooperative work on the main thread and
`std.thread` with `Mutex`/`Channel` for real parallelism, not both in one
worker. See §12.8.2 for the thread side.

---

## 5. Operators

### 5.1 Precedence

From highest to lowest precedence:

| Precedence | Operators | Associativity |
| --- | --- | --- |
| 1 | `()` `[]` `.` `?.` `!!` `++` `--` (postfix) | left |
| 2 | `**` | right |
| 3 | `!` `-` `+` `~` `++` `--` (unary/prefix) `try` (prefix) | right |
| 4 | `*` `/` `%` | left |
| 5 | `+` `-` | left |
| 6 | `..` `..=` | left |
| 7 | `<<` `>>` | left |
| 8 | `<` `<=` `>` `>=` `in` | left |
| 9 | `==` `!=` | left |
| 10 | `&` | left |
| 11 | `^` | left |
| 12 | `\|` | left |
| 13 | `&&` | left |
| 14 | `\|\|` | left |
| 15 | `??` | left |
| 16 | `catch` | left |
| 17 | `?:` | right |
| 18 | `=` `+=` `-=` `*=` `/=` `%=` `**=` `&=` `\|=` `^=` `<<=` `>>=` `&&=` `\|\|=` `??=` | right |

Notes:

- `**` is right-associative: `2 ** 3 ** 2` is `2 ** (3 ** 2) = 512`.
- Unary minus has lower precedence than `**`: `-2 ** 2` is `-(2 ** 2) = -4`.
- Ranges have higher precedence than shifts and comparisons: `2 in 1..5` is equivalent to `2 in (1..5)`.
- Comparisons do not chain: `1 < 2 < 3` tries to compare a boolean with an integer and produces an error.
- `??` binds looser than `||`: `a || b ?? c` groups as `(a || b) ?? c`.
- `catch` binds looser than `??` and is left-associative: `a() catch b() catch c` recovers at the first failure (see §13.3).
- `!!` is postfix and binds tightest, next to member access: `a?.b!!` asserts on the result of the access.
- Because `!!` is a single token, prefix double negation is not available; write `!(!x)` where a double negation is needed.

### 5.2 Arithmetic

| Operator | Description |
| --- | --- |
| `+` | Addition of numbers, concatenation of strings or arrays. |
| `-` | Subtraction. |
| `*` | Multiplication. |
| `/` | Division. |
| `%` | Remainder. |
| `**` | Power. |

Rules:

- If both operands are `int`, `+ - * / %` produce `int`.
- Integer division truncates toward zero: `7 / 2 == 3`, `-7 / 2 == -3`.
- The integer remainder takes the sign of the dividend: `-7 % 3 == -1`.
- If an operand is `float`, the result is `float`; if an operand is `double`, the result is `double`. A `float` with a `double` promotes to `double`.
- Dividing or taking the remainder with a zero divisor is a runtime error, for floating-point types too.
- `**` returns `int` if base and exponent are integers and the exponent is not negative; otherwise it uses `std::pow` and returns `double`.
- `int` overflow wraps around (two's complement).
- `+` concatenates two strings and also two arrays (creating a new array).

```oskel
assertEq(7 / 2, 3);
assertEq(7 / 2.0, 3.5);
assertEq(type(1.5f + 1.5f), "float");
assertEq(type(1.5f + 1.5), "double");
assertEq(2 ** 10, 1024);
assertEq("a" + "b", "ab");
assertEq([1] + [2], [1, 2]);
```

### 5.3 Comparison

`<`, `<=`, `>`, `>=` work with:

- two numbers (`int`, `float` or `double`, mixed);
- two strings (lexicographic order by UTF-8 bytes);
- two booleans (`false < true`).

Comparing incompatible types is an error.

### 5.4 Equality

`==` and `!=` use the structural equality described in section 3.2.

### 5.5 Logical

| Operator | Description |
| --- | --- |
| `!` | Logical negation; always returns `bool`. |
| `&&` | Logical AND with short-circuiting. |
| `\|\|` | Logical OR with short-circuiting. |

`&&` and `||` **return one of their operands**, not a boolean:

```oskel
assertEq(nil || "default", "default");
assertEq("value" || "default", "value");
assertEq(false && 123, false);
assertEq(true && 123, 123);
assertEq(nil && 123, nil);
```

The right operand is only evaluated if needed.

### 5.6 Bitwise

| Operator | Description |
| --- | --- |
| `&` | Bitwise AND. |
| `\|` | Bitwise OR. |
| `^` | Bitwise XOR. |
| `~` | One's complement (unary). |
| `<<` | Left shift. |
| `>>` | Arithmetic (signed) right shift. |

They only accept `int`. Shifting requires a count between 0 and 63.

```oskel
assertEq(6 & 3, 2);
assertEq(6 | 3, 7);
assertEq(1 << 4, 16);
assertEq(256 >> 3, 32);
assertEq(~0, -1);
```

Each bitwise operator also has a compound form (`&=`, `|=`, `^=`, `<<=`,
`>>=`); see section 5.9.

### 5.7 Membership

The `in` operator tests membership:

| Right side | Behavior |
| --- | --- |
| array | Structural equality with some element. |
| map | The left side must be a string; checks whether the key exists. |
| string | The left side must be a string; checks whether it is a substring. |
| range | The left side must be an integer; checks whether it lies within the range. |

```oskel
assertEq(2 in [1, 2, 3], true);
assertEq("a" in {a: 1}, true);
assertEq("ell" in "hello", true);
assertEq(5 in 1..10, true);
```

### 5.8 Ternary

```oskel
let label = age >= 18 ? "adult" : "minor";
```

Only the chosen branch is evaluated. It can be nested:

```oskel
let size = n > 100 ? "large" : n > 10 ? "medium" : "small";
```

### 5.8.1 Null-safe operators

| Operator | Form | Result |
| --- | --- | --- |
| Null coalescing | `a ?? b` | `a` unless it is `nil`, in which case `b` |
| Safe access | `a?.b` | `nil` when `a` is `nil`, otherwise `a.b` |
| Non-null assertion | `a!!` | `a`, or a runtime error when `a` is `nil` |

```oskel
let name: string? = nil;
print(name ?? "anonymous");   // "anonymous"

let m: map? = {k: 1};
print(m?.k);                  // 1
let empty: map? = nil;
print(empty?.k);              // nil

let s: string? = "ok";
print(s!!);                   // "ok"
```

Only `nil` triggers the fallback and the guard, so `0`, `false` and `""` are
kept: these operators are not truthiness. `??` short-circuits (its right-hand
side is evaluated only when the left is `nil`), and `a?.b` is read-only. See
[4.6 Type annotations](#46-type-annotations) for the full rules.

### 5.9 Assignment

Assignment is an expression and returns the assigned value:

```oskel
var x = 0;
let y = (x = 5);
assertEq(x, 5);
assertEq(y, 5);

var a = 0;
var b = 0;
let c = (a = b = 3); // right-associative
```

Compound operators:

```oskel
x += 1;
x -= 1;
x *= 2;
x /= 2;
x %= 3;
x **= 2;
x &= 0xF0;
x |= 0x0F;
x ^= 0xFF;
x <<= 2;
x >>= 1;
```

The bitwise compounds are the `&`, `|`, `^`, `<<` and `>>` operators in
assignment form: `x &= y` is exactly `x = x & y`, so they accept only `int`
operands and a shift count between 0 and 63, and they lower to the existing
`BAND`/`BOR`/`BXOR`/`SHL`/`SHR` opcodes (no new opcode).

They also work on indexes and members:

```oskel
let data = [1, 2];
data[0] += 10;
data[0] *= 2;
data[0] <<= 1;

let person = {age: 36};
person.age += 1;
person["age"] &= 0x7F;
```

The logical operators have a compound form too. Each one short-circuits exactly
like its binary counterpart and writes the target back only when it does not,
so the right-hand side is evaluated at most once:

```oskel
var name = nil;
name ??= "anon";  // assigns only when `name` is nil

var count = 0;    // 0 is truthy in Oskel
count ||= 10;     // not assigned: `count` is already truthy

var flag = true;
flag &&= check(); // calls `check()` and assigns its result
```

- `a ??= b` is `a = a ?? b`: assign `b` only when `a` is nil (`false` and `0`
  are kept).
- `a ||= b` is `a = a || b`: assign `b` only when `a` is falsy (`false` or
  `nil`).
- `a &&= b` is `a = a && b`: assign `b` only when `a` is truthy.

Like the other compound operators, they work on indexes and members
(`data[0] ??= 1`, `obj.name ||= "x"`) and yield the target's final value. They
read the target once and lower to the existing opcodes (`EQ`/`NEQ`,
`JMP_IF_FALSE`/`JMP_IF_TRUE`, `MOVE`), so no opcode is added.

### 5.10 Increment and decrement

`++` and `--` update a variable, an index or a member by one. The prefix form
yields the new value; the postfix form yields the old one:

```oskel
var n = 1;
assertEq(n++, 1);
assertEq(n, 2);
assertEq(++n, 3);
assertEq(n--, 3);
assertEq(--n, 1);
```

The target is evaluated once, so `a[i]++` reads the index once and writes the
same element back. Updates accept the same targets as assignment; a `let` or
`const` binding is rejected at compile time, and `a?.b` is read-only and is not
a valid target. They are numeric operations: applying one to a non-numeric
target raises the same unsupported-operand error as `+` or `-`. No new opcode
is added; the compiler lowers an update to `GET`, `ADD`/`SUB` with one and
`SET`.

---

## 6. Statements

### 6.1 Expression statements

An expression followed by `;` is evaluated and its result is discarded:

```oskel
1 + 2;
print("hello");
```

### 6.2 Blocks

```oskel
{
  let temporary = 1;
  print(temporary);
}
```

Blocks create a new scope. An empty `;` statement is also valid.

### 6.3 `if` / `else`

The condition goes in parentheses. The body is usually a block:

```oskel
if (age >= 18) {
  print("adult");
} else if (age >= 13) {
  print("teenager");
} else {
  print("minor");
}
```

A body may also be a single statement without braces. It is wrapped in a
block, so its bytecode is the same as the brace form, it is a scope of its own
(a `let` in it does not leak) and a `defer` in it runs when the body exits:

```oskel
if (x > 0) print("positive"); else print("non-positive");

if (n >= 90) return "A";
else if (n >= 70) return "B";
else return "C";
```

The dangling `else` binds to the nearest `if`, like C. The same brace-less form
works for `while`, `for` and `for-in` (§6.4, §6.5, §6.6).

### 6.4 `while` and `do`/`while`

`while` tests its condition before each iteration:

```oskel
var i = 0;
while (i < 5) {
  print(i);
  i += 1;
}
```

`do { ... } while (cond);` is the post-test form: the body runs once before the
condition is checked, so it always runs at least once. The trailing `;` after
the condition is optional.

```oskel
var n = 0;
do {
  n += 1;
} while (n < 3);   // runs three times

do { n += 1; } while (false);   // runs once
```

In both loops `break` leaves the loop, `continue` re-tests the condition (in a
`do`/`while` it jumps to the condition, not to the top of the body), and a
`defer` in the body runs on every exit path.

### 6.5 Classic `for`

```oskel
for (var i = 0; i < 5; i += 1) {
  print(i);
}
```

Any of the three clauses may be omitted:

```oskel
for (;;) {
  break;
}
```

The variable declared in the initializer lives in a scope of its own for the loop. The body additionally creates a new scope on every iteration.

### 6.6 `for ... in`

Syntax, with or without parentheses:

```oskel
for value in [10, 20, 30] {
  print(value);
}

for (value in [10, 20, 30]) {
  print(value);
}
```

The two spellings are equivalent. The parenthesized form is told apart from a
classic `for` header by the lookahead `( name in` (or `( name , name in` for
the key/value form), so `for (var i = 0; ...)` is unaffected.

You can iterate over:

- **arrays**: in order, by value;
- **strings**: by code point, each one as a one-character string;
- **maps**: by key, in insertion order;
- **ranges**: ascending or descending depending on the bounds.

```oskel
for c in "abc" {
  print(c.upper());
}

for key in {a: 1, b: 2} {
  print(key);
}

for n in 1..=3 {
  print(n);
}
```

A **map** also accepts a second loop variable after a comma: `for k, v in map`
binds the key to the first variable and its value to the second, so a map is
walked as entries without going through `entries()`. The parenthesized form
`for (k, v in map)` is the same. Key/value iteration is only valid for maps;
any other iterable raises a runtime error. `ITER` yields the paired value
directly, so the value form costs no extra lookup and does not change the
iteration order or the live-mutation rules below.

```oskel
for key, value in {a: 1, b: 2} {
  print("${key} = ${value}");
}
```

The iterable is evaluated only once. Arrays and maps are iterated **live**: an array is walked by index and a map over its keys, both as they exist at each step, so mutating the collection inside the body changes what the loop sees. Appending to an array extends the loop; removing an element that the cursor has not reached skips it. Iterate over a copy (for example `for x in a.slice()` or `for k in m.keys()`) when the body mutates the collection. Ranges are iterated lazily: no intermediate array is created, so `for i in 0..1000000000 { ... }` runs in constant memory. The iteration variable gets a fresh binding on every turn, so closures created inside the body capture different values.

### 6.7 `break` and `continue`

```oskel
for n in 0..10 {
  if (n % 2 == 0) {
    continue;
  }
  if (n > 7) {
    break;
  }
  print(n);
}
```

They only affect the innermost loop by default. A loop may be named with a
label before it, and `break`/`continue` may name that label to leave or
re-test an outer loop instead:

```oskel
search: for row in 0..9 {
  for col in 0..9 {
    if (row * 9 + col == target) {
      found = row * 9 + col;
      break search;
    }
  }
}
```

A label may precede only a `for`, `while` or `do` loop. The name is visible
only inside that loop's body, the innermost loop with the name wins when a
nested loop reuses it, and a name that no enclosing loop declares is an error.
Like the unlabeled form, a labeled jump cannot cross a function boundary, and
`break`/`continue` inside a `defer` block cannot leave it.

### 6.8 `return`

```oskel
fn maximum(a, b) {
  if (a > b) {
    return a;
  }
  return b;
}
```

`return;` returns `nil`. Using `return` outside a function is an error.

### 6.9 Function declarations

```oskel
fn name(parameter1, parameter2) {
  // body
  return value;
}
```

They can be declared in the global scope or inside a block. They are hoisted within their block. See section 7.

### 6.10 `switch`

```oskel
switch (value) {
  case 1: {
    print("one");
  }
  case 2: case 3: {
    print("two or three");
  }
  case 10..=20: {
    print("in the teens");
  }
  default: {
    print("something else");
  }
}
```

A `switch` evaluates its subject **exactly once** and compares it against the case labels in order. A label is a **literal** (`nil`, `true`, `false`, a number or a string, optionally signed as in `-1`), an **integer range** (`10..20`, `10..=20`), a **`const` name** (a top-level `const`, or a local `const`/`let` in the same frame) whose value is used as the label, or an **enum member** (`Color.RED`, or a bare `RED` when exactly one enum declares it). A literal matches by equality; a range matches by membership, exactly like `value in 10..=20`; a `const` name or an enum member matches by equality against its value. A name that is not an immutable binding or a unique enum member (a `var`, an unknown name, a captured binding, or an ambiguous member) is a compile error, so a label is always a fixed value.

The first matching case runs and then control leaves the switch. **There is no fallthrough**: unlike C or Java, the body of the next case does not run after a match, so a forgotten `break` cannot cause a bug. Several labels may share one body (`case 2: case 3:`), and a `default` clause (at most one) runs only when nothing matched; it is optional, so a switch with no match simply does nothing.

The subject may be any expression. A clause body is a block or a **single statement**, like the body of an `if`, a `while` or a `for` (design decision D18); the bare form is wrapped in a block, so it is a scope of its own and compiles to the same bytecode. Each case body has its own scope, so a `let` declared there stays local. `break` and `continue` inside a switch bind to the enclosing loop (the switch is not a loop), and `return` works as usual inside a case. Because the bytecode is built from the existing `EQ`, `IN` and `JMP` instructions, `switch` adds no opcode.

```oskel
fn classify(n) {
  switch (n) {
    case 0: return "zero";
    case 1..=9: { return "small"; }
    default: return "big";
  }
}
```

### 6.10.1 `match`

```oskel
enum Color { RED, GREEN, BLUE }

fn describe(v: int | string | error): string {
  var out = "";
  match (v) {
    case 0:                    { out = "zero"; }
    case 1 | 2:                { out = "small"; }
    case 3..=5:                { out = "a few"; }
    case int:                  { out = "int " + str(v); }  // v is an int here
    case string if len(v) > 3: { out = "long text"; }      // a guard
    case string:               { out = "text"; }
    case error(e):             { out = "error: " + e.message; }
  }
  return out;
}
```

`match` dispatches on the **shape** of a value instead of on one equality test.
The subject is evaluated once and the arms are tested in order; the first pattern
that matches (and whose guard is true) runs, and control leaves the `match`.
There is no fallthrough, exactly like `switch`.

`match` has two forms. As a **statement** each arm runs a `{ ... }` block or a
single statement (the same rule a `switch` clause follows) and the construct has
no value. Where a value is expected -- `return`, a `let`, an assignment, a call
argument -- each arm is an **expression** instead, and the expression of the
first matching arm is the value of the whole `match`:

```oskel
fn describe(v: int | string | error): string {
  return match (v) {
    case 0:                    "zero";
    case 1 | 2:                "small";
    case 3..=5:                "a few";
    case int:                  "int " + str(v);      // v is an int here
    case string if len(v) > 3: "long text";
    case string:               "text";
    case error(e):             "error: " + e.message;
  };
}
```

Both forms share the subject, the patterns, the guards, the narrowing and the
exhaustiveness rule; only the body differs. In the expression form a `{ ... }` is
a map literal, not a block -- the block spelling belongs to the statement form.

| Pattern | Matches |
| --- | --- |
| `1`, `-2`, `"a"`, `true`, `nil`, `Color.RED`, `LIMIT` | that fixed value (`EQ`) |
| `1..5`, `1..=5` | an `int` in the range (`IN`) |
| `int`, `float`, `double`, `bool`, `string`, `error`, `array`, `map`, `function`, `range` | a value whose `type()` is that name |
| `error(e)` | an error, binding it to `e` |
| `Point { x, y }` | a struct or class value, binding the fields |
| `[a, b]`, `[first, ...rest]` | an array of that length, binding the elements |
| `let name` | anything, binding the subject |
| `_` | anything, binding nothing |

Several patterns may share one arm (`case 1 | 2:`); an arm with more than one
pattern cannot bind names, because the body would see a name only one of the
alternatives produced. A **guard** (`case string if len(v) > 0:`) runs after the
pattern matched and before the body; when it is false the next arm is tried. The
body is a `{ ... }` block with its own scope, and the names a pattern binds live
in that scope. Inside a destructuring pattern a bare name **binds** the value
(`Point { x, y }`, `[a, b]`), while at the top of an arm a bare name is a
constant or an enum member, because `let name` is the explicit binding spelling
there.

A **type pattern narrows** the subject inside its arm (§4.5), so `v + 1` is an
`int` addition in `case int:` above and `e.message` reads an error field in
`case error(e):`. That is what finally makes a union useful at a call site:

```oskel
match (result) {          // result: int | error
  case int:      { print(result + 1); }
  case error(e): { print(e.message); }
}
```

The match must be **exhaustive**, and that is checked at compile time: a
`default` arm, a `let`/`_` pattern, every member of an enum subject, both `true`
and `false` for a `bool`, or every alternative of a union (plus `nil` when it is
nullable) covers it. Anything else is a compile error naming what is missing, so
a value can never fall through silently. A pattern after a catch-all that has no
guard is unreachable and is rejected too. In the expression form the same rule is
what guarantees that an arm always answers.

A **struct pattern** can only prove "is a map", because a struct is erased at run
time (§4.6): `case Point { x, y }` matches any map with those fields (a missing
field binds `nil`). A **class pattern** proves the class name, because a class
instance reports it (`type(p) == "Point"`); a subclass instance reports its own
class, so a match on a class still needs a `default`. A range pattern only tests
an integer (the compiler emits the type test), so `case 1..5` never raises on a
string.

The subject's own type is not changed by a `match`: if a value does not fit its
declared type at run time, no arm matches. The statement then does nothing, the
same rule `switch` follows, and the expression form answers `nil` -- it still has
to produce a value. Because the tests are built from `EQ`, `IN`,
`GETTABLE`, `LT`, `JMP` and the `type`/`len`/`$slice` builtins, `match` adds no
opcode and runs identically on the VM, a compiled binary and WebAssembly.

```oskel
match (value) {
  case Point { x, y }:   { print(x + y); }
  case [a, b]:           { print(a + b); }
  case [first, ...rest]: { print(first, len(rest)); }
  default:               { print("something else"); }
}
```

`match` is a keyword, so the standard library's glob and regex matchers are
spelled `std.glob.matches` and `std.regex.matches`.

### 6.11 `defer`

```oskel
fn readConfig(path) {
  let file = open(path);
  defer {
    file.close();
  }
  // ... use `file` ...
  return parse(file.read());
}
```

`defer` registers a block to run when the **enclosing scope exits**. The block does not run where it is written: the compiler inlines it at every exit from that scope, so it runs whether the scope is left normally (falling off the end), through `return`, or through the `break`/`continue` that leave it. This makes `defer` the idiomatic way to release a resource, mirroring Go's `defer`.

Several deferred blocks in the same scope run in **LIFO order**: the last one declared runs first. A `defer` inside a loop body runs once per iteration, and once more on the iteration that leaves the loop early. A standalone block is a scope too, so its deferred blocks run when the block ends.

The body must be a `{ ... }` block, and `defer` may only appear inside a function body (at the program top level there is no scope exit to attach it to). A deferred block cannot contain a `return`, `break` or `continue` that would leave the block itself: that would re-enter the teardown that is running it. A loop or a nested function declared *inside* the deferred block is a fresh boundary, so its own `break`/`return` is allowed.

Because the deferred blocks are inlined at the scope exits, `defer` adds no opcode and no VM support.

```oskel
fn lifo() {
  var log = [];
  defer { log.push("first"); }
  defer { log.push("second"); }
  log.push("body");
  return log; // ["body", "second", "first"]
}
```

---

## 7. Functions and closures

### 7.1 Declarations and calls

```oskel
fn add(a, b) {
  return a + b;
}

print(add(2, 3)); // 5
```

A function whose body is a single expression can use the short form with `=>`. It needs a terminating `;`:

```oskel
fn square(x) => x * x;

print(square(4)); // 16
```

The number of arguments must match the number of parameters exactly, unless the
last parameter is **variadic**. A parameter written `rest...` collects every
extra argument into an array; the `...` follows the optional type annotation
(`rest...` or `parts: int...`), which describes the elements, not the array.
A variadic parameter must be the last one, and a function may have at most one.
A trailing comma is allowed after it (`fn f(a, rest...,)`), like after any other
last parameter.

```oskel
fn sum(first, rest...) {
  var total = first;
  for x in rest {
    total += x;
  }
  return total;
}

print(sum(1));          // 1
print(sum(1, 2, 3));    // 6
print(sum(1, 2, 3, 4)); // 10
```

`rest` is an ordinary array inside the body, so `len(rest)`, indexing and
`for ... in rest` all work. There are no default parameters.

Parameters are local. Arrays and maps are passed by reference; reassigning the parameter inside the function does not change the caller's variable.

A direct call is checked at compile time against the parameter list: the arity
must match, and each argument must be assignable to its parameter's annotation.
The rule is the same one that governs a declaration and an assignment, so
`int` widens to `float`/`double`, `nil` is accepted where `int?` is declared, and
a parameter typed `any` — or left unannotated — accepts anything. A `...`
variadic parameter accepts any number of extras. Because a function is a
first-class value, the check only applies while the name still refers to its
declaration: reassigning it (`f = (x, y) => x + y;`) or shadowing it with a
local drops the recorded signature, and the call falls back to the run-time
guard. An indirect call (`let g = f; g(...)`) is likewise checked at run time.

```oskel
fn append(arr) {
  arr.push(1); // visible outside
}

fn replace(arr) {
  arr = [9];   // only changes the local parameter
}
```

### 7.2 Lambdas

`fn` always declares a named function. An anonymous function is written as a **lambda** with `=>`, and a function is a value:
```oskel
let double = x => {
  return x * 2;
};

let triple = x => x * 3;

let anonymous = () => {
  print("hello");
};
```

A single parameter needs no parentheses (`x => ...`); zero or several do (`() => ...`, `(a, b) => ...`). The body is either an expression, which becomes the return value, or a `{ ... }` block. Because a `{` after `=>` starts a block, a lambda that returns a map literal wraps it in parentheses: `x => ({value: x})`.

Lambdas can be passed as arguments:

```oskel
let squares = [1, 2, 3].map(x => x * x);
```

### 7.3 Recursive lambdas

A lambda bound to a variable can call itself through that variable, because the name is resolved when the lambda is called:

```oskel
let power = (base, exp) => exp == 0 ? 1 : base * power(base, exp - 1);

print(power(2, 10)); // 1024
```

For anything longer than a one-liner, prefer a declared function (`fn power(base, exp) { ... }`), which is also hoisted.

### 7.4 Closures

Functions capture the environment where they are created and keep it alive:

```oskel
fn makeCounter() {
  var n = 0;
  return () => {
    n += 1;
    return n;
  };
}

let counter = makeCounter();
print(counter()); // 1
print(counter()); // 2
```

Capture is by reference: if the captured variable changes after the function is created, the function sees the new value.

```oskel
fn example() {
  var state = 1;
  let read = () => state;
  state = 2;
  return read;
}

print(example()()); // 2
```

### 7.5 Recursion and depth

Recursion works both in declared functions and in named lambdas. The VM keeps interpreted call frames on the heap and limits the call depth to **100000**; exceeding it produces a runtime error. The limit is a runaway-recursion backstop, not the size of the C++ stack. Calls that re-enter the VM through a host builtin or callback (a recursive `pcall`, a sort comparator, an FFI callback) are additionally capped at 1000 to keep the C++ stack safe.

```oskel
fn factorial(n) {
  if (n <= 1) {
    return 1;
  }
  return n * factorial(n - 1);
}
```

### 7.6 `native fn`

A `native fn` declares a function whose body is **not** written in Oskel: the
name binds to a function the host (the VM or the future AOT runtime) already
provides, such as a standard-library builtin. The declaration is bodyless and
carries only a signature, so it emits no bytecode and adds no opcode — the name
is bound with a plain `GETGLOBAL` of the host function.

```oskel
native fn sqrt(x: double): double;

print(sqrt(9.0));   // 3
print(sqrt(16));    // 4  (int widens to double)
```

The signature is checked at compile time: a call must pass the exact number of
arguments, and each argument must be assignable to its parameter type. A
trailing `rest...` parameter makes the native variadic: the call must pass the
fixed parameters plus zero or more extras, and each extra is checked against the
variadic parameter's element type. The return type is used for inference, so
`let y: double = sqrt(4.0)` is checked like any other annotated binding. An
unannotated parameter (or `any`) turns the check off for that argument, which is
how a builtin with a loose signature is declared:

```oskel
native fn str(v: any): string;
native fn min(first: double, rest: double...): double;   // variadic
native fn len(v);                 // fully untyped parameter
native fn free(p: any): void;     // no return value (maps to C's void)

assertEq(str(42), "42");
assertEq(len([1, 2, 3]), 3);
```

The same check applies to a **qualified** call through a module namespace. A
`native fn` a module exports keeps its signature on the imported module, so
`std.math.sqrt(16.0)` is checked exactly like `sqrt(16.0)` — the arity and the
argument types are enforced, and the message names the qualified form
(`'std.math.pow' expects 2 arguments, got 1`). The check is deferred to the end
of the chunk, because a function declared before the `import` that loads the
module is compiled first, but it runs before the program executes, so a
mismatch is always a compile error rather than a run-time failure.

Like `struct`, a `native fn` is **module-level metadata**: it may only be
declared at the top level of a file. Its parameter and return types must be
type names the compiler knows (or `any`). A `void` return type is allowed and
maps directly to C's `void` in the FFI (PHASE 6.6).

A `native fn` binds the name at run time to whatever the host registered under
that name. A name the host provides nothing for is reported as such: the engine
warns once while the program is loaded
(`warning: native function '<name>' is not provided by this host; calling it
fails at run time`) and the call raises
`native function '<name>' is not provided by this host`, so a missing host
function never reads like a typo (`undefined variable '<name>'` is what an
undeclared name reports). The declaration itself still binds a value, so an
unused `native fn` is harmless and `type(name)` is `"function"`, exactly as the
AOT backend treats an unused declaration. Builtins such as `print`, `len` and
`str` are host functions, so a `native fn` declaration is the typed way to
expose one to the checker.

---

### 7.6.1 `asm fn`

`asm fn` declares a native binding whose body is **x86-64 assembly** written in
Oskel source, without a macro layer (there is no `asm!`). The declaration is
module-level metadata, like `native fn` and `extern "C"`; the body is a
target-neutral list of instructions that the AOT backend assembles. The
development VM cannot execute the body and the WebAssembly backend has no
inline assembly, so a call is a trap on the VM and a build error on WASM. Treat
an `asm fn` as **native-only**: a program that calls one is not portable across
the three engines. For portable code use a plain `fn` over the standard library
(and `extern "C"` for hosted code); `asm fn` is the escape hatch for the bare
metal and freestanding targets that need it.

```oskel
asm fn add(a: int64, b: int64): int64 {
    mov rax, rdi;
    add rax, rsi;
}

print(add(2, 3));   // 5
```

The signature is the same as `fn`: typed parameters, an optional return type,
and a body in braces. Each instruction is `mnemonic operands;` with operands
separated by commas. An operand is a 64-bit register (`rax`..`r15`), a 32-bit
sub-register (`eax`..`r15d`), a 16-bit sub-register (`ax`..`r15w`), a low-byte
sub-register (`al`..`r15b`, including `spl`/`bpl`/`sil`/`dil`), an SSE
register (`xmm0`..`xmm15`), an integer literal, or a memory operand
`[base+disp]` / `[base-disp]` / `[base+index*scale+disp]`. A memory operand
may carry an explicit width before the bracket (`byte`, `word`, `dword` or
`qword`), which a memory-immediate `mov` needs because the immediate alone
does not name a width; only `mov` accepts the width, and on a register form it
must match the register. The body names integer and pointer arguments with the
System V GPRs (`rdi`, `rsi`, `rdx`, `rcx`, `r8`, `r9`) and `float`/`double`
arguments with the XMM registers in their declaration order (`xmm0`, `xmm1`,
...); an integer or pointer result comes back in `rax` and a floating-point
result in `xmm0`. The compiler emits the prologue and the epilogue, so a body
must not `ret` or `leave` (nor write `rbp`/`rsp`).

The GPR surface supports `mov`
(register, immediate, `[base+disp]` or `[base+index*scale+disp]`, and a
memory-immediate form with an explicit `byte`/`word`/`dword`/`qword` width),
`add`/`sub`/`and`/`or`/`xor`/`cmp` (register or immediate), `shl`/`shr`
(imm8 or `cl`), `lea` (64/32/16-bit destination), `push`/`pop` (64-bit or
16-bit register), `syscall`, `nop`, `hlt`, `cli`/`sti`/`cld`, `iretq`,
`int imm8`, `in al, dx`, `out dx, al`, `cpuid`, `rdtsc` and `test`
(`test al, imm8`, `test ah, imm8`, `test ah, al`, `test r64, imm`,
`test r64, r64`) — the flag-only bit probe a poll loop needs, since
`and al, 0x20` would destroy the byte it examines. A 32-bit write zero-extends
into the 64-bit register; a 16-bit or 8-bit write leaves the upper bits alone.
The operands of one instruction must have the same width. The byte registers
include `al`..`r15b`, `spl`/`bpl`/`sil`/`dil` and the high-byte
`ah`/`ch`/`dh`/`bh`; high-byte forms carry no REX prefix, so mixing one with an
extended register or a REX-requiring memory base/index is a compile error with
the instruction's source position, not a mis-encoded instruction. A memory
operand may carry an explicit `byte`/`word`/`dword`/`qword` width; a
memory-immediate `mov` needs it, and a register form must match it. An indexed
memory operand uses a 64-bit index and scale 1/2/4/8; `rsp`/`r12` cannot be the
index. A `float`/`double` parameter or return is supported; a struct or
callback parameter/return and a C variadic are rejected at compile time,
because they need an aggregate or variadic marshalling the asm prologue does
not expose. A `ptr` or `cstring` parameter travels as the raw address.

The SSE surface adds `xmm0`..`xmm15` and scalar double operations. `movsd`
moves an xmm register to or from another xmm register or `[base+disp]` (the
indexed form is included); `movq` moves the raw 64-bit payload between an xmm
register and a GPR. The arithmetic mnemonics are `addsd`, `subsd`, `mulsd`,
`divsd` and `sqrtsd`; `ucomisd` compares two doubles and sets the flags;
`xorps` is the usual zeroing idiom; `cvtsi2sd`/`cvttsd2si` convert between a
64-bit integer and a double, and `cvtsd2ss`/`cvtss2sd` narrow and widen. An
xmm register in a GPR-only instruction, a GPR where an xmm operand is required,
a GPR-to-GPR `movq` and an xmm memory base are compile errors. A `float` or
`double` parameter arrives in `xmm0`, `xmm1`, ... and a result returns in
`xmm0`, so the body can work on it directly. The bit-level form is still
available when a caller wants to pass the payload through a GPR:

```oskel
asm fn addDoubleBits(a: int64, b: int64): int64 {
    movq xmm0, rdi;
    movq xmm1, rsi;
    addsd xmm0, xmm1;
    movq rax, xmm0;
}

asm fn addDoubles(a: double, b: double): double {
    addsd xmm0, xmm1;
}
```

A body may define branch targets and jump to them (PHASE 16.1). `@name:`
defines a label and `jmp`/`jcc` take one as their only operand, so a poll loop
or a conditional tail is written in the body itself:

```oskel
asm fn waitReady(): void {
    mov dx, 0x3FD;
@poll:
    in al, dx;
    test al, 0x20;
    jz @poll;
}
```

A body uses the same argument contract on both targets: a
Microsoft x64 build remaps the positional `rcx`/`rdx`/`r8`/`r9` GPRs and the
XMM registers into `rdi`/`rsi`/`rdx`/`rcx` and `xmm0`, `xmm1`, ... before the
body runs, so one body is correct on Linux and Windows. A fifth integer
argument and later are at `[rbp+16]` on System V and at `[rbp+48]` on Microsoft
x64, where the 32-byte shadow space separates them from the return address. A
floating-point argument that the target passes on the stack (the fifth Win64
argument or the ninth System V SSE argument) is rejected with a lowering error,
because the body has no stack-argument convention for it.

The condition codes are `je`/`jz`, `jne`/`jnz`, `jl`, `jle`, `jg`, `jge`, `jb`,
`jbe`, `ja`, `jae`, `jp`/`jpe` and `jnp`/`jpo`, with the Intel alias spellings
(`jnge`, `jnle`, `jnae`, `jna`, `jnbe`, `jnb`, `jc`, `jnc`). The parity pair
distinguishes the unordered (NaN) result of `ucomisd` from equality. Every
label in the body is bound before the
first instruction is emitted, so a forward jump resolves. A jump to a name the
body never defines (`unknown label '@x'`), a second definition of the same name
(`duplicate label '@x'`) and a label used as a data operand (`a label is only
the target of a jump`) are compile errors with the instruction's source
position, not a silently wrong relative offset. An unused label emits nothing.
A `call`/`ret` pair inside a body is still out of scope: the compiler emits the
epilogue, so a body must not `ret` (BACKLOG §6).

The body is assembled for the x86-64 target only. `oskel build` (either link
mode) emits it and calls it through the ordinary scalar thunk; the VM binds a
trap, so calling one reports `asm function '<name>' requires a native build`
(exit 70); `oskel build --target wasm32-freestanding-wasm` rejects a **used**
declaration (exit 65), while an unused one is harmless. A declaration that is
never called therefore builds everywhere.

### 7.7 `@MustUse`

A function may be declared `@MustUse`: the caller must do something with the
return value. When a call to it is used as a statement, so its result is thrown
away, the compiler reports a **warning** (never an error), naming the function:

```oskel
@MustUse
fn parse(input: string): int | error { ... }

parse(text);          // warning: the result of '@MustUse' function 'parse' is discarded
let n = parse(text);  // ok: the result is used
```

The annotation is compile-time metadata: it emits no bytecode, and the bytecode
of a program is identical with and without it. It is accepted on a `fn` (at the
top level or inside a function body) and on a top-level `native fn`. A
`native fn` is module-level metadata and may only be declared at the top level
(§7.6), so a `native fn` inside a function body does not exist to annotate.

Discarding the result is sometimes intentional. Assigning it to `_` is the
explicit acknowledgement, and it never warns:

```oskel
_ = parse(text);      // ok: the discard is deliberate
```

A warning is a diagnostic, not a rejection. The program still compiles and
runs, and the exit code is unchanged, so a `@MustUse` annotation can never turn
a program that would have run into a failure (docs/language.md §4.5). This mirrors Rust's
`#[must_use]` and Kotlin's `@CheckReturnValue`, and follows Go's
`errcheck` convention that a deliberate discard should be visible.

The check is precise about **which** function is called. A local or upvalue that
shadows a `@MustUse` name is a different function, so it carries its own flag and
does not inherit the annotation:

```oskel
@MustUse
fn parse(input: string): int | error { ... }

fn use() {
  fn parse(input) => 0;   // a different function
  parse("x");             // no warning: this `parse` is not `@MustUse`
}
```

### 7.7.1 `@Deprecated`

A function may be declared `@Deprecated`: every use of its name reports a
**warning** with the position of the use, naming the function:

```oskel
@Deprecated
fn connect(host: string): int { ... }

connect("db");        // warning: function 'connect' is deprecated
let c = connect;      // warning too: the reference is a use
```

The annotation is compile-time metadata, exactly like `@MustUse` (§7.7): it
emits no bytecode, the program still compiles and runs, and the exit code is
unchanged. It is accepted on a `fn` (at the top level or inside a function
body) and on a top-level `native fn` (a `native fn` cannot be declared inside a
function body, §7.6), and it composes with `@MustUse`.

Every read warns, not only a call: passing the function as a callback, binding
it to another name and mentioning it in any expression are uses the reader
should reconsider. Recursion inside the deprecated function is not a warning,
because the author cannot remove it:

```oskel
@Deprecated
fn walk(n: int): int {
  if (n == 0) { return 0; }
  return walk(n - 1);    // no warning: recursion
}

walk(3);                 // warning: an outside use
```

A local or upvalue that shadows the name is a different function and does not
inherit the flag, and reassigning the name (`old = (x) => x + 1;`) drops it:
the binding no longer holds the deprecated function.

The flag travels across a module boundary. A public `@Deprecated` function warns
at the use site in the importing program, whichever form the import takes:

```oskel
import legacy;

legacy.connect("db");    // warning: function 'connect' is deprecated
```

The same warning reaches a wildcard (`import legacy.*;`) or selective
(`import { connect } from legacy;`) import, and follows a name that is read
before the import statement because functions are hoisted.

**`forRemoval`.** `@Deprecated` takes one named field, `forRemoval` — the flag
Java's annotation carries — so a function that will disappear says so:

```oskel
@Deprecated(forRemoval = true)
fn legacyLogin(user: string): bool { ... }

legacyLogin("ana");   // warning: function 'legacyLogin' is deprecated and will be removed
```

`forRemoval = false`, and the empty argument list `@Deprecated()`, are the bare
form spelled out: the warning keeps the plain wording. Nothing else changes. It
is still a **warning**, never an error, so the program compiles, runs and keeps
its exit code; the flag adds no bytecode; and it travels with a public export
across a module boundary exactly like the bare form, so the use site in the
importing program reports the stronger wording.

The field is validated, because an attribute that silently degrades is worse
than none. A name that is not `forRemoval` is a compile error, and so is giving
the field twice or a value that is not `true`/`false`:

```oskel
@Deprecated(since = "1.2")   // error: unknown '@Deprecated' field 'since'
fn f(): void {}

@Deprecated(forRemoval = 1)  // error: 'forRemoval' needs 'true' or 'false'
fn g(): void {}
```

There is deliberately no `since` field: the version a deprecation starts at is
prose, and the doc comment's `@since` tag already carries it (§2.6). Tooling
reads the flag from the model instead: a function declared `forRemoval = true`
reports `["deprecated", "deprecatedForRemoval"]` in `--docs-json` and in
`--annotations-json`, so an editor or a processor can treat it differently from
a plain deprecation.

`@Deprecated` applies to a function only: writing it before a `struct`, `class`,
`enum` or `let` is a compile error, as is repeating it. Like `@MustUse` and
`@Test`, the name `Deprecated` is reserved and cannot be declared as an
`@interface`.

### 7.7.2 `@Public`

A top-level binding whose name starts with `_` is private to its module (§18.2).
`@Public` is the one way to export such a name:

```oskel
// lib.oskl
@Public fn _answer(): int {
  return 42;
}

@Public let _greeting: string = "hi";

fn _hidden(): int {   // still private
  return 7;
}
```

An importing program reaches `_answer` and `_greeting` through a wildcard, a
selective import or the module namespace, and `_hidden` stays unreachable:

```oskel
import { _answer, _greeting } from lib;

print(_answer());     // 42
print(_greeting);     // hi
```

`@Public` is compile-time metadata: it decides which names go into the module
table, and the binding is otherwise ordinary. It applies to a top-level `fn`,
`async fn`, `native fn`, `let`, `var` or `const`; writing it before a `struct`,
`class`, `enum` or a nested declaration is a compile error, as is repeating it,
giving it arguments or combining it with a user annotation. Like `@MustUse`,
`@Deprecated` and `@Test`, the name `Public` is reserved and cannot be declared
as an `@interface`.

A name that does not start with `_` is exported without the attribute, so
`@Public` on one changes nothing; it is the `_` names that need it.

### 7.7.3 `@Override`

A class method may be declared `@Override`: the annotation asserts that the
method overrides one the parent class declares (including one the parent
inherited from its own ancestors, or a default method an interface injected
into it) or one an interface the class implements requires:

```oskel
class Animal {
  fn speak(): string { return "..."; }
}

class Dog extends Animal {
  @Override
  fn speak(): string { return "woof"; }
}
```

If nothing is overridden, the annotation is a **compile error**, not a warning:
the class has no parent and no implemented interface declares the name, or the
parent has no such method. That is the case it exists to catch — a parent method
renamed or removed would otherwise turn the child's method into a silent
addition that the reader believes is an override.

The annotation is compile-time metadata: it emits no bytecode, and the compiled
image is identical with and without it, so the VM, the AOT backend and WASM
behave the same. It does not replace the existing override rules: the method
must still keep the parent's arity and async-ness (§4.7.1), and an `async fn`
override may be marked like any other method.

`@Override` applies to a method only. Writing it on `init` is an error, because
the constructor defines the child's own signature rather than overriding an
inherited member; writing it on a field, a top-level function or any other
declaration is an error too, as is giving it arguments or repeating it. Like
`@MustUse`, `@Deprecated`, `@Test` and `@Public`, the name `Override` is
reserved and cannot be declared as an `@interface`.

`@MustUse`, `@Deprecated`, `@Test`, `@Public` and `@Override` are built in.
Other attributes are user-defined annotations (§7.8), and an attribute must
precede a `fn`, `async fn`, `native fn`, `struct`, `class` or `enum`
declaration (or a top-level `let`, `var` or `const`, for `@Public`; or a class
method, for `@Override`). An unknown attribute is a compile error rather than
being silently ignored, so a typo cannot drop a check. Attribute names are
`PascalCase` (`@MustUse`), so they are never confused with the `camelCase` of
ordinary identifiers.

---

### 7.8 User-defined annotations

An `@interface` declaration introduces an annotation for the rest of the
module. It has named fields with an optional type and default value:

```oskel
@interface Route {
  path: string = "/";
  level: int = 1;
}
```

A use supplies fields by name. Omitted fields take their default; a field with
no default is required. The separator is `=` or `:` -- `@Route(path: "/users")`
is the map-literal spelling a reader expects and `=` the historical one, and the
two build the same model (design decision D19):

```oskel
@Route(path = "/users")
fn handler() {}

@Route(path: "/health", level: 3)   // the same arguments, written with ':'
fn health() {}

@Route(level = 2)       // path defaults to "/"
struct User { name: string; }

@interface Tag {}       // a marker annotation: no fields

@Tag
fn smoke() {}
```

A user annotation may precede a `fn`, `async fn`, `native fn`, `struct`,
`class` or `enum` declaration, at the top level only. A use may appear before
its `@interface` declaration, because the whole module is scanned first.

An annotation declared in another module is importable, through the same four
forms as any other module member (§18.1). A plain spelling binds the name the
import makes visible; a qualified import binds it under the alias:

```oskel
// lib/routes.oskl
@interface Route { path: string; level: int = 1; }

// app.oskl
import { Route } from lib.routes;   // @Route(path = "/a")
import lib.routes.*;                // @Route(path = "/b")
import lib.routes as routes;        // @routes.Route(path = "/c")
```

An imported annotation is validated against the declaration the provider wrote:
its fields, its required fields and its defaults. A provider's private
annotation (a name starting with `_`) is never exported. A declaration in this
module owns its plain name, so `@Route` names the local one even when an import
binds a `Route` too; use the qualified spelling to reach the imported one. Two
imports that bind one plain name to declarations from different modules make the
use **ambiguous**, and the parser reports it with the module names instead of
picking one silently:

```text
error: ambiguous annotation '@Tag': declared by modules 'a' and 'b'; import one
of them with an alias and qualify the use by its alias
```

The parser validates every use against the declaration (local or imported): the
annotation must exist, every argument must name a field, a field cannot be supplied twice, a
required field must be present, and every value (and every default) must be a
compile-time constant assignable to the field's type. An enum member is
accepted for an enum-typed field.

Both the declaration and its uses are **compile-time metadata**: they emit no
bytecode, so the bytecode of a program is identical with and without them, and
the VM and the AOT backend behave the same. Annotations are therefore not
values and cannot be read at run time.

They are readable at **compile time** through a front-end query, so a processor
can act on them without parsing Oskel again:

```sh
oskel --annotations-json app.oskl      # or the oskelc twin
```

The JSON carries every `@interface` this module declared, with each field's
default folded to its constant value, and every use with the declaration it
targets (`function`, `struct`, `class` or `enum`, plus the function modifiers)
and each argument's folded value and position. A use of an imported annotation
also names the module that declares it, so a processor reads that module's model
for the fields. `docs/annotations.md` documents the schema. The query lowers nothing and writes no binary, so it cannot change
what the program does.

The model is also what `oskelp` feeds the project's annotation processors: a
package declares them in `[annotations]` and every compiling command builds the
model, runs each processor in rounds (a module one processor generates is an
ordinary module of the next round, up to eight rounds) and re-collects the model
after each one. A standalone tool still consumes the query directly. The
metadata contract does not change: the bytecode still carries no annotation
data, and the processing runs before the compile.

`@Test` is a built-in annotation, like `@MustUse` and `@Deprecated`, and the
name `Test` is reserved. It marks a top-level function with no parameters and a
`void` (or omitted) return type as a test entry point for `oskelp test`. The
function itself is ordinary code: the attribute only tells the test harness to
call it, so it adds no opcode and works identically in the VM and in a compiled
binary. `oskelp test <filter>` selects a subset by file path or function name;
a file without `@Test` is one whole-program test selected by its path.

`@MustUse` (§7.7) and `@Deprecated` (§7.7.1) stay built-in attributes with
compiler semantics. Their names are reserved and cannot be declared as
annotations; `interface` is
the keyword of the interface declaration (§4.7.2), so `@interface` is the only
spelling that introduces an annotation.

---

## 8. Arrays

### 8.1 Literals and indexes

```oskel
let empty = [];
let numbers = [1, 2, 3,];
```

A trailing comma is allowed. Indexes are integers; negative ones count from the end:

```oskel
assertEq(numbers[0], 1);
assertEq(numbers[-1], 3);
```

An out-of-range index is a runtime error. Arrays are mutable:

```oskel
numbers[0] = 10;
numbers.push(4);
```

A slice `a[start:end:step]` returns a new array with the half-open range
`[start, end)`, taking every `step`-th element. Every part may be omitted:
`a[:]`, `a[2:]`, `a[:3]`, `a[::2]` and `a[::-1]` all parse. Negative bounds
count from the end and are clamped to the size; a negative `step` walks
backwards, and a `step` of 1 (the default) is the plain range. The bounds
follow Python's rule: with a negative step the defaults are the end and
before the start, so `a[::-1]` reverses. A slice is a copy, so mutating it
never touches the source, and it is not an assignment target.

```oskel
let a = [10, 20, 30, 40, 50];
assertEq(a[1:3], [20, 30]);
assertEq(a[2:], [30, 40, 50]);
assertEq(a[:2], [10, 20]);
assertEq(a[-2:], [40, 50]);
assertEq(a[:], a);
assertEq(a[::2], [10, 30, 50]);
assertEq(a[::-1], [50, 40, 30, 20, 10]);
assertEq(a[3:0:-1], [40, 30, 20]);
```

The same syntax works on strings, slicing by UTF-8 character
(`"hello"[::-1]` is `"olleh"`). A zero step is a runtime error. Slicing a
value that is neither an array nor a string (for example `5[1:2]`) is a
runtime error that names the receiver's type; that check runs before the
bounds, so `5["a":"b"]` reports the receiver, not the bound.

### 8.2 Members

`array.length` returns the number of elements. `len(array)` does the same.

### 8.3 Array methods

| Method | Description |
| --- | --- |
| `push(value, ...)` | Appends one or more values at the end and returns the array. |
| `pop()` | Removes and returns the last element; `nil` if empty. |
| `shift()` | Removes and returns the first element; `nil` if empty. |
| `unshift(value, ...)` | Inserts one or more values at the start, in order, and returns the array. |
| `insert(index, value)` | Inserts at `index` (negatives allowed) and returns the array. |
| `removeAt(index)` | Removes and returns the element at `index`. |
| `slice(start?, end?)` | Returns a new array with the range `[start, end)`. |
| `concat(other)` | Returns a new array with both arrays. |
| `join(separator?)` | Joins the elements into a string. |
| `sort(comparator?)` | Sorts the array in place and returns it. If the comparator throws, the array is left unchanged. |
| `sorted(comparator?)` | Returns a sorted copy. |
| `reversed()` | Returns a reversed copy; the receiver is untouched. |
| `reverse()` | Reverses the receiver in place and returns it. |
| `contains(value)` | Checks structural equality. |
| `indexOf(value)` | Returns the first index or `-1`. |
| `map(f)` | Returns an array with the results of `f(element)`. |
| `filter(f)` | Returns the elements for which `f` is truthy. |
| `reduce(f, initial?)` | Accumulates with `f(accumulator, element)`. |
| `each(f)` | Calls `f(element)` for each element and returns the array. |
| `find(f)` | Returns the first element that satisfies `f`, or `nil`. |
| `any(f)` | `true` if any element satisfies `f`. |
| `all(f)` | `true` if all elements satisfy `f`. |
| `sum()` | Sum of an array of numbers. |
| `clear()` | Empties the array and returns it. |
| `clone()` | Shallow copy. |

Details:

- `slice` clamps the indexes to the size of the array and accepts negatives. If `end < start`, it returns an empty array.
- `sort` and `sorted` use ascending order by default. The comparator receives `(a, b)` and must return `true` if `a` should come before `b`; the sort is stable.
- `reduce` without an initial value uses the first element as the accumulator and fails if the array is empty.
- `map`, `filter`, `reduce`, `each`, `find`, `any` and `all` call their callback through the VM, so the callback may itself call a builtin (a nested `map`), read a captured outer binding, or raise. An error raised inside a callback unwinds out of the builtin and can be caught with `pcall`, like any other runtime error.
- `sum` requires all elements to be numbers; it returns `int` if all are integers and `double` otherwise.
- `clone` is shallow: nested arrays and maps are shared.
- The in-place mutators (`push`, `unshift`, `insert`, `sort`, `reverse`,
  `clear`, and the map's `merge`) return the receiver, not `nil`, so they can
  be chained (`a.push(1).push(2)`) or assigned back (`a = a.push(1)`). `pop`,
  `shift` and `removeAt` instead return the removed element, since that is the
  value the caller wants.
- `reverse` and `reversed` are the two halves of the same operation: `reversed`
  builds a copy and `reverse` mutates the receiver. `unshift` is variadic like
  `push` and keeps the arguments' order, so `xs.unshift(a, b)` answers
  `[a, b, ...xs]`; `push()` and `unshift()` with no argument are no-ops that
  return the receiver.

```oskel
let nums = [3, 1, 2];
assertEq(nums.sorted(), [1, 2, 3]);
assertEq(nums.sorted((a, b) => a > b), [3, 2, 1]);
assertEq(nums.map(n => n * 2), [6, 2, 4]);
assertEq(nums.reduce((a, n) => a + n, 0), 6);

let chain = [1].push(2).push(3);   // mutators return the receiver
assertEq(chain, [1, 2, 3]);
```

---

## 9. Strings

Strings are immutable and indexed by code point:

```oskel
let s = "áé";
assertEq(s.length, 2);
assertEq(s[0], "á");
assertEq(s[-1], "é");
```

An out-of-range index is an error. You cannot assign to a string index.

Strings also support slicing by code point, with the same rules as arrays
(bounds and step omitted, negatives counted from the end, clamped, negative
step reverses):

```oskel
let s = "hello";
assertEq(s[1:3], "el");
assertEq(s[2:], "llo");
assertEq(s[:-1], "hell");
assertEq(s[::-1], "olleh");
```

### 9.1 String methods

| Method | Description |
| --- | --- |
| `upper()` | Applies the Unicode simple uppercase mapping. |
| `lower()` | Applies the Unicode simple lowercase mapping. |
| `trim()` | Removes Unicode whitespace at the start and end. |
| `trimStart()` | Removes Unicode whitespace at the start. |
| `trimEnd()` | Removes Unicode whitespace at the end. |
| `split(separator?)` | With no argument splits on whitespace; with `""` splits into characters. |
| `lines()` | Splits on `\n` line breaks. |
| `replace(search, replacement)` | Replaces all non-overlapping occurrences. |
| `replaceFirst(search, replacement)` | Replaces the first occurrence. |
| `startsWith(prefix)` | Checks the prefix. |
| `endsWith(suffix)` | Checks the suffix. |
| `contains(text)` | Checks whether it contains the substring. |
| `indexOf(text)` | Code-point index of the first occurrence, or `-1`. |
| `substr(start, length?)` | Substring from `start` (negatives allowed). |
| `chars()` | Array of one-character strings. |
| `repeat(n)` | Repeats the string `n` times. |
| `reversed()` | Reverses the code points. |
| `padStart(width, fill?)` | Pads on the left up to `width`. |
| `padEnd(width, fill?)` | Pads on the right up to `width`. |
| `byteAt(index)` | The UTF-8 byte at a **byte** offset, as an `int` in `0..255`; no allocation. |
| `byteIndexOf(byte, start?)` | Byte offset of the first occurrence of a byte (`0..255`) at or after `start`, or `-1`. |
| `byteSlice(start, end)` | A new string from the **byte** range `[start, end)`, clamped to the string. |
| `parseIntAtByte(offset)` | Parses a decimal integer at a **byte** offset without a substring; stops at the first non-digit. The deprecated alias `parseIntAt` still compiles and warns. |
| `parseDoubleAtByte(offset)` | Parses a JSON-style number at a **byte** offset without a substring. The deprecated alias `parseDoubleAt` still compiles and warns. |

Details:

- `upper` and `lower` apply the Unicode simple case mapping (one code point to
  one code point), so `"á".upper()` is `"Á"`. A code point whose full mapping
  expands to several code points (for example `ß` -> `SS`, `İ` -> `i` plus a
  combining dot, the `ﬁ` ligature -> `FI`) has no simple mapping and is left
  unchanged. Greek final sigma is mapped to the ordinary small sigma.
- `trim*` and the no-argument `split` consider the Unicode White_Space property, not just ASCII: a no-break space, an em space or an ideographic space is stripped and separates fields, while a zero-width space or a byte-order mark is an ordinary character.
- `split` with no argument breaks on runs of that same whitespace and keeps no leading or trailing empty field (`"  a  b  ".split()` is `["a", "b"]`, `"   ".split()` is `[]`); with a separator it keeps empty fields (`"a,,b".split(",")` is `["a", "", "b"]`).
- `lines` does not add an empty trailing line if the string ends with `\n`.
- `indexOf` searches bytes but returns the index in code points.
- `substr` counts code points; a negative `length` produces an empty string.
- `padStart` and `padEnd` pad by code points and trim the fill to the exact width. The result has the same 64 MB limit as `repeat`.
- `repeat` has a 64 MB limit on the result. An empty text repeats to an empty text for any non-negative count (including a very large one), and a negative count is an error.
- `byteLength` is a property (not a method) with the length of the UTF-8
  encoding in bytes. `length` counts code points, so the two differ on any
  non-ASCII text: `"é".length` is `1` and `"é".byteLength` is `2`.
- `byteAt` reads one physical UTF-8 byte by offset. A negative or
  past-the-end offset is a runtime error; a continuation byte is returned as
  its numeric value (`"é".byteAt(1)` is `0xA9`). These members are the
  byte-oriented parser surface: `s[index]` and `s.substr` count code points,
  and a slice by code-point index scans the string from its start.
- `byteIndexOf` searches a physical byte, so it never decodes UTF-8. A
  negative `start` counts as `0`; a `start` past the end answers `-1`. The
  native AOT backend searches 16 bytes at a time.
- `byteSlice` takes physical byte offsets and clamps both ends, like
  `s[start:end]` clamps code-point indices. It copies the range, so the result
  survives the release of the source; `byteSlice(i, i)` is `""`. A parser that
  walks a large buffer in a loop should use `byteIndexOf` plus `byteSlice`
  instead of `indexOf` plus `s[a:b]`, which would scan the buffer from the
  start for every slice.
- `parseIntAtByte` accepts an optional `+`/`-` and decimal digits and stops at
  the first other byte: `"v=-12x".parseIntAtByte(2)` is `-12` and
  `"7.9".parseIntAtByte(0)` is `7`. `parseDoubleAtByte` follows the JSON number
  grammar (sign, digits, optional fraction and exponent), so it stops before a
  trailing dot or an incomplete exponent (`"1e".parseDoubleAtByte(0)` is `1.0`).
  Both require an in-range byte offset, reject text with no digits/number at
  that offset and answer `int` and `double` respectively. The AOT and
  WebAssembly backends scan the source in place, so a numeric field costs no
  `byteSlice` allocation; the double path uses the same correctly rounded
  parser as `double(string)`. `At` names a **byte** offset, like `byteAt`; the
  deprecated spellings `parseIntAt`/`parseDoubleAt` are the same methods and
  warn (docs/design-decisions.md D8).

```oskel
assertEq("  hello  ".trim(), "hello");
assertEq("a,b,c".split(","), ["a", "b", "c"]);
assertEq("abc".substr(1, 2), "bc");
assertEq("5".padStart(3, "0"), "005");
assertEq("aé".byteLength, 3);
assertEq("aé".byteAt(0), 97);
assertEq("aé".byteIndexOf(10), 3);
assertEq("aé".byteSlice(0, 1), "a");
assertEq("v=-12x".parseIntAtByte(2), -12);
assertEq("v=12.5x".parseDoubleAtByte(2), 12.5);
```

---

## 10. Maps

### 10.1 Literals

Keys in a literal can be identifiers, string literals, scalar literals (`int`, `float`, `double`, `true`, `false`, `nil`) or computed expressions in brackets:

```oskel
let person = {
  name: "Ada",
  age: 36,
  "key with spaces": true,
};

// Scalar literal keys are canonicalized to their string form.
let coded = {1: "one", 1.5: "one and a half", true: "yes", nil: "nothing"};
assertEq(coded["1"], "one");
assertEq(coded["1.5"], "one and a half");

// Computed keys use the [expr] syntax and are evaluated at runtime.
let n = 2;
let dyn = {[n * 10]: "twenty", ["a" + str(n)]: "a2"};
assertEq(dyn["20"], "twenty");
```

A map *literal* key and an index key are canonicalized to their string form, so `{1: "one"}` is the `"1"` entry and `m[1]` reads it. A map *method* key (`has`, `get`, `set`, `delete`) keeps its type instead: `m.set(1, "int")` and `m.set("1", "str")` are different entries, and `m.get(1)` does not read the literal `"1"` one. If a key is repeated, the last value wins, but the position of its first appearance is kept. The stateful collection classes (`std.collections.Set`, `Bag` and `LruCache`) index with their own private type-tagged key, so a scalar and its string form are distinct there (§12.12).

### 10.2 Access and assignment

```oskel
assertEq(person.name, "Ada");
assertEq(person["age"], 36);

person.age = 37;
person["city"] = "London";
```

Accessing a missing key returns `nil` (both with `.` and with `[]`). Any value may be a key; a literal or index key is compared by its string form, while a map method key keeps its type (§10.1).

Maps preserve insertion order. Reassigning an existing key does not move it.


### 10.3 Members and collisions with methods

`map.length` returns the number of keys, unless a `"length"` key exists, in which case its value is returned. Likewise, a key named like a method (for example `"keys"`) takes priority over the method.

### 10.4 Map methods

| Method | Description |
| --- | --- |
| `keys()` | Array of keys in insertion order. |
| `values()` | Array of values in insertion order. |
| `entries()` | Array of `[key, value]` pairs. |
| `has(key)` | `true` if the key exists. |
| `get(key, default?)` | Value of the key, or `default`/`nil`. |
| `set(key, value)` | Assigns and returns the map. |
| `delete(key)` | Removes the key; returns `true` if it existed. |
| `clear()` | Empties the map and returns it. |
| `merge(other)` | Copies the keys of `other` into this map and returns it. |
| `clone()` | Shallow copy. |

```oskel
let m = {a: 1};
m.set("b", 2);
assertEq(m.keys(), ["a", "b"]);
assertEq(m.entries(), [["a", 1], ["b", 2]]);
assertEq(m.get("z", 0), 0);
assertEq(m.delete("a"), true);
assertEq(m, {b: 2});
```

Map equality does not depend on order: two maps with the same keys and values are equal.

Iterating a map produces its keys:

```oskel
for key in {a: 1, b: 2} {
  print(key);
}
```

---

## 11. Ranges

### 11.1 Syntax

| Expression | Meaning |
| --- | --- |
| `a..b` | From `a` up to `b`, excluding `b`. |
| `a..=b` | From `a` up to `b`, including `b`. |

The bounds must be integers. A range can be ascending or descending:

```oskel
assertEq((1..4).toArray(), [1, 2, 3]);
assertEq((1..=3).toArray(), [1, 2, 3]);
assertEq((3..0).toArray(), [3, 2, 1]);
assertEq((3..=0).toArray(), [3, 2, 1, 0]);
```

`5..5` is empty; `5..=5` contains one element.

### 11.2 Operations

- `.length` / `len(range)`: number of elements.
- `.toArray()`: converts to an array (limit of 10,000,000 elements).
- `.contains(value)`: same as `value in range`.
- Equality compares start, end and inclusiveness: `1..3 != 1..=3`.

The `range(end)` function produces `0..end`, and `range(start, end)` produces `start..end` (always exclusive). Like the literal form, `range(start, end)` descends when `start > end`, and equal bounds give an empty range.

Range values are lightweight: they only store the bounds and the inclusiveness flag. Iterating a range with `for ... in` is lazy (constant memory); operations that need all elements at once, such as `toArray()` or passing the range to `map`/`filter`-style builtins, materialize them and are capped at 10,000,000 elements. A range wider than `INT64_MAX` elements reports a `.length` of `9223372036854775807` (the count saturates rather than overflowing).

```oskel
assertEq(2 in 1..5, true);
assertEq(5 in 1..5, false);
assertEq(5 in 1..=5, true);
assertEq(len(5..0), 5);
```

---

## 12. Standard library

### 12.1 Console and input

| Function | Description |
| --- | --- |
| `print(value, ...)` | Prints the values separated by spaces and appends `\n`. |
| `write(value, ...)` | Like `print`, but without the trailing newline. |
| `eprint(value, ...)` | Like `print`, but to the error output. |
| `input(prompt?)` | Reads a line; returns `nil` at the end of the input. |

### 12.2 Types and conversion

| Function | Description |
| --- | --- |
| `type(value)` | Name of the type as a string. |
| `str(value)` | Text representation. |
| `repr(value)` | Representation with strings in quotes. |
| `int(value)` | Converts to integer (truncates floats and doubles). |
| `float(value)` | Converts to `float` (binary32). |
| `double(value)` | Converts to `double` (binary64). |
| `bool(value)` | Applies Oskel's truthiness. |

`int(string)` accepts the same bases the language spells for literals (see §2.3): an explicit `0x`/`0X`, `0b`/`0B` or `0o`/`0O` prefix, otherwise decimal. A bare leading zero stays decimal (`int("010")` is `10`, matching the literal `010`), and an optional `+`/`-` sign is allowed before the prefix (`int("-0x10")` is `-16`). Surrounding whitespace is trimmed. `float(string)` and `double(string)` parse the text with `strtod` (`float` then rounds to binary32). The non-finite values are accepted only when the text spells them out (`inf`, `infinity` or `nan`, case-insensitive, with an optional sign); a silent overflow such as `1e400` is an error, and a value outside the `float` range (`1e40`) is an error for `float`. Converting an empty or badly formatted string is an error. `int(float)` and `int(double)` truncate toward zero and are an error when the value is outside the `int` range (a non-finite value is an error too).

A floating-point value prints with the shortest decimal text that round-trips through its type: parsing the printed form back yields exactly the same value. A `double` uses binary64 precision (`str(1.0 / 3.0)` is `"0.3333333333333333"`) and a `float` uses binary32 (`str(0.1f)` is `"0.1"`). Values that fit in fewer digits keep the shortest form (`str(1.5)` is `"1.5"`).

`str` of an array or map uses the representation of its elements, with inner strings in quotes:

```oskel
assertEq(str(42), "42");
assertEq(str([1, "a"]), "[1, \"a\"]");
assertEq(repr("a"), "\"a\"");
```

### 12.3 Math

Some math functions are host builtins (always in scope); `abs`, `min`, `max`
and `clamp` live in the `std.math` module and are imported. See §18.

Host builtins:

| Function | Description |
| --- | --- |
| `floor(n)` | Rounds down. |
| `ceil(n)` | Rounds up. |
| `round(n)` | Rounds to the nearest integer (halves away from zero). |
| `sqrt(n)` | Square root; error if `n < 0`. |
| `pow(base, exp)` | Power as `double`. |
| `sin(n)`, `cos(n)`, `tan(n)` | Trigonometric functions (radians). |
| `log(n)` | Natural logarithm; error if `n <= 0`. |
| `exp(n)` | `e ** n`. |

`std.math` (import it first):

| Function | Description |
| --- | --- |
| `abs(n)` | Absolute value. |
| `min(a, ...)` / `max(a, ...)` | Minimum / maximum of at least one argument. |
| `clamp(n, minimum, maximum)` | Limits `n` to the interval. |
| `sign(n)` | `-1`, `0` or `1`. |
| `log2(n)` / `log10(n)` | Base-2 / base-10 logarithm (a `log` ratio; a non-positive value is the same error as `log`). |
| `hypot(x, y)` | `sqrt(x*x + y*y)`. |
| `lerp(a, b, t)` | `a + (b - a) * t`. |
| `approxEqual(a, b, epsilon)` | `abs(a - b) <= epsilon`. |
| `isNaN(n)` / `isFinite(n)` / `isInfinite(n)` | The three IEEE predicates. |
| `roundTo(n, digits)` | `n` rounded to `digits` decimal places; a negative count is an error. |
| `gcd(a, b)` / `lcm(a, b)` | Integer greatest common divisor / least common multiple (non-negative). |
| `toRadians(deg)` / `toDegrees(rad)` | Angle conversion. |
| `PI`, `E`, `TAU` | Constants. |
| `DEGREES_TO_RADIANS`, `RADIANS_TO_DEGREES` | Conversion factors. |
| `LN2`, `LN10` | Natural logarithms of 2 and 10. |
| `INFINITY`, `NAN` | IEEE values. |

`log2` and `log10` are `log` ratios (`log(x) / LN2`, `log(x) / LN10`), so
they add no host symbol and work on every backend; `INFINITY` and `NAN` are
module-level values because a `const` initializer must be a literal
(`double("inf")`/`double("nan")` are the only spellings the language has).

`floor`, `ceil` and `round` return the same `int` if they receive an `int`, and a `double` for a `float` or `double` argument (like Java's `Math.floor`, which takes and returns `double`).

Under `oskel build` (the AOT backend), `sqrt`, `floor`, `ceil` and `round` have
an exact stub (correctly-rounded SSE, so they match the VM bit for bit). The
transcendentals (`pow`, `sin`, `cos`, `tan`, `log`, `exp`) are seeded too: a
hosted image calls the host `libm`, and a freestanding image embeds ported musl
routines, so a native binary reproduces the VM's result to within 1 ulp rather
than refusing the call. The `std.math` helpers (`abs`, `min`, `max`, `clamp`)
are plain Oskel and need no stub. See `DEVELOPMENT.md` PHASE 7c.5b.4.

```oskel
import std.math.*;

assertEq(abs(-7), 7);
assertEq(min(3, 1, 2), 1);
assertEq(clamp(15, 0, 10), 10);
assertEq(sqrt(81), 9.0);
```

### 12.4 Randomness and time

| Function | Description |
| --- | --- |
| `random()` | `double` in `[0, 1)`. |
| `random(high)` | `int` in `[0, high)`. |
| `random(low, high)` | `int` in `[low, high)`. |
| `seed(n)` | Reseeds the generator. |
| `clock()` | Seconds elapsed since the process started (monotonic, for timing — not a date). |
| `time()` | Seconds since the Unix epoch, UTC, as an `int` (the wall clock; see `std.datetime` in §12.10). |
| `platform()` | Host OS name: `"linux"`, `"windows"`, `"macos"` or `"freestanding"`. |
| `arch()` | Host architecture name: `"x86_64"`, `"aarch64"` or `"wasm32"`. |
| `memSize()` | Total physical memory of the machine, in bytes, as an `int` (`0` when it cannot be determined). |

`random()` draws from `mt19937_64`, whose bit stream the C++ standard fully
specifies. Both engines therefore apply the same stated reductions — the top 53
bits over 2^53 for `random()`, `next() % span` for the integer forms — so a
native binary reproduces the development VM's sequence exactly (the
`tests/native_build_random.oskl` fixture compares the two). The generator is
emitted in machine code by the AOT backend, with its 312-word state in a hidden
global backed by the arena.

Two runs agree only after the same `seed(n)` call: the VM seeds from the
platform's entropy source and a native binary from the standard's default seed
(5489), because an image has no entropy source and a fixture must be
reproducible. A program that needs a fixed stream calls `seed(n)` first.

The generator is one engine per **process**, not per program: a REPL, a test
runner or any host that runs two programs in one process shares it, so a
`seed(n)` in one changes the stream the next one reads. Separate streams need
separate processes.

The `std.rand` module (§12.35) builds the higher-level operations on top of this
stream: `uniform`, `chance`, `pick`, `shuffle`, `sample` and the `normal` and
`exponential` distributions all draw from `random()`, so a `seed(n)` call makes
them reproducible too.

`time()` reads the system wall clock. It is available on the development VM and
under `oskel build` on every target: the AOT runtime binds it to a syscall on
Linux, `time(NULL)` in hosted mode, `GetSystemTimeAsFileTime` on Windows, and
the CMOS real-time clock in a bare-metal kernel. `clock()` is monotonic (it
measures elapsed time, not the date) and is bound on every target too, so a
native build reports elapsed seconds just like the VM.

`platform()` and `arch()` report the engine that is running the program: the
host OS and architecture on the development VM, and the compile-time target
under `oskel build` (`linux`, `windows`, `macos` or `freestanding`; `x86_64`,
`aarch64` or `wasm32`). They take no argument and are available on every AOT
target.

`memSize()` reads the machine's RAM, the way `time()` reads its clock. On the
development VM it comes from the platform (`sysconf` on POSIX, `GlobalMemoryStatusEx`
on Windows) and is `0` on a platform with no view of the machine. Under
`oskel build` every native target answers it from its own source: `sysinfo(2)`
on Linux, `GlobalMemoryStatusEx` on Windows, `sysconf` in the hosted POSIX mode
and the boot loader's multiboot memory map (the available entries summed) on
bare metal. A failed query is `0`, never an invented number.

### 12.5 Utilities

| Function | Description |
| --- | --- |
| `len(value)` | Length of a string, array, map or range. |
| `chr(code)` | Unicode character from a code point (`0..0x10FFFF`, not a lone surrogate). |
| `ord(character)` | Code point of a one-character string. |
| `range(end)` | Range `0..end`. |
| `range(start, end)` | Range `start..end`. |
| `args()` | Script arguments as an array of strings (see §15.1). |

### 12.6 Files

| Function | Description |
| --- | --- |
| `readFile(path)` | Returns the contents of a file as a string. |
| `writeFile(path, contents)` | Writes the contents (exact binary). |
| `fileExists(path)` | Checks whether the file can be opened. |

A path is handed to the OS as a NUL-terminated C string, so a path containing an
embedded NUL (`"a\0b"`) is rejected with a runtime error instead of silently
operating on the truncated path. These three read or write a whole file; use
`std.fs` (§12.15) for a streaming handle, append mode and line reads.

### 12.7 Assertions and control

| Function | Description |
| --- | --- |
| `assert(condition, message?)` | Fails if the condition is falsy. |
| `assertEq(expected, actual, message?)` | Fails if they are not equal. |
| `panic(message?)` | Raises a runtime error whose text is the argument's `str` form: a string is its bytes, an error value its message, anything else its `str` (so `panic(error("boom"))` reports `boom`). |
| `pcall(fn, args...)` | Calls `fn` and turns a runtime error into a value (see §13.1). |
| `error(message, code?)` | Builds an error value (see §13.2). |
| `isError(value)` | `true` only for an error value (see §13.2). |
| `exit(code?)` | Ends the process with the given code (0 by default). |

`assertEq` follows the order `expected, actual` and adds both values to the error message.

### 12.8 FFI pointers

Opaque `ptr`/`cstring` handles (PHASE 6.6, see §4.5). They own host storage and
are never a machine address the program can dereference.

| Function | Description |
| --- | --- |
| `cstring(s)` | Builds a `cstring` from a string (bytes plus a NUL). |
| `cstr(p)` | Reads a `cstring`/buffer back as a string (a `cstring` stops at the first NUL). |
| `cstrAt(p, offset)` | Reads the C string pointer stored at `offset` inside a handle. |
| `cstrSource(p)` | The C allocation a returned `cstring` was copied from (`nil` when it owns only its copy). |
| `buffer(n)` | Allocates `n` zero-initialised bytes and returns a `ptr`. |
| `bufferPtrAt(p, offset)` | A borrowed `ptr` to byte `offset` of a buffer; the handle owns nothing. |
| `byteLen(p)` | Bytes the handle owns. |
| `byteLoad(p, i)` | Byte `0..255` at index `i` (bounds-checked). |
| `byteStore(p, i, b)` | Writes a byte into a buffer. |
| `intToPtr(n)` | Wraps an opaque integer token in a `ptr`. |
| `ptrToInt(p)` | Reads the opaque integer token back. |
| `doubleToBits(x)` / `bitsToDouble(n)` | Moves a binary64 IEEE-754 pattern between a `float`/`double` and an `int`. |
| `floatToBits(x)` / `bitsToFloat(n)` | Moves a binary32 IEEE-754 pattern; `bitsToFloat` returns a `float`. |
| `free(p)` | Releases the handle's storage. |
| `cErrno()` / `cSetErrno(n)` | Reads and writes the C library's per-thread error slot (`errno`). Hosted images only: the slot belongs to the C library, and each one names its accessor differently (`__errno_location`, `__error`, `_errno`), so the compiler binds it. `std.clib` is the ergonomic surface over the pair. |

### 12.8.1 `std.mem` — safe memory buffers

`ptr`/`cstring` remain the opaque FFI handle: a program can pass one to a
native and read it back, but it can never dereference an arbitrary address.
`std.mem` builds the ergonomic layer on top, with no pointer arithmetic and no
new runtime type:

| Type / function | Meaning |
| --- | --- |
| `Buffer(n)` | Owns `n` zero-initialised bytes; `close()` releases them. |
| `Buffer.length()` / `isClosed()` / `ptr()` | Size, state and the FFI handle. |
| `Buffer.ptrAt(i)` / `Span.ptr()` | A borrowed `ptr` to byte `i` / the view's first byte, for C that writes in place. The range is checked; the handle owns nothing. |
| `Buffer.at(i)` / `setAt(i, byte)` | One byte, bounds-checked. |
| `Buffer.u8`, `u16LE`, `u16BE`, `u32LE`, `u32BE`, `u64LE`, `u64BE` | Unsigned reads. |
| `Buffer.i8`, `i16LE`, `i16BE`, `i32LE`, `i32BE`, `i64LE`, `i64BE` | Signed reads. |
| `Buffer.f32LE` / `f32BE` / `f64LE` / `f64BE` | IEEE-754 reads; `f32` returns `float`, `f64` returns `double`. |
| `Buffer.setU8`, `setU16LE`, ... | Writes; a value outside the width is an error. |
| `Buffer.setF32LE` / `setF32BE` / `setF64LE` / `setF64BE` | IEEE-754 writes, narrowed or widened by the builtin. |
| `Buffer.slice(start, end)` | A `Span` over `[start, end)`; no copy. |
| `Buffer.bytes()` / `toString()` / `copy()` / `fill(byte)` / `copyFrom(span, offset)` | Bulk helpers. |
| `Span` | A borrowed view with the same read/write surface; `slice` is relative. |
| `Reader(view)` / `Writer(view)` | Forward cursors over a `Buffer` or `Span`, with `position`, `remaining`, `isAtEnd`, `seek` and `skip`. |
| `Reader.readU8` ... `readF64BE` | Read and advance by the accessor's width; `readBytes`, `readString` and `readRemaining` cover bulk reads. |
| `Writer.writeU8` ... `writeF64BE` | Write and advance; `writeBytes` and `writeString` cover bulk writes. A write past the end is an error. |
| `CString(text)` / `CString(value)` | Owns a string, or borrows an existing `cstring`; `close()` releases an owned one. |
| `CString.length()` / `isClosed()` / `at(i)` / `bytes()` / `toString()` / `ptr()` | C string access; `toString` stops at NUL. |
| `fromString(s)` / `fromBytes(bytes)` / `fromCString(cs)` | Owned `Buffer` factories. |
| `cstringOwn(cs)` / `cstringView(cs)` / `cstringFromBuffer(b)` | `CString` factories. |
| `scoped(body)` | Runs `body` and hands the memory it allocated back (an arena scope); see below. |

Every accessor names its endianness and checks the bounds. `Buffer` owns its
storage; `Span` borrows it and becomes unusable when the owner closes; `close`
is idempotent. There is no pointer arithmetic, no cast from an integer and no
`Buffer.wrap(rawPtr)`: the VM cannot dereference an opaque token, and allowing
it would break VM/AOT parity. To let C write the whole buffer, pass `b.ptr()`
as an out-parameter; for a subrange, use `b.ptrAt(i)` or `s.ptr()`. To read a C
string, use `CString` or `fromCString`.

The one outbound escape is `Buffer.ptrAt(i)` / `Span.ptr()`. It returns a
borrowed `ptr` to a byte inside storage the program already owns, which is what
a C function such as `memset` needs to write a subrange in place. The range is
checked before the pointer is handed out, but the handle owns nothing: `free`
on it only retires that handle, and it must not be used after the buffer closes.
This is the explicit unsafe boundary, not a general dereference operator.

```oskel
import std.mem;

fn main(): void {
  let b = mem.Buffer(16);
  defer { b.close(); }
  b.setU32BE(0, 0x4F534B45);
  b.setU16LE(4, 1);
  print(b.u32BE(0), b.u16LE(4));   // 1330858821 1

  let view = b.slice(0, 6);
  print(view.bytes());             // [79, 83, 75, 69, 1, 0]
  view.setU8(4, 2);
  print(b.u8(4));                  // 2

  b.setF32LE(8, 1.5);
  b.setF64BE(0, 3.5);
  let r = mem.Reader(b);
  print(r.readF64BE(), r.readF32LE());   // 3.5 1.5
}
```

`u64LE`/`u64BE` return the signed 64-bit `int` with those bytes: a value above
`2^63-1` appears negative, and `i64LE`/`i64BE` are the same read. The float
accessors go through the `floatToBits`/`bitsToFloat`/`doubleToBits`/`bitsToDouble`
builtins: `f32` is stored as a binary32 bit pattern and returned as a `float`,
`f64` as a binary64 returned as a `double`. `Reader` and `Writer` are cursors
over either a `Buffer` or a `Span`; they check the range before moving, so a
failed read or write leaves `position` unchanged.

The module is pure Oskel over `buffer`, `bufferPtrAt`, `byteLoad`, `byteStore`,
`cstring`, `cstr`, `byteLen`, `free` and the four bit-cast builtins, so it
behaves identically on the VM, under `oskel build` and on WebAssembly.

#### Arena scopes

A compiled binary allocates on a bump arena: it never frees a value on its own,
so a loop that builds a big temporary per iteration keeps every one of them
until the program ends. `mem.scoped` bounds that. It marks the arena, runs the
block and hands everything the block allocated back:

```oskel
import std.mem;

var total = 0;
for line in lines {
  // ~1.4 MB of text per iteration, of which only the length survives.
  total = total + int(mem.scoped(() => len(str(parse(line)))));
}
```

Only a **scalar** result is kept: a `string`, array, map, function or pointer
built inside the block lives in the memory the release hands back, so it would
dangle. A block that needs to return one of those must copy it out first, which
is the contract `Buffer.close` already carries. A body that raises leaves its
block unreleased; the enclosing frame or the next chunk still bounds it.

The two builtins underneath are `arenaMark()` and `arenaRelease(mark)`. A mark
is a cursor, so it is **not** comparable across engines -- the VM has no arena
and answers `0` -- and a program must not print one or build one by hand.
`arenaRelease` accepts any integer: a mark that no longer belongs to the current
chunk restarts that chunk instead of rewinding into memory it no longer
describes. The pair costs one store, and on the VM both calls are no-ops.

### 12.8.2 `std.thread` — OS threads, mutexes and channels

`std.thread` is the **real-thread** layer. Unlike `async fn` (§4.9), whose
tasks are cooperative and run on one interpreter thread, a `thread.Thread` is
an OS thread and two workers can execute at the same time. They share the
program's heap and global table, like Java threads share the JVM heap; there is
no global interpreter lock.

```oskel
import std.thread;

let counter = { n: 0 };
let mutex = thread.Mutex();

let workers = [];
var i = 0;
while (i < 4) {
  workers.push(thread.start(() => {
    mutex.with(() => {
      counter.n = counter.n + 1;
    });
    return counter.n;
  }));
  i = i + 1;
}

var j = 0;
while (j < len(workers)) {
  print(workers[j].join());
  j = j + 1;
}
```

| API | Meaning |
| --- | --- |
| `thread.start(body)` | Starts `body` on a new OS thread and returns a `Thread`. |
| `thread.startWith(body, args)` | The same, with `args` passed to the closure. |
| `Thread.id()` | A positive identifier for the worker. |
| `Thread.isAlive()` | Whether the worker has not settled yet. |
| `Thread.join()` | Blocks until the worker returns; yields its value, or an `error` value when the worker raised. A second join returns an error. |
| `thread.currentId()` | The calling OS thread's identifier. |
| `thread.yieldNow()` | Yields the CPU to another runnable thread. |
| `thread.pause(ms)` | Sleeps the calling thread; `0` just yields. |
| `thread.Mutex()` | A non-reentrant mutex. `lock`, `unlock`, and `with(body)` (which unlocks even when the body raises). |
| `thread.Channel(capacity)` | A FIFO channel. `0` is unbounded; a positive capacity blocks `send` while full. `send`, `receive` and `close`. |
| `thread.Atomic(value)` | A shared value whose operations are serialized by a mutex. `load`, `store`, `exchange`, `compareExchange(expected, replacement)`, `add`, `sub`, `increment`, `decrement`. |
| `thread.Condition()` | A condition variable over a `Mutex`. `wait(lock)` releases the lock, parks until a signal, and reacquires it; `signal()` wakes one waiter and `broadcast()` wakes every waiter. |
| `thread.RwLock()` | A readers-writer lock. `readLock`/`readUnlock`, `writeLock`/`writeUnlock`, and `withRead(body)`/`withWrite(body)` (which unlock even when the body raises). A waiting writer blocks new readers. |
| `thread.scope(threads)` | Joins every thread in the array when the surrounding block exits, including when it exits through a raised error, and returns the array. |

`Mutex`, `Channel`, `Atomic`, `Condition` and `RwLock` are the synchronization
points. A worker may read and write any captured local, global, array or map,
but an unsynchronized write from two workers is a data race and remains a
program error, exactly as it is in Java. `Atomic` is mutex-backed rather than
lock-free, so it is correct but not a substitute for a tight numeric loop.
The runtime makes the **value graph** safe to move between threads:
reference counts are atomic, and the cycle collector stays quiescent while a
worker is alive, so workers can allocate freely. Cycles created by workers are
reclaimed after the last join.

`std.thread` and `async fn` (§4.9) are separate concurrency models and a worker
must not use the async runtime: do not call an `async fn`, `spawn`, `await`,
`yield` or `sleep` from a worker. The scheduler is single-threaded and its state
is ordinary module globals, so a worker would mutate it while the main thread
drains it. Use `Mutex` and `Channel` to coordinate real threads.

A worker must not join itself, and a `Mutex` is not recursive; both block
forever, as they do in Java. `Channel.receive` after `close` drains the queued
values and then returns an `error` value; `send` after `close` is a runtime
error.

The hosted AOT backend has the whole surface (PHASE 15.2a-c and 15.3): `start`,
`startWith`, `join`, `isAlive`, `currentId`, `pause` and `yieldNow` run on real
OS threads, each worker gets its own arena and the global table stays shared, and
a `Mutex` is a real OS mutex (a `pthread_mutex_t` on Linux and macOS, an
`SRWLOCK` on Windows) with the VM's non-recursive semantics. Because
`Mutex.with` catches a raised body with `pcall`, a hosted image keeps the
`pcall` handler in a host thread-local key (a `pthread_key_t` on Linux and
macOS, a `TlsAlloc` slot on Windows), so two workers can catch their own errors
at the same time. A `Channel` is a real OS queue behind a mutex and a condition
variable (a `pthread_cond_t` on Linux and macOS, a `CONDITION_VARIABLE` on
Windows): `send` parks while a bounded channel is full and `receive` parks while
it is empty, and both are woken by the broadcast the opposite operation issues.
A freestanding or WASM image rejects the module with a dedicated message and
exit 65.

One divergence is deliberate: the VM numbers threads, mutexes and channels from
a single counter, while a compiled image keeps one table per surface, so a
handle's numeric value is not comparable between the two engines. A program
must use the value it was handed, never assume one; `docs/BACKLOG.md` §6
records it.

### 12.8.3 `std.clib` — the C error surface

C reports failure out of band: a call returns `-1` or `NULL` and the reason
lands in `errno`, a per-thread integer the C library owns. `std.clib` is the
bridge to it, and it exists because `errno` is not a symbol: `errno.h` defines
`#define errno (*accessor())`, so there is nothing to declare and nothing to
link. Every binding generator stops there; the compiler does not, because it
knows the destination and can bind the accessor the C library names.

```oskel
import std.clib;

extern "C" {
  fn fopen(path: cstring, mode: cstring): ptr;
}

let handle = fopen(cstring("/nope"), "r");
if handle == nil {
  print(clib.errorText(clib.errno()));   // No such file or directory
}
```

`errno()` reads the calling thread's slot and `setErrno(code)` writes it: the
first is what a failed C call leaves behind, the second is what an Oskel
callback must do to give C a reason for its error return. `errorText(code)`
copies the host's message into a string, so it stays valid after the next
`strerror` call overwrites the C library's static buffer.

Read the slot **immediately after** the call that failed. C sets `errno` only on
failure and never clears it, so a successful call leaves the previous value in
place; the number means nothing on its own. The module also exports the Linux
`E*` constants (`ENOENT`, `EACCES`, `EINVAL`, ...), so a comparison names the
reason instead of the number.

The accessor is the C library's, so the compiler picks it: `__errno_location` on
glibc and musl, `__error` on macOS and `_errno` on the UCRT. Those three are the
`cErrno()`/`cSetErrno()` builtins, which is why the module is a thin wrapper and
not a set of `extern "C"` declarations -- a declaration of the wrong accessor
fails to link even when the program never calls it. `std.clib` therefore works on
every hosted destination (Linux, macOS and Windows). A freestanding image and
WebAssembly have no C library to ask, so `oskel build` needs `--mode hosted` and
refuses the other two by name.

`tests/native_build_clib.oskl` pins that the VM and the hosted image read and
write the same slot, and that a successful call leaves the previous value in
place.

### 12.8.4 Dynamic FFI: `dlopen`, `dlsym` and `cfn`

An `extern "C"` block names its symbols at compile time, so the AOT backend can
resolve them as link-time relocations. A program that only learns the library
or the symbol at run time needs the loader instead: `dlopen` opens a shared
library, `dlsym` resolves a symbol in it, and `cfn` turns the address into an
ordinary function value.

| Function | Description |
| --- | --- |
| `dlopen(path)` | Opens a shared library and returns an opaque `ptr` handle. `dlopen()`/`dlopen(nil)` is C's `dlopen(NULL)`: the running process, whose symbols are the ones an `extern "C"` declaration resolves against. |
| `dlsym(handle, name)` | Resolves `name` in `handle` and returns its address as a `ptr`. |
| `cfn(address, signature, name?)` | Binds the address as a callable, using the C prototype in `signature`. `name` only labels the value in errors and `repr`. |

```oskel
let libm = dlopen("libm.so.6");
let cos = cfn(dlsym(libm, "cos"), "double(double)", "cos");
print(cos(0.0));                                   // 1

// The process's own symbols need no library name.
let strlen = cfn(dlsym(dlopen(nil), "strlen"), "size_t(cstring)", "strlen");
print(strlen("hello"));                            // 5
```

`signature` is the same prototype the compiler reads from a declaration, with
the scalar vocabulary only: `int`, `int8`/`16`/`32`/`64`, `uint`/`uint8`/
`16`/`32`/`64`, `size_t`, `bool`, `float`, `double`, `ptr`, `cstring` and
`string`. A trailing `...` declares a C variadic, `"(int)"` is a function that
returns nothing, and `"int(void)"` is C's "no parameters". A struct or a
callback has no layout in a bare name, so it stays in an `extern "C"` block;
the error says so.

The signature is checked by `ffi::validateSignature` before the address is
bound, and the call goes through the same thunks a declared symbol uses, so a
dynamic call is not a second, weaker ABI. Every failure is a runtime error
naming the library or the symbol — a missing library, a missing symbol, a
malformed signature, a null address — which `pcall` can recover from.

Three limits are deliberate. A library is never unloaded: a bound function keeps
the code mapped for the life of the process, and there is no `dlclose`. A native
image resolves its C symbols at link time, so a **hosted** image asks the host
for the loader: `dlopen`, `dlsym` and `cfn` are all seeded there (Linux, macOS
x86-64 and Windows), and `dlopen(nil)`/`dlsym` behave exactly as they do in the
VM. `cfn` needs a prototype the compiler can turn into a thunk, so the
signature must be one of the program's string constants (a literal, even when
it is held in a variable -- which call site passes it is a run-time decision);
a prototype *built* at run time has no thunk in an image and reports that,
while the VM, which resolves the thunk at run time, still accepts it, and an
`extern "C"` declaration is the way to bind such a prototype. A
freestanding image and WebAssembly reject the three names with a message
pointing at `extern "C"`. And on Windows
only an *exported* symbol of a loaded module can be found: `dlopen(nil)` walks
the process image, `kernel32.dll`, the CRT and every loaded module, so a
function the host's CRT keeps internal — anything in a statically linked image,
and a C99 name an older runtime does not export — has no export to find. The
C89 spelling of the same function usually works (`sprintf` where `snprintf` is
missing), and an `extern "C"` declaration in a native build has no such limit.
`tests/90_dyn_ffi.oskl` covers the calls and every rejection.

`std.ffi` (§18) is the named layer over the same three builtins, for a program
that would rather write the operation than the plumbing:

```oskel
import std.ffi;

let libm = ffi.open("libm.so.6");
let cos = ffi.resolve(libm, "cos", "double(double)");
print(cos(0.0));                                    // 1

// The process's own symbols need no library name.
let strlen = ffi.resolve(ffi.process(), "strlen", "size_t(cstring)");
print(strlen("hello"));                             // 5

if (ffi.has(libm, "pow")) { print("pow"); }         // a probe, not an error
let missing = ffi.openOrNil("/nonexistent/lib.so"); // nil
```

`open`, `symbol`, `bind`, `bindNamed` and `resolve` raise the loader's runtime
error, which names the path, the symbol or the signature; `openOrNil`,
`symbolOrNil` and `has` answer `nil`/`false` instead, so a version probe costs
no `pcall`. `isNull`, `address` and `pointer` round-trip a handle through an
integer, and `pointer(0)` is `nil` because `intToPtr(0)` is `nil` in this
engine. The module works wherever the three builtins do: the VM and a **hosted**
image (Linux, macOS x86-64 and Windows), on x86-64. A freestanding image,
WebAssembly and an arm64 image do not bind the loader (BACKLOG §6 item 46).

### 12.9 JSON

`std.json` (import it first, see §18) parses and serializes JSON. It maps JSON
onto Oskel's own values, so no new runtime type is introduced:

| JSON | Oskel |
| --- | --- |
| `null` | `nil` |
| `true` / `false` | `bool` |
| number | `int` when it is an integer literal in the 64-bit range, `double` otherwise |
| string | `string` |
| array | `array` |
| object | `map` |

| Function | Description |
| --- | --- |
| `parse(text)` | Parses `text`; a malformed document is a runtime error naming the position. |
| `isValid(text)` | `true` when `text` is a complete, well-formed JSON document. |
| `tryParse(text)` | Parses without aborting: `{ok, value, error}` (see below). |
| `stringify(value)` | Serializes `value` to compact JSON. |
| `stringify(value, indent)` | Pretty-prints with `indent` spaces per level (`0` is compact). |
| `pointer(document, path)` | The value `path` names, per RFC 6901; a missing member or index is a runtime error. |
| `tryPointer(document, path)` | Resolves without aborting: `{ok, value, error}`. |
| `hasPointer(document, path)` | `true` when `path` names a value (a `null` counts). |
| `setPointer(document, path, value)` | The document with the value replaced; the input is not mutated. |
| `addPointer(document, path, value)` | The document with the value added (`-` appends); the input is not mutated. |
| `removePointer(document, path)` | The document without the value; the input is not mutated. |
| `applyPatch(document, patch)` | Applies an RFC 6902 patch and returns the new document. |
| `tryApplyPatch(document, patch)` | Applies without aborting: `{ok, value, error}`. |

Details:

- A JSON number becomes an `int` when the literal is an integer that fits the
  signed 64-bit range, and a `double` otherwise (a fraction, an exponent, or a
  value outside the range). `1e3` and `1.0` are `double`s; `42` and
  `-9223372036854775808` are `int`s.
- Strings are UTF-8. The parser decodes the `\uXXXX` escapes, combining a
  surrogate pair into one supplementary code point; a lone surrogate is a parse
  error (matching `chr`, which refuses to encode one as invalid UTF-8).
  `stringify` escapes the control characters and `"`/`\` and passes every other
  code point through unescaped.
- A duplicate object key keeps the last value, matching an Oskel map literal.
- `stringify` refuses the values JSON cannot spell: a non-finite number
  (`inf`/`nan`) and a value that is not one of the six above (a function, a
  range, an error) are a runtime error.
- The nesting depth is bounded at 256 levels; a deeper document is a parse
  error rather than a stack overflow.
- `tryParse` mirrors `pcall`'s shape: `{ok, value, error}` where `ok` is a
  `bool`, `value` is the parsed value on success, and `error` is a message on
  failure (or `nil`). `parse`, `isValid`, `tryParse`, `stringify`, `pointer`,
  `tryPointer` and `hasPointer` are `@MustUse` (see §7.7).
- A JSON Pointer (RFC 6901) is a string of `/`-separated tokens into a parsed
  document: `""` is the whole document, `"/a/b/0"` is the first element of the
  array under `b`, and `"/"` names the member whose key is empty. Inside a token
  `~1` is `/` and `~0` is `~`; any other `~` escape is an error. An array token
  is `0` or a non-zero digit sequence without leading zeros (`01` and `-` are
  errors), and an index past the end is out of range. A present `null` is a
  value, so `hasPointer` is `true` and `tryPointer` answers
  `{ok: true, value: nil}`; a missing member is `{ok: false, ...}`. `pointer`
  raises on a missing member, an out-of-range index, a malformed escape and a
  step into a scalar.
- A JSON Patch (RFC 6902) is an array of `{op, path, value?, from?}` maps.
  `applyPatch` supports `add`, `remove`, `replace`, `test`, `copy` and `move`;
  `add` on an array inserts at the index and `-` appends, `move` removes before
  it adds, and a failed operation is a runtime error (`tryApplyPatch` answers
  `{ok, value, error}` instead). Every patch function is **pure**: the input is
  deep-copied, so a failed patch leaves it untouched, and `setPointer`,
  `addPointer` and `removePointer` return the new document rather than mutating
  it. `setPointer` replaces an existing value, `addPointer` follows `add`, and
  `removePointer` follows `remove`; the root pointer `""` replaces the document
  in `setPointer`/`addPointer` and is an error in `removePointer`.
- A `JsonReader` reads a sequence of values from one string -- JSON Lines or
  any whitespace-separated text -- without building an array:

  | Method | Description |
  | --- | --- |
  | `next()` | The next value, or `nil` at the end. |
  | `eof()` | `true` when no non-whitespace text is left. |
  | `position()` | The position of the next unread character. |

  `next()` answers `nil` both at the end and for a `null` value, so check
  `eof()` to tell them apart; a malformed value is a `json.parse` runtime error
  carrying its position.
- A `JsonLines` reads newline-framed JSON (JSON Lines) from chunks:
  `feed(text)` appends, `hasNext()` says whether a complete line is buffered,
  `next()` parses it, `close()` declares the input complete (so a final line
  without a newline is readable) and `eof()` is `!hasNext()`. A chunk may split
  a line anywhere; blank lines are skipped; a malformed line is a `json.parse`
  error with its position inside the line.

```oskel
import std.json.*;

let doc = parse("{\"a\": {\"b\": [10, 20]}}");
print(pointer(doc, "/a/b/1"));    // 20
print(hasPointer(doc, "/a/b/2")); // false
```

```oskel
import std.json.*;

let doc = {"name": "Ada", "age": 36, "tags": ["a", "b"]};
let text = stringify(doc);
print(text);                       // {"name":"Ada","age":36,"tags":["a","b"]}
print(parse(text).age);            // 36
print(stringify([1, 2], 2));       // [\n  1,\n  2\n]
print(isValid("{bad}"));           // false
```

`std.json` is written in plain Oskel over the portable primitive surface, so it
behaves identically on the development VM and under `oskel build` (the AOT
backend).

### 12.10 Dates and time

`std.datetime` (import it first, see §18) works with civil dates and wall-clock
times. Importing it makes the constructor functions `date` and `datetime`
visible, but a `Date` or `DateTime` is an ordinary map: its fields are read
with `.`, it prints as a map, and it compares by value. The module is pure Oskel
over the portable primitive surface, so it behaves identically on the
development VM and under `oskel build`.

| Function | Description |
| --- | --- |
| `date(year, month, day)` | A `Date`. The fields are validated. |
| `datetime(year, month, day, hour, minute, second, offset)` | A `DateTime`; the trailing fields default to `0`, and `offset` is minutes from UTC. |
| `now(offset)` | The current instant as a `DateTime` at `offset` minutes from UTC (0 by default). |
| `today(offset)` | The current civil day as a `Date`. |
| `isLeapYear(year)` | True when February has 29 days. |
| `daysInMonth(year, month)` | 28, 29, 30 or 31. |
| `toDays(d)` / `fromDays(n)` | Days between 1970-01-01 and the date, and its inverse. |
| `toSeconds(dt)` | Seconds since the epoch, *without* applying the offset. |
| `toEpoch(dt)` | Seconds since the epoch of the instant `dt` names (offset applied). |
| `fromEpoch(seconds, offset)` | A `DateTime` at `offset` minutes from UTC for `seconds`. |
| `toOffset(dt, offset)` / `toUtc(dt)` | The same instant at another offset. |
| `addDays(d, n)` / `addMonths(d, n)` / `addYears(d, n)` | Calendar arithmetic (`n` may be negative; a month/year clamp moves Feb 29 to Feb 28). |
| `addSeconds(dt, n)` / `addMinutes(dt, n)` / `addHours(dt, n)` | Clock arithmetic on a `DateTime`. |
| `daysBetween(a, b)` / `secondsBetween(a, b)` | `b - a`. |
| `compare(a, b)` / `isBefore(a, b)` / `isAfter(a, b)` | Ordering by day (`Date`) or instant (`DateTime`). |
| `isSameDay(a, b)` | Whether two values fall on the same civil day. |
| `startOfDay(dt)` / `endOfDay(dt)` | Midnight / 23:59:59 at the same offset. |
| `startOfMonth(d)` / `endOfMonth(d)` | The first / last day, keeping the time for a `DateTime`. |
| `weekday(d)` / `weekdayName(d)` | 1 (Monday) to 7 (Sunday), and its name. |
| `monthName(d)` | The month's full name. |
| `dayOfYear(d)` | 1 through 366. |
| `isoWeek(d)` / `isoWeekYear(d)` | The ISO-8601 week number and week-numbering year. |
| `iso(value)` / `isoLocal(dt)` | ISO-8601 text; `isoLocal` omits the offset. |
| `format(value, pattern)` | A `strftime`-like template. |
| `parse(text)` | ISO-8601 text to a `Date` or `DateTime`; a malformed string is a runtime error. |
| `isValid(text)` / `tryParse(text)` | Test a string without aborting. |

```oskl
import std.datetime.*;

let d = date(2024, 2, 29);
print(iso(d));                     // 2024-02-29
print(daysInMonth(2024, 2));       // 29
print(toDays(d));                  // 19782
print(iso(addDays(d, 1)));         // 2024-03-01
print(weekdayName(d));             // Thursday

let dt = datetime(2024, 1, 2, 3, 4, 5, -300);
print(iso(dt));                    // 2024-01-02T03:04:05-05:00
print(toEpoch(dt));                // 1704182645
print(iso(fromEpoch(0)));          // 1970-01-01T00:00:00Z
print(format(dt, "%Y-%m-%d %A"));  // 2024-01-02 Tuesday
print(iso(parse("2024-06-15T12:30:45Z")));   // 2024-06-15T12:30:45Z

let todayDate = today();
print(iso(todayDate));             // the current date
print(iso(now(-300)));             // the current instant at UTC-5
```

A `DateTime` carries its UTC offset as **data**, not as a rule: the module never
consults a timezone database, so `toOffset`/`toUtc` are exact and a value is the
same on every machine. The clock comes from the `time()` builtin (§12.4), which
the AOT backend binds on every target.

#### The `Date` class (`std.date`)

`std.date` wraps the civil date in a class: `import std.date.*;` binds `Date`,
and `std.date.today()`/`std.date.fromEpoch(seconds)` build one from the clock
or from the epoch. The class is a thin layer over `std.datetime`; `toMap()`
answers the struct the free functions take, so the two interoperate.

| Method | Description |
| --- | --- |
| `Date(year, month, day)` | A validated civil date (a bad day raises the `std.datetime` error). |
| `toMap()` | The `std.datetime` struct (a map) for the day. |
| `iso()` / `format(pattern)` | The ISO-8601 text / a `strftime`-like template. |
| `addDays(n)` / `addMonths(n)` / `addYears(n)` | A new `Date` (`n` may be negative; month/year clamp). |
| `weekday()` / `weekdayName()` / `monthName()` / `dayOfYear()` | Components. |
| `isoWeek()` / `isoWeekYear()` | ISO-8601 week and week-numbering year. |
| `startOfMonth()` / `endOfMonth()` | The first / last day of the month. |
| `daysUntil(other)` / `compare(other)` | `other - self` in days / `-1`, `0` or `1`. |
| `isBefore(other)` / `isAfter(other)` / `isSameDay(other)` / `equals(other)` | Ordering and equality. |

```oskl
import std.date.*;

let d = Date(2024, 2, 29);
print(d.addDays(1).iso());   // "2024-03-01"
print(d.weekdayName());      // "Thursday"
print(d.endOfMonth().iso()); // "2024-02-29"
```

`std/date.oskl` is the facade over the `std.date.Date` class module and the
`std.datetime` civil-date functions; `std.date.Date` is a class module
(§18.6), so `import std.date.Date;` binds the class itself.

### 12.11 Paths

`import std.path;` adds filesystem-path manipulation. A path is an ordinary
string, not a new type, so a result feeds the file builtins (§12.6) directly and
nests, compares and interpolates like any other string. The module is pure
Oskel, so it runs identically on the VM and under `oskel build`.

| Function | Description |
| --- | --- |
| `join(parts...)` | Joins the parts with `/`, dropping empty ones and collapsing the separators between them. |
| `basename(p)` | The last component, with trailing separators ignored. |
| `dirname(p)` | Everything up to the last separator (`.` for a bare name). |
| `extension(p)` | The last component's extension, including the dot (`.gz` for `a.tar.gz`). |
| `stem(p)` | The last component without its extension. |
| `withExtension(p, ext)` | Replaces the extension; a leading dot in `ext` is optional. |
| `withBasename(p, name)` | Replaces the last component. |
| `split(p)` | The path as an array of components (the root is its own element). |
| `isAbsolute(p)` / `isRelative(p)` | Whether the path starts with `/`. |
| `normalize(p)` | Resolves `.` and `..` and collapses separators, lexically. |
| `relative(from, to)` | The path that reaches `to` from `from`. |
| `toSlashes(p)` | Folds a Windows `\` to `/`, the module's canonical separator. |

```oskl
import std.path.*;

print(join("a", "b", "c"));            // a/b/c
print(join("/", "usr", "local", "bin")); // /usr/local/bin
print(basename("/a/b/c.txt"));         // c.txt
print(dirname("/a/b/c.txt"));          // /a/b
print(extension("a.tar.gz"));          // .gz
print(stem("/a/b/c.txt"));             // c
print(split("/a/b"));                  // ["/", "a", "b"]
print(normalize("/a/./b/../c"));       // /a/c
print(relative("/a", "/a/b/c"));       // b/c
```

The separator is `/` on every platform, and a `\` is folded to `/` on the way
in (`toSlashes` exposes that fold for a path handed to a builtin directly), so
the module is deterministic and its results are the same on Linux, macOS and
Windows. Three cases deviate from POSIX `posixpath`, all deliberately:
`basename("a/b/")` is `b` (a trailing separator is ignored, as Rust's
`Path::file_name` does, so `basename` and `dirname` stay inverse),
`dirname("a")` is `.` (the parent of a bare name is the current directory), and
`join("a", "/b")` is `a/b` (a separator between parts collapses rather than
discarding the parts before it). `normalize` and `relative` match
`posixpath.normpath`/`relpath` exactly.

### 12.12 Collections

`import std.collections;` adds functional helpers over arrays: mapping,
filtering, folding, searching, reshaping, grouping and sorting. Every function
takes a **new** array or map and never mutates its input, so a caller can keep
the original and chain freely. The module also re-exports the stateful
**collection classes** described below.

The array methods (`xs.map(f)`, `xs.filter(f)`, `xs.reduce(f, init)`,
`xs.sum()`, `xs.join(sep)`, `xs.push(x)`, ...) exist too and are the shorter
form; the VM and the AOT backend bind all of them. These functions are the same
operations over the portable primitive surface, so they avoid the per-call
closure a method value can allocate on some backends, and they compose with the
other free functions.

| Function | Description |
| --- | --- |
| `map(xs, f)` | A new array with `f(element)`. |
| `flatMap(xs, f)` | `f(element)` (an array) flattened one level. |
| `filter(xs, f)` / `reject(xs, f)` | The elements for which `f` is truthy / falsy. |
| `each(xs, f)` | Calls `f(element)` for side effects; returns `xs`. |
| `fold(xs, f, init)` | Left fold with `f(accumulator, element)`. |
| `scan(xs, f, init)` | The running fold: `init` followed by each accumulator. |
| `sum(xs)` / `sumBy(xs, f)` | The sum of the elements / of `f(element)`. |
| `minimum(xs)` / `maximum(xs)` | The smallest / largest element, or `nil` when empty. |
| `minBy(xs, key)` / `maxBy(xs, key)` | The element whose key is smallest / largest, or `nil`. |
| `count(xs, f)` | How many elements satisfy `f`. |
| `find(xs, f)` / `findIndex(xs, f)` | The first element / index satisfying `f`, else `nil` / `-1`. |
| `findLast(xs, f)` / `findLastIndex(xs, f)` | The last element / index satisfying `f`, else `nil` / `-1`. |
| `any(xs, f)` / `all(xs, f)` / `none(xs, f)` | Whether some / every / no element satisfies `f`. |
| `take(xs, n)` / `drop(xs, n)` | The first `n` / the elements after the first `n` (clamped). |
| `takeWhile(xs, f)` / `dropWhile(xs, f)` | The leading run satisfying `f` / the elements after it. |
| `partition(xs, f)` | `[yes, no]`: the elements that satisfy `f` and those that do not. |
| `chunk(xs, size)` | Consecutive groups of at most `size` elements. |
| `sliding(xs, size)` | Overlapping windows of exactly `size` elements, advancing one at a time. |
| `zip(a, b)` | Pairs of elements, stopping at the shorter array. |
| `zipWith(a, b, f)` | `f(a[i], b[i])`, stopping at the shorter array. |
| `unzip(pairs)` | `[firsts, seconds]` from `[a, b]` pairs. |
| `flatten(xs)` | One level of nesting removed. |
| `intersperse(xs, separator)` | `separator` between consecutive elements. |
| `reverse(xs)` | The elements in reverse order. |
| `unique(xs)` / `uniqueBy(xs, key)` | The elements with duplicates removed, keeping the first. |
| `groupBy(xs, key)` | A map from `str(key(element))` to the elements that produced it. |
| `indexBy(xs, key)` | A map from `str(key(element))` to the element; the last duplicate wins. |
| `countBy(xs, key)` | A map from `str(key(element))` to how many produced it. |
| `sort(xs)` / `sortBy(xs, less)` / `sortByKey(xs, key)` | A new sorted array. `sort` is stable. |

```oskl
import std.collections.*;

let nums = [5, 3, 8, 1, 9, 2, 8, 1];

print(filter(nums, x => x > 4));          // [5, 8, 9, 8]
print(fold(nums, (acc, x) => acc + x, 0)); // 37
print(sort(nums));                        // [1, 1, 2, 3, 5, 8, 8, 9]
print(unique(nums));                      // [5, 3, 8, 1, 9, 2]
print(groupBy(nums, x => x % 3));         // {"2": [5, 8, 2, 8], "0": [3, 9], "1": [1, 1]}
print(take(sortBy(nums, (a, b) => a > b), 3)); // [9, 8, 8]
```

A `groupBy`/`countBy`/`uniqueBy`/`*By` key is compared through `str`, because a
map literal key is a string (§10.1); `2` and `"2"` therefore land in the same bucket,
which is the useful default for a grouping key. `sort` is a stable merge sort, so
two elements the comparator considers equal keep their input order. `sort`,
`minimum`/`maximum` and the `By` variants need the elements (or their keys) to be
mutually comparable: numbers with numbers, strings with strings.

`scan` returns `len(xs) + 1` elements (the initial value plus one accumulator
per element). `sliding` rejects a `size` below 1 and returns `[]` when `size`
exceeds the array. `flatMap` expects `f` to return an array; `zipWith` stops at
the shorter input like `zip`. `intersperse` returns a copy unchanged for an
empty or single-element array. `unzip` rejects an element that is not an array
of at least two elements; `indexBy` keeps the last element for a duplicate
key.

#### Collection classes

The stateful collections live in their own **class modules** (§18.6), so each
import binds the class itself and the facade re-exports it:

```oskel
import std.collections.ArrayList;     // ArrayList(...)
import std.collections.Stack;         // Stack(...)
import std.collections.LinkedStack;   // LinkedStack(...)
import std.collections.Queue;         // Queue(...)
import std.collections.LinkedQueue;   // LinkedQueue(...)
import std.collections.Deque;
import std.collections.ArrayDeque;
import std.collections.Set;
import std.collections.HashSet;
import std.collections.LinkedHashSet;
import std.collections.Bag;
import std.collections.Multiset;
import std.collections.PriorityQueue;
import std.collections.LruCache;
import std.collections.RingBuffer;
import std.collections.LinkedList;
import std.collections.HashMap;
import std.collections.LinkedHashMap;
import std.collections.SortedSet;
import std.collections.TreeSet;
import std.collections.SkipListSet;
import std.collections.SortedMap;
import std.collections.TreeMap;
import std.collections.SkipListMap;
import std.collections.SortedBag;
import std.collections.TreeBag;
import std.collections.TreeMultiSet;
import std.collections.SortedMultiSet;
import std.collections.MultiMap;
import std.collections.TreeMultiMap;
import std.collections.Bimap;
import std.collections.Table;
import std.collections.Trie;
import std.collections.TrieSet;
import std.collections.TrieMap;
import std.collections.UnionFind;
import std.collections.BitSet;
import std.collections.Graph;
import std.collections.Digraph;
```

The ordered classes implement the compile-time contracts in
`std.collections.contracts`: `NavigableSet` for `SortedSet`/`TreeSet`/
`SkipListSet` and `NavigableMap` for `SortedMap`/`TreeMap`/`SkipListMap` and
`TreeMultiMap`. The
contracts carry `floor`/`ceiling`/`lower`/`higher`, the `poll*` forms and the
inclusive `range`/`rangeEntries` methods; import the module selectively to
name the contract in an annotation. An interface adds no runtime value, so
`type(instance)` still reports the concrete class.

`import std.collections;` exposes `std.collections.Stack(...)`,
`import std.collections.*;` exposes `Stack(...)`, and a selective import
(`import { Stack, Queue } from std.collections;`) works too. The direct
class-module import is also what makes the class name a valid **type
annotation** (`let s: Stack = Stack();`); the facade re-export is the
constructor value, so a module that imports only `std.collections` can construct
the class but must import its class module to name the type.

The thread-safe classes live in `std.collections.concurrent`: `ConcurrentMap`,
`ConcurrentHashMap` and `BlockingQueue` reach `std.thread`, so they are
hosted-only by import. Keep `std.collections` itself portable; a freestanding
or WebAssembly program must not import the concurrent facade.

| Class | Shape | Main methods |
| --- | --- | --- |
| `Stack()` | LIFO | `push`, `pop`, `popOr`, `peek`, `peekOr`, `size`, `isEmpty`, `contains`, `clear`, `toArray`, `each` |
| `LinkedStack()` | conventional `Stack` spelling | the `Stack` surface |
| `Queue()` | FIFO | `enqueue`/`push`, `dequeue`, `dequeueOr`, `peek`, `peekOr`, `size`, `isEmpty`, `contains`, `clear`, `toArray`, `each` |
| `LinkedQueue()` | conventional `Queue` spelling | the `Queue` surface |
| `Deque()` | double-ended | `pushFront`, `pushBack`, `popFront`, `popBack`, `popFrontOr`, `popBackOr`, `peekFront`, `peekBack`, `peekFrontOr`, `peekBackOr`, `size`, `isEmpty`, `contains`, `clear`, `toArray`, `each` |
| `ArrayDeque()` | conventional `Deque` spelling | the `Deque` surface |
| `ArrayList()` | dynamic array | `add`, `addAll`, `get`, `getOr`, `set`, `insertAt`, `insertAll`, `removeAt`, `remove`, `indexOf`, `lastIndexOf`, `contains`, `containsAll`, `removeIf`, `retainAll`, `removeAll`, `equals`, `first`, `firstOr`, `last`, `lastOr`, `slice`, `subList`, `sort`, `sorted`, `reverse`, `reversed`, `size`, `isEmpty`, `clear`, `toArray`, `each` |
| `Set()` | unique, insertion-ordered | `add`, `addAll`, `remove`, `contains`, `size`, `isEmpty`, `clear`, `toArray`, `each`, `union`, `intersection`, `difference`, `isSubsetOf`, `equals` |
| `HashSet()` | `Set` under the conventional name | the `Set` surface |
| `LinkedHashSet()` | explicit insertion-ordered `Set` | the `Set` surface |
| `Bag()` | multiset | `add`, `addN`, `count`, `contains`, `remove`, `removeAll`, `size`, `uniqueSize`, `isEmpty`, `clear`, `toArray`, `unique`, `toMap`, `each` |
| `Multiset()` | conventional `Bag` spelling | the `Bag` surface |
| `PriorityQueue(less)` | binary heap | `push`, `pushAll`, `pop`, `popOr`, `peek`, `peekOr`, `size`, `isEmpty`, `contains`, `clear`, `toArray`, `each` |
| `LruCache(capacity)` | bounded LRU | `put`, `get`, `getOr`, `peek`, `has`, `remove`, `size`, `capacity`, `isEmpty`, `clear`, `keys`, `values`, `entries`, `leastRecent`, `mostRecent` |
| `RingBuffer(capacity)` | fixed circular buffer | `write`, `read`, `readOr`, `peek`, `peekOr`, `size`, `capacity`, `isEmpty`, `isFull`, `contains`, `clear`, `toArray`, `each` |
| `LinkedList()` | doubly linked list | `pushFront`, `pushBack`, `popFront`, `popBack`, `popFrontOr`, `popBackOr`, `peekFront`, `peekBack`, `peekFrontOr`, `peekBackOr`, `insertAt`, `removeAt`, `remove`, `indexOf`, `contains`, `size`, `isEmpty`, `clear`, `toArray`, `each` |
| `HashMap()` | hash map | `put`, `putIfAbsent`, `replace`, `putAll`, `get`, `getOr`/`getOrDefault`, `has`, `containsKey`, `containsValue`, `remove`, `computeIfAbsent`, `computeIfPresent`, `compute`, `merge`, `replaceAll`, `keys`, `values`, `entries`/`entrySet`, `keySet`, `size`, `isEmpty`, `clear`, `each`/`forEach` |
| `LinkedHashMap()` | insertion-ordered hash map | the `HashMap` surface |
| `SortedSet(less)` | comparator-ordered set | `add`, `addAll`, `remove`, `contains`, `first`, `firstOr`, `last`, `lastOr`, `between`, `union`, `intersection`, `difference`, `isSubsetOf`, `equals`, `size`, `isEmpty`, `clear`, `toArray`, `each`, `height`, plus the `NavigableSet` surface (`floor`, `ceiling`, `lower`, `higher`, `pollFirst`, `pollLast`, `range`) |
| `SortedMap(less)` | comparator-ordered map | `put`, `get`, `getOr`, `has`, `remove`, `firstKey`, `lastKey`, `firstEntry`, `lastEntry`, `keys`, `values`, `entries`, `size`, `isEmpty`, `clear`, `each`, `height`, plus the `NavigableMap` surface (`floorKey`, `ceilingKey`, `lowerKey`, `higherKey`, `floorEntry`, `ceilingEntry`, `lowerEntry`, `higherEntry`, `pollFirstEntry`, `pollLastEntry`, `rangeEntries`) |
| `TreeSet(less)` | AVL-ordered set | the `SortedSet` surface plus `height`; insertion, removal and lookup are `O(log n)` |
| `TreeMap(less)` | AVL-ordered map | the `SortedMap` surface plus `height`; insertion, removal and lookup are `O(log n)` |
| `SkipListSet(less)` | skip-list-ordered set | the `SortedSet` surface plus `height`; search, insertion and removal are `O(log n)` on average |
| `SkipListMap(less)` | skip-list-ordered map | the `SortedMap` surface plus `height`; search, insertion and removal are `O(log n)` on average |
| `SortedBag(less)` | ordered multiset | `add`, `addN`, `count`, `contains`, `remove`, `removeAll`, `first`, `firstOr`, `last`, `lastOr`, `size`, `uniqueSize`, `isEmpty`, `clear`, `toArray`, `unique`, `toMap`, `each` |
| `TreeBag(less)` | AVL-ordered multiset | the `SortedBag` surface |
| `TreeMultiSet(less)` | conventional `TreeBag` spelling | the `SortedBag` surface |
| `SortedMultiSet(less)` | conventional `TreeBag` spelling | the `SortedBag` surface |
| `Graph()` | undirected weighted graph | `addVertex`, `addEdge`, `addWeightedEdge`, `hasVertex`, `hasEdge`, `weight`, `removeVertex`, `removeEdge`, `vertices`, `neighbors`, `degree`, `bfs`, `dfs`, `hasPath`, `components`, `shortestDistance`, `shortestPath`, `size`, `edgeCount`, `isEmpty`, `clear` |
| `Digraph()` | directed weighted graph | the `Graph` surface plus `inNeighbors`, `inDegree` and `topologicalSort`; `components` is weak |
| `MultiMap()` | key to many values | `put`/`add`, `get`, `getOr`, `containsKey`, `containsEntry`, `remove`, `removeValue`, `keys`, `values`, `entries`, `size`, `keyCount`, `isEmpty`, `clear`, `each` |
| `TreeMultiMap(less)` | comparator-ordered key to many values | `put`/`add`, `get`, `getOr`, `containsKey`, `containsEntry`, `remove`, `removeValue`, `keys`, `values`, `entries` (`[key, values]`), `pairs` (`[key, value]`), `firstKey`, `lastKey`, `firstEntry`, `lastEntry`, `size`, `keyCount`, `isEmpty`, `height`, `clear`, `each`, plus the `NavigableMap` key/entry and range forms |
| `Bimap()` | bijective map | `put`, `forcePut`, `get`, `getOr`, `getKey`, `getKeyOr`, `hasKey`/`containsKey`, `hasValue`/`containsValue`, `containsEntry`, `removeKey`/`remove`, `removeValue`, `keys`, `values`, `entries`, `inverse`, `size`, `isEmpty`, `clear`, `each` |
| `Table()` | row/column table | `put`, `get`, `getOr`, `has`/`contains`, `remove`, `removeRow`, `removeColumn`, `row`, `rowEntries`, `column`, `columnEntries`, `rowKeys`, `columnKeys`, `cells`/`cellSet`, `rowSize`, `columnSize`, `rowCount`, `columnCount`, `size`, `isEmpty`, `clear`, `each`, `transpose` |
| `Trie()` | string prefix tree | `insert`, `contains`, `startsWith`, `remove`, `words`/`keys`, `size`, `isEmpty`, `clear`, `each` |
| `TrieSet()` | conventional `Trie` spelling | `add`/`insert`, `contains`, `startsWith`, `remove`, `words`/`keys`/`toArray`, `size`, `isEmpty`, `clear`, `each` |
| `TrieMap()` | string-key prefix map | `put`, `get`, `getOr`, `has`, `remove`, `keys`, `values`, `entries`, `keysWithPrefix`, `valuesWithPrefix`, `entriesWithPrefix`, `startsWith`, `longestPrefixOf`, `size`, `isEmpty`, `clear`, `each` |
| `UnionFind()` | disjoint sets | `add`, `find`, `union`, `connected`, `componentSize`, `componentCount`, `size`, `groups`, `clear` |
| `BitSet()` | integer bit set | `add`, `addAll`, `remove`, `toggle`, `has`, `count`/`size`, `isEmpty`, `union`, `intersection`, `difference`, `isSubsetOf`, `equals`, `clear`, `toArray`, `each` |
| `ConcurrentMap()` | mutex-protected map | `put`, `putIfAbsent`, `get`, `getOr`, `has`, `replace`, `remove`, `update`, `keys`, `values`, `entries`, `size`, `isEmpty`, `clear`, `each` |
| `ConcurrentHashMap()` | conventional `ConcurrentMap` spelling | the `ConcurrentMap` surface |
| `BlockingQueue(capacity)` | blocking FIFO | `put`, `offer`, `take`, `poll`, `peekOr`, `size`, `capacity`, `remainingCapacity`, `isEmpty`, `isFull`, `isClosed`, `close`, `drain`, `clear`, `each` |

Most mutating methods return the instance, so calls chain; the predicate and
query forms answer a value instead (`remove` on a set, list or map is a `bool`,
`UnionFind.union` says whether it merged, `find` is a representative).
`toArray()` always returns a copy, so mutating it never changes the collection.
`pop`/`dequeue`/
`read` on an empty collection, and a `PriorityQueue` without a comparator or a
cache/buffer with a capacity below 1, raise a runtime error; the `*Or` forms and
`isEmpty()` cover the expected-empty case.

```oskel
import std.collections.Stack;
import std.collections.Queue;
import std.collections.Set;
import std.collections.PriorityQueue;

let stack = Stack();
stack.push(1).push(2).push(3);
print(stack.pop(), stack.toArray());          // 3 [1, 2]

let queue = Queue();
queue.enqueue("a").enqueue("b");
print(queue.dequeue(), queue.toArray());      // a ["b"]

let tags = Set();
tags.add("x").add("y").add("x");
print(tags.size(), tags.toArray());           // 2 ["x", "y"]

let pq = PriorityQueue((a: any, b: any) => a < b);
pq.push(3).push(1).push(2);
print(pq.toArray());                          // [1, 2, 3]
```

The native `map` preserves insertion order (§3), so `Set`, `Bag` and
`LruCache` iterate in first-seen/LRU order rather than an arbitrary order.
`Set`, `Bag` and `LruCache` index with a private type-tagged key, so `1` and
`"1"` are different entries, as are `true` and `"true"` and `nil` and `"nil"`,
even though a map literal key is a string (§10.1). The tag never reaches the program;
`toArray()`, `keys()` and `entries()` return the original values. Only scalar
keys (`nil`, `bool`, `int`, `float`, `double`, `string`) are accepted; a
container or class instance raises a runtime error, because a mutable key would
change its own index after insertion. `Bag.toMap()` exposes the tagged keys.
`PriorityQueue.toArray()` returns a sorted copy in comparator order without
changing the queue; `RingBuffer.write` overwrites the oldest element when the
buffer is full. A removal from `Set`/`Bag` and a recency touch
in `LruCache` rebuild their order list, so those operations are O(n); the rest
are O(1) amortized, with the heap at O(log n). Every class is plain Oskel over
arrays, maps and closures, so it behaves identically on the VM, in a native
binary and on WebAssembly.

[collections.md](collections.md) is the per-class reference for every method.

### 12.13 Text

`import std.strings;` adds text helpers that the string methods (§9.1) do not
express, so they compose with the collection helpers:

```oskl
import std.collections.*;
import std.strings.*;

let lines = ["  a long line that needs shortening  ", "  short  "];
print(map(lines, l => truncate(l.trim(), 12, "...")));  // ["a long li...", "short"]
```

| Function | Description |
| --- | --- |
| `words(s)` | The non-empty runs of non-whitespace characters. |
| `isBlank(s)` | `true` when the string is empty or only whitespace. |
| `countOf(s, needle)` | How many non-overlapping occurrences `s` contains (`0` for an empty needle). |
| `indexOfAll(s, needle)` | The code-point index of every non-overlapping occurrence (`[]` for an empty needle). |
| `containsAll(s, needles)` | `true` when every needle occurs (`true` for an empty array). |
| `containsAny(s, needles)` | `true` when at least one needle occurs (`false` for an empty array). |
| `padBoth(s, width, fill)` | Centers `s` in `width` code points, repeating `fill` and clipping it. |
| `truncate(s, width, ellipsis)` | Shortens `s` to at most `width` code points, ending with `ellipsis`. |
| `stripPrefix(s, prefix)` / `stripSuffix(s, suffix)` | Removes the affix when present; `s` unchanged otherwise. |
| `capitalize(s)` / `title(s)` | Uppercases the first code point / every whitespace-separated word. |
| `commonPrefix(a, b)` / `commonSuffix(a, b)` | The longest common prefix / suffix, in code points. |
| `trimChars(s, chars)` / `trimStartChars` / `trimEndChars` | Trims the characters of the cutset `chars`. |

Every length and index is a **code-point** count, so a multi-byte character
counts as one. `words`, `isBlank` and `title` use the same Unicode White_Space
family as `trim()`: a no-break space or an ideographic space separates words,
while a zero-width space does not. Case mapping stays with
the `upper`/`lower` methods, which apply the Unicode simple mapping.

`countOf` and `indexOfAll` do not overlap: `countOf("aaaa", "aa")` is `2`, not
`3`. An empty needle has no occurrences, so both return `0`/`[]` rather than
treating every position as a match. `containsAll`/`containsAny` do treat the
empty needle as present everywhere, which is the identity of "contains".

`padBoth` gives an odd remainder to the right (`padBoth("ab", 5, " ")` is
`" ab  "`), repeats the fill whole and then clips it, and returns a string that
is already wide enough unchanged. `truncate` returns a string that fits
unchanged; when the ellipsis itself does not fit it is clipped to `width`
(`truncate("abcdef", 2, "...")` is `".."`), and an empty ellipsis yields the
first `width` characters. A negative width and an empty `padBoth` fill are
runtime errors.

`stripPrefix`/`stripSuffix` return `s` unchanged when the affix is absent, and
an empty affix is a no-op. `capitalize` upper-cases the first code point and
leaves the rest alone; `title` upper-cases the first code point of every
whitespace-separated word and lower-cases the rest, keeping the separators.
Both use the `upper`/`lower` methods, so the Unicode simple mapping applies.
`commonPrefix`/`commonSuffix` compare code points. `trimChars`,
`trimStartChars` and `trimEndChars` take a **cutset**, not a substring:
`trimChars("a.b.", ".a")` is `"b"`, and an empty cutset trims nothing.

The module is pure Oskel over the portable primitive surface (indexing,
slicing, `len`, `for ... in`, `upper`/`lower`, closures, `panic`), so it behaves
identically on the development VM, under `oskel build` and on WebAssembly.

### 12.13.1 ASCII character classification

`import std.ctype;` is the ASCII half of C's `<ctype.h>`. C classifies according
to the current locale and Oskel has none, so every predicate answers for the
ASCII range only — which the `Ascii` in each name states.

```oskl
import std.ctype.*;

fn isIdentifier(text: string): bool {
  if (len(text) == 0 || !(isAsciiAlpha(text[0]) || text[0] == "_")) {
    return false;
  }
  for c in text {
    if (!(isAsciiAlphaNum(c) || c == "_")) {
      return false;
    }
  }
  return true;
}
```

| Function | Description |
| --- | --- |
| `isAsciiDigit(c)` | `0`-`9`. |
| `isAsciiUpper(c)` / `isAsciiLower(c)` | `A`-`Z` / `a`-`z`. |
| `isAsciiAlpha(c)` | An ASCII letter, in either case. |
| `isAsciiAlphaNum(c)` | A letter or a decimal digit. |
| `isAsciiHexDigit(c)` | A decimal digit, `a`-`f` or `A`-`F`. |
| `isAsciiSpace(c)` | The C `isspace` set: space, `\t`, `\n`, `\v`, `\f`, `\r`. |
| `isAsciiBlank(c)` | The C `isblank` set: space and `\t`. |
| `isTokenChar(c)` | The RFC 9110 `tchar` set an HTTP field name or media type uses. |
| `hexValue(c)` | The value of a hexadecimal digit, or `-1`. |
| `hexValueOf(code)` | The same table over an `ord` value, for a caller that already holds byte codes. |

A character is one code point (`s[i]`, a `for c in s` item); a string of any
other length answers `false` (and `-1`), where the hand-written
`c >= "0" && c <= "9"` accepted `"1x"` because it sorts between `"0"` and `"9"`.
`hexValueOf` is the other door to the same table: a byte array holds code points,
not one-character strings, so a decoder over bytes (`std.http`'s chunked framing)
asks this one instead of boxing every byte.

Whitespace is **not** one set, and the module does not pretend it is: JSON
(RFC 8259) and XML accept exactly space, `\t`, `\n` and `\r`, so their readers
compare those four inline rather than calling `isAsciiSpace`, which would accept
a `\v` or `\f` the grammar forbids. `std.strings` stays on the Unicode
White_Space property (`\u00A0` and `\u3000` are whitespace there, not here), and
case mapping stays with the `upper`/`lower` methods, which apply the Unicode
simple mapping.

The split is deliberate: **this module answers what a character is; `lower()` and
`upper()` change it.** A scanner asks `isAsciiDigit(c)`; a program comparing a
header name, a host or a scheme folds the whole string once with `name.lower()`,
never character by character — `chr(ord(c) + 32)` in a loop rebuilds the string
per character and is quadratic in its length.

The module is plain Oskel over `len`, `ord`, integer arithmetic and `==`, so it
behaves identically on the development VM, under `oskel build` and on
WebAssembly.

### 12.14 I/O

`std.io` adds **in-memory text streams**: a `StringReader` that walks a string
by code point and a `StringWriter` that accumulates text. They are ordinary
classes (§4.7), so an instance is a value with fields and methods and can be
passed to a function like any other value.

The module is split into focused files. The two classes are **class modules**
(§18.6): their PascalCase file name is the class name, so a qualified import
binds the class itself.

| Import | What it binds |
| --- | --- |
| `import std.io;` | The facade table (`std.io.splitLines`, `std.io.StringReader`, ...). |
| `import std.io.*;` | `StringReader`, `StringWriter`, `splitLines`, `joinLines`, `splitOnce`, `indent`, `dedent` and `copy` directly. |
| `import std.io.StringReader;` | The class, as `StringReader(...)` and `std.io.StringReader(...)`. |
| `import std.io.StringWriter;` | The class, as `StringWriter(...)` and `std.io.StringWriter(...)`. |
| `import std.io.reader;` | The `reader` namespace (`reader.StringReader(...)`). |
| `import std.io.writer;` | The `writer` namespace (`writer.StringWriter(...)`). |
| `import std.io.text;` | The text helpers (`text.splitLines`, `text.joinLines`, `text.splitOnce`, `text.indent`, `text.dedent`); `isSpace` and `stripCR` are public there for the class modules. |

`std/io.oskl` is the facade: it re-exports the two classes, wraps the text
helpers (`splitLines`, `joinLines`, `splitOnce`, `indent`, `dedent`) over
`std.io.text` and adds `copy`. The class implementations live in
`std/io/StringReader.oskl` and `std/io/StringWriter.oskl`;
`std/io/reader.oskl` and `std/io/writer.oskl` are namespace re-exports of those
classes.

File access stays with the `readFile`/`writeFile`/`fileExists` builtins rather
than this module. Those builtins need a file system: they are seeded on Linux
and Windows freestanding and hosted builds, while bare metal rejects a use by
name. Keeping `std.io` over strings is what makes it run on the VM, in a native
binary and on WebAssembly alike.

| Function | Description |
| --- | --- |
| `splitLines(text)` | Splits on `\n`, dropping one trailing `\r` per line. A trailing newline adds no empty line. |
| `joinLines(lines)` | Joins with `\n` between the lines, without a trailing newline. |
| `splitOnce(text, separator)` | `{found, head, tail}` at the first separator; a missing separator gives `head == text` and `tail == ""`. |
| `indent(text, prefix)` | Prefixes every non-empty line. |
| `dedent(text)` | Removes the common leading whitespace of the non-blank lines, keeping relative indentation. |
| `copy(reader, writer)` | Copies the rest of a reader into a writer; answers the code points copied. |

```oskl
import std.io.*;

let text = "alpha\r\nbeta\ngamma\n";
print(splitLines(text));       // ["alpha", "beta", "gamma"]
print(joinLines(["a", "b"]));  // "a\nb"

let r = StringReader(text);
print(r.readLine());           // "alpha"
print(r.readLine());           // "beta"
print(r.eof());                // false
print(r.readAll());            // "gamma"
```

The same classes are reachable through their own modules, without the facade:

```oskl
import std.io.StringReader;
import std.io.reader as reader;

let direct = StringReader("hola");          // class module
let grouped = reader.StringReader("mundo"); // namespace module
```

`StringReader` methods:

| Method | Description |
| --- | --- |
| `eof()` | `true` when every code point has been consumed. |
| `position()` / `remaining()` | The next index / how many code points are left, both in code points. |
| `rest()` | The unconsumed text, without advancing. |
| `peek()` / `readChar()` | The next code point with / without advancing; `""` at the end. |
| `read(count)` | Up to `count` code points; a non-positive count returns `""`. |
| `readLine()` | The next line, consuming its `\n` and dropping one trailing `\r`; `""` at the end. |
| `readAll()` | The rest of the text and advance to the end. |
| `skip(count)` | Advances up to `count` code points; returns how many it skipped. |
| `readWhile(pred)` / `skipWhile(pred)` | The run / the length of the run for which `pred` is truthy. |
| `readToken()` | Skips ASCII whitespace, then reads to the next whitespace; `""` at the end. |
| `readUntil(delimiter)` | Reads up to `delimiter` (excluded) and consumes it; the rest at the end; an empty delimiter reads nothing. |
| `lines()` | The remaining lines (see `splitLines`), consuming all of them. |

`StringWriter` methods:

| Method | Description |
| --- | --- |
| `write(s)` / `writeln(s)` | Appends `s` / `s` and a newline. Both return `self`. |
| `writeAll(xs)` / `writeLines(xs)` | Appends every element, with / without a newline after each. Both return `self`. |
| `size()` / `isEmpty()` | The number of code points written / whether nothing was written. |
| `toString()` | The accumulated text, concatenating the chunks with a balanced tree. |
| `clear()` | Discards everything; returns `self`. |

```oskl
let w = StringWriter();
w.write("a").write("b").writeln("c");
print(w.toString());  // "abc\n"
print(w.size());      // 4
```

Every index, length and size is a **code-point** count, like `len` on a string,
so `StringReader("héllo").read(2)` is `"hé"`. `readLine` returns `""` both for
an empty line and at the end; call `eof()` first to tell them apart. A token is
a run of non-whitespace, so `int(r.readToken())` parses a number without a
second scanner. `StringWriter` stores chunks and concatenates them with a
balanced tree in `toString`, so a long sequence of small writes does not copy
the prefix once per write; still call it once when the text is complete.
Because a class instance is closed over its fields, `len(writer)` is `2` (the
`chunks` and `count` fields), not the text length; use `size()`.

The module is pure Oskel over strings and classes, so it behaves identically on
the development VM, under `oskel build` and on WebAssembly.

### 12.15 Filesystem

`std.fs` is the disk counterpart of `std.io`. It has four import surfaces:

| Import | Binds |
| --- | --- |
| `import std.fs;` | The facade table: `std.fs.readText`, `std.fs.File`, ... |
| `import std.fs.*;` | `readText`, `writeText`, `open`, `File`, ... directly. |
| `import std.fs.File;` | The class module (§18.6): `File(...)`. |
| `import std.fs.dir;` | The directory namespace: `std.fs.dir.listDir(...)`. |

The streaming half is deliberately small and works on both engines:

| Function / method | Description |
| --- | --- |
| `open(path, mode)` / `File(path, mode)` | Opens `"r"`, `"w"` (truncate) or `"a"` (append). |
| `readText(path)` | Reads the whole file and closes it. |
| `writeText(path, text)` | Creates or truncates `path` and writes `text`. |
| `appendText(path, text)` | Creates `path` if needed and appends `text`. |
| `copyFile(from, to)` | Copies in 64 KiB chunks; `to` is created or truncated. |
| `readLines(path)` | The file as an array of lines, without the newline. |
| `writeLines(path, lines)` | Creates or truncates `path` and writes one line per element. |
| `exists(path)` | True when `path` can be opened for reading. |
| `File.read(count)` | Up to `count` bytes; a negative count reads to the end. |
| `File.readAll()` | The rest of the file. |
| `File.readLine()` | One line without the newline; `""` at EOF. |
| `File.write(text)` / `File.writeln(text)` | Writes all bytes / adds `"\n"`. |
| `File.seek(offset, origin)` | `origin` is `"start"`, `"current"` or `"end"`; returns the new position. |
| `File.position()` / `File.size()` / `File.eof()` | Position, total size, and whether the position is at the end. |
| `File.close()` / `File.isClosed()` | Closes once (a second call is a no-op) / reports the state. |

```oskl
import std.fs;

fn main(): void {
  std.fs.writeText("notes.txt", "one\n");
  std.fs.appendText("notes.txt", "two\n");

  let file = std.fs.open("notes.txt", "r");
  defer { file.close(); }
  print(file.readLine());   // one
  print(file.size());       // 8
}
```

`std.fs.dir` holds the operations that need a host directory API:
`remove`, `rename`, `makeDir`, `makePath`, `removeDir`, `removeTree`,
`copyTree`, `listDir`, `walk`, `files`, `find`, `stat`, `exists`, `isDir`,
`currentDir`, `abspath` and `changeDir`. `makePath` creates every missing
parent (idempotent, and a lost race with another process is not an error).
`removeTree` removes a tree recursively (a missing path is a no-op, and a
symbolic link is removed rather than followed); `copyTree` copies one
recursively (a symbolic link is followed, and a tree deeper than 64 levels is
reported). `stat` returns
`{size, modified, isFile, isDir}` with `modified` in epoch seconds. `walk`
returns every entry below a directory, recursively, as paths joined to that
directory (the root itself is not included); directories are included and the
result is sorted. `files` filters `walk` to regular files,
`find(path, pattern)` filters them by basename with `std.glob`'s syntax (`*`,
`?`, `[...]`, `{a,b}`; `**` is a whole segment), and `abspath` makes a path
absolute against the current directory and normalises it.

**Engine support.** Both surfaces are implemented by the VM and by
`oskel build` on every target with a file system: freestanding Linux, Windows
(PE/kernel32) and the hosted modes. The WebAssembly backend reaches them through
the host's file imports (the Node runner's `node:fs` and WASI preopens); a host
without a file system, such as a browser, reports `the host does not provide a
file system`. A bare-metal image has no file system, so `oskel build` rejects a
used `fs*` builtin by name.

Paths are UTF-8 and are handed to the OS as NUL-terminated C strings, so an
embedded NUL is a runtime error. `File` owns its handle and `close` is
idempotent; use `defer` so a `panic` still closes it.

### 12.16 Process and system

Three namespace modules split the host surface:

| Import | Binds |
| --- | --- |
| `import std.os;` | `std.os.platform`, `std.os.arch`, `std.os.exit`, `std.os.cwd`, `std.os.chdir`, ... |
| `import std.os.process;` | `std.os.process.env`, `std.os.process.exec`, `std.os.process.execArgs`, ... |
| `import std.sys;` | `std.sys.platform`, `std.sys.arch`, `std.sys.time`, `std.sys.clock`, `std.sys.exit`, ... |

`std.sys` is the portable half and uses only builtins every AOT target seeds,
so it also builds for bare metal:

| Function | Description |
| --- | --- |
| `platform()` | `"linux"`, `"windows"`, `"macos"` or `"freestanding"`. |
| `arch()` | `"x86_64"`, `"aarch64"` or `"wasm32"`. |
| `time()` | Seconds since the Unix epoch, UTC. |
| `clock()` | Seconds elapsed since the process started. |
| `exit(code)` | Ends the process with `code`. |
| `pointerSize()` | 8 on x86-64/AArch64, 4 on wasm32. |
| `is64Bit()` | True when `pointerSize()` is 8. |
| `isWindows()`, `isLinux()`, `isMacOs()`, `isBareMetal()` | Platform predicates. |

`std.os` adds the process and filesystem services:

| Function | Description |
| --- | --- |
| `cwd()` / `chdir(path)` | Reads / changes the current working directory. |
| `isWindows()`, `isLinux()`, `isMacOs()` | Platform predicates. |
| `platform()`, `arch()`, `exit(code)` | Re-exported from the same builtins. |
| `pathSeparator()` / `lineSeparator()` | `"/"` or `"\\"` / `"\n"` or `"\r\n"`, by platform. |
| `envSeparator()` | `":"` or `";"`, the separator of a `PATH`-style list. |

The separators are pure `platform()` checks, so they answer the same value on
the VM and in a compiled binary and need no host.

```oskl
import std.os;
import std.sys;

fn main(): void {
  if (std.os.isLinux()) {
    print("linux");
  }
  print(std.sys.pointerSize());
  print(std.sys.time());
}
```

`std.os` needs a process and a file system, so a bare-metal image rejects a
used `std.os` operation by name; `std.sys` remains available there. Both
modules are ordinary Oskel namespaces, so `import std.os.*;` binds the members
directly and `import std.os as os;` renames the table.

#### Child processes and the environment

`std.os.process` is the `extern "C"` surface of the C library's `getenv` and
`system`, so it needs a host and is kept out of `std.os` (which must stay
freestanding-safe):

| Function | Description |
| --- | --- |
| `env(name)` | The variable's value, or `""` when it is not set. |
| `hasEnv(name)` | True when it is set, even to the empty string. |
| `envOr(name, fallback)` | The value, or `fallback` when it is not set. |
| `homeDir()` | The user's home directory (`HOME`; `USERPROFILE` on Windows). |
| `tmpDir()` | The temporary directory (`TMPDIR`, `TMP`, `TEMP`; `/tmp` or `.`). |
| `userName()` | The current user (`USER`; `USERNAME` on Windows). |
| `homeDir()` | The user's home directory (`HOME`; `USERPROFILE` on Windows). |
| `tmpDir()` | The temporary directory (`TMPDIR`, `TMP`, `TEMP`; `/tmp` or `.`). |
| `userName()` | The current user (`USER`; `USERNAME` on Windows). |
| `exec(command)` | Runs `command` through the host shell, inheriting stdio, and answers its exit code. |
| `execArgs(program, args)` | `exec` with each argument quoted, so a value with a space stays one argument. |
| `shellQuote(text)` | `text` as one shell word. |

`homeDir`, `tmpDir` and `userName` are `getenv` wrappers: they answer `""`
(and `tmpDir` its platform fallback) when the variable is unset, and they
inherit the module's hosted requirement.

`homeDir`, `tmpDir` and `userName` are `getenv` wrappers: they answer `""`
(and `tmpDir` its platform fallback) when the variable is unset, and they
inherit the module's hosted requirement.

`exec` goes through the shell -- `/bin/sh -c` on Linux and macOS, `cmd /c` on
Windows -- so its argument is a shell command line: a path with a space is two
arguments unless it is quoted. `execArgs` quotes for you and is what a tool
should call. The exit code is decoded from the C status, so a child killed by
signal 9 reads as `137`, as a shell reports it; `-1` means the shell itself
could not be started.

```oskl
import std.os.process;

fn main(): void {
  let cc = std.os.process.envOr("CC", "cc");
  print("compiler:", cc);
  let code = std.os.process.execArgs(cc, ["--version"]);
  if (code != 0) {
    print("failed:", code);
  }
}
```

The module declares the two C symbols and records its host requirement, so
`oskel build` refuses a program that imports it on a target without a host:
`std.os.process requires a hosted binary; add '--mode hosted'` for a
freestanding or bare-metal image, and `std.os.process is unavailable on
WebAssembly; it runs the host shell` for a `.wasm` module. Both exit 65 and
never write an image. The VM and `oskel build --mode hosted` run it on Linux,
Windows and macOS.

### 12.17 Bytes and binary codecs

`std.bytes` treats a **byte** as an `int` in `0..255` and a **byte string** as
an ordinary array of bytes. No new runtime type is introduced, so the
collection helpers compose with it. Every public function validates its input
and raises a runtime error on a value outside the byte range; `isValid` checks
without raising.

| Function | Description |
| --- | --- |
| `isValid(bytes)` | True when the value is an array of bytes. |
| `fromString(s)` | UTF-8 bytes of a string. |
| `toString(bytes)` | Decodes UTF-8, rejecting truncated, overlong, surrogate and out-of-range forms. |
| `byteLength(s)` | Number of UTF-8 bytes a string occupies. |
| `hexEncode(bytes)` / `hexDecode(text)` | Lowercase hexadecimal; decoding accepts either case. |
| `base64Encode(bytes)` / `base64Decode(text)` | RFC 4648 standard Base64; decoding accepts padded and unpadded input. |
| `base64UrlEncode(bytes)` / `base64UrlDecode(text)` | URL-safe alphabet (`-`/`_`), no padding on encode; decoding accepts optional padding. |
| `readU8` / `readI8` | One unsigned / signed byte at an offset. |
| `readU16LE` / `readU16BE`, `readI16LE` / `readI16BE` | Fixed-width 16-bit integers. |
| `readU32LE` / `readU32BE`, `readI32LE` / `readI32BE` | Fixed-width 32-bit integers. |
| `readU64LE` / `readU64BE`, `readI64LE` / `readI64BE` | Fixed-width 64-bit integers; a value above `2^63-1` is the corresponding negative `int`. |
| `readF32LE` / `readF32BE` | An IEEE-754 binary32, widened to the language's `float`. |
| `readF64LE` / `readF64BE` | An IEEE-754 binary64, a `double`. |
| `writeU8` / `writeI8` | Encodes one byte as an array. |
| `writeU16LE` / `writeU16BE`, `writeI16LE` / `writeI16BE` | Encodes a 16-bit integer as two bytes. |
| `writeU32LE` / `writeU32BE`, `writeI32LE` / `writeI32BE` | Encodes a 32-bit integer as four bytes. |
| `writeU64LE` / `writeU64BE`, `writeI64LE` / `writeI64BE` | Encodes a 64-bit integer as eight bytes; a negative value is its two's complement. |
| `writeF32LE` / `writeF32BE` | Narrows a `double` to binary32 and returns its four bytes. |
| `writeF64LE` / `writeF64BE` | Returns the eight bytes of a binary64. |
| `concat`, `slice`, `reversed`, `repeat` | New arrays; never mutate the input. |
| `indexOf`, `contains`, `startsWith`, `endsWith` | Sub-array search with `-1` for a missing index. |
| `equals`, `compare` | Structural equality and lexicographic order (`-1`, `0`, `1`). |
| `zero(count)` | A new array of `count` zero bytes. |
| `isAscii(bytes)` | True when every byte is below `0x80`. |

```oskl
import std.bytes;

let payload = std.bytes.fromString("hé");
print(payload);                       // [104, 195, 169]
print(std.bytes.hexEncode(payload));  // "68c3a9"
print(std.bytes.base64Encode(payload)); // "aMOp"

let frame = std.bytes.concat(std.bytes.writeU16LE(0x1234), std.bytes.writeU32BE(7));
print(std.bytes.readU16LE(frame, 0), std.bytes.readU32BE(frame, 2));
```

The fixed-width readers and writers use a **signed 64-bit `int`**. A 64-bit
pattern above `2^63-1` is read as the corresponding negative `int`, the same
representation `std.mem` uses, and every `int` is a valid 64-bit write, so a
value read from an unsigned field round-trips through `writeU64LE`/`writeU64BE`.
The floating-point pair reads and writes IEEE-754 patterns through the bit-cast
builtins, so the host's byte order never reaches the value. A read outside the
array, an odd hexadecimal length, a non-hexadecimal digit, an invalid Base64
character, a negative repeat count, a negative `zero` count and a value outside
the declared width are runtime errors.

The module is pure Oskel over indexing, slicing, `len`, `ord`/`chr`, `str`,
`type`, `panic`, `for ... in`, closures and the four bit-cast builtins, so it
behaves identically on the development VM, under `oskel build` and on
WebAssembly.

### 12.18 Exact decimals

`std.decimal` provides `BigDecimal`, an arbitrary-precision decimal in the
spirit of Java's `java.math.BigDecimal`. It is a **class**, not a primitive: a
value is a Java-style object with an arbitrary-precision unscaled integer and a
32-bit scale, so `type(value)` reports `"BigDecimal"`, exactly as every Oskel
class reports its class name. Use its methods; `print(value)` prints the object
map, so print
`value.toPlainString()` when the text matters.

```oskl
import std.decimal;

let price = decimal("19.99");
let tax = decimal("0.21");
print(price.multiply(tax).toPlainString());  // "4.1979"
print(price.add(tax).toPlainString());       // "20.20"
```

| Import | Binds |
| --- | --- |
| `import std.decimal;` | The facade (`std.decimal.decimal`, `std.decimal.BigDecimal`). |
| `import std.decimal.*;` | `decimal` and `BigDecimal` directly. |
| `import std.decimal.BigDecimal;` | The class module, as `BigDecimal(...)`. |

The value is `unscaled * 10^-scale`. The unscaled value has arbitrary precision
and the scale is an `int`; a negative scale represents trailing zeros
(`decimal("1E+3")` has scale `-3` and prints `"1000"`). Addition, subtraction
and multiplication are exact; the result keeps the Java scales (`1.20 * 2.0`
is `2.400`).

| Member | Meaning |
| --- | --- |
| `add`, `subtract`, `multiply` | Exact arithmetic. |
| `divide(divisor)` | Exact quotient; raises when the expansion does not terminate. |
| `divide(divisor, scale, mode)` | Quotient rounded to `scale` with a Java rounding mode. |
| `divide(divisor, mode)` | Uses this value's scale and the given mode. |
| `divideToIntegralValue`, `remainder` | Truncating integral quotient with Java's preferred scale, and exact remainder. |
| `setScale(scale)` / `setScale(scale, mode)` | Rescales; the one-argument form raises if digits would be lost. |
| `round(scale, mode)` | Alias for the two-argument `setScale`. |
| `compareTo`, `equals` | Numeric comparison; `equals` also compares the scale. |
| `scale`, `precision`, `signum` | Decimal scale, significant digits and sign. |
| `negate`, `abs`, `pow`, `stripTrailingZeros` | Derived values. |
| `toPlainString`, `toString` | Exact text; `toString` uses Java's scientific form for a negative adjusted exponent or a negative scale. |
| `intValue`, `doubleValue` | Truncating integer and nearest binary64 value. |

Rounding modes are the Java names: `UP`, `DOWN`, `CEILING`, `FLOOR`,
`HALF_UP`, `HALF_DOWN`, `HALF_EVEN` and `UNNECESSARY`. `UNNECESSARY` raises
when a digit would be discarded. The default division/setScale forms raise on
a non-terminating expansion or on discarded digits, matching Java's
`divide(BigDecimal)` and `setScale(int)`.

```oskl
let third = decimal("1").divide(decimal("3"), 5, "HALF_EVEN");
print(third.toPlainString());                 // "0.33333"

let cents = decimal("1.235").setScale(2, "HALF_UP");
print(cents.toPlainString());                 // "1.24"

print(decimal("1.0").compareTo(decimal("1.00"))); // 0
print(decimal("1.0").equals(decimal("1.00")));    // false
```

`BigDecimal("...")` is the exact constructor and is the recommended form.
`BigDecimal(int)` is exact; `BigDecimal(double)` uses the shortest
round-tripping decimal text, the same idea as `BigDecimal.valueOf(double)`,
rather than the exact binary expansion of `new BigDecimal(double)`. There is
no decimal literal suffix: use `decimal("19.99")` or `BigDecimal("19.99")`.

A `BigDecimal` has no C representation, so it is rejected at the FFI boundary.
The module is pure Oskel over arrays, strings, loops and closures, so the VM,
`oskel build` and WebAssembly produce the same exact strings.

### 12.19 CSV

`import std.csv;` reads and writes comma-separated values following RFC 4180.
A record is an ordinary array of field strings, so `parse` returns an array of
arrays and `stringify` accepts the same shape; no new runtime type is added.

| Function | Description |
| --- | --- |
| `parse(text)` | The records of comma-separated text. |
| `parseWith(text, delimiter)` | The same with a one-character delimiter (for TSV, `"\t"`). |
| `tryParse(text)` / `tryParseWith(text, delimiter)` | `{ok, value, error}` instead of raising. |
| `isValid(text)` | `true` when the text is well formed. |
| `stringify(rows)` | Text with `,` between fields and `\n` between records, without a trailing newline. |
| `stringifyWith(rows, delimiter, eol)` | The same with a custom delimiter and record separator. |
| `toMaps(rows)` | Treats the first record as the header and returns one map per data record. |
| `fromMaps(records, columns)` | The inverse: the header plus one row per map. |
| `CsvReader(delimiter)` | Streaming reader: `feed(text)`, `hasNext()`, `next()`, `close()`; a quoted field may be split across chunks. |

```oskl
import std.csv.*;

let text = "name,age\n\"Ada, A.\",36\nGrace,85\n";
let rows = parse(text);
print(rows[1][0]);       // Ada, A.
print(rows[1][1]);       // 36
print(toMaps(rows));     // [{"name": "Ada, A.", "age": "36"}, {"name": "Grace", "age": "85"}]
print(stringify([["a", "b"], ["c", "d"]])); // a,b\nc,d
print(tryParse("\"unterminated").ok);       // false
```

A record is separated by `\r\n`, `\n` or a lone `\r`. A field may be quoted
with `"`, in which case it may contain the delimiter, a newline and a doubled
quote (`""` is one `"`). A `"` inside an unquoted field is an ordinary
character. After a closing quote only a delimiter, a newline or the end of the
input is accepted, so `"a"b` is reported as malformed instead of being read as
`ab`. An empty input has no records (`[]`), while a quoted empty field is one
record with one empty field (`[[""]]`); a trailing record separator closes the
last record without adding an empty one.

`stringify` quotes a field when it is empty or contains the delimiter, a quote,
a carriage return or a line feed, so every value round-trips through `parse`.
An empty field is always written as `""`, because an unquoted empty field in a
one-field record would be indistinguishable from no record at all. A record
must have at least one field: a zero-field record has no CSV spelling, so
`stringify` reports it instead of writing an empty line that would parse back
as one empty field. A field value may be any type: `nil` becomes the empty
field and every other value uses its `str` form, so a map of mixed values
serializes without a cast.
`stringifyWith` accepts `\n`, `\r\n` or `\r` as the record separator, the three
forms the reader recognizes; any other value is a runtime error, so the output
always parses back.

`toMaps` pads a short record with empty fields and ignores fields beyond the
header; a duplicate header name is a runtime error, because a map cannot hold
it. `fromMaps` looks each column up by name (a missing key is the empty field)
and rejects a duplicate column name. `tryParse` mirrors `std.json.tryParse`:
malformed input is a value, not an abort, and the message names the line and
column.

The module is pure Oskel over the portable primitive surface, so the VM,
`oskel build` and WebAssembly produce the same text. `stringify` assembles its
output with `std.io.StringWriter`, whose balanced tree keeps a large table
linear instead of copying the prefix once per field.

### 12.20 Hashing

`import std.hash;` computes digests and message authentication codes. Every
function accepts a string (hashed as its UTF-8 bytes) or an array of bytes in
`0..255`; the `...Hex` forms return lowercase hexadecimal text.

| Function | Description |
| --- | --- |
| `sha256(input)` / `sha256Hex(input)` | The 32-byte SHA-256 digest, or its 64-character hex form. |
| `sha1(input)` / `sha1Hex(input)` | The 20-byte SHA-1 digest (legacy; use it only for an old protocol or UUID v5). |
| `hmacSha256(key, message)` / `hmacSha256Hex(key, message)` | The RFC 2104 HMAC-SHA256 tag. A key longer than the 64-byte block is hashed first. |
| `crc32(input)` | The CRC-32 (IEEE 802.3) checksum as an unsigned 32-bit integer. |
| `constantTimeEqual(left, right)` | Compares two byte strings without stopping at the first difference. |

```oskl
import std.hash.*;

print(sha256Hex("abc"));  // ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad
print(hmacSha256Hex("key", "The quick brown fox jumps over the lazy dog"));
print(crc32("123456789")); // 3421780262 (0xCBF43926)
```

SHA-256, SHA-1 and HMAC are implemented over 32-bit arithmetic, so the module
is plain Oskel and the three engines agree. It is not a streaming API and not a
replacement for a vetted crypto library when the threat model needs one; it has
no SHA-512, no key derivation and no constant-time digest. `constantTimeEqual`
is the comparison helper for a tag or a digest that an attacker can time.

### 12.21 UUIDs

`import std.uuid;` reads and writes UUIDs as the canonical 36-character
lowercase text, so a value composes with maps, JSON and the file system.

| Function | Description |
| --- | --- |
| `v4()` | A random (version 4) UUID. The stream follows `seed(n)`. |
| `v5(namespace, name)` | A deterministic (version 5) UUID: SHA-1 of the namespace bytes and the name bytes. |
| `parse(text)` / `tryParse(text)` / `isValid(text)` | The 16 bytes, the `{ok, value, error}` form, or the check. |
| `format(bytes)` | The canonical text of 16 bytes. |
| `normalize(text)` | The canonical lowercase text of any accepted input form. |
| `nilUuid()` / `isNil(text)` | The all-zero UUID and its check. |
| `version(text)` / `variant(text)` | The version nibble and `"ncs"`, `"rfc4122"`, `"microsoft"` or `"future"`. |
| `compare(left, right)` | `-1`, `0` or `1`, for a sort comparator. |

`parse` accepts the canonical form in either case, the 32-digit form without
hyphens, a value in braces and the `urn:uuid:` form. `NAMESPACE_DNS`,
`NAMESPACE_URL`, `NAMESPACE_OID` and `NAMESPACE_X500` are the standard
namespaces.

```oskl
import std.uuid.*;

print(v5(NAMESPACE_DNS, "python.org")); // 886313e1-3b8a-5372-9b90-0c9aee199e5d
seed(42);
print(v4()); // the same value on the VM, `oskel build` and WebAssembly
```

`v3` (MD5) and `v1` (time and MAC address) are not provided. The module is
plain Oskel over arrays, strings and integer arithmetic.

### 12.22 URLs

`import std.url;` parses and builds the RFC 3986 generic syntax. A parsed URL
is an ordinary map with the fields `scheme`, `user`, `password`, `host`, `port`,
`path`, `query` and `fragment`; an absent component is `nil` and `path` is the
empty string when the input has none.

```oskl
let url = parse("https://ada:secret@example.com:8443/a/b?q=1#top");
print(url.scheme);  // https
print(url.host);    // example.com
print(url.port);    // 8443
print(url.path);    // /a/b
```

`parse` keeps the components percent-encoded, so `format(parse(text))` is the
input again. An IPv6 host keeps its brackets (`"[::1]"`).

| Function | Description |
| --- | --- |
| `parse(text)` / `tryParse(text)` / `isValid(text)` | The map, the `{ok, value, error}` form, or the check. |
| `format(url)` | The text of a parsed map. |
| `resolve(base, reference)` | RFC 3986 §5.2 relative resolution. |
| `removeDotSegments(path)` | The `.`/`..` normalization alone. |
| `encodeComponent` / `decodeComponent` | Percent-encoding (`%20` for a space). |
| `encodePath` / `encodeQueryComponent` / `decodeQueryComponent` | The path form and the query form (`%20` for a space on encode, `+` decoded as a space). |
| `encodeForm` / `decodeForm` | `application/x-www-form-urlencoded` both ways (`+` for a space on encode). |
| `parseQuery` / `parseQueryMap` / `parseQueryAll` | The decoded `{name, value}` pairs, a last-value map, or a map of arrays. |
| `queryGet` / `queryGetAll` / `buildQuery` | Lookup and construction; `buildQuery` takes `{name, value}` pairs or a map. |
| `withQuery(url, pairs)` | A copy of the URL with its query replaced; the input is not modified. |
| `origin(url)` / `isAbsolute(text)` | The scheme/authority part, and the scheme test. |
| `defaultPort(url)` / `hostPort(url)` | The explicit port or the scheme's default, and the `host:port` text. |

```oskl
import std.url.*;

let base = "http://a/b/c/d;p?q";
print(resolve(base, "../g"));       // http://a/b/g
print(parseQueryMap("a=1&b=hello+world")); // {"a": "1", "b": "hello world"}
print(encodeComponent("a b/é"));    // a%20b%2F%C3%A9
print(hostPort("https://example.com/a")); // example.com:443
```

`defaultPort`/`hostPort` take URL text or a map `parse` returned, and the
explicit port wins over the scheme's default. An IPv6 host is bracketed only
when a port follows, so `hostPort` feeds `std.net.splitHostPort` directly; a URL
with no host (a `mailto:` or a relative reference) yields `nil`.

A malformed authority (a non-numeric port, a port above 65535, an unterminated
IPv6 address) is reported by `tryParse` and raises in `parse`. The module is
plain Oskel over indexing, slicing, `split`/`join`, `std.bytes` and `std.net`
(which owns the address text and the default-port table).

### 12.23 Command-line arguments

`import std.cli;` parses `args()` against a specification map. `parse` never
exits or prints: it returns `{ok, options, positionals, errors, help}` and the
caller decides what to do.

```oskl
import std.cli.*;

let spec = {
  name: "mytool",
  description: "Does things.",
  options: [
    {name: "verbose", short: "v", kind: "flag", help: "Be loud."},
    {name: "output", short: "o", kind: "string", def: "out.txt"},
    {name: "count", short: "n", kind: "int", def: 1},
    {name: "tag", kind: "list"},
  ],
  positionals: [
    {name: "input", required: true},
    {name: "rest", variadic: true},
  ],
};

let result = parse(args(), spec);
if (result.help) {
  print(usage(spec));
} else if (!result.ok) {
  for message in result.errors {
    eprint(message);
  }
}
```

`def` is the default key, not `default`, because `default` is a keyword. The
kinds are `flag`, `string`, `int`, `double` and `list`; a list replaces its
default the first time an explicit value arrives. Long options accept
`--name value` and `--name=value`; short options accept `-n value`, `-n=value`,
`-n5` and a cluster of flags (`-vv`), where a value option ends the cluster.
`--` ends option parsing, a bare `-` is a positional, `--help`/`-h` sets
`help`, and a value option's last occurrence wins. `usage(spec)` renders the
usage line, the description, the options and the positionals.

### 12.24 Logging

`import std.log;` builds a leveled logger as a map of closures over a small
mutable state.

```oskl
import std.log.*;

let logger = create({name: "app", level: "info"});
logger.info("started");
logger.warn("slow request", {ms: 120, path: "/a"});
let db = logger.child("db");
db.error("failed", {code: 500});
```

The levels are `trace` (10), `debug` (20), `info` (30), `warn` (40), `error`
(50) and `off` (100). A record below the level is dropped before the message
producer runs, the clock is read or an appender is called. `create` accepts
`level`, `name` (`"root"` by default), `thread` (`"main"` by default), `clock`
(a `() -> int` returning epoch seconds, `time` by default), `sink` (one
appender) or `appenders` (an array of them). An appender is a
`(record) -> nil` function or a `{name, level, append, close}` map; a record
is handed to every appender whose own `level` accepts it, and `addAppender`
and `close` manage the list. `consoleAppender({target, level, encoder})`
writes to `"stdout"` (the default) or `"stderr"`; `std.log.file` adds
`fileAppender(path, {append, level, encoder})` and
`rollingFileAppender(path, {maxBytes, maxFiles, level, encoder})`, which
rotates the file into `path.1`, `path.2`, ... (the file appenders need a target
with a file system). `setDefaultSink(sink)` and `setDefaultAppenders(list)`
replace the module default for every logger without explicit appenders,
including one created before the call, because the default is resolved when a
record is emitted; `defaultSink()` and `defaultAppenders()` read it. A record
is `{level, levelValue, name, thread, message, time, fields}`; `format` renders
Logback's default pattern,
`22:13:20.000 [main] INFO  app - started ms=120 path=/a`: UTC time with second
resolution, the level padded to five characters, the logger name abbreviated
to 36 characters and the fields appended as `key=value`. A message may be a
`() -> string` producer, so `logger.info(() => "slow " + str(ms))` builds no
text when `info` is off. `child(name)` keeps the level, thread, clock and
appenders and prefixes the name; `enabled(level)` tests a level without
building a record; `setLevel` changes it.

A test passes `clock: () => 1700000000` and a sink that writes to a
`std.io.StringWriter`, so the output is deterministic. The default appender
prints to standard output. The module is plain Oskel over maps, closures,
`time` and `std.datetime`.

### 12.25 Semantic versions

`import std.semver;` parses SemVer 2.0.0 versions and evaluates the range forms
a package manifest needs. A version is a map
`{major, minor, patch, prerelease, build}`; the last two are identifier arrays.

| Function | Description |
| --- | --- |
| `parse(text)` / `tryParse(text)` / `isValid(text)` | A full version, with an optional `v` prefix. |
| `isValidPartial(text)` | A version or a partial one: `1`, `1.2`, `1.x`, `*`. |
| `format(version)` | The canonical `major.minor.patch[-pre][+build]` text. |
| `compare(left, right)` | SemVer precedence: `-1`, `0` or `1` (build metadata is ignored). |
| `satisfies(version, requirement)` | Range membership. |
| `parseRequirement(text)` | The parsed `{groups: [[{op, version}, ...], ...]}`. |
| `bump(version, part)` | The next `"major"`, `"minor"` or `"patch"`, with prerelease/build cleared. |
| `isPrerelease(version)` / `isStable(version)` | The prerelease test and its negation. |

The requirement forms are an exact version, `>=`, `>`, `<=`, `<`, `=`, `^`
(npm caret semantics, including `^0.2.3` and `^0.0.3`), `~`, wildcards (`*`,
`1.x`, `1.2.x`), a hyphen range (`1.2.3 - 2.3.4`), a space-separated
conjunction and `||` disjunction. A partial version in a comparison is padded
with zeros (`>=1.2` is `>=1.2.0`), while `>` and `<=` on a partial advance to
the next wildcard boundary (`>1.2` is `>=1.3.0`, `<=1.2` is `<1.3.0`). A
prerelease version satisfies a range only when a comparator names a prerelease
of the same `major.minor.patch`, which is the npm rule.

```oskl
import std.semver.*;

print(compare("1.0.0-beta.2", "1.0.0"));  // -1
print(satisfies("1.9.9", "^1.2.3"));       // true
print(satisfies("2.0.0", "^1.2.3"));       // false
print(bump("1.2.3", "minor"));             // 1.3.0
```

A malformed version or requirement is a runtime error; `tryParse` and
`isValid` test a version without aborting.

### 12.26 Terminal styling

`import std.terminal;` emits ANSI SGR and OSC 8 sequences. The engine has no
`isatty`, so the module does not decide whether the output is a terminal: the
caller either styles the text or strips it before writing to a file.

```oskl
import std.terminal.*;

print(style("ok", "green", "bold"));
print(red("error") + " " + underline("detail"));
print(hyperlink("docs", "https://example.com"));
print(visibleLength(style("hi", "red"))); // 2
```

| Function | Description |
| --- | --- |
| `style(text, codes...)` | Wraps the text in the styles and a reset; a code is a name or an SGR number. |
| `fg(name)` / `bg(name)` | The sequence that starts a foreground or background color. |
| `rgb(r, g, b)` / `bgRgb(r, g, b)` | A 24-bit color; each channel is `0..255`. |
| `code(name)` | The SGR number of a style or color name. |
| `red` / `green` / `yellow` / `blue` / `bold` / `underline` | One-style conveniences. |
| `hyperlink(text, url)` | An OSC 8 link. |
| `strip(text)` / `visibleLength(text)` | Removes the sequences, and counts the code points that remain. |

The color names are `black`, `red`, `green`, `yellow`, `blue`, `magenta`,
`cyan`, `white`, `gray`, the `bright*` forms and the `bg*`/`bgBright*` forms.
The style names are `bold`, `dim`, `italic`, `underline`, `blink`, `reverse`,
`hidden` and `strike`. `visibleLength` counts code points, not display columns,
so a wide CJK glyph or a combining mark still counts as one.

### 12.27 SQLite

`import std.sqlite;` binds SQLite3. Unlike the portable modules, this one is a
host binding: the development engine links SQLite3 when CMake finds it, and a
native binary needs `oskel build --mode hosted --link-lib sqlite3`. The
freestanding image has no host, so a used `sqlite3_*`/`memcpy` symbol is a
build error (exit 65), and WebAssembly has no binding. The C declarations are
generated by `bindgen` from `bindings/sqlite/sqlite3_subset.h` into
`std/internal/sqlite_bindings.oskl`; `std/sqlite.oskl` is the hand-written
class layer over them.

```oskl
import std.sqlite;

let db = sqlite.Database(":memory:");
db.exec("CREATE TABLE people (id INTEGER PRIMARY KEY, name TEXT)");
db.run("INSERT INTO people (name) VALUES (?)", "Ada");
for row in db.query("SELECT id, name FROM people") {
  print(row.id, row.name);
}
db.close();
```

| Function / method | Description |
| --- | --- |
| `Database(path)` | Opens read-write, creating the file; `Database({path, flags})` passes `sqlite3_open_v2` flags. |
| `db.exec(sql)` | Runs one or more statements and returns the changed-row count. |
| `db.run(sql, params...)` | Runs a statement that returns no rows; returns `{changes, lastInsertRowId}`. |
| `db.query(sql, params...)` | Returns every row as a map from column name to value. |
| `db.prepare(sql)` | Returns a `Statement`; the caller finalizes it. |
| `db.transaction(body)` | Runs `body` between BEGIN and COMMIT; a panic rolls back and is re-raised. |
| `db.changes()`, `db.totalChanges()`, `db.lastInsertRowId()` | Change counters. |
| `db.error()`, `db.errcode()`, `db.extendedErrcode()` | The last error. |
| `db.version()`, `db.versionNumber()` | The SQLite library version. |
| `db.busyTimeout(ms)`, `db.autocommit()`, `db.extendedResultCodes(on)` | Connection controls. |
| `db.close()` | Closes the connection; every statement must be finalized first. |
| `stmt.bind([...])`, `stmt.step()`, `stmt.row()`, `stmt.value(i)`, `stmt.columns()`, `stmt.reset()`, `stmt.clearBindings()`, `stmt.finalize()` | The step-by-step statement API. |

A parameter is positional (`?`). An `int`/`bool` binds as INTEGER, a
`float`/`double` as REAL, a `string` as TEXT, `nil` as NULL and an array of
bytes (`0..255`) as a BLOB. A column comes back as an `int`, a `double`, a
`string`, an array of bytes for a BLOB, or `nil`. `query` keys the row map by
the column name; a duplicate name keeps the last column. `run` expects a
statement that produces no rows.

`open(path)` and `openReadOnly(path)` are convenience constructors, and
`version()` reads the library version without a connection. `db.close()` and
`stmt.finalize()` are explicit: the language has no destructor, so a statement
left open makes `close()` report BUSY.

See [SQLite](sqlite.md) for the binding, the build modes and the tests. To
build the SQL text and bind named parameters before preparing a statement, use
`std.sql` (§12.38). The standard, driver-based API over this wrapper is
`std.database` (§12.39); `std.database.sqlite` is its SQLite driver.

### 12.28 Network addresses

`std.net` is the **text** half of networking: parsing and formatting IPv4 and
IPv6 addresses, CIDR prefixes and `host:port` pairs. It opens no socket and
does no DNS lookup. The socket binding is the internal `std.internal.net`
module, a hosted TCP layer over `extern "C"` (POSIX and Winsock; BACKLOG §6 item 40); the
text module stays pure so it runs on WebAssembly and on a bare-metal image.

| Import | Binds |
| --- | --- |
| `import std.net;` | The namespace (`std.net.parseIPv4`). |
| `import std.net.*;` | The members directly. |
| `import std.net as net;` | The table under an alias. |
| `import { parseIPv4, formatIPv4 } from std.net;` | Selected names. |

An IPv4 address is an `int` in `0..4294967295` (the dotted quad read as one
32-bit number) and an IPv6 address is an array of eight `int` groups in
`0..65535`. No new runtime type is introduced, so an address compares, nests in
a collection and prints with `str`.

| Function | Description |
| --- | --- |
| `isIPv4(text)` / `parseIPv4(text)` / `formatIPv4(value)` | Dotted quad to `int` and back. A leading zero is rejected (`010` is not `8`). |
| `isIPv6(text)` / `parseIPv6(text)` / `formatIPv6(groups)` | Eight groups; the parser accepts `::` and an embedded IPv4 tail, the formatter prints the RFC 5952 form. |
| `isIP(text)` | Either family. |
| `splitHostPort(text)` / `joinHostPort(host, port)` | `{host, port}` and back; an IPv6 host is bracketed when a port follows. |
| `normalizeHost(text)` | Canonical host: addresses reformatted, a name lowercased with one trailing dot removed, brackets dropped. |
| `prefixToMask(prefix)` / `maskToPrefix(mask)` | Netmask arithmetic; a non-contiguous mask is rejected. |
| `networkOf(address, prefix)` / `broadcastOf(address, prefix)` | First and last address of the block. |
| `addressCount(prefix)` / `hostCount(prefix)` | Addresses covered, and that count minus the network and broadcast address. |
| `parseCIDR(text)` | `{network, prefix}`, with the address already masked. |
| `contains(network, prefix, address)` | Membership; host bits in `network` are masked away. |
| `isLoopback`, `isUnspecified`, `isPrivate`, `isLinkLocal`, `isMulticast` | RFC 1918/4193 and special-range tests over an IPv4 `int`. |
| `defaultPort(scheme)` | `http`/`ws` 80, `https`/`wss` 443, `ftp` 21, `ssh`/`sftp` 22, `smtp` 25, `dns` 53, `imap` 143, `pop3` 110; `nil` otherwise. |

```oskl
import std.net.*;

let address = parseIPv4("192.168.1.130");
print(formatIPv4(networkOf(address, 24)));   // "192.168.1.0"
print(formatIPv4(broadcastOf(address, 24))); // "192.168.1.255"
print(isPrivate(address), hostCount(24));    // true 254

let pair = splitHostPort("[::1]:8080");
print(pair.host, pair.port);                 // "::1" 8080
print(joinHostPort("::1", 8080));            // "[::1]:8080"
print(formatIPv6(parseIPv6("2001:db8:0:0:0:0:0:1"))); // "2001:db8::1"
```

`formatIPv6` follows RFC 5952: lowercase, no leading zeros, and the longest run
of two or more zero groups (the leftmost on a tie) replaced by `::`. An
IPv4-mapped address therefore prints in hex groups (`::ffff:c000:201`), which
names the same address; `parseIPv6` accepts both spellings. `hostCount` treats
`/31` and `/32` as having no usable host, which is the classic definition and
not RFC 3021's point-to-point special case.

`std.url` (§12.22) keeps a URL as a map and owns the RFC 3986 half; its
`defaultPort`/`hostPort` are the bridge, so a URL with no explicit port is
completed with the scheme's default here. The module is pure Oskel over arrays,
strings, loops, closures and the arithmetic/bitwise operators, so the VM,
`oskel build` and WebAssembly produce the same text.

### 12.28.1 Hosted POSIX TCP sockets

`std.internal.net` is the first socket slice. It is internal and hosted: the
development VM resolves the host socket surface through libc on Linux and macOS,
or Winsock on Windows, and `oskel build --mode hosted` links it through the host
C library. The resolver picks `std/internal/net.windows.oskl` for a Windows
destination and the POSIX `net.oskl` otherwise; the public module name and
surface are the same. Freestanding and WebAssembly are not supported; importing
the module there is a hosted-only program. The text parser stays in `std.net`,
so the two modules do not duplicate the IPv4 grammar. `ipv4Address` emits the
Linux layout (also the Windows one), or the BSD/macOS `sin_len`/`sin_family`
layout when `platform()` is `"macos"`.

| Function | Description |
| --- | --- |
| `tcpSocket()` | A new IPv4 TCP descriptor, or `SOCKET_ERROR`. |
| `ipv4Address(host, port)` | The 16-byte `sockaddr_in` for a dotted-quad `host:port`. |
| `resolveIPv4(host)` | Resolve a name or dotted quad to the `std.net` address, or `SOCKET_ERROR`. |
| `connectAddress(fd, value, port)` / `connectHost(fd, host, port)` | Connect to a resolved address, or resolve and connect. |
| `addressPort(addr)` / `localPort(fd)` | Port in host order, from an address or a bound descriptor. |
| `bindIPv4(fd, host, port)` / `connectIPv4(fd, host, port)` | Bind or connect a dotted quad. Port 0 asks for an ephemeral port. |
| `listenIPv4(host, port, backlog)` | A listening descriptor as `{fd, port}`. |
| `sendAll(fd, text)` / `recvExact(fd, count)` | Write every byte, or read until `count` bytes or EOF. |
| `recvSome(fd, maxBytes)` | One `recv`: up to `maxBytes`, or `""` on EOF or a failed read. |
| `closeSocket(fd)` | Half-close both directions and release the descriptor. |

```oskl
import std.internal.net as net;

let server = net.listenIPv4("127.0.0.1", 0, 8);
let client = net.tcpSocket();
net.connectIPv4(client, "127.0.0.1", server.port);
let peer = net.accept(server.fd, nil, nil);

net.sendAll(client, "hello");
print(net.recvExact(peer, 5));   // "hello"

net.closeSocket(peer);
net.closeSocket(client);
net.closeSocket(server.fd);
```

`resolveIPv4` calls `getaddrinfo` and walks the result list for an `AF_INET`
entry; the `addrinfo`/`sockaddr_in` bytes are copied into a `buffer` and read
with the pointer builtins, so no C struct crosses the FFI boundary. The
`ai_addr` offset is 24 on Linux and 32 on macOS and Windows, where
`ai_canonname` comes before `ai_addr`. A name and a dotted quad both work;
`std.net` stays the pure text module and does no DNS.

`tests/131_net_sockets.oskl` drives a loopback server and client in one process
on the VM and as a hosted AOT binary; no external network or thread is needed.
`connect` completes against the listen backlog before `accept`, so the fixture
is deterministic. It also resolves `localhost`, a dotted quad and an invalid
name.

### 12.28.2 Asynchronous socket reads

`std.internal.net_async` is the asynchronous half of the socket binding. It is
internal and hosted: `recvSome` and `recvExact` are `async fn`s, so a read parks
the task in the event loop (PHASE 11.2.6c) until `poll(2)` (Linux/macOS) or
`WSAPoll` (Windows) reports the descriptor readable instead of blocking the
process. The scheduler is single-threaded, so no other task can consume the
socket between the wake-up and `recv`.

| Function | Description |
| --- | --- |
| `recvSome(fd, maxBytes, timeoutMs)` | Wait for readability, then one `recv`. Returns `{ok, data, error}`. |
| `recvExact(fd, count, timeoutMs)` | Wait until `count` bytes arrive; a partial read is kept when a later wait fails. |

`error` is `"timeout"` when the wait expires and `"closed"` when the peer closes
or the read fails; it is `nil` on success. `timeoutMs` applies to each wait, so
a slow but steady peer can take longer than one timeout in total; `-1` waits
without a bound.

```oskl
import std.internal.net as net;
import std.internal.net_async as async_net;

async fn reply(fd: int): void {
  await sleep(10);
  net.sendAll(fd, "hello");
}

async fn main(): void {
  let server = net.listenIPv4("127.0.0.1", 0, 8);
  let client = net.tcpSocket();
  net.connectIPv4(client, "127.0.0.1", server.port);
  let peer = net.accept(server.fd, nil, nil);

  let sender = spawn reply(peer);
  let result = await async_net.recvExact(client, 5, 1000);
  print(result.ok ? result.data : result.error);
  await sender;

  net.closeSocket(peer);
  net.closeSocket(client);
  net.closeSocket(server.fd);
}

```

`tests/134_net_async.oskl` waits on an idle socket until the timeout, then a
spawned sender writes the reply in two pieces while `recvExact` awaits each
piece, and finally checks EOF. It runs on the VM and as a hosted AOT binary on
all three platforms; freestanding and WebAssembly are refused by name.

### 12.29 Testing

`std.test` is an explicit test runner written in Oskel. It needs no annotation
processor: a file registers its cases with `test`, wraps them in `run`, and the
framework executes them, catches each failure with `pcall`, prints
`suite::case ... ok/FAILED`, and exits `1` when something failed. A file that
uses `run` is an ordinary program, so `oskelp test` executes it as a whole.

```oskel
import {
  run,
  suite,
  test,
  beforeEach,
  afterEach,
  assertEqual,
  assertPanics,
} from std.test;

run("arithmetic", () => {
  var value = 0;

  beforeEach(() => {
    value = 1;
  });

  afterEach(() => {
    value = 0;
  });

  test("adds", () => {
    assertEqual(2, value + 1);
  });

  test("division by zero", () => {
    assertPanics(() => 1 / 0);
  });

  suite("nested", () => {
    test("inherits the parent hooks", () => {
      assertEqual(1, value);
    });
  });
});
```

| Function | Description |
| --- | --- |
| `run(name, body)` | Registers the root suite, executes it and reports the result. Call it once per file. |
| `suite(name, body)` | A nested suite inside `run`; it inherits the parent `beforeEach`/`afterEach`. |
| `test(name, body)` | A case in the current suite. |
| `beforeAll`, `afterAll` | Run once around the current suite, including its child suites. |
| `beforeEach`, `afterEach` | Run around every case in the current suite and its descendants. |
| `assertTrue`, `assertFalse` | Truthiness checks (remember that `0` is truthy in Oskel). |
| `assertEqual(expected, actual)`, `assertNotEqual(unexpected, actual)` | Structural equality, with both values in the failure message. |
| `assertNil(value)`, `assertNotNil(value)` | `nil` checks. |
| `assertContains(haystack, needle)`, `assertNotContains(...)` | Array or string membership. |
| `assertPanics(body)` | Fails when `body` returns instead of raising. |
| `fail(message)` | Fails with a custom message. |

The order is deterministic: `beforeAll` of a suite runs before its own cases,
the parent `beforeEach` runs before the child one, the child `afterEach` runs
before the parent one, and child suites run after the parent's own cases. A
failing hook fails its case; a failing `beforeAll` marks the whole suite as
failed and skips its cases.

The module is pure Oskel over closures, arrays, maps, `pcall`, `panic`, `type`,
`str`, `write`, `print` and `exit`, so it behaves identically on the VM and
under `oskel build`. A file may instead use the built-in `@Test` attribute
(§7.8), which `oskelp test` runs one function per process; do not mix the two
styles in one file.

### 12.30 HTTP messages

`std.http` is the **message** half of HTTP/1.1: building, parsing and
serializing the text a request or a response is made of. Like `std.net` it opens
no socket and does no DNS lookup, so it runs on the VM, under `oskel build` and
on WebAssembly alike. `std.http.client` and `std.http.server` are the hosted
plaintext transport, while `std.http.tls` and `std.http.server.tls` add HTTPS
over the bundled OpenSSL bridge.

| Import | Binds |
| --- | --- |
| `import std.http;` | The namespace (`std.http.Request`). |
| `import std.http.*;` | `Request`, `Response`, the four parsers and the status helpers. |
| `import std.http.Request;` | The class itself (§18.6). |
| `import std.http.status;` | The status table on its own. |

`Request(method, url)` classifies the URL once and keeps `scheme`, `host`,
`port` and `target` ready for the request line. The accepted forms are the four
of RFC 9112 §3.2: an absolute URL (`https://h/a?b=1`), an origin-form target
(`/a?b=1`), `*`, and an authority (`h:443`, the form `CONNECT` sends). A URL
with a fragment, an absolute URL with no host, or text that is none of the four
is rejected.

| Member | Description |
| --- | --- |
| `text()` | The wire form as text: request line, header block, blank line, body. `Host` is added from the URL when the block has none, and `Content-Length` from the body's byte length when the message declares neither it nor `Transfer-Encoding`. A field the caller set is never rewritten. A message whose body was set with `setBodyBytes` has no text form, so `text()` raises and the caller uses `bytes()`. |
| `bytes()` | The wire form as an array of bytes, so a binary body reaches the socket unchanged. |
| `head()` | The request line and the fields, ending at the blank line, without the body. |
| `setBodyBytes(values)` | Replaces the body with raw bytes (each in `0..255`) and clears `body`. |
| `bodyByteLength()` | The body's length in bytes, whether it is text or binary. |
| `setHeader(name, value)` | Replaces the first entry named `name` in place (order kept, original spelling kept) or appends it. |
| `addHeader(name, value)` | Always appends, for a repeatable field such as `Set-Cookie`. |
| `getHeader` / `getAllHeaders` / `hasHeader` / `removeHeader` / `headerNames` | Case-insensitive reads and removal; names compare through ASCII lowercase. |
| `authority()` | `host:port` with the port only when the URL carried one; an IPv6 address is always bracketed (`[::1]`), because a `Host` field has to be. `nil` when the target carries no authority. |
| `setMethod(name)`, `body`, `bodyBytes`, `hasBinaryBody`, `version` | The method is a token (checked); `body` holds text, `bodyBytes` the raw bytes of a binary body, and `hasBinaryBody` says which one is current. The version defaults to `HTTP/1.1`. |

`Response(status, body)` takes a code in `100..599` and fills `reason` from the
table; `setStatus(code)` refreshes both. It carries the same header members,
`text()`/`bytes()`/`head()`/`setBodyBytes()`/`bodyByteLength()`, and
`isSuccess`/`isRedirect`/`isClientError`/`isServerError`.

`parseRequest`/`parseResponse` raise on a malformed message; `tryParseRequest`/
`tryParseResponse` return `{ok, value, error}` so a server can answer 400
instead of aborting. A message is split at the first blank line -- CRLF and a
bare LF both end a line -- and the body is kept byte for byte.
`tryParseRequestBytes`/`tryParseResponseBytes` take the head and body as one
byte array, which is what the server and the client use: a body that is valid
UTF-8 fills `body` and clears `hasBinaryBody`, while any other fills
`bodyBytes` and sets it. A header block that is not valid UTF-8 is an error,
never a decoded guess. A parsed request
takes `host`/`port` from the `Host` field when the target has no authority, and
a `Host` field whose shape is not an authority (a space, or more than one colon
without being IPv6) is an error.

A `Transfer-Encoding` whose final coding is `chunked` is decoded while the
message is parsed: the chunk sizes (hexadecimal byte counts, with an
`;extension` ignored), the chunk data and the trailers are consumed, the trailer
fields become ordinary fields, `Trailer` and any `Content-Length` are dropped,
and the `Transfer-Encoding` keeps only the codings in front of `chunked` (a
`gzip, chunked` body is de-chunked and still gzip-encoded). A malformed chunk
size, a truncated chunk, a missing CRLF or an invalid trailer is an error the
`try` forms return. The decoded body is counted in **bytes** by `text()`, so a
multibyte payload re-frames with the right `Content-Length`.

| Function | Description |
| --- | --- |
| `statusText(code)` | The registered reason phrase, or `""` for a code the table does not know. |
| `isSuccess`, `isRedirect`, `isClientError`, `isServerError` | The class of a code by its hundred. |
| `std.http.status.isValid` / `isInformational` | The full range and the 1xx class. |
| `std.http.headers.get` / `set` / `add` / `remove` / `parseLines` / `text` | The header-list layer the two classes are built on, usable on its own. |
| `std.http.target.classify(text)` | `{ok, scheme, host, port, target, error}`, the classification the builder and the parser share. |

```oskl
import std.http.*;

let r = Request("GET", "https://api.example.com/v1/items?limit=2");
r.setHeader("Accept", "application/json");
print(repr(r.text()));
// "GET /v1/items?limit=2 HTTP/1.1\r\nHost: api.example.com\r\nAccept: application/json\r\n\r\n"

let back = parseRequest(r.text());
print(back.host, back.target, back.getHeader("accept")); // api.example.com /v1/items?limit=2 application/json

let res = Response(404, "not here");
res.setHeader("Content-Type", "text/plain");
print(res.isClientError(), res.reason);                  // true Not Found
```

A message that arrived without `Content-Length` gains one when it is written
back with a body, because `text()` frames the body it carries; `parseRequest`
alone never adds a field of its own (the trailers a chunked peer sent are fields
of the message and are kept). Multipart and cookies are not part of this module
(BACKLOG §6 item 40).

### 12.31 HTTP client and server

`std.http.client` is the **transport** half: it moves the messages above over a
TCP connection. It is a separate module on purpose -- importing `std.http`
never opens a socket, so building or parsing a message still works on the VM,
under `oskel build` and on WebAssembly. Its counterpart, `std.http.server`, is
the **serving** half described below.

```oskl
import std.http.client as client;

let response = client.get("127.0.0.1", 8080, "/items?limit=2");
if (response.isSuccess()) {
  print(response.getHeader("Content-Type"), response.body);
}
```

The module is IPv4 TCP over `std.internal.net`, so it is a **hosted** module:
`--mode hosted` on Linux, macOS and Windows. Importing it loads the socket
binding, and the compiler records that as a host requirement, so a freestanding
or WebAssembly destination refuses the build by module name (exit 65, no
binary) instead of failing on an unresolved libc symbol.

| Function | Description |
| --- | --- |
| `open(host, port)` | Connect, as `{fd, error}`. A refused connection is a value, not a panic, and the descriptor is already released on failure. |
| `openTimeout(host, port, timeoutMs)` | `open` with a receive timeout on the new connection. |
| `setTimeout(fd, timeoutMs)` | Set (or clear, with 0) the receive timeout of an open connection. |
| `sendRequest(fd, request)` | Write the whole wire form; returns the byte count. A peer that closes early is a panic. |
| `receive(fd, limit)` | Read the reply until the peer closes, at most `limit` bytes, decoded as UTF-8. More than `limit` is a panic, never a truncated body. |
| `readResponse(fd, limit)` | Read one framed reply and parse it, as `{ok, value, error, rest, keepAlive}`. |
| `readResponseFrom(fd, limit, pending, noBody)` | The same starting from `pending` and with the body skipped for a `HEAD` reply. |
| `readResponseNoBody(fd, limit)` | `readResponseFrom(..., [], true)`. |
| `requestOn(fd, request, limit)` | Send and read one reply on an open connection, leaving it open. |
| `close(fd)` | Half-close and release the descriptor. |
| `request(host, port, request)` | The whole exchange: connect, send, read, parse, close. `Host` is filled in from the destination when the request carries no authority, and `Connection: close` unless the caller chose a value. |
| `requestLimited(host, port, request, limit)` | The same with an explicit cap; `DEFAULT_LIMIT` is 8 MiB. |
| `get(host, port, path)` | `request` with `GET path`. |

A reply is framed by `Content-Length` or by `Transfer-Encoding: chunked`; only
a reply with neither is read until the peer closes, which is also the only
case that ends the connection. A chunked body is decoded by the message parser
before the `Response` is returned (see §12.30), so `body` is the payload and
the trailers are ordinary fields. `readResponseFrom` returns the bytes after
the body in `rest` and whether the connection stays open, so `open` +
`sendRequest` + `readResponse` can be repeated on one socket with
`Connection: keep-alive`; `readResponse` is the one-reply convenience and
discards `rest`, so a caller reading several replies threads the previous
`rest` into `readResponseFrom`. A `HEAD` reply is read with
`readResponseNoBody`.
`host` is a name or a dotted quad: `std.internal.net.resolveIPv4` asks the host
resolver, and a name that does not resolve is the value
`{fd: -1, error: "std.http.client.open: cannot resolve ..."}`. A read that
exceeds the timeout is `std.http.client.receive: timed out`.

#### HTTPS and TLS

`std.http.tls` is the HTTPS layer over `std.http.client`, through
`std.internal.tls`, the bridge that ships as `lib/oskel/tls/liboskel_tls`
(Windows: `oskel_tls.dll`). OpenSSL is part of the Oskel distribution, like
SDL3 and the Skia shim: a user never installs OpenSSL, passes `--link-lib ssl`
or sets a library path. The bridge links OpenSSL (statically in a release
build), and the development engine loads the bundle lazily only when a program
asks for one of its symbols. It is a separate module on purpose: importing
`std.http.client` alone never loads OpenSSL, so plain HTTP keeps no TLS
dependency.

```oskl
import std.http.tls as tls;

let response = tls.get("example.com", 443, "/");
let local = tls.getWithCa("localhost", 8443, "/", "/path/to/cert.pem");
```

| Function | Description |
| --- | --- |
| `open(host, port)` | Connect and verify the certificate chain and the host name against the system trust store, as `{fd, tls, error}`. |
| `openWithCa(host, port, caFile)` | The same, trusting only the PEM file `caFile` (a private CA, a test certificate). |
| `openInsecure(host, port)` | The same without chain or host-name verification. For a test server only. |
| `openTimeout(host, port, timeoutMs)` | `open` with a receive timeout on the socket; a handshake or read that expires is a failure value or `std.http.client.receive: timed out`. |
| `openTimeoutWithCa(host, port, timeoutMs, caFile)` | `openTimeout` trusting only one PEM file. |
| `request(host, port, request)` / `requestLimited(...)` | The whole TLS exchange, with the same `Host` and `Connection: close` defaults as `client.request`. |
| `requestWithCa(host, port, request, caFile)` | `request` trusting only one PEM file. |
| `get(host, port, path)` / `getWithCa(...)` | `request` with `GET path`. |
| `close(connection)` | Release the TLS session and the descriptor. |

A TLS connection is the map `{fd, tls, write, read, closeFn}` that `open`
answers. The plain building blocks accept either that map or a descriptor:
`client.sendRequest`, `client.readResponse`, `client.readResponseFrom`,
`client.receive`, `client.requestOn`, `client.setTimeout` and `tls.close` all
dispatch on it, so a keep-alive TLS connection uses the same code as a plain
one. `tls.close` releases the TLS session before the descriptor. A
certificate failure is an `open` error value, not a panic, and it names the
OpenSSL reason (`certificate verify failed`, `Hostname mismatch`); a program
that wants to inspect it uses the returned `error` instead of `tls.request`,
which panics on a connection failure like `client.request` does.

The bridge records a host requirement in the compiler on the first use of an
`oskel_tls_*` symbol: a freestanding or WebAssembly destination refuses
`std.internal.tls` by name with exit 65, and a `.oskc` written by `oskelc -c`
carries the same requirement. A hosted image
links the bridge by absolute path and records `lib/oskel/tls` as an rpath, so
`oskel build --mode hosted` produces a self-contained image with no
`--link-lib`; on Windows the bridge and the OpenSSL DLLs are copied beside it.
`tests/tls/http_tls.oskl` exercises the handshake, the chain, the host name and
a full `GET` against a real `openssl s_server` on the VM and the hosted image.
The serving half has its own TLS module: `std.http.server.tls` wraps each
accepted connection in the same bridge, so a handler is written once and the
transport is chosen at the listener.

The building blocks exist because `request` and `get` block until the peer
answers: a single-threaded program that plays both ends of a loopback connection
uses `open`/`sendRequest`/`readResponse` directly and interleaves the server
side, which is what `tests/132_http_client.oskl` does. The composed path is
covered by `tests/133_http_client_roundtrip.oskl`, with the server in a
`std.thread` worker.

#### HTTP server

`std.http.server` is the **serving** half: it accepts a TCP connection, reads a
request, calls a handler and writes the response back. It is a separate module
for the same reason as the client, and it is hosted-only (Linux, macOS and
Windows).

```oskl
import std.http.*;
import std.http.server as server;

fn handle(req: Request): Response {
  return Response(200, "hello " + req.target);
}

let listener = server.listen("127.0.0.1", 8080, server.DEFAULT_BACKLOG);
server.serve(listener.fd, handle, server.DEFAULT_LIMIT);
```

| Function | Description |
| --- | --- |
| `listen(host, port, backlog)` | Bind and listen, as `{ok, fd, port, error}`; port 0 asks for an ephemeral one. |
| `accept(listener)` | One pending connection, as `{ok, fd, error}`. |
| `readRequest(fd, limit)` | One request with no timeout, as `{ok, value, status, error, keepAlive, rest}`; `status` is the code to answer when `ok` is false, or nil when the peer closed. |
| `readRequestFrom(conn)` | One request from a connection, keeping the bytes after the body buffered. |
| `sendResponse(fd, response)` | The wire form, with `Connection: close` and a `Content-Length`, then the caller closes. |
| `handleConnection(fd, handler, limit)` | Serve requests on `fd` until the peer closes; `{ok, served, request, response, error}`. |
| `handleConnectionTimeout(fd, handler, limit, timeoutMs)` | The same with a receive timeout; a partial request gets a `408`. |
| `serveOnce` / `serveN` / `serve` | The accept loop; `serveN` takes a count (0 is forever) and `serve` is `serveN(..., 0, ...)`. |
| `serveNTimeout` / `serveTimeout` | The same with a per-connection receive timeout. |
| `close(fd)` | Close a listener, a descriptor or a connection map. |

The handler is `fn(request: Request): Response`. A handler that raises or
answers something else is a `500`, a malformed request a `400`, a timeout a
`408`, an oversized head `431`, an oversized body `413` and an unsupported
transfer coding `501`; none of them aborts the process. A request body is
framed by `Content-Length` or by `Transfer-Encoding: chunked`, an
`Expect: 100-continue` is answered before the body is read, and `HEAD` gets
the headers with no body.

A connection serves requests until the peer closes, the receive timeout
expires, a request asks for `Connection: close`, or `DEFAULT_MAX_REQUESTS`
(100) have been answered; a pipelined request that arrived with the previous
one stays in the connection buffer and is read next. The server is
deliberately small: blocking, one request at a time, and plaintext. The client
side has HTTPS in `std.http.tls`; the server side has
`std.http.server.tls`, described next. A body is
read as bytes, so a binary payload round-trips through `bodyBytes`; a body that
is valid UTF-8 also fills `body`. Concurrency is composed from outside, by
running `serveN` in a `std.thread` worker. `DEFAULT_LIMIT` is 8 MiB and
`DEFAULT_BACKLOG` is 64. Importing the module loads `std.internal.net`, so a
freestanding or WebAssembly destination refuses the build by module name.
`tests/170_std_http_server.oskl` is the loopback fixture (VM and hosted AOT),
including pipelined keep-alive requests, the request timeout and a binary body
echoed in both directions.

#### HTTP server over TLS

`std.http.server.tls` is the serving twin of `std.http.tls`: the same listener,
request loop, keep-alive, timeouts, chunked bodies and binary bodies, with each
accepted descriptor wrapped in an OpenSSL session. The plaintext module stays
free of OpenSSL; importing the TLS module is what records the host requirement.

```oskl
import std.http.*;
import std.http.server as server;
import std.http.server.tls as tls;

fn handle(req: Request): Response {
  return Response(200, "hello over TLS");
}

let listener = tls.listen("127.0.0.1", 8443, server.DEFAULT_BACKLOG,
  "/path/to/cert.pem", "/path/to/key.pem");
tls.serve(listener, handle, server.DEFAULT_LIMIT);
```

A listener is the map `{ok, fd, port, certificate, privateKey, error}`;
`accept` performs the handshake and answers `{ok, fd, connection, error}`. The
connection is the `{fd, tls, read, write, closeFn}` map the plaintext server
already understands, so `handleConnection`, `handleConnectionTimeout` and every
`serve*` form work unchanged. A failed handshake closes the descriptor and is
an error value, never a panic.

| Function | Description |
| --- | --- |
| `listen(host, port, backlog, certificate, privateKey)` | Bind and listen with the PEM certificate and key each accepted connection uses. |
| `accept(listener)` | Accept and handshake one connection, as `{ok, fd, connection, error}`. |
| `handleConnection(connection, handler, limit)` / `handleConnectionTimeout(connection, handler, limit, timeoutMs)` | The per-connection loop over a TLS connection. |
| `serveOnce(listener, handler, limit)` | Accept, handshake and serve one connection. |
| `serveN(listener, handler, count, limit)` / `serveNTimeout(listener, handler, count, limit, timeoutMs)` | The sequential accept loop. |
| `serve(listener, handler, limit)` / `serveTimeout(listener, handler, limit, timeoutMs)` | Serve until the listener closes. |
| `close(listenerOrConnection)` | Release the TLS session and the descriptor, idempotently. |

TLS is hosted-only. A freestanding or WebAssembly destination refuses the
`oskel_tls_*` symbols by name, with exit 65 and no binary.
`tests/tls/http_tls_server.oskl` sends two requests over one TLS connection
against a generated certificate on the VM and the hosted image; the harness is
`tests/run_tls_server_case.py` (`oskel.build_hosted_http_tls_server`).

### 12.32 Regular expressions

`import std.regex;` is a pure-Oskel backtracking engine. A compiled pattern is
an ordinary map, so the module adds no runtime type, opcode or builtin and the
VM, `oskel build` and WebAssembly agree.

```oskl
import std.regex.*;

print(test("^\\w+$", "oskel"));            // true
let m = find("(?<word>\\w+)-(\\d+)", "id-42");
print(m.text, m.named.word.text, m.groups[1].text); // id-42 id 42
print(replaceAll("\\s+", "a  b\tc", " ")); // a b c
print(split(",+", "a,,b,"));               // ["a", "b", ""]
```

The syntax is the portable core of the common dialects:

| Form | Meaning |
| --- | --- |
| `a` `é` `\.` `\\` `\n` `\t` `\xHH` `\uHHHH` | A literal code point, including the usual escapes. |
| `.` | Any code point except `\n` and `\r`; the `s` flag includes them. |
| `[abc]` `[^abc]` `[a-z]` `[\d_]` | A character class; `]` is literal first and `-` is literal at an edge. |
| `\d` `\D` `\w` `\W` `\s` `\S` | ASCII digit, word and whitespace categories, or their complements. |
| `^` `$` `\A` `\z` `\Z` | Text anchors; `^` and `$` become line anchors with the `m` flag. |
| `\b` `\B` | A word boundary, or its complement, over the ASCII word set. |
| `(abc)` `(?:abc)` `(?<name>abc)` `(?P<name>abc)` | Capturing, non-capturing and named groups. |
| `\1` `\k<name>` | A backreference to an earlier capturing group. |
| Alternation | A vertical bar separates alternative branches. |
| `*` `+` `?` `{n}` `{n,}` `{n,m}` | Quantifiers, greedy by default; a trailing `?` makes one lazy. |

Lookaround (`(?=...)`, `(?!...)`, `(?<=...)`, `(?<!...)`) and inline flag
groups (`(?i)`) are not implemented. Flags are the second argument of
`compileWith`/`tryCompileWith`: `i` folds case with the Unicode simple mapping,
`m` makes `^`/`$` line anchors, and `s` lets `.` match a newline.

| Function | Description |
| --- | --- |
| `compile(pattern)` / `compileWith(pattern, flags)` | Compile once, or panic on a malformed pattern. |
| `tryCompile(pattern)` / `tryCompileWith(pattern, flags)` | The same as `{ok, value, error}`; `error` is the message string. |
| `isValid(pattern)` / `isValidWith(pattern, flags)` | Whether the pattern compiles. |
| `test(pattern, text)` | Whether the pattern occurs anywhere. |
| `find(pattern, text)` / `search(pattern, text)` | The first match anywhere, or `nil`. |
| `matches(pattern, text)` | The first match at the start; it need not cover the text. |
| `fullMatch(pattern, text)` | The match that covers all of the text, or `nil`. |
| `findAll(pattern, text)` | Every non-overlapping match, in order. |
| `replace(pattern, text, replacement)` | Replace the first match. |
| `replaceAll(pattern, text, replacement)` | Replace every non-overlapping match. |
| `split(pattern, text)` | Split at every match, keeping the empty edge segments. |
| `escape(text)` | Quote the metacharacters so the result matches `text` literally. |

Every operation accepts either a compiled regex or a pattern string, so a
compiled value can be reused. A match is a map:

```oskl
{
  text: "aaab", start: 2, end: 6,
  groups: [{text: "aaa", start: 2, end: 5}, {text: "b", start: 5, end: 6}],
  named: {},
}
```

`groups` has one entry per capturing group in opening-parenthesis order and
`named` maps a name to its entry; an unmatched group is `nil`. Group 0 is the
whole match and lives in `text`/`start`/`end`, not in `groups`.

A replacement expands `$0` (the whole match), `$1`..`$9`, `${name}` and `$$`
for a literal dollar. Oskel itself interpolates `${...}` in string literals, so
write `"\${name}"` when the replacement text must reach `std.regex` intact.

`std.regex` walks the text by code point: `.` consumes one code point, indices
count code points, and `\d`/`\w`/`\s` stay ASCII for consistency with the rest
of the string helpers. A zero-length match makes `findAll`, `replaceAll` and
`split` advance by one code point, so they always terminate.

### 12.33 TOML

`import std.toml;` reads and writes TOML, the format `oskel.toml` and
`oskel.lock` use. A document is the language's own model: a table is a `map`, a
table array is an array of maps and a scalar is a `string`, `int`, `double` or
`bool`.

| Function | Description |
| --- | --- |
| `parse(text)` | The document, or a runtime error `std.toml: line:column: reason`. |
| `tryParse(text)` | `{ok, value, error}` instead of raising. |
| `render(document)` | The canonical text, with sorted keys. |
| `get(document, path)` | The value at a path such as `["dependencies", "utils", "path"]`, or `nil`. |
| `setValue(text, path, value)` | The text with that key written, edited in place. |
| `removeKey(text, path)` | `{ok, text, error}`, the text without that key. |
| `TomlReader()` | Streaming reader: `feed(text)`, `hasNext()`, `next()`, `close()`; `next` answers `{name, table}` per section block. |

Supported: `[table]`, `[a.b]`, `[[array.of.tables]]`, bare and quoted keys,
dotted keys, basic strings with the `\b \t \n \f \r \" \\ \uXXXX \UXXXXXXXX`
escapes, literal strings, decimal/hex/octal/binary integers with `_`
separators, floats including `inf` and `nan`, booleans, arrays (multiline,
trailing comma, nested), inline tables, comments and CRLF. Multi-line strings
(`"""` and `'''`) are not supported, and a date or time is kept as the text it
was written as.

```oskl
import std.toml;

let manifest = "[package]\nname = \"demo\"\n\n[dependencies]\nutils = \"^1.2\"\n";
let doc = std.toml.parse(manifest);
print(doc.package.name);                                // demo
print(std.toml.get(doc, ["dependencies", "utils"]));     // ^1.2
print(std.toml.setValue(manifest, ["dependencies", "utils"], "^2.0"));
```

`setValue` and `removeKey` edit the **text**, never a re-rendered document, so
comments, blank lines, the indentation and the file's line endings survive an
edit. `render` is the other direction: it sorts keys, writes scalars before
sub-tables and separates blocks with a blank line, so `parse(render(doc))` is
`doc` and two runs produce the same text. An inline table and a sub-section are
the same table, so `render` writes the section form, and a table inside an array
becomes a table array.

The module is plain Oskel over the portable primitive surface, so it behaves
identically on the VM, under `oskel build` and on WebAssembly.

### 12.34 Statistics

`import std.stats;` is descriptive statistics over arrays of numbers. It adds
no runtime type, opcode or builtin: every entry point is plain Oskel over
indexing, `len`, `type`, `floor`, `sqrt`, `sorted` and `panic`, so the VM,
`oskel build` and WebAssembly agree by construction.

```oskl
import std.stats.*;

let xs = [2, 4, 4, 4, 5, 5, 7, 9];

print(mean(xs));        // 5
print(median([4, 1, 3, 2]));                    // 2.5
print(mode(["a", "b", "a"]));                   // a
print(stddev(xs));      // 2
print(percentile(xs, 75));                      // 5.5
print(histogram([0, 0, 1, 1], 2)[1].count);     // 2
print(correlation([1, 2, 3], [3, 5, 7]));       // 1
```

| Function | Description |
| --- | --- |
| `mean(xs)` | Arithmetic mean. |
| `median(xs)` | The middle value, or the average of the two middle values. |
| `mode(xs)` / `modes(xs)` | The most frequent value / every value tied for it, in first-seen order. |
| `variance(xs)` / `stddev(xs)` | **Population** variance and its square root (divide by `n`). |
| `varianceSample(xs)` / `stddevSample(xs)` | **Sample** variance and its square root (divide by `n - 1`); needs two values. |
| `span(xs)` | Largest minus smallest. The name is `span`, not `range`, because `range` is a language builtin. |
| `quantile(xs, q)` / `percentile(xs, p)` | The value at `q` in `0..1` / `p` in `0..100`, with linear interpolation between the closest ranks (NumPy's default, Excel's `PERCENTILE.INC`). |
| `quartiles(xs)` | `[q1, q2, q3]`; `q2` is the median. |
| `iqr(xs)` | Interquartile range: `q3 - q1`. |
| `frequency(xs)` | `[{value, count}]` distinct values and how often each occurs, in first-seen order. |
| `histogram(xs, bins)` | `bins` equal-width `{from, to, count}` buckets over `[min, max]`. |
| `covariance(xs, ys)` | Population covariance of two equal-length samples. |
| `correlation(xs, ys)` | Pearson coefficient in `-1..1`. |

Every numeric entry point validates its input and raises a runtime error naming
the function, so an empty sample (`stats.mean: the array is empty`) or a
non-number (`stats.mean: expected a number, got 'string'`) fails where the call
is, not later inside an operator. `frequency` is the one entry point that
accepts an empty array, because its answer is simply `[]`; `histogram` and
`varianceSample` still need values to be meaningful. `mode`, `modes` and
`frequency` compare structurally, so they work for any element type, not only
numbers.

Arithmetic is `double`, like Java's statistics libraries: a sample of `int`
values is accumulated as `double`, so an `int` above 2^53 loses precision.
Sorting entry points (`median`, `quantile`, `percentile`, `quartiles`) sort a
copy and never reorder the caller's array, and they are `O(n log n)`; a
`frequency` scan is the simple `O(n^2)` lookup, which is the right trade for the
sample sizes a pure-Oskel helper sees.

Each quantile call sorts its own copy, because a caller's array must never be
reordered. `quartiles` is the one that sorts once and answers three positions,
so a caller that needs more than one cut point should prefer it over three
`quantile` calls.

### 12.35 Randomness and sampling

`import std.rand;` is the higher-level randomness layer over the `random()` and
`seed()` builtins of §12.4. Everything here draws from the same generator, so a
program that calls `seed(n)` first reproduces its whole stream on the VM, under
`oskel build` and on WebAssembly.

The module is named `rand`, not `random`, on purpose: a qualified import also
binds the last path segment as a short alias, so a module named `random` would
shadow the `random()` builtin inside any program that imported it.

| Function | Description |
| --- | --- |
| `uniform(low, high)` | A `double` in `[low, high)`. Raises when `high <= low`. |
| `chance(p)` | `true` with probability `p`. `p <= 0` never draws, `p >= 1` always answers true. |
| `pick(xs)` | One element, uniformly. Raises on an empty array. |
| `pickOr(xs, fallback)` | One element, or `fallback` when `xs` is empty. |
| `shuffle(xs)` | A shuffled **copy** (Fisher-Yates); the input keeps its order. |
| `sample(xs, k)` | `k` distinct elements, without replacement, in random order. |
| `sampleWithReplacement(xs, k)` | `k` elements, repeats allowed. |
| `weighted(xs, weights)` | One element, chosen in proportion to `weights`. |
| `normal(mean, stddev)` | A normal draw (Box-Muller). `stddev` must be `>= 0`; `0` returns `mean` exactly. |
| `exponential(rate)` | An exponential draw with the given `rate` (mean `1 / rate`). `rate` must be `> 0`. |

```oskl
import std.rand.*;
import std.collections.*;

seed(1234);
let dice = pick([1, 2, 3, 4, 5, 6]);
let hand = sample(["A", "B", "C", "D"], 2);
let roll = uniform(1.0, 7.0);
let lucky = weighted(["common", "rare"], [0.9, 0.1]);
print(shuffle([1, 2, 3]));                 // a permutation of [1, 2, 3]
print(pickOr([], "none"));                 // none
print(chance(0.0), chance(1.0));           // false true
```

`shuffle` and `sample` never modify the caller's array, matching
`std.collections.sort` and `std.collections.reverse`: they build a copy and
return it. `sample(xs, k)` raises when `k` is negative or larger than the array,
and `sampleWithReplacement` raises when a positive `k` asks an empty array.
`weighted` requires one non-negative weight per value with at least one above
zero (`[0.0, 0.0]` raises).

`normal` and `exponential` are the only entry points that depend on `libm`
(`sqrt`, `log`, `cos`). Their exact bits follow the platform's `libm`, exactly as
the transcendental builtins do (§12.3), so a program that needs a bit-for-bit
repeatable value draws a `uniform` instead. Every other entry point uses only
integer arithmetic and the generator, so it agrees across engines by
construction.

Each entry point that can refuse names the function in its message
(`rand.pick: the array is empty`, `rand.normal: standard deviation must not be
negative`). The module is plain Oskel over the portable primitive surface, and
`tests/native_build_rand.oskl` keeps the VM, the native binary and the
WebAssembly module in agreement.

### 12.36 INI files

`import std.ini;` reads and writes INI, the configuration format desktop
applications and Windows tools write. A document is the language's own model: a
section is a `map` of key to `string`, the file is a `map` of section name to
that table, and the keys written before the first `[section]` header live under
`GLOBAL_SECTION`, the empty name `""`.

| Function | Description |
| --- | --- |
| `parse(text)` | The document, or a runtime error `std.ini: line:column: reason`. |
| `tryParse(text)` | `{ok, value, error}` instead of raising. |
| `render(document)` | The canonical text, with the sections and their keys sorted. |
| `get(document, section, key)` | The value, or `nil` when the section or the key is missing. |
| `getOr(document, section, key, fallback)` | The value, or `fallback`. |
| `getInt`/`getDouble`/`getBool(document, section, key)` | The value converted; a missing key or a value that does not convert is a runtime error naming the section and the key. |
| `getIntOr`/`getDoubleOr`/`getBoolOr(..., fallback)` | The conversion, or `fallback` when the key is missing or the text does not convert. |
| `setValue(text, section, key, value)` | The text with that key written, edited in place. |
| `removeKey(text, section, key)` | `{ok, text, error}`, the text without that key. |

Supported: `[section]` headers (a repeated header merges into its section),
`key = value` and `key: value`, `;` and `#` comments (a whole line, or a
trailing one after whitespace), unquoted values that run to the end of the line,
and quoted values with either `"` or `'` where a doubled quote is the quote
itself. A quoted value is literal: a backslash is not an escape, so
`path = "C:\new\table"` keeps both separators. A leading UTF-8 BOM is skipped,
because the editors that write these files add one. Multi-line values,
interpolation, nested sections and includes are not supported, and every value
is read back as the text it was written as -- the typed getters convert on
demand.

```oskl
import std.ini;

let text = "title = My App\n[database]\nhost = localhost\nport = 5432\n";
let doc = std.ini.parse(text);
print(std.ini.get(doc, "database", "host"));                  // localhost
print(std.ini.getInt(doc, "database", "port"));               // 5432
print(std.ini.getBoolOr(doc, "database", "enabled", false));  // false
```

`getBool` accepts `true`/`false`, `yes`/`no`, `on`/`off` and `1`/`0`, in any
case. A malformed document is a runtime error whose message is
`std.ini: line:column: reason`, and the column points just past the token that
failed: a bare `k` reports `1:2: expected '=' after the key`, because that is
where the `=` belongs.

`setValue` and `removeKey` edit the **text**, never a re-rendered document, so
comments, blank lines, the indentation, the trailing comment of the edited line
and the file's line endings survive an edit; a new key goes after the last
non-blank line of its section, and a section that is not there is appended.
`render` is the other direction: it writes the global section first, then the
named sections and their keys sorted, quotes a value only when the parser would
not read it back unchanged, and separates blocks with a blank line, so
`parse(render(doc))` is `doc` when every value is already a string.

The module is plain Oskel over the portable primitive surface, so it behaves
identically on the VM, under `oskel build` and on WebAssembly.

### 12.37 Glob patterns

`import std.glob;` matches a path against a shell pattern. A pattern is
compiled to an ordinary map, so the module adds no runtime type, opcode or
builtin and the VM, `oskel build` and WebAssembly agree. The matcher is a text
matcher, not a directory walker: it reads no file, so the same call answers the
same way everywhere.

| Function | Description |
| --- | --- |
| `compile(pattern)` | The compiled glob, or a runtime error `std.glob: reason`. |
| `tryCompile(pattern)` | `{ok, value, error}` instead of raising. |
| `isValid(pattern)` | Whether the pattern compiles. |
| `matches(pattern, path)` | Whether the whole path matches. |
| `filter(pattern, paths)` | The entries of `paths` that match, in their order. |
| `hasMatch(pattern, paths)` | Whether any entry matches, stopping at the first. |
| `isPattern(text)` | Whether `text` holds a metacharacter. |
| `escape(text)` | `text` quoted so the result matches it literally. |

`matches`, `filter` and `hasMatch` accept either a compiled glob or a pattern
string, so a loop that tests many paths compiles once.

| Form | Matches |
| --- | --- |
| `a` `é` `\*` `\\` | A literal character; a backslash quotes the next one. |
| `*` | Any run of characters inside one segment, never `/`. |
| `?` | Exactly one character inside one segment. |
| `[abc]` `[a-z]` `[!abc]` `[^abc]` | One character of a class; `]` is literal first and `-` is literal last. |
| `{a,b}` | One alternative, nestable, and an empty alternative is allowed. |
| `**` | As a whole segment: zero or more segments. |

A pattern and a path are split on `/` and matched segment by segment, so `*`
never crosses a separator and `**` is a whole segment: `src/**/*.oskl` matches
`src/main.oskl` as well as `src/net/http.oskl`, while `a**b` is the same
pattern as `a*b`. A trailing slash is significant (`a/` requires the path to
end with one) and a leading one makes the pattern absolute. `/` is the only
separator, so normalize a Windows path before matching it.

```oskl
import std.glob.*;

print(matches("*.{png,jpg}", "logo.png"));             // true
print(matches("src/**/*.oskl", "src/net/http.oskl")); // true
print(filter("*.md", ["README.md", "main.oskl"]));  // ["README.md"]
print(matches(escape("a[1].txt"), "a[1].txt"));       // true
```

`{a}` with no comma is literal text, as in a shell, and so is an escaped
metacharacter. `*` does match a leading dot, unlike a shell's hidden-file rule,
because the module has no directory listing to hide it from. A brace pattern
expands to one alternative per combination of its groups, and a pattern that
would exceed 256 alternatives is a runtime error rather than an allocation that
never ends.

A malformed pattern is a runtime error whose message is `std.glob: reason`: an
unterminated character class or brace, an unmatched `}`, a trailing backslash,
or more alternatives than the cap allows. `tryCompile` reports that text as a
value and `isValid` as a boolean instead.

The module is plain Oskel over strings, arrays and maps, so it behaves
identically on the VM, under `oskel build` and on WebAssembly.

### 12.38 SQL text

`import std.sql;` is the *text* half of SQL: it lexes a statement, splits a
script, quotes identifiers and literals, numbers placeholders and turns named
parameters into positional ones. It opens no database and imports no driver, so
it is portable; `std.database` (§12.39) is the driver layer, its
`std.database.sqlite` driver is the SQLite engine, and a program composes the
two.

| Function | Description |
| --- | --- |
| `tokenize(text)` / `tryTokenize(text)` | The tokens, or `{ok, value, error}`. A token is `{kind, text, value, start, end, line, column}`. |
| `isValid(text)` | Whether the text is lexically valid and every `?N` is in range. |
| `splitStatements(text)` | The statements of a script, split on `;` outside strings, identifiers and comments. |
| `quoteIdent(name)` | `"name"`, with an embedded `"` doubled. |
| `quoteQualified(parts)` | `["main", "people"]` becomes `"main"."people"`. |
| `quoteLiteral(text)` | `'text'`, with an embedded `'` doubled. |
| `quoteValue(value)` | `NULL`, `1`, `0`, `1.5`, `'text'` or `X'00ff'`. |
| `placeholder(index)` / `placeholders(count)` | `?1`, and `?1, ?2, ?3`. |
| `parameterCount(text)` | The highest index SQLite would assign. |
| `bindNamed(text, values)` / `tryBindNamed(text, values)` | `{sql, params}` with every parameter rewritten to `?N`. |
| `splitQualified(name)` / `quoteName(name)` | `["main", "people"]`; `"main"."people"`. |
| `table(name)` | A fluent builder: `table("t").select("a", "b").where("x").eq(1).build()` answers `{sql, params}`; the column methods (`select`, `groupBy`, `returning`) are variadic, and `whereExpr(sql)` starts a condition on an expression. |
| `case_(alias)` | A searched `CASE` column: `case_("g").when("age").lt(18).then("minor").build()`. |
| `select(options)` | `SELECT` from `{table, alias, join, with, columns, where, groupBy, having, orderBy, limit, offset, distinct}`. |
| `insert({table, row})` / `insertMany({table, columns, rows})` | `INSERT` for one row or many. |
| `insertSelect({table, columns?, query})` | `INSERT INTO t SELECT ...`; `nothing: true` appends `ON CONFLICT DO NOTHING`. |
| `upsert({table, row, conflict, update})` | `INSERT ... ON CONFLICT ... DO UPDATE`, reading `excluded."column"`. |
| `update({table, set, where})` / `deleteFrom({table, where})` | `UPDATE` and `DELETE`, with an optional `orderBy`/`limit`/`offset`. |
| `union({queries, all, orderBy, limit, offset})` | `UNION`/`UNION ALL` of two or more statements. |
| `with` / `returning` | A CTE list on any builder; a `RETURNING` clause on the writes. |
| `minify(text)` / `format(text)` | One line with comments dropped; a layout pass that keeps the tokens and the comments. |

```oskl
import std.sql;

let q = bindNamed("select * from people where id = :id", {":id": 7});
print(q.sql);     // select * from people where id = ?1
print(q.params);  // [7]

for statement in splitStatements("select 1; select 2;") {
  print(statement);
}
```

The dialect is SQLite's: `'it''s'` strings, `"a""b"` identifiers, the backtick
and bracket forms, `--` and `/* ... */` comments, and the `?`, `?NNN`, `:name`,
`@name` and `$name` parameters. The key of `values` is the placeholder as
written, sigil included, so `:id` and `@id` are different parameters; a repeated
name shares its slot. An anonymous `?` is rejected by `bindNamed` because it has
no key. A malformed statement is a runtime error `std.sql: line:column: reason`,
and a binding problem is `std.sql.bindNamed: reason`; the `try*` forms return
the same text as a value.

A statement is built from a fluent chain, and the code reads as the SQL it
writes:

```oskl
let q = table("people").select("id", "name")
  .where("active").eq(true)
  .where("age").ge(18)
  .orderDesc("name")
  .limit(10)
  .build();
// SELECT "id", "name" FROM "people" WHERE ("active" = ?1 AND "age" >= ?2)
//   ORDER BY "name" DESC LIMIT 10      → [true, 18]
```

`table()` starts the statement, a verb (`select`, `insert`, `insertFrom`,
`insertMany`, `upsert`, `update`, `delete`) chooses it, and the rest are clauses:
`where`/`and`/`or` with a terminal (`eq`, `ne`, `lt`, `le`, `gt`, `ge`, `like`,
`notLike`, `inList`, `notInList`, `inQuery`, `notInQuery`, `between`,
`isNull`, `notNull`, `eqColumn`, `neColumn`), `innerJoin`/`leftJoin`/
`rightJoin`/`fullJoin`/`crossJoin` with `on`, `alias`, `distinct`, `groupBy`,
`having`/`havingOr`/`havingRaw`, `groupBy`/`orderBy`/`orderAsc`/`orderDesc`
(a column name, a `{sql}` expression or a `case_()` column), `limit`, `offset`,
`with`, `returning`, `updateColumns` and `doNothing`; `union`/`unionAll` compose a statement with
another and answer a compound with `with`/`orderBy`/`limit`/`offset`. A select column may be a searched
`CASE` built by `case_(alias).when(column).lt(18).then(value).otherwise(other)`
(`whenRaw`/`whenExists`/`whenNotExists` for a branch without a column).
`build()` answers `{sql, params}`; a table is a prototype, so one `table()`
starts several statements. A value is always a `?N` parameter, so it never
reaches the SQL text.

The same statements are available as an options map, which is what the builder
produces and what a condition assembled from data uses:

```oskl
let q = select({table: "people", columns: ["id", "name"],
  where: {op: "and", parts: [
    {op: "eq", column: "active", value: true},
    {op: "ge", column: "age", value: 18}]},
  orderBy: [{column: "name"}, {column: "age", desc: true}], limit: 10});
```

`select` takes `table`, `columns`, `where`, `groupBy`, `having`, `orderBy`,
`limit`, `offset` and `distinct`; `insert({table, row})`,
`insertMany({table, columns, rows})`, `upsert({table, row, conflict, update})`,
`update({table, set, where})` and `deleteFrom({table, where})` cover the other
statements. A condition is a map with an `op` -- `eq`, `ne`, `lt`, `le`, `gt`,
`ge`, `in`, `notIn`, `between`, `like`, `notLike`, `isNull`, `isNotNull`,
`exists`, `notExists`, `and`, `or`, `not`, `column` or `raw` -- and its values
become `?N` parameters; `in`/`notIn` and `exists`/`notExists` take a `query`
(a `{sql, params}` map) instead of values, and its parameters are renumbered to
follow the ones already rendered.
`alias` names the main table, `join` takes `{table, kind, alias, on}` entries
(`inner`, `left`, `right`, `full` or `cross`), and `splitQualified`/`quoteName`
quote a dotted name part by part. `with` prefixes any statement with
`{name, query, columns}` CTE entries (`recursive: true` writes
`WITH RECURSIVE`) and `returning` appends a `RETURNING` clause to a write.
A select column may be a searched `CASE` (`{cases: [{when, then}], otherwise,
as}`), `union` composes two or more statements, and `update`/`deleteFrom` take
`orderBy`/`limit`/`offset` (which SQLite accepts only when built with
`SQLITE_ENABLE_UPDATE_DELETE_LIMIT`, and never together with `returning`).
`minify` drops the comments and puts the statement on one line; `format` lays
it out one clause per line, keeps the comments and leaves the keyword case
alone.

An embedded NUL is rejected by the tokenizer and by every quoting function,
because the driver receives the text as a NUL-terminated C string. A
`double`/`float` keeps a `.0`, so `quoteValue(1.0)` is a REAL literal and not an
INTEGER one.

The module is plain Oskel over strings, arrays and `std.bytes`, so it behaves
identically on the VM, under `oskel build` and on WebAssembly. See
[SQL text](sql.md) for the full reference.

### 12.39 Database API

`import std.database;` is the JDBC-style standard layer: a program talks to
`Connection`, `Statement` and `ResultSet`, and a separate **driver** module
registers itself for a URL scheme. `std.database.sqlite` (§12.27) and
`std.database.postgres` are the drivers; the core module is pure Oskel over
maps, arrays, closures, `pcall`, `error` and `std.url`, so it runs on the VM,
under `oskel build` and on WebAssembly. Only a driver may need a host: SQLite
links `sqlite3`, PostgreSQL links `libpq`, and a freestanding or WebAssembly
destination refuses a used driver symbol with exit 65.

```oskl
import std.database;
import std.database.sqlite;

fn main(): void {
  let conn = database.connect("sqlite::memory:");
  defer { conn.close(); }
  conn.exec("CREATE TABLE people (id INTEGER PRIMARY KEY, name TEXT NOT NULL)");
  conn.run("INSERT INTO people (name) VALUES (?)", "Ada");
  for row in conn.all("SELECT id, name FROM people") {
    print(row.id, row.name);
  }
}
```

The PostgreSQL driver uses the same API: `import std.database.postgres;` and
`database.connect("postgres://user:password@host/database")`. Its parameters
are `?` or `$1`, and its `DbError.sqlState` is the server's SQLSTATE.

| Name | Description |
| --- | --- |
| `connect(url, options...)` / `tryConnect` | Opens a connection; the scheme picks the driver. |
| `register(driver)` / `unregister(name)` / `drivers()` / `find(url)` | The registry; a driver module registers on import. |
| `parseUrl(text)` / `tryParseUrl(text)` / `redact(text)` | The URL components, or `{ok, value, error}`; `redact` hides the password. |
| `withConnection(url, body)` | Opens, runs `body(conn)`, closes in a `defer`. |
| `Connection.prepare(sql)` | A `Statement`; `tryPrepare` returns the structured result. |
| `conn.query` / `conn.all` / `conn.run` / `conn.exec` | A `ResultSet`, every row, `{changes, lastInsertId}`, or the changed-row count. |
| `conn.begin` / `commit` / `rollback` / `transaction(body)` | Transactions; `transaction` commits on success, rolls back and re-raises. |
| `conn.savepoint` / `rollbackTo` / `releaseSavepoint` | Nesting inside a transaction. |
| `conn.setAutocommit` / `autocommit` / `setIsolation` / `isolation` | Transaction controls. |
| `conn.meta()` | `driver`, redacted `url`, autocommit, isolation, in-transaction, closed and the driver's fields. |
| `Statement.bind(array)` / `set(index, value)` / `clearBindings()` / `reset()` | Parameters; the index is 0-based. |
| `Statement.step()` / `row()` / `query()` / `execute()` / `update()` | The cursor and the update path. |
| `Statement.addBatch` / `executeBatch` / `generatedKeys` | Batching and the generated key. |
| `Statement.meta()` | One `{index, name, type}` per column. |
| `ResultSet.next()` / `get(nameOrIndex)` / `row()` / `rows()` / `each(body)` | A forward-only, read-only cursor. |
| `ResultSet.columns()` / `meta()` / `lastError()` / `close()` | Column names, types, the last error and cleanup. |
| `DbError` | `message`, `code`, `sqlState`, `driver`, `operation`, `retryable`, `cause`, and `isConstraint`/`isUniqueViolation`/`isConnectionError`/`isRetryable`/`isUnsupported`. |

Every operation has a raising form and a `try*` form returning
`{ok, value, error}`; the raised value carries the message, and the code and
SQLSTATE stay on `lastError()` and on the `try*` result. A `{sql, params}` map
from `std.sql.bindNamed` (§12.38) can be passed straight to `query`, `all`,
`run` or `exec`.

`std.database.sqlite` maps SQLite's extended result codes onto the
ANSI/PostgreSQL SQLSTATE names (`23505` for a UNIQUE violation, `23503` for a
foreign key, `40001` for BUSY/LOCKED, and so on), so a program compares against
the names, not against engine numbers. The driver is hosted: a freestanding
image or a WebAssembly module refuses it with exit 65.

A driver implements `Driver` (`name`, `version`, `schemes`, `accepts`, `open`)
and a `Connection`/`Statement` pair over the primitives `_prepare`,
`_begin`/`_commit`/`_rollback`/`_close`/`_meta` and `_bindOne`,
`_clearBindings`, `_parameterCount`, `_columns`, `_meta`, `_step`, `_row`,
`_reset`, `_finalize`, `_changes`, `_lastInsertId` (and optionally `_value`).
Each primitive is total and returns `{ok, value, error}`; the base classes add
the raising form, the `try*` form, the error bookkeeping and the `ResultSet`
wrapper.

See [Database](database.md) for the full reference, the SQLite mapping and the
driver-writing guide.

---

### 12.40 Compression

`std.compress` reads and writes the DEFLATE formats: `inflate` is the raw
RFC 1951 payload, `zlibDecode`/`gzipDecode` add the RFC 1950 / RFC 1952
framing and verify the checksum, and `zlibEncode`/`gzipEncode` compress with
greedy LZ77 matches over the fixed Huffman tree, falling back to stored blocks
when that is smaller, so the output is never larger than the plain encoding.
`adler32` is the zlib checksum; the gzip CRC-32 is `std.hash.crc32`.

| Function | Description |
| --- | --- |
| `inflate(bytes)` | The raw DEFLATE payload (stored, fixed- and dynamic-Huffman blocks). |
| `zlibDecode(bytes)` / `gzipDecode(bytes)` | The payload, with the Adler-32 / CRC-32 and size trailers verified. |
| `zlibEncode(bytes)` / `gzipEncode(bytes)` | A valid stream of stored blocks. |
| `isZlib(bytes)` / `isGzip(bytes)` | Whether the data starts with that framing. |
| `adler32(bytes)` | The Adler-32 checksum. |

```oskl
import std.compress.*;

let text = std.bytes.fromString("hello");
let packed = gzipEncode(text);
print(std.bytes.toString(gzipDecode(packed))); // "hello"
```

`std.http.client` decodes a `Content-Encoding: gzip` (or `x-gzip`/`deflate`)
reply before it hands the `Response` back, chunked or not: the body is the
text, the field becomes `identity` and `Content-Length` is rewritten. A
compressed reply that also used `Transfer-Encoding: chunked` loses its
trailers, which the text path of `std.http.message` keeps for an uncompressed
one.

### 12.41 Zstandard

`std.zstd` reads and writes the Zstandard frame format (RFC 8878): `decode`
walks a frame, concatenated frames and skippable frames, verifies the XXH64
content checksum, expands raw and RLE blocks and decodes a compressed block
(Huffman literals with direct or FSE-compressed weights and 1 or 4 streams,
and FSE sequences with predefined, RLE, compressed or repeated tables, the
repeat offsets and the match execution); `checksum` is the XXH64 value and
`isZstd` recognises the magic. A corrupt block is a dedicated
`std.zstd.decode` message, never a guess.

`encode` writes a valid frame whose blocks are raw, run-length when a block is
one repeated byte, or **compressed through their literals**: the block carries
Huffman-coded literals and `Number_of_Sequences = 0`, so it is entropy-coded
without a match search. The tree travels as the direct weight description,
which names at most 129 symbols, so a block holding a byte above 128 stays raw
and the frame costs only its headers; an incompressible block is never stored
larger than its payload plus the framing. The encoder emits no LZ matches yet
(BACKLOG §6), so a repeated sentence shrinks to roughly three fifths rather
than the tenth `zstd -19` reaches.

| Function | Description |
| --- | --- |
| `decode(bytes)` | The payload of a frame, of concatenated frames, skipping skippable ones. |
| `encode(bytes)` | A valid frame: raw, RLE or Huffman-coded literal blocks, with the content checksum. |
| `checksum(bytes)` | The XXH64 checksum (seed 0). |
| `isZstd(bytes)` | Whether the data starts with the zstd magic. |

```oskl
import std.zstd.*;

let packed = encode(std.bytes.fromString("hello"));
print(std.bytes.toString(decode(packed))); // "hello"
```

### 12.42 ZIP archives

`std.zip` reads and writes ZIP archives (PKWARE APPNOTE 6.3). `entries` walks
the central directory and answers one map per entry (`name`, `data`, `method`,
`crc`, `compressedSize`, `size`); `extract`, `has` and `names` look one up;
`create` writes an archive from maps carrying `name` and `data`, with an
optional `method` (`0` stored, `8` deflated, the smaller of the two by
default). Stored and deflated entries are supported; an encrypted entry, a
ZIP64 archive and any other method are refused by name, and every entry's
CRC-32 and size are verified on the way out.

| Function | Description |
| --- | --- |
| `entries(bytes)` | One map per entry, with the uncompressed `data`. |
| `names(bytes)` | The entry names, in central-directory order. |
| `has(bytes, name)` | Whether the archive holds `name`. |
| `extract(bytes, name)` | The uncompressed contents of `name`. |
| `create(entries)` | A ZIP archive holding the given `name`/`data` maps. |

```oskl
import std.zip.*;
### 12.43 Tar archives

`std.tar` reads and writes tar archives: ustar, plus the PAX extended header
and the GNU long-name records a `tar` writes for a long or non-ASCII path.
`entries` walks the 512-byte headers and answers one map per entry (`name`,
`data`, `type`, `mode`, `mtime`, `linkname`, `size`); `names`, `has` and
`extract` look one up; `create` writes an archive from maps carrying `name`
and `data`, with an optional `type` (`"file"`, `"dir"`, `"symlink"`), `mode`,
`mtime` and `linkname`. Every header checksum is verified, a path that fits
ustar is split over its prefix field, and a longer one gets a PAX `path`
record.

| Function | Description |
| --- | --- |
| `entries(bytes)` | One map per entry, with the file contents. |
| `names(bytes)` | The entry names, in archive order. |
| `has(bytes, name)` | Whether the archive holds `name`. |
| `extract(bytes, name)` | The contents of the regular-file entry `name`. |
| `create(entries)` | A tar archive holding the given entry maps. |

```oskl
import std.tar.*;
import std.bytes.*;

let archive = create([{ name: "a.txt", data: fromString("hello") }]);
print(toString(extract(archive, "a.txt"))); // "hello"
```

### 12.44 Text encodings

`std.encoding` carries the encodings `std.bytes` does not: RFC 4648 base32,
Ascii85 (the btoa alphabet, with the `z` shortcut for four zero bytes) and
RFC 3492 punycode over one label. `base32Decode` accepts the text with or
without its `=` padding and in either case, `base85Decode` accepts the
`<~`/`~>` delimiters and ignores whitespace, and every decoder refuses a
character outside its alphabet by name.

| Function | Description |
| --- | --- |
| `base32Encode(bytes)` | RFC 4648 base32 text, with `=` padding. |
| `base32Decode(text)` | The bytes a base32 text stands for. |
| `base85Encode(bytes)` | Ascii85 text (`z` for four zero bytes). |
| `base85Decode(text)` | The bytes an Ascii85 text stands for. |
| `punycodeEncode(label)` | The RFC 3492 form of one label. |
| `punycodeDecode(text)` | The label a punycode text stands for. |

```oskl
import std.encoding.*;

print(punycodeEncode("ñandú")); // "and-6ma2c"
print(base32Encode([102]));      // "MY======"
```

### 12.45 XML

`std.xml` reads a document into a tree of maps -- `{ name, attrs, children,
text }` -- so no new type is involved. `parse` accepts the XML declaration,
comments, processing instructions, a `DOCTYPE` and `CDATA` sections, decodes
the five named entities and the numeric forms, and reports a failure with its
position (`std.xml: 1:7: mismatched closing tag 'a' for 'b'`); `tryParse`
answers the same failure as an `error` value. `child`, `children`, `findAll`,
`attr`, `text` and `allText` read the tree, `escape`/`unescape` handle the
entities on their own, and `toText` writes an element back (an empty element
becomes `<name/>`).

Character data is kept **per element**, so the interleaving of text and child
elements inside a mixed-content element is not preserved; a document written
back by `toText` keeps every element and its own text, not the exact byte
order of the original.

| Function | Description |
| --- | --- |
| `parse(text)` | The document's root element; raises on a malformed document. |
| `tryParse(text)` | `{ ok, value, error }`, with the failure as an `error` value. |
| `name(node)` | The element's name. |
| `attr(node, key)` | An attribute's value, or `nil`. |
| `children(node)` / `child(node, name)` | The child elements, or the first one called `name`. |
| `findAll(node, name)` | Every element called `name`, in document order. |
| `text(node)` / `allText(node)` | The element's own character data, or the whole subtree's. |
| `escape(text)` / `unescape(text)` | The five named entities and the numeric forms. |
| `toText(node)` | The element as XML text. |

```oskl
import std.xml.*;

let root = parse("<catalog><book id=\"b1\">Cien a&#241;os</book></catalog>");
print(attr(child(root, "book"), "id"));   // "b1"
print(allText(child(root, "book")));      // "Cien años"
```

## 13. Errors and diagnostics

Oskel distinguishes two kinds of errors:

- **Compile error**: detected by the lexer or the parser (for example, a missing `;` or a malformed literal).
- **Runtime error**: detected while the program runs (for example, an undefined variable, a division by zero or an out-of-range index).

Both are shown with the location and a code snippet:

```text
script.oskl:3:11: runtime error: division by zero
  |
3 | let x = 1 / 0;
  |           ^
```

Runtime errors also include a stack trace with the active functions. A deep
call chain (for example an accidental infinite recursion) builds thousands of
frames, so the trace prints the outermost ten and the innermost ten and elides
the middle with a `... N more ...` line; a short trace is printed in full.

A read of an undefined name suggests the path when the name exists as a member
of a visible global table. `import std.math;` binds the module as `std.math`
and, when free, as `math` (see §18), so a member read that drops both names is
caught with the fix spelled out:

```text
script.oskl:2:7: runtime error: undefined variable 'PI' (did you mean 'math.PI'?)
  |
2 | print(PI);
  |       ^
```

A third kind of diagnostic is non-fatal: a **warning**. A warning is reported
with the same snippet form but does not stop the program, which still compiles
and runs and keeps its exit code. The only warning today is the discarded result
of a `@MustUse` function (see §7.7).

```text
script.oskl:4:6: warning: the result of '@MustUse' function 'parse' is discarded; assign it to '_' to acknowledge
  |
4 | parse(text);
  |      ^
```

Process exit codes:

| Code | Meaning |
| --- | --- |
| `0` | Success. |
| `64` | Incorrect command-line usage. |
| `65` | Compile, type-check or lowering error. |
| `66` | The file could not be read. |
| `70` | Runtime error. |
| other | Code given to `exit(n)`. |

`oskel -c file.oskl` compiles the script without running it: the lexer, the parser, the compiler and import resolution all run, so syntax errors, type errors and a missing module are reported, but the VM never starts and no output is produced. Use it to validate a file in CI.

### 13.1 Recovering from an error: `pcall`

`pcall(fn, args...)` calls `fn` with the remaining arguments and turns a
runtime error into a value instead of aborting the program. It returns a map
`{ok, value, error}`:

- on success, `ok` is `true`, `value` is the return value and `error` is `nil`;
- on failure, `ok` is `false`, `value` is `nil` and `error` is an error value
  (see §13.2).

```oskel
let result = pcall(() => 1 / 0);
if (!result.ok) {
  print("failed: ${result.error}");            // failed: division by zero
  print(result.error.code);                    // 0
}

// Arguments are forwarded to the callee.
let sum = pcall((a, b) => a + b, 2, 3);
print(sum.value);                              // 5
```

Every runtime error is catchable, including `panic(...)`, an out-of-range
index, an undefined variable and an error raised deep in the call stack. A
host failure that is not a runtime error — an allocation the engine cannot
satisfy, such as `buffer(huge)` or an oversized `repeat` — is also turned into
an error value instead of aborting the process. After `pcall` returns, the
program keeps running and the engine stays consistent.

`pcall` is a function, not a keyword, so it compiles to an ordinary call: no
new syntax and no new bytecode. Passing a non-function as the first argument is
a caller bug, not a catchable error, and fails loudly.

`pcall` works the same way in a native binary (`oskel build`): the AOT runtime
reports a raised error by jumping back into the innermost active `pcall`, so the
program keeps control exactly as it does on the VM. A hosted image stores the
handler in a host thread-local key, so workers started with `std.thread` each
catch their own error rather than sharing one handler. The one difference is the
message: it is the bare text (`division by zero`), not the CLI's
`file:line:col: runtime error: ` decoration, which belongs to the process sink
that a caught error never reaches. A WebAssembly module gets the same shape
through its host: `oskel.fail` throws the error to the host's `pcall`
trampoline, which rebuilds the error value and returns control to the module.

### 13.2 Errors as values

An error is a first-class value with its own runtime type, not a map that
happens to have the right shape. `error(message, code?)` builds one and
`isError(value)` detects it:

```oskel
let failure = error("not found", 404);
print(type(failure));        // error
print(failure.message);      // not found
print(failure.code);         // 404
print("${failure}");         // not found
print(isError(failure));     // true
```

The message is the display form, so `print(err)` and `"${err}"` render the
text; `repr` shows the constructor form `error("not found", 404)`. Two errors
are equal when their message and code match.

`isError` is exact: a user map such as `{ok: false, error: "x"}` is never
mistaken for an error. This is why the type exists instead of reusing a map —
a helper that returns an error must be distinguishable from one that returns
data with the same field names.

`error(...)` builds a value; it does **not** raise. To abort the program use
`panic(...)`. To catch a raised error use `pcall` (§13.1). Because errors are
ordinary values, they can be stored, returned, compared and carried through
containers like any other value.

Error values behave identically on the development VM and under `oskel build`
(the AOT backend): `error`, `isError`, `type`, `.message`/`.code`, equality,
`print`/`repr` and interpolation all agree, which is what makes value-based
`try`/`catch` (§13.3) work in a native binary. A raised runtime error, in
contrast, has no representation in the freestanding AOT runtime (no unwinding),
so only `error` values are recoverable there.

### 13.3 Propagating and recovering: `try` and `catch`

`pcall` turns a raised error into a value, but it is awkward for the common
case where a function wants to hand a failure back to its caller. Two
operators cover that, and both work on error **values** (the result of
`error(...)` or of a function that returns one):

- **`try expr`** — if `expr` is an error value, the enclosing function returns
  it immediately; otherwise `expr` is yielded unchanged. It is Rust's `?`.
- **`expr catch default`** — if `expr` is an error value, the whole expression
  is `default`; otherwise it is `expr`. It is Zig's `catch`.

```oskel
fn parse(s) {
  if (len(s) == 0) { return error("empty input"); }
  return 42;
}

// `catch` recovers locally, with a default.
print(parse("") catch 0);     // 0
print(parse("x") catch 0);    // 42

// `try` propagates to the caller.
fn double(s) {
  let n = try parse(s);       // returns the error from `double` if parse fails
  return n * 2;
}
let r = double("");           // the error value, not a crash
print(isError(r));            // true
print(r.message);             // empty input
print(double("x"));           // 84
```

Precedence and associativity:

- `try` is a prefix operator, binding like `-`, `!` and `~`, so `try f().x`
  propagates the result of the member access.
- `catch` binds looser than `??` and is left-associative, so
  `a() catch b() catch c` recovers at the first failure, and `a + b catch 0`
  is `(a + b) catch 0`.

Both are pure sugar over `isError` plus a jump, so they add **no opcode**:
`try` lowers to `CALL $isError` + `JMP_IF_FALSE` + `RETURN`, and `catch` to
`CALL $isError` + `JMP_IF_FALSE` + `MOVE`.

Two rules mirror `return`:

- `try` needs a function to return from: it is a compile error outside a
  function.
- `try` is rejected inside a `defer` block, because the block is inlined at the
  scope exit and returning from it would re-enter the teardown.

A propagating `try` leaves the function like a `return`, so every `defer` in
the function runs (LIFO) before the caller sees the error.

`catch` only recovers error **values**. A raised runtime error (for example
`1 / 0` or `panic(...)`) is not a value and is not caught by `catch`; use
`pcall` (§13.1) to turn those into values.

---

## 14. REPL

Running `oskel` with no arguments starts the REPL. Features:

- Expressions are evaluated and shown with `repr`; `nil` is not printed.
- `_` holds the last evaluated value.
- The `...>` prompt means continuation; a blank line cancels the incomplete input.
- The trailing `;` of each entry may be omitted.
- Definitions persist until `:clear`.

The session is semantic, not just a bag of values. An entry sees the
definitions of the entries before it exactly as if they were one accumulating
program: a `let` stays immutable, a `var` keeps its type annotation, a
`struct` stays usable as a literal or an annotation, and an `import` is bound
once. Redefining a name in a later entry is allowed and replaces the old
binding. An entry that fails to compile leaves no trace: it commits nothing,
so an import it started can be imported again cleanly. `:clear` drops the
whole session state with the definitions. A file run directly (`oskel
file.oskl`) always starts from an empty session; `:load` instead runs the file
in the current session, so it sees the session's definitions and merges its
own into it.

Commands:

| Command | Description |
| --- | --- |
| `:help`, `:?` | Help. |
| `:quit`, `:q`, `:exit` | Quit. |
| `:clear` | Delete the user definitions. |
| `:load <file>` | Run a script in the current session. |
| `:vars` | List the user's global variables. |

Example:

```text
oskel> let x = 10
oskel> let double = n => n * 2
oskel> double(x)
20
oskel> _
20
oskel> :vars
  _: int
  double: function
  x: int
```

---

## 15. Command line

```text
oskel                      starts the REPL
oskel <file.oskl>          runs a script
oskel -e "<code>"          runs code from the command line
oskel -c <file.oskl>       compiles the script without running it
oskel build <file.oskl>    compiles the script to a native binary (AOT)
oskelc <file.oskl>         the same compiler without the interpreter
oskelc --list-tests <f>    lists the file's top-level @Test functions
```

| Option | Description |
| --- | --- |
| `-h`, `--help` | Help. |
| `-v`, `--version` | Version. |
| `-e`, `--eval <code>` | Code to run. The remaining arguments go to the script. |
| `-c`, `--check` | Compiles without running; reports syntax, type and import errors. |
| `--json` | With `--check`: prints one JSON object instead of the text report (see below). |
| `--list-tests` | Prints the top-level `@Test` function names, one per line. |
| `-o`, `--output <file>` | Output path for `build`/`oskelc`/`--list-tests` (default: the script's base name, or stdout for `--list-tests`). |
| `--target <name>` | Build target for `build`/`oskelc` (default: the host). |
| `--mode <name>` | Link mode for `build`/`oskelc` (default: `freestanding`). |
| `--no-source-positions` | Omits `FILE:LINE` from a runtime error so the binary reproduces the frozen freestanding image byte for byte. |
| `--source-table` | Keeps the source position through a PC side table (the default). |
| `--source-snippet` | Embeds the failing source line and caret under the position. The default omits the text to save image bytes. |
| `--inline-source-positions` | Stores the position before each instruction instead of using the side table (larger image). |
| `--link-lib <name>` | Library for the hosted link (repeatable), e.g. `SDL3`. |
| `-L`, `--library-path <dir>` | Where the hosted link finds `lib<name>.so` (repeatable). |
| `--link-object <file>` | Extra object or `ar` archive for the hosted link (repeatable). Requires `--mode hosted`; not with `--emit-object`. |
| `--linker <name>` | How a hosted build is closed: `host` (default, `$CC`) or `own` (the project's linker, x86-64 Linux, Windows and macOS). |
| `--emit-object` | Writes the hosted relocatable object instead of an executable (the input of `oskelld`). |
| `--emit-shared` | Closes that object into a shared library instead (`$CC -shared`, `-dynamiclib` or `cl /LD`). |
| `--emit-header <file>` | Writes the C header for the `export fn` entry points; needs `--emit-object` or `--emit-shared`. |
| `--static-ui` | Links the static UI bundle (SDL3 and the merged Skia shim) into the image instead of the shared runtime. |
| `--subsystem <name>` | The Windows image's subsystem, `windows` (no console) or `console` (hosted only). |
| `--deps-file <file>` | Writes every file the build read, one absolute path per line (`oskelp` uses it for its cache). |
| `--emit-docs` | With `-c`: embeds the documentation model in the image, so `--docs-json` reads it back without the source. |
| `--docs-json <file>` | Front-end query: writes the documentation model as JSON (source or a `.oskc` that carries it). |
| `--annotations-json <file>` | Front-end query: writes the annotations model as JSON (see §7.8). |
| `--dump-liveness <file>` | Debug query: the registers live at each instruction. |
| `--dump-register-plan <file>` | Debug query: the allocation those live sets give. |
| `--emit-ir <file>` | Debug query: the AOT IR (`--promote`, `--optimize`, `--slots`); nothing is emitted. |
| `--no-jit` | Disables the JIT (development engine only). |
| `--binary-stdio` | Leaves stdout and stderr untranslated on Windows, so a tool whose output is compared byte for byte (`bindgen`) emits LF. A no-op elsewhere. |
| `--` | End of options; the next argument is the file. |

`oskelld <object.o>... [-o <out>]` is the standalone linker: it consumes the
objects `--emit-object` writes (and System V/GNU `ar` archives) and closes them
into a dynamically linked x86-64 Linux ELF, a Windows PE32+ image or a signed
macOS Mach-O executable. An archive member is pulled
in only when it defines a still-undefined symbol. `oskelld -r <object.o>...`
combines the inputs into a new relocatable object instead, which can be linked
again. The linker loads `.text`, `.rodata`, `.data` and `.bss` (including the
`.text.*`/`.rodata.*`/`.data.*`/`.bss.*` variants a C compiler emits), resolves
section symbols and the common x86-64 relocations, and ignores `.eh_frame`,
TLS and the C++ runtime sections. On Windows the own linker consumes COFF
objects and emits a non-PIE PE32+ image with a generated `_start`; the
runtime's UCRT calls (`_write`, `_setmode`, `malloc`, `exit`, ...) become
imports from `ucrtbase.dll`, and the Windows API calls (`GetTickCount64`,
`ExitProcess`) from `kernel32.dll`. `--linker own` is opt-in and supports
`x86_64-linux-sysv`, `x86_64-windows-win64`, `x86_64-macos-sysv` and
`aarch64-macos-aapcs64` (the aliases `linux-x64`, `windows-x64`, `macos-x64` and
`macos-arm64` work too); `--linker host` keeps the `$CC` path. The linker core
is host-independent, so one host can emit all four hosted containers; only the
Linux hosted link reads the target libc's symbols to verify them.

### The check report as JSON

`oskel -c --json file.oskl` prints one object to stdout instead of the text
report, so a tool reads fields rather than prose:

```json
{"ok":false,"file":"bad.oskl","diagnostics":[
  {"file":"bad.oskl","line":3,"column":7,"severity":"error",
   "code":"semantic","message":"cannot assign 'string' to 'int' in 'x'"}]}
```

- `ok` is `false` when the file has a compile error; a warning never makes it
  false.
- `line` and `column` are 1-based and the column counts **UTF-8 bytes**, the
  unit the compiler reports. An editor that indexes UTF-16 code units has to
  convert it against the line's text.
- `severity` is `"error"` or `"warning"`. Warnings come first and the error
  last, the order the text report prints them in.
- `code` is the diagnostic's stable identifier: the message is prose and may be
  reworded, the code is what a tool selects on (a suppression list, a quick
  fix, a filter). The vocabulary is deliberately coarse and closed:

  | Errors | Meaning |
  | --- | --- |
  | `syntax` | The token stream does not match the grammar (the parser's default). |
  | `lex` | The source is not valid UTF-8 or holds a malformed literal. |
  | `semantic` | A rule the compiler checks, with no more specific family. |
  | `unknown-name` | A name, member, label or attribute does not resolve. |
  | `unknown-type` | A type name does not resolve. |
  | `arity` | A call or an override passes the wrong number of arguments. |
  | `not-assignable` | A value cannot be stored in the target it is assigned to. |
  | `duplicate-declaration` | A name is declared twice in one scope or type. |
  | `unsupported` | A construct the bytecode compiler does not lower yet. |
  | `constant` | A constant expression is required and the value is not one. |
  | `module` | An import or an export cannot be resolved. |
  | `internal` | An internal compiler error; a bug, not a program's fault. |

  | Warnings | Meaning |
  | --- | --- |
  | `unused-must-use` | The result of an `@MustUse` function is discarded. |
  | `deprecated` | A deprecated function is called. |
  | `no-such-field` | An assignment adds a field a class does not declare. |
  | `duplicate-case` | A `switch` repeats a case. |
  | `int-overflow` | An integer overflows while folding a constant expression. |

- The exit code is the same as the text mode: `0` when the file compiles, `65`
  when it does not, so a caller that only reads the status keeps working.
  `--json` without `--check` is a usage error (exit `64`).

Options must come before the file. Everything after the file is considered an argument of the script and is obtained with `args()`.

```sh
oskel program.oskl one two
```

```oskel
for argument in args() {
  print(argument);
}
```

### 15.1 Script arguments

`args()` returns the arguments that follow the script name, as an array of
strings, in order. It never includes the script name itself and never includes
the interpreter's own options: it is Lua's `arg` table, not C's `argv`.

```sh
oskel program.oskl one two three
```

```oskel
assertEq(args(), ["one", "two", "three"]);
```

With no arguments the result is an empty array, not `nil`. With `-e`, the
arguments after the code are the script arguments; `--` ends the options, so
`oskel -- -weird.oskl a` runs a file whose name starts with `-`.

A compiled image answers the same array on every native target. The Linux
`_start` reads the vector the kernel leaves on the stack and the Windows entry
point parses the command line with `__getmainargs`, so the platform's own
quoting rules apply (`"two words"` is one element); a hosted image takes the C
runtime's `main` arguments. Only a bare-metal boot has no command line, and
there `oskel build` rejects `args()` by name instead of compiling a program that
would always see an empty array.

`oskel build` runs the full AOT pipeline: lex, parse, compile to bytecode and lower
that bytecode to machine code, then wrap it in a static executable. The emitted
binary is freestanding — it carries its own runtime and calls the Linux kernel
directly, so it has no dynamic dependencies (`ldd` reports "not a dynamic
executable") and runs on any Linux x86-64 without Oskel installed. It embeds only
the runtime, never the compiler, so a compiled program cannot `eval`.

```sh
oskel build app.oskl -o app   # writes ./app
./app
```

`oskel build` has two **link modes**, chosen on the command line with `--mode`
(the mode is a deployment choice, never syntax in the source — the same program
compiles either way):

- `--mode freestanding` (the default on Linux and Windows) is the
  self-contained image described above: it carries its own runtime, speaks to
  the kernel directly and has no dynamic dependencies.
- `--mode hosted` links the compiled program against the host C library, so an
  `extern "C"` symbol resolves to the real C function at link time. This is the
  mode that makes FFI work, and the mode `oskelc` emits. It needs a C toolchain at build time and produces a binary
  that *does* depend on libc, so it is not freestanding. The emitter wraps the
  program in a relocatable object and the host C compiler (`$CC`; without it,
  the first available of `cc`, `clang`, `gcc` on POSIX and `clang-cl`, `cl`,
  `clang`, `gcc`, `cc` on Windows) links it against libc; the entry prelude
  reaches the system through libc
  (`write`/`exit`/`malloc`) and the program's entry is exported as the C `main`.
  When `$CC` is a wrapper (for example a batch file that calls `vcvarsall.bat`
  before `cl`), set `$OSKEL_CC_KIND=msvc` so the link builder uses the MSVC
  command line; `$OSKEL_CC_KIND=posix` forces the `cc` form. On Windows the
  link names the static CRT (`libcmt.lib`, `libucrt.lib`, `libvcruntime.lib`)
  and `kernel32.lib` explicitly, because the object is not produced by `cl`
  and carries no `.drectve` requesting them.

```sh
oskel build app.oskl                       # freestanding on Linux/Windows
oskel build app.oskl --mode freestanding   # the same on Linux/Windows
oskel build app.oskl --mode hosted         # links libc (FFI; PHASE 7f.4)
oskel build app.oskl -o app                # std.ui: hosted + bundled SDL3/Skia
oskel build app.oskl --mode hosted --link-lib SDL3 -o app   # custom SDL3
```

By default the source position comes from a PC → line/column side table, so the
program's own code has no per-instruction position stores; the fatal path
resolves the failing return address through the table before printing the
trace. Rows are delta-encoded (5 bytes normally, 6 for a column above 255, 8
for a PC gap above 65535) and exist once per line plus every jump target and
every instruction that can raise, so the table stays small without losing a
call site or moving the VM's exact error column. The trace itself
is reconstructed from the frame chain and a function-range table only when the
error escapes, so a normal call writes no trace record. `--inline-source-
positions` keeps the older stores and shadow stack instead (larger image);
`--source-table` remains accepted and names the default.

The default report is `oskel: FILE:LINE:COL: <message>` followed by the
`stack trace:`; it does not embed the source text. `--source-snippet` adds the
quoted failing line and its caret. `--no-source-positions` drops the position,
the trace and the snippet: the binary then reports `oskel: <message>` and emits
neither the table nor the inline stores, the path/source-text bytes, the
function ranges or the shadow-stack records. That is the switch that
reproduces the freestanding image byte for byte when the freestanding emitter
must stay frozen.

`--link-lib <name>` adds a library to the hosted link as `-l<name>`, which is
how an `extern "C"` symbol that lives in a third-party library resolves. It is
repeatable, it is only meaningful with `--mode hosted` (the freestanding image
has no linker), and the name is restricted to letters, digits, `_`, `+`, `-`
and `.` so it cannot smuggle a shell metacharacter into the `$CC` command. A
program that imports `std.ui` does not need it: the compiler records the
requirement and adds the bundled SDL3 and Skia shim itself. The development
engine does not use it either: it loads the bundled libraries and resolves the
symbol through `Platform::lookupSymbol`.

The backend targets `x86_64-linux-sysv`, `x86_64-windows-win64`,
`x86_64-macos-sysv`, `aarch64-macos-aapcs64` and the bare-metal
`x86_64-freestanding-sysv`; the short aliases `linux-x64`, `windows-x64`,
`macos-x64`, `macos-arm64` and `baremetal-x64` (plus `wasm32` for WebAssembly)
name the same targets, so a command line can stay readable without losing the
canonical spelling. On any other target `oskel build` reports the unsupported
target instead of emitting bytes for an ABI it cannot produce. The hosted mode
is available on Linux, Windows and macOS on both of the Mac's architectures;
macOS has no freestanding image, so its default mode is `hosted` and an
explicit `--mode freestanding` is reported as unsupported. An unsupported
(target, mode) pair is reported, never emitted.

A compiled binary carries the standard-library builtins that need no libm:
`print`/`write`/`eprint`, `len`, `type`, `str`, `repr`, `bool`, `ord`, `chr`,
`assert`, `panic`, `isError`, the numeric conversions `int`/`float`/`double`
(including the string forms) and the exact math builtins `floor`, `ceil`,
`round` and `sqrt` (correctly rounded from SSE alone, so they match the hosted
engine bit for bit). The remaining math builtins (`pow`, `sin`, `cos`, `tan`,
`log`, `exp`) embed the musl routines ported in `native/mathlib.*`, emitted as
x86-64 through the same `CodeGen` path as `dtoa` and `parse_float`, so the
freestanding binary stays libc-free. glibc is not correctly rounded for these,
so the contract is "agrees to 1 ulp".

A compiled binary supports variadic functions (§7.1): a trailing `rest...`
parameter binds an ordinary array of the extras, built by the runtime's
`oskel_pack_rest`, so a program using them behaves the same on the VM and in the
static binary.

### `oskelc`: the host compiler

`oskelc` is the same compiler behind a shorter command line. It links the lexer,
the parser, the bytecode compiler and the AOT backend, and never the VM, the JIT
or the builtins, so the compiler you ship carries no interpreter
(`DEVELOPMENT.md` §2, toolchain boundary). Both entry points call the same
pipeline, so the flags, the defaults, the diagnostics and the exit codes are the
same; the emitted image is byte for byte identical.

```sh
oskelc app.oskl -o app                     # freestanding (default)
oskelc app.oskl --mode hosted -o app       # links libc (FFI)
oskelc app.oskl --target x86_64-windows-win64 -o app.exe
```

`oskel` keeps `oskel build` as a thin alias, so an existing command line keeps
working and the two cannot drift:

```sh
oskel build app.oskl -o app                # the same binary as `oskelc`
```

**Bytecode and packaging**:

```sh
oskelc <file.oskl> -c -o <file.oskc>   compiles to bytecode
oskelc <file.oskl> -pkg -o app.oskpkg  wraps the bytecode in a package
oskel app.oskpkg                       runs the package's entry chunk
oskelc <file.oskc> -o app              lowers the bytecode to a binary
```

`-c` and `-pkg` are implemented; the `.oskc` format is specified in §19.1 and
the `.oskpkg` layout in §19.

---

## 16. Known limitations

- Typing. A value still carries its type at run time, and `any` is the only
  dynamic type the signature rule allows; every named `fn` must spell its
  parameter and return types, and the rule is unconditional (`any` is the
  escape). There is no per-file marker and no switch to relax it: the
  `--strict-types`/`--loose-types` pair and the `// oskel: loose-types` line
  were removed once `std` and the corpus were clean (BACKLOG §6 item 43), so an
  imported module is compiled under the same rule as the file that imports it.
  The `oskel` executable compiles source to bytecode and
  runs it on the register-based VM; the AST is never executed. The compiler and
  the VM implement the whole language surface this reference documents (PHASE 6
  and its 6.5/6.6/6.7 additions).
- The JIT covers a scalar subset, and only in the development engine. `oskel` (a
  script run, `-e` and the REPL) compiles a proto over `nil`/`bool`/`int`/
  `float`/`double` to native x86-64: a loop body on its first call, a leaf after
  four (PHASE 8, slices 1-8: constant folding, strength reduction,
  compare-branch fusion, register allocation, float/double promotion and the
  tiering). Everything else keeps running on the interpreter, so results never
  change, and `oskel build` and the generated binary never contain the JIT.
  `oskel --no-jit` disables it.
- Classes are supported (see §4.7): a `class` declares a named shape with methods, desugared by the parser into a top-level constructor function (a map plus closures capturing an explicit `self`), so it needs no new opcode. A class may extend one parent with `extends` and use `super`/`super.method` (see §4.7.1); the hierarchy is compile-time metadata over the same map shape, so it also needs no new opcode. `interface`/`trait` declarations (see §4.7.2) are compile-time contracts checked by `implements`, with optional default method bodies but no runtime interface value. A `struct` (data only, no methods) is the method-less form (see §4.6). All are named map shapes checked at compile time.
- No `try`/`catch` *statement* and no catchable exceptions. Error handling is value-based: `nil` (not found), `pcall(fn, ...)` to turn a raised runtime error into a `{ok, value, error}` map (see §13.1), and the error-value operators `try expr` (propagate, Rust's `?`) and `expr catch default` (recover locally, Zig's `catch`, see §13.3). `panic()` is for unrecoverable errors. A raised runtime error is not a value and is not caught by `catch`; use `pcall` for that.
- Modules use Java-style `import` (see §18). `import` is only allowed at the top level of a module: nesting an import inside a function or block is a compile error. `require` (Lua-style) is dropped — `import` is the only module form. A module is loaded once, eagerly, when the program is compiled, and a cyclic import is a compile error rather than a crash.
- No default parameters. A trailing `rest...` parameter makes a function variadic (see §7.1). `switch` on literals and ranges is supported (see §6.10), `match` dispatches on types, ranges and destructured shapes (see §6.10.1), and so is the post-test loop `do { ... } while (cond);` (see §6.4).
- Optional types and nullability are implemented for declarations and expressions (PHASE 6.5). Type annotations (`let x: int = 5`), local inference, the nullable `T?` annotation, and the null-safe expressions `?.`, `??` and `!!` are checked at compile time. `struct` is implemented (see §4.6) and so is `native fn` (see §7.6), the typed declaration of a host-provided function.
- FFI with C is implemented for the development engine (PHASE 6.6). C functions are declared with `extern "C" { ... }` blocks or the single-line `extern fn ...;` form (implicit `"C"` ABI); both desugar to the same representation. The FFI type vocabulary is documented in §4.5: the compiler validates each signature, records it on the proto, and the engine resolves the symbol through `Platform::lookupSymbol` and binds it to a marshalling native. The call marshals its arguments and result across the host C ABI without a host FFI library for scalars and register structs; a class-MEMORY struct, a C variadic and a callback go through a small x86-64 descriptor/closure stub emitted by the engine. A `fn(P...): R` parameter is a callback: the development engine builds a closure stub that re-enters the VM (each `P` and `R` may be a scalar or a struct by value); it is available on x86-64 (System V on Linux and x86-64 macOS, Microsoft x64 on Windows), not on arm64. A trailing bare `...` declares a C variadic (`fn printf(fmt: cstring, ...): int`), which applies the C default argument promotions and goes through the descriptor stub on either x86-64 ABI (System V AMD64 or Microsoft x64); it is rejected at compile time on a non-x86-64 host.
- FFI in the AOT backend is hosted-only (PHASE 7f, slices 7f.1-7f.16 done). A scalar `extern "C"` call resolves in the **hosted** link mode (`oskel build --mode hosted`, Linux, Windows and macOS x86-64), where the program is linked against the host C library; the freestanding mode, which is the default on Linux and Windows, still reports the unresolved symbol and exits 65. This is the intended design, not a defect: FFI is **hosted-only** under `oskel build` (see §4.5), because a freestanding image has no host to resolve a symbol against. Pointers, `cstring` returns and structs by value — register-class on System V and by-reference on Win64 — are lowered on all three hosted x86-64 targets (7f.6, 7f.7); the Windows backend supports the same scalar, `cstring`, `ptr`, struct and C variadic classes, plus a callback (7f.15). A C variadic is lowered on all three hosted targets: System V continues the independent GPR/SSE counters, Win64 continues the argument positions (a floating value in a register position goes in both its SSE and integer register, and position four onward spills to the outgoing stack area past the shadow space). `native fn` declarations the backend has no stub for fail the build with a dedicated message. Callbacks are lowered on both x86-64 ABIs (7f.8, 7f.15, 7f.16): a scalar or struct parameter crosses through a generated stub in a shared 512-byte slot, and a struct return by value is rebuilt into the C return registers or the hidden `sret` buffer (7f.11); a struct parameter by value is rebuilt from the register file or the incoming stack area (7f.13). Win64 assigns parameters by position, reads a struct return's hidden pointer from `rcx`, and reserves 32 bytes of shadow space. A struct field may itself be a struct (PHASE 7f.18): the recursive layout is flattened to the C bytes and rebuilt into nested maps, for arguments, returns and callbacks alike.

- An undefined global is a **build** error under `oskel build` and a catchable
  **runtime** error in the VM. `pcall(() => missingName)` returns a failed map
  there (`undefined variable 'missingName'`), while the AOT lowerer refuses the
  program with `global 'missingName' is read but never assigned` and exit 65
  (BACKLOG §6.47). The stricter check is deliberate: it is what makes a
  misspelled builtin a build error rather than a run-time surprise.
- `std.thread` is complete on the hosted AOT backend (PHASE 15.2a-c and 15.3):
  real OS threads share the heap and global table, and `threadStart`/
  `threadJoin`/`threadIsAlive`/`threadCurrentId`/`threadSleep`/`threadYield`
  plus `mutexCreate`/`mutexLock`/`mutexUnlock` and `channelCreate`/
  `channelSend`/`channelReceive`/`channelClose` are seeded for a hosted image,
  each surface behind its own fixed handle table. `Atomic`, `Condition`,
  `RwLock` and `thread.scope` are plain Oskel over that surface. Freestanding
  and WASM reject the module with a dedicated message and exit 65. The VM
  numbers the three surfaces from one counter and the image from three tables,
  so a handle's value is not comparable across engines (BACKLOG §6).
- A function's text representation is the same on both engines: `<fn name>` for a named function, `<native fn name>` for a host binding (a builtin, a `native fn`, an `extern "C"` symbol or a bound collection method such as `<native fn array.map>`), and `<fn <anonymous>>` for a lambda. The AOT closure carries a `display` pointer to a static `AotString` with that exact text, so `print`, `repr`, `str` and string interpolation all agree byte for byte (BACKLOG §6.22, `tests/native_build_function_repr.oskl`).
- The first UI layer is `std/ui.oskl` (`docs/ui.md`): a declarative widget
  tree built on a shared `Component` base, deterministic layout, a
  `rect`/`text`/`focus`/`image`/`clip` display list, text wrapping, keyboard
  focus, pointer hit testing, a single-line `TextField`, a multi-line `Input`,
  a horizontal `Slider`, a selectable `List`, a vertical action `Menu` with
  collapsible inline submenus, a clipped `Scroll` with
  vertical and opt-in horizontal scrolling, disabled states for the interactive
  widgets and an `Image` widget, all
  plain Oskel over the portable primitive surface. `std.ui.layout` adds
  `FlexLayout` (rows and columns with typed `Direction`/`Justify`/`Align`/
  `AlignContent`, wrapping and per-child grow/shrink/basis), `GridLayout`
  (fixed columns with shared cell widths) and `StackLayout` (overlays with
  reverse-order hit testing), all over a shared `Layout` base. Skia renders it through
  `std/internal/skia_ui.oskl` (`docs/cxxbind.md`); `std.ui.window` presents it
  in an SDL3 window, runs the event loop, feeds SDL text input and the mouse
  wheel, redraws only the damaged rectangle, and recreates its frame target on
  resize. Animation remains post-1.0 work.
- Full pattern matching, generators or transactions. These are out of scope (see `DEVELOPMENT.md`). Generics are **not** on this list: a `fn` or `struct` may declare type parameters, erased at compile time (§4.6.1, `tests/92_generics.oskl`). `async fn`/`await` has the PHASE 11.2.3 state-machine splitter (real suspension for every construct that can contain an `await`), PHASE 11.2.4a top-level `await`, PHASE 11.2.4b deadlock/unhandled-rejection diagnostics, the PHASE 11.2.5 runtime `Future` tag (`spawn`/`yield`, pending futures) and PHASE 11.2.5b cancellation plus the cooperative `sleep`; promise chaining, async lambdas and the `joinAll`/`allFutures`/`race` combinators are implemented, while asynchronous I/O is not.
- Map literal and index keys are canonicalized to strings, while map method keys (`has`, `get`, `set`, `delete`) keep their type. Literals accept identifier, string, scalar (`int`, `float`, `double`, `true`, `false`, `nil`) and computed `[expr]` keys; a literal `1` and a literal `"1"` are the same entry, but `m.set(1, ...)` and `m.set("1", ...)` are distinct.
- A body of `if`, `while`, `for` or `for-in` may be a block or a single statement without braces; a brace-less body is wrapped in a block, so its bytecode and scoping match the brace form. A `switch` clause and a `match` arm follow the same rule (design decision D18).
- `for ... in` accepts the loop variable and the iterable with or without parentheses: `for x in xs` is canonical and `for (x in xs)` is the same statement (design decision D12).
- An expression-bodied `fn` (`fn f(n: int): int => n * 2`) needs no trailing `;`; keep it when the next line continues the expression with `(`, `[` or an operator (design decision D17).
- Slicing syntax `s[start:end:step]` works for strings and arrays, with an optional step (`s[::-1]` reverses); the methods `substr`/`slice` remain available.
- `upper` and `lower` apply the Unicode simple case mapping (see §9).
- Maximum call depth: 100000.
- Source nesting is bounded: deeply nested expressions and statements (nested parentheses, arrays, blocks, string interpolation, or a very long operator chain) are rejected at compile time with `expression nesting is too deep` instead of overflowing the stack. The limit is far above any nesting a real program reaches.
- Memory is managed with reference counting plus a cycle collector. Unreachable cycles (a function stored in the scope it closes over, an array that contains itself, **a bound method stored in its own receiver such as `a.f = a.push`**) are reclaimed. Destruction is deferred to an explicit work list, so a deeply nested structure — a container chain (`a = [a]` in a loop), a closure chain (each closure capturing the previous one) or any mix — is freed with a constant C++ stack depth instead of overflowing the stack.
- Sorting with custom comparators relies on the comparator defining a strict order.

---

## 17. Complete example

```oskel
// Counts words and shows the most frequent ones.

fn countWords(text) {
  let counts = {};
  for word in text.lower().split() {
    counts[word] = counts.get(word, 0) + 1;
  }
  return counts;
}

let text = "one two two three three three four four four four";
let counts = countWords(text);

let pairs = counts.entries();
pairs.sort((a, b) => a[1] > b[1]);

for pair in pairs {
  print("${pair[0]}: ${pair[1]}");
}
```

Output:

```text
four: 4
three: 3
two: 2
one: 1
```

## 18. Modules and `import`

Oskel imports are Java-style: the module is named by a **dotted path without quotes**, and `std.` is reserved for the standard library. Four forms exist.

```oskel
import std.math;                  // qualified: access is std.math.sqrt
import std.math.*;                // wildcard: access is sqrt
import std.math as m;             // alias: access is m.sqrt
import { sqrt, pow } from std.math; // selective: access is sqrt and pow
```

`import` is a declaration, not a function call, and it is only allowed at the **top level of a module**. Nesting an import inside a function or a block is a compile error.

### 18.1 The four forms

| Form | Meaning |
| --- | --- |
| `import a.b;` | Load `a/b.oskl`, bind it to the namespace `a.b`, and also bind the last segment `b` when that name is free. Access is `a.b.name` or `b.name`. If `b` is PascalCase the file is a **class module** (§18.6): both bindings are its single export, the class itself. |
| `import a.b.*;` | Load `a/b.oskl` and add all its public names to the current scope. Access is `name`. |
| `import a.b as c;` | Load `a/b.oskl` and bind it to `c`. Access is `c.name`. An explicit alias suppresses the short name. A class module binds its class under `c`. |
| `import { x, y } from a.b;` | Load `a/b.oskl` and bind only `x` and `y`. Access is `x` and `y`. |

The short name is the module's last path segment: `import std.math;` makes both
`std.math.sqrt(...)` and `math.sqrt(...)` valid. It is skipped when a
top-level declaration of the importing file owns the name, and a second import
that would bind the same short name to a different module is a compile error
(§18.3); use `as` to choose the name in that case.

A parent module imported after one of its children does not replace the
namespace table: the parent's public names are merged into the existing table,
so `import std.io.text;` then `import std.io;` keeps both `std.io.text` and
`std.io.splitLines`. The reverse order works too, because a child import reads
the parent table instead of creating a fresh namespace.

### 18.2 What a module exports

A module is a `.oskl` file. Its top-level declarations become the module's public names. A binding whose name starts with `_` is **private** and is not exported.

```oskel
// std/math.oskl
const PI = 3.141592653589793;

fn sqrt(x) {
  return x ** 0.5;
}

fn _helper() {   // private: not exported
  return 1;
}
```

`@Public` (§7.7.2) is the exception: a `_`-prefixed top-level name that carries
it is exported under its own name, so a module can keep the leading underscore
as a naming convention and still publish the binding.

A module's own top-level bindings are **local to the module frame**: importing a module never injects its internals into the importing program's globals. Only the names you import become visible.

The same holds for a module's own imports: the namespaces, aliases and wildcard names a module creates with `import` are private to that module. A module that imports `a.b` makes `a.b` visible to its own functions, but the importing program does not see `a.b` unless it imports it too. Likewise, a wildcard import inside a module never collides with a wildcard import in the importing program.

A module body runs **exactly once**, no matter how many times it is imported, and its exported table is shared by every import. The table holds the values the body left in it, so a qualified read of an exported `var` answers the value from load time, not the current one: a counter a module keeps updating has to be read through a function (`backend.examinedFrames()`, not `backend.framesExamined`).

A module's own imports are initialized **before** its body runs, in dependency order, so a diamond (`c` imports `a` and `b`, and `b` imports `a`) loads `a` once and `b` sees it. The initialization belongs to the chunk that performs the import, never to the imported module's own body: the compiler may load a module early to learn its exported names, and a body that declared its own imports could then be compiled into a chunk that runs after a sibling already read the table.

### 18.3 Conflict detection

Wildcard imports are safe because conflicts are caught at compile time. If two imports bind the same name, the compiler reports an error instead of silently letting one shadow the other:

```text
'sqrt' is ambiguous between std.math and std.stats; use 'std.math.sqrt' or 'std.stats.sqrt' to disambiguate
```

Conflict detection covers every pair of forms, not only two `.*` imports: a wildcard name that collides with an alias or with a namespace root is reported too, and so is an alias that collides with a namespace root. When both sides are unqualified names the error suggests the qualified form; otherwise it asks you to rename one of the imports.

The implicit short name takes part too: `import a.util;` and `import b.util;` both want `util`, so the second one is a compile error. Add `as` to one of the imports to choose a different short name; both full paths stay available.

An explicit binding of the same name wins over the convenience short name: a declaration, a struct, an alias, a wildcard name or a selective name suppresses it without an error, and the full path stays available. Only two implicit short names for different modules collide. This is what keeps `import std.datetime;` and `import std.datetime.*;` working when the module exports a member also called `datetime`.

A `struct` name is compile-time metadata, not a value binding, so it is not covered by the "a local binding wins" rule below: an explicit import that binds the same name is a conflict and is reported. Otherwise `Name { ... }` would stay a struct literal (that form always wins) and hide the import, so `Name.member` would fail only at run time. The implicit short name is the exception: a struct that owns it only suppresses the short binding, while the full path (`a.b.Name`) keeps working.

The declaration's fields travel with the name, so an imported struct is usable exactly like a local one: as an annotation (`let d: Date = ...`), as a literal (`Date { year: 2026, month: 12, day: 11 }`, validated against the other module's field list) and, for a generic struct, as an instantiation (`Box<int> { value: 1 }`). A selective import may name a struct even though it binds nothing, the same way it may name an interface or an annotation: `import { Date, now } from std.datetime;` binds `now` and makes `Date` a type.

Two cases are *not* conflicts:

- Importing the same module twice (the same binding, whatever the form).
- Two dotted imports with the same root (`import a.b;` then `import a.c;`): they are sibling modules of one package and share the namespace table. Their short names are `b` and `c`, so they do not collide either.

A name the importing module declares itself (`let`, `var` or `fn`) wins over an imported one, whatever the order of the declarations: an import never silently shadows a local binding. The two cases are distinct — a local binding is deliberate and wins; two imports colliding is a mistake and is reported.

### 18.4 Module resolution

A dotted path `a.b.c` maps to the file `a/b/c.oskl`, looked up in this order:

| Path | Resolves to |
| --- | --- |
| `std.*` | the standard library directory (`std/math.oskl`). `std.` is reserved: a user module under that prefix is a compile error. |
| anything else | the project directory (the directory of the file being compiled), then the installed packages (`$OSKEL_PACKAGES`, or `$HOME/.oskel/packages`). |

The standard library directory is found by looking in the working directory, then walking up from the running executable's directory (so `std/` is found whether `oskel` sits in the source tree, in `build/`, or in an install prefix), then `../share/oskel/std` next to the binary. `$OSKEL_STDLIB` overrides the search. `cmake --install` ships `std/` to `share/oskel/std`, so an installed `oskel` resolves `import std.math` from any working directory.

A path that resolves nowhere is a compile error: `module 'X' not found`.

Nested imports (a module that imports another module) resolve from the same project root. A module that imports itself, directly or through a chain (`a -> b -> a`), is a compile error: `cyclic import detected: a -> b -> a`.

### 18.5 Example

```oskel
import std.math;            // std.math.sqrt and math.sqrt
import { sqrt } from std.math;

print(std.math.sqrt(16));   // 4
print(math.sqrt(36));       // 6
print(sqrt(25));            // 5
```

The standard library ships `std.math` (§12.3), `std.mem` (§12.8.1),
`std.thread` (§12.8.2),
`std.json` (§12.9), `std.datetime` (§12.10), `std.path` (§12.11),
`std.collections` (§12.12), `std.strings` (§12.13), `std.io` (§12.14),
`std.fs` (§12.15), `std.stats` (§12.34) and `std.test` (§12.29). The text and
utility surface also ships `std.fmt` (template formatting), `std.yaml` (YAML
1.2 core-schema parse and render), `std.iter` (lazy iterators), `std.event`
(a publish/subscribe emitter), `std.template` (text templates with sections
and filters) and `std.time` (durations, ISO 8601 parsing and monotonic clocks);
each has a page under `docs/std`. `std.ffi`
(§12.8.4) is the
dynamic-FFI layer and is a development-engine module: a binary declares its C
symbols in an `extern "C"` block instead. `std.io` is split into class modules
(`std.io.StringReader`, `std.io.StringWriter`) and namespace modules
(`std.io.reader`, `std.io.writer`, `std.io.text`) behind the `std.io` facade;
`std.fs` is split the same way,
with `std.fs.File` as its class module and `std.fs.dir` as its directory
namespace. The four import forms above apply to the facades, and the class
modules add the direct form of §18.6.
`std.ui` (widgets) is split the same way: each widget is a class module under
`std.ui.widgets` (`std.ui.widgets.Component`, `std.ui.widgets.Button`, ...),
the contracts live in `std.ui.widgets.contracts` and the shared primitives and
tree traversal in `std.ui.widgets.internal`; `std.ui.layout` holds the layout
containers and their enums, and `std.ui` is the facade.
`std.ui.window` is the SDL3 window and event loop (`docs/ui.md`).

Modules under `std.internal/` are implementation details of a public module
(SDL3 and Skia, for example); import the public module instead:

```oskel
import std.ui as ui;                 // widgets
import std.ui.window as ui_window;   // SDL3 window and event loop
```

All of them are modules:

```oskel
import std.json;             // std.json.parse and json.parse, ...
import std.json.*;           // parse, stringify, ...
import std.json as json;     // json.parse, json.stringify, ...
import { parse, stringify } from std.json;
```

### 18.6 Class modules

A module whose last path segment starts with an uppercase letter is a **class
module**. It is one file with one public name, the same as the file name; every
other top-level name starts with `_`. The compiler enforces the shape:

```oskel
// std/io/StringReader.oskl
class StringReader {
  ...
}
```

Without an alias, `import std.io.StringReader;` binds the class itself, not the
module table: both the full path and the short name are the class, so
`StringReader(...)` and `std.io.StringReader(...)` construct one. `as` binds the
class under the alias:

```oskel
import std.io.StringReader;           // StringReader(...)
import std.io.StringReader as Reader; // Reader(...)
```

A wildcard or selective import already binds the single export, so it needs no
special case:

```oskel
import std.io.StringReader.*;                     // StringReader(...)
import { StringReader } from std.io.StringReader; // StringReader(...)
```

A lowercase last segment keeps the namespace semantics of §18.1: the import
binds the module table. This is why `import ns.deep.leaf;` still exposes
`ns.deep.leaf.leaf()`, and why `std.io.text` remains a namespace module.

The rule is opt-in through the file name. A PascalCase module that exports zero
or several public names, or a single public name that does not match the file
name, is a compile error:

```text
class module 'std.io.StringReader' must export exactly one public name 'StringReader'
```

A class module's module table is not part of its public surface: the class is the
only export. The module body still runs once, like any other module. A private
helper (`_helper`) stays reachable from the class methods but is never exported.
The collection classes in §12.12 (`std.collections.ArrayList`, `Stack`,
`Queue`, `Deque`, `Set`/`HashSet`/`LinkedHashSet`, `Bag`, `PriorityQueue`,
`LruCache`, `RingBuffer`, `LinkedList`, `HashMap`/`LinkedHashMap`,
`SortedSet`/`TreeSet`, `SortedMap`/`TreeMap`, `SortedBag`/`TreeBag`,
`MultiMap`, `Trie`, `UnionFind`, `BitSet`, `Graph`, `Digraph`) are class
modules too. The thread-safe pair lives in `std.collections.concurrent`.

### 18.7 `export fn`: an entry point for a C caller

`export fn` marks a function that is also an entry point of a **library build**,
callable from C:

```oskel
export fn add(a: int, b: int): int {
    return a + b;
}
```

It is an ordinary function in every other respect: Oskel code calls it like any
other function, a closure captures it, and the VM runs it unchanged. The
modifier adds an external symbol to the emitted object; it does not create a new
kind of callable, so it adds no opcode and no run-time cost.

Two things are checked at compile time, because a C caller cannot be told about
them later:

- **The signature must be C-representable.** A parameter is `int`, `double`,
  `bool`, `cstring` or `ptr`; a return value is one of those except `ptr` (a C
  caller would receive the arena handle, not the address it passed), or nothing.
  A `string`, an array, a map, a range, an error, a `Future`, a class or a struct
  is rejected: it needs a length, an ownership rule or a layout that this ABI
  does not define, so exporting it would be a promise the object cannot keep.
- **A variadic tail is rejected.** A C caller has no way to describe an Oskel
  `rest...` parameter.

`export fn` is only allowed at the **top level of a module**: the name has to be
a module-level global, which is what an object symbol table describes.

```oskel
export fn greet(name: string): int { ... }
// error: export fn 'greet': parameter 'name' has type 'string', which a C
// caller cannot pass; an export takes int, double, bool, cstring or ptr
```

`export` is a keyword, so it can no longer name a variable.

`oskel build --mode hosted --emit-object` turns the module into a **library**:
the object exports one C entry point per `export fn` plus `oskel_module_init`,
and defines no `main`. The program's state (the global table, the arena cursor
and its end) lives in a static block in `.data`, so it survives between calls;
`oskel_module_init` runs the module body once and every entry point calls it on
the first entry. A **freestanding** build still rejects an `export fn` with a
dedicated message and exit code 65: that image has no host and no linker, so it
has nowhere to put a C caller, and exporting the internal calling convention
would produce a symbol a C compiler calls wrongly. `docs/library.md` has the
layout, the state block and a complete caller.

A **WebAssembly** build exports each `export fn` under its own name with a
scalar wrapper: `int` and `bool` cross as `i32`, `double` as `f64`, and a
`void` return is no result. `cstring` and `ptr` are rejected there because a
JavaScript caller has no Oskel handle to receive; use a scalar code or a
string-building entry point instead. `_start` still runs the module body, so a
browser host calls the exports after it returns. `hosts/wasm/oskel_ui.mjs`
uses this for `oskelFrame`/`oskelEvent` in the browser UI path.

---

## 19. File extensions

Only `.oskl` (source), `.oskc` (bytecode) and the native binary exist today. The
rest of the table is the target naming, not something the compiler writes yet:
there is no package reader and no native-library loader.

| Extension | What it is | Java analog | Status |
|-----------|------------|-------------|--------|
| `.oskl` | Source code | `.java` | ✅ |
| `.oskc` | Bytecode | `.class` | ✅ |
| `.oskpkg` | Package (ZIP) | `.jar` | ✅ |
| `.osklib` | Native library | `.dll` / `.so` / `.dylib` | planned |
| `.oskdoc` | Documentation | `.javadoc` | planned |
| `myapp` | Native binary (Linux/macOS) | (GraalVM) `.exe` | ✅ |
| `myapp.exe` | Native binary (Windows) | (GraalVM) `.exe` | ✅ |

**`.oskpkg` format** (ZIP) — `oskelc -pkg app.oskl -o app.oskpkg` writes it, and
`oskel app.oskpkg` runs the entry chunk it carries:

```text
myapp.oskpkg
├── META-INF/MANIFEST.MF
├── bin/main.oskc
├── resources/icon.png       (copied from resources/ beside the source or the project root)
└── README.md                (copied from the same place)
```

Every entry is stored (ZIP method 0), so a package needs no decompressor and
two builds of the same source are byte-identical. The manifest names the entry
(`Entry: bin/main.oskc`) and the package (`Main-Class: <source stem>`). The
`lib/` half of the table above is still planned: there is no native-library
loader yet, so `oskelc -pkg` does not write a `.osklib` entry.

The `.oskc` bytecode layout is documented in §19.1. Its Level 1/Level 2
verification steps are still specified in `DEVELOPMENT.md` §8; the loader
implements Level 1 (structure, indices, jump targets) and the format is versioned
so a later level can be added without ambiguity.

### 19.1 The `.oskc` image

A `.oskc` file is a compiled program: the same `Bytecode` tree the compiler
builds in memory, written to disk. It is the input to two front ends — the VM
runs it, and the AOT backend lowers it — so it carries everything either needs
and nothing that belongs to a particular host.

```sh
oskelc -c app.oskl -o app.oskc     # compile source to an image
oskel app.oskc                     # run the image on the VM
oskelc app.oskc -o app             # lower the image to a native binary
oskel build app.oskc -o app        # the same, through the alias
```

**Header** (20 bytes, all integers little-endian, fixed width):

| Offset | Size | Field |
|--------|------|-------|
| 0 | 4 | Magic `OSKC` |
| 4 | 4 | Format version (`kOskcVersion`, currently 11) |
| 8 | 4 | Reserved flags, must be 0 |
| 12 | 4 | FFI capability bits the chunk needs (see below) |
| 16 | 4 | Requirement bits (see below) |

The version is checked on load: an unknown version is refused with exit 65
rather than misread. Adding an opcode, a constant kind or a field changes the
layout and therefore the version. Version 11 added the optional documentation
model after the chunk, 10 the two arena-scope opcodes, 9 the assembly explicit
memory width, 8 the scaled index register and scale, 7 the label definitions
and operand kind, 6 the channel/thread runtime tables, 5 the resolved callback
parameter shapes and 4 the proto parameter/return types; 3 added the bodies and
2 the source path.

**Body**: the root proto, recursively. Each proto writes its name (a `u32`
length and its bytes), its frame counts, its variadic flag, its instruction
stream, its constant pool, its child protos, its upvalue descriptors, its
`extern "C"` declarations and its compiler bookkeeping (`nativeFns`,
`nativeUses`, `usedMethods`), then the path of the source it was compiled from.
Every instruction records its source line and column, so a runtime error in a
program loaded from an image still names the place in the original source. The
source text itself is not stored; the name is, which is what the diagnostics
print.

The per-proto source path matters to the AOT backend: a generated binary embeds
it, and a runtime error prints `oskel: FILE:LINE:COL: <message>`, quotes the
failing line and prints the call chain. Storing the path in the image is what
makes `oskel build app.oskl` and `oskel build app.oskc` emit the same bytes --
without it the image build would name the `.oskc`, and the parity test would
catch the difference. The image does not store the source text; `oskel build`
reads the `.oskl` the path names so the snippet can quote it, and a missing file
loses only the snippet.

A constant is tagged by kind — `nil`, `bool`, `int`, `float`, `double`, `str` —
and the writer refuses a value `LOADK` could not rebuild (an array, a map), so a
file never contains a constant the loader cannot restore.

**FFI capability bits**: bit 0 structs by value, bit 1 class-MEMORY structs,
bit 2 C variadics, bit 3 callbacks. These record what the chunk *needs*, derived
from its `extern "C"` signatures, not the superset the compiler supports. A
program with no FFI writes 0 and loads on every target. The loader compares the
bits against the destination's own capabilities — the engine's for a VM run,
`targetAbiCapabilities` for a build — and refuses a file that needs a capability
the destination lacks, naming it:

```text
oskelc: app.oskc: the bytecode needs FFI support this target lacks: structs by value
```

That is what makes an image portable in a meaningful sense: a chunk that passes a callback is accepted by both x86-64 hosted targets, while
an arm64 or WebAssembly destination still refuses it instead of lowering code
that would marshal the wrong registers.

**Requirement bits**: bit 0 needs SDL3, bit 1 the Skia shim, bit 2 the socket
binding (`std.internal.net`), bit 3 the C error surface (`std.clib`), bit 4 the
host shell (`std.os.process`), bit 5 the UI window stack (`std.ui.window`) and
bit 6 the TLS runtime (`std.internal.tls`). They record what the chunk needs
from its destination, which the chunk alone cannot say: the Skia bindings use the
ambiguous `oskel_` prefix, so scanning `externs` would miss them, and a socket
binding's symbols are the plain libc names (`socket`, `send`, ...) a user
binding may also declare. The writer derives the bits from the modules the
compiler loaded, so a program that imports `std.ui.window` records both UI bits
and a plain one records 0. The AOT path reads them back and links the same
libraries the source path would, then runs the same code; a program whose
runtime is missing fails with the same message and exit 65 on either path
instead of producing a binary that cannot open a window.

**Validation on load.** The loader is a verifier, not a `memcpy`: it rejects a
bad magic, an unknown version, non-zero reserved flags, a truncated image, a
trailing byte, an unknown opcode, a register outside the frame, a constant index
past the pool, a jump target past the end of the code and a nesting depth over
`kOskcMaxDepth`. Every one is a `BytecodeIoError` naming the field, never a
crash — a `.oskc` is untrusted input, since it can be produced by any tool or
hand-edited.

**Determinism**: writing the same chunk twice produces the same bytes, so an
image can be compared or cached by content (`tests/bytecode_io_test.cpp`).
