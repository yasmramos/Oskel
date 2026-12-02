// Node CLI for an Oskel WebAssembly module. The reusable host lives in
// `hosts/wasm/oskel_host.mjs`; this file only maps its streams to Node.
'use strict';

const fs = require('fs');
const os = require('os');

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
  const args = process.argv.slice(3);
  const byte = Buffer.alloc(1);
  function readLine(prompt) {
    if (prompt) process.stdout.write(prompt);
    const bytes = [];
    let sawAny = false;
    for (;;) {
      const count = fs.readSync(0, byte, 0, 1, null);
      if (count === 0) {
        if (!sawAny) return null;
        break;
      }
      sawAny = true;
      if (byte[0] === 10) break;
      bytes.push(byte[0]);
    }
    let line = Buffer.from(bytes).toString('utf8');
    if (line.endsWith('\r')) line = line.slice(0, -1);
    return line;
  }
  let sleptMs = 0;
  const code = await runOskel(bytes, {
    write(fd, data) {
      (fd === 2 ? process.stderr : process.stdout).write(data);
    },
    args,
    readLine,
    memSize: () => BigInt(os.totalmem()),
    onSleep(ms) {
      sleptMs += ms;
    },
  });
  const required = Number(process.env.OSKEL_WASM_REQUIRE_SLEEP_MS || 0);
  if (required > 0 && sleptMs < required) {
    process.stderr.write(
      `run_wasm: the module asked the host to sleep for ${sleptMs}ms, ` +
      `expected at least ${required}ms\n`);
    return 70;
  }
  return code;
}

main().then((code) => {
  process.exitCode = code;
}).catch((error) => {
  process.stderr.write(`run_wasm: ${error && error.stack ? error.stack : error}\n`);
  process.exitCode = 70;
});
