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

#define OSKEL_FRONTEND_C_ABI_VERSION 1

/* The version this library implements. */
int oskel_frontend_abi_version(void);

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

/* Releases a result handle. NULL is accepted. */
void oskel_frontend_result_free(oskel_frontend_result* result);

#ifdef __cplusplus
}
#endif

#endif /* OSKEL_FRONTEND_C_H */
