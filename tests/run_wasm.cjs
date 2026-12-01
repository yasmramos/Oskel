// Node CLI for an Oskel WebAssembly module. The reusable host lives in
// `hosts/wasm/oskel_host.mjs`; this file only maps its streams to Node.
'use strict';

const fs = require('fs');

async function main() {
  const file = process.argv[2];
  if (!file) {
    process.stderr.write('usage: run_wasm.cjs <module.wasm>\n');
    return 64;
  }
  let bytes;
  try {
    bytes = fs.readFileSync(file);
  } catch (error) {
    process.stderr.write(`run_wasm: cannot read '${file}': ${error.message}\n`);
    return 66;
  }
  if (!WebAssembly.validate(bytes)) {
    process.stderr.write(`run_wasm: '${file}' is not a valid WebAssembly module\n`);
    return 65;
  }
  const { runOskel } = await import('../hosts/wasm/oskel_host.mjs');
  return runOskel(bytes, {
    write(fd, data) {
      (fd === 2 ? process.stderr : process.stdout).write(data);
    },
  });
}

main().then((code) => {
  process.exitCode = code;
}).catch((error) => {
  process.stderr.write(`run_wasm: ${error && error.stack ? error.stack : error}\n`);
  process.exitCode = 70;
});
