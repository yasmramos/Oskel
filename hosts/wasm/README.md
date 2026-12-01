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

The module imports `write`, `exit`, `fail`, `time`, `clock`, `pcall` and the
six transcendental functions (`pow`, `sin`, `cos`, `tan`, `log`, `exp`). The
host may override `write`, `exit`, `time`, `clock`, `math` and
`onRuntimeError`.

- `browser.html` is a minimal browser page. Serve the directory, put a module
  beside it, and open `browser.html?module=program.wasm`.
- `wasi.mjs` is a Node adapter that implements the streams and clocks through
  `wasi_snapshot_preview1` (`fd_write`, `clock_time_get`) and lets WASI call
  `_start`.
- `../../tests/run_wasm.cjs` and `../../tests/run_wasm_wasi.cjs` are the Node
  CLIs used by the test suite.
