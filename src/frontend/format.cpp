#include "frontend/format.h"

#include <algorithm>
#include <string>

#include "frontend/lexer.h"

namespace oskel_fmt {
namespace {

bool isKeyword(Tok type) {
  switch (type) {
    case Tok::Var:
    case Tok::Let:
    case Tok::Const:
    case Tok::Fn:
    case Tok::Async:
    case Tok::Await:
    case Tok::Spawn:
    case Tok::Yield:
    case Tok::If:
    case Tok::Else:
    case Tok::While:
    case Tok::Do:
    case Tok::For:
    case Tok::In:
    case Tok::Break:
    case Tok::Continue:
    case Tok::Return:
    case Tok::Import:
    case Tok::Switch:
    case Tok::Case:
    case Tok::Default:
    case Tok::Defer:
    case Tok::Struct:
    case Tok::Class:
    case Tok::Extends:
    case Tok::Super:
    case Tok::Interface:
    case Tok::Trait:
    case Tok::Implements:
    case Tok::Enum:
    case Tok::Native:
    case Tok::Export:
    case Tok::Extern:
    case Tok::Asm:
    case Tok::Try:
    case Tok::Catch:
      return true;
    default:
      return false;
  }
}

bool isValueEnd(Tok type) {
  switch (type) {
    case Tok::Ident:
    case Tok::Int:
    case Tok::Double:
    case Tok::Float:
    case Tok::Str:
    case Tok::True:
    case Tok::False:
    case Tok::Nil:
    case Tok::RParen:
    case Tok::RBracket:
    case Tok::RBrace:
      return true;
    default:
      return false;
  }
}

bool isDot(Tok type) { return type == Tok::Dot || type == Tok::QuestionDot; }

bool isBinary(Tok type) {
  switch (type) {
    case Tok::Plus:
    case Tok::Minus:
    case Tok::Star:
    case Tok::Slash:
    case Tok::Percent:
    case Tok::StarStar:
    case Tok::Eq:
    case Tok::EqEq:
    case Tok::BangEq:
    case Tok::Lt:
    case Tok::LtEq:
    case Tok::Gt:
    case Tok::GtEq:
    case Tok::AmpAmp:
    case Tok::PipePipe:
    case Tok::Amp:
    case Tok::Pipe:
    case Tok::Caret:
    case Tok::Shl:
    case Tok::Shr:
    case Tok::PlusEq:
    case Tok::MinusEq:
    case Tok::StarEq:
    case Tok::SlashEq:
    case Tok::PercentEq:
    case Tok::StarStarEq:
    case Tok::AmpEq:
    case Tok::PipeEq:
    case Tok::CaretEq:
    case Tok::ShlEq:
    case Tok::ShrEq:
    case Tok::Arrow:
    case Tok::QuestionQuestion:
    case Tok::QuestionQuestionEq:
    case Tok::In:
    case Tok::DotDot:
    case Tok::DotDotEq:
      return true;
    default:
      return false;
  }
}

bool isPrefixUpdate(Tok type, bool hasPrevious, Tok previous) {
  if (type != Tok::PlusPlus && type != Tok::MinusMinus) return false;
  return !(hasPrevious && isValueEnd(previous));
}

bool isPostfixUpdate(Tok type, bool hasPrevious, Tok previous) {
  if (type == Tok::BangBang) return true;
  // `...` is postfix in a variadic parameter (`rest...`) and prefix in a spread
  // (`[first, ...rest]`), so the token before it decides. Treating it as always
  // postfix rewrote a rest pattern to `[first,... rest]`.
  if (type == Tok::Ellipsis) return hasPrevious && isValueEnd(previous);
  if (type != Tok::PlusPlus && type != Tok::MinusMinus) return false;
  return hasPrevious && isValueEnd(previous);
}

bool isUnaryPrefix(Tok type, bool hasPrevious, Tok previous) {
  if (type == Tok::Bang || type == Tok::Tilde) return true;
  if (type != Tok::Minus && type != Tok::Plus) return false;
  if (!hasPrevious) return true;
  if (isBinary(previous) || isKeyword(previous)) return true;
  switch (previous) {
    case Tok::LParen:
    case Tok::LBracket:
    case Tok::LBrace:
    case Tok::Comma:
    case Tok::Semicolon:
    case Tok::Colon:
    case Tok::Question:
    case Tok::At:
      return true;
    default:
      return false;
  }
}

bool isExpressionStart(Tok type) {
  switch (type) {
    case Tok::Ident:
    case Tok::Int:
    case Tok::Double:
    case Tok::Float:
    case Tok::Str:
    case Tok::True:
    case Tok::False:
    case Tok::Nil:
    case Tok::LParen:
    case Tok::LBracket:
    case Tok::LBrace:
    case Tok::Minus:
    case Tok::Plus:
    case Tok::Bang:
    case Tok::Tilde:
    case Tok::At:
    case Tok::Fn:
    case Tok::Async:
    case Tok::Await:
    case Tok::Spawn:
    case Tok::Yield:
    case Tok::Super:
      return true;
    default:
      return false;
  }
}

// Whether a single space separates `previous` from `current` when they share a
// line. `spaceBefore` is what the source had immediately before `current`; it
// only decides the ambiguous cases (`{`, `}`, `:`, `?`), where forcing a style
// would rewrite maps, type annotations, ternaries or optional types wrongly.
bool needsSpace(Tok previous, Tok beforePrevious, bool hasPrevious, bool hasBeforePrevious,
                Tok current, bool spaceBefore, bool ternaryQuestion, bool ternaryColon) {
  if (!hasPrevious) return false;
  if (isDot(previous) || isDot(current)) return false;
  if (previous == Tok::LParen || previous == Tok::LBracket || previous == Tok::At) {
    return false;
  }
  if (isUnaryPrefix(previous, hasBeforePrevious, beforePrevious)) return false;
  if (isPrefixUpdate(previous, hasBeforePrevious, beforePrevious)) return false;
  if (current == Tok::Comma || current == Tok::Semicolon || current == Tok::RParen ||
      current == Tok::RBracket) {
    return false;
  }
  if (current == Tok::Colon) return ternaryColon;
  if (previous == Tok::Colon) return true;
  if (current == Tok::Question) return ternaryQuestion;
  // `<`/`>` are both comparisons and generic delimiters, and the two spellings
  // are the only thing that tells them apart (`Foo<T>` against `a < b`). Keep
  // the author's spacing instead of guessing; tightening a comparison is
  // harmless, but spacing a generic call changes how it parses.
  if (current == Tok::Lt || current == Tok::Gt || current == Tok::Shl || current == Tok::Shr) {
    return spaceBefore;
  }
  if (previous == Tok::Lt || previous == Tok::Gt || previous == Tok::Shl || previous == Tok::Shr) {
    return spaceBefore;
  }
  if (isPostfixUpdate(current, hasPrevious, previous)) return false;
  // A prefix `...` hugs the name it spreads (`[...rest]`).
  if (previous == Tok::Ellipsis) return false;
  if (current == Tok::RBrace) return spaceBefore;
  if (previous == Tok::LBrace) return spaceBefore;
  if (current == Tok::LBrace) {
    if (previous == Tok::Comma || previous == Tok::Colon) return true;
    return !(previous == Tok::LParen || previous == Tok::LBracket || previous == Tok::LBrace ||
             previous == Tok::At || isUnaryPrefix(previous, hasBeforePrevious, beforePrevious));
  }
  if (current == Tok::LParen) return !isValueEnd(previous);
  if (current == Tok::LBracket) return !isValueEnd(previous);
  if (previous == Tok::Comma || previous == Tok::Semicolon) return true;
  if (isBinary(previous) || isBinary(current)) {
    if (previous == Tok::DotDot || previous == Tok::DotDotEq || current == Tok::DotDot ||
        current == Tok::DotDotEq) {
      return false;
    }
    return true;
  }
  if (isKeyword(previous) || isKeyword(current)) return true;
  return true;
}

int newlineCount(const std::string& text) {
  int count = 0;
  for (char c : text) {
    if (c == '\n') ++count;
  }
  return count;
}

class Emitter {
 public:
  void newline(int count) {
    if (output_.empty()) return;
    if (!lineStart_) {
      output_ += '\n';
      lineStart_ = true;
    }
    if (count >= 2 && !(output_.size() >= 2 && output_[output_.size() - 2] == '\n')) {
      output_ += '\n';
    }
  }

  void lineBreak() {
    output_ += '\n';
    lineStart_ = true;
  }

  void indentBy(int level) {
    if (!lineStart_) return;
    output_.append(static_cast<size_t>(level * 2), ' ');
    lineStart_ = false;
  }

  void indentTo() { indentBy(indent_); }

  void text(const std::string& value) { output_ += value; }

  void openBrace() { ++indent_; }
  void closeBrace() { indent_ = std::max(0, indent_ - 1); }

  bool lineStart() const { return lineStart_; }
  int indent() const { return indent_; }
  const std::string& output() const { return output_; }
  std::string take() { return std::move(output_); }

  void trimTrailing() {
    while (!output_.empty()) {
      const char c = output_.back();
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        output_.pop_back();
      } else {
        break;
      }
    }
  }

 private:
  std::string output_;
  int indent_ = 0;
  bool lineStart_ = true;
};

void emitTrivia(Emitter& emitter, const LexedSource& lexed, const Trivia& trivia,
                bool& spaceBefore) {
  switch (trivia.kind) {
    case Trivia::Kind::Shebang: {
      emitter.text(lexed.source.substr(trivia.offset, trivia.length));
      emitter.lineBreak();
      spaceBefore = false;
      return;
    }
    case Trivia::Kind::Whitespace: {
      const int newlines = newlineCount(lexed.source.substr(trivia.offset, trivia.length));
      if (newlines == 0) {
        spaceBefore = true;
      } else {
        emitter.newline(newlines);
        spaceBefore = false;
      }
      return;
    }
    case Trivia::Kind::LineComment: {
      if (emitter.lineStart()) {
        emitter.indentTo();
      } else if (spaceBefore) {
        emitter.text(" ");
      }
      emitter.text(lexed.source.substr(trivia.offset, trivia.length));
      emitter.lineBreak();
      spaceBefore = false;
      return;
    }
    case Trivia::Kind::BlockComment: {
      if (emitter.lineStart()) {
        emitter.indentTo();
      } else if (spaceBefore) {
        emitter.text(" ");
      }
      emitter.text(lexed.source.substr(trivia.offset, trivia.length));
      spaceBefore = false;
      return;
    }
  }
}

}  // namespace

std::string formatSource(const std::string& source) {
  const LexedSource lexed = lexWithTrivia(source);
  Emitter emitter;

  bool hasPrevious = false;
  Tok previous = Tok::Eof;
  Tok beforePrevious = Tok::Eof;
  bool hasBeforePrevious = false;
  bool spaceBefore = false;
  int ternaryDepth = 0;

  for (size_t index = 0; index < lexed.tokens.size(); ++index) {
    const Token& token = lexed.tokens[index];
    if (token.type == Tok::Eof) break;
    for (const Trivia& trivia : token.leading) {
      emitTrivia(emitter, lexed, trivia, spaceBefore);
    }

    const Tok nextType = index + 1 < lexed.tokens.size() ? lexed.tokens[index + 1].type : Tok::Eof;

    // `?` is the ternary operator and also the optional-type suffix (`int?`).
    // A space before it means ternary; without one, the token after it decides:
    // an expression starts a ternary branch, while `=`, `,`, `)`, `]`, `}`,
    // `;`, `=>` or `>` continue a type. After a map/type `:` with no space the
    // source is a type annotation, so it stays optional. A ternary's `:` then
    // takes spaces, while a type annotation, a map key and a `case` label keep
    // `key:` tight; the source's own spacing is the disambiguator, so the
    // formatter never guesses from a grammar it does not have.
    const bool ternaryQuestion =
        token.type == Tok::Question &&
        (spaceBefore || (previous != Tok::Colon && isExpressionStart(nextType)));
    if (ternaryQuestion) ++ternaryDepth;
    const bool ternaryColon = token.type == Tok::Colon && ternaryDepth > 0;
    if (ternaryColon) --ternaryDepth;

    const std::string raw = lexed.source.substr(token.offset, token.length);
    if (emitter.lineStart()) {
      const int indent =
          token.type == Tok::RBrace ? std::max(0, emitter.indent() - 1) : emitter.indent();
      emitter.indentBy(indent);
      emitter.text(raw);
    } else {
      if (needsSpace(previous, beforePrevious, hasPrevious, hasBeforePrevious, token.type,
                     spaceBefore, ternaryQuestion, ternaryColon)) {
        emitter.text(" ");
      }
      emitter.text(raw);
    }

    if (token.type == Tok::LBrace) {
      emitter.openBrace();
    } else if (token.type == Tok::RBrace) {
      emitter.closeBrace();
    }

    beforePrevious = previous;
    hasBeforePrevious = hasPrevious;
    previous = token.type;
    hasPrevious = true;
    spaceBefore = false;
  }

  for (const Trivia& trivia : lexed.trailing) {
    emitTrivia(emitter, lexed, trivia, spaceBefore);
  }

  emitter.trimTrailing();
  if (!emitter.output().empty()) emitter.text("\n");
  return emitter.take();
}

}  // namespace oskel_fmt
