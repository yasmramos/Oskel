// Peak-RSS launcher for the benchmark runner.
//
// `wait4` reports the peak resident set of the child it reaped, but only of the
// address space that child ever had. A `fork` -- what `posix_spawn` falls back
// to on Linux -- copies the parent's page tables first, so the copied pages are
// already resident when the child starts and every measurement floors at the
// runner's own size (~10 MiB). That floor hides the difference the `memory` row
// exists to show: a 200 000-string program that costs 9 MiB in C reported 16
// because the Python runner was in the count.
//
// `vfork` shares the parent's address space until the `exec`, and the kernel
// gives the program a fresh `mm` with a fresh high-water mark, so the number is
// the program's own peak. POSIX only, which is why the runner keeps `n/a` on
// Windows.
//
// Usage: maxrss <result-file> <program> [args...]
// The exit status is the program's; the peak goes to <result-file> in KiB
// (bytes on macOS, which is what `wait4` reports there).

#include <stdio.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

int main(int argc, char** argv) {
  if (argc < 3) return 2;
  pid_t pid = vfork();
  if (pid == 0) {
    execv(argv[2], &argv[2]);
    _exit(127);
  }
  int status = 0;
  struct rusage usage;
  if (wait4(pid, &status, 0, &usage) < 0) return 2;
  FILE* out = fopen(argv[1], "w");
  if (out != NULL) {
    fprintf(out, "%ld\n", (long)usage.ru_maxrss);
    fclose(out);
  }
  if (WIFEXITED(status)) return WEXITSTATUS(status);
  if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
  return 1;
}
