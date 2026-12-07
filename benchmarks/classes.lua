-- Benchmark: build and use objects with methods. Lua has no classes, so the
-- object is a table with a metatable whose `__index` holds the methods; this
-- is the no-syntax reference point.
local Point = {}
Point.__index = Point

function Point.new(x, y)
  return setmetatable({ x = x, y = y }, Point)
end

function Point:add(o)
  return Point.new(self.x + o.x, self.y + o.y)
end

function Point:dot(o)
  return self.x * o.x + self.y * o.y
end

function Point:shift(dx)
  self.x = self.x + dx
  return self
end

local n = 200000
local p = Point.new(1, 2)
local q = Point.new(3, 5)
local acc = 0
for _ = 1, n do
  local r = p:add(q)
  acc = acc + r:dot(p)
  p:shift(1)
end
print(string.format("classes %d %d", acc, n))
