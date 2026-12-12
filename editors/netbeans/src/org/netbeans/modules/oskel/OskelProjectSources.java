package org.netbeans.modules.oskel;

import javax.swing.Icon;
import java.beans.PropertyChangeListener;
import javax.swing.event.ChangeListener;
import org.netbeans.api.project.Sources;
import org.netbeans.api.project.SourceGroup;
import org.openide.filesystems.FileObject;
import org.openide.filesystems.FileUtil;

/**
 * The project's sources: {@code src/} when it exists, the project directory
 * otherwise, so a flat project (one {@code main.oskl} beside the manifest) still
 * shows its files under a source root.
 */
final class OskelProjectSources implements Sources {

    private final SourceGroup[] groups;

    OskelProjectSources(FileObject directory) {
        FileObject src = directory.getFileObject("src");
        FileObject root = src != null ? src : directory;
        this.groups = new SourceGroup[] { new Group(root) };
    }

    @Override
    public SourceGroup[] getSourceGroups(String type) {
        return groups.clone();
    }

    @Override
    public void addChangeListener(ChangeListener listener) {
    }

    @Override
    public void removeChangeListener(ChangeListener listener) {
    }

    private static final class Group implements SourceGroup {

        private final FileObject root;

        Group(FileObject root) {
            this.root = root;
        }

        @Override
        public FileObject getRootFolder() {
            return root;
        }

        @Override
        public String getName() {
            return root.getNameExt();
        }

        @Override
        public String getDisplayName() {
            return root.getNameExt();
        }

        @Override
        public Icon getIcon(boolean opened) {
            return null;
        }

        @Override
        public boolean contains(FileObject file) {
            return file == root || FileUtil.isParentOf(root, file);
        }

        @Override
        public void addPropertyChangeListener(PropertyChangeListener listener) {
        }

        @Override
        public void removePropertyChangeListener(PropertyChangeListener listener) {
        }

    }
}
