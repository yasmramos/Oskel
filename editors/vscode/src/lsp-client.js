'use strict';

// A minimal LSP client for `oskel-lsp`. The extension already publishes the
// compiler's stderr diagnostics on save; the server adds a second, live view
// (diagnostics as you type), formatting and completion. It is started by an
// explicit command, not on activation, so a user without the server installed
// keeps the save-time check and never sees a failed process.

const path = require('path');
const { spawn } = require('child_process');

const LANGUAGE = 'oskel';

function rangeFrom(vscode, range) {
  return new vscode.Range(
    range.start.line,
    range.start.character,
    range.end.line,
    range.end.character
  );
}

class LspClient {
  constructor(vscode, binary, workspaceFolder) {
    this.vscode = vscode;
    this.binary = binary;
    this.workspaceFolder = workspaceFolder || null;
    this.process = null;
    this.buffer = Buffer.alloc(0);
    this.nextId = 1;
    this.pending = new Map();
    this.documents = new Map();
    this.disposables = [];
    this.collection = vscode.languages.createDiagnosticCollection('oskel-lsp');
    this.output = vscode.window.createOutputChannel('Oskel Language Server');
  }

  start() {
    return new Promise((resolve, reject) => {
      this.process = spawn(this.binary, ['--stdio'], { stdio: ['pipe', 'pipe', 'pipe'] });
      let settled = false;
      const fail = (error) => {
        if (settled) return;
        settled = true;
        reject(error);
      };
      this.process.on('error', (error) => fail(error));
      this.process.on('exit', (code) => {
        this.output.appendLine(`oskel-lsp exited with ${code}`);
        if (!settled) fail(new Error(`oskel-lsp exited with ${code}`));
      });
      this.process.stdout.on('data', (chunk) => this.onData(chunk));
      this.process.stderr.on('data', (chunk) => this.output.append(chunk.toString()));

      const rootUri = this.workspaceFolder ? this.workspaceFolder.uri.toString() : null;
      this.sendRequest('initialize', {
        processId: process.pid,
        rootUri,
        capabilities: {
          textDocument: {
            synchronization: {},
            formatting: {},
            completion: {},
            signatureHelp: {},
          },
        },
      })
        .then((result) => {
          this.output.appendLine(`connected to ${result.serverInfo ? result.serverInfo.name : 'oskel-lsp'}`);
          this.sendNotification('initialized', {});
          this.registerProviders();
          settled = true;
          resolve();
        })
        .catch(fail);
    });
  }

  registerProviders() {
    const { vscode } = this;
    this.disposables.push(
      vscode.languages.registerDocumentFormattingEditProvider(
        { language: LANGUAGE },
        { provideDocumentFormattingEdits: (document) => this.format(document) }
      ),
      vscode.languages.registerCompletionItemProvider(
        { language: LANGUAGE },
        { provideCompletionItems: (document, position) => this.complete(document, position) },
        '.',
        '@'
      ),
      vscode.languages.registerSignatureHelpProvider(
        { language: LANGUAGE },
        {
          provideSignatureHelp: (document, position) =>
            this.signatureHelp(document, position),
        },
        '(',
        ','
      ),
      vscode.languages.registerHoverProvider(
        { language: LANGUAGE },
        { provideHover: (document, position) => this.hover(document, position) }
      ),
      vscode.languages.registerDefinitionProvider(
        { language: LANGUAGE },
        { provideDefinition: (document, position) => this.definition(document, position) }
      ),
      vscode.languages.registerRenameProvider(
        { language: LANGUAGE },
        {
          provideRenameEdits: (document, position, newName) =>
            this.rename(document, position, newName),
          prepareRename: (document, position) => this.prepareRename(document, position),
        }
      ),
      vscode.workspace.onDidOpenTextDocument((document) => this.didOpen(document)),
      vscode.workspace.onDidChangeTextDocument((event) => this.didChange(event.document)),
      vscode.workspace.onDidSaveTextDocument((document) => this.didSave(document)),
      vscode.workspace.onDidCloseTextDocument((document) => this.didClose(document))
    );
    for (const document of vscode.workspace.textDocuments || []) this.didOpen(document);
  }

  isOskel(document) {
    return document && document.languageId === LANGUAGE;
  }

  didOpen(document) {
    if (!this.isOskel(document) || this.documents.has(document.uri.toString())) return;
    this.documents.set(document.uri.toString(), document.version);
    this.sendNotification('textDocument/didOpen', {
      textDocument: {
        uri: document.uri.toString(),
        languageId: LANGUAGE,
        version: document.version,
        text: document.getText(),
      },
    });
  }

  didChange(document) {
    if (!this.isOskel(document) || !this.documents.has(document.uri.toString())) return;
    this.documents.set(document.uri.toString(), document.version);
    this.sendNotification('textDocument/didChange', {
      textDocument: { uri: document.uri.toString(), version: document.version },
      contentChanges: [{ text: document.getText() }],
    });
  }

  didSave(document) {
    if (!this.isOskel(document) || !this.documents.has(document.uri.toString())) return;
    this.sendNotification('textDocument/didSave', { textDocument: { uri: document.uri.toString() } });
  }

  didClose(document) {
    if (!this.documents.has(document.uri.toString())) return;
    this.documents.delete(document.uri.toString());
    this.sendNotification('textDocument/didClose', { textDocument: { uri: document.uri.toString() } });
    this.collection.delete(document.uri);
  }

  async format(document) {
    const response = await this.sendRequest('textDocument/formatting', {
      textDocument: { uri: document.uri.toString() },
      options: { tabSize: 2, insertSpaces: true },
    });
    if (!Array.isArray(response)) return [];
    const { vscode } = this;
    return response.map(
      (edit) =>
        new vscode.TextEdit(
          new vscode.Range(
            edit.range.start.line,
            edit.range.start.character,
            edit.range.end.line,
            edit.range.end.character
          ),
          edit.newText
        )
    );
  }

  async complete(document, position) {
    const response = await this.sendRequest('textDocument/completion', {
      textDocument: { uri: document.uri.toString() },
      position: { line: position.line, character: position.character },
    });
    if (!response || !Array.isArray(response.items)) return [];
    const { vscode } = this;
    return response.items.map((item) => {
      // LSP numbers the kinds from 1, VS Code from 0.
      const completion = new vscode.CompletionItem(item.label, (item.kind || 1) - 1);
      if (item.detail) completion.detail = item.detail;
      return completion;
    });
  }

  async signatureHelp(document, position) {
    const response = await this.sendRequest('textDocument/signatureHelp', {
      textDocument: { uri: document.uri.toString() },
      position: { line: position.line, character: position.character },
    });
    if (!response || !Array.isArray(response.signatures) || response.signatures.length === 0) {
      return null;
    }
    const { vscode } = this;
    const help = new vscode.SignatureHelp();
    help.signatures = response.signatures.map((signature) => {
      const information = new vscode.SignatureInformation(signature.label);
      information.parameters = (signature.parameters || []).map(
        (parameter) => new vscode.ParameterInformation(parameter.label)
      );
      return information;
    });
    help.activeSignature = response.activeSignature || 0;
    help.activeParameter = response.activeParameter || 0;
    return help;
  }

  async hover(document, position) {
    const response = await this.sendRequest('textDocument/hover', {
      textDocument: { uri: document.uri.toString() },
      position: { line: position.line, character: position.character },
    });
    if (!response || !response.contents) return null;
    const { vscode } = this;
    const contents =
      typeof response.contents === 'string' ? response.contents : response.contents.value;
    const range = response.range ? rangeFrom(vscode, response.range) : undefined;
    return new vscode.Hover(contents, range);
  }

  async definition(document, position) {
    const response = await this.sendRequest('textDocument/definition', {
      textDocument: { uri: document.uri.toString() },
      position: { line: position.line, character: position.character },
    });
    const locations = Array.isArray(response) ? response : response ? [response] : [];
    const { vscode } = this;
    return locations.map(
      (location) =>
        new vscode.Location(
          vscode.Uri.parse(location.uri),
          rangeFrom(vscode, location.range)
        )
    );
  }

  async prepareRename(document, position) {
    const response = await this.sendRequest('textDocument/prepareRename', {
      textDocument: { uri: document.uri.toString() },
      position: { line: position.line, character: position.character },
    });
    if (!response || !response.range) return null;
    return rangeFrom(this.vscode, response.range);
  }

  async rename(document, position, newName) {
    const response = await this.sendRequest('textDocument/rename', {
      textDocument: { uri: document.uri.toString() },
      position: { line: position.line, character: position.character },
      newName,
    });
    if (!response || !response.changes) return null;
    const { vscode } = this;
    const edit = new vscode.WorkspaceEdit();
    for (const [uri, changes] of Object.entries(response.changes)) {
      for (const change of changes) {
        edit.replace(
          vscode.Uri.parse(uri),
          rangeFrom(vscode, change.range),
          change.newText
        );
      }
    }
    return edit;
  }

  sendNotification(method, params) {
    this.write({ jsonrpc: '2.0', method, params });
  }

  sendRequest(method, params) {
    const id = this.nextId++;
    return new Promise((resolve, reject) => {
      this.pending.set(id, { resolve, reject });
      this.write({ jsonrpc: '2.0', id, method, params });
    });
  }

  write(message) {
    if (!this.process || !this.process.stdin.writable) return;
    const body = Buffer.from(JSON.stringify(message), 'utf8');
    this.process.stdin.write(`Content-Length: ${body.length}\r\n\r\n`);
    this.process.stdin.write(body);
  }

  onData(chunk) {
    this.buffer = Buffer.concat([this.buffer, chunk]);
    while (true) {
      const headerEnd = this.buffer.indexOf('\r\n\r\n');
      if (headerEnd === -1) return;
      const header = this.buffer.slice(0, headerEnd).toString('ascii');
      const match = /content-length:\s*(\d+)/i.exec(header);
      if (!match) {
        this.buffer = this.buffer.slice(headerEnd + 4);
        continue;
      }
      const length = Number(match[1]);
      const start = headerEnd + 4;
      if (this.buffer.length < start + length) return;
      const body = this.buffer.slice(start, start + length).toString('utf8');
      this.buffer = this.buffer.slice(start + length);
      let message;
      try {
        message = JSON.parse(body);
      } catch (error) {
        this.output.appendLine(`bad message: ${error.message}`);
        continue;
      }
      this.handleMessage(message);
    }
  }

  handleMessage(message) {
    if (message.id !== undefined && this.pending.has(message.id)) {
      const pending = this.pending.get(message.id);
      this.pending.delete(message.id);
      if (message.error) pending.reject(new Error(message.error.message || 'LSP error'));
      else pending.resolve(message.result);
      return;
    }
    if (message.method === 'textDocument/publishDiagnostics') this.publish(message.params);
  }

  publish(params) {
    if (!params || typeof params.uri !== 'string') return;
    const { vscode } = this;
    const diagnostics = (params.diagnostics || []).map((item) => {
      const range = new vscode.Range(
        item.range.start.line,
        item.range.start.character,
        item.range.end.line,
        item.range.end.character
      );
      const severity = {
        1: vscode.DiagnosticSeverity.Error,
        2: vscode.DiagnosticSeverity.Warning,
        3: vscode.DiagnosticSeverity.Information,
        4: vscode.DiagnosticSeverity.Hint,
      }[item.severity] || vscode.DiagnosticSeverity.Error;
      const diagnostic = new vscode.Diagnostic(range, item.message || '', severity);
      diagnostic.source = item.source || 'oskel';
      return diagnostic;
    });
    this.collection.set(vscode.Uri.parse(params.uri), diagnostics);
  }

  stop() {
    if (!this.process) return;
    try {
      this.write({ jsonrpc: '2.0', id: this.nextId++, method: 'shutdown', params: null });
      this.write({ jsonrpc: '2.0', method: 'exit', params: null });
    } catch (error) {
      // The process is already gone; the kill below is still correct.
    }
    const process = this.process;
    this.process = null;
    setTimeout(() => {
      if (process.exitCode === null) process.kill();
    }, 1000).unref();
    for (const disposable of this.disposables) disposable.dispose();
    this.disposables = [];
    this.collection.dispose();
    this.output.dispose();
  }
}

function resolveLspBinary(vscode) {
  const configured = (vscode.workspace.getConfiguration('oskel.lsp').get('path', '') || '').trim();
  if (configured) return configured;
  const compiler = (vscode.workspace.getConfiguration('oskel.check').get('path', '') || '').trim();
  if (compiler) {
    return path.join(path.dirname(compiler), process.platform === 'win32' ? 'oskel-lsp.exe' : 'oskel-lsp');
  }
  return process.platform === 'win32' ? 'oskel-lsp.exe' : 'oskel-lsp';
}

module.exports = { LspClient, resolveLspBinary };
