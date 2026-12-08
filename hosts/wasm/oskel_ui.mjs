// Canvas host for a `std.ui` program built for WebAssembly.
//
// The module must export `oskelFrame(width, height) -> int` and
// `oskelEvent(kind, a, b, c) -> int`. `oskelFrame` prints one `@@frame <json>`
// line (the display list from `ui.commands`) and `oskelEvent` receives one
// integer event. `std.ui.browser.dispatch` maps those codes to the same
// pointer, wheel and keyboard calls the native window loop uses.
//
// The host is dependency-free: it uses Canvas 2D, pointer events, keyboard
// events and a ResizeObserver, all of which a modern browser provides.

import { instantiateOskel, ExitSignal } from './oskel_host.mjs';

const decoder = new TextDecoder();
const FRAME_PREFIX = '@@frame ';

export const EVENT = Object.freeze({
  POINTER_MOVE: 1,
  POINTER_DOWN: 2,
  POINTER_UP: 3,
  POINTER_LEAVE: 4,
  WHEEL: 5,
  KEY_DOWN: 6,
  TEXT: 7,
  RESIZE: 8,
  CLOSE: 9,
});

export const MOD = Object.freeze({
  CTRL: 1,
  SHIFT: 2,
  ALT: 4,
  META: 8,
});

const KEY_CODES = {
  Backspace: 8,
  Tab: 9,
  Enter: 13,
  Escape: 27,
  ' ': 32,
  PageUp: 33,
  PageDown: 34,
  End: 35,
  Home: 36,
  ArrowLeft: 37,
  ArrowUp: 38,
  ArrowRight: 39,
  ArrowDown: 40,
  Delete: 46,
};

function argb(color) {
  const value = color >>> 0;
  const a = ((value >>> 24) & 0xFF) / 255;
  const r = (value >>> 16) & 0xFF;
  const g = (value >>> 8) & 0xFF;
  const b = value & 0xFF;
  return `rgba(${r}, ${g}, ${b}, ${a})`;
}

function roundRect(ctx, x, y, w, h, radius) {
  const r = Math.max(0, Math.min(radius || 0, Math.min(w, h) / 2));
  if (r <= 0) {
    ctx.rect(x, y, w, h);
    return;
  }
  if (typeof ctx.roundRect === 'function') {
    ctx.roundRect(x, y, w, h, r);
    return;
  }
  ctx.moveTo(x + r, y);
  ctx.arcTo(x + w, y, x + w, y + h, r);
  ctx.arcTo(x + w, y + h, x, y + h, r);
  ctx.arcTo(x, y + h, x, y, r);
  ctx.arcTo(x, y, x + w, y, r);
  ctx.closePath();
}

function imageRect(x, y, w, h, naturalWidth, naturalHeight, fit) {
  if (naturalWidth <= 0 || naturalHeight <= 0) return [x, y, w, h];
  if (fit === 0) return [x, y, w, h];
  const scale = fit === 2
    ? Math.max(w / naturalWidth, h / naturalHeight)
    : Math.min(w / naturalWidth, h / naturalHeight);
  const dw = naturalWidth * scale;
  const dh = naturalHeight * scale;
  return [x + (w - dw) / 2, y + (h - dh) / 2, dw, dh];
}

export class OskelUiHost {
  constructor(instance, options = {}) {
    this.instance = instance;
    this.canvas = options.canvas;
    this.ctx = this.canvas.getContext('2d');
    this.onError = options.onError ?? ((message) => console.error(message));
    this.width = Math.max(1, options.width ?? this.canvas.clientWidth ?? 760);
    this.height = Math.max(1, options.height ?? this.canvas.clientHeight ?? 540);
    this.frameWidth = this.width;
    this.frameHeight = this.height;
    this.capture = options.capture ?? { text: '' };
    // On-demand by default: every frame allocates in the module's bump arena,
    // so an idle animation loop would grow memory without bound. Pass a
    // positive `fps` to animate a Spinner or a timed Toast.
    this.fps = Math.max(0, options.fps ?? 0);
    this.running = this.fps > 0;
    this.lastFrame = 0;
    this.images = new Map();
    this.clipDepth = 0;
    this.pointerDown = false;
    this.raf = 0;
    this.listeners = [];
    this.onFrame = options.onFrame;
    this.observe = options.observe ?? true;

    if (typeof this.instance.exports.oskelFrame !== 'function' ||
        typeof this.instance.exports.oskelEvent !== 'function') {
      throw new Error('the module does not export oskelFrame/oskelEvent');
    }
    this.attach();
    this.resize();
    this.frame();
    this.loop = this.loop.bind(this);
    if (this.running) this.raf = requestAnimationFrame(this.loop);
  }

  attach() {
    const listen = (target, type, handler, options) => {
      target.addEventListener(type, handler, options);
      this.listeners.push(() => target.removeEventListener(type, handler, options));
    };
    const point = (event) => {
      const rect = this.canvas.getBoundingClientRect();
      const x = Math.round((event.clientX - rect.left) * (this.frameWidth / rect.width));
      const y = Math.round((event.clientY - rect.top) * (this.frameHeight / rect.height));
      return [x, y];
    };
    const send = (kind, a = 0, b = 0, c = 0) => {
      try {
        this.instance.exports.oskelEvent(kind, a, b, c);
      } catch (error) {
        this.onError(error && error.stack ? error.stack : String(error));
      }
      this.scheduleRender();
    };

    listen(this.canvas, 'pointerdown', (event) => {
      if (event.button !== 0) return;
      event.preventDefault();
      this.canvas.focus();
      this.canvas.setPointerCapture?.(event.pointerId);
      this.pointerDown = true;
      const [x, y] = point(event);
      send(EVENT.POINTER_DOWN, x, y);
    });
    listen(this.canvas, 'pointermove', (event) => {
      const [x, y] = point(event);
      send(EVENT.POINTER_MOVE, x, y);
    });
    listen(this.canvas, 'pointerup', (event) => {
      if (event.button !== 0) return;
      event.preventDefault();
      this.pointerDown = false;
      this.canvas.releasePointerCapture?.(event.pointerId);
      const [x, y] = point(event);
      send(EVENT.POINTER_UP, x, y);
    });
    listen(this.canvas, 'pointercancel', () => {
      this.pointerDown = false;
      send(EVENT.POINTER_LEAVE);
    });
    listen(this.canvas, 'pointerleave', () => {
      if (!this.pointerDown) send(EVENT.POINTER_LEAVE);
    });
    listen(this.canvas, 'wheel', (event) => {
      event.preventDefault();
      const [x, y] = point(event);
      const scale = event.deltaMode === 1 ? 16 : event.deltaMode === 2 ? this.frameHeight : 1;
      send(EVENT.WHEEL, x, y, Math.round(-event.deltaY * scale));
    }, { passive: false });
    listen(this.canvas, 'keydown', (event) => {
      const mods = (event.ctrlKey ? MOD.CTRL : 0) |
                   (event.shiftKey ? MOD.SHIFT : 0) |
                   (event.altKey ? MOD.ALT : 0) |
                   (event.metaKey ? MOD.META : 0);
      if (event.key.length === 1 && event.key !== ' ' &&
          !event.ctrlKey && !event.metaKey && !event.altKey) {
        event.preventDefault();
        send(EVENT.TEXT, event.key.codePointAt(0), mods);
        return;
      }
      const code = KEY_CODES[event.key] ??
        (event.key.length === 1 ? event.key.toUpperCase().codePointAt(0) : 0);
      if (!code) return;
      if (code === 9 || code === 32 || code === 8 || code === 13 ||
          code === 27 || (code >= 33 && code <= 40) || code === 46) {
        event.preventDefault();
      }
      send(EVENT.KEY_DOWN, code, mods);
    });
    listen(this.canvas, 'focus', () => this.canvas.classList.add('focused'));
    listen(this.canvas, 'blur', () => {
      this.canvas.classList.remove('focused');
      send(EVENT.POINTER_LEAVE);
    });
    if (this.observe && typeof ResizeObserver === 'function') {
      this.resizeObserver = new ResizeObserver(() => this.resize());
      this.resizeObserver.observe(this.canvas);
    }
    this.canvas.tabIndex = this.canvas.tabIndex >= 0 ? this.canvas.tabIndex : 0;
  }

  resize() {
    const width = Math.max(1, Math.round(this.canvas.clientWidth || this.width));
    const height = Math.max(1, Math.round(this.canvas.clientHeight || this.height));
    if (width === this.width && height === this.height) return;
    this.width = width;
    this.height = height;
    try {
      this.instance.exports.oskelEvent(EVENT.RESIZE, width, height, 0);
    } catch (error) {
      this.onError(error && error.stack ? error.stack : String(error));
    }
    this.scheduleRender();
  }

  scheduleRender() {
    if (this.fps > 0) {
      this.lastFrame = 0;
      return;
    }
    if (this.raf) return;
    this.raf = requestAnimationFrame(() => {
      this.raf = 0;
      this.render();
    });
  }

  render() {
    try {
      this.frame();
    } catch (error) {
      this.onError(error && error.stack ? error.stack : String(error));
    }
  }

  frame() {
    this.capture.text = '';
    this.instance.exports.oskelFrame(this.width, this.height);
    const lines = this.capture.text.split('\n');
    let line = '';
    for (let i = lines.length - 1; i >= 0; i -= 1) {
      if (lines[i].startsWith(FRAME_PREFIX)) {
        line = lines[i].slice(FRAME_PREFIX.length);
        break;
      }
    }
    if (!line) {
      throw new Error('oskelFrame did not print an @@frame line');
    }
    const commands = JSON.parse(line);
    this.frameWidth = this.width;
    this.frameHeight = this.height;
    this.draw(commands, this.width, this.height);
    if (this.onFrame) this.onFrame(commands);
    return commands;
  }

  draw(commands, width, height) {
    const dpr = window.devicePixelRatio || 1;
    const pixelWidth = Math.max(1, Math.round(width * dpr));
    const pixelHeight = Math.max(1, Math.round(height * dpr));
    if (this.canvas.width !== pixelWidth) this.canvas.width = pixelWidth;
    if (this.canvas.height !== pixelHeight) this.canvas.height = pixelHeight;
    const ctx = this.ctx;
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, width, height);
    ctx.textBaseline = 'alphabetic';
    this.clipDepth = 0;
    for (const cmd of commands) {
      const kind = cmd.kind;
      if (kind === 'clip') {
        ctx.save();
        ctx.beginPath();
        ctx.rect(cmd.x, cmd.y, cmd.w, cmd.h);
        ctx.clip();
        this.clipDepth += 1;
        continue;
      }
      if (kind === 'clipEnd') {
        if (this.clipDepth > 0) {
          ctx.restore();
          this.clipDepth -= 1;
        }
        continue;
      }
      if (kind === 'rect') {
        ctx.fillStyle = argb(cmd.color);
        ctx.beginPath();
        roundRect(ctx, cmd.x, cmd.y, cmd.w, cmd.h, cmd.radius);
        ctx.fill();
        continue;
      }
      if (kind === 'focus') {
        ctx.strokeStyle = argb(cmd.color);
        ctx.lineWidth = Math.max(1, cmd.size || 1);
        ctx.beginPath();
        roundRect(ctx, cmd.x + 0.5, cmd.y + 0.5, cmd.w - 1, cmd.h - 1, cmd.radius);
        ctx.stroke();
        continue;
      }
      if (kind === 'text') {
        const size = Math.max(1, cmd.size || 14);
        ctx.font = `${size}px system-ui, -apple-system, "Segoe UI", sans-serif`;
        ctx.fillStyle = argb(cmd.color);
        ctx.fillText(cmd.text ?? '', cmd.x, cmd.y);
        continue;
      }
      if (kind === 'image') {
        this.drawImage(cmd);
      }
    }
    while (this.clipDepth > 0) {
      ctx.restore();
      this.clipDepth -= 1;
    }
  }

  drawImage(cmd) {
    const source = cmd.text;
    if (!source) return;
    let image = this.images.get(source);
    if (!image) {
      image = new Image();
      image.decoding = 'async';
      image.onload = () => this.scheduleRender();
      image.onerror = () => {};
      image.src = source;
      this.images.set(source, image);
    }
    if (!image.complete || image.naturalWidth <= 0) return;
    const [x, y, w, h] = imageRect(cmd.x, cmd.y, cmd.w, cmd.h,
                                 image.naturalWidth, image.naturalHeight, cmd.size);
    const ctx = this.ctx;
    if (cmd.size === 2) {
      ctx.save();
      ctx.beginPath();
      ctx.rect(cmd.x, cmd.y, cmd.w, cmd.h);
      ctx.clip();
      ctx.drawImage(image, x, y, w, h);
      ctx.restore();
    } else {
      ctx.drawImage(image, x, y, w, h);
    }
  }

  loop(now) {
    if (!this.running) return;
    if (!this.lastFrame || now - this.lastFrame >= 1000 / this.fps) {
      this.lastFrame = now;
      try {
        this.frame();
      } catch (error) {
        this.onError(error && error.stack ? error.stack : String(error));
      }
    }
    this.raf = requestAnimationFrame(this.loop);
  }

  stop() {
    this.running = false;
    cancelAnimationFrame(this.raf);
    for (const remove of this.listeners) remove();
    this.listeners = [];
    this.resizeObserver?.disconnect();
  }
}

export async function startOskelUi(bytes, options = {}) {
  if (!options.canvas) throw new Error('startOskelUi needs a canvas');
  const capture = { text: '' };
  const instance = await instantiateOskel(bytes, {
    write(fd, data) {
      if (fd === 2) {
        (options.onError ?? ((message) => console.error(message)))(decoder.decode(data));
      } else {
        capture.text += decoder.decode(data);
      }
    },
  });
  try {
    instance.exports._start();
  } catch (error) {
    if (!(error instanceof ExitSignal) || error.code !== 0) throw error;
  }
  return new OskelUiHost(instance, { ...options, capture });
}
