package org.netbeans.modules.oskel;

import javax.swing.text.BadLocationException;
import javax.swing.text.Document;
import javax.swing.text.JTextComponent;
import org.netbeans.api.editor.mimelookup.MimePath;
import org.netbeans.api.editor.mimelookup.MimeRegistration;
import org.netbeans.spi.editor.typinghooks.TypedTextInterceptor;

/**
 * Auto-closing brackets and quotes, the half of the VS Code extension's
 * {@code language-configuration.json} that is not a setting.
 *
 * <p>The decision is in {@link OskelPairing}; this class only moves the caret and
 * rewrites the typed text, so the rules stay unit-testable.
 */
public final class OskelTypedTextInterceptor implements TypedTextInterceptor {

    @MimeRegistration(mimeType = OskelDataObject.MIME_TYPE, service = TypedTextInterceptor.Factory.class)
    public static final class Factory implements TypedTextInterceptor.Factory {

        @Override
        public TypedTextInterceptor createTypedTextInterceptor(MimePath mimePath) {
            return new OskelTypedTextInterceptor();
        }
    }

    @Override
    public boolean beforeInsert(Context context) throws BadLocationException {
        String text = context.getText();
        if (text.length() != 1) {
            return false;
        }
        Document document = context.getDocument();
        JTextComponent component = context.getComponent();
        char typed = text.charAt(0);
        int selectionStart = component.getSelectionStart();
        int selectionEnd = component.getSelectionEnd();
        if (selectionStart != selectionEnd) {
            return wrapSelection(document, component, typed, selectionStart, selectionEnd);
        }
        int offset = context.getOffset();
        char before = offset > 0 ? document.getText(offset - 1, 1).charAt(0) : 0;
        char after = offset < document.getLength() ? document.getText(offset, 1).charAt(0) : 0;
        if (OskelPairing.decide(typed, before, after) == OskelPairing.Action.SKIP_CLOSER) {
            component.setCaretPosition(Math.min(offset + 1, document.getLength()));
            return true;
        }
        return false;
    }

    /**
     * A pair typed over a selection replaces it instead of the selection: the
     * text goes between the two characters, or, when the selection already
     * carries them, the pair is removed.
     */
    private static boolean wrapSelection(Document document, JTextComponent component, char typed,
            int start, int end) throws BadLocationException {
        String selection = document.getText(start, end - start);
        String unwrapped = OskelPairing.unwrap(typed, selection);
        if (unwrapped != null) {
            document.remove(start, end - start);
            document.insertString(start, unwrapped, null);
            component.setCaretPosition(start + unwrapped.length());
            return true;
        }
        String wrapped = OskelPairing.wrap(typed, selection);
        if (wrapped == null) {
            return false;
        }
        document.remove(start, end - start);
        document.insertString(start, wrapped, null);
        component.setCaretPosition(start + 1 + selection.length());
        return true;
    }

    @Override
    public void insert(MutableContext context) throws BadLocationException {
        String text = context.getText();
        if (text.length() != 1) {
            return;
        }
        Document document = context.getDocument();
        int offset = context.getOffset();
        char typed = text.charAt(0);
        char before = offset > 0 ? document.getText(offset - 1, 1).charAt(0) : 0;
        char after = offset < document.getLength() ? document.getText(offset, 1).charAt(0) : 0;
        char closer = OskelPairing.closerFor(typed);
        if (closer != 0 && OskelPairing.decide(typed, before, after) == OskelPairing.Action.INSERT_PAIR) {
            context.setText(new String(new char[]{typed, closer}), 1);
        }
    }

    @Override
    public void afterInsert(Context context) throws BadLocationException {
    }

    @Override
    public void cancelled(Context context) {
    }
}
