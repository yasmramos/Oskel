// Benchmark: a 20 000 000-iteration integer loop. Same algorithm as
// `arith.oskl`; `-O2` may fold the sum into a closed form, which is a property
// of the compiler and not of the language.
#include <stdio.h>

int main(void) {
  long long s = 0;
  for (long long i = 0; i < 20000000; i++) s = s + i * 2;
  printf("arith %lld\n", s);
  return 0;
}
