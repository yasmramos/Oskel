'use strict';

// `src/lsp-client.js` is the editor half of completion: it forwards the cursor
// to `oskel-lsp` and turns the reply into VS Code `CompletionItem`s. The kind
// numbering differs (LSP starts at 1, VS Code at 0), so a wrong mapping would
// show a variable as a method. These tests drive the client with the recording
// stub instead of a real server.

const test = require('node:test');
const assert = require('node:assert');

const { makeVscode } = require('./support/vscode-stub.js');
const { LspClient } = require('../src/lsp-client.js');

function document(uri) {
  return { languageId: 'oskel', uri: { toString: () => uri }, version: 1, getText: () => '' };
}

test('completion maps the LSP kinds to VS Code kinds', async () => {
  const { vscode } = makeVscode();
  const client = new LspClient(vscode, 'oskel-lsp', null);
  client.sendRequest = async (method, params) => {
    assert.equal(method, 'textDocument/completion');
    assert.equal(params.textDocument.uri, 'file:///a.oskl');
    assert.deepEqual(params.position, { line: 3, character: 5 });
    return {
      isIncomplete: false,
      items: [
        { label: 'total', kind: 6, detail: 'int' },
        { label: 'print', kind: 3, detail: 'builtin' },
      ],
    };
  };

  const items = await client.complete(document('file:///a.oskl'), { line: 3, character: 5 });
  assert.equal(items.length, 2);
  assert.equal(items[0].label, 'total');
  assert.equal(items[0].kind, 5);
  assert.equal(items[0].detail, 'int');
  assert.equal(items[1].label, 'print');
  assert.equal(items[1].kind, 2);
});

test('completion registers the . and @ triggers', () => {
  const { vscode, state } = makeVscode();
  const client = new LspClient(vscode, 'oskel-lsp', null);
  client.registerProviders();
  assert.equal(state.completionProviders.length, 1);
  assert.deepEqual(state.completionProviders[0].triggers, ['.', '@']);
  assert.equal(state.completionProviders[0].selector.language, 'oskel');
  for (const disposable of client.disposables) disposable.dispose();
});

test('completion tolerates a server without items', async () => {
  const { vscode } = makeVscode();
  const client = new LspClient(vscode, 'oskel-lsp', null);
  client.sendRequest = async () => ({ isIncomplete: false });
  assert.deepEqual(await client.complete(document('file:///a.oskl'), { line: 0, character: 0 }), []);
});
