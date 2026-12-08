#!/usr/bin/env python3
"""Capture the browser gallery with headless Chromium.

The native screenshots in `examples/ui/screenshots/` are painted from the
display list by `tools/capture_ui_screenshots.py`. This script covers the
other presentation layer: it builds `examples/ui/browser/gallery.oskl` for
WebAssembly, serves the repository over HTTP, and asks headless Chromium for a
screenshot of `hosts/wasm/browser_ui.html?embed=1`, so the page chrome is
hidden and the canvas fills the viewport.

Chromium (or Chrome) is the only dependency. It is deliberately not part of
CTest: the image depends on the host's font rasterizer, so the checked-in PNG
is a documentation asset, not a pixel-exact test.

    python3 tools/capture_browser_screenshot.py
    python3 tools/capture_browser_screenshot.py --width 1280 --height 800

Set `CHROMIUM` (or pass `--chromium`) when the binary is not on `PATH`.
"""

from __future__ import annotations

import argparse
import functools
import http.server
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import urllib.parse
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_SOURCE = ROOT / "examples/ui/browser/gallery.oskl"
DEFAULT_OUTPUT = ROOT / "examples/ui/browser/screenshots/gallery.png"


class QuietHandler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, format, *args):
        pass


def find_chromium(explicit: str | None) -> str:
    if explicit:
        return explicit
    for name in ("chromium", "chromium-browser", "google-chrome", "chrome"):
        path = shutil.which(name)
        if path:
            return path
    raise SystemExit(
        "capture_browser_screenshot: Chromium was not found; install it or set CHROMIUM"
    )


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--oskel", default=os.environ.get("OSKEL", str(ROOT / "build/oskel")))
    parser.add_argument("--chromium", default=os.environ.get("CHROMIUM"))
    parser.add_argument("--source", type=Path, default=DEFAULT_SOURCE)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--width", type=int, default=960)
    parser.add_argument("--height", type=int, default=600)
    parser.add_argument("--virtual-time-budget", type=int, default=10000)
    args = parser.parse_args()

    chromium = find_chromium(args.chromium)
    if not Path(args.oskel).is_file():
        raise SystemExit(f"capture_browser_screenshot: {args.oskel} is not a file")
    if not args.source.is_file():
        raise SystemExit(f"capture_browser_screenshot: {args.source} is not a file")

    args.output.parent.mkdir(parents=True, exist_ok=True)
    build_dir = ROOT / "build"
    build_dir.mkdir(parents=True, exist_ok=True)
    fd, module_name = tempfile.mkstemp(prefix="ui-gallery-", suffix=".wasm", dir=build_dir)
    os.close(fd)
    module = Path(module_name)

    env = os.environ.copy()
    env.pop("OSKEL_MODULE_ROOT", None)
    server = None
    try:
        subprocess.run(
            [args.oskel, "build", "--target", "wasm32-freestanding-wasm",
             str(args.source), "-o", str(module)],
            cwd=ROOT, env=env, check=True,
        )
        handler = functools.partial(QuietHandler, directory=str(ROOT))
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        module_url = urllib.parse.quote(
            os.path.relpath(module, ROOT / "hosts/wasm").replace(os.sep, "/")
        )
        url = (f"http://127.0.0.1:{server.server_address[1]}/hosts/wasm/"
               f"browser_ui.html?embed=1&module={module_url}")
        subprocess.run(
            [chromium, "--headless=new", "--no-sandbox", "--disable-gpu",
             "--disable-dev-shm-usage", "--hide-scrollbars",
             "--force-device-scale-factor=1",
             f"--window-size={args.width},{args.height}",
             f"--virtual-time-budget={args.virtual_time_budget}",
             f"--screenshot={args.output}", url],
            cwd=ROOT, env=env, check=True,
        )
        try:
            shown = args.output.relative_to(ROOT)
        except ValueError:
            shown = args.output
        print(f"capture_browser_screenshot: wrote {shown} "
              f"({args.width}x{args.height})")
        return 0
    finally:
        if server is not None:
            server.shutdown()
            server.server_close()
        module.unlink(missing_ok=True)


if __name__ == "__main__":
    sys.exit(main())
