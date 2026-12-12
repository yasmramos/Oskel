"""Cross-check `std.zip` against Python's `zipfile`: our archives must read
there, and its archives must read here."""
import io
import subprocess
import sys
import zipfile

OSKEL, OURS, THEIRS = sys.argv[1], sys.argv[2], sys.argv[3]
TEXT = ("The quick brown fox jumps over the lazy dog. " * 60).encode()


def run(script, stdin=None):
    return subprocess.run([OSKEL, script], input=stdin, capture_output=True, check=True)


ours = {}
for line in run(OURS).stdout.decode().splitlines():
    key, _, payload = line.partition(":")
    ours[key] = bytes.fromhex(payload)

with zipfile.ZipFile(io.BytesIO(ours["basic"])) as archive:
    assert archive.namelist() == ["text.txt", "raw.bin", "empty.txt"], archive.namelist()
    assert archive.read("text.txt") == TEXT
    assert archive.read("raw.bin") == bytes([0, 1, 2, 250, 251, 252])
    assert archive.read("empty.txt") == b""
    assert archive.getinfo("text.txt").compress_type == zipfile.ZIP_DEFLATED
    assert archive.getinfo("raw.bin").compress_type == zipfile.ZIP_STORED
    assert archive.testzip() is None

with zipfile.ZipFile(io.BytesIO(ours["utf8"])) as archive:
    assert archive.namelist() == ["dir/ñandú.txt"], archive.namelist()
    assert archive.read("dir/ñandú.txt") == "acentos".encode()

with zipfile.ZipFile(io.BytesIO(ours["empty"])) as archive:
    assert archive.namelist() == []


def build(entries):
    buffer = io.BytesIO()
    with zipfile.ZipFile(buffer, "w") as archive:
        for name, data, method in entries:
            archive.writestr(name, data, compress_type=method)
    return buffer.getvalue()


cases = {
    "deflate": build([("hello.txt", TEXT, zipfile.ZIP_DEFLATED),
                      ("empty.txt", b"", zipfile.ZIP_DEFLATED)]),
    "stored": build([("raw.bin", bytes(range(256)), zipfile.ZIP_STORED)]),
    "utf8": build([("dir/ñandú.txt", "acentos".encode(), zipfile.ZIP_DEFLATED)]),
    "nested": build([("a/b/c.txt", b"deep", zipfile.ZIP_DEFLATED),
                     ("a/b/d.bin", bytes([9, 8, 7]), zipfile.ZIP_STORED)]),
}
stdin = "".join("%s:%s\n" % (k, v.hex()) for k, v in cases.items())
results = {}
for line in run(THEIRS, stdin.encode()).stdout.decode().splitlines():
    name, _, rest = line.partition(":")
    status, _, payload = rest.partition(":")
    results[name] = (status, payload)

expected = {
    "deflate": [("hello.txt", TEXT), ("empty.txt", b"")],
    "stored": [("raw.bin", bytes(range(256)))],
    "utf8": [("dir/ñandú.txt", "acentos".encode())],
    "nested": [("a/b/c.txt", b"deep"), ("a/b/d.bin", bytes([9, 8, 7]))],
}
for name, entries in expected.items():
    status, payload = results[name]
    assert status == "ok", (name, results[name])
    got = dict(part.split("=", 1) for part in payload.split(";"))
    for entry, data in entries:
        assert entry in got, (name, entry, got.keys())
        assert bytes.fromhex(got[entry]) == data, (name, entry)
print("zip interop ok")
