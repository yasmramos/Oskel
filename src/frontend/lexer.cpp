#include "frontend/lexer.h"

#include "core/value.h"

#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <unordered_map>

namespace {

struct Keyword {
  const char* name;
  Tok type;
};

const Keyword kKeywords[] = {
    {"let", Tok::Let},       {"var", Tok::Var},
    {"const", Tok::Const},   {"fn", Tok::Fn},
    {"async", Tok::Async},   {"await", Tok::Await},
    {"spawn", Tok::Spawn},   {"yield", Tok::Yield},
    {"if", Tok::If},         {"else", Tok::Else},
    {"while", Tok::While},   {"do", Tok::Do},
    {"for", Tok::For},       {"in", Tok::In},
    {"break", Tok::Break},   {"continue", Tok::Continue},
    {"return", Tok::Return}, {"import", Tok::Import},
    {"switch", Tok::Switch}, {"match", Tok::Match},
    {"case", Tok::Case},     {"default", Tok::Default},
    {"defer", Tok::Defer},   {"struct", Tok::Struct},
    {"class", Tok::Class},   {"extends", Tok::Extends},
    {"super", Tok::Super},   {"interface", Tok::Interface},
    {"trait", Tok::Trait},   {"implements", Tok::Implements},
    {"enum", Tok::Enum},     {"native", Tok::Native},
    {"export", Tok::Export}, {"extern", Tok::Extern},
    {"asm", Tok::Asm},       {"try", Tok::Try},
    {"catch", Tok::Catch},

    {"true", Tok::True},     {"false", Tok::False},
    {"nil", Tok::Nil},
};

// Folds CRLF and lone CR to LF, as Lua does when loading a chunk. Without this
// a multi-line string literal would contain "\r\n" or "\r" on Windows and
// "\n" elsewhere, making programs platform-dependent.
std::string normalizeNewlines(const std::string& source) {
  std::string normalized;
  normalized.reserve(source.size());
  for (size_t i = 0; i < source.size(); ++i) {
    if (source[i] == '\r') {
      if (i + 1 < source.size() && source[i + 1] == '\n') ++i;
      normalized += '\n';
    } else {
      normalized += source[i];
    }
  }
  return normalized;
}

// Returns the byte offset of the first byte that does not begin a valid UTF-8
// sequence, or `npos` when the whole string is valid. Source text is UTF-8, so
// an overlong form, a surrogate half or a code point above U+10FFFF is rejected
// here instead of reaching a string literal as a stray byte and splitting into
// non-characters later.
size_t firstInvalidUtf8(const std::string& s) {
  size_t i = 0;
  while (i < s.size()) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x80) {
      ++i;
      continue;
    }
    size_t length = 0;
    unsigned char lo = 0x80;
    unsigned char hi = 0xBF;
    if (c >= 0xC2 && c <= 0xDF) {
      length = 2;
    } else if (c == 0xE0) {
      length = 3;
      lo = 0xA0;  // overlong
    } else if ((c >= 0xE1 && c <= 0xEC) || c == 0xEE || c == 0xEF) {
      length = 3;
    } else if (c == 0xED) {
      length = 3;
      hi = 0x9F;  // UTF-16 surrogate halves
    } else if (c == 0xF0) {
      length = 4;
      lo = 0x90;  // overlong
    } else if (c >= 0xF1 && c <= 0xF3) {
      length = 4;
    } else if (c == 0xF4) {
      length = 4;
      hi = 0x8F;  // above U+10FFFF
    } else {
      return i;
    }
    if (i + length > s.size()) return i;
    const unsigned char second = static_cast<unsigned char>(s[i + 1]);
    if (second < lo || second > hi) return i;
    for (size_t k = 2; k < length; ++k) {
      const unsigned char cont = static_cast<unsigned char>(s[i + k]);
      if (cont < 0x80 || cont > 0xBF) return i;
    }
    i += length;
  }
  return std::string::npos;
}

class Lexer {
 public:
  Lexer(const std::string& source, int startLine, int startCol, bool internal = false)
      : src_(normalizeNewlines(source)), line_(startLine), col_(startCol), internal_(internal) {
    const size_t invalid = firstInvalidUtf8(src_);
    if (invalid != std::string::npos) {
      int line = startLine;
      int col = startCol;
      for (size_t i = 0; i < invalid; ++i) {
        if (src_[i] == '\n') {
          ++line;
          col = 1;
        } else {
          ++col;
        }
      }
      throw CompileError{"source is not valid UTF-8", line, col};
    }
  }

  std::vector<Token> run() {
    std::vector<Token> tokens;
    if (src_.size() >= 2 && src_[0] == '#' && src_[1] == '!') {
      size_t start = pos_;
      int startLine = line_;
      int startCol = col_;
      skipLine();
      recordTrivia(Trivia::Kind::Shebang, start, startLine, startCol);
    }
    while (true) {
      skipTrivia();
      if (atEnd()) break;
      Token token = next();
      if (tokens.empty()) {
        token.fileDoc = fileDoc_;
        token.fileDocLine = fileDocLine_;
        token.fileDocCol = fileDocCol_;
        token.fileDocEndLine = firstDocLastLine_;
      }
      tokens.push_back(std::move(token));
      emittedAny_ = true;
    }
    Token eof;
    eof.type = Tok::Eof;
    eof.line = line_;
    eof.col = col_;
    eof.offset = pos_;
    eof.leading = std::move(trivia_);
    trivia_.clear();
    tokens.push_back(eof);
    return tokens;
  }

  const std::string& source() const { return src_; }
  void setCollectTrivia(bool collect) { collectTrivia_ = collect; }
  std::vector<Trivia> takeTrailing() { return std::move(trivia_); }

 private:
  std::string src_;
  size_t pos_ = 0;
  int line_;
  int col_;
  bool internal_ = false;
  bool collectTrivia_ = false;
  std::vector<Trivia> trivia_;
  // The documentation comment collected since the last token. `lex()` fills it
  // too: the parser attaches it to the declaration that follows.
  std::string pendingDoc_;
  int pendingDocLine_ = 0;
  int pendingDocCol_ = 0;
  bool pendingDocIsLine_ = false;
  int pendingDocLastLine_ = 0;
  // The doc comment at the top of the file is the module doc, so an ordinary
  // comment before the first token must not clear it.
  bool emittedAny_ = false;
  // The first doc comment of the file, kept even when a later doc comment
  // precedes the first token.
  std::string fileDoc_;
  int fileDocLine_ = 0;
  int fileDocCol_ = 0;
  bool firstDocCaptured_ = false;
  int firstDocLastLine_ = 0;

  void recordTrivia(Trivia::Kind kind, size_t start, int startLine, int startCol) {
    if (!collectTrivia_) return;
    Trivia trivia;
    trivia.kind = kind;
    trivia.offset = start;
    trivia.length = pos_ - start;
    trivia.line = startLine;
    trivia.col = startCol;
    trivia_.push_back(std::move(trivia));
  }

  [[noreturn]] void error(const std::string& message, int line, int col) const {
    throw CompileError{message, line, col};
  }

  bool atEnd() const { return pos_ >= src_.size(); }

  // Parses the digit string of an integer literal. The magnitude is read as an
  // unsigned 64-bit value so that `9223372036854775808` (2^63, the magnitude of
  // INT64_MIN) is representable: it is accepted and flagged with
  // `intNeedsNegation`, because it only makes sense directly under a unary
  // minus. A magnitude above 2^63, or one that overflows 64 bits, is out of
  // range. `base` is 10 or the prefix's base.
  void parseIntegerDigits(Token& token, const std::string& digits, int base, int startLine,
                          int startCol) {
    errno = 0;
    char* end = nullptr;
    unsigned long long magnitude = std::strtoull(digits.c_str(), &end, base);
    if (errno == ERANGE) error("integer literal is out of range", startLine, startCol);
    if (end == nullptr || *end != '\0') {
      error("invalid digit for base " + std::to_string(base), startLine, startCol);
    }
    constexpr unsigned long long kIntMinMagnitude = 1ULL << 63;  // |INT64_MIN|
    if (magnitude > kIntMinMagnitude) {
      error("integer literal is out of range", startLine, startCol);
    }
    token.type = Tok::Int;
    if (magnitude == kIntMinMagnitude) {
      token.intValue = std::numeric_limits<int64_t>::min();
      token.intNeedsNegation = true;
    } else {
      token.intValue = static_cast<int64_t>(magnitude);
    }
  }
  char peek(size_t ahead = 0) const {
    size_t index = pos_ + ahead;
    return index < src_.size() ? src_[index] : '\0';
  }

  char advance() {
    char c = src_[pos_++];
    if (c == '\n') {
      ++line_;
      col_ = 1;
    } else {
      ++col_;
    }
    return c;
  }

  void skipLine() {
    while (!atEnd() && peek() != '\n') advance();
  }

  void skipTrivia() {
    while (!atEnd()) {
      char c = peek();
      size_t start = pos_;
      int startLine = line_;
      int startCol = col_;
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        while (!atEnd() && (peek() == ' ' || peek() == '\t' || peek() == '\r' || peek() == '\n')) {
          advance();
        }
        recordTrivia(Trivia::Kind::Whitespace, start, startLine, startCol);
      } else if (c == '/' && peek(1) == '/') {
        // `///` documents the declaration that follows; `////` is an ordinary
        // comment, as in Java. Only a comment that starts its line documents:
        // a trailing `x = 1; /// note` stays a note.
        const bool isDoc = peek(2) == '/' && peek(3) != '/' && atLineStart(start);
        skipLine();
        if (isDoc) {
          std::string text = src_.substr(start + 3, pos_ - start - 3);
          if (!text.empty() && text[0] == ' ') text.erase(0, 1);
          while (!text.empty() &&
                 (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) {
            text.pop_back();
          }
          appendDocLine(text, startLine, startCol);
        } else if (emittedAny_) {
          clearDoc();
        }
        recordTrivia(Trivia::Kind::LineComment, start, startLine, startCol);
      } else if (c == '/' && peek(1) == '*') {
        // `/** ... */` documents the declaration that follows. `/**/` is an
        // empty ordinary comment, as in Java.
        const bool isDoc = peek(2) == '*' && peek(3) != '/' && atLineStart(start);
        advance();
        advance();
        int depth = 1;
        while (!atEnd() && depth > 0) {
          if (peek() == '/' && peek(1) == '*') {
            advance();
            advance();
            ++depth;
          } else if (peek() == '*' && peek(1) == '/') {
            advance();
            advance();
            --depth;
          } else {
            advance();
          }
        }
        if (depth > 0) error("unterminated block comment", startLine, startCol);
        if (isDoc) {
          setDocBlock(stripBlockDoc(src_.substr(start, pos_ - start)), startLine, startCol);
        } else if (emittedAny_) {
          clearDoc();
        }
        recordTrivia(Trivia::Kind::BlockComment, start, startLine, startCol);
      } else {
        break;
      }
    }
  }

  // True when only blanks precede `offset` on its line, so a comment there is a
  // leading comment rather than a trailing note.
  bool atLineStart(size_t offset) const {
    for (size_t i = offset; i > 0; --i) {
      const char c = src_[i - 1];
      if (c == '\n') return true;
      if (c != ' ' && c != '\t' && c != '\r') return false;
    }
    return true;
  }

  // `/** ... */` -> its body: the per-line `*` gutter is removed, so the text
  // is plain Markdown. The indentation written after the gutter is kept, which
  // is how a doc block spells a fenced or indented code sample.
  static std::string stripBlockDoc(const std::string& raw) {
    const size_t begin = 3;                                            // after `/**`
    const size_t end = raw.size() >= 5 ? raw.size() - 2 : raw.size();  // before `*/`
    std::vector<std::string> lines;
    size_t i = begin;
    while (true) {
      const size_t newline = raw.find('\n', i);
      const size_t stop = (newline == std::string::npos || newline > end) ? end : newline;
      std::string line = raw.substr(i, stop - i);
      while (!line.empty() && (line.back() == ' ' || line.back() == '\t' || line.back() == '\r')) {
        line.pop_back();
      }
      size_t p = 0;
      while (p < line.size() && (line[p] == ' ' || line[p] == '\t')) ++p;
      if (p < line.size() && line[p] == '*') {
        ++p;
        if (p < line.size() && line[p] == ' ') ++p;
      }
      lines.push_back(line.substr(p));
      if (stop == end) break;
      i = stop + 1;
    }
    while (!lines.empty() && lines.front().empty()) lines.erase(lines.begin());
    while (!lines.empty() && lines.back().empty()) lines.pop_back();
    std::string text;
    for (size_t line = 0; line < lines.size(); ++line) {
      if (line != 0) text += '\n';
      text += lines[line];
    }
    return text;
  }

  void clearDoc() {
    pendingDoc_.clear();
    pendingDocLine_ = 0;
    pendingDocCol_ = 0;
    pendingDocIsLine_ = false;
    pendingDocLastLine_ = 0;
  }

  // Joins consecutive `///` lines; any other doc comment replaces the pending
  // one, and an ordinary comment clears it (the last comment before the token
  // is the one that documents it).
  void appendDocLine(const std::string& text, int startLine, int startCol) {
    if (pendingDocIsLine_ && startLine == pendingDocLastLine_ + 1) {
      pendingDoc_ += '\n';
      pendingDoc_ += text;
    } else {
      pendingDoc_ = text;
      pendingDocLine_ = startLine;
      pendingDocCol_ = startCol;
      pendingDocIsLine_ = true;
    }
    pendingDocLastLine_ = startLine;
    if (!emittedAny_) {
      if (!firstDocCaptured_) {
        firstDocCaptured_ = true;
        fileDoc_ = pendingDoc_;
        fileDocLine_ = pendingDocLine_;
        fileDocCol_ = pendingDocCol_;
        firstDocLastLine_ = startLine;
      } else if (pendingDocIsLine_ && startLine == firstDocLastLine_ + 1) {
        fileDoc_ = pendingDoc_;
        firstDocLastLine_ = startLine;
      }
    }
  }

  void setDocBlock(std::string text, int startLine, int startCol) {
    pendingDoc_ = std::move(text);
    pendingDocLine_ = startLine;
    pendingDocCol_ = startCol;
    pendingDocIsLine_ = false;
    pendingDocLastLine_ = startLine;
    if (!emittedAny_ && !firstDocCaptured_) {
      firstDocCaptured_ = true;
      fileDoc_ = pendingDoc_;
      fileDocLine_ = pendingDocLine_;
      fileDocCol_ = pendingDocCol_;
      firstDocLastLine_ = startLine;
    }
  }

  static bool isIdentStart(char c) {
    return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
  }
  static bool isIdentPart(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
  }
  static bool isDigit(char c) { return c >= '0' && c <= '9'; }

  Token next() {
    size_t start = pos_;
    Token token = nextToken(line_, col_);
    token.offset = start;
    token.length = pos_ - start;
    token.leading = std::move(trivia_);
    trivia_.clear();
    if (!pendingDoc_.empty()) {
      token.doc = std::move(pendingDoc_);
      token.docLine = pendingDocLine_;
      token.docCol = pendingDocCol_;
    }
    pendingDoc_.clear();
    pendingDocLine_ = 0;
    pendingDocCol_ = 0;
    pendingDocIsLine_ = false;
    pendingDocLastLine_ = 0;
    return token;
  }

  Token nextToken(int startLine, int startCol) {
    char c = peek();

    // A `$name` token exists only for the sources the compiler generates. The
    // async prelude is parsed by this same lexer and its drain loop is the one
    // caller of `$wait`, so the internal mode is how a prelude function reaches
    // a compiler-private builtin without exposing it to programs.
    if (c == '$' && internal_ && isIdentStart(peek(1))) {
      size_t start = pos_;
      advance();  // '$'
      while (!atEnd() && isIdentPart(peek())) advance();
      Token token;
      token.type = Tok::Ident;
      token.lexeme = src_.substr(start, pos_ - start);
      token.line = startLine;
      token.col = startCol;
      return token;
    }

    if (isIdentStart(c)) {
      size_t start = pos_;
      while (!atEnd() && isIdentPart(peek())) advance();
      std::string text = src_.substr(start, pos_ - start);
      for (const auto& keyword : kKeywords) {
        if (text == keyword.name) {
          Token token;
          token.type = keyword.type;
          token.lexeme = text;
          token.line = startLine;
          token.col = startCol;
          return token;
        }
      }
      Token token;
      token.type = Tok::Ident;
      token.lexeme = std::move(text);
      token.line = startLine;
      token.col = startCol;
      return token;
    }

    if (isDigit(c)) return number();

    if (c == '"') return stringToken();

    return operatorToken();
  }

  Token number() {
    int startLine = line_;
    int startCol = col_;
    size_t start = pos_;

    if (peek() == '0' && (peek(1) == 'x' || peek(1) == 'X' || peek(1) == 'b' ||
                          peek(1) == 'B' || peek(1) == 'o' || peek(1) == 'O')) {
      advance();
      char marker = advance();
      int base = 10;
      if (marker == 'x' || marker == 'X') base = 16;
      if (marker == 'b' || marker == 'B') base = 2;
      if (marker == 'o' || marker == 'O') base = 8;

      size_t digitsStart = pos_;
      while (!atEnd()) {
        char ch = peek();
        if (isDigit(ch) || ch == '_' ||
            (base == 16 && std::isxdigit(static_cast<unsigned char>(ch)))) {
          advance();
        } else {
          break;
        }
      }
      std::string raw = src_.substr(digitsStart, pos_ - digitsStart);
      std::string digits;
      for (char ch : raw) {
        if (ch != '_') digits += ch;
      }
      if (digits.empty()) error("expected digits after base prefix", startLine, startCol);

      Token token;
      token.lexeme = src_.substr(start, pos_ - start);
      token.line = startLine;
      token.col = startCol;
      parseIntegerDigits(token, digits, base, startLine, startCol);
      return token;
    }

    bool isFloat = false;
    while (!atEnd() && (isDigit(peek()) || peek() == '_')) advance();
    if (peek() == '.' && isDigit(peek(1))) {
      isFloat = true;
      advance();
      while (!atEnd() && (isDigit(peek()) || peek() == '_')) advance();
    }
    if (peek() == 'e' || peek() == 'E') {
      isFloat = true;
      advance();
      if (peek() == '+' || peek() == '-') advance();
      if (!isDigit(peek())) error("malformed exponent", startLine, startCol);
      while (!atEnd() && (isDigit(peek()) || peek() == '_')) advance();
    }

    // A trailing `f`/`F` (Java-style) makes the literal a `float` (binary32);
    // with no suffix a fractional literal is a `double` (binary64). The suffix
    // is not part of the numeric text handed to `strtod`, and it also turns an
    // integer-looking literal into a float (`1f`), exactly like Java.
    bool singlePrecision = false;
    if (peek() == 'f' || peek() == 'F') {
      singlePrecision = true;
      advance();
    }
    std::string raw = src_.substr(start, pos_ - start);
    std::string text;
    for (char ch : raw) {
      if (ch != '_' && ch != 'f' && ch != 'F') text += ch;
    }

    Token token;
    token.line = startLine;
    token.col = startCol;
    token.lexeme = raw;
    if (isFloat || singlePrecision) {
      // Parse at the literal's own width so the range check matches the type: a
      // `float` literal is checked against binary32, a `double` against
      // binary64. `strtof`/`strtod` report ERANGE both for overflow (the result
      // is infinity) and for underflow, but a representable subnormal is a
      // valid literal, so only a nonzero literal that underflows all the way to
      // zero is out of range. `4.9e-324` and `1e-45f` are accepted; `1e400`,
      // `1e-400`, `1e40f` and `1e-320f` are rejected. A zero mantissa is never
      // out of range, however large the exponent (`0e400` is `0.0`).
      errno = 0;
      char* end = nullptr;
      if (singlePrecision) {
        float value = std::strtof(text.c_str(), &end);
        if (end == nullptr || *end != '\0') error("malformed float literal", startLine, startCol);
        if (std::isinf(value) || (errno == ERANGE && value == 0.0f))
          error("float literal is out of range", startLine, startCol);
        token.type = Tok::Float;
        token.floatValue = value;
      } else {
        double value = std::strtod(text.c_str(), &end);
        if (end == nullptr || *end != '\0') error("malformed float literal", startLine, startCol);
        if (std::isinf(value) || (errno == ERANGE && value == 0.0))
          error("float literal is out of range", startLine, startCol);
        token.type = Tok::Double;
        token.floatValue = value;
      }
    } else {
      parseIntegerDigits(token, text, 10, startLine, startCol);
    }
    return token;
  }

  void skipQuoted() {
    int startLine = line_;
    int startCol = col_;
    advance();  // opening quote
    while (!atEnd()) {
      if (peek() == '\\') {
        advance();
        if (atEnd()) break;
        advance();
      } else if (peek() == '$' && peek(1) == '{') {
        // A nested interpolated string inside an interpolation expression:
        // skip its `${...}` body as well, so the outer scan stays balanced.
        advance();
        advance();
        scanInterpolation(line_, col_);
      } else if (peek() == '"') {
        advance();
        return;
      } else {
        advance();
      }
    }
    error("unterminated string", startLine, startCol);
  }

  void scanInterpolation(int startLine, int startCol) {
    int depth = 1;
    while (!atEnd()) {
      char c = peek();
      if (c == '"') {
        skipQuoted();
      } else if (c == '/' && peek(1) == '/') {
        skipLine();
      } else if (c == '/' && peek(1) == '*') {
        advance();
        advance();
        int commentDepth = 1;
        while (!atEnd() && commentDepth > 0) {
          if (peek() == '/' && peek(1) == '*') {
            advance();
            advance();
            ++commentDepth;
          } else if (peek() == '*' && peek(1) == '/') {
            advance();
            advance();
            --commentDepth;
          } else {
            advance();
          }
        }
        if (commentDepth > 0) error("unterminated block comment", startLine, startCol);
      } else if (c == '{') {
        ++depth;
        advance();
      } else if (c == '}') {
        --depth;
        advance();
        if (depth == 0) return;
      } else {
        advance();
      }
    }
    error("unterminated string interpolation", startLine, startCol);
  }

  std::string readEscape(int startLine, int startCol) {
    advance();  // backslash
    if (atEnd()) error("unterminated escape sequence", startLine, startCol);
    char c = advance();
    switch (c) {
      case 'n':
        return "\n";
      case 't':
        return "\t";
      case 'r':
        return "\r";
      case '0':
        return std::string(1, '\0');
      case '\\':
        return "\\";
      case '"':
        return "\"";
      case '$':
        return "$";
      case 'x': {
        int value = 0;
        for (int i = 0; i < 2; ++i) {
          if (atEnd() || !std::isxdigit(static_cast<unsigned char>(peek()))) {
            error("expected two hexadecimal digits after '\\x'", startLine, startCol);
          }
          char digit = advance();
          value = value * 16 + (isDigit(digit) ? digit - '0' : (std::tolower(digit) - 'a' + 10));
        }
        return std::string(1, static_cast<char>(value));
      }
      case 'u': {
        uint32_t value = 0;
        for (int i = 0; i < 4; ++i) {
          if (atEnd() || !std::isxdigit(static_cast<unsigned char>(peek()))) {
            error("expected four hexadecimal digits after '\\u'", startLine, startCol);
          }
          char digit = advance();
          value = value * 16 + (isDigit(digit) ? digit - '0' : (std::tolower(digit) - 'a' + 10));
        }
        // A lone surrogate is not a Unicode scalar value; `appendUtf8` would
        // encode it as CESU-8 (three bytes), which is not valid UTF-8 and
        // contradicts the language's "strings are UTF-8" guarantee. Surrogate
        // pairs are not supported either, so reject the whole range.
        if (value >= 0xD800 && value <= 0xDFFF) {
          error("surrogate code point in '\\u' escape is not valid UTF-8", startLine, startCol);
        }
        std::string encoded;
        appendUtf8(encoded, value);
        return encoded;
      }
      default:
        error(std::string("unknown escape sequence '\\") + c + "'", startLine, startCol);
    }
  }

  Token stringToken() {
    int startLine = line_;
    int startCol = col_;
    advance();  // opening quote

    std::vector<TokenPart> parts;
    std::string literal;
    int partLine = line_;
    int partCol = col_;
    bool interpolated = false;

    while (true) {
      if (atEnd()) error("unterminated string", startLine, startCol);
      char c = peek();
      if (c == '"') {
        advance();
        break;
      }
      if (c == '\\') {
        literal += readEscape(line_, col_);
        continue;
      }
      if (c == '$' && peek(1) == '{') {
        if (!literal.empty() || interpolated) {
          parts.push_back(TokenPart{false, literal, partLine, partCol});
          literal.clear();
        }
        advance();
        advance();  // ${
        int exprLine = line_;
        int exprCol = col_;
        size_t exprStart = pos_;
        scanInterpolation(exprLine, exprCol);
        size_t exprEnd = pos_ - 1;  // exclude closing '}'
        parts.push_back(TokenPart{true, src_.substr(exprStart, exprEnd - exprStart), exprLine, exprCol});
        interpolated = true;
        partLine = line_;
        partCol = col_;
        continue;
      }
      literal += advance();
    }

    parts.push_back(TokenPart{false, literal, partLine, partCol});

    Token token;
    token.type = Tok::Str;
    token.line = startLine;
    token.col = startCol;
    token.parts = std::move(parts);
    return token;
  }

  Token operatorToken() {
    int startLine = line_;
    int startCol = col_;
    size_t start = pos_;

    auto make = [&](Tok type, size_t length) {
      std::string text = src_.substr(start, length);
      for (size_t i = 0; i < length; ++i) advance();
      Token token;
      token.type = type;
      token.lexeme = std::move(text);
      token.line = startLine;
      token.col = startCol;
      return token;
    };

    char c = peek();
    char c1 = peek(1);
    char c2 = peek(2);

    switch (c) {
      case '(':
        return make(Tok::LParen, 1);
      case ')':
        return make(Tok::RParen, 1);
      case '{':
        return make(Tok::LBrace, 1);
      case '}':
        return make(Tok::RBrace, 1);
      case '[':
        return make(Tok::LBracket, 1);
      case ']':
        return make(Tok::RBracket, 1);
      case ',':
        return make(Tok::Comma, 1);
      case ';':
        return make(Tok::Semicolon, 1);
      case '?':
        if (c1 == '.') return make(Tok::QuestionDot, 2);
        if (c1 == '?' && c2 == '=') return make(Tok::QuestionQuestionEq, 3);
        if (c1 == '?') return make(Tok::QuestionQuestion, 2);
        return make(Tok::Question, 1);
      case ':':
        return make(Tok::Colon, 1);
      case '~':
        return make(Tok::Tilde, 1);
      case '.':
        if (c1 == '.' && c2 == '.') return make(Tok::Ellipsis, 3);
        if (c1 == '.' && c2 == '=') return make(Tok::DotDotEq, 3);
        if (c1 == '.') return make(Tok::DotDot, 2);
        return make(Tok::Dot, 1);
      case '+':
        if (c1 == '+') return make(Tok::PlusPlus, 2);
        if (c1 == '=') return make(Tok::PlusEq, 2);
        return make(Tok::Plus, 1);
      case '-':
        if (c1 == '-') return make(Tok::MinusMinus, 2);
        if (c1 == '=') return make(Tok::MinusEq, 2);
        return make(Tok::Minus, 1);
      case '*':
        if (c1 == '*' && c2 == '=') return make(Tok::StarStarEq, 3);
        if (c1 == '*') return make(Tok::StarStar, 2);
        if (c1 == '=') return make(Tok::StarEq, 2);
        return make(Tok::Star, 1);
      case '/':
        if (c1 == '=') return make(Tok::SlashEq, 2);
        return make(Tok::Slash, 1);
      case '%':
        if (c1 == '=') return make(Tok::PercentEq, 2);
        return make(Tok::Percent, 1);
      case '=':
        if (c1 == '=') return make(Tok::EqEq, 2);
        if (c1 == '>') return make(Tok::Arrow, 2);
        return make(Tok::Eq, 1);
      case '!':
        if (c1 == '=') return make(Tok::BangEq, 2);
        if (c1 == '!') return make(Tok::BangBang, 2);
        return make(Tok::Bang, 1);
      case '<':
        if (c1 == '=') return make(Tok::LtEq, 2);
        if (c1 == '<' && c2 == '=') return make(Tok::ShlEq, 3);
        if (c1 == '<') return make(Tok::Shl, 2);
        return make(Tok::Lt, 1);
      case '>':
        if (c1 == '=') return make(Tok::GtEq, 2);
        if (c1 == '>' && c2 == '=') return make(Tok::ShrEq, 3);
        if (c1 == '>') return make(Tok::Shr, 2);
        return make(Tok::Gt, 1);
      case '&':
        if (c1 == '&' && c2 == '=') return make(Tok::AmpAmpEq, 3);
        if (c1 == '&') return make(Tok::AmpAmp, 2);
        if (c1 == '=') return make(Tok::AmpEq, 2);
        return make(Tok::Amp, 1);
      case '|':
        if (c1 == '|' && c2 == '=') return make(Tok::PipePipeEq, 3);
        if (c1 == '|') return make(Tok::PipePipe, 2);
        if (c1 == '=') return make(Tok::PipeEq, 2);
        return make(Tok::Pipe, 1);
      case '^':
        if (c1 == '=') return make(Tok::CaretEq, 2);
        return make(Tok::Caret, 1);
      case '@':
        return make(Tok::At, 1);
      default:
        break;
    }

    error(std::string("unexpected character '") + c + "'", startLine, startCol);
  }
};

}  // namespace

std::vector<std::string> keywords() {
  std::vector<std::string> names;
  names.reserve(sizeof(kKeywords) / sizeof(kKeywords[0]));
  for (const auto& keyword : kKeywords) names.emplace_back(keyword.name);
  return names;
}

std::vector<Token> lex(const std::string& source, int startLine, int startCol, bool internal) {
  return Lexer(source, startLine, startCol, internal).run();
}

LexedSource lexWithTrivia(const std::string& source, int startLine, int startCol, bool internal) {
  Lexer lexer(source, startLine, startCol, internal);
  lexer.setCollectTrivia(true);
  LexedSource out;
  out.source = lexer.source();
  out.tokens = lexer.run();
  if (!out.tokens.empty() && out.tokens.back().is(Tok::Eof)) {
    out.trailing = std::move(out.tokens.back().leading);
    out.tokens.back().leading.clear();
  }
  return out;
}
