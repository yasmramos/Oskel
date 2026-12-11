package org.netbeans.modules.oskel;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.TimeUnit;

/**
 * Runs the compiler's formatter over a buffer: {@code oskel fmt -}.
 *
 * <p>The text travels through standard input and comes back through standard
 * output, so what is formatted is the editor's buffer -- never a file on disk --
 * and a document with unsaved changes is formatted exactly as it is written.
 * There is no temporary file to name in a diagnostic and none to leak.
 *
 * <p>This class deliberately imports nothing from NetBeans, like
 * {@link OskelCompiler}: the module's unit test drives it against the real
 * binary without an IDE.
 */
public final class OskelFormatter {

    private static final long TIMEOUT_SECONDS = 120;

    private OskelFormatter() {
    }

    /** Why a buffer could not be formatted; the message is ready to show. */
    public static final class FormatException extends Exception {

        private static final long serialVersionUID = 1L;

        FormatException(String message) {
            super(message);
        }
    }

    /**
     * Formats {@code text} and returns the canonical layout.
     *
     * <p>The formatter only changes whitespace, indentation, blank lines and the
     * trailing newline, and it re-emits every token from its raw source range,
     * so strings, escapes, interpolations and comments survive byte for byte.
     * A source that does not lex is reported, never half-formatted: the caller
     * leaves the document alone.
     *
     * @param compiler the binary to run, as {@link OskelCompiler#resolve} answers
     * @param dir the working directory, or null for the process default
     * @param text the buffer, which is not modified
     * @param displayName what a diagnostic should call the buffer, since the
     *        formatter only knows it as standard input
     */
    public static String format(File compiler, File dir, String text, String displayName)
            throws FormatException {
        ProcessBuilder builder = new ProcessBuilder(
                OskelCompiler.executable(compiler, dir).getPath(), "fmt", "-");
        if (dir != null) {
            builder.directory(dir);
        }
        Process process;
        try {
            process = builder.start();
        } catch (IOException ex) {
            throw new FormatException("cannot run '" + compiler + "': " + ex.getMessage());
        }
        try {
            StringBuilder errors = new StringBuilder();
            Thread drain = new Thread(() -> copy(process.getErrorStream(), errors), "oskel-fmt-errors");
            drain.setDaemon(true);
            drain.start();
            try (OutputStream stdin = process.getOutputStream()) {
                stdin.write(text.getBytes(StandardCharsets.UTF_8));
            } catch (IOException ex) {
                // The child stopped reading; its exit status says why, and the
                // error stream carries the message.
            }
            StringBuilder formatted = new StringBuilder();
            copy(process.getInputStream(), formatted);
            if (!process.waitFor(TIMEOUT_SECONDS, TimeUnit.SECONDS)) {
                process.destroyForcibly();
                throw new FormatException("oskel did not answer within " + TIMEOUT_SECONDS + " s");
            }
            drain.join(TimeUnit.SECONDS.toMillis(2));
            int exit = process.exitValue();
            if (exit != 0) {
                throw new FormatException(message(errors.toString(), exit, displayName));
            }
            return formatted.toString();
        } catch (InterruptedException ex) {
            Thread.currentThread().interrupt();
            throw new FormatException("the format was interrupted");
        } finally {
            process.destroy();
        }
    }

    /** The one edit that turns one text into another. */
    public static final class Edit {

        private final int start;
        private final int removed;
        private final String text;

        Edit(int start, int removed, String text) {
            this.start = start;
            this.removed = removed;
            this.text = text;
        }

        public int getStart() {
            return start;
        }

        public int getRemoved() {
            return removed;
        }

        public String getText() {
            return text;
        }
    }

    /**
     * The smallest replacement that turns {@code before} into {@code after}: the
     * common prefix and suffix stay untouched, so a document edit keeps the
     * caret, the selection and the undo entry where the user left them.
     *
     * <p>A prefix or suffix boundary that would split a surrogate pair backs off
     * one character, so neither half of an astral character is ever removed on
     * its own.
     */
    public static Edit edit(String before, String after) {
        int limit = Math.min(before.length(), after.length());
        int prefix = 0;
        while (prefix < limit && before.charAt(prefix) == after.charAt(prefix)) {
            prefix++;
        }
        if (prefix > 0 && Character.isHighSurrogate(before.charAt(prefix - 1))) {
            prefix--;
        }
        int suffix = 0;
        while (suffix < limit - prefix
                && before.charAt(before.length() - 1 - suffix) == after.charAt(after.length() - 1 - suffix)) {
            suffix++;
        }
        if (suffix > 0 && Character.isLowSurrogate(before.charAt(before.length() - suffix))) {
            suffix--;
        }
        return new Edit(prefix, before.length() - prefix - suffix,
                after.substring(prefix, after.length() - suffix));
    }

    /**
     * The first line the formatter printed, named after the buffer.
     *
     * <p>The formatter was told the source is {@code -}, so it prefixes a
     * diagnostic with {@code -:line:column:}; the buffer's name goes in its
     * place, because that is what the editor shows.
     */
    static String message(String errors, int exit, String displayName) {
        for (String line : errors.split("\n")) {
            String trimmed = line.trim();
            if (trimmed.isEmpty()) {
                continue;
            }
            if (trimmed.startsWith("-:")) {
                return (displayName == null ? "-" : displayName) + trimmed.substring(1);
            }
            return trimmed;
        }
        return "oskel fmt failed with exit code " + exit;
    }

    private static void copy(InputStream stream, StringBuilder into) {
        byte[] chunk = new byte[8192];
        ByteArrayOutputStream buffer = new ByteArrayOutputStream();
        try {
            int read;
            while ((read = stream.read(chunk)) >= 0) {
                buffer.write(chunk, 0, read);
            }
        } catch (IOException ex) {
            // A closed pipe on the way out is the child's exit status to report.
        }
        into.append(new String(buffer.toByteArray(), StandardCharsets.UTF_8));
    }
}
