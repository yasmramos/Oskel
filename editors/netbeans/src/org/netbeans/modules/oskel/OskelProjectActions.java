package org.netbeans.modules.oskel;

import java.io.File;
import java.io.IOException;
import javax.swing.SwingUtilities;
import org.netbeans.spi.project.ActionProvider;
import org.openide.filesystems.FileUtil;
import org.openide.util.Lookup;
import org.openide.windows.IOProvider;
import org.openide.windows.InputOutput;
import org.openide.windows.OutputWriter;

/**
 * Build, Clean, Run and Test on a project: each one is {@code oskelp}'s own
 * command, run in the project directory, so the IDE and the terminal produce the
 * same {@code target/} and the same output.
 */
final class OskelProjectActions implements ActionProvider {

    private static final String[] COMMANDS = {
        COMMAND_BUILD, COMMAND_CLEAN, COMMAND_RUN, COMMAND_TEST
    };

    private final OskelProject project;

    OskelProjectActions(OskelProject project) {
        this.project = project;
    }

    @Override
    public String[] getSupportedActions() {
        return COMMANDS.clone();
    }

    @Override
    public boolean isActionEnabled(String command, Lookup context) {
        for (String supported : COMMANDS) {
            if (supported.equals(command)) {
                return true;
            }
        }
        return false;
    }

    @Override
    public void invokeAction(String command, Lookup context) {
        File root = FileUtil.toFile(project.getProjectDirectory());
        if (root == null) {
            return;
        }
        String tool = toolFor(command);
        File compiler = OskelOptions.compilerFor(root);
        InputOutput io = IOProvider.getDefault().getIO(
                "Oskel " + root.getName() + " (" + tool + ")", false);
        io.select();
        OutputWriter out = io.getOut();
        try {
            out.reset();
        } catch (IOException ex) {
            // A tab that cannot be cleared still shows the command.
        }
        out.println("oskelp " + tool + " in " + root);
        OskelRunner.Handle handle;
        try {
            handle = OskelRunner.start(compiler, root, tool,
                    line -> SwingUtilities.invokeLater(() -> out.println(line)));
        } catch (IOException ex) {
            out.println("oskel: cannot run 'oskelp " + tool + "': " + ex.getMessage());
            out.flush();
            return;
        }
        out.flush();
        Thread watcher = new Thread(() -> {
            int exit = handle.waitFor();
            SwingUtilities.invokeLater(() -> {
                out.println();
                out.println("oskel: exit " + exit);
                out.flush();
            });
        }, "oskel-project-" + tool);
        watcher.setDaemon(true);
        watcher.start();
    }

    /** The {@code oskelp} subcommand a standard project action runs. */
    static String toolFor(String command) {
        switch (command) {
            case COMMAND_BUILD:
                return "build";
            case COMMAND_CLEAN:
                return "clean";
            case COMMAND_RUN:
                return "run";
            case COMMAND_TEST:
                return "test";
            default:
                throw new IllegalArgumentException("unsupported action: " + command);
        }
    }
}
