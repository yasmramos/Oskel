/* Calls the library `tests/export_fn_library.oskl` builds, using only the header
 * `oskel build --emit-header` generated (PHASE 10.5).
 *
 * Every prototype below comes from that header, so a type the generator mapped
 * wrongly -- `cstring` as `char*` without the `const`, a `bool` as an `int`, a
 * `void*` as an `int` -- fails to compile or to link here instead of being
 * restated by hand in this file. The include is by bare name: the driver passes
 * the directory with `-I`. */
#include <stdio.h>
#include <string.h>

#include "export_fn_header.h"

static int failures = 0;

static void check(int condition, const char* label) {
  if (!condition) {
    printf("FAIL %s\n", label);
    ++failures;
  }
}

int main(void) {
  oskel_module_init();

  check(add(2, 3) == 5, "add(2, 3)");
  check(add(-4, 9) == 5, "add(-4, 9)");
  check(scale(1.5, 4.0) == 6.0, "scale(1.5, 4.0)");
  check(isPositive(3) == 1, "isPositive(3)");
  check(isPositive(-1) == 0, "isPositive(-1)");
  check(strcmp(ident("oskel"), "oskel") == 0, "ident(\"oskel\")");
  noop();
  const int first = bump();
  check(bump() == first + 1, "bump()");

  if (failures == 0) printf("export_fn header ok\n");
  return failures == 0 ? 0 : 1;
}
