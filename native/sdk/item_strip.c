/* Controller ownership of Gm_MainSystemItemT. No synthetic touch, rendering
 * or player writes. The touch owner's state machines remain idle. */
#include "item_strip.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define B(p,o) (*(uint8_t *)(uintptr_t)((p) + (o)))
#define H(p,o) (*(uint16_t *)(uintptr_t)((p) + (o)))
#define W(p,o) (*(uint32_t *)(uintptr_t)((p) + (o)))
#define TRACE(...) do { if (getenv("ALBW_STRIP_TRACE")) fprintf(stderr, "strip: " __VA_ARGS__); } while (0)

extern uint32_t data_007142C8[], data_00712468[], data_0070FB60[];
extern int func_0055696C(uint32_t, int), func_00427688(int);
extern void func_0047B5E4(uint32_t), func_0047A69C(uint32_t);
extern void func_0047A098(uint32_t, int, int, int), func_001B6B38(uint32_t);
extern void func_0065CD54(uint32_t, int), func_005194D8(uint32_t);
extern void func_0014AE1C(uint32_t, int), func_0066DA28(uint32_t, int);
extern int func_0045FCA4(uint32_t);

extern uint32_t DAT_00460514, DAT_00460518, DAT_0046051c;
extern const uint32_t DAT_004a5bb0;
extern const char s_SE_S_COUNT_NG_004a5bec[];
extern void func_00533078(uint32_t, const uint32_t *, unsigned);
extern uint32_t func_005229AC(uint32_t, uint32_t *);

enum { Y = 1, X = 2, HOLD = 0, UP = 1, DOWN = 2, DECIDE = 3, CAP = 21 };
static struct {
    uint32_t ui, root, items, strip, player, manager, opening;
    int slot, added_flag, count, pending, stalled;
    unsigned head, length;
    uint16_t ring[CAP];
    uint8_t cached, unlocked;
    struct {
        float x, y;
        uint8_t visible;
    } badges[2];
    int queue[CAP];
} picker;

int albw_strip_active(void) { return picker.strip != 0; }
/* 0055696C reads through the bound player (+0x10): none yet, no pouch. */
int albw_strip_has_pouch(void)
{
    uint32_t pd = data_0070FB60[0];
    return pd && W(pd,0x10) && func_0055696C(pd, 0x27);
}
int albw_strip_preview(uint32_t layout) { return layout && picker.opening == layout; }

static int available(uint32_t player)
{
    uint32_t actor = player ? W(player,0x10) : 0;
    uint32_t action = player ? W(player,0x14) : 0;
    /* 005C88D4 Wait/Move also occur on the wall (0038EA34).
     * Match link_walk.c's exact solid-body check. */
    return actor && action && B(actor,0x598) && H(action,0x42) <= 1 &&
           W(actor,0x5b0) == 0x3f800000;
}

static void restore_list(void)
{
    uint32_t s = picker.strip;
    memcpy((void *)(uintptr_t)W(s,0xc4), picker.ring, sizeof picker.ring);
    W(s,0xcc) = picker.head;
    W(s,0xd0) = picker.length;
    B(picker.items,0x310) = picker.cached;
}

/* Keep the slider, equipped exceptions and bottle order of 0047B5E4.
 * Remove the touch-only unequip choice. For short lists put invisible
 * padding first so 0046019C's last-entry fallback always selects an item. */
static int prepare_list(uint32_t items, uint32_t s)
{
    uint16_t *ring = (void *)(uintptr_t)W(s,0xc4);
    memcpy(picker.ring, ring, sizeof picker.ring);
    picker.head = W(s,0xcc);
    picker.length = W(s,0xd0);
    picker.cached = B(items,0x310);
    func_0047B5E4(items);
    unsigned n = 0, seen = 0, padding = 0;
    for (unsigned i = 0; i < W(s,0xd0); ++i) {
        unsigned id = ring[i] & 255;
        if (id == 255) {
            if (ring[i] == 255) ++padding;
        } else if (id <= 0x16 && !(seen & (1u << id)) && func_00427688(id)) {
            ring[n++] = ring[i];
            seen |= 1u << id;
        }
    }
    if (!n) return 0;
    if (n < 7) padding = 10 - n;
    memmove(ring + padding, ring, n * sizeof *ring);
    for (unsigned i = 0; i < padding; ++i) ring[i] = 255;
    W(s,0xd0) = n + padding;
    return n;
}

/* Save the native Y open for 0046019C's same-slot fast path. Both
 * 16x16 panes are children of P_Cursor_00 at (-17,18). The cursor is
 * 2 units above the row, so reflecting about the row gives -22.
 * Shift the pair left by 5 so its right edge (159+8) clears the
 * item's left edge (184-0.9*16). In/Out own scale. Local translation
 * and matrix dirtiness follow 00450180 and 0045F2F8. */
enum badge_action { SAVE, REFRESH, RESTORE };
static void set_badges(uint32_t s, enum badge_action action, int unlocked)
{
    uint32_t layout = W(s,0x1c);
    uint32_t names[] = { DAT_00460518, DAT_0046051c };
    picker.unlocked = unlocked;
    for (int i = 0; i < 2; ++i) {
        uint32_t name[] = { DAT_00460514, names[i] };
        uint32_t pane = func_005229AC(layout,name);
        if (!pane) continue;
        float *x = (float *)(uintptr_t)(pane + 0x1c);
        float *y = (float *)(uintptr_t)(pane + 0x20);
        if (action == SAVE) {
            picker.badges[i].visible = B(pane,0x44) & 1;
            picker.badges[i].x = *x;
            picker.badges[i].y = *y;
        }
        int visible = action == RESTORE ? picker.badges[i].visible : (i == 1 || unlocked);
        B(pane,0x44) = (B(pane,0x44) & ~1) | visible;
        float left = picker.badges[i].x - (unlocked ? 5.0f : 0.0f);
        float top = picker.badges[i].y - (unlocked && i == 1 ? 40.0f : 0.0f);
        if (*x != left || *y != top) {
            *x = left;
            *y = top;
            B(pane,0x44) |= 0x10;
        }
        B(layout,0x70) |= 2;
    }
}

/* 0045FBD0 and 0045F574 pair each slot with its original item.
 * Keep both pairs together, including empty (-1) items. */
static void target_slot(uint32_t s, int slot)
{
    if (B(s,0x11a) == slot) return;
    for (int offset = 0x118; offset <= 0x11a; offset += 2) {
        uint8_t tmp = B(s,offset);
        B(s,offset) = B(s,offset+1);
        B(s,offset+1) = tmp;
    }
}

static int begin(void)
{
    uint32_t ui = data_007142C8[0], manager = data_00712468[0], player = data_0070FB60[0];
    uint32_t root = W(ui,0x80), s = W(ui,0xe8), items = W(root,0x158);
    if (!manager || B(manager,0x22) || !available(player) || !s || !items ||
        !W(ui,0x130) || !W(root,0x144) || B(root,0x70) || (B(root,0x188) & 1) ||
        B(s,13) || B(s,14) || B(s,0x78) || !W(s,0xc4) || W(s,0xc8) != CAP ||
        !B(items,0x30f) || B(items,0xd0) || !W(items,0x208) ||
        B(W(items,0x208),0x78) > 4) return 0;
    for (int i = 0; i < 2; ++i) {
        uint32_t button = W(items,0x1f4 + i*4);
        if (!button || (B(button,0x3c) && B(button,0x3c) != 12)) return 0;
    }
    picker.ui = ui;
    picker.root = root;
    picker.strip = s;
    picker.items = items;
    picker.player = player;
    picker.manager = manager;
    picker.count = prepare_list(items,s);
    if (!picker.count) {
        restore_list();
        memset(&picker,0,sizeof picker);
        return 0;
    }
    picker.added_flag = !(W(s,0x18) & 0x40);
    W(s,0x18) |= 0x40;
    func_0014AE1C(manager,1);
    picker.opening = s;
    func_0047A69C(items); /* Start on Y without committing a destination. */
    picker.opening = 0;
    set_badges(s,SAVE,!!func_0055696C(player,0x27));
    TRACE("open owned=%d length=%u index=%u Y=%d X=%d\n",
          picker.count, W(s,0xd0), B(s,0x124), (int8_t)B(s,0x118), (int8_t)B(s,0x119));
    return 1;
}

static void finish(int same, const char *reason)
{
    uint32_t s = picker.strip, ui = picker.ui, manager = picker.manager;
    TRACE("close %s slot=%d same=%d freeze=%d\n", reason, picker.slot, same,
          manager == data_00712468[0] ? B(manager,0x22) : -1);
    if (same) {
        /* Cancel only the UI effects of 0046019C. 0045F574 would also
         * enqueue two player requests, even though nothing was changed. */
        if (B(s,0x78) != DECIDE) {
            if (W(ui,0x130)) func_0065CD54(W(ui,0x130)+12,2);
            func_005194D8(ui);
        }
        func_0047A098(picker.items,0,0,0);
        func_001B6B38(s);
        target_slot(s,Y);
        set_badges(s,RESTORE,0);
        restore_list();
        if (picker.added_flag) W(s,0x18) &= ~0x40u;
    }
    if (manager == data_00712468[0] && B(manager,0x22) == 1)
        func_0014AE1C(manager,0);
    memset(&picker,0,sizeof picker);
}

static void update(uint32_t edge)
{
    uint32_t s = picker.strip;
    if (B(s,0x78) == DECIDE) {
        if (W(s,0x74) || ++picker.stalled > 120) finish(1,"decided");
        return;
    }
    int unlocked = !!func_0055696C(picker.player,0x27);
    if (unlocked != picker.unlocked) set_badges(s,REFRESH,unlocked);
    /* First valid destination wins, even during a queued scroll.
     * Match the Items X priority and 004647C8's Pouch gate. */
    if (!picker.slot) {
        if ((edge & KEY_X) && unlocked) picker.slot = X;
        else if (edge & KEY_Y) picker.slot = Y;
        else if (edge & (KEY_A | KEY_X)) {
            /* 004A59F8 refuses a menu adjustment with no choices. */
            uint32_t name[] = { DAT_004a5bb0, (uint32_t)(uintptr_t)s_SE_S_COUNT_NG_004a5bec };
            func_00533078(s,name,0);
            TRACE("refused keys=%x SE_S_COUNT_NG\n", edge & (KEY_A | KEY_X));
        }
    }
    if (!picker.slot && picker.pending < CAP) {
        int dir = (edge & (KEY_DDOWN | 0x200000)) ? DOWN :
                  (edge & (KEY_DUP | 0x100000)) ? UP : 0;
        if (dir) picker.queue[picker.pending++] = dir;
    }
    if (B(s,13) != 3 || B(s,14) != 3 || B(s,0x78) != HOLD) {
        if (++picker.stalled > 120) finish(1,"animation timeout");
        return;
    }
    picker.stalled = 0;
    int id = (int8_t)B(W(s,0xac),0x88);
    if (id < 0 || !func_00427688(id)) {
        finish(1,"lost item");
        return;
    }
    if (picker.pending) {
        int dir = picker.queue[0];
        memmove(picker.queue,picker.queue+1,--picker.pending * sizeof(int));
        uint32_t next = W(s,dir == UP ? 0xa8 : 0xb0);
        TRACE("step dir=%d index=%d from=%d to=%d\n", dir, B(s,0x124), id, (int8_t)B(next,0x88));
        if (picker.count > 1 && H(next,0x7e) == 2) {
            /* One native scroll, with no touch hold or fling. */
            B(s,0x11c) = 3;
            B(s,0x125) = B(s,0x126) = B(s,0x127) = 0;
            func_0066DA28(s+0x74,dir);
        }
    } else if (picker.slot) {
        if (picker.slot == X && !unlocked) {
            picker.slot = 0;
            return;
        }
        target_slot(s,picker.slot);
        if (id == B(s,0x118)) {
            finish(1,"already equipped");
            return;
        }
        TRACE("equip slot=%d index=%d item=%d\n", picker.slot, B(s,0x124), id);
        if (!func_0045FCA4(s) || B(s,0x78) != DECIDE) finish(1,"decide refused");
    }
}

int albw_strip_input(PlatInput *p, uint32_t edge, int ready)
{
    int interrupt = !ready || p->screen || p->touch || (p->held & KEY_START);
    if (!picker.strip) {
        if (interrupt || (p->held & (KEY_A | KEY_B | KEY_X | KEY_Y | KEY_L | KEY_R)) ||
            !begin()) {
            TRACE("rejected ready=%d keys=%x touch=%d screen=%d\n",
                  ready,p->held,p->touch,p->screen);
            return 0;
        }
        albw_menu_stick_edges(p); /* latch a stick held through entry */
    } else {
        uint32_t ui = data_007142C8[0], s = picker.strip;
        int same = ui == picker.ui && W(ui,0xe8) == s && W(ui,0x80) == picker.root &&
                   W(picker.root,0x158) == picker.items;
        if (!same || interrupt || picker.manager != data_00712468[0] ||
            B(picker.manager,0x22) != 1 || picker.player != data_0070FB60[0] ||
            !available(picker.player) || !W(ui,0x130) || B(picker.root,0x70) ||
            !(W(s,0x18) & 0x40) || (!B(s,13) && !B(s,14)))
            finish(same,"interrupted");
        else if (edge & (KEY_B | KEY_ZL | KEY_ZR))
            finish(1,"cancel");
        else update((edge & (KEY_A|KEY_X|KEY_Y|KEY_DUP|KEY_DDOWN)) | albw_menu_stick_edges(p));
    }
    p->held &= KEY_START;
    p->cpad_x = p->cpad_y = p->touch = p->screen = 0;
    return 1;
}
