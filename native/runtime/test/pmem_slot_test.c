/* ARM64 layout: every fixed thread-stack slot must be usable by bionic's pthread_attr_setstack,
 * which rejects a base or size that is not a multiple of the page size (16 KiB on Android 15+
 * devices booted in 16 KiB mode, e.g. Pixel 8 Pro with the developer option).
 *
 *   clang -m64 -std=gnu11 -O1 -Wall -Wextra -Werror native/runtime/test/pmem_slot_test.c -o pmem_slot_test
 */
#define ALBW_ARM64_LAYOUT 1
#include "../pmem.c"
#include <stdarg.h>

void *albw_low_map(size_t size, int prot, int extra_flags) {
    void *p = mmap(NULL, size, prot, MAP_PRIVATE | MAP_ANONYMOUS | extra_flags, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}
void runtime_fatal(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(2);
}

#define ANDROID_MAX_PAGE 0x4000u

int main(void) {
    int fails = 0, n = pmem_stack_slots();
    for (int s = 0; s < n; s++) {
        void *lo = NULL, *data = NULL;
        uint8_t *top = pmem_stack_slot(s, &lo, &data);
        if (!top) { fprintf(stderr, "slot %d: no stack\n", s); fails++; continue; }
        size_t size = (size_t)(top - (uint8_t *)lo);
        if ((uintptr_t)lo % ANDROID_MAX_PAGE || size % ANDROID_MAX_PAGE) {
            fprintf(stderr, "slot %d: stack %p + %#zx is not 16 KiB aligned\n", s, lo, size);
            fails++;
        }
        if ((uint8_t *)lo - (uint8_t *)data < 0x1000) {
            fprintf(stderr, "slot %d: per-thread data shrank below 4 KiB\n", s);
            fails++;
        }
    }
    printf("pmem_slot: %d slots, %d failed\n", n, fails);
    return fails != 0;
}
