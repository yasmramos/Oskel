// Benchmark: append n integers to an array, then sum them. Same algorithm as
// `arrays.oskl`; `std::vector` doubles its block like C's `realloc` does.
#include <cstdio>
#include <vector>

int main() {
  const long n = 200000;
  std::vector<long long> xs;
  for (long i = 0; i < n; i++) xs.push_back(i);

  long long sum = 0;
  for (long long x : xs) sum += x;
  std::printf("arrays %lld %ld\n", sum, static_cast<long>(xs.size()));
  return 0;
}
