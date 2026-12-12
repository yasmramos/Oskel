package org.netbeans.modules.oskel;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;

/**
 * The files a new project starts with: an {@code oskel.toml} whose entry is
 * {@code src/main.oskl} and a program that prints a line and runs.
 *
 * <p>Pure Java on purpose: the wizard and the self-test both build a project
 * through it, so the shape the IDE writes is the shape the suite checks with
 * the compiler.
 */
public final class OskelProjectTemplate {

    /** The program {@code src/main.oskl} starts with. */
    public static final String PROGRAM = "fn main(): void {\n"
            + "    print(\"Hello, Oskel!\");\n"
            + "}\n"
            + "\n"
            + "main();\n";

    /** The entry file the manifest names. */
    public static final String ENTRY = "src/main.oskl";

    private OskelProjectTemplate() {
    }

    /**
     * Creates the project in {@code directory}: the manifest, {@code src/} and
     * the entry program.
     *
     * @throws IllegalArgumentException when {@code name} is not a usable
     *         package name (the manifest is TOML, so it is not quoted for one)
     */
    public static void create(File directory, String name) throws IOException {
        if (!isValidName(name)) {
            throw new IllegalArgumentException("not a project name: " + name);
        }
        if (!directory.isDirectory() && !directory.mkdirs()) {
            throw new IOException("cannot create " + directory);
        }
        File src = new File(directory, "src");
        if (!src.isDirectory() && !src.mkdirs()) {
            throw new IOException("cannot create " + src);
        }
        write(new File(directory, OskelRunner.MANIFEST), manifest(name));
        write(new File(directory, ENTRY), PROGRAM);
    }

    /** The manifest text for a project called {@code name}. */
    public static String manifest(String name) {
        return "[package]\n"
                + "name = \"" + name + "\"\n"
                + "version = \"0.1.0\"\n"
                + "entry = \"" + ENTRY + "\"\n"
                + "\n"
                + "[dependencies]\n";
    }

    /** Whether {@code name} can be written into the manifest unquoted. */
    public static boolean isValidName(String name) {
        return name != null && name.matches("[A-Za-z0-9_.-]+");
    }

    private static void write(File file, String text) throws IOException {
        Files.write(file.toPath(), text.getBytes(StandardCharsets.UTF_8));
    }
}
