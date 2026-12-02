// Portable host for an Oskel WebAssembly module.
//
// The module imports the `oskel` namespace:
//
//   write(fd, ptr, len) -> i32   exit(code)   fail(ptr, len)
//   time() -> i64                clock() -> f64   memSize() -> i64
//   sleep(ms)                    input(promptPtr, promptLen) -> i32
//   argc() -> i32                arg(index) -> i32
//   pcall(args, argc, closure, result, message, cap) -> i32
//   pow(f64, f64) -> f64         sin/cos/tan/log/exp(f64) -> f64
//
// `write` receives bytes, not a pointer, so a host never has to know the
// linear-memory layout. The Node CLI, the browser demo and the WASI adapter
// all build on this module.

const encoder = new TextEncoder();
const decoder = new TextDecoder();

export class ExitSignal extends Error {
  constructor(code) {
    super(`exit ${code}`);
    this.code = code >>> 0;
  }
}

export class RuntimeErrorSignal extends Error {
  constructor(message) {
    super(message);
    this.name = 'RuntimeErrorSignal';
  }
}

function defaultWrite(fd, bytes) {
  const text = decoder.decode(bytes);
  if (fd === 2) console.error(text);
  else console.log(text);
}

// A WASM module runs `_start` synchronously, so the timer cannot await a
// promise. Node blocks the thread in `Atomics.wait`; a browser main thread
// refuses that call, so it falls back to a clock loop. Either way the Oskel
// scheduler runs one step per wake-up instead of spinning on `clock()`.
function defaultSleep(ms) {
  if (!(ms > 0)) return;
  if (typeof SharedArrayBuffer === 'function' && typeof Atomics !== 'undefined' &&
      typeof Atomics.wait === 'function') {
    try {
      Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, ms);
      return;
    } catch (error) {
      // A browser main thread rejects `Atomics.wait`; use the loop below.
    }
  }
  const end = Date.now() + ms;
  while (Date.now() < end) {
    // Synchronous fallback for hosts that cannot block.
  }
}

export function createOskelImports(options = {}) {
  const write = options.write ?? defaultWrite;
  const exit = options.exit ?? ((code) => { throw new ExitSignal(code); });
  const time = options.time ?? (() => BigInt(Math.floor(Date.now() / 1000)));
  const clock = options.clock ?? (() => performance.now() / 1000);
  const sleep = options.sleep ?? defaultSleep;
  const onSleep = options.onSleep;
  const memSize = options.memSize ?? (() => 0);
  const math = options.math ?? Math;
  const args = options.args ?? [];
  const readLine = options.readLine ?? ((prompt) => {
    if (typeof globalThis.prompt === 'function') return globalThis.prompt(prompt);
    return null;
  });
  const onRuntimeError = options.onRuntimeError ??
    ((message) => write(2, encoder.encode(`runtime error: ${message}\n`)));

  let instance = null;
  let pcallDepth = 0;

  // The host allocates the string block through the module's scratch allocator,
  // so the runtime can use the returned pointer as a `str` payload directly.
  function storeString(text) {
    const bytes = encoder.encode(String(text));
    const ptr = instance.exports.__oskel_alloc(8 + bytes.length) >>> 0;
    const view = new DataView(instance.exports.memory.buffer);
    view.setBigUint64(ptr, BigInt(bytes.length), true);
    new Uint8Array(instance.exports.memory.buffer, ptr + 8, bytes.length).set(bytes);
    return ptr;
  }

  const imports = {
    oskel: {
      write(fd, ptr, len) {
        const bytes = new Uint8Array(instance.exports.memory.buffer, ptr >>> 0, len >>> 0);
        write(fd >>> 0, bytes, ptr >>> 0, len >>> 0);
        return len >>> 0;
      },
      exit(code) {
        exit(code >>> 0);
      },
      time() {
        return BigInt(time());
      },
      clock() {
        return Number(clock());
      },
      sleep(ms) {
        const value = Number(ms);
        if (onSleep) onSleep(value);
        sleep(value);
      },
      memSize() {
        return BigInt(memSize());
      },
      input(promptPtr, promptLen) {
        const prompt = promptLen
          ? decoder.decode(new Uint8Array(instance.exports.memory.buffer,
                                          promptPtr >>> 0, promptLen >>> 0))
          : '';
        const line = readLine(prompt);
        return line === null || line === undefined ? 0 : storeString(line);
      },
      argc() {
        return args.length;
      },
      arg(index) {
        const value = args[index >>> 0];
        return value === undefined ? 0 : storeString(value);
      },
      fail(ptr, len) {
        const bytes = new Uint8Array(instance.exports.memory.buffer, ptr >>> 0, len >>> 0);
        const message = decoder.decode(bytes);
        if (pcallDepth === 0) onRuntimeError(message);
        throw new RuntimeErrorSignal(message);
      },
      pcall(argsPtr, argc, closurePtr, resultPtr, messagePtr, messageCap) {
        pcallDepth += 1;
        try {
          const result = instance.exports.__oskel_invoke(argsPtr, argc, closurePtr);
          const view = new DataView(instance.exports.memory.buffer);
          view.setBigUint64(resultPtr, BigInt.asUintN(64, result[0]), true);
          view.setBigUint64(resultPtr + 8, BigInt.asUintN(64, result[1]), true);
          return 0;
        } catch (error) {
          if (!(error instanceof RuntimeErrorSignal)) throw error;
          const bytes = encoder.encode(error.message);
          const capacity = Math.max(0, (messageCap >>> 0) - 8);
          const length = Math.min(bytes.length, capacity);
          const view = new DataView(instance.exports.memory.buffer);
          view.setBigUint64(messagePtr, BigInt(length), true);
          new Uint8Array(instance.exports.memory.buffer, messagePtr + 8, length)
            .set(bytes.subarray(0, length));
          return 1;
        } finally {
          pcallDepth -= 1;
        }
      },
      pow(base, exponent) {
        return math.pow(base, exponent);
      },
      sin(value) {
        return math.sin(value);
      },
      cos(value) {
        return math.cos(value);
      },
      tan(value) {
        return math.tan(value);
      },
      log(value) {
        return math.log(value);
      },
      exp(value) {
        return math.exp(value);
      },
    },
  };

  return {
    imports,
    setInstance(value) {
      instance = value;
    },
  };
}

export async function instantiateOskel(bytes, options = {}) {
  const host = createOskelImports(options);
  const { instance } = await WebAssembly.instantiate(bytes, host.imports);
  host.setInstance(instance);
  return instance;
}

export async function runOskel(bytes, options = {}) {
  const instance = await instantiateOskel(bytes, options);
  try {
    instance.exports._start();
    return 0;
  } catch (error) {
    if (error instanceof ExitSignal) return error.code;
    if (error instanceof RuntimeErrorSignal) return 70;
    throw error;
  }
}
