#!/usr/bin/env python3
"""Generate a random, well-typed Oskel program from a small grammar.

Byte-level fuzzing finds crashes; it rarely reaches a *valid* combination of
declarations, because a random mutation almost always breaks the syntax before
it exercises the compiler's later stages. This generator walks a grammar
instead: every program it prints is accepted by `oskel -c`, so a rejection is a
bug in the compiler rather than a bad input.

The vocabulary is the portable primitive surface on purpose: ints, doubles,
bools, strings, arrays, annotated functions, `if`/`else` and a bounded `for`
loop. Every program terminates, so it can be executed as well as compiled.

    python3 tests/fuzz/gen_program.py --seed 7

The output is deterministic for a seed: the same seed always prints the same
program, so a failure is reproducible from the number alone.
"""

import argparse
import random
import sys

INT, DOUBLE, BOOL, STRING = "int", "double", "bool", "string"
ARRAY = "array"  # unannotated, so never offered where a scalar is required
NUMERIC = (INT, DOUBLE)


class Generator:
    def __init__(self, rng):
        self.rng = rng
        self.counter = 0

    def name(self, prefix):
        self.counter += 1
        return f"{prefix}{self.counter}"

    # --- expressions ---------------------------------------------------
    def literal(self, type_):
        r = self.rng
        if type_ == INT:
            return str(r.randint(-50, 50))
        if type_ == DOUBLE:
            return f"{r.uniform(-20, 20):.3f}"
        if type_ == BOOL:
            return r.choice(["true", "false"])
        return '"' + r.choice(["alpha", "beta", "gamma", "delta", "", "x y"]) + '"'

    def variable_of(self, type_, scope):
        candidates = [name for name, (kind, _) in scope.items() if kind == type_]
        if not candidates:
            return None
        return self.rng.choice(sorted(candidates))

    def expr(self, type_, scope, depth=0):
        """An expression of `type_`; falls back to a literal when nothing fits."""
        r = self.rng
        if depth >= 3 or r.random() < 0.25:
            variable = self.variable_of(type_, scope)
            if variable and r.random() < 0.6:
                return variable
            return self.literal(type_)
        if type_ in NUMERIC:
            left = self.expr(type_, scope, depth + 1)
            right = self.expr(type_, scope, depth + 1)
            if r.random() < 0.2:
                # A positive literal divisor cannot be zero whatever the
                # operands evaluate to, so the program never divides by it.
                return f"(({left} * {right}) / {r.randint(1, 9)})"
            return f"({left} {r.choice(['+', '-', '*'])} {right})"
        if type_ == BOOL:
            choice = r.random()
            if choice < 0.4:
                left = self.expr(INT, scope, depth + 1)
                right = self.expr(INT, scope, depth + 1)
                return f"({left} {r.choice(['<', '>', '<=', '>=', '==', '!='])} {right})"
            if choice < 0.7:
                left = self.expr(BOOL, scope, depth + 1)
                right = self.expr(BOOL, scope, depth + 1)
                return f"({left} {r.choice(['&&', '||'])} {right})"
            return f"(!{self.expr(BOOL, scope, depth + 1)})"
        if r.random() < 0.5:
            left = self.expr(STRING, scope, depth + 1)
            right = self.expr(STRING, scope, depth + 1)
            return f"({left} + {right})"
        return f"str({self.expr(INT, scope, depth + 1)})"

    # --- statements ----------------------------------------------------
    def statement(self, scope, indent, in_loop=False):
        r = self.rng
        pad = "  " * indent
        choice = r.random()
        if choice < 0.30:
            kind = r.choice([INT, INT, DOUBLE, BOOL, STRING])
            var = self.name("v")
            value = self.expr(kind, scope)
            scope[var] = (kind, False)
            return f"{pad}let {var}: {kind} = {value};"
        if choice < 0.50:
            kind = r.choice([INT, DOUBLE, STRING])
            var = self.name("v")
            value = self.expr(kind, scope)
            scope[var] = (kind, True)
            return f"{pad}var {var}: {kind} = {value};"
        if choice < 0.62:
            targets = [name for name, (kind, mutable) in scope.items() if mutable and kind in NUMERIC]
            if targets:
                var = r.choice(sorted(targets))
                return f"{pad}{var} = {self.expr(scope[var][0], scope)};"
        if choice < 0.70:
            var = self.name("a")
            items = ", ".join(self.expr(INT, scope) for _ in range(r.randint(1, 5)))
            scope[var] = (ARRAY, False)
            return f"{pad}let {var} = [{items}];"
        if choice < 0.78 and scope:
            return f"{pad}print({r.choice(sorted(scope))});"
        if choice < 0.90:
            body = [self.statement(dict(scope), indent + 1) for _ in range(r.randint(1, 2))]
            text = f"{pad}if ({self.expr(BOOL, scope)}) {{\n" + "\n".join(body) + f"\n{pad}}}"
            if r.random() < 0.5:
                other = [self.statement(dict(scope), indent + 1) for _ in range(r.randint(1, 2))]
                text += f" else {{\n" + "\n".join(other) + f"\n{pad}}}"
            return text
        if not in_loop:
            loop = self.name("i")
            inner = dict(scope)
            inner[loop] = (INT, False)
            body = [self.statement(inner, indent + 1, in_loop=True) for _ in range(r.randint(1, 3))]
            return (f"{pad}for {loop} in 0..{r.randint(1, 4)} {{\n" + "\n".join(body) + f"\n{pad}}}")
        return f'{pad}print("leaf");'

    def function(self, index):
        r = self.rng
        params = []
        scope = {}
        for position in range(r.randint(0, 3)):
            kind = r.choice([INT, INT, DOUBLE, STRING])
            params.append(f"p{position}: {kind}")
            scope[f"p{position}"] = (kind, False)
        return_type = r.choice([INT, DOUBLE, STRING, BOOL])
        body = [self.statement(scope, 1) for _ in range(r.randint(1, 3))]
        body.append(f"  return {self.expr(return_type, scope)};")
        text = (f"fn fn{index}(" + ", ".join(params) + f"): {return_type} {{\n"
                + "\n".join(body) + "\n}")
        signature = (f"fn{index}", [decl.split(": ")[1] for decl in params], return_type)
        return text, signature

    def program(self):
        r = self.rng
        parts = ["// Generated by tests/fuzz/gen_program.py; do not edit.", ""]
        functions = []
        for index in range(r.randint(1, 3)):
            text, signature = self.function(index)
            functions.append(signature)
            parts.extend([text, ""])
        scope = {}
        parts.append("fn main(): void {")
        body = [self.statement(scope, 1) for _ in range(r.randint(2, 5))]
        for name, params, return_type in functions:
            if r.random() < 0.5:
                args = ", ".join(self.expr(kind, scope) for kind in params)
                target = self.name("out")
                body.append(f"  let {target}: {return_type} = {name}({args});")
                body.append(f"  print({target});")
        parts.extend(body)
        parts.extend(["}", "", "main();"])
        return "\n".join(parts) + "\n"


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--seed", type=int, default=0, help="first seed (default 0)")
    args = parser.parse_args(argv)
    sys.stdout.write(Generator(random.Random(args.seed)).program())
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
