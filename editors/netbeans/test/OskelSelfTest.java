package org.netbeans.modules.oskel;

import java.io.File;
import javax.swing.JTextPane;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.List;

/**
 * Checks the parts of the module that do not need a running IDE.
 *
 * <p>The NetBeans harness cannot run a unit test here: it needs the
 * {@code nbjunit} module, which a binary distribution does not ship. The classes
 * this drives ({@code OskelCompiler}, {@code OskelLanguageServer},
 * {@code OskelDiagnostics}, {@code OskelPairing}, {@code OskelIndentation},
 * {@code OskelComments}, {@code OskelFolding}, {@code OskelFormatter} and
 * {@code OskelRunner}) import nothing from NetBeans on purpose, so plain
 * {@code javac} and
 * {@code java} exercise them; {@code tests/check_netbeans_module.cmake}
 * compiles this file against the real compiler and runs it.
 *
 * <p>The diagnostic expectations are <b>not</b> hard-coded columns: the compiler
 * prints the offending line and a caret under the position, so the test reads the
 * caret out of the compiler's own snippet and compares it with what
 * {@link OskelDiagnostics#parse} produced. That is what pins the UTF-8 byte
 * column to the character column the editor needs, and it keeps working when the
 * compiler's wording changes.
 */
public final class OskelSelfTest {

    private static int checks;
    private static int failures;

    private OskelSelfTest() {
    }

    public static void main(String[] args) throws Exception {
        if (args.length != 1) {
            System.err.println("usage: OskelSelfTest <path to oskel>");
            System.exit(2);
        }
        File compiler = new File(args[0]);
        resolve();
        server();
        pairing();
        editorEdits();
        columns();
        clampPositions();
        indentation();
        comments();
        folding();
        format(compiler);
        run(compiler);
        projectTemplate(compiler);
        projectCheck(compiler);
        uiPreview(compiler);
        diagnosticsOf(compiler, "plain",
                "fn main(): void {\n  let x: int = 1;\n  x = \"no\";\n}\n");
        diagnosticsOf(compiler, "multibyte",
                "fn main(): void {\n  let s: string = \"aññ\"; s = \"x\";\n  print(s);\n}\n");
        System.out.println("ok " + checks + " checks");
        if (failures != 0) {
            System.out.println(failures + " failed");
            System.exit(1);
        }
    }

    private static void resolve() {
        File dir = new File(System.getProperty("java.io.tmpdir", "/tmp")).getAbsoluteFile();
        check(new File("oskel").equals(OskelCompiler.resolve("", dir)), "an empty setting is the PATH name");
        check(new File("oskel").equals(OskelCompiler.resolve(null, dir)), "a missing setting is the PATH name");
        File absolute = new File(dir, "oskel-abs");
        check(absolute.equals(OskelCompiler.resolve(" " + absolute.getPath() + " ", dir)),
                "an absolute setting is trimmed and kept");
        check(new File(dir, "tools/oskel").equals(OskelCompiler.resolve("tools/oskel", dir)),
                "a relative path resolves against the source directory");
        check(new File("oskelc").equals(OskelCompiler.resolve("oskelc", dir)),
                "a bare name stays a bare name");
    }

    private static void server() throws IOException {
        File dir = new File("build").getAbsoluteFile();
        check(new File("oskel-lsp").equals(OskelLanguageServer.resolve("", "", dir)),
                "an empty server setting is the PATH name");
        check(new File("oskel-lsp").equals(OskelLanguageServer.resolve(null, null, dir)),
                "a missing server setting is the PATH name");
        File explicit = new File(dir, "bin/oskel-lsp").getAbsoluteFile();
        check(explicit.equals(OskelLanguageServer.resolve(" " + explicit.getPath() + " ", "", dir)),
                "an absolute server setting is trimmed and kept");
        check(new File(dir, "tools/oskel-lsp").equals(OskelLanguageServer.resolve("tools/oskel-lsp", "", dir)),
                "a relative server path resolves against the source directory");
        File compiler = new File(dir, "oskel").getAbsoluteFile();
        check(new File(dir, OskelLanguageServer.executableName())
                        .equals(OskelLanguageServer.compilerSibling(compiler.getPath(), dir)),
                "the server sits beside the configured compiler");
        check(OskelLanguageServer.compilerSibling("oskel", dir) == null,
                "a bare compiler name has no directory to look beside");
        check(OskelLanguageServer.compilerSibling("", dir) == null,
                "no compiler means no sibling");
        File installed = Files.createTempDirectory("oskel-install").toFile();
        File installedCompiler = new File(installed, "oskel");
        File installedServer = new File(installed, OskelLanguageServer.executableName());
        Files.writeString(installedCompiler.toPath(), "");
        Files.writeString(installedServer.toPath(), "");
        check(installedServer.equals(OskelLanguageServer.resolve("", installedCompiler.getPath(), installed)),
                "an unconfigured server prefers the compiler's directory when the binary is there");
        Files.delete(installedServer.toPath());
        check(new File("oskel-lsp").equals(OskelLanguageServer.resolve("", installedCompiler.getPath(), installed)),
                "a compiler with no server beside it falls back to PATH");
        Files.delete(installedCompiler.toPath());
        Files.delete(installed.toPath());
        check(OskelLanguageServer.executableName().startsWith("oskel-lsp"),
                "the executable keeps the command name");
        String[] command = OskelLanguageServer.command(explicit);
        check(command.length == 2 && command[0].equals(explicit.getPath())
                && command[1].equals("--stdio"),
                "the command starts the server in protocol mode");
    }

    private static void pairing() {
        check(OskelPairing.decide('(', '\0', '\0') == OskelPairing.Action.INSERT_PAIR, "an open bracket at the end pairs");
        check(OskelPairing.decide('(', 'a', 'b') == OskelPairing.Action.NONE, "an open bracket before a word does not pair");
        check(OskelPairing.decide('(', '\0', ')') == OskelPairing.Action.SKIP_CLOSER, "a closer already there is skipped");
        check(OskelPairing.decide(')', '\0', '\0') == OskelPairing.Action.NONE, "a closing character is typed as usual");
        check(OskelPairing.decide('"', '\0', '\0') == OskelPairing.Action.INSERT_PAIR, "a quote at the end pairs");
        check(OskelPairing.decide('"', 'a', 'b') == OskelPairing.Action.NONE, "a quote before a word does not pair");
        check(OskelPairing.decide('"', '\\', '\0') == OskelPairing.Action.NONE, "an escaped quote does not pair");
        check(OskelPairing.closerFor('{') == '}', "a brace closes with a brace");
        check(OskelPairing.closerFor('x') == 0, "an ordinary character has no partner");
        check(OskelPairing.decide('(', '\0', ':') == OskelPairing.Action.INSERT_PAIR,
                "a colon is in autoCloseBefore");
        check(OskelPairing.decide('[', '\0', '>') == OskelPairing.Action.INSERT_PAIR,
                "a greater-than sign is in autoCloseBefore");
        check("(foo)".equals(OskelPairing.wrap('(', "foo")), "a pair wraps the selection");
        check("\"foo\"".equals(OskelPairing.wrap('"', "foo")), "a quote wraps the selection");
        check(OskelPairing.wrap('x', "foo") == null, "an ordinary character does not wrap");
        check(OskelPairing.wrap('(', "") == null, "an empty selection is not wrapped");
        check(OskelPairing.wrap('"', "a\"b") == null, "a quote does not wrap text that has one");
        check("foo".equals(OskelPairing.unwrap('(', "(foo)")), "a wrapped selection is unwrapped");
        check(OskelPairing.unwrap('(', "foo") == null, "a selection without the pair stays");
        check(OskelPairing.unwrap('(', "(foo") == null, "half a pair is not unwrapped");
    }

    /** The document edits behind the hooks, against a plain Swing document. */
    private static void editorEdits() throws Exception {
        JTextPane pane = new JTextPane();
        pane.setText("foo");
        pane.setSelectionStart(0);
        pane.setSelectionEnd(3);
        check(OskelEditorEdits.wrapSelection(pane, '('), "a pair wraps the selection");
        check("(foo)".equals(pane.getText()), "the document holds the wrapped text");
        check(pane.getCaretPosition() == 4, "the caret sits before the closer");
        pane.setSelectionStart(0);
        pane.setSelectionEnd(5);
        check(OskelEditorEdits.wrapSelection(pane, '('), "a second pair removes it");
        check("foo".equals(pane.getText()), "the document holds the original text");
        check(pane.getCaretPosition() == 3, "the caret sits after the unwrapped text");
        pane.setText("foo");
        pane.setSelectionStart(1);
        pane.setSelectionEnd(1);
        check(!OskelEditorEdits.wrapSelection(pane, '('), "a caret wraps nothing");

        pane.setText("    let x = 1;\n");
        pane.setCaretPosition(8);
        check(OskelEditorEdits.toggleBlock(pane), "a caret wraps its line");
        check("    /* let x = 1; */\n".equals(pane.getText()), "the line is commented");
        pane.setSelectionStart(0);
        pane.setSelectionEnd(pane.getText().length());
        check(OskelEditorEdits.toggleBlock(pane), "the wrapped line is unwrapped");
        check("    let x = 1;\n".equals(pane.getText()), "the original line is back");
        pane.setText("\n");
        pane.setCaretPosition(0);
        check(!OskelEditorEdits.toggleBlock(pane), "a blank line has nothing to wrap");
    }

    private static void columns() {
        check(OskelDiagnostics.byteColumnToUtf16("a\u00f1\u00f1x", 5) == 3,
                "two two-byte characters cost two columns");
        check(OskelDiagnostics.byteColumnToUtf16("abc", 1) == 1, "an ASCII first column is unchanged");
        check(OskelDiagnostics.byteColumnToUtf16("abc", 4) == 4, "the column past the end is unchanged");
        check(OskelDiagnostics.byteColumnToUtf16("", 1) == 1, "an empty line keeps the first column");
    }

    private static void clampPositions() {
        int[] clamped = OskelDiagnostics.clamp(9, 40, new int[]{4, 6});
        check(clamped[0] == 2 && clamped[1] == 7, "a position past the document is clamped to its last line");
        int[] first = OskelDiagnostics.clamp(0, 0, new int[]{4});
        check(first[0] == 1 && first[1] == 1, "a position before the document is clamped to its first character");
    }

    private static void indentation() {
        String unit = "    ";
        checkIndent(OskelIndentation.onEnter("    let x = {", "", unit), "\n        ", "an unclosed brace indents one level");
        checkIndent(OskelIndentation.onEnter("    foo() {", "}", unit), "\n        \n    ", "a pair splits onto three lines");
        checkIndent(OskelIndentation.onEnter("        ", "}", unit), "\n    ", "a line before a closer is dedented");
        checkIndent(OskelIndentation.onEnter("    x", "", unit), "\n    ", "an ordinary line keeps its indent");
        checkIndent(OskelIndentation.onEnter("", "", unit), "\n", "an empty line stays empty");
        checkIndent(OskelIndentation.onEnter("\tfoo(", "", "\t"), "\n\t\t", "a tab-indented file indents with a tab");
        checkIndent(OskelIndentation.onEnter("    \"a\"", "", unit), "\n    ", "a string does not indent");
        checkIndent(OskelIndentation.onEnter("/* note", "", unit), "\n * ", "a block comment continues with a star");
        checkIndent(OskelIndentation.onEnter("    /* note", "", unit), "\n     * ", "the star aligns under an indented opener");
        checkIndent(OskelIndentation.onEnter("    /*", "*/", unit), "\n     * ", "the closing line keeps its star");
        checkIndent(OskelIndentation.onEnter("/*", "", "", unit), "\n * ", "the line after an opener starts with a star");
        checkIndent(OskelIndentation.onEnter("    /* note */", "", unit), "\n    ", "a closed comment does not continue");
        checkIndent(OskelIndentation.onEnter("x /* a */ y", "", unit), "\n", "a comment in the middle of a line does not continue");
        checkIndent(OskelIndentation.onEnter("     * note", "", unit), "\n     ", "a star line keeps its alignment");
        check(OskelIndentation.unitFor("\tx") == "\t", "the unit follows a tab-indented line");
        check(OskelIndentation.unitFor("    x") == "    ", "the unit follows a space-indented line");
        OskelIndentation.Indent split = OskelIndentation.onEnter("    foo() {", "}", unit);
        check(split.getCaretOffset() == 9, "the caret lands on the indented middle line");
    }

    private static void comments() {
        checkToggle("var x = 1;\n", 0, 0, "// var x = 1;\n", "a line is commented");
        checkToggle("// var x = 1;\n", 0, 0, "var x = 1;\n", "a commented line is uncommented");
        checkToggle("    var x = 1;\n", 2, 2, "    // var x = 1;\n", "the prefix goes after the indentation");
        checkToggle("    // var x = 1;\n", 0, 0, "    var x = 1;\n", "the indentation survives uncommenting");
        checkToggle("//x\n", 0, 0, "x\n", "a prefix without a space is removed");
        checkToggle("//\n", 0, 0, "\n", "an empty comment becomes an empty line");
        checkToggle("a\nb\n", 0, 4, "// a\n// b\n", "a mixed selection is commented as a whole");
        checkToggle("// a\n// b\n", 0, 8, "a\nb\n", "an all-commented selection is uncommented");
        checkToggle("a\n\nb\n", 0, 6, "// a\n\n// b\n", "a blank line inside the selection is left alone");
        checkToggle("a\r\nb\r\n", 0, 6, "// a\r\n// b\r\n", "CRLF line endings survive");
        checkToggle("// a\r\n", 0, 0, "a\r\n", "uncommenting a CRLF line keeps its carriage return");
        checkToggle("a\nb\n", 0, 2, "// a\nb\n", "a selection ending at a line start stops before that line");
        checkToggle("var s = \"// x\";\n", 0, 0, "// var s = \"// x\";\n",
                "a comment inside a string does not count as one");
        checkToggle("\tx();\n", 0, 0, "\t// x();\n", "a tab-indented line keeps its tab");
        check(OskelComments.toggle("\n", 0, 0) == null, "a blank line has nothing to toggle");
        check(OskelComments.toggle("   \n", 0, 3) == null, "a whitespace-only selection has nothing to toggle");

        String once = apply("    let x = 1;\n", OskelComments.toggle("    let x = 1;\n", 0, 0));
        check("    let x = 1;\n".equals(apply(once, OskelComments.toggle(once, 0, 0))),
                "toggling twice restores the original text");

        check("    /* let x = 1; */\n".equals(apply("    let x = 1;\n",
                OskelComments.toggleBlock("    let x = 1;\n", 8, 8))),
                "a caret wraps the line without its indentation");
        String block = apply("foo", OskelComments.toggleBlock("foo", 0, 3));
        check("/* foo */".equals(block), "a selection is wrapped in a block comment");
        check("foo".equals(apply(block, OskelComments.toggleBlock(block, 0, block.length()))),
                "a wrapped selection is unwrapped");
        check(OskelComments.toggleBlock("\n", 0, 0) == null, "a blank line has nothing to wrap");
        check(OskelComments.toggleBlock("  \n", 0, 2) == null,
                "a whitespace-only line has nothing to wrap");
        check("a b c".equals(apply("a /* b */ c", OskelComments.toggleBlock("a /* b */ c", 0, 11))),
                "a selection that already carries a block loses it");
    }

    /**
     * The formatter is the compiler's own, over standard input and output: the
     * buffer is what gets formatted, and a source that does not lex leaves the
     * document alone.
     */
    private static void format(File compiler) {
        String messy = "let  x=1;\nfn  f( a : int ) : int {return a+1;}\n";
        String canonical = "let x = 1;\nfn f(a: int): int {return a + 1;}\n";
        try {
            String once = OskelFormatter.format(compiler, null, messy, "x.oskl");
            check(canonical.equals(once), "the buffer is formatted: got [" + once + "]");
            check(canonical.equals(OskelFormatter.format(compiler, null, once, "x.oskl")),
                    "formatting an already canonical buffer changes nothing");
        } catch (OskelFormatter.FormatException ex) {
            check(false, "the formatter failed: " + ex.getMessage());
        }
        try {
            OskelFormatter.format(compiler, null, "let s = \"unterminated\n", "broken.oskl");
            check(false, "a source that does not lex must be reported");
        } catch (OskelFormatter.FormatException ex) {
            check(ex.getMessage().startsWith("broken.oskl:"),
                    "the diagnostic names the buffer, not standard input: " + ex.getMessage());
        }
        File missing = new File(System.getProperty("java.io.tmpdir", "/tmp"), "oskel-not-installed");
        try {
            OskelFormatter.format(missing, null, "let x = 1\n", "x.oskl");
            check(false, "a compiler that is not there must be reported");
        } catch (OskelFormatter.FormatException ex) {
            check(ex.getMessage().contains("cannot run"),
                    "a missing compiler is reported: " + ex.getMessage());
        }
        edits();
    }

    private static void edits() {
        OskelFormatter.Edit edit = OskelFormatter.edit("abc", "axc");
        check(edit.getStart() == 1 && edit.getRemoved() == 1 && "x".equals(edit.getText()),
                "the edit keeps the common prefix and suffix");
        OskelFormatter.Edit none = OskelFormatter.edit("same", "same");
        check(none.getRemoved() == 0 && none.getText().isEmpty(), "identical texts need no edit");
        OskelFormatter.Edit grow = OskelFormatter.edit("let x = 1", "let x = 1\n");
        check(grow.getStart() == 9 && grow.getRemoved() == 0 && "\n".equals(grow.getText()),
                "a missing trailing newline is one insertion");
        String before = "a\uD83D\uDE00b";
        String after = "a\uD83D\uDE01b";
        OskelFormatter.Edit astral = OskelFormatter.edit(before, after);
        check(astral.getStart() == 1 && astral.getRemoved() == 2,
                "a change inside a surrogate pair replaces the whole pair");
        check(after.equals(applyEdit(before, astral)), "the edit reproduces the new text");
    }

    /**
     * The preview path end to end, without a window: run the fixture with
     * `--dump`, read the JSON back, paint it and look at the pixels. A dump
     * the IDE cannot read, or a painter that draws nothing, fails here.
     */
    private static void uiPreview(File compiler) throws IOException {
        // A copy outside the tree: a fixture under the repository would be run
        // through `oskelp run`, which reads the repository's own manifest.
        File dir = Files.createTempDirectory("oskel-preview").toFile();
        File fixture = new File(dir, "ui_preview.oskl");
        Files.copy(new File("test/fixtures/ui_preview.oskl").toPath(), fixture.toPath());
        OskelRunner.Result dump = OskelRunner.run(compiler, fixture,
                java.util.Collections.singletonList("--dump"));
        check(dump.getExitCode() == 0,
                "the preview fixture prints a dump, got: " + dump.getOutput());
        OskelUiPreview preview = OskelUiPreview.parse(dump.getOutput());
        check(preview.getWidth() == 320 && preview.getHeight() == 200,
                "the dump carries the viewport the program laid out");
        check(preview.getCommands().size() >= 3,
                "the dump carries the display list, got " + preview.getCommands().size());
        boolean text = false;
        boolean rect = false;
        for (OskelUiPreview.Command command : preview.getCommands()) {
            text |= "text".equals(command.getKind()) && "Hello, preview".equals(command.getText());
            rect |= "rect".equals(command.getKind());
        }
        check(text, "the display list carries the text the program drew");
        check(rect, "the display list carries the button's rectangle");
        java.awt.image.BufferedImage image = OskelUiPainter.render(preview);
        check(image.getWidth() == 320 && image.getHeight() == 200, "the painter keeps the viewport");
        int painted = 0;
        for (int y = 0; y < image.getHeight(); y += 2) {
            for (int x = 0; x < image.getWidth(); x += 2) {
                if (image.getRGB(x, y) != preview.getBackground()) {
                    painted++;
                }
            }
        }
        check(painted > 0, "the painter draws something over the background");
        OskelUiPreview.Node tree = preview.getTree();
        check(tree != null, "the dump carries the widget tree");
        check("Column".equals(tree.getKind()), "the tree starts at the root widget");
        check(tree.getChildren().size() == 3, "the tree carries every child");
        check("Button".equals(tree.getChildren().get(2).getKind()),
                "the tree names each child's kind");

        try {
            OskelUiPreview.parse("{\"commands\": 3}");
            check(false, "a dump without a commands array is rejected");
        } catch (IllegalArgumentException expected) {
            check(true, "a dump without a commands array is rejected");
        }
    }

    /**
     * Check Project runs {@code oskelp check} over a real project: the command
     * has no standard action, so nothing else would notice it pointing at a
     * subcommand the tool does not have.
     */
    private static void projectCheck(File compiler) throws IOException {
        File dir = Files.createTempDirectory("oskel-check").toFile();
        String manifest = "[package]\nname = \"demo\"\nversion = \"0.1.0\"\n"
                + "entry = \"src/main.oskl\"\n";
        Files.write(new File(dir, OskelRunner.MANIFEST).toPath(),
                manifest.getBytes(StandardCharsets.UTF_8));
        File src = new File(dir, "src");
        src.mkdirs();
        Files.write(new File(src, "main.oskl").toPath(),
                "print(\"ok\");\n".getBytes(StandardCharsets.UTF_8));
        OskelRunner.Handle handle = OskelRunner.start(compiler, dir, "check", line -> { });
        check(handle.waitFor() == 0, "Check Project runs oskelp check in the project");
    }

    /**
     * The wizard's files are a project the compiler accepts: the manifest names
     * the entry, the entry compiles, and a name the manifest could not carry is
     * refused instead of written.
     */
    private static void projectTemplate(File compiler) throws IOException {
        File dir = new File(Files.createTempDirectory("oskel-new").toFile(), "demo");
        OskelProjectTemplate.create(dir, "demo");
        check(new File(dir, OskelRunner.MANIFEST).isFile(), "the wizard writes the manifest");
        check(new File(dir, OskelProjectTemplate.ENTRY).isFile(), "the wizard writes the entry program");
        String manifest = new String(
                Files.readAllBytes(new File(dir, OskelRunner.MANIFEST).toPath()), StandardCharsets.UTF_8);
        check(manifest.contains("name = \"demo\""), "the manifest names the project");
        check(manifest.contains("entry = \"src/main.oskl\""), "the manifest names the entry");
        check(!OskelProjectTemplate.isValidName("two words"),
                "a project name the manifest cannot carry is rejected");
        OskelCompiler.Result checked =
                OskelCompiler.check(compiler, new File(dir, OskelProjectTemplate.ENTRY));
        check(checked.getExitCode() == 0,
                "the generated program compiles, got: " + checked.getOutput());
        OskelRunner.Result run = OskelRunner.run(compiler, new File(dir, OskelProjectTemplate.ENTRY));
        check(run.started() && run.getExitCode() == 0,
                "the generated project runs through oskelp, got: " + run.getOutput());
        check(run.getOutput().contains("Hello, Oskel!"),
                "the generated project prints its line, got: " + run.getOutput());
    }

    /**
     * Run File picks the project tool or the interpreter from the manifest above
     * the file, and the run itself is the program's: its output and its exit
     * code come back unchanged.
     */
    private static void run(File compiler) throws IOException {
        File project = Files.createTempDirectory("oskel-project").toFile();
        try {
            Files.write(new File(project, OskelRunner.MANIFEST).toPath(),
                    "[package]\nname = \"demo\"\nversion = \"0.1.0\"\n".getBytes(StandardCharsets.UTF_8));
            File inProject = new File(project, "hello.oskl");
            Files.write(inProject.toPath(), "print(\"hello\");\n".getBytes(StandardCharsets.UTF_8));
            check(project.getCanonicalFile().equals(canonical(OskelRunner.projectRoot(inProject))),
                    "the manifest above the file is the project root");
            check(OskelRunner.isProjectDirectory(project),
                    "the manifest makes the directory a project");
            check(!OskelRunner.isProjectDirectory(new File(project, "src")),
                    "a subdirectory with no manifest is not a project of its own");
            List<String> build = OskelRunner.projectCommand(compiler, project, "build");
            check(build.size() == 2 && build.get(0).endsWith("oskelp") && build.get(1).equals("build"),
                    "Build on a project is `oskelp build`, got " + build);
            List<String> command = OskelRunner.command(compiler, inProject);
            check(command.size() == 2 && command.get(0).endsWith("oskelp") && command.get(1).equals("run"),
                    "a file in a project runs through `oskelp run`, got " + command);
            check(project.getCanonicalFile().equals(canonical(OskelRunner.workingDirectory(inProject))),
                    "a project run starts in the project root");

            File loose = File.createTempFile("oskel-loose", ".oskl");
            try {
                Files.write(loose.toPath(), "print(\"hello\");\n".getBytes(StandardCharsets.UTF_8));
                check(OskelRunner.projectRoot(loose) == null, "a file with no manifest has no project");
                List<String> looseCommand = OskelRunner.command(compiler, loose);
                // A relative setting names a file beside the source, while the
                // process runs in the file's directory: `ProcessBuilder` would
                // resolve it against that directory and miss it, so the runner
                // makes it absolute first. `-DOSKEL=build/oskel` is this shape.
                List<String> relative = OskelRunner.command(new File("build/oskel"), loose);
                String beside = new File(loose.getAbsoluteFile().getParentFile(), "build/oskel").getPath();
                check(relative.size() == 2 && relative.get(0).equals(beside),
                        "a relative compiler is resolved beside the file, got " + relative);
                check(new File(relative.get(0)).isAbsolute(),
                        "the compiler handed to ProcessBuilder is absolute");

                check(looseCommand.size() == 2 && looseCommand.get(0).equals(compiler.getPath())
                                && looseCommand.get(1).equals(loose.getAbsolutePath()),
                        "a loose file runs on the interpreter, got " + looseCommand);
                OskelRunner.Result hello = OskelRunner.run(compiler, loose);
                check(hello.started(), "the program started: " + hello.getOutput());
                check(hello.getExitCode() == 0, "a program that returns exits 0, got " + hello.getExitCode());
                check(hello.getOutput().equals("hello" + System.lineSeparator())
                                || hello.getOutput().equals("hello\n"),
                        "the program's output comes back, got [" + hello.getOutput() + "]");

                Files.write(loose.toPath(), "fn main(): void {\n  let x: int = \"no\";\n}\n"
                        .getBytes(StandardCharsets.UTF_8));
                OskelRunner.Result broken = OskelRunner.run(compiler, loose);
                check(broken.getExitCode() == 65,
                        "a file that does not compile exits 65, got " + broken.getExitCode());
                check(!broken.getOutput().isEmpty(), "the compiler's diagnostic is in the output");
            } finally {
                loose.delete();
            }
        } finally {
            File[] files = project.listFiles();
            if (files != null) {
                for (File file : files) {
                    file.delete();
                }
            }
            project.delete();
        }
    }

    private static File canonical(File file) throws IOException {
        return file == null ? null : file.getCanonicalFile();
    }

    private static String applyEdit(String text, OskelFormatter.Edit edit) {
        return text.substring(0, edit.getStart()) + edit.getText()
                + text.substring(edit.getStart() + edit.getRemoved());
    }

    private static void checkToggle(String text, int selStart, int selEnd, String expected, String what) {
        OskelComments.Edit edit = OskelComments.toggle(text, selStart, selEnd);
        if (edit == null) {
            check(false, what + ": no edit");
            return;
        }
        check(expected.equals(apply(text, edit)), what + ": got [" + apply(text, edit) + "]");
    }

    private static String apply(String text, OskelComments.Edit edit) {
        return text.substring(0, edit.getStart()) + edit.getText() + text.substring(edit.getEnd());
    }

    private static void folding() {
        checkRegions("fn f(): void {\n    x();\n}\n", "block[    x();\\n]", "a block hides its body lines");
        checkRegions("var m = { a: 1 };\n", "", "braces on one line do not fold");
        checkRegions("fn f(): void {\n", "", "an unclosed block does not fold");
        checkRegions("// region helpers\nfn a(): void {}\n// endregion\n",
                "region[fn a(): void {}\\n]", "a region marker pair folds its body");
        checkRegions("// #region x\ny\n// #endregion\n", "region[y\\n]", "the # spelling of the markers folds too");
        checkRegions("// region x\ny\n", "", "a region without its end marker does not fold");
        checkRegions("/*\n * hi\n */\n", "comment[ * hi\\n]", "a block comment spanning lines folds");
        checkRegions("/* one line */\n", "", "a block comment on one line does not fold");
        checkRegions("var s = \"{\";\n\n}\n", "", "a brace inside a string opens nothing");
        checkRegions("// {\n}\n", "", "a brace inside a comment opens nothing");

        List<OskelFolding.Region> nested = OskelFolding.regions(
                "fn f(): void {\n    if x {\n        y();\n    }\n}\n");
        check(nested.size() == 2, "a nested block folds twice, got " + nested);
        if (nested.size() == 2) {
            check(nested.get(0).getKind() == OskelFolding.Kind.BLOCK, "the outer region is a block");
            check(hidden("fn f(): void {\n    if x {\n        y();\n    }\n}\n", nested.get(0))
                            .contains("if x {"),
                    "the outer fold holds the inner block");
            check(hidden("fn f(): void {\n    if x {\n        y();\n    }\n}\n", nested.get(1))
                            .trim().equals("y();"),
                    "the inner fold holds the call");
        }
        check(!OskelFolding.regions("fn f(): void {\n    x();\n}\n").get(0).getDescription().isEmpty(),
                "a region carries a description");
    }

    private static void checkRegions(CharSequence text, String expected, String what) {
        StringBuilder actual = new StringBuilder();
        for (OskelFolding.Region region : OskelFolding.regions(text)) {
            if (actual.length() > 0) {
                actual.append(' ');
            }
            actual.append(region.getDescription()).append('[')
                    .append(hidden(text, region).replace("\n", "\\n")).append(']');
        }
        check(expected.equals(actual.toString()), what + ": got [" + actual + "]");
    }

    private static String hidden(CharSequence text, OskelFolding.Region region) {
        return text.subSequence(region.getStart(), region.getEnd()).toString();
    }

    private static void checkIndent(OskelIndentation.Indent indent, String expected, String what) {
        check(expected.equals(indent.getText()), what + ": got [" + indent.getText() + "]");
    }

    /** Runs the real compiler on {@code source} and checks the parsed position. */
    private static void diagnosticsOf(File compiler, String name, String source) throws IOException {
        File file = File.createTempFile("oskel-selftest-" + name, ".oskl");
        try {
            Files.write(file.toPath(), source.getBytes(StandardCharsets.UTF_8));
            OskelCompiler.Result result = OskelCompiler.check(compiler, file);
            if (!check(result.started(), name + ": the compiler started")) {
                return;
            }
            check(result.getExitCode() == 65, name + ": a compile error exits 65, got " + result.getExitCode());
            List<OskelDiagnostics.Diagnostic> found = OskelDiagnostics.parse(result.getOutput(), source);
            if (!check(found.size() == 1, name + ": one diagnostic, got " + found.size())) {
                return;
            }
            OskelDiagnostics.Diagnostic diagnostic = found.get(0);
            check(diagnostic.getSeverity() == OskelDiagnostics.Severity.ERROR, name + ": it is an error");
            int[] expected = caret(result.getOutput());
            check(diagnostic.getLine() == expected[0],
                    name + ": line " + diagnostic.getLine() + ", the caret says " + expected[0]);
            check(diagnostic.getColumn() == expected[1],
                    name + ": column " + diagnostic.getColumn() + ", the caret says " + expected[1]);
        } finally {
            file.delete();
        }
    }

    /**
     * The line and character column of the {@code ^} in the compiler's snippet,
     * which is what a reader sees. The snippet is
     * {@code 2 |   let s = "x";} followed by {@code   |      ^}.
     */
    private static int[] caret(String output) {
        String[] lines = output.split("\r?\n", -1);
        for (int i = 0; i < lines.length; i++) {
            int marker = lines[i].indexOf('^');
            if (marker < 0 || i == 0) {
                continue;
            }
            String quoted = lines[i - 1];
            int codeStart = quoted.indexOf("| ");
            if (codeStart < 0) {
                continue;
            }
            codeStart += 2;
            String header = quoted.substring(0, quoted.indexOf('|')).trim();
            return new int[]{Integer.parseInt(header), marker - codeStart + 1};
        }
        throw new IllegalStateException("the compiler printed no caret:\n" + output);
    }

    private static boolean check(boolean condition, String what) {
        checks++;
        if (!condition) {
            failures++;
            System.out.println("FAIL: " + what);
        }
        return condition;
    }
}
