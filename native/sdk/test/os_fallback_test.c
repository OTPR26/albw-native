/* Host unit test for os.c's thread start without a fixed stack slot (PR #152 review F2): the thread
 * runs, and in the x86-64 low-4GB and ARM64 builds its stack is low memory (below 2 GiB), because game
 * code there narrows stack addresses to 32 bits; a libc thread stack sits above 4 GiB.
 *
 *   sed -n '/ALBW_OS_FALLBACK_BEGIN/,/ALBW_OS_FALLBACK_END/p' native/sdk/os.c > <dir>/os_fallback_block.inc
 *   clang -std=gnu11 -Wall -Wextra -Werror -Inative/include -I<dir> native/sdk/test/os_fallback_test.c \
 *       native/runtime/lowmem.c -lpthread && ./a.out
 * (tools/run_host_tests.sh runs it on both 32-bit and 64-bit.) */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "../../runtime/runtime.h"
#include "os_fallback_block.inc"

/* what lowmem.c needs besides albw_thread_create_low */
void runtime_fatal(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(2);
}
void *pmem_stack_slot(int slot, void **lo, void **data) { (void)slot; (void)lo; (void)data; return NULL; }

static atomic_uintptr_t g_stack;

static void *probe(void *arg) {
    volatile int local = 1;
    (void)arg;
    atomic_store(&g_stack, (uintptr_t)&local);
    return NULL;
}

int main(void) {
    pthread_t t;
    int err = os_fallback_thread_create(&t, probe, NULL);
    if (err) { fprintf(stderr, "FAIL: os_fallback_thread_create: %d\n", err); return 1; }
    uintptr_t at = 0;
    for (int i = 0; i < 5000 && !(at = atomic_load(&g_stack)); i++)
        nanosleep(&(struct timespec){0, 1000000}, NULL);   /* detached: no join */
    if (!at) { fprintf(stderr, "FAIL: the fallback thread did not run\n"); return 1; }
#if defined(__x86_64__) || defined(ALBW_ARM64_LAYOUT)
    if (at >= 0x80000000u) {
        fprintf(stderr, "FAIL: fallback thread stack at %#llx, not below 2 GiB\n", (unsigned long long)at);
        return 1;
    }
#endif
    printf("os_fallback_test: ok (stack %#llx)\n", (unsigned long long)at);
    return 0;
}
