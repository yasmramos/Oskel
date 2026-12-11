#pragma once

#include <string>

struct Bytecode;

// Renders the C header for a library build (PHASE 10.5): one prototype per
// `export fn` plus `oskel_module_init`, in declaration order, inside a
// C++-safe `extern "C"` block. It is the inverse of `bindgen`.
//
// `headerFile` names the file only to derive the include guard, so the same
// chunk renders the same prototypes whatever the header is called. The surface
// is the one the compiler validated for `export fn` (`int`, `double`, `bool`,
// `cstring`, `ptr` and `void`); a declaration outside it never reaches a
// library build, so the mapping is total.
std::string renderExportHeader(const Bytecode& bytecode, const std::string& headerFile);
