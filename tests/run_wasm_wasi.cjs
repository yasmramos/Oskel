// Node CLI that runs an Oskel WebAssembly module through the WASI adapter.
'use strict';

const fs = require('fs');

async function main() {
  const file = process.argv[2];
  if (!file) {
    process.stderr.write('usage: run_wasm_wasi.cjs <module.wasm>\n');
    return 64;
  }
  const bytes = fs.readFileSync(file);
  if (!WebAssembly.validate(bytes)) {
    process.stderr.write(`run_wasm_wasi: '${file}' is not a valid WebAssembly module\n`);
    return 65;
  }
  const { runWasiOskel } = await import('../hosts/wasm/wasi.mjs');
  return runWasiOskel(bytes, { args: process.argv.slice(3) });
}

main().then((code) => {
  process.exitCode = code;
}).catch((error) => {
  process.stderr.write(`run_wasm_wasi: ${error && error.stack ? error.stack : error}\n`);
  process.exitCode = 70;
});
