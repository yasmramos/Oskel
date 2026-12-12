package org.netbeans.modules.oskel;

import java.awt.Image;
import org.netbeans.spi.project.ui.LogicalViewProvider;
import org.openide.loaders.DataFolder;
import org.openide.nodes.FilterNode;
import org.openide.nodes.Node;
import org.openide.util.ImageUtilities;
import org.openide.util.Lookup;
import org.openide.util.lookup.Lookups;

/**
 * The node the Projects window shows: the project directory's own children,
 * with the Oskel mark and the project in the lookup, so the standard project
 * actions (Build, Run, Clean, Test) find the provider.
 */
final class OskelProjectLogicalView implements LogicalViewProvider {

    private final OskelProject project;

    OskelProjectLogicalView(OskelProject project) {
        this.project = project;
    }

    @Override
    public Node createLogicalView() {
        DataFolder folder = DataFolder.findFolder(project.getProjectDirectory());
        return new ProjectNode(folder.getNodeDelegate(), project);
    }

    @Override
    public Node findPath(Node rootNode, Object target) {
        return null;
    }

    private static final class ProjectNode extends FilterNode {

        private final OskelProject project;

        ProjectNode(Node original, OskelProject project) {
            super(original, null, Lookups.fixed(project));
            this.project = project;
        }

        @Override
        public Image getIcon(int type) {
            return ImageUtilities.loadImage(OskelProject.ICON);
        }

        @Override
        public Image getOpenedIcon(int type) {
            return getIcon(type);
        }

        @Override
        public String getDisplayName() {
            return project.getProjectDirectory().getName();
        }

        @Override
        public String getShortDescription() {
            return project.getProjectDirectory().getPath();
        }
    }
}
