package org.netbeans.modules.oskel;

import java.awt.Color;
import java.awt.Font;
import java.awt.FontMetrics;
import java.awt.Graphics2D;
import java.awt.RenderingHints;
import java.awt.Shape;
import java.awt.image.BufferedImage;

/**
 * Paints a display list with Java2D.
 *
 * <p>The IDE does not run Skia, so the preview is an approximation of the real
 * renderer: the rectangles, the rounded corners, the text and the clip are the
 * same, the font is the platform's closest match. It is the geometry and the
 * order that matter here -- what the program asked for, not how Skia
 * antialiases it.
 */
public final class OskelUiPainter {

    private OskelUiPainter() {
    }

    /** Renders the whole viewport into an image. */
    public static BufferedImage render(OskelUiPreview preview) {
        int width = Math.max(1, preview.getWidth());
        int height = Math.max(1, preview.getHeight());
        BufferedImage image = new BufferedImage(width, height, BufferedImage.TYPE_INT_ARGB);
        Graphics2D graphics = image.createGraphics();
        try {
            paint(graphics, preview);
        } finally {
            graphics.dispose();
        }
        return image;
    }

    /** Paints the display list, in order, on {@code graphics}. */
    public static void paint(Graphics2D graphics, OskelUiPreview preview) {
        graphics.setRenderingHint(RenderingHints.KEY_ANTIALIASING,
                RenderingHints.VALUE_ANTIALIAS_ON);
        graphics.setRenderingHint(RenderingHints.KEY_TEXT_ANTIALIASING,
                RenderingHints.VALUE_TEXT_ANTIALIAS_ON);
        graphics.setColor(new Color(preview.getBackground(), true));
        graphics.fillRect(0, 0, Math.max(1, preview.getWidth()), Math.max(1, preview.getHeight()));
        Shape clip = graphics.getClip();
        for (OskelUiPreview.Command command : preview.getCommands()) {
            String kind = command.getKind();
            if ("rect".equals(kind)) {
                graphics.setColor(new Color(command.getColor(), true));
                if (command.getRadius() > 0) {
                    graphics.fillRoundRect(command.getX(), command.getY(), command.getW(),
                            command.getH(), command.getRadius() * 2, command.getRadius() * 2);
                } else {
                    graphics.fillRect(command.getX(), command.getY(), command.getW(), command.getH());
                }
            } else if ("text".equals(kind)) {
                graphics.setColor(new Color(command.getColor(), true));
                graphics.setFont(fontFor(command));
                FontMetrics metrics = graphics.getFontMetrics();
                int baseline = command.getY() + Math.min(command.getH(), metrics.getAscent());
                graphics.drawString(command.getText(), command.getX(), baseline);
            } else if ("clip".equals(kind)) {
                Shape previous = graphics.getClip();
                graphics.clipRect(command.getX(), command.getY(), command.getW(), command.getH());
                clip = previous;
            } else if ("clipEnd".equals(kind)) {
                graphics.setClip(clip);
            } else if ("image".equals(kind)) {
                graphics.setColor(new Color(0x40FFFFFF, true));
                graphics.fillRect(command.getX(), command.getY(), command.getW(), command.getH());
                graphics.setColor(new Color(0x80FFFFFF, true));
                graphics.drawRect(command.getX(), command.getY(), command.getW() - 1,
                        command.getH() - 1);
            } else if ("focus".equals(kind)) {
                graphics.setColor(new Color(command.getColor(), true));
                graphics.drawRect(command.getX(), command.getY(), command.getW() - 1,
                        command.getH() - 1);
            }
        }
    }

    private static Font fontFor(OskelUiPreview.Command command) {
        String family = command.getFamily();
        int size = command.getSize() > 0 ? command.getSize() : 12;
        return new Font(family == null || family.isEmpty() ? Font.SANS_SERIF : family,
                Font.PLAIN, size);
    }
}
