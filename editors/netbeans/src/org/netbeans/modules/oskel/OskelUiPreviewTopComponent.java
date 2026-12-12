package org.netbeans.modules.oskel;

import java.awt.BorderLayout;
import java.awt.Color;
import java.awt.Dimension;
import java.awt.Graphics;
import java.awt.image.BufferedImage;
import javax.swing.BorderFactory;
import javax.swing.JLabel;
import javax.swing.JPanel;
import javax.swing.JScrollPane;
import org.openide.windows.TopComponent;

/**
 * The UI preview: the display list a program produced, painted with Java2D.
 *
 * <p>It is a read-only view of what the program asked for -- the geometry, the
 * order and the text -- not a live widget editor yet. Re-running the program
 * and reopening the tab is how a change is seen, which keeps the file the only
 * source of truth.
 */
public final class OskelUiPreviewTopComponent extends TopComponent {

    private final JLabel status = new JLabel();
    private final JPanel canvas = new JPanel(new BorderLayout());

    private OskelUiPreviewTopComponent() {
        setLayout(new BorderLayout());
        status.setBorder(BorderFactory.createEmptyBorder(4, 8, 4, 8));
        add(status, BorderLayout.NORTH);
        JScrollPane scroll = new JScrollPane(canvas);
        scroll.setBorder(BorderFactory.createEmptyBorder());
        add(scroll, BorderLayout.CENTER);
        setFocusable(true);
    }

    /** Opens a tab (or reuses this new one) with the preview of {@code title}. */
    public static void show(OskelUiPreview preview, String title) {
        OskelUiPreviewTopComponent component = new OskelUiPreviewTopComponent();
        component.setName(title);
        component.setDisplayName("UI: " + title);
        component.setToolTipText("Oskel UI preview of " + title);
        component.setPreview(preview);
        component.open();
        component.requestActive();
    }

    private void setPreview(OskelUiPreview preview) {
        BufferedImage image = OskelUiPainter.render(preview);
        canvas.removeAll();
        canvas.add(new ImagePanel(image), BorderLayout.CENTER);
        canvas.setPreferredSize(new Dimension(image.getWidth(), image.getHeight()));
        canvas.revalidate();
        canvas.repaint();
        status.setText(preview.getWidth() + " x " + preview.getHeight() + ", "
                + preview.getCommands().size() + " commands");
    }

    /** Draws the rendered image centred in the tab. */
    private static final class ImagePanel extends JPanel {

        private final BufferedImage image;

        ImagePanel(BufferedImage image) {
            this.image = image;
            setBackground(new Color(0x202020));
            setPreferredSize(new Dimension(image.getWidth(), image.getHeight()));
        }

        @Override
        protected void paintComponent(Graphics graphics) {
            super.paintComponent(graphics);
            graphics.drawImage(image, 0, 0, null);
        }
    }
}
