package org.netbeans.modules.oskel;

import java.io.File;
import java.util.prefs.Preferences;
import org.openide.util.NbPreferences;

/** The module's settings, stored in the IDE's user directory. */
public final class OskelOptions {

    static final String COMPILER_PATH = "compilerPath";
    static final String CHECK_ENABLED = "checkEnabled";
    static final String CHECK_ON_SAVE = "checkOnSave";
    static final String LANGUAGE_SERVER_PATH = "languageServerPath";

    private OskelOptions() {
    }

    public static Preferences preferences() {
        return NbPreferences.forModule(OskelOptions.class);
    }

    public static String compilerPath() {
        return preferences().get(COMPILER_PATH, "");
    }

    public static void setCompilerPath(String value) {
        preferences().put(COMPILER_PATH, value == null ? "" : value.trim());
    }

    /** The language server path, or empty to resolve it beside the compiler. */
    public static String languageServerPath() {
        return preferences().get(LANGUAGE_SERVER_PATH, "");
    }

    public static void setLanguageServerPath(String value) {
        preferences().put(LANGUAGE_SERVER_PATH, value == null ? "" : value.trim());
    }

    public static boolean checkEnabled() {
        return preferences().getBoolean(CHECK_ENABLED, true);
    }

    public static void setCheckEnabled(boolean value) {
        preferences().putBoolean(CHECK_ENABLED, value);
    }

    public static boolean checkOnSave() {
        return preferences().getBoolean(CHECK_ON_SAVE, true);
    }

    public static void setCheckOnSave(boolean value) {
        preferences().putBoolean(CHECK_ON_SAVE, value);
    }

    /** The compiler to run for a file in {@code sourceDir}. */
    public static File compilerFor(File sourceDir) {
        return OskelCompiler.resolve(compilerPath(), sourceDir);
    }
}
