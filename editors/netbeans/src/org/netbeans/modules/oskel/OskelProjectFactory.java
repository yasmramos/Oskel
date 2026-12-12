package org.netbeans.modules.oskel;

import java.io.File;
import java.io.IOException;
import org.netbeans.spi.project.ProjectFactory;
import org.openide.filesystems.FileObject;
import org.openide.filesystems.FileUtil;
import org.openide.util.lookup.ServiceProvider;

/**
 * Recognises a directory that holds an {@code oskel.toml} as an Oskel project,
 * so opening the folder gives a project node whose Build, Run, Clean, Test and
 * Check go through {@code oskelp} -- the same tool the command line uses.
 *
 * <p>The manifest is the only marker: a project has no {@code nbproject/}, no
 * build script and no IDE-owned file, so the directory a user already has from
 * {@code oskelp} is the project. The project type itself is declared in the
 * layer ({@code Projects/org-netbeans-modules-oskel}), which is where this
 * platform looks it up.
 */
@ServiceProvider(service = ProjectFactory.class)
public final class OskelProjectFactory implements ProjectFactory {

    /** The manifest every Oskel project carries. */
    public static final String MANIFEST = OskelRunner.MANIFEST;

    /** Whether {@code directory} is a project: it holds the manifest. */
    public static boolean isProject(File directory) {
        return OskelRunner.isProjectDirectory(directory);
    }

    @Override
    public boolean isProject(FileObject projectDirectory) {
        return isProject(FileUtil.toFile(projectDirectory));
    }

    @Override
    public org.netbeans.api.project.Project loadProject(FileObject projectDirectory,
            org.netbeans.spi.project.ProjectState state) throws IOException {
        if (!isProject(projectDirectory)) {
            return null;
        }
        return new OskelProject(projectDirectory);
    }

    @Override
    public void saveProject(org.netbeans.api.project.Project project) throws IOException {
        // The manifest belongs to `oskelp`; the IDE never rewrites it.
    }

}
