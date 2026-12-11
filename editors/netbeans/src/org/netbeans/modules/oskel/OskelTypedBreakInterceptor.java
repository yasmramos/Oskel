package org.netbeans.modules.oskel;

import javax.swing.text.BadLocationException;
import javax.swing.text.Document;
import org.netbeans.api.editor.mimelookup.MimePath;
import org.netbeans.api.editor.mimelookup.MimeRegistration;
import org.netbeans.spi.editor.typinghooks.TypedBreakInterceptor;

/**
 * The Enter key: keeps the current indentation, indents one level after an
 * unclosed bracket and splits a bracket pair onto three lines.
 *
 * <p>The decision is in {@link OskelIndentation}; this class only reads the line
 * and replaces the typed newline, so the rules stay unit-testable.
 */
public final class OskelTypedBreakInterceptor implements TypedBreakInterceptor {

    @MimeRegistration(mimeType = OskelDataObject.MIME_TYPE, service = TypedBreakInterceptor.Factory.class)
    public static final class Factory implements TypedBreakInterceptor.Factory {

        @Override
        public TypedBreakInterceptor createTypedBreakInterceptor(MimePath mimePath) {
            return new OskelTypedBreakInterceptor();
        }
    }

    @Override
    public boolean beforeInsert(Context context) throws BadLocationException {
        return false;
    }

    @Override
    public void insert(MutableContext context) throws BadLocationException {
        Document document = context.getDocument();
        int offset = context.getBreakInsertOffset();
        String before = lineBefore(document, offset);
        String after = lineAfter(document, offset);
        OskelIndentation.Indent indent = OskelIndentation.onEnter(
                previousLine(document, offset), before, after, OskelIndentation.unitFor(before));
        context.setText(indent.getText(), 0, indent.getCaretOffset());
    }

    @Override
    public void afterInsert(Context context) throws BadLocationException {
    }

    @Override
    public void cancelled(Context context) {
    }

    /** The text from the start of the line to {@code offset}. */
    static String lineBefore(Document document, int offset) throws BadLocationException {
        int start = offset;
        while (start > 0 && document.getText(start - 1, 1).charAt(0) != '\n') {
            start--;
        }
        return document.getText(start, offset - start);
    }

    /** The whole line above the one {@code offset} is on, or "" at the top. */
    static String previousLine(Document document, int offset) throws BadLocationException {
        int start = offset;
        while (start > 0 && document.getText(start - 1, 1).charAt(0) != '\n') {
            start--;
        }
        if (start == 0) {
            return "";
        }
        int end = start - 1;
        int begin = end;
        while (begin > 0 && document.getText(begin - 1, 1).charAt(0) != '\n') {
            begin--;
        }
        return document.getText(begin, end - begin);
    }

    /** The text from {@code offset} to the end of the line. */
    static String lineAfter(Document document, int offset) throws BadLocationException {
        int end = offset;
        while (end < document.getLength() && document.getText(end, 1).charAt(0) != '\n') {
            end++;
        }
        return document.getText(offset, end - offset);
    }
}
