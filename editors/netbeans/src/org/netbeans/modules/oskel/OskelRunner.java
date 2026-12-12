package org.netbeans.modules.oskel;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.concurrent.TimeUnit;
import java.util.function.Consumer;

/**
 * Runs an Oskel source: {@code oskelp run} inside a project, {@code oskel <file>}
 * outside one.
 *
 * <p>{@code oskelp run} is the project's own entry point -- it resolves the
 * manifest, builds through {@code oskelc} and starts the binary in
 * {@code target/} -- so a file under a directory that holds an
 * {@code oskel.toml} is run the way the project is meant to be run. A file
 * with no manifest above it is an ordinary script, and the interpreter is what
 * runs it.
 *
 * <p>This class imports nothing from NetBeans, like {@link OskelCompiler}: the
 * module's unit test drives it against the real binaries without an IDE.
 */
public final class OskelRunner {

    /** The manifest that marks a directory as an Oskel project. */
    public static final String MANIFEST = "oskel.toml";

    /** The project manager, which runs a project the way its manifest says. */
    public static final String PROJECT_TOOL = "oskelp";

    /** Exit code used when the process could not be started or did not answer. */
    public static final int START_FAILED = -1;

    private static final long TIMEOUT_SECONDS = 300;

    private OskelRunner() {
    }

    /** The outcome of one run: the exit code and everything the program printed. */
    public static final class Result {

        private final int exitCode;
        private final String output;

        Result(int exitCode, String output) {
            this.exitCode = exitCode;
            this.output = output;
        }

        public int getExitCode() {
            return exitCode;
        }

        /** stdout and stderr, merged in the order the program wrote them. */
        public String getOutput() {
            return output;
        }

        public boolean started() {
            return exitCode != START_FAILED;
        }
    }

    /**
     * The nearest directory at or above {@code source} that holds an
     * {@code oskel.toml}, or {@code null} when the file is not in a project.
     */
    public static File projectRoot(File source) {
        File dir = source == null ? null : source.getAbsoluteFile().getParentFile();
        while (dir != null) {
            if (isProjectDirectory(dir)) {
                return dir;
            }
            dir = dir.getParentFile();
        }
        return null;
    }

    /** Whether {@code directory} is the root of a project: it holds the manifest. */
    public static boolean isProjectDirectory(File directory) {
        return directory != null && new File(directory, MANIFEST).isFile();
    }

    /** The command that runs {@code source}: the project tool, or the interpreter. */
    public static List<String> command(File compiler, File source) {
        File executable = OskelCompiler.executable(compiler, source.getAbsoluteFile().getParentFile());
        List<String> command = new ArrayList<>(3);
        File root = projectRoot(source);
        if (root != null) {
            command.add(tool(executable, PROJECT_TOOL).getPath());
            command.add("run");
        } else {
            command.add(executable.getPath());
            command.add(source.getAbsolutePath());
        }
        return command;
    }

    /**
     * Where the command runs: the project root, so {@code oskelp} finds the
     * manifest, or the source's own directory, so a script's relative paths
     * resolve the way they would in a shell.
     */
    public static File workingDirectory(File source) {
        File root = projectRoot(source);
        return root != null ? root : source.getAbsoluteFile().getParentFile();
    }

    /**
     * Runs {@code source} and waits for it.
     *
     * <p>A program that keeps printing past the timeout is killed, and the
     * caller sees {@link #START_FAILED} rather than a hang.
     */
    public static Result run(File compiler, File source) {
        return run(compiler, source, Collections.emptyList());
    }

    /**
     * Runs {@code source} with extra arguments after the file name -- what a
     * program reads back from {@code args()}.
     */
    public static Result run(File compiler, File source, List<String> arguments) {
        List<String> command = new ArrayList<>(command(compiler, source));
        command.addAll(arguments);
        ProcessBuilder builder = new ProcessBuilder(command);
        builder.directory(workingDirectory(source));
        builder.redirectErrorStream(true);
        Process process;
        try {
            process = builder.start();
        } catch (IOException ex) {
            return new Result(START_FAILED, "cannot run '" + command.get(0)
                    + "': " + ex.getMessage());
        }
        ByteArrayOutputStream output = new ByteArrayOutputStream();
        Thread pump = new Thread(() -> copy(process.getInputStream(), output), "oskel-run-output");
        pump.setDaemon(true);
        pump.start();
        try {
            if (!process.waitFor(TIMEOUT_SECONDS, TimeUnit.SECONDS)) {
                process.destroyForcibly();
                return new Result(START_FAILED, "the program did not finish within " + TIMEOUT_SECONDS + " s");
            }
            pump.join(TimeUnit.SECONDS.toMillis(2));
            return new Result(process.exitValue(), new String(output.toByteArray(), StandardCharsets.UTF_8));
        } catch (InterruptedException ex) {
            Thread.currentThread().interrupt();
            process.destroyForcibly();
            return new Result(START_FAILED, "the run was interrupted");
        }
    }

    /**
     * Starts {@code source} and hands each line it prints to {@code sink} as it
     * arrives, so the output window fills while the program runs.
     *
     * @throws IOException when the process cannot be started at all
     */
    public static Handle start(File compiler, File source, Consumer<String> sink) throws IOException {
        Process process = builder(compiler, source).start();
        Handle handle = new Handle(process, command(compiler, source), workingDirectory(source));
        Thread pump = new Thread(() -> pumpLines(process.getInputStream(), sink), "oskel-run-output");
        pump.setDaemon(true);
        pump.start();
        return handle;
    }

    /**
     * The command that runs one of the project manager's subcommands in
     * {@code root}, so Build, Clean, Run and Test are {@code oskelp}'s own.
     */
    public static List<String> projectCommand(File compiler, File root, String subcommand) {
        File executable = OskelCompiler.executable(compiler, root);
        return Arrays.asList(tool(executable, PROJECT_TOOL).getPath(), subcommand);
    }

    /**
     * Starts a project subcommand in {@code root} and hands each line it prints
     * to {@code sink} as it arrives.
     */
    public static Handle start(File compiler, File root, String subcommand, Consumer<String> sink)
            throws IOException {
        List<String> command = projectCommand(compiler, root, subcommand);
        ProcessBuilder builder = new ProcessBuilder(command);
        builder.directory(root);
        builder.redirectErrorStream(true);
        Process process = builder.start();
        Handle handle = new Handle(process, command, root);
        Thread pump = new Thread(() -> pumpLines(process.getInputStream(), sink), "oskel-project-output");
        pump.setDaemon(true);
        pump.start();
        return handle;
    }

    /** A running program: the process, what was run and where. */
    public static final class Handle {

        private final Process process;
        private final List<String> command;
        private final File dir;

        Handle(Process process, List<String> command, File dir) {
            this.process = process;
            this.command = Collections.unmodifiableList(new ArrayList<>(command));
            this.dir = dir;
        }

        public List<String> getCommand() {
            return command;
        }

        public File getWorkingDirectory() {
            return dir;
        }

        public boolean alive() {
            return process.isAlive();
        }

        /** Stops the program; the caller reports the exit code through {@link #waitFor}. */
        public void stop() {
            process.destroy();
            try {
                if (!process.waitFor(5, TimeUnit.SECONDS)) {
                    process.destroyForcibly();
                }
            } catch (InterruptedException ex) {
                Thread.currentThread().interrupt();
                process.destroyForcibly();
            }
        }

        public int waitFor() {
            try {
                return process.waitFor();
            } catch (InterruptedException ex) {
                Thread.currentThread().interrupt();
                return START_FAILED;
            }
        }
    }

    private static ProcessBuilder builder(File compiler, File source) {
        ProcessBuilder builder = new ProcessBuilder(command(compiler, source));
        File dir = workingDirectory(source);
        if (dir != null) {
            builder.directory(dir);
        }
        builder.redirectErrorStream(true);
        return builder;
    }

    /**
     * The tool beside the configured compiler, so a project build uses the
     * {@code oskelp} of the same installation; a bare {@code oskel} on
     * {@code PATH} falls back to the {@code oskelp} on {@code PATH}.
     */
    static File tool(File compiler, String name) {
        File parent = compiler.getParentFile();
        if (parent != null) {
            for (String candidate : new String[] {name, name + ".exe"}) {
                File file = new File(parent, candidate);
                if (file.isFile()) {
                    return file;
                }
            }
        }
        return new File(name);
    }

    private static void pumpLines(InputStream stream, Consumer<String> sink) {
        StringBuilder line = new StringBuilder();
        try {
            int read;
            while ((read = stream.read()) >= 0) {
                char c = (char) read;
                if (c == '\n') {
                    sink.accept(line.toString());
                    line.setLength(0);
                } else if (c != '\r') {
                    line.append(c);
                }
            }
        } catch (IOException ex) {
            // A closed pipe is the process ending; the exit code says the rest.
        }
        if (line.length() > 0) {
            sink.accept(line.toString());
        }
    }

    private static void copy(InputStream stream, ByteArrayOutputStream into) {
        byte[] chunk = new byte[8192];
        try {
            int read;
            while ((read = stream.read(chunk)) >= 0) {
                into.write(chunk, 0, read);
            }
        } catch (IOException ex) {
            // A closed pipe on the way out is the process's exit status to report.
        }
    }
}
