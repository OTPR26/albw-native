/* The game's own list of touch targets, read for the map cursor.
 *
 * The UI touch manager (*data_0070B850, updated each frame by USA 00166720) keeps a stack of open pages; only the
 * last one is tested against the stylus. A page holds a linked list of hit boxes, each made by USA 002C0294 and
 * bound to a layout pane by 002C00D4; 002BFF00 tests one: its owner must be fully open (the two state bytes = 3),
 * its touch bit set, and the point inside the pane (004077E4). The same conditions are read here, then checked for occlusion at confirm.
 *
 * Manager: +0x18 page count, +0x20 page array, +0xA4 enabled.
 * Page: +0x18 flags (0x80: its hit boxes are tested), +0x58 list head {prev, next}, +0x64 offset of the list node
 * inside a hit box, +0x68 flags (4: takes touches).
 * Hit box: +0 owner, +4 pane, +0x14 s8 grid cell, +0x16 u16 flags (0x40: takes touches).
 * Pane (nw::lyt): +0x3C width, +0x40 height, +0x47 base position, +0x48 global matrix (3 x 4).
 */
#include "hits.h"
#include <math.h>
#include <stdlib.h>

#define U8(p, o)  (*(const uint8_t *)(uintptr_t)((p) + (o)))
#define U16(p, o) (*(const uint16_t *)(uintptr_t)((p) + (o)))
#define U32(p, o) (*(const uint32_t *)(uintptr_t)((p) + (o)))
#define F32(p, o) (*(const float *)(uintptr_t)((p) + (o)))

extern uint32_t data_0070B850[];
extern const uint32_t DAT_00476898; /* floor button vtable in 004764BC */
extern int func_004077E4(uint32_t pane, float *point);
/* the pane's rectangle on the bottom screen (its box: USA 00568AA4; screen centre = 0, 0, y up) */
int albw_pane_rect(uint32_t pane, AlbwHit *h)
{
    float w = F32(pane, 0x3C), ht = F32(pane, 0x40);
    unsigned base = U8(pane, 0x47);
    float x0 = (base & 3) == 0 ? -w * 0.5f : (base & 3) == 2 ? -w : 0.0f;
    float y0 = (base >> 2 & 3) == 0 ? ht * 0.5f : (base >> 2 & 3) == 2 ? ht : 0.0f;
    float lx = 1e9f, hx = -1e9f, ly = 1e9f, hy = -1e9f;
    for (int i = 0; i < 4; i++) {
        float x = x0 + (i & 1 ? w : 0.0f), y = y0 - (i & 2 ? ht : 0.0f);
        float sx = F32(pane, 0x48) * x + F32(pane, 0x4C) * y + F32(pane, 0x54) + 160.0f;
        float sy = 120.0f - (F32(pane, 0x58) * x + F32(pane, 0x5C) * y + F32(pane, 0x64));
        if (!isfinite(sx) || !isfinite(sy)) return 0;
        lx = fminf(lx, sx), hx = fmaxf(hx, sx), ly = fminf(ly, sy), hy = fmaxf(hy, sy);
    }
    /* the part on the screen: a tap has to land there */
    lx = fmaxf(lx, 0.0f), hx = fminf(hx, 319.0f), ly = fmaxf(ly, 0.0f), hy = fminf(hy, 239.0f);
    if (hx - lx < 4.0f || hy - ly < 4.0f) return 0;
    h->x = (int16_t)((lx + hx) * 0.5f), h->y = (int16_t)((ly + hy) * 0.5f);
    h->w = (int16_t)(hx - lx), h->h = (int16_t)(hy - ly);
    h->pane = pane;
    return 1;
}

uint32_t albw_touch_page(void)
{
    uint32_t mgr = data_0070B850[0];
    if (!mgr || !U8(mgr, 0xA4)) return 0;
    uint32_t count = U32(mgr, 0x18), pages = U32(mgr, 0x20);
    if (!count || count > U32(mgr, 0x1c) || !pages) return 0;
    return U32(pages, (count - 1) * 4);
}

int albw_hits(uint32_t page, AlbwHit *out)
{
    int n = 0;
    if (!page || !(U32(page, 0x18) & 0x80) || !(U32(page, 0x68) & 4)) return 0;
    uint32_t head = page + 0x58, off = U32(page, 0x64), node = U32(page, 0x5C);
    for (int guard = 0; node && node != head && guard < 256 && n < HIT_CAP; guard++, node = U32(node, 4)) {
        uint32_t hit = node - off, owner = U32(hit, 0), pane = U32(hit, 4);
        if (!owner || !pane || !(U16(hit, 0x16) & 0x40)) continue;
        if (U8(owner, 0xD) != 3 || U8(owner, 0xE) != 3) continue;
        /* 0046776C can arm a floor before hiding the spare rows.
         * 004655F0 skips those rows even when the hit is still armed. */
        if ((U32(owner, 0x18) & 4) && U32(owner, 0) == DAT_00476898) continue;
        if (!albw_pane_rect(pane, &out[n])) continue;
        n++;
    }
    return n;
}

/* The first hit wins in 00166720. Try the centre first, then exposed
 * portions of a partly covered pane. Never fire the covering button. */
int albw_aim(const AlbwHit *h, int index, int *x, int *y)
{
    static const int offset[] = {0, -1, 1, -2, 2};
    for (int r = 0; r < 5; ++r) {
        for (int c = 0; c < 5; ++c) {
            int px = h[index].x + offset[c] * h[index].w / 5;
            int py = h[index].y + offset[r] * h[index].h / 5;
            float point[] = {px - 160, 120 - py};
            for (int i = 0; i <= index; ++i) {
                if (!func_004077E4(h[i].pane, point)) continue;
                if (i != index) break;
                *x = px;
                *y = py;
                return 1;
            }
        }
    }
    return 0;
}

/* The touch page's buttons the game holds pressed (002BFF00 sets 8 on a new contact inside one). With no contact on
 * its next read, 002BFF00 takes that as a release there, the tap that acts (0x10). Finds a point (x, y on the bottom
 * screen) inside none of them, by the game's own pane test (004077E4): a contact there is one slid off, and 002BFF00
 * drops each press itself (0x20, which the button's own code sees, 0047495C), pressing nothing else (not a new
 * contact). 0 when none is pressed. A press with no such point (a box over the whole screen) is dropped here, as
 * 002BFF00 drops one whose owner has closed: 8 cleared, no 0x10 or 0x20. */
int albw_hits_slide_off(int *x, int *y)
{
    static const int16_t spot[][2] = {{0, 0}, {319, 0}, {0, 239}, {319, 239}, {160, 0}, {160, 239}, {0, 120}, {319, 120}};
    uint32_t page = albw_touch_page(), held[HIT_CAP];
    int n = 0;
    if (!page || !(U32(page, 0x18) & 0x80) || !(U32(page, 0x68) & 4)) return 0;
    uint32_t head = page + 0x58, off = U32(page, 0x64), node = U32(page, 0x5C);
    for (int guard = 0; node && node != head && guard < 256 && n < HIT_CAP; guard++, node = U32(node, 4)) {
        uint32_t hit = node - off, owner = U32(hit, 0);
        if ((U16(hit, 0x16) & 0x48) == 0x48 && U32(hit, 4) && owner && U8(owner, 0xD) == 3 && U8(owner, 0xE) == 3)
            held[n++] = hit;
    }
    if (!n) return 0;
    for (unsigned s = 0; s < sizeof spot / sizeof *spot; s++) {
        float point[] = {spot[s][0] - 160.0f, 120.0f - spot[s][1]};
        int i = 0;
        while (i < n && !func_004077E4(U32(held[i], 4), point)) i++;
        if (i < n) continue;
        *x = spot[s][0], *y = spot[s][1];
        return 1;
    }
    for (int i = 0; i < n; i++) {
        *(uint16_t *)(uintptr_t)(held[i] + 0x16) &= 0xffc7;
        *(uint32_t *)(uintptr_t)(held[i] + 8) = 0;
    }
    return 0;
}

/* A map has no fixed button table. Use the nearest centre within 45
 * degrees. On a ragged row several panes may lead to one neighbour,
 * so an immediate reverse follows the actual move, by live pane ID. */
int albw_neighbor(const AlbwHit *h, int n, int at, int dx, int dy, AlbwMove *last)
{
    int best = at, distance = 0;
    for (int i = 0; i < n; ++i) {
        int x = h[i].x - h[at].x, y = h[i].y - h[at].y;
        int along = dx*x + dy*y;
        if (along <= 0 || along < abs(dx*y - dy*x)) continue;
        if (last->to == h[at].pane && last->from == h[i].pane &&
            last->dx == -dx && last->dy == -dy) {
            best = i;
            break;
        }
        int d = x*x + y*y;
        if (best == at || d < distance) {
            best = i;
            distance = d;
        }
    }
    if (best != at) *last = (AlbwMove){h[at].pane, h[best].pane, dx, dy};
    return best;
}
