/* Host unit tests for ui_layout.c (MTSDF unpacking, UTF-8, metrics, responsive workspace, hit-testing)
 * and new layout.c config keys (ui_scale, show_fps, menu_style).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "layout.h"
#include "menu_font.h"
#include "ui_layout.h"

static int g_fail;
#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_fail++; } } while (0)

static int rect_inside(UiRect inner, UiRect outer) {
    return inner.x >= outer.x - 0.5f && inner.y >= outer.y - 0.5f &&
           inner.x + inner.w <= outer.x + outer.w + 0.5f &&
           inner.y + inner.h <= outer.y + outer.h + 0.5f;
}

static int rects_disjoint(UiRect a, UiRect b) {
    if (a.w <= 0.0f || a.h <= 0.0f || b.w <= 0.0f || b.h <= 0.0f) return 1;
    return (a.x + a.w <= b.x + 0.5f) || (b.x + b.w <= a.x + 0.5f) ||
           (a.y + a.h <= b.y + 0.5f) || (b.y + b.h <= a.y + 0.5f);
}

static void test_font_and_typography(void) {
    uint8_t *rgba = (uint8_t *)calloc(1, MENU_FONT_RAW_BYTES);
    CHECK(rgba != NULL);
    CHECK(ui_font_decompress_rgba(rgba, MENU_FONT_RAW_BYTES) == 1);
    CHECK(ui_font_decompress_rgba(rgba, MENU_FONT_RAW_BYTES - 1) == 0);

    long nz = 0;
    for (int i = 0; i < MENU_FONT_RAW_BYTES; i++)
        if (rgba[i] != 0) nz++;
    CHECK(nz > 10000);
    free(rgba);

    /* UTF-8 decoding + fallback */
    const char *s = "A\xC3\xA9\xE2\x9C\x93\xFF!";
    CHECK(ui_utf8_next(&s) == 'A');
    CHECK(ui_utf8_next(&s) == 0xE9u);     /* Latin e-acute */
    CHECK(ui_utf8_next(&s) == 0x2713u);   /* checkmark */
    CHECK(ui_utf8_next(&s) == '?');       /* invalid byte falls back cleanly */
    CHECK(ui_utf8_next(&s) == '!');
    CHECK(ui_utf8_next(&s) == 0u);

    /* All 171 glyphs resolve without crash */
    CHECK(ui_font_glyph('A')->cp == 'A');
    CHECK(ui_font_glyph(0x2026u)->cp == 0x2026u);
    CHECK(ui_font_glyph(0x1F600u)->cp == '?');

    /* Tabular digits: uniform advance and zero inter-digit kerning */
    float tab = ui_font_tab_adv_em();
    CHECK(tab > 0.5f && tab < 0.8f);
    for (uint32_t d = '0'; d <= '9'; d++) {
        CHECK(fabsf(ui_font_glyph(d)->adv - tab) < 1e-5f);
        CHECK(fabsf(ui_font_kern(d, '1')) < 1e-6f);
        CHECK(fabsf(ui_font_kern('A', d)) < 1e-6f);
    }
    CHECK(fabsf(ui_text_width("000.0", 20.0f) - ui_text_width("111.1", 20.0f)) < 1e-3f);

    /* Real GPOS kerning pair exists for proportional Latin uppercase */
    CHECK(ui_font_kern('A', 'V') < -0.01f || ui_font_kern('T', 'o') < -0.01f);

    /* Wrapping respects max width */
    const char *para = "A Link Between Worlds native port workspace wraps clean prose onto lines.";
    UiWrapLines wl;
    ui_text_wrap(para, 16.0f, 180.0f, &wl);
    CHECK(wl.line_count >= 2);
    for (int i = 0; i < wl.line_count; i++)
        CHECK(wl.width[i] <= 180.5f);

    /* Bounded UTF-8 & surrogate / out-of-range scalar checks (exact heap allocations for ASan) */
    {
        char *b1 = (char *)malloc(1);
        CHECK(b1 != NULL);
        if (b1) {
            b1[0] = (char)0xC3;
            const char *p = b1;
            CHECK(ui_utf8_next_n(&p, b1 + 1) == 0x3Fu && p == b1 + 1);
            CHECK(ui_utf8_next_n(&p, b1 + 1) == 0u);
            CHECK(fabsf(ui_text_width_n(b1, 1, 16.0f) - ui_text_width("?", 16.0f)) < 1e-4f);
            free(b1);
        }
        char *b2 = (char *)malloc(2);
        CHECK(b2 != NULL);
        if (b2) {
            b2[0] = (char)0xE2; b2[1] = (char)0x9C;
            const char *p = b2;
            CHECK(ui_utf8_next_n(&p, b2 + 2) == 0x3Fu && p == b2 + 1);
            CHECK(ui_utf8_next_n(&p, b2 + 2) == 0x3Fu && p == b2 + 2);
            CHECK(fabsf(ui_text_width_n(b2, 2, 16.0f) - ui_text_width("??", 16.0f)) < 1e-4f);
            free(b2);
        }
        char *b3 = (char *)malloc(3);
        CHECK(b3 != NULL);
        if (b3) {
            b3[0] = (char)0xF0; b3[1] = (char)0x9F; b3[2] = (char)0x98;
            const char *p = b3;
            CHECK(ui_utf8_next_n(&p, b3 + 3) == 0x3Fu);
            CHECK(ui_utf8_next_n(&p, b3 + 3) == 0x3Fu);
            CHECK(ui_utf8_next_n(&p, b3 + 3) == 0x3Fu);
            CHECK(p == b3 + 3);
            free(b3);
        }
        const char *sur_lo = "\xED\xA0\x80"; /* U+D800 */
        const char *sur_hi = "\xED\xBF\xBF"; /* U+DFFF */
        const char *above  = "\xF4\x90\x80\x80"; /* U+110000 */
        const char *over2  = "\xC0\xAF";
        CHECK(ui_utf8_next(&sur_lo) == 0x3Fu);
        CHECK(ui_utf8_next(&sur_hi) == 0x3Fu);
        CHECK(ui_utf8_next(&above) == 0x3Fu);
        CHECK(ui_utf8_next(&over2) == 0x3Fu);
    }

    /* Strict LZ4 block decoder validation */
    {
        uint8_t dst[64];
        const uint8_t valid_lit[] = { 0x50, 'a', 'b', 'c', 'd', 'e' };
        CHECK(ui_lz4_decode_block(valid_lit, sizeof valid_lit, dst, 5) == 1);
        CHECK(memcmp(dst, "abcde", 5) == 0);

        const uint8_t valid_match[] = { 0x50, 'a', 'b', 'c', 'd', 'e', 0x05, 0x00, 0x50, 'X', 'Y', 'Z', '!', '!' };
        CHECK(ui_lz4_decode_block(valid_match, sizeof valid_match, dst, 14) == 1);
        CHECK(memcmp(dst, "abcdeabcdXYZ!!", 14) == 0);

        const uint8_t trailing_garbage[] = { 0x50, 'a', 'b', 'c', 'd', 'e', 0x00 };
        CHECK(ui_lz4_decode_block(trailing_garbage, sizeof trailing_garbage, dst, 5) == 0);

        const uint8_t eof_after_ff_lit[] = { 0xF0, 0xFF };
        CHECK(ui_lz4_decode_block(eof_after_ff_lit, sizeof eof_after_ff_lit, dst, 15) == 0);

        const uint8_t eof_after_ff_ml[] = { 0x5F, 'a', 'b', 'c', 'd', 'e', 0x05, 0x00, 0xFF };
        CHECK(ui_lz4_decode_block(eof_after_ff_ml, sizeof eof_after_ff_ml, dst, 24) == 0);

        const uint8_t ends_on_match[] = { 0x50, 'a', 'b', 'c', 'd', 'e', 0x05, 0x00 };
        CHECK(ui_lz4_decode_block(ends_on_match, sizeof ends_on_match, dst, 9) == 0);

        const uint8_t bad_term_nibble[] = { 0x51, 'a', 'b', 'c', 'd', 'e' };
        CHECK(ui_lz4_decode_block(bad_term_nibble, sizeof bad_term_nibble, dst, 5) == 0);

        const uint8_t zero_off[] = { 0x50, 'a', 'b', 'c', 'd', 'e', 0x00, 0x00, 0x50, '1', '2', '3', '4', '5' };
        CHECK(ui_lz4_decode_block(zero_off, sizeof zero_off, dst, 14) == 0);

        const uint8_t oob_off[] = { 0x50, 'a', 'b', 'c', 'd', 'e', 0x06, 0x00, 0x50, '1', '2', '3', '4', '5' };
        CHECK(ui_lz4_decode_block(oob_off, sizeof oob_off, dst, 14) == 0);

        CHECK(ui_lz4_decode_block(valid_lit, sizeof valid_lit, dst, 4) == 0);
    }
}

static void test_responsive_breakpoints_and_hit(void) {
    UiRowSpec specs[16];
    for (int i = 0; i < 16; i++) {
        specs[i] = (UiRowSpec){ UI_ROW_TOGGLE, 1, (i % 3 == 0), 0, 0, 0, 0.0f };
    }
    specs[2] = (UiRowSpec){ UI_ROW_SLIDER, 1, 1, 0, 1, 0, 0.5f };
    specs[3] = (UiRowSpec){ UI_ROW_CONFIRM, 1, 0, 1, 0, 0, 0.0f };
    specs[0] = (UiRowSpec){ UI_ROW_RESTART_CYCLE, 1, 1, 1, 0, 1, 0.0f };
    specs[4] = (UiRowSpec){ UI_ROW_CYCLE, 1, 0, 0, 0, 1, 0.0f };

    struct {
        int w, h;
        float pd, ds;
        int scale_pct, touch, handheld;
        UiBreakpoint exp_bp;
    } cases[] = {
        { 320,  240, 1.0f, 1.0f, 100, 0, 0, UI_BP_COMPACT },
        { 400,  240, 1.0f, 1.0f, 100, 0, 0, UI_BP_COMPACT },
        { 800,  240, 1.0f, 1.0f, 100, 0, 0, UI_BP_HANDHELD },
        { 390,  844, 1.0f, 1.0f, 100, 1, 0, UI_BP_COMPACT },
        { 1280, 800, 1.0f, 1.0f, 100, 0, 1, UI_BP_HANDHELD },
        { 1280, 720, 1.0f, 1.0f, 100, 0, 0, UI_BP_DESKTOP },
        { 1920,1080, 1.0f, 1.0f, 100, 0, 0, UI_BP_DESKTOP },
        { 3840,2160, 2.0f, 2.0f, 100, 0, 0, UI_BP_DESKTOP },
        { 1280, 720, 1.0f, 1.0f,  80, 0, 0, UI_BP_DESKTOP },
        { 1280, 720, 1.0f, 1.0f, 150, 0, 0, UI_BP_HANDHELD },
    };

    for (size_t c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        UiMetrics m;
        ui_compute_metrics(&m, cases[c].w, cases[c].h, cases[c].pd, cases[c].ds,
                           cases[c].scale_pct, cases[c].touch, cases[c].handheld,
                           10, 20, 10, 12);
        CHECK(m.bp == cases[c].exp_bp);
        CHECK(m.body_px >= 14.0f);

        UiWorkspaceLayout wl;
        ui_workspace_compute(&wl, &m, specs, 16, 0.0f, 3);
        UiRect vp = { m.safe_l, m.safe_t, (float)m.fb_w - m.safe_l - m.safe_r,
                      (float)m.fb_h - m.safe_t - m.safe_b };
        CHECK(rect_inside(wl.outer, vp));
        CHECK(rect_inside(wl.header, wl.outer));
        CHECK(rect_inside(wl.footer, wl.outer));
        CHECK(rect_inside(wl.body, wl.outer));
        CHECK(rects_disjoint(wl.header, wl.body));
        CHECK(rects_disjoint(wl.body, wl.footer));
        if (wl.tabs_bar.w > 0.0f) {
            CHECK(rect_inside(wl.tabs_bar, wl.outer));
            CHECK(rects_disjoint(wl.tabs_bar, wl.body));
        }
        CHECK(wl.row_h <= wl.body_clip.h + 0.5f);
        if (wl.rail.w > 0.0f) {
            CHECK(rect_inside(wl.rail, wl.outer));
            CHECK(rects_disjoint(wl.rail, wl.body));
        }
        if (wl.inspector.w > 0.0f) {
            CHECK(rect_inside(wl.inspector, wl.outer));
            CHECK(rects_disjoint(wl.body, wl.inspector));
            CHECK(rects_disjoint(wl.preview_top_frame, wl.preview_bot_frame));
        }
        for (int s = 0; s < UI_SEC_COUNT; s++) {
            CHECK(rect_inside(wl.section_tab[s], wl.outer));
            float cx = wl.section_tab[s].x + wl.section_tab[s].w * 0.5f;
            float cy = wl.section_tab[s].y + wl.section_tab[s].h * 0.5f;
            UiHitResult hr = ui_workspace_hit(&wl, cx, cy);
            CHECK(hr.kind == UI_HIT_SECTION && hr.index == s);
        }
        if (m.bp == UI_BP_COMPACT) CHECK(wl.row_h >= 46.0f * m.scale - 0.5f);

        /* Hit-test close, slider, confirm, cancel, reset, outside */
        CHECK(ui_workspace_hit(&wl, 1.0f, 1.0f).kind == UI_HIT_OUTSIDE);
        CHECK(ui_workspace_hit(&wl, wl.close_btn.x + 4, wl.close_btn.y + 4).kind == UI_HIT_CLOSE);

        const UiRowLayout *sr = &wl.rows[2];
        if (sr->active && !rect_inside(sr->slider_track, wl.body_clip)) {
            UiHitResult clipped = ui_workspace_hit(&wl, sr->slider_track.x + sr->slider_track.w * 0.75f,
                                                   sr->slider_track.y + sr->slider_track.h * 0.5f);
            CHECK(clipped.kind != UI_HIT_ROW_SLIDER);
        }
        {
            float sy2 = ui_workspace_ensure_visible(&wl, 2, 0.0f);
            UiWorkspaceLayout wl2;
            ui_workspace_compute(&wl2, &m, specs, 16, sy2, 3);
            const UiRowLayout *sr2 = &wl2.rows[2];
            CHECK(sr2->active && rect_inside(sr2->row, wl2.body_clip));
            UiHitResult sh = ui_workspace_hit(&wl2, sr2->slider_track.x + sr2->slider_track.w * 0.75f,
                                              sr2->slider_track.y + sr2->slider_track.h * 0.5f);
            CHECK(sh.kind == UI_HIT_ROW_SLIDER && sh.index == 2 && fabsf(sh.slider_t - 0.75f) < 0.05f);
            UiHitResult rh = ui_workspace_hit(&wl2, sr2->reset_btn.x + sr2->reset_btn.w * 0.5f,
                                              sr2->reset_btn.y + sr2->reset_btn.h * 0.5f);
            CHECK(rh.kind == UI_HIT_ROW_RESET && rh.index == 2);
        }
        {
            const UiRowLayout *row = &wl.rows[0];
            UiWorkspaceLayout before;
            specs[0].armed = 0;
            ui_workspace_compute(&before, &m, specs, 16, 0.0f, 3);
            specs[0].armed = 1;
            CHECK(before.rows[0].dec_btn.x == row->dec_btn.x);
            CHECK(before.rows[0].inc_btn.x == row->inc_btn.x);
            CHECK(before.rows[0].value_pill.w > 0 && before.rows[0].reset_btn.w > 0);
            UiRect buttons[] = { row->dec_btn, row->confirm_btn, row->cancel_btn, row->inc_btn };
            UiHitKind hits[] = { UI_HIT_ROW_DEC, UI_HIT_ROW_CONFIRM, UI_HIT_ROW_CANCEL, UI_HIT_ROW_INC };
            for (int j = 0; j < 4; ++j) {
                UiRect b = buttons[j];
                CHECK(rect_inside(b, row->row) && b.w > 0);
                CHECK(!j || buttons[j-1].x + buttons[j-1].w <= b.x);
                CHECK(ui_workspace_hit(&wl, b.x + b.w/2, b.y + b.h/2).kind == hits[j]);
            }
        }
        {
            float sy3 = ui_workspace_ensure_visible(&wl, 3, 0.0f);
            UiWorkspaceLayout wl3;
            ui_workspace_compute(&wl3, &m, specs, 16, sy3, 3);
            const UiRowLayout *cr3 = &wl3.rows[3];
            CHECK(cr3->active && rect_inside(cr3->row, wl3.body_clip));
            CHECK(ui_workspace_hit(&wl3, cr3->confirm_btn.x + 4, cr3->confirm_btn.y + 4).kind == UI_HIT_ROW_CONFIRM);
            CHECK(ui_workspace_hit(&wl3, cr3->cancel_btn.x + 4, cr3->cancel_btn.y + 4).kind == UI_HIT_ROW_CANCEL);
        }
    }

    /* Live Preview aspect ratio (4:3 and widescreen, dual and single screen) */
    {
        UiMetrics dm;
        ui_compute_metrics(&dm, 1280, 720, 1.0f, 1.0f, 100, 0, 0, 0, 0, 0, 0);
        float bezel = 4.0f * dm.scale;
        static const int masks[5] = {
            UI_PREVIEW_TOP,
            UI_PREVIEW_BOT,
            UI_PREVIEW_TOP | UI_PREVIEW_BOT,
            UI_PREVIEW_TOP | UI_PREVIEW_WIDESCREEN,
            UI_PREVIEW_TOP | UI_PREVIEW_BOT | UI_PREVIEW_WIDESCREEN
        };
        for (int i = 0; i < 5; i++) {
            UiWorkspaceLayout pwl;
            ui_workspace_compute(&pwl, &dm, specs, 8, 0.0f, masks[i]);
            float top_exp = (masks[i] & UI_PREVIEW_WIDESCREEN) ? (427.0f / 240.0f) : (400.0f / 240.0f);
            if (pwl.top_shown) {
                float iw = pwl.preview_top_frame.w - bezel * 2.0f;
                float ih = pwl.preview_top_frame.h - bezel * 2.0f;
                CHECK(iw > 10.0f && ih > 10.0f);
                CHECK(fabsf(iw / ih - top_exp) < 1e-3f);
                CHECK(rect_inside(pwl.preview_top_frame, pwl.preview_card));
            }
            if (pwl.bot_shown) {
                float iw = pwl.preview_bot_frame.w - bezel * 2.0f;
                float ih = pwl.preview_bot_frame.h - bezel * 2.0f;
                CHECK(iw > 10.0f && ih > 10.0f);
                CHECK(fabsf(iw / ih - (320.0f / 240.0f)) < 1e-3f);
                CHECK(rect_inside(pwl.preview_bot_frame, pwl.preview_card));
            }
        }
    }

    /* Name Entry layout bounds across narrow portrait & short landscape viewports */
    {
        struct { int w, h, sl, st, sr, sb; } ne_cases[] = {
            { 390, 844,  0,  0,  0,  0 },
            { 390, 844, 10, 20, 10, 12 },
            { 400, 240,  0,  0,  0,  0 },
            { 800, 240,  0,  0,  0,  0 },
            { 800, 240, 10, 20, 10, 12 },
            {1280, 720,  0,  0,  0,  0 },
        };
        for (size_t i = 0; i < sizeof ne_cases / sizeof ne_cases[0]; i++) {
            UiMetrics nm;
            ui_compute_metrics(&nm, ne_cases[i].w, ne_cases[i].h, 1.0f, 1.0f, 100, 1, 0,
                               ne_cases[i].sl, ne_cases[i].st, ne_cases[i].sr, ne_cases[i].sb);
            UiNeLayout nl;
            ui_ne_layout_compute(&nl, &nm);
            UiRect vp = { nm.safe_l, nm.safe_t, (float)nm.fb_w - nm.safe_l - nm.safe_r,
                          (float)nm.fb_h - nm.safe_t - nm.safe_b };
            CHECK(rect_inside(nl.outer, vp));
            CHECK(nl.nkeys == 67);
            for (int k = 0; k < nl.nkeys; k++) {
                CHECK(nl.keys[k].w > 2.0f && nl.keys[k].h > 2.0f);
                CHECK(rect_inside(nl.keys[k], nl.outer));
                CHECK(rect_inside(nl.keys[k], vp));
            }
            CHECK(rect_inside(nl.space_btn, nl.outer) && rect_inside(nl.space_btn, vp));
            CHECK(rect_inside(nl.del_btn, nl.outer) && rect_inside(nl.del_btn, vp));
            CHECK(rect_inside(nl.cancel_btn, nl.outer) && rect_inside(nl.cancel_btn, vp));
            CHECK(rect_inside(nl.ok_btn, nl.outer) && rect_inside(nl.ok_btn, vp));
            CHECK(rects_disjoint(nl.space_btn, nl.del_btn));
            CHECK(rects_disjoint(nl.del_btn, nl.cancel_btn));
            CHECK(rects_disjoint(nl.cancel_btn, nl.ok_btn));
        }
    }
}

static void test_layout_ui_config_roundtrip(const char *dir) {
    LayoutConfig c, d;
    layout_defaults(&c);
    CHECK(c.menu_centered == 1);
    CHECK(c.ui_scale == 100);
    CHECK(c.fps_mode == LAYOUT_FPS_OFF);

    c.ui_scale = 125;
    c.fps_mode = LAYOUT_FPS_OVERLAY;
    c.menu_centered = 0;

    char path[512];
    snprintf(path, sizeof path, "%s/ui.cfg", dir);
    CHECK(layout_save(&c, path) == 0);
    CHECK(layout_load(&d, path) == 0);
    CHECK(d.ui_scale == 125 && d.fps_mode == LAYOUT_FPS_OVERLAY && d.menu_centered == 0);

    FILE *fp = fopen(path, "a");
    CHECK(fp != NULL);
    if (fp) {
        fputs("menu_style workspace\nshow_fps title\nui_scale 200\n", fp);
        fclose(fp);
    }
    CHECK(layout_load(&d, path) == 0);
    CHECK(d.menu_centered == 1 && d.fps_mode == LAYOUT_FPS_TITLE && d.ui_scale == LAYOUT_UI_SCALE_MAX);
}

/* F8 review F2 (PR #152): the armed "Reset controls to default" prompt names its scope (menu.c menu_describe_row,
 * MI_BIND_RESET). In a 400x240 window the row has about 154 px for the label at 100% UI scale and no detail card,
 * so "Reset bindings for all controllers?" is cut to "Reset bindings for ..."; menu_draw then shows the whole
 * label in the footer line, which must hold every one of them at every UI scale. Round 2 (R2-F1): at a higher
 * scale the footer cannot hold it either, so menu_draw fits the line (ui_fit_line): the whole label, else the
 * scope-first short one ("Reset (all controllers)?"), at a smaller size if need be. The scope must show in full. */
static void test_reset_prompt_scope_fits(void) {
    static const char *const armed[] = { "Reset keyboard bindings?", "Reset this controller's bindings?",
                                         "Reset bindings for all controllers?" };
    static const char *const brief[] = { "Reset (keyboard)?", "Reset (this controller)?", "Reset (all controllers)?" };
    static const char *const scope[] = { "keyboard", "this controller", "all controllers" };
    static const int sizes[][2] = { { 400, 240 }, { 480, 272 }, { 400, 480 }, { 640, 360 } };
    static const int scales[] = { 100, 125, LAYOUT_UI_SCALE_MAX };
    /* round 2 (R2-F1): pixel density and display scale above 1 (a 400x480 framebuffer at 2x density and 150% UI
     * scale is scale 3: a 316 px footer for 36 px text) */
    static const float dens[][2] = { { 1.0f, 1.0f }, { 1.5f, 1.0f }, { 2.0f, 1.0f }, { 1.0f, 2.0f }, { 2.0f, 2.0f },
                                     { 3.0f, 1.0f }, { 4.0f, 1.0f } };
    UiRowSpec sp[3] = { { UI_ROW_CYCLE, 1, 0, 0, 0, 1, 0.0f }, { UI_ROW_CONFIRM, 1, 0, 1, 0, 0, 0.0f },
                        { UI_ROW_ACTION, 1, 0, 0, 0, 0, 0.0f } };
    static UiWorkspaceLayout wl;
    int clipped_rows = 0, brief_lines = 0, smaller_lines = 0;
    for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; s++)
        for (size_t k = 0; k < sizeof scales / sizeof scales[0]; k++)
            for (size_t d = 0; d < sizeof dens / sizeof dens[0]; d++)
            for (int touch = 0; touch < 2; touch++) {
                UiMetrics m;
                ui_compute_metrics(&m, sizes[s][0], sizes[s][1], dens[d][0], dens[d][1], scales[k], touch, 0, 0, 0, 0, 0);
                ui_workspace_compute(&wl, &m, sp, 3, 0.0f, 3);
                float dp = m.scale;
                float sub_px = fmaxf(12.0f * dp, 12.0f);               /* menu_draw's footer text size */
                float foot_w = wl.footer.w - 8.0f * dp;                 /* menu_draw's footer legend rect */
                float row_w = wl.rows[1].label.w - 4.0f * dp;           /* ui_text_clipped_left(lrect, 2 dp, ...) */
                for (size_t i = 0; i < sizeof armed / sizeof armed[0]; i++) {
                    const char *const fit[2] = { armed[i], brief[i] };   /* menu_draw's MI_BIND_RESET footer */
                    float fpx = 0.0f;
                    int c = ui_fit_line(fit, 2, sub_px, 12.0f, foot_w, &fpx);
                    CHECK(c == 0 || c == 1);
                    CHECK(ui_text_width(fit[c], fpx) <= foot_w);     /* drawn whole, not cut */
                    CHECK(strstr(fit[c], scope[i]) != NULL);
                    CHECK(fpx >= 12.0f && fpx <= sub_px);
                    CHECK(c == 1 || fpx == sub_px);                     /* the whole label is never shrunk */
                    if (dens[d][0] == 1.0f && dens[d][1] == 1.0f)
                        CHECK(c == 0 && fpx == sub_px);                 /* round 1: the whole label, full size */
                    brief_lines += c == 1;
                    smaller_lines += fpx < sub_px;
                    clipped_rows += ui_text_width(armed[i], m.body_px) > row_w;
                }
            }
    CHECK(clipped_rows > 0);   /* the case the footer line is for still exists (400x240 at 100%) */
    CHECK(brief_lines > 0 && smaller_lines > 0);   /* and the ones the short line and the smaller size are for */
    /* the reviewer's case: 400x480 at 2x density, 150% UI scale: a 316 px footer, 36 px text */
    UiMetrics m;
    ui_compute_metrics(&m, 400, 480, 2.0f, 1.0f, LAYOUT_UI_SCALE_MAX, 0, 0, 0, 0, 0, 0);
    ui_workspace_compute(&wl, &m, sp, 3, 0.0f, 3);
    const char *const all[2] = { armed[2], brief[2] };
    float fpx = 0.0f, foot_w = wl.footer.w - 8.0f * m.scale;
    CHECK(m.scale == 3.0f && ui_text_width(armed[2], 36.0f) > foot_w);
    CHECK(ui_fit_line(all, 2, 36.0f, 12.0f, foot_w, &fpx) == 1 && fpx < 36.0f && fpx >= 24.0f);
    CHECK(ui_text_width(brief[2], fpx) <= foot_w);
    /* a line that fits keeps its size; one that cannot fit even at min_px stops there */
    CHECK(ui_fit_line(all, 2, 12.0f, 10.0f, 1000.0f, &fpx) == 0 && fpx == 12.0f);
    CHECK(ui_fit_line(all, 2, 36.0f, 12.0f, 20.0f, &fpx) == 1 && fpx == 12.0f);
}

int main(void) {
    char dir[] = "/tmp/albw_ui_layout_test.XXXXXX";
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 1; }
    test_font_and_typography();
    test_responsive_breakpoints_and_hit();
    test_layout_ui_config_roundtrip(dir);
    test_reset_prompt_scope_fits();
    char cmd[600];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd)) fprintf(stderr, "warning: could not remove %s\n", dir);
    if (g_fail) { fprintf(stderr, "ui_layout_test: %d check(s) failed\n", g_fail); return 1; }
    printf("ui_layout_test: ok (%d-bit)\n", (int)(sizeof(void *) * 8));
    return 0;
}
