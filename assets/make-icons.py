#!/usr/bin/env python3
"""Generates every Oskel icon from one piece of geometry.

The mark is a rounded square in the language's blue with a white ring and an
amber dot inside it: the "O" of Oskel, legible at 16 px and distinctive at
1024 px. This file is the single source of truth -- the SVG, the PNGs, the
Windows `.ico` and the macOS `.icns` are all rendered from `render()`, so the
packaging formats cannot drift from each other.

Usage:
    python3 assets/make-icons.py            # regenerate every asset in place
    python3 assets/make-icons.py --check    # re-render and compare, no writes

`--check` is what `tests/check_icons.cmake` runs: it decodes the committed PNGs
back to RGBA and compares them with a fresh render, so a zlib version that
compresses differently does not fail the check while a stale icon does.

Only the Python standard library is used (`zlib`, `struct`), because the
artifacts workflow must not need Pillow on any of the three runners.
"""

from __future__ import annotations

import os
import struct
import sys
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ASSETS = os.path.join(ROOT, "assets")
VSCODE = os.path.join(ROOT, "editors", "vscode", "icons")
NETBEANS = os.path.join(ROOT, "editors", "netbeans", "src", "org", "netbeans", "modules", "oskel")

# Palette. The badge is a vertical gradient; the ring and dot are flat.
BADGE_TOP = (0x1D, 0x2B, 0x6B)
BADGE_BOTTOM = (0x2F, 0x6F, 0xD8)
RING = (0xFF, 0xFF, 0xFF)
DOT = (0xF5, 0xA6, 0x23)

# Geometry in fractions of the icon size.
BADGE_INSET = 0.045
BADGE_RADIUS = 0.225
RING_OUTER = 0.315
RING_INNER = 0.185
DOT_RADIUS = 0.068

# The file icon is a sheet of paper with a folded corner, carrying the same ring
# and dot a little smaller, so a `.oskl` file reads as "Oskel document" next to
# the language badge.
FILE_LEFT = 0.13
FILE_TOP = 0.05
FILE_RIGHT = 0.87
FILE_BOTTOM = 0.95
FILE_RADIUS = 0.07
FILE_FOLD = 0.26
FILE_RING_OUTER = 0.155
FILE_RING_INNER = 0.092
FILE_DOT_RADIUS = 0.034
FILE_RING_CENTRE = 0.57

PNG_SIZES = (16, 24, 32, 48, 64, 128, 256, 512, 1024)
ICO_SIZES = (16, 24, 32, 48, 64, 128, 256)
# Frames up to 128 px travel as 32-bit DIBs and only the 256 px frame is
# PNG-compressed: that is the layout every Windows version and every icon loader
# (Inno Setup's `SetupIconFile`, rc.exe, windres) reads, and Explorer needs the
# PNG frame for the large-icon views.
ICO_DIB_MAX = 128
ICNS_TYPES = (
    (32, b"ic11"),
    (64, b"ic12"),
    (128, b"ic07"),
    (256, b"ic08"),
    (512, b"ic09"),
    (1024, b"ic10"),
)

SUPERSAMPLE = 4


# --------------------------------------------------------------------------- geometry
def _rounded_rect_inside(x: float, y: float, size: float) -> bool:
    """True when (x, y) is inside the badge, whose corners are rounded."""
    inset = BADGE_INSET * size
    lo, hi = inset, size - inset
    radius = BADGE_RADIUS * size
    if x < lo or y < lo or x > hi or y > hi:
        return False
    # Distance to the nearest corner circle, zero along the straight edges.
    cx = min(max(x, lo + radius), hi - radius)
    cy = min(max(y, lo + radius), hi - radius)
    return (x - cx) ** 2 + (y - cy) ** 2 <= radius * radius


def _page_inside(x: float, y: float, size: float) -> bool:
    """True when (x, y) is inside the document sheet, whose corner is folded."""
    left, top = FILE_LEFT * size, FILE_TOP * size
    right, bottom = FILE_RIGHT * size, FILE_BOTTOM * size
    radius, fold = FILE_RADIUS * size, FILE_FOLD * size
    if x < left or y < top or x > right or y > bottom:
        return False
    # The cut corner: everything past the diagonal `right - fold -> top + fold`
    # is outside the sheet.
    if x > right - fold and y < top + fold and (x - (right - fold)) > (top + fold - y):
        return False
    cx = min(max(x, left + radius), right - radius)
    cy = min(max(y, top + radius), bottom - radius)
    return (x - cx) ** 2 + (y - cy) ** 2 <= radius * radius


def _blend(dst: list, colour: tuple, coverage: float) -> None:
    if coverage <= 0.0:
        return
    if coverage > 1.0:
        coverage = 1.0
    alpha = coverage + dst[3] / 255.0 * (1.0 - coverage)
    for i in range(3):
        dst[i] = int(
            round((colour[i] * coverage + dst[i] * dst[3] / 255.0 * (1.0 - coverage)) / alpha)
        )
    dst[3] = int(round(alpha * 255.0))


def _render(
    size: int, outer, ring_centre: float, ring_outer: float, ring_inner: float, dot_radius: float
) -> bytes:
    """Rasterises `outer` filled with the badge gradient, a white ring and a dot."""
    pixels = bytearray(size * size * 4)
    step = 1.0 / SUPERSAMPLE
    samples = SUPERSAMPLE * SUPERSAMPLE
    centre = size / 2.0
    for py in range(size):
        # The gradient is evaluated per pixel, not per sample: it does not
        # benefit from supersampling and this keeps the loop cheap.
        t = py / max(size - 1, 1)
        badge = tuple(
            int(round(BADGE_TOP[i] + (BADGE_BOTTOM[i] - BADGE_TOP[i]) * t)) for i in range(3)
        )
        for px in range(size):
            badge_cov = ring_cov = dot_cov = 0
            for sy in range(SUPERSAMPLE):
                y = py + (sy + 0.5) * step
                for sx in range(SUPERSAMPLE):
                    x = px + (sx + 0.5) * step
                    if not outer(x, y, size):
                        continue
                    badge_cov += 1
                    d = ((x - centre) ** 2 + (y - ring_centre * size) ** 2) ** 0.5
                    if ring_inner * size <= d <= ring_outer * size:
                        ring_cov += 1
                    elif d <= dot_radius * size:
                        dot_cov += 1
            dst = [0, 0, 0, 0]
            _blend(dst, badge, badge_cov / samples)
            _blend(dst, RING, ring_cov / samples)
            _blend(dst, DOT, dot_cov / samples)
            offset = (py * size + px) * 4
            pixels[offset : offset + 4] = bytes(dst)
    return bytes(pixels)


def render(size: int) -> bytes:
    """The language badge: `size` x `size` RGBA8, row-major from the top."""
    return _render(size, _rounded_rect_inside, 0.5, RING_OUTER, RING_INNER, DOT_RADIUS)


def render_file(size: int) -> bytes:
    """The `.oskl` document icon, same palette as the badge."""
    return _render(
        size, _page_inside, FILE_RING_CENTRE, FILE_RING_OUTER, FILE_RING_INNER, FILE_DOT_RADIUS
    )


# --------------------------------------------------------------------------- PNG
def _png_chunk(tag: bytes, payload: bytes) -> bytes:
    return (
        struct.pack(">I", len(payload))
        + tag
        + payload
        + struct.pack(">I", zlib.crc32(tag + payload) & 0xFFFFFFFF)
    )


def encode_png(size: int, rgba: bytes) -> bytes:
    stride = size * 4
    raw = bytearray()
    for y in range(size):
        raw.append(0)  # filter: none, so the encoder stays trivial and stable
        raw += rgba[y * stride : (y + 1) * stride]
    header = struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)
    return (
        b"\x89PNG\r\n\x1a\n"
        + _png_chunk(b"IHDR", header)
        + _png_chunk(b"IDAT", zlib.compress(bytes(raw), 9))
        + _png_chunk(b"IEND", b"")
    )


def decode_png(data: bytes) -> tuple:
    """Decodes the subset `encode_png` writes: 8-bit RGBA, no interlacing."""
    if not data.startswith(b"\x89PNG\r\n\x1a\n"):
        raise SystemExit("icon: not a PNG file")
    pos = 8
    width = height = 0
    idat = bytearray()
    while pos < len(data):
        (length,) = struct.unpack(">I", data[pos : pos + 4])
        tag = data[pos + 4 : pos + 8]
        payload = data[pos + 8 : pos + 8 + length]
        pos += 12 + length
        if tag == b"IHDR":
            width, height, depth, colour, _, _, interlace = struct.unpack(">IIBBBBB", payload)
            if (depth, colour, interlace) != (8, 6, 0):
                raise SystemExit("icon: unexpected PNG format")
        elif tag == b"IDAT":
            idat += payload
        elif tag == b"IEND":
            if pos != len(data):
                raise SystemExit("icon: trailing bytes after IEND")
            break
    raw = zlib.decompress(bytes(idat))
    stride = width * 4
    out = bytearray()
    for y in range(height):
        start = y * (stride + 1)
        if raw[start] != 0:
            raise SystemExit("icon: unexpected PNG filter")
        out += raw[start + 1 : start + 1 + stride]
    return width, height, bytes(out)


# --------------------------------------------------------------------------- ICO
def _dib_frame(size: int, rgba: bytes) -> bytes:
    """A 32-bit bottom-up DIB with an empty AND mask, as ICO frames store them."""
    header = struct.pack(
        "<IiiHHIIiiII", 40, size, size * 2, 1, 32, 0, size * size * 4, 0, 0, 0, 0
    )
    rows = bytearray()
    for y in range(size - 1, -1, -1):
        row = rgba[y * size * 4 : (y + 1) * size * 4]
        for x in range(size):
            r, g, b, a = row[x * 4 : x * 4 + 4]
            rows += bytes((b, g, r, a))
    mask_stride = ((size + 31) // 32) * 4
    return header + bytes(rows) + bytes(mask_stride * size)


def encode_ico(frames: dict) -> bytes:
    entries = []
    payloads = []
    offset = 6 + 16 * len(frames)
    for size in sorted(frames):
        if size <= ICO_DIB_MAX:
            payload = _dib_frame(size, frames[size])
        else:
            payload = encode_png(size, frames[size])
        entries.append(
            struct.pack(
                "<BBBBHHII",
                0 if size >= 256 else size,
                0 if size >= 256 else size,
                0,
                0,
                1,
                32,
                len(payload),
                offset,
            )
        )
        payloads.append(payload)
        offset += len(payload)
    return struct.pack("<HHH", 0, 1, len(frames)) + b"".join(entries) + b"".join(payloads)


# --------------------------------------------------------------------------- ICNS
def encode_icns(frames: dict) -> bytes:
    body = b""
    for size, tag in ICNS_TYPES:
        png = encode_png(size, frames[size])
        body += tag + struct.pack(">I", len(png) + 8) + png
    return b"icns" + struct.pack(">I", len(body) + 8) + body


# --------------------------------------------------------------------------- SVG
def _svg_header(size: int) -> str:
    return (
        '<svg xmlns="http://www.w3.org/2000/svg" width="{s}" height="{s}" '
        'viewBox="0 0 {s} {s}" role="img" aria-label="Oskel">\n'
        "  <defs>\n"
        '    <linearGradient id="badge" x1="0" y1="0" x2="0" y2="1">\n'
        '      <stop offset="0" stop-color="{top}"/>\n'
        '      <stop offset="1" stop-color="{bottom}"/>\n'
        "    </linearGradient>\n"
        "  </defs>\n"
    ).format(s=size, top="#%02X%02X%02X" % BADGE_TOP, bottom="#%02X%02X%02X" % BADGE_BOTTOM)


def _svg_mark(size: int, centre_y: float, outer: float, inner: float, dot: float) -> str:
    centre = size / 2.0
    return (
        '  <circle cx="{c}" cy="{cy}" r="{ro}" fill="none" stroke="#FFFFFF" '
        'stroke-width="{sw}"/>\n'
        '  <circle cx="{c}" cy="{cy}" r="{d}" fill="{dot}"/>\n'
        "</svg>\n"
    ).format(
        c=round(centre, 3),
        cy=round(centre_y * size, 3),
        ro=round((outer + inner) / 2.0 * size, 3),
        sw=round((outer - inner) * size, 3),
        d=round(dot * size, 3),
        dot="#%02X%02X%02X" % DOT,
    )


def encode_svg(size: int = 1024) -> str:
    """The language badge as vector art, for the editor."""
    inset = BADGE_INSET * size
    return _svg_header(size) + '  <rect x="{x}" y="{x}" width="{w}" height="{w}" rx="{r}" fill="url(#badge)"/>\n'.format(
        x=round(inset, 3),
        w=round(size - 2 * inset, 3),
        r=round(BADGE_RADIUS * size, 3),
    ) + _svg_mark(size, 0.5, RING_OUTER, RING_INNER, DOT_RADIUS)


def encode_file_svg(size: int = 128) -> str:
    """The `.oskl` document icon as vector art: a folded sheet with the mark."""
    left, top = FILE_LEFT * size, FILE_TOP * size
    right, bottom = FILE_RIGHT * size, FILE_BOTTOM * size
    fold = FILE_FOLD * size
    radius = FILE_RADIUS * size
    path = (
        "M {x0} {y0} H {xf} L {x1} {yf} V {y1} H {x0} Z"
    ).format(
        x0=round(left, 3),
        y0=round(top + radius, 3),
        xf=round(right - fold, 3),
        x1=round(right, 3),
        yf=round(top + fold, 3),
        y1=round(bottom - radius, 3),
    )
    return (
        _svg_header(size)
        + '  <path d="{}" fill="url(#badge)" stroke="url(#badge)" stroke-width="{}" '
        'stroke-linejoin="round"/>\n'.format(path, round(radius * 2, 3))
        + _svg_mark(size, FILE_RING_CENTRE, FILE_RING_OUTER, FILE_RING_INNER, FILE_DOT_RADIUS)
    )


def _decode_dib(blob: bytes, size: int) -> bytes:
    """Decodes a 32-bit bottom-up DIB frame into top-down RGBA8 pixels."""
    header, width, height, _, bits, compression = struct.unpack_from("<IiiHHI", blob, 0)
    # An ICO DIB stores the XOR bitmap and the AND mask as one image, so its
    # height is twice the icon's.
    if (width, abs(height), bits, compression) != (size, size * 2, 32, 0):
        raise SystemExit("icon: unexpected DIB frame")
    stride = width * 4
    out = bytearray()
    for y in range(size - 1, -1, -1):
        row = blob[header + y * stride : header + (y + 1) * stride]
        for x in range(size):
            b, g, r, a = row[4 * x : 4 * x + 4]
            out += bytes((r, g, b, a))
    return bytes(out)


def decode_ico(data: bytes) -> dict:
    """Maps each frame's size to its pixels, so a re-compression is not a drift."""
    count = struct.unpack_from("<H", data, 4)[0]
    frames = {}
    for index in range(count):
        width, _, _, _, _, _, size, offset = struct.unpack_from("<BBBBHHII", data, 6 + 16 * index)
        blob = data[offset : offset + size]
        side = width or 256
        frames[side] = decode_png(blob)[2] if blob.startswith(b"\x89PNG") else _decode_dib(blob, side)
    return frames


def decode_icns(data: bytes) -> dict:
    """Maps each element type to its pixels; every element this tool writes is a PNG."""
    frames = {}
    offset = 8
    while offset + 8 <= len(data):
        kind = data[offset : offset + 4].decode("ascii", "replace")
        size = struct.unpack_from(">I", data, offset + 4)[0]
        payload = data[offset + 8 : offset + size]
        frames[kind] = decode_png(payload)[2]
        offset += size
    return frames


# --------------------------------------------------------------------------- driver
FILE_PNG_SIZES = (16, 24, 32, 48, 64, 128, 256)


def targets() -> dict:
    frames = {size: render(size) for size in PNG_SIZES}
    file_frames = {size: render_file(size) for size in FILE_PNG_SIZES}
    out = {}
    for size in PNG_SIZES:
        out[os.path.join(ASSETS, "oskel-%d.png" % size)] = encode_png(size, frames[size])
    for size in FILE_PNG_SIZES:
        out[os.path.join(ASSETS, "oskel-file-%d.png" % size)] = encode_png(size, file_frames[size])
    out[os.path.join(ASSETS, "oskel.ico")] = encode_ico({s: frames[s] for s in ICO_SIZES})
    out[os.path.join(ASSETS, "oskel.icns")] = encode_icns(frames)
    out[os.path.join(ASSETS, "oskel-icon.svg")] = encode_svg().encode()
    # The editor takes a 128 px PNG for the marketplace (which refuses SVG) and
    # the vectors for the language and file icons, which VS Code renders.
    out[os.path.join(VSCODE, "oskel.png")] = encode_png(128, frames[128])
    out[os.path.join(VSCODE, "oskel.svg")] = encode_svg(128).encode()
    out[os.path.join(VSCODE, "oskel-file.svg")] = encode_file_svg().encode()
    # The NetBeans module shows the same mark in the project tree and the plugin
    # list; it has no file-icon theme to feed, so the 128 px PNG is the whole set.
    out[os.path.join(NETBEANS, "oskel.png")] = encode_png(128, frames[128])
    return out


def _decoded(path: str, data: bytes) -> object:
    """What the comparison sees: pixels for a raster container, bytes otherwise."""
    if path.endswith(".png"):
        return decode_png(data)[2]
    if path.endswith(".ico"):
        return decode_ico(data)
    if path.endswith(".icns"):
        return decode_icns(data)
    if path.endswith(".svg"):
        # Git checks a text file out with CRLF where `core.autocrlf` is on (the
        # Windows runners), so the line endings a checkout carries are not part
        # of the artwork.
        return data.replace(b"\r\n", b"\n")
    return data


def check(rendered: dict) -> int:
    """Compares the committed assets with a fresh render, by pixels where it matters."""
    failures = []
    for path, data in sorted(rendered.items()):
        name = os.path.relpath(path, ROOT)
        if not os.path.exists(path):
            failures.append("%s is missing" % name)
            continue
        committed = open(path, "rb").read()
        if _decoded(path, committed) != _decoded(path, data):
            failures.append("%s is stale" % name)
    for failure in failures:
        print("check_icons: " + failure, file=sys.stderr)
    if failures:
        print("check_icons: run `python3 assets/make-icons.py`", file=sys.stderr)
    return 1 if failures else 0


def main(argv: list) -> int:
    rendered = targets()
    if "--check" in argv:
        return check(rendered)
    for path, data in rendered.items():
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as handle:
            handle.write(data)
        print("wrote %s (%d bytes)" % (os.path.relpath(path, ROOT), len(data)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
