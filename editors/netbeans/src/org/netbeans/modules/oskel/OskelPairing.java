package org.netbeans.modules.oskel;

/**
 * Decides what typing a character should do, independently of any editor API so
 * it can be unit-tested.
 *
 * <p>The pairs mirror the VS Code extension's {@code autoClosingPairs}: the three
 * bracket kinds and the double quote (Oskel has no character literal, so a
 * single quote is an ordinary character).
 */
public final class OskelPairing {

    private OskelPairing() {
    }

    public enum Action {
        /** Type the character as usual. */
        NONE,
        /** The character is already there: move over it instead of inserting. */
        SKIP_CLOSER,
        /** Insert the character and its partner, leaving the caret between them. */
        INSERT_PAIR
    }

    /** The partner of an opening character, or {@code 0} when it has none. */
    public static char closerFor(char opener) {
        switch (opener) {
            case '(':
                return ')';
            case '[':
                return ']';
            case '{':
                return '}';
            case '"':
                return '"';
            default:
                return 0;
        }
    }

    /**
     * @param typed the character being typed
     * @param before the character before the caret, or {@code 0} at the start
     * @param after the character after the caret, or {@code 0} at the end
     */
    public static Action decide(char typed, char before, char after) {
        char closer = closerFor(typed);
        if (closer != 0 && after == closer) {
            // Typing a closer right before its partner skips over it. For a quote
            // the previous character matters: `"` after a letter opens a new
            // string, it does not close the one behind the caret.
            if (typed != '"' || before != '\\') {
                return Action.SKIP_CLOSER;
            }
        }
        if (closer == 0) {
            return Action.NONE;
        }
        if (before == '\\') {
            return Action.NONE;
        }
        if (after == 0 || Character.isWhitespace(after) || after == ')' || after == ']'
                || after == '}' || after == ';' || after == ',' || after == '.') {
            return Action.INSERT_PAIR;
        }
        if (typed == '"' && !Character.isLetterOrDigit(after) && after != '_' && after != '"') {
            return Action.INSERT_PAIR;
        }
        return Action.NONE;
    }
}
