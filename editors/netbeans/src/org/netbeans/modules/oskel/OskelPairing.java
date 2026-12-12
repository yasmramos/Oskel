package org.netbeans.modules.oskel;

/**
 * Decides what typing a character should do, independently of any editor API so
 * it can be unit-tested.
 *
 * <p>The pairs mirror the VS Code extension's {@code autoClosingPairs}: the three
 * bracket kinds and the double quote (Oskel has no character literal, so a
 * single quote is an ordinary character). Typing a pair over a selection wraps
 * it, and typing it over a selection that already carries the pair removes it,
 * which is what the extension's {@code surroundingPairs} do.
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
                || after == '}' || after == ';' || after == ',' || after == '.' || after == ':'
                || after == '>') {
            return Action.INSERT_PAIR;
        }
        if (typed == '"' && !Character.isLetterOrDigit(after) && after != '_' && after != '"') {
            return Action.INSERT_PAIR;
        }
        return Action.NONE;
    }
    /**
     * The text a pair typed over a selection should leave behind: the selection
     * between the two characters, or {@code null} when the pair does not wrap.
     */
    public static String wrap(char typed, String selection) {
        char closer = closerFor(typed);
        if (closer == 0 || selection.isEmpty()) {
            return null;
        }
        if (typed == '"' && selection.indexOf('"') >= 0) {
            // A quote inside the text would end the string early; the user is
            // typing a delimiter, not asking for a nested one.
            return null;
        }
        return typed + selection + closer;
    }

    /**
     * The selection without the pair it already carries, or {@code null} when it
     * does not carry the typed pair. This is what makes a second keystroke undo
     * the first, the toggle the extension's {@code surroundingPairs} give.
     */
    public static String unwrap(char typed, String selection) {
        char closer = closerFor(typed);
        if (closer == 0 || selection.length() < 2
                || selection.charAt(0) != typed || selection.charAt(selection.length() - 1) != closer) {
            return null;
        }
        return selection.substring(1, selection.length() - 1);
    }
}
