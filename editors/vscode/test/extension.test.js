'use strict';

// Drives `extension.js` end to end against the real compiler, with `vscode`
// replaced by a recording stub (`test/support/vscode-stub.js`).
//
// The parser tests cover the text; these cover the wiring, which is where the
// save race and the swallowed rejection lived and where nothing used to run.
//
// `OSKEL_BINARY` is set by `tests/check_vscode_diagnostics.cmake` to the built
// `oskel`. Without it the file skips: the compiler is not a dependency of a
// plain `node --test` run, and a test that silently passes without checking
// anything is worse than one that says it skipped.

const test = require('node:test');
const assert = require('node:assert');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const { makeVscode, loadExtension } = require('./support/vscode-stub.js');

const BINARY = process.env.OSKEL_BINARY || '';
const skip = BINARY ? false : 'OSKEL_BINARY is not set; the compiler is not available';

function tempDir() {
  return fs.mkdtempSync(path.join(os.tmpdir(), 'oskel-ext-'));
}

function documentFor(file) {
  return {
    languageId: 'oskel',
    isDirty: false,
    uri: { scheme: 'file', fsPath: file, toString: () => `file://${file}` },
    getText: () => fs.readFileSync(file, 'utf8'),
    save: async () => {},
  };
}

// The extension checks asynchronously and its save handler is not awaited by the
// caller, so a test waits for the publication rather than for a fixed delay.
async function until(predicate, what) {
  const deadline = Date.now() + 10000;
  while (Date.now() < deadline) {
    if (predicate()) return;
    await new Promise((resolve) => setTimeout(resolve, 10));
  }
  throw new Error(`timed out waiting for ${what}`);
}

function latest(state) {
  return state.diagnostics[state.diagnostics.length - 1];
}

// Boots the extension with a given configuration and returns the pieces a test
// needs. `subscriptions` is recorded so `deactivate` can be exercised too.
function boot(config) {
  const { vscode, state } = makeVscode();
  state.config = Object.assign({ path: BINARY }, config);
  const extension = loadExtension(vscode);
  const subscriptions = [];
  extension.activate({ subscriptions });
  const command = (id) => state.commands.find((entry) => entry.id === id).fn;
  return { vscode, state, extension, subscriptions, command };
}

test('publishes an error at the line and column the compiler named', { skip }, async () => {
  const dir = tempDir();
  const file = path.join(dir, 'bad.oskl');
  fs.writeFileSync(file, 'fn main(): void {\n  var x: int = "no";\n}\n');
  const { vscode, state, command } = boot({});

  vscode.window.activeTextEditor = { document: documentFor(file) };
  await command('oskel.checkFile')();

  const published = latest(state);
  assert.strictEqual(published.list.length, 1);
  const [diagnostic] = published.list;
  assert.strictEqual(diagnostic.message, "cannot assign 'string' to 'int' in 'x'");
  assert.strictEqual(diagnostic.severity, vscode.DiagnosticSeverity.Error);
  assert.strictEqual(diagnostic.source, 'oskel');
  // The compiler is 1-based, the editor 0-based.
  assert.deepStrictEqual(
    [diagnostic.range.start.line, diagnostic.range.start.character],
    [1, 15]
  );
  fs.rmSync(dir, { recursive: true, force: true });
});

test('publishes a warning as a warning on a run that exits 0', { skip }, async () => {
  const dir = tempDir();
  const file = path.join(dir, 'warn.oskl');
  // The overflow warning is emitted for a top-level `const` only; a `const`
  // inside a function is folded without it.
  fs.writeFileSync(file, 'const N = 9223372036854775807 + 1;\nfn main(): void {\n  print(N);\n}\n');
  const { vscode, state, command } = boot({});

  vscode.window.activeTextEditor = { document: documentFor(file) };
  await command('oskel.checkFile')();

  const published = latest(state);
  assert.strictEqual(published.list.length, 1);
  assert.strictEqual(published.list[0].severity, vscode.DiagnosticSeverity.Warning);
  assert.match(published.list[0].message, /integer overflow/);
  fs.rmSync(dir, { recursive: true, force: true });
});

test('publishes an empty list for a clean file', { skip }, async () => {
  const dir = tempDir();
  const file = path.join(dir, 'clean.oskl');
  fs.writeFileSync(file, 'fn main(): void {\n  print("hi");\n}\n');
  const { vscode, state, command } = boot({});

  vscode.window.activeTextEditor = { document: documentFor(file) };
  await command('oskel.checkFile')();

  assert.deepStrictEqual(latest(state).list, []);
  fs.rmSync(dir, { recursive: true, force: true });
});

test('a missing compiler reports it once instead of silently passing', async () => {
  const dir = tempDir();
  const file = path.join(dir, 'a.oskl');
  fs.writeFileSync(file, 'fn main() {}\n');
  const { vscode, state, command } = boot({ path: path.join(dir, 'no-such-oskel') });

  vscode.window.activeTextEditor = { document: documentFor(file) };
  await command('oskel.checkFile')();

  assert.strictEqual(state.messages.length, 1);
  assert.match(state.messages[0].message, /cannot run/);
  assert.match(state.messages[0].message, /oskel\.check\.path/);
  // A missing binary must not leave the previous run's squiggles behind.
  assert.deepStrictEqual(latest(state).list, []);
  fs.rmSync(dir, { recursive: true, force: true });
});

test('a disabled check publishes nothing', { skip }, async () => {
  const dir = tempDir();
  const file = path.join(dir, 'a.oskl');
  fs.writeFileSync(file, 'fn main() {\n  var x: int = "no";\n}\n');
  const { vscode, state, command } = boot({ enable: false });

  vscode.window.activeTextEditor = { document: documentFor(file) };
  await command('oskel.checkFile')();

  assert.deepStrictEqual(latest(state).list, []);
  fs.rmSync(dir, { recursive: true, force: true });
});

test('a document that is not Oskel is ignored', { skip }, async () => {
  const dir = tempDir();
  const file = path.join(dir, 'a.txt');
  fs.writeFileSync(file, 'not oskel\n');
  const { vscode, state, command } = boot({});

  const document = documentFor(file);
  document.languageId = 'plaintext';
  vscode.window.activeTextEditor = { document };
  await command('oskel.checkFile')();

  assert.strictEqual(state.diagnostics.length, 0);
  fs.rmSync(dir, { recursive: true, force: true });
});

test('onSave false leaves a save unchecked', { skip }, async () => {
  const dir = tempDir();
  const file = path.join(dir, 'a.oskl');
  fs.writeFileSync(file, 'fn main() {\n  var x: int = "no";\n}\n');
  const { state } = boot({ onSave: false });

  state.handlers.save(documentFor(file));
  await new Promise((resolve) => setTimeout(resolve, 400));

  assert.strictEqual(state.diagnostics.length, 0);
  fs.rmSync(dir, { recursive: true, force: true });
});

test('a save publishes the diagnostics', { skip }, async () => {
  const dir = tempDir();
  const file = path.join(dir, 'a.oskl');
  fs.writeFileSync(file, 'fn main() {\n  var x: int = "no";\n}\n');
  const { state } = boot({});

  state.handlers.save(documentFor(file));
  await until(() => state.diagnostics.length > 0, 'the save check to publish');

  assert.strictEqual(latest(state).list.length, 1);
  fs.rmSync(dir, { recursive: true, force: true });
});

test('three rapid saves publish once, from the newest content', { skip }, async () => {
  const dir = tempDir();
  const file = path.join(dir, 'a.oskl');
  fs.writeFileSync(file, 'fn main() {\n  var x: int = "no";\n}\n');
  const { state } = boot({});

  const document = documentFor(file);
  state.handlers.save(document);
  state.handlers.save(document);
  state.handlers.save(document);
  await until(() => state.diagnostics.length > 0, 'the save check to publish');
  await new Promise((resolve) => setTimeout(resolve, 300));

  // A superseded check must not publish: three checks for the same document
  // would leave three competing results, and the last one to finish wins.
  assert.strictEqual(state.diagnostics.length, 1);
  assert.strictEqual(latest(state).list.length, 1);
  fs.rmSync(dir, { recursive: true, force: true });
});

test('closing a file drops its diagnostics', { skip }, async () => {
  const dir = tempDir();
  const file = path.join(dir, 'a.oskl');
  fs.writeFileSync(file, 'fn main() {\n  var x: int = "no";\n}\n');
  const { vscode, state, command } = boot({});

  vscode.window.activeTextEditor = { document: documentFor(file) };
  await command('oskel.checkFile')();
  assert.strictEqual(latest(state).list.length, 1);

  state.handlers.close(documentFor(file));
  assert.deepStrictEqual(latest(state).list, []);
  fs.rmSync(dir, { recursive: true, force: true });
});

test('the clear command empties the collection', { skip }, async () => {
  const dir = tempDir();
  const file = path.join(dir, 'a.oskl');
  fs.writeFileSync(file, 'fn main() {\n  var x: int = "no";\n}\n');
  const { vscode, state, command } = boot({});

  vscode.window.activeTextEditor = { document: documentFor(file) };
  await command('oskel.checkFile')();
  await command('oskel.clearDiagnostics')();

  assert.strictEqual(latest(state).uri, '*');
  assert.deepStrictEqual(latest(state).list, []);
  fs.rmSync(dir, { recursive: true, force: true });
});

test('a check with no active editor does not throw', { skip }, async () => {
  const { vscode, state, command } = boot({});

  vscode.window.activeTextEditor = undefined;
  await command('oskel.checkFile')();

  assert.strictEqual(state.diagnostics.length, 0);
  assert.deepStrictEqual(state.messages, []);
});

test('deactivate disposes without throwing', { skip }, async () => {
  const { extension, subscriptions } = boot({});
  for (const entry of subscriptions) assert.strictEqual(typeof entry.dispose, 'function');
  extension.deactivate();
});
