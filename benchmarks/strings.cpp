// Benchmark: build n short strings, join them with a comma, split them back and
// sum their lengths. Same algorithm as `strings.oskl`; `std::string` appends in
// amortized constant time, so this is the linear reference.
#include <cstdio>
#include <string>
#include <vector>

int main() {
  const int n = 20000;
  std::vector<std::string> parts;
  parts.reserve(static_cast<std::size_t>(n));
  std::size_t total = 0;
  for (int i = 0; i < n; i++) {
    parts.push_back("item-" + std::to_string(i));
    total += parts.back().size();
  }

  std::string text;
  text.reserve(total + static_cast<std::size_t>(n) - 1);
  for (int i = 0; i < n; i++) {
    if (i > 0) text += ',';
    text += parts[static_cast<std::size_t>(i)];
  }

  long words = 0;
  long chars = 0;
  std::size_t start = 0;
  for (std::size_t i = 0; i <= text.size(); i++) {
    if (i == text.size() || text[i] == ',') {
      words++;
      chars += static_cast<long>(i - start);
      start = i + 1;
    }
  }
  std::printf("strings %zu %ld %ld\n", text.size(), words, chars);
  return 0;
}
