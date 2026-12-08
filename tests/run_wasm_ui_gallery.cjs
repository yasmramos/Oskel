// Drives the browser gallery through `hosts/wasm/oskel_ui.mjs` with a fake
// Canvas 2D context. The gallery mirrors the native application-widget demo;
// this check covers its display list and the button that opens the modal.
'use strict';

const fs = require('fs');

function fail(message) {
  process.stderr.write(`run_wasm_ui_gallery: ${message}\n`);
  process.exitCode = 1;
}

function fakeCanvas() {
  const calls = [];
  const ctx = new Proxy({}, {
    get(target, key) {
      if (key in target) return target[key];
      return (...args) => {
        if (key === 'fillText') calls.push(args);
      };
    },
    set(target, key, value) {
      target[key] = value;
      return true;
    },
  });
  const canvas = {
    clientWidth: 760,
    clientHeight: 600,
    width: 0,
    height: 0,
    tabIndex: -1,
    getContext: () => ctx,
    addEventListener() {},
    removeEventListener() {},
    classList: { add() {}, remove() {} },
    getBoundingClientRect: () => ({ left: 0, top: 0, width: 760, height: 600 }),
    focus() {},
    setPointerCapture() {},
    releasePointerCapture() {},
  };
  return { canvas, calls };
}

function textCommand(commands, text) {
  return commands.find((cmd) => cmd.kind === 'text' && cmd.text === text);
}

async function main() {
  const file = process.argv[2];
  if (!file) {
    fail('usage: run_wasm_ui_gallery.cjs <module.wasm>');
    return;
  }
  const { canvas, calls } = fakeCanvas();
  global.window = { devicePixelRatio: 1 };
  global.requestAnimationFrame = () => 1;
  global.cancelAnimationFrame = () => {};
  const { startOskelUi } = await import('../hosts/wasm/oskel_ui.mjs');
  const ui = await startOskelUi(fs.readFileSync(file), {
    canvas,
    observe: false,
    onError: (message) => fail(message),
  });
  const commands = ui.frame();
  if (!Array.isArray(commands) || commands.length === 0) {
    fail('oskelFrame returned no commands');
    return;
  }
  if (!calls.some((args) => args[0] === 'Application widgets')) {
    fail('the canvas did not receive the gallery title');
    return;
  }
  const button = textCommand(commands, 'Open dialog');
  if (!button) {
    fail('the display list has no Open dialog button');
    return;
  }
  const x = button.x + 10;
  const y = button.y - button.size + 5;
  ui.instance.exports.oskelEvent(2, x, y, 0);
  ui.instance.exports.oskelEvent(3, x, y, 0);
  const after = ui.frame();
  if (!textCommand(after, 'Rename item')) {
    fail('the dialog did not open after the button click');
    return;
  }
  if (!textCommand(after, 'Choose a workspace for this component.')) {
    fail('the dialog body is missing');
    return;
  }
  ui.stop();
  if (!process.exitCode) process.stdout.write('ui host ok\n');
}

main().catch((error) => {
  fail(error && error.stack ? error.stack : String(error));
});
