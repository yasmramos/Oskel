// The annotations model: `oskel --annotations-json` serializes every
// `@interface` declaration with its fields' defaults resolved and every use
// with the declaration it targets and each argument's folded value. The model
// is compile-time metadata; nothing here compiles a program, because the
// bytecode must not change.

#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <string>

#include "frontend/docs.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"

namespace {

std::string model(const std::string& source) {
  Parser parser(lex(source), "annotations_test.oskl");
  const StmtPtr program = parser.parseProgram();
  assert(program);
  return annotationsJson("annotations_test.oskl", *program, parser);
}

bool has(const std::string& json, const std::string& needle) {
  return json.find(needle) != std::string::npos;
}

// The declarations a module owns, read by a real parser so the fixture's
// provider has the same shape an imported file would.
std::unordered_map<std::string, AnnotationDeclStmt> parseProvider(const std::string& source) {
  Parser provider(lex(source), "provider.oskl");
  const StmtPtr program = provider.parseProgram();
  std::unordered_map<std::string, AnnotationDeclStmt> decls;
  const auto* block = std::get_if<BlockStmt>(&program->node);
  assert(block != nullptr);
  for (const StmtPtr& child : block->stmts) {
    if (!child) continue;
    if (const auto* decl = std::get_if<AnnotationDeclStmt>(&child->node)) decls[decl->name] = *decl;
  }
  return decls;
}

// The model of a module that imports annotation providers. `providers` maps a
// module path to its source, which is what the CLI's resolver-backed scanner
// answers with.
std::string modelImporting(const std::string& source,
                           const std::unordered_map<std::string, std::string>& providers,
                           const char* expectError = nullptr) {
  Parser parser(lex(source), "annotations_test.oskl");
  parser.setAnnotationScanner([providers](const std::string& path) {
    auto found = providers.find(path);
    if (found == providers.end()) return std::unordered_map<std::string, AnnotationDeclStmt>{};
    return parseProvider(found->second);
  });
  try {
    const StmtPtr program = parser.parseProgram();
    assert(program);
    assert(expectError == nullptr);
    return annotationsJson("annotations_test.oskl", *program, parser);
  } catch (const CompileError& error) {
    assert(expectError != nullptr);
    assert(error.message.find(expectError) != std::string::npos);
    return {};
  }
}

void testDeclarationsCarryResolvedDefaults() {
  const std::string json = model(
      "/// Routing.\n"
      "@interface Route {\n"
      "  /// The path.\n"
      "  path: string = \"/\";\n"
      "  level: int = 1 + 1;\n"
      "  weight: double = 0.5;\n"
      "  enabled: bool = true;\n"
      "  note: string? = nil;\n"
      "}\n"
      "@interface Tag {}\n"
      "fn f(): void {}\n");
  assert(has(json, "\"name\": \"Route\",\"doc\": \"Routing.\""));
  assert(has(json,
             "\"name\": \"path\",\"type\": \"string\",\"default\": {\"type\": \"string\","
             "\"value\": \"/\"}"));
  // A default is the folded value, not the expression text.
  assert(has(json,
             "\"name\": \"level\",\"type\": \"int\",\"default\": {\"type\": \"int\","
             "\"value\": 2}"));
  assert(has(json, "\"type\": \"double\",\"value\": 0.5"));
  assert(has(json, "\"type\": \"bool\",\"value\": true"));
  assert(has(json, "\"type\": \"nil\",\"value\": null"));
  assert(has(json, "\"name\": \"Tag\",\"doc\": \"\",\"fields\": []"));
  assert(has(json, "\"doc\": \"The path.\""));
}

void testRequiredFieldHasNoDefault() {
  const std::string json = model(
      "@interface Located {\n"
      "  path: string;\n"
      "}\n"
      "@Located(path = \"/health\")\n"
      "fn health(): void {}\n");
  assert(has(json, "\"name\": \"path\",\"type\": \"string\",\"default\": null"));
  assert(has(json, "\"name\": \"path\",\"type\": \"string\",\"value\": \"/health\""));
}

void testUsesNameTheirTarget() {
  const std::string json = model(
      "@interface Tag {}\n"
      "@Tag\n"
      "fn handler(): void {}\n"
      "@Tag\n"
      "struct User { name: string; }\n"
      "@Tag\n"
      "class Service { name: string; }\n"
      "@Tag\n"
      "enum Status { OK }\n"
      "@Tag\n"
      "native fn c_call(x: int): int;\n"
      "@Tag\n"
      "async fn orders(): int { return 1; }\n"
      "@Tag\n"
      "@Deprecated(forRemoval = true)\n"
      "fn retiring(): void {}\n");
  assert(has(json, "\"target\": {\"kind\": \"function\",\"name\": \"handler\",\"modifiers\": []"));
  assert(has(json, "\"target\": {\"kind\": \"struct\",\"name\": \"User\""));
  assert(has(json, "\"target\": {\"kind\": \"class\",\"name\": \"Service\""));
  assert(has(json, "\"target\": {\"kind\": \"enum\",\"name\": \"Status\""));
  // A `native fn` and an `async fn` are functions with a modifier, exactly as
  // in the documentation model.
  assert(has(json, "\"kind\": \"function\",\"name\": \"c_call\",\"modifiers\": [\"native\"]"));
  assert(has(json, "\"kind\": \"function\",\"name\": \"orders\",\"modifiers\": [\"async\"]"));
  // A `forRemoval` deprecation is reported as a second modifier, so a tool can
  // tell it from a plain deprecation.
  assert(has(json, "\"name\": \"retiring\""));
  assert(has(json, "\"modifiers\": [\"deprecated\",\"deprecatedForRemoval\"]"));
  // A class expands into hidden builders plus its constructor; the builders are
  // not declarations a user wrote.
  assert(!has(json, "$class$"));
}

void testArgumentsAreFoldedAndPositioned() {
  const std::string json = model(
      "@interface Route {\n"
      "  path: string = \"/\";\n"
      "  level: int = 1;\n"
      "}\n"
      "@Route(path = \"/users\" + \"/x\", level = 2 * 3)\n"
      "fn handler(): void {}\n");
  assert(has(json, "\"name\": \"path\",\"type\": \"string\",\"value\": \"/users/x\""));
  assert(has(json, "\"name\": \"level\",\"type\": \"int\",\"value\": 6"));
  // An argument carries the position of its field name, so a processor can
  // point at the value in the source.
  assert(has(json, "\"line\": 5,\"col\": 8"));
  assert(has(json, "\"line\": 5,\"col\": 32"));
}

void testAnOmittedFieldIsNotAnArgument() {
  const std::string json = model(
      "@interface Route {\n"
      "  path: string = \"/\";\n"
      "  level: int = 1;\n"
      "}\n"
      "@Route(level = 2)\n"
      "fn handler(): void {}\n");
  assert(has(json, "\"arguments\": [{\"name\": \"level\",\"type\": \"int\",\"value\": 2"));
  assert(json.find("\"value\": \"/\"}") != std::string::npos);  // the declaration's default
  assert(json.find("\"name\": \"path\",\"type\": \"string\",\"value\"") == std::string::npos);
}

void testEnumMemberIsItsInteger() {
  const std::string json = model(
      "enum Color { RED, GREEN }\n"
      "@interface ColorTag { color: Color = Color.RED; }\n"
      "@ColorTag(color = Color.GREEN)\n"
      "fn painted(): Color { return Color.GREEN; }\n");
  // An enum member folds to its integer; the field's declared type keeps the
  // enum identity.
  assert(has(json,
             "\"name\": \"color\",\"type\": \"Color\",\"default\": {\"type\": \"int\","
             "\"value\": 0}"));
  assert(has(json, "\"name\": \"color\",\"type\": \"int\",\"value\": 1"));
}

void testProgramWithoutAnnotationsHasAnEmptyModel() {
  const std::string json = model("fn f(): void {}\n");
  assert(has(json, "\"formatVersion\": 1"));
  assert(has(json, "\"annotations\": []"));
  assert(has(json, "\"uses\": []"));
}

void testValuesAreEscaped() {
  const std::string json =
      model("@interface X { s: string = \"a\\\"b\\\\c\"; }\n@X\nfn f(): void {}\n");
  assert(has(json, "\"value\": \"a\\\"b\\\\c\""));
}

void testUsesComeInSourceOrder() {
  const std::string json = model(
      "@interface Tag {}\n"
      "@Tag\n"
      "fn second(): void {}\n"
      "@Tag\n"
      "fn third(): void {}\n"
      "fn first(): void {}\n");
  const std::size_t second = json.find("\"name\": \"second\"");
  const std::size_t third = json.find("\"name\": \"third\"");
  assert(second != std::string::npos && third != std::string::npos && second < third);
  assert(json.find("\"name\": \"first\"") == std::string::npos);
}

void testWildcardImportResolvesAnImportedAnnotation() {
  const std::string provider =
      "@interface Route {\n"
      "  path: string;\n"
      "  level: int = 1;\n"
      "}\n";
  // `level` is omitted: the use is validated against the provider's defaults.
  const std::string json = modelImporting(
      "import lib.*;\n"
      "@Route(path = \"/x\")\n"
      "fn handler(): void {}\n",
      {{"lib", provider}});
  assert(has(json, "\"annotation\": \"Route\",\"module\": \"lib\""));
  assert(has(json, "\"name\": \"path\",\"type\": \"string\",\"value\": \"/x\""));
  // The declaration belongs to the provider, not to this module.
  assert(has(json, "\"annotations\": []"));
}

void testQualifiedImportBindsTheAnnotationUnderTheAlias() {
  const std::string provider = "@interface Route { path: string; }\n";
  const std::string json = modelImporting(
      "import lib as routes;\n"
      "@routes.Route(path = \"/y\")\n"
      "fn handler(): void {}\n",
      {{"lib", provider}});
  assert(has(json, "\"annotation\": \"routes.Route\",\"module\": \"lib\""));
}

void testSelectiveImportBindsOnlyTheNamedAnnotation() {
  const std::string provider =
      "@interface Route { path: string; }\n"
      "@interface Tag {}\n";
  const std::string json = modelImporting(
      "import { Route } from lib;\n"
      "@Route(path = \"/z\")\n"
      "fn handler(): void {}\n",
      {{"lib", provider}});
  assert(has(json, "\"annotation\": \"Route\",\"module\": \"lib\""));
  // `Tag` was not selected, so it is not an attribute here.
  modelImporting(
      "import { Route } from lib;\n"
      "@Tag\n"
      "fn handler(): void {}\n",
      {{"lib", provider}}, "unknown attribute '@Tag'");
}

void testAmbiguousImportIsReported() {
  modelImporting(
      "import a.*;\n"
      "import b.*;\n"
      "@Tag\n"
      "fn handler(): void {}\n",
      {{"a", "@interface Tag {}\n"}, {"b", "@interface Tag {}\n"}}, "ambiguous annotation '@Tag'");
}

void testLocalAnnotationOwnsItsPlainName() {
  const std::string json = modelImporting(
      "import lib.*;\n"
      "@interface Route { path: string = \"/local\"; }\n"
      "@Route\n"
      "fn handler(): void {}\n",
      {{"lib", "@interface Route { path: string; }\n"}});
  // A local declaration wins over the imported binding of the same name.
  assert(has(json, "\"annotation\": \"Route\",\"module\": \"\""));
  assert(has(json, "\"name\": \"Route\",\"doc\": \"\""));
}

void testTwoSpellingsOfOneImportedAnnotationAreRejected() {
  const std::string provider = "@interface Route { path: string; }\n";
  modelImporting(
      "import lib.*;\n"
      "import lib as routes;\n"
      "@Route(path = \"/a\")\n"
      "@routes.Route(path = \"/b\")\n"
      "fn handler(): void {}\n",
      {{"lib", provider}}, "annotation '@Route' is applied twice");
}

}  // namespace

int main() {
  testDeclarationsCarryResolvedDefaults();
  testRequiredFieldHasNoDefault();
  testUsesNameTheirTarget();
  testArgumentsAreFoldedAndPositioned();
  testAnOmittedFieldIsNotAnArgument();
  testEnumMemberIsItsInteger();
  testProgramWithoutAnnotationsHasAnEmptyModel();
  testValuesAreEscaped();
  testUsesComeInSourceOrder();
  testWildcardImportResolvesAnImportedAnnotation();
  testQualifiedImportBindsTheAnnotationUnderTheAlias();
  testSelectiveImportBindsOnlyTheNamedAnnotation();
  testAmbiguousImportIsReported();
  testLocalAnnotationOwnsItsPlainName();
  testTwoSpellingsOfOneImportedAnnotationAreRejected();
  return 0;
}
