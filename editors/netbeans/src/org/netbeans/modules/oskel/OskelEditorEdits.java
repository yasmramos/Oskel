package org.netbeans.modules.oskel;

import javax.swing.text.BadLocationException;
import javax.swing.text.Document;
import javax.swing.text.JTextComponent;

/**
 * The document edits the editor hooks perform, kept apart from the NetBeans
 * entry points so the module's unit test can drive them with a plain Swing
 * document: the decisions live in {@link OskelPairing} and {@link OskelComments},
 * and this class is the only place that moves a caret or rewrites text.
 */
final class OskelEditorEdits {

    private OskelEditorEdits() {
    }

    static String text(Document document) {
        try {
            return document.getText(0, document.getLength());
        } catch (BadLocationException ex) {
            return "";
        }
    }

    /**
     * A pair typed over a selection puts the selection between the two
     * characters, or removes the pair the selection already carries.
     *
     * @return whether the document changed
     */
    static boolean wrapSelection(JTextComponent component, char typed) throws BadLocationException {
        int start = component.getSelectionStart();
        int end = component.getSelectionEnd();
        if (start == end) {
            return false;
        }
        Document document = component.getDocument();
        String selection = document.getText(start, end - start);
        String unwrapped = OskelPairing.unwrap(typed, selection);
        if (unwrapped != null) {
            replace(document, start, end - start, unwrapped);
            component.setCaretPosition(start + unwrapped.length());
            return true;
        }
        String wrapped = OskelPairing.wrap(typed, selection);
        if (wrapped == null) {
            return false;
        }
        replace(document, start, end - start, wrapped);
        component.setCaretPosition(start + 1 + selection.length());
        return true;
    }

    /**
     * Toggles a block comment around the selection, or around the caret's line.
     *
     * @return whether the document changed
     */
    static boolean toggleBlock(JTextComponent component) throws BadLocationException {
        Document document = component.getDocument();
        OskelComments.Edit edit = OskelComments.toggleBlock(text(document),
                component.getSelectionStart(), component.getSelectionEnd());
        if (edit == null) {
            return false;
        }
        replace(document, edit.getStart(), edit.getEnd() - edit.getStart(), edit.getText());
        component.setCaretPosition(Math.min(edit.getStart() + edit.getText().length(),
                document.getLength()));
        return true;
    }

    private static void replace(Document document, int offset, int length, String text)
            throws BadLocationException {
        document.remove(offset, length);
        document.insertString(offset, text, null);
    }
}
