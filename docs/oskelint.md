# oskelint — the linter

`oskelint` reports suspicious but legal Oskel code. It is a separate executable
because a lint rule answers a question the compiler deliberately does not ask:
the compiler must accept every program the language defines, and it must stay
clear of the builtin names (`tests/check_compiler_boundary.cmake` forbids the
front end from reaching `runtime/builtins.h`). A tool can hold both facts.

```sh
oskelint <file.oskl>...                          # report the diagnostics
oskelint --fix <file.oskl>...                    # rewrite the safe fixes, report the rest
oskelint --disable <rule> <file.oskl>...         # turn a rule off for this run
oskelint --enable <rule> <file.oskl>...          # turn a rule on, including an opt-in one
oskelint --list-rules                            # print the rule names
```

A file with diagnostics exits 0. A lint warning is not an error: the compiler's
own warnings do not fail a build either, and a linter that turned every
advisory into a red job would be switched off. Exit 64 is a usage error, 65 a
file the compiler rejects, 66 an unreadable input (or an input `--fix` could
not write).

The rules are independent and advisory. `--list-rules` prints:

```
builtin-shadow
unused-declaration
var-never-reassigned
truthy-condition
```

Every rule but `truthy-condition` runs by default; that one is **opt-in**
because Oskel's truthiness is a deliberate language decision. `--enable` turns
it on for one run and `[lint] enabled` turns it on for a project.

## `builtin-shadow`

A builtin is an ordinary global — `addNative` is `defineGlobal` — so declaring
a name that is a builtin replaces it for the rest of the scope. That is legal
and the standard library relies on it, so the rule is advisory:

```oskel
var len = 3;          // warning: 'len' shadows the builtin 'len'
print(len);           // 3, the builtin is gone for this scope
```

It is the Oskel equivalent of pylint's `redefined-builtin` (W0622) and ruff's
`A001`.

The rule reports a **declaration**: `var`, `let`, `const`, `fn`, a `struct`, an
`enum`, a parameter, a lambda parameter and a `for ... in` variable. It does not
report a use.

A bodyless declaration is the exception. The parameters of an `extern "C"` or a
`native fn` are names for the signature — the C side's, or the host's — so they
bind nothing here and shadow nothing; the declaration's own name does bind a
global and is reported like a `fn`'s.

### The re-export idiom is not a shadow

A declaration whose initializer reads the same name surfaces the builtin
instead of hiding it. This is how `std.sys` exports `time`, `clock`, `arch`,
`platform` and `exit`:

```oskel
let time = time;      // no diagnostic: the builtin is being re-exported
```

A rule that fired here would report the standard library against itself.

## `unused-declaration`

A local `let`, `var` or `const` that is never read is dead code:

```oskel
fn f(): void {
  let x = 1;          // warning: 'x' is declared but never used
}
```

Only a name a **block** owns is reported. A module global is the module's
public surface and another module may read it, so a top-level `let` is left
alone; a top-level `var` may also be assigned from a function declared before
it, which a single-file walk cannot see in order. A name that starts with `_`
is the language's way of saying "intentionally unused" (`_ = f();`
acknowledges a `@MustUse` discard), so it is skipped.

A plain `=` writes without reading, so a write-only binding is unused; a
compound operator (`+=`) and `++`/`--` read the old value and count as a use.
A read inside a lambda, an `await` or a `spawn` operand is a use too.

## `var-never-reassigned`

A local `var` that is read but never written after its declaration asks for
mutability and never uses it:

```oskel
fn f(): void {
  var n = 3;          // warning: 'n' is declared 'var' but never reassigned; use 'let'
  print(n);
}
```

`let` is not a deep const: `let xs = []; xs.push(1);` is legal, so a container
mutated through a method but never rebound is exactly this case. The rule stays
silent when the variable is reassigned (`x = 2`, `x += 1`, `x++`), when it has
no initializer and is assigned later, and when it is never read at all —
`unused-declaration` is the useful diagnostic then. Module globals are left
alone, for the same reason as above.

## `truthy-condition` (opt-in)

Only `false` and `nil` are falsy in Oskel: `0`, `0.0`, `""`, `[]` and `{}` are
truthy. `if (items)` is therefore always true, which surprises a reader coming
from Python, Lua or JavaScript. This rule reports a condition (`if`, `while`,
`do ... while`, a `for` condition, a ternary or `!`) whose value is a known
non-bool:

```oskel
fn check(items: array): void {
  if (items) {          // warning: always truthy; use `len(items) > 0`
    print("non-empty");
  }
}
```

The rule is **opt-in** because Oskel's truthiness is deliberate and `if (x)` is
the idiomatic nil check; it stays silent unless named in `[lint] enabled` or on
`--enable truthy-condition`. It knows a parameter's annotation, a literal, an
array/map/range/lambda, `.length`, `len()` and the result of a comparison or
`!`; a call to an unknown function, an index and an `any` or nullable
annotation are left alone, so the rule never guesses.

```sh
oskelint --enable truthy-condition src/*.oskl
```

## Configuration

A project turns rules off in the `[lint]` table of its `oskel.toml`, and an
opt-in rule on:

```toml
[lint]
disabled = ["var-never-reassigned"]
enabled = ["truthy-condition"]
```

The linter uses the **nearest** `oskel.toml` at or above each file's directory,
so a nested package can differ from its parent. A file outside a project has no
manifest: every default rule stays on and `truthy-condition` stays off. The
table is read with the same TOML subset
`oskelp` uses; a malformed manifest, an unknown rule name or a `disabled` or
`enabled` that is not an array of strings is a configuration error (exit 64),
never a silent run with the default rules.

`--disable <rule>` adds to the disabled set for one run, and `--enable <rule>`
turns a rule on for one run, including an opt-in rule, overriding a manifest
that disabled it:

```sh
oskelint --disable var-never-reassigned src/*.oskl
oskelint --enable var-never-reassigned src/*.oskl
oskelint --enable truthy-condition src/*.oskl*.oskl
```

## `--fix`

`--fix` applies the fixes that cannot change behaviour and then re-lints the
rewritten file, so the output describes what is on disk. It is idempotent.

- A `var-never-reassigned` declaration becomes `let`; a declaration that is
  reassigned is not touched.
- An `unused-declaration` whose initializer has no observable effect is
  deleted: a literal, an array/map/struct literal of those values, a lambda
  (creating a closure does not run its body), or no initializer at all. The
  declaration must occupy its line alone; a trailing comment, another statement
  on the same line or a multi-line initializer is left untouched, because the
  edit would remove more than the binding.
- An unused declaration whose initializer calls a function, indexes a value or
  reads a member stays a diagnostic: evaluating it can raise or have a side
  effect, so deleting it would change the program.

## What the walker reaches

The rules walk the whole program: a block, an `if`/`while`/`do`/`for`/`for ...
in`, a `switch` case, a `defer`, a function body, a lambda body, an `await`, a
`spawn`, a `catch` fallback and every expression form. A construct the walker
forgets is a rule that silently stops firing, so a new AST node belongs in the
walker in the same change that adds it.

## Where the builtin names come from

`oskelint` links the engine for one question: it constructs a `VM` and reads
`globals()`, the names `registerBuiltins` actually installs. There is no second
list to drift when a builtin is added or renamed. The tool never runs a program,
so `oskelc` — which must not carry the interpreter — is untouched, and
`nm build/oskel | grep oskelint` stays empty.

## `@MustUse` is a compiler warning

The compiler already warns when a call to a `@MustUse` function is used as a
statement (`oskel` prints `the result of '@MustUse' function 'x' is discarded`),
so `oskelint` does not repeat it: a lint rule must not disagree with a check
the compiler already makes.
