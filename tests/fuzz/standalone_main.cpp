// Standalone driver for the fuzz harnesses, used when the compiler is not
// clang (libFuzzer needs `-fsanitize=fuzzer`).
//
// It runs `LLVMFuzzerTestOneInput` over every file given on the command line,
// and over every `.oskl` file in a directory argument. That keeps the harness
// compiled and the corpus executed on Linux, Windows and macOS, where the
// clang-only fuzzing job is not available.

#ifdef OSKEL_FUZZ_STANDALONE

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

namespace fs = std::filesystem;

namespace {

int runFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    std::fprintf(stderr, "fuzz: cannot read %s\n", path.string().c_str());
    return 1;
  }
  const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  LLVMFuzzerTestOneInput(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  int failures = 0;
  int files = 0;
  for (int i = 1; i < argc; ++i) {
    const fs::path path = argv[i];
    if (fs::is_directory(path)) {
      for (const fs::directory_entry& entry : fs::directory_iterator(path)) {
        if (entry.path().extension() == ".oskl") {
          failures += runFile(entry.path());
          ++files;
        }
      }
    } else {
      failures += runFile(path);
      ++files;
    }
  }
  std::printf("fuzz standalone: %d file(s)\n", files);
  return failures == 0 ? 0 : 1;
}

#endif  // OSKEL_FUZZ_STANDALONE
