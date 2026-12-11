#pragma once

#include <string>
#include <unordered_map>

#include "frontend/ast.h"
#include "frontend/parser.h"

// The documentation model of one parsed module, as JSON (format version 1).
// Every declaration the parser keeps as metadata is emitted with its doc
// comment; the body is never compiled, so `oskel --docs-json` is a front-end
// query like `--list-tests`.
//
// `interfaces` is `Parser::declaredInterfaces()`, because an interface
// declaration erases to an empty block and survives only in the parser.
std::string docsJson(const std::string& path, const Stmt& program,
                     const std::unordered_map<std::string, Parser::InterfaceInfo>& interfaces,
                     const DocComment& moduleDoc = {});

// The annotations model of one parsed module, as JSON (format version 1).
// `annotations` is every `@interface` this module declared, with each field's
// default resolved to its constant value; `uses` is every `@Name(...)` applied
// to a top-level `fn`, `native fn`, `async fn`, `struct`, `class` or `enum`,
// with the declaration it targets and each argument's folded value. A processor
// (a project tool, an editor, `oskelp`) reads this instead of parsing Oskel
// again. Like `docsJson`, nothing is compiled and the bytecode is unaffected.
std::string annotationsJson(const std::string& path, const Stmt& program, const Parser& parser);
