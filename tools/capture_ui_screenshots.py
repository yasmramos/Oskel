#!/usr/bin/env python3
"""Generate the `std.ui` example screenshots and install what they need.

Two renderers are available:

* `display-list` (default) runs the example in the VM with `--dump`, which
  prints the widget display list as JSON, and paints it with `skia-python`.
  It needs no SDL3 or C++ Skia build: the Python wheel and a small stub shared
  library are enough. The stub only satisfies the module loader, which resolves
  every `extern "C"` declaration when a module is imported; the dump path never
  calls one.
* `native` builds the real UI bundle with `tools/prepare_ui_deps.py` (vcpkg
  SDL3 + Skia), builds the engine with that bundle, runs each example under
  Xvfb and captures the actual window with ImageMagick. It is slower and needs
  a few GB of disk, but the result is the pixels the real backend produces.

Examples:

    python3 tools/capture_ui_screenshots.py
    python3 tools/capture_ui_screenshots.py --only todo
    python3 tools/capture_ui_screenshots.py --only gallery
    python3 tools/capture_ui_screenshots.py --only input_scroll --gif
    python3 tools/capture_ui_screenshots.py --renderer native

GIFs are rendered at 2x and quantized to 256 colours, so text stays sharp on
high-density displays and the GIF does not show palette fringes.

The script is idempotent: it caches the venv, the stub library, the vcpkg tree
and the `build-ui` directory, and it only installs a missing package.
"""

from __future__ import annotations

import argparse
import ctypes
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / ".tools"
VENV = TOOLS / "screenshot-venv"
STUB_DIR = TOOLS / "screenshot-stubs"
BUILD_DIR = ROOT / "build"
UI_BUILD_DIR = ROOT / "build-ui"
VCPKG_DIR = ROOT / ".vcpkg"
VCPKG_CACHE = ROOT / ".vcpkg-cache"

# (name, source, window title, output)
EXAMPLES = [
    ("todo", ROOT / "examples/ui/todo.oskl", "Oskel Todo",
     ROOT / "examples/ui/screenshots/todo.png"),
    ("window", ROOT / "examples/ui/window.oskl", "Oskel UI",
     ROOT / "examples/ui/screenshots/window.png"),
    ("fonts", ROOT / "examples/ui/fonts.oskl", "Oskel fonts",
     ROOT / "examples/ui/screenshots/fonts.png"),
    ("gallery", ROOT / "examples/ui/gallery.oskl", "Oskel Gallery",
     ROOT / "examples/ui/screenshots/gallery.png"),
    ("input_scroll", ROOT / "examples/ui/input_scroll.oskl",
     "Oskel Input scroll",
     ROOT / "examples/ui/screenshots/input_scroll.png"),
    ("widgets_batch1", ROOT / "examples/ui/widgets_batch1.oskl",
     "Oskel widget batch 1",
     ROOT / "examples/ui/screenshots/widgets_batch1.png"),
    ("widgets_batch2", ROOT / "examples/ui/widgets_batch2.oskl",
     "Oskel widget batch 2",
     ROOT / "examples/ui/screenshots/widgets_batch2.png"),
    ("widgets_batch3", ROOT / "examples/ui/widgets_batch3.oskl",
     "Oskel widget batch 3",
     ROOT / "examples/ui/screenshots/widgets_batch3.png"),
    ("widgets_batch4", ROOT / "examples/ui/widgets_batch4.oskl",
     "Oskel widget batch 4",
     ROOT / "examples/ui/screenshots/widgets_batch4.png"),
    ("layouts", ROOT / "examples/ui/layouts.oskl", "Oskel layouts",
     ROOT / "examples/ui/screenshots/layouts.png"),
    ("layout_containers", ROOT / "examples/ui/layout_containers.oskl",
     "Oskel layout containers",
     ROOT / "examples/ui/screenshots/layout_containers.png"),
    ("carousel", ROOT / "examples/ui/carousel.oskl",
     "Oskel carousel",
     ROOT / "examples/ui/screenshots/carousel.png"),
    ("otp_input", ROOT / "examples/ui/otp_input.oskl",
     "Oskel verification code",
     ROOT / "examples/ui/screenshots/otp_input.png"),
    ("search_field", ROOT / "examples/ui/search_field.oskl",
     "Oskel search",
     ROOT / "examples/ui/screenshots/search_field.png"),
    ("password_field", ROOT / "examples/ui/password_field.oskl",
     "Oskel password field",
     ROOT / "examples/ui/screenshots/password_field.png"),
    ("transfer_list", ROOT / "examples/ui/transfer_list.oskl",
     "Oskel team roster",
     ROOT / "examples/ui/screenshots/transfer_list.png"),
    ("number_field", ROOT / "examples/ui/number_field.oskl",
     "Oskel number field",
     ROOT / "examples/ui/screenshots/number_field.png"),
    ("split_button", ROOT / "examples/ui/split_button.oskl",
     "Oskel split button",
     ROOT / "examples/ui/screenshots/split_button.png"),
    ("date_range_picker", ROOT / "examples/ui/date_range_picker.oskl",
     "Oskel date range",
     ROOT / "examples/ui/screenshots/date_range_picker.png"),
    ("tag_input", ROOT / "examples/ui/tag_input.oskl",
     "Oskel tag input",
     ROOT / "examples/ui/screenshots/tag_input.png"),
    ("dialog", ROOT / "examples/ui/dialog.oskl", "Oskel dialog",
     ROOT / "examples/ui/screenshots/dialog.png"),
    ("time_picker", ROOT / "examples/ui/time_picker.oskl",
     "Oskel time picker",
     ROOT / "examples/ui/screenshots/time_picker.png"),
    ("context_menu", ROOT / "examples/ui/context_menu.oskl",
     "Oskel context menu",
     ROOT / "examples/ui/screenshots/context_menu.png"),
    ("popover", ROOT / "examples/ui/popover.oskl", "Oskel popover",
     ROOT / "examples/ui/screenshots/popover.png"),
    ("sparkline", ROOT / "examples/ui/sparkline.oskl", "Oskel sparklines",
     ROOT / "examples/ui/screenshots/sparkline.png"),
]

# GIFs are rendered at 2x and quantized to 256 colours: 128 colours left
# coloured fringes around antialiased text, and 1x is soft on dense displays.
GIF_SCALE = 2
GIF_COLORS = 256
GIF_FRAME_MS = 80

# (name, source, output, frame scroll offsets)
GIFS = {
    "input_scroll": (
        ROOT / "examples/ui/input_scroll.oskl",
        ROOT / "examples/ui/screenshots/input_scroll.gif",
        tuple(range(0, 161, 8)) + tuple(range(152, -1, -8)),
    ),
}

# The UI modules only import these families. Restricting the stubs to them
# keeps a libc name such as `memcpy` or `strlen` out of the preload, which
# would otherwise replace the real function and crash the VM.
STUB_PREFIXES = ("oskel_", "SDL_", "skia_", "Sk")

FONT_CANDIDATES = [
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
    "/usr/share/fonts/truetype/liberation2/LiberationSans-Regular.ttf",
    "/System/Library/Fonts/Helvetica.ttc",
    "C:/Windows/Fonts/segoeui.ttf",
    "C:/Windows/Fonts/arial.ttf",
]

LINUX_DISPLAY_PACKAGES = [
    "libegl1",
    "libgl1",
    "libfontconfig1",
    "fonts-dejavu-core",
]
LINUX_NATIVE_PACKAGES = [
    "xvfb",
    "x11-utils",
    "xdotool",
    "imagemagick",
    "fonts-dejavu-core",
    # vcpkg's SDL3[x11] and skia[freetype,fontconfig,png] ports.
    "autoconf",
    "automake",
    "bison",
    "build-essential",
    "cmake",
    "curl",
    "flex",
    "git",
    "libfontconfig1-dev",
    "libfreetype-dev",
    "libgl1-mesa-dev",
    "libpng-dev",
    "libtool",
    "libx11-dev",
    "libxcb1-dev",
    "libxcursor-dev",
    "libxext-dev",
    "libxfixes-dev",
    "libxi-dev",
    "libxinerama-dev",
    "libxkbcommon-dev",
    "libxrandr-dev",
    "libxrender-dev",
    "ninja-build",
    "nasm",
    "pkg-config",
    "python3",
    "tar",
    "unzip",
    "wayland-protocols",
    "libwayland-dev",
    "zip",
]


def say(message: str) -> None:
    print(f"[screenshots] {message}", flush=True)


def run(command: list[str], *, env: dict[str, str] | None = None,
        cwd: Path | None = None, timeout: int | None = None,
        capture: bool = False) -> subprocess.CompletedProcess:
    shown = " ".join(str(part) for part in command)
    say(f"$ {shown}")
    return subprocess.run(command, cwd=cwd or ROOT, env=env, timeout=timeout,
                          check=True, text=True,
                          stdout=subprocess.PIPE if capture else None,
                          stderr=subprocess.PIPE if capture else None)


def have(command: str) -> bool:
    return shutil.which(command) is not None


def apt_install(packages: list[str]) -> None:
    if not sys.platform.startswith("linux"):
        raise SystemExit(
            "[screenshots] this helper installs system packages on Debian/Ubuntu "
            "only; install the equivalents by hand and re-run with --no-install")
    if not have("apt-get"):
        raise SystemExit("[screenshots] apt-get is missing; install the packages by hand")
    sudo = [] if os.geteuid() == 0 else ["sudo", "-n"]
    try:
        run([*sudo, "apt-get", "update", "-qq"])
        run([*sudo, "apt-get", "install", "-y", "-qq", *packages])
    except subprocess.CalledProcessError as error:
        raise SystemExit(
            "[screenshots] could not install the system packages; install them "
            f"by hand and re-run with --no-install\n{error}") from error


def ensure_apt(packages: list[str], *, missing: bool) -> None:
    if not missing:
        return
    say("installing system packages: " + " ".join(packages))
    apt_install(packages)


def find_cmake(build_dir: Path = BUILD_DIR) -> str:
    cmake = shutil.which("cmake")
    if cmake:
        return cmake
    cache = build_dir / "CMakeCache.txt"
    if cache.exists():
        match = re.search(r"^CMAKE_COMMAND:INTERNAL=(.+)$",
                          cache.read_text(errors="replace"), re.MULTILINE)
        if match:
            return match.group(1).strip()
    raise SystemExit(
        "[screenshots] cmake is not on PATH; install it or pass --build-dir "
        "with an already configured tree")


def ensure_skia_python(args: argparse.Namespace) -> None:
    try:
        import skia  # noqa: F401
        return
    except ImportError:
        pass

    if args.no_install:
        raise SystemExit(
            "[screenshots] skia-python is missing; install it or drop --no-install")

    if sys.platform.startswith("linux"):
        ensure_apt(LINUX_DISPLAY_PACKAGES, missing=not _graphics_libs_available())

    python = VENV / ("Scripts/python.exe" if os.name == "nt" else "bin/python")
    pip = VENV / ("Scripts/pip.exe" if os.name == "nt" else "bin/pip")
    if python.exists():
        probe = subprocess.run([str(python), "-c", "import skia"],
                               stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL)
        if probe.returncode == 0:
            os.execv(str(python), [str(python), str(Path(__file__).resolve()),
                                   *sys.argv[1:]])
    if not python.exists():
        say(f"creating {VENV}")
        run([sys.executable, "-m", "venv", str(VENV)])
    say("installing skia-python into the screenshot venv")
    run([str(pip), "install", "--quiet", "--upgrade", "pip"])
    run([str(pip), "install", "--quiet", "skia-python"])

    # Re-exec inside the venv so the rest of this file can `import skia`.
    os.execv(str(python), [str(python), str(Path(__file__).resolve()),
                           *sys.argv[1:]])


def ensure_pillow(args: argparse.Namespace) -> None:
    try:
        import PIL  # noqa: F401
        return
    except ImportError:
        pass
    if args.no_install:
        raise SystemExit(
            "[screenshots] Pillow is missing; install it or drop --no-install")
    say("installing Pillow into the screenshot venv")
    run([sys.executable, "-m", "pip", "install", "--quiet", "pillow"])


def _graphics_libs_available() -> bool:
    for library in ("libEGL.so.1", "libGL.so.1"):
        try:
            ctypes.CDLL(library)
        except OSError:
            return False
    return True


def ensure_engine(args: argparse.Namespace) -> Path:
    oskel = args.build_dir / "oskel"
    if not oskel.exists():
        if args.no_build:
            raise SystemExit(f"[screenshots] {oskel} is missing and --no-build was given")
        if not (args.build_dir / "CMakeCache.txt").exists():
            ensure_apt(["cmake", "ninja-build", "build-essential"],
                       missing=not (have("cmake") and have("ninja")))
        cmake = find_cmake(args.build_dir)
        if not (args.build_dir / "CMakeCache.txt").exists():
            run([cmake, "-S", str(ROOT), "-B", str(args.build_dir), "-G", "Ninja",
                 "-DCMAKE_BUILD_TYPE=Release"])
    if not args.no_build:
        cmake = find_cmake(args.build_dir)
        run([cmake, "--build", str(args.build_dir), "--target", "oskel",
             "-j", str(max(1, os.cpu_count() or 1))])
    if not oskel.exists():
        raise SystemExit(f"[screenshots] {oskel} was not built")
    return oskel


def stub_names() -> list[str]:
    names: set[str] = set()
    for path in (ROOT / "std").rglob("*.oskl"):
        text = path.read_text(errors="replace")
        for block in re.findall(r'extern\s+"C"\s*\{(.*?)\}', text, re.DOTALL):
            for match in re.finditer(r"\bfn\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(", block):
                name = match.group(1)
                if name.startswith(STUB_PREFIXES):
                    names.add(name)
    return sorted(names)


def ensure_stub_library() -> Path:
    if os.name == "nt":
        raise SystemExit(
            "[screenshots] the display-list renderer cannot inject the UI stubs "
            "on Windows; generate the screenshots on Linux or macOS")
    STUB_DIR.mkdir(parents=True, exist_ok=True)
    source = STUB_DIR / "ui_stubs.c"
    library = STUB_DIR / ("ui_stubs.dylib" if sys.platform == "darwin" else "ui_stubs.so")

    # A name the process already exports (a real SDL3 or Skia build, or libc)
    # must not be shadowed by a no-op stub.
    process = ctypes.CDLL(None)
    missing = []
    for name in stub_names():
        try:
            getattr(process, name)
        except AttributeError:
            missing.append(name)

    if missing:
        body = "/* Generated by tools/capture_ui_screenshots.py. */\n"
        body += "\n".join(f"void {name}(void) {{}}" for name in missing) + "\n"
    else:
        body = ("/* Every UI symbol is already available in the process. */\n"
                "void oskel_screenshot_stub(void) {}\n")

    previous = source.read_text() if source.exists() else ""
    if body != previous or not library.exists():
        source.write_text(body)
        compiler = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc") \
            or shutil.which("clang")
        if compiler is None:
            raise SystemExit(
                "[screenshots] no C compiler for the UI stubs; install cc or gcc")
        command = [compiler, "-shared", "-fPIC", str(source), "-o", str(library)]
        if sys.platform == "darwin":
            command = [compiler, "-dynamiclib", "-fPIC", str(source), "-o", str(library)]
        run(command)
    return library


def dump_display_list(oskel: Path, example: Path, stubs: Path,
                      extra: tuple[str, ...] = ()) -> dict:
    env = os.environ.copy()
    env.pop("OSKEL_MODULE_ROOT", None)
    if sys.platform == "darwin":
        env["DYLD_INSERT_LIBRARIES"] = str(stubs)
    else:
        env["LD_PRELOAD"] = str(stubs)
    command = [str(oskel), str(example), "--dump", *extra]
    say("$ " + " ".join(command))
    result = subprocess.run(command, cwd=ROOT, env=env, capture_output=True,
                            text=True, timeout=180)
    if result.returncode != 0:
        raise SystemExit(
            f"[screenshots] {example.name} --dump exited {result.returncode}\n"
            f"stderr:\n{result.stderr}")
    lines = [line for line in (result.stdout or "").splitlines()
             if line.lstrip().startswith("{")]
    if not lines:
        raise SystemExit(
            f"[screenshots] {example.name} --dump printed no display list\n"
            f"stdout:\n{result.stdout}\nstderr:\n{result.stderr}")
    try:
        document = json.loads(lines[-1])
    except json.JSONDecodeError as error:
        raise SystemExit(f"[screenshots] invalid display list: {error}") from error
    for field in ("width", "height", "background", "commands"):
        if field not in document:
            raise SystemExit(f"[screenshots] display list is missing '{field}'")
    return document


def skia_color(value: int):
    import skia
    value &= 0xFFFFFFFF
    return skia.ColorSetARGB((value >> 24) & 0xFF, (value >> 16) & 0xFF,
                             (value >> 8) & 0xFF, value & 0xFF)


TYPEFACE_CACHE: dict[tuple[str, str], object] = {}


def load_typeface(family: str = "", font_file: str = ""):
    import skia

    key = (family, font_file)
    if key in TYPEFACE_CACHE:
        return TYPEFACE_CACHE[key]

    typeface = None
    if font_file:
        path = Path(font_file)
        if path.exists():
            typeface = skia.Typeface.MakeFromFile(str(path))
    if typeface is None and family:
        normal = getattr(skia.FontStyle, "Normal", None)
        style = normal() if normal else skia.FontStyle()
        try:
            typeface = skia.Typeface.MakeFromName(family, style)
        except Exception:
            typeface = None
        if typeface is None:
            try:
                typeface = skia.FontMgr().matchFamilyStyle(family, style)
            except Exception:
                typeface = None
    if typeface is None:
        for candidate in FONT_CANDIDATES:
            path = Path(candidate)
            if path.exists():
                typeface = skia.Typeface.MakeFromFile(str(path))
                if typeface is not None:
                    break
    if typeface is None:
        make_default = getattr(skia.Typeface, "MakeDefault", None)
        typeface = make_default() if make_default else None
    TYPEFACE_CACHE[key] = typeface
    return typeface


def render_display_list(document: dict, output: Path, scale: int = 1) -> None:
    import skia

    width = int(document["width"])
    height = int(document["height"])
    if width <= 0 or height <= 0:
        raise SystemExit(f"[screenshots] invalid canvas {width}x{height}")
    if scale < 1:
        raise SystemExit(f"[screenshots] invalid render scale {scale}")

    surface = skia.Surface(width * scale, height * scale)
    canvas = surface.getCanvas()
    canvas.scale(scale, scale)
    canvas.clear(skia_color(int(document["background"])))

    fonts: dict[tuple[int, str, str], object] = {}
    output.parent.mkdir(parents=True, exist_ok=True)

    for command in document["commands"]:
        kind = command.get("kind")
        if kind == "rect":
            x, y = int(command["x"]), int(command["y"])
            w, h = int(command["w"]), int(command["h"])
            radius = max(0, int(command.get("radius") or 0))
            paint = skia.Paint(AntiAlias=radius > 0,
                               Color=skia_color(int(command["color"])))
            rect = skia.Rect.MakeXYWH(x, y, w, h)
            if radius > 0:
                radius = min(radius, w // 2, h // 2)
                canvas.drawRoundRect(rect, radius, radius, paint)
            else:
                canvas.drawRect(rect, paint)
        elif kind == "focus":
            x, y = int(command["x"]), int(command["y"])
            w, h = int(command["w"]), int(command["h"])
            thickness = max(1, int(command.get("size") or 1))
            paint = skia.Paint(AntiAlias=False,
                               Color=skia_color(int(command["color"])))
            for left, top, right, bottom in (
                (x, y, w, thickness),
                (x, y + h - thickness, w, thickness),
                (x, y, thickness, h),
                (x + w - thickness, y, thickness, h),
            ):
                canvas.drawRect(skia.Rect.MakeXYWH(left, top, right, bottom),
                                paint)
        elif kind == "text":
            text = command.get("text") or ""
            if not text:
                continue
            size = max(1, int(command.get("size") or 14))
            family = str(command.get("family") or "")
            font_file = str(command.get("fontFile") or "")
            key = (size, family, font_file)
            if key not in fonts:
                fonts[key] = skia.Font(load_typeface(family, font_file), size)
            paint = skia.Paint(AntiAlias=True,
                               Color=skia_color(int(command["color"])))
            canvas.drawString(text, float(command["x"]), float(command["y"]),
                              fonts[key], paint)
        elif kind == "clip":
            canvas.save()
            canvas.clipRect(skia.Rect.MakeXYWH(int(command["x"]),
                                               int(command["y"]),
                                               int(command["w"]),
                                               int(command["h"])))
        elif kind == "clipEnd":
            canvas.restore()
        elif kind == "image":
            source = ROOT / str(command.get("text") or "")
            if not source.exists():
                say(f"skipping missing image {source}")
                continue
            image = skia.Image.open(str(source))
            if image is None:
                say(f"skipping unreadable image {source}")
                continue
            x, y = int(command["x"]), int(command["y"])
            w, h = int(command["w"]), int(command["h"])
            fit = int(command.get("size") or 0)
            draw_x, draw_y, draw_w, draw_h = x, y, w, h
            if fit in (1, 2) and image.width() > 0 and image.height() > 0:
                scale_x = w / image.width()
                scale_y = h / image.height()
                scale = min(scale_x, scale_y) if fit == 1 else max(scale_x, scale_y)
                draw_w = int(image.width() * scale)
                draw_h = int(image.height() * scale)
                draw_x = x + (w - draw_w) // 2
                draw_y = y + (h - draw_h) // 2
            paint = skia.Paint(AntiAlias=True)
            if fit == 2:
                canvas.save()
                canvas.clipRect(skia.Rect.MakeXYWH(x, y, w, h))
            canvas.drawImageRect(image,
                                 skia.Rect.MakeXYWH(0, 0, image.width(),
                                                    image.height()),
                                 skia.Rect.MakeXYWH(draw_x, draw_y, draw_w, draw_h),
                                 paint)
            if fit == 2:
                canvas.restore()
        else:
            say(f"skipping unknown display-list command '{kind}'")

    surface.makeImageSnapshot().save(str(output), skia.kPNG)


def capture_display_list(args: argparse.Namespace, oskel: Path) -> None:
    stubs = ensure_stub_library()
    for name, example, _title, output in selected(args):
        document = dump_display_list(oskel, example, stubs)
        render_display_list(document, output)
        say(f"wrote {output.relative_to(ROOT)} "
            f"({document['width']}x{document['height']}, "
            f"{len(document['commands'])} commands)")


def capture_gifs(args: argparse.Namespace, oskel: Path, stubs: Path) -> None:
    from PIL import Image

    for name, (example, output, offsets) in GIFS.items():
        if args.only and name not in args.only:
            continue
        frames = []
        with tempfile.TemporaryDirectory(prefix="oskel-gif-") as tmp:
            for index, offset in enumerate(offsets):
                document = dump_display_list(oskel, example, stubs,
                                             (str(offset),))
                frame = Path(tmp) / f"{index:03d}.png"
                render_display_list(document, frame, scale=GIF_SCALE)
                frames.append(Image.open(frame).convert(
                    "P", palette=Image.Palette.ADAPTIVE, colors=GIF_COLORS))
            output.parent.mkdir(parents=True, exist_ok=True)
            frames[0].save(output, save_all=True, append_images=frames[1:],
                           duration=GIF_FRAME_MS, loop=0, optimize=True,
                           disposal=2)
        say(f"wrote {output.relative_to(ROOT)} "
            f"({len(offsets)} frames, {document['width'] * GIF_SCALE}x"
            f"{document['height'] * GIF_SCALE})")


def selected(args: argparse.Namespace):
    for item in EXAMPLES:
        if args.only and item[0] not in args.only:
            continue
        yield item


def wait_for_window(title: str, env: dict[str, str],
                    timeout: float = 30.0) -> str:
    deadline = time.monotonic() + timeout
    pattern = f"^{re.escape(title)}$"
    while time.monotonic() < deadline:
        result = subprocess.run(["xdotool", "search", "--name", pattern],
                                env=env, capture_output=True, text=True)
        ids = [line.strip() for line in result.stdout.splitlines() if line.strip()]
        if ids:
            return ids[-1]
        time.sleep(0.2)
    raise SystemExit(f"[screenshots] the window '{title}' did not appear")


def stop_process(process: subprocess.Popen) -> None:
    if process.poll() is not None:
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
        process.wait(timeout=5)


def capture_native(args: argparse.Namespace) -> None:
    if not sys.platform.startswith("linux"):
        raise SystemExit(
            "[screenshots] the native renderer captures an X11 window; use "
            "--renderer display-list on this platform")

    needed = ("Xvfb", "xdotool", "import", "cmake", "ninja", "git", "curl",
              "pkg-config", "cc")
    ensure_apt(LINUX_NATIVE_PACKAGES,
               missing=not all(have(tool) for tool in needed))
    try:
        prepared = run([sys.executable, str(ROOT / "tools/prepare_ui_deps.py"),
                        "--vcpkg-root", str(VCPKG_DIR),
                        "--cache", str(VCPKG_CACHE)], capture=True)
    except subprocess.CalledProcessError as error:
        raise SystemExit(
            "[screenshots] prepare_ui_deps.py failed\n"
            f"stdout:\n{error.stdout}\nstderr:\n{error.stderr}") from error
    prefixes = prepared.stdout or ""
    cmake_path = ""
    for line in reversed(prefixes.splitlines()):
        if line.startswith("CMAKE_PREFIX_PATH="):
            cmake_path = line.split("=", 1)[1].strip()
            break
    if not cmake_path:
        raise SystemExit("[screenshots] prepare_ui_deps.py did not report CMAKE_PREFIX_PATH")
    # The helper prints the environment form (os.pathsep); the CMake cache
    # variable is always a semicolon-separated list.
    cmake_path = cmake_path.replace(os.pathsep, ";")

    cmake = find_cmake(UI_BUILD_DIR)
    configure = [cmake, "-S", str(ROOT), "-B", str(UI_BUILD_DIR),
                 "-DCMAKE_BUILD_TYPE=Release",
                 f"-DCMAKE_PREFIX_PATH={cmake_path}"]
    if not (UI_BUILD_DIR / "CMakeCache.txt").exists():
        configure[4:4] = ["-G", "Ninja"]
    run(configure)
    run([cmake, "--build", str(UI_BUILD_DIR), "--target", "oskel", "skia_shim",
         "-j", str(max(1, os.cpu_count() or 1))])
    oskel = UI_BUILD_DIR / "oskel"
    if not oskel.exists():
        raise SystemExit(f"[screenshots] {oskel} was not built")

    display = None
    xvfb = None
    for number in range(97, 111):
        candidate = f":{number}"
        if (Path("/tmp/.X11-unix") / f"X{number}").exists():
            continue
        process = subprocess.Popen(
            ["Xvfb", candidate, "-screen", "0", "1600x1200x24", "-nolisten", "tcp"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            start_new_session=True)
        for _ in range(100):
            probe = subprocess.run(["xdpyinfo", "-display", candidate],
                                   stdout=subprocess.DEVNULL,
                                   stderr=subprocess.DEVNULL)
            if probe.returncode == 0:
                display, xvfb = candidate, process
                break
            time.sleep(0.1)
        if display:
            break
        stop_process(process)
    if display is None or xvfb is None:
        raise SystemExit("[screenshots] Xvfb did not start")
    try:

        env = os.environ.copy()
        env["DISPLAY"] = display
        env["SDL_AUDIODRIVER"] = "dummy"
        env["SDL_VIDEODRIVER"] = "x11"
        env.pop("OSKEL_MODULE_ROOT", None)
        for name, example, title, output in selected(args):
            output.parent.mkdir(parents=True, exist_ok=True)
            process = subprocess.Popen([str(oskel), str(example)], cwd=ROOT,
                                       env=env, start_new_session=True,
                                       stdout=subprocess.DEVNULL,
                                       stderr=subprocess.PIPE, text=True)
            try:
                window = wait_for_window(title, env)
                time.sleep(1.0)
                run(["import", "-window", window, str(output)], env=env)
            finally:
                stop_process(process)
            if process.returncode not in (0, -signal.SIGTERM, -signal.SIGKILL):
                error = (process.stderr.read() if process.stderr else "") or ""
                raise SystemExit(
                    f"[screenshots] {example.name} exited {process.returncode}\n{error}")
            say(f"wrote {output.relative_to(ROOT)}")
    finally:
        stop_process(xvfb)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--renderer", choices=("display-list", "native"),
                        default="display-list",
                        help="display-list (default, fast) or native (real window)")
    parser.add_argument("--only", action="append", choices=[item[0] for item in EXAMPLES],
                        help="capture one example (repeatable)")
    parser.add_argument("--build-dir", type=Path, default=BUILD_DIR,
                        help="engine build directory (default: build)")
    parser.add_argument("--no-install", action="store_true",
                        help="never install packages; fail when one is missing")
    parser.add_argument("--no-build", action="store_true",
                        help="use the existing engine binary without rebuilding")
    parser.add_argument("--gif", action="store_true",
                        help="also render the animated examples as GIFs")
    args = parser.parse_args()
    args.build_dir = args.build_dir.resolve()

    if args.renderer == "native":
        if args.gif:
            raise SystemExit("[screenshots] --gif needs the display-list renderer")
        capture_native(args)
    else:
        ensure_skia_python(args)
        if args.gif:
            ensure_pillow(args)
        oskel = ensure_engine(args)
        capture_display_list(args, oskel)
        if args.gif:
            capture_gifs(args, oskel, ensure_stub_library())
    return 0


if __name__ == "__main__":
    sys.exit(main())
