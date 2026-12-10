package org.netbeans.modules.oskel;

import java.awt.event.ActionEvent;
import javax.swing.text.AbstractDocument;
import javax.swing.text.BadLocationException;
import javax.swing.text.JTextComponent;
import org.netbeans.editor.BaseAction;
import org.netbeans.editor.ext.ExtKit;

/**
 * The editor's "toggle comment", replacing the one the base kit installs.
 *
 * <p>The kit's action asks the language for a line comment prefix and stays
 * disabled when there is none, which is what a plain {@code NbEditorKit} without
 * a syntax support answers: the Source menu showed "Toggle Comment" greyed out
 * and {@code Ctrl-/} did nothing. Registering this action under the same name
 * from {@link OskelEditorKit#getCustomActions} gives the MIME type its own
 * implementation, and the key binding and the menu item find it unchanged.
 *
 * <p>All the decisions live in {@link OskelComments}; this class only reads the
 * document and applies the edit. It works through {@link Document} rather than
 * {@code BaseDocument} on purpose: one replacement is already an atomic,
 * undoable edit, and staying on the plain interface keeps the module from
 * depending on the editor's document implementation.
 */
public final class OskelToggleCommentAction extends BaseAction {

    private static final long serialVersionUID = 1L;

    public OskelToggleCommentAction() {
        super(ExtKit.toggleCommentAction);
    }

    @Override
    public void actionPerformed(ActionEvent evt, JTextComponent target) {
        if (!(target.getDocument() instanceof AbstractDocument)) {
            target.getToolkit().beep();
            return;
        }
        AbstractDocument doc = (AbstractDocument) target.getDocument();
        if (!target.isEditable()) {
            target.getToolkit().beep();
            return;
        }
        final OskelComments.Edit edit;
        try {
            edit = OskelComments.toggle(doc.getText(0, doc.getLength()),
                    target.getSelectionStart(), target.getSelectionEnd());
        } catch (BadLocationException e) {
            return;
        }
        if (edit == null) {
            return;
        }
        try {
            doc.replace(edit.getStart(), edit.getEnd() - edit.getStart(), edit.getText(), null);
        } catch (BadLocationException e) {
            return;
        }
        int end = edit.getStart() + edit.getText().length();
        target.select(edit.getStart(), Math.min(end, doc.getLength()));
    }
}
