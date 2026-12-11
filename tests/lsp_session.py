#!/usr/bin/env python3
"""Drive oskel-lsp over a scripted JSON-RPC session.

Usage: lsp_session.py <path-to-oskel-lsp>

The test opens a document with a parse error, checks the diagnostic, replaces
it with a valid document, checks the diagnostics clear, asks for formatting and
checks the edit, then shuts the server down.
"""

import json
import pathlib
import subprocess
import sys
import tempfile

FAILURES = []


def check(condition, message):
    if not condition:
        FAILURES.append(message)


class Client:
    def __init__(self, binary):
        self.process = subprocess.Popen(
            [binary, "--stdio"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )

    def send(self, message):
        body = json.dumps(message, separators=(",", ":")).encode("utf-8")
        self.process.stdin.write(b"Content-Length: %d\r\n\r\n" % len(body))
        self.process.stdin.write(body)
        self.process.stdin.flush()

    def read(self):
        headers = {}
        while True:
            line = self.process.stdout.readline()
            if not line:
                raise RuntimeError("the server closed its stdout")
            line = line.decode("utf-8").strip()
            if not line:
                break
            name, _, value = line.partition(":")
            headers[name.strip().lower()] = value.strip()
        length = int(headers["content-length"])
        body = self.process.stdout.read(length)
        if len(body) != length:
            raise RuntimeError("short message body")
        return json.loads(body.decode("utf-8"))

    def wait_for(self, predicate, what):
        for _ in range(20):
            message = self.read()
            if predicate(message):
                return message
        raise RuntimeError("no message for " + what)

    def close(self):
        try:
            self.process.stdin.close()
        except OSError:
            pass
        try:
            return self.process.wait(timeout=10)
        except subprocess.TimeoutExpired:
            self.process.kill()
            return None


def main():
    binary = sys.argv[1]
    uri = "file:///tmp/oskel-lsp-session/main.oskl"
    cross_dir = tempfile.TemporaryDirectory(prefix="oskel-lsp-cross-")
    cross_root = pathlib.Path(cross_dir.name)
    helper_source = (
        "fn greet(name: string): string {\n"
        '  return "Hello, " + name;\n'
        "}\n"
        "\n"
        "const answer: int = 42;\n"
    )
    (cross_root / "helper.oskl").write_text(helper_source, encoding="utf-8")
    helper_uri = (cross_root / "helper.oskl").as_uri()
    cross_source = (
        "import helper;\n"
        "import { answer } from helper;\n"
        "\n"
        "fn main(): void {\n"
        '  print(helper.greet("world"));\n'
        "  print(answer);\n"
        "}\n"
    )
    (cross_root / "main.oskl").write_text(cross_source, encoding="utf-8")
    cross_uri = (cross_root / "main.oskl").as_uri()
    client = Client(binary)
    try:
        client.send(
            {
                "jsonrpc": "2.0",
                "id": 1,
                "method": "initialize",
                "params": {
                    "capabilities": {},
                    "rootUri": pathlib.Path(cross_dir.name).as_uri(),
                    "initializationOptions": {
                        "oskel": {"packagesDir": str(pathlib.Path(cross_dir.name) / "packages")}
                    },
                },
            }
        )
        response = client.wait_for(lambda m: m.get("id") == 1, "initialize")
        capabilities = response.get("result", {}).get("capabilities", {})
        check(capabilities.get("documentFormattingProvider") is True, "formatting provider")
        check(capabilities.get("textDocumentSync", {}).get("change") == 2, "incremental sync")
        check(response["result"]["serverInfo"]["name"] == "oskel-lsp", "server name")
        completion = capabilities.get("completionProvider", {})
        triggers = completion.get("triggerCharacters", [])
        check("." in triggers and "@" in triggers, "completion triggers")
        check(completion.get("resolveProvider") is False, "completion resolve provider")
        check(capabilities.get("hoverProvider") is True, "hover provider")
        check(capabilities.get("definitionProvider") is True, "definition provider")
        check(capabilities.get("referencesProvider") is True, "references provider")
        check(capabilities.get("documentSymbolProvider") is True, "document symbol provider")
        check(capabilities.get("documentHighlightProvider") is True, "document highlight provider")
        check(capabilities.get("foldingRangeProvider") is True, "folding range provider")
        check(capabilities.get("workspaceSymbolProvider") is True, "workspace symbol provider")
        check(
            capabilities.get("renameProvider", {}).get("prepareProvider") is True,
            "rename provider",
        )
        signature = capabilities.get("signatureHelpProvider", {})
        signature_triggers = signature.get("triggerCharacters", [])
        check("(" in signature_triggers and "," in signature_triggers, "signature triggers")

        client.send({"jsonrpc": "2.0", "method": "initialized", "params": {}})

        broken = "fn main(): void {\n  let x = ;\n}\n"
        client.send(
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didOpen",
                "params": {
                    "textDocument": {
                        "uri": uri,
                        "languageId": "oskel",
                        "version": 1,
                        "text": broken,
                    }
                },
            }
        )
        published = client.wait_for(
            lambda m: m.get("method") == "textDocument/publishDiagnostics", "diagnostics"
        )
        diagnostics = published["params"]["diagnostics"]
        check(published["params"]["uri"] == uri, "diagnostic uri")
        check(len(diagnostics) == 1, "one parse diagnostic")
        if diagnostics:
            check(diagnostics[0]["severity"] == 1, "parse diagnostic is an error")
            check(diagnostics[0]["range"]["start"]["line"] == 1, "diagnostic line")
            check(diagnostics[0]["message"] != "", "diagnostic message")

        valid = "fn main(): void {\n  print(1);\n}\n"
        client.send(
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didChange",
                "params": {
                    "textDocument": {"uri": uri, "version": 2},
                    "contentChanges": [{"text": valid}],
                },
            }
        )
        published = client.wait_for(
            lambda m: m.get("method") == "textDocument/publishDiagnostics", "clean diagnostics"
        )
        check(published["params"]["diagnostics"] == [], "valid document has no diagnostics")

        incremental = "fn main( ) : void{\n  let total: int=1;\n}\n"
        client.send(
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didChange",
                "params": {
                    "textDocument": {"uri": uri, "version": 200},
                    "contentChanges": [{"text": incremental}],
                },
            }
        )
        client.wait_for(
            lambda m: m.get("method") == "textDocument/publishDiagnostics",
            "incremental base diagnostics",
        )
        client.send(
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didChange",
                "params": {
                    "textDocument": {"uri": uri, "version": 201},
                    "contentChanges": [
                        {
                            "range": {
                                "start": {"line": 1, "character": 6},
                                "end": {"line": 1, "character": 11},
                            },
                            "text": "value",
                        }
                    ],
                },
            }
        )
        published = client.wait_for(
            lambda m: m.get("method") == "textDocument/publishDiagnostics",
            "incremental replacement diagnostics",
        )
        check(published["params"]["diagnostics"] == [], "incremental replacement is valid")
        client.send(
            {
                "jsonrpc": "2.0",
                "id": 200,
                "method": "textDocument/formatting",
                "params": {
                    "textDocument": {"uri": uri},
                    "options": {"tabSize": 2, "insertSpaces": True},
                },
            }
        )
        response = client.wait_for(lambda m: m.get("id") == 200, "incremental formatting")
        edits = response.get("result")
        check(
            isinstance(edits, list)
            and edits
            and "let value: int = 1;" in edits[0]["newText"],
            "incremental replacement reaches the document",
        )

        unicode_source = "// 😀\nfn main( ) : void{\n}\n"
        client.send(
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didChange",
                "params": {
                    "textDocument": {"uri": uri, "version": 202},
                    "contentChanges": [{"text": unicode_source}],
                },
            }
        )
        client.wait_for(
            lambda m: m.get("method") == "textDocument/publishDiagnostics",
            "unicode base diagnostics",
        )
        client.send(
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didChange",
                "params": {
                    "textDocument": {"uri": uri, "version": 203},
                    "contentChanges": [
                        {
                            "range": {
                                "start": {"line": 0, "character": 5},
                                "end": {"line": 0, "character": 5},
                            },
                            "text": "ok",
                        }
                    ],
                },
            }
        )
        client.wait_for(
            lambda m: m.get("method") == "textDocument/publishDiagnostics",
            "unicode insertion diagnostics",
        )
        client.send(
            {
                "jsonrpc": "2.0",
                "id": 201,
                "method": "textDocument/formatting",
                "params": {
                    "textDocument": {"uri": uri},
                    "options": {"tabSize": 2, "insertSpaces": True},
                },
            }
        )
        response = client.wait_for(lambda m: m.get("id") == 201, "unicode formatting")
        edits = response.get("result")
        check(
            isinstance(edits, list) and edits and "// 😀ok" in edits[0]["newText"],
            "incremental insertion uses UTF-16 columns",
        )

        warning = (
            "@MustUse\n"
            "fn f(): int {\n"
            "  return 1;\n"
            "}\n"
            "\n"
            "fn main(): void {\n"
            "  f();\n"
            "}\n"
        )
        client.send(
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didChange",
                "params": {
                    "textDocument": {"uri": uri, "version": 3},
                    "contentChanges": [{"text": warning}],
                },
            }
        )
        published = client.wait_for(
            lambda m: m.get("method") == "textDocument/publishDiagnostics", "warning diagnostics"
        )
        diagnostics = published["params"]["diagnostics"]
        check(len(diagnostics) == 1, "one warning")
        if diagnostics:
            check(diagnostics[0]["severity"] == 2, "warning severity")
            check("@MustUse" in diagnostics[0]["message"], "warning message")

        messy = "fn main( ) : void{\nlet  x=1;\nprint( x ) ;\n}\n"
        client.send(
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didChange",
                "params": {
                    "textDocument": {"uri": uri, "version": 4},
                    "contentChanges": [{"text": messy}],
                },
            }
        )
        client.wait_for(
            lambda m: m.get("method") == "textDocument/publishDiagnostics", "messy diagnostics"
        )

        client.send(
            {
                "jsonrpc": "2.0",
                "id": 2,
                "method": "textDocument/formatting",
                "params": {
                    "textDocument": {"uri": uri},
                    "options": {"tabSize": 2, "insertSpaces": True},
                },
            }
        )
        response = client.wait_for(lambda m: m.get("id") == 2, "formatting")
        edits = response.get("result")
        check(isinstance(edits, list) and len(edits) == 1, "one formatting edit")
        if edits:
            formatted = edits[0]["newText"]
            check("fn main(): void {\n  let x = 1;\n  print(x);\n}" in formatted, "formatted text")
            check(edits[0]["range"]["start"] == {"line": 0, "character": 0}, "edit starts at 0:0")

        completions = (
            "struct Point {\n"
            "  x: int;\n"
            "  y: int;\n"
            "}\n"
            "\n"
            "@MustUse\n"
            "fn helper(value: int): int {\n"
            "  return value;\n"
            "}\n"
            "\n"
            "fn main(): void {\n"
            "  let p: Point = Point { x: 1, y: 2 };\n"
            "  let total: int = 0;\n"
            "  print(helper(1));\n"
            "  print(p.x);\n"
            "}\n"
        )
        client.send(
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didChange",
                "params": {
                    "textDocument": {"uri": uri, "version": 5},
                    "contentChanges": [{"text": completions}],
                },
            }
        )
        client.wait_for(
            lambda m: m.get("method") == "textDocument/publishDiagnostics",
            "completion diagnostics",
        )

        def completion_labels(request_id, line, character):
            client.send(
                {
                    "jsonrpc": "2.0",
                    "id": request_id,
                    "method": "textDocument/completion",
                    "params": {
                        "textDocument": {"uri": uri},
                        "position": {"line": line, "character": character},
                    },
                }
            )
            response = client.wait_for(lambda m: m.get("id") == request_id, "completion")
            result = response.get("result", {})
            return {item.get("label") for item in result.get("items", [])}

        check("total" in completion_labels(10, 12, 9), "local completion")
        check({"x", "y"}.issubset(completion_labels(11, 14, 10)), "member completion")
        check("helper" in completion_labels(12, 13, 11), "function completion")
        check("print" in completion_labels(13, 13, 5), "builtin completion")
        check("Point" in completion_labels(14, 11, 12), "type completion")
        check(
            {"MustUse", "Deprecated", "Test", "Public"}.issubset(completion_labels(15, 5, 1)),
            "annotation completion",
        )

        client.send(
            {
                "jsonrpc": "2.0",
                "id": 95,
                "method": "textDocument/documentSymbol",
                "params": {"textDocument": {"uri": uri}},
            }
        )
        response = client.wait_for(lambda m: m.get("id") == 95, "document symbols")
        symbols = response.get("result")
        check(isinstance(symbols, list), "document symbols are an array")
        if isinstance(symbols, list):
            by_name = {symbol["name"]: symbol for symbol in symbols}
            check({"Point", "helper", "main"}.issubset(by_name), "document symbol names")
            point = by_name.get("Point", {})
            check(point.get("kind") == 23, "struct symbol kind")
            check(
                {child["name"] for child in point.get("children", [])} == {"x", "y"},
                "struct fields are children",
            )
            check(by_name.get("helper", {}).get("kind") == 12, "function symbol kind")

        client.send(
            {
                "jsonrpc": "2.0",
                "id": 97,
                "method": "textDocument/documentHighlight",
                "params": {
                    "textDocument": {"uri": uri},
                    "position": {"line": 13, "character": 11},
                },
            }
        )
        response = client.wait_for(lambda m: m.get("id") == 97, "document highlights")
        highlights = response.get("result")
        check(isinstance(highlights, list) and highlights, "document highlights are an array")
        if isinstance(highlights, list):
            check(
                any(
                    entry["range"]["start"]["line"] == 6 and entry["kind"] == 3
                    for entry in highlights
                ),
                "declaration is a write highlight",
            )
            check(
                any(
                    entry["range"]["start"]["line"] == 13 and entry["kind"] == 2
                    for entry in highlights
                ),
                "call is a read highlight",
            )

        client.send(
            {
                "jsonrpc": "2.0",
                "id": 96,
                "method": "textDocument/foldingRange",
                "params": {"textDocument": {"uri": uri}},
            }
        )
        response = client.wait_for(lambda m: m.get("id") == 96, "folding ranges")
        ranges = response.get("result")
        check(isinstance(ranges, list) and ranges, "folding ranges are an array")
        if isinstance(ranges, list):
            check(
                any(
                    entry.get("startLine") == 0
                    and entry.get("endLine") == 2
                    and entry.get("kind") == "region"
                    for entry in ranges
                ),
                "struct block folds",
            )

        def request(request_id, method, line, character, extra=None):
            params = {
                "textDocument": {"uri": uri},
                "position": {"line": line, "character": character},
            }
            if extra is not None:
                params.update(extra)
            client.send(
                {
                    "jsonrpc": "2.0",
                    "id": request_id,
                    "method": method,
                    "params": params,
                }
            )
            return client.wait_for(lambda m: m.get("id") == request_id, method)

        def hover_text(request_id, line, character):
            result = request(request_id, "textDocument/hover", line, character).get("result")
            if not isinstance(result, dict):
                return ""
            return result.get("contents", {}).get("value", "")

        def definition_start(request_id, line, character):
            result = request(
                request_id, "textDocument/definition", line, character
            ).get("result")
            if not isinstance(result, list) or not result:
                return None
            return result[0]["range"]["start"]

        def signature_result(request_id, line, character):
            return request(
                request_id, "textDocument/signatureHelp", line, character
            ).get("result")

        def request_in(request_id, method, document_uri, line, character):
            client.send(
                {
                    "jsonrpc": "2.0",
                    "id": request_id,
                    "method": method,
                    "params": {
                        "textDocument": {"uri": document_uri},
                        "position": {"line": line, "character": character},
                    },
                }
            )
            return client.wait_for(lambda m: m.get("id") == request_id, method)

        def definition_at(request_id, document_uri, line, character):
            result = request_in(
                request_id, "textDocument/definition", document_uri, line, character
            ).get("result")
            if not isinstance(result, list) or not result:
                return None
            return result[0]

        def references_at(request_id, document_uri, line, character, include=True):
            client.send(
                {
                    "jsonrpc": "2.0",
                    "id": request_id,
                    "method": "textDocument/references",
                    "params": {
                        "textDocument": {"uri": document_uri},
                        "position": {"line": line, "character": character},
                        "context": {"includeDeclaration": include},
                    },
                }
            )
            response = client.wait_for(lambda m: m.get("id") == request_id, "references")
            return response.get("result")

        def rename_at(request_id, document_uri, line, character, new_name):
            client.send(
                {
                    "jsonrpc": "2.0",
                    "id": request_id,
                    "method": "textDocument/rename",
                    "params": {
                        "textDocument": {"uri": document_uri},
                        "position": {"line": line, "character": character},
                        "newName": new_name,
                    },
                }
            )
            response = client.wait_for(lambda m: m.get("id") == request_id, "rename")
            result = response.get("result")
            if not isinstance(result, dict):
                return response.get("error", {})
            return result.get("changes", {})

        def rename_edits(request_id, line, character, new_name):
            response = request(
                request_id,
                "textDocument/rename",
                line,
                character,
                {"newName": new_name},
            )
            result = response.get("result")
            if not isinstance(result, dict):
                return response.get("error", {})
            return result.get("changes", {}).get(uri, [])

        signature = signature_result(70, 13, 15)
        check(isinstance(signature, dict), "signature help inside a call")
        if isinstance(signature, dict):
            signatures = signature.get("signatures", [])
            check(len(signatures) == 1, "one signature")
            if signatures:
                check("fn helper(value: int): int" in signatures[0]["label"], "signature label")
                check(
                    [parameter["label"] for parameter in signatures[0]["parameters"]]
                    == ["value: int"],
                    "signature parameters",
                )
            check(signature.get("activeParameter") == 0, "first active parameter")
        check(signature_result(71, 6, 12) is None, "no signature in a declaration")
        check(signature_result(72, 10, 3) is None, "no signature outside a call")

        check("fn helper(value: int): int" in hover_text(20, 13, 9), "hover on a function")
        check(
            definition_start(21, 13, 9) == {"line": 6, "character": 3},
            "definition of a function",
        )
        check("field x: int" in hover_text(22, 14, 10), "hover on a field")
        check(
            definition_start(23, 14, 10) == {"line": 1, "character": 2},
            "definition of a field",
        )
        check("local total: int" in hover_text(24, 12, 7), "hover on a local")
        check(
            definition_start(25, 12, 7) == {"line": 12, "character": 6},
            "definition of a local",
        )
        check("struct Point" in hover_text(26, 11, 10), "hover on a type")
        check(
            definition_start(27, 11, 10) == {"line": 0, "character": 7},
            "definition of a type",
        )
        check("keyword `fn`" in hover_text(28, 10, 1), "hover on a keyword")
        check(definition_start(29, 10, 1) is None, "no definition for a keyword")
        check("builtin `print`" in hover_text(30, 13, 3), "hover on a builtin")
        check(
            request(31, "textDocument/prepareRename", 13, 9).get("result", {}).get(
                "placeholder"
            )
            == "helper",
            "prepare rename",
        )
        helper_edits = rename_edits(32, 13, 9, "assist")
        check(
            sorted(edit["range"]["start"]["line"] for edit in helper_edits) == [6, 13],
            "rename a function",
        )
        local_references = references_at(94, uri, 13, 9)
        check(
            isinstance(local_references, list)
            and sorted(reference["range"]["start"]["line"] for reference in local_references)
            == [6, 13],
            "references in one document",
        )
        field_edits = rename_edits(33, 14, 10, "xx")
        check(
            sorted(edit["range"]["start"]["line"] for edit in field_edits) == [1, 11, 14],
            "rename a field through its literal",
        )
        parameter_edits = rename_edits(34, 6, 11, "v")
        check(
            sorted(edit["range"]["start"]["line"] for edit in parameter_edits) == [6, 7],
            "rename a parameter",
        )
        check(len(rename_edits(35, 12, 7, "sum")) == 1, "rename an unreferenced local")
        check(
            request(36, "textDocument/prepareRename", 10, 1).get("result") is None,
            "no rename for a keyword",
        )
        check(
            rename_edits(37, 13, 9, "print").get("code") == -32602,
            "rename to a builtin is refused",
        )

        broken_typing = "fn main(): void {\n  pri\n}\n"
        client.send(
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didChange",
                "params": {
                    "textDocument": {"uri": uri, "version": 6},
                    "contentChanges": [{"text": broken_typing}],
                },
            }
        )
        client.wait_for(
            lambda m: m.get("method") == "textDocument/publishDiagnostics",
            "broken typing diagnostics",
        )
        check("print" in completion_labels(16, 1, 5), "completion on a broken buffer")

        class_source = (
            "class Counter {\n"
            "  total: int = 0;\n"
            "  fn bump(): int {\n"
            "    return self.total;\n"
            "  }\n"
            "}\n"
            "\n"
            "fn main(): void {\n"
            "  let c: Counter = Counter();\n"
            "  print(c.bump());\n"
            "}\n"
        )
        client.send(
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didChange",
                "params": {
                    "textDocument": {"uri": uri, "version": 7},
                    "contentChanges": [{"text": class_source}],
                },
            }
        )
        client.wait_for(
            lambda m: m.get("method") == "textDocument/publishDiagnostics",
            "class diagnostics",
        )
        check(
            {"total", "bump"}.issubset(completion_labels(17, 3, 16)),
            "self completion",
        )
        check(
            {"total", "bump"}.issubset(completion_labels(18, 9, 10)),
            "class member completion",
        )
        general = completion_labels(19, 9, 0)
        check("Counter" in general, "class completion")
        check(not any(label.startswith("$") for label in general), "private names hidden")

        check("self: Counter" in hover_text(40, 3, 12), "hover on self")
        check(definition_start(41, 3, 12) is None, "self has no definition")
        check("field total: int" in hover_text(42, 3, 17), "hover on a class field")
        check(
            definition_start(43, 3, 17) == {"line": 1, "character": 2},
            "definition of a class field",
        )
        check("fn bump(): int" in hover_text(44, 9, 11), "hover on a method")
        check(
            definition_start(45, 9, 11) == {"line": 2, "character": 5},
            "definition of a method",
        )
        class_field_edits = rename_edits(46, 3, 17, "count")
        check(
            sorted(edit["range"]["start"]["line"] for edit in class_field_edits) == [1, 3],
            "rename a class field",
        )
        check(
            request(47, "textDocument/prepareRename", 3, 12).get("result") is None,
            "no rename for self",
        )
        method_edits = rename_edits(48, 9, 11, "increment")
        check(
            sorted(edit["range"]["start"]["line"] for edit in method_edits) == [2, 9],
            "rename a method",
        )
        class_edits = rename_edits(49, 0, 7, "Tally")
        check(
            sorted(edit["range"]["start"]["line"] for edit in class_edits) == [0, 8, 8],
            "rename a class",
        )

        shadowed = (
            "fn main(): void {\n"
            "  let x: int = 1;\n"
            "  if (true) {\n"
            "    let x: int = 2;\n"
            "    print(x);\n"
            "  }\n"
            "  print(x);\n"
            "}\n"
        )
        client.send(
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didChange",
                "params": {
                    "textDocument": {"uri": uri, "version": 8},
                    "contentChanges": [{"text": shadowed}],
                },
            }
        )
        client.wait_for(
            lambda m: m.get("method") == "textDocument/publishDiagnostics",
            "shadowed diagnostics",
        )
        check(
            request(50, "textDocument/prepareRename", 3, 9).get("result") is None,
            "no rename for a shadowed local",
        )
        check(
            rename_edits(51, 3, 9, "inner").get("code") == -32602,
            "shadowed rename is refused",
        )

        unknown_receiver = (
            "class Counter {\n"
            "  total: int = 0;\n"
            "}\n"
            "\n"
            "fn show(value: any): void {\n"
            "  print(value.total);\n"
            "}\n"
        )
        client.send(
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didChange",
                "params": {
                    "textDocument": {"uri": uri, "version": 9},
                    "contentChanges": [{"text": unknown_receiver}],
                },
            }
        )
        client.wait_for(
            lambda m: m.get("method") == "textDocument/publishDiagnostics",
            "unknown receiver diagnostics",
        )
        check(
            rename_edits(52, 1, 3, "count").get("code") == -32602,
            "rename through an unknown receiver is refused",
        )

        check("parameter value: any" in hover_text(53, 4, 9), "hover on a parameter")
        check(
            definition_start(54, 4, 9) == {"line": 4, "character": 8},
            "definition of a parameter",
        )

        enum_source = (
            "enum Color {\n"
            "  RED,\n"
            "  GREEN\n"
            "}\n"
            "\n"
            "fn main(): void {\n"
            "  let c: Color = Color.RED;\n"
            "  print(RED);\n"
            "  print(c);\n"
            "}\n"
        )
        client.send(
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didChange",
                "params": {
                    "textDocument": {"uri": uri, "version": 10},
                    "contentChanges": [{"text": enum_source}],
                },
            }
        )
        client.wait_for(
            lambda m: m.get("method") == "textDocument/publishDiagnostics",
            "enum diagnostics",
        )
        check("enum member RED = 0" in hover_text(55, 1, 3), "hover on an enum member")
        check(
            definition_start(56, 1, 3) == {"line": 1, "character": 2},
            "definition of an enum member",
        )
        check("enum member RED = 0" in hover_text(57, 6, 24), "hover on a qualified member")
        check(
            definition_start(58, 7, 9) == {"line": 1, "character": 2},
            "definition of a bare enum member",
        )
        enum_edits = rename_edits(59, 6, 24, "CRIMSON")
        check(
            sorted(edit["range"]["start"]["line"] for edit in enum_edits) == [1, 6, 7],
            "rename an enum member",
        )
        enum_type_edits = rename_edits(60, 0, 6, "Colour")
        check(
            sorted(edit["range"]["start"]["line"] for edit in enum_type_edits) == [0, 6, 6],
            "rename an enum type",
        )

        signature_source = (
            "fn sum(left: int, right: int): int {\n"
            "  return left + right;\n"
            "}\n"
            "\n"
            "class Counter {\n"
            "  total: int = 0;\n"
            "  fn bump(amount: int): int {\n"
            "    return self.total + amount;\n"
            "  }\n"
            "}\n"
            "\n"
            "fn main(): void {\n"
            "  let c: Counter = Counter();\n"
            "  let total: int = sum(1, 2);\n"
            "  print(c.bump(1));\n"
            "}\n"
        )
        client.send(
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didChange",
                "params": {
                    "textDocument": {"uri": uri, "version": 11},
                    "contentChanges": [{"text": signature_source}],
                },
            }
        )
        client.wait_for(
            lambda m: m.get("method") == "textDocument/publishDiagnostics",
            "signature diagnostics",
        )
        signature = signature_result(73, 13, 26)
        check(isinstance(signature, dict), "signature help on a second argument")
        if isinstance(signature, dict):
            signatures = signature.get("signatures", [])
            check(len(signatures) == 1, "one function signature")
            if signatures:
                check("fn sum(left: int, right: int): int" in signatures[0]["label"], "sum label")
            check(signature.get("activeParameter") == 1, "second active parameter")
        signature = signature_result(74, 14, 15)
        check(isinstance(signature, dict), "signature help on a method")
        if isinstance(signature, dict):
            signatures = signature.get("signatures", [])
            if signatures:
                check("fn bump(amount: int): int" in signatures[0]["label"], "method label")
        signature = signature_result(75, 12, 27)
        check(isinstance(signature, dict), "signature help on a constructor")
        if isinstance(signature, dict):
            signatures = signature.get("signatures", [])
            if signatures:
                check(signatures[0]["label"] == "Counter()", "constructor label")
        check(signature_result(76, 6, 12) is None, "no signature in a method declaration")

        client.send(
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didOpen",
                "params": {
                    "textDocument": {
                        "uri": cross_uri,
                        "languageId": "oskel",
                        "version": 1,
                        "text": cross_source,
                    }
                },
            }
        )
        client.wait_for(
            lambda m: m.get("method") == "textDocument/publishDiagnostics"
            and m.get("params", {}).get("uri") == cross_uri,
            "cross-file diagnostics",
        )
        location = definition_at(77, cross_uri, 4, 16)
        check(location is not None, "cross-file definition of an imported function")
        if location is not None:
            check(location["uri"] == helper_uri, "cross-file definition names the module file")
            check(
                location["range"]["start"] == {"line": 0, "character": 3},
                "cross-file definition range",
            )
        location = definition_at(78, cross_uri, 5, 9)
        check(location is not None, "cross-file definition of a selective import")
        if location is not None:
            check(location["uri"] == helper_uri, "selective import names the module file")
            check(
                location["range"]["start"] == {"line": 4, "character": 6},
                "selective import range",
            )
        location = definition_at(79, cross_uri, 4, 8)
        check(location is not None, "definition of a module name")
        if location is not None:
            check(location["uri"] == helper_uri, "module name names the module file")
        references = references_at(92, cross_uri, 4, 16)
        check(isinstance(references, list) and len(references) == 2, "cross-file references")
        if isinstance(references, list):
            check(
                {reference["uri"] for reference in references} == {cross_uri, helper_uri},
                "cross-file references name both files",
            )
        references = references_at(93, cross_uri, 4, 16, include=False)
        check(
            isinstance(references, list)
            and len(references) == 1
            and references[0]["uri"] == cross_uri,
            "references can exclude the declaration",
        )

        hover = request_in(80, "textDocument/hover", cross_uri, 4, 16).get("result")
        check(
            isinstance(hover, dict)
            and "fn greet(name: string): string" in hover.get("contents", {}).get("value", ""),
            "cross-file hover",
        )
        check(
            definition_at(81, cross_uri, 0, 10) is not None,
            "definition of a selective import name",
        )

        prepared = request_in(84, "textDocument/prepareRename", cross_uri, 4, 16).get("result")
        check(
            isinstance(prepared, dict) and prepared.get("placeholder") == "greet",
            "cross-file prepare rename",
        )
        changes = rename_at(85, cross_uri, 4, 16, "welcome")
        check(set(changes.keys()) == {cross_uri, helper_uri}, "cross-file rename touches both files")
        if isinstance(changes, dict):
            check(
                [edit["range"]["start"] for edit in changes.get(helper_uri, [])]
                == [{"line": 0, "character": 3}],
                "cross-file rename edits the declaration",
            )
            check(
                [edit["range"]["start"] for edit in changes.get(cross_uri, [])]
                == [{"line": 4, "character": 15}],
                "cross-file rename edits the qualified use",
            )
        changes = rename_at(86, cross_uri, 5, 9, "solution")
        check(set(changes.keys()) == {cross_uri, helper_uri}, "selective rename touches both files")
        if isinstance(changes, dict):
            check(
                sorted(
                    edit["range"]["start"]["line"] for edit in changes.get(cross_uri, [])
                )
                == [1, 5],
                "selective rename edits the import and its uses",
            )

        alias_source = (
            "import helper as h;\n"
            "\n"
            "fn main(): void {\n"
            '  print(h.greet("alias"));\n'
            "}\n"
        )
        client.send(
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didChange",
                "params": {
                    "textDocument": {"uri": cross_uri, "version": 2},
                    "contentChanges": [{"text": alias_source}],
                },
            }
        )
        client.wait_for(
            lambda m: m.get("method") == "textDocument/publishDiagnostics"
            and m.get("params", {}).get("uri") == cross_uri,
            "alias diagnostics",
        )
        location = definition_at(82, cross_uri, 3, 12)
        check(location is not None, "cross-file definition through an alias")
        if location is not None:
            check(location["uri"] == helper_uri, "alias names the module file")

        wildcard_source = (
            "import helper.*;\n"
            "\n"
            "fn main(): void {\n"
            '  print(greet("wildcard"));\n'
            "}\n"
        )
        client.send(
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didChange",
                "params": {
                    "textDocument": {"uri": cross_uri, "version": 3},
                    "contentChanges": [{"text": wildcard_source}],
                },
            }
        )
        client.wait_for(
            lambda m: m.get("method") == "textDocument/publishDiagnostics"
            and m.get("params", {}).get("uri") == cross_uri,
            "wildcard diagnostics",
        )
        location = definition_at(83, cross_uri, 3, 10)
        check(location is not None, "cross-file definition through a wildcard import")
        if location is not None:
            check(location["uri"] == helper_uri, "wildcard names the module file")

        changes = rename_at(87, cross_uri, 3, 10, "salute")
        check(set(changes.keys()) == {cross_uri, helper_uri}, "wildcard rename touches both files")
        if isinstance(changes, dict):
            check(
                [edit["range"]["start"]["line"] for edit in changes.get(cross_uri, [])] == [3],
                "wildcard rename edits the unqualified use",
            )

        key_source = (
            "import helper.*;\n"
            "\n"
            "fn main(): void {\n"
            "  let box = { greet: 1 };\n"
            '  print(greet("x"));\n'
            "  print(box.greet);\n"
            "}\n"
        )
        client.send(
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didChange",
                "params": {
                    "textDocument": {"uri": cross_uri, "version": 4},
                    "contentChanges": [{"text": key_source}],
                },
            }
        )
        client.wait_for(
            lambda m: m.get("method") == "textDocument/publishDiagnostics"
            and m.get("params", {}).get("uri") == cross_uri,
            "map key diagnostics",
        )
        changes = rename_at(88, cross_uri, 4, 9, "salute")
        if isinstance(changes, dict):
            check(
                [edit["range"]["start"]["line"] for edit in changes.get(cross_uri, [])] == [4],
                "rename leaves a map key and an unknown member alone",
            )

        config_modules = pathlib.Path(cross_dir.name) / "workspace_modules"
        config_modules.mkdir()
        (config_modules / "helper.oskl").write_text(
            "fn configured(): int {\n  return 1;\n}\n", encoding="utf-8"
        )
        config_main = pathlib.Path(cross_dir.name) / "config_main.oskl"
        config_source = (
            "import helper;\n"
            "\n"
            "fn main(): void {\n"
            "  print(helper.configured());\n"
            "}\n"
        )
        config_main.write_text(config_source, encoding="utf-8")
        config_uri = config_main.as_uri()
        client.send(
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didOpen",
                "params": {
                    "textDocument": {
                        "uri": config_uri,
                        "languageId": "oskel",
                        "version": 1,
                        "text": config_source,
                    }
                },
            }
        )
        client.wait_for(
            lambda m: m.get("method") == "textDocument/publishDiagnostics"
            and m.get("params", {}).get("uri") == config_uri,
            "workspace configuration diagnostics",
        )
        check(
            definition_at(89, config_uri, 3, 16) is None,
            "workspace module root defaults to the document directory",
        )
        client.send(
            {
                "jsonrpc": "2.0",
                "method": "workspace/didChangeConfiguration",
                "params": {
                    "settings": {
                        "oskel": {"moduleRoot": str(config_modules)}
                    }
                },
            }
        )
        location = definition_at(90, config_uri, 3, 16)
        check(location is not None, "configured module root resolves an import")
        if location is not None:
            check(
                location["uri"] == (config_modules / "helper.oskl").as_uri(),
                "configured module root names the module file",
            )

        symbol_dir = pathlib.Path(cross_dir.name) / "symbols"
        symbol_dir.mkdir()
        symbol_file = symbol_dir / "alpha.oskl"
        symbol_file.write_text(
            "fn alphaTarget(): int {\n  return 1;\n}\n", encoding="utf-8"
        )
        client.send(
            {
                "jsonrpc": "2.0",
                "id": 91,
                "method": "workspace/symbol",
                "params": {"query": "alphatarget"},
            }
        )
        response = client.wait_for(lambda m: m.get("id") == 91, "workspace symbols")
        symbols = response.get("result")
        check(isinstance(symbols, list) and len(symbols) == 1, "workspace symbol result")
        if isinstance(symbols, list) and symbols:
            check(symbols[0].get("name") == "alphaTarget", "workspace symbol name")
            check(symbols[0].get("kind") == 12, "workspace symbol kind")
            check(
                symbols[0].get("location", {}).get("uri") == symbol_file.as_uri(),
                "workspace symbol location",
            )

        client.send({"jsonrpc": "2.0", "id": 3, "method": "shutdown", "params": None})
        response = client.wait_for(lambda m: m.get("id") == 3, "shutdown")
        check(response.get("result") is None, "shutdown result")

        client.send({"jsonrpc": "2.0", "method": "exit"})
        code = client.close()
        check(code == 0, "exit code 0 after shutdown")
    finally:
        if client.process.poll() is None:
            client.process.kill()
        cross_dir.cleanup()

    if FAILURES:
        for failure in FAILURES:
            print("FAIL:", failure, file=sys.stderr)
        return 1
    print("lsp session passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
