#pragma once

#include <string>

#include "frontend/ast.h"

// The two canonical text forms a component migration is compared across
// (docs/selfhost.md). Both are front-end output: nothing here lowers, compiles
// or runs a program, and `--dump-tokens`/`--dump-ast` are the only callers.

// Escapes `text` for a dump: printable ASCII stands for itself and every other
// byte becomes `\xNN`, so a value never carries a tab or a newline and the
// escaping is byte-exact. One owner, because the token dump and the AST dump
// must escape the same way: a second copy is how the two would drift.
std::string dumpEscape(const std::string& text);

// Appends one token line of `--dump-tokens`: `line:col`, kind, lexeme, then the
// literal payload the token carries (`int=`, `neg=1`, `bits=`), its string
// parts (`parts=`, `part=lit|expr:line:col:text`) and its doc comments
// (`doc=`, `filedoc=`). Tab-separated, newline-terminated.
void appendTokenDump(const Token& token, std::string& out);

// The canonical text form of a parsed program.
//
// One line per node: the node's **path** from the root, its kind (the AST
// struct's own name) and its scalar fields as `name=value`, tab-separated. A
// child is a line of its own, at `<path>.<field>` (or `<path>.<field>.<i>` for
// a list), so a difference names the exact place it sits without a second tool.
//
// The rules that make two implementations comparable:
//
// - **Pre-order, declaration order.** A node prints itself, then its children in
//   the order the AST declares them. Nothing is sorted: sorting would hide the
//   order the parser produced.
// - **Every field of the node's kind is printed, always**, empty (`alias=`) and
//   false (`safe=0`) included; an omitted field and a field that fell back to
//   its default would otherwise be indistinguishable. A doc comment is optional
//   metadata and prints only when the source carried one (`doc=` with its text,
//   `docAt=` with `line:col`) -- a declaration without one prints neither.
// - **An absent child prints no line.** An `IfStmt` with no `else` has no
//   `-.else` line, which is how "no else" differs from "an empty block" -- and
//   an empty block does print, as a `BlockStmt` with no children.
// - **A type is one string**, `describeType`'s spelling (`int`, `string?`,
//   `int | string`, `Box<int>`, `fn(int): int`), so a port builds the same text
//   instead of re-deriving a tree from the same fields.
// - **A list of names is one field**, comma-joined (`names=sqrt,pow`), because
//   an identifier cannot contain a comma.
// - **A literal carries its payload, not its spelling.** `int`, `float` and
//   `double` travel as a bit pattern, so two values that print alike are still
//   told apart.
//
// - **A hole is named, never dropped.** A block that holds a null statement
//   prints `<path>.stmt.<i><TAB>Null` and the walk continues. The parser is not
//   supposed to leave one behind; it is what a teardown that emptied a block
//   another owner still held used to do (`LambdaExpr` above), and a hole that
//   stayed silent would let a port reproduce a shorter list and still match.
//
// Positions are the parser's: `at=line:col` is the node's own position, and an
// operator node carries its operator's position separately (`opAt=`) because a
// diagnostic about an operator must not depend on the wrapper's position. A
// `LambdaExpr`'s body block has no position of its own, so it prints the
// lambda's.
std::string astDump(const Stmt& program);
