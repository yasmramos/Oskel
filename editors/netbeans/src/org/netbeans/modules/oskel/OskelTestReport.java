package org.netbeans.modules.oskel;

import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * What {@code oskelp test} printed, read back: the tests that passed, the ones
 * that failed and where.
 *
 * <p>Pure Java on purpose. The tool's output is the only thing that knows a
 * test failed and which source line raised, so the module parses it instead of
 * guessing from the exit code -- and the self test can feed it the real text.
 */
public final class OskelTestReport {

    private static final Pattern RUN = Pattern.compile("^test (.+?)::(.+?) \\.\\.\\. (.*)$");

    private static final Pattern LOCATION =
            Pattern.compile("^(.+?):(\\d+):(\\d+): (?:runtime error: )?(.*)$");

    private static final Pattern TOTAL =
            Pattern.compile("^test result:.*?(\\d+) passed; (\\d+) failed");

    private OskelTestReport() {
    }

    /** One test that failed, with the project-relative file it belongs to. */
    public static final class Failure {

        private final String file;
        private final String test;
        private final int line;
        private final int column;
        private final String message;

        Failure(String file, String test, int line, int column, String message) {
            this.file = file;
            this.test = test;
            this.line = line;
            this.column = column;
            this.message = message;
        }

        /** The test's source, relative to the project directory. */
        public String getFile() {
            return file;
        }

        public String getTest() {
            return test;
        }

        /** The line that raised, or {@code 0} when the tool named none. */
        public int getLine() {
            return line;
        }

        public int getColumn() {
            return column;
        }

        public String getMessage() {
            return message;
        }
    }

    /** The whole run: the counts and the failures. */
    public static final class Summary {

        private final int passed;
        private final int failed;
        private final List<Failure> failures;
        private final boolean finished;

        Summary(int passed, int failed, List<Failure> failures, boolean finished) {
            this.passed = passed;
            this.failed = failed;
            this.failures = Collections.unmodifiableList(failures);
            this.finished = finished;
        }

        public int getPassed() {
            return passed;
        }

        public int getFailed() {
            return failed;
        }

        public List<Failure> getFailures() {
            return failures;
        }

        /** Whether the run reached its {@code test result:} line. */
        public boolean isFinished() {
            return finished;
        }
    }

    /** Reads the tool's output. A run that stopped early still reports what ran. */
    public static Summary parse(String output) {
        int passed = 0;
        int failed = 0;
        boolean finished = false;
        List<Failure> failures = new ArrayList<>();
        for (String raw : output.split("\n", -1)) {
            String line = raw.endsWith("\r") ? raw.substring(0, raw.length() - 1) : raw;
            Matcher total = TOTAL.matcher(line);
            if (total.find()) {
                passed = Integer.parseInt(total.group(1));
                failed = Integer.parseInt(total.group(2));
                finished = true;
                continue;
            }
            Matcher run = RUN.matcher(line);
            if (!run.matches()) {
                continue;
            }
            String file = run.group(1);
            String test = run.group(2);
            String tail = run.group(3);
            if ("ok".equals(tail)) {
                passed++;
                continue;
            }
            failed++;
            int lineNumber = 0;
            int column = 0;
            String message = tail;
            Matcher location = LOCATION.matcher(tail);
            if (location.matches()) {
                lineNumber = Integer.parseInt(location.group(2));
                column = Integer.parseInt(location.group(3));
                message = location.group(4);
            }
            failures.add(new Failure(file, test, lineNumber, column, message));
        }
        return new Summary(passed, failed, failures, finished);
    }
}
