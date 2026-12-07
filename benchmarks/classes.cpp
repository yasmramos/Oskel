// Benchmark: build and use objects with methods. Same algorithm as
// `classes.oskl`; `-O2` inlines the accessors, so this is the zero-overhead
// reference the other columns are read against.
#include <cstdio>

class Point {
 public:
  Point(long long x, long long y) : x(x), y(y) {}

  Point add(const Point& o) const { return Point(x + o.x, y + o.y); }
  long long dot(const Point& o) const { return x * o.x + y * o.y; }
  Point& shift(long long dx) {
    x += dx;
    return *this;
  }

  long long x, y;
};

int main() {
  const long long n = 200000;
  Point p(1, 2);
  Point q(3, 5);
  long long acc = 0;
  for (long long i = 0; i < n; i++) {
    Point r = p.add(q);
    acc += r.dot(p);
    p.shift(1);
  }
  std::printf("classes %lld %lld\n", acc, n);
  return 0;
}
