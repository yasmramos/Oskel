/* Calls the library `tests/export_fn_library.oskl` builds (PHASE 10.5).
 *
 * The object exports one C entry point per `export fn` and `oskel_module_init`;
 * it defines no `main`, so this file provides it. `int` is a C `int` and
 * `double`/`bool`/`cstring` are their C spellings, which is the surface the
 * compiler enforces. The counter checks the program's state survives between
 * calls. */
#include <stdio.h>

int add(int a, int b);
double scale(double value, double factor);
_Bool isPositive(int n);
void noop(void);
const char *ident(const char *s);
int bump(void);
void oskel_module_init(void);

int main(void) {
    /* Calling the initializer first is optional -- every entry point runs it on
     * the first call -- but it is how a caller reports a module-level failure
     * before the first real call. */
    oskel_module_init();

    printf("add 2 3 = %d\n", add(2, 3));
    printf("add -4 9 = %d\n", add(-4, 9));
    printf("scale 1.5 4 = %.2f\n", scale(1.5, 4.0));
    printf("isPositive 3 -1 = %d %d\n", isPositive(3), isPositive(-1));
    noop();
    printf("bump = %d\n", bump());
    printf("bump = %d\n", bump());
    printf("bump = %d\n", bump());
    printf("ident(hola) = %s\n", ident("hola"));
    printf("export_fn library ok\n");
    return 0;
}
