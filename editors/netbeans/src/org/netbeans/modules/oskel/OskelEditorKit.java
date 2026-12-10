package org.netbeans.modules.oskel;

import javax.swing.Action;
import javax.swing.text.EditorKit;
import org.netbeans.api.editor.mimelookup.MimeRegistration;
import org.netbeans.modules.editor.NbEditorKit;

/**
 * The editor kit the {@code .oskl} editor uses.
 *
 * <p>A kit has to be registered for the MIME type or the editor falls back to
 * the plain kit, which has no lexer and therefore no highlighting; the TextMate
 * grammar only supplies the tokens, the kit supplies the machinery that consumes
 * them.
 *
 * <p>{@link #getCustomActions} is the kit's own extension point: the actions it
 * answers are merged last, so one that carries the name of a platform action
 * replaces it for this MIME type only.
 */
@MimeRegistration(mimeType = OskelDataObject.MIME_TYPE, service = EditorKit.class)
public final class OskelEditorKit extends NbEditorKit {

    private static final long serialVersionUID = 1L;

    @Override
    public String getContentType() {
        return OskelDataObject.MIME_TYPE;
    }

    @Override
    protected Action[] getCustomActions() {
        return new Action[]{
            new OskelToggleCommentAction()
        };
    }
}
