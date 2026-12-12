package org.netbeans.modules.oskel;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import javax.swing.SwingUtilities;
import org.netbeans.spi.project.ActionProvider;
import org.openide.cookies.OpenCookie;
import org.openide.filesystems.FileObject;
import org.openide.filesystems.FileUtil;
import org.openide.loaders.DataObject;
import org.openide.loaders.DataObjectNotFoundException;
import org.openide.text.Line;
import org.openide.cookies.LineCookie;
import org.openide.util.Lookup;
import org.openide.windows.IOProvider;
import org.openide.windows.InputOutput;
import org.openide.windows.OutputEvent;
import org.openide.windows.OutputListener;
import org.openide.windows.OutputWriter;

/**
 * Build, Clean, Run and Test on a project: each one is {@code oskelp}'s own
 * command, run in the project directory, so the IDE and the terminal produce the
 * same {@code target/} and the same output.
 */
final class OskelProjectActions implements ActionProvider {

    private static final String[] COMMANDS = {
        COMMAND_BUILD, COMMAND_CLEAN, COMMAND_RUN, COMMAND_TEST, COMMAND_REBUILD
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
        return supports(command);
    }

    /** Whether {@code command} is one of the actions this provider answers. */
    static boolean supports(String command) {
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
        if (COMMAND_REBUILD.equals(command)) {
            // Two processes: a clean that fails must not skip the build, so the
            // second step runs whatever the first answered.
            start(root, "clean", () -> start(root, "build", null));
            return;
        }
        start(root, toolFor(command), null);
    }

    /**
     * Runs one {@code oskelp} subcommand in the project directory, then
     * {@code next} when it ends (or immediately when it cannot start).
     */
    private static void start(File root, String tool, Runnable next) {
        File compiler = OskelOptions.compilerFor(root);
        InputOutput io = IOProvider.getDefault().getIO(
                "Oskel " + root.getName() + " (" + tool + ")", false);
        io.select();
        OutputWriter out = io.getOut();
        if (next == null) {
            try {
                out.reset();
            } catch (IOException ex) {
                // A tab that cannot be cleared still shows the command.
            }
        }
        out.println("oskelp " + tool + " in " + root);
        // A test run is read back once it ends: the tool's own summary and a
        // link per failure are worth more than a wall of text the user has to
        // scan for the word FAILED.
        List<String> output = "test".equals(tool)
                ? Collections.synchronizedList(new ArrayList<>()) : null;
        OskelRunner.Handle handle;
        try {
            handle = OskelRunner.start(compiler, root, tool, line -> {
                if (output != null) {
                    output.add(line);
                }
                SwingUtilities.invokeLater(() -> out.println(line));
            });
        } catch (IOException ex) {
            out.println("oskel: cannot run 'oskelp " + tool + "': " + ex.getMessage());
            out.flush();
            if (next != null) {
                next.run();
            }
            return;
        }
        out.flush();
        Thread watcher = new Thread(() -> {
            int exit = handle.waitFor();
            OskelTestReport.Summary summary = output == null
                    ? null : OskelTestReport.parse(String.join("\n", output));
            SwingUtilities.invokeLater(() -> {
                out.println();
                if (summary != null && summary.isFinished()) {
                    out.println("oskel: " + summary.getPassed() + " passed, "
                            + summary.getFailed() + " failed");
                    for (OskelTestReport.Failure failure : summary.getFailures()) {
                        String text = "  " + failure.getFile() + ":" + failure.getLine() + "  "
                                + failure.getTest() + ": " + failure.getMessage();
                        try {
                            out.println(text, linkTo(root, failure));
                        } catch (IOException ex) {
                            out.println(text);
                        }
                    }
                }
                out.println("oskel: " + tool + " exit " + exit);
                out.flush();
            });
            if (next != null) {
                next.run();
            }
        }, "oskel-project-" + tool);
        watcher.setDaemon(true);
        watcher.start();
    }

    /** A line in the output that opens the failing test where it raised. */
    private static OutputListener linkTo(File root, OskelTestReport.Failure failure) {
        return new OutputListener() {
            @Override
            public void outputLineSelected(OutputEvent event) {
            }

            @Override
            public void outputLineAction(OutputEvent event) {
                open(root, failure);
            }

            @Override
            public void outputLineCleared(OutputEvent event) {
            }
        };
    }

    private static void open(File root, OskelTestReport.Failure failure) {
        FileObject file = FileUtil.toFileObject(
                FileUtil.normalizeFile(new File(root, failure.getFile())));
        if (file == null) {
            return;
        }
        try {
            DataObject dataObject = DataObject.find(file);
            OpenCookie open = dataObject.getLookup().lookup(OpenCookie.class);
            if (open != null) {
                open.open();
            }
            LineCookie lines = dataObject.getLookup().lookup(LineCookie.class);
            if (lines != null && failure.getLine() > 0) {
                lines.getLineSet().getCurrent(failure.getLine() - 1)
                        .show(Line.ShowOpenType.OPEN, Line.ShowVisibilityType.FOCUS);
            }
        } catch (DataObjectNotFoundException ex) {
            // The file the tool named is gone; the output line still says where.
        }
    }

    /**
    /**
     * Runs a subcommand the project node has no standard action for -- Check is
     * its own menu item -- in the same tab the standard ones use.
     */
    static void invoke(File root, String tool) {
        start(root, tool, null);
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
