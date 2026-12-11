package org.netbeans.modules.oskel;

import java.io.File;
import javax.swing.text.BadLocationException;
import javax.swing.text.Document;
import org.netbeans.api.editor.mimelookup.MimeRegistration;
import org.netbeans.modules.editor.NbEditorUtilities;
import org.netbeans.modules.editor.indent.spi.Context;
import org.netbeans.modules.editor.indent.spi.ExtraLock;
import org.netbeans.modules.editor.indent.spi.ReformatTask;
import org.openide.awt.StatusDisplayer;
import org.openide.filesystems.FileObject;
import org.openide.filesystems.FileUtil;
import org.openide.util.Exceptions;

/**
 * Format Document, and whatever the IDE runs as "reformat on save": the text
 * goes through the compiler's own formatter.
 *
 * <p>The formatter is file-scoped -- it re-emits the whole token stream -- so a
 * selection formats the file it belongs to. The README says so, because the
 * alternative (silently doing nothing on a selection) is worse.
 *
 * <p>The document is edited with the smallest replacement that turns the old
 * text into the new one, so the caret, the selection and the undo entry stay
 * where the user left them instead of being thrown to the top of the file.
 */
public final class OskelReformatTask implements ReformatTask {

    @MimeRegistration(mimeType = OskelDataObject.MIME_TYPE, service = ReformatTask.Factory.class)
    public static final class Factory implements ReformatTask.Factory {

        @Override
        public ReformatTask createTask(Context context) {
            return new OskelReformatTask(context);
        }
    }

    private final Context context;

    OskelReformatTask(Context context) {
        this.context = context;
    }

    @Override
    public void reformat() throws BadLocationException {
        Document document = context.document();
        if (document == null) {
            return;
        }
        String text = textOf(document);
        if (text.trim().isEmpty()) {
            return;
        }
        FileObject file = NbEditorUtilities.getFileObject(document);
        File source = file == null ? null : FileUtil.toFile(file);
        File dir = source == null ? null : source.getParentFile();
        String name = file == null ? "the buffer" : file.getNameExt();
        String formatted;
        try {
            formatted = OskelFormatter.format(OskelOptions.compilerFor(dir), dir, text, name);
        } catch (OskelFormatter.FormatException ex) {
            // A buffer that does not lex, or a compiler that is not there: the
            // document is left exactly as it was, and the reason is reported.
            StatusDisplayer.getDefault().setStatusText("Oskel: " + ex.getMessage());
            return;
        }
        if (formatted.equals(text)) {
            return;
        }
        replace(document, text, formatted);
        StatusDisplayer.getDefault().setStatusText("Oskel: formatted");
    }

    @Override
    public ExtraLock reformatLock() {
        return null;
    }

    private static void replace(Document document, String before, String after)
            throws BadLocationException {
        OskelFormatter.Edit edit = OskelFormatter.edit(before, after);
        if (edit.getRemoved() > 0) {
            document.remove(edit.getStart(), edit.getRemoved());
        }
        if (!edit.getText().isEmpty()) {
            document.insertString(edit.getStart(), edit.getText(), null);
        }
    }

    private static String textOf(Document document) {
        String[] text = new String[1];
        document.render(() -> {
            try {
                text[0] = document.getText(0, document.getLength());
            } catch (BadLocationException ex) {
                Exceptions.printStackTrace(ex);
                text[0] = "";
            }
        });
        return text[0];
    }
}
