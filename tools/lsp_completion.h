#pragma once

#include <string>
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
  std::string label;
  std::string detail;
  int kind = Text;
};

// Completion candidates at `line`/`character`, both zero-based and `character`
// in UTF-16 code units. The candidates come from the document itself (top-level
// declarations, locals, parameters and, after a `.`, the members of a known
// type), the lexer's keyword table and a curated builtin list. A document that
// does not parse still yields the keywords and builtins, so completion works
// while the user is typing.
std::vector<Item> complete(const std::string& source, const std::string& name, int line,
                           int character);

}  // namespace lsp_completion
