package org.netbeans.modules.oskel;

import java.util.ArrayList;
import java.util.HashSet;
import java.util.Iterator;
import java.util.List;
import java.util.Set;
import javax.swing.event.DocumentEvent;
import javax.swing.text.BadLocationException;
import javax.swing.text.JTextComponent;
import javax.swing.text.StyledDocument;
import org.netbeans.api.editor.fold.Fold;
import org.netbeans.api.editor.fold.FoldTemplate;
import org.netbeans.api.editor.fold.FoldType;
import org.netbeans.spi.editor.fold.FoldHierarchyTransaction;
import org.netbeans.spi.editor.fold.FoldManager;
import org.netbeans.spi.editor.fold.FoldOperation;

/**
 * Keeps the document's folds in step with what {@link OskelFolding} finds.
 *
 * <p>The pass is a diff, not a rebuild: a fold whose range is still one of the
 * ranges the scan finds is left alone, so an expanded block stays expanded while
 * the text around it is edited, and only the ranges that appeared or disappeared
 * are added or removed. The fold API shifts the offsets of the folds it already
 * holds as the document changes, which is what makes the comparison meaningful.
 */
final class OskelFoldManager implements FoldManager {

    private static final FoldType REGION_TYPE =
            FoldType.create("oskel-region", "Oskel region", FoldTemplate.DEFAULT);

    private FoldOperation operation;
    private StyledDocument document;

    @Override
    public void init(FoldOperation operation) {
        this.operation = operation;
        JTextComponent component = operation.getHierarchy().getComponent();
        if (component != null && component.getDocument() instanceof StyledDocument) {
            this.document = (StyledDocument) component.getDocument();
        }
    }

    @Override
    public void initFolds(FoldHierarchyTransaction transaction) {
        rebuild(transaction);
    }

    @Override
    public void insertUpdate(DocumentEvent evt, FoldHierarchyTransaction transaction) {
        rebuild(transaction);
    }

    @Override
    public void removeUpdate(DocumentEvent evt, FoldHierarchyTransaction transaction) {
        rebuild(transaction);
    }

    @Override
    public void changedUpdate(DocumentEvent evt, FoldHierarchyTransaction transaction) {
    }

    @Override
    public void removeEmptyNotify(Fold fold) {
    }

    @Override
    public void removeDamagedNotify(Fold fold) {
    }

    @Override
    public void expandNotify(Fold fold) {
    }

    @Override
    public void release() {
        operation = null;
        document = null;
    }

    private void rebuild(FoldHierarchyTransaction transaction) {
        if (operation == null || document == null || operation.isReleased()) {
            return;
        }
        try {
            CharSequence text = document.getText(0, document.getLength());
            List<OskelFolding.Region> regions = OskelFolding.regions(text);
            Set<String> wanted = new HashSet<>();
            for (OskelFolding.Region region : regions) {
                wanted.add(key(region.getStart(), region.getEnd()));
            }
            List<Fold> present = new ArrayList<>();
            for (Iterator<Fold> it = operation.foldIterator(); it.hasNext();) {
                Fold fold = it.next();
                if (wanted.contains(key(fold.getStartOffset(), fold.getEndOffset()))) {
                    present.add(fold);
                } else {
                    operation.removeFromHierarchy(fold, transaction);
                }
            }
            Set<String> kept = new HashSet<>();
            for (Fold fold : present) {
                kept.add(key(fold.getStartOffset(), fold.getEndOffset()));
            }
            for (OskelFolding.Region region : regions) {
                if (!kept.contains(key(region.getStart(), region.getEnd()))) {
                    operation.addToHierarchy(foldType(region), region.getStart(), region.getEnd(),
                            Boolean.FALSE, FoldTemplate.DEFAULT, region.getDescription(), null,
                            transaction);
                }
            }
        } catch (BadLocationException e) {
            // the document changed while it was being read; the next change catches up
        }
    }

    private static String key(int start, int end) {
        return start + ":" + end;
    }

    private static FoldType foldType(OskelFolding.Region region) {
        switch (region.getKind()) {
            case COMMENT:
                return FoldType.COMMENT;
            case REGION:
                return REGION_TYPE;
            default:
                return FoldType.CODE_BLOCK;
        }
    }
}
