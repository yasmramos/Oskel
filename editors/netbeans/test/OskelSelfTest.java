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
 * {@code nbjunit} module, which a binary distribution does not ship. The three
 * classes this drives ({@code OskelCompiler}, {@code OskelDiagnostics},
 * {@code OskelPairing}) import nothing from NetBeans on purpose, so plain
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
        pairing();
        columns();
        clampPositions();
        indentation();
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
        File dir = new File("/tmp");
        check(new File("oskel").equals(OskelCompiler.resolve("", dir)), "an empty setting is the PATH name");
        check(new File("oskel").equals(OskelCompiler.resolve(null, dir)), "a missing setting is the PATH name");
        check(new File("/usr/bin/oskel").equals(OskelCompiler.resolve(" /usr/bin/oskel ", dir)),
                "an absolute setting is trimmed and kept");
        check(new File(dir, "tools/oskel").equals(OskelCompiler.resolve("tools/oskel", dir)),
                "a relative path resolves against the source directory");
        check(new File("oskelc").equals(OskelCompiler.resolve("oskelc", dir)),
                "a bare name stays a bare name");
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
