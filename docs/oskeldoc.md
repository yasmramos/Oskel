# `oskeldoc` — the documentation generator

`oskeldoc` renders the documentation comments of Oskel modules to Markdown, or
to the JSON model the compiler produces. It is written in Oskel: the
`oskeldoc` executable is a small launcher that runs
`tools/oskeldoc/src/oskeldoc/main.oskl` on the VM, the same way `oskelp` runs
its implementation.

The compiler stays the only parser. `oskeldoc` asks `oskel --docs-json` for each
module's model and renders it, so a doc comment cannot mean one thing to the
compiler and another to the tool. There is no second grammar to keep in step.

## Usage

```
oskeldoc [options] <file-or-directory>...
```

A directory is expanded recursively to the `.oskl` files below it. Without
`--out` the pages go to stdout; with `--out` the tool writes one file per
module into that directory and, for more than one module, an `index.md`
landing page.

| Option | Meaning |
| --- | --- |
| `-f, --format markdown\|html\|json` | output format (default `markdown`; `md` is an alias) |
| `-o, --out <dir>` | write one file per module into `<dir>` |
| `--module <name>` | module name for a single input |
| `--strict` | fail (exit 1) when a doc tag does not match the declaration |
| `-h, --help` | show the help |
| `-v, --version` | show the engine version |

The module name of a relative path is the path with the extension dropped and
the separators replaced by dots, so `std/math.oskl` is `std.math`. An absolute
path uses its base name: the directories above a file on this machine are not
part of the module. `--module` overrides both.

Examples:

```sh
# One page on stdout.
oskeldoc std/math.oskl

# A documentation tree for the standard library.
oskeldoc --out docs/std std

# A semantic HTML tree, readable without a stylesheet.
oskeldoc --format html --out docs/std std

# The data, for a site generator or a diff.
oskeldoc --format json std/math.oskl
```

## The doc comment

A comment that starts with `/**` or `///` documents the declaration that
follows it. The body is Markdown.

```oskel
/** A 2-D point.
 *
 * The origin is `Point(0, 0)`.
 *
 * @since 0.6.0
 */
class Point {
  /// The horizontal coordinate.
  x: int;

  /// Euclidean distance to `other`.
  /// @param other the point to measure against
  /// @return the distance, never negative
  fn distance(other: Point): double {
    let dx = self.x - other.x;
    let dy = self.y - other.y;
    return math.sqrt(dx * dx + dy * dy);
  }
}
```

In a `/** ... */` block the leading `*` gutter is removed and the indentation
after it is kept, so an indented code sample survives. Adjacent `///` lines
join into one comment and the single space after `///` is removed.

A blank line breaks a `///` group. Only the last comment before a declaration
documents it, so an ordinary comment between the doc comment and the
declaration detaches it. A comment that starts after code (`x = 1; /// note`)
is an ordinary comment, and so are `////` and `/**/`.

The comment before the first `import` documents the module.

## Tags

The tags are the JavaDoc ones, with the aliases Oskel users reach for:

| Tag | Renders as |
| --- | --- |
| `@param name text` (or `@arg`) | the **Parameters** list |
| `@return text` (or `@returns`) | **Returns** |
| `@raises text` (or `@throws`) | **Raises** |
| `@since text` | **Since** |
| `@deprecated text` | **Deprecated** |
| `@see text` | the **See also** list |
| `@example text` | **Example**, with the text as written |

An unknown tag is kept and rendered with its name, so a typo shows up instead
of disappearing. A tag continues on the lines after it until the next tag
starts, so a long `@param` may wrap.

`{@link X}`, `{@code X}` and `{@literal X}` are resolved inline: the first two
become `X` and `` `X` ``, and the last its text.

## The rendered page

The page has one heading per declaration, grouped by kind: Classes, Structs,
Enums, Annotations, Interfaces, Functions, Constants and variables, and C
bindings. A class shows its fields and methods; a struct and an annotation show
their fields; an enum shows its members (an explicit value is printed, an
implicit one is not); an interface shows its methods; a `const`/`let`/`var`
shows its binding and type.

The prose is the comment's Markdown, unchanged. The tags become small labelled
lists under it, which is the part a reader skims: parameters, the return value,
what it raises, and since which version.

## The HTML page

`--format html` writes a semantic HTML5 page: `<main>`, one `<section>` per
kind, an `<article>` per declaration, the signature in `<code>` and the tags as
a `<dl>` definition list. There are no frames, no layout tables and no script,
so the page is readable as it is and a site can restyle it.

The comment body is Markdown. The HTML renderer converts the subset a doc
comment uses -- paragraphs, `-` lists, fenced code, inline code, bold, italic
and links -- and escapes everything else, including a `<script>` written in a
comment. A comment that needs a table or a nested list belongs in the Markdown
output.

A name that starts with `_` is private, so the Markdown and HTML pages leave it
out; the JSON keeps it, because a tool may want the whole module.

## The standard library

Every module under `std/` opens with a module doc (the doc block at the top of
the file) and every class carries a class doc. The core modules document each
public function and method, so the generated pages are a usable reference.
The library writes every declaration doc as a `/** ... */` block, the JavaDoc
shape; the `///` line form stays supported for a program that prefers it.

```sh
oskeldoc std/collections.oskl
oskeldoc --out docs/std $(find std -name '*.oskl' | sort)
```

## Warnings and `--strict`

A `@param` that names no parameter of the function, or a `@return` on a function
that returns nothing (`void` or no annotation), is reported on stderr:

```
oskeldoc: std.math: '@param nope' names no parameter of 'sqrt'
```

The page is still written. `--strict` turns the first such report into exit 1,
which is what a CI job over the standard library should use.

## The JSON model

`--format json` writes the model the compiler produced, re-indented so a diff
reads line by line. `formatVersion` is `1`. A module is:

```json
{
  "formatVersion": 1,
  "path": "std/math.oskl",
  "moduleDoc": "…",
  "declarations": [
    {"kind": "function", "name": "sqrt", "doc": "…",
     "params": [{"name": "x", "type": "double", "variadic": false}],
     "returnType": "double", "modifiers": ["native"],
     "line": 42, "col": 1}
  ]
}
```

`kind` is one of `function`, `class`, `struct`, `enum`, `annotation`,
`interface`, `variable`, `import` and `extern`. A class carries `extends`,
`implements`, `fields` and `methods`; a struct and an annotation carry `fields`;
an enum carries `members` (each with `value`); an interface carries `methods`;
an `extern` block carries `functions`. Every declaration has `doc`, `line` and
`col`. A function's `modifiers` names the attributes it carries; a
`@Deprecated(forRemoval = true)` function reports `deprecated` and
`deprecatedForRemoval` together.

The same data is available from the compiler directly:

```sh
oskel --docs-json std/math.oskl -o math.json
oskelc --docs-json std/math.oskl -o math.json
```

It is a front-end query: the file is parsed and the model is written, with no
lowering and no binary. The text is compile-time metadata, so a program with or
without doc comments produces the same `.oskc` image.

## Limits

- Doc comments are not stored in `.oskc`, so `oskeldoc` reads `.oskl` sources.
- The HTML renderer handles the Markdown subset a doc comment uses, not all of
  Markdown: a table or a nested list is left as text there. The Markdown output
  is the complete form.
- `@throws` is documentation only: Oskel has no checked exceptions, so the tool
  cannot verify that a function raises what it claims.
