# Oskel for NetBeans

Language support for the [Oskel](../..) programming language (`.oskl`) in Apache
NetBeans: the same syntax highlighting the VS Code extension has, plus the
editor behaviour the language needs (indentation, auto-closing pairs, code
templates) and the compiler's diagnostics as you save.

It is a NetBeans module, `org.netbeans.modules.oskel`, with no third-party
dependency: the grammar is the VS Code one, and the only external program it
ever runs is `oskel` itself, and only for diagnostics.

## What it gives you

- **Syntax highlighting** for `.oskl` files. The TextMate grammar
  (`oskel.tmLanguage.json`) is *the* grammar the VS Code extension ships, byte
  for byte, so both editors highlight the same words and the colours follow the
  active NetBeans theme.
- **Editor behaviour**: auto-closing for `()`, `[]`, `{}` and `""`, and typing
  over a closer that is already there. Enter keeps the current indentation,
  indents one level after a line that ends with an unclosed `{`, `(` or `[`, and
  splits an auto-closed pair onto three lines with the caret on the indented
  middle one — the rules the VS Code extension declares in
  `language-configuration.json`, minus the ones that need a language server.
- **Code templates** for the constructs the language has: type the abbreviation
  (`fn`, `class`, `switch`, `forin`, `defer`, ...) and press Tab. The set
  mirrors the VS Code snippets one for one.
- **Toggle comment** with `Ctrl-/`, on the caret's line or on a selection.
  The prefix goes after the line's indentation, a selection that is already
  commented is uncommented as a whole, blank lines are left alone, and one
  keypress is one undoable edit. The action replaces the platform's
  `toggle-comment`, which stays disabled for a kit that declares no comment
  syntax.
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
- **Tools → Oskel → Check File** runs the check without saving, and
  **Clear Diagnostics** removes the annotations.
- **Tools → Options → Oskel** sets the compiler path and whether the check runs
  at all and on save.

There is no language server, and deliberately so: the compiler already prints
`file:line:col: severity: message` and exits 65, which is everything a
diagnostic needs. Completion, hover and go-to-definition are not provided (the
same scope decision the VS Code extension took).

![Ctrl-/ on a selection: every line gets the prefix after its indentation and
the block that is not selected keeps its code](docs/toggle-comment.png)

![Folding: the block markers in the left margin, and a function body collapsed
to its {block} placeholder](docs/folding.png)

![The editor after a save: the type error is underlined, marked in the left
margin and listed in the annotation bar](docs/diagnostics-on-save.png)

![The Oskel category in the Options dialog: compiler path, diagnostics and
check-on-save](docs/options-panel.png)

## Requirements

- A recent Apache NetBeans release and JDK 17 or newer. The `.nbm` names the
  specification versions of the platform modules it uses, so an installation
  older than those refuses to install it.
- The `oskel` binary, for the diagnostics only. Highlighting, indentation and
  templates work without it. An installed engine is found on `PATH`; anything
  else goes in the options panel (a bare name is looked up on `PATH`, a relative
  path is resolved against the file's directory).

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

Open `editors/netbeans` in NetBeans as a **NetBeans Module** project, or run the
built cluster without touching the installation:

```sh
ant netbeans
netbeans_extraclusters=$PWD/build/cluster netbeans
```

The second command starts the IDE with the module loaded from `build/cluster`,
so a change is one `ant netbeans` away from being live. A headless check of the
whole build is `netbeans --nogui` plus the module list in
`<userdir>/var/log/messages.log`, which is what the repository's CTest job does
where a NetBeans installation is available.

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
- `OskelCompiler`, `OskelDiagnostics` and `OskelPairing` — the classes that
  import nothing from NetBeans, which is why they can be tested without an IDE —
  are compiled and run against the real compiler, and the diagnostic position is
  compared with the caret the compiler itself prints;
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
| `src/.../OskelCompiler.java` | Runs `oskel -c`, resolves the binary. |
| `src/.../OskelDiagnostics.java` | Compiler output to positions (byte column to UTF-16). |
| `src/.../OskelCheckAction.java`, `OskelClearAction.java` | Tools → Oskel menu entries. |
| `src/.../OskelOptions*.java` | The options panel and its storage. |
| `src/.../oskel.tmLanguage.json` | The grammar, copied from the VS Code extension. |
| `src/.../resources/layer.xml` | Loader, kit, actions, options and grammar registration. |
| `src/.../resources/code-templates/oskel.xml` | The code templates. |
| `test/OskelSelfTest.java` | Plain-Java checks, run by CTest. |
