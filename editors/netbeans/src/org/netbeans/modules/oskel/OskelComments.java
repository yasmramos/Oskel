package org.netbeans.modules.oskel;

import java.util.ArrayList;
import java.util.List;

/**
 * What "toggle comment" does to a selection, decided without any editor API so
 * it can be unit-tested.
 *
 * <p>Oskel has one comment form a line can carry, {@code //}; the block form is
 * for a comment inside an expression, not for switching a selection between two
 * styles, so the action only adds and removes the line prefix. That is what the
 * VS Code extension's {@code comments} entry declares first, and it keeps the
 * action idempotent: pressing the key twice restores the original text.
 *
 * <p>The selection is widened to whole lines, blank lines are left alone, and
 * the prefix goes after the line's indentation, so toggling never moves the code
 * horizontally. The returned {@link Edit} replaces a range of the document, which
 * is what lets the line terminators survive untouched: a file saved with CRLF
 * keeps its CRLF.
 */
public final class OskelComments {

    /** The line comment prefix. */
    public static final String PREFIX = "//";

    private OskelComments() {
    }

    /** A replacement of {@code [start, end)} with {@code text}. */
    public static final class Edit {

        private final int start;
        private final int end;
        private final String text;

        Edit(int start, int end, String text) {
            this.start = start;
            this.end = end;
            this.text = text;
        }

        public int getStart() {
            return start;
        }

        public int getEnd() {
            return end;
        }

        public String getText() {
            return text;
        }
    }

    /**
     * @param text the whole document
     * @param selStart the selection start
     * @param selEnd the selection end, equal to {@code selStart} for a caret
     * @return the edit to apply, or {@code null} when the selection has no line
     *         with content and there is nothing to do
     */
    public static Edit toggle(CharSequence text, int selStart, int selEnd) {
        int from = Math.max(0, Math.min(selStart, text.length()));
        int to = Math.max(from, Math.min(selEnd, text.length()));
        if (to > from && (text.charAt(to - 1) == '\n' || text.charAt(to - 1) == '\r')) {
            to--;
        }
        int start = lineStart(text, from);
        int end = lineEnd(text, to);

        List<String> bodies = new ArrayList<>();
        List<String> terminators = new ArrayList<>();
        boolean any = false;
        boolean all = true;
        for (int p = start; ; ) {
            int q = p;
            while (q < end && text.charAt(q) != '\n') {
                q++;
            }
            String body = text.subSequence(p, q).toString();
            String terminator = q < end ? "\n" : "";
            if (body.endsWith("\r")) {
                body = body.substring(0, body.length() - 1);
                terminator = "\r" + terminator;
            }
            bodies.add(body);
            terminators.add(terminator);
            if (!isBlank(body)) {
                any = true;
                if (!isCommented(body)) {
                    all = false;
                }
            }
            if (q >= end) {
                break;
            }
            p = q + 1;
        }
        if (!any) {
            return null;
        }
        StringBuilder replacement = new StringBuilder();
        for (int i = 0; i < bodies.size(); i++) {
            String body = bodies.get(i);
            if (!isBlank(body)) {
                body = all ? uncomment(body) : comment(body);
            }
            replacement.append(body).append(terminators.get(i));
        }
        return new Edit(start, end, replacement.toString());
    }

    /** The offset of the first character of the line {@code offset} is on. */
    static int lineStart(CharSequence text, int offset) {
        int i = Math.min(offset, text.length());
        while (i > 0 && text.charAt(i - 1) != '\n') {
            i--;
        }
        return i;
    }

    /** The offset of the line terminator ending the line {@code offset} is on. */
    static int lineEnd(CharSequence text, int offset) {
        int i = Math.min(offset, text.length());
        while (i < text.length() && text.charAt(i) != '\n') {
            i++;
        }
        return i;
    }

    static boolean isBlank(String line) {
        for (int i = 0; i < line.length(); i++) {
            char c = line.charAt(i);
            if (c != ' ' && c != '\t') {
                return false;
            }
        }
        return true;
    }

    static boolean isCommented(String line) {
        int indent = indentLength(line);
        return line.startsWith(PREFIX, indent);
    }

    static String comment(String line) {
        int indent = indentLength(line);
        return line.substring(0, indent) + PREFIX + " " + line.substring(indent);
    }

    static String uncomment(String line) {
        int indent = indentLength(line);
        if (!line.startsWith(PREFIX, indent)) {
            return line;
        }
        int at = indent + PREFIX.length();
        if (at < line.length() && line.charAt(at) == ' ') {
            at++;
        }
        return line.substring(0, indent) + line.substring(at);
    }

    private static int indentLength(String line) {
        int i = 0;
        while (i < line.length() && (line.charAt(i) == ' ' || line.charAt(i) == '\t')) {
            i++;
        }
        return i;
    }
}
