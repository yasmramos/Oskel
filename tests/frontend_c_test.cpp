// The C ABI is the seam between the C++ front end and the Oskel tooling that
// will replace the C++ language server. These tests pin the JSON shape and the
// ownership rule before a second caller exists: a tool reads `ok`, the
// diagnostics and the formatted text, and releases every result with
// `oskel_frontend_result_free`.

#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <filesystem>
#include <fstream>
#include <string>

#include "oskel_frontend_c.h"
#include "version.h"

namespace {

// A path reaches the JSON through `jsonEscape`, so on Windows `C:\dir\file`
// arrives as `C:\\dir\\file` and a raw comparison never matches.
std::string jsonPath(const std::string& path) {
  std::string out;
  out.reserve(path.size() + 8);
  for (char c : path) {
    if (c == '\\' || c == '"') out += '\\';
    out += c;
  }
  return out;
}

std::string callCheck(const std::string& source, const std::string& name = "test.oskl") {
  oskel_frontend_result* result = oskel_frontend_check(source.c_str(), name.c_str(), "oskel");
  assert(result != nullptr);
  const char* json = oskel_frontend_result_json(result);
  assert(json != nullptr);
  std::string text(json);
  oskel_frontend_result_free(result);
  return text;
}

std::string callFormat(const std::string& source) {
  oskel_frontend_result* result = oskel_frontend_format(source.c_str());
  assert(result != nullptr);
  const char* json = oskel_frontend_result_json(result);
  assert(json != nullptr);
  std::string text(json);
  oskel_frontend_result_free(result);
  return text;
}

bool contains(const std::string& text, const std::string& needle) {
  return text.find(needle) != std::string::npos;
}

std::string resultText(oskel_frontend_result* result) {
  assert(result != nullptr);
  const char* json = oskel_frontend_result_json(result);
  assert(json != nullptr);
  std::string text(json);
  oskel_frontend_result_free(result);
  return text;
}

const std::string kNavigationSource =
    "fn helper(value: int): int {\n"
    "  return value;\n"
    "}\n"
    "\n"
    "fn main(): void {\n"
    "  let total: int = 0;\n"
    "  print(helper(total));\n"
    "}\n";

void testAbiVersion() { assert(oskel_frontend_abi_version() == OSKEL_FRONTEND_C_ABI_VERSION); }

void testCleanCheck() {
  const std::string json = callCheck("fn main(): void {\n  let x: int = 1;\n}\n");
  assert(contains(json, "\"ok\":true"));
  assert(contains(json, "\"diagnostics\":[]"));
}

void testCheckReportsAnError() {
  const std::string json = callCheck("fn main(): void {\n  let x: int = ;\n}\n");
  assert(contains(json, "\"ok\":false"));
  assert(contains(json, "\"severity\":1"));
  assert(contains(json, "\"line\":2"));
}

void testCheckReportsAWarning() {
  const std::string json = callCheck("@MustUse fn f(): int { return 1; }\nf();\n");
  assert(contains(json, "\"ok\":true"));
  assert(contains(json, "\"severity\":2"));
  assert(contains(json, "f"));
}

void testCheckResolvesTheStandardLibrary() {
  const std::string json = callCheck(
      "import std.math;\n"
      "fn main(): void {\n"
      "  print(std.math.PI);\n"
      "}\n");
  assert(contains(json, "\"ok\":true"));
}

void testFormatReturnsCanonicalText() {
  const std::string json = callFormat("fn  main( ) : void {print( 1 );}");
  assert(contains(json, "\"ok\":true"));
  assert(contains(json, "fn main(): void"));
  assert(contains(json, "print(1);"));
}

void testFormatEscapesJson() {
  const std::string json = callFormat("fn main(): void { print(\"a\\\"b\"); }");
  assert(contains(json, "a\\\\\\\"b"));
}

void testVersion() { assert(std::string(oskel_frontend_version()) == OSKEL_VERSION); }

void testCompletion() {
  const std::string json =
      resultText(oskel_frontend_complete(kNavigationSource.c_str(), "test.oskl", 6, 15));
  assert(contains(json, "\"items\":["));
  assert(contains(json, "\"label\":\"total\""));
}

void testSignatureHelp() {
  const std::string json =
      resultText(oskel_frontend_signature_help(kNavigationSource.c_str(), "test.oskl", 6, 15));
  assert(contains(json, "\"signatures\":["));
  assert(contains(json, "fn helper(value: int): int"));
  assert(contains(json, "\"label\":\"value: int\""));
  assert(contains(json, "\"activeParameter\":0"));
  const std::string declaration =
      resultText(oskel_frontend_signature_help(kNavigationSource.c_str(), "test.oskl", 0, 10));
  assert(contains(declaration, "\"signatures\":[]"));
}

void testHover() {
  const std::string json =
      resultText(oskel_frontend_hover(kNavigationSource.c_str(), "test.oskl", 6, 9));
  assert(contains(json, "\"found\":true"));
  assert(contains(json, "fn helper(value: int): int"));
}

void testDefinition() {
  const std::string json =
      resultText(oskel_frontend_definition(kNavigationSource.c_str(), "test.oskl", 6, 9));
  assert(contains(json, "\"valid\":true"));
  assert(contains(json, "\"line\":0"));
}

void testPrepareRename() {
  const std::string json =
      resultText(oskel_frontend_prepare_rename(kNavigationSource.c_str(), "test.oskl", 6, 9));
  assert(contains(json, "\"valid\":true"));
  assert(contains(json, "\"placeholder\":\"helper\""));
}

void testRename() {
  const std::string json =
      resultText(oskel_frontend_rename(kNavigationSource.c_str(), "test.oskl", 6, 9, "assist"));
  assert(contains(json, "\"valid\":true"));
  assert(contains(json, "\"locations\":["));
  assert(contains(json, "\"line\":0"));
  assert(contains(json, "\"line\":6"));
}

void testRenameRefusal() {
  const std::string json =
      resultText(oskel_frontend_rename(kNavigationSource.c_str(), "test.oskl", 6, 9, "print"));
  assert(contains(json, "\"valid\":false"));
  assert(contains(json, "\"error\":"));
}

void testFormatReportsALexError() {
  const std::string json = callFormat("let s = \"unterminated");
  assert(contains(json, "\"ok\":false"));
  assert(contains(json, "\"message\":"));
}

void testProjectNavigation() {
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() / "oskel-frontend-c-project";
  std::filesystem::remove_all(root);
  std::filesystem::create_directories(root);
  {
    std::ofstream helper(root / "helper.oskl", std::ios::binary);
    helper << "fn greet(name: string): string {\n"
              "  return name;\n"
              "}\n";
  }
  const std::filesystem::path main = root / "main.oskl";
  const std::string source =
      "import helper;\n"
      "\n"
      "fn main(): void {\n"
      "  print(helper.greet(\"world\"));\n"
      "}\n";
  const std::string name = main.string();
  const std::string helperFile = jsonPath((root / "helper.oskl").string());
  const std::string escapedName = jsonPath(name);

  const std::string definition = resultText(
      oskel_frontend_definition_project(source.c_str(), name.c_str(), "oskel-lsp", 3, 16));
  assert(contains(definition, "\"valid\":true"));
  assert(contains(definition, helperFile));
  assert(contains(definition, "\"line\":0"));

  const std::string references = resultText(
      oskel_frontend_references_project(source.c_str(), name.c_str(), "oskel-lsp", 3, 16, 1));
  assert(contains(references, "\"valid\":true"));
  assert(contains(references, helperFile));
  assert(contains(references, escapedName));
  assert(contains(references, "\"locations\":"));

  const std::string withoutDeclaration = resultText(
      oskel_frontend_references_project(source.c_str(), name.c_str(), "oskel-lsp", 3, 16, 0));
  assert(contains(withoutDeclaration, "\"valid\":true"));
  assert(contains(withoutDeclaration, escapedName));

  const std::string hover =
      resultText(oskel_frontend_hover_project(source.c_str(), name.c_str(), "oskel-lsp", 3, 16));
  assert(contains(hover, "\"found\":true"));
  assert(contains(hover, "fn greet(name: string): string"));

  const std::string prepared = resultText(
      oskel_frontend_prepare_rename_project(source.c_str(), name.c_str(), "oskel-lsp", 3, 16));
  assert(contains(prepared, "\"placeholder\":\"greet\""));

  const std::string rename = resultText(
      oskel_frontend_rename_project(source.c_str(), name.c_str(), "oskel-lsp", 3, 16, "welcome"));
  assert(contains(rename, "\"valid\":true"));
  assert(contains(rename, helperFile));
  assert(contains(rename, escapedName));

  const std::string outline =
      "struct Point {\n"
      "  x: int;\n"
      "  y: int;\n"
      "}\n"
      "\n"
      "fn helper(value: int): int {\n"
      "  return value;\n"
      "}\n"
      "fn _hidden(): void {}\n";
  const std::string symbols =
      resultText(oskel_frontend_document_symbols(outline.c_str(), name.c_str()));
  assert(contains(symbols, "\"name\":\"Point\""));
  assert(contains(symbols, "\"kind\":23"));
  assert(contains(symbols, "\"name\":\"x\""));
  assert(contains(symbols, "\"name\":\"helper\""));
  assert(contains(symbols, "\"name\":\"_hidden\""));
  assert(contains(symbols, "\"selectionRange\":"));

  const std::string highlighted =
      "fn helper(value: int): int {\n"
      "  return value;\n"
      "}\n"
      "\n"
      "fn main(): void {\n"
      "  let total: int = helper(1);\n"
      "  print(helper(total));\n"
      "}\n";
  const std::string highlights =
      resultText(oskel_frontend_document_highlights(highlighted.c_str(), name.c_str(), 5, 20));
  assert(contains(highlights, "\"highlights\":"));
  assert(contains(highlights, "\"kind\":3"));
  assert(contains(highlights, "\"kind\":2"));

  const std::string foldable =
      "import std.math;\n"
      "import std.io;\n"
      "\n"
      "struct Point {\n"
      "  x: int;\n"
      "  y: int;\n"
      "}\n";
  const std::string folding =
      resultText(oskel_frontend_folding_ranges(foldable.c_str(), name.c_str()));
  assert(contains(folding, "\"startLine\":0,\"endLine\":1,\"kind\":\"imports\""));
  assert(contains(folding, "\"startLine\":3,\"endLine\":5,\"kind\":\"region\""));

  std::filesystem::remove_all(root);
}

void testProjectConfiguration() {
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() / "oskel-frontend-c-config";
  std::filesystem::remove_all(root);
  const std::filesystem::path modules = root / "modules";
  std::filesystem::create_directories(modules);
  {
    std::ofstream helper(modules / "helper.oskl", std::ios::binary);
    helper << "fn configured(): int {\n"
              "  return 1;\n"
              "}\n";
  }
  const std::filesystem::path main = root / "main.oskl";
  const std::string source =
      "import helper;\n"
      "\n"
      "fn main(): void {\n"
      "  print(helper.configured());\n"
      "}\n";
  const std::string name = main.string();
  const std::string helperFile = jsonPath((modules / "helper.oskl").string());

  oskel_frontend_set_project_config(nullptr, nullptr);
  const std::string before = resultText(
      oskel_frontend_definition_project(source.c_str(), name.c_str(), "oskel-lsp", 3, 16));
  assert(contains(before, "\"valid\":false"));

  oskel_frontend_set_project_config(modules.string().c_str(), nullptr);
  const std::string configured = resultText(
      oskel_frontend_definition_project(source.c_str(), name.c_str(), "oskel-lsp", 3, 16));
  assert(contains(configured, "\"valid\":true"));
  assert(contains(configured, helperFile));

  oskel_frontend_set_project_config("", "");
  const std::string cleared = resultText(
      oskel_frontend_definition_project(source.c_str(), name.c_str(), "oskel-lsp", 3, 16));
  assert(contains(cleared, "\"valid\":false"));

  const std::filesystem::path symbols = root / "symbols";
  std::filesystem::create_directories(symbols);
  {
    std::ofstream alpha(symbols / "alpha.oskl", std::ios::binary);
    alpha << "fn alphaTarget(): int {\n"
             "  return 1;\n"
             "}\n";
  }
  const std::string workspace =
      resultText(oskel_frontend_workspace_symbols(root.string().c_str(), "alphatarget"));
  assert(contains(workspace, "\"name\":\"alphaTarget\""));
  assert(contains(workspace, "\"kind\":12"));
  assert(contains(workspace, jsonPath((symbols / "alpha.oskl").string())));

  std::filesystem::remove_all(root);
}

void testNullHandle() {
  assert(oskel_frontend_result_json(nullptr) == nullptr);
  oskel_frontend_result_free(nullptr);
}

}  // namespace

int main() {
  testAbiVersion();
  testVersion();
  testCleanCheck();
  testCheckReportsAnError();
  testCheckReportsAWarning();
  testCheckResolvesTheStandardLibrary();
  testCompletion();
  testSignatureHelp();
  testHover();
  testDefinition();
  testPrepareRename();
  testRename();
  testRenameRefusal();
  testProjectNavigation();
  testProjectConfiguration();
  testFormatReturnsCanonicalText();
  testFormatEscapesJson();
  testFormatReportsALexError();
  testNullHandle();
  return 0;
}
