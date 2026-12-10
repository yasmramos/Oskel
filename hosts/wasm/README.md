# Oskel WebAssembly hosts

A module built with

```bash
oskel build --target wasm32-freestanding-wasm program.oskl -o program.wasm
```

imports the `oskel` namespace only. `oskel_host.mjs` implements that namespace
for any JavaScript runtime with `WebAssembly`, `TextEncoder` and `performance`:

```js
import { runOskel } from './oskel_host.mjs';

const bytes = await (await fetch('program.wasm')).arrayBuffer();
const code = await runOskel(bytes, {
  write(fd, data) { /* fd is 1 or 2, data is a Uint8Array */ },
});
```

The module imports `write`, `exit`, `fail`, `time`, `clock`, `sleep`, `input`,
`argc`, `arg`, `pcall` and the six transcendental functions (`pow`, `sin`,
`cos`, `tan`, `log`, `exp`). The host may override `write`, `exit`, `time`,
`clock`, `sleep`, `args`, `readLine`, `math` and `onRuntimeError`. `args` is
the vector `args()` sees (without the script name); `readLine(prompt)` returns
one line, an empty string for an empty line, and `null` at end of input. The
default `readLine` uses `prompt()` in a browser and reports end of input
elsewhere. `sleep(ms)` blocks synchronously: Node uses `Atomics.wait`, and a
browser main thread, which refuses it, falls back to a clock loop.

- `browser.html` is a minimal browser page. Serve the directory, put a module
  beside it, and open `browser.html?module=program.wasm`.
- `oskel_ui.mjs` is the Canvas 2D host for a `std.ui` program. The module must
  export `oskelFrame(width, height)` and `oskelEvent(kind, a, b, c)`; the host
  draws the `ui.commands` display list and forwards pointer, wheel, keyboard,
  composition and resize events. It computes a damage rectangle and repaints
  only that part; `browser.frame` publishes the focused field's `@@ime` caret
  area, so `imeElement` follows the caret for IME candidate windows.
  Ctrl+C/Ctrl+X write `navigator.clipboard` and Ctrl+V reads it. It renders on demand by default; pass `fps` to `startOskelUi` to
  animate, because each frame allocates in the module's bump arena.
  `browser_ui.html` is its demo page; `examples/ui/browser/main.oskl` and
  `examples/ui/browser/gallery.oskl` are the programs it runs. Add `&embed=1`
  to the page URL to hide the header and let the canvas fill the viewport (the
  screenshot tool uses it), and `&fps=30` to animate a spinner or a timed
  toast. `std.ui.browser` defines the event codes and maps them to the widget
  calls.
- `wasi.mjs` is a Node adapter that implements the streams and clocks through
  `wasi_snapshot_preview1` (`fd_write`, `clock_time_get`) and `input` through
  `fd_read`; it lets WASI call `_start`.
- `../../tests/run_wasm.cjs` and `../../tests/run_wasm_wasi.cjs` are the Node
  CLIs used by the test suite.
