#include "platform_posix.h"

#include "ui_runtime.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <iostream>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <malloc.h>
#include <sys/stat.h>
#include <windows.h>
#include <tlhelp32.h>
#else
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

namespace fs = std::filesystem;

bool isFileFd(int fd) { return fd > Platform::kStderr; }

#ifdef _WIN32
// The NT layer's own CRT table (`ntdll.dll`) is not the program's C runtime: it
// is a private copy whose `sprintf` has no floating-point conversions. Module
// names are compared case-insensitively because the loader keeps the spelling
// the image was built with.
bool isPrivateNtLayer(const char* moduleName) {
  constexpr const char* kName = "ntdll.dll";
  if (moduleName == nullptr) return false;
  for (std::size_t i = 0;; ++i) {
    const char a = moduleName[i];
    const char b = kName[i];
    const char lowerA = (a >= 'A' && a <= 'Z') ? static_cast<char>(a - 'A' + 'a') : a;
    if (lowerA != b) return false;
    if (b == '\0') return true;
  }
}
#endif

int seekWhence(Platform::SeekOrigin origin) {
  switch (origin) {
    case Platform::SeekOrigin::Start:
      return SEEK_SET;
    case Platform::SeekOrigin::Current:
      return SEEK_CUR;
    case Platform::SeekOrigin::End:
      return SEEK_END;
  }
  return SEEK_SET;
}

}  // namespace

void PlatformPosix::write(int fd, const char* data, std::size_t length) {
  if (length == 0) return;
  if (fd == kStdout) {
    std::cout.write(data, static_cast<std::streamsize>(length));
    return;
  }
  if (fd == kStderr) {
    std::cerr.write(data, static_cast<std::streamsize>(length));
    return;
  }
  if (!isFileFd(fd)) return;

  std::size_t written = 0;
  while (written < length) {
#ifdef _WIN32
    int n = ::_write(fd, data + written, static_cast<unsigned int>(length - written));
#else
    ssize_t n = ::write(fd, data + written, length - written);
#endif
    if (n <= 0) break;
    written += static_cast<std::size_t>(n);
  }
}

void PlatformPosix::writeErr(const char* data, std::size_t length) {
  if (length == 0) return;
  std::cerr.write(data, static_cast<std::streamsize>(length));
}

void PlatformPosix::flush(int fd) {
  if (fd == kStdout) {
    std::cout.flush();
  } else if (fd == kStderr) {
    std::cerr.flush();
  }
  // File descriptors are written unbuffered, so there is nothing to flush.
}

std::size_t PlatformPosix::read(int fd, char* buffer, std::size_t length) {
  if (length == 0) return 0;
  if (fd == kStdin) {
    std::cin.read(buffer, static_cast<std::streamsize>(length));
    return static_cast<std::size_t>(std::cin.gcount());
  }
  if (!isFileFd(fd)) return 0;

#ifdef _WIN32
  int n = ::_read(fd, buffer, static_cast<unsigned int>(length));
#else
  ssize_t n = ::read(fd, buffer, length);
#endif
  return n > 0 ? static_cast<std::size_t>(n) : 0;
}

int PlatformPosix::open(const char* path, OpenMode mode, unsigned permission) {
#ifdef _WIN32
  int flags = _O_RDONLY | _O_BINARY;
  if (mode == OpenMode::Write) flags = _O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY;
  if (mode == OpenMode::Append) flags = _O_WRONLY | _O_CREAT | _O_APPEND | _O_BINARY;
  // `_open` takes an ANSI path; `_wopen` keeps a UTF-8 path intact. The UCRT
  // has no POSIX mode; `_S_IWRITE` is the part a caller can observe.
  const std::wstring wide = fs::u8path(path).wstring();
  const int access = _S_IREAD | ((permission & 0200u) != 0 ? _S_IWRITE : 0);
  return ::_wopen(wide.c_str(), flags, access);
#else
  int flags = O_RDONLY;
  if (mode == OpenMode::Write) flags = O_WRONLY | O_CREAT | O_TRUNC;
  if (mode == OpenMode::Append) flags = O_WRONLY | O_CREAT | O_APPEND;
  return ::open(path, flags, static_cast<mode_t>(permission));
#endif
}

void PlatformPosix::close(int fd) {
  // Standard descriptors belong to the host; closing them would break the
  // process for every later write.
  if (!isFileFd(fd)) return;
#ifdef _WIN32
  ::_close(fd);
#else
  ::close(fd);
#endif
}

bool PlatformPosix::seek(int fd, std::int64_t offset, SeekOrigin origin) {
  if (!isFileFd(fd)) return false;
#ifdef _WIN32
  return ::_lseeki64(fd, offset, seekWhence(origin)) >= 0;
#else
  return ::lseek(fd, static_cast<off_t>(offset), seekWhence(origin)) >= 0;
#endif
}

std::int64_t PlatformPosix::tell(int fd) {
  if (!isFileFd(fd)) return -1;
#ifdef _WIN32
  return static_cast<std::int64_t>(::_lseeki64(fd, 0, SEEK_CUR));
#else
  return static_cast<std::int64_t>(::lseek(fd, 0, SEEK_CUR));
#endif
}

bool PlatformPosix::remove(const char* path) {
  std::error_code error;
  const bool removed = fs::remove(fs::u8path(path), error);
  return removed && !error;
}

bool PlatformPosix::rename(const char* from, const char* to) {
  std::error_code error;
  fs::rename(fs::u8path(from), fs::u8path(to), error);
  return !error;
}

bool PlatformPosix::makeDirectory(const char* path) {
  std::error_code error;
  fs::create_directory(fs::u8path(path), error);
  return !error;
}

bool PlatformPosix::removeDirectory(const char* path) {
  // `std::filesystem::remove` also deletes a file, so it would make `fsRmdir`
  // succeed on a regular file. `rmdir` keeps the "directory only" contract.
#ifdef _WIN32
  return ::_wrmdir(fs::u8path(path).c_str()) == 0;
#else
  return ::rmdir(path) == 0;
#endif
}

bool PlatformPosix::fileStat(const char* path, Platform::FileInfo& out) {
#ifdef _WIN32
  // `_stat64` takes an ANSI path; `_wstat64` keeps a UTF-8 path intact.
  struct _stat64 info;
  if (::_wstat64(fs::u8path(path).c_str(), &info) != 0) return false;
  out.size = static_cast<std::uint64_t>(info.st_size);
  out.modified = static_cast<std::int64_t>(info.st_mtime);
  out.isDirectory = (info.st_mode & _S_IFDIR) != 0;
  out.isFile = (info.st_mode & _S_IFREG) != 0;
#else
  struct stat info;
  if (::stat(path, &info) != 0) return false;
  out.size = static_cast<std::uint64_t>(info.st_size);
  out.modified = static_cast<std::int64_t>(info.st_mtime);
  out.isDirectory = S_ISDIR(info.st_mode);
  out.isFile = S_ISREG(info.st_mode);
#endif
  return true;
}

bool PlatformPosix::listDirectory(const char* path, Platform::DirectoryVisitor visit,
                                  void* user) {
  std::error_code error;
  fs::directory_iterator entry(fs::u8path(path), error);
  if (error) return false;
  const fs::directory_iterator end;
  for (; entry != end; entry.increment(error)) {
    if (error) return false;
    std::error_code typeError;
    const bool isDirectory = entry->is_directory(typeError);
    const std::string name = entry->path().filename().u8string();
    visit(user, name.c_str(), isDirectory);
  }
  return true;
}

bool PlatformPosix::currentDirectory(char* buffer, std::size_t size) {
  std::error_code error;
  const fs::path path = fs::current_path(error);
  if (error) return false;
  const std::string text = path.u8string();
  if (text.size() + 1 > size) return false;
  std::memcpy(buffer, text.c_str(), text.size() + 1);
  return true;
}

bool PlatformPosix::changeDirectory(const char* path) {
  std::error_code error;
  fs::current_path(fs::u8path(path), error);
  return !error;
}

void PlatformPosix::exit(int code) { std::exit(code); }

void* PlatformPosix::alloc(std::size_t size, std::size_t alignment) {
  if (size == 0) size = 1;
  // Round up to a power of two no smaller than a pointer, which is what
  // posix_memalign requires and what _aligned_malloc expects in practice.
  std::size_t a = sizeof(void*);
  while (a < alignment) a <<= 1;
#ifdef _WIN32
  return _aligned_malloc(size, a);
#else
  void* pointer = nullptr;
  if (posix_memalign(&pointer, a, size) != 0) return nullptr;
  return pointer;
#endif
}

void PlatformPosix::dealloc(void* pointer) {
#ifdef _WIN32
  _aligned_free(pointer);
#else
  std::free(pointer);
#endif
}

void* PlatformPosix::lookupSymbol(const char* name) {
  // `RTLD_DEFAULT` searches the global symbol scope: the executable and every
  // shared object already loaded, which is where libc, libm and the host
  // program's own C symbols live. That is exactly the set an `extern "C"`
  // declaration can name, and it needs no `-rdynamic` on the host.
  auto lookupLoaded = [](const char* symbol) -> void* {
#ifdef _WIN32
    // Windows resolves through a module handle; `GetProcAddress` needs one, so
    // the search walks the modules a declared symbol can plausibly live in:
    //   - the process image (`GetModuleHandleA(nullptr)`), for a symbol the host
    //     itself exports,
    //   - kernel32.dll, the Win32 base API (`GetTickCount`, `Sleep`,
    //     `GetCurrentProcessId`, ...), which has no CRT equivalent,
    //   - the C runtime, which carries the libc-style names (`strlen`, `abs`,
    //     `sqrt`, ...) the POSIX path finds through `dlsym(RTLD_DEFAULT)`.
    // Each module is tried in turn; the first hit wins. A symbol in none of them
    // returns nullptr, which the caller turns into a clear "not found" error.
    HMODULE module = GetModuleHandleA(nullptr);
    if (module != nullptr) {
      if (FARPROC found = GetProcAddress(module, symbol)) {
        return reinterpret_cast<void*>(found);
      }
    }
    HMODULE kernel32 = GetModuleHandleA("kernel32.dll");
    if (kernel32 != nullptr) {
      if (FARPROC found = GetProcAddress(kernel32, symbol)) {
        return reinterpret_cast<void*>(found);
      }
    }
    // Both C runtimes are tried, in that order: a UCRT program has `ucrtbase`
    // loaded and may still link a library built against `msvcrt`, and neither
    // is a substitute for the other when it does not export the name.
    for (const char* crt : {"ucrtbase.dll", "msvcrt.dll"}) {
      HMODULE runtime = GetModuleHandleA(crt);
      if (runtime != nullptr) {
        if (FARPROC found = GetProcAddress(runtime, symbol)) {
          return reinterpret_cast<void*>(found);
        }
      }
    }
    // Winsock is not loaded until a program asks for it, and the first name
    // `std.internal.net` resolves is `WSAStartup` -- before any socket call
    // could load the DLL. Load it here so the module walk below can find it.
    HMODULE winsock = GetModuleHandleA("ws2_32.dll");
    if (winsock == nullptr) winsock = LoadLibraryA("ws2_32.dll");
    if (winsock != nullptr) {
      if (FARPROC found = GetProcAddress(winsock, symbol)) {
        return reinterpret_cast<void*>(found);
      }
    }
    // libpq is the same shape: the PostgreSQL driver is optional and the
    // engine does not import the library, so every copy of `oskel.exe` would
    // otherwise need `libpq.dll` at startup -- including the tests that run a
    // copied image with no compiler. Load it when a `PQ*` name is asked for;
    // the DLL lives on PATH (`bin` of the PostgreSQL install) in CI.
    static HMODULE libpq = [] {
      HMODULE module = GetModuleHandleA("libpq.dll");
      return module != nullptr ? module : LoadLibraryA("libpq.dll");
    }();
    if (libpq != nullptr) {
      if (FARPROC found = GetProcAddress(libpq, symbol)) {
        return reinterpret_cast<void*>(found);
      }
    }
    // A third-party library the host loaded (`SDL3.dll`, a plugin, ...) is not
    // one of the modules above. Walk every module the process has loaded; the
    // snapshot is kernel32's own, so no extra library is needed. The fast paths
    // above stay first because they cover the common case without the walk.
    //
    // `ntdll.dll` is skipped: it carries the NT layer's *private* copy of the C
    // library, whose formatting is not the program's (`sprintf` there supports
    // no floating point and prints the conversion letter instead), and ntdll is
    // the first module in the walk, so it shadowed the CRT for every name it
    // happens to export -- `dlsym(self, "sprintf")` bound it and
    // `"%s-%d-%.1f"` produced `"id-7-f"`. Wine exposes the same table, which is
    // how the bug was reproduced without a Windows host.
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snapshot != INVALID_HANDLE_VALUE) {
      MODULEENTRY32 entry;
      entry.dwSize = sizeof(entry);
      if (Module32First(snapshot, &entry)) {
        do {
          if (isPrivateNtLayer(entry.szModule)) continue;
          if (FARPROC found = GetProcAddress(entry.hModule, symbol)) {
            CloseHandle(snapshot);
            return reinterpret_cast<void*>(found);
          }
        } while (Module32Next(snapshot, &entry));
      }
      CloseHandle(snapshot);
    }
    return nullptr;
#else
    return dlsym(RTLD_DEFAULT, symbol);
#endif
  };

  if (void* address = lookupLoaded(name)) return address;

  // The standard UI backend is an optional bundle, not a startup dependency:
  // load it only when the program actually asks for one of its symbols.
  if (!oskel::ui::isUiSymbol(name)) return nullptr;
  if (!oskel::ui::preloadLibraries()) return nullptr;
  return lookupLoaded(name);
}

Platform& platformPosix() {
  static PlatformPosix instance;
  return instance;
}

// `dlopen`/`dlsym` behind the `dlopen()`/`dlsym()` builtins (BACKLOG §20 item
// 10). A null path opens the running process, whose symbols are the same set an
// `extern "C"` declaration resolves against; on Windows that is the module
// handle `lookupSymbol` already walks, so a process handle goes through it and a
// real library handle through `GetProcAddress`.
void* PlatformPosix::openLibrary(const char* path) {
#ifdef _WIN32
  if (path == nullptr) return reinterpret_cast<void*>(::GetModuleHandleA(nullptr));
  return reinterpret_cast<void*>(::LoadLibraryA(path));
#else
  // A stale error from an earlier call would be reported against this one.
  ::dlerror();
  return ::dlopen(path, RTLD_NOW | RTLD_GLOBAL);
#endif
}

void* PlatformPosix::lookupInLibrary(void* handle, const char* name) {
  if (handle == nullptr) return nullptr;
#ifdef _WIN32
  if (handle == reinterpret_cast<void*>(::GetModuleHandleA(nullptr))) {
    // "The process" is the multi-module search `lookupSymbol` performs
    // (kernel32, the CRT, every loaded module), which is what a program that
    // opened no library expects to reach.
    void* found = lookupSymbol(name);
    // A failed search leaves whatever the last API call set -- the module walk
    // ends on ERROR_NO_MORE_FILES -- which `libraryError` would then report as
    // the reason the symbol is missing.
    if (found == nullptr) ::SetLastError(ERROR_PROC_NOT_FOUND);
    return found;
  }
  FARPROC found = ::GetProcAddress(static_cast<HMODULE>(handle), name);
  if (found == nullptr) ::SetLastError(ERROR_PROC_NOT_FOUND);
  return reinterpret_cast<void*>(found);
#else
  ::dlerror();
  return ::dlsym(handle, name);
#endif
}

// The message behind the last failed `openLibrary`/`lookupInLibrary`. The
// buffer is the platform's, valid until the next call, which is all the caller
// needs: it formats the runtime error immediately.
const char* PlatformPosix::libraryError() {
#ifdef _WIN32
  static std::string message;
  const DWORD code = ::GetLastError();
  char* buffer = nullptr;
  const DWORD length = ::FormatMessageA(
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
      nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), reinterpret_cast<char*>(&buffer), 0,
      nullptr);
  message.assign(length != 0 && buffer != nullptr ? std::string(buffer, length) : std::string());
  if (buffer != nullptr) ::LocalFree(buffer);
  while (!message.empty() && (message.back() == '\n' || message.back() == '\r')) message.pop_back();
  if (message.empty()) message = "Windows error " + std::to_string(code);
  return message.c_str();
#else
  const char* error = ::dlerror();
  return error != nullptr ? error : "unknown dynamic loader error";
#endif
}

// Total physical memory of the machine, in bytes, or 0 when it cannot be
// determined. Windows reports it directly; on POSIX it is the number of
// physical pages times the page size. Both are process-independent machine
// properties, which is what `memSize()` means.
std::uint64_t PlatformPosix::physicalMemory() const {
#ifdef _WIN32
  MEMORYSTATUSEX status;
  status.dwLength = sizeof status;
  if (GlobalMemoryStatusEx(&status)) {
    return static_cast<std::uint64_t>(status.ullTotalPhys);
  }
  return 0;
#else
  long pages = ::sysconf(_SC_PHYS_PAGES);
  long pageSize = ::sysconf(_SC_PAGE_SIZE);
  if (pages <= 0 || pageSize <= 0) return 0;
  return static_cast<std::uint64_t>(pages) * static_cast<std::uint64_t>(pageSize);
#endif
}

// Blocks until one of `fds` is readable or `timeoutMs` elapses. POSIX uses
// `poll`; Windows has no poll, so it maps each descriptor to its CRT handle and
// waits on the set with `WaitForMultipleObjects`, which caps the set at
// MAXIMUM_WAIT_OBJECTS. A regular file is always ready in both worlds, so the
// interesting descriptors are the ones a pipe, a socket or a terminal backs.
int PlatformPosix::waitReadable(const std::int64_t* fds, std::size_t count, int timeoutMs,
                                std::int64_t* ready) {
  if (count == 0) {
    if (timeoutMs > 0) {
#ifdef _WIN32
      ::Sleep(static_cast<DWORD>(timeoutMs));
#else
      struct timespec pause;
      pause.tv_sec = timeoutMs / 1000;
      pause.tv_nsec = static_cast<long>(timeoutMs % 1000) * 1000000L;
      ::nanosleep(&pause, nullptr);
#endif
    }
    return 0;
  }

#ifdef _WIN32
  // `std.internal.net` hands the wait hook a Winsock `SOCKET`, which is not a
  // CRT descriptor: `_get_osfhandle` refuses it. Try `WSAPoll` first; a CRT
  // descriptor set answers `WSAENOTSOCK` and falls through to the file path.
  using WsaPollFn = int (*)(WSAPOLLFD*, ULONG, INT);
  static WsaPollFn wsaPoll = [] {
    HMODULE ws2 = ::LoadLibraryA("ws2_32.dll");
    return ws2 != nullptr ? reinterpret_cast<WsaPollFn>(::GetProcAddress(ws2, "WSAPoll")) : nullptr;
  }();
  if (wsaPoll != nullptr) {
    std::vector<WSAPOLLFD> set(count);
    for (std::size_t i = 0; i < count; ++i) {
      set[i].fd = static_cast<SOCKET>(fds[i]);
      set[i].events = POLLRDNORM;
      set[i].revents = 0;
    }
    const int result = wsaPoll(set.data(), static_cast<ULONG>(count), timeoutMs);
    if (result > 0) {
      int readyCount = 0;
      for (std::size_t i = 0; i < count; ++i) {
        // A closed peer reports POLLHUP/POLLERR; the read observes end of
        // input, so both count as readable, exactly like the POSIX branch.
        if (set[i].revents != 0) ready[readyCount++] = fds[i];
      }
      return readyCount;
    }
    if (result == 0) return 0;
  }
  // A disk handle is always readable and `WaitForMultipleObjects` refuses one,
  // so the regular files are answered here and only the waitable handles (a
  // pipe, a console, an event) reach the wait.
  HANDLE handles[MAXIMUM_WAIT_OBJECTS];
  std::int64_t handleFds[MAXIMUM_WAIT_OBJECTS];
  std::size_t waiting = 0;
  int readyCount = 0;
  for (std::size_t i = 0; i < count; ++i) {
    const intptr_t raw = ::_get_osfhandle(static_cast<int>(fds[i]));
    if (raw == -1) return -1;
    HANDLE handle = reinterpret_cast<HANDLE>(raw);
    if (::GetFileType(handle) == FILE_TYPE_DISK) {
      ready[readyCount++] = fds[i];
      continue;
    }
    if (waiting >= MAXIMUM_WAIT_OBJECTS) return -1;
    handles[waiting] = handle;
    handleFds[waiting] = fds[i];
    ++waiting;
  }
  if (waiting == 0) return readyCount;
  const DWORD wait = timeoutMs < 0 ? INFINITE : static_cast<DWORD>(timeoutMs);
  const DWORD result = ::WaitForMultipleObjects(static_cast<DWORD>(waiting), handles, FALSE, wait);
  if (result < WAIT_OBJECT_0 || result >= WAIT_OBJECT_0 + waiting) return readyCount;
  ready[readyCount++] = handleFds[result - WAIT_OBJECT_0];
  return readyCount;
#else
  std::vector<struct pollfd> set(count);
  for (std::size_t i = 0; i < count; ++i) {
    set[i].fd = static_cast<int>(fds[i]);
    set[i].events = POLLIN;
    set[i].revents = 0;
  }
  if (::poll(set.data(), static_cast<nfds_t>(count), timeoutMs) <= 0) return 0;
  int readyCount = 0;
  for (std::size_t i = 0; i < count; ++i) {
    // POLLHUP/POLLERR report a closed peer, which a read observes as end of
    // input rather than as an error, so both count as "readable".
    if (set[i].revents & (POLLIN | POLLHUP | POLLERR)) ready[readyCount++] = fds[i];
  }
  return readyCount;
#endif
}
