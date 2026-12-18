/* The SDL and platform.c parts platform/vpad.c needs, so a host test can #include the real vpad.c after
 * this (vpad_test.c, ui_reach_test.c). Test state: t_pads (controllers), t_s2 (second display), t_overlay
 * (R3 bottom menu open), t_ww x t_wh (window); plat_layout_update() redoes the layout as platform.c does. */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "layout.h"
#include "platform.h"
#include "ui_layout.h"

/* ------------------------------------------------------------------ the SDL parts vpad.c uses */
typedef uint64_t SDL_FingerID;
typedef struct SDL_Window SDL_Window;
enum { SDL_EVENT_KEY_DOWN = 0x300, SDL_EVENT_FINGER_DOWN = 0x700, SDL_EVENT_FINGER_UP, SDL_EVENT_FINGER_MOTION,
       SDL_EVENT_FINGER_CANCELED };
#define SDLK_AC_BACK 0x4000011au
typedef union {
    uint32_t type;
    struct { uint32_t type; uint32_t key; } key;
    struct { uint32_t type; SDL_FingerID fingerID; float x, y; } tfinger;   /* x, y: 0..1 of the window */
} SDL_Event;
static SDL_Window *win;   /* none: vpad_portrait_both() goes by the size vpad_layout was given */
static bool SDL_GetWindowSizeInPixels(SDL_Window *w, int *ww, int *wh) { (void)w; (void)ww; (void)wh; return false; }

/* ------------------------------------------------------------------ platform.c state and helpers */
static LayoutConfig g_layout_cfg;
static Layout g_layout;
static int t_pads, t_s2, t_overlay;   /* controllers connected, second display, R3 bottom menu open */
static int t_ww, t_wh;
static int input_pad_count(void) { return t_pads; }
static int s2_active(void) { return t_s2; }
static void vpad_layout(int ww, int wh, Layout *l);
/* platform.c plat_layout_update (Android): the screens (the R3 bottom menu's overlay_layout while it is
 * open), a second display, then the on-screen controls */
static void plat_layout_update(void) {
    LayoutConfig c = g_layout_cfg;
    if (t_overlay) c.single_screen = c.show_bottom = 1;
    layout_compute(&c, t_ww, t_wh, &g_layout);
    if (s2_active()) layout_compute_single(&g_layout_cfg, SCREEN_TOP, t_ww, t_wh, &g_layout);
    vpad_layout(t_ww, t_wh, &g_layout);
}

/* ------------------------------------------------------------------ menu.c / ui_draw.c */
typedef struct { float r, g, b, a; } UiCol;
static int g_ui_touch_seen;
static UiHitResult menu_touch_hit_norm(float nx, float ny, int *item) { (void)nx; (void)ny; *item = -1; return (UiHitResult){0}; }
static void menu_touch_slider_norm(int row, float nx) { (void)row; (void)nx; }
static void menu_touch_scroll_px(float dy) { (void)dy; }
static void menu_touch_click_norm(float nx, float ny, int secondary) { (void)nx; (void)ny; (void)secondary; }
/* drawing (text metrics: the real ui_layout.c): the rounded boxes vpad_draw fills (their fill alpha) and the
 * labels it writes (their size) */
static struct { UiRect r; float a; } t_box[32];
static struct { char s[16]; float px; } t_text[32];
static int t_nbox, t_ntext;
static int ui_begin(int w, int h) { (void)w; (void)h; t_nbox = t_ntext = 0; return 1; }
static void ui_end(void) {}
static void ui_circle(float cx, float cy, float r, UiCol c) { (void)cx; (void)cy; (void)r; (void)c; }
static void ui_circle_ring(float cx, float cy, float r, float w, UiCol c) { (void)cx; (void)cy; (void)r; (void)w; (void)c; }
static void ui_round_rect(UiRect r, float rad, UiCol c) {
    (void)rad;
    if (t_nbox < 32) t_box[t_nbox].r = r, t_box[t_nbox++].a = c.a;
}
static void ui_round_rect_outline(UiRect r, float rad, float w, UiCol c) { (void)r; (void)rad; (void)w; (void)c; }
static void ui_text_halo(float x, float y, float px, UiCol c, const char *s) {
    (void)x; (void)y; (void)c;
    if (t_ntext < 32) snprintf(t_text[t_ntext].s, sizeof t_text[t_ntext].s, "%s", s), t_text[t_ntext++].px = px;
}
