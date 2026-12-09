// Drives `hosts/wasm/oskel_ui.mjs` with a fake Canvas 2D context. The browser
// host is plain JavaScript, so this is the part a Node test can cover: frame
// capture, display-list drawing, damage clipping, the pointer event path, the
// clipboard protocol and IME composition.
'use strict';

const fs = require('fs');

function fail(message) {
  process.stderr.write(`run_wasm_ui_host: ${message}\n`);
  process.exitCode = 1;
}

function fakeTarget(extra = {}) {
  const listeners = new Map();
  return Object.assign({
    addEventListener(type, handler) {
      if (!listeners.has(type)) listeners.set(type, []);
      listeners.get(type).push(handler);
    },
    removeEventListener(type, handler) {
      const list = listeners.get(type);
      if (!list) return;
      const index = list.indexOf(handler);
      if (index >= 0) list.splice(index, 1);
    },
    dispatch(type, event = {}) {
      for (const handler of listeners.get(type) ?? []) handler(event);
    },
  }, extra);
}

function fakeCanvas() {
  const calls = [];
  const clearRects = [];
  const ctx = new Proxy({}, {
    get(target, key) {
      if (key in target) return target[key];
      return (...args) => {
        if (key === 'fillText') calls.push(args);
        if (key === 'clearRect') clearRects.push(args);
      };
    },
    set(target, key, value) {
      target[key] = value;
      return true;
    },
  });
  const canvas = fakeTarget({
    clientWidth: 760,
    clientHeight: 540,
    width: 0,
    height: 0,
    tabIndex: -1,
    getContext: () => ctx,
    classList: { add() {}, remove() {} },
    getBoundingClientRect: () => ({ left: 0, top: 0, width: 760, height: 540 }),
    focus() {},
    setPointerCapture() {},
    releasePointerCapture() {},
  });
  return { canvas, calls, clearRects };
}

async function main() {
  const file = process.argv[2];
  if (!file) {
    fail('usage: run_wasm_ui_host.cjs <module.wasm>');
    return;
  }
  const { canvas, calls, clearRects } = fakeCanvas();
  const ime = fakeTarget({ focus() {}, value: '', style: {} });
  let copied = '';
  const clipboard = {
    writeText: async (text) => { copied = text; },
    readText: async () => 'X',
  };
  global.window = { devicePixelRatio: 1 };
  global.requestAnimationFrame = () => 1;
  global.cancelAnimationFrame = () => {};
  const { startOskelUi, EVENT, MOD } = await import('../hosts/wasm/oskel_ui.mjs');
  const ui = await startOskelUi(fs.readFileSync(file), {
    canvas,
    imeElement: ime,
    clipboard,
    observe: false,
    onError: (message) => fail(message),
  });
  const commands = ui.frame();
  if (!Array.isArray(commands) || commands.length === 0) {
    fail('oskelFrame returned no commands');
    return;
  }
  if (ui.lastDamage.length !== 0) {
    fail(`an unchanged frame should have no damage: ${ui.lastDamage}`);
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
  ui.sendEvent(EVENT.POINTER_DOWN, x, y);
  ui.sendEvent(EVENT.POINTER_UP, x, y);
  const after = ui.frame();
  const counter = after.find((cmd) =>
    cmd.kind === 'text' && typeof cmd.text === 'string' &&
    cmd.text.startsWith('Clicks:'));
  if (!counter || counter.text !== 'Clicks: 1') {
    fail(`the click did not reach the widget: ${counter && counter.text}`);
    return;
  }
  // The first click inserts a focus ring, which shifts the display list and
  // therefore repaints the whole frame. A second click only changes the
  // counter text, so it must produce a small damage rectangle.
  ui.sendEvent(EVENT.POINTER_DOWN, x, y);
  ui.sendEvent(EVENT.POINTER_UP, x, y);
  const second = ui.frame();
  const secondCounter = second.find((cmd) =>
    cmd.kind === 'text' && typeof cmd.text === 'string' &&
    cmd.text.startsWith('Clicks:'));
  if (!secondCounter || secondCounter.text !== 'Clicks: 2') {
    fail(`the second click did not reach the widget: ${secondCounter && secondCounter.text}`);
    return;
  }
  if (ui.lastDamage.length === 0 ||
      (ui.lastDamage[2] === 760 && ui.lastDamage[3] === 540)) {
    fail(`the second click should repaint a damage rectangle: ${ui.lastDamage}`);
    return;
  }
  const lastClear = clearRects[clearRects.length - 1];
  if (!lastClear || lastClear[2] >= 760 || lastClear[3] >= 540) {
    fail(`the second click did not clip to a damage rectangle: ${lastClear}`);
    return;
  }

  // Ctrl+A then Ctrl+C publishes the selected field text for the host.
  const field = after.find((cmd) => cmd.kind === 'text' && cmd.text === 'Oskel');
  if (!field) {
    fail('the display list has no name field text');
    return;
  }
  ui.sendEvent(EVENT.POINTER_DOWN, field.x + 10, field.y - field.size + 5);
  ui.sendEvent(EVENT.POINTER_UP, field.x + 10, field.y - field.size + 5);
  ui.sendEvent(EVENT.KEY_DOWN, 65, MOD.CTRL);
  ui.sendEvent(EVENT.KEY_DOWN, 67, MOD.CTRL);
  await Promise.resolve();
  if (copied !== 'Oskel') {
    fail(`Ctrl+C did not copy the field: ${JSON.stringify(copied)}`);
    return;
  }

  // Ctrl+V is asynchronous in the host: readText returns X and the text
  // protocol inserts it in one onChange call.
  await ui.paste();
  const pasted = ui.frame();
  if (!pasted.some((cmd) => cmd.kind === 'text' && cmd.text === 'X')) {
    fail('the pasted text did not reach the field');
    return;
  }
  if (!ui.imeArea || ui.imeArea.length !== 5 || ui.imeArea[4] <= 0) {
    fail(`the frame did not publish the caret area: ${ui.imeArea}`);
    return;
  }
  const [areaX, , , , caret] = ui.imeArea;
  if (ime.style.left !== `${areaX + caret}px`) {
    fail(`the IME overlay did not move to the caret: ${ime.style.left}`);
    return;
  }

  // An IME preview changes the display list without changing the value; the
  // commit inserts the composed text.
  ime.dispatch('compositionstart');
  ime.dispatch('compositionupdate', { data: '日' });
  const preview = ui.frame();
  if (!preview.some((cmd) =>
    cmd.kind === 'text' && typeof cmd.text === 'string' &&
    cmd.text.includes('X') && cmd.text.includes('日'))) {
    fail('the IME preview did not reach the field');
    return;
  }
  ime.dispatch('compositionend', { data: '日本' });
  const committed = ui.frame();
  if (!committed.some((cmd) => cmd.kind === 'text' && cmd.text === 'X日本')) {
    fail('the IME commit did not insert the text');
    return;
  }

  // A surrogate pair is one code point and must survive the key path too.
  canvas.dispatch('keydown', {
    key: '😀', ctrlKey: false, metaKey: false, altKey: false, shiftKey: false,
    isComposing: false, preventDefault() {},
  });
  const emoji = ui.frame();
  if (!emoji.some((cmd) =>
    cmd.kind === 'text' && typeof cmd.text === 'string' &&
    cmd.text.includes('😀'))) {
    fail('the surrogate-pair key did not reach the field');
    return;
  }
  ui.stop();
  if (!process.exitCode) process.stdout.write('ui host ok\n');
}

main().catch((error) => {
  fail(error && error.stack ? error.stack : String(error));
});
