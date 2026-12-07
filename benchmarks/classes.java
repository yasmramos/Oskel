// Benchmark: build and use objects with methods. Same algorithm as
// `classes.oskl`; the class file is named after the benchmark, like `startup`.
public final class classes {
  static final class Point {
    long x, y;

    Point(long x, long y) {
      this.x = x;
      this.y = y;
    }

    Point add(Point o) {
      return new Point(x + o.x, y + o.y);
    }

    long dot(Point o) {
      return x * o.x + y * o.y;
    }

    void shift(long dx) {
      x += dx;
    }
  }

  public static void main(String[] args) {
    final long n = 200000;
    Point p = new Point(1, 2);
    Point q = new Point(3, 5);
    long acc = 0;
    for (long i = 0; i < n; i++) {
      Point r = p.add(q);
      acc += r.dot(p);
      p.shift(1);
    }
    System.out.printf("classes %d %d%n", acc, n);
  }
}
