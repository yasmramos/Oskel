#pragma once

#include <cstddef>
#include <cstdint>

#include "platform.h"

// Freestanding `Platform` for the AOT runtime (PHASE 7c).
//
// This is the second implementation of the `Platform` contract, next to
// `PlatformPosix`. It reaches the kernel directly (Linux x86-64 `syscall`)
// and never calls libc, so the same code can be linked into a generated
// binary that has no runtime to install. The dev engine keeps using
// `PlatformPosix`; nothing here is on the hosted hot path.
//
// Only Linux x86-64 has a backend today. On any other host the class still
// compiles (the dev library must build on Windows and on every CI compiler)
// but every operation throws, so a caller cannot silently get the hosted
// behaviour under a freestanding name.
class PlatformFreestanding final : public Platform {
 public:
  // The allocator's backing region is mapped lazily, `regionSize` bytes at a
  // time. The default is generous for the small programs the AOT backend emits
  // today; the parameter exists so tests can force exhaustion.
  explicit PlatformFreestanding(std::size_t regionSize = 1u << 20) noexcept
      : regionSize_(regionSize) {}

  void write(int fd, const char* data, std::size_t length) override;
  void writeErr(const char* data, std::size_t length) override;
  void flush(int fd) override;
  std::size_t read(int fd, char* buffer, std::size_t length) override;

  int open(const char* path, OpenMode mode, unsigned permission = 0644) override;
  void close(int fd) override;
  bool seek(int fd, std::int64_t offset, SeekOrigin origin) override;
  std::int64_t tell(int fd) override;
  int waitReadable(const std::int64_t* fds, std::size_t count, int timeoutMs,
                   std::int64_t* ready) override;

  bool remove(const char* path) override;
  bool rename(const char* from, const char* to) override;
  bool makeDirectory(const char* path) override;
  bool removeDirectory(const char* path) override;
  bool fileStat(const char* path, FileInfo& out) override;
  bool listDirectory(const char* path, DirectoryVisitor visit, void* user) override;
  bool currentDirectory(char* buffer, std::size_t size) override;
  bool changeDirectory(const char* path) override;

  [[noreturn]] void exit(int code) override;

  // Bump allocation from one `mmap`'d region, mapped on first use. `dealloc`
  // is a no-op: the freestanding runtime is a region, not a heap.
  void* alloc(std::size_t size, std::size_t alignment) override;
  void dealloc(void* pointer) override;

  // The freestanding runtime has no dynamic linker: an `extern "C"` symbol is a
  // link-time relocation the static linker resolves when the AOT binary is
  // built, so there is nothing to look up at run time. Returning nullptr lets
  // the caller report a clear error instead of calling a wrong address.
  void* lookupSymbol(const char* name) override;

  // The freestanding shim has no view of the machine: the real value comes from
  // the boot loader's memory map, which the generated `oskel_mem_size` reads.
  // Returning 0 keeps `memSize()` honest here instead of inventing a number.
  std::uint64_t physicalMemory() const override { return 0; }

 private:
  // Lazily maps the backing region and bumps within it. Only the Linux
  // syscall backend reads them, so another host's compiler sees them unused.
  [[maybe_unused]] std::uint8_t* cursor_ = nullptr;
  [[maybe_unused]] std::uint8_t* end_ = nullptr;
  [[maybe_unused]] std::size_t regionSize_ = 0;
};
