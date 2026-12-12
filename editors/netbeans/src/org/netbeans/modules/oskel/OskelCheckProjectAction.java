package org.netbeans.modules.oskel;

import java.awt.event.ActionEvent;
import java.io.File;
import javax.swing.AbstractAction;
import org.netbeans.api.project.Project;
import org.openide.awt.ActionID;
import org.openide.awt.ActionReference;
import org.openide.awt.ActionRegistration;
import org.openide.filesystems.FileUtil;
import org.openide.util.NbBundle;

/**
 * Check on a project: {@code oskelp check}, the same front end Check File runs
 * on one file, over every member of the project.
 *
 * <p>There is no standard action for it -- the platform's project actions are
 * build, clean, run, test, rebuild, debug and profile -- so it is a menu item
 * of its own rather than something the ActionProvider answers.
 */
@ActionID(category = "Project", id = "org.netbeans.modules.oskel.CheckProject")
@ActionRegistration(displayName = "#CTL_CheckProject")
@ActionReference(path = "Projects/org-netbeans-modules-oskel/Actions", position = 300)
@NbBundle.Messages("CTL_CheckProject=Check Project")
public final class OskelCheckProjectAction extends AbstractAction {

    private final Project project;

    public OskelCheckProjectAction(Project project) {
        this.project = project;
        putValue(NAME, Bundle.CTL_CheckProject());
    }

    @Override
    public void actionPerformed(ActionEvent event) {
        File root = FileUtil.toFile(project.getProjectDirectory());
        if (root != null) {
            OskelProjectActions.invoke(root, "check");
        }
    }
}
