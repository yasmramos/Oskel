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
- `wasi.mjs` is a Node adapter that implements the streams and clocks through
  `wasi_snapshot_preview1` (`fd_write`, `clock_time_get`) and `input` through
  `fd_read`; it lets WASI call `_start`.
- `../../tests/run_wasm.cjs` and `../../tests/run_wasm_wasi.cjs` are the Node
  CLIs used by the test suite.
