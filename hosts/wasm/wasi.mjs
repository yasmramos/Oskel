// WASI-backed host for an Oskel WebAssembly module (Node only).
//
// The module still imports the `oskel` namespace, but this adapter implements
// its streams and clocks through the `wasi_snapshot_preview1` functions, so the
// same module runs under a host that already provides a WASI runtime.

import { WASI } from 'node:wasi';
import { createOskelImports, ExitSignal, RuntimeErrorSignal } from './oskel_host.mjs';

function readU64(view, address) {
  return view.getBigUint64(address, true);
}

export async function instantiateWasiOskel(bytes, options = {}) {
  const wasi = new WASI({
    version: 'preview1',
    args: options.args ?? [],
    env: options.env ?? {},
    preopens: options.preopens ?? {},
  });
  let instance = null;
  let iovec = 0;

  const write = (fd, data, ptr) => {
    if (ptr === undefined) {
      ptr = instance.exports.__oskel_alloc(data.length);
      new Uint8Array(instance.exports.memory.buffer, ptr, data.length).set(data);
    }
    if (!iovec) iovec = instance.exports.__oskel_alloc(16);
    const view = new DataView(instance.exports.memory.buffer);
    view.setUint32(iovec, ptr, true);
    view.setUint32(iovec + 4, data.length, true);
    const written = iovec + 8;
    const errno = wasi.wasiImport.fd_write(fd, iovec, 1, written);
    if (errno !== 0) throw new Error(`WASI fd_write failed with errno ${errno}`);
  };

  const clock = (clockId) => {
    const out = instance.exports.__oskel_alloc(8);
    const errno = wasi.wasiImport.clock_time_get(clockId, 1n, out);
    if (errno !== 0) throw new Error(`WASI clock_time_get failed with errno ${errno}`);
    return readU64(new DataView(instance.exports.memory.buffer), out);
  };

  const host = createOskelImports({
    write,
    exit(code) {
      throw new ExitSignal(code);
    },
    time() {
      return clock(0) / 1_000_000_000n;
    },
    clock() {
      return Number(clock(1)) / 1e9;
    },
  });

  const { instance: wasmInstance } = await WebAssembly.instantiate(bytes, {
    oskel: host.imports.oskel,
    wasi_snapshot_preview1: wasi.wasiImport,
  });
  instance = wasmInstance;
  host.setInstance(instance);
  return { instance, wasi };
}

export async function runWasiOskel(bytes, options = {}) {
  const { instance, wasi } = await instantiateWasiOskel(bytes, options);
  try {
    return wasi.start(instance);
  } catch (error) {
    if (error instanceof ExitSignal) return error.code;
    if (error instanceof RuntimeErrorSignal) return 70;
    throw error;
  }
}
