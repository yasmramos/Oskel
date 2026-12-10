package org.netbeans.modules.oskel;

import java.io.File;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import javax.swing.SwingUtilities;
import javax.swing.text.BadLocationException;
import javax.swing.text.Document;
import org.netbeans.api.editor.mimelookup.MimeRegistration;
import org.netbeans.modules.editor.NbEditorUtilities;
import org.netbeans.spi.editor.document.OnSaveTask;
import org.netbeans.spi.editor.hints.ErrorDescription;
import org.netbeans.spi.editor.hints.ErrorDescriptionFactory;
import org.netbeans.spi.editor.hints.HintsController;
import org.netbeans.spi.editor.hints.Severity;
import org.openide.DialogDisplayer;
import org.openide.NotifyDescriptor;
import org.openide.awt.StatusDisplayer;
import org.openide.filesystems.FileObject;
import org.openide.filesystems.FileUtil;
import org.openide.util.Exceptions;

/**
 * Runs the compiler in check mode and publishes what it reports as editor
 * annotations, on save and on demand.
 *
 * <p>The check runs {@code oskel -c <file>}, never {@code oskelc -c}: the second
 * one writes a {@code .oskc} image beside the source, so checking on save would
 * write into the user's tree.
 */
@MimeRegistration(mimeType = OskelDataObject.MIME_TYPE, service = OnSaveTask.Factory.class)
public final class OskelCheck implements OnSaveTask.Factory {

    /** The key the annotations are filed under, so clearing them is one call. */
    static final String KEY = "oskel";

    @Override
    public OnSaveTask createTask(OnSaveTask.Context context) {
        return new Task(context);
    }

    private static final class Task implements OnSaveTask {

        private final OnSaveTask.Context context;
        private volatile boolean cancelled;

        Task(OnSaveTask.Context context) {
            this.context = context;
        }

        @Override
        public void performTask() {
            if (cancelled || !OskelOptions.checkEnabled() || !OskelOptions.checkOnSave()) {
                return;
            }
            checkDocument(context.getDocument(), false);
        }

        @Override
        public void runLocked(Runnable runnable) {
            runnable.run();
        }

        @Override
        public boolean cancel() {
            cancelled = true;
            return true;
        }
    }

    /**
     * Checks {@code document} on a background thread and applies the result.
     *
     * @param interactive when true the outcome is also reported in the status
     *        bar, and a compiler that cannot be started opens a dialog
     */
    public static void checkDocument(Document document, boolean interactive) {
        if (document == null) {
            return;
        }
        FileObject file = NbEditorUtilities.getFileObject(document);
        if (file == null || !file.isValid() || file.isFolder()
                || !OskelDataObject.MIME_TYPE.equals(file.getMIMEType())) {
            return;
        }
        File source = FileUtil.toFile(file);
        if (source == null) {
            return;
        }
        final String text = textOf(document);
        final File compiler = OskelOptions.compilerFor(source.getParentFile());
        Thread worker = new Thread(() -> {
            OskelCompiler.Result result = OskelCompiler.check(compiler, source);
            SwingUtilities.invokeLater(() -> apply(document, text, result, interactive));
        }, "oskel-check");
        worker.setDaemon(true);
        worker.start();
    }

    /** Removes every annotation this module published for the document. */
    public static void clear(Document document) {
        if (document != null) {
            HintsController.setErrors(document, KEY, Collections.emptyList());
        }
    }

    static void apply(Document document, String text, OskelCompiler.Result result, boolean interactive) {
        List<OskelDiagnostics.Diagnostic> problems = OskelDiagnostics.parse(result.getOutput(), text);
        if (!result.started()) {
            clear(document);
            String message = OskelDiagnostics.messageForFailure(result.getOutput(), result.getExitCode());
            if (interactive) {
                StatusDisplayer.getDefault().setStatusText("Oskel: " + message);
                DialogDisplayer.getDefault().notifyLater(new NotifyDescriptor.Message(
                        "The Oskel check could not run.\n" + message,
                        NotifyDescriptor.WARNING_MESSAGE));
            }
            return;
        }
        if (problems.isEmpty()) {
            clear(document);
            if (interactive) {
                StatusDisplayer.getDefault().setStatusText("Oskel: no problems");
            }
            return;
        }
        List<ErrorDescription> descriptions = new ArrayList<>(problems.size());
        for (OskelDiagnostics.Diagnostic problem : problems) {
            try {
                int start = offsetOf(document, text, problem.getLine(), problem.getColumn());
                int end = Math.min(document.getLength(), start + wordLength(document, start));
                Severity severity = problem.getSeverity() == OskelDiagnostics.Severity.WARNING
                        ? Severity.WARNING
                        : Severity.ERROR;
                descriptions.add(ErrorDescriptionFactory.createErrorDescription(
                        severity,
                        problem.getMessage(),
                        document,
                        document.createPosition(start),
                        document.createPosition(end)));
            } catch (BadLocationException ex) {
                Exceptions.printStackTrace(ex);
            }
        }
        HintsController.setErrors(document, KEY, descriptions);
        if (interactive) {
            StatusDisplayer.getDefault().setStatusText(
                    "Oskel: " + problems.size() + (problems.size() == 1 ? " problem" : " problems"));
        }
    }

    /**
     * The document offset of a 1-based line and UTF-16 column, clamped to the
     * document. The text the compiler saw may be older than the buffer, so a
     * position it names can be past the end.
     */
    static int offsetOf(Document document, String text, int line, int column) {
        int offset = 0;
        int currentLine = 1;
        while (currentLine < line && offset < text.length()) {
            int newline = text.indexOf('\n', offset);
            if (newline < 0) {
                break;
            }
            offset = newline + 1;
            currentLine++;
        }
        if (currentLine < line) {
            return document.getLength();
        }
        int lineEnd = text.indexOf('\n', offset);
        if (lineEnd < 0) {
            lineEnd = text.length();
        }
        int target = offset + Math.max(column - 1, 0);
        return Math.min(Math.min(target, lineEnd), document.getLength());
    }

    /** The length of the word at {@code start}, so the annotation covers it. */
    private static int wordLength(Document document, int start) {
        try {
            String rest = document.getText(start, document.getLength() - start);
            int length = 0;
            while (length < rest.length()) {
                char c = rest.charAt(length);
                if (!Character.isLetterOrDigit(c) && c != '_' && c != '"') {
                    break;
                }
                length++;
            }
            return Math.max(length, 1);
        } catch (BadLocationException ex) {
            return 1;
        }
    }

    private static String textOf(Document document) {
        final String[] text = new String[1];
        document.render(() -> {
            try {
                text[0] = document.getText(0, document.getLength());
            } catch (BadLocationException ex) {
                text[0] = "";
            }
        });
        return text[0] == null ? "" : text[0];
    }
}
