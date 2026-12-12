package org.netbeans.modules.oskel;

import java.awt.event.ActionEvent;
import java.awt.event.ActionListener;
import javax.swing.text.BadLocationException;
import javax.swing.text.Document;
import javax.swing.text.JTextComponent;
import org.netbeans.api.editor.EditorRegistry;
import org.openide.awt.ActionID;
import org.openide.awt.ActionReference;
import org.openide.awt.ActionReferences;
import org.openide.awt.ActionRegistration;

/**
 * "Toggle Block Comment" from the Source menu and the editor popup.
 *
 * <p>The decision is in {@link OskelComments#toggleBlock}; this class only reads
 * the document and applies the edit. One replacement is already an atomic,
 * undoable edit, so it stays on {@link Document} rather than the editor's own
 * document implementation.
 */
@ActionID(category = "Oskel", id = "org.netbeans.modules.oskel.OskelToggleBlockCommentAction")
@ActionRegistration(displayName = "#CTL_ToggleBlockComment")
@ActionReferences({
    @ActionReference(path = "Menu/Source", position = 2450),
    @ActionReference(path = "Editors/text/x-oskel/Popup", position = 950)
})
public final class OskelToggleBlockCommentAction implements ActionListener {

    @Override
    public void actionPerformed(ActionEvent event) {
        JTextComponent component = EditorRegistry.lastFocusedComponent();
        if (component == null) {
            return;
        }
        Document document = component.getDocument();
        OskelComments.Edit edit = OskelComments.toggleBlock(text(document),
                component.getSelectionStart(), component.getSelectionEnd());
        if (edit == null) {
            return;
        }
        try {
            document.remove(edit.getStart(), edit.getEnd() - edit.getStart());
            document.insertString(edit.getStart(), edit.getText(), null);
            component.setCaretPosition(Math.min(edit.getStart() + edit.getText().length(),
                    document.getLength()));
        } catch (BadLocationException ignored) {
            // The document changed under the selection; the next invocation
            // sees the new text.
        }
    }

    private static String text(Document document) {
        try {
            return document.getText(0, document.getLength());
        } catch (BadLocationException ignored) {
            return "";
        }
    }
}
