// Drives `hosts/wasm/oskel_ui.mjs` with a fake Canvas 2D context. The browser
// host is plain JavaScript, so this is the part a Node test can cover: frame
// capture, display-list drawing, the pointer event path and the click result.
'use strict';

const fs = require('fs');

function fail(message) {
  process.stderr.write(`run_wasm_ui_host: ${message}\n`);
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
    clientHeight: 540,
    width: 0,
    height: 0,
    tabIndex: -1,
    getContext: () => ctx,
    addEventListener() {},
    removeEventListener() {},
    classList: { add() {}, remove() {} },
    getBoundingClientRect: () => ({ left: 0, top: 0, width: 760, height: 540 }),
    focus() {},
    setPointerCapture() {},
    releasePointerCapture() {},
  };
  return { canvas, calls };
}

async function main() {
  const file = process.argv[2];
  if (!file) {
    fail('usage: run_wasm_ui_host.cjs <module.wasm>');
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
  if (!calls.some((args) => args[0] === 'Oskel UI in the browser')) {
    fail('the canvas did not receive the title text');
    return;
  }
  const button = commands.find((cmd) => cmd.kind === 'text' && cmd.text === 'Click me');
  if (!button) {
    fail('the display list has no Click me button');
    return;
  }
  const x = button.x + 10;
  const y = button.y - button.size + 5;
  ui.instance.exports.oskelEvent(2, x, y, 0);
  ui.instance.exports.oskelEvent(3, x, y, 0);
  const after = ui.frame();
  const counter = after.find((cmd) =>
    cmd.kind === 'text' && typeof cmd.text === 'string' &&
    cmd.text.startsWith('Clicks:'));
  if (!counter || counter.text !== 'Clicks: 1') {
    fail(`the click did not reach the widget: ${counter && counter.text}`);
    return;
  }
  ui.stop();
  if (!process.exitCode) process.stdout.write('ui host ok\n');
}

main().catch((error) => {
  fail(error && error.stack ? error.stack : String(error));
});
