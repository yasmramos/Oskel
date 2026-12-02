#include <stdint.h>
#include <stddef.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#endif

typedef int (*callback_fn)(int);

#define MAX_CALLBACKS 64
static callback_fn saved[MAX_CALLBACKS];
static int saved_count = 0;

int callback_pool_register(callback_fn fn) {
  if (saved_count >= MAX_CALLBACKS) return -1;
  saved[saved_count++] = fn;
  return saved_count;
}

int callback_pool_count(void) { return saved_count; }

static uintptr_t page_of(callback_fn fn) {
#if defined(_WIN32)
  SYSTEM_INFO info;
  GetSystemInfo(&info);
  const uintptr_t page = info.dwPageSize == 0 ? 4096 : info.dwPageSize;
#else
  long size = sysconf(_SC_PAGESIZE);
  const uintptr_t page = size > 0 ? (uintptr_t)size : 4096;
#endif
  return (uintptr_t)(void*)fn / page;
}

int callback_pool_pages(void) {
  int pages = 0;
  for (int i = 0; i < saved_count; ++i) {
    int seen = 0;
    for (int j = 0; j < i; ++j) {
      if (page_of(saved[j]) == page_of(saved[i])) {
        seen = 1;
        break;
      }
    }
    if (!seen) ++pages;
  }
  return pages;
}

int callback_pool_call(int index, int value) {
  if (index < 0 || index >= saved_count) return -1;
  return saved[index](value);
}
