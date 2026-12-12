package org.netbeans.modules.oskel;

import java.awt.event.ActionEvent;
import java.awt.event.ActionListener;
import java.io.File;
import java.util.Collections;
import javax.swing.SwingUtilities;
import org.openide.awt.ActionID;
import org.openide.awt.ActionReference;
import org.openide.awt.ActionReferences;
import org.openide.awt.ActionRegistration;
import org.openide.awt.StatusDisplayer;
import org.openide.cookies.SaveCookie;
import org.openide.filesystems.FileUtil;
import org.openide.loaders.DataObject;
import org.openide.util.NbBundle;

/**
 * "Preview UI" on an Oskel source: runs it with {@code --dump} and paints the
 * display list in a tab.
 *
 * <p>{@code --dump} is the convention the UI examples already follow -- the
 * program prints its viewport, its background and {@code std.ui.commands(root)}
 * as JSON -- so the preview needs no new language feature and no new module
 * contract: a file that can show itself in a window can be previewed.
 *
 * <p>The document is saved first, because the program is run from the file on
 * disk. The dump is read on a worker thread; a file that fails to build or does
 * not print a dump leaves a status message with the compiler's own text.
 */
@ActionID(category = "Oskel", id = "org.netbeans.modules.oskel.OskelUiPreviewAction")
@ActionRegistration(displayName = "#CTL_PreviewUi")
@ActionReferences({
    @ActionReference(path = "Editors/Popup", position = 1500),
    @ActionReference(path = "Actions/Oskel", position = 1500)
})
@NbBundle.Messages({
    "CTL_PreviewUi=Preview UI",
    "MSG_PreviewFailed=Oskel: no UI preview"
})
public final class OskelUiPreviewAction implements ActionListener {

    private final DataObject dataObject;

    public OskelUiPreviewAction(DataObject dataObject) {
        this.dataObject = dataObject;
    }

    @Override
    public void actionPerformed(ActionEvent event) {
        File source = FileUtil.toFile(dataObject.getPrimaryFile());
        if (source == null) {
            return;
        }
        SaveCookie save = dataObject.getLookup().lookup(SaveCookie.class);
        if (save != null) {
            try {
                save.save();
            } catch (java.io.IOException ex) {
                StatusDisplayer.getDefault().setStatusText(
                        Bundle.MSG_PreviewFailed() + ": " + ex.getMessage());
                return;
            }
        }
        File compiler = OskelOptions.compilerFor(source.getParentFile());
        Thread worker = new Thread(() -> {
            OskelRunner.Result result = OskelRunner.run(compiler, source,
                    Collections.singletonList("--dump"));
            if (result.getExitCode() != 0) {
                SwingUtilities.invokeLater(() -> StatusDisplayer.getDefault().setStatusText(
                        Bundle.MSG_PreviewFailed() + ": " + firstLine(result.getOutput())));
                return;
            }
            OskelUiPreview preview;
            try {
                preview = OskelUiPreview.parse(result.getOutput());
            } catch (IllegalArgumentException ex) {
                SwingUtilities.invokeLater(() -> StatusDisplayer.getDefault().setStatusText(
                        Bundle.MSG_PreviewFailed() + ": " + ex.getMessage()));
                return;
            }
            String title = dataObject.getPrimaryFile().getNameExt();
            SwingUtilities.invokeLater(() -> OskelUiPreviewTopComponent.show(preview, title));
        }, "oskel-ui-preview");
        worker.setDaemon(true);
        worker.start();
    }

    private static String firstLine(String output) {
        int newline = output.indexOf('\n');
        String line = newline < 0 ? output : output.substring(0, newline);
        return line.trim().isEmpty() ? "the program printed no dump" : line.trim();
    }
}
