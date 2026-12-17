/* Save-state load: the memory and VRAM size checks and the region resizes (native/runtime/savestate.c,
 * ALBW_SSRESIZE_BLOCK, extracted into ss_resize_block.inc by tools/run_host_tests.sh, built -m32 and -m64).
 * A refused load must leave both memory regions as they were: sizes that are not whole pages and a VRAM
 * size other than this session's are refused before any resize; a failed grow takes back the grows before
 * it and nothing is shrunk. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ss_resize_block.inc"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define VSZ 0x600000u

/* the regions (memory.c albw_mem_ss_resize): their committed sizes, every call, and which grow fails */
static uint32_t g_cur[2];
static int g_fail_grow = -1;   /* this region's grow fails */
static struct { int i; uint32_t size; } g_calls[8];
static int g_ncalls;

static int fake_resize(int i, uint32_t size) {
    if (g_ncalls < 8) { g_calls[g_ncalls].i = i; g_calls[g_ncalls].size = size; }
    g_ncalls++;
    if (i == g_fail_grow && size > g_cur[i]) return -1;
    g_cur[i] = size;
    return 0;
}

/* do_load's order: the size checks, then the resizes from the sizes before. NULL = loaded, else why not */
static const char *load(uint32_t cur0, uint32_t cur1, size_t m0, size_t m1, size_t vn, int fail_grow) {
    g_cur[0] = cur0; g_cur[1] = cur1;
    g_fail_grow = fail_grow;
    g_ncalls = 0;
    memset(g_calls, 0, sizeof g_calls);
    size_t memn[2] = {m0, m1};
    const char *why = ss_sizes_check(memn, vn, VSZ);
    if (why) return why;
    uint32_t was[2] = {g_cur[0], g_cur[1]};
    return ss_resize_regions(memn, was, fake_resize) ? "memory resize failed" : NULL;
}

#define CALL(n, ii, sz) (g_ncalls > (n) && g_calls[n].i == (ii) && g_calls[n].size == (sz))

int main(void) {
    const char *why;
    /* the same sizes: nothing resized */
    why = load(0x60000, 0x3860000, 0x60000, 0x3860000, VSZ, -1);
    CHECK(!why && g_ncalls == 0);
    /* both grow */
    why = load(0x60000, 0x3800000, 0x61000, 0x3860000, VSZ, -1);
    CHECK(!why && g_ncalls == 2 && CALL(0, 0, 0x61000) && CALL(1, 1, 0x3860000));
    /* one grows, one shrinks: the grow first, the shrink last */
    why = load(0x60000, 0x3860000, 0x5F000, 0x3900000, VSZ, -1);
    CHECK(!why && g_ncalls == 2 && CALL(0, 1, 0x3900000) && CALL(1, 0, 0x5F000));
    CHECK(g_cur[0] == 0x5F000 && g_cur[1] == 0x3900000);
    /* MEM0 grows, then MEM1's grow fails: MEM0 is taken back, nothing shrunk */
    why = load(0x60000, 0x3860000, 0x61000, 0x4001000, VSZ, 1);
    CHECK(why && !strcmp(why, "memory resize failed"));
    CHECK(g_ncalls == 3 && CALL(0, 0, 0x61000) && CALL(1, 1, 0x4001000) && CALL(2, 0, 0x60000));
    CHECK(g_cur[0] == 0x60000 && g_cur[1] == 0x3860000);
    /* MEM0 would shrink while MEM1's grow fails: MEM0 is never touched */
    why = load(0x60000, 0x3860000, 0x5F000, 0x4001000, VSZ, 1);
    CHECK(why && !strcmp(why, "memory resize failed"));
    CHECK(g_ncalls == 1 && CALL(0, 1, 0x4001000));
    CHECK(g_cur[0] == 0x60000 && g_cur[1] == 0x3860000);
    /* MEM0's own grow fails: nothing else is called */
    why = load(0x60000, 0x3860000, 0x61000, 0x3900000, VSZ, 0);
    CHECK(why && !strcmp(why, "memory resize failed") && g_ncalls == 1 && g_cur[0] == 0x60000 && g_cur[1] == 0x3860000);
    /* a memory size that is not whole pages (a hand-made state): refused before any resize. memory.c keeps
       the size it is given, so 0x5F800 would decommit the page under the copy's last 0x800 bytes (Windows)
       or leave the region unaligned, failing every later grow (Linux) */
    why = load(0x60000, 0x3860000, 0x5F800, 0x3860000, VSZ, -1);
    CHECK(why && !strcmp(why, "damaged state (memory)") && g_ncalls == 0);
    why = load(0x60000, 0x3860000, 0x60000, 0x3860004, VSZ, -1);
    CHECK(why && !strcmp(why, "damaged state (memory)") && g_ncalls == 0);
    why = load(0x60000, 0x3860000, 0x60001, 0x3860000, VSZ, -1);
    CHECK(why && !strcmp(why, "damaged state (memory)") && g_ncalls == 0);
    CHECK(g_cur[0] == 0x60000 && g_cur[1] == 0x3860000);
    /* zero is whole pages (an empty region) */
    why = load(0x60000, 0x3860000, 0x60000, 0, VSZ, -1);
    CHECK(!why && g_ncalls == 1 && CALL(0, 1, 0));
    /* VRAM other than this session's size: refused before any resize */
    why = load(0x60000, 0x3860000, 0x61000, 0x3860000, VSZ - 4, -1);
    CHECK(why && !strcmp(why, "damaged state (VRAM)") && g_ncalls == 0);
    why = load(0x60000, 0x3860000, 0x61000, 0x3860000, VSZ + 4, -1);
    CHECK(why && !strcmp(why, "damaged state (VRAM)") && g_ncalls == 0);
    why = load(0x60000, 0x3860000, 0x61000, 0x3860000, VSZ / 2, -1);
    CHECK(why && !strcmp(why, "damaged state (VRAM)") && g_ncalls == 0);
    if (fails) { fprintf(stderr, "ss_resize_test: %d failed\n", fails); return 1; }
    puts("ss_resize_test: ok");
    return 0;
}
