// C functions that take a callback receiving a struct by value, and the
// return-shape counterparts. The shapes are what the System V AMD64 ABI
// distinguishes: `Point` (8 bytes, INTEGER eightbyte) and `Text` (pointer plus
// int) travel in registers, `Mixed` is INTEGER + SSE, and `Big` (24 bytes) is
// class MEMORY and arrives on the stack.
typedef struct {
  int x;
  int y;
} Point;

typedef struct {
  int i;
  double d;
} Mixed;

typedef struct {
  long long a;
  long long b;
  long long c;
} Big;

typedef struct {
  const char* label;
  int n;
} Text;

int apply_point(int (*cb)(Point), int x, int y) {
  Point p = {x, y};
  return cb(p);
}

int apply_mixed(int (*cb)(Mixed), int i, double d) {
  Mixed m = {i, d};
  return cb(m);
}

long long apply_big(long long (*cb)(Big), long long a, long long b, long long c) {
  Big value = {a, b, c};
  return cb(value);
}

int apply_text(int (*cb)(Text), const char* label, int n) {
  Text value = {label, n};
  return cb(value);
}

Point apply_point_return(Point (*cb)(Point), int x, int y) {
  Point p = {x, y};
  return cb(p);
}

Big apply_big_return(Big (*cb)(Big), long long a, long long b, long long c) {
  Big value = {a, b, c};
  return cb(value);
}
