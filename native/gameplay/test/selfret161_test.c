/* Checks for native/compilefix/func_00161178.c (USA 00161178, EU 0016117C): every path returns what the
 * ARM returns. The snapshot's matched source fell off the end of a non-void function when the low byte
 * of the u16 at +0x2E is 0, where the ARM returns `this` (r0 untouched up to pop {r4, pc}); the i386
 * build returned the caller's %esi there. On -m32 every call goes through a shim that fills the
 * callee-saved registers with a sentinel first, so a missing return cannot pass by luck.
 * Stubs: 0052FBDC with the linked word types; the game's guard acquire 00100174 as native/runtime/cxxabi.c
 * implements it (claims only a guard word of 0) and the C++ ABI pair the matched source calls, so the same
 * test also builds against it. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "lowmem.h"

int func_00161178(int self);   /* as the Ghidra callers declare it: int (undefined4 *) */

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

uint32_t data_00706E20, data_00725B8C, data_00725B90, data_006F6500[1];
static uint32_t lookup_ret, lookup_args[3];
static int nlookup, nguard, ncheck;
static uint32_t check_args[2];
static int check_ret;

uint32_t func_0052FBDC(uint32_t mgr, int32_t id, int32_t zero) {
    nlookup++; lookup_args[0] = mgr; lookup_args[1] = (uint32_t)id; lookup_args[2] = (uint32_t)zero;
    return lookup_ret;
}
int func_00100174(uint32_t *g) { nguard++; if (*g != 0) return 0; *g = 1; return 1; }   /* compare-and-swap 0 -> 1 */
int __cxa_guard_acquire(uint32_t *g) { return func_00100174(g); }
void __cxa_guard_release(uint32_t *g) { *g |= 1; }
static int check_stub(uint32_t obj, uint32_t ti) { ncheck++; check_args[0] = obj; check_args[1] = ti; return check_ret; }

static int call(int self) {
#if defined(__i386__)
    int r;
    void *f = (void *)func_00161178;
    __asm__ volatile(
        "push %%ebx\n\tpush %%esi\n\tpush %%edi\n\tpush %%ebp\n\t"
        "mov %%esp, %%ebp\n\tand $-16, %%esp\n\tsub $12, %%esp\n\tpush %%edx\n\t"
        "mov $0x5A5A5A5A, %%ebx\n\tmov $0x5A5A5A5A, %%esi\n\tmov $0x5A5A5A5A, %%edi\n\t"
        "call *%%ecx\n\t"
        "mov %%ebp, %%esp\n\tpop %%ebp\n\tpop %%edi\n\tpop %%esi\n\tpop %%ebx"
        : "=a"(r), "+c"(f), "+d"(self)
        : : "memory", "cc", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7");
    return r;
#else
    return func_00161178(self);
#endif
}

static uint32_t w(const void *p) { return (uint32_t)(uintptr_t)p; }

int main(void) {
    uint8_t *self = lowalloc(0x1000), *mgr = lowalloc(0x40000), *obj = lowalloc(0x20), *vt = lowalloc(0x10);
    uint32_t fn = w((void *)check_stub);
    memcpy(vt, &fn, 4);
    uint32_t vtw = w(vt);
    memcpy(obj, &vtw, 4);
    data_00706E20 = w(mgr);
    int32_t id = 7;
    memcpy(self + 0xDFC, &id, 4);

    /* low byte of +0x2E is 0 (the high byte does not count): this, nothing called */
    self[0x2E] = 0; self[0x2F] = 0x55;
    CHECK(call((int)w(self)) == (int)w(self));
    CHECK(nlookup == 0 && nguard == 0 && ncheck == 0);

    /* the whole low byte counts, not only bit 0 (tst r1, #0xff): 2 goes on to the id test, so a negative id
     * gives 0, not this (0015ABE8 handles the values 2 and 3) */
    self[0x2E] = 2; self[0x2F] = 0; id = -1; memcpy(self + 0xDFC, &id, 4);
    CHECK(call((int)w(self)) == 0);
    CHECK(nlookup == 0 && nguard == 0);

    /* negative id: 0, before the lookup and the typeinfo guard */
    self[0x2E] = 1; id = -1; memcpy(self + 0xDFC, &id, 4);
    CHECK(call((int)w(self)) == 0);
    CHECK(nlookup == 0 && nguard == 0);

    /* lookup (mgr + 0x3DBBC, id, 0) returns 0: 0, the typeinfo is set up all the same */
    id = 7; memcpy(self + 0xDFC, &id, 4);
    lookup_ret = 0;
    CHECK(call((int)w(self)) == 0);
    CHECK(nlookup == 1 && lookup_args[0] == w(mgr) + 0x3DBBC && lookup_args[1] == 7 && lookup_args[2] == 0);
    CHECK((data_00725B8C & 1) && data_00725B90 == w(data_006F6500));
    CHECK(ncheck == 0);

    /* the type check fails: 0; it passes: the object */
    lookup_ret = w(obj); check_ret = 0;
    CHECK(call((int)w(self)) == 0);
    CHECK(ncheck == 1 && check_args[0] == w(obj) && check_args[1] == w(&data_00725B90));
    check_ret = 1;
    CHECK(call((int)w(self)) == (int)w(obj));
    CHECK(ncheck == 2);

    /* id 0 is a valid id (the ARM tests < 0) */
    id = 0; memcpy(self + 0xDFC, &id, 4);
    CHECK(call((int)w(self)) == (int)w(obj));
    CHECK(nlookup == 4 && lookup_args[1] == 0 && ncheck == 3);

    /* the whole id word is passed on (r1 = [this+0xDFC]), not its low byte */
    id = 0x1234; memcpy(self + 0xDFC, &id, 4);
    CHECK(call((int)w(self)) == (int)w(obj));
    CHECK(nlookup == 5 && lookup_args[1] == 0x1234 && ncheck == 4);

    /* the guard's bit 0 is tested before its acquire is called: one acquire in all */
    CHECK(nguard == 1);

    /* bit 0 clear but the guard word is not 0: the acquire is called and refuses, and the typeinfo word is
     * left alone (EU 001611D0: cmp r0, #0; beq past the store) */
    data_00725B8C = 2; data_00725B90 = 0xA5A5A5A5u; lookup_ret = 0;
    CHECK(call((int)w(self)) == 0);
    CHECK(nguard == 2 && data_00725B8C == 2 && data_00725B90 == 0xA5A5A5A5u);

    printf("selfret161_test: %s (%d failures)\n", fails ? "FAILED" : "ok", fails);
    return fails != 0;
}
