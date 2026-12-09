# Oskel UI in the browser

`main.oskl` is a `std.ui` program with two scalar `export fn` entry points:
`oskelFrame` prints the display list as JSON and `oskelEvent` receives one
browser event. The widget tree and layout are pure Oskel; only
`hosts/wasm/oskel_ui.mjs` touches the DOM and Canvas 2D.

`gallery.oskl` is the browser counterpart of `examples/ui/gallery.oskl`: the
dark application-widget page with `Select`, `Spinner`, `TabView`, a resizable
`Table`, the rounded panel, the progress/switch/checkbox footer and the
`Toast`/`Tooltip` overlays. Its `Open dialog` button opens the themed `Modal`,
so the browser event path covers the overlay too.

![The gallery in the browser](screenshots/gallery.png)

The image is generated, not captured by hand:
`python3 tools/capture_browser_screenshot.py` builds the module, serves the
repository and captures a real Chromium window on a private Xvfb display with
openbox and ImageMagick. The tab and address bar are part of the image.
`browser_ui.html?embed=1` hides the page header, so the canvas fills the
viewport below the browser chrome; `--headless` captures the canvas alone.

```sh
oskel build --target wasm32-freestanding-wasm main.oskl -o browser.wasm
oskel build --target wasm32-freestanding-wasm gallery.oskl -o gallery.wasm
python3 -m http.server 8765   # from the repository root
```

Open
`http://127.0.0.1:8765/hosts/wasm/browser_ui.html?module=../../examples/ui/browser/browser.wasm`
for the widget showcase, or
`http://127.0.0.1:8765/hosts/wasm/browser_ui.html?module=../../examples/ui/browser/gallery.wasm`
for the gallery. Append `&fps=30` to animate the spinner; the page is
on-demand by default because every frame allocates in the module's arena.

The event codes and modifier bits live in `std.ui.browser`; `browser.frame`
publishes the display list and the focused field's caret area, and the host maps
DOM pointer, wheel, keyboard, composition and resize events to them. Text
arrives as code points, so an IME preview and a multi-code-point paste both
work; the candidate window follows the caret. Ctrl+C/Ctrl+X/Ctrl+V use
`navigator.clipboard`. The host repaints only the `ui.damage` rectangle and
leaves an unchanged frame untouched. There is no
SDL3 or Skia dependency in this path, and `std.ui.window` remains the native
presentation layer.
