package org.netbeans.modules.oskel;

import java.awt.GridBagConstraints;
import java.awt.GridBagLayout;
import java.awt.Insets;
import java.io.File;
import javax.swing.JCheckBox;
import javax.swing.JLabel;
import javax.swing.JPanel;
import javax.swing.JTextField;
import javax.swing.event.DocumentEvent;
import javax.swing.event.DocumentListener;
import org.openide.util.NbBundle;

/** The three settings the module has. */
final class OskelOptionsPanel extends JPanel {

    private static final long serialVersionUID = 1L;

    private final JTextField compiler = new JTextField(30);
    private final JTextField server = new JTextField(30);
    private final JCheckBox enabled = new JCheckBox();
    private final JCheckBox onSave = new JCheckBox();
    private Runnable onChange = () -> {
    };

    OskelOptionsPanel() {
        setName(NbBundle.getMessage(OskelOptionsPanel.class, "LBL_OptionsTitle"));
        setLayout(new GridBagLayout());
        GridBagConstraints left = new GridBagConstraints();
        left.gridx = 0;
        left.gridy = 0;
        left.anchor = GridBagConstraints.LINE_START;
        left.insets = new Insets(6, 6, 6, 6);
        GridBagConstraints right = new GridBagConstraints();
        right.gridx = 1;
        right.gridy = 0;
        right.weightx = 1;
        right.fill = GridBagConstraints.HORIZONTAL;
        right.insets = new Insets(6, 0, 6, 6);

        add(new JLabel(NbBundle.getMessage(OskelOptionsPanel.class, "LBL_Compiler")), left);
        add(compiler, right);
        right.gridy++;
        right.gridx = 1;
        right.weightx = 1;
        add(new JLabel(NbBundle.getMessage(OskelOptionsPanel.class, "LBL_CompilerHint")), right);
        right.gridy++;
        right.gridx = 0;
        right.gridwidth = 1;
        add(new JLabel(NbBundle.getMessage(OskelOptionsPanel.class, "LBL_LanguageServer")), right);
        right.gridx = 1;
        add(server, right);
        right.gridy++;
        right.gridx = 1;
        add(new JLabel(NbBundle.getMessage(OskelOptionsPanel.class, "LBL_LanguageServerHint")), right);
        right.gridy++;
        right.gridx = 0;
        right.gridwidth = 2;
        right.anchor = GridBagConstraints.LINE_START;
        add(enabled, right);
        right.gridy++;
        add(onSave, right);
        right.gridy++;
        right.weighty = 1;
        right.fill = GridBagConstraints.BOTH;
        add(new JPanel(), right);

        server.getDocument().addDocumentListener(new DocumentListener() {
            @Override
            public void insertUpdate(DocumentEvent event) {
                changed();
            }

            @Override
            public void removeUpdate(DocumentEvent event) {
                changed();
            }

            @Override
            public void changedUpdate(DocumentEvent event) {
                changed();
            }
        });
        compiler.getDocument().addDocumentListener(new DocumentListener() {
            @Override
            public void insertUpdate(DocumentEvent event) {
                changed();
            }

            @Override
            public void removeUpdate(DocumentEvent event) {
                changed();
            }

            @Override
            public void changedUpdate(DocumentEvent event) {
                changed();
            }
        });
        enabled.addActionListener(event -> changed());
        onSave.addActionListener(event -> changed());
        load();
    }

    void setOnChange(Runnable onChange) {
        this.onChange = onChange;
    }

    void load() {
        compiler.setText(OskelOptions.compilerPath());
        server.setText(OskelOptions.languageServerPath());
        enabled.setSelected(OskelOptions.checkEnabled());
        onSave.setSelected(OskelOptions.checkOnSave());
        enabled.setText(NbBundle.getMessage(OskelOptionsPanel.class, "LBL_CheckEnabled"));
        onSave.setText(NbBundle.getMessage(OskelOptionsPanel.class, "LBL_CheckOnSave"));
    }

    void store() {
        OskelOptions.setCompilerPath(compiler.getText());
        OskelOptions.setLanguageServerPath(server.getText());
        OskelOptions.setCheckEnabled(enabled.isSelected());
        OskelOptions.setCheckOnSave(onSave.isSelected());
    }

    boolean differs() {
        return !compiler.getText().trim().equals(OskelOptions.compilerPath())
                || !server.getText().trim().equals(OskelOptions.languageServerPath())
                || enabled.isSelected() != OskelOptions.checkEnabled()
                || onSave.isSelected() != OskelOptions.checkOnSave();
    }

    boolean valid() {
        return validPath(compiler.getText()) && validPath(server.getText());
    }

    private static boolean validPath(String setting) {
        String value = setting.trim();
        if (value.isEmpty()) {
            return true;
        }
        File candidate = new File(value);
        return !candidate.isAbsolute() || candidate.canExecute();
    }

    private void changed() {
        onChange.run();
    }
}
