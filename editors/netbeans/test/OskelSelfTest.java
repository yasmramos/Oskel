package org.netbeans.modules.oskel;

import java.io.File;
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
 * {@code OskelComments} and {@code OskelFolding}) import nothing from NetBeans
 * on purpose, so plain
 * {@code javac} and {@code java} exercise them; {@code tests/check_netbeans_module.cmake}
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
        columns();
        clampPositions();
        indentation();
        comments();
        folding();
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
