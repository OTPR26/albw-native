/* A game-layout variadic definition: the ARM32 va_list is not AArch64's (layout_bridge must refuse). */
#include <stdarg.h>
int sum(int n, ...) {
    va_list ap;
    va_start(ap, n);
    int s = 0;
    while (n--) s += va_arg(ap, int);
    va_end(ap);
    return s;
}
