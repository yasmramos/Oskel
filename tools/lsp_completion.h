#pragma once

#include <string>
#include <utility>
#include <vector>

namespace lsp_completion {

// The LSP `CompletionItemKind` values this server uses.
enum Kind : int {
  Text = 1,
  Method = 2,
  Function = 3,
  Constructor = 4,
  Field = 5,
  Variable = 6,
  Class = 7,
  Interface = 8,
  Module = 9,
  Property = 10,
  Unit = 11,
  Value = 12,
  Enum = 13,
  Keyword = 14,
  Snippet = 15,
  Color = 16,
  File = 17,
  Reference = 18,
  Folder = 19,
  EnumMember = 20,
  Constant = 21,
  Struct = 22,
  Event = 23,
  Operator = 24,
  TypeParameter = 25,
};

struct Item {
  Item() = default;
  Item(std::string name, std::string type, int itemKind)
      : label(std::move(name)), detail(std::move(type)), kind(itemKind) {}

  std::string label;
  std::string detail;
  int kind = Text;
  // Declaration position, 1-based, or 0 when the item has no source location
  // (a built-in method, a keyword). `role` is "local", "parameter", "field",
  // "method" or "enum member"; hover uses it to name the declaration kind.
  int line = 0;
  int col = 0;
  std::string role;
  std::string owner;
  // Parameter labels of a callable member, in declaration order. Empty for a
  // field, an enum member and a built-in method whose signature is not known.
  std::vector<std::string> parameters;
};

// One public top-level declaration of a module, for cross-file navigation.
// `line`/`col` are 1-based declaration-name positions, like the lexer's.
struct Export {
  std::string name;
  std::string detail;
  int kind = Text;
  int line = 0;
  int col = 0;
};

// The public top-level names of a module: functions, classes, structs, enums,
// annotations, constants and `extern` declarations, with private names
// (`_`/`$`/`__oskel`) omitted. A module that does not parse has no exports.
std::vector<Export> exports(const std::string& source, const std::string& name);

// A zero-based LSP range.
struct Location {
  int line = 0;
  int col = 0;
  int endLine = 0;
  int endCol = 0;
  bool valid = false;
};

// One node of the `textDocument/documentSymbol` outline. `kind` is the LSP
// `SymbolKind`, not a `CompletionItemKind`.
struct DocumentSymbol {
  std::string name;
  std::string detail;
  int kind = 0;
  Location range;
  Location selectionRange;
  std::vector<DocumentSymbol> children;
};

// Maps a `CompletionItemKind` to the LSP `SymbolKind` used by workspace and
// document symbols.
int symbolKind(int completionKind);

// The full outline of a document: every top-level declaration, private names
// included, with class/struct/enum members as children.
std::vector<DocumentSymbol> documentSymbols(const std::string& source, const std::string& name);

// One `textDocument/foldingRange` result. Lines are zero-based, like LSP.
struct FoldingRange {
  int startLine = 0;
  int endLine = 0;
  std::string kind;
};

// Foldable regions: a multi-line brace block and a run of consecutive imports.
// Uses the lexer rather than the parser, so a document with a syntax error still
// folds.
std::vector<FoldingRange> foldingRanges(const std::string& source, const std::string& name);

struct Hover {
  bool found = false;
  std::string contents;
  Location range;
};

struct RenameTarget {
  bool valid = false;
  std::string placeholder;
  Location range;
};

struct RenameResult {
  bool valid = false;
  std::string error;
  std::vector<Location> locations;
};

// One `textDocument/documentHighlight` result. `kind` is the LSP
// `DocumentHighlightKind`: 1 Text, 2 Read, 3 Write.
struct DocumentHighlight {
  Location range;
  int kind = 1;
};

struct SignatureParameter {
  std::string label;
};

struct Signature {
  std::string label;
  std::vector<SignatureParameter> parameters;
};

struct SignatureHelp {
  bool valid = false;
  std::vector<Signature> signatures;
  int activeSignature = 0;
  int activeParameter = 0;
};

// Completion candidates at `line`/`character`, both zero-based and `character`
// in UTF-16 code units. The candidates come from the document itself (top-level
// declarations, locals, parameters and, after a `.`, the members of a known
// type), the lexer's keyword table and a curated builtin list. A document that
// does not parse still yields the keywords and builtins, so completion works
// while the user is typing.
std::vector<Item> complete(const std::string& source, const std::string& name, int line,
                           int character);

// The declaration under the cursor, or an empty result when the cursor is not
// on a name this server can resolve. `line`/`character` are zero-based and
// `character` is in UTF-16 code units, like every LSP position.
Hover hover(const std::string& source, const std::string& name, int line, int character);
Location definition(const std::string& source, const std::string& name, int line, int character);
RenameTarget prepareRename(const std::string& source, const std::string& name, int line,
                           int character);
RenameResult rename(const std::string& source, const std::string& name, int line, int character,
                    const std::string& newName);

// Every reference to the symbol under the cursor, including its declaration.
RenameResult references(const std::string& source, const std::string& name, int line,
                        int character);

// Every occurrence of the symbol under the cursor in the open document,
// classified as a read, a write or neutral text. Uses the same resolver and
// refusals as references, so an unknown or shadowed symbol answers nothing.
std::vector<DocumentHighlight> documentHighlights(const std::string& source,
                                                  const std::string& name, int line, int character);

// Signature help for the call whose argument list contains the cursor. The
// callee is resolved from the token before the innermost unmatched `(`; a
// member call resolves its receiver through the same type index as completion
// and hover. The active parameter is the count of top-level commas before the
// cursor. An unknown callee, a control-flow parenthesis and a function
// declaration answer an empty result.
SignatureHelp signatureHelp(const std::string& source, const std::string& name, int line,
                            int character);

}  // namespace lsp_completion
