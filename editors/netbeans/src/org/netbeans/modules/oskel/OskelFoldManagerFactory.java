package org.netbeans.modules.oskel;

import org.netbeans.api.editor.mimelookup.MimeRegistration;
import org.netbeans.spi.editor.fold.FoldManager;
import org.netbeans.spi.editor.fold.FoldManagerFactory;

/**
 * Installs the fold manager for the {@code .oskl} editor.
 *
 * <p>The manager is created per document from the MIME type's lookup, so this
 * factory answers a fresh {@link OskelFoldManager} every time.
 */
@MimeRegistration(mimeType = OskelDataObject.MIME_TYPE, service = FoldManagerFactory.class)
public final class OskelFoldManagerFactory implements FoldManagerFactory {

    @Override
    public FoldManager createFoldManager() {
        return new OskelFoldManager();
    }
}
