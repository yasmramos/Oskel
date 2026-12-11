package org.netbeans.modules.oskel;

import java.awt.event.ActionEvent;
import java.awt.event.ActionListener;
import java.io.File;
import java.io.IOException;
import javax.swing.SwingUtilities;
import org.openide.awt.ActionID;
import org.openide.awt.ActionReference;
import org.openide.awt.ActionReferences;
import org.openide.awt.ActionRegistration;
import org.openide.awt.StatusDisplayer;
import org.openide.cookies.SaveCookie;
import org.openide.filesystems.FileObject;
import org.openide.filesystems.FileUtil;
import org.openide.loaders.DataObject;
import org.openide.util.Exceptions;
import org.openide.windows.IOProvider;
import org.openide.windows.InputOutput;
import org.openide.windows.OutputWriter;

/**
 * "Run File" ({@code Shift-Alt-F6}): runs the focused Oskel source and streams what
 * it prints into the Output window.
 *
 * <p>The document is saved first, because the program is compiled from the file
 * on disk: running an unsaved buffer would execute the previous version. A file
 * under a project manifest goes through {@code oskelp run}, so the project's own
 * build and its {@code target/} binary are what run; a loose script goes through
 * the interpreter.
 *
 * <p>The output window is one tab per file, reused, and {@code Stop} (or a
 * second Run) cancels a program that is still going.
 *
 * <p>{@code Shift-F6} alone belongs to the project system's own "Run File", so
 * the shortcut carries Alt as well; the action also sits in the Run menu and in
 * the editor popup, which is where a user looks for it.
 */
@ActionID(category = "Oskel", id = "org.netbeans.modules.oskel.OskelRunAction")
@ActionRegistration(displayName = "#CTL_RunFile")
@ActionReferences({
    @ActionReference(path = "Loaders/text/x-oskel/Actions", position = 100),
    @ActionReference(path = "Editors/text/x-oskel/Popup", position = 1000),
    @ActionReference(path = "Menu/RunProject", position = 1600),
    @ActionReference(path = "Shortcuts", name = "S-A-F6")
})
public final class OskelRunAction implements ActionListener {

    @Override
    public void actionPerformed(ActionEvent event) {
        FileObject file = OskelEditorContext.oskelFile();
        if (file == null) {
            StatusDisplayer.getDefault().setStatusText("Oskel: the focused file is not an Oskel file");
            return;
        }
        if (!save(file)) {
            return;
        }
        File source = FileUtil.toFile(file);
        if (source == null) {
            StatusDisplayer.getDefault().setStatusText("Oskel: the file has no location on disk");
            return;
        }
        File compiler = OskelOptions.compilerFor(source.getParentFile());
        OskelStopAction.stopRunning();
        InputOutput io = IOProvider.getDefault().getIO("Oskel " + file.getNameExt(), false);
        io.select();
        OutputWriter out = io.getOut();
        try {
            out.reset();
        } catch (IOException ex) {
            // A tab that cannot be cleared still shows the run; not worth failing over.
        }
        out.println("oskel: running " + source.getName());
        OskelRunner.Handle handle;
        try {
            handle = OskelRunner.start(compiler, source, line -> SwingUtilities.invokeLater(() -> out.println(line)));
        } catch (IOException ex) {
            out.println("oskel: cannot run '" + compiler + "': " + ex.getMessage());
            out.flush();
            StatusDisplayer.getDefault().setStatusText("Oskel: the program did not start");
            return;
        }
        out.flush();
        OskelStopAction.setRunning(handle);
        Thread watcher = new Thread(() -> {
            int exit = handle.waitFor();
            OskelStopAction.clearRunning(handle);
            SwingUtilities.invokeLater(() -> {
                out.println();
                out.println("oskel: exit " + exit);
                out.flush();
                StatusDisplayer.getDefault().setStatusText("Oskel: exit " + exit);
            });
        }, "oskel-run-watcher");
        watcher.setDaemon(true);
        watcher.start();
        StatusDisplayer.getDefault().setStatusText("Oskel: running " + source.getName());
    }

    /** Saves the buffer, because the compiler reads the file, not the editor. */
    private static boolean save(FileObject file) {
        try {
            SaveCookie save = DataObject.find(file).getLookup().lookup(SaveCookie.class);
            if (save != null) {
                save.save();
            }
            return true;
        } catch (IOException ex) {
            Exceptions.printStackTrace(ex);
            StatusDisplayer.getDefault().setStatusText("Oskel: the file could not be saved");
            return false;
        }
    }
}
