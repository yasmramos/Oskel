package org.netbeans.modules.oskel;

import java.awt.GridBagConstraints;
import java.awt.GridBagLayout;
import java.awt.Insets;
import java.io.File;
import java.io.IOException;
import java.util.Collections;
import java.util.Set;
import javax.swing.JButton;
import javax.swing.JFileChooser;
import javax.swing.JLabel;
import javax.swing.JPanel;
import javax.swing.JTextField;
import javax.swing.event.ChangeListener;
import javax.swing.event.DocumentEvent;
import javax.swing.event.DocumentListener;
import org.netbeans.api.project.ProjectManager;
import org.openide.WizardDescriptor;
import org.openide.filesystems.FileObject;
import org.openide.filesystems.FileUtil;

/**
 * File -> New Project -> Oskel -> Oskel Application: a folder with an
 * {@code oskel.toml} and a {@code src/main.oskl} that prints a line.
 *
 * <p>The wizard only asks for a name and a folder. Everything else -- the
 * build, the run, the tests -- is {@code oskelp}'s, so there is no build script
 * to generate and no template language to learn.
 */
public final class OskelProjectWizard {

    /** Where the wizard puts the folder it will create. */
    public static final String PROJECT_DIR = "oskel.project.dir";

    /** The name written into the manifest. */
    public static final String PROJECT_NAME = "oskel.project.name";

    private OskelProjectWizard() {
    }

    /** The iterator the layer names through {@code instantiatingIterator}. */
    public static WizardDescriptor.InstantiatingIterator<WizardDescriptor> iterator() {
        return new Iterator();
    }

    private static final class Iterator implements WizardDescriptor.InstantiatingIterator<WizardDescriptor> {

        private Panel panel;

        @Override
        public WizardDescriptor.InstantiatingIterator<WizardDescriptor> clone() {
            return new Iterator();
        }

        @Override
        public void initialize(WizardDescriptor wizard) {
        }

        @Override
        public void uninitialize(WizardDescriptor wizard) {
        }

        @Override
        @SuppressWarnings("unchecked")
        public WizardDescriptor.Panel<WizardDescriptor> current() {
            if (panel == null) {
                panel = new Panel();
            }
            return panel;
        }

        @Override
        public boolean hasNext() {
            return false;
        }

        @Override
        public boolean hasPrevious() {
            return false;
        }

        @Override
        public void nextPanel() {
        }

        @Override
        public void previousPanel() {
        }

        @Override
        public String name() {
            return "Oskel Application";
        }

        @Override
        public void addChangeListener(ChangeListener listener) {
        }

        @Override
        public void removeChangeListener(ChangeListener listener) {
        }

        @Override
        public Set<?> instantiate() throws IOException {
            File dir = (File) panel.wizard().getProperty(PROJECT_DIR);
            String name = (String) panel.wizard().getProperty(PROJECT_NAME);
            OskelProjectTemplate.create(dir, name);
            FileObject folder = FileUtil.toFileObject(FileUtil.normalizeFile(dir));
            if (folder == null) {
                throw new IOException("the project folder does not exist: " + dir);
            }
            ProjectManager.getDefault().findProject(folder);
            return Collections.singleton(folder);
        }
    }

    /** Name and folder, with the name as the folder's last segment. */
    private static final class Panel implements WizardDescriptor.Panel<WizardDescriptor>,
            WizardDescriptor.FinishablePanel<WizardDescriptor> {

        private final JPanel component = new JPanel(new GridBagLayout());
        private final JTextField name = new JTextField(24);
        private final JTextField folder = new JTextField(24);
        private final JLabel problem = new JLabel(" ");
        private WizardDescriptor wizard;

        Panel() {
            name.setText("OskelApplication");
            folder.setText(new File(System.getProperty("user.home"), "OskelApplication").getPath());

            JButton browse = new JButton("Browse...");
            browse.addActionListener(event -> chooseFolder());

            GridBagConstraints c = new GridBagConstraints();
            c.insets = new Insets(4, 4, 4, 4);
            c.anchor = GridBagConstraints.WEST;
            c.gridy = 0;
            component.add(new JLabel("Project Name:"), c);
            c.gridx = 1;
            c.weightx = 1;
            c.fill = GridBagConstraints.HORIZONTAL;
            component.add(name, c);
            c.gridy = 1;
            c.gridx = 0;
            c.weightx = 0;
            c.fill = GridBagConstraints.NONE;
            component.add(new JLabel("Project Folder:"), c);
            c.gridx = 1;
            c.weightx = 1;
            c.fill = GridBagConstraints.HORIZONTAL;
            component.add(folder, c);
            c.gridx = 2;
            c.weightx = 0;
            c.fill = GridBagConstraints.NONE;
            component.add(browse, c);
            c.gridy = 2;
            c.gridx = 0;
            c.gridwidth = 3;
            component.add(problem, c);

            DocumentListener sync = new DocumentListener() {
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
            };
            name.getDocument().addDocumentListener(sync);
            folder.getDocument().addDocumentListener(sync);
        }

        private void chooseFolder() {
            JFileChooser chooser = new JFileChooser(new File(folder.getText()).getParentFile());
            chooser.setFileSelectionMode(JFileChooser.DIRECTORIES_ONLY);
            if (chooser.showOpenDialog(component) == JFileChooser.APPROVE_OPTION) {
                folder.setText(new File(chooser.getSelectedFile(), name.getText()).getPath());
            }
        }

        private void changed() {
            if (wizard != null) {
                store(wizard);
            }
            problem.setText(problemText());
        }

        /** Why the wizard cannot finish, or a blank when it can. */
        private String problemText() {
            String project = name.getText().trim();
            if (!OskelProjectTemplate.isValidName(project)) {
                return "The project name may hold letters, digits, '_', '.' and '-'.";
            }
            File dir = new File(folder.getText().trim());
            if (dir.getParentFile() == null) {
                return "Choose a project folder.";
            }
            if (dir.exists() && !dir.isDirectory()) {
                return "The project folder is a file.";
            }
            File[] inside = dir.isDirectory() ? dir.listFiles() : null;
            if (inside != null && inside.length > 0) {
                return "The project folder is not empty.";
            }
            return " ";
        }

        private void store(WizardDescriptor into) {
            into.putProperty(PROJECT_DIR, new File(folder.getText().trim()));
            into.putProperty(PROJECT_NAME, name.getText().trim());
        }

        @Override
        public JPanel getComponent() {
            return component;
        }

        @Override
        public org.openide.util.HelpCtx getHelp() {
            return new org.openide.util.HelpCtx(OskelProjectWizard.class);
        }

        @Override
        public void addChangeListener(ChangeListener listener) {
        }

        @Override
        public void removeChangeListener(ChangeListener listener) {
        }

        @Override
        public boolean isValid() {
            return " ".equals(problemText());
        }

        @Override
        public boolean isFinishPanel() {
            return true;
        }

        @Override
        public void readSettings(WizardDescriptor settings) {
            wizard = settings;
            store(settings);
        }

        @Override
        public void storeSettings(WizardDescriptor settings) {
            store(settings);
        }

        WizardDescriptor wizard() {
            return wizard;
        }
    }
}
