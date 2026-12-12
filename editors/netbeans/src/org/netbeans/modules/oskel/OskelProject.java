package org.netbeans.modules.oskel;

import javax.swing.Icon;
import java.beans.PropertyChangeListener;
import org.netbeans.api.project.Project;
import org.netbeans.api.project.ProjectInformation;
import org.openide.filesystems.FileObject;
import org.openide.util.ImageUtilities;
import org.openide.util.Lookup;
import org.openide.util.lookup.Lookups;

/**
 * A directory with an {@code oskel.toml}, seen as a project.
 *
 * <p>It owns nothing: the manifest, {@code src/}, {@code target/} and
 * {@code .oskel/} are {@code oskelp}'s, and every action delegates to it. That
 * is why the IDE never writes into the tree and the same directory builds the
 * same way from the command line.
 */
public final class OskelProject implements Project {

    /** The project type id the registration and the layer use. */
    public static final String TYPE = "org.netbeans.modules.oskel";

    static final String ICON = "org/netbeans/modules/oskel/oskel.png";

    private final FileObject directory;
    private final Lookup lookup;

    OskelProject(FileObject directory) {
        this.directory = directory;
        this.lookup = Lookups.fixed(
                this,
                new Information(),
                new OskelProjectSources(directory),
                new OskelProjectLogicalView(this),
                new OskelProjectActions(this));
    }

    @Override
    public FileObject getProjectDirectory() {
        return directory;
    }

    @Override
    public Lookup getLookup() {
        return lookup;
    }

    /** The name, icon and display name the project tree shows. */
    private final class Information implements ProjectInformation {

        @Override
        public String getName() {
            return directory.getName();
        }

        @Override
        public String getDisplayName() {
            return directory.getName();
        }

        @Override
        public Icon getIcon() {
            return ImageUtilities.loadImageIcon(ICON, true);
        }

        @Override
        public void addPropertyChangeListener(PropertyChangeListener listener) {
        }

        @Override
        public void removePropertyChangeListener(PropertyChangeListener listener) {
        }

        @Override
        public Project getProject() {
            return OskelProject.this;
        }
    }
}
