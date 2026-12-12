package org.netbeans.modules.oskel;

import java.awt.event.ActionEvent;
import java.awt.event.ActionListener;
import javax.swing.text.Document;
import org.openide.awt.ActionID;
import org.openide.awt.ActionReference;
import org.openide.awt.ActionReferences;
import org.openide.awt.ActionRegistration;
import org.openide.awt.StatusDisplayer;

/** "Check File" from the Tools menu, the editor popup and the toolbar. */
@ActionID(category = "Oskel", id = "org.netbeans.modules.oskel.OskelCheckAction")
@ActionRegistration(displayName = "#CTL_CheckFile")
@ActionReferences({
    @ActionReference(path = "Menu/Tools", position = 1600),
    @ActionReference(path = "Loaders/text/x-oskel/Actions", position = 50),
    @ActionReference(path = "Editors/text/x-oskel/Popup", position = 1100),
    @ActionReference(path = "Editors/text/x-oskel/Toolbars/Default", position = 4000)
})
public final class OskelCheckAction implements ActionListener {

    @Override
    public void actionPerformed(ActionEvent event) {
        if (OskelEditorContext.oskelFile() == null) {
            StatusDisplayer.getDefault().setStatusText("Oskel: the focused file is not an Oskel file");
            return;
        }
        Document document = OskelEditorContext.document();
        if (document != null) {
            OskelCheck.checkDocument(document, true);
        }
    }
}
