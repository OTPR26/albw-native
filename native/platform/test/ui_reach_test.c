/* UI reachability baseline for the Android on-screen controls (docs/testing/UI-BASELINE.md, section 2; AGENTS.md section 10).
 *
 * Runs the real vpad.c (layout, hit test, Back key) and layout.c over phones, tablets and foldables, in both
 * orientations, in every screen mode a player can pick: each layout preset (with swap; Custom with its starting
 * rectangles), widescreen, single-screen with either screen up, the R3 bottom menu open, a second display, and
 * controls hidden.
 *
 * For every case, each key control must be reachable by touch:
 *   R1  every control is there: L R A B X Y SELECT START MENU and the circle pad; SCREEN in single-screen
 *       landscape without a second display (else the bottom screen is out of reach without a controller)
 *   R2  a finger on a control's centre gets that control: not another control, and not the stylus (vp_hit
 *       tries the bottom screen first, so a control drawn over the bottom screen cannot be pressed); and the tap,
 *       sent through vpad_event, gives the input its label promises (expect[]) and nothing else
 *   R3  the circle pad's centre gets the pad
 *   R4  every control lies inside the window
 *   R5  every control is big enough for a thumb: its touch area, measured through vp_hit across its centre
 *       (the forgiving edge, the circle pad, nearer buttons and, where R2 holds, the bottom screen included) and
 *       inside the window, at least 4.5% of the window's short side each way
 *   R6  the bottom screen is shown where the mode shows it (every two-screen preset but Top only, portrait, the
 *       bottom screen up, the bottom menu open; not with the top screen up or a second display), and there it
 *       still takes a finger as the stylus at its centre
 *   R7  portrait (both screens above the controls): no button over either screen (the circle pad: R2 / R3)
 *   R8  controls hidden (Off, Auto with a controller, ALBW_VPAD=0): no controls, and Back still opens the menu
 * Over all cases:
 *   R9  no control loses touch area: for each control, the points where a finger touching down gets it (vp_hit
 *       with the bottom screen first, inside the window, on a 4 px grid), added up over every case, and the number
 *       of cases where it has none, match area_pin[]. Less area, or more cases with none, is a break (PR #145
 *       review: a smaller face-button diamond left B with no touch area at all in Picture-in-picture, where R2 was
 *       already a known gap and R5 did not look). More area, or fewer such cases: raise the pin to the new value.
 *
 * Known gaps (known[] below; docs/testing/UI-BASELINE.md section 2.3) are reported but do not fail the test, so
 * any new break does. A gap covers only the findings that name one of its listed controls (or what took the
 * finger), and only as many as its count: a change that moves more controls into a gap fails. A known gap, or
 * one of its listed rules, modes or controls, that no longer occurs, or a count that drops, fails the test too:
 * take it off the list, or lower the count, when it is fixed. Each gap also pins the set of its findings, as a
 * digest of (case, finding without its numbers), so a change that fixes some findings of a gap and breaks as
 * many others fails as well.
 *
 * UI_REACH_VERBOSE=1 prints every case; UI_REACH_LIST=1 prints each known gap's findings as the digest reads them
 * (run it before and after a change and diff the two). Built like vpad_test.c (run_host_tests.sh). */
#include "vpad_shim.inc"
#include "vpad.c"

static int failures, cases;
static char t_case[128];
static const char *t_size, *t_mode;   /* the case: size name; preset key, "single" or "hidden" */
static int t_land;

/* known gaps: rule, orientation (1 landscape, 0 portrait, -1 either), modes (space-separated, NULL = any), size (NULL =
 * any), what (space-separated words, one of which the finding names: the controls or what took the finger;
 * NULL = any), count (the findings it has now: more fails, so a change cannot quietly move more controls into
 * a gap; fewer fails until the count here is lowered), digest (of the set of its findings, finding_hash: the
 * same count with other findings fails; the test prints the new digest when the count drops), why. Keep in
 * step with UI-BASELINE.md 2.3. */
static const struct {
    const char *rules;
    int land;
    const char *modes, *size, *what;
    int count;
    uint64_t digest;
    const char *why;
} known[] = {
    {"R2 R3", 1, "side_by_side large_top pip bottom_only", NULL, "(stylus)", 699, 0x7a892625397e4f19ull,
     "K1: landscape presets that fill the width put controls over the bottom screen, where a finger is the "
     "stylus (Back still opens the menu)"},
    {"R5", 0, NULL, "fold inner", "SELECT START", 68, 0x59cd5e564e0cdde4ull,
     "K2: foldable inner screen, portrait: SELECT / START a little short"},
    {"R4", -1, NULL, NULL, "A", 522, 0x151ed34dba83f32full,
     "K3: side bars narrower than the face-button diamond (16:9 and wider phones, tablets, single-screen; portrait "
     "with a second display): A is up to 18% of its width past the right edge, and the part inside still presses it"},
};
static int known_hits[sizeof known / sizeof known[0]];
static uint64_t known_sum[sizeof known / sizeof known[0]];   /* finding_hash added up over each gap's findings */
/* each word of a gap's rules, modes and what must recur on its own, so a partly fixed gap shows: bit i of
 * known_seen[k][0..2] = word i of rules / modes / what matched a finding */
static unsigned known_seen[sizeof known / sizeof known[0]][3];

static int word_in(const char *list, const char *w) {
    size_t n = strlen(w);
    for (const char *p = list; (p = strstr(p, w)); p += n)
        if ((p == list || p[-1] == ' ') && (p[n] == ' ' || p[n] == 0)) return 1;
    return 0;
}
/* the bits of list's words (space-separated) that are words of text; list NULL: bit 0 */
static unsigned words_in(const char *text, const char *list) {
    if (!list) return 1;
    unsigned bits = 0;
    char w[32];
    int i = 0;
    for (const char *p = list + strspn(list, " "); *p; p += strspn(p, " "), i++) {
        size_t n = strcspn(p, " ");
        if (n < sizeof w) {
            memcpy(w, p, n), w[n] = 0;
            if (word_in(text, w)) bits |= 1u << i;
        }
        p += n;
    }
    return bits;
}
static int nwords(const char *list) {
    int n = 0;
    for (const char *p = list ? list + strspn(list, " ") : ""; *p; p += strspn(p, " "), n++) p += strcspn(p, " ");
    return list ? n : 1;
}
/* msg: the finding, rule first */
static int known_gap(const char *rule, const char *msg) {
    for (size_t k = 0; k < sizeof known / sizeof known[0]; k++) {
        unsigned r = words_in(rule, known[k].rules), m = words_in(t_mode, known[k].modes),
                 w = words_in(msg, known[k].what);
        if (r && (known[k].land < 0 || known[k].land == t_land) && m && (!known[k].size || !strcmp(known[k].size, t_size)) && w) {
            known_seen[k][0] |= r, known_seen[k][1] |= m, known_seen[k][2] |= w;
            return (int)k;
        }
    }
    return -1;
}
/* a known finding as the digest reads it: the gap, the case, the rule and the rest of the message without its
 * numbers (sizes and positions may move a little; which control and what took the finger may not), FNV-1a 64. A
 * gap's digest is the sum over its findings, so the order the cases run in does not matter. */
static uint64_t finding_hash(int k, const char *msg) {
    char t[400];
    size_t n = (size_t)snprintf(t, sizeof t, "K%d\t%s\t%.*s", k + 1, t_case, (int)strcspn(msg, " "), msg);
    for (const char *p = msg + strcspn(msg, " "); *p && n + 1 < sizeof t; p++)
        if (!strchr("0123456789.-", *p)) t[n++] = *p;
    t[n] = 0;
    if (getenv("UI_REACH_LIST")) printf("%s\n", t);
    uint64_t h = 0xcbf29ce484222325ull;
    for (const char *p = t; *p; p++) h = (h ^ (unsigned char)*p) * 0x100000001b3ull;
    return h;
}
/* FAIL("Rn ...", ...): the rule is the message's first word */
#define FAIL(...) do { char m_[256]; snprintf(m_, sizeof m_, __VA_ARGS__); char r_[4] = {m_[0], m_[1], 0}; \
        int k_ = known_gap(r_, m_); \
        if (k_ >= 0) { known_hits[k_]++; known_sum[k_] += finding_hash(k_, m_); \
                       if (getenv("UI_REACH_VERBOSE")) printf("known K%d [%s] %s\n", k_ + 1, t_case, m_); } \
        else { fprintf(stderr, "ui_reach_test: [%s] %s\n", t_case, m_); failures++; } } while (0)

static int find_btn(const char *label) {
    for (int i = 0; i < vp_nbtn; i++)
        if (!strcmp(vp_btn[i].label, label)) return i;
    return -1;
}

static const char *hit_name(int h) {
    if (h == VP_PAD) return "circle pad";
    if (h == VP_STYLUS) return "the bottom screen (stylus)";
    if (h >= 0 && h < vp_nbtn) return vp_btn[h].label;
    return "nothing";
}

/* what each control must send: a game key, or the MENU / SCREEN action */
static const struct { const char *label; uint32_t key; int act; } expect[] = {
    {"L", KEY_L, VP_GAME},         {"R", KEY_R, VP_GAME},           {"A", KEY_A, VP_GAME},
    {"B", KEY_B, VP_GAME},         {"X", KEY_X, VP_GAME},           {"Y", KEY_Y, VP_GAME},
    {"SELECT", KEY_SELECT, VP_GAME}, {"START", KEY_START, VP_GAME}, {"MENU", 0, VP_MENU},
    {"SCREEN", 0, VP_SCREEN},
};

/* a finger down and up on (x, y) through vpad_event, as SDL sends it: what the game and the platform got */
static void tap(float x, float y, uint32_t *keys, int *menu, int *screen) {
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.tfinger.type = SDL_EVENT_FINGER_DOWN;
    e.tfinger.fingerID = 77;
    e.tfinger.x = x / (float)vp_ww, e.tfinger.y = y / (float)vp_wh;
    vpad_menu_tap(), vpad_screen_tap();
    vpad_event(&e);
    *keys = vpad_keys(), *menu = vpad_menu_tap(), *screen = vpad_screen_tap();
    e.tfinger.type = SDL_EVENT_FINGER_UP;
    vpad_event(&e);
}

/* a finger at (x, y) d pixels along (dx, dy) is inside the window and gets control i (stylus: as a finger
 * touching down there, where the bottom screen comes first, vpad_event) */
static int gets(int i, float x, float y, float dx, float dy, float d, int stylus) {
    x += d * dx, y += d * dy;
    return x >= 0 && x < t_ww && y >= 0 && y < t_wh && vp_hit(x, y, stylus) == i;
}
/* how far from (x, y) a finger still gets control i, going (dx, dy): half-pixel steps, then the edge to 0.01 px */
static float reach(int i, float x, float y, float dx, float dy, int stylus) {
    float d = 0;
    while (d < 4096 && gets(i, x, y, dx, dy, d + 0.5f, stylus)) d += 0.5f;
    float lo = d, hi = d + 0.5f;
    while (hi - lo > 0.01f) {
        float mid = (lo + hi) / 2;
        if (gets(i, x, y, dx, dy, mid, stylus)) lo = mid;
        else hi = mid;
    }
    return lo;
}

/* R9: each control's touch area over every case (expect[]'s controls, then the circle pad), as the points of a
 * 4 px grid where a finger touching down gets it, and the cases where it has none. area_pin[]: the values now
 * (UI-BASELINE.md 2.2, R9). Lowering an area, or raising a none count, to make a change pass needs the owner's
 * agreement, as a bigger known gap does. */
#define AREA_STEP 4
#define NCTL (sizeof expect / sizeof expect[0] + 1)
static const struct { const char *label; long long area; int none; } area_pin[NCTL] = {
    {"L", 3563754, 12},      {"R", 3744998, 12},     {"A", 2034562, 54},    {"B", 2278354, 73},
    {"X", 2439261, 54},      {"Y", 2257456, 72},     {"SELECT", 2112413, 12}, {"START", 2096463, 19},
    {"MENU", 1693944, 48},   {"SCREEN", 216548, 0},  {"circle pad", 8824090, 74},
};
static long long area_sum[NCTL];
static int area_none[NCTL];
/* the grid points within rx, ry of (cx, cy) where a finger touching down gets i (vp_hit: VP_PAD the pad) */
static long long touch_points(int i, float cx, float cy, float rx, float ry) {
    long long n = 0;
    int x0 = (int)floorf((cx - rx) / AREA_STEP), x1 = (int)ceilf((cx + rx) / AREA_STEP);
    int y0 = (int)floorf((cy - ry) / AREA_STEP), y1 = (int)ceilf((cy + ry) / AREA_STEP);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    for (int gy = y0; gy <= y1; gy++)
        for (int gx = x0; gx <= x1; gx++) {
            float x = gx * AREA_STEP + AREA_STEP / 2.0f, y = gy * AREA_STEP + AREA_STEP / 2.0f;
            if (x < t_ww && y < t_wh && vp_hit(x, y, 1) == i) n++;
        }
    return n;
}
static void add_area(size_t c, long long n) {
    area_sum[c] += n;
    if (!n) area_none[c]++;
}

static int overlaps(float x, float y, float w, float h, const LayoutRect *r) {
    return x < r->x + r->w && r->x < x + w && y < r->y + r->h && r->y < y + h;
}

/* the checks R1-R7 on the current layout; want_screen: SCREEN must be there (1) or must not (0); want_bottom: the
 * bottom screen must be shown in the window (1) or must not (0) */
static void check_reach(int want_screen, int want_bottom) {
    cases++;
    static const char *const need[] = {"L", "R", "A", "B", "X", "Y", "SELECT", "START", "MENU"};
    for (size_t n = 0; n < sizeof need / sizeof need[0]; n++)
        if (find_btn(need[n]) < 0) FAIL("R1 %s is missing", need[n]);
    if (want_screen && find_btn("SCREEN") < 0) FAIL("R1 SCREEN is missing: the bottom screen is out of reach");
    if (!want_screen && find_btn("SCREEN") >= 0) FAIL("R1 SCREEN is shown where it does nothing");
    if (vp_pr <= 0) FAIL("R1 the circle pad is missing");

    float minside = (float)(t_ww < t_wh ? t_ww : t_wh), minpx = 0.045f * minside;
    for (int i = 0; i < vp_nbtn; i++) {
        const VBtn *b = &vp_btn[i];
        int h = vp_hit(b->x, b->y, 1);
        if (h != i) FAIL("R2 a finger on %s gets %s", b->label, hit_name(h));
        else {   /* the tap itself, through vpad_event: the input the label promises, and only that */
            size_t e = 0;
            while (e < sizeof expect / sizeof expect[0] && strcmp(expect[e].label, b->label)) e++;
            uint32_t keys;
            int menu, screen;
            tap(b->x, b->y, &keys, &menu, &screen);
            if (e == sizeof expect / sizeof expect[0])
                FAIL("R2 %s is a control the test does not know: add it to expect[]", b->label);
            else if (keys != expect[e].key || menu != (expect[e].act == VP_MENU) || screen != (expect[e].act == VP_SCREEN))
                FAIL("R2 a tap on %s sends keys %#x%s%s", b->label, keys, menu ? " + MENU" : "", screen ? " + SCREEN" : "");
        }
        float x0 = b->x - b->w / 2, y0 = b->y - b->h / 2;
        if (x0 < -0.5f || y0 < -0.5f || x0 + b->w > t_ww + 0.5f || y0 + b->h > t_wh + 0.5f)
            FAIL("R4 %s is partly outside the window (%.0f,%.0f %.0fx%.0f)", b->label, x0, y0, b->w, b->h);
        /* the touch area through vp_hit itself (its forgiving edge, the circle pad and nearer buttons), across
         * the centre each way, inside the window; as a finger touches down (the bottom screen first) where the
         * centre gets the control (else R2 has the finding) */
        int st = h == i;
        float tw = reach(i, b->x, b->y, -1, 0, st) + reach(i, b->x, b->y, 1, 0, st),
              th = reach(i, b->x, b->y, 0, -1, st) + reach(i, b->x, b->y, 0, 1, st);
        if (tw < minpx || th < minpx)
            FAIL("R5 %s is too small: touch area %.1fx%.1f px (at least %.1f)", b->label, tw, th, minpx);
        if (vp_portrait && !t_s2)
            for (int s = 0; s < 2; s++)
                if (g_layout.visible[s] && overlaps(x0, y0, b->w, b->h, &g_layout.r[s]))
                    FAIL("R7 %s covers the %s screen", b->label, s == SCREEN_TOP ? "top" : "bottom");
        /* R9: all vp_hit can give this control lies within its half-size and forgiving edge (vp_hit's slack) */
        size_t c = 0;
        while (c < NCTL - 1 && strcmp(expect[c].label, b->label)) c++;
        float slack = (b->round ? b->w : fminf(b->w, b->h)) * 0.35f + 1;
        if (c < NCTL - 1) add_area(c, touch_points(i, b->x, b->y, b->w / 2 + slack, b->h / 2 + slack));
    }
    if (vp_pr > 0) add_area(NCTL - 1, touch_points(VP_PAD, vp_px, vp_py, vp_pr * 1.35f + 1, vp_pr * 1.35f + 1));
    if (vp_pr > 0) {
        int h = vp_hit(vp_px, vp_py, 1);
        if (h != VP_PAD) FAIL("R3 a finger on the circle pad gets %s", hit_name(h));
        if (vp_px - vp_pr < -0.5f || vp_py - vp_pr < -0.5f || vp_px + vp_pr > t_ww + 0.5f || vp_py + vp_pr > t_wh + 0.5f)
            FAIL("R4 the circle pad is partly outside the window");
        if (2 * vp_pr < 2 * minpx) FAIL("R5 the circle pad is too small (radius %.0f px)", vp_pr);
    }
    if (!g_layout.visible[SCREEN_BOTTOM] != !want_bottom)
        FAIL("R6 the bottom screen is %s in a mode that %s it", want_bottom ? "hidden" : "shown",
             want_bottom ? "shows" : "does not show");
    if (g_layout.visible[SCREEN_BOTTOM]) {
        const LayoutRect *r = &g_layout.r[SCREEN_BOTTOM];
        int h = vp_hit(r->x + r->w / 2, r->y + r->h / 2, 1);
        if (h != VP_STYLUS) FAIL("R6 the bottom screen's centre gets %s, not the stylus", hit_name(h));
    }
    if (getenv("UI_REACH_VERBOSE"))
        printf("ok  %-90s %d controls\n", t_case, vp_nbtn);
}

static void setup(int ww, int wh) {
    layout_defaults(&g_layout_cfg);
    g_layout_cfg.touch_controls = LAYOUT_TOUCH_ON;
    t_pads = t_s2 = t_overlay = 0;
    t_ww = ww, t_wh = wh;
    vp_nf = 0;
    layout_set_top_w(400);
}

static void relayout(int wide) {
    layout_set_top_w(wide ? LAYOUT_WIDE_TOP_W : 400);
    g_layout_cfg.widescreen = wide;
    plat_layout_update();
}

int main(void) {
    /* landscape sizes (portrait: the same turned); phones 16:9 .. 21:9, low resolutions, tablets 4:3 and
     * 16:10, foldables (inner nearly square, outer very narrow) */
    static const struct { int w, h; const char *name; } sizes[] = {
        {800, 480, "small 5:3"},        {1280, 720, "16:9 720p"},     {1920, 1080, "16:9"},
        {2340, 1080, "19.5:9"},         {2400, 1080, "20:9 Pixel 6"}, {2520, 1080, "21:9"},
        {3840, 1644, "21:9 4K"},        {2316, 904, "fold outer"},    {2208, 1840, "fold inner"},
        {1024, 768, "4:3 small"},       {2048, 1536, "4:3 tablet"},   {1280, 800, "16:10"},
        {2560, 1600, "16:10 tablet"},   {1920, 1200, "16:10 1200p"},  {1080, 1080, "square"},
    };
    /* Custom with the rectangles it starts with (layout_defaults); a player's own rectangles are not covered */
    static const int presets[] = {LAYOUT_DEFAULT, LAYOUT_SIDE_BY_SIDE, LAYOUT_LARGE_TOP, LAYOUT_PIP,
                                  LAYOUT_TOP_ONLY, LAYOUT_BOTTOM_ONLY, LAYOUT_CUSTOM};
    unsetenv("ALBW_VPAD");
    for (size_t n = 0; n < sizeof sizes / sizeof sizes[0]; n++) {
        for (int turn = 0; turn < 2; turn++) {
            int ww = turn ? sizes[n].h : sizes[n].w, wh = turn ? sizes[n].w : sizes[n].h;
            int landscape = ww >= wh && !(ww == wh && turn);   /* square: once each way is the same; skip */
            if (ww == wh && turn) continue;
            const char *o = landscape ? "landscape" : "portrait";
            for (int wide = 0; wide < 2; wide++) {
                /* two screens: every preset, both ways round */
                for (size_t p = 0; p < sizeof presets / sizeof presets[0]; p++)
                    for (int swap = 0; swap < 2; swap++) {
                        snprintf(t_case, sizeof t_case, "%s %dx%d %s, %s%s%s", sizes[n].name, ww, wh, o,
                                 layout_preset_key(presets[p]), swap ? " swapped" : "", wide ? ", widescreen" : "");
                        setup(ww, wh);
                        t_size = sizes[n].name, t_land = landscape, t_mode = layout_preset_key(presets[p]);
                        g_layout_cfg.preset = presets[p];
                        g_layout_cfg.swap = swap;
                        relayout(wide);
                        check_reach(0, !landscape || presets[p] != LAYOUT_TOP_ONLY);   /* portrait: both screens */
                    }
                /* single-screen: top up, bottom up, the R3 bottom menu open; then with a second display */
                for (int st = 0; st < 4; st++) {
                    static const char *const what[] = {"top screen up", "bottom screen up", "bottom menu open",
                                                       "second display"};
                    snprintf(t_case, sizeof t_case, "%s %dx%d %s, single-screen, %s%s", sizes[n].name, ww, wh, o,
                             what[st], wide ? ", widescreen" : "");
                    setup(ww, wh);
                    t_size = sizes[n].name, t_land = landscape, t_mode = "single";
                    g_layout_cfg.single_screen = 1;
                    g_layout_cfg.show_bottom = st == 1;
                    t_overlay = st == 2;
                    t_s2 = st == 3;
                    relayout(wide);
                    /* portrait shows both screens; a second display holds the bottom one */
                    check_reach(landscape && !t_s2, !t_s2 && (!landscape || st != 0));
                }
            }
            /* R8 hidden: Off, Auto with a controller, ALBW_VPAD=0 - no controls, Back opens the menu */
            for (int how = 0; how < 3; how++) {
                static const char *const what[] = {"controls off", "controls auto + controller", "ALBW_VPAD=0"};
                snprintf(t_case, sizeof t_case, "%s %dx%d %s, %s", sizes[n].name, ww, wh, o, what[how]);
                cases++;
                setup(ww, wh);
                t_size = sizes[n].name, t_land = landscape, t_mode = "hidden";
                g_layout_cfg.single_screen = 1;
                if (how == 0) g_layout_cfg.touch_controls = LAYOUT_TOUCH_OFF;
                if (how == 1) g_layout_cfg.touch_controls = LAYOUT_TOUCH_AUTO, t_pads = 1;
                if (how == 2) setenv("ALBW_VPAD", "0", 1);
                relayout(0);
                if (vp_nbtn != 0) FAIL("R8 %d controls shown while hidden", vp_nbtn);
                vpad_menu_tap();
                SDL_Event e;
                memset(&e, 0, sizeof e);
                e.key.type = SDL_EVENT_KEY_DOWN;
                e.key.key = SDLK_AC_BACK;
                vpad_event(&e);
                if (!vpad_menu_tap()) FAIL("R8 Back does not open the menu");
                unsetenv("ALBW_VPAD");
            }
        }
    }
    for (size_t c = 0; c < NCTL; c++) {
        const char *what = area_pin[c].label;
        if (area_sum[c] < area_pin[c].area || area_none[c] > area_pin[c].none) {
            fprintf(stderr, "ui_reach_test: R9 %s lost touch area: %lld points over all cases (pinned %lld), none in "
                            "%d cases (pinned %d): a change took touch area from it\n", what, area_sum[c],
                    area_pin[c].area, area_none[c], area_pin[c].none);
            failures++;
        } else if (area_sum[c] != area_pin[c].area || area_none[c] != area_pin[c].none) {
            fprintf(stderr, "ui_reach_test: R9 %s gained touch area: %lld points (pinned %lld), none in %d cases "
                            "(pinned %d): raise its pin in area_pin[]\n", what, area_sum[c],
                    area_pin[c].area, area_none[c], area_pin[c].none);
            failures++;
        } else if (getenv("UI_REACH_VERBOSE")) {
            printf("ui_reach_test: R9 %s: %lld points, none in %d cases\n", what, area_sum[c], area_none[c]);
        }
    }
    for (size_t k = 0; k < sizeof known / sizeof known[0]; k++) {
        static const char *const part[3] = {"rule", "mode", "control"};
        for (int j = 0; j < 3 && known_hits[k]; j++) {
            const char *list = j == 0 ? known[k].rules : j == 1 ? known[k].modes : known[k].what;
            int n = nwords(list);
            if (known_seen[k][j] != (n >= 32 ? ~0u : (1u << n) - 1)) {
                fprintf(stderr, "ui_reach_test: known gap K%zu: a listed %s (%s) no longer occurs: take it off known[] "
                                "and UI-BASELINE.md 2.3\n", k + 1, part[j], list);
                failures++;
            }
        }
        if (!known_hits[k]) {
            fprintf(stderr, "ui_reach_test: known gap K%zu no longer occurs: take it off known[] and UI-BASELINE.md "
                            "2.3 (%s)\n", k + 1, known[k].why);
            failures++;
        } else if (known_hits[k] > known[k].count) {
            fprintf(stderr, "ui_reach_test: known gap K%zu grew: %d findings, %d allowed: a change put more controls "
                            "into it (UI_REACH_VERBOSE=1 lists them)\n", k + 1, known_hits[k], known[k].count);
            failures++;
        } else if (known_hits[k] < known[k].count) {
            fprintf(stderr, "ui_reach_test: known gap K%zu shrank: %d findings, %d listed: if no finding is new "
                            "(UI_REACH_LIST=1, before and after), lower its count in known[] and UI-BASELINE.md 2.3 "
                            "and set its digest to 0x%016llx\n", k + 1, known_hits[k], known[k].count,
                    (unsigned long long)known_sum[k]);
            failures++;
        } else if (known_sum[k] != known[k].digest) {
            fprintf(stderr, "ui_reach_test: known gap K%zu changed: %d findings as listed, but not the same ones "
                            "(digest 0x%016llx, listed 0x%016llx): a change fixed some and broke as many others "
                            "(UI_REACH_LIST=1, before and after, shows which)\n", k + 1, known_hits[k],
                    (unsigned long long)known_sum[k], (unsigned long long)known[k].digest);
            failures++;
        } else {
            printf("ui_reach_test: known gap K%zu: %d findings (%s)\n", k + 1, known_hits[k], known[k].why);
        }
    }
    if (failures) {
        fprintf(stderr, "ui_reach_test: %d failed (%d cases)\n", failures, cases);
        return 1;
    }
    printf("ui_reach_test: ok (%d cases)\n", cases);
    return 0;
}
