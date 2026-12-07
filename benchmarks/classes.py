# Benchmark: build and use objects with methods. Same algorithm as
# `classes.oskl`.
class Point:
    def __init__(self, x, y):
        self.x = x
        self.y = y

    def add(self, o):
        return Point(self.x + o.x, self.y + o.y)

    def dot(self, o):
        return self.x * o.x + self.y * o.y

    def shift(self, dx):
        self.x += dx
        return self


n = 200000
p = Point(1, 2)
q = Point(3, 5)
acc = 0
for _ in range(n):
    r = p.add(q)
    acc += r.dot(p)
    p.shift(1)
print(f"classes {acc} {n}")
