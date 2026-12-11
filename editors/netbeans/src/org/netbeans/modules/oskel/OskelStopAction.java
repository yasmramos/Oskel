package org.netbeans.modules.oskel;

import java.awt.event.ActionEvent;
import java.awt.event.ActionListener;
import org.openide.awt.ActionID;
import org.openide.awt.ActionReference;
import org.openide.awt.ActionReferences;
import org.openide.awt.ActionRegistration;
import org.openide.awt.StatusDisplayer;

/**
 * "Stop Program": ends the program {@link OskelRunAction} started.
 *
 * <p>The module runs one program at a time, which is what a single Output tab
 * shows; starting another stops the previous one, so the state here is one
 * handle rather than a list.
 */
@ActionID(category = "Oskel", id = "org.netbeans.modules.oskel.OskelStopAction")
@ActionRegistration(displayName = "#CTL_StopProgram")
@ActionReferences({
    @ActionReference(path = "Menu/Tools", position = 1620),
    @ActionReference(path = "Editors/text/x-oskel/Popup", position = 1010)
})
public final class OskelStopAction implements ActionListener {

    private static volatile OskelRunner.Handle running;

    static void setRunning(OskelRunner.Handle handle) {
        running = handle;
    }

    static void clearRunning(OskelRunner.Handle handle) {
        if (running == handle) {
            running = null;
        }
    }

    /** Stops whatever is running, without asking; the run action calls this first. */
    static void stopRunning() {
        OskelRunner.Handle handle = running;
        if (handle != null) {
            running = null;
            handle.stop();
        }
    }

    @Override
    public void actionPerformed(ActionEvent event) {
        OskelRunner.Handle handle = running;
        if (handle == null || !handle.alive()) {
            StatusDisplayer.getDefault().setStatusText("Oskel: no program is running");
            return;
        }
        running = null;
        handle.stop();
        StatusDisplayer.getDefault().setStatusText("Oskel: stopped");
    }
}
