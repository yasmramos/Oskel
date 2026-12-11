package org.netbeans.modules.oskel;

import java.io.File;
import java.util.Locale;

/**
 * Finds the {@code oskel-lsp} server the editor starts.
 *
 * <p>Like {@link OskelCompiler}, this class imports nothing from NetBeans: the
 * module's unit test drives the rules without an IDE.
 *
 * <p>The server is a separate executable, so the setting that names it follows
 * the compiler's rules (an absolute path is used as written, a relative one is
 * resolved against the directory being edited, a bare name is looked up on
 * {@code PATH}). With nothing configured the server installed beside the
 * configured compiler wins, because the release archives ship the two binaries
 * in one directory; with no compiler configured either, the bare name is the
 * answer and {@code PATH} decides.
 */
public final class OskelLanguageServer {

    /** The command name looked up on {@code PATH} when no path is configured. */
    public static final String DEFAULT_BINARY = "oskel-lsp";

    /** The argument that makes the server speak the protocol on stdin/stdout. */
    public static final String STDIO = "--stdio";

    private OskelLanguageServer() {
    }

    /**
     * Resolves the server for a file in {@code sourceDir}.
     *
     * @param serverSetting the configured server path, or {@code null}
     * @param compilerSetting the configured compiler path, or {@code null}
     * @param sourceDir the directory the edited file lives in, or {@code null}
     */
    public static File resolve(String serverSetting, String compilerSetting, File sourceDir) {
        String server = trim(serverSetting);
        if (!server.isEmpty()) {
            return OskelCompiler.resolve(server, sourceDir);
        }
        File sibling = compilerSibling(compilerSetting, sourceDir);
        if (sibling != null && sibling.isFile()) {
            return sibling;
        }
        return new File(DEFAULT_BINARY);
    }

    /**
     * The server that a configured compiler implies, or {@code null} when the
     * setting is empty or names a command {@code PATH} has to find.
     */
    static File compilerSibling(String compilerSetting, File sourceDir) {
        String compiler = trim(compilerSetting);
        if (compiler.isEmpty()) {
            return null;
        }
        File binary = OskelCompiler.resolve(compiler, sourceDir);
        if (!binary.isAbsolute()) {
            return null;
        }
        File parent = binary.getParentFile();
        return parent == null ? null : new File(parent, executableName());
    }

    /** The command line that starts {@code binary} in protocol mode. */
    public static String[] command(File binary) {
        return new String[]{binary.getPath(), STDIO};
    }

    /** The server's file name on this host. */
    static String executableName() {
        String os = System.getProperty("os.name", "");
        return os.toLowerCase(Locale.ROOT).startsWith("windows") ? DEFAULT_BINARY + ".exe" : DEFAULT_BINARY;
    }

    private static String trim(String value) {
        return value == null ? "" : value.trim();
    }
}
