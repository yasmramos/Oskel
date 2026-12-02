"""Benchmark: a 20 000 000-iteration integer loop.

Same algorithm as `arith.oskl`: `s = s + i * 2` in the language's own integers.
"""

s = 0
for i in range(20000000):
    s = s + i * 2

print(f"arith {s}")
