#include <assert.h>
#include <stdio.h>
#include "../field_scroll.h"

int main(void) {
    FieldScroll s;
    field_scroll_reset(&s);
    /* FieldLight18 -> FieldLight21, west edge at x = -32. */
    assert(field_scroll_update(&s, 0, 17, 0, 16) == -1);
    int src = field_scroll_update(&s, 0, 17, -28, 16);
    assert(src >= 0 && field_areas[src].scene == 17);
    assert(field_scroll_update(&s, 0, 17, -26, 16) == src);
    int dest = field_scroll_update(&s, 0, 20, -33, 16);
    assert(dest >= 0 && field_areas[dest].scene == 20 && s.outgoing == src);
    assert(field_scroll_update(&s, 0, 17, -31, 16) == src && s.outgoing == dest);
    field_scroll_update(&s, 1, 17, -31, 16);
    assert(s.outgoing == -1);
    assert(field_scroll_update(&s, 1, 17, 1000, 1000) == -1 && s.current == -1);
    assert(field_scroll_update(&s, 0, 33, 0, 0) == -1);
    int tested = 0;
    for (const FieldArea *a = field_areas; a < field_areas + sizeof field_areas / sizeof *field_areas; a++)
        for (const FieldArea *b = field_areas; b < field_areas + sizeof field_areas / sizeof *field_areas; b++) {
            if (a->course != b->course || a == b) continue;
            float l = fmaxf(a->x-a->half_x,b->x-b->half_x), r = fminf(a->x+a->half_x,b->x+b->half_x);
            float t = fmaxf(a->z-a->half_z,b->z-b->half_z), u = fminf(a->z+a->half_z,b->z+b->half_z);
            if (!((l == r && t < u) || (t == u && l < r))) continue;
            float x = (l+r)/2, z = (t+u)/2;
            field_scroll_reset(&s);
            int old = field_scroll_update(&s, a->course, a->scene, x, z);
            assert(old >= 0 && &field_areas[old] == a);
            for (int i = 0; i < FIELD_SCROLL_HOLD; ++i) {
                int cur = field_scroll_update(&s, b->course, b->scene, x, z);
                assert(cur >= 0 && &field_areas[cur] == b && s.outgoing == old);
            }
            field_scroll_update(&s, b->course, b->scene, x, z);
            assert(s.outgoing == -1);
            field_scroll_update(&s, b->course, b->scene, b->x, b->z);
            assert(s.current == -1);
            tested++;
        }
    assert(tested > 0);
    printf("Passed %d directed field boundaries, reversal, expiry and reset\n", tested);
}
