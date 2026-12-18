/* Host test for native/platform/layout.c: layout.cfg round trip and which windows remember their
 * size / position (window_size / window_pos).
 *   clang -m32|-m64 -std=gnu11 -Wall -Wextra -Werror native/platform/layout.c \
 *         native/platform/test/layout_test.c -o layout_test && ./layout_test
 * (tools/run_host_tests.sh runs it.) */
#include "../layout.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_fail;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); g_fail++; } } while (0)

/* the user's layout.cfg that came back as a default-sized two-screen window on every start:
 * single-screen mode (one joined window) with the top window's size and position saved */
static void user_cfg(LayoutConfig *c) {
    layout_defaults(c);
    c->separate = 0;
    c->single_screen = 1;
    c->widescreen = 1;
    c->ss_start = 0;
    c->render_scale = 8;
    c->custom_front = 1;
    c->vsync = LAYOUT_VSYNC_OFF;
    c->frame_rate = 120;
    c->fullscreen = 1;
    c->brightness = 120;
    c->language = 6;
    c->rumble_low_hp = 1;
    c->window[LAYOUT_SCREEN_TOP] = (LayoutWindowGeom){40, 90, 2880, 1620, 1, 1};
    c->window[LAYOUT_SCREEN_BOTTOM] = (LayoutWindowGeom){2970, 90, 800, 600, 1, 1};
}

static void check_same(const LayoutConfig *a, const LayoutConfig *b) {
    CHECK(a->separate == b->separate);
    CHECK(a->single_screen == b->single_screen);
    CHECK(a->widescreen == b->widescreen);
    CHECK(a->ss_start == b->ss_start);
    CHECK(a->render_scale == b->render_scale);
    CHECK(a->custom_front == b->custom_front);
    CHECK(a->vsync == b->vsync);
    CHECK(a->frame_rate == b->frame_rate);
    CHECK(a->fullscreen == b->fullscreen);
    CHECK(a->brightness == b->brightness);
    CHECK(a->language == b->language);
    CHECK(a->rumble_low_hp == b->rumble_low_hp);
    for (int s = 0; s < 2; s++) CHECK(!memcmp(&a->window[s], &b->window[s], sizeof a->window[s]));
}

static void test_geom_tracked(void) {
    LayoutConfig c;
    layout_defaults(&c);
    /* separate windows: each screen's window has its own geometry */
    CHECK(layout_window_geom_tracked(&c, 1, LAYOUT_SCREEN_TOP));
    CHECK(layout_window_geom_tracked(&c, 1, LAYOUT_SCREEN_BOTTOM));
    /* joined two-screen window: not saved (as before) */
    CHECK(!layout_window_geom_tracked(&c, 0, LAYOUT_SCREEN_TOP));
    CHECK(!layout_window_geom_tracked(&c, 0, LAYOUT_SCREEN_BOTTOM));
    /* single-screen mode: the one window shows the top screen and uses (and keeps) the top window's
     * geometry, as turning the mode on at run time already does (plat_single_screen_set) */
    c.single_screen = 1;
    CHECK(layout_window_geom_tracked(&c, 0, LAYOUT_SCREEN_TOP));
    CHECK(!layout_window_geom_tracked(&c, 0, LAYOUT_SCREEN_BOTTOM));
    c.show_bottom = 1;   /* the bottom screen is drawn over the top one: still the same window */
    CHECK(layout_window_geom_tracked(&c, 0, LAYOUT_SCREEN_TOP));
    CHECK(!layout_window_geom_tracked(&c, 0, LAYOUT_SCREEN_BOTTOM));
    CHECK(!layout_window_geom_tracked(&c, 0, 2));
    CHECK(!layout_window_geom_tracked(&c, 1, -1));
}

static void test_round_trip(const char *dir) {
    char path[512];
    snprintf(path, sizeof path, "%s/cfg/albw-port/layout.cfg", dir);   /* folders created by layout_save */
    LayoutConfig c, d;
    user_cfg(&c);
    CHECK(layout_save(&c, path) == 0);
    CHECK(layout_load(&d, path) == 0);
    check_same(&c, &d);
    /* a second save replaces the existing file (rename over it) */
    c.render_scale = 4;
    c.fullscreen = 0;
    c.rumble_low_hp = 0;
    c.window[LAYOUT_SCREEN_TOP].w = 1920;
    c.window[LAYOUT_SCREEN_TOP].h = 1080;
    CHECK(layout_save(&c, path) == 0);
    CHECK(layout_load(&d, path) == 0);
    check_same(&c, &d);
    /* fullscreen and rumble_low_hp also accept "on" / "off" keywords */
    {
        char fpath[512];
        snprintf(fpath, sizeof fpath, "%s/fs_kw.cfg", dir);
        FILE *fp = fopen(fpath, "w");
        CHECK(fp != NULL);
        if (fp) { fputs("fullscreen on\nrumble_low_hp on\n", fp); fclose(fp); }
        CHECK(layout_load(&d, fpath) == 0 && d.fullscreen == 1 && d.rumble_low_hp == 1);
        fp = fopen(fpath, "w");
        CHECK(fp != NULL);
        if (fp) { fputs("fullscreen off\nrumble_low_hp off\n", fp); fclose(fp); }
        CHECK(layout_load(&d, fpath) == 0 && d.fullscreen == 0 && d.rumble_low_hp == 0);
        fp = fopen(fpath, "w");
        CHECK(fp != NULL);
        if (fp) { fputs("rumble_low_hp 1\n", fp); fclose(fp); }
        CHECK(layout_load(&d, fpath) == 0 && d.rumble_low_hp == 1);
        fp = fopen(fpath, "w");
        CHECK(fp != NULL);
        if (fp) { fputs("rumble_low_hp bogus\n", fp); fclose(fp); }
        CHECK(layout_load(&d, fpath) == 0 && d.rumble_low_hp == 0);
        fp = fopen(fpath, "w");
        CHECK(fp != NULL);
        if (fp) { fputs("rumble_low_hp -1\n", fp); fclose(fp); }
        CHECK(layout_load(&d, fpath) == 0 && d.rumble_low_hp == 0);
        fp = fopen(fpath, "w");
        CHECK(fp != NULL);
        if (fp) { fputs("rumble_low_hp 2\n", fp); fclose(fp); }
        CHECK(layout_load(&d, fpath) == 0 && d.rumble_low_hp == 0);
        fp = fopen(fpath, "w");
        CHECK(fp != NULL);
        if (fp) { fputs("rumble_low_hp 1\nrumble_low_hp -1\nrumble_low_hp 2\nrumble_low_hp bogus\n", fp); fclose(fp); }
        CHECK(layout_load(&d, fpath) == 0 && d.rumble_low_hp == 1);
    }
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    CHECK(access(tmp, F_OK) != 0);   /* no temp file left */
}

/* the quality-of-life keys: background pause / mute / input, colour vision, volume, audio device
 * (a name with spaces), controller light; defaults when missing */
static void test_qol_keys(const char *dir) {
    char path[512];
    snprintf(path, sizeof path, "%s/qol.cfg", dir);
    LayoutConfig c, d;
    layout_defaults(&c);
    CHECK(c.bg_pause == 0 && c.bg_mute == 0 && c.bg_input == 0 && c.cvd == LAYOUT_CVD_OFF);
    CHECK(c.volume == 100 && c.audio_device[0] == 0 && c.gamepad_led == 0);
    c.bg_pause = c.bg_mute = c.bg_input = 1;
    c.cvd = LAYOUT_CVD_DEUTAN;
    c.volume = 35;
    c.gamepad_led = 1;
    snprintf(c.audio_device, sizeof c.audio_device, "Speakers (Realtek(R) Audio)  ");
    CHECK(layout_save(&c, path) == 0);
    CHECK(layout_load(&d, path) == 0);
    CHECK(d.bg_pause == 1 && d.bg_mute == 1 && d.bg_input == 1 && d.gamepad_led == 1);
    CHECK(d.cvd == LAYOUT_CVD_DEUTAN && d.volume == 35);
    CHECK(!strcmp(d.audio_device, "Speakers (Realtek(R) Audio)"));   /* trailing blanks dropped */
    for (int i = 0; i < LAYOUT_CVD_COUNT; i++) {
        c.cvd = i;
        CHECK(layout_save(&c, path) == 0 && layout_load(&d, path) == 0 && d.cvd == i);
    }
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (!f) return;
    fputs("volume 250\ncolor_vision bogus\nbackground_pause on\naudio_device\n", f);
    fclose(f);
    CHECK(layout_load(&d, path) == 0);
    CHECK(d.volume == 100 && d.cvd == LAYOUT_CVD_OFF && d.bg_pause == 1);
    f = fopen(path, "w");
    if (f) { fputs("volume -3\n", f); fclose(f); }
    CHECK(layout_load(&d, path) == 0 && d.volume == 0);
    /* duplicate-name audio device key (" (2)") persists cleanly through layout.cfg */
    layout_defaults(&c);
    snprintf(c.audio_device, sizeof c.audio_device, "USB Audio Device (2)");
    CHECK(layout_save(&c, path) == 0 && layout_load(&d, path) == 0 && !strcmp(d.audio_device, "USB Audio Device (2)"));
    /* a name that would break the line-based file is not written: the default device instead */
    layout_defaults(&c);
    snprintf(c.audio_device, sizeof c.audio_device, "bad#name");
    CHECK(layout_save(&c, path) == 0 && layout_load(&d, path) == 0 && d.audio_device[0] == 0);
}

/* frame_rate 60 | 120 (Esc > Display > Frame rate): 60 by default and for anything else, saved and read back */
static void test_frame_rate(const char *dir) {
    char path[512];
    snprintf(path, sizeof path, "%s/fr.cfg", dir);
    LayoutConfig c, d;
    layout_defaults(&c);
    CHECK(c.frame_rate == 60);
    c.frame_rate = 120;
    CHECK(layout_save(&c, path) == 0 && layout_load(&d, path) == 0 && d.frame_rate == 120);
    c.frame_rate = 60;
    CHECK(layout_save(&c, path) == 0 && layout_load(&d, path) == 0 && d.frame_rate == 60);
    /* an out-of-range value in memory is written as 60 */
    c.frame_rate = 144;
    CHECK(layout_save(&c, path) == 0 && layout_load(&d, path) == 0 && d.frame_rate == 60);
    /* the file says frame_rate (the written key) */
    c.frame_rate = 120;
    CHECK(layout_save(&c, path) == 0);
    FILE *f = fopen(path, "r");
    CHECK(f != NULL);
    int seen = 0;
    char line[256];
    while (f && fgets(line, sizeof line, f)) seen += !strcmp(line, "frame_rate 120\n");
    if (f) fclose(f);
    CHECK(seen == 1);
    /* values other than 60 / 120 keep the default (144 is cut, D8; no match / unlocked yet) */
    static const char *const bad[] = {"frame_rate 144\n", "frame_rate 0\n", "frame_rate -120\n", "frame_rate fast\n",
                                      "frame_rate 120abc\n", "frame_rate\n", "frame_rate 1200\n"};
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
        f = fopen(path, "w");
        CHECK(f != NULL);
        if (!f) return;
        fputs(bad[i], f);
        fclose(f);
        CHECK(layout_load(&d, path) == 0 && d.frame_rate == 60);
    }
    f = fopen(path, "w");
    CHECK(f != NULL);
    if (!f) return;
    fputs("frame_rate 120\n", f);
    fclose(f);
    CHECK(layout_load(&d, path) == 0 && d.frame_rate == 120);
}

/* a layout.cfg from a build without the vsync key: everything else is read, vsync stays auto */
static void test_old_file(const char *dir) {
    char path[512];
    snprintf(path, sizeof path, "%s/old.cfg", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (!f) return;
    fputs("windows joined\nrender_scale 8\nsingle_screen 1\nwidescreen 1\n"
          "window_size top 2880 1620\nwindow_pos top 40 90\n", f);
    fclose(f);
    LayoutConfig c;
    CHECK(layout_load(&c, path) == 0);
    CHECK(c.separate == 0 && c.render_scale == 8 && c.single_screen == 1 && c.widescreen == 1);
    CHECK(c.vsync == LAYOUT_VSYNC_AUTO);
    CHECK(c.frame_rate == 60);   /* a file from before frame_rate: 60 */
    CHECK(c.fullscreen == 0);
    CHECK(c.rumble_low_hp == 0);
    CHECK(c.window[0].has_size && c.window[0].w == 2880 && c.window[0].h == 1620);
    CHECK(c.window[0].has_pos && c.window[0].x == 40 && c.window[0].y == 90);
    CHECK(layout_window_geom_tracked(&c, 0, LAYOUT_SCREEN_TOP));
}

static void test_file_select(void) {
    LayoutConfig c = {0};
    int original_width = layout_top_w();
    layout_set_top_w(LAYOUT_WIDE_TOP_W);
    c.single_screen = c.show_bottom = c.widescreen = 1;
    Layout l;
    layout_compute(&c, 1920, 1080, &l);
    LayoutRect normal = l.r[LAYOUT_SCREEN_BOTTOM];
    layout_file_select(&l);
    LayoutRect t = l.r[LAYOUT_SCREEN_TOP], b = l.r[LAYOUT_SCREEN_BOTTOM];
    CHECK(b.x == t.x + 54 && b.y > t.y);
    CHECK(b.y + b.h == t.y + 806);
    CHECK(b.x + b.w < t.x + t.w / 2);
    CHECK(b.w == 720 && b.h == 540);
    int x, y;
    CHECK(layout_to_screen(&l, LAYOUT_SCREEN_BOTTOM, b.x + b.w / 2, b.y + b.h / 2, &x, &y));
    CHECK(x == 160 && y == 120);
    CHECK(!layout_to_screen(&l, LAYOUT_SCREEN_BOTTOM, 960, 920, &x, &y));
    layout_compute(&c, 1920, 1080, &l);
    CHECK(l.r[LAYOUT_SCREEN_BOTTOM].h == normal.h && normal.h > b.h);
    layout_set_top_w(400);
    layout_compute(&c, 1000, 800, &l);
    layout_file_select(&l);
    CHECK(l.r[LAYOUT_SCREEN_BOTTOM].x == 30);
    CHECK(l.r[LAYOUT_SCREEN_BOTTOM].y + l.r[LAYOUT_SCREEN_BOTTOM].h == 548);
    layout_set_top_w(original_width);
}

/* the Esc menu's language choice (menu.c MI_LANG): the American ROM has no German, Italian or Arabic text, so the
 * cycle skips them there; a choice already in layout.cfg (German from the European ROM) still steps on */
static void test_language_cycle(void) {
    for (int l = 0; l < 9; l++) CHECK(layout_language_available(l, 0));
    for (int l = 0; l < 9; l++) CHECK(layout_language_available(l, 1) == (l != 3 && l != 4 && l != 6));
    CHECK(!layout_language_available(9, 0) && !layout_language_available(-1, 1));
    CHECK(layout_language_next(2, 1, 0) == 3);    /* European ROM: French -> German, as before */
    CHECK(layout_language_next(6, 1, 0) == 7);    /* Arabic -> Portuguese -> Chinese -> System */
    CHECK(layout_language_next(7, 1, 0) == 8);
    CHECK(layout_language_next(8, 1, 0) == 0);
    CHECK(layout_language_next(0, -1, 0) == 8);
    CHECK(layout_language_next(2, 1, 1) == 5);    /* American ROM: French -> Spanish */
    CHECK(layout_language_next(5, 1, 1) == 7);    /* Spanish -> Portuguese (no Arabic) */
    CHECK(layout_language_next(8, 1, 1) == 0);
    CHECK(layout_language_next(0, -1, 1) == 8);
    CHECK(layout_language_next(7, -1, 1) == 5);
    CHECK(layout_language_next(5, -1, 1) == 2);
    CHECK(layout_language_next(3, 1, 1) == 5);    /* German in layout.cfg: on to Spanish / back to French */
    CHECK(layout_language_next(3, -1, 1) == 2);
    CHECK(layout_language_next(6, 1, 1) == 7);
}

int main(void) {
    test_file_select();
    char dir[] = "/tmp/albw_layout_test.XXXXXX";
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 1; }
    test_geom_tracked();
    test_round_trip(dir);
    test_old_file(dir);
    test_qol_keys(dir);
    test_frame_rate(dir);
    test_language_cycle();
    char cmd[600];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd)) fprintf(stderr, "warning: could not remove %s\n", dir);
    if (g_fail) { fprintf(stderr, "layout_test: %d check(s) failed\n", g_fail); return 1; }
    printf("layout_test: ok (%d-bit)\n", (int)(sizeof(void *) * 8));
    return 0;
}
