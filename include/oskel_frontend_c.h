#ifndef OSKEL_FRONTEND_C_H
#define OSKEL_FRONTEND_C_H

/*
 * The C ABI over the Oskel front end.
 *
 * Oskel tooling (the language server first) is written in Oskel, but the
 * lexer, parser, type checker and formatter are C++. This header is the seam:
 * it exposes the operations a tool needs without leaking a C++ type, an AST
 * pointer or a std::string across the boundary.
 *
 * Every call returns an opaque result handle. Read its JSON with
 * oskel_frontend_result_json and release the handle with
 * oskel_frontend_result_free. A handle owns the text, so the pointer returned
 * by the reader is valid until the handle is freed. A call never throws across
 * the ABI; an internal failure is reported as {"ok":false,...} instead.
 *
 * The ABI is versioned. A breaking change to the JSON shape or the function
 * signatures bumps OSKEL_FRONTEND_C_ABI_VERSION and the library soname.
 */

#ifdef __cplusplus
extern "C" {
#endif

#define OSKEL_FRONTEND_C_ABI_VERSION 2

/* The version this library implements. */
int oskel_frontend_abi_version(void);

/* The engine version (`OSKEL_VERSION`), for `serverInfo.version`. */
const char* oskel_frontend_version(void);

/*
 * Checks `source` exactly as `oskel --check` does: lex, parse, compile the
 * bytecode and stop. `name` is the path used in diagnostics (default
 * "<lsp>"); `argv0` locates the shipped standard library and may be NULL.
 *
 * Answers:
 *   {"ok":true,"diagnostics":[{"severity":2,"line":1,"col":1,"message":"..."}]}
 *   {"ok":false,"diagnostics":[...,{"severity":1,...}]}
 *
 * Severity 1 is an error, 2 a warning.
 */
typedef struct oskel_frontend_result oskel_frontend_result;

/* Reads exactly `length` bytes from stdin; answers {"ok":true,"text":"..."}. */
oskel_frontend_result* oskel_frontend_read_stdin(int length);
oskel_frontend_result* oskel_frontend_check(const char* source, const char* name,
                                            const char* argv0);

/*
 * Formats `source` with the same formatter as `oskel-fmt` and `oskel fmt`.
 *
 * Answers:
 *   {"ok":true,"text":"<formatted source>"}
 *   {"ok":false,"line":1,"col":1,"message":"..."}
 *
 * A source that does not lex is reported, never rewritten.
 */
oskel_frontend_result* oskel_frontend_format(const char* source);

/* The NUL-terminated JSON owned by `result`, or NULL for a NULL handle. */
const char* oskel_frontend_result_json(const oskel_frontend_result* result);

/*
 * Completion candidates at a zero-based UTF-16 position:
 *   {"items":[{"label":"...","kind":3,"detail":"..."}]}
 */
oskel_frontend_result* oskel_frontend_complete(const char* source, const char* name, int line,
                                               int character);

/*
 * Signature help at a zero-based UTF-16 position inside a call:
 *   {"signatures":[{"label":"...","parameters":[{"label":"..."}]}],
 *    "activeSignature":0,"activeParameter":0}
 * or {"signatures":[]} when the cursor is not inside a resolvable call.
 */
oskel_frontend_result* oskel_frontend_signature_help(const char* source, const char* name, int line,
                                                     int character);

/*
 * Hover at a zero-based UTF-16 position:
 *   {"found":true,"contents":"...","range":{"start":...,"end":...}}
 * or {"found":false}.
 */
oskel_frontend_result* oskel_frontend_hover(const char* source, const char* name, int line,
                                            int character);

/*
 * Cross-file hover: the imported declaration's signature when the name resolves
 * through an import, otherwise the same answer as `oskel_frontend_hover`.
 *   {"found":true,"contents":"...","range":{"start":...,"end":...}}
 */
oskel_frontend_result* oskel_frontend_hover_project(const char* source, const char* name,
                                                    const char* argv0, int line, int character);

/*
 * Definition at a zero-based UTF-16 position:
 *   {"valid":true,"range":{"start":...,"end":...}} or {"valid":false}.
 */
oskel_frontend_result* oskel_frontend_definition(const char* source, const char* name, int line,
                                                 int character);

/*
 * Cross-file definition: resolves the name against the document's imports as
 * well as the document itself. `argv0` locates the shipped standard library.
 *   {"valid":true,"file":"/path/helper.oskl","range":{"start":...,"end":...}}
 * or {"valid":false}. A same-document declaration keeps the single-file answer.
 */
oskel_frontend_result* oskel_frontend_definition_project(const char* source, const char* name,
                                                         const char* argv0, int line,
                                                         int character);

/*
 * Rename preparation:
 *   {"valid":true,"placeholder":"...","range":...} or {"valid":false}.
 */
oskel_frontend_result* oskel_frontend_prepare_rename(const char* source, const char* name, int line,
                                                     int character);

/*
 * Rename at a zero-based UTF-16 position:
 *   {"valid":true,"locations":[{"start":...,"end":...}]}
 * or {"valid":false,"error":"..."}.
 */
oskel_frontend_result* oskel_frontend_rename(const char* source, const char* name, int line,
                                             int character, const char* new_name);

/*
 * Cross-file rename. An imported export is renamed in its defining module and
 * in every reference in the open document. The result groups edits by file:
 *   {"valid":true,"files":[{"file":"...","locations":[range,...]}]}
 * A same-document symbol keeps the single-file answer under the document's own
 * path. A reference in another loaded module makes the rename fail rather than
 * leave a stale name behind.
 */
oskel_frontend_result* oskel_frontend_prepare_rename_project(const char* source, const char* name,
                                                             const char* argv0, int line,
                                                             int character);
oskel_frontend_result* oskel_frontend_rename_project(const char* source, const char* name,
                                                     const char* argv0, int line, int character,
                                                     const char* new_name);

/*
 * Every reference to the symbol under the cursor, including the declaration
 * when `include_declaration` is non-zero. Answers the same
 * `{"valid":...,"files":[{"file":...,"locations":[...]}]}` shape as rename.
 */
oskel_frontend_result* oskel_frontend_references_project(const char* source, const char* name,
                                                         const char* argv0, int line, int character,
                                                         int include_declaration);

/*
 * The `textDocument/documentSymbol` outline: `{"symbols":[...]}` with nested
 * `children`, and LSP ranges. A document that does not parse has no symbols.
 */
oskel_frontend_result* oskel_frontend_document_symbols(const char* source, const char* name);

/*
 * Every occurrence of the symbol under the cursor in the open document, as
 * `{"highlights":[{"range":...,"kind":...}]}`. `kind` is the LSP
 * DocumentHighlightKind (1 Text, 2 Read, 3 Write).
 */
oskel_frontend_result* oskel_frontend_document_highlights(const char* source, const char* name,
                                                          int line, int character);

/*
 * Foldable regions: `{"ranges":[{"startLine":...,"endLine":...,"kind":...}]}`.
 * Lines are zero-based.
 */
oskel_frontend_result* oskel_frontend_folding_ranges(const char* source, const char* name);

/*
 * Workspace configuration for the `_project` queries. `module_root` overrides
 * the document's directory and `$OSKEL_MODULE_ROOT`; `packages_dir` overrides
 * `$OSKEL_PACKAGES`. An empty string (or NULL) clears that override and falls
 * back to the environment. One server owns one workspace.
 */
void oskel_frontend_set_project_config(const char* module_root, const char* packages_dir);

/*
 * Top-level declarations across every `.oskl` file under `root`, filtered by a
 * case-insensitive substring. Answers
 * `{"symbols":[{"name":...,"kind":...,"file":...,"range":...}]}`.
 */
oskel_frontend_result* oskel_frontend_workspace_symbols(const char* root, const char* query);

/* Releases a result handle. NULL is accepted. */
void oskel_frontend_result_free(oskel_frontend_result* result);

#ifdef __cplusplus
}
#endif

#endif /* OSKEL_FRONTEND_C_H */
