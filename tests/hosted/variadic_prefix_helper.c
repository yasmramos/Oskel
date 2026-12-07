// A C variadic whose fixed prefix carries a struct by value (BACKLOG §6 item
// 45). `Pair` is one eightbyte, so it travels in a GPR and shifts the tail;
// `Triple` is 24 bytes, so it is class MEMORY and travels on the stack.
#include <stdarg.h>
#include <stdint.h>

typedef struct {
  int32_t a;
  int32_t b;
} Pair;

typedef struct {
  double x;
  double y;
  double z;
} Triple;

int32_t prefix_pair_sum(Pair p, int32_t tailCount, ...) {
  int32_t total = p.a * 1000 + p.b;
  va_list ap;
  va_start(ap, tailCount);
  for (int32_t i = 0; i < tailCount; ++i) total += (int32_t)va_arg(ap, int);
  va_end(ap);
  return total;
}

int32_t prefix_triple_sum(Triple t, int32_t tailCount, ...) {
  int32_t total = (int32_t)(t.x * 100.0 + t.y * 10.0 + t.z);
  va_list ap;
  va_start(ap, tailCount);
  for (int32_t i = 0; i < tailCount; ++i) total += (int32_t)va_arg(ap, double);
  va_end(ap);
  return total;
}

// A scalar before the struct, so the struct is not the first register and the
// tail starts after both.
int32_t prefix_mixed(int32_t lead, Pair p, int32_t tailCount, ...) {
  int32_t total = lead * 100000 + p.a * 100 + p.b + tailCount;
  va_list ap;
  va_start(ap, tailCount);
  for (int32_t i = 0; i < tailCount; ++i) {
    if (i % 2 == 0) {
      total += (int32_t)va_arg(ap, int);
    } else {
      total += (int32_t)va_arg(ap, double);
    }
  }
  va_end(ap);
  return total;
}
