package org.netbeans.modules.oskel;

import java.util.ArrayList;
import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Turns the compiler's stderr into editor positions.
 *
 * <p>The compiler prints one header per problem and then a three-line snippet:
 *
 * <pre>
 * bad.oskl:3:7: error: cannot assign 'string' to 'int' in 'x'
 *   |
 * 3 |   x = "no";
 *   |       ^
 * </pre>
 *
 * Only the header carries a position, so the snippet lines are ignored. The file
 * name is greedy up to the last {@code :<line>:<col>:} triple because a Windows
 * path holds a colon of its own ({@code C:\src\a.oskl:3:7: ...}).
 *
 * <p>The compiler counts its column in <b>UTF-8 bytes</b>, but a Swing
 * {@code Document} counts UTF-16 code units. They agree only while the line is
 * ASCII: {@code aññ} before the error moves the byte column two ahead of the
 * character the author sees, and an emoji moves it two the other way (4 bytes,
 * 2 units). The header's column is therefore converted against the document
 * text, which the caller already has.
 *
 * <p>Like {@code OskelCompiler}, this class imports nothing from NetBeans so the
 * unit test can exercise it without an IDE.
 */
public final class OskelDiagnostics {

    private static final Pattern HEADER =
            Pattern.compile("^(.*):(\\d+):(\\d+): (error|warning|runtime error): (.*)$");

    private OskelDiagnostics() {
    }

    public enum Severity {
        ERROR,
        WARNING
    }

    /** One problem: both positions are 1-based, as the compiler reports them. */
    public static final class Diagnostic {

        private final int line;
        private final int column;
        private final Severity severity;
        private final String message;

        Diagnostic(int line, int column, Severity severity, String message) {
            this.line = line;
            this.column = column;
            this.severity = severity;
            this.message = message;
        }

        public int getLine() {
            return line;
        }

        public int getColumn() {
            return column;
        }

        public Severity getSeverity() {
            return severity;
        }

        public String getMessage() {
            return message;
        }

        @Override
        public String toString() {
            return line + ":" + column + " " + severity + " " + message;
        }
    }

    public static List<Diagnostic> parse(String output, String source) {
        String[] lines = source.split("\n", -1);
        int[] lengths = new int[lines.length];
        for (int i = 0; i < lines.length; i++) {
            lengths[i] = lineLength(lines[i]);
        }
        List<Diagnostic> found = new ArrayList<>();
        for (String raw : output.split("\r?\n", -1)) {
            Matcher match = HEADER.matcher(raw);
            if (!match.matches()) {
                continue;
            }
            int line = Integer.parseInt(match.group(2));
            int column = Integer.parseInt(match.group(3));
            String text = line >= 1 && line <= lines.length ? lines[line - 1] : null;
            // A line the document does not have (an error inside an imported
            // module) cannot be converted, so `clamp` brings it into range.
            int converted = text == null
                    ? column
                    : byteColumnToUtf16(stripCarriageReturn(text), column);
            int[] position = clamp(line, converted, lengths);
            Severity severity = "warning".equals(match.group(4)) ? Severity.WARNING : Severity.ERROR;
            found.add(new Diagnostic(position[0], position[1], severity, match.group(5).trim()));
        }
        return found;
    }

    /**
     * The compiler exits 65 for a compile error and 0 otherwise, warnings
     * included. A non-zero exit with nothing parsed means the binary itself
     * refused the invocation, and the user has to see why instead of a silent
     * "no problems".
     */
    public static String messageForFailure(String output, int exitCode) {
        String text = output == null ? "" : output.trim();
        if (text.isEmpty()) {
            return "oskel exited with code " + exitCode + " and printed nothing.";
        }
        return text.split("\r?\n", -1)[0].trim();
    }

    /**
     * A diagnostic that points past the end of the document would be dropped by
     * the editor, so the position is clamped to a line that exists. That happens
     * with a real compiler behaviour: an error inside an imported module is
     * reported under the <em>root</em> file's name with the module's line and
     * column, so the position can name a line the open document does not have.
     */
    static int[] clamp(int line, int column, int[] lengths) {
        int clampedLine = Math.min(Math.max(line, 1), Math.max(lengths.length, 1));
        int length = clampedLine >= 1 && clampedLine <= lengths.length ? lengths[clampedLine - 1] : 0;
        int clampedColumn = Math.min(Math.max(column, 1), length + 1);
        return new int[]{clampedLine, clampedColumn};
    }

    /** 1-based UTF-8 byte column to 1-based UTF-16 column on that line. */
    public static int byteColumnToUtf16(String lineText, int byteColumn) {
        int target = byteColumn - 1;
        int bytes = 0;
        int units = 0;
        while (units < lineText.length()) {
            int codePoint = lineText.codePointAt(units);
            int width = utf8Length(codePoint);
            if (bytes + width > target) {
                break;
            }
            bytes += width;
            units += codePoint > 0xffff ? 2 : 1;
        }
        return units + 1;
    }

    private static int lineLength(String text) {
        return stripCarriageReturn(text).length();
    }

    private static String stripCarriageReturn(String text) {
        return text.endsWith("\r") ? text.substring(0, text.length() - 1) : text;
    }

    private static int utf8Length(int codePoint) {
        if (codePoint < 0x80) {
            return 1;
        }
        if (codePoint < 0x800) {
            return 2;
        }
        if (codePoint < 0x10000) {
            return 3;
        }
        return 4;
    }
}
