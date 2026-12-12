      if(NOT generated_layer MATCHES "org-netbeans-modules-oskel-OskelUiPreviewAction")
        list(APPEND problems
          "  the built module registers no Preview UI action, so the preview"
          "  classes are dead code")
      endif()
      if(NOT generated_layer MATCHES "org-netbeans-modules-oskel-CheckProject")
        list(APPEND problems
          "  the built module registers no Check Project action on the project"
          "  node, so the project menu has no way to run oskelp check")
      endif()
# Keeps the NetBeans module in step with the language and with the VS Code
# extension.
#
# Everything that can drift silently is checked here:
#
#   1. the grammar the module ships is byte for byte the VS Code one, so the two
#      editors cannot highlight different words;
#   2. its `scopeName`/`fileTypes` still match what `@GrammarRegistration`
#      publishes and what the extension mapping claims;
#   3. the `MIME_TYPE` constant, the `@MIMEResolver.ExtensionRegistration` that
#      maps `*.oskl` and the layer's `Editors/text/x-oskel` folder agree;
#   4. every code template expands to code the real compiler accepts (the
#      analogue of `check_vscode_snippets.cmake`), and every VS Code snippet has
#      a template, so neither editor loses a construct;
#   5. the module's NetBeans-free classes are compiled and exercised against the
#      real compiler: the diagnostics parser is fed the compiler's own caret, so
#      the UTF-8-byte-to-UTF-16 column conversion is pinned to what a reader
#      sees;
#   6. the options panel is registered inside the category the package
#      declares -- a `@ContainerRegistration` alone leaves it unreachable.
#
# Step 5 needs `javac`/`java` and step 7 the NetBeans harness; a machine without
# them reports the skip and the remaining checks still run. CI runners carry a
# JDK, which is where step 5 must run, and setting `NETBEANS_HOME` turns on the
# module build (step 7), the only place the NetBeans-facing classes are
# compiled.
#
# Usage: cmake -DROOT=<root> -DOSKEL=<built oskel> -P tests/check_netbeans_module.cmake

if(NOT DEFINED ROOT)
  get_filename_component(ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
endif()
# `-DROOT=.` is common and would leave every path below relative to the build
# directory, which is not where the module lives.
get_filename_component(ROOT "${ROOT}" ABSOLUTE)
if(NOT DEFINED OSKEL)
  message(FATAL_ERROR "check_netbeans_module.cmake: OSKEL (path to the built binary) is required")
endif()

set(module "${ROOT}/editors/netbeans")
set(grammar "${module}/src/org/netbeans/modules/oskel/oskel.tmLanguage.json")
set(vscode_grammar "${ROOT}/editors/vscode/syntaxes/oskel.tmLanguage.json")
set(templates "${module}/src/org/netbeans/modules/oskel/resources/code-templates/oskel.xml")
set(snippets "${ROOT}/editors/vscode/snippets/oskel.json")
set(layer "${module}/src/org/netbeans/modules/oskel/resources/layer.xml")
set(dataobject "${module}/src/org/netbeans/modules/oskel/OskelDataObject.java")

foreach(required "${grammar}" "${vscode_grammar}" "${templates}" "${snippets}"
        "${layer}" "${dataobject}" "${OSKEL}")
  if(NOT EXISTS "${required}")
    message(FATAL_ERROR "check_netbeans_module.cmake: missing ${required}")
  endif()
endforeach()

set(problems "")

# --- 1. The grammar is the VS Code one -------------------------------------
file(READ "${grammar}" netbeans_grammar)
file(READ "${vscode_grammar}" vscode_grammar_text)
if(NOT netbeans_grammar STREQUAL vscode_grammar_text)
  list(APPEND problems
    "  the module's oskel.tmLanguage.json is not identical to"
    "  editors/vscode/syntaxes/oskel.tmLanguage.json; copy it again instead of"
    "  editing the copy")
endif()

# --- 2. scopeName and fileTypes --------------------------------------------
if(NOT netbeans_grammar MATCHES "\"scopeName\"[ \t\r\n]*:[ \t\r\n]*\"([^\"]+)\"")
  list(APPEND problems "  the grammar has no scopeName")
  set(scope "")
else()
  set(scope "${CMAKE_MATCH_1}")
endif()
if(NOT netbeans_grammar MATCHES "\"fileTypes\"[ \t\r\n]*:[ \t\r\n]*\\[[^]]*\"oskl\"")
  list(APPEND problems "  the grammar's fileTypes does not list 'oskl'")
endif()

# --- 3. One MIME type everywhere -------------------------------------------
file(READ "${dataobject}" dataobject_java_text)
if(NOT dataobject_java_text MATCHES "MIME_TYPE = \"([^\"]+)\"")
  list(APPEND problems "  OskelDataObject declares no MIME_TYPE constant")
  set(mime "")
else()
  set(mime "${CMAKE_MATCH_1}")
endif()
file(READ "${layer}" layer_text)
if(mime)
  # The extension mapping is the annotation: a hand-written resolver XML under
  # `Services/MIMEResolver` is ignored by the platform ("Ineffective
  # registration ... use @MIMEResolver.Registration", bug #191777).
  if(NOT dataobject_java_text MATCHES "@MIMEResolver\\.ExtensionRegistration")
    list(APPEND problems "  OskelDataObject has no @MIMEResolver.ExtensionRegistration")
  endif()
  if(NOT dataobject_java_text MATCHES "extension = \\{\"oskl\"\\}")
    list(APPEND problems "  the MIME resolver does not map *.oskl to '${mime}'")
  endif()
  string(REPLACE "/" ";" mime_parts "${mime}")
  list(LENGTH mime_parts mime_part_count)
  if(NOT mime_part_count EQUAL 2)
    list(APPEND problems "  '${mime}' is not of the form <type>/<subtype>")
  else()
    list(GET mime_parts 0 mime_type)
    list(GET mime_parts 1 mime_subtype)
    if(NOT layer_text MATCHES "<folder name=\"${mime_type}\">[^!]*<folder name=\"${mime_subtype}\">")
      list(APPEND problems "  layer.xml has no Editors/${mime_type}/${mime_subtype} folder")
    endif()
    # `@GrammarRegistration` publishes the grammar's own scopeName, and the
    # grammar names its scope after the extension it claims.
    if(NOT scope STREQUAL "source.${mime_subtype}" AND NOT scope STREQUAL "source.oskl")
      list(APPEND problems
        "  the grammar's scopeName is '${scope}'; the VS Code extension and the"
        "  module both rely on it being 'source.oskl'")
    endif()
  endif()
endif()

# The two editor features that hang off the MIME type: the fold manager is a
# MIME-registered factory and the kit answers its own toggle-comment action.
# Both are invisible to a static read of the layer, so a missing registration
# only shows up as an editor that does nothing.
set(fold_factory "${module}/src/org/netbeans/modules/oskel/OskelFoldManagerFactory.java")
set(kit "${module}/src/org/netbeans/modules/oskel/OskelEditorKit.java")
if(NOT EXISTS "${fold_factory}")
  list(APPEND problems "  the fold manager factory is missing")
else()
  file(READ "${fold_factory}" fold_factory_text)
  if(NOT fold_factory_text MATCHES "@MimeRegistration\\(mimeType = OskelDataObject\\.MIME_TYPE, service = FoldManagerFactory\\.class\\)")
    list(APPEND problems "  OskelFoldManagerFactory is not registered for the module's MIME type")
  endif()
endif()
if(NOT EXISTS "${kit}")
  list(APPEND problems "  the editor kit is missing")
else()
  file(READ "${kit}" kit_text)
  if(NOT kit_text MATCHES "getCustomActions" OR NOT kit_text MATCHES "OskelToggleCommentAction")
    list(APPEND problems
      "  the editor kit does not answer OskelToggleCommentAction from getCustomActions,"
      "  so Ctrl-/ stays disabled")
  endif()
endif()
file(READ "${module}/nbproject/project.xml" project_text)
if(NOT project_text MATCHES "<code-name-base>org\\.netbeans\\.modules\\.editor\\.fold</code-name-base>")
  list(APPEND problems "  the module does not declare the editor.fold dependency")
endif()

# The language server is the other MIME-registered feature. A provider that is
# not registered in the MIME lookup is never started, and one whose module
# dependency is missing does not compile, so both are checked here rather than
# discovered as an editor that silently offers no completion.
set(server_provider "${module}/src/org/netbeans/modules/oskel/OskelLanguageServerProvider.java")
if(NOT EXISTS "${server_provider}")
  list(APPEND problems "  the language server provider is missing")
else()
  file(READ "${server_provider}" server_provider_text)
  if(NOT server_provider_text MATCHES "@MimeRegistration\\(mimeType = OskelDataObject\\.MIME_TYPE, service = LanguageServerProvider\\.class\\)")
    list(APPEND problems
      "  OskelLanguageServerProvider is not registered for the module's MIME type,"
      "  so the IDE never starts oskel-lsp")
  endif()
  if(NOT project_text MATCHES "<code-name-base>org\\.netbeans\\.modules\\.lsp\\.client</code-name-base>")
    list(APPEND problems "  the module does not declare the lsp.client dependency")
  endif()
  if(NOT project_text MATCHES "<code-name-base>org\\.netbeans\\.modules\\.projectapi</code-name-base>")
    list(APPEND problems "  the module does not declare the projectapi dependency")
  endif()
endif()

# Format Document is the third MIME-registered feature: the reformat task is
# what the IDE's Format action and its "reformat on save" both call, and it is
# reached only through the MIME lookup, so an unregistered task is an action
# that does nothing. Its dependency is separate from the fold manager's because
# the SPI lives in editor.indent.
set(reformat_task "${module}/src/org/netbeans/modules/oskel/OskelReformatTask.java")
if(NOT EXISTS "${reformat_task}")
  list(APPEND problems "  the reformat task is missing")
else()
  file(READ "${reformat_task}" reformat_text)
  if(NOT reformat_text MATCHES "@MimeRegistration\\(mimeType = OskelDataObject\\.MIME_TYPE, service = ReformatTask\\.Factory\\.class\\)")
    list(APPEND problems
      "  OskelReformatTask is not registered as a ReformatTask.Factory for the"
      "  module's MIME type, so Format Document does nothing")
  endif()
  if(NOT reformat_text MATCHES "OskelFormatter\\.format\\(")
    list(APPEND problems "  the reformat task does not run the compiler's formatter")
  endif()
  if(NOT project_text MATCHES "<code-name-base>org\\.netbeans\\.modules\\.editor\\.indent</code-name-base>")
    list(APPEND problems "  the module does not declare the editor.indent dependency")
  endif()
endif()

# The formatter is the compiler's own and the buffer is what it formats: the
# text travels through standard input and output, so there is no temporary file
# to write beside the user's tree and none to leave behind.
set(formatter "${module}/src/org/netbeans/modules/oskel/OskelFormatter.java")
if(NOT EXISTS "${formatter}")
  list(APPEND problems "  the formatter is missing")
else()
  file(READ "${formatter}" formatter_text)
  if(NOT formatter_text MATCHES "\"fmt\", \"-\"")
    list(APPEND problems
      "  OskelFormatter does not ask for `oskel fmt -`, so it would have to"
      "  write the buffer to a file before formatting it")
  endif()
  if(formatter_text MATCHES "createTempFile")
    list(APPEND problems "  OskelFormatter writes a temporary file; the buffer goes through stdin")
  endif()
endif()

# Run File runs the program the way the project is meant to be run: `oskelp run`
# under a manifest, the interpreter for a loose script. The action has to be on
# the loader (the file's node menu) as well as in the editor popup, and the
# output window is what `org.openide.io` provides.
set(run_action "${module}/src/org/netbeans/modules/oskel/OskelRunAction.java")
set(runner "${module}/src/org/netbeans/modules/oskel/OskelRunner.java")
foreach(required "${run_action}" "${runner}")
  if(NOT EXISTS "${required}")
    list(APPEND problems "  Run File is missing ${required}")
  endif()
endforeach()
if(EXISTS "${run_action}" AND EXISTS "${runner}")
  file(READ "${run_action}" run_text)
  file(READ "${runner}" runner_text)
  if(NOT run_text MATCHES "@ActionReference\\(path = \"Loaders/text/x-oskel/Actions\"")
    list(APPEND problems
      "  Run File is not registered on the loader, so the file's node menu has no Run")
  endif()
  if(NOT run_text MATCHES "path = \"Shortcuts\", name = \"S-A-F6\"")
    list(APPEND problems "  Run File is not bound to Shift+Alt+F6")
  endif()
  if(NOT run_text MATCHES "path = \"Menu/RunProject\"")
    list(APPEND problems "  Run File is not in the Run menu")
  endif()
  if(NOT run_text MATCHES "IOProvider\\.getDefault\\(\\)\\.getIO\\(")
    list(APPEND problems "  Run File does not stream its output to an Output window")
  endif()
  if(NOT runner_text MATCHES "\"oskel\\.toml\"")
    list(APPEND problems "  OskelRunner does not look for a project manifest")
  endif()
  if(NOT runner_text MATCHES "PROJECT_TOOL = \"oskelp\"")
    list(APPEND problems
      "  OskelRunner never uses oskelp, so a project's own build and target/"
      "  binary are bypassed")
  endif()
  if(NOT project_text MATCHES "<code-name-base>org\\.openide\\.io</code-name-base>")
    list(APPEND problems "  the module does not declare the org.openide.io dependency")
  endif()
endif()

# --- 4. The code templates compile -----------------------------------------
# A `;` is CMake's list separator and every template has one, so semicolons are
# swapped for a placeholder before any list operation and restored afterwards.
file(READ "${templates}" template_text)


# The context each construct needs to be a whole program; a template not listed
# here is expected to be a complete top-level declaration.
set(context_method "class C {\n%s\n}")
set(context_catch "fn f(): int { return %s; }")
set(context_try "fn f(): int { %s return 0; }")
set(context_defer "fn f(): void { %s }")
set(context_print "fn f(): void { let value = 1; %s }")
set(context_assertEq "fn f(): void { let actual = 1; let expected = 1; %s }")
set(context_lambda "fn f(): void { let g = %s; }")
set(context_switch "fn f(): void { let subject = 0; %s }")
set(context_match "fn f(): void { let subject = 0; %s }")
set(context_import "fn f(): void {}")
set(context_importw "fn f(): void {}")
set(context_importfrom "fn f(): void {}")
set(context_extern "fn f(): void {}")
set(context_native "fn f(): void {}")

file(READ "${snippets}" snippet_text)

string(LENGTH "${template_text}" template_length)
set(position 0)
set(checked 0)
while(position LESS template_length)
  string(SUBSTRING "${template_text}" ${position} -1 remaining)
  string(FIND "${remaining}" "<codetemplate abbreviation=\"" local_start)
  if(local_start LESS 0)
    break()
  endif()
  math(EXPR start "${position} + ${local_start}")
  string(SUBSTRING "${template_text}" ${start} -1 tail)
  string(FIND "${tail}" "</codetemplate>" local_stop)
  if(local_stop LESS 0)
    list(APPEND problems "  a <codetemplate> is not closed")
    break()
  endif()
  math(EXPR length "${local_stop} + 15")
  string(SUBSTRING "${tail}" 0 ${length} block)
  math(EXPR position "${start} + ${length}")

  if(NOT block MATCHES "<codetemplate abbreviation=\"([^\"]+)\"")
    list(APPEND problems "  a <codetemplate> has no abbreviation")
    continue()
  endif()
  set(abbreviation "${CMAKE_MATCH_1}")
  if(NOT block MATCHES "<code>([^<]*)</code>")
    list(APPEND problems "  '${abbreviation}' has no <code> body")
    continue()
  endif()
  set(code "${CMAKE_MATCH_1}")
  string(REPLACE "&lt;" "<" code "${code}")
  string(REPLACE "&gt;" ">" code "${code}")
  string(REPLACE "&quot;" "\"" code "${code}")
  string(REPLACE "&amp;" "&" code "${code}")
  string(REPLACE ";" "@OSKEL_SEMI@" code "${code}")

  # Expand the way the editor does: `${NAME default="x"}` becomes `x`, and
  # `${NAME}` / `${cursor}` become empty.
  while(code MATCHES "\\$\\{[A-Za-z_]+ default=\"([^\"]*)\"\\}")
    string(REGEX REPLACE "\\$\\{[A-Za-z_]+ default=\"([^\"]*)\"\\}" "\\1" code "${code}")
  endwhile()
  string(REGEX REPLACE "\\$\\{[A-Za-z_]+\\}" "" code "${code}")
  string(REPLACE "@OSKEL_SEMI@" ";" code "${code}")

  # `import*` cannot be a CMake variable name.
  string(REPLACE "*" "w" key "${abbreviation}")
  set(wrapper "%s")
  if(DEFINED context_${key})
    set(wrapper "${context_${key}}")
  endif()
  string(REPLACE "%s" "${code}" source "${wrapper}")

  set(scratch "${CMAKE_CURRENT_BINARY_DIR}/netbeans_template_${checked}.oskl")
  file(WRITE "${scratch}" "${source}\n")
  execute_process(
    COMMAND "${OSKEL}" -c "${scratch}"
    RESULT_VARIABLE exit_code
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err)
  file(REMOVE "${scratch}")

  if(NOT exit_code EQUAL 0)
    string(STRIP "${out}${err}" message)
    list(APPEND problems "  '${abbreviation}' expands to code the compiler rejects:\n${message}")
  else()
    math(EXPR checked "${checked} + 1")
  endif()

  # Every template must correspond to a snippet the VS Code extension offers.
  if(NOT snippet_text MATCHES "\"${abbreviation}\"")
    list(APPEND problems
      "  '${abbreviation}' has no matching VS Code snippet; the two editors"
      "  offer different constructs")
  endif()
endwhile()

if(checked LESS 20)
  list(APPEND problems "  only ${checked} code templates were checked; the file moved or its shape changed")
endif()

# --- 4b. Every VS Code snippet has a template -------------------------------
# The loop above proves each template matches a snippet; this direction proves a
# snippet added to the extension is not silently missing from the module.
string(REGEX MATCHALL "\"prefix\"[ \t\r\n]*:[ \t\r\n]*\\[[^]]*\\]" prefix_arrays "${snippet_text}")
foreach(prefix_array IN LISTS prefix_arrays)
  string(REGEX REPLACE "\"prefix\"[ \t\r\n]*:[ \t\r\n]*\\[([^]]*)\\]" "\\1" prefix_list "${prefix_array}")
  string(REPLACE "\"" "" prefix_list "${prefix_list}")
  string(REPLACE "," ";" prefix_list "${prefix_list}")
  foreach(prefix IN LISTS prefix_list)
    string(STRIP "${prefix}" prefix)
    if(prefix AND NOT template_text MATCHES "abbreviation=\"${prefix}\"")
      list(APPEND problems "  the VS Code snippet '${prefix}' has no code template in the module")
    endif()
  endforeach()
endforeach()

# --- 4c. New File -> Oskel -> Oskel File -----------------------------------
# The wizard copies a resource the layer marks `template=true`. A template the
# compiler rejects starts a new file broken, and a layer entry that lost the
# attribute or its display name leaves the category without an entry.
set(file_template "${module}/src/org/netbeans/modules/oskel/resources/oskel.oskl")
set(bundle "${module}/src/org/netbeans/modules/oskel/Bundle.properties")
foreach(required "${file_template}" "${bundle}")
  if(NOT EXISTS "${required}")
    list(APPEND problems "  the New File template is missing ${required}")
  endif()
endforeach()
if(EXISTS "${file_template}" AND EXISTS "${bundle}")
  file(READ "${file_template}" template_source)
  execute_process(
    COMMAND "${OSKEL}" -c "${file_template}"
    RESULT_VARIABLE template_exit
    OUTPUT_VARIABLE template_out
    ERROR_VARIABLE template_err)
  if(NOT template_exit EQUAL 0)
    string(STRIP "${template_out}${template_err}" message)
    list(APPEND problems "  the New File template does not compile:\n${message}")
  elseif(NOT template_source MATCHES "fn main\\(\\): void")
    list(APPEND problems
      "  the New File template is no longer the program it was: the check"
      "  expects a 'fn main(): void' body so a new file starts from something"
      "  that runs")
  endif()

  file(READ "${bundle}" bundle_text)
  if(NOT bundle_text MATCHES "CTL_OskelTemplate=")
    list(APPEND problems "  Bundle.properties has no CTL_OskelTemplate, so the wizard entry has no label")
  endif()
  foreach(fragment
      "folder name=\"Templates\""
      "folder name=\"Oskel\""
      "file name=\"Oskel.oskl\""
      "template\" boolvalue=\"true\""
      "LBL_Oskel_CATEGORY"
      "displayName\" bundlevalue=\"org.netbeans.modules.oskel.Bundle#CTL_OskelTemplate\"")
    if(NOT layer_text MATCHES "${fragment}")
      list(APPEND problems "  the layer has no ${fragment}, so New File cannot offer the template")
    endif()
  endforeach()
endif()

# --- 4d. Check File on the file's node --------------------------------------
# Run File is on the loader and so is Check File: the file's node menu is where
# a user looks for both, and the editor popup alone leaves the project view
# without them.
set(check_action "${module}/src/org/netbeans/modules/oskel/OskelCheckAction.java")
if(NOT EXISTS "${check_action}")
  list(APPEND problems "  Check File is missing ${check_action}")
else()
  file(READ "${check_action}" check_text)
  if(NOT check_text MATCHES "@ActionReference\\(path = \"Loaders/text/x-oskel/Actions\"")
    list(APPEND problems
      "  Check File is not registered on the loader, so the file's node menu"
      "  cannot check it")
  endif()
endif()

# --- 4e. Toggle Block Comment ----------------------------------------------
# The extension declares a block comment as well as a line one; the action has
# to be reachable without a key binding the user would have to invent, so it is
# registered on the Source menu and the editor popup.
set(block_action "${module}/src/org/netbeans/modules/oskel/OskelToggleBlockCommentAction.java")
if(NOT EXISTS "${block_action}")
  list(APPEND problems "  Toggle Block Comment is missing ${block_action}")
else()
  file(READ "${block_action}" block_text)
  if(NOT block_text MATCHES "Menu/Source")
    list(APPEND problems "  Toggle Block Comment is not on the Source menu")
  endif()
  if(NOT block_text MATCHES "Editors/text/x-oskel/Popup")
    list(APPEND problems "  Toggle Block Comment is not in the editor popup")
  endif()
  if(NOT block_text MATCHES "OskelComments.toggleBlock")
    list(APPEND problems "  Toggle Block Comment does not use OskelComments.toggleBlock")
  endif()
endif()

# --- 5. The module's own logic, against the real compiler -------------------
find_program(OSKEL_JAVAC NAMES javac)
find_program(OSKEL_JAVA NAMES java)
if(NOT OSKEL_JAVAC AND DEFINED ENV{JAVA_HOME})
  find_program(OSKEL_JAVAC NAMES javac PATHS "$ENV{JAVA_HOME}/bin" NO_DEFAULT_PATH)
  find_program(OSKEL_JAVA NAMES java PATHS "$ENV{JAVA_HOME}/bin" NO_DEFAULT_PATH)
endif()
if(NOT OSKEL_JAVAC OR NOT OSKEL_JAVA)
  message(STATUS "check_netbeans_module: no javac/java on PATH, the module's unit checks are skipped")
else()
  set(classes "${CMAKE_CURRENT_BINARY_DIR}/netbeans_classes")
  file(REMOVE_RECURSE "${classes}")
  file(MAKE_DIRECTORY "${classes}")
  # Every source that imports no NetBeans API is plain Java, so the test can
  # drive it. Derive the list instead of naming the files: a new plain class
  # that the list forgets fails as "cannot find symbol" in the test, which says
  # nothing about the file that is missing.
  file(GLOB_RECURSE module_sources "${module}/src/org/netbeans/modules/oskel/*.java")
  set(plain_sources "")
  foreach(source IN LISTS module_sources)
    file(READ "${source}" source_text)
    if(NOT source_text MATCHES "import (org[.]netbeans|org[.]openide)[.]")
      list(APPEND plain_sources "${source}")
    endif()
  endforeach()
  list(SORT plain_sources)
  if(plain_sources STREQUAL "")
    list(APPEND problems "  no source without a NetBeans import, the unit test would check nothing")
  endif()
  execute_process(
    COMMAND "${OSKEL_JAVAC}" -encoding UTF-8 -d "${classes}"
            ${plain_sources}
            "${module}/test/OskelSelfTest.java"
    RESULT_VARIABLE javac_exit
    OUTPUT_VARIABLE javac_out
    ERROR_VARIABLE javac_err)
  if(NOT javac_exit EQUAL 0)
    string(STRIP "${javac_out}${javac_err}" message)
    list(APPEND problems "  the module's classes do not compile:\n${message}")
  else()
    execute_process(
      COMMAND "${OSKEL_JAVA}" -cp "${classes}" org.netbeans.modules.oskel.OskelSelfTest "${OSKEL}"
      WORKING_DIRECTORY "${module}"
      RESULT_VARIABLE java_exit
      OUTPUT_VARIABLE java_out
      ERROR_VARIABLE java_err)
    if(NOT java_exit EQUAL 0)
      string(STRIP "${java_out}${java_err}" message)
      list(APPEND problems "  the module's self test failed:\n${message}")
    else()
      message(STATUS "check_netbeans_module: ${java_out}")
    endif()
    file(REMOVE_RECURSE "${classes}")
  endif()
endif()

# --- 6. The options panel is reachable -------------------------------------
# A `@ContainerRegistration` creates the category and nothing else: without a
# `@SubRegistration` whose `location` names it, the category opens on an empty
# panel. That is what shipped -- the options panel was unreachable in a real
# IDE while every check stayed green, because the annotations are only
# processed by the module build.
set(package_info "${module}/src/org/netbeans/modules/oskel/package-info.java")
set(controller "${module}/src/org/netbeans/modules/oskel/OskelOptionsPanelController.java")
foreach(required "${package_info}" "${controller}")
  if(NOT EXISTS "${required}")
    message(FATAL_ERROR "check_netbeans_module.cmake: missing ${required}")
  endif()
endforeach()
file(READ "${package_info}" package_info_text)
file(READ "${controller}" controller_text)
if(NOT package_info_text MATCHES "ContainerRegistration\\([^)]*id[ \t\r\n]*=[ \t\r\n]*\"([^\"]+)\"")
  list(APPEND problems "  package-info.java declares no @ContainerRegistration with an id")
else()
  set(options_id "${CMAKE_MATCH_1}")
  if(NOT controller_text MATCHES "SubRegistration\\([^)]*location[ \t\r\n]*=[ \t\r\n]*\"([^\"]+)\"")
    list(APPEND problems
      "  OskelOptionsPanelController has no @SubRegistration, so the '${options_id}'"
      "  category opens on an empty panel")
  elseif(NOT CMAKE_MATCH_1 STREQUAL options_id)
    list(APPEND problems
      "  OskelOptionsPanelController registers under '${CMAKE_MATCH_1}' but the"
      "  category is '${options_id}'; the panel would be unreachable")
  endif()
endif()

# --- 7. The module compiles, where a NetBeans installation is available -----
# Building a NetBeans module needs the harness, ant and a JDK, so a machine
# without them cannot build any module; the step reports the skip. Set
# NETBEANS_HOME (the directory holding `harness/` and `platform/`) to turn it on,
# which is how CI covers the Java sources that steps 1-5 only read.
set(netbeans_home "")
if(DEFINED NETBEANS_HOME)
  set(netbeans_home "${NETBEANS_HOME}")
elseif(DEFINED ENV{NETBEANS_HOME})
  set(netbeans_home "$ENV{NETBEANS_HOME}")
endif()
find_program(OSKEL_ANT NAMES ant)
set(java_home "")
if(DEFINED ENV{JAVA_HOME})
  set(java_home "$ENV{JAVA_HOME}")
elseif(OSKEL_JAVAC)
  get_filename_component(java_bin "${OSKEL_JAVAC}" DIRECTORY)
  get_filename_component(java_home "${java_bin}" DIRECTORY)
endif()
if(NOT netbeans_home)
  message(STATUS "check_netbeans_module: NETBEANS_HOME is unset, the module build is skipped")
elseif(NOT OSKEL_ANT OR NOT java_home)
  message(STATUS "check_netbeans_module: no ant or no JDK, the module build is skipped")
else()
  # `clean` first: ant packs every class under `build/classes`, so a source
  # deleted from the tree would still reach the jar and the layer would describe
  # an action whose class is gone.
  # `nbm` as well as `netbeans`: the installable package is what a user
  # downloads, and a module can build yet pack a package the IDE refuses.
  execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "JAVA_HOME=${java_home}" "NETBEANS_HOME=${netbeans_home}"
            "${OSKEL_ANT}" -f "${module}/build.xml" clean netbeans nbm
    WORKING_DIRECTORY "${module}"
    RESULT_VARIABLE ant_exit
    OUTPUT_VARIABLE ant_out
    ERROR_VARIABLE ant_err)
  if(NOT ant_exit EQUAL 0)
    string(STRIP "${ant_out}${ant_err}" message)
    list(APPEND problems "  the module does not build:\n${message}")
  else()
    message(STATUS "check_netbeans_module: the module builds against ${netbeans_home}")
    # The annotation alone proves nothing: the provider reaches the IDE only
    # through the layer `mimelookup` generates at build time, so the built jar
    # is what says whether the editor will start the server.
    set(jar "${module}/build/cluster/modules/org-netbeans-modules-oskel.jar")
    set(unpacked "${module}/build/layer-check")
    file(REMOVE_RECURSE "${unpacked}")
    file(MAKE_DIRECTORY "${unpacked}")
    execute_process(
      COMMAND "${CMAKE_COMMAND}" -E tar xf "${jar}" META-INF/generated-layer.xml
      WORKING_DIRECTORY "${unpacked}"
      RESULT_VARIABLE untar_exit
      OUTPUT_QUIET ERROR_QUIET)
    if(NOT EXISTS "${unpacked}/META-INF/generated-layer.xml")
      list(APPEND problems
        "  the built module carries no META-INF/generated-layer.xml"
        "  (${jar}), so no annotation registration reaches the IDE")
    else()
      file(READ "${unpacked}/META-INF/generated-layer.xml" generated_layer)
      if(NOT generated_layer MATCHES "instanceOf\" stringvalue=\"org\\.netbeans\\.modules\\.lsp\\.client\\.spi\\.LanguageServerProvider\"")
        list(APPEND problems
          "  the built module registers no LanguageServerProvider, so the IDE"
          "  never starts oskel-lsp and the editor offers no completion")
      endif()
      if(NOT generated_layer MATCHES "instanceOf\" stringvalue=\"org\\.netbeans\\.modules\\.editor\\.indent\\.spi\\.ReformatTask\\$Factory\"")
        list(APPEND problems
          "  the built module registers no ReformatTask.Factory, so the Format"
          "  action and reformat-on-save never reach the compiler's formatter")
      endif()
      # The New File template travels as a resource plus the static layer the
      # manifest installs; the jar is what the IDE reads, so it is read back
      # here instead of trusting the source tree.
      execute_process(
        COMMAND "${CMAKE_COMMAND}" -E tar xf "${jar}"
                org/netbeans/modules/oskel/resources/layer.xml
                org/netbeans/modules/oskel/resources/oskel.oskl
        WORKING_DIRECTORY "${unpacked}"
        RESULT_VARIABLE template_untar
        OUTPUT_QUIET ERROR_QUIET)
      if(NOT EXISTS "${unpacked}/org/netbeans/modules/oskel/resources/layer.xml"
          OR NOT EXISTS "${unpacked}/org/netbeans/modules/oskel/resources/oskel.oskl")
        list(APPEND problems
          "  the built module carries no New File template or no static layer"
          "  (${jar}), so New File offers no Oskel file")
      else()
        file(READ "${unpacked}/org/netbeans/modules/oskel/resources/layer.xml" jar_layer)
        if(NOT jar_layer MATCHES "file name=\"Oskel\\.oskl\"")
          list(APPEND problems
            "  the layer inside the built module names no Oskel.oskl")
        endif()
        # A project type reaches the IDE through the layer, not through the
        # annotation: without this folder Open Project treats an `oskel.toml`
        # directory as a plain folder and Build/Run never appear.
        if(NOT jar_layer MATCHES "folder name=\"Projects\"")
          list(APPEND problems
            "  the layer inside the built module declares no project type, so an"
            "  oskel.toml directory opens as a plain folder")
        elseif(NOT jar_layer MATCHES "projectType\" stringvalue=\"org\\.netbeans\\.modules\\.oskel\\.OskelProject\"")
          list(APPEND problems
            "  the project type in the layer does not name OskelProject")
        endif()
        # File > New Project only lists the folders under Templates/Project
        # that carry an iterator, so a wizard class nobody registers is dead
        # code and the category stays empty.
        if(NOT jar_layer MATCHES "instantiatingIterator\" methodvalue=\"org\\.netbeans\\.modules\\.oskel\\.OskelProjectWizard\\.iterator\"")
          list(APPEND problems
            "  the layer registers no New Project wizard, so File > New Project"
            "  offers no Oskel Application")
        endif()
      endif()
      # `ProjectFactory` is discovered through `META-INF/services`, the one
      # registry the platform reads for it; a module without the file is never
      # asked whether a directory is a project.
      execute_process(
        COMMAND "${CMAKE_COMMAND}" -E tar xf "${jar}" META-INF/services/org.netbeans.spi.project.ProjectFactory
        WORKING_DIRECTORY "${unpacked}"
        RESULT_VARIABLE factory_untar
        OUTPUT_QUIET ERROR_QUIET)
      if(NOT EXISTS "${unpacked}/META-INF/services/org.netbeans.spi.project.ProjectFactory")
        list(APPEND problems
          "  the built module registers no ProjectFactory, so no directory is"
          "  ever loaded as an Oskel project")
      endif()
    endif()
    file(REMOVE_RECURSE "${unpacked}")
    # The package the release ships. Its `Info/info.xml` is what the installer
    # reads, so a module whose dependencies changed but whose package was never
    # repacked is caught here rather than by a user's failed install.
    set(nbm "${module}/build/org-netbeans-modules-oskel.nbm")
    if(NOT EXISTS "${nbm}")
      list(APPEND problems
        "  `ant nbm` produced no ${nbm}, so there is nothing to install")
    else()
      set(nbm_dir "${module}/build/nbm-check")
      file(REMOVE_RECURSE "${nbm_dir}")
      file(MAKE_DIRECTORY "${nbm_dir}")
      execute_process(
        COMMAND "${CMAKE_COMMAND}" -E tar xf "${nbm}"
        WORKING_DIRECTORY "${nbm_dir}"
        RESULT_VARIABLE nbm_untar
        OUTPUT_QUIET ERROR_QUIET)
      if(NOT EXISTS "${nbm_dir}/Info/info.xml"
          OR NOT EXISTS "${nbm_dir}/netbeans/modules/org-netbeans-modules-oskel.jar")
        list(APPEND problems
          "  the package carries no Info/info.xml or no module jar")
      else()
        file(READ "${nbm_dir}/Info/info.xml" nbm_info)
        if(NOT nbm_info MATCHES "codenamebase=\"org\\.netbeans\\.modules\\.oskel\"")
          list(APPEND problems
            "  the package's info.xml does not name org.netbeans.modules.oskel")
        endif()
        if(NOT nbm_info MATCHES "org\\.netbeans\\.modules\\.lsp\\.client")
          list(APPEND problems
            "  the package does not declare its dependency on the LSP client,"
            "  so the IDE would load it without the API it compiles against")
        endif()
      endif()
      file(REMOVE_RECURSE "${nbm_dir}")
    endif()
  endif()
endif()

# --- 8b. The project answers Rebuild ----------------------------------------
# The IDE enables its Rebuild item only when the ActionProvider names the
# command, so a provider that stops answering it leaves the item greyed out
# with nothing in the log.
file(READ "${module}/src/org/netbeans/modules/oskel/OskelProjectActions.java" actions)
if(NOT actions MATCHES "COMMAND_REBUILD")
  list(APPEND problems
    "  the project actions do not answer Rebuild, so the IDE's Rebuild item"
    "  stays disabled")
endif()

# --- 9. The editor's own features do not need the language server -----------
# Completion, hover, document symbols and go-to-definition come from
# `oskel-lsp` through the IDE's LSP client; every other feature is local. A
# source that imports the client would tie the editor to a server the user may
# not run, so only the provider may name it -- and it must, or this check would
# pass without testing anything.
file(GLOB osl_sources RELATIVE "${module}/src"
     "${module}/src/org/netbeans/modules/oskel/*.java")
set(provider "org/netbeans/modules/oskel/OskelLanguageServerProvider.java")
set(provider_imports FALSE)
foreach(source IN LISTS osl_sources)
  file(READ "${module}/src/${source}" text)
  if(text MATCHES "org\\.netbeans\\.modules\\.lsp")
    if(source STREQUAL provider)
      set(provider_imports TRUE)
    else()
      list(APPEND problems
        "  ${source} imports the LSP client; the editor's own features must not"
        "  depend on the language server")
    endif()
  endif()
endforeach()
if(NOT provider_imports)
  list(APPEND problems
    "  ${provider} imports no LSP client, so the server features are dead code"
    "  and this check proves nothing")
endif()

if(problems)
  string(REPLACE ";" "\n" problems "${problems}")
  message(FATAL_ERROR "the NetBeans module is out of step:\n${problems}")
endif()

message(STATUS "NetBeans module: ${checked} code templates compile, MIME '${mime}', scope '${scope}'")
