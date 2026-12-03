/* Calls the library `tests/export_fn_library.oskl` builds (PHASE 10.5).
 *
 * The object exports one C entry point per `export fn` and `oskel_module_init`;
 * it defines no `main`, so this file provides it. `int` is a C `int` and
 * `double`/`bool`/`cstring`/`ptr` are their C spellings, which is the surface
 * the compiler enforces. Every result is checked, not only printed: a wrapper
 * that boxed the wrong register would still print a plausible line. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>

int add(int a, int b);
double scale(double value, double factor);
_Bool isPositive(int n);
void noop(void);
const char *ident(const char *s);
int addr(void *p);
int bump(void);
void oskel_module_init(void);

static int failures = 0;

static void check(int condition, const char *label) {
    if (!condition) {
        printf("FAIL %s\n", label);
        ++failures;
    }
}

int main(void) {
    /* Calling the initializer first is optional -- every entry point runs it on
     * the first call -- but it is how a caller reports a module-level failure
     * before the first real call. It is idempotent: the second call below must
     * not reset the module's state. */
    oskel_module_init();

    check(add(2, 3) == 5, "add(2, 3)");
    check(add(-4, 9) == 5, "add(-4, 9)");
    check(scale(1.5, 4.0) == 6.0, "scale(1.5, 4.0)");
    check(isPositive(3) == 1, "isPositive(3)");
    check(isPositive(-1) == 0, "isPositive(-1)");
    noop();
    check(bump() == 1, "bump() #1");
    check(bump() == 2, "bump() #2");
    check(bump() == 3, "bump() #3");
    check(strcmp(ident("hola"), "hola") == 0, "ident(\"hola\")");
    check(addr((void *)(uintptr_t)0x1234) == 0x1234, "addr(0x1234)");

    /* The state block, not a per-call frame: a second init is a no-op. */
    oskel_module_init();
    check(bump() == 4, "bump() after a second init");

    if (failures != 0) {
        printf("%d export_fn library check(s) failed\n", failures);
        return 1;
    }
    printf("export_fn library ok\n");
    return 0;
}
