/* compilefix: USA 00161178 (EU 0016117C), written from the EU ARM. Not a compile failure: the
 * snapshot's matched source (decomp/src/src/work8/lead/matched_1020/00161178.c; upstream c84a86aa's
 * replacement 00161178_replace_audit_1210.cpp has the same body) is `Obj *f(Self *self) { if ((u8)
 * self->m2E) { ... return ...; } }` and falls off the end when the low byte of the u16 at +0x2E is 0.
 * armcc left r0 = this on that path:
 *   0016117C push {r4, lr} ; ldrh r1, [r0, #46] ; tst r1, #255 ; beq 00161218 (pop {r4, pc})
 * so the ARM returns `this`, while the i386 build returned whatever the caller had in %esi. Its
 * callers (15 Ghidra texts, 5 native/compilefix rewrites, 3 matched sources) use the result as an
 * object pointer (func_0015ABE8 reads byte +0x8C0 of it and may call 0065836C on +0x8BC).
 * The other paths, as the ARM:
 *   [this+0xDFC] < 0                                        -> 0 (movlt r0, #0)
 *   o = 0052FBDC(*data_00706E20 + 0x3DBBC, id, 0)           (bl EU 0052FBB4, r2 = 0)
 *   static typeinfo: guard data_00725B8C (00100174, the game's acquire; its release is a no-op
 *   armlink removed, `mov r0, r0`), data_00725B90 = data_006F6500, initialised before o is tested
 *   o == 0 or o->vt[0](o, &data_00725B90) == 0              -> 0, else o
 * Game pointers are 32-bit words (same layout on x86-64). Confidence: high (instruction-level). */
#include <stdint.h>
#include "gptr.h"

extern uint32_t data_00706E20[];    /* the actor manager (address word) */
extern uint32_t data_00725B8C[];    /* ARM 4-byte static-local guard, bit 0 = done */
extern uint32_t data_00725B90[];    /* the static typeinfo: its one word, the type tag */
extern uint32_t data_006F6500[];    /* that type tag (game rodata) */
/* native/runtime/cxxabi.c: the game's guard acquire (claims the guard, returns 1 to initialise) */
extern int func_00100174(uint32_t *guard);
/* linked: the matched src/work7/ds6/func_0052FBDC.cpp `Node *func_0052FBDC(Obj *, s32, s32)` */
extern uint32_t func_0052FBDC(uint32_t mgr, int32_t id, int32_t zero);

typedef int (*CF161_CheckFn)(uint32_t obj, uint32_t typeinfo);

int func_00161178(int self_)
{
    uint32_t self = (uint32_t)self_;
    if ((*GPTR_TO(uint16_t, self + 0x2E) & 0xFF) == 0)
        return self_;                                   /* EU 00161188: r0 = this */
    int32_t id = *GPTR_TO(int32_t, self + 0xDFC);
    if (id < 0)
        return 0;
    uint32_t o = func_0052FBDC(data_00706E20[0] + 0x3DBBC, id, 0);
    if (!(data_00725B8C[0] & 1) && func_00100174(data_00725B8C))
        data_00725B90[0] = GPTR_OF(data_006F6500);
    if (o == 0)
        return 0;
    CF161_CheckFn check = GFN(CF161_CheckFn, *GPTR_TO(uint32_t, *GPTR_TO(uint32_t, o)));
    return check(o, GPTR_OF(data_00725B90)) ? (int)o : 0;
}
