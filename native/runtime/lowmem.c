/* Low memory for the x86-64 low-4GB mode (native/64BIT.md).
 *
 * The decompiled game keeps addresses in 32-bit words (game objects, its data, Ghidra-derived C
 * with int-typed pointers). On x86-64 every address the game can see must therefore fit in 31
 * bits (below 2 GiB, so signed and unsigned int casts both give it back): the binary is linked
 * non-PIE at 0x400000, and all memory handed to the game (heaps, VRAM, thread stacks, the main
 * stack, the SDK TLS block) comes from here (MAP_32BIT: the first 2 GiB).
 * On i386 these are plain allocations: the 32-bit build's behaviour is unchanged. */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>
#include "runtime.h"

#if defined(__x86_64__)
#define LOW_FLAGS MAP_32BIT
#else
#define LOW_FLAGS 0
#endif

void *albw_low_map(size_t size, int prot, int extra_flags) {
#if defined(ALBW_ARM64_LAYOUT)
    /* AArch64 has no MAP_32BIT. Try non-destructive low-address mappings and
     * reject the kernel's high-address fallback before game pointers can truncate. */
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lock);
    void *p = MAP_FAILED;
    size = (size + 0xffffu) & ~(size_t)0xffffu;
    for (uintptr_t at = 0x10000000u; size && at + size <= 0x80000000u; at += 0x1000000u) {
        void *candidate = mmap((void *)at, size, prot,
                              MAP_PRIVATE | MAP_ANONYMOUS | extra_flags, -1, 0);
        if (candidate == MAP_FAILED) continue;
        if (candidate == (void *)at) { p = candidate; break; }
        munmap(candidate, size);
    }
    pthread_mutex_unlock(&lock);
#else
    void *p = mmap(NULL, size, prot, MAP_PRIVATE | MAP_ANONYMOUS | LOW_FLAGS | extra_flags, -1, 0);
#endif
    if (p == MAP_FAILED) return NULL;
    albw_check_low(p, "albw_low_map");
    return p;
}

void albw_check_low(const void *p, const char *what) {
#if defined(__x86_64__) || defined(ALBW_ARM64_LAYOUT)
    if ((uintptr_t)p >= 0x80000000u)
        runtime_fatal("%s: address %p is not below 2 GiB (low-4GB mode, native/64BIT.md)", what, p);
#else
    (void)p; (void)what;
#endif
}

/* A thread whose stack (and, with glibc, its static TLS and thread descriptor, which live in a
 * user-provided stack) is low memory. On i386: an ordinary thread with `stack_size`. */
int albw_thread_create_low(pthread_t *out, const pthread_attr_t *attr_in, void *(*fn)(void *), void *arg,
                           size_t stack_size) {
#if defined(__x86_64__) || defined(ALBW_ARM64_LAYOUT)
    pthread_attr_t attr;
    if (attr_in) attr = *attr_in; else pthread_attr_init(&attr);
    size_t guard = 0x10000;
    uint8_t *m = albw_low_map(stack_size + guard, PROT_READ | PROT_WRITE, MAP_NORESERVE);
    if (!m) return ENOMEM;
    mprotect(m, guard, PROT_NONE);  /* stack overflow guard below the stack */
    int r = pthread_attr_setstack(&attr, m + guard, stack_size);   /* EINVAL: not page-aligned */
    if (!r) r = pthread_create(out, &attr, fn, arg);
    if (!attr_in) pthread_attr_destroy(&attr);
    if (r) munmap(m, stack_size + guard);
    return r;  /* the stack of a detached thread stays mapped after it exits (few threads) */
#else
    pthread_attr_t attr;
    if (attr_in) attr = *attr_in; else pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, stack_size);
    int r = pthread_create(out, &attr, fn, arg);
    if (!attr_in) pthread_attr_destroy(&attr);
    return r;
#endif
}

/* Run fn(arg) on the calling thread on the fixed main-thread stack (pmem.c slot 0: at the same
 * address in every run, for persistent save states; low memory, as x86-64 also needs). Same thread:
 * SDL / Qt keep their main-thread state. */
#ifdef __ANDROID__
/* bionic has no getcontext / makecontext / swapcontext: a thread on the fixed stack instead, joined
 * here. SDL already runs SDL_main on a thread of its own on Android, so no main-thread state is lost. */
struct LowRun { int (*fn)(void *); void *arg; int result; };
static void *low_thread(void *p) { struct LowRun *r = p; r->result = r->fn(r->arg); return NULL; }
int albw_run_on_low_stack(int (*fn)(void *), void *arg, size_t stack_size) {
    void *lo = NULL;
    uint8_t *top = pmem_stack_slot(0, &lo, NULL);
    if (!top) runtime_fatal("main stack: no fixed stack slot");
    struct LowRun r = {fn, arg, 0};
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    if (pthread_attr_setstack(&attr, lo, (size_t)(top - (uint8_t *)lo)))   /* bionic: page-aligned only */
        runtime_fatal("main stack: fixed stack slot %p is not page-aligned", lo);
    pthread_t t;
    if (pthread_create(&t, &attr, low_thread, &r)) runtime_fatal("main stack: thread not created");
    pthread_attr_destroy(&attr);
    pthread_join(t, NULL);
    (void)stack_size;
    return r.result;
}
#else
static ucontext_t g_ret_ctx, g_low_ctx;
static int (*g_low_fn)(void *);
static void *g_low_arg;
static int g_low_result;
static void low_trampoline(void) { g_low_result = g_low_fn(g_low_arg); }

int albw_run_on_low_stack(int (*fn)(void *), void *arg, size_t stack_size) {
    void *lo = NULL;
    uint8_t *top = pmem_stack_slot(0, &lo, NULL);
    if (!top) runtime_fatal("main stack: no fixed stack slot");
    stack_size = (size_t)(top - (uint8_t *)lo);
    g_low_fn = fn;
    g_low_arg = arg;
    getcontext(&g_low_ctx);
    g_low_ctx.uc_stack.ss_sp = lo;
    g_low_ctx.uc_stack.ss_size = stack_size;
    g_low_ctx.uc_link = &g_ret_ctx;
    makecontext(&g_low_ctx, low_trampoline, 0);
    swapcontext(&g_ret_ctx, &g_low_ctx);
    return g_low_result;
}
#endif
