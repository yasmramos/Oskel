package org.netbeans.modules.oskel;

import java.awt.event.ActionEvent;
import java.awt.event.ActionListener;
import javax.swing.text.Document;
import org.openide.awt.ActionID;
import org.openide.awt.ActionReference;
import org.openide.awt.ActionReferences;
import org.openide.awt.ActionRegistration;
import org.openide.awt.StatusDisplayer;

/** Removes the annotations the last check published. */
@ActionID(category = "Oskel", id = "org.netbeans.modules.oskel.OskelClearAction")
@ActionRegistration(displayName = "#CTL_ClearDiagnostics")
@ActionReferences({
    @ActionReference(path = "Menu/Tools", position = 1610),
    @ActionReference(path = "Editors/text/x-oskel/Popup", position = 1200)
})
public final class OskelClearAction implements ActionListener {

    @Override
    public void actionPerformed(ActionEvent event) {
        Document document = OskelEditorContext.document();
        if (document != null) {
            OskelCheck.clear(document);
            StatusDisplayer.getDefault().setStatusText("Oskel: diagnostics cleared");
        }
    }
}
