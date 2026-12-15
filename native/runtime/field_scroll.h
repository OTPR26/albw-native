#ifndef ALBW_FIELD_SCROLL_H
#define ALBW_FIELD_SCROLL_H
#include <math.h>
#include "field_areas.h"

/* The field camera takes about 35 frames to cross a seam. Prime the terrain
 * before the scene id changes (the hook runs AFTER present), and keep it
 * behind the game for two scroll lengths. Count frames locally so loading a
 * state with a different presentation counter cannot extend its lifetime. */
enum { FIELD_SCROLL_HOLD = 72 };
typedef struct { int current, outgoing, remaining, primed; } FieldScroll;

static inline void field_scroll_reset(FieldScroll *s) {
    *s = (FieldScroll){-1, -1, 0, 0};
}

static inline int field_scroll_near(const FieldArea *a, float x, float z, float margin) {
    float dx = fabsf(x - a->x) - a->half_x;
    float dz = fabsf(z - a->z) - a->half_z;
    return dx <= margin && dz <= margin && (dx >= -margin || dz >= -margin);
}

/* Returns the area to preload and keeps the previous one through a turn
 * back across the same edge. Never retain terrain across a world change. */
static inline int field_scroll_update(FieldScroll *s, int course, int scene, float x, float z) {
    int current = -1;
    for (unsigned i = 0; i < sizeof field_areas / sizeof *field_areas; ++i) {
        if (field_areas[i].course == course && field_areas[i].scene == scene) {
            current = (int)i;
            break;
        }
    }
    if (current < 0 || !field_scroll_near(&field_areas[current], x, z, 10.f)) {
        field_scroll_reset(s);
        return -1;
    }
    if (current != s->current) {
        s->outgoing = s->current;
        s->remaining = FIELD_SCROLL_HOLD;
        s->current = current;
        s->primed = 0;
    }
    if (s->outgoing >= 0) {
        const FieldArea *old = &field_areas[s->outgoing];
        if (s->remaining <= 0 || old->course != course || !field_scroll_near(old, x, z, 10.f))
            s->outgoing = -1;
        else
            --s->remaining;
    }
    /* Release at ten units, not the five-unit activation line. */
    if (field_scroll_near(&field_areas[current], x, z, 5.f)) s->primed = 1;
    return s->primed ? current : -1;
}
#endif
