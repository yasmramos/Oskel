package org.netbeans.modules.oskel;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.TimeUnit;

/**
 * Runs the Oskel compiler in check mode ({@code oskel -c <file>}).
 *
 * <p>This class deliberately imports nothing from NetBeans: it is plain Java in,
 * plain data out, so the module's unit test drives it against the real binary
 * without an IDE.
 *
 * <p>{@code oskelc -c} is not a check: it writes a {@code .oskc} image beside
 * the source. {@code oskel -c} runs the same front end and writes nothing.
 */
public final class OskelCompiler {

    /** The command name looked up on {@code PATH} when no path is configured. */
    public static final String DEFAULT_BINARY = "oskel";

    /** Exit code used when the process could not be started or did not answer. */
    public static final int START_FAILED = -1;

    private static final long TIMEOUT_SECONDS = 120;

    private OskelCompiler() {
    }

    /** The outcome of one check: the process exit code and everything it printed. */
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

        /** stdout and stderr, merged in the order the compiler wrote them. */
        public String getOutput() {
            return output;
        }

        public boolean started() {
            return exitCode != START_FAILED;
        }
    }

    /**
     * Resolves the compiler to run for {@code sourceDir}.
     *
     * <p>An empty setting means the {@code oskel} on {@code PATH}. A setting with
     * a path separator is a path, and a relative one is resolved against the
     * directory of the file being checked; a bare name is looked up on
     * {@code PATH}, exactly like a shell would.
     */
    public static File resolve(String configured, File sourceDir) {
        String value = configured == null ? "" : configured.trim();
        if (value.isEmpty()) {
            return new File(DEFAULT_BINARY);
        }
        File candidate = new File(value);
        if (candidate.isAbsolute()) {
            return candidate;
        }
        if (value.indexOf(File.separatorChar) >= 0 || value.indexOf('/') >= 0) {
            return sourceDir == null ? candidate : new File(sourceDir, value);
        }
        return new File(value);
    }

    /**
     * The binary as an absolute path.
     *
     * <p>{@link ProcessBuilder} resolves a relative program name against the
     * directory the process runs in, not against the directory the setting was
     * typed in: a relative setting names a file in the source's own directory,
     * so it is made absolute there before the process starts.
     */
    public static File executable(File binary, File dir) {
        if (binary == null || binary.isAbsolute()) {
            return binary;
        }
        return dir == null ? binary.getAbsoluteFile() : new File(dir, binary.getPath()).getAbsoluteFile();
    }

    public static Result check(File compiler, File source) {
        File dir = source.getAbsoluteFile().getParentFile();
        File binary = executable(compiler, dir);
        ProcessBuilder builder = new ProcessBuilder(binary.getPath(), "-c", source.getAbsolutePath());
        if (dir != null) {
            builder.directory(dir);
        }
        builder.redirectErrorStream(true);
        try {
            Process process = builder.start();
            process.getOutputStream().close();
            String output = read(process.getInputStream());
            if (!process.waitFor(TIMEOUT_SECONDS, TimeUnit.SECONDS)) {
                process.destroyForcibly();
                return new Result(START_FAILED, output + "\noskel did not answer within " + TIMEOUT_SECONDS + " s");
            }
            return new Result(process.exitValue(), output);
        } catch (IOException ex) {
            return new Result(START_FAILED, "cannot run '" + binary + "': " + ex.getMessage());
        } catch (InterruptedException ex) {
            Thread.currentThread().interrupt();
            return new Result(START_FAILED, "the check was interrupted");
        }
    }

    private static String read(InputStream stream) throws IOException {
        ByteArrayOutputStream buffer = new ByteArrayOutputStream();
        byte[] chunk = new byte[8192];
        int read;
        while ((read = stream.read(chunk)) >= 0) {
            buffer.write(chunk, 0, read);
        }
        return new String(buffer.toByteArray(), StandardCharsets.UTF_8);
    }
}
