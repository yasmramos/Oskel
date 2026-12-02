-- Benchmark: a 20 000 000-iteration integer loop. Same algorithm as
-- `arith.oskl`.
local s = 0
for i = 0, 20000000 - 1 do
  s = s + i * 2
end
print("arith " .. s)
