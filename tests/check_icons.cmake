# Guards the icon pipeline: every asset is rendered by `assets/make-icons.py`,
# and every packaging format must reference a file that exists.
#
# Two failure modes this catches, both silent otherwise:
#
#   * a committed PNG/ICO/ICNS/SVG that no longer matches the generator (the
#     artwork was edited by hand, or a colour changed without re-running it), so
#     the Windows installer and the Linux package would ship different marks;
#   * a packaging script, the VS Code manifest or the NetBeans module naming an
#     icon that is not in the tree (or no longer naming one that is), which the
#     installer only notices at build time on its own platform (Inno Setup fails
#     on Windows, `vsce` on the packaging runner).
#
# `--check` compares decoded pixels for the PNGs, so a zlib version that
# compresses differently is not a failure while a stale icon is.

if(NOT DEFINED ROOT)
  message(FATAL_ERROR "check_icons: pass -DROOT=<repository root>")
endif()

# The renderer is standard-library Python, so the check needs an interpreter and
# nothing else. A host without one skips, like the `nm` and Node checks, but it
# says so: every CI runner has Python 3, so the coverage is real.
find_package(Python3 COMPONENTS Interpreter)
if(NOT Python3_Interpreter_FOUND)
  message(STATUS "check_icons: Python 3 is not available, skipping the icon check")
  return()
endif()

set(generator "${ROOT}/assets/make-icons.py")
if(NOT EXISTS "${generator}")
  message(FATAL_ERROR "check_icons: ${generator} is missing")
endif()

execute_process(
  COMMAND "${Python3_EXECUTABLE}" "${generator}" --check
  WORKING_DIRECTORY "${ROOT}"
  RESULT_VARIABLE render_status
  OUTPUT_VARIABLE render_output
  ERROR_VARIABLE render_error)
if(NOT render_status EQUAL 0)
  message(FATAL_ERROR "check_icons: the committed icons are stale\n${render_output}${render_error}")
endif()

# Every file a packaging format points at has to be in the tree.
function(require_file path)
  if(NOT EXISTS "${ROOT}/${path}")
    message(FATAL_ERROR "check_icons: ${path} is referenced but missing")
  endif()
endfunction()

# `require_text <file> <needle>`: the file must contain the literal string, so a
# package that silently stops shipping the icon fails here rather than on the
# platform that builds it.
function(require_text path needle)
  file(READ "${ROOT}/${path}" contents)
  string(FIND "${contents}" "${needle}" found)
  if(found EQUAL -1)
    message(FATAL_ERROR "check_icons: ${path} does not mention ${needle}")
  endif()
endfunction()

# ---------------------------------------------------------------------- assets
require_file("assets/oskel.ico")
require_file("assets/oskel.icns")
require_file("assets/oskel-icon.svg")
foreach(size 16 24 32 48 64 128 256)
  require_file("assets/oskel-${size}.png")
  require_file("assets/oskel-file-${size}.png")
endforeach()

# --------------------------------------------------------------------- Windows
# The installer takes the `.ico` from the staged tree and uses it for the
# wizard, the uninstall entry and the `.oskl` association.
require_text("packaging/windows/oskel.iss" "Source: \"{#StageDir}\\bin\\oskel.ico\"")
require_text("packaging/windows/oskel.iss" "SetupIconFile={#StageDir}\\bin\\oskel.ico")
require_text("packaging/windows/oskel.iss" "ValueData: \"{app}\\bin\\oskel.ico,0\"")
# The resource template names the icon through the placeholder CMake fills in;
# a literal path there would resolve against the build directory.
require_text("packaging/windows/oskel.rc.in" "@OSKEL_ICON_PATH@")
# CMake embeds it in the shipped executables and installs it beside them.
require_text("CMakeLists.txt" "packaging/windows/oskel.rc.in")
require_text("CMakeLists.txt" "install(FILES \"\${OSKEL_ICON_PATH}\" DESTINATION bin)")

# ----------------------------------------------------------------------- Linux
# The MIME type names the icon the package installs for `.oskl` files.
require_text("packaging/linux/oskel.xml" "<icon name=\"text-x-oskel\"/>")
require_text("packaging/linux/package-linux.sh" "assets/oskel-\${size}.png")
require_text("packaging/linux/package-linux.sh" "assets/oskel-file-\${size}.png")
require_text("packaging/linux/package-linux.sh" "packaging/linux/oskel.xml")
require_text("packaging/linux/package-linux.sh" "update-mime-database")

# ----------------------------------------------------------------------- macOS
# A CLI has no app bundle, so the `.icns` ships beside the standard library in
# both payloads.
require_text("packaging/macos/package-macos.sh" "assets/oskel.icns")

# --------------------------------------------------------------------- NetBeans
# The module shows the same mark in the project tree, the editor tab and the
# plugin list. `make-icons.py` renders the file and `--check` above compares it,
# so this half guards the other direction: a module that stopped naming the icon
# would leave the PNG in the tree unused, and nothing else would notice.
require_file("editors/netbeans/src/org/netbeans/modules/oskel/oskel.png")
require_text("editors/netbeans/src/org/netbeans/modules/oskel/package-info.java"
             "iconBase = \"org/netbeans/modules/oskel/oskel.png\"")
require_text("editors/netbeans/src/org/netbeans/modules/oskel/OskelDataObject.java"
             "iconBase = \"org/netbeans/modules/oskel/oskel.png\"")

# --------------------------------------------------------------------- VS Code
require_file("editors/vscode/icons/oskel.png")
require_file("editors/vscode/icons/oskel.svg")
require_file("editors/vscode/icons/oskel-file.svg")
require_file("editors/vscode/fileicons/oskel-icon-theme.json")
# The marketplace refuses SVG, so the top-level icon stays a PNG.
require_text("editors/vscode/package.json" "\"icon\": \"icons/oskel.png\"")
require_text("editors/vscode/package.json" "\"path\": \"./fileicons/oskel-icon-theme.json\"")
# The language icon is what the picker shows; the file icon theme is what the
# explorer shows, and it must map the extension.
require_text("editors/vscode/package.json" "\"./icons/oskel.svg\"")
require_text("editors/vscode/fileicons/oskel-icon-theme.json" "\"oskl\"")

message(STATUS "check_icons: the assets match the generator and every reference resolves")
