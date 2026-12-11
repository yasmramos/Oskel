#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/errors.h"

enum class Tok {
  // literals and names
  Int,
  // `1.5` (no suffix) is a `double`; `1.5f`/`1.5F` is a `float` (Java-style).
  Double,
  Float,
  Str,
  Ident,
  // keywords
  Var,
  Let,
  Const,
  Fn,
  Async,
  Await,
  Spawn,
  Yield,
  If,
  Else,
  While,
  Do,
  For,
  In,
  Break,
  Continue,
  Return,
  Import,
  Switch,
  Match,
  Case,
  Default,
  Defer,
  Struct,
  Class,
  Extends,
  Super,
  Interface,
  Trait,
  Implements,
  Enum,
  Native,
  Export,
  Extern,
  Asm,
  Try,
  Catch,
  True,
  False,
  Nil,
  // `@` starts an attribute (`@MustUse fn f() ...`).
  At,
  // punctuation
  LParen,
  RParen,
  LBrace,
  RBrace,
  LBracket,
  RBracket,
  Comma,
  Dot,
  DotDot,
  DotDotEq,
  Ellipsis,
  Colon,
  Semicolon,
  Question,
  QuestionDot,
  QuestionQuestion,
  QuestionQuestionEq,
  Arrow,
  // operators
  Plus,
  PlusPlus,
  Minus,
  MinusMinus,
  Star,
  Slash,
  Percent,
  StarStar,
  Eq,
  EqEq,
  Bang,
  BangEq,
  BangBang,
  Lt,
  LtEq,
  Gt,
  GtEq,
  AmpAmp,
  AmpAmpEq,
  PipePipe,
  PipePipeEq,
  Amp,
  Pipe,
  Caret,
  Tilde,
  Shl,
  Shr,
  PlusEq,
  MinusEq,
  StarEq,
  SlashEq,
  PercentEq,
  StarStarEq,
  AmpEq,
  PipeEq,
  CaretEq,
  ShlEq,
  ShrEq,
  Eof
};

// A piece of a string literal: either literal text or the source of an
// interpolated `${ ... }` expression.
struct TokenPart {
  bool isExpr = false;
  std::string text;
  int line = 1;
  int col = 1;
};

// A piece of source the parser discards but a formatter must preserve: the
// whitespace, comments and shebang line between two tokens. `offset` and
// `length` index the newline-normalized source `LexedSource::source`.
struct Trivia {
  enum class Kind { Whitespace, LineComment, BlockComment, Shebang };
  Kind kind = Kind::Whitespace;
  size_t offset = 0;
  size_t length = 0;
  int line = 1;
  int col = 1;
};

struct Token {
  Tok type = Tok::Eof;
  std::string lexeme;
  int line = 1;
  int col = 1;
  int64_t intValue = 0;
  // True when an integer literal is exactly 2^63 (`9223372036854775808`), the
  // magnitude of `INT64_MIN`, which has no positive 64-bit representation. Such
  // a literal is only valid directly under a unary minus (`-9223372036854775808`
  // is the smallest `int`); anywhere else it is a compile error.
  bool intNeedsNegation = false;
  double floatValue = 0;
  std::vector<TokenPart> parts;
  // Byte range in `LexedSource::source`; `lex()` leaves both zero. A string
  // literal's range covers its quotes, so a formatter re-emits it verbatim
  // instead of rebuilding it from the decoded `parts`.
  size_t offset = 0;
  size_t length = 0;
  // Only `lexWithTrivia` fills this: the trivia between the previous token and
  // this one. `lex()` keeps it empty, so the parser is unchanged.
  std::vector<Trivia> leading;
  // The documentation comment (`/** ... */` or consecutive `///` lines) that
  // immediately precedes this token, normalized (markers and `*` gutter
  // stripped). Empty when there is none. `lex()` fills it too, because the
  // parser attaches it to the declaration that follows; the text is never
  // emitted into the bytecode. `docLine`/`docCol` point at the first line of
  // the comment.
  std::string doc;
  int docLine = 0;
  int docCol = 0;
  // The first doc comment of the file, set on the first token only. It is the
  // module doc, even when a later doc comment precedes the first token.
  std::string fileDoc;
  int fileDocLine = 0;
  int fileDocCol = 0;
  int fileDocEndLine = 0;

  bool is(Tok t) const { return type == t; }
};

struct LexedSource {
  // The newline-normalized text every `offset` refers to. Formatting writes
  // this text, so CRLF and lone CR input become LF output.
  std::string source;
  std::vector<Token> tokens;
  // Trivia after the last token (comments and blank lines at end of file).
  std::vector<Trivia> trailing;
};

// `internal` lets a source the compiler generates spell the `$`-prefixed
// compiler-private builtins (`$wait`, ...). User code never sets it, so
// `$slice` in a program is still "unexpected character '$'".
std::vector<Token> lex(const std::string& source, int startLine = 1, int startCol = 1,
                       bool internal = false);

// The keyword spellings the lexer recognizes, in the table's order. The
// language server offers them as completions, so the two cannot drift.
std::vector<std::string> keywords();

// The formatter's entry point: the same tokens, each carrying its leading
// trivia and its raw byte range. The token stream itself is identical to
// `lex()`, so a new token cannot be seen by one and missed by the other.
LexedSource lexWithTrivia(const std::string& source, int startLine = 1, int startCol = 1,
                          bool internal = false);
