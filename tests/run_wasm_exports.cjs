// Calls the scalar `export fn` entry points of a WASM module. The module's
// `_start` runs the ordinary program first; the host then calls each export.
'use strict';

const fs = require('fs');

function fail(message) {
  process.stderr.write(`run_wasm_exports: ${message}\n`);
  process.exitCode = 1;
}

async function main() {
  const file = process.argv[2];
  if (!file) {
    fail('usage: run_wasm_exports.cjs <module.wasm>');
    return;
  }
  const { instantiateOskel } = await import('../hosts/wasm/oskel_host.mjs');
  let stdout = '';
  const instance = await instantiateOskel(fs.readFileSync(file), {
    write(fd, data) {
      if (fd === 1) stdout += Buffer.from(data).toString('utf8');
    },
  });
  instance.exports._start();
  if (stdout !== 'start\n') {
    fail(`_start printed ${JSON.stringify(stdout)}`);
    return;
  }
  if (typeof instance.exports.add !== 'function' ||
      typeof instance.exports.scale !== 'function' ||
      typeof instance.exports.positive !== 'function' ||
      typeof instance.exports.bump !== 'function') {
    fail('a scalar export is missing');
    return;
  }
  if (instance.exports.add(2, 3) !== 5) fail('add(2, 3)');
  if (instance.exports.add(-4, 1) !== -3) fail('add(-4, 1)');
  if (Math.abs(instance.exports.scale(1.5, 4) - 6) > 1e-9) fail('scale(1.5, 4)');
  if (instance.exports.positive(-1) !== 0) fail('positive(-1)');
  if (instance.exports.positive(7) !== 1) fail('positive(7)');
  stdout = '';
  const bump = instance.exports.bump();
  if (bump !== undefined) fail('bump() returned a value');
  if (stdout !== 'bump\n') fail(`bump printed ${JSON.stringify(stdout)}`);
  if (process.exitCode) return;
  process.stdout.write('wasm exports ok\n');
}

main().catch((error) => {
  fail(error && error.stack ? error.stack : String(error));
});
