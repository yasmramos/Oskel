package org.netbeans.modules.oskel;

import javax.swing.text.Document;
import org.openide.filesystems.FileObject;
import org.openide.loaders.DataObject;
import org.openide.cookies.EditorCookie;
import org.openide.util.Lookup;
import org.openide.util.Utilities;

/** Finds the file the actions operate on: whatever the focused editor holds. */
final class OskelEditorContext {

    private OskelEditorContext() {
    }

    static Document document() {
        Lookup context = Utilities.actionsGlobalContext();
        EditorCookie cookie = context.lookup(EditorCookie.class);
        if (cookie != null) {
            return cookie.getDocument();
        }
        DataObject dataObject = context.lookup(DataObject.class);
        if (dataObject != null) {
            EditorCookie editor = dataObject.getLookup().lookup(EditorCookie.class);
            if (editor != null) {
                return editor.getDocument();
            }
        }
        return null;
    }

    /** The focused file when it is an Oskel source, otherwise {@code null}. */
    static FileObject oskelFile() {
        FileObject file = file();
        return file != null && OskelDataObject.MIME_TYPE.equals(file.getMIMEType()) ? file : null;
    }

    static FileObject file() {
        Lookup context = Utilities.actionsGlobalContext();
        FileObject file = context.lookup(FileObject.class);
        if (file != null) {
            return file;
        }
        DataObject dataObject = context.lookup(DataObject.class);
        return dataObject == null ? null : dataObject.getPrimaryFile();
    }
}
