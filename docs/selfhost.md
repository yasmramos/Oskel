# The self-hosted front end

The compiler is being rewritten in Oskel, one component at a time, behind a
text seam and a differential test. This is PHASE 17 of
`docs/tooling-migration.md`; the plan, the phases and the non-goals live there
and this file records how the migration is organised and what the current
slice covers.

The rule that makes a component migration possible at all is:

> A component is ported when its output is **byte for byte** the C++ output over
> the whole corpus, and the test that says so runs on every platform.

Nothing is "ported" by translation. A port is finished when a gate proves it,
and the gate is what a later slice reads instead of the C++ code.

## Why a text seam instead of the C ABI

The tooling migration (PHASE 1-5) moved the *tools* off the C++ front end
through `include/oskel_frontend_c.h`, which is the right seam for a language
server: the tool asks a question and gets JSON back, and the C++ front end keeps
answering it.

The compiler cannot use that seam. The front end is what is being replaced, so
a component cannot be a client of the component it replaces, and a JSON round
trip per token would make the gate measure the ABI instead of the port. What a
component does expose here is its **own text form**, produced by a flag the C++
implementation already has to be able to print:

| Slice | C++ command | Self-hosted command | Gate |
| --- | --- | --- | --- |
| 17.1 lexer | `oskelc --dump-tokens F...` | `oskel compiler/src/oskelc/main.oskl --dump-tokens F...` | `selfhost_lexer_parity.1..8` |
| 17.3 parser | `oskelc --dump-ast F...` | `oskel compiler/src/oskelc/main.oskl --dump-ast F...` | `selfhost_ast_parity` |

The dump is the compiler's own stabilised output, not a debugging print, which
is why it is the contract: `--dump-tokens` prints the token stream the parser
consumes, so a difference in it is a difference in what the parser would see.
Two more tests stand beside it: `tests/check_token_kinds.cmake`
(`selfhost_token_kinds`) covers the other direction -- the vocabulary spelled
twice -- and names a missing kind or keyword as the drift it is instead of
letting it surface as a diff line, and `compiler/tests/lexer.oskl`
(`selfhost_lexer_unit`) names each rule the corpus only implies.

## The canonical token dump

`--dump-tokens` reads each file named on the command line and writes the tokens
to `-o <file>` or to standard output. One record per line, tab separated, and
every value escaped so a field can never carry a tab or a newline:

```
<<< FILE: /tmp/sample.oskl
5:1	Fn	fn	doc=4:1:Doc for f.	filedoc=1:1:1:Module doc.
5:4	Ident	f
5:11	Float	1.5f	bits=1069547520
8:10	Int	9223372036854775808	int=-9223372036854775808	neg=1
6:11	Str		parts=3	part=lit:6:12:a 	part=expr:6:16: b + 1 	part=lit:6:22: c
```

- `line:col`, then the kind name, then the lexeme.
- The kind name is `tokenKindName`'s spelling, so the table in
  `src/frontend/lexer.cpp` owns the vocabulary, and the tab alignment above is
  just terminal tab stops.
- `int=<value>` for an `Int` token, and `neg=1` when the payload took the sign
  of a preceding `-` into itself: `-9223372036854775808` is one `Minus` token
  and one `Int` whose payload is the minimum, which is the only way that literal
  fits.
- `bits=<n>` for a `Float`/`Double`: the bit pattern, not the decimal spelling --
  binary32 zero-extended for a `float`, binary64 for a `double`. It is what the
  self-hosted side reproduces with the bit-cast builtins, and it is exact where
  a re-rendered decimal would not be.
- `parts=<n>` and one `part=lit|expr:line:col:<text>` per interpolation part. A
  literal part is the decoded run between escapes; an expression part is the
  **source between `${` and `}`**, braces excluded, positioned just after the
  `${`.
- `doc=line:col:<text>` when a doc comment is attached, and
  `filedoc=line:col:endLine:<text>` on the first token of a file when the file
  carries one.
- The escaping is per byte: printable ASCII stands for itself, `\`, tab,
  newline and carriage return keep their short form, everything else is `\xNN`.
  A `\xNN` escape above `0x7f` therefore prints as that byte, not as a
  re-encoded code point.
- A file that does not lex prints `<<< ERROR: line:col: <message>` in place of
  its tokens and the process exits 65 after the remaining files are dumped, so
  one bad file neither hides the rest nor stops the two runs from comparing.

The text is compared with `cmake -E compare_files`, so an extra space fails.

## The canonical AST dump

`--dump-ast` reads each file named on the command line, parses it exactly as the
compiler does -- the same module probes installed, so an `import` resolves the
way the build resolves it -- and writes one line per node:

```
<<< FILE: /tmp/sample.oskl
-       Program         at=1:1
-.stmt.0        FnDeclStmt      name=f ret=int native=0 mustUse=0 ...
-.stmt.0.param.0        Param   name=x type=int variadic=0
-.stmt.0.body   BlockStmt       at=4:1
-.stmt.0.body.stmt.0    ReturnStmt      at=5:3
-.stmt.0.body.stmt.0.value      BinaryExpr      at=5:10 op=Add opAt=5:12
```

- `<path>`, then the kind, then the fields as `name=value`; children are lines of
  their own at `<path>.<field>` (or `<path>.<field>.<i>` for a list), so a
  difference names the exact place it sits without a second tool.
- **Every field of a node's kind is printed, always** -- empty (`alias=`) and
  false (`safe=0`) included. An omitted field and a field that fell back to its
  default would otherwise be indistinguishable, which is exactly the class of
  difference a port makes.
- The order is the parser's: pre-order, then declaration order. Nothing is
  sorted, because sorting would hide the order the two implementations produced.
- **A type is one string**, `describeType`'s spelling (`int`, `string?`,
  `int | string`, `Box<int>`, `fn(int): int`), and **a list of names is one
  comma-joined field** (`names=sqrt,pow`, `interfaces=Shape,Named`).
- **A literal carries its payload, not its spelling**: `int` as a decimal,
  `float`/`double` as their bit pattern (binary32 zero-extended for a `float`),
  a string as its bytes through the same escaping the token dump uses. The two
  dumps share one `dumpEscape`, so a value can never be escaped two ways.
- Positions are the parser's. `at=line:col` is the node's own, an operator
  carries its own `opAt=`, and a `LambdaExpr`'s body block prints the lambda's
  position because the block has none of its own.
- A **hole** -- a null statement in a block -- prints `<path><TAB>Null` instead
  of being skipped, and the process exits 65 like a token error does. The
  parser is not supposed to leave one; naming it is what makes a port reproduce
  the list the compiler actually compiles instead of a shorter one that happens
  to match.
- `--dump-tokens` and `--dump-ast` accept several inputs per process for the
  same reason: a CI command line cannot name the whole corpus.

The AST dump is `src/frontend/dump.cpp` -- one branch per node kind, driven by
`std::visit` over the variant, so a node added to the AST is one branch and the
list of fields stays in step by construction. It is deliberately the *parser's*
tree: the passes that follow (`validateInterfaces`, `expandClassDeclarations`,
`resolveTopLevelConsts`, `validateAnnotations`) have already run, so what the
dump shows is what the compiler sees, not an intermediate state.

## The corpus

Every `.oskl` file the project keeps: `std/`, `tests/` (`tests/errors/` and
`tests/filecheck/` included), `examples/`, `tools/`, `benchmarks/`, `hosts/`,
`bindings/` and `compiler/` itself. `tests/check_lexer_parity.cmake` lists the
roots; a new directory of sources goes there in the same change, or the corpus
stops covering it silently. The run fails when the glob matches fewer than 1000
files, so a path that moved shows up as a failure instead of a vacuous pass.

The files are split round-robin into eight shards, one process per shard
because a single command line cannot name the whole corpus on Windows, and
`ctest --parallel` spreads them over the cores.

**Cost, measured on 2026-12-26** (Release build, 1276 files, ~4.4 MB of source,
~1.1 M tokens): the C++ side spends ~1 s and the self-hosted side ~212 s of CPU,
about 27 s wall with `--parallel 8`. The self-hosted lexer runs on the
interpreted VM and costs ~50 us per token against ~1 us for C++, most of it in
method calls (`peek` once per character) and in building a fourteen-field
`Token` per token -- a class is a map, and past eight entries the map builds a
hash index. That is the price of the gate, not of the language: the same
program is what `oskel build` compiles. The two jobs that cannot afford it
(ASan/UBSan and GC-stress, both Debug and both sharded with their own timeouts)
skip the shards through the `asan-slow`/`gc-stress-slow` labels; the Release
jobs on the three platforms are the gate. A slice that needs the time back
reads the source as bytes and inlines the cursor, which is also what the
invalid-UTF-8 gap below wants.

## What the port mirrors

The lexer is not a second grammar. Every rule below is the C++ lexer's, and the
dump is where the agreement is visible.

- **Positions count bytes.** A column advances by the UTF-8 length of the code
  point it just consumed; a tab is one column. The Oskel port walks code points
  and adds the width back, so a token after `é` starts at the same column in
  both (`tests/lexer_test.cpp::testColumnCountsBytesAfterMultibyteCharacter`).
- **Line endings are normalised before lexing.** `\r\n` and a lone `\r` become
  `\n`, so a CRLF checkout and an LF one produce the same tokens. Windows
  runners check out with `core.autocrlf` on and `std.fs.readText` decodes the
  newlines itself, so the two sides see the same text.
- **Doc comments.** Only a comment that starts its line documents, a `/** ... */`
  or a run of adjacent `///` lines; the markers and the `*` gutter are stripped,
  a blank `*` line becomes an empty line and trailing blank lines are dropped. A
  doc comment attaches to the **next token**, whatever stands between it and
  that token -- blank lines and ordinary comments included -- and is consumed by
  it, so a declaration in between takes the comment and the later one gets
  nothing. `filedoc` repeats the doc comment that precedes the first token of
  the file; which of the two means "this documents the module" is the parser's
  rule (`oskeldoc`), not the lexer's.
- **Strings.** A `"` literal carries **no lexeme**: its content is the parts.
  Each part is bytes, not text, so a `\xNN` escape names the byte it wrote, and
  an expression part's bytes are the source between `${` and `}`, braces
  excluded. Nesting is tracked, so a string inside `${...}` may itself
  interpolate, and a `\` escape hides the following byte from the interpolation
  scan.
- **Escapes.** The set is `\n \t \r \0 \\ \" \$ \xNN \uXXXX`, and the messages
  are the C++ ones: `expected two hexadecimal digits after '\x'`,
  `expected four hexadecimal digits after '\u'`,
  `surrogate code point in '\u' escape is not valid UTF-8`, and
  `unknown escape sequence '\<c>'` for anything else.
- **Literal ranges.** An integer is decimal, `0x`, `0b` or `0o`, with `_`
  separators; a leading `-` folds into the payload (`neg`) so
  `-9223372036854775808` is exact, and anything wider is
  `integer literal is out of range`. A floating literal is `float` when it ends
  in `f`/`F` and `double` otherwise, and its value is checked against the
  **destination's** range -- binary32 for `float`, binary64 for `double`, NaN
  rejected, an exponent that overflows or underflows to zero reported as
  `float literal is out of range`, subnormals accepted.
- **Comments.** `//` to the end of the line, and `/* ... */` **with nesting**: an
  inner `/*` needs its own `*/`. An unterminated block comment is
  `unterminated block comment`.
- **Errors.** The message and the position are the C++ ones, word for word:
  `unexpected character '<c>'`, `unterminated string`,
  `unterminated string interpolation`, `unterminated escape sequence`,
  `unterminated block comment`, `unknown escape sequence '\<c>'`,
  `integer literal is out of range`, `float literal is out of range`.

## The self-hosted parser (17.3, in progress)

The port follows the lexer's shape: the parser produces the tree, `dump.astLines`
writes the canonical text, and `tests/check_ast_parity.cmake` compares it with
`oskelc --dump-ast`, byte for byte and exit status included.

The gate's corpus is **curated**, in `compiler/tests/ast_corpus.txt`: the files
the ported grammar covers today. A harness that collected the files the two
sides happen to agree on would be a tautology, so the list is written down,
checked to exist, and compared as a whole; it grows with the grammar and never
shrinks. Sixteen files match today (trees up to 153 lines, doubles by bit
pattern, Unicode literals by byte) and nothing else is claimed.

A construct the port has not reached is **refused by name**:

```
<<< ERROR: 1:7: an interpolated string is not ported yet
```

A refusal is part of the contract. A parser that guessed -- built a plausible
node for a shape it does not implement -- would be compared against the
reference and could pass, and the port would carry a wrong tree into the
checker. The message names the construct that comes next, so a corpus diff is a
to-do list instead of a puzzle.

Three rules keep the port honest:

- **The field order is the reference's.** `src/oskelc/ast.oskl` builds each kind
  with the fields `src/frontend/dump.cpp` prints, in that order (`at` first for
  most kinds, but `InterpPart` prints `kind` before `at`), because the dump is a
  text form and the order is part of it.
- **The position is the operator's, not the node's.** A `CallExpr` carries the
  `(`, a `MemberExpr` the `.`, a `BinaryExpr` the operator, a `TernaryExpr`
  where the condition starts -- the C++ parser's choices, read off the dump
  before being written down.
- **A literal travels as its payload.** An `int` prints its value, a
  `double`/`float` its bit pattern and a string its decoded bytes, so two
  spellings of one value produce one dump.

`compiler/tests/parser.oskl` (`selfhost_parser_unit`) names each rule the corpus
only implies: the precedence chain, the position each node carries, the payload
of every literal, and every refusal.

## Layout

`compiler/` is an `oskelp` project (`oskel.toml`, package `oskelc`) with one
module per job:

| Module | Owns |
| --- | --- |
| `src/oskelc/token.oskl` | the token model, `kTokenKinds`, `kKeywords`, `tokenKind` |
| `src/oskelc/source.oskl` | the source text and the cursor (`peek`, `advance`, `slice`, line/column) |
| `src/oskelc/lexer.oskl` | the lexer: trivia, docs, numbers, strings, identifiers, operators |
| `src/oskelc/ast.oskl` | the tree the parser produces, and the field order each kind prints |
| `src/oskelc/parser.oskl` | the parser: the precedence chain, statements, and the refusals |
| `src/oskelc/dump.oskl` | the `--dump-tokens` and `--dump-ast` text |
| `src/oskelc/main.oskl` | the command line and the file loop |
| `tests/lexer.oskl` | the lexer's suite: one case per rule |
| `tests/parser.oskl` | the parser's suite: one case per rule and per refusal |
| `tests/ast_corpus.txt` | the files `selfhost_ast_parity` holds the parser to |

Three tests guard the slice, and they answer different questions:

| Test | Question |
| --- | --- |
| `selfhost_lexer_parity.1..8` | do the two lexers agree over the whole corpus, byte for byte? |
| `selfhost_token_kinds` | is the vocabulary -- kinds and keywords -- spelled the same on both sides? |
| `selfhost_lexer_unit` | does each rule hold, named one by one? |
| `selfhost_ast_parity` | do the two parsers agree, byte for byte, on every file the port claims? |
| `selfhost_parser_unit` | does each grammar rule hold, and is every unported construct refused by name? |
| `ast_dump` | is the reference itself total, deterministic and hole-free over the corpus? |

The last one is `compiler/tests/lexer.oskl` on `std.test`: a plain program, so
`oskelp test` runs it from `compiler/` and CTest runs it in every job. Its
expectations were read off `oskelc --dump-tokens` before being written down --
a test that pins a guess is worse than no test, and several of the first cases
did exactly that until each was checked against the reference.

The module root is `compiler/src`, so the run needs `OSKEL_MODULE_ROOT`:

```sh
OSKEL_MODULE_ROOT=compiler/src ./build/oskel compiler/src/oskelc/main.oskl \
    --dump-tokens tests/01_basics.oskl
```

`oskelp` sets the module root itself, so from `compiler/` the same run is
`oskelp run -- --dump-tokens tests/01_basics.oskl`. The parity harness sets the
variable per command instead of exporting it: a leaked `OSKEL_MODULE_ROOT` makes
every later module test fail in 0.01 s.

## What is left

The remaining slices add a component at a time to the same command, each with
its own dump and its own differential gate:

- **17.3 parser/comptime** -- both sides of the seam landed and the port grows
  one grammar slice at a time. Today it parses a program of expression
  statements: literals, names, the prefix operators, the binary chain, the
  ternary, calls, member access, indexing and grouping, over the files listed in
  `compiler/tests/ast_corpus.txt` (16 today, and the list never shrinks). Next
  come statements (`let`, `if`, `while`, `for`, `return`, blocks, `fn`,
  `class`), the interpolated string and the range, then the checker's
  diagnostics against `tests/errors/`.
- **17.4 checker/bytecode** -- `--emit` compared image to image, which is the
  point where the self-hosted compiler can compile itself.
- **17.5 bootstrap** -- the self-hosted compiler builds itself twice and the two
  images are identical.

Recorded gaps, each with what unblocks it, live in `docs/BACKLOG.md` §20 item
76 (the source is read through a decoded string, so an invalid UTF-8 byte is
dropped instead of reported) and in the cost note above (the interpreted run is
what the gate pays for the port; reading bytes and inlining the cursor is the
same change that closes the UTF-8 gap).
