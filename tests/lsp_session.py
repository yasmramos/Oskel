#!/usr/bin/env python3
"""Drive oskel-lsp over a scripted JSON-RPC session.

Usage: lsp_session.py <path-to-oskel-lsp>

The test opens a document with a parse error, checks the diagnostic, replaces
it with a valid document, checks the diagnostics clear, asks for formatting and
checks the edit, then shuts the server down.
"""

import json
import subprocess
import sys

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
    client = Client(binary)
    try:
        client.send({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"capabilities": {}}})
        response = client.wait_for(lambda m: m.get("id") == 1, "initialize")
        capabilities = response.get("result", {}).get("capabilities", {})
        check(capabilities.get("documentFormattingProvider") is True, "formatting provider")
        check(capabilities.get("textDocumentSync", {}).get("change") == 1, "full sync")
        check(response["result"]["serverInfo"]["name"] == "oskel-lsp", "server name")
        completion = capabilities.get("completionProvider", {})
        triggers = completion.get("triggerCharacters", [])
        check("." in triggers and "@" in triggers, "completion triggers")
        check(completion.get("resolveProvider") is False, "completion resolve provider")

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
            {"MustUse", "Test"}.issubset(completion_labels(15, 5, 1)),
            "annotation completion",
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

        client.send({"jsonrpc": "2.0", "id": 3, "method": "shutdown", "params": None})
        response = client.wait_for(lambda m: m.get("id") == 3, "shutdown")
        check(response.get("result") is None, "shutdown result")

        client.send({"jsonrpc": "2.0", "method": "exit"})
        code = client.close()
        check(code == 0, "exit code 0 after shutdown")
    finally:
        if client.process.poll() is None:
            client.process.kill()

    if FAILURES:
        for failure in FAILURES:
            print("FAIL:", failure, file=sys.stderr)
        return 1
    print("lsp session passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
