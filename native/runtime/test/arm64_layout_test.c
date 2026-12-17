/* ARM64 Android fixed layout (runtime/arm64_layout.h, PR #152 D3), on the host:
 *  - every fixed range (game, VRAM, the four pmem areas) is below 2 GiB, 64 KiB aligned, disjoint from
 *    the others and from the regions ART holds in an app process (Pixel 8 Pro, Android 17: D3 failed
 *    there because VRAM and every pmem area were inside ART's heap spaces);
 *  - packaging/android/boot.c's load-time reservation (its ALBW_BOOT_RESERVE block) and pmem_init's
 *    takeover: all areas fixed, or the taken one in fallback and every other one still fixed.
 *
 *   sed -n '/ALBW_BOOT_RESERVE_BEGIN/,/ALBW_BOOT_RESERVE_END/p' packaging/android/boot.c > <dir>/boot_reserve_block.inc
 *   clang -m64 -std=gnu11 -O1 -Wall -Wextra -Werror -I<dir> native/runtime/test/arm64_layout_test.c && ./a.out
 * (tools/run_host_tests.sh runs it.) */
#define ALBW_ARM64_LAYOUT 1
#include "../pmem.c"
#include "../arm64_layout.h"
#include <errno.h>
#include <stdarg.h>
#include <sys/wait.h>
#include <unistd.h>

void *albw_low_map(size_t size, int prot, int extra_flags) {   /* anywhere: what the fallback gets */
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

#ifndef ARM64_LAYOUT_TEST_NO_BOOT
#define LOG(...) (fprintf(stderr, __VA_ARGS__), fputc('\n', stderr))
#include "boot_reserve_block.inc"
#endif

static int g_checks, g_fail;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

typedef struct { uint64_t lo, hi; const char *what; } Range;

/* What ART holds below 2 GiB in an app process (non-largeHeap), at libalbwboot's load, and what the layout
 * must not use. Pixel 8 Pro, Android 17, 4 KiB pages, dalvik.vm.heapsize 512m, heapgrowthlimit 256m: the
 * same in 7 cold starts; the boot image's base from 8 fresh runtimes (0x6f790000..0x70fd4000, 0x63b0000
 * long) widened to ART's +-16 MiB window around 0x70000000. */
static const Range ART[] = {
    {0x00000000u, 0x02000000u, "near-null: a stray small game pointer must fault"},
    {0x02000000u, 0x12000000u, "dalvik-main space (clamped to the growth limit)"},
    {0x22000000u, 0x32000000u, "dalvik-free list large object space (clamped)"},
    {0x42000000u, 0x46160000u, "Pre-zygote LinearAlloc, jit-zygote-cache"},
    {0x46200000u, 0x48200000u, "dalvik-LinearAlloc"},
    {0x4835f000u, 0x4c36b000u, "jit-cache, @base.art"},
    {0x6f000000u, 0x773b0000u, "boot image, .oat, zygote and non-moving space (random base per zygote start)"},
};

static int overlap(Range a, Range b) { return a.lo < b.hi && b.lo < a.hi; }

/* the layout as the built code uses it: pmem.c's areas, runtime.h's VRAM home, boot.c's game range */
static int layout(Range *r) {
    int n = 0;
    static const char *name[PMEM_COUNT] = {"pmem heap", "pmem device", "pmem arena", "pmem stacks"};
    for (int i = 0; i < PMEM_COUNT; i++) r[n++] = (Range){AREA[i].base, AREA[i].base + AREA[i].size, name[i]};
    r[n++] = (Range){ALBW_VRAM_HOME, (uint64_t)ALBW_VRAM_HOME + ALBW_VRAM_SIZE, "VRAM"};
    r[n++] = (Range){ALBW_A64_GAME_BASE, (uint64_t)ALBW_A64_GAME_BASE + ALBW_A64_GAME_SPAN, "game"};
    return n;
}

static void test_table(void) {
    Range r[8];
    int n = layout(r);
    for (int i = 0; i < n; i++) {
        CHECK(r[i].hi <= 0x80000000u);
        CHECK((r[i].lo & 0xffffu) == 0 && (r[i].hi & 0xffffu) == 0);
        for (int j = i + 1; j < n; j++)
            if (overlap(r[i], r[j])) { fprintf(stderr, "  %s overlaps %s\n", r[i].what, r[j].what); CHECK(!"layout ranges overlap"); }
        for (size_t k = 0; k < sizeof ART / sizeof *ART; k++)
            if (overlap(r[i], ART[k])) {
                fprintf(stderr, "  %s %#llx..%#llx overlaps %s %#llx..%#llx\n", r[i].what, (unsigned long long)r[i].lo,
                        (unsigned long long)r[i].hi, ART[k].what, (unsigned long long)ART[k].lo, (unsigned long long)ART[k].hi);
                CHECK(!"a fixed range overlaps an ART region");
            }
    }
    /* one table: pmem.c and runtime.h take theirs from arm64_layout.h */
    CHECK(AREA[PMEM_HEAP].base == ALBW_A64_HEAP_BASE && AREA[PMEM_HEAP].size == ALBW_A64_HEAP_SIZE);
    CHECK(AREA[PMEM_DEVICE].base == ALBW_A64_DEVICE_BASE && AREA[PMEM_DEVICE].size == ALBW_A64_DEVICE_SIZE);
    CHECK(AREA[PMEM_ARENA].base == ALBW_A64_ARENA_BASE && AREA[PMEM_ARENA].size == ALBW_A64_ARENA_SIZE);
    CHECK(AREA[PMEM_STACKS].base == ALBW_A64_STACKS_BASE && AREA[PMEM_STACKS].size == ALBW_A64_STACKS_SIZE);
    CHECK(ALBW_VRAM_HOME == ALBW_A64_VRAM_BASE && ALBW_VRAM_SIZE == ALBW_A64_VRAM_SIZE);
    CHECK(albw_vram_home_for(1) == ALBW_A64_VRAM_BASE);
}

/* each scenario in its own process: pmem's state is per process */
static int in_child(void (*fn)(void)) {
    fflush(NULL);
    pid_t pid = fork();
    if (pid == 0) {
        g_checks = g_fail = 0;
        fn();
        fflush(NULL);
        _exit(g_fail ? 1 : 0);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

static int at_base(int i) { return pmem_area(i, NULL) == (void *)AREA[i].base; }
static __attribute__((unused)) int taken(uintptr_t base) {   /* something holds the first page of base */
    void *p = mmap((void *)base, 0x1000, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED) return errno == EEXIST;
    munmap(p, 0x1000);
    return 0;
}
static void occupy(uintptr_t base) {   /* a stranger's mapping on the first page of base */
    void *p = mmap((void *)base, 0x1000, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != (void *)base) { fprintf(stderr, "cannot occupy %#lx\n", (unsigned long)base); exit(3); }
}

/* nothing in the way: every area at its fixed address */
static void s_free(void) {
    unsetenv("ALBW_PMEM_RESERVED");
    pmem_init();
    for (int i = 0; i < PMEM_COUNT; i++) CHECK(at_base(i));
    CHECK(pmem_fixed());
}

/* a taken area falls back alone: the others still get their fixed addresses (states stay this-run-only) */
static void s_one_taken(void) {
    unsetenv("ALBW_PMEM_RESERVED");
    occupy(AREA[PMEM_HEAP].base);
    pmem_init();
    CHECK(!at_base(PMEM_HEAP) && pmem_area(PMEM_HEAP, NULL) != NULL);
    CHECK(at_base(PMEM_DEVICE));
    CHECK(at_base(PMEM_ARENA));
    CHECK(at_base(PMEM_STACKS));
    CHECK(!pmem_fixed());
}

#ifndef ARM64_LAYOUT_TEST_NO_BOOT
/* boot.c reserves everything when the app loads; pmem_init takes the areas over, usable */
static void s_boot_then_pmem(void) {
    unsetenv("ALBW_PMEM_RESERVED");
    boot_reserve_arm64();
    CHECK(g_game_reserved);
    CHECK(taken(ALBW_A64_GAME_BASE));
    for (int i = 0; i < PMEM_COUNT; i++) CHECK(taken(AREA[i].base));
    const char *v = getenv("ALBW_PMEM_RESERVED");
    CHECK(v && strtoul(v, NULL, 0) == 0xfu);
    pmem_init();
    for (int i = 0; i < PMEM_COUNT; i++) CHECK(at_base(i));
    CHECK(pmem_fixed());
    void *a = pmem_alloc(100);   /* the arena is committed over the reservation */
    CHECK(a && (uintptr_t)a > AREA[PMEM_ARENA].base && (uintptr_t)a < AREA[PMEM_ARENA].base + AREA[PMEM_ARENA].size);
    void *lo = NULL;
    CHECK(pmem_stack_slot(0, &lo, NULL) != NULL);
    memset(lo, 1, 0x1000);
}

/* a stranger already holds the device area at load: the rest reserved and taken over, device in fallback */
static void s_boot_one_taken(void) {
    unsetenv("ALBW_PMEM_RESERVED");
    occupy(AREA[PMEM_DEVICE].base);
    boot_reserve_arm64();
    const char *v = getenv("ALBW_PMEM_RESERVED");
    CHECK(v && strtoul(v, NULL, 0) == (0xfu & ~(1u << PMEM_DEVICE)));
    pmem_init();
    CHECK(at_base(PMEM_HEAP) && at_base(PMEM_ARENA) && at_base(PMEM_STACKS));
    CHECK(!at_base(PMEM_DEVICE));
    CHECK(!pmem_fixed());
    uint8_t *stranger = (uint8_t *)AREA[PMEM_DEVICE].base;   /* not mapped over */
    CHECK(stranger[0] == 0 && taken(AREA[PMEM_DEVICE].base));
}

/* ALBW_PMEM_OFF still turns fixed addresses off with boot's reservations in place */
static void s_boot_pmem_off(void) {
    boot_reserve_arm64();
    setenv("ALBW_PMEM_OFF", "1", 1);
    pmem_init();
    CHECK(!pmem_fixed());
    for (int i = 0; i < PMEM_COUNT; i++) CHECK(!at_base(i));
}
#endif

int main(void) {
    test_table();
    int scen = 0, ok = 0;
#define RUN(f) do { scen++; if (in_child(f)) ok++; else fprintf(stderr, "FAIL scenario %s\n", #f); } while (0)
    RUN(s_free);
    RUN(s_one_taken);
#ifndef ARM64_LAYOUT_TEST_NO_BOOT
    RUN(s_boot_then_pmem);
    RUN(s_boot_one_taken);
    RUN(s_boot_pmem_off);
#endif
    printf("arm64_layout: %d checks, %d failed; scenarios %d/%d\n", g_checks, g_fail, ok, scen);
    return g_fail || ok != scen;
}
