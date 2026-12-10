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

test('signature help maps labels, parameters and the active parameter', async () => {
  const { vscode } = makeVscode();
  const client = new LspClient(vscode, 'oskel-lsp', null);
  client.sendRequest = async (method, params) => {
    assert.equal(method, 'textDocument/signatureHelp');
    assert.deepEqual(params.position, { line: 4, character: 6 });
    return {
      signatures: [
        {
          label: 'fn add(left: int, right: int): int',
          parameters: [{ label: 'left: int' }, { label: 'right: int' }],
        },
      ],
      activeSignature: 0,
      activeParameter: 1,
    };
  };
  const help = await client.signatureHelp(document('file:///a.oskl'), {
    line: 4,
    character: 6,
  });
  assert.ok(help instanceof vscode.SignatureHelp);
  assert.equal(help.signatures.length, 1);
  assert.equal(help.signatures[0].label, 'fn add(left: int, right: int): int');
  assert.deepEqual(
    help.signatures[0].parameters.map((parameter) => parameter.label),
    ['left: int', 'right: int']
  );
  assert.equal(help.activeParameter, 1);
});

test('signature help tolerates a server without signatures', async () => {
  const { vscode } = makeVscode();
  const client = new LspClient(vscode, 'oskel-lsp', null);
  client.sendRequest = async () => ({ signatures: [] });
  assert.equal(
    await client.signatureHelp(document('file:///a.oskl'), { line: 0, character: 0 }),
    null
  );
});

test('hover maps the server markdown and range', async () => {
  const { vscode } = makeVscode();
  const client = new LspClient(vscode, 'oskel-lsp', null);
  client.sendRequest = async (method, params) => {
    assert.equal(method, 'textDocument/hover');
    assert.deepEqual(params.position, { line: 2, character: 3 });
    return {
      contents: { kind: 'markdown', value: '```oskel\nlocal total: int\n```' },
      range: { start: { line: 2, character: 2 }, end: { line: 2, character: 7 } },
    };
  };
  const hover = await client.hover(document('file:///a.oskl'), { line: 2, character: 3 });
  assert.ok(hover instanceof vscode.Hover);
  assert.match(hover.contents, /local total: int/);
  assert.equal(hover.range.start.character, 2);
});

test('definition maps the server location', async () => {
  const { vscode } = makeVscode();
  const client = new LspClient(vscode, 'oskel-lsp', null);
  client.sendRequest = async (method) => {
    assert.equal(method, 'textDocument/definition');
    return [
      {
        uri: 'file:///a.oskl',
        range: { start: { line: 4, character: 3 }, end: { line: 4, character: 9 } },
      },
    ];
  };
  const locations = await client.definition(document('file:///a.oskl'), {
    line: 0,
    character: 0,
  });
  assert.equal(locations.length, 1);
  assert.ok(locations[0] instanceof vscode.Location);
  assert.equal(locations[0].uri.toString(), 'file:///a.oskl');
  assert.equal(locations[0].range.start.line, 4);
});

test('rename prepares a range and maps the workspace edit', async () => {
  const { vscode } = makeVscode();
  const client = new LspClient(vscode, 'oskel-lsp', null);
  const requested = [];
  client.sendRequest = async (method, params) => {
    requested.push({ method, params });
    if (method === 'textDocument/prepareRename') {
      return {
        range: { start: { line: 1, character: 2 }, end: { line: 1, character: 7 } },
        placeholder: 'total',
      };
    }
    assert.equal(method, 'textDocument/rename');
    assert.equal(params.newName, 'sum');
    return {
      changes: {
        'file:///a.oskl': [
          {
            range: { start: { line: 1, character: 2 }, end: { line: 1, character: 7 } },
            newText: 'sum',
          },
        ],
      },
    };
  };
  const position = { line: 1, character: 3 };
  const range = await client.prepareRename(document('file:///a.oskl'), position);
  assert.ok(range instanceof vscode.Range);
  assert.equal(range.end.character, 7);
  const edit = await client.rename(document('file:///a.oskl'), position, 'sum');
  assert.ok(edit instanceof vscode.WorkspaceEdit);
  assert.equal(edit.edits.length, 1);
  assert.equal(edit.edits[0].newText, 'sum');
  assert.equal(requested.length, 2);
});

test('navigation providers are registered', () => {
  const { vscode, state } = makeVscode();
  const client = new LspClient(vscode, 'oskel-lsp', null);
  client.registerProviders();
  assert.equal(state.hoverProviders.length, 1);
  assert.equal(state.definitionProviders.length, 1);
  assert.equal(state.renameProviders.length, 1);
  assert.equal(state.signatureHelpProviders.length, 1);
  assert.deepEqual(state.signatureHelpProviders[0].triggers, ['(', ',']);
  assert.equal(state.hoverProviders[0].selector.language, 'oskel');
  for (const disposable of client.disposables) disposable.dispose();
});
