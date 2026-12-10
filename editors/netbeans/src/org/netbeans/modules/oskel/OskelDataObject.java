package org.netbeans.modules.oskel;

import java.io.IOException;
import org.netbeans.core.spi.multiview.MultiViewElement;
import org.netbeans.core.spi.multiview.text.MultiViewEditorElement;
import org.netbeans.modules.textmate.lexer.api.GrammarRegistration;
import org.openide.filesystems.FileObject;
import org.openide.filesystems.MIMEResolver;
import org.openide.loaders.DataObject;
import org.openide.loaders.DataObjectExistsException;
import org.openide.loaders.MultiDataObject;
import org.openide.loaders.MultiFileLoader;
import org.openide.util.Lookup;
import org.openide.windows.TopComponent;

/**
 * The {@code .oskl} file type.
 *
 * <p>The three annotations generate the whole registration:
 * {@code @MIMEResolver.ExtensionRegistration} maps {@code *.oskl} onto
 * {@code text/x-oskel}, {@code @DataObject.Registration} writes the loader, the
 * {@code Editors/text/x-oskel} folder and the node actions, and
 * {@code @GrammarRegistration} registers the TextMate grammar that the
 * highlighter reads. All of them write into the module's generated layer, so no
 * XML repeats them. A hand-written resolver XML under
 * {@code Services/MIMEResolver} is ignored by the platform now ("Ineffective
 * registration ... use @MIMEResolver.Registration", bug #191777), which is why
 * the mapping is an annotation.
 */
@MIMEResolver.ExtensionRegistration(
        displayName = "#LBL_Oskel_LOADER",
        mimeType = OskelDataObject.MIME_TYPE,
        extension = {"oskl"},
        position = 21000)
@DataObject.Registration(
        mimeType = OskelDataObject.MIME_TYPE,
        displayName = "#LBL_Oskel_LOADER",
        iconBase = "org/netbeans/modules/oskel/oskel.png",
        position = 21000)
@GrammarRegistration(mimeType = OskelDataObject.MIME_TYPE, grammar = "oskel.tmLanguage.json")
public final class OskelDataObject extends MultiDataObject {

    public static final String MIME_TYPE = "text/x-oskel";

    public OskelDataObject(FileObject file, MultiFileLoader loader) throws DataObjectExistsException, IOException {
        super(file, loader);
        registerEditor(MIME_TYPE, true);
    }

    @Override
    protected int associateLookup() {
        return 1;
    }

    @MultiViewElement.Registration(
            displayName = "#LBL_Oskel_SOURCE",
            iconBase = "org/netbeans/modules/oskel/oskel.png",
            mimeType = OskelDataObject.MIME_TYPE,
            persistenceType = TopComponent.PERSISTENCE_ONLY_OPENED,
            preferredID = "oskel.source",
            position = 100)
    public static MultiViewEditorElement createEditor(Lookup lookup) {
        return new MultiViewEditorElement(lookup);
    }
}
