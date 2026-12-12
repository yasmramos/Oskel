# Oskel for NetBeans

Language support for the [Oskel](../..) programming language (`.oskl`) in Apache
NetBeans: the same syntax highlighting the VS Code extension has, plus the
editor behaviour the language needs (indentation, auto-closing pairs, code
templates, formatting), the compiler's diagnostics as you save, and completion,
live diagnostics and go-to-definition through the IDE's own language server
client.

It is a NetBeans module, `org.netbeans.modules.oskel`, with no third-party
dependency: the grammar is the VS Code one, and the only external programs it
runs are the engine's own — `oskel` for the on-save check and the formatter,
and `oskel-lsp` for the language features.

## What it gives you

- **Syntax highlighting** for `.oskl` files. The TextMate grammar
  (`oskel.tmLanguage.json`) is *the* grammar the VS Code extension ships, byte
  for byte, so both editors highlight the same words and the colours follow the
  active NetBeans theme.
- **Editor behaviour**: auto-closing for `()`, `[]`, `{}` and `""`, typing
  over a closer that is already there, and wrapping a selection when a pair is
  typed over it (typing it again removes the pair). Enter keeps the current
  indentation,
  indents one level after a line that ends with an unclosed `{`, `(` or `[`,
  splits an auto-closed pair onto three lines with the caret on the indented
  middle one, and continues a block comment with a ` * ` under the opener — the
  rules the VS Code extension declares in `language-configuration.json`, minus
  the ones that need a language server.
- **Oskel projects**: a directory with an `oskel.toml` opens as a project, not
  as a plain folder, so the Projects window gives it Build, Run, Clean and Test
  and each one is `oskelp`'s own command run in the project directory. The
  module writes nothing into the tree -- the manifest, `src/`, `target/` and
  `.oskel/` belong to `oskelp` -- so the IDE and the terminal produce the same
  build. Open the folder with *File -> Open Project*; `oskelp` is looked up
  beside the configured compiler and then on `PATH`. *Rebuild* is `clean` then
  `build` in one go, and the project's context menu has **Check Project**
  (`oskelp check` over every member), which no standard action covers.
- **New Project -> Oskel -> Oskel Application** creates one: the wizard asks
  for a name and a folder and writes `oskel.toml` plus `src/main.oskl`, a
  program that prints a line and runs. There is no build script to generate --
  the build, the run and the tests are `oskelp`'s -- and the wizard refuses a
  name the manifest could not carry or a folder that already holds files.
- **Preview UI** (*Preview UI* in the editor popup) runs the file with
  `--dump` -- the convention every UI example already follows -- and paints
  `std.ui.commands(root)` in a tab with Java2D, with the widget tree
  (`std.ui.describe(root)`) beside it. It is a read-only view: the file stays
  the only source of truth, and the geometry is the program's own display
  list, not a layout the IDE guesses.
- **New File -> Oskel -> Oskel File** starts a file from a template that
  compiles: the wizard copies a small program the compiler's own `-c` accepts,
  so a new file is checkable from the first keystroke instead of starting empty.
- **Check File** is on the file's node in the project view as well as in the
  editor's context menu, so a file can be checked without opening it.
- **Toggle Block Comment** is in the Source menu and the editor popup: with no
  selection it wraps the caret's line in `/* */`, with one it wraps the
  selection, and running it again removes the delimiters — the extension's
  `comments.blockComment`. Assign a key binding in *Options → Keymap* if you
  want the `Shift-Alt-A` of VS Code.
- **Code templates** for the constructs the language has: type the abbreviation
  (`fn`, `class`, `switch`, `forin`, `defer`, ...) and press Tab. The set
  mirrors the VS Code snippets one for one.
- **Toggle comment** with `Ctrl-/`, on the caret's line or on a selection.
  The prefix goes after the line's indentation, a selection that is already
  commented is uncommented as a whole, blank lines are left alone, and one
  keypress is one undoable edit. The action replaces the platform's
  `toggle-comment`, which stays disabled for a kit that declares no comment
  syntax.
- **Format Document** (`Alt-Shift-F`) runs the compiler's own formatter over the
  buffer. There is one formatter, `oskel fmt`, not a second one written in Java,
  so the editor and the command line produce the same text; the buffer is what
  gets formatted (an unsaved edit is formatted as it is, not the copy on disk),
  and the smallest replacement that turns the old text into the new one is
  applied, so the caret, the selection and a single `Ctrl-Z` all behave as if
  the user had typed the change. A buffer the compiler cannot read is left
  untouched and the reason appears in the status bar.
- **Folding** for `{ … }` blocks whose braces are on different lines, for block
  comments that span lines, and for the `// region` … `// endregion` markers the
  VS Code extension's `folding` entry declares (`// #region` works too). The
  gutter shows the markers; `Ctrl--` collapses the fold at the caret and
  `Ctrl-Shift--` collapses them all. Braces inside a string or a comment open
  nothing.
- **Diagnostics on save**: saving runs `oskel -c <file>` and shows what the
  compiler reports as annotations on the offending line, with the compiler's own
  message in the tooltip and in the Notifications/Problems area. Warnings are
  warnings.
- **Live diagnostics while you type**: the language server publishes the same
  errors as you edit, so a type error is underlined before the file is saved.
- **Completion** (`Ctrl-Space`, and automatically after `.` and `@`) for the
  language's keywords, types, builtins and the names in the file, with the
  documentation pane the IDE shows beside the list.
- **Structure breadcrumbs**: the bar under the editor names the function the
  caret is in, from the server's document symbols, and the same list drives
  *Navigate → Go to Symbol*.
- **Go to definition**: `Ctrl`-hover underlines a name the server can resolve,
  and clicking it jumps to the declaration.
- **Run File** (`Shift-Alt-F6`, the *Run* menu and the editor popup) runs the
  focused program and streams what it prints into the Output window, one tab per
  file. The buffer is saved first, because the compiler reads the file: running
  an unsaved buffer would execute the previous version. A file under an
  `oskel.toml` goes through `oskelp run`, so the project's own build and its
  `target/` binary are what run; a loose script goes through the interpreter.
  **Stop Program** (*Tools → Oskel → Stop Program*) ends it, and starting a
  second run stops the first, so the single Output tab always shows the program
  that is actually going. `Shift-F6` alone belongs to the project system's own
  "Run File", which is why this one carries `Alt` as well.
- **Tools → Oskel → Check File** runs the check without saving, and
  **Clear Diagnostics** removes the annotations.
- **Tools → Options → Oskel** sets the compiler and language server paths and
  whether the check runs at all and on save.

The language features come from `oskel-lsp`, the same server the VS Code
extension uses, and they are bound by the IDE's own LSP client
(`org.netbeans.modules.lsp.client`): the module only tells it which process to
start. Nothing is lost when the server is absent — highlighting, indentation,
templates, folding, toggle comment and the on-save check are the module's own
code and keep working; only the four items above go away.

![Ctrl-/ on a selection: every line gets the prefix after its indentation and
the block that is not selected keeps its code](docs/toggle-comment.png)

![Completion: `pri` offers `print` with its kind and the documentation pane,
while the incomplete line is already marked as an error](docs/completion.png)

![Live diagnostics: a type error is underlined as it is typed, before the file
is saved](docs/live-diagnostics.png)

![Go to definition: Ctrl-hover underlines `square`, the name the server resolves
to the declaration on line 3](docs/definition.png)

![Folding: the block markers in the left margin, and a function body collapsed
to its {block} placeholder](docs/folding.png)

![Format Document before: irregular spacing around the keywords, the operators
and the colons, and a class body indented by three different widths](docs/format-before.png)

![The same buffer after Alt-Shift-F: `oskel fmt`'s canonical text, with the
caret still on line 16 and the status bar saying `Oskel: formatted`](docs/format-after.png)

![The editor after a save: the type error is underlined, marked in the left
margin and listed in the annotation bar](docs/diagnostics-on-save.png)

![The Oskel category in the Options dialog: compiler path, language server
path, diagnostics and check-on-save](docs/options-panel.png)

## Requirements

- A recent Apache NetBeans release and JDK 17 or newer. The `.nbm` names the
  specification versions of the platform modules it uses, so an installation
  older than those refuses to install it. The language features use the IDE's
  own `org.netbeans.modules.lsp.client`, which ships with the IDE.
- The `oskel` binary, for the diagnostics and the formatter, and `oskel-lsp`
  for the language features. Highlighting, indentation and templates work
  without either. An
  installed engine is found on `PATH`; anything else goes in the options panel
  (a bare name is looked up on `PATH`, a relative path is resolved against the
  file's directory). With the compiler set and the server field empty, the
  server is taken from the compiler's directory — the release archives ship
  `oskel`, `oskelc`, `oskelp`, `bindgen` and `oskel-lsp` side by side.

## Build

The module is built with the NetBeans harness, which ships in every NetBeans
download:

```sh
export NETBEANS_HOME=/path/to/netbeans   # the directory holding harness/ and platform/
export JAVA_HOME=/path/to/jdk-17-or-newer
ant netbeans                             # compile; build/cluster/modules/org-netbeans-modules-oskel.jar
ant nbm                                  # installable build/org-netbeans-modules-oskel.nbm
```

`build.xml` needs `NETBEANS_HOME` (or `nbplatform.default.netbeans.dest.dir` set
in `nbproject/platform.properties`) and Apache Ant 1.10 or newer. It refuses to
start with a message naming the missing property instead of a stack trace.

## Install

Tools → Plugins → Downloaded → **Add Plugins...**, pick
`build/org-netbeans-modules-oskel.nbm`, then Install and restart.

## Develop

Every release ships the module as `org-netbeans-modules-oskel.nbm`. Install it
from the IDE: *Tools -> Plugins -> Downloaded -> Add Plugins*, pick the file and
finish the wizard. The package is unsigned, so NetBeans asks for confirmation
before installing it; that prompt is expected.

Open `editors/netbeans` in NetBeans as a **NetBeans Module** project, or run the
built cluster without touching the installation:

```sh
ant netbeans
netbeans_extraclusters=$PWD/build/cluster netbeans
```

The second command starts the IDE with the module loaded from `build/cluster`,
so a change is one `ant netbeans` away from being live. A headless check of the
whole build is `netbeans --nogui` plus the module list in
`<userdir>/var/log/messages.log`.

CI compiles the module on every pull request: the `netbeans` job in
`cmake-multi-platform.yml` downloads Apache NetBeans, sets `NETBEANS_HOME` and
runs `netbeans_module`, so `ant netbeans` and the generated layer are checked
on each change instead of only on a machine with the IDE installed. Locally the
same command works with `NETBEANS_HOME` pointing at the unpacked platform.

## How it is kept in step with the language

`tests/check_netbeans_module.cmake` (CTest `netbeans_module`) runs on every
platform and fails when the module drifts:

- the grammar is **byte for byte** `editors/vscode/syntaxes/oskel.tmLanguage.json`;
  when the language grows a word, edit that file and copy it here — there is one
  grammar, not two;
- the grammar's `scopeName`/`fileTypes`, the `MIME_TYPE` constant in
  `OskelDataObject`, the `@MIMEResolver.ExtensionRegistration` that maps
  `*.oskl` and the layer's `Editors/text/x-oskel` folder all agree;
- every code template, expanded the way the editor expands it, compiles with the
  real `oskel -c`, and every VS Code snippet has a template (both directions, so
  neither editor silently loses a construct);
- the language server provider is `@MimeRegistration`-registered for the module's
  own MIME type, and the module declares the `lsp.client` and `projectapi`
  dependencies it compiles against — a provider that is not in the MIME lookup is
  never started, and the editor then silently offers no completion. Where the
  module build runs, the built jar's `META-INF/generated-layer.xml` is read back
  for the provider entry, because the annotation only reaches the IDE through the
  layer the build generates;
- the reformat task is `@MimeRegistration`-registered as a
  `ReformatTask.Factory` for the module's MIME type and the module declares the
  `editor.indent` dependency it compiles against — a task that is not in the MIME
  lookup is a Format action that silently does nothing — and the formatter is
  required to ask for `oskel fmt -`, so the buffer travels through stdin and no
  temporary file is written beside the user's tree;
- `OskelCompiler`, `OskelLanguageServer`, `OskelDiagnostics`, `OskelPairing` and
  `OskelFormatter` — the classes that import nothing from NetBeans, which is why
  they can be tested without an IDE — are compiled and run against the real
  compiler, and the diagnostic position is compared with the caret the compiler
  itself prints;
- when `NETBEANS_HOME` is set (and `ant` and a JDK are on `PATH`), the whole
  module is built with `ant netbeans`, which compiles every Java source and
  validates the layer.

Set `NETBEANS_HOME` to turn the last step on locally:

```sh
NETBEANS_HOME=/path/to/netbeans cmake -DROOT=. -DOSKEL=build/oskel \
    -P tests/check_netbeans_module.cmake
```

## Design notes and limits

- **`oskel -c`, never `oskelc -c`.** `oskelc -c` writes a `.oskc` image beside
  the source, so checking on save would write into the user's tree. The check
  runs the same front end and writes nothing.
- **Columns.** The compiler counts its column in UTF-8 bytes; a Swing document
  counts UTF-16 code units. They agree only on ASCII, so `OskelDiagnostics`
  converts the column against the line text — an `aññ` earlier on the line moves
  the byte column two ahead of the character the author sees. An error inside an
  imported module is reported under the *root* file's name with the module's
  line, which can be past the end of the open document; the position is clamped
  instead of dropped.
- **The language server is the IDE's client, not ours.** `oskel-lsp` is started by
  `org.netbeans.modules.lsp.client` through a `LanguageServerProvider`; the
  module contributes the process and nothing else, so the protocol, the
  completion popup, the breadcrumbs and the hyperlink are the platform's own
  code and follow its behaviour. The server is started lazily — the first time
  the editor asks for one of its features — and the IDE keeps one per project
  (per directory, for a file outside a project).
- **Nothing here needs the server.** Highlighting, indentation, templates,
  auto-closing, folding, toggle comment, Format Document and the on-save
  compiler diagnostics are local code; only completion, hover, document symbols
  and go-to-definition go through `oskel-lsp`. `OskelLanguageServerProvider` is
  the single source that imports the IDE's LSP client, and
  `check_netbeans_module` fails if any other source starts to, so the promise
  cannot rot silently.
- **Two diagnostic sources, on purpose.** The live diagnostics come from the
  server and the on-save ones from `oskel -c`. They are the same front end, but
  the check is the module's own: it works with no server installed, it is what
  `Tools → Oskel → Check File` runs without saving, and its annotations stay
  when the server goes away. The on-save check can be turned off in the options
  panel; the live ones cannot, because they are the client's.
- **Formatting is `oskel fmt`, and it is file-scoped.** The formatter re-emits
  the whole token stream, so there is nothing to reformat inside a selection:
  Format Document and Format Selection both format the file the selection
  belongs to, which the status bar reports. A second, Java-side formatter would
  drift from the command line's on the first language change, and a temporary
  file beside the source would write into the user's tree (the same reason the
  check runs `oskel -c` and never `oskelc -c`): the text goes through stdin and
  the answer comes back through stdout, with the diagnostic naming the buffer
  instead of `-`. Formatting changes only whitespace, so the document's
  positions and the check's annotations stay valid afterwards.
- **Templates cannot spell `${...}`.** Oskel interpolates with `${expr}`, which
  is exactly NetBeans' template parameter syntax, so the `print` template
  inserts a plain string and the user adds the interpolation.
- **No harness unit tests.** A binary NetBeans distribution does not ship the
  `nbjunit` module the harness needs, so the unit-level coverage lives in
  `test/OskelSelfTest.java` (plain Java, run by CTest) instead of
  `test/unit/src`. The NetBeans-facing classes are thin and covered by the
  module build plus the headless startup.
- **The MIME mapping is an annotation.** A hand-written resolver XML under
  `Services/MIMEResolver` is ignored by current platforms ("Ineffective
  registration ... use @MIMEResolver.Registration", bug #191777), so `*.oskl`
  is mapped with `@MIMEResolver.ExtensionRegistration` on the data object.
- The module keeps the per-instance `DataObject`/`EditorKit` shape the platform
  expects; it registers a `MultiView` source editor so a future form or preview
  view can be added without moving the file type.

## Layout

| Path | What it is |
| --- | --- |
| `src/org/netbeans/modules/oskel/OskelDataObject.java` | The `.oskl` data object (loader, `MultiView` editor). |
| `src/.../OskelEditorKit.java` | The editor kit the kit registry binds to `text/x-oskel`. |
| `src/.../OskelTypedTextInterceptor.java` | Auto-closing pairs, driven by `OskelPairing`. |
| `src/.../OskelTypedBreakInterceptor.java` | The Enter key, driven by `OskelIndentation`. |
| `src/.../OskelPairing.java` | The pairing rules, free of editor APIs. |
| `src/.../OskelIndentation.java` | The indentation rules, free of editor APIs. |
| `src/.../OskelCheck.java` | The on-save task and the annotation publisher. |
| `src/.../OskelReformatTask.java` | Format Document: the `ReformatTask` the IDE calls. |
| `src/.../OskelFormatter.java` | Runs `oskel fmt -` over the buffer, free of editor APIs. |
| `src/.../OskelCompiler.java` | Runs `oskel -c`, resolves the binary. |
| `src/.../OskelLanguageServer.java` | Resolves `oskel-lsp` from the setting, the compiler's directory or `PATH`. |
| `src/.../OskelLanguageServerProvider.java` | The `LanguageServerProvider` the IDE's LSP client starts. |
| `src/.../OskelDiagnostics.java` | Compiler output to positions (byte column to UTF-16). |
| `src/.../OskelCheckAction.java`, `OskelClearAction.java` | Tools → Oskel menu entries. |
| `src/.../OskelOptions*.java` | The options panel and its storage. |
| `src/.../oskel.tmLanguage.json` | The grammar, copied from the VS Code extension. |
| `src/.../resources/layer.xml` | Loader, kit, actions, options and grammar registration. |
| `src/.../resources/code-templates/oskel.xml` | The code templates. |
| `test/OskelSelfTest.java` | Plain-Java checks, run by CTest. |
