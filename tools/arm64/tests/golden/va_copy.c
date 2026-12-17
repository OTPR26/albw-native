/* va_copy of an ARM32 va_list in game-layout code (layout_bridge must refuse). */
#include <stdarg.h>
extern int vsink(va_list ap);
int again(va_list ap) {
    va_list copy;
    va_copy(copy, ap);
    int r = vsink(copy);
    va_end(copy);
    return r;
}
