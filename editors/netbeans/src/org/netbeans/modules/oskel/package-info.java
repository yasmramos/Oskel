/**
 * The Oskel editor module: a file type, a TextMate grammar, editor defaults,
 * code templates and the compiler's diagnostics.
 *
 * <p>{@code @OptionsPanelController.ContainerRegistration} targets a package,
 * so the "Oskel" category in the Options dialog is declared here rather than on
 * the controller class.
 */
@OptionsPanelController.ContainerRegistration(
        id = "Oskel",
        categoryName = "#LBL_OptionsCategory",
        iconBase = "org/netbeans/modules/oskel/oskel.png",
        position = 1300)
package org.netbeans.modules.oskel;

import org.netbeans.spi.options.OptionsPanelController;
