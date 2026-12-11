package org.netbeans.modules.oskel;

import java.io.BufferedReader;
import java.io.File;
import java.io.IOException;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.logging.Level;
import java.util.logging.Logger;
import org.netbeans.api.editor.mimelookup.MimeRegistration;
import org.netbeans.api.project.Project;
import org.netbeans.modules.lsp.client.spi.LanguageServerProvider;
import org.openide.filesystems.FileUtil;
import org.openide.util.Lookup;

/**
 * Starts {@code oskel-lsp} for the Oskel editor.
 *
 * <p>The IDE's own LSP client does the protocol work: it launches this provider
 * once per project (or per directory for a file outside one), then maps the
 * server's hover, completion, signature help, formatting, definition,
 * references and rename onto the editor. This class only names the process.
 *
 * <p>The server is started when the editor first asks for one of those
 * features, not when a file is opened, so a user without the server installed
 * keeps every other feature and only loses the ones the server provides.
 */
@MimeRegistration(mimeType = OskelDataObject.MIME_TYPE, service = LanguageServerProvider.class)
public final class OskelLanguageServerProvider implements LanguageServerProvider {

    private static final Logger LOG = Logger.getLogger(OskelLanguageServerProvider.class.getName());

    @Override
    public LanguageServerDescription startServer(Lookup context) {
        Project project = context.lookup(Project.class);
        File dir = project == null ? null : FileUtil.toFile(project.getProjectDirectory());
        File server = OskelLanguageServer.resolve(
                OskelOptions.languageServerPath(), OskelOptions.compilerPath(), dir);
        ProcessBuilder builder = new ProcessBuilder(OskelLanguageServer.command(server));
        if (dir != null) {
            builder.directory(dir);
        }
        try {
            Process process = builder.start();
            drain(process);
            LOG.log(Level.FINE, "oskel-lsp started: {0}", server);
            return LanguageServerDescription.create(
                    process.getInputStream(), process.getOutputStream(), process);
        } catch (IOException ex) {
            LOG.log(Level.INFO, "oskel-lsp did not start: " + server, ex);
            return null;
        }
    }

    /**
     * Reads the server's stderr so a full pipe cannot block it. The IDE's client
     * reads stdout only, and the server writes nothing there on a healthy run.
     */
    private static void drain(Process process) {
        Thread thread = new Thread(() -> {
            try (BufferedReader reader = new BufferedReader(
                    new InputStreamReader(process.getErrorStream(), StandardCharsets.UTF_8))) {
                String line;
                while ((line = reader.readLine()) != null) {
                    LOG.log(Level.FINE, "oskel-lsp: {0}", line);
                }
            } catch (IOException ex) {
                LOG.log(Level.FINEST, "oskel-lsp stderr closed", ex);
            }
        }, "oskel-lsp stderr");
        thread.setDaemon(true);
        thread.start();
    }
}
