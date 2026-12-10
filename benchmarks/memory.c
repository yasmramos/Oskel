// Benchmark: hold n strings live at once and sum their lengths. Same algorithm
// as `memory.oskl`: the array of live `char *` is what the peak RSS compares,
// so the strings are heap-allocated one by one and freed at the end.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void) {
  const int n = 200000;
  char** xs = malloc((size_t)n * sizeof *xs);
  if (xs == NULL) return 70;
  for (int i = 0; i < n; i++) {
    char buf[32];
    int len = snprintf(buf, sizeof buf, "item-%d-padpadpad", i);
    xs[i] = malloc((size_t)len + 1);
    if (xs[i] == NULL) return 70;
    memcpy(xs[i], buf, (size_t)len + 1);
  }
  size_t total = 0;
  for (int i = 0; i < n; i++) total += strlen(xs[i]);
  for (int i = 0; i < n; i++) free(xs[i]);
  free(xs);
  printf("%zu\n", total);
  return 0;
}
