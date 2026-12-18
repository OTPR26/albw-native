/* Android on-screen controls (platform/vpad.c, #included here the way platform.c does, after a small SDL /
 * platform shim): the SCREEN button of single-screen landscape mode (PR #133, finding A3). Start no longer
 * flips to the bottom screen, so without it a touch-only player could not reach the bottom screen at all.
 *
 * Runs the real vpad_layout / vp_hit / vpad_event / vpad_draw, layout.c's layout_compute and platform.c's
 * ss_screen_flips (ALBW_SSFLIP_BLOCK, extracted by tools/run_host_tests.sh, which also checks that plat_poll
 * hands vpad_screen_tap() to in.screen before that decision). Built with -Inative/platform -I<ssflip_block.inc>. */
#include "vpad_shim.inc"
#include "vpad.c"
#include "ssflip_block.inc"   /* ss_screen_flips */

/* ------------------------------------------------------------------ the test */
static int failures;
static char t_case[96];
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "vpad_test: %s:%d [%s]: %s\n", __FILE__, __LINE__, t_case, #c); failures++; } } while (0)

static int t_title_ui, t_ss_front;
/* plat_poll after the events (Android): the on-screen SCREEN button is the SCREEN binding (in.screen), and in
 * single-screen mode it flips the shown screen when ss_screen_flips says so (plat_single_screen_flip), else it
 * goes on to the bottom menu (albw_menu_input). Returns in.screen as the bottom menu would get it. */
static int poll_screen(void) {
    int screen = 0;
    if (vpad_screen_tap()) screen = 1;
    int ss_active = g_layout_cfg.single_screen && !s2_active() && !vpad_portrait_both();
    if (screen && ss_active && ss_screen_flips(t_title_ui, 0, g_layout_cfg.show_bottom, t_ss_front, t_overlay)) {
        g_layout_cfg.show_bottom ^= 1;
        t_ss_front = 0;
        plat_layout_update();
        if (!t_title_ui) screen = 0;
    }
    return screen;
}

static SDL_FingerID t_finger = 1;
static void finger(uint32_t type, SDL_FingerID id, float x, float y) {
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.tfinger.type = type;
    e.tfinger.fingerID = id;
    e.tfinger.x = x / (float)t_ww;
    e.tfinger.y = y / (float)t_wh;
    CHECK(vpad_event(&e) == 1);
}

static int find_btn(const char *label) {
    for (int i = 0; i < vp_nbtn; i++)
        if (!strcmp(vp_btn[i].label, label)) return i;
    return -1;
}

/* a finger down and up at (x, y), then plat_poll's SCREEN step; *keys: the game keys while it was down */
static int tap(float x, float y, uint32_t *keys, int *menu) {
    SDL_FingerID id = t_finger++;
    finger(SDL_EVENT_FINGER_DOWN, id, x, y);
    *keys = vpad_keys();
    finger(SDL_EVENT_FINGER_UP, id, x, y);
    *menu = vpad_menu_tap();
    return poll_screen();
}

static UiRect btn_rect(const VBtn *b) { return (UiRect){b->x - b->w / 2, b->y - b->h / 2, b->w, b->h}; }
static int rects_apart(UiRect a, UiRect b) {
    return a.x + a.w <= b.x || b.x + b.w <= a.x || a.y + a.h <= b.y || b.y + b.h <= a.y;
}
/* distance from (cx, cy) to the rectangle (0 inside) */
static float rect_dist(UiRect r, float cx, float cy) {
    float dx = fmaxf(fmaxf(r.x - cx, 0), cx - (r.x + r.w)), dy = fmaxf(fmaxf(r.y - cy, 0), cy - (r.y + r.h));
    return hypotf(dx, dy);
}

static void setup(int ww, int wh, int single, int show_bottom) {
    layout_defaults(&g_layout_cfg);
    g_layout_cfg.touch_controls = LAYOUT_TOUCH_ON;
    g_layout_cfg.single_screen = single;
    g_layout_cfg.show_bottom = show_bottom;
    t_pads = t_s2 = t_overlay = 0;
    t_title_ui = t_ss_front = 0;
    t_ww = ww, t_wh = wh;
    vp_nf = 0;
    vpad_screen_tap();
    vpad_menu_tap();
    plat_layout_update();
}

/* the SCREEN button where it applies: inside the window, clear of every other control and of the bottom
 * screen (a finger there is the stylus, which vp_hit tries first), and each control's own centre still
 * reaches that control */
static void check_place(void) {
    int s = find_btn("SCREEN");
    CHECK(s >= 0);
    if (s < 0) return;
    const VBtn *b = &vp_btn[s];
    UiRect r = btn_rect(b);
    CHECK(r.x >= 0 && r.y >= 0 && r.x + r.w <= t_ww && r.y + r.h <= t_wh);
    CHECK(r.w >= 0.04f * t_ww && r.h >= 0.06f * t_wh);   /* a target a thumb can find */
    for (int i = 0; i < vp_nbtn; i++) {
        if (i == s) continue;
        const VBtn *o = &vp_btn[i];
        if (o->round) CHECK(rect_dist(r, o->x, o->y) > o->w / 2);
        else CHECK(rects_apart(r, btn_rect(o)));
        CHECK(vp_hit(o->x, o->y, 1) == i);
    }
    CHECK(vp_pr > 0 && rect_dist(r, vp_px, vp_py) > vp_pr * 1.35f);   /* the circle pad's touch area */
    if (g_layout.visible[SCREEN_BOTTOM]) {
        const LayoutRect *bt = &g_layout.r[SCREEN_BOTTOM];
        CHECK(rects_apart(r, (UiRect){bt->x, bt->y, bt->w, bt->h}));
    }
    CHECK(vp_hit(b->x, b->y, 1) == s);
}

/* SCREEN drawn like the other buttons: a rounded box with the idle alpha of L / R / SELECT / START (lit like
 * them while a finger holds it) and its label at a size no smaller than SELECT's */
static void check_draw(void) {
    int s = find_btn("SCREEN"), sel = find_btn("SELECT");
    if (s < 0 || sel < 0) { CHECK(s >= 0 && sel >= 0); return; }
    float idle = -1, held = -1, sel_a = -1, scr_px = -1, sel_px = -1;
    vpad_draw();
    for (int i = 0; i < t_nbox; i++) {
        if (fabsf(t_box[i].r.x - btn_rect(&vp_btn[s]).x) < 0.01f && fabsf(t_box[i].r.y - btn_rect(&vp_btn[s]).y) < 0.01f) idle = t_box[i].a;
        if (fabsf(t_box[i].r.x - btn_rect(&vp_btn[sel]).x) < 0.01f && fabsf(t_box[i].r.y - btn_rect(&vp_btn[sel]).y) < 0.01f) sel_a = t_box[i].a;
    }
    for (int i = 0; i < t_ntext; i++) {
        if (!strcmp(t_text[i].s, "SCREEN")) scr_px = t_text[i].px;
        if (!strcmp(t_text[i].s, "SELECT")) sel_px = t_text[i].px;
    }
    CHECK(idle > 0 && idle == sel_a);
    CHECK(scr_px > 0 && scr_px >= sel_px - 0.01f);
    SDL_FingerID id = t_finger++;
    finger(SDL_EVENT_FINGER_DOWN, id, vp_btn[s].x, vp_btn[s].y);
    vpad_draw();
    for (int i = 0; i < t_nbox; i++)
        if (fabsf(t_box[i].r.x - btn_rect(&vp_btn[s]).x) < 0.01f && fabsf(t_box[i].r.y - btn_rect(&vp_btn[s]).y) < 0.01f) held = t_box[i].a;
    CHECK(held > idle);
    finger(SDL_EVENT_FINGER_UP, id, vp_btn[s].x, vp_btn[s].y);
    vpad_screen_tap();
}

/* a finger that slides onto SCREEN from another button neither fires it nor lights it (review nit 2) */
static void check_slide(void) {
    int s = find_btn("SCREEN"), r = find_btn("R");
    if (s < 0 || r < 0) { CHECK(s >= 0 && r >= 0); return; }
    SDL_FingerID id = t_finger++;
    finger(SDL_EVENT_FINGER_DOWN, id, vp_btn[r].x, vp_btn[r].y);
    CHECK(vpad_keys() == KEY_R);
    finger(SDL_EVENT_FINGER_MOTION, id, vp_btn[s].x, vp_btn[s].y);
    CHECK(vpad_keys() == 0);
    float lit = -1, idle = -1;
    vpad_draw();
    for (int i = 0; i < t_nbox; i++) {
        UiRect br = btn_rect(&vp_btn[s]), bl = btn_rect(&vp_btn[find_btn("L")]);
        if (fabsf(t_box[i].r.x - br.x) < 0.01f && fabsf(t_box[i].r.y - br.y) < 0.01f) lit = t_box[i].a;
        if (fabsf(t_box[i].r.x - bl.x) < 0.01f && fabsf(t_box[i].r.y - bl.y) < 0.01f) idle = t_box[i].a;
    }
    CHECK(lit > 0 && lit == idle);
    finger(SDL_EVENT_FINGER_UP, id, vp_btn[s].x, vp_btn[s].y);
    CHECK(vpad_screen_tap() == 0);
}

/* a held button stays the same button when SCREEN comes or goes under it (the layout is redone every poll,
 * fingers keep a button index): a second display connecting or going, single-screen mode turned on (review
 * nit 1) */
static void check_held_across(int single0, int s2_0, int single1, int s2_1) {
    static const char *const names[] = {"L", "R", "A", "B", "X", "Y", "SELECT", "START", "MENU"};
    for (size_t n = 0; n < sizeof names / sizeof names[0]; n++) {
        g_layout_cfg.single_screen = single0;
        t_s2 = s2_0;
        vp_nf = 0;
        plat_layout_update();
        int b = find_btn(names[n]);
        CHECK(b >= 0);
        if (b < 0) continue;
        uint32_t key = vp_btn[b].key;
        SDL_FingerID id = t_finger++;
        finger(SDL_EVENT_FINGER_DOWN, id, vp_btn[b].x, vp_btn[b].y);
        CHECK(vpad_keys() == key);
        g_layout_cfg.single_screen = single1;
        t_s2 = s2_1;
        plat_layout_update();
        CHECK(vpad_keys() == key);
        CHECK(vp_f[0].what >= 0 && vp_f[0].what < vp_nbtn && !strcmp(vp_btn[vp_f[0].what].label, names[n]));
        finger(SDL_EVENT_FINGER_UP, id, 0, 0);
        vpad_menu_tap();
        vpad_screen_tap();
    }
    t_s2 = 0;
}

static int tap_screen(uint32_t *keys, int *menu) {
    int s = find_btn("SCREEN");
    CHECK(s >= 0);
    if (s < 0) return -1;
    return tap(vp_btn[s].x, vp_btn[s].y, keys, menu);
}

int main(void) {
    /* landscape phones (16:9, 19.5:9, 20:9, also at low resolutions) and tablets (4:3, 16:10) */
    static const struct { int w, h; const char *name; } sizes[] = {
        {1920, 1080, "16:9"}, {1280, 720, "16:9 720p"}, {2340, 1080, "19.5:9"}, {1560, 720, "19.5:9 720p"},
        {2400, 1080, "20:9"}, {1600, 720, "20:9 720p"}, {2048, 1536, "4:3"}, {1024, 768, "4:3 small"},
        {2560, 1600, "16:10"},
    };
    uint32_t keys;
    int menu, screen;
    unsetenv("ALBW_VPAD");
    for (size_t n = 0; n < sizeof sizes / sizeof sizes[0]; n++) {
        int ww = sizes[n].w, wh = sizes[n].h;

        /* placement, with the top screen up, a bottom screen up, and the R3 bottom menu open */
        for (int bottom = 0; bottom < 2; bottom++) {
            snprintf(t_case, sizeof t_case, "%s single-screen, %s screen up", sizes[n].name, bottom ? "bottom" : "top");
            setup(ww, wh, 1, bottom);
            check_place();
            check_draw();
            check_slide();
        }
        snprintf(t_case, sizeof t_case, "%s held button, SCREEN comes and goes", sizes[n].name);
        setup(ww, wh, 1, 0);
        check_held_across(1, 0, 1, 1);   /* a second display connects: SCREEN goes */
        check_held_across(1, 1, 1, 0);   /* ... and goes: SCREEN comes */
        check_held_across(0, 0, 1, 0);   /* single-screen mode turned on */
        check_held_across(1, 0, 0, 0);   /* ... and off */
        snprintf(t_case, sizeof t_case, "%s single-screen, bottom menu open", sizes[n].name);
        setup(ww, wh, 1, 0);
        t_overlay = 1;
        plat_layout_update();
        check_place();

        /* title / file select: a tap flips to the bottom screen and the next one back, pressing no game key */
        snprintf(t_case, sizeof t_case, "%s title: tap SCREEN twice", sizes[n].name);
        setup(ww, wh, 1, 0);
        t_title_ui = 1;
        screen = tap_screen(&keys, &menu);
        CHECK(g_layout_cfg.show_bottom == 1);
        CHECK(keys == 0 && menu == 0);
        CHECK(screen == 1);   /* as the binding's: at the title the bottom menu drops it (albw_menu_input) */
        check_place();        /* still in reach with the bottom screen up */
        screen = tap_screen(&keys, &menu);
        CHECK(g_layout_cfg.show_bottom == 0);
        CHECK(keys == 0 && menu == 0);

        /* field: a bottom screen shown by hand (Tab at the title, the Esc menu's preview) goes back to the top */
        snprintf(t_case, sizeof t_case, "%s field: bottom screen shown by hand", sizes[n].name);
        setup(ww, wh, 1, 1);
        screen = tap_screen(&keys, &menu);
        CHECK(g_layout_cfg.show_bottom == 0);
        CHECK(screen == 0);   /* consumed: it does not also open the bottom menu */
        CHECK(keys == 0 && menu == 0);

        /* field, top screen up: SCREEN opens the bottom menu, and with it open, closes it, as the binding does */
        snprintf(t_case, sizeof t_case, "%s field: bottom menu", sizes[n].name);
        setup(ww, wh, 1, 0);
        screen = tap_screen(&keys, &menu);
        CHECK(screen == 1 && g_layout_cfg.show_bottom == 0);
        t_overlay = 1;   /* albw_menu_input opened it */
        plat_layout_update();
        screen = tap_screen(&keys, &menu);
        CHECK(screen == 1 && g_layout_cfg.show_bottom == 0);
        CHECK(keys == 0 && menu == 0);

        /* the file-select switch owns the bottom screen: SCREEN leaves it to the game, as the binding does */
        snprintf(t_case, sizeof t_case, "%s field: file-select switch", sizes[n].name);
        setup(ww, wh, 1, 1);
        t_ss_front = 1;
        screen = tap_screen(&keys, &menu);
        CHECK(g_layout_cfg.show_bottom == 1 && screen == 1);

        /* MENU is still MENU (the two share no game key) */
        snprintf(t_case, sizeof t_case, "%s MENU", sizes[n].name);
        setup(ww, wh, 1, 0);
        int m = find_btn("MENU");
        CHECK(m >= 0);
        if (m >= 0) {
            screen = tap(vp_btn[m].x, vp_btn[m].y, &keys, &menu);
            CHECK(menu == 1 && screen == 0 && keys == 0 && g_layout_cfg.show_bottom == 0);
        }

        /* not where it does not apply: both screens shown (two-screen mode; a second display) */
        snprintf(t_case, sizeof t_case, "%s two screens", sizes[n].name);
        setup(ww, wh, 0, 0);
        CHECK(vp_nbtn > 0 && find_btn("SCREEN") < 0);
        snprintf(t_case, sizeof t_case, "%s single-screen, second display", sizes[n].name);
        setup(ww, wh, 1, 0);
        t_s2 = 1;
        plat_layout_update();
        CHECK(vp_nbtn > 0 && find_btn("SCREEN") < 0);
        /* the on-screen controls hidden (Off; Auto with a controller): nothing, and no tap flips */
        snprintf(t_case, sizeof t_case, "%s controls hidden", sizes[n].name);
        setup(ww, wh, 1, 0);
        int s = find_btn("SCREEN");
        float sx = s >= 0 ? vp_btn[s].x : 0, sy = s >= 0 ? vp_btn[s].y : 0;
        g_layout_cfg.touch_controls = LAYOUT_TOUCH_AUTO;
        t_pads = 1;
        plat_layout_update();
        CHECK(vp_nbtn == 0 && find_btn("SCREEN") < 0);
        screen = tap(sx, sy, &keys, &menu);
        CHECK(screen == 0 && g_layout_cfg.show_bottom == 0);
        g_layout_cfg.touch_controls = LAYOUT_TOUCH_OFF;
        t_pads = 0;
        plat_layout_update();
        CHECK(vp_nbtn == 0);
        setenv("ALBW_VPAD", "0", 1);
        g_layout_cfg.touch_controls = LAYOUT_TOUCH_ON;
        plat_layout_update();
        CHECK(vp_nbtn == 0);
        unsetenv("ALBW_VPAD");
    }
    /* portrait: both screens stacked under the controls' area overrides single-screen mode */
    static const int portrait[][2] = {{1080, 1920}, {1080, 2400}, {1536, 2048}};
    for (size_t n = 0; n < sizeof portrait / sizeof portrait[0]; n++) {
        snprintf(t_case, sizeof t_case, "portrait %dx%d single-screen", portrait[n][0], portrait[n][1]);
        setup(portrait[n][0], portrait[n][1], 1, 0);
        CHECK(vp_nbtn > 0 && find_btn("SCREEN") < 0);
        CHECK(vpad_portrait_both());
    }
    CHECK(g_ui_touch_seen == 0);   /* no event went to the Esc menu's touch handling */
    if (failures) {
        fprintf(stderr, "vpad_test: %d failed\n", failures);
        return 1;
    }
    puts("vpad_test: ok");
    return 0;
}
