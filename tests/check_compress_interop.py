"""Decode the streams printed by `compress_interop.oskl` with Python's
gzip/zlib, the independent implementation the round-trip fixture cannot be."""
import gzip
import sys
import zlib

TEXT = ("The quick brown fox jumps over the lazy dog. " * 60).encode()

streams = {}
for line in open(sys.argv[1], encoding="utf-8").read().splitlines():
    key, _, payload = line.partition(":")
    streams[key] = bytes.fromhex(payload)

assert gzip.decompress(streams["GZ"]) == TEXT, "gzip text mismatch"
assert zlib.decompress(streams["ZL"]) == TEXT, "zlib text mismatch"
assert gzip.decompress(streams["BY"]) == bytes(range(256)), "gzip bytes mismatch"
assert len(streams["GZ"]) < len(TEXT) // 4, "the encoder did not compress"
print("compress interop ok")
