// Benchmark: build and use objects with methods. C has no classes, so the
// "object" is a struct and the methods are functions taking it by pointer;
// this is the no-dispatch reference point.
#include <stdio.h>

typedef struct {
  long long x, y;
} Point;

static Point point_make(long long x, long long y) {
  Point p = {x, y};
  return p;
}

static Point point_add(const Point* a, const Point* b) {
  return point_make(a->x + b->x, a->y + b->y);
}

static long long point_dot(const Point* a, const Point* b) { return a->x * b->x + a->y * b->y; }

static void point_shift(Point* p, long long dx) { p->x += dx; }

int main(void) {
  const long long n = 200000;
  Point p = point_make(1, 2);
  Point q = point_make(3, 5);
  long long acc = 0;
  for (long long i = 0; i < n; i++) {
    Point r = point_add(&p, &q);
    acc += point_dot(&r, &p);
    point_shift(&p, 1);
  }
  printf("classes %lld %lld\n", acc, n);
  return 0;
}
