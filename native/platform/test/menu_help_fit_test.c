/* PR #152 review round 2 (F2) and round 3 (F5): the Android help line of Esc > File > Game language for Portuguese /
 * Chinese must show where the files go in the Esc menu's detail card. menu_draw draws menu_help() there with
 * ui_draw_wrapped_text, which wraps with ui_text_wrap (the real font advances) and stops at the card's bottom: the
 * compact phone card (72 dp high) holds about 3 lines, and a long line lost the end of the path off its end.
 *
 * For phone screens (portrait: the compact card; landscape: the inspector card, with the "Default: System" pill a
 * non-default language shows) this lays the card out with ui_compute_metrics + ui_workspace_compute, places the help
 * box as menu_draw does (keep the two in step), wraps with ui_text_wrap and counts the lines ui_draw_wrapped_text
 * draws. At the default UI scale on a screen at least 360 dp wide the whole line must show. On every screen (480x960
 * at 1.8x is 267 dp wide, where the 95-character path alone takes 3 lines), at every UI scale and with a status note
 * above it, the whole destination path must show: it may wrap over lines, but no part of it may be cut. The line
 * starts with the path, so it is what shows first. The one exception: a status note above the help leaves 2 lines
 * on some screens, too few for the path alone; there its start must show (the note clears on the next action).
 *   menu_help_fit_test <destination> <help text> [<destination> <help text> ...]
 * run_host_tests.sh passes the Android destinations and lines that ui_menu_check.py reads from menu.c's menu_help. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui_layout.h"

static int failures;

/* the lines of s that ui_draw_wrapped_text(box, px, ..., line_gap) draws */
static int drawn_lines(UiRect box, float px, float line_gap, const UiWrapLines *wl) {
    if (box.w <= 8.0f || box.h <= px) return 0;
    float step = px * ui_font_line_height_em() + line_gap;
    float y = box.y + ui_font_cap_height_em() * px + 2.0f;
    int n = 0;
    for (int i = 0; i < wl->line_count; i++) {
        if (y > box.y + box.h) break;
        n++;
        y += step;
    }
    return n;
}

/* menu_draw's detail card: the help box under the title, the modified pill and the status note. Returns 0 when
 * the layout has no detail card or no room for help. */
static int help_box(const UiWorkspaceLayout *wl, float dp, int note, UiRect *hb) {
    UiRect dc = wl->detail_card;
    if (!(dc.w > 0.0f && dc.h > 30.0f)) return 0;
    float ip = 10.0f * dp;
    float ty = dc.y + ip;
    if (dc.h >= 86.0f * dp) {
        ty += 24.0f * dp;   /* title */
        ty += 26.0f * dp;   /* modified pill: Portuguese / Chinese are not the default language */
        if (note) ty += 22.0f * dp;
    } else if (note) {
        ty += 20.0f * dp;
    }
    if (!(ty < dc.y + dc.h - 14.0f * dp)) return 0;
    *hb = (UiRect){ dc.x + ip, ty, dc.w - ip * 2.0f, (dc.y + dc.h - ip) - ty };
    return 1;
}

int main(int argc, char **argv) {
    if (argc < 3 || argc % 2 == 0) {
        fprintf(stderr, "usage: menu_help_fit_test <destination> <help text> [<destination> <help text> ...]\n");
        return 2;
    }
    static const struct { int w, h; float pd, ds; } screens[] = {
        { 390, 844, 1.0f, 1.0f },     /* ui_layout_test's compact phone */
        { 480, 960, 1.8f, 1.8f },     /* a small portrait phone at a high pixel density (review round 2) */
        { 720, 1600, 1.0f, 2.0f },
        { 720, 1600, 2.0f, 2.0f },
        { 1080, 2400, 1.0f, 2.625f },
        { 1080, 2400, 2.625f, 2.625f },
        { 1440, 3200, 3.5f, 3.5f },
        { 2400, 1080, 1.0f, 2.625f }, /* landscape: the inspector card */
        { 1600, 720, 1.0f, 2.0f },
        { 1280, 720, 1.0f, 2.0f },
        { 960, 544, 1.0f, 1.0f },
    };
    static const int scales[] = { 100, 125, 150 };
    int checked = 0, partial = 0;
    for (int a = 1; a + 1 < argc; a += 2) {
        const char *dest = argv[a];
        const char *text = argv[a + 1];
        const char *at = strstr(text, dest);
        if (!at) {
            fprintf(stderr, "menu_help_fit_test: the help line does not name %s as one path: \"%s\"\n", dest, text);
            failures++;
            continue;
        }
        int dest_end = (int)(at - text) + (int)strlen(dest);
        for (size_t s = 0; s < sizeof screens / sizeof *screens; s++) {
            for (size_t k = 0; k < sizeof scales / sizeof *scales; k++) {
                UiMetrics m;
                ui_compute_metrics(&m, screens[s].w, screens[s].h, screens[s].pd, screens[s].ds, scales[k],
                                   1, 0, 0, 0, 0, 0);
                UiRowSpec sp[8];
                memset(sp, 0, sizeof sp);
                for (int i = 0; i < 8; i++) sp[i].enabled = 1;
                UiWorkspaceLayout wl;
                ui_workspace_compute(&wl, &m, sp, 8, 0.0f, 3);
                float dp = m.scale;
                float sub_px = 12.0f * dp > 12.0f ? 12.0f * dp : 12.0f;
                for (int note = 0; note < 2; note++) {
                    UiRect hb;
                    if (!help_box(&wl, dp, note, &hb)) {
                        if (!note && scales[k] == 100) {
                            fprintf(stderr, "menu_help_fit_test: %dx%d pd %.2f ds %.2f: no room for help in the "
                                    "detail card\n", screens[s].w, screens[s].h, screens[s].pd, screens[s].ds);
                            failures++;
                        }
                        continue;
                    }
                    UiWrapLines w;
                    ui_text_wrap(text, sub_px, hb.w, &w);
                    int shown = drawn_lines(hb, sub_px, 3.0f * dp, &w);
                    int end = shown > 0 ? w.start[shown - 1] + w.len[shown - 1] : 0;
                    int dest_shown = dest_end <= end;   /* lines are in order: the path may wrap, not be cut */
                    if (getenv("HELP_FIT_VERBOSE"))
                        printf("%s %dx%d pd %.2f ds %.2f ui %d%% note %d: %d of %d lines, destination %s\n",
                               dest, screens[s].w, screens[s].h, screens[s].pd, screens[s].ds, scales[k], note,
                               shown, w.line_count, dest_shown ? "shows" : "cut");
                    if (scales[k] == 100 && !note && m.dp_w >= 360.0f && shown < w.line_count) {
                        fprintf(stderr, "menu_help_fit_test: %s: %dx%d pd %.2f ds %.2f: %d of %d lines show, it "
                                "ends at \"%.*s\"\n", dest, screens[s].w, screens[s].h, screens[s].pd,
                                screens[s].ds, shown, w.line_count, end > 24 ? 24 : end, text + (end > 24 ? end - 24 : 0));
                        failures++;
                    }
                    /* a status note above the help leaves 2 lines on some screens: there the path alone does not
                     * fit, and what shows must be its start (the help line starts with it); not without a note */
                    UiWrapLines pw;
                    ui_text_wrap(dest, sub_px, hb.w, &pw);
                    int path_fits = drawn_lines(hb, sub_px, 3.0f * dp, &pw) >= pw.line_count;
                    if (!dest_shown && !path_fits && note && shown > 0 && at == text) {
                        if (getenv("HELP_FIT_VERBOSE"))
                            printf("menu_help_fit_test: %dx%d pd %.2f ds %.2f ui %d%% with a note: %d lines show, "
                                   "the path alone takes %d: its start shows\n", screens[s].w, screens[s].h,
                                   screens[s].pd, screens[s].ds, scales[k], shown, pw.line_count);
                        partial++;
                    } else if (!dest_shown) {
                        fprintf(stderr, "menu_help_fit_test: %dx%d pd %.2f ds %.2f ui %d%%%s: %s does not show "
                                "whole (%d of %d lines, ends at \"%.*s\")\n", screens[s].w, screens[s].h,
                                screens[s].pd, screens[s].ds, scales[k], note ? " with a note" : "", dest, shown,
                                w.line_count, end > 24 ? 24 : end, text + (end > 24 ? end - 24 : 0));
                        failures++;
                    }
                    checked++;
                }
            }
        }
    }
    if (failures) return 1;
    printf("menu_help_fit_test: %d help lines fit (%d card layouts, %d with a note show the start of the path)\n",
           (argc - 1) / 2, checked, partial);
    return 0;
}
