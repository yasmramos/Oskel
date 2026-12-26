#include "frontend/cli_internal.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
// <windows.h> redefines `IN` (the input-annotation macro) after
// `bytecode.h` has cleared it, and the liveness dump names that opcode.
#ifdef IN
#undef IN
#endif
#else
#include <csignal>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <crt_externs.h>
#endif
#endif

#include "compiler.h"
#include "core/errors.h"
#include "core/util.h"
#include "bytecode_io.h"
#include "frontend/ast.h"
#include "frontend/diagnostic.h"
#include "frontend/docs.h"
#include "frontend/dump.h"
#include "frontend/lexer.h"
#include "frontend/module_resolver.h"
#include "frontend/parser.h"
#include "native/liveness.h"
#include "native/register_plan.h"
#include "native/bare_metal.h"
#include "native/codegen.h"
#include "native/elf.h"
#include "native/link.h"
#include "native/lower.h"
#include "native/object.h"
#include "native/pe.h"
#include "native/target.h"
#include "native/wasm.h"
#include "platform.h"
#include "ui_runtime.h"
#include "version.h"

const char *kVersion = OSKEL_VERSION;

namespace {

// Joins a directory and a relative path without doubling the separator.
std::string joinPath(const std::string &dir, const std::string &relative) {
  if (dir.empty()) return relative;
  char last = dir.back();
  if (last == '/' || last == '\\') return dir + relative;
  return dir + "/" + relative;
}

}  // namespace

namespace {

// Parses a module once and returns the enums it declares. The parser needs the
// names before the compiler loads the module (so an imported enum is a valid
// annotation and switch label), which is why this lives beside the import
// loader rather than in the compiler. `visiting_` breaks import cycles; a
// module that cannot be parsed here is reported by the compiler later.
class EnumScannerImpl {
 public:
  explicit EnumScannerImpl(ModuleResolver resolver) : resolver_(std::move(resolver)) {}

  void setStructScanner(Parser::StructScanner scanner) { structScanner_ = std::move(scanner); }
  void setInterfaceScanner(Parser::InterfaceScanner scanner) {
    interfaceScanner_ = std::move(scanner);
  }
  void setClassScanner(Parser::ClassScanner scanner) { classScanner_ = std::move(scanner); }
  void setAnnotationScanner(Parser::AnnotationScanner scanner) {
    annotationScanner_ = std::move(scanner);
  }

  std::unordered_map<std::string, std::vector<EnumMember>> scan(const std::string &path) {
    auto cached = cache_.find(path);
    if (cached != cache_.end()) return cached->second;
    if (!visiting_.insert(path).second) return {};
    std::unordered_map<std::string, std::vector<EnumMember>> result;
    std::string file;
    std::string message;
    if (resolver_.resolve(path, file, message)) {
      std::string source;
      if (readSourceFile(file, source)) {
        try {
          Parser parser(lex(source), file);
          parser.setEnumScanner([this](const std::string &nested) { return scan(nested); });
          parser.setInterfaceScanner(interfaceScanner_);
          parser.setClassScanner(classScanner_);
          parser.setAnnotationScanner(annotationScanner_);
          parser.setStructScanner(structScanner_);
          StmtPtr program = parser.parseProgram();
          if (const auto *block =
                  program ? std::get_if<BlockStmt>(&program->node) : nullptr) {
            for (const auto &child : block->stmts) {
              if (!child) continue;
              if (const auto *decl = std::get_if<EnumDeclStmt>(&child->node)) {
                result[decl->name] = decl->members;
              }
            }
          }
        } catch (const CompileError& error) {
          // The compiler reports the module's real error when it loads it, but
          // a type annotation in the importing file is checked first: keep the
          // failure so the parser can name it instead of "unknown type name".
          recordFailure(file, error);
        }
      } else {
        recordMessage(path + ": the module file could not be read: " + file);
      }
    } else {
      recordMessage(path + ": " + message);
    }
    visiting_.erase(path);
    cache_[path] = result;
    return result;
  }

  void setFailureLog(std::shared_ptr<std::vector<std::string>> log) { failures_ = std::move(log); }

 private:
  // "<file>:<line>: <error>" for a module this probe could not parse.
  void recordFailure(const std::string& file, const CompileError& error) {
    recordMessage(file + ":" + std::to_string(error.line) + ": " + error.message);
  }
  // A probe that could not resolve or read the module used to say nothing at
  // all, so the importing file's "unknown type name" was the only symptom --
  // and it reads like a typo rather than a module the resolver never found.
  void recordMessage(const std::string& text) {
    if (failures_ == nullptr) return;
    failures_->push_back(text);
  }
  std::shared_ptr<std::vector<std::string>> failures_;
  ModuleResolver resolver_;
  Parser::InterfaceScanner interfaceScanner_;
  Parser::ClassScanner classScanner_;
  Parser::AnnotationScanner annotationScanner_;
  Parser::StructScanner structScanner_;
  std::unordered_map<std::string,
                     std::unordered_map<std::string, std::vector<EnumMember>>>
      cache_;
  std::unordered_set<std::string> visiting_;
};

}  // namespace

namespace {

// Parses a module once and returns the interfaces it declares. The enum
// scanner is installed on the probe parser as well, so an interface whose
// module also imports an enum can be read without a spurious annotation error.
class InterfaceScannerImpl {
 public:
  explicit InterfaceScannerImpl(ModuleResolver resolver) : resolver_(std::move(resolver)) {}

  void setEnumScanner(Parser::EnumScanner scanner) { enumScanner_ = std::move(scanner); }
  void setClassScanner(Parser::ClassScanner scanner) { classScanner_ = std::move(scanner); }
  void setAnnotationScanner(Parser::AnnotationScanner scanner) {
    annotationScanner_ = std::move(scanner);
  }

  void setStructScanner(Parser::StructScanner scanner) { structScanner_ = std::move(scanner); }

  std::unordered_map<std::string, Parser::InterfaceInfo> scan(const std::string &path) {
    auto cached = cache_.find(path);
    if (cached != cache_.end()) return cached->second;
    if (!visiting_.insert(path).second) return {};
    std::unordered_map<std::string, Parser::InterfaceInfo> result;
    std::string file;
    std::string message;
    if (resolver_.resolve(path, file, message)) {
      std::string source;
      if (readSourceFile(file, source)) {
        try {
          Parser parser(lex(source), file);
          parser.setEnumScanner(enumScanner_);
          parser.setInterfaceScanner(
              [this](const std::string &nested) { return scan(nested); });
          parser.setClassScanner(classScanner_);
          parser.setAnnotationScanner(annotationScanner_);
          parser.setStructScanner(structScanner_);
          parser.parseProgram();
          result = parser.declaredInterfaces();
        } catch (const CompileError& error) {
          // The compiler reports the module's real error when it loads it, but
          // a type annotation in the importing file is checked first: keep the
          // failure so the parser can name it instead of "unknown type name".
          recordFailure(file, error);
        }
      } else {
        recordMessage(path + ": the module file could not be read: " + file);
      }
    } else {
      recordMessage(path + ": " + message);
    }
    visiting_.erase(path);
    cache_[path] = result;
    return result;
  }

  void setFailureLog(std::shared_ptr<std::vector<std::string>> log) { failures_ = std::move(log); }

 private:
  // "<file>:<line>: <error>" for a module this probe could not parse.
  void recordFailure(const std::string& file, const CompileError& error) {
    recordMessage(file + ":" + std::to_string(error.line) + ": " + error.message);
  }
  // A probe that could not resolve or read the module used to say nothing at
  // all, so the importing file's "unknown type name" was the only symptom --
  // and it reads like a typo rather than a module the resolver never found.
  void recordMessage(const std::string& text) {
    if (failures_ == nullptr) return;
    failures_->push_back(text);
  }
  std::shared_ptr<std::vector<std::string>> failures_;
  ModuleResolver resolver_;
  Parser::EnumScanner enumScanner_;
  Parser::ClassScanner classScanner_;
  Parser::AnnotationScanner annotationScanner_;
  Parser::StructScanner structScanner_;
  std::unordered_map<std::string, std::unordered_map<std::string, Parser::InterfaceInfo>>
      cache_;
  std::unordered_set<std::string> visiting_;
};

}  // namespace

// Parses a module once and returns the effective shape of every class it
// declares. The enum and interface scanners are installed too, so a class that
// implements an imported interface or uses an imported enum is read without a
// spurious annotation error.
class ClassScannerImpl {
 public:
  explicit ClassScannerImpl(ModuleResolver resolver) : resolver_(std::move(resolver)) {}

  void setEnumScanner(Parser::EnumScanner scanner) { enumScanner_ = std::move(scanner); }
  void setInterfaceScanner(Parser::InterfaceScanner scanner) {
    interfaceScanner_ = std::move(scanner);
  }
  void setAnnotationScanner(Parser::AnnotationScanner scanner) {
    annotationScanner_ = std::move(scanner);
  }

  void setStructScanner(Parser::StructScanner scanner) { structScanner_ = std::move(scanner); }

  std::unordered_map<std::string, ClassInfo> scan(const std::string& path) {
    auto cached = cache_.find(path);
    if (cached != cache_.end()) return cached->second;
    if (!visiting_.insert(path).second) return {};
    std::unordered_map<std::string, ClassInfo> result;
    std::string file;
    std::string message;
    if (resolver_.resolve(path, file, message)) {
      std::string source;
      if (readSourceFile(file, source)) {
        try {
          Parser parser(lex(source), file);
          parser.setEnumScanner(enumScanner_);
          parser.setInterfaceScanner(interfaceScanner_);
          parser.setClassScanner([this](const std::string& nested) { return scan(nested); });
          parser.setAnnotationScanner(annotationScanner_);
          parser.setStructScanner(structScanner_);
          parser.parseProgram();
          result = parser.effectiveClassInfos();
        } catch (const CompileError& error) {
          // See `EnumScannerImpl`: the failure is kept for the parser's
          // unknown-type diagnostic.
          recordFailure(file, error);
        }
      } else {
        recordMessage(path + ": the module file could not be read: " + file);
      }
    } else {
      recordMessage(path + ": " + message);
    }
    visiting_.erase(path);
    cache_[path] = result;
    return result;
  }

  void setFailureLog(std::shared_ptr<std::vector<std::string>> log) { failures_ = std::move(log); }

 private:
  // "<file>:<line>: <error>" for a module this probe could not parse.
  void recordFailure(const std::string& file, const CompileError& error) {
    recordMessage(file + ":" + std::to_string(error.line) + ": " + error.message);
  }
  // A probe that could not resolve or read the module used to say nothing at
  // all, so the importing file's "unknown type name" was the only symptom --
  // and it reads like a typo rather than a module the resolver never found.
  void recordMessage(const std::string& text) {
    if (failures_ == nullptr) return;
    failures_->push_back(text);
  }
  std::shared_ptr<std::vector<std::string>> failures_;
  ModuleResolver resolver_;
  Parser::EnumScanner enumScanner_;
  Parser::InterfaceScanner interfaceScanner_;
  Parser::AnnotationScanner annotationScanner_;
  Parser::StructScanner structScanner_;
  std::unordered_map<std::string, std::unordered_map<std::string, ClassInfo>> cache_;
  std::unordered_set<std::string> visiting_;
};

namespace {

// Parses a module once and returns the `@interface` declarations it owns. The
// enum, interface and class probes are installed too, so a provider whose own
// annotations use an imported one is read without a spurious error.
class AnnotationScannerImpl {
 public:
  explicit AnnotationScannerImpl(ModuleResolver resolver) : resolver_(std::move(resolver)) {}

  void setEnumScanner(Parser::EnumScanner scanner) { enumScanner_ = std::move(scanner); }
  void setInterfaceScanner(Parser::InterfaceScanner scanner) {
    interfaceScanner_ = std::move(scanner);
  }
  void setClassScanner(Parser::ClassScanner scanner) { classScanner_ = std::move(scanner); }
  void setStructScanner(Parser::StructScanner scanner) { structScanner_ = std::move(scanner); }

  std::unordered_map<std::string, AnnotationDeclStmt> scan(const std::string& path) {
    auto cached = cache_.find(path);
    if (cached != cache_.end()) return cached->second;
    if (!visiting_.insert(path).second) return {};
    std::unordered_map<std::string, AnnotationDeclStmt> result;
    std::string file;
    std::string message;
    if (resolver_.resolve(path, file, message)) {
      std::string source;
      if (readSourceFile(file, source)) {
        try {
          Parser parser(lex(source), file);
          parser.setEnumScanner(enumScanner_);
          parser.setInterfaceScanner(interfaceScanner_);
          parser.setClassScanner(classScanner_);
          parser.setAnnotationScanner([this](const std::string& nested) { return scan(nested); });
          parser.setStructScanner(structScanner_);
          StmtPtr program = parser.parseProgram();
          if (const auto* block = program ? std::get_if<BlockStmt>(&program->node) : nullptr) {
            for (const auto& child : block->stmts) {
              if (!child) continue;
              const auto* decl = std::get_if<AnnotationDeclStmt>(&child->node);
              // A name starting with `_` is private: it is neither importable
              // nor a name an importing module may use as an attribute.
              if (decl != nullptr && !decl->name.empty() && decl->name[0] != '_') {
                result[decl->name] = *decl;
              }
            }
          }
        } catch (const CompileError& error) {
          // The compiler reports the module's real error when it loads it, but
          // an annotation use in the importing file is validated first: keep
          // the failure so the parser can name it instead of "unknown
          // attribute".
          recordFailure(file, error);
        }
      } else {
        recordMessage(path + ": the module file could not be read: " + file);
      }
    } else {
      recordMessage(path + ": " + message);
    }
    visiting_.erase(path);
    cache_[path] = result;
    return result;
  }

  void setFailureLog(std::shared_ptr<std::vector<std::string>> log) { failures_ = std::move(log); }

 private:
  void recordFailure(const std::string& file, const CompileError& error) {
    recordMessage(file + ":" + std::to_string(error.line) + ": " + error.message);
  }
  // A probe that could not resolve or read the module used to say nothing at
  // all, so the importing file's "unknown type name" was the only symptom --
  // and it reads like a typo rather than a module the resolver never found.
  void recordMessage(const std::string& text) {
    if (failures_ == nullptr) return;
    failures_->push_back(text);
  }
  std::shared_ptr<std::vector<std::string>> failures_;
  ModuleResolver resolver_;
  Parser::EnumScanner enumScanner_;
  Parser::InterfaceScanner interfaceScanner_;
  Parser::ClassScanner classScanner_;
  Parser::StructScanner structScanner_;
  std::unordered_map<std::string, std::unordered_map<std::string, AnnotationDeclStmt>> cache_;
  std::unordered_set<std::string> visiting_;
};

// Parses a module once and returns the `struct` declarations it owns. The other
// probes are installed too, so a module whose fields annotate with an imported
// enum or class is read without a spurious annotation error.
class StructScannerImpl {
 public:
  explicit StructScannerImpl(ModuleResolver resolver) : resolver_(std::move(resolver)) {}

  void setEnumScanner(Parser::EnumScanner scanner) { enumScanner_ = std::move(scanner); }
  void setInterfaceScanner(Parser::InterfaceScanner scanner) {
    interfaceScanner_ = std::move(scanner);
  }
  void setClassScanner(Parser::ClassScanner scanner) { classScanner_ = std::move(scanner); }
  void setAnnotationScanner(Parser::AnnotationScanner scanner) {
    annotationScanner_ = std::move(scanner);
  }

  std::unordered_map<std::string, Parser::StructInfo> scan(const std::string& path) {
    auto cached = cache_.find(path);
    if (cached != cache_.end()) return cached->second;
    if (!visiting_.insert(path).second) return {};
    std::unordered_map<std::string, Parser::StructInfo> result;
    std::string file;
    std::string message;
    if (resolver_.resolve(path, file, message)) {
      std::string source;
      if (readSourceFile(file, source)) {
        try {
          Parser parser(lex(source), file);
          parser.setEnumScanner(enumScanner_);
          parser.setInterfaceScanner(interfaceScanner_);
          parser.setClassScanner(classScanner_);
          parser.setAnnotationScanner(annotationScanner_);
          parser.setStructScanner([this](const std::string& nested) { return scan(nested); });
          parser.parseProgram();
          result = parser.declaredStructFields();
        } catch (const CompileError& error) {
          // See `EnumScannerImpl`: the failure is kept for the parser's
          // unknown-type diagnostic.
          recordFailure(file, error);
        }
      } else {
        recordMessage(path + ": the module file could not be read: " + file);
      }
    } else {
      recordMessage(path + ": " + message);
    }
    visiting_.erase(path);
    cache_[path] = result;
    return result;
  }

  void setFailureLog(std::shared_ptr<std::vector<std::string>> log) { failures_ = std::move(log); }

 private:
  // "<file>:<line>: <error>" for a module this probe could not parse.
  void recordFailure(const std::string& file, const CompileError& error) {
    recordMessage(file + ":" + std::to_string(error.line) + ": " + error.message);
  }
  // A probe that could not resolve or read the module used to say nothing at
  // all, so the importing file's "unknown type name" was the only symptom --
  // and it reads like a typo rather than a module the resolver never found.
  void recordMessage(const std::string& text) {
    if (failures_ == nullptr) return;
    failures_->push_back(text);
  }
  std::shared_ptr<std::vector<std::string>> failures_;
  ModuleResolver resolver_;
  Parser::EnumScanner enumScanner_;
  Parser::InterfaceScanner interfaceScanner_;
  Parser::ClassScanner classScanner_;
  Parser::AnnotationScanner annotationScanner_;
  std::unordered_map<std::string, std::unordered_map<std::string, Parser::StructInfo>> cache_;
  std::unordered_set<std::string> visiting_;
};

}  // namespace

ModuleScanners makeModuleScanners(ModuleResolver resolver) {
  auto enums = std::make_shared<EnumScannerImpl>(resolver);
  auto interfaces = std::make_shared<InterfaceScannerImpl>(resolver);
  auto classes = std::make_shared<ClassScannerImpl>(resolver);
  auto annotations = std::make_shared<AnnotationScannerImpl>(resolver);
  auto structs = std::make_shared<StructScannerImpl>(resolver);
  // One log for the probes: a module is parsed once per probe kind, and the
  // first failure is the one worth reporting.
  auto failures = std::make_shared<std::vector<std::string>>();
  enums->setFailureLog(failures);
  interfaces->setFailureLog(failures);
  classes->setFailureLog(failures);
  annotations->setFailureLog(failures);
  structs->setFailureLog(failures);

  Parser::EnumScanner enumScanner = [enums](const std::string& path) { return enums->scan(path); };
  Parser::InterfaceScanner interfaceScanner = [interfaces](const std::string& path) {
    return interfaces->scan(path);
  };
  Parser::ClassScanner classScanner = [classes](const std::string& path) {
    return classes->scan(path);
  };
  Parser::AnnotationScanner annotationScanner = [annotations](const std::string& path) {
    return annotations->scan(path);
  };
  Parser::StructScanner structScanner = [structs](const std::string& path) {
    return structs->scan(path);
  };

  // The probes call each other while parsing nested imports. Wire them through
  // weak references so the bundle does not own a reference cycle.
  std::weak_ptr<EnumScannerImpl> weakEnums = enums;
  std::weak_ptr<InterfaceScannerImpl> weakInterfaces = interfaces;
  std::weak_ptr<ClassScannerImpl> weakClasses = classes;
  std::weak_ptr<AnnotationScannerImpl> weakAnnotations = annotations;
  std::weak_ptr<StructScannerImpl> weakStructs = structs;
  auto annotationProbe = [weakAnnotations](const std::string& path) {
    auto scanner = weakAnnotations.lock();
    return scanner ? scanner->scan(path) : std::unordered_map<std::string, AnnotationDeclStmt>{};
  };
  auto structProbe = [weakStructs](const std::string& path) {
    auto scanner = weakStructs.lock();
    return scanner ? scanner->scan(path) : std::unordered_map<std::string, Parser::StructInfo>{};
  };
  enums->setInterfaceScanner([weakInterfaces](const std::string& path) {
    auto scanner = weakInterfaces.lock();
    return scanner ? scanner->scan(path) : std::unordered_map<std::string, Parser::InterfaceInfo>{};
  });
  enums->setClassScanner([weakClasses](const std::string& path) {
    auto scanner = weakClasses.lock();
    return scanner ? scanner->scan(path) : std::unordered_map<std::string, ClassInfo>{};
  });
  interfaces->setEnumScanner([weakEnums](const std::string& path) {
    auto scanner = weakEnums.lock();
    return scanner ? scanner->scan(path)
                   : std::unordered_map<std::string, std::vector<EnumMember>>{};
  });
  interfaces->setClassScanner([weakClasses](const std::string& path) {
    auto scanner = weakClasses.lock();
    return scanner ? scanner->scan(path) : std::unordered_map<std::string, ClassInfo>{};
  });
  classes->setEnumScanner([weakEnums](const std::string& path) {
    auto scanner = weakEnums.lock();
    return scanner ? scanner->scan(path)
                   : std::unordered_map<std::string, std::vector<EnumMember>>{};
  });
  classes->setInterfaceScanner([weakInterfaces](const std::string& path) {
    auto scanner = weakInterfaces.lock();
    return scanner ? scanner->scan(path) : std::unordered_map<std::string, Parser::InterfaceInfo>{};
  });
  enums->setAnnotationScanner(annotationProbe);
  interfaces->setAnnotationScanner(annotationProbe);
  classes->setAnnotationScanner(annotationProbe);
  annotations->setStructScanner(structProbe);
  enums->setStructScanner(structProbe);
  interfaces->setStructScanner(structProbe);
  classes->setStructScanner(structProbe);
  structs->setEnumScanner([weakEnums](const std::string& path) {
    auto scanner = weakEnums.lock();
    return scanner ? scanner->scan(path)
                   : std::unordered_map<std::string, std::vector<EnumMember>>{};
  });
  structs->setInterfaceScanner([weakInterfaces](const std::string& path) {
    auto scanner = weakInterfaces.lock();
    return scanner ? scanner->scan(path) : std::unordered_map<std::string, Parser::InterfaceInfo>{};
  });
  structs->setClassScanner([weakClasses](const std::string& path) {
    auto scanner = weakClasses.lock();
    return scanner ? scanner->scan(path) : std::unordered_map<std::string, ClassInfo>{};
  });
  structs->setAnnotationScanner(annotationProbe);
  annotations->setEnumScanner([weakEnums](const std::string& path) {
    auto scanner = weakEnums.lock();
    return scanner ? scanner->scan(path)
                   : std::unordered_map<std::string, std::vector<EnumMember>>{};
  });
  annotations->setInterfaceScanner([weakInterfaces](const std::string& path) {
    auto scanner = weakInterfaces.lock();
    return scanner ? scanner->scan(path) : std::unordered_map<std::string, Parser::InterfaceInfo>{};
  });
  annotations->setClassScanner([weakClasses](const std::string& path) {
    auto scanner = weakClasses.lock();
    return scanner ? scanner->scan(path) : std::unordered_map<std::string, ClassInfo>{};
  });
  return {std::move(enumScanner),       std::move(interfaceScanner), std::move(classScanner),
          std::move(annotationScanner), std::move(structScanner),    std::move(failures)};
}

void installModuleProbes(Parser& parser, const ModuleScanners& scanners) {
  parser.setEnumScanner(scanners.enums);
  parser.setInterfaceScanner(scanners.interfaces);
  parser.setClassScanner(scanners.classes);
  parser.setAnnotationScanner(scanners.annotations);
  parser.setStructScanner(scanners.structs);
  parser.setImportScanLog(scanners.failures);
}

// Builds the module loader the compiler uses for `import` declarations. It
// resolves the dotted path to a file, reads and parses it, and returns the
// program. A path that cannot be resolved becomes the compile error
// "module 'X' not found"; a parse error inside the module is reported with the
// module's own file name in the message.
Compiler::ImportLoader makeImportLoader(ModuleResolver resolver, std::vector<std::string>* deps) {
  // The loader owns its resolver: it outlives the statement that built it. The
  // same resolver backs the parser's scanners, so a module's own imports make
  // their enums, interfaces and class shapes visible before the compiler
  // compiles the module.
  auto scanners = makeModuleScanners(resolver);
  return
      [resolver, scanners, deps](const std::string& path, int line,
                                 int col) -> Compiler::ImportedSource {
        std::string file;
        std::string message;
        if (!resolver.resolve(path, file, message)) {
          throw CompileError{message, line, col};
        }
        if (deps) deps->push_back(file);
        std::string moduleSource;
        if (!readSourceFile(file, moduleSource)) {
          throw CompileError{"cannot read module '" + path + "' from '" + file + "'", line, col};
        }
        try {
          Parser parser(lex(moduleSource), file);
          installModuleProbes(parser, scanners);
          StmtPtr program = parser.parseProgram();
          for (const Warning& warning : parser.warnings())
            printCompileWarning(file, moduleSource, warning, platformPosix());
          // The signature rule is unconditional, so a module compiles under the
          // same rule as the file that imports it.
          return Compiler::ImportedSource{std::move(program)};
        } catch (const CompileError& error) {
          throw CompileError{"in module '" + path + "': " + error.message, error.line, error.col};
        }
      };
}

// The AOT targets `--target` accepts, keyed by the canonical backend name from
// `targetName()`. The default is the host's own target, so a build on Linux
// produces an ELF and on Windows an EXE without a flag.
//
// The canonical name spells the architecture, the OS and the ABI, which is
// precise but noisy on a command line. The short aliases below are the
// spellings the documentation and the release matrix use; both forms stay
// accepted so a script written against the canonical name cannot break.
bool parseTargetName(const std::string &name, Target &out) {
  if (name == targetName(Target::linuxX64())) {
    out = Target::linuxX64();
    return true;
  }
  if (name == targetName(Target::winX64())) {
    out = Target::winX64();
    return true;
  }
  if (name == targetName(Target::macX64())) {
    out = Target::macX64();
    return true;
  }
  if (name == targetName(Target::macArm64())) {
    out = Target::macArm64();
    return true;
  }
  if (name == targetName(Target::linuxArm64())) {
    out = Target::linuxArm64();
    return true;
  }
  if (name == targetName(Target::bareMetalX64())) {
    out = Target::bareMetalX64();
    return true;
  }
  if (name == targetName(Target::wasm32())) {
    out = Target::wasm32();
    return true;
  }
  static const struct {
    const char* alias;
    Target target;
  } kAliases[] = {
      {"linux-x64", Target::linuxX64()},
      {"linux", Target::linuxX64()},
      {"windows-x64", Target::winX64()},
      {"windows", Target::winX64()},
      {"win-x64", Target::winX64()},
      {"macos-x64", Target::macX64()},
      {"macos", Target::macX64()},
      {"darwin-x64", Target::macX64()},
      {"macos-arm64", Target::macArm64()},
      {"linux-arm64", Target::linuxArm64()},
      {"aarch64-linux", Target::linuxArm64()},
      {"baremetal-x64", Target::bareMetalX64()},
      {"baremetal", Target::bareMetalX64()},
      {"freestanding-x64", Target::bareMetalX64()},
      {"wasm32", Target::wasm32()},
      {"wasm", Target::wasm32()},
  };
  for (const auto& entry : kAliases) {
    if (name == entry.alias) {
      out = entry.target;
      return true;
    }
  }
  return false;
}

Target hostTarget() {
#ifdef _WIN32
  return Target::winX64();
#elif defined(__APPLE__)
  // macOS only has the hosted backend: the image is Mach-O and the host
  // toolchain closes it. Returning the macOS target makes `oskel build --mode
  // hosted` produce a native image without a `--target` flag.
  return Target::macX64();
#else
  return Target::linuxX64();
#endif
}




#ifdef _WIN32
constexpr char kPathListSeparator = ';';
#else
constexpr char kPathListSeparator = ':';
#endif

std::vector<std::string> pathDirectories() {
  std::vector<std::string> directories;
  const char* path = std::getenv("PATH");
  if (path == nullptr) return directories;
  std::string current;
  for (const char* p = path;; ++p) {
    if (*p != kPathListSeparator && *p != '\0') {
      current.push_back(*p);
      continue;
    }
    if (!current.empty()) {
#ifdef _WIN32
      if (current.size() >= 2 && current.front() == '"' && current.back() == '"') {
        current = current.substr(1, current.size() - 2);
      }
#endif
      directories.push_back(current);
    }
    current.clear();
    if (*p == '\0') break;
  }
  return directories;
}

bool isExecutableFile(const std::string& path) {
#ifdef _WIN32
  const DWORD attributes = GetFileAttributesA(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
#else
  return ::access(path.c_str(), X_OK) == 0;
#endif
}

// Full path of `name` on `$PATH`, or empty when it is not there. A compiler
// named without a directory is resolved here instead of leaving it to the
// shell: the host may have several toolchains installed, and the first one in
// the preference list is the one the link should use.
std::string findExecutableInPath(const std::string& name) {
  for (const std::string& directory : pathDirectories()) {
#ifdef _WIN32
    for (const char* extension : {"", ".exe", ".cmd", ".bat"}) {
      const std::string candidate = joinPath(directory, name + extension);
      if (isExecutableFile(candidate)) return candidate;
    }
#else
    const std::string candidate = joinPath(directory, name);
    if (isExecutableFile(candidate)) return candidate;
#endif
  }
  return {};
}

namespace {

// The compiler `oskel build` hands its work to: `$OSKELC` first (the override
// `oskelp` also honours), then the `oskelc` installed beside this executable,
// then a `PATH` lookup. Empty when none of them exists.
std::string findCompiler(const std::string& argv0) {
  if (const char* override = std::getenv("OSKELC")) {
    if (*override != '\0') return override;
  }
#ifdef _WIN32
  const char* suffix = ".exe";
#else
  const char* suffix = "";
#endif
  const std::string beside =
      joinPath(directoryOf(executablePath(argv0)), std::string("oskelc") + suffix);
  if (isExecutableFile(beside)) return beside;
  return findExecutableInPath("oskelc");
}

#ifdef _WIN32

// Quotes one argument the way the Microsoft C runtime splits a command line:
// backslashes that precede a quote are doubled, the quote is escaped, and the
// whole argument is wrapped. `oskelc` parses its own `argv`, so the rule that
// matters is the runtime's, not a shell's.
std::string quoteArgument(const std::string& value) {
  std::string quoted = "\"";
  size_t backslashes = 0;
  for (const char c : value) {
    if (c == '\\') {
      ++backslashes;
      quoted += c;
      continue;
    }
    if (c == '"') {
      quoted.append(backslashes + 1, '\\');
      quoted += '"';
      backslashes = 0;
      continue;
    }
    backslashes = 0;
    quoted += c;
  }
  quoted.append(backslashes, '\\');
  quoted += '"';
  return quoted;
}

int spawnCompiler(const std::string& compiler, const std::vector<std::string>& arguments) {
  std::string line = quoteArgument(compiler);
  for (const std::string& argument : arguments) {
    line += ' ';
    line += quoteArgument(argument);
  }
  STARTUPINFOA startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  std::vector<char> mutableLine(line.begin(), line.end());
  mutableLine.push_back('\0');
  if (!CreateProcessA(nullptr, mutableLine.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr,
                      &startup, &process)) {
    return -1;
  }
  WaitForSingleObject(process.hProcess, INFINITE);
  DWORD status = 1;
  GetExitCodeProcess(process.hProcess, &status);
  CloseHandle(process.hProcess);
  CloseHandle(process.hThread);
  return static_cast<int>(status);
}

#else

// `posix_spawn` takes the child's environment explicitly. macOS does not
// declare `environ` in `<unistd.h>`, so the documented accessor is the portable
// way to reach the inherited one.
char** inheritedEnvironment() {
#if defined(__APPLE__)
  return *_NSGetEnviron();
#else
  return environ;
#endif
}

int spawnCompiler(const std::string& compiler, const std::vector<std::string>& arguments) {
  std::vector<char*> argv;
  argv.push_back(const_cast<char*>(compiler.c_str()));
  for (const std::string& argument : arguments) {
    argv.push_back(const_cast<char*>(argument.c_str()));
  }
  argv.push_back(nullptr);
  pid_t pid = 0;
  if (posix_spawn(&pid, compiler.c_str(), nullptr, nullptr, argv.data(), inheritedEnvironment()) !=
      0) {
    return -1;
  }
  int status = 0;
  if (waitpid(pid, &status, 0) < 0) return -1;
  if (WIFEXITED(status)) return WEXITSTATUS(status);
  // A child killed by a signal reports what a shell reports, so `oskel build`
  // interrupted with Ctrl-C exits 130 instead of a made-up failure code.
  return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 70;
}

#endif

}  // namespace

// Runs `oskelc` with `arguments` and returns its exit status.
//
// The engine owns the VM and the compiler owns the artifact: `oskel build`
// starts `oskelc` instead of linking the AOT backend, which is what keeps
// `lower.cpp`, the code generator and the linkers out of this binary. The
// child's status is passed through unchanged, so `oskel build` fails with
// exactly the code `oskelc` chose (65 for a lowering error, 64 for a usage
// error, 74 for a write failure).
int runCompiler(const std::vector<std::string>& arguments, const std::string& argv0) {
  const std::string compiler = findCompiler(argv0);
  if (compiler.empty()) {
    std::cerr << "oskel: cannot find 'oskelc' beside '" << argv0
              << "' or on PATH; set OSKELC to the compiler's path\n";
    return 69;
  }
  const int status = spawnCompiler(compiler, arguments);
  if (status < 0) {
    std::cerr << "oskel: cannot run '" << compiler << "'\n";
    return 69;
  }
  return status;
}

// Parses `<file.oskl> [-o <out>]` and writes the names of the top-level
// `@Test` functions, one per line. The parser is the same one the compiler
// uses, so a test function is exactly a declaration the compiler accepted with
// `@Test`; no second grammar exists. A file without `@Test` functions writes
// nothing and succeeds, which keeps `oskelp test` backwards compatible with
// whole-program test files.
namespace {

const char* opcodeName(OpCode op) {
  switch (op) {
    case OpCode::LOADK:
      return "LOADK";
    case OpCode::MOVE:
      return "MOVE";
    case OpCode::ADD:
      return "ADD";
    case OpCode::SUB:
      return "SUB";
    case OpCode::MUL:
      return "MUL";
    case OpCode::DIV:
      return "DIV";
    case OpCode::MOD:
      return "MOD";
    case OpCode::POW:
      return "POW";
    case OpCode::UNOP:
      return "UNOP";
    case OpCode::BAND:
      return "BAND";
    case OpCode::BOR:
      return "BOR";
    case OpCode::BXOR:
      return "BXOR";
    case OpCode::SHL:
      return "SHL";
    case OpCode::SHR:
      return "SHR";
    case OpCode::EQ:
      return "EQ";
    case OpCode::NEQ:
      return "NEQ";
    case OpCode::LT:
      return "LT";
    case OpCode::LTE:
      return "LTE";
    case OpCode::GT:
      return "GT";
    case OpCode::GTE:
      return "GTE";
    case OpCode::JMP:
      return "JMP";
    case OpCode::JMP_IF_FALSE:
      return "JMP_IF_FALSE";
    case OpCode::JMP_IF_TRUE:
      return "JMP_IF_TRUE";
    case OpCode::SETGLOBAL:
      return "SETGLOBAL";
    case OpCode::GETGLOBAL:
      return "GETGLOBAL";
    case OpCode::DECLLOCAL:
      return "DECLLOCAL";
    case OpCode::SETLOCAL:
      return "SETLOCAL";
    case OpCode::GETLOCAL:
      return "GETLOCAL";
    case OpCode::CALL:
      return "CALL";
    case OpCode::RETURN:
      return "RETURN";
    case OpCode::CLOSURE:
      return "CLOSURE";
    case OpCode::GETUPVAL:
      return "GETUPVAL";
    case OpCode::SETUPVAL:
      return "SETUPVAL";
    case OpCode::NEWTABLE:
      return "NEWTABLE";
    case OpCode::GETTABLE:
      return "GETTABLE";
    case OpCode::SETTABLE:
      return "SETTABLE";
    case OpCode::ITER:
      return "ITER";
    case OpCode::IN:
      return "IN";
    case OpCode::ARENA_MARK:
      return "ARENA_MARK";
    case OpCode::ARENA_RELEASE:
      return "ARENA_RELEASE";
    case OpCode::HALT:
      return "HALT";
  }
  return "?";
}

std::string registerList(const oskel::native::RegSet& set) {
  std::string out;
  for (int reg : set.values()) {
    if (!out.empty()) out += ",";
    out += std::to_string(reg);
  }
  return out.empty() ? "-" : out;
}

void dumpProto(const Bytecode& proto, std::string& out, bool withPlan) {
  const oskel::native::Liveness live = oskel::native::computeLiveness(proto);
  out += "proto " + proto.name + " registers=" + std::to_string(live.registers) + "\n";
  for (std::size_t k = 0; k < proto.code.size(); ++k) {
    const Instruction& in = proto.code[k];
    out += "  " + std::to_string(k) + " " + opcodeName(in.op) + " " + std::to_string(in.a) + " " +
           std::to_string(in.b) + " " + std::to_string(in.c) +
           "  in=" + registerList(live.liveIn[k]) + " out=" + registerList(live.liveOut[k]) + "\n";
  }
  if (withPlan) {
    // The values of this proto and their live ranges: the unit the allocation
    // works on (`rbx`/`r12` are the only registers that survive a call).
    const oskel::native::RegisterPlan plan = oskel::native::computeRegisterPlan(proto, live);
    out += "plan calls=" + std::to_string(plan.calls) +
           " values=" + std::to_string(plan.values.size()) +
           " crossing=" + std::to_string(plan.crossing) +
           " allocated=" + std::to_string(plan.allocated) + "\n";
    for (const oskel::native::ValueInterval& value : plan.values) {
      out += "  v" + std::to_string(value.reg) + "@" + std::to_string(value.def) + ".." +
             std::to_string(value.last) + " cross=" + (value.crossesCall ? "yes" : "no") +
             " straight=" + (value.straightLine ? "yes" : "no") + " -> " +
             (value.calleeSaved == 0 ? "rbx" : (value.calleeSaved == 1 ? "r12" : "slot")) + "\n";
    }
  }
  for (const std::shared_ptr<Bytecode>& child : proto.children) {
    if (child) dumpProto(*child, out, withPlan);
  }
}

}  // namespace

// The parse and compile every front-end query shares: `<file> [-o <out>]` has
// already been split, so this reads, parses and compiles the file and answers
// the exit code the query returns on failure (66 unreadable, 65 a diagnostic).
int compileQueryFile(const std::string& file, const std::string& argv0, const std::string& tool,
                     Bytecode& bytecode) {
  std::string source;
  if (!readSourceFile(file, source)) {
    std::cerr << tool << ": cannot read file '" << file << "'\n";
    return 66;
  }
  std::vector<Token> tokens;
  try {
    tokens = lex(source);
  } catch (const CompileError& error) {
    printCompileError(file, source, error, platformPosix());
    return 65;
  }
  StmtPtr program;
  ModuleResolver resolver = resolverFor(file, argv0);
  auto scanners = makeModuleScanners(resolver);
  try {
    Parser parser(std::move(tokens), file);
    installModuleProbes(parser, scanners);
    program = parser.parseProgram();
  } catch (const CompileError& error) {
    printCompileError(file, source, error, platformPosix());
    return 65;
  }

  Compiler compiler;
  compiler.setEnumScanner(scanners.enums);
  compiler.setStructScanner(scanners.structs);
  compiler.setInterfaceScanner(scanners.interfaces);
  compiler.setAnnotationScanner(scanners.annotations);
  try {
    compiler.setImportLoader(makeImportLoader(resolver));
    bytecode = compiler.compile(program);
  } catch (const CompileError& error) {
    printCompileError(file, source, error, platformPosix());
    return 65;
  }
  return 0;
}

// The framing the two dumps share: `<file>... [-o <out>]`, a `<<< FILE:` header
// per input, a `<<< ERROR: line:col: message` record for a file that does not
// read, lex or parse, and the whole text to stdout or to `-o`. Several inputs
// per process, because a CI runner's command line cannot name a whole corpus at
// once (Windows stops at 32 KiB); one process per shard is what the parity
// harness drives.
//
// `render` answers 0 with the file's lines appended to the third argument, 65
// with a `line:col: message` record in the fourth, or 66 for a file that cannot
// be read -- which stops the batch, because the caller asked for a file that is
// not there rather than for a file that is wrong.
int runDumpBatch(const std::vector<std::string>& arguments, const std::string& tool,
                 const std::string& usage,
                 const std::function<int(const std::string&, std::string&, std::string&)>& render) {
  std::vector<std::string> files;
  std::string output;
  for (size_t i = 0; i < arguments.size(); ++i) {
    const std::string& arg = arguments[i];
    if (arg == "-o" || arg == "--output") {
      if (i + 1 >= arguments.size()) {
        std::cerr << tool << ": option '" << arg << "' needs an argument\n";
        return 64;
      }
      output = arguments[++i];
      continue;
    }
    if (arg.size() > 1 && arg[0] == '-') {
      std::cerr << tool << ": unknown option '" << arg << "'\n" << usage;
      return 64;
    }
    files.push_back(arg);
  }
  if (files.empty()) {
    std::cerr << tool << ": no input file\n" << usage;
    return 64;
  }

  std::string dump;
  bool failed = false;
  for (const std::string& file : files) {
    dump += "<<< FILE: ";
    dump += dumpEscape(file);
    dump += '\n';
    std::string lines;
    std::string record;
    const int code = render(file, lines, record);
    if (code == 66) {
      std::cerr << tool << ": cannot read file '" << file << "'\n";
      return 66;
    }
    dump += lines;
    if (code != 0) {
      // The record travels in the dump so a parity harness compares the message
      // and its position, not only the exit status; the caret and the quoted
      // source line belong to the diagnostic printer (`--check`).
      dump += "<<< ERROR: ";
      dump += record;
      dump += '\n';
      failed = true;
    }
  }

  if (output.empty()) {
    std::cout << dump;
  } else {
    const std::vector<std::uint8_t> bytes(dump.begin(), dump.end());
    if (!writeBinaryFile(output, bytes)) {
      std::cerr << tool << ": cannot write '" << output << "'\n";
      return 74;
    }
  }
  return failed ? 65 : 0;
}

std::string errorRecord(const CompileError& error) {
  std::string record = std::to_string(error.line);
  record += ':';
  record += std::to_string(error.col);
  record += ": ";
  record += error.message;
  return record;
}

int runDumpTokensCommand(const std::vector<std::string>& arguments, const std::string& tool,
                         const std::string& usage) {
  return runDumpBatch(arguments, tool, usage,
                      [](const std::string& file, std::string& lines, std::string& record) {
                        std::string source;
                        if (!readSourceFile(file, source)) return 66;
                        try {
                          for (const Token& token : lex(source)) appendTokenDump(token, lines);
                        } catch (const CompileError& error) {
                          record = dumpEscape(errorRecord(error));
                          return 65;
                        }
                        return 0;
                      });
}

int runDumpAstCommand(const std::vector<std::string>& arguments, const std::string& argv0,
                      const std::string& tool, const std::string& usage) {
  // The module probes are the ones every front-end query installs, so the tree
  // is the one the compiler parses: an imported annotation, struct or class is
  // resolved before the dump is written.
  return runDumpBatch(
      arguments, tool, usage,
      [&](const std::string& file, std::string& lines, std::string& record) {
        std::string source;
        if (!readSourceFile(file, source)) return 66;
        std::vector<Token> tokens;
        try {
          tokens = lex(source);
        } catch (const CompileError& error) {
          record = dumpEscape(errorRecord(error));
          return 65;
        }
        ModuleResolver resolver = resolverFor(file, argv0);
        auto scanners = makeModuleScanners(resolver);
        Parser parser(std::move(tokens), file);
        StmtPtr program;
        try {
          installModuleProbes(parser, scanners);
          program = parser.parseProgram();
        } catch (const CompileError& error) {
          record = dumpEscape(errorRecord(error));
          return 65;
        }
        if (!program) return 65;
        // The module doc is parser state, not a node of the tree, so it travels
        // in the framing: the self-hosted parser holds it the same way, and
        // `oskeldoc` renders it, so it cannot be left out of the comparison.
        const DocComment& moduleDoc = parser.moduleDoc();
        if (!moduleDoc.empty()) {
          lines += "<<< MODULE-DOC: ";
          lines += std::to_string(moduleDoc.line);
          lines += ':';
          lines += std::to_string(moduleDoc.col);
          lines += ": ";
          lines += dumpEscape(moduleDoc.text);
          lines += '\n';
        }
        lines += astDump(*program);
        return 0;
      });
}

int runDumpLivenessCommand(const std::vector<std::string>& arguments, const std::string& argv0,
                           const std::string& tool, const std::string& usage, bool withPlan) {
  std::string file;
  std::string output;
  for (size_t i = 0; i < arguments.size(); ++i) {
    const std::string& arg = arguments[i];
    if (arg == "-o" || arg == "--output") {
      if (i + 1 >= arguments.size()) {
        std::cerr << tool << ": option '" << arg << "' needs an argument\n";
        return 64;
      }
      output = arguments[++i];
      continue;
    }
    if (!arg.empty() && arg[0] == '-') {
      std::cerr << tool << ": unknown option '" << arg << "'\n" << usage;
      return 64;
    }
    if (!file.empty()) {
      std::cerr << tool << ": more than one input file\n" << usage;
      return 64;
    }
    file = arg;
  }
  if (file.empty()) {
    std::cerr << tool << ": no input file\n" << usage;
    return 64;
  }

  Bytecode bytecode;
  if (const int code = compileQueryFile(file, argv0, tool, bytecode); code != 0) return code;

  std::string listing;
  dumpProto(bytecode, listing, withPlan);
  if (output.empty()) {
    std::cout << listing;
    return 0;
  }
  const std::vector<std::uint8_t> bytes(listing.begin(), listing.end());
  if (!writeBinaryFile(output, bytes)) {
    std::cerr << tool << ": cannot write '" << output << "'\n";
    return 74;
  }
  return 0;
}

// The shared half of `--docs-json`, `--annotations-json` and `--emit-ir`: the
// same options, the same input read and the same parse, so the queries cannot
// drift. It is not in an anonymous namespace because `cli_emit.cpp` calls it.
int parseJsonQueryArguments(const std::vector<std::string>& arguments, const std::string& tool,
                            const std::string& usage, std::string& file, std::string& output) {
  for (size_t i = 0; i < arguments.size(); ++i) {
    const std::string& arg = arguments[i];
    if (arg == "-o" || arg == "--output") {
      if (i + 1 >= arguments.size()) {
        std::cerr << tool << ": option '" << arg << "' needs an argument\n";
        return 64;
      }
      output = arguments[++i];
      continue;
    }
    if (!arg.empty() && arg[0] == '-') {
      std::cerr << tool << ": unknown option '" << arg << "'\n" << usage;
      return 64;
    }
    if (!file.empty()) {
      std::cerr << tool << ": more than one input file\n" << usage;
      return 64;
    }
    file = arg;
  }
  if (file.empty()) {
    std::cerr << tool << ": no input file\n" << usage;
    return 64;
  }
  return 0;
}

namespace {

int parseJsonQueryProgram(const std::string& file, const std::string& argv0,
                          const std::string& tool, std::unique_ptr<Parser>& parser,
                          StmtPtr& program) {
  std::string source;
  if (!readSourceFile(file, source)) {
    std::cerr << tool << ": cannot read file '" << file << "'\n";
    return 66;
  }

  std::vector<Token> tokens;
  try {
    tokens = lex(source);
  } catch (const CompileError& error) {
    printCompileError(file, source, error, platformPosix());
    return 65;
  }

  ModuleResolver resolver = resolverFor(file, argv0);
  auto scanners = makeModuleScanners(resolver);
  parser = std::make_unique<Parser>(std::move(tokens), file);
  try {
    installModuleProbes(*parser, scanners);
    program = parser->parseProgram();
  } catch (const CompileError& error) {
    printCompileError(file, source, error, platformPosix());
    return 65;
  }
  if (!program) {
    std::cerr << tool << ": cannot parse '" << file << "'\n";
    return 65;
  }
  return 0;
}

int writeJsonQueryResult(const std::string& json, const std::string& output,
                         const std::string& tool) {
  if (output.empty()) {
    std::cout << json;
    return 0;
  }
  const std::vector<std::uint8_t> bytes(json.begin(), json.end());
  if (!writeBinaryFile(output, bytes)) {
    std::cerr << tool << ": cannot write '" << output << "'\n";
    return 74;
  }
  return 0;
}

}  // namespace

int runDocsCommand(const std::vector<std::string>& arguments, const std::string& argv0,
                   const std::string& tool, const std::string& usage) {
  std::string file;
  std::string output;
  int code = parseJsonQueryArguments(arguments, tool, usage, file, output);
  if (code != 0) return code;
  // An image is a self-documenting input when it was compiled with
  // `--emit-docs`: the model travels in the file, so an installed `.oskc` whose
  // source is gone still renders. A plain image carries no doc text by
  // contract, so the refusal names the flag instead of printing `{}`.
  if (isBytecodeImagePath(file)) {
    std::string bytes;
    if (!readSourceFile(file, bytes)) {
      std::cerr << tool << ": cannot read file '" << file << "'\n";
      return 66;
    }
    Bytecode chunk;
    try {
      chunk = readBytecodeImage(std::vector<std::uint8_t>(bytes.begin(), bytes.end()));
    } catch (const BytecodeIoError& error) {
      std::cerr << tool << ": " << file << ": " << error.what() << '\n';
      return 65;
    }
    if (chunk.docs.empty()) {
      std::cerr << tool << ": " << file
                << ": the image carries no documentation model; compile it with --emit-docs\n";
      return 65;
    }
    return writeJsonQueryResult(chunk.docs, output, tool);
  }
  std::unique_ptr<Parser> parser;
  StmtPtr program;
  code = parseJsonQueryProgram(file, argv0, tool, parser, program);
  if (code != 0) return code;
  return writeJsonQueryResult(
      docsJson(file, *program, parser->declaredInterfaces(), parser->moduleDoc()), output, tool);
}

int runAnnotationsCommand(const std::vector<std::string>& arguments, const std::string& argv0,
                          const std::string& tool, const std::string& usage) {
  std::string file;
  std::string output;
  int code = parseJsonQueryArguments(arguments, tool, usage, file, output);
  if (code != 0) return code;
  std::unique_ptr<Parser> parser;
  StmtPtr program;
  code = parseJsonQueryProgram(file, argv0, tool, parser, program);
  if (code != 0) return code;
  return writeJsonQueryResult(annotationsJson(file, *program, *parser), output, tool);
}

int runListTestsCommand(const std::vector<std::string>& arguments, const std::string& argv0,
                        const std::string& tool, const std::string& usage) {
  std::string file;
  std::string output;
  for (size_t i = 0; i < arguments.size(); ++i) {
    const std::string& arg = arguments[i];
    if (arg == "-o" || arg == "--output") {
      if (i + 1 >= arguments.size()) {
        std::cerr << tool << ": option '" << arg << "' needs an argument\n";
        return 64;
      }
      output = arguments[++i];
      continue;
    }
    if (!arg.empty() && arg[0] == '-') {
      std::cerr << tool << ": unknown option '" << arg << "'\n" << usage;
      return 64;
    }
    if (!file.empty()) {
      std::cerr << tool << ": more than one input file\n" << usage;
      return 64;
    }
    file = arg;
  }
  if (file.empty()) {
    std::cerr << tool << ": no input file\n" << usage;
    return 64;
  }

  std::string source;
  if (!readSourceFile(file, source)) {
    std::cerr << tool << ": cannot read file '" << file << "'\n";
    return 66;
  }

  std::vector<Token> tokens;
  try {
    tokens = lex(source);
  } catch (const CompileError& error) {
    printCompileError(file, source, error, platformPosix());
    return 65;
  }

  StmtPtr program;
  ModuleResolver resolver = resolverFor(file, argv0);
  auto scanners = makeModuleScanners(resolver);
  try {
    Parser parser(std::move(tokens), file);
    installModuleProbes(parser, scanners);
    program = parser.parseProgram();
  } catch (const CompileError& error) {
    printCompileError(file, source, error, platformPosix());
    return 65;
  }

  std::string listing;
  std::unordered_set<std::string> seen;
  const auto* block = program ? std::get_if<BlockStmt>(&program->node) : nullptr;
  if (block != nullptr) {
    for (const StmtPtr& child : block->stmts) {
      if (!child) continue;
      const auto* decl = std::get_if<FnDeclStmt>(&child->node);
      if (decl != nullptr && decl->isTest && seen.insert(decl->name).second) {
        listing += decl->name + "\n";
      }
    }
  }

  if (output.empty()) {
    std::cout << listing;
    return 0;
  }
  const std::vector<std::uint8_t> bytes(listing.begin(), listing.end());
  if (!writeBinaryFile(output, bytes)) {
    std::cerr << tool << ": cannot write '" << output << "'\n";
    return 74;
  }
  return 0;
}


