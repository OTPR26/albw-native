#pragma once
#include <stdint.h>

typedef struct {
    int16_t x, y, w, h;
    uint32_t pane;
} AlbwHit;

enum { HIT_CAP = 96 };
uint32_t albw_touch_page(void);
int albw_pane_rect(uint32_t pane, AlbwHit *out);
int albw_hits(uint32_t page, AlbwHit *out);
int albw_aim(const AlbwHit *hits, int index, int *x, int *y);
int albw_hits_slide_off(int *x, int *y);
typedef struct {
    uint32_t from, to;
    int dx, dy;
} AlbwMove;

int albw_neighbor(const AlbwHit *hits, int n, int index, int dx, int dy, AlbwMove *last);
