'use strict';

// A minimal stand-in for the `vscode` module, enough to load and drive
// `extension.js` under `node --test`.
//
// The extension imports `vscode`, which exists only inside a running editor, so
// it used to be syntax-checked and never executed — which is where its defects
// lived. This stub records what the extension publishes instead of rendering it,
// so a test can assert on the diagnostics the user would see.
//
// It deliberately implements only the surface `extension.js` uses. A new API
// call in the extension fails here with a TypeError rather than passing
// silently against an over-general fake.

const Module = require('node:module');

function makeVscode() {
  const state = {
    diagnostics: [],
    messages: [],
    commands: [],
    handlers: {},
    executedCommands: [],
    config: {},
    completionProviders: [],
    formattingProviders: [],
    hoverProviders: [],
    definitionProviders: [],
    renameProviders: [],
    signatureHelpProviders: [],
  };

  class Position {
    constructor(line, character) {
      this.line = line;
      this.character = character;
    }
  }

  class Range {
    constructor(startLine, startCharacter, endLine, endCharacter) {
      this.start = new Position(startLine, startCharacter);
      this.end = new Position(endLine, endCharacter);
    }
  }

  class Diagnostic {
    constructor(range, message, severity) {
      this.range = range;
      this.message = message;
      this.severity = severity;
    }
  }

  class TextEdit {
    constructor(range, newText) {
      this.range = range;
      this.newText = newText;
    }
  }

  class CompletionItem {
    constructor(label, kind) {
      this.label = label;
      this.kind = kind;
    }
  }

  class Hover {
    constructor(contents, range) {
      this.contents = contents;
      this.range = range;
    }
  }

  class Location {
    constructor(uri, range) {
      this.uri = uri;
      this.range = range;
    }
  }

  class ParameterInformation {
    constructor(label) {
      this.label = label;
    }
  }

  class SignatureInformation {
    constructor(label, documentation) {
      this.label = label;
      this.documentation = documentation;
      this.parameters = [];
    }
  }

  class SignatureHelp {
    constructor() {
      this.signatures = [];
      this.activeSignature = 0;
      this.activeParameter = 0;
    }
  }

  class WorkspaceEdit {
    constructor() {
      this.edits = [];
    }

    replace(uri, range, newText) {
      this.edits.push({ uri, range, newText });
    }
  }

  const vscode = {
    Range,
    Diagnostic,
    TextEdit,
    CompletionItem,
    Hover,
    Location,
    WorkspaceEdit,
    ParameterInformation,
    SignatureInformation,
    SignatureHelp,
    Uri: {
      parse(value) {
        return { toString: () => value, fsPath: value };
      },
    },
    DiagnosticSeverity: { Error: 0, Warning: 1, Information: 2, Hint: 3 },
    window: {
      activeTextEditor: undefined,
      showErrorMessage(message) {
        state.messages.push({ kind: 'error', message });
        return Promise.resolve(undefined);
      },
      showWarningMessage(message) {
        state.messages.push({ kind: 'warning', message });
        return Promise.resolve(undefined);
      },
      createOutputChannel() {
        return { append() {}, appendLine() {}, dispose() {} };
      },
    },
    workspace: {
      workspaceFolders: undefined,
      textDocuments: [],
      getConfiguration() {
        return { get: (key, fallback) => (key in state.config ? state.config[key] : fallback) };
      },
      onDidOpenTextDocument(fn) {
        state.handlers.open = fn;
        return { dispose() {} };
      },
      onDidChangeTextDocument(fn) {
        state.handlers.change = fn;
        return { dispose() {} };
      },
      onDidSaveTextDocument(fn) {
        state.handlers.save = fn;
        return { dispose() {} };
      },
      onDidCloseTextDocument(fn) {
        state.handlers.close = fn;
        return { dispose() {} };
      },
      onDidChangeConfiguration(fn) {
        state.handlers.config = fn;
        return { dispose() {} };
      },
    },
    languages: {
      createDiagnosticCollection() {
        return {
          set(uri, list) {
            state.diagnostics.push({ uri: uri.toString(), list });
          },
          delete(uri) {
            state.diagnostics.push({ uri: uri.toString(), list: [] });
          },
          clear() {
            state.diagnostics.push({ uri: '*', list: [] });
          },
          dispose() {},
        };
      },
      registerDocumentFormattingEditProvider(selector, provider) {
        state.formattingProviders.push({ selector, provider });
        return { dispose() {} };
      },
      registerCompletionItemProvider(selector, provider, ...triggers) {
        state.completionProviders.push({ selector, provider, triggers });
        return { dispose() {} };
      },
      registerHoverProvider(selector, provider) {
        state.hoverProviders.push({ selector, provider });
        return { dispose() {} };
      },
      registerDefinitionProvider(selector, provider) {
        state.definitionProviders.push({ selector, provider });
        return { dispose() {} };
      },
      registerRenameProvider(selector, provider) {
        state.renameProviders.push({ selector, provider });
        return { dispose() {} };
      },
      registerSignatureHelpProvider(selector, provider, ...triggers) {
        state.signatureHelpProviders.push({ selector, provider, triggers });
        return { dispose() {} };
      },
    },
    commands: {
      registerCommand(id, fn) {
        state.commands.push({ id, fn });
        return { dispose() {} };
      },
      executeCommand(id) {
        state.executedCommands.push(id);
        return Promise.resolve();
      },
    },
  };

  return { vscode, state };
}

// Loads `extension.js` with `vscode` replaced. The real `Module._load` is
// restored even if the require throws, or a later test would inherit the stub.
function loadExtension(vscode) {
  const original = Module._load;
  Module._load = function (request, ...rest) {
    if (request === 'vscode') return vscode;
    return original.call(this, request, ...rest);
  };
  try {
    const entry = require.resolve('../../extension.js');
    delete require.cache[entry];
    return require(entry);
  } finally {
    Module._load = original;
  }
}

module.exports = { makeVscode, loadExtension };
