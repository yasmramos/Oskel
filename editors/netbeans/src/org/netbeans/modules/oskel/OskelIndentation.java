package org.netbeans.modules.oskel;

/**
 * What the Enter key inserts, decided without any editor API so it can be
 * unit-tested.
 *
 * <p>It mirrors the VS Code extension's {@code indentationRules}: a line that
 * ends with an unclosed bracket indents one level, and a line whose only content
 * is whitespace before a closer is dedented. Pressing Enter between an opener
 * and its closer splits them onto three lines, which is what the auto-closing
 * pair in {@link OskelPairing} leaves the caret inside.
 *
 * <p>A double quote is not an indent trigger even though {@link OskelPairing}
 * pairs it: a string that continues onto the next line is a concatenation, not a
 * nested block.
 *
 * <p>A block comment continues the way the extension's {@code onEnterRules}
 * say it does: Enter inside a block comment starts the next line with
 * {@code *}, aligned under the opener, so a long comment does not need its
 * stars typed by hand.
 */
public final class OskelIndentation {

    /** The unit used when the line does not show one. */
    public static final String DEFAULT_UNIT = "    ";

    private OskelIndentation() {
    }

    /** The text to insert and where the caret goes inside it. */
    public static final class Indent {

        private final String text;
        private final int caretOffset;

        Indent(String text, int caretOffset) {
            this.text = text;
            this.caretOffset = caretOffset;
        }

        public String getText() {
            return text;
        }

        public int getCaretOffset() {
            return caretOffset;
        }
    }

    /**
     * @param before the text from the start of the line to the caret
     * @param after the text from the caret to the end of the line
     * @param unit the indentation unit, as {@link #unitFor} answers it
     */
    public static Indent onEnter(String before, String after, String unit) {
        return onEnter("", before, after, unit);
    }

    /**
     * @param previousLine the whole line above the caret, which is where a block
     *        comment the caret's line has not opened yet begins
     * @param before the text from the start of the line to the caret
     * @param after the text from the caret to the end of the line
     * @param unit the indentation unit, as {@link #unitFor} answers it
     */
    public static Indent onEnter(String previousLine, String before, String after, String unit) {
        String base = leadingWhitespace(before);
        if (opensBlockComment(before)
                || (before.trim().isEmpty() && opensBlockComment(previousLine))) {
            String text = "\n" + base + " * ";
            return new Indent(text, text.length());
        }
        char closer = closingFor(lastNonSpace(before));
        char next = firstNonSpace(after);
        if (closer != 0 && next == closer) {
            String body = base + unit;
            return new Indent("\n" + body + "\n" + base, 1 + body.length());
        }
        if (closer != 0) {
            String text = "\n" + base + unit;
            return new Indent(text, text.length());
        }
        if (next == '}' || next == ')' || next == ']') {
            String text = "\n" + dedent(base, unit);
            return new Indent(text, text.length());
        }
        String text = "\n" + base;
        return new Indent(text, text.length());
    }

    /** The unit the line before the caret is indented with. */
    public static String unitFor(String before) {
        return leadingWhitespace(before).indexOf('\t') >= 0 ? "\t" : DEFAULT_UNIT;
    }

    /** Whether {@code line} opens a block comment it does not close. */
    static boolean opensBlockComment(String line) {
        int open = line.lastIndexOf("/*");
        return open >= 0 && line.indexOf("*/", open + 2) < 0;
    }

    private static char closingFor(char opener) {
        switch (opener) {
            case '{':
                return '}';
            case '(':
                return ')';
            case '[':
                return ']';
            default:
                return 0;
        }
    }

    private static String dedent(String base, String unit) {
        if (unit.length() > 0 && base.endsWith(unit)) {
            return base.substring(0, base.length() - unit.length());
        }
        return base.length() > 0 && base.charAt(base.length() - 1) == ' '
                ? base.substring(0, base.length() - 1)
                : base;
    }

    private static String leadingWhitespace(String text) {
        int length = 0;
        while (length < text.length() && (text.charAt(length) == ' ' || text.charAt(length) == '\t')) {
            length++;
        }
        return text.substring(0, length);
    }

    private static char lastNonSpace(String text) {
        for (int i = text.length() - 1; i >= 0; i--) {
            char c = text.charAt(i);
            if (c != ' ' && c != '\t') {
                return c;
            }
        }
        return 0;
    }

    private static char firstNonSpace(String text) {
        for (int i = 0; i < text.length(); i++) {
            char c = text.charAt(i);
            if (c != ' ' && c != '\t') {
                return c;
            }
        }
        return 0;
    }
}
