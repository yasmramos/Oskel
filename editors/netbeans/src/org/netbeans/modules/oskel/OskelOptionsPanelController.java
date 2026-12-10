package org.netbeans.modules.oskel;

import java.beans.PropertyChangeListener;
import java.beans.PropertyChangeSupport;
import javax.swing.JComponent;
import org.netbeans.spi.options.OptionsPanelController;
import org.openide.util.HelpCtx;
import org.openide.util.Lookup;

/** The panel behind the "Oskel" category the package registration declares. */
@OptionsPanelController.SubRegistration(
        location = "Oskel",
        displayName = "#LBL_OptionsPanel",
        keywords = "#Keywords_OptionsPanel",
        keywordsCategory = "Oskel")
public final class OskelOptionsPanelController extends OptionsPanelController {

    private final OskelOptionsPanel panel = new OskelOptionsPanel();
    private final PropertyChangeSupport changes = new PropertyChangeSupport(this);

    public OskelOptionsPanelController() {
        panel.setOnChange(() -> {
            changes.firePropertyChange(PROP_CHANGED, null, null);
            changes.firePropertyChange(PROP_VALID, null, null);
        });
    }

    @Override
    public void update() {
        panel.load();
    }

    @Override
    public void applyChanges() {
        if (panel.differs()) {
            panel.store();
        }
    }

    @Override
    public void cancel() {
        panel.load();
    }

    @Override
    public boolean isValid() {
        return panel.valid();
    }

    @Override
    public boolean isChanged() {
        return panel.differs();
    }

    @Override
    public JComponent getComponent(Lookup masterLookup) {
        return panel;
    }

    @Override
    public HelpCtx getHelpCtx() {
        return HelpCtx.DEFAULT_HELP;
    }

    @Override
    public void addPropertyChangeListener(PropertyChangeListener listener) {
        changes.addPropertyChangeListener(listener);
    }

    @Override
    public void removePropertyChangeListener(PropertyChangeListener listener) {
        changes.removePropertyChangeListener(listener);
    }
}
