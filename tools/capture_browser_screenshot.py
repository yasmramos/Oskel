#!/usr/bin/env python3
"""Capture the browser gallery in a real Chromium window.

The screenshot shows the page the way a visitor sees it: a tab, the address
bar and the gallery canvas. Chromium runs on a private Xvfb display under
openbox, and ImageMagick's `import` captures the window. That needs
`chromium`, `Xvfb`, `openbox`, `xdotool` and ImageMagick on Linux:

    sudo apt install chromium xvfb openbox xdotool imagemagick
    python3 tools/capture_browser_screenshot.py

`--headless` uses Chromium's own screenshot mode instead, which needs only
Chromium and produces the canvas without browser chrome:

    python3 tools/capture_browser_screenshot.py --headless

The native screenshots in `examples/ui/screenshots/` are painted from the
display list by `tools/capture_ui_screenshots.py`. This script covers the
browser layer. It is deliberately not part of CTest: the image depends on the
host's font rasterizer, so the checked-in PNG is a documentation asset, not a
pixel-exact test.

Set `CHROMIUM` (or pass `--chromium`) when the binary is not on `PATH`.
"""

from __future__ import annotations

import argparse
import functools
import http.server
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_SOURCE = ROOT / "examples/ui/browser/gallery.oskl"
DEFAULT_OUTPUT = ROOT / "examples/ui/browser/screenshots/gallery.png"
WINDOW_MODULE = ROOT / "hosts/wasm/gallery-capture.wasm"


class QuietHandler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, format, *args):
        pass


def find_binary(explicit: str | None, names: tuple[str, ...], what: str) -> str:
    if explicit:
        return explicit
    for name in names:
        path = shutil.which(name)
        if path:
            return path
    raise SystemExit(f"capture_browser_screenshot: {what} was not found")


def wait_for(predicate, timeout: float, message: str):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        value = predicate()
        if value:
            return value
        time.sleep(0.1)
    raise SystemExit(message)


def stop_process(process: subprocess.Popen | None):
    if process is None or process.poll() is not None:
        return
    try:
        os.killpg(os.getpgid(process.pid), signal.SIGTERM)
    except ProcessLookupError:
        return
    try:
        process.wait(timeout=5)
    except subprocess.TimeoutExpired:
        try:
            os.killpg(os.getpgid(process.pid), signal.SIGKILL)
        except ProcessLookupError:
            pass
        process.wait()


def free_display() -> str:
    for number in range(99, 130):
        if not Path(f"/tmp/.X11-unix/X{number}").exists():
            return f":{number}"
    raise SystemExit("capture_browser_screenshot: no free X display")


def start_server() -> http.server.ThreadingHTTPServer:
    handler = functools.partial(QuietHandler, directory=str(ROOT))
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


def page_url(port: int, module_url: str) -> str:
    return (f"http://127.0.0.1:{port}/hosts/wasm/browser_ui.html"
            f"?embed=1&module={urllib.parse.quote(module_url)}")


def build_module(oskel: str, source: Path, module: Path, env: dict[str, str]):
    subprocess.run(
        [oskel, "build", "--target", "wasm32-freestanding-wasm",
         str(source), "-o", str(module)],
        cwd=ROOT, env=env, check=True,
    )


def capture_headless(args, chromium: str, url: str, env):
    subprocess.run(
        [chromium, "--headless=new", "--no-sandbox", "--disable-gpu",
         "--disable-dev-shm-usage", "--hide-scrollbars",
         "--force-device-scale-factor=1",
         f"--window-size={args.width},{args.height}",
         f"--virtual-time-budget={args.virtual_time_budget}",
         f"--screenshot={args.output}", url],
        cwd=ROOT, env=env, check=True,
    )


def capture_window(args, chromium: str, url: str, env):
    xvfb = openbox = browser = None
    profile = Path(tempfile.mkdtemp(prefix="oskel-chrome-"))
    display = free_display()
    env = dict(env)
    env["DISPLAY"] = display
    try:
        xvfb = subprocess.Popen(
            ["Xvfb", display, "-screen", "0",
             f"{args.width + 120}x{args.height + 160}x24", "-nolisten", "tcp"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            start_new_session=True,
        )
        wait_for(
            lambda: Path(f"/tmp/.X11-unix/X{display[1:]}").exists(), 10,
            "capture_browser_screenshot: Xvfb did not start",
        )
        openbox = subprocess.Popen(
            ["openbox"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            env=env, start_new_session=True,
        )
        time.sleep(0.5)
        browser = subprocess.Popen(
            [chromium, "--no-sandbox", "--test-type", "--disable-gpu",
             "--disable-sync", "--disable-features=SigninPromo",
             "--no-first-run", "--no-default-browser-check",
             "--disable-infobars", "--disable-session-crashed-bubble",
             "--hide-scrollbars", "--force-device-scale-factor=1",
             f"--window-size={args.width},{args.height}",
             "--window-position=0,0", f"--user-data-dir={profile}", url],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            env=env, start_new_session=True,
        )

        def window_id():
            result = subprocess.run(
                ["xdotool", "search", "--onlyvisible", "--name", "Oskel"],
                env=env, capture_output=True, text=True,
            )
            ids = [line.strip() for line in result.stdout.splitlines() if line.strip()]
            return ids[0] if ids else None

        window = wait_for(window_id, 20,
                          "capture_browser_screenshot: Chromium did not open a window")
        time.sleep(args.wait)
        subprocess.run(["import", "-window", window, str(args.output)],
                       env=env, check=True)
    finally:
        stop_process(browser)
        stop_process(openbox)
        stop_process(xvfb)
        shutil.rmtree(profile, ignore_errors=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--oskel", default=os.environ.get("OSKEL", str(ROOT / "build/oskel")))
    parser.add_argument("--chromium", default=os.environ.get("CHROMIUM"))
    parser.add_argument("--source", type=Path, default=DEFAULT_SOURCE)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--width", type=int, default=1200)
    parser.add_argument("--height", type=int, default=700)
    parser.add_argument("--wait", type=float, default=5.0,
                        help="seconds to wait after the window opens (window mode)")
    parser.add_argument("--virtual-time-budget", type=int, default=10000,
                        help="headless mode only")
    parser.add_argument("--headless", action="store_true",
                        help="capture the canvas without browser chrome")
    args = parser.parse_args()

    chromium = find_binary(args.chromium, ("chromium", "chromium-browser",
                                           "google-chrome", "chrome"), "Chromium")
    if not Path(args.oskel).is_file():
        raise SystemExit(f"capture_browser_screenshot: {args.oskel} is not a file")
    if not args.source.is_file():
        raise SystemExit(f"capture_browser_screenshot: {args.source} is not a file")
    if not args.headless:
        for name, what in (
            ("Xvfb", "Xvfb"),
            ("openbox", "openbox"),
            ("xdotool", "xdotool"),
            ("import", "ImageMagick's import"),
        ):
            find_binary(None, (name,), what)

    args.output.parent.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    env.pop("OSKEL_MODULE_ROOT", None)
    server = start_server()
    module = None
    try:
        if args.headless:
            build_dir = ROOT / "build"
            build_dir.mkdir(parents=True, exist_ok=True)
            fd, name = tempfile.mkstemp(prefix="ui-gallery-", suffix=".wasm",
                                        dir=build_dir)
            os.close(fd)
            module = Path(name)
            build_module(args.oskel, args.source, module, env)
            module_url = os.path.relpath(module, ROOT / "hosts/wasm").replace(os.sep, "/")
            url = page_url(server.server_address[1], module_url)
            capture_headless(args, chromium, url, env)
        else:
            module = WINDOW_MODULE
            build_module(args.oskel, args.source, module, env)
            module_url = os.path.relpath(module, ROOT / "hosts/wasm").replace(os.sep, "/")
            url = page_url(server.server_address[1], module_url)
            capture_window(args, chromium, url, env)

        try:
            shown = args.output.relative_to(ROOT)
        except ValueError:
            shown = args.output
        print(f"capture_browser_screenshot: wrote {shown} "
              f"({args.width}x{args.height})")
        return 0
    finally:
        server.shutdown()
        server.server_close()
        if module is not None:
            module.unlink(missing_ok=True)


if __name__ == "__main__":
    sys.exit(main())
