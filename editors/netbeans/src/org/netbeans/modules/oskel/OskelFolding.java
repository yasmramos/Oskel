package org.netbeans.modules.oskel;

import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.Deque;
import java.util.List;

/**
 * Where the editor may fold, decided without any editor API so it can be
 * unit-tested.
 *
 * <p>Three shapes fold, the same three a reader expects from the VS Code
 * extension: a {@code { }} block whose braces sit on different lines, a block
 * comment that spans lines, and the {@code // region} … {@code // endregion}
 * markers the extension's {@code folding} entry declares. A region hides whole
 * lines only, so the opening line stays visible and the closing brace keeps its
 * own line: the returned offsets start after the line terminator of the opening
 * line and stop at the start of the closing one.
 *
 * <p>Braces inside a string or a comment do not open a block, which is why the
 * scan is a small state machine rather than a count of {@code {} characters.
 */
public final class OskelFolding {

    /** What a foldable range is. */
    public enum Kind {
        /** A {@code { … }} block. */
        BLOCK,
        /** A block comment that spans lines. */
        COMMENT,
        /** A {@code // region} … {@code // endregion} pair. */
        REGION
    }

    /** A range of the document the editor can collapse. */
    public static final class Region {

        private final int start;
        private final int end;
        private final Kind kind;

        Region(int start, int end, Kind kind) {
            this.start = start;
            this.end = end;
            this.kind = kind;
        }

        /** The first hidden offset. */
        public int getStart() {
            return start;
        }

        /** The offset the fold stops at, exclusive. */
        public int getEnd() {
            return end;
        }

        public Kind getKind() {
            return kind;
        }

        public String getDescription() {
            switch (kind) {
                case COMMENT:
                    return "comment";
                case REGION:
                    return "region";
                default:
                    return "block";
            }
        }

        @Override
        public String toString() {
            return getDescription() + "[" + start + "," + end + ")";
        }
    }

    private OskelFolding() {
    }

    /**
     * @param text the whole document
     * @return the foldable ranges, outermost first, none crossing another
     */
    public static List<Region> regions(CharSequence text) {
        int n = text.length();
        List<Region> found = new ArrayList<>();
        Deque<Integer> braces = new ArrayDeque<>();
        int regionStart = -1;
        for (int i = 0; i < n; i++) {
            char c = text.charAt(i);
            if (c == '/' && i + 1 < n && text.charAt(i + 1) == '/') {
                int eol = newline(text, i);
                String comment = text.subSequence(i + 2, eol).toString();
                if (regionStart < 0 && marker(comment, "region")) {
                    regionStart = eol < n ? eol + 1 : -1;
                } else if (regionStart >= 0 && marker(comment, "endregion")) {
                    int start = regionStart;
                    int end = lineStart(text, i);
                    if (end > start) {
                        found.add(new Region(start, end, Kind.REGION));
                    }
                    regionStart = -1;
                }
                i = eol - 1;
            } else if (c == '/' && i + 1 < n && text.charAt(i + 1) == '*') {
                int close = indexOf(text, "*/", i + 2);
                if (close < 0) {
                    break;
                }
                int eol = newline(text, i);
                if (eol < close) {
                    int start = eol + 1;
                    int end = lineStart(text, close);
                    if (end > start) {
                        found.add(new Region(start, end, Kind.COMMENT));
                    }
                }
                i = close + 1;
            } else if (c == '"') {
                i = endOfString(text, i);
            } else if (c == '{') {
                braces.push(i);
            } else if (c == '}' && !braces.isEmpty()) {
                int open = braces.pop();
                int eol = newline(text, open);
                if (eol < n) {
                    int start = eol + 1;
                    int end = lineStart(text, i);
                    if (end > start) {
                        found.add(new Region(start, end, Kind.BLOCK));
                    }
                }
            }
        }
        return withoutCrossings(found);
    }

    /** The offset of the {@code '\n'} at or after {@code from}, or the length. */
    private static int newline(CharSequence text, int from) {
        int i = from;
        while (i < text.length() && text.charAt(i) != '\n') {
            i++;
        }
        return i;
    }

    private static int lineStart(CharSequence text, int offset) {
        int i = Math.min(offset, text.length());
        while (i > 0 && text.charAt(i - 1) != '\n') {
            i--;
        }
        return i;
    }

    private static int indexOf(CharSequence text, String what, int from) {
        int n = text.length();
        for (int i = from; i + what.length() <= n; i++) {
            int j = 0;
            while (j < what.length() && text.charAt(i + j) == what.charAt(j)) {
                j++;
            }
            if (j == what.length()) {
                return i;
            }
        }
        return -1;
    }

    /** The offset of the closing quote, or of the newline ending the string. */
    private static int endOfString(CharSequence text, int open) {
        int n = text.length();
        for (int i = open + 1; i < n; i++) {
            char c = text.charAt(i);
            if (c == '\\') {
                i++;
            } else if (c == '"' || c == '\n') {
                return i;
            }
        }
        return n - 1;
    }

    /** Whether a comment body is the given marker, with the optional {@code #}. */
    private static boolean marker(String comment, String word) {
        int i = 0;
        while (i < comment.length() && Character.isWhitespace(comment.charAt(i))) {
            i++;
        }
        if (i < comment.length() && comment.charAt(i) == '#') {
            i++;
        }
        if (!comment.regionMatches(i, word, 0, word.length())) {
            return false;
        }
        int after = i + word.length();
        return after == comment.length() || !Character.isLetterOrDigit(comment.charAt(after))
                && comment.charAt(after) != '_';
    }

    /**
     * Keeps the outermost ranges only: a marker pair that starts inside a block
     * and ends outside it would cross a fold, and the hierarchy cannot hold two
     * ranges that overlap without nesting.
     */
    private static List<Region> withoutCrossings(List<Region> regions) {
        List<Region> sorted = new ArrayList<>(regions);
        sorted.sort(Comparator.<Region>comparingInt(Region::getStart)
                .thenComparing(Comparator.comparingInt(Region::getEnd).reversed()));
        List<Region> kept = new ArrayList<>();
        for (Region candidate : sorted) {
            boolean crossing = false;
            for (Region other : kept) {
                boolean startsInside = candidate.getStart() >= other.getStart()
                        && candidate.getStart() < other.getEnd();
                boolean endsInside = candidate.getEnd() > other.getStart()
                        && candidate.getEnd() <= other.getEnd();
                if (startsInside != endsInside) {
                    crossing = true;
                    break;
                }
            }
            if (!crossing) {
                kept.add(candidate);
            }
        }
        return kept;
    }
}
