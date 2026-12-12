# The annotations model

User-defined annotations (`docs/language.md` §7.8) are **compile-time
metadata**. The parser validates every use against its `@interface`
declaration and then erases it: the bytecode of a program is identical with and
without annotations, and the VM and a compiled binary behave the same. That is
the contract, and it is not going to change.

The model below is how a **processor** sees annotations: the compiler answers
what it validated, with every constant already folded, so a tool never parses
Oskel a second time.

## The query

```sh
oskel  --annotations-json <file.oskl> [-o <out>]
oskelc --annotations-json <file.oskl> [-o <out>]
```

Both drivers run the same implementation, so they answer the same bytes. The
query is front-end only: it lexes, parses and validates one module, installs the
usual module probes so an `import` resolves, and writes JSON to stdout (or to
`-o`). It lowers nothing, writes no `.oskc` and needs no C toolchain.

Exit codes follow the rest of the CLI: `64` for a usage error, `65` for a
lex/parse/validation error (reported in the usual `file:line:col` form), `66`
for an unreadable file, `74` for a failed write.

`--docs-json` is the sibling query: it answers the documentation model. Use
that one for doc comments and declaration signatures, and this one for
annotations.

## Schema (format version 1)

```json
{
  "formatVersion": 1,
  "path": "tests/annotations/sample.oskl",
  "annotations": [
    {
      "name": "Route",
      "doc": "Routing metadata.",
      "fields": [
        {
          "name": "path",
          "type": "string",
          "default": {"type": "string", "value": "/"},
          "doc": "The URL path.",
          "line": 6,
          "col": 3
        },
        {
          "name": "level",
          "type": "int",
          "default": {"type": "int", "value": 2},
          "doc": "",
          "line": 7,
          "col": 3
        }
      ],
      "line": 4,
      "col": 1
    }
  ],
  "uses": [
    {
      "annotation": "Route",
      "module": "",
      "target": {
        "kind": "function",
        "name": "handler",
        "modifiers": [],
        "line": 23,
        "col": 1
      },
      "arguments": [
        {"name": "path", "type": "string", "value": "/users", "line": 22, "col": 8},
        {"name": "level", "type": "int", "value": 3, "line": 22, "col": 25}
      ],
      "line": 22,
      "col": 2
    }
  ]
}
```

The actual output is compact (one declaration or use per line); it is shown
pretty-printed here for reading.

- `path` is the file the model came from, as it was named on the command line.
- `annotations` lists every `@interface` **this module declared**, whether or
  not it is used. A declaration imported from another module is not repeated
  here: the use names its module instead, and that module's own model carries
  the declaration.
- `uses` lists every `@Name(...)` applied to a top-level declaration, in source
  order. A use carries the annotation name, the target and the resolved
  arguments; a declaration with two annotations contributes two entries, and a
  declaration without one contributes none.
- A use carries `annotation`, the spelling written in the source, and `module`,
  the dotted path of the module that declares it. `module` is empty for a
  declaration in this module; for an imported one the spelling is either the
  imported name (`Route`) or the alias-qualified form (`routes.Route`), and
  `module` is what identifies the declaration (`lib.routes`). A processor that
  needs the imported fields reads that module's model.
- Positions are `1`-based line and column. For a use, `line`/`col` point at the
  annotation name (the identifier after `@`); an argument's position is its
  field name; the target's position is the declaration's keyword.
- `doc` is the doc comment text (`docs/language.md` §2.6), already normalized
  and empty when there is none.

### Values

A folded value is `{"type": <type>, "value": <json>}`:

| `type` | `value` |
| --- | --- |
| `nil` | `null` |
| `bool` | `true` / `false` |
| `int` | a JSON integer (64-bit; keep it as an integer, not a JS double) |
| `float`, `double` | a JSON number in the VM's shortest round-trip text (`0.5`, `0.3333333333333333`); a non-finite value, which no JSON number can express, is the string `"inf"`, `"-inf"` or `"nan"` while `type` still says `float`/`double` |
| `string` | a JSON string, escaped |

An enum member folds to its integer value, because an enum is a compile-time
integer constant (§4.8); the field's declared `type` keeps the enum name, so a
processor can map the number back through the `enum` declaration in
`--docs-json`. A union or nullable field keeps its declared spelling
(`"string?"`, `"int | nil"`), and an omitted nullable default is `nil`.

`default` is `null` for a field with **no** default: such a field is required,
and the parser rejects a use that omits it. It is the folded default otherwise,
so a consumer never has to evaluate the expression text. An argument omitted by
the use is not repeated in `arguments`: the declaration's `default` is the
value, exactly as the parser validated.

### Targets

`target.kind` is one of:

- `function` — a `fn` or `async fn`; `modifiers` says which
  (`async`, `export`, `asm`, `test`, `mustUse`, `deprecated`,
  `deprecatedForRemoval`).
- `struct`
- `class` — the class's own name, not the hidden constructor the parser
  generates, and never one of its `$class$` builders.
- `enum`

`target.modifiers` uses the same names as the documentation model's
`modifiers`, and a `native fn` reports `["native"]`. A function declared
`@Deprecated(forRemoval = true)` reports `deprecated` and `deprecatedForRemoval`
together, so a processor can tell it from a plain deprecation. A class, struct
or enum reports an empty list.

## Processing the model

The model is ordinary JSON, so any tool can read it: `jq` in a shell script, a
generated builder, an editor extension, `oskelp`, or an Oskel program run by
`oskel`. A processor that generates sources writes them and then compiles the
program that imports them; the compiler keeps being the only parser of Oskel.

A minimal shell consumer:

```sh
oskel --annotations-json src/app.oskl > target/annotations.json
jq -r '.uses[] | select(.annotation == "Route") | "\(.arguments[0].value) \(.target.name)"' \
   target/annotations.json
```

A processor is a **normal program**, not a compiler plug-in: `oskelc` does not
link the VM, so no Oskel code runs inside the compiler. Reading the model and
running the processor out of process is what keeps that boundary.

## Limits

These are current, deliberate and do not weaken the metadata contract:

- **The model follows imports; it does not inline them.** A use names the
  module that declares its annotation, and that module answers its own model.
  The imported declaration is not copied into `annotations`, so a processor
  builds the graph from the models it needs.
- **A plain spelling has one owner.** A local declaration wins over an imported
  binding of the same name, and two imports binding one plain name to different
  modules make the use an ambiguity error (exit 65); the qualified spelling
  (`@alias.Name`) is the way to say which one is meant. Reflection could not
  resolve it later, so the compiler refuses instead of guessing.
- **No runtime reflection.** There is no `annotationsOf(...)`: the bytecode
  does not carry the metadata, including in a compiled binary and a `.oskc`
  image. Making it readable at run time would change the image and needs an
  explicit language decision, not a tooling change.
- **One processing round.** A package declares its processors in
  `[annotations]` and `oskelp` runs each one once, over the model of the sources
  that exist when the command starts (see
  [oskelp.md](oskelp.md#annotation-processing)). A processor cannot declare a
  new annotation for a later round, and a generated module's own uses are
  visible only on the next invocation.

## Stability

`formatVersion` is `1`. A new field is additive; a change to the meaning of an
existing one, or a removal, bumps the version. The schema is pinned by
`tests/annotations_test.cpp` (the model) and `oskel.annotations_json` (the CLI,
the `-o` bytes and the `oskelc` twin), so a change that is not reflected in both
fails the suite.
