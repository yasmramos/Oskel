// Documentation comments: the lexer collects `/** ... */` and `///` trivia,
// the parser attaches it to the declaration that follows, and `docsJson`
// renders the model `oskeldoc` consumes. The text is compile-time metadata:
// no test here compiles a program, because the bytecode must not change.

#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <string>

#include "frontend/docs.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"

namespace {

std::string firstDoc(const std::string& source) {
  const auto tokens = lex(source);
  return tokens.front().doc;
}

void testLineDocJoinsAdjacentLines() {
  assert(firstDoc("/// One.\n/// Two.\nfn f() {}\n") == "One.\nTwo.");
  assert(firstDoc("///   indented\nfn f() {}\n") == "  indented");
}

void testLineDocStopsAtABlankLine() {
  // A blank source line breaks the group: only the last block documents `f`.
  assert(firstDoc("/// One.\n\n/// Two.\nfn f() {}\n") == "Two.");
}

void testBlockDocStripsTheGutter() {
  assert(firstDoc("/**\n * One.\n *\n * Two.\n */\nfn f() {}\n") == "One.\n\nTwo.");
  assert(firstDoc("/** One line. */\nfn f() {}\n") == "One line.");
  // The indentation after the gutter is content, so a code sample survives.
  assert(firstDoc("/**\n *     let x = 1;\n */\nfn f() {}\n") == "    let x = 1;");
}

void testOnlyTheLastCommentDocuments() {
  // The leading doc is the module doc, so an ordinary comment before the first
  // token does not clear it.
  assert(firstDoc("/** Doc. */\n// note\nfn f() {}\n") == "Doc.");
  assert(firstDoc("/** Doc. */\nfn f() {}\n") == "Doc.");
  assert(firstDoc("/** Doc. */\n\nfn f() {}\n") == "Doc.");
}

void testLaterDocIsClearedByAnOrdinaryComment() {
  const std::string source = "fn a() {}\n/** Doc. */\n// note\nfn f() {}\n";
  Parser parser(lex(source), "docs_test.oskl");
  const StmtPtr program = parser.parseProgram();
  const auto* block = std::get_if<BlockStmt>(&program->node);
  assert(block != nullptr);
  bool sawF = false;
  for (const StmtPtr& child : block->stmts) {
    if (!child) continue;
    if (const auto* fn = std::get_if<FnDeclStmt>(&child->node)) {
      if (fn->name == "f") {
        sawF = true;
        assert(fn->doc.text.empty());
      }
    }
  }
  assert(sawF);
}

void testEmptyAndFourSlashAreOrdinaryComments() {
  assert(firstDoc("/**/\nfn f() {}\n").empty());
  assert(firstDoc("//// not a doc\nfn f() {}\n").empty());
  assert(firstDoc("/* not a doc */\nfn f() {}\n").empty());
}

void testTrailingCommentIsNotADoc() {
  assert(firstDoc("let x = 1; /// note\nfn f() {}\n").empty());
}

void testDocsAttachToDeclarations() {
  const std::string source =
      "/// Module doc.\n"
      "\n"
      "import std.math;\n"
      "\n"
      "/** A point. */\n"
      "class Point {\n"
      "  /// The x.\n"
      "  x: int;\n"
      "  /// Builds it.\n"
      "  fn init(x: int) { self.x = x; }\n"
      "  /** Scales it.\n"
      "   * @param k the factor\n"
      "   */\n"
      "  fn scale(k: int): int { return self.x * k; }\n"
      "}\n"
      "\n"
      "/// Adds.\n"
      "fn add(a: int, b: int): int { return a + b; }\n"
      "\n"
      "/// A pair.\n"
      "struct Pair {\n"
      "  /// First.\n"
      "  first: int;\n"
      "  second: int;\n"
      "}\n"
      "\n"
      "/// Colors.\n"
      "enum Color {\n"
      "  /// Red.\n"
      "  RED,\n"
      "  GREEN,\n"
      "}\n"
      "\n"
      "/// A shape.\n"
      "interface Shape {\n"
      "  /// Area.\n"
      "  fn area(): double;\n"
      "}\n";
  Parser parser(lex(source), "docs_test.oskl");
  const StmtPtr program = parser.parseProgram();
  assert(program);
  const auto* block = std::get_if<BlockStmt>(&program->node);
  assert(block != nullptr);

  bool sawClass = false;
  bool sawAdd = false;
  bool sawPair = false;
  bool sawColor = false;
  bool sawImport = false;
  for (const StmtPtr& child : block->stmts) {
    if (!child) continue;
    if (const auto* import = std::get_if<ImportStmt>(&child->node)) {
      sawImport = true;
      // The leading doc documents the module, so it is not also the import's.
      assert(import->doc.text.empty());
    } else if (const auto* fn = std::get_if<FnDeclStmt>(&child->node)) {
      if (fn->isClassConstructor && fn->classInfo) {
        sawClass = true;
        assert(fn->classInfo->doc.text == "A point.");
        assert(fn->classInfo->fields.size() == 1);
        assert(fn->classInfo->fields[0].doc.text == "The x.");
        bool sawInit = false;
        bool sawScale = false;
        for (const ClassMethodInfo& method : fn->classInfo->methods) {
          if (method.name == "init") {
            sawInit = true;
            assert(method.doc.text == "Builds it.");
          }
          if (method.name == "scale") {
            sawScale = true;
            assert(method.doc.text == "Scales it.\n@param k the factor");
          }
        }
        assert(sawInit && sawScale);
      } else if (fn->name == "add") {
        sawAdd = true;
        assert(fn->doc.text == "Adds.");
      }
    } else if (const auto* decl = std::get_if<StructDeclStmt>(&child->node)) {
      sawPair = true;
      assert(decl->doc.text == "A pair.");
      assert(decl->fields[0].doc.text == "First.");
      assert(decl->fields[1].doc.empty());
    } else if (const auto* decl = std::get_if<EnumDeclStmt>(&child->node)) {
      sawColor = true;
      assert(decl->doc.text == "Colors.");
      assert(decl->members[0].doc.text == "Red.");
      assert(decl->members[1].doc.empty());
    }
  }
  assert(sawClass && sawAdd && sawPair && sawColor && sawImport);
  assert(parser.moduleDoc().text == "Module doc.");

  const auto interfaces = parser.declaredInterfaces();
  assert(interfaces.count("Shape") == 1);
  assert(interfaces.at("Shape").doc.text == "A shape.");
  assert(interfaces.at("Shape").methods.at("area").doc.text == "Area.");
}

void testDocsJsonCarriesTheModel() {
  const std::string source =
      "/// Module doc.\n"
      "import std.math;\n"
      "/** A point. */\n"
      "class Point {\n"
      "  /// The x.\n"
      "  x: int;\n"
      "}\n"
      "/// Adds.\n"
      "fn add(a: int): int { return a; }\n";
  Parser parser(lex(source), "docs_test.oskl");
  const StmtPtr program = parser.parseProgram();
  const std::string json =
      docsJson("docs_test.oskl", *program, parser.declaredInterfaces(), parser.moduleDoc());
  assert(json.find("\"formatVersion\": 1") != std::string::npos);
  assert(json.find("\"moduleDoc\": \"Module doc.\"") != std::string::npos);
  assert(json.find("\"kind\": \"class\"") != std::string::npos);
  assert(json.find("\"kind\": \"function\"") != std::string::npos);
  assert(json.find("\"name\": \"Point\"") != std::string::npos);
  assert(json.find("\"doc\": \"The x.\"") != std::string::npos);
  assert(json.find("\"name\": \"add\"") != std::string::npos);
  assert(json.find("\"doc\": \"Adds.\"") != std::string::npos);
  // The hidden class builders are not declarations the user wrote.
  assert(json.find("$class$") == std::string::npos);
}

void testDocsJsonReportsForRemoval() {
  // `@Deprecated(forRemoval = true)` is the `deprecated` modifier plus a second
  // one, so a documentation tool can tell it from a plain deprecation.
  const std::string source =
      "@Deprecated(forRemoval = true)\n"
      "fn retiring(): void {}\n"
      "@Deprecated\n"
      "fn soft(): void {}\n";
  Parser parser(lex(source), "docs_test.oskl");
  const StmtPtr program = parser.parseProgram();
  const std::string json =
      docsJson("docs_test.oskl", *program, parser.declaredInterfaces(), parser.moduleDoc());
  assert(json.find("\"name\": \"retiring\"") != std::string::npos);
  assert(json.find("\"modifiers\": [\"deprecated\",\"deprecatedForRemoval\"]") !=
         std::string::npos);
  assert(json.find("\"modifiers\": [\"deprecated\"]") != std::string::npos);
}

void testDocsJsonEscapesText() {
  const std::string source = "/// A \"quoted\" line.\nfn f() {}\n";
  Parser parser(lex(source), "docs_test.oskl");
  const StmtPtr program = parser.parseProgram();
  const std::string json =
      docsJson("docs_test.oskl", *program, parser.declaredInterfaces(), parser.moduleDoc());
  assert(json.find("A \\\"quoted\\\" line.") != std::string::npos);
}

void testClassInheritsInterfaceMethodDocs() {
  const std::string source =
      "/** A shape. */\n"
      "interface Shape {\n"
      "  /** Returns the area. */\n"
      "  fn area(): double;\n"
      "}\n"
      "class Square implements Shape {\n"
      "  side: double;\n"
      "  fn init(side: double): void { self.side = side; }\n"
      "  fn area(): double { return self.side * self.side; }\n"
      "}\n";
  Parser parser(lex(source), "docs_test.oskl");
  const StmtPtr program = parser.parseProgram();
  const std::string json =
      docsJson("docs_test.oskl", *program, parser.declaredInterfaces(), parser.moduleDoc());
  // The interface method is the only source of the text, so a match proves the
  // implementing class inherited it.
  assert(json.find("\"doc\": \"Returns the area.\"") != std::string::npos);
}

void testClassInheritsParentMethodDocs() {
  const std::string source =
      "class Base {\n"
      "  /** The base doc. */\n"
      "  fn f(): int { return 1; }\n"
      "}\n"
      "class Derived extends Base {\n"
      "  fn f(): int { return 2; }\n"
      "}\n";
  Parser parser(lex(source), "docs_test.oskl");
  const StmtPtr program = parser.parseProgram();
  const std::string json =
      docsJson("docs_test.oskl", *program, parser.declaredInterfaces(), parser.moduleDoc());
  // The override carries no doc of its own, so a second copy proves the
  // parent's text was inherited.
  std::size_t count = 0;
  for (std::size_t pos = json.find("\"doc\": \"The base doc.\""); pos != std::string::npos;
       pos = json.find("\"doc\": \"The base doc.\"", pos + 1)) {
    ++count;
  }
  assert(count == 2);
}

}  // namespace

int main() {
  testLineDocJoinsAdjacentLines();
  testLineDocStopsAtABlankLine();
  testBlockDocStripsTheGutter();
  testOnlyTheLastCommentDocuments();
  testLaterDocIsClearedByAnOrdinaryComment();
  testEmptyAndFourSlashAreOrdinaryComments();
  testTrailingCommentIsNotADoc();
  testDocsAttachToDeclarations();
  testDocsJsonCarriesTheModel();
  testDocsJsonReportsForRemoval();
  testDocsJsonEscapesText();
  testClassInheritsInterfaceMethodDocs();
  testClassInheritsParentMethodDocs();
  std::puts("docs tests passed");
  return 0;
}
