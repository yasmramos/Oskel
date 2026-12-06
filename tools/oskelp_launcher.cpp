// `oskelp`: bootstrap for the Oskel implementation of the project manager.
//
// The implementation lives in `tools/oskelp/src/oskelp/*.oskl`. This executable
// only locates the engine and that source tree, then replaces itself with
// `oskel --no-jit <main.oskl> <args...>`. Keeping the bootstrap this small is
// deliberate: there is one implementation of the tool, written in Oskel.

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <system_error>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#endif

namespace fs = std::filesystem;

namespace {

constexpr const char* kSourceEnv = "OSKELP_SOURCE_DIR";

std::string environmentValue(const char* name) {
  const char* value = std::getenv(name);
  return value == nullptr ? std::string() : std::string(value);
}

fs::path executablePath() {
#if defined(_WIN32)
  std::vector<wchar_t> buffer(32768);
  const DWORD length =
      GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
  if (length > 0 && length < buffer.size()) {
    return fs::path(std::wstring(buffer.data(), length));
  }
#elif defined(__APPLE__)
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::string buffer(size, '\0');
  if (_NSGetExecutablePath(buffer.data(), &size) == 0) {
    std::error_code error;
    fs::path path = fs::weakly_canonical(fs::path(buffer.c_str()), error);
    return error ? fs::path(buffer.c_str()) : path;
  }
#else
  std::error_code error;
  fs::path path = fs::read_symlink("/proc/self/exe", error);
  if (!error) {
    return path;
  }
#endif
  return {};
}

// `argv[0]` may be a bare name when the launcher came from PATH. Resolve it
// there so the engine and the source tree can still be found beside it.
fs::path absoluteFromArgv0(const char* argv0) {
  fs::path given(argv0);
  std::error_code error;
  fs::path absolute = fs::absolute(given, error);
  if (error) {
    absolute = given;
  }
  if (given.has_parent_path()) {
    return absolute;
  }

  const std::string path = environmentValue("PATH");
#if defined(_WIN32)
  constexpr char kSeparator = ';';
  constexpr const char* kSuffix = ".exe";
#else
  constexpr char kSeparator = ':';
  constexpr const char* kSuffix = "";
#endif
  size_t start = 0;
  while (start <= path.size()) {
    const size_t end = path.find(kSeparator, start);
    const std::string directory =
        path.substr(start, end == std::string::npos ? std::string::npos : end - start);
    if (!directory.empty()) {
      fs::path candidate = fs::path(directory) / given;
      if (fs::exists(candidate)) {
        return candidate;
      }
      if (kSuffix[0] != '\0' && !candidate.has_extension()) {
        candidate += kSuffix;
        if (fs::exists(candidate)) {
          return candidate;
        }
      }
    }
    if (end == std::string::npos) {
      break;
    }
    start = end + 1;
  }
  return absolute;
}

std::vector<fs::path> sourceRoots(const fs::path& executable) {
  std::vector<fs::path> roots;
  const std::string override = environmentValue(kSourceEnv);
  if (!override.empty()) {
    roots.emplace_back(override);
  }
  const fs::path directory = executable.parent_path();
  roots.push_back(directory / ".." / "share" / "oskelp" / "src");
  roots.push_back(directory / ".." / ".." / "share" / "oskelp" / "src");
#ifdef OSKELP_BUILD_SOURCE_DIR
  roots.emplace_back(OSKELP_BUILD_SOURCE_DIR);
#endif
  roots.push_back(directory / ".." / "tools" / "oskelp" / "src");
  roots.push_back(directory / ".." / ".." / "tools" / "oskelp" / "src");
  return roots;
}

fs::path findSourceRoot(const fs::path& executable) {
  for (const fs::path& candidate : sourceRoots(executable)) {
    std::error_code error;
    if (fs::exists(candidate / "oskelp" / "main.oskl", error) && !error) {
      return candidate;
    }
  }
  return {};
}

std::string findEngine(const fs::path& directory, const char* environment, const char* name) {
  const std::string override = environmentValue(environment);
  if (!override.empty()) {
    return override;
  }
#if defined(_WIN32)
  const fs::path beside = directory / (std::string(name) + ".exe");
#else
  const fs::path beside = directory / name;
#endif
  std::error_code error;
  if (fs::exists(beside, error) && !error) {
    return beside.string();
  }
  return name;
}

void setEnvironment(const char* name, const std::string& value) {
#if defined(_WIN32)
  _putenv_s(name, value.c_str());
#else
  setenv(name, value.c_str(), 1);
#endif
}

#if defined(_WIN32)
// `_spawnvp` joins its argument vector without quoting, so an argument with a
// space reaches the child as two arguments. Quote the way the C runtime parses.
std::string quoteWindowsArgument(const std::string& argument) {
  if (argument.empty()) {
    return "\"\"";
  }
  if (argument.find_first_of(" \t\n\v\"") == std::string::npos) {
    return argument;
  }
  std::string result = "\"";
  for (size_t index = 0; index < argument.size(); ++index) {
    size_t backslashes = 0;
    while (index < argument.size() && argument[index] == '\\') {
      ++backslashes;
      ++index;
    }
    if (index == argument.size()) {
      result.append(backslashes * 2, '\\');
      break;
    }
    if (argument[index] == '"') {
      result.append(backslashes * 2 + 1, '\\');
      result += '"';
    } else {
      result.append(backslashes, '\\');
      result += argument[index];
    }
  }
  result += '"';
  return result;
}
#endif

}  // namespace

int main(int argc, char** argv) {
  fs::path executable = executablePath();
  if (executable.empty()) {
    executable = absoluteFromArgv0(argv[0]);
  }
  const fs::path sourceRoot = findSourceRoot(executable);
  if (sourceRoot.empty()) {
    std::cerr << "oskelp: cannot find the Oskel implementation; "
                 "set OSKELP_SOURCE_DIR to tools/oskelp/src\n";
    return 1;
  }

  const fs::path directory = executable.parent_path();
  const std::string engine = findEngine(directory, "OSKEL", "oskel");
  const std::string compiler = findEngine(directory, "OSKELC", "oskelc");

  setEnvironment("OSKEL_MODULE_ROOT", sourceRoot.string());
  setEnvironment("OSKEL", engine);
  setEnvironment("OSKELC", compiler);

  std::vector<std::string> arguments;
  arguments.reserve(static_cast<size_t>(argc) + 2);
  arguments.push_back(engine);
  arguments.push_back("--no-jit");
  arguments.push_back((sourceRoot / "oskelp" / "main.oskl").string());
  for (int index = 1; index < argc; ++index) {
    arguments.emplace_back(argv[index]);
  }

  std::vector<char*> raw;
  raw.reserve(arguments.size() + 1);
  for (std::string& argument : arguments) {
    raw.push_back(argument.data());
  }
  raw.push_back(nullptr);

#if defined(_WIN32)
  std::string commandLine;
  for (size_t index = 0; index < arguments.size(); ++index) {
    if (index != 0) {
      commandLine += ' ';
    }
    commandLine += quoteWindowsArgument(arguments[index]);
  }
  std::vector<char> mutableCommand(commandLine.begin(), commandLine.end());
  mutableCommand.push_back('\0');

  STARTUPINFOA startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  if (!CreateProcessA(nullptr, mutableCommand.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr,
                      &startup, &process)) {
    std::cerr << "oskelp: cannot run '" << engine << "': Windows error " << GetLastError() << "\n";
    return 127;
  }
  WaitForSingleObject(process.hProcess, INFINITE);
  DWORD code = 127;
  GetExitCodeProcess(process.hProcess, &code);
  CloseHandle(process.hProcess);
  CloseHandle(process.hThread);
  return static_cast<int>(code);
#else
  execvp(engine.c_str(), raw.data());
  std::cerr << "oskelp: cannot run '" << engine << "': " << std::strerror(errno) << "\n";
  return 127;
#endif
}
