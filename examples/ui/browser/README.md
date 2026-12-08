# Oskel UI in the browser

`main.oskl` is a `std.ui` program with two scalar `export fn` entry points:
`oskelFrame` prints the display list as JSON and `oskelEvent` receives one
browser event. The widget tree and layout are pure Oskel; only
`hosts/wasm/oskel_ui.mjs` touches the DOM and Canvas 2D.

```sh
oskel build --target wasm32-freestanding-wasm main.oskl -o browser.wasm
python3 -m http.server 8765   # from the repository root
```

Open
`http://127.0.0.1:8765/hosts/wasm/browser_ui.html?module=../../examples/ui/browser/browser.wasm`.

The event codes and modifier bits live in `std.ui.browser`; the host maps DOM
pointer, wheel, keyboard and resize events to them. There is no SDL3 or Skia
dependency in this path, and `std.ui.window` remains the native presentation
layer.
