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
