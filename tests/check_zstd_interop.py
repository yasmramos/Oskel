"""Cross-check `std.zstd` against Python's `zstandard`, the reference
implementation: our frames must decode there, and its frames must decode here
(or be refused by name while compressed blocks are not implemented)."""
import os
import subprocess
import sys
import zstandard

OSKEL, OURS, THEIRS = sys.argv[1], sys.argv[2], sys.argv[3]
TEXT = ("The quick brown fox jumps over the lazy dog. " * 60).encode()


def run(script, stdin=None):
    return subprocess.run([OSKEL, script], input=stdin, capture_output=True, check=True)


ours = {}
for line in run(OURS).stdout.decode().splitlines():
    key, _, payload = line.partition(":")
    ours[key] = bytes.fromhex(payload)

d = zstandard.ZstdDecompressor()
assert d.decompress(ours["text"]) == TEXT
assert d.decompress(ours["empty"]) == b""
assert d.decompress(ours["zeros"]) == b"\x07" * 5000
assert d.decompress(ours["bytes"]) == bytes(range(256))

c = zstandard.ZstdCompressor(level=1, write_checksum=True, write_content_size=True)
random = os.urandom(8192)
other = os.urandom(4096)
cases = {
    "raw": c.compress(random),
    "skip": b"\x50\x2a\x4d\x18" + (3).to_bytes(4, "little") + b"abc" + c.compress(other),
    "concat": c.compress(random) + c.compress(other),
}
compressed = c.compress(TEXT)
stdin = "".join("%s:%s\n" % (k, v.hex()) for k, v in cases.items())
stdin += "text:%s\n" % compressed.hex()
out = run(THEIRS, stdin.encode()).stdout.decode().splitlines()
results = {}
for line in out:
    name, _, rest = line.partition(":")
    status, _, payload = rest.partition(":")
    results[name] = (status, payload)

expected = {
    "raw": random,
    "skip": other,
    "concat": random + other,
}
for name, payload in expected.items():
    status, value = results[name]
    assert status == "ok", (name, results[name])
    assert bytes.fromhex(value) == payload, name
status, message = results["text"]
assert status == "err" and "compressed blocks" in message, results["text"]
print("zstd interop ok")
