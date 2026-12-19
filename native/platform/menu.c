/* Pause workspace & in-game Name Entry overlay (#included by platform.c after ui_draw.c).
 *
 * 6 grouped sections (File, Display, Screens, Controls, Support, Advanced), responsive
 * desktop / handheld / compact layouts, Sol double-framed live preview + Zoom in-game
 * preview, Fable Lorule-violet modified dots + inline Confirm/Cancel + universal Reset,
 * and MTSDF proportional typography via ui_layout.c & ui_draw.c.
 */
#include "../arabic/archive.h"
#include <ctype.h>
#include <sys/stat.h>

#ifndef PLAT_UPDATE_UI_SEPARATE
#include "update_ui.c"
#else
#include "update_ui.h"
#endif

#if defined(__GNUC__) || defined(__clang__)
#define MENU_NOINLINE __attribute__((noinline))
#else
#define MENU_NOINLINE
#endif

#define SET_MAX 48
static char set_names[SET_MAX][64];
static int set_n, set_sel, set_scanned;
static void set_scan_once(void);
static int set_armed(void);

#define MI_BIND_BASE 200
enum {
    MI_RESUME, MI_WINDOWS, MI_SINGLE, MI_PRESET, MI_SWAP, MI_FILTER, MI_INTEGER,
    MI_RES, MI_FULLSCREEN, MI_EDIT, MI_CONTROLS, MI_QUIT, MI_STYLE,
    MI_BIND_DEV, MI_BIND_RESET, MI_SS_SLOT, MI_SS_SAVE, MI_SS_LOAD,
    MI_DBG_EFT, MI_DBG_FOG, MI_DBG_FPS, MI_DBG_SPEED, MI_WIDE, MI_RESET,
    MI_LOG_COPY, MI_LOG_FOLDER, MI_LOG_PATH, MI_REPORT, MI_DBG_LOG,
    MI_ABOUT_VER, MI_ABOUT_BUILD, MI_ABOUT_SITE,
    MI_SET_SEL, MI_SET_LOAD, MI_LANG,
    MI_WARP_COURSE, MI_WARP_ROOM, MI_WARP_GO, MI_SPAWN_SEL, MI_SPAWN_GO,
    MI_ZOOM, MI_ZOOM_PREVIEW, MI_SS_ITEMS, MI_SS_START, MI_TOUCH, MI_SCREEN2, MI_BRIGHT, MI_CONTRAST,
    MI_VSYNC, MI_SHADERS, MI_UPD_INSTALL, MI_UPD_STATUS, MI_UPD_CHECK,
    MI_RUMBLE, MI_RUMBLE_SUSTAIN, MI_RUMBLE_LOW_HP, MI_UI_SCALE,
    MI_CVD, MI_VOLUME, MI_AUDIO_DEV, MI_WALK_SPEED, MI_LED,
    MI_BG_PAUSE, MI_BG_MUTE, MI_BG_INPUT,
    MI_UPD_GET, MI_UPD_LATER, MI_UPD_SKIP, MI_PAD_LAYOUT, MI_TEXTURE_FOLDER,
    MI_FRAME_RATE,
    MI_COUNT
};

/* settings search (/, Ctrl+F, the header's Search pill; a controller's Back: Name Entry): while
 * active, the rows are every section's rows whose label, value or help text match the query */
static int g_search_on;
static char g_search_q[64];
static UiRect g_search_pill;   /* header pill, set by menu_draw (0 size: not drawn) */
static int g_menu_walk_pct;    /* slider mirror of input.cfg walk_speed */
static int menu_find_item(int mi, int *sec, int *row);
static MENU_NOINLINE void menu_search_open(int on);
static MENU_NOINLINE void menu_sync_scroll(void);
/* the save-state slot card (qol_plat.c): shown in place of the live preview while a slot row is selected */
static int g_slot_preview_shown;
static void plat_qol_slot_preview(const UiWorkspaceLayout *wl, int slot, int row);
static void plat_qol_menu_drawn(int fb_w, int fb_h);
int plat_text_entry(const char *initial, char *out, size_t n, unsigned max_len);   /* below (Name Entry) */

static int g_bind_pad;
static int g_bind_wait = -1;
static int g_confirm_mi = -1;
static uint32_t g_confirm_pad;   /* the active controller when g_confirm_mi was armed (0: none) */
/* F8: "Reset controls to default" as armed: the device, and for a controller its target and scope
 * (input_pad_reset_arm); confirm resets that, whichever controller is active by then */
static int g_bind_reset_pad;
static InputPadReset g_bind_reset;
static uint64_t g_confirm_armed_ns, g_upd_install_armed_ns, set_armed_ns;
static int g_hover_row = -1;
static int g_hover_sec = -1;
static float g_menu_scroll_y;
static int g_slider_drag_mi = -1;
static int g_scroll_drag;
static uint64_t g_menu_opened_ns;               /* menu_run_begin(): when the menu opened */
#define MENU_R3_GRACE_NS 250000000ull           /* R3 this soon after opening is ignored (see menu_event) */
#ifdef ALBW_ANDROID
static int g_input_hint_kind = 2; /* 0 = keyboard, 1 = gamepad, 2 = touch */
#else
static int g_input_hint_kind;     /* 0 = keyboard, 1 = gamepad, 2 = touch */
#endif
static UiWorkspaceLayout g_menu_wl;
static int g_menu_wl_valid;
static int g_menu_ensured_sec = -1;
static int g_menu_ensured_sel = -1;
static char g_menu_note_live[160];

static MENU_NOINLINE void menu_disarm_confirm(void) {
    if (g_confirm_mi >= 0) g_menu_wl_valid = 0;
    g_confirm_mi = -1;
    g_confirm_armed_ns = 0;
    g_upd_install_armed_ns = 0;
    set_armed_ns = 0;
}

static void menu_arm_confirm(int i) {
    g_confirm_mi = i;
    g_confirm_pad = input_active_pad(NULL, 0);   /* whose buttons the prompt's legend names */
    if (i == MI_BIND_RESET) {
        g_bind_reset_pad = g_bind_pad;
        input_pad_reset_arm(&g_bind_reset);
    }
    g_confirm_armed_ns = plat_ticks_ns();
    g_menu_wl_valid = 0;
}

static int menu_confirm_click_ready(void) {
    return !g_confirm_armed_ns || plat_ticks_ns() - g_confirm_armed_ns >= 350000000ull;
}

static MENU_NOINLINE void menu_enter_zoom_preview(void);

static int g_warp_course = -1, g_warp_room = 1;
static int g_spawn_sel;
static const int menu_speeds[] = { 25, 50, 100, 200, 0 };

static const char *const UI_SEC_NAMES[UI_SEC_COUNT] = {
    "File", "Display", "Screens", "Controls", "Support", "Advanced"
};

static const char *bind_action_label(int a) {
    static const char *const L[IN_ACTION_COUNT] = {
        "A", "B", "X", "Y", "L", "R", "ZL", "ZR", "Start", "Select",
        "D-Pad Up", "D-Pad Down", "D-Pad Left", "D-Pad Right",
        "Circle Pad Up", "Circle Pad Down", "Circle Pad Left", "Circle Pad Right",
        "C-Stick Up", "C-Stick Down", "C-Stick Left", "C-Stick Right",
        "Input Menu", "Esc Menu", "Bottom Menu", "Walk"
    };
    return (unsigned)a < IN_ACTION_COUNT ? L[a] : "?";
}

static MENU_NOINLINE void menu_set_note(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_menu_note, sizeof g_menu_note, fmt, ap);
    va_end(ap);
    snprintf(g_menu_note_live, sizeof g_menu_note_live, "%s", g_menu_note);
}

/* Display > Frame rate: 60 or 120 Hz (layout.cfg frame_rate; over ALBW_FPS from now on). Applies at once: frame
 * interpolation on / off for it and the swap interval (platform.c plat_frame_rate_apply) */
static MENU_NOINLINE void menu_frame_rate_set(int fr) {
    g_layout_cfg.frame_rate = fr == 120 ? 120 : 60;
    g_fps_env = 0;
    plat_frame_rate_apply(1);
    plat_layout_changed();   /* saved */
    fprintf(stderr, "platform: frame rate %d (Esc menu)\n", plat_frame_rate());
    if (plat_frame_rate() == 120 && !g_sub.active)
        menu_set_note("Saved; 120 Hz is off here: %s", pace_sub_reason_name(g_sub_reason));
}

/* PR #152 D4: the profile a controller edit changes: the active controller's [gamepad <GUID>] override when
 * that sets the field (the menu labels such rows "this controller"), else the [gamepad] defaults (inherited
 * fields; with an override section, "all controllers"). field: an InAction, or IN_EDIT_LAYOUT. *scope: 1 this
 * controller, 2 all controllers while the active one has its own section, 0 the defaults otherwise. */
static MENU_NOINLINE InputPadProfile *menu_pad_profile(InputConfig *c, int field, int *scope) {
    char guid[33];
    int ov = 0, has = 0;
    if (!input_active_pad_guid(guid, sizeof guid))
        for (int k = 0; k < c->n_overrides; k++) has |= !strcasecmp(c->overrides[k].guid, guid);
    InputPadProfile *p = input_edit_profile(c, guid, field, &ov);
    if (scope) *scope = ov ? 1 : has ? 2 : 0;
    return p;
}
static const char *menu_scope_suffix(int scope) {
    return scope == 1 ? " (this controller)" : scope == 2 ? " (all controllers)" : "";
}

/* reset: back to the default (the defaults' value, or an override's field cleared: it inherits again) */
static MENU_NOINLINE void bind_set_ex(int a, const char *name, int reset) {
    InputConfig c;
    input_get_config(&c);
    int scope = 0;
    char *dst = g_bind_pad ? menu_pad_profile(&c, a, &scope)->bind[a] : c.key[a];
    /* an override's "" inherits: clearing a controller's own binding writes "none" (unbound) */
    snprintf(dst, IN_BIND_LEN, "%s", scope == 1 && reset ? "" : scope == 1 && !name[0] ? "none" : name);
    if (input_set_config(&c) == 0 && input_save(NULL) == 0) {
        if (reset) menu_set_note("%s reset (saved%s)", bind_action_label(a), menu_scope_suffix(scope));
        else if (name[0]) menu_set_note("%s = %s (saved%s)", bind_action_label(a), name, menu_scope_suffix(scope));
        else menu_set_note("%s cleared (saved%s)", bind_action_label(a), menu_scope_suffix(scope));
        ui_osd_toast(bind_action_label(a), name[0] ? name : "Cleared", 1, 1500);
    } else {
        menu_set_note("Cannot save: %s", input_last_error());
    }
}
static MENU_NOINLINE void bind_set(int a, const char *name) { bind_set_ex(a, name, 0); }

static MENU_NOINLINE void warp_init(void) {
    if (g_warp_course >= 0) return;
    int c, r;
    if (dbg_in_game() && dbg_area(&c, &r) && dbg_courses[c].label && r <= dbg_courses[c].rooms)
        g_warp_course = c, g_warp_room = r;
}
static int warp_course(void) { return g_warp_course >= 0 ? g_warp_course : 0; }

static MENU_NOINLINE const char *spawn_choice(int *k, int *n) {
    int count = 0;
    dbg_enemy_here(-1, &count);
    if (n) *n = count;
    if (!dbg_in_game() || !count) return NULL;
    int i = g_spawn_sel % count;
    if (k) *k = i;
    return dbg_enemy_here(i, NULL);
}

static MENU_NOINLINE void menu_gl_init(void) {
    ui_gl_init();
}

static SDL_Window *menu_window(void) {
    if (g_separate && !layout_separate_visible(&g_layout_cfg, SCREEN_TOP) && win_bottom)
        return win_bottom;
    return win;
}

static int menu_fullscreen(void) {
    return (SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN) != 0;
}

static const char *log_file(void) {
    const char *p = getenv("ALBW_LOG_FILE");
    return p && *p ? p : NULL;
}

/* ------------------------------------------------------------------ Updater sync (ss_convert ABI kept) */
static MENU_NOINLINE int menu_upd_install_armed(void) {
    return (g_confirm_mi == MI_UPD_INSTALL) &&
           (g_upd_install_armed_ns && plat_ticks_ns() - g_upd_install_armed_ns < 8000000000ull);
}

static MENU_NOINLINE void menu_upd_install_label(char *buf, size_t n) {
    char v[ALBW_UPD_VER_MAX + 2];
    if (!update_ui_available(v, sizeof v)) snprintf(v, sizeof v, "update");
    if (menu_upd_install_armed())
        snprintf(buf, n, "Quit & install %s? (unsaved progress is lost)", v);
    else
        snprintf(buf, n, "Update to %s now", v);
}

static MENU_NOINLINE void menu_upd_install_exit(void) {
    if (update_ui_write_install_request() != 0) {
        fprintf(stderr, "update: failed to write one-shot install request token\n");
        menu_set_note("Cannot initiate update handoff (token write failed)");
        return;
    }
    fprintf(stderr, "update: handoff to the launcher for install (exit %d)\n", ALBW_UPD_EXIT_INSTALL);
    fflush(NULL);
    plat_shutdown();
    fflush(NULL);
    _exit(ALBW_UPD_EXIT_INSTALL);
}

static MENU_NOINLINE void menu_about_sync(void) {
    /* Kept out-of-line for ss_convert never_blocks ABI stability; items built dynamically by section */
    (void)update_ui_startup_status();
}

static MENU_NOINLINE void menu_update_sync(void) {
    update_ui_set_enabled(g_layout_cfg.update_check);
    if (update_ui_poll()) {
        char v[ALBW_UPD_VER_MAX + 2];
        if (update_ui_available(v, sizeof v))
            fprintf(stderr, "update: %s is available (Esc > Support)\n", v);
    }
    menu_about_sync();
}

static MENU_NOINLINE void menu_upd_install_press(void) {
    menu_update_sync();
    if (!update_ui_can_install()) {
        menu_disarm_confirm();
        menu_set_note("In-app update is not available for this release");
        return;
    }
    if (!menu_upd_install_armed()) {
        menu_arm_confirm(MI_UPD_INSTALL);
        g_upd_install_armed_ns = g_confirm_armed_ns;
        return;
    }
    menu_disarm_confirm();
    menu_upd_install_exit();
}

/* ------------------------------------------------------------------ Logs & Save Sets */
#define LOG_COPY_MAX (96 * 1024)
static MENU_NOINLINE void log_copy(void) {
    const char *path = log_file();
    if (!path) {
        menu_set_note("No log file: started from a terminal (output is in console)");
        ui_osd_toast("Log Copy", "No file (terminal)", 0, 1800);
        return;
    }
    fflush(stderr);
    FILE *f = fopen(path, "rb");
    if (!f) { menu_set_note("Cannot read %s", path); return; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f), from = n > LOG_COPY_MAX ? n - LOG_COPY_MAX : 0;
    fseek(f, from, SEEK_SET);
    char *buf = (char *)malloc(LOG_COPY_MAX + 512);
    if (!buf) { fclose(f); return; }
    const char *ver = getenv("ALBW_VERSION");
    const char *ren = (const char *)glGetString(GL_RENDERER);
    int h = snprintf(buf, 400, "ALBW native port %s | %s | %s\n%s",
                     ver && *ver ? ver : "(version unknown)", SDL_GetPlatform(),
                     ren ? ren : "(unknown)", from ? "[log start cut off]\n" : "");
    size_t hoff = h < 0 ? 0u : ((size_t)h >= 400u ? 399u : (size_t)h);
    size_t got = fread(buf + hoff, 1, LOG_COPY_MAX, f);
    fclose(f);
    buf[hoff + got] = 0;
    if (SDL_SetClipboardText(buf)) {
        menu_set_note("Log copied (%zu KB): paste into your GitHub issue", (hoff + got + 1023) / 1024);
        ui_osd_toast("Log Copied", "In clipboard", 1, 1800);
    } else {
        menu_set_note("Cannot copy: %s", SDL_GetError());
    }
    free(buf);
}

static MENU_NOINLINE void log_enable(void) {
    if (log_file()) { menu_set_note("Logging active: %s", log_file()); return; }
    const char *home = getenv("HOME"), *xs = getenv("XDG_STATE_HOME");
    static char path[1024];
    if (xs && *xs) snprintf(path, sizeof path, "%s/albw-port/", xs);
    else snprintf(path, sizeof path, "%s/.local/state/albw-port/", home && *home ? home : ".");
    SDL_CreateDirectory(path);
    strncat(path, "last-run.log", sizeof path - strlen(path) - 1);
    int rot = qol_rotate_log(path);   /* the previous log stays as last-run.log.1 (bug reports) */
    if (!freopen(path, rot < 0 ? "a" : "w", stderr)) { menu_set_note("Cannot write %s", path); return; }
    setvbuf(stderr, NULL, _IONBF, 0);
    static char env[1100];
    snprintf(env, sizeof env, "ALBW_LOG_FILE=%s", path);
    putenv(env);
    menu_set_note("Logging to %s", path);
    ui_osd_toast("Logging", "Enabled", 1, 1600);
}

static MENU_NOINLINE void log_folder(void) {
    const char *path = log_file();
    if (!path) { menu_set_note("No log file: started from a terminal"); return; }
    char dir[1024], url[1100];
    snprintf(dir, sizeof dir, "%s", path);
    for (char *c = dir; *c; c++) if (*c == '\\') *c = '/';
    char *sl = strrchr(dir, '/');
    if (sl) *sl = 0;
    snprintf(url, sizeof url, dir[1] == ':' ? "file:///%s" : "file://%s", dir);
    if (!SDL_OpenURL(url)) menu_set_note("Cannot open folder: %s", dir);
}

const char *albw_save_root(void);
int albw_list_subdirs(const char *dir, char (*names)[64], int max);
static int set_armed(void) {
    return (g_confirm_mi == MI_SET_LOAD) &&
           (set_armed_ns && plat_ticks_ns() - set_armed_ns < 3000000000ull);
}

static void set_dirs(char *sets, size_t n, char *backup, size_t m) {
    char root[1024];
    snprintf(root, sizeof root, "%s", albw_save_root());
    char *sl = strrchr(root, '/');
    if (!sl) sl = strrchr(root, '\\');
    if (sl) *sl = 0;
    snprintf(sets, n, "%s/save-sets", root);
    snprintf(backup, m, "%s/save-backup", root);
}

static int set_cmp(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }

static MENU_NOINLINE void set_scan(void) {
    char sets[1100], bk[1100];
    set_dirs(sets, sizeof sets, bk, sizeof bk);
    char keep[64] = "";
    if (set_n) snprintf(keep, sizeof keep, "%s", set_names[set_sel]);
    mkdir(sets, 0755);
    set_n = albw_list_subdirs(sets, set_names, SET_MAX);
    qsort(set_names, (size_t)set_n, sizeof set_names[0], set_cmp);
    set_sel = 0;
    for (int k = 0; k < set_n; k++) if (!strcmp(set_names[k], keep)) set_sel = k;
    set_scanned = 1;
}
static void set_scan_once(void) { if (!set_scanned) set_scan(); }

static int copy_file(const char *from, const char *to) {
    FILE *in = fopen(from, "rb");
    if (!in) return -1;
    FILE *out = fopen(to, "wb");
    if (!out) { fclose(in); return -1; }
    char buf[8192];
    size_t k;
    int rc = 0;
    while ((k = fread(buf, 1, sizeof buf, in)) > 0)
        if (fwrite(buf, 1, k, out) != k) { rc = -1; break; }
    if (ferror(in)) rc = -1;
    fclose(in);
    if (fclose(out) != 0) rc = -1;
    if (rc != 0) remove(to);
    return rc;
}

static int same_file(const char *a, const char *b) {
    FILE *fa = fopen(a, "rb"), *fb = fopen(b, "rb");
    int same = fa && fb;
    while (same) {
        char x[4096], y[4096];
        size_t nx = fread(x, 1, sizeof x, fa), ny = fread(y, 1, sizeof y, fb);
        if (nx != ny || memcmp(x, y, nx)) same = 0;
        else if (nx == 0) break;
    }
    if (fa) fclose(fa);
    if (fb) fclose(fb);
    return same;
}

static MENU_NOINLINE int set_load_backup(const char *dst, const char *bdir, const char *bk,
                                         const char *const *files, size_t nfiles) {
    if (mkdir(bk, 0755) != 0 && errno != EEXIST) return -1;
    if (mkdir(bdir, 0755) != 0) return -1;
    for (size_t k = 0; k < nfiles; k++) {
        char a[1500], b[1500];
        snprintf(a, sizeof a, "%s/%s", dst, files[k]);
        snprintf(b, sizeof b, "%s/%s", bdir, files[k]);
        errno = 0;
        FILE *t = fopen(a, "rb");
        if (!t) {
            if (errno == ENOENT) continue;
            return -1;
        }
        fclose(t);
        t = fopen(b, "rb");
        if (t) { fclose(t); return -1; }
        if (copy_file(a, b) != 0) return -1;
    }
    return 0;
}

static MENU_NOINLINE void set_load(void) {
    set_scan();
    if (!set_n) {
        char sets[1100], bk[1100];
        set_dirs(sets, sizeof sets, bk, sizeof bk);
        menu_disarm_confirm();
        menu_set_note("No save sets: add folders to %s", sets);
        return;
    }
    if (!set_armed()) {
        menu_arm_confirm(MI_SET_LOAD);
        set_armed_ns = g_confirm_armed_ns;
        return;
    }
    menu_disarm_confirm();
    static const char *const files[] = { "Save_0.bin", "Save_1.bin", "Save_2.bin", "SaveCommon.bin" };
    char sets[1100], bk[1100], src[1400], dst[1400], bdir[1300];
    set_dirs(sets, sizeof sets, bk, sizeof bk);
    snprintf(dst, sizeof dst, "%s/savedata", albw_save_root());
    int copied = 0, differs = 0;
    for (size_t k = 0; k < sizeof files / sizeof *files; k++) {
        char a[1500], b[1500];
        snprintf(a, sizeof a, "%s/%s", dst, files[k]);
        snprintf(b, sizeof b, "%s/%s/%s", sets, set_names[set_sel], files[k]);
        errno = 0;
        FILE *t = fopen(a, "rb");
        if (!t) {
            if (errno == ENOENT) continue;
            menu_set_note("Backup failed: save files left unchanged");
            return;
        }
        fclose(t);
        if (!same_file(a, b)) {
            snprintf(b, sizeof b, "%s/%s/savedata/%s", sets, set_names[set_sel], files[k]);
            if (!same_file(a, b)) differs = 1;
        }
    }
    snprintf(bdir, sizeof bdir, "%s/%ld", bk, (long)time(NULL));
    if (differs && set_load_backup(dst, bdir, bk, files, sizeof files / sizeof *files) != 0) {
        menu_set_note("Backup failed: save files left unchanged");
        return;
    }
    mkdir(dst, 0755);
    for (size_t k = 0; k < sizeof files / sizeof *files; k++) {
        char b[1500];
        snprintf(src, sizeof src, "%s/%s/%s", sets, set_names[set_sel], files[k]);
        FILE *t = fopen(src, "rb");
        if (!t) { snprintf(src, sizeof src, "%s/%s/savedata/%s", sets, set_names[set_sel], files[k]); t = fopen(src, "rb"); }
        if (!t) continue;
        fclose(t);
        snprintf(b, sizeof b, "%s/%s", dst, files[k]);
        if (copy_file(src, b) == 0) copied++;
    }
    if (!copied) { menu_set_note("Set %s has no Save_*.bin files", set_names[set_sel]); return; }
    fprintf(stderr, "menu: save set %s loaded (%d files%s%s)\n", set_names[set_sel], copied,
            differs ? ", backup in " : ", no backup needed", differs ? bdir : "");
    plat_restart();
}

static void route_saveset(const char *name) {
    set_scan();
    for (int k = 0; k < set_n; k++) if (!strcmp(set_names[k], name)) set_sel = k;
    fprintf(stderr, "route: saveset %s (%d sets)\n", set_n ? set_names[set_sel] : "-", set_n);
    set_load();
    set_load();
}

/* ------------------------------------------------------------------ Sliders & Toggles */
static void menu_zoom_set(int percent) {
    if (plat_zoom_set(percent)) {
        char zval[16];
        snprintf(zval, sizeof zval, "%d%%", g_layout_cfg.zoom);
        menu_set_note("Zoom %d%% saved. Press P or click Preview to test live in-game", g_layout_cfg.zoom);
        ui_osd_toast("Zoom", zval, 0, 1400);
    }
}

static MENU_NOINLINE int *slider_ptr(int i, int *lo, int *hi, int *step) {
    if (i == MI_ZOOM) { *lo = LAYOUT_ZOOM_MIN; *hi = LAYOUT_ZOOM_MAX; *step = 10; return &g_layout_cfg.zoom; }
    if (i == MI_BRIGHT) { *lo = LAYOUT_PIC_MIN; *hi = LAYOUT_PIC_MAX; *step = 5; return &g_layout_cfg.brightness; }
    if (i == MI_CONTRAST) { *lo = LAYOUT_PIC_MIN; *hi = LAYOUT_PIC_MAX; *step = 5; return &g_layout_cfg.contrast; }
    if (i == MI_UI_SCALE) { *lo = LAYOUT_UI_SCALE_MIN; *hi = LAYOUT_UI_SCALE_MAX; *step = 5; return &g_layout_cfg.ui_scale; }
    if (i == MI_RUMBLE_SUSTAIN) { *lo = 0; *hi = 100; *step = 10; return &g_layout_cfg.rumble_sustain; }
    if (i == MI_VOLUME) { *lo = 0; *hi = 100; *step = 5; return &g_layout_cfg.volume; }
    if (i == MI_WALK_SPEED) {
        *lo = IN_WALK_MIN; *hi = IN_WALK_MAX; *step = 5;
        g_menu_walk_pct = input_walk_speed();
        return &g_menu_walk_pct;
    }
    return NULL;
}

static MENU_NOINLINE void menu_slider_set(int i, int v) {
    int lo, hi, step;
    int *p = slider_ptr(i, &lo, &hi, &step);
    if (!p) return;
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    if (i == MI_ZOOM) { menu_zoom_set(v); return; }
    if (v == *p) return;
    *p = v;
    if (i == MI_RUMBLE_SUSTAIN) {
        rumble_set_sustain(v / 100.0f);
        if (layout_save(&g_layout_cfg, NULL))
            menu_set_note("Cannot save rumble sustain setting");
    } else if (i == MI_VOLUME) {
        aud_out_set_volume(qol_volume_gain(v));
        if (layout_save(&g_layout_cfg, NULL)) menu_set_note("Cannot save volume setting");
    } else if (i == MI_WALK_SPEED) {
        input_set_walk_speed(v);
        if (input_save(NULL)) menu_set_note("Cannot save: %s", input_last_error());
    } else {
        plat_layout_changed();
    }
}

static MENU_NOINLINE void menu_shader_loading_toggle(void) {
    g_layout_cfg.shader_startup = !g_layout_cfg.shader_startup;
    plat_layout_changed();
    menu_set_note("Shader loading saved; applies on next launch");
}

static MENU_NOINLINE void menu_rumble_low_hp_toggle(void) {
    g_layout_cfg.rumble_low_hp = !g_layout_cfg.rumble_low_hp;
    rumble_hooks_set_low_hp(g_layout_cfg.rumble_low_hp);
    if (layout_save(&g_layout_cfg, NULL))
        menu_set_note("Cannot save low-HP rumble setting");
}

/* ------------------------------------------------------------------ Conflict Detection & Defaults */
static int tok_eq_ci(const char *a, int alen, const char *b, int blen) {
    if (alen != blen) return 0;
    for (int i = 0; i < alen; i++) {
        unsigned char ca = (unsigned char)a[i], cb = (unsigned char)b[i];
        if (tolower(ca) != tolower(cb)) return 0;
    }
    return 1;
}

static int bind_is_empty(const char *s) {
    if (!s) return 1;
    while (*s == ' ' || *s == '\t') s++;
    if (!*s) return 1;
    const char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t')) e--;
    return tok_eq_ci(s, (int)(e - s), "none", 4);
}

typedef struct {
    const char *tok[3];
    int len[3];
    int nt;
} BindAltSpan;

static int bind_parse_alts(const char *s, BindAltSpan out[6]) {
    int na = 0;
    if (!s || !*s) return 0;
    const char *p = s;
    while (*p && na < 6) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (!*p) break;
        const char *e = p;
        while (*e && *e != ',') e++;
        BindAltSpan alt = { {0}, {0}, 0 };
        int skip_alt = 0;
        const char *q = p;
        while (q < e) {
            while (q < e && (*q == ' ' || *q == '\t' || *q == '&')) q++;
            if (q >= e) break;
            const char *te = q;
            while (te < e && *te != '&') te++;
            const char *tt = te;
            while (tt > q && (tt[-1] == ' ' || tt[-1] == '\t')) tt--;
            int tl = (int)(tt - q);
            if (tl > 0) {
                if (tok_eq_ci(q, tl, "auto", 4) || tok_eq_ci(q, tl, "none", 4)) {
                    skip_alt = 1;
                } else if (alt.nt < 3) {
                    int dup = 0;
                    for (int k = 0; k < alt.nt; k++) {
                        if (tok_eq_ci(alt.tok[k], alt.len[k], q, tl)) { dup = 1; break; }
                    }
                    if (!dup) {
                        alt.tok[alt.nt] = q;
                        alt.len[alt.nt] = tl;
                        alt.nt++;
                    }
                }
            }
            q = te;
        }
        if (!skip_alt && alt.nt > 0)
            out[na++] = alt;
        p = e;
    }
    return na;
}

static int bind_alt_is_subset(const BindAltSpan *sub, const BindAltSpan *sup) {
    if (sub->nt <= 0 || sub->nt > sup->nt) return 0;
    for (int i = 0; i < sub->nt; i++) {
        int found = 0;
        for (int j = 0; j < sup->nt; j++) {
            if (tok_eq_ci(sub->tok[i], sub->len[i], sup->tok[j], sup->len[j])) {
                found = 1;
                break;
            }
        }
        if (!found) return 0;
    }
    return 1;
}

static int bind_alts_conflict(const char *s1, int act1, const char *s2, int act2) {
    BindAltSpan a1[6], a2[6];
    int n1 = bind_parse_alts(s1, a1);
    int n2 = bind_parse_alts(s2, a2);
    for (int i = 0; i < n1; i++) {
        for (int j = 0; j < n2; j++) {
            int sub12 = bind_alt_is_subset(&a1[i], &a2[j]);
            int sub21 = bind_alt_is_subset(&a2[j], &a1[i]);
            if (sub12 && sub21) return 1;
            if (sub12 && act2 < IN_MENU) return 1;
            if (sub21 && act1 < IN_MENU) return 1;
        }
    }
    return 0;
}

static MENU_NOINLINE int menu_bind_conflict(int a, char *out, size_t n) {
    if (a < 0 || a >= IN_ACTION_COUNT) return 0;
    InputConfig c;
    input_get_config(&c);
    /* PR #152 D4: the active controller's effective bindings (its own where it sets them, else the inherited
     * [gamepad] ones), the ones its rows show and edit */
    const char *cur = g_bind_pad ? menu_pad_profile(&c, a, NULL)->bind[a] : c.key[a];
    if (bind_is_empty(cur)) return 0;
    int hits = 0;
    if (out && n) out[0] = 0;
    for (int b = 0; b < IN_ACTION_COUNT; b++) {
        if (b == a) continue;
        /* Single-screen toggle / menu hotkeys don't conflict across opposing domains unless literally same group, still flag clearly */
        const char *other = g_bind_pad ? menu_pad_profile(&c, b, NULL)->bind[b] : c.key[b];
        if (bind_alts_conflict(cur, a, other, b)) {
            if (out && n) {
                size_t len = strlen(out);
                snprintf(out + len, n - len, "%s%s", hits ? ", " : "", bind_action_label(b));
            }
            hits++;
        }
    }
    return hits;
}

static MENU_NOINLINE int menu_item_modified(int i, char *def_buf, size_t def_n) {
    LayoutConfig def;
    layout_defaults(&def);
    if (def_buf && def_n) def_buf[0] = 0;
    if (i >= MI_BIND_BASE && i < MI_BIND_BASE + IN_ACTION_COUNT) {
        int a = i - MI_BIND_BASE;
        InputConfig cur, id;
        input_get_config(&cur);
        input_defaults(&id);
        /* a controller's own binding (D4): its default is the inherited [gamepad] one, which reset restores */
        int scope = 0;
        const char *sc = g_bind_pad ? menu_pad_profile(&cur, a, &scope)->bind[a] : cur.key[a];
        const char *sd = g_bind_pad ? (scope == 1 ? cur.pad.bind[a] : id.pad.bind[a]) : id.key[a];
        const char *nc = bind_is_empty(sc) ? "" : sc;
        const char *nd = bind_is_empty(sd) ? "" : sd;
        int tog = (cur.toggle >> a) & 1;   /* hold-to-toggle (T / right-stick click) */
        int mod = strcmp(nc, nd) != 0 || tog;
        if (mod && def_buf) snprintf(def_buf, def_n, "Default: %s%s", nd[0] ? nd : "-", tog ? ", hold" : "");
        return mod;
    }
    int mod = 0;
    switch (i) {
    case MI_LANG: mod = g_layout_cfg.language != def.language; if (mod && def_buf) snprintf(def_buf, def_n, "Default: System"); break;
    case MI_FULLSCREEN: mod = menu_fullscreen() != def.fullscreen; if (mod && def_buf) snprintf(def_buf, def_n, "Default: Off"); break;
    case MI_RES: mod = render_get_scale() != def.render_scale; if (mod && def_buf) snprintf(def_buf, def_n, "Default: 1x (400x240)"); break;
    case MI_WIDE: mod = plat_widescreen_effective() != def.widescreen; if (mod && def_buf) snprintf(def_buf, def_n, "Default: Off"); break;
    case MI_ZOOM: mod = g_layout_cfg.zoom != def.zoom; if (mod && def_buf) snprintf(def_buf, def_n, "Default: 100%%"); break;
    case MI_BRIGHT: mod = g_layout_cfg.brightness != def.brightness; if (mod && def_buf) snprintf(def_buf, def_n, "Default: 100%%"); break;
    case MI_CONTRAST: mod = g_layout_cfg.contrast != def.contrast; if (mod && def_buf) snprintf(def_buf, def_n, "Default: 100%%"); break;
    case MI_FILTER: mod = g_layout_cfg.linear_filter != def.linear_filter; if (mod && def_buf) snprintf(def_buf, def_n, "Default: Smooth"); break;
    case MI_INTEGER: mod = g_layout_cfg.integer_scale != def.integer_scale; if (mod && def_buf) snprintf(def_buf, def_n, "Default: Off"); break;
    case MI_VSYNC: mod = g_layout_cfg.vsync != def.vsync; if (mod && def_buf) snprintf(def_buf, def_n, "Default: Auto"); break;
    case MI_FRAME_RATE: mod = plat_frame_rate() != def.frame_rate; if (mod && def_buf) snprintf(def_buf, def_n, "Default: 60 Hz"); break;
    case MI_UI_SCALE: mod = g_layout_cfg.ui_scale != def.ui_scale; if (mod && def_buf) snprintf(def_buf, def_n, "Default: 100%%"); break;
    case MI_STYLE: mod = g_layout_cfg.menu_centered != def.menu_centered; if (mod && def_buf) snprintf(def_buf, def_n, "Default: Workspace"); break;
    case MI_WINDOWS: mod = g_separate != def.separate; if (mod && def_buf) snprintf(def_buf, def_n, "Default: Two windows"); break;
    case MI_SINGLE: mod = g_layout_cfg.single_screen != def.single_screen; if (mod && def_buf) snprintf(def_buf, def_n, "Default: Off"); break;
    case MI_SS_START: mod = g_layout_cfg.ss_start != def.ss_start; if (mod && def_buf) snprintf(def_buf, def_n, "Default: Start"); break;
    case MI_SS_ITEMS: mod = g_layout_cfg.ss_items != def.ss_items; if (mod && def_buf) snprintf(def_buf, def_n, "Default: On"); break;
    case MI_PRESET:
        if (g_separate) { mod = (!layout_separate_visible(&g_layout_cfg, SCREEN_TOP) || !layout_separate_visible(&g_layout_cfg, SCREEN_BOTTOM)); if (mod && def_buf) snprintf(def_buf, def_n, "Default: Both"); }
        else { mod = g_layout_cfg.preset != def.preset; if (mod && def_buf) snprintf(def_buf, def_n, "Default: %s", layout_preset_name(def.preset)); }
        break;
    case MI_SWAP:
        mod = (g_layout_cfg.preset == LAYOUT_CUSTOM ? g_layout_cfg.custom_front != def.custom_front : g_layout_cfg.swap != def.swap);
        if (mod && def_buf) snprintf(def_buf, def_n, "Default: %s", g_layout_cfg.preset == LAYOUT_CUSTOM ? "Bottom front" : "Off");
        break;
    case MI_TOUCH: mod = g_layout_cfg.touch_controls != def.touch_controls; if (mod && def_buf) snprintf(def_buf, def_n, "Default: On"); break;
    case MI_SCREEN2: mod = g_layout_cfg.second_screen != def.second_screen; if (mod && def_buf) snprintf(def_buf, def_n, "Default: Auto"); break;
    case MI_RUMBLE: mod = g_layout_cfg.rumble != def.rumble; if (mod && def_buf) snprintf(def_buf, def_n, "Default: High"); break;
    case MI_RUMBLE_SUSTAIN: mod = g_layout_cfg.rumble_sustain != def.rumble_sustain; if (mod && def_buf) snprintf(def_buf, def_n, "Default: 60%%"); break;
    case MI_RUMBLE_LOW_HP: mod = g_layout_cfg.rumble_low_hp != def.rumble_low_hp; if (mod && def_buf) snprintf(def_buf, def_n, "Default: Off"); break;
    case MI_CVD: mod = g_layout_cfg.cvd != def.cvd; if (mod && def_buf) snprintf(def_buf, def_n, "Default: Off"); break;
    case MI_VOLUME: mod = g_layout_cfg.volume != def.volume; if (mod && def_buf) snprintf(def_buf, def_n, "Default: 100%%"); break;
    case MI_AUDIO_DEV: mod = g_layout_cfg.audio_device[0] != 0; if (mod && def_buf) snprintf(def_buf, def_n, "Default: System default"); break;
    case MI_WALK_SPEED: mod = input_walk_speed() != IN_WALK_DEFAULT; if (mod && def_buf) snprintf(def_buf, def_n, "Default: %d%%", IN_WALK_DEFAULT); break;
    case MI_LED: mod = g_layout_cfg.gamepad_led != def.gamepad_led; if (mod && def_buf) snprintf(def_buf, def_n, "Default: Off"); break;
    case MI_BG_PAUSE: mod = g_layout_cfg.bg_pause != def.bg_pause; if (mod && def_buf) snprintf(def_buf, def_n, "Default: Off"); break;
    case MI_BG_MUTE: mod = g_layout_cfg.bg_mute != def.bg_mute; if (mod && def_buf) snprintf(def_buf, def_n, "Default: Off"); break;
    case MI_BG_INPUT: mod = g_layout_cfg.bg_input != def.bg_input; if (mod && def_buf) snprintf(def_buf, def_n, "Default: Off"); break;
    case MI_UPD_CHECK: mod = g_layout_cfg.update_check != def.update_check; if (mod && def_buf) snprintf(def_buf, def_n, "Default: On"); break;
    case MI_SHADERS: mod = g_layout_cfg.shader_startup != def.shader_startup; if (mod && def_buf) snprintf(def_buf, def_n, "Default: At start"); break;
    case MI_DBG_FPS: mod = g_layout_cfg.fps_mode != def.fps_mode; if (mod && def_buf) snprintf(def_buf, def_n, "Default: Off"); break;
    case MI_DBG_SPEED: mod = g_dbg_speed != 100; if (mod && def_buf) snprintf(def_buf, def_n, "Default: 100%%"); break;
    case MI_DBG_EFT: mod = g_dbg_eft_off != 0; if (mod && def_buf) snprintf(def_buf, def_n, "Default: On"); break;
    case MI_DBG_FOG: mod = g_dbg_fog_off != 0; if (mod && def_buf) snprintf(def_buf, def_n, "Default: On"); break;
    default: break;
    }
    return mod;
}

/* Keep the preview out of every unrelated layout save. Only MI_LANG being
 * armed makes pending_language live. Moving away or cancelling discards it. */
static const char *const language_names[] = {
    "System", "English", "French", "German", "Italian", "Spanish", "Arabic", "Portuguese", "Chinese"
};
static int pending_language;

static int menu_language(void) {
    return g_confirm_mi == MI_LANG ? pending_language : g_layout_cfg.language;
}

static void menu_preview_language(int choice) {
    menu_disarm_confirm();
    if (cfg_language_forced()) {
        menu_set_note("Language locked by ALBW_LANGUAGE");
        return;
    }
    if (choice == g_layout_cfg.language) return;
    pending_language = choice;
    menu_arm_confirm(MI_LANG);
}

static MENU_NOINLINE int menu_reset_item(int i) {
    LayoutConfig def;
    layout_defaults(&def);
    if (!menu_item_modified(i, NULL, 0)) return 0;

    if (i >= MI_BIND_BASE && i < MI_BIND_BASE + IN_ACTION_COUNT) {
        int a = i - MI_BIND_BASE;
        InputConfig id;
        input_defaults(&id);
        uint32_t tog = input_toggle_actions();
        if (tog & (1u << a)) input_set_toggle_actions(tog & ~(1u << a));   /* saved by bind_set */
        bind_set_ex(a, g_bind_pad ? id.pad.bind[a] : id.key[a], 1);
        return 1;
    }
    switch (i) {
    case MI_LANG: menu_preview_language(def.language); return 1;
    case MI_FULLSCREEN: plat_fullscreen_set(def.fullscreen); break;
    case MI_RES: plat_apply_render_scale(def.render_scale); g_layout_cfg.render_scale = render_get_scale(); plat_layout_changed(); break;
    case MI_WIDE: plat_widescreen_set(def.widescreen); break;
    case MI_ZOOM: plat_zoom_set(def.zoom); break;
    case MI_BRIGHT: g_layout_cfg.brightness = def.brightness; plat_layout_changed(); break;
    case MI_CONTRAST: g_layout_cfg.contrast = def.contrast; plat_layout_changed(); break;
    case MI_FILTER: g_layout_cfg.linear_filter = def.linear_filter; plat_layout_changed(); break;
    case MI_INTEGER: g_layout_cfg.integer_scale = def.integer_scale; plat_layout_changed(); break;
    case MI_VSYNC: g_layout_cfg.vsync = def.vsync; plat_apply_vsync(); plat_layout_changed(); break;
    case MI_FRAME_RATE: menu_frame_rate_set(def.frame_rate); break;
    case MI_UI_SCALE: g_layout_cfg.ui_scale = def.ui_scale; plat_layout_changed(); break;
    case MI_STYLE: g_layout_cfg.menu_centered = def.menu_centered; plat_layout_changed(); break;
    case MI_WINDOWS: if (g_layout_cfg.single_screen) plat_single_screen_set(0); if (g_separate != def.separate) plat_set_windows(def.separate, 1); break;
    case MI_SINGLE: plat_single_screen_set(def.single_screen); break;
    case MI_SS_START: g_layout_cfg.ss_start = def.ss_start; plat_layout_changed(); break;
    case MI_SS_ITEMS: g_layout_cfg.ss_items = def.ss_items; plat_layout_changed(); break;
    case MI_PRESET:
        if (g_separate) { g_layout_cfg.preset = LAYOUT_DEFAULT; plat_layout_changed(); plat_windows_visibility(); }
        else { g_layout_cfg.preset = def.preset; plat_layout_changed(); }
        break;
    case MI_SWAP:
        if (g_layout_cfg.preset == LAYOUT_CUSTOM) g_layout_cfg.custom_front = def.custom_front;
        else g_layout_cfg.swap = def.swap;
        plat_layout_changed();
        break;
    case MI_TOUCH: g_layout_cfg.touch_controls = def.touch_controls; plat_layout_changed(); break;
    case MI_SCREEN2: g_layout_cfg.second_screen = def.second_screen; plat_layout_changed(); break;
    case MI_RUMBLE: g_layout_cfg.rumble = def.rumble; rumble_set_level(def.rumble); layout_save(&g_layout_cfg, NULL); break;
    case MI_RUMBLE_SUSTAIN: g_layout_cfg.rumble_sustain = def.rumble_sustain; rumble_set_sustain(def.rumble_sustain / 100.0f); layout_save(&g_layout_cfg, NULL); break;
    case MI_RUMBLE_LOW_HP: g_layout_cfg.rumble_low_hp = def.rumble_low_hp; rumble_hooks_set_low_hp(0); layout_save(&g_layout_cfg, NULL); break;
    case MI_CVD: g_layout_cfg.cvd = def.cvd; layout_save(&g_layout_cfg, NULL); break;
    case MI_VOLUME: g_layout_cfg.volume = def.volume; aud_out_set_volume(1.0f); layout_save(&g_layout_cfg, NULL); break;
    case MI_AUDIO_DEV: g_layout_cfg.audio_device[0] = 0; aud_out_set_device(""); layout_save(&g_layout_cfg, NULL); break;
    case MI_WALK_SPEED: input_set_walk_speed(IN_WALK_DEFAULT); input_save(NULL); break;
    case MI_LED: g_layout_cfg.gamepad_led = def.gamepad_led; layout_save(&g_layout_cfg, NULL); break;
    case MI_BG_PAUSE: g_layout_cfg.bg_pause = def.bg_pause; layout_save(&g_layout_cfg, NULL); break;
    case MI_BG_MUTE: g_layout_cfg.bg_mute = def.bg_mute; plat_qol_bg_sync(); layout_save(&g_layout_cfg, NULL); break;
    case MI_BG_INPUT: g_layout_cfg.bg_input = def.bg_input; plat_qol_bg_sync(); layout_save(&g_layout_cfg, NULL); break;
    case MI_UPD_CHECK: g_layout_cfg.update_check = def.update_check; update_ui_set_enabled(def.update_check); layout_save(&g_layout_cfg, NULL); break;
    case MI_SHADERS: g_layout_cfg.shader_startup = def.shader_startup; plat_layout_changed(); break;
    case MI_DBG_FPS: g_layout_cfg.fps_mode = def.fps_mode; g_dbg_show_fps = 0; plat_layout_changed(); plat_layout_title(); break;
    case MI_DBG_SPEED: g_dbg_speed = 100; break;
    case MI_DBG_EFT: g_dbg_eft_off = 0; break;
    case MI_DBG_FOG: g_dbg_fog_off = 0; break;
    default: return 0;
    }
    ui_osd_toast("Reset Default", "Restored", 1, 1400);
    menu_set_note("Setting restored to default");
    return 1;
}

/* ------------------------------------------------------------------ Item Strings, Help & Activation */
static MENU_NOINLINE const char *menu_help(int i) {
    if (i >= MI_BIND_BASE + IN_WALK && i < MI_BIND_BASE + IN_ACTION_COUNT)
        return "Hold for a slow walk (Walk speed). Enter / A binds; T / right-stick click makes it hold-to-toggle.";
    if (i >= MI_BIND_BASE && i < MI_BIND_BASE + IN_ACTION_COUNT && (IN_TOGGLE_ACTIONS & (1u << (i - MI_BIND_BASE))))
        return "Enter / A binds a new key or button; Delete clears; Backspace / X restores default; T / right-stick click toggles hold-to-toggle.";
    if (i >= MI_BIND_BASE)
        return "Press Enter / A or click to bind a new key or button. Delete clears; Backspace / X restores default.";
    switch (i) {
    case MI_RESUME: return "Close the pause workspace and resume gameplay.";
    case MI_SS_SLOT: return "Select which of the 10 save-state slots Save and Load operate on.";
    case MI_SS_SAVE: return "Save an instant snapshot of game state to the active slot (shortcut F6).";
    case MI_SS_LOAD: return "Restore the saved snapshot from the active slot (shortcut F7).";
    case MI_SET_SEL: return "Select a speedrun or practice save-set folder from save-sets/.";
    case MI_SET_LOAD: return "Back up current save files, apply the selected save set, and restart.";
    case MI_LANG:
#ifdef ALBW_ANDROID   /* no README or ~/.local on a phone: the app's own folder (android.c makes both). The whole
                       * path first: a portrait phone's detail card shows 2 or 3 lines (menu_help_fit_test) */
        if (menu_language() == 7)
            return "Android/data/io.github.spacestate1.albwnative/files/.local/share/albw-port/portuguese: "
                   "copy the translation files here, then restart.";
        if (menu_language() == 8)
            return "Android/data/io.github.spacestate1.albwnative/files/.local/share/albw-port/chinese: "
                   "copy the translation files here, then restart.";
#else
        if (menu_language() == 7) return "Needs the translation files in the portuguese folder (see README). Restart to apply.";
        if (menu_language() == 8) return "Needs the translation files in the chinese folder (see README). Restart to apply.";
#endif
        return "Use < and > to choose a language. Restart to apply. Unsaved progress will be lost.";
    case MI_CONTROLS: return "Reload input.cfg from disk after manual edits.";
    case MI_RESET: return "Restart the game cleanly from boot. Unsaved game progress is lost.";
    case MI_QUIT: return "Close the application safely.";
    case MI_PAD_LAYOUT: return "Nintendo uses A on the right. Xbox uses A below. Labels follows the controller. Custom bindings stay in place.";
    case MI_BIND_DEV: return "Switch between keyboard keys and controller buttons.";
    case MI_RUMBLE: return "Controller vibration intensity preset (Off, Low, Medium, High).";
    case MI_RUMBLE_SUSTAIN: return "Continuous tremor and ambient rumble scaling (0% to 100%).";
    case MI_RUMBLE_LOW_HP: return "Gentle double-heartbeat pulse when Link has low hearts.";
    case MI_BIND_RESET: return "Keyboard: restore its default bindings. Controller: clear this controller's own "
                               "bindings if it has any, else restore the bindings shared by all controllers.";
    case MI_TOUCH: return "On-screen virtual controls for touchscreens. Auto hides when a controller is used.";
    case MI_SCREEN2: return "Display the 3DS bottom screen on a connected external display.";
    case MI_WINDOWS: return "Use separate OS windows per 3DS screen or one joined window (shortcut F5).";
    case MI_FULLSCREEN: return "Toggle fullscreen mode on the primary display (F11 or Alt+Enter).";
    case MI_TEXTURE_FOLDER: return "Read replacement PNGs from your Azahar texture folder after restarting the game.";
    case MI_RES: return "Internal 3D rendering scale (1x = 400x240 native). Higher values sharpen 3D geometry.";
    case MI_SINGLE: return "Focus on one 3DS screen (F9). Tab / Right-Stick opens the bottom menu.";
    case MI_SS_START: return "Start: opens Items and pauses, Select opens the Pause menu. Tab: Tab or right-stick click opens the bottom menu.";
    case MI_SS_ITEMS: return "Draw X / Y / B equipped item buttons cleanly in the top screen corner in single-screen mode.";
    case MI_WIDE: return "Render top screen at true 16:9 widescreen field of view without stretching (F10).";
    case MI_ZOOM: return "Pull the camera back further (100% = original). Press P or click Live Preview to preview in-game.";
    case MI_ZOOM_PREVIEW: return "Temporarily close the menu to preview and adjust zoom live in-game.";
    case MI_PRESET: return g_separate ? "Choose which 3DS screen windows remain visible (F2)." : "Joined-window arrangement preset (F2).";
    case MI_SWAP: return "Swap positions of the Top and Bottom 3DS screens (F4).";
    case MI_FILTER: return "Smooth (bilinear) scaling vs Crisp (nearest-neighbor) pixel edges.";
    case MI_BRIGHT: return "Adjust output picture brightness (50% to 150%; default 100%).";
    case MI_CONTRAST: return "Adjust output picture contrast (50% to 150%; default 100%).";
    case MI_INTEGER: return "Snap screen sizes to integer multiples of 3DS native resolution.";
    case MI_VSYNC: return "Synchronize presentation with display refresh. Auto locks on 60/120/240 Hz displays.";
    case MI_FRAME_RATE: return "120 Hz: on a 120 Hz display with VSync, an in-between picture is shown between game frames, so the "
                               "camera, characters and objects move smoother. Particles still update at 60 Hz; the game itself "
                               "always runs at 60.";
    case MI_UI_SCALE: return "Scale pause menu typography and workspace geometry (80% to 150%).";
    case MI_STYLE: return "Pause overlay layout style: full Workspace panel or Compact layout.";
    case MI_SHADERS: return "Prewarm shaders on startup for zero gameplay stutter, or compile dynamically in-game (takes effect next launch).";
    case MI_LOG_COPY: return "Copy GPU metadata and the tail of the log file to clipboard for issue reports.";
    case MI_LOG_FOLDER: return "Open the directory containing log files.";
    case MI_REPORT: return "Save a bug-report folder: report.txt (versions, GPU, changed settings; your user name and home folder removed), the logs and screenshots. Nothing is uploaded.";
    case MI_CVD: return "Colour-vision correction (daltonization after Machado et al. 2009): shifts the colours you cannot tell apart into ones you can, keeping brightness and greys.";
    case MI_VOLUME: return "Master volume of the game's sound (0% to 100%).";
    case MI_AUDIO_DEV: return "Playback device. System default follows the operating system's choice; switches at once.";
    case MI_WALK_SPEED: return "Circle-pad speed while the Walk key (Left Shift) is held (30% to 90%).";
    case MI_LED: return "Controller light bar: dim blue at rest, red flash on hit, amber breathing at low health (DualSense, DualShock 4 and others).";
    case MI_BG_PAUSE: return "Pause the game while another program has focus or the window is minimized.";
    case MI_BG_MUTE: return "Silence the game while another program has focus or the window is minimized.";
    case MI_BG_INPUT: return "Keep reading controllers while another program has focus.";
    case MI_LOG_PATH: return "File path where stderr diagnostics are written during this session.";
    case MI_ABOUT_VER: return "Application build version.";
    case MI_ABOUT_BUILD: return "Compilation timestamp.";
    case MI_ABOUT_SITE: return "Open the ALBW native port repository on GitHub.";
    case MI_UPD_INSTALL: return "Quit, download the update, check its SHA-256, install it and restart; the previous version is kept as a backup and comes back if the update does not start.";
    case MI_UPD_GET: return "Open the release page to download the update (this copy cannot update itself, for example a source build or a folder it cannot write to).";
    case MI_UPD_LATER: return "Hide the title-screen update notice for 24 hours. The update stays here in Support.";
    case MI_UPD_SKIP: return "Hide the title-screen notice for this version; a newer one shows it again. The update stays here in Support.";
    case MI_UPD_STATUS: return "Result of the last update check; Enter opens the release notes on GitHub.";
    case MI_UPD_CHECK: return "Ask GitHub for a newer release each time the game starts. The request carries the game version, and the tag of GitHub's last answer (ETag) when that answer can be reused; GitHub also sees your IP address.";
    case MI_WARP_COURSE: return "Developer tool: choose destination course area.";
    case MI_WARP_ROOM: return "Developer tool: choose destination room index.";
    case MI_WARP_GO: return "Developer tool: warp immediately to the selected area and room.";
    case MI_SPAWN_SEL: return "Developer tool: pick an actor loaded in the current room.";
    case MI_SPAWN_GO: return "Developer tool: spawn the selected actor next to Link.";
    case MI_DBG_LOG: return "Begin writing stderr diagnostics to last-run.log if launched from terminal.";
    case MI_DBG_EFT: return "Toggle 3DS particle effects rendering on/off.";
    case MI_DBG_FOG: return "Toggle 3DS distance fog rendering on/off.";
    case MI_DBG_FPS: return "Display live FPS either as a translucent HUD Overlay pill, in Window Title, or Off.";
    case MI_DBG_SPEED: return "Limit or uncap emulation frame pacing (default 100%).";
    default: return NULL;
    }
}

static MENU_NOINLINE void menu_describe_row(int i, char *lbl, size_t ln, char *val, size_t vn,
                                            UiRowSpec *spec) {
    memset(spec, 0, sizeof(*spec));
    spec->enabled = 1;
    spec->kind = UI_ROW_ACTION;
    if (lbl && ln) lbl[0] = 0;
    if (val && vn) val[0] = 0;

    if (i >= MI_BIND_BASE && i < MI_BIND_BASE + IN_ACTION_COUNT) {
        int a = i - MI_BIND_BASE;
        InputConfig c;
        input_get_config(&c);
        int scope = 0;
        const InputPadProfile *prof = g_bind_pad ? menu_pad_profile(&c, a, &scope) : NULL;
        snprintf(lbl, ln, "%s%s", bind_action_label(a), menu_scope_suffix(scope));
        if (a == g_bind_wait) {
            snprintf(val, vn, g_bind_pad ? "Press button..." : "Press key...");
        } else {
            const char *b = prof ? prof->bind[a] : c.key[a];
            char resolved[IN_BIND_LEN];
            if (g_bind_pad && !strcmp(b, "auto")) {
                uint32_t id = input_active_pad(NULL, 0);
                if (id && !input_effective_binding(id, (InAction)a, resolved, sizeof resolved)) b = resolved;
            }
            snprintf(val, vn, "%s%s", bind_is_empty(b) ? "Unbound" : b,
                     (c.toggle >> a) & 1 ? " (toggle)" : "");
        }
        spec->kind = UI_ROW_CYCLE;
        spec->modified = menu_item_modified(i, NULL, 0);
        return;
    }

    int lo, hi, step;
    int *sptr = slider_ptr(i, &lo, &hi, &step);
    if (sptr) {
        spec->kind = UI_ROW_SLIDER;
        spec->has_slider = 1;
        spec->slider_t = hi > lo ? (float)(*sptr - lo) / (float)(hi - lo) : 0.0f;
        snprintf(val, vn, "%d%%", *sptr);
        if (i == MI_ZOOM) snprintf(lbl, ln, "Camera zoom out");
        else if (i == MI_BRIGHT) snprintf(lbl, ln, "Brightness");
        else if (i == MI_CONTRAST) snprintf(lbl, ln, "Contrast");
        else if (i == MI_UI_SCALE) snprintf(lbl, ln, "Menu UI scale");
        else if (i == MI_VOLUME) snprintf(lbl, ln, "Master volume");
        else if (i == MI_WALK_SPEED) snprintf(lbl, ln, "Walk speed");
        else snprintf(lbl, ln, "Rumble sustain");
        spec->modified = menu_item_modified(i, NULL, 0);
        return;
    }

    switch (i) {
    case MI_RESUME: snprintf(lbl, ln, "Resume game"); snprintf(val, vn, "Resume"); break;
    case MI_SS_SLOT: {
        char info[64] = "Unavailable";
        if (albw_ss_slot_info) albw_ss_slot_info(g_ss_slot, info, sizeof info);
        snprintf(lbl, ln, "Save state slot");
        snprintf(val, vn, "Slot %d: %s", g_ss_slot + 1, info);
        spec->kind = UI_ROW_CYCLE;
        spec->has_stepper = 1;
        break;
    }
    case MI_SS_SAVE: snprintf(lbl, ln, "Save state (F6)"); snprintf(val, vn, "Slot %d", g_ss_slot + 1); spec->enabled = (albw_ss_request != NULL); break;
    case MI_SS_LOAD: {
        char info[64] = "";
        int has = albw_ss_slot_info ? albw_ss_slot_info(g_ss_slot, info, sizeof info) : 0;
        snprintf(lbl, ln, "Load state (F7)");
        snprintf(val, vn, "%s", has ? info : "Empty");
        spec->enabled = (albw_ss_request != NULL && strcmp(info, "empty") != 0 && info[0] != 0);
        break;
    }
    case MI_SET_SEL:
        set_scan_once();
        snprintf(lbl, ln, "Save folder");
        snprintf(val, vn, "%s", set_n ? set_names[set_sel] : "None");
        spec->kind = UI_ROW_CYCLE;
        spec->has_stepper = set_n > 1;
        break;
    case MI_SET_LOAD:
        snprintf(lbl, ln, set_armed() ? "Apply save set & restart?" : "Switch save folder");
        snprintf(val, vn, "Apply");
        spec->kind = UI_ROW_CONFIRM;
        spec->armed = set_armed();
        break;
    case MI_LANG: {
        int lang = menu_language();
        const char *name = language_names[(unsigned)lang < 9 ? lang : 0];
        char shown[48];   /* German, Italian, Arabic in layout.cfg with the American ROM: the game uses English */
        int english = (unsigned)lang < 9 && !layout_language_available(lang, albw_rom_usa());
        snprintf(shown, sizeof shown, "%s%s", name, english ? " (USA ROM: English)" : "");
        spec->armed = g_confirm_mi == MI_LANG;
        snprintf(lbl, ln, "%s", spec->armed ? shown : "Game language");
        snprintf(val, vn, "%s", shown);
        spec->kind = UI_ROW_RESTART_CYCLE;
        spec->has_stepper = 1;
        break;
    }
    case MI_RESET:
        snprintf(lbl, ln, g_confirm_mi == i ? "Restart from boot now?" : "Reset game");
        snprintf(val, vn, "Restart");
        spec->kind = UI_ROW_CONFIRM;
        spec->armed = (g_confirm_mi == i);
        break;
    case MI_QUIT:
        snprintf(lbl, ln, g_confirm_mi == i ? "Quit ALBW now?" : "Quit game");
        snprintf(val, vn, "Quit");
        spec->kind = UI_ROW_CONFIRM;
        spec->armed = (g_confirm_mi == i);
        break;
    case MI_PAD_LAYOUT: {
        InputConfig cfg;
        input_get_config(&cfg);
        int scope = 0;
        const InputPadProfile *prof = menu_pad_profile(&cfg, IN_EDIT_LAYOUT, &scope);
        snprintf(lbl, ln, "Button layout%s", menu_scope_suffix(scope));
        snprintf(val, vn, "%s", prof->layout == IN_LAYOUT_XBOX ? "Xbox" :
                 prof->layout == IN_LAYOUT_LABELS ? "Labels" : "Nintendo");
        spec->kind = UI_ROW_CYCLE;
        spec->has_stepper = 1;
        break;
    }
    case MI_BIND_DEV:
        snprintf(lbl, ln, "Target device");
        if (!g_bind_pad) snprintf(val, vn, "Keyboard");
        else if (!input_active_pad(val, vn)) snprintf(val, vn, "No controller");
        spec->kind = UI_ROW_CYCLE;
        spec->has_stepper = 1;
        break;
    case MI_CONTROLS:
        snprintf(lbl, ln, "Reload input.cfg");
        snprintf(val, vn, "Reload");
        break;
    case MI_RUMBLE: {
        static const char *const nm[4] = { "Off", "Low", "Medium", "High" };
        snprintf(lbl, ln, "Rumble strength");
        snprintf(val, vn, "%s", nm[(unsigned)g_layout_cfg.rumble < 4 ? g_layout_cfg.rumble : LAYOUT_RUMBLE_HIGH]);
        spec->kind = UI_ROW_CYCLE;
        spec->has_stepper = 1;
        break;
    }
    case MI_RUMBLE_LOW_HP:
        snprintf(lbl, ln, "Low-HP heartbeat rumble");
        snprintf(val, vn, "%s", g_layout_cfg.rumble_low_hp ? "On" : "Off");
        spec->kind = UI_ROW_TOGGLE;
        break;
    case MI_CVD:
        snprintf(lbl, ln, "Color vision");
        snprintf(val, vn, "%s", qol_cvd_name(g_layout_cfg.cvd));
        spec->kind = UI_ROW_CYCLE;
        spec->has_stepper = 1;
        break;
    case MI_AUDIO_DEV:
        snprintf(lbl, ln, "Audio device");
        snprintf(val, vn, "%s", g_layout_cfg.audio_device[0] ? g_layout_cfg.audio_device : "System default");
        spec->kind = UI_ROW_CYCLE;
        spec->has_stepper = 1;
        break;
    case MI_LED:
        snprintf(lbl, ln, "Controller light health");
        snprintf(val, vn, "%s", g_layout_cfg.gamepad_led ? "On" : "Off");
        spec->kind = UI_ROW_TOGGLE;
        break;
    case MI_BG_PAUSE:
    case MI_BG_MUTE:
    case MI_BG_INPUT: {
        int on = i == MI_BG_PAUSE ? g_layout_cfg.bg_pause : i == MI_BG_MUTE ? g_layout_cfg.bg_mute : g_layout_cfg.bg_input;
        snprintf(lbl, ln, "%s", i == MI_BG_PAUSE ? "Pause in background" : i == MI_BG_MUTE ? "Mute in background" : "Controllers in background");
        snprintf(val, vn, "%s", on ? "On" : "Off");
        spec->kind = UI_ROW_TOGGLE;
        break;
    }
    case MI_BIND_RESET:
        snprintf(lbl, ln, "%s", g_confirm_mi != i ? "Reset controls to default"
                                : !g_bind_reset_pad ? "Reset keyboard bindings?"
                                : g_bind_reset.own ? "Reset this controller's bindings?"
                                : "Reset bindings for all controllers?");
        snprintf(val, vn, "Reset");
        spec->kind = UI_ROW_CONFIRM;
        spec->armed = (g_confirm_mi == i);
        break;
    case MI_WINDOWS:
        snprintf(lbl, ln, "Window mode (F5)");
        snprintf(val, vn, "%s", g_separate ? "Two windows" : "Joined");
        spec->kind = UI_ROW_TOGGLE;
        break;
    case MI_FULLSCREEN:
        snprintf(lbl, ln, "Fullscreen (F11)");
        snprintf(val, vn, "%s", menu_fullscreen() ? "On" : "Off");
        spec->kind = UI_ROW_TOGGLE;
        break;
    case MI_TEXTURE_FOLDER:
        snprintf(lbl, ln, "Azahar textures");
        snprintf(val, vn, "Choose folder");
        break;
    case MI_RES:
        snprintf(lbl, ln, "Internal 3D scale");
        snprintf(val, vn, "%dx (%dp)", render_get_scale(), render_get_scale() * 240);
        spec->kind = UI_ROW_CYCLE;
        spec->has_stepper = 1;
        break;
    case MI_WIDE:
        snprintf(lbl, ln, "Widescreen 16:9 (F10)");
        snprintf(val, vn, "%s", plat_widescreen_effective() ? "On" : "Off");
        spec->kind = UI_ROW_TOGGLE;
        break;
    case MI_FILTER:
        snprintf(lbl, ln, "Texture filter");
        snprintf(val, vn, "%s", g_layout_cfg.linear_filter ? "Smooth" : "Crisp");
        spec->kind = UI_ROW_TOGGLE;
        break;
    case MI_INTEGER:
        snprintf(lbl, ln, "Integer scale");
        snprintf(val, vn, "%s", g_layout_cfg.integer_scale ? "On" : "Off");
        spec->kind = UI_ROW_TOGGLE;
        break;
    case MI_VSYNC: {
        static const char *const nm[] = { "Off", "On", "Auto" };
        snprintf(lbl, ln, "VSync");
        snprintf(val, vn, "%s", nm[(unsigned)g_layout_cfg.vsync < 3 ? g_layout_cfg.vsync : LAYOUT_VSYNC_AUTO]);
        spec->kind = UI_ROW_CYCLE;
        spec->has_stepper = 1;
        break;
    }
    case MI_FRAME_RATE:
        snprintf(lbl, ln, "Frame rate");
        if (plat_frame_rate() != 120) snprintf(val, vn, "60 Hz");
        else {
            int st = pace_sub_status(g_sub.active, g_sub.lost, g_dbg_speed, g_sub_force);   /* (Debug > Speed: inactive) */
            snprintf(val, vn, "%s", st == PACE_SUB_ST_ON     ? "120 Hz"
                                    : st == PACE_SUB_ST_LOST ? "120 Hz (60 for now)"
                                                             : "120 Hz (inactive)");
        }
        spec->kind = UI_ROW_TOGGLE;
        break;
    case MI_STYLE:
        snprintf(lbl, ln, "Pause menu layout");
        snprintf(val, vn, "%s", g_layout_cfg.menu_centered ? "Workspace" : "Compact");
        spec->kind = UI_ROW_TOGGLE;
        break;
    case MI_SINGLE:
        snprintf(lbl, ln, "Single-screen mode (F9)");
        snprintf(val, vn, "%s", g_layout_cfg.single_screen ? "On" : "Off");
        spec->kind = UI_ROW_TOGGLE;
        break;
    case MI_SS_START:
        snprintf(lbl, ln, "Open Items with");
        snprintf(val, vn, "%s", g_layout_cfg.ss_start ? "Start" : "Tab / right stick");
        spec->kind = UI_ROW_CYCLE;
        break;
    case MI_SS_ITEMS:
        snprintf(lbl, ln, "Corner X/Y/B HUD items");
        snprintf(val, vn, "%s", g_layout_cfg.ss_items ? "On" : "Off");
        spec->kind = UI_ROW_TOGGLE;
        break;
    case MI_PRESET:
        if (g_separate) {
            int t = layout_separate_visible(&g_layout_cfg, SCREEN_TOP);
            int b = layout_separate_visible(&g_layout_cfg, SCREEN_BOTTOM);
            snprintf(lbl, ln, "Visible windows (F2)");
            snprintf(val, vn, "%s", (t && b) ? "Both" : t ? "Top only" : "Bottom only");
        } else {
            snprintf(lbl, ln, "Screen layout (F2)");
            snprintf(val, vn, "%s", layout_preset_name(g_layout_cfg.preset));
        }
        spec->kind = UI_ROW_CYCLE;
        spec->has_stepper = 1;
        break;
    case MI_SWAP:
        snprintf(lbl, ln, g_layout_cfg.preset == LAYOUT_CUSTOM ? "Front screen (F4)" : "Swap screens (F4)");
        if (g_layout_cfg.preset == LAYOUT_CUSTOM)
            snprintf(val, vn, "%s", g_layout_cfg.custom_front == SCREEN_TOP ? "Top" : "Bottom");
        else
            snprintf(val, vn, "%s", g_layout_cfg.swap ? "Swapped" : "Default");
        spec->kind = UI_ROW_TOGGLE;
        break;
    case MI_TOUCH: {
        static const char *const nm[] = { "Off", "On", "Auto" };
        snprintf(lbl, ln, "On-screen controls");
        snprintf(val, vn, "%s", nm[(unsigned)g_layout_cfg.touch_controls < 3 ? g_layout_cfg.touch_controls : 1]);
        spec->kind = UI_ROW_CYCLE;
        spec->has_stepper = 1;
        break;
    }
    case MI_SCREEN2: {
        static const char *const nm[] = { "Off", "On", "Auto" };
        snprintf(lbl, ln, "Second display");
        snprintf(val, vn, "%s", nm[(unsigned)g_layout_cfg.second_screen < 3 ? g_layout_cfg.second_screen : 2]);
        spec->kind = UI_ROW_CYCLE;
        spec->has_stepper = 1;
        break;
    }
    case MI_EDIT:
        snprintf(lbl, ln, "Edit custom screen layout (F3)");
        snprintf(val, vn, "Open");
        break;
    case MI_ZOOM_PREVIEW:
        snprintf(lbl, ln, "Preview zoom in-game");
        snprintf(val, vn, "Preview");
        break;
    case MI_UPD_INSTALL:
        menu_upd_install_label(lbl, ln);
        snprintf(val, vn, "Install");
        spec->kind = UI_ROW_CONFIRM;
        spec->armed = menu_upd_install_armed();
        break;
    case MI_UPD_GET: {
        char v[ALBW_UPD_VER_MAX + 2];
        if (!update_ui_available(v, sizeof v)) snprintf(v, sizeof v, "the update");
        snprintf(lbl, ln, "Get %s from GitHub", v);
        snprintf(val, vn, "Open");
        break;
    }
    case MI_UPD_LATER:
        snprintf(lbl, ln, "Remind me later");
        snprintf(val, vn, "24 h");
        break;
    case MI_UPD_SKIP: {
        char v[ALBW_UPD_VER_MAX + 2];
        if (!update_ui_available(v, sizeof v)) snprintf(v, sizeof v, "this version");
        if (update_ui_notice_state() == ALBW_UPD_NOTICE_SKIPPED) {
            snprintf(lbl, ln, "Skipped %s (no notice)", v);
            snprintf(val, vn, "Undo");
        } else {
            snprintf(lbl, ln, "Skip %s", v);
            snprintf(val, vn, "Skip");
        }
        break;
    }
    case MI_UPD_STATUS:
        snprintf(lbl, ln, "Update status");
        update_ui_status_text(val, vn);
        break;
    case MI_UPD_CHECK:
        snprintf(lbl, ln, "Auto check for updates");
        snprintf(val, vn, "%s", !g_layout_cfg.update_check ? "Off"
                 : albw_upd_env_off(getenv("ALBW_NO_UPDATE_CHECK")) ? "Env Off" : "Every launch");
        spec->kind = UI_ROW_TOGGLE;
        break;
    case MI_LOG_COPY: snprintf(lbl, ln, "Copy diagnostic log"); snprintf(val, vn, "Copy"); break;
    case MI_LOG_FOLDER: snprintf(lbl, ln, "Open log folder"); snprintf(val, vn, "Open"); break;
    case MI_REPORT: snprintf(lbl, ln, "Create bug report"); snprintf(val, vn, "Save"); break;
    case MI_LOG_PATH:
        snprintf(lbl, ln, "Session log file");
        snprintf(val, vn, "%s", log_file() ? log_file() : "Console only");
        spec->kind = UI_ROW_INFO;
        break;
    case MI_ABOUT_VER: {
        const char *v = getenv("ALBW_VERSION");
        snprintf(lbl, ln, "Port version");
        snprintf(val, vn, "%s", v && *v ? v : "dev");
        spec->kind = UI_ROW_INFO;
        break;
    }
    case MI_ABOUT_BUILD:
        snprintf(lbl, ln, "Built");
        snprintf(val, vn, "%s", __DATE__);
        spec->kind = UI_ROW_INFO;
        break;
    case MI_ABOUT_SITE:
        snprintf(lbl, ln, "Project website");
        snprintf(val, vn, "GitHub");
        break;
    case MI_SHADERS:
        snprintf(lbl, ln, "Prewarm shaders");
        snprintf(val, vn, "%s", g_layout_cfg.shader_startup ? "At startup" : "In game");
        spec->kind = UI_ROW_TOGGLE;
        break;
    case MI_DBG_FPS: {
        static const char *const nm[] = { "Off", "Overlay", "Title" };
        snprintf(lbl, ln, "Show FPS");
        snprintf(val, vn, "%s", nm[(unsigned)g_layout_cfg.fps_mode < 3 ? g_layout_cfg.fps_mode : LAYOUT_FPS_OFF]);
        spec->kind = UI_ROW_CYCLE;
        spec->has_stepper = 1;
        break;
    }
    case MI_DBG_SPEED:
        snprintf(lbl, ln, "Emulation speed");
        if (g_dbg_speed) snprintf(val, vn, "%d%%", g_dbg_speed);
        else snprintf(val, vn, "Unlimited");
        spec->kind = UI_ROW_CYCLE;
        spec->has_stepper = 1;
        break;
    case MI_DBG_LOG:
        snprintf(lbl, ln, "Diagnostic log file");
        snprintf(val, vn, "%s", log_file() ? "On" : "Enable");
        spec->kind = UI_ROW_ACTION;
        break;
    case MI_DBG_EFT:
        snprintf(lbl, ln, "Particles (EFT)");
        snprintf(val, vn, "%s", g_dbg_eft_off ? "Off (Hidden)" : "On");
        spec->kind = UI_ROW_TOGGLE;
        break;
    case MI_DBG_FOG:
        snprintf(lbl, ln, "Distance fog");
        snprintf(val, vn, "%s", g_dbg_fog_off ? "Off (Hidden)" : "On");
        spec->kind = UI_ROW_TOGGLE;
        break;
    case MI_WARP_COURSE:
        warp_init();
        snprintf(lbl, ln, "Warp area");
        snprintf(val, vn, "%s", dbg_courses[warp_course()].label);
        spec->kind = UI_ROW_CYCLE;
        spec->has_stepper = 1;
        break;
    case MI_WARP_ROOM:
        warp_init();
        snprintf(lbl, ln, "Warp room");
        snprintf(val, vn, "%d / %d", g_warp_room, dbg_courses[warp_course()].rooms);
        spec->kind = UI_ROW_CYCLE;
        spec->has_stepper = 1;
        break;
    case MI_WARP_GO:
        snprintf(lbl, ln, "Warp now");
        snprintf(val, vn, "Go");
        spec->enabled = dbg_in_game();
        break;
    case MI_SPAWN_SEL: {
        int k = 0, count = 0;
        const char *e = spawn_choice(&k, &count);
        snprintf(lbl, ln, "Spawn enemy");
        if (e) snprintf(val, vn, "%s (%d/%d)", e + (strncmp(e, "Enemy", 5) ? 0 : 5), k + 1, count);
        else snprintf(val, vn, "%s", dbg_in_game() ? "None loaded" : "Start game");
        spec->kind = UI_ROW_CYCLE;
        spec->has_stepper = count > 1;
        spec->enabled = count > 0;
        break;
    }
    case MI_SPAWN_GO:
        snprintf(lbl, ln, "Spawn next to Link");
        snprintf(val, vn, "Spawn");
        spec->enabled = spawn_choice(NULL, NULL) != NULL;
        break;
    default: break;
    }
    spec->modified = menu_item_modified(i, NULL, 0);
}

static MENU_NOINLINE int menu_collect_section(int sec, int *out, int max_n);
static MENU_NOINLINE void menu_describe_row(int i, char *lbl, size_t ln, char *val, size_t vn, UiRowSpec *spec);

/* settings search: every section's rows whose label, value or help text has each word of the query
 * (qol_search_match). Cached per query: describing a bind row copies the whole input config. */
static MENU_NOINLINE int menu_search_items(int *out, int max_n) {
    static int cache[UI_MAX_VISIBLE_ROWS], cache_n = -1;
    static char cache_q[64];
    static uint64_t cache_ns;
    uint64_t now = plat_ticks_ns();
    if (cache_n < 0 || strcmp(cache_q, g_search_q) || now - cache_ns > 500000000ull) {
        cache_n = 0;
        snprintf(cache_q, sizeof cache_q, "%s", g_search_q);
        cache_ns = now;
        for (int s = 0; s < UI_SEC_COUNT; s++) {
            int ids[UI_MAX_VISIBLE_ROWS];
            int k = menu_collect_section(s, ids, UI_MAX_VISIBLE_ROWS);
            for (int j = 0; j < k && cache_n < UI_MAX_VISIBLE_ROWS; j++) {
                char lbl[96], val[96];
                UiRowSpec sp;
                menu_describe_row(ids[j], lbl, sizeof lbl, val, sizeof val, &sp);
                const char *f[4] = {lbl, val, menu_help(ids[j]), UI_SEC_NAMES[s]};
                if (qol_search_match(g_search_q, f, 4)) cache[cache_n++] = ids[j];
            }
        }
    }
    int n = cache_n < max_n ? cache_n : max_n;
    memcpy(out, cache, (size_t)n * sizeof *out);
    return n;
}

static MENU_NOINLINE int menu_collect_items(int sec, int *out, int max_n) {
    if (g_search_on) return menu_search_items(out, max_n);
    return menu_collect_section(sec, out, max_n);
}

/* the section and row of item mi (outside search); 0 = not shown anywhere now */
static int menu_find_item(int mi, int *sec, int *row) {
    for (int s = 0; s < UI_SEC_COUNT; s++) {
        int ids[UI_MAX_VISIBLE_ROWS];
        int k = menu_collect_section(s, ids, UI_MAX_VISIBLE_ROWS);
        for (int j = 0; j < k; j++)
            if (ids[j] == mi) { *sec = s; *row = j; return 1; }
    }
    return 0;
}

/* select row `mi` in the current list if it is there (1); rows come and go after Later / Skip (review R7) */
static int menu_select_mi(int mi) {
    int ids[UI_MAX_VISIBLE_ROWS];
    int k = menu_collect_items(g_menu_cur, ids, UI_MAX_VISIBLE_ROWS);
    for (int j = 0; j < k; j++)
        if (ids[j] == mi) { g_menu_sel = j; menu_sync_scroll(); return 1; }
    return 0;
}
static void menu_upd_reselect(void) {
    if (!menu_select_mi(MI_UPD_SKIP) && !menu_select_mi(MI_UPD_INSTALL)) menu_select_mi(MI_UPD_GET);
    /* the rows moved: clicks are ignored until they are drawn again, so a queued second click on the row that
       went away cannot land on the one now in its place (code review N5) */
    g_menu_wl_valid = 0;
}

static MENU_NOINLINE int menu_collect_section(int sec, int *out, int max_n) {
    int n = 0;
#define ADD(id) do { if (n < max_n) out[n++] = (id); } while (0)
    switch (sec) {
    case UI_SEC_FILE:
        ADD(MI_RESUME); ADD(MI_SS_SLOT); ADD(MI_SS_SAVE); ADD(MI_SS_LOAD);
        ADD(MI_SET_SEL); ADD(MI_SET_LOAD); ADD(MI_LANG); ADD(MI_RESET); ADD(MI_QUIT);
        break;
    case UI_SEC_DISPLAY:
#ifndef ALBW_ANDROID
        if (!g_gamescope) ADD(MI_FULLSCREEN);
#endif
        ADD(MI_RES);
#ifdef ALBW_ANDROID
        ADD(MI_TEXTURE_FOLDER);
#endif
        ADD(MI_WIDE); ADD(MI_ZOOM); ADD(MI_ZOOM_PREVIEW); ADD(MI_BRIGHT); ADD(MI_CONTRAST); ADD(MI_CVD);
        ADD(MI_FILTER); ADD(MI_INTEGER); ADD(MI_VSYNC);
#ifndef ALBW_ANDROID   /* frame_rate 120: SDL desktop only (no in-between pictures on Android, PR #104 F3) */
        ADD(MI_FRAME_RATE);
#endif
        ADD(MI_UI_SCALE); ADD(MI_STYLE);
        break;
    case UI_SEC_SCREENS:
#ifndef ALBW_ANDROID
        if (!g_gamescope) ADD(MI_WINDOWS);
#endif
        ADD(MI_SINGLE);
        if (g_layout_cfg.single_screen) { ADD(MI_SS_START); ADD(MI_SS_ITEMS); }
        ADD(MI_PRESET);
        if (!g_separate && !g_layout_cfg.single_screen) ADD(MI_SWAP);
#ifdef ALBW_ANDROID
        ADD(MI_TOUCH); ADD(MI_SCREEN2);
#endif
        if (!g_layout_cfg.single_screen) ADD(MI_EDIT);
        break;
    case UI_SEC_CONTROLS:
        ADD(MI_VOLUME);
#ifndef ALBW_ANDROID
        ADD(MI_AUDIO_DEV);
#endif
        /* Button layout always listed: toggling Target device must not shift the rows under the cursor */
        ADD(MI_BIND_DEV); ADD(MI_PAD_LAYOUT); ADD(MI_CONTROLS); ADD(MI_RUMBLE); ADD(MI_RUMBLE_SUSTAIN);
        ADD(MI_RUMBLE_LOW_HP); ADD(MI_LED); ADD(MI_WALK_SPEED); ADD(MI_BIND_RESET);
        for (int a = 0; a < IN_ACTION_COUNT; a++) ADD(MI_BIND_BASE + a);
        break;
    case UI_SEC_SUPPORT:
        /* SPEC-update-flow 5.2: the update first (install, or the release page), then the notice choices */
        if (update_ui_available(NULL, 0)) {
            int ns = update_ui_notice_state();
            if (update_ui_can_install()) ADD(MI_UPD_INSTALL);
            else ADD(MI_UPD_GET);
            if (ns == ALBW_UPD_NOTICE_SHOW) ADD(MI_UPD_LATER);
            if (ns != ALBW_UPD_NOTICE_NONE) ADD(MI_UPD_SKIP);   /* also while "later" runs (review R8) */
        }
        ADD(MI_UPD_STATUS); ADD(MI_UPD_CHECK);
        ADD(MI_LOG_COPY); ADD(MI_LOG_FOLDER); ADD(MI_REPORT); ADD(MI_LOG_PATH);
        ADD(MI_ABOUT_VER); ADD(MI_ABOUT_BUILD); ADD(MI_ABOUT_SITE);
        break;
    case UI_SEC_ADVANCED:
        ADD(MI_BG_PAUSE); ADD(MI_BG_MUTE);
#ifndef ALBW_ANDROID
        ADD(MI_BG_INPUT);
#endif
        ADD(MI_SHADERS); ADD(MI_DBG_FPS); ADD(MI_DBG_SPEED); ADD(MI_DBG_LOG);
        ADD(MI_DBG_EFT); ADD(MI_DBG_FOG);
        ADD(MI_WARP_COURSE); ADD(MI_WARP_ROOM); ADD(MI_WARP_GO);
        ADD(MI_SPAWN_SEL); ADD(MI_SPAWN_GO);
        break;
    default: break;
    }
#undef ADD
    return n;
}

static MENU_NOINLINE void menu_exec_confirm(int i) {
    if (g_confirm_mi != i) return;
    menu_disarm_confirm();
    switch (i) {
    case MI_QUIT: g_quit_req = 1; g_menu_open = 0; break;
    case MI_LANG: {
        LayoutConfig next = g_layout_cfg;
        next.language = pending_language;
        if (layout_save(&next, NULL)) {
            menu_set_note("Cannot save language. Game unchanged.");
            break;
        }
        g_layout_cfg.language = next.language;
        fprintf(stderr, "menu: restarting for language %s\n", language_names[next.language]);
        plat_restart();
        break;
    }
    case MI_RESET: fprintf(stderr, "menu: reset game\n"); plat_restart(); break;
    case MI_SET_LOAD: set_armed_ns = plat_ticks_ns(); g_confirm_mi = MI_SET_LOAD; set_load(); break;
    case MI_UPD_INSTALL: g_upd_install_armed_ns = plat_ticks_ns(); g_confirm_mi = MI_UPD_INSTALL; menu_upd_install_press(); break;
    case MI_BIND_RESET: {
        /* F8: one scope, as armed (D4): this controller's own bindings, or the shared ones, or the keyboard */
        InputConfig c, d;
        input_get_config(&c);
        int scope = -2;
        if (g_bind_reset_pad) scope = input_pad_reset_apply(&g_bind_reset, &c);
        else {
            input_defaults(&d);
            memcpy(c.key, d.key, sizeof c.key);
        }
        if (scope == -1) {
            menu_set_note("Controller changed: nothing reset");
            break;
        }
        if (input_set_config(&c) == 0 && input_save(NULL) == 0) {
            menu_set_note("%s (saved)", scope == 1 ? "This controller's bindings reset"
                                        : scope == 0 ? "Bindings reset for all controllers"
                                        : "Keyboard bindings restored to defaults");
            ui_osd_toast("Controls", "Defaults restored", 1, 1600);
        } else {
            menu_set_note("Cannot save: %s", input_last_error());
        }
        break;
    }
    default: break;
    }
}

static MENU_NOINLINE void menu_activate(int i, int dir) {
    g_menu_note[0] = 0;
    g_menu_note_live[0] = 0;

    if (g_confirm_mi >= 0 && g_confirm_mi != i)
        menu_disarm_confirm();

    if (i >= MI_BIND_BASE && i < MI_BIND_BASE + IN_ACTION_COUNT) {
        if (dir < 0) bind_set(i - MI_BIND_BASE, "");
        else { g_bind_wait = i - MI_BIND_BASE; input_capture_reset(); }
        return;
    }

    int lo, hi, step;
    int *sptr = slider_ptr(i, &lo, &hi, &step);
    if (sptr) {
        if (dir == 0) menu_slider_set(i, *sptr + step);
        else menu_slider_set(i, *sptr + step * dir);
        return;
    }

    switch (i) {
    case MI_RESUME: g_zoom_preview_active = 0; g_menu_open = 0; break;
    case MI_ZOOM_PREVIEW: menu_enter_zoom_preview(); break;
    case MI_QUIT:
    case MI_RESET:
    case MI_BIND_RESET:
        if (g_confirm_mi == i) menu_exec_confirm(i);
        else menu_arm_confirm(i);
        break;
    case MI_SET_LOAD:
        set_scan();
        if (!set_n) {
            char sets[1100], bk[1100];
            set_dirs(sets, sizeof sets, bk, sizeof bk);
            menu_disarm_confirm();
            menu_set_note("No save sets: add folders to %s", sets);
        } else if (set_armed()) {
            menu_exec_confirm(i);
        } else {
            menu_arm_confirm(i);
            set_armed_ns = g_confirm_armed_ns;
        }
        break;
    case MI_UPD_INSTALL:
        menu_upd_install_press();
        break;
#ifdef ALBW_ANDROID
    case MI_TEXTURE_FOLDER: {
        extern int albw_choose_textures(void);
        if (albw_choose_textures()) menu_set_note("Cannot open the Android folder picker");
        break;
    }
#endif
    case MI_BIND_DEV: g_bind_pad ^= 1; break;
    case MI_PAD_LAYOUT: {
        InputConfig cfg;
        input_get_config(&cfg);
        static const int layouts[] = { IN_LAYOUT_POSITIONAL, IN_LAYOUT_XBOX, IN_LAYOUT_LABELS };
        int scope = 0;
        InputPadProfile *prof = menu_pad_profile(&cfg, IN_EDIT_LAYOUT, &scope);   /* D4 */
        int pos = prof->layout == IN_LAYOUT_XBOX ? 1 : prof->layout == IN_LAYOUT_LABELS ? 2 : 0;
        prof->layout = layouts[(pos + (dir < 0 ? 2 : 1)) % 3];
        if (input_set_config(&cfg) || input_save(NULL)) menu_set_note("Cannot save: %s", input_last_error());
        else menu_set_note("Layout saved%s. Custom button bindings take priority.", menu_scope_suffix(scope));
        break;
    }
    case MI_RUMBLE:
        g_layout_cfg.rumble = (g_layout_cfg.rumble + (dir < 0 ? 3 : 1)) % 4;
        rumble_set_level(g_layout_cfg.rumble);
        if (layout_save(&g_layout_cfg, NULL))
            menu_set_note("Cannot save rumble setting");
        else if (rumble_master_locked())
            menu_set_note("Saved; ALBW_RUMBLE overrides it this run");
        break;
    case MI_RUMBLE_LOW_HP: menu_rumble_low_hp_toggle(); break;
    case MI_CVD:
        g_layout_cfg.cvd = (g_layout_cfg.cvd + (dir < 0 ? LAYOUT_CVD_COUNT - 1 : 1)) % LAYOUT_CVD_COUNT;
        if (layout_save(&g_layout_cfg, NULL)) menu_set_note("Cannot save color vision setting");
        else ui_osd_toast("Color vision", qol_cvd_name(g_layout_cfg.cvd), 1, 1400);
        break;
    case MI_AUDIO_DEV: {
        static char names[32][128];
        int nd = aud_out_list_devices(names, 32), cur = -1;
        for (int k = 0; k < nd; k++) if (!strcmp(names[k], g_layout_cfg.audio_device)) { cur = k; break; }
        /* -1 = the system default, then each device in turn */
        int next = cur + (dir < 0 ? -1 : 1);
        if (next < -1) next = nd - 1;
        if (next >= nd) next = -1;
        snprintf(g_layout_cfg.audio_device, sizeof g_layout_cfg.audio_device, "%s", next < 0 ? "" : names[next]);
        if (aud_out_set_device(g_layout_cfg.audio_device)) menu_set_note("Cannot open that device: no sound");
        if (layout_save(&g_layout_cfg, NULL)) menu_set_note("Cannot save audio device");
        break;
    }
    case MI_LED:
        g_layout_cfg.gamepad_led ^= 1;
        if (layout_save(&g_layout_cfg, NULL)) menu_set_note("Cannot save controller light setting");
        break;
    case MI_BG_PAUSE: g_layout_cfg.bg_pause ^= 1; layout_save(&g_layout_cfg, NULL); break;
    case MI_BG_MUTE: g_layout_cfg.bg_mute ^= 1; plat_qol_bg_sync(); layout_save(&g_layout_cfg, NULL); break;
    case MI_BG_INPUT: g_layout_cfg.bg_input ^= 1; plat_qol_bg_sync(); layout_save(&g_layout_cfg, NULL); break;
    case MI_WINDOWS:
        if (g_layout_cfg.single_screen) plat_single_screen_set(0);
        else plat_set_windows(!g_separate, 1);
        break;
    case MI_PRESET:
        if (g_separate) { plat_separate_cycle(dir < 0); break; }
        g_layout_cfg.preset = (g_layout_cfg.preset + (dir < 0 ? LAYOUT_PRESET_COUNT - 1 : 1)) % LAYOUT_PRESET_COUNT;
        plat_layout_changed();
        break;
    case MI_SINGLE: plat_single_screen_set(!g_layout_cfg.single_screen); break;
    case MI_SS_START: g_layout_cfg.ss_start ^= 1; plat_layout_changed(); break;
    case MI_SS_ITEMS: g_layout_cfg.ss_items ^= 1; plat_layout_changed(); break;
    case MI_LANG:
        menu_preview_language(layout_language_next(menu_language(), dir, albw_rom_usa()));   /* USA ROM: no DE / IT / AR */
        break;
    case MI_TOUCH:
        g_layout_cfg.touch_controls = (g_layout_cfg.touch_controls + (dir < 0 ? 2 : 1)) % 3;
        plat_layout_changed();
        break;
    case MI_SCREEN2:
        g_layout_cfg.second_screen = (g_layout_cfg.second_screen + (dir < 0 ? 1 : 2)) % 3;
        plat_layout_changed();
        break;
    case MI_WIDE: plat_widescreen_set(!plat_widescreen_effective()); break;
    case MI_SWAP:
        if (g_layout_cfg.preset == LAYOUT_CUSTOM) g_layout_cfg.custom_front ^= 1;
        else g_layout_cfg.swap ^= 1;
        plat_layout_changed();
        break;
    case MI_FILTER: g_layout_cfg.linear_filter ^= 1; plat_layout_changed(); break;
    case MI_INTEGER: g_layout_cfg.integer_scale ^= 1; plat_layout_changed(); break;
    case MI_RES: {
        int r = render_get_scale() + (dir < 0 ? -1 : 1);
        if (r < 1) r = 8;
        if (r > 8) r = 1;
        plat_apply_render_scale(r);
        g_layout_cfg.render_scale = render_get_scale();
        plat_layout_changed();
        break;
    }
    case MI_FULLSCREEN: plat_fullscreen_set(!menu_fullscreen()); break;
    case MI_SHADERS: menu_shader_loading_toggle(); break;
    case MI_VSYNC:
        g_layout_cfg.vsync = (g_layout_cfg.vsync + (dir < 0 ? 1 : 2)) % 3;
        plat_apply_vsync();
        plat_layout_changed();
        if (!cfg.vsync) menu_set_note("Saved; vsync stays off this run (--no-vsync)");
        break;
    case MI_FRAME_RATE: menu_frame_rate_set(plat_frame_rate() == 120 ? 60 : 120); break;
    case MI_STYLE: g_layout_cfg.menu_centered ^= 1; plat_layout_changed(); break;
    case MI_EDIT:
        if (g_separate) plat_set_windows(0, 1);
        g_layout_editing = 1;
        plat_layout_update();
        layout_make_custom(&g_layout_cfg, &g_layout);
        plat_qol_cursor_show();
        layout_edit_end(&g_layout_edit);
        plat_layout_cursor(0);
        plat_layout_changed();
        g_zoom_preview_active = 0;
        g_menu_open = 0;
        break;
    case MI_CONTROLS:
        menu_set_note(input_reload() == 0 ? "Reloaded %s" : "Cannot read %s (defaults kept)", input_config_path());
        break;
    case MI_LOG_COPY: log_copy(); break;
    case MI_LOG_FOLDER: log_folder(); break;
    case MI_REPORT: plat_qol_report(); break;
    case MI_SET_SEL:
        set_scan();
        if (!set_n) {
            char sets[1100], bk[1100];
            set_dirs(sets, sizeof sets, bk, sizeof bk);
            menu_set_note("Put set folders in %s", sets);
        } else {
            set_sel = (set_sel + (dir < 0 ? set_n - 1 : 1)) % set_n;
            set_armed_ns = 0;
        }
        break;
    case MI_UPD_STATUS:
    case MI_UPD_GET:
        menu_update_sync();
        if (update_ui_open_releases() == 0) menu_set_note("Opened GitHub Releases");
        else menu_set_note("%s", update_ui_last_error());
        break;
    case MI_UPD_LATER:
        if (update_ui_later() == 0) menu_set_note("The update notice is hidden for 24 hours");
        else menu_set_note("Cannot save the reminder");
        menu_upd_reselect();
        break;
    case MI_UPD_SKIP: {
        int skipped = update_ui_notice_state() == ALBW_UPD_NOTICE_SKIPPED;
        if (update_ui_skip(!skipped) != 0) menu_set_note("Cannot save the choice");
        else if (!skipped) menu_set_note("No notice for this version; a newer one shows it again");
        else if (update_ui_notice_state() == ALBW_UPD_NOTICE_LATER) menu_set_note("Skip undone; Remind me later still hides the notice");
        else menu_set_note("The update notice is back");
        menu_upd_reselect();
        break;
    }
    case MI_UPD_CHECK:
        g_layout_cfg.update_check ^= 1;
        update_ui_set_enabled(g_layout_cfg.update_check);
        menu_about_sync();
        if (layout_save(&g_layout_cfg, NULL))
            menu_set_note("Cannot save update setting");
        else if (g_layout_cfg.update_check && albw_upd_env_off(getenv("ALBW_NO_UPDATE_CHECK")))
            menu_set_note("Saved; ALBW_NO_UPDATE_CHECK overrides this run");
        else
            menu_set_note(g_layout_cfg.update_check ? "Update check on every launch enabled" : "Update checks disabled");
        break;
    case MI_ABOUT_SITE: SDL_OpenURL("https://github.com/spacestate1/albw-native"); break;
    case MI_SS_SLOT: g_ss_slot = (g_ss_slot + (dir < 0 ? SS_SLOTS_UI - 1 : 1)) % SS_SLOTS_UI; break;
    case MI_SS_SAVE:
        if (!albw_ss_request) { menu_set_note("Save states are unavailable here"); break; }
        albw_ss_request(1, g_ss_slot);
        g_zoom_preview_active = 0;
        g_menu_open = 0;
        break;
    case MI_SS_LOAD: {
        if (!albw_ss_request) { menu_set_note("Save states are unavailable here"); break; }
        char info[64] = "";
        int has = albw_ss_slot_info ? albw_ss_slot_info(g_ss_slot, info, sizeof info) : 0;
        if (!has || !strcmp(info, "empty") || !info[0]) {
            menu_set_note("Save slot %d is empty", g_ss_slot + 1);
            break;
        }
        albw_ss_request(2, g_ss_slot);
        g_zoom_preview_active = 0;
        g_menu_open = 0;
        break;
    }
    case MI_WARP_COURSE: {
        warp_init();
        int c = warp_course();
        do c = (c + (dir < 0 ? DBG_COURSES - 1 : 1)) % DBG_COURSES; while (!dbg_courses[c].label);
        g_warp_course = c;
        g_warp_room = 1;
        break;
    }
    case MI_WARP_ROOM: {
        warp_init();
        g_warp_course = warp_course();
        int max = dbg_courses[g_warp_course].rooms;
        g_warp_room = (g_warp_room - 1 + (dir < 0 ? max - 1 : 1)) % max + 1;
        break;
    }
    case MI_WARP_GO:
        warp_init();
        if (!dbg_in_game()) { menu_set_note("Start a game first"); break; }
        dbg_request_warp(warp_course(), g_warp_room);
        g_zoom_preview_active = 0;
        g_menu_open = 0;
        break;
    case MI_SPAWN_SEL: {
        int count = 0, k = 0;
        if (spawn_choice(&k, &count)) g_spawn_sel = (k + (dir < 0 ? count - 1 : 1)) % count;
        break;
    }
    case MI_SPAWN_GO: {
        const char *e = spawn_choice(NULL, NULL);
        if (!e) menu_set_note(dbg_in_game() ? "No enemy loaded in this room" : "Start a game first");
        else if (!dbg_request_spawn(e)) menu_set_note("%s is not loaded here", e);
        else { g_zoom_preview_active = 0; g_menu_open = 0; }
        break;
    }
    case MI_DBG_LOG: log_enable(); break;
    case MI_DBG_EFT: g_dbg_eft_off ^= 1; menu_set_note("Particles %s", g_dbg_eft_off ? "disabled" : "enabled"); break;
    case MI_DBG_FOG: g_dbg_fog_off ^= 1; menu_set_note("Fog %s", g_dbg_fog_off ? "disabled" : "enabled"); break;
    case MI_DBG_FPS:
        g_layout_cfg.fps_mode = (g_layout_cfg.fps_mode + (dir < 0 ? 2 : 1)) % 3;
        g_dbg_show_fps = (g_layout_cfg.fps_mode == LAYOUT_FPS_TITLE);
        plat_layout_title();
        plat_layout_changed();
        break;
    case MI_DBG_SPEED: {
        int n = (int)(sizeof menu_speeds / sizeof menu_speeds[0]), k = 0;
        while (k < n && menu_speeds[k] != g_dbg_speed) k++;
        if (k == n) k = 2;
        g_dbg_speed = menu_speeds[(k + (dir < 0 ? n - 1 : 1)) % n];
        break;
    }
    default: break;
    }
}

/* ------------------------------------------------------------------ Navigation & Workspace Helpers */
static MENU_NOINLINE void menu_enter_zoom_preview(void) {
    g_menu_cur = UI_SEC_DISPLAY;
    g_zoom_preview_active = 1;
    menu_disarm_confirm();
    g_menu_open = 0;
}

static MENU_NOINLINE void menu_sync_scroll(void) {
    if (!g_menu_wl_valid) return;
    g_menu_scroll_y = ui_workspace_ensure_visible(&g_menu_wl, g_menu_sel, g_menu_scroll_y);
}

static MENU_NOINLINE void menu_move(int d) {
    int items[UI_MAX_VISIBLE_ROWS];
    int n = menu_collect_items(g_menu_cur, items, UI_MAX_VISIBLE_ROWS);
    if (n <= 0) return;
    menu_disarm_confirm();
    g_menu_sel = ((g_menu_sel + d) % n + n) % n;
    menu_sync_scroll();
}

static MENU_NOINLINE void menu_switch(int d) {
    if (g_search_on) menu_search_open(0);   /* a section tab / LB / RB leaves the search for that section */
    menu_disarm_confirm();
    g_menu_wl_valid = 0;
    g_menu_cur = ((g_menu_cur + d) % UI_SEC_COUNT + UI_SEC_COUNT) % UI_SEC_COUNT;
    g_menu_sel = 0;
    g_menu_scroll_y = 0.0f;
}

static void menu_accept(int mi, int dir) {
    if (mi == MI_LANG && g_confirm_mi == mi && dir > 0) {
        if (menu_confirm_click_ready()) menu_exec_confirm(mi);
    } else {
        menu_activate(mi, dir);
    }
}

static MENU_NOINLINE void menu_adjust(int dir) {
    int items[UI_MAX_VISIBLE_ROWS];
    int n = menu_collect_items(g_menu_cur, items, UI_MAX_VISIBLE_ROWS);
    if (g_menu_sel < 0 || g_menu_sel >= n) return;
    int mi = items[g_menu_sel];
    if (mi >= MI_BIND_BASE && mi < MI_BIND_BASE + IN_ACTION_COUNT) return;
    int lo, hi, step;
    if (slider_ptr(mi, &lo, &hi, &step)) {
        menu_activate(mi, dir);
        return;
    }
    UiRowSpec sp;
    char lbl[96], val[96];
    menu_describe_row(mi, lbl, sizeof lbl, val, sizeof val, &sp);
    if (sp.kind == UI_ROW_TOGGLE || sp.kind == UI_ROW_CYCLE || sp.kind == UI_ROW_RESTART_CYCLE)
        menu_activate(mi, dir);
}

static MENU_NOINLINE void menu_wheel_scroll(int by) {
    g_menu_scroll_y += (float)by * 42.0f;
    if (g_menu_wl_valid) {
        if (g_menu_scroll_y < 0.0f) g_menu_scroll_y = 0.0f;
        if (g_menu_scroll_y > g_menu_wl.max_scroll_y) g_menu_scroll_y = g_menu_wl.max_scroll_y;
    }
}

static MENU_NOINLINE void menu_search_open(int on);
static MENU_NOINLINE void menu_sync_scroll(void);
static MENU_NOINLINE void menu_search_jump(int mi);
static MENU_NOINLINE void menu_search_pad(void);

static int menu_hit_search_pill(float mx, float my) {
    return g_search_pill.w > 0.0f && mx >= g_search_pill.x && mx < g_search_pill.x + g_search_pill.w &&
           my >= g_search_pill.y && my < g_search_pill.y + g_search_pill.h;
}

/* ------------------------------------------------------------------ Touch Bridge (used by vpad.c) */
#ifdef ALBW_ANDROID
static void vpad_menu_reset(void);
static int vpad_menu_event(const SDL_Event *e);
static MENU_NOINLINE UiHitResult menu_touch_hit_norm(float nx, float ny, int *out_item) {
    UiHitResult r = { UI_HIT_NONE, -1, 0.0f };
    if (out_item) *out_item = -1;
    if (!g_menu_wl_valid) return r;
    float mx = nx * (float)g_menu_wl.m.fb_w;
    float my = ny * (float)g_menu_wl.m.fb_h;
    r = ui_workspace_hit(&g_menu_wl, mx, my);
    if (g_search_on && r.kind == UI_HIT_ROW_SLIDER) r.kind = UI_HIT_ROW;   /* search results jump, never drag */
    if (out_item && r.index >= 0) {
        int items[UI_MAX_VISIBLE_ROWS];
        int n = menu_collect_items(g_menu_cur, items, UI_MAX_VISIBLE_ROWS);
        if (r.index < n) *out_item = items[r.index];
    }
    return r;
}

static MENU_NOINLINE void menu_touch_slider_norm(int row_idx, float nx) {
    if (!g_menu_wl_valid || row_idx < 0 || row_idx >= g_menu_wl.row_count) return;
    int items[UI_MAX_VISIBLE_ROWS];
    int n = menu_collect_items(g_menu_cur, items, UI_MAX_VISIBLE_ROWS);
    if (row_idx >= n) return;
    int mi = items[row_idx];
    UiRect tr = g_menu_wl.rows[row_idx].slider_track;
    if (tr.w <= 0.0f) return;
    float mx = nx * (float)g_menu_wl.m.fb_w;
    float t = uid_clampf((mx - tr.x) / tr.w, 0.0f, 1.0f);
    int lo, hi, step;
    if (slider_ptr(mi, &lo, &hi, &step)) {
        int val = lo + (int)((float)(hi - lo) * t + 0.5f);
        menu_slider_set(mi, val);
    }
}

static MENU_NOINLINE void menu_touch_scroll_px(float dy_norm) {
    if (!g_menu_wl_valid) return;
    g_menu_scroll_y += dy_norm * (float)g_menu_wl.m.fb_h;
    if (g_menu_scroll_y < 0.0f) g_menu_scroll_y = 0.0f;
    if (g_menu_scroll_y > g_menu_wl.max_scroll_y) g_menu_scroll_y = g_menu_wl.max_scroll_y;
}

static MENU_NOINLINE void menu_touch_click_norm(float nx, float ny, int is_secondary) {
    if (!g_menu_wl_valid) return;
    float mx = nx * (float)g_menu_wl.m.fb_w;
    float my = ny * (float)g_menu_wl.m.fb_h;
    if (menu_hit_search_pill(mx, my)) {
        if (g_search_on) menu_search_open(0);
        else menu_search_pad();
        return;
    }
    UiHitResult hr = ui_workspace_hit(&g_menu_wl, mx, my);
    int items[UI_MAX_VISIBLE_ROWS];
    int n = menu_collect_items(g_menu_cur, items, UI_MAX_VISIBLE_ROWS);
    if (g_search_on && hr.index >= 0 && hr.index < n && hr.kind >= UI_HIT_ROW && hr.kind <= UI_HIT_ROW_CANCEL) {
        menu_search_jump(items[hr.index]);
        return;
    }
    switch (hr.kind) {
    case UI_HIT_OUTSIDE:
    case UI_HIT_CLOSE: menu_disarm_confirm(); g_zoom_preview_active = 0; g_menu_open = 0; break;
    case UI_HIT_SECTION: menu_switch(hr.index - g_menu_cur); break;
    case UI_HIT_PREVIEW:
        if (g_slot_preview_shown) break;   /* the slot card: no flip, no zoom preview */
        if (g_menu_cur == UI_SEC_DISPLAY && g_menu_sel >= 0 && g_menu_sel < n &&
            (items[g_menu_sel] == MI_ZOOM || items[g_menu_sel] == MI_ZOOM_PREVIEW))
            menu_enter_zoom_preview();
        else if (g_layout_cfg.single_screen) plat_single_screen_flip();
        break;
    case UI_HIT_ROW_CONFIRM:
        if (hr.index >= 0 && hr.index < n && menu_confirm_click_ready()) menu_exec_confirm(items[hr.index]);
        break;
    case UI_HIT_ROW_CANCEL: menu_disarm_confirm(); break;
    case UI_HIT_ROW_RESET:
        if (hr.index >= 0 && hr.index < n) menu_reset_item(items[hr.index]);
        break;
    case UI_HIT_ROW_DEC:
        if (hr.index >= 0 && hr.index < n) { g_menu_sel = hr.index; menu_activate(items[hr.index], -1); }
        break;
    case UI_HIT_ROW_INC:
        if (hr.index >= 0 && hr.index < n) { g_menu_sel = hr.index; menu_activate(items[hr.index], 1); }
        break;
    case UI_HIT_ROW_SLIDER:
        g_menu_sel = hr.index;
        menu_touch_slider_norm(hr.index, nx);
        break;
    case UI_HIT_ROW_VALUE:
    case UI_HIT_ROW:
        if (hr.index >= 0 && hr.index < n) {
            g_menu_sel = hr.index;
            if (g_confirm_mi != items[hr.index])
                menu_activate(items[hr.index], is_secondary ? -1 : 1);
        }
        break;
    default: break;
    }
}
#endif

/* ------------------------------------------------------------------ Event Handling */
/* ------------------------------------------------------------------ Settings search & hold-to-toggle */
static MENU_NOINLINE void menu_search_open(int on) {
    g_search_on = on;
    g_search_q[0] = 0;
    g_menu_sel = 0;
    g_menu_scroll_y = 0.0f;
    g_menu_ensured_sec = -1;
    g_confirm_mi = -1;
    if (on) SDL_StartTextInput(menu_window());
    else SDL_StopTextInput(menu_window());
}

/* Enter on a result: its own section, that row selected */
static MENU_NOINLINE void menu_search_jump(int mi) {
    int s, r;
    menu_search_open(0);
    if (menu_find_item(mi, &s, &r)) {
        g_menu_cur = s;
        g_menu_sel = r;
        g_menu_ensured_sec = -1;
    }
}

/* a controller has no keyboard: type the query in the Name Entry overlay */
static MENU_NOINLINE void menu_search_pad(void) {
    char q[64];
    /* the search leaves an armed prompt (as menu_search_open does), and before Name Entry, whose events (a
     * controller's removal too) do not pass menu_event: a prompt armed for a controller unplugged there would
     * otherwise survive a cancelled search */
    menu_disarm_confirm();
    int ok = plat_text_entry(g_search_on ? g_search_q : "", q, sizeof q, 24) == 1;
    if (g_quit_req) {   /* a window closed during Name Entry (ne_event ate the event): leave the menu too */
        g_menu_open = 0;
        return;
    }
    if (!ok) {   /* cancelled: ne_run stopped text input; a search in progress keeps typing */
        if (g_search_on) SDL_StartTextInput(menu_window());
        return;
    }
    menu_search_open(q[0] != 0);
    snprintf(g_search_q, sizeof g_search_q, "%s", q);
    if (g_search_on) SDL_StopTextInput(menu_window());   /* typed already: no keyboard pops up */
}

/* T / right-stick click on a bind row: hold-to-toggle for that action */
static MENU_NOINLINE void menu_toggle_hold(int mi) {
    if (mi < MI_BIND_BASE || mi >= MI_BIND_BASE + IN_ACTION_COUNT) return;
    int a = mi - MI_BIND_BASE;
    if (!(IN_TOGGLE_ACTIONS & (1u << a))) {
        menu_set_note("%s cannot be hold-to-toggle", bind_action_label(a));
        return;
    }
    uint32_t t = input_toggle_actions() ^ (1u << a);
    input_set_toggle_actions(t);
    input_toggle_reset();
    if (input_save(NULL)) {
        menu_set_note("Cannot save: %s", input_last_error());
        return;
    }
    int on = (t >> a) & 1;
    menu_set_note(on ? "%s: press to hold, press again to let go (saved)" : "%s: held while pressed (saved)", bind_action_label(a));
    ui_osd_toast(bind_action_label(a), on ? "Hold-to-toggle" : "Hold", 1, 1400);
}

/* 1 = the event was the search's */
static MENU_NOINLINE int menu_search_event(const SDL_Event *e, const int *items, int n) {
    switch (e->type) {
    case SDL_EVENT_TEXT_INPUT: {
        size_t len = strlen(g_search_q);
        for (const char *t = e->text.text; t && *t && len + 1 < sizeof g_search_q; t++)
            if ((unsigned char)*t >= 0x20) g_search_q[len++] = *t;
        g_search_q[len] = 0;
        g_menu_sel = 0;
        g_menu_scroll_y = 0.0f;
        g_menu_ensured_sec = -1;
        return 1;
    }
    case SDL_EVENT_KEY_DOWN: {
        SDL_Keycode k = e->key.key;
        if (k == SDLK_ESCAPE) { if (!e->key.repeat) menu_search_open(0); return 1; }
        if (k == SDLK_BACKSPACE) {
            size_t len = strlen(g_search_q);
            if (len) g_search_q[len - 1] = 0;
            else if (!e->key.repeat) menu_search_open(0);
            g_menu_sel = 0;
            return 1;
        }
        if ((k == SDLK_RETURN || k == SDLK_KP_ENTER) && !(e->key.mod & SDL_KMOD_ALT)) {   /* Alt+Enter: fullscreen */
            if (!e->key.repeat && g_menu_sel >= 0 && g_menu_sel < n) menu_search_jump(items[g_menu_sel]);
            return 1;
        }
        /* arrows, page keys, F11 / Alt+Enter: as usual; letters only type (TEXT_INPUT) */
        return !(k == SDLK_UP || k == SDLK_DOWN || k == SDLK_PAGEUP || k == SDLK_PAGEDOWN || k == SDLK_F11 ||
                 ((e->key.mod & SDL_KMOD_ALT) && (k == SDLK_RETURN || k == SDLK_KP_ENTER)));
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        g_input_hint_kind = 1;
        switch (input_menu_button(e->gbutton.which, e->gbutton.button)) {
        case SDL_GAMEPAD_BUTTON_SOUTH:
            if (g_menu_sel >= 0 && g_menu_sel < n) menu_search_jump(items[g_menu_sel]);
            return 1;
        case SDL_GAMEPAD_BUTTON_EAST: menu_search_open(0); return 1;
        case SDL_GAMEPAD_BUTTON_BACK: menu_search_pad(); return 1;
        case SDL_GAMEPAD_BUTTON_DPAD_UP:
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
        case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER:
        case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER:
        case SDL_GAMEPAD_BUTTON_START:
        case SDL_GAMEPAD_BUTTON_LEFT_STICK:
            return 0;   /* navigate results, switch section (closes search), or close menu */
        default:
            return 1;   /* do not adjust, reset, or toggle settings directly from search results */
        }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        return e->gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX;   /* keep vertical scroll, block horizontal adjust */
    case SDL_EVENT_MOUSE_BUTTON_DOWN: {
        SDL_Window *mw = menu_window();
        SDL_WindowID mwid = mw ? SDL_GetWindowID(mw) : 0;
        if (!g_menu_wl_valid || (e->button.button != SDL_BUTTON_LEFT && e->button.button != SDL_BUTTON_RIGHT) ||
            (mwid && e->button.windowID != mwid)) return 0;
        float pd = SDL_GetWindowPixelDensity(mw);
        float mx = e->button.x * pd, my = e->button.y * pd;
        if (e->button.button == SDL_BUTTON_LEFT && menu_hit_search_pill(mx, my)) {
            menu_search_open(0);
            return 1;
        }
        UiHitResult hr = ui_workspace_hit(&g_menu_wl, mx, my);
        if (hr.index >= 0 && hr.index < n && hr.kind >= UI_HIT_ROW && hr.kind <= UI_HIT_ROW_CANCEL) {
            if (e->button.button == SDL_BUTTON_LEFT) menu_search_jump(items[hr.index]);
            return 1;
        }
        return 0;
    }
    default: return 0;
    }
}

static MENU_NOINLINE void menu_event(const SDL_Event *e) {
#ifdef ALBW_ANDROID
    if (e->type == SDL_EVENT_KEY_DOWN && e->key.key == SDLK_AC_BACK && g_bind_wait >= 0) {
        g_bind_wait = -1;
        return;
    }
    if (vpad_menu_event(e)) { g_input_hint_kind = 2; return; }
    if (e->type == SDL_EVENT_KEY_DOWN && e->key.key == SDLK_AC_BACK) {
        if (g_confirm_mi >= 0) { menu_disarm_confirm(); return; }
        g_zoom_preview_active = 0;
        g_menu_open = 0;
        return;
    }
#else
    if (e->type == SDL_EVENT_FINGER_DOWN) {
        g_ui_touch_seen = 1;
        g_input_hint_kind = 2;
        return;
    }
#endif
    if (e->type == SDL_EVENT_WINDOW_FOCUS_LOST || e->type == SDL_EVENT_WINDOW_MINIMIZED) {
        g_slider_drag_mi = -1;
        g_scroll_drag = 0;
        plat_rumble_focus_sync();
    } else if (e->type == SDL_EVENT_WINDOW_FOCUS_GAINED || e->type == SDL_EVENT_WINDOW_RESTORED) {
        plat_rumble_focus_sync();
    }
    plat_qol_event(e);   /* background mute while the menu is open too */

    if (g_bind_wait >= 0) {
        if (e->type == SDL_EVENT_QUIT || e->type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
            g_bind_wait = -1; g_quit_req = 1; g_menu_open = 0; return;
        }
        if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat && e->key.key == SDLK_ESCAPE) {
            g_bind_wait = -1; return;
        }
        if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat && e->key.key == SDLK_DELETE) {
            bind_set(g_bind_wait, ""); g_bind_wait = -1; return;
        }
        input_handle_event(e);
        char nm[48];
        uint32_t id;
        if (input_capture(nm, sizeof nm, &id)) {
            /* Never let a keyboard event silently become a controller binding. */
#ifdef ALBW_ANDROID
            /* Android: a physical button is unambiguous even when the keyboard was selected */
            if (id) g_bind_pad = 1;
            else if (g_bind_pad) { menu_set_note("Press a controller button or cancel with Back"); return; }
#else
            /* desktop: the target device stays as chosen (a stray stick crossing must not rebind the
             * controller while a key is wanted); input_check_binding refuses the other device */
            if (!id && g_bind_pad) { menu_set_note("Press a controller button or cancel with Esc"); return; }
#endif
            char err[160];
            if (input_check_binding(nm, !g_bind_pad, (InAction)g_bind_wait, err, sizeof err) == 0) {
                bind_set(g_bind_wait, nm);
                g_bind_wait = -1;
            }
        }
        return;
    }

    /* An armed prompt's legend names the buttons of the controller that was active when it was armed
     * (menu_pad_legend); a button of another controller, whose layout may differ, disarms it rather
     * than confirming or cancelling with that controller's own mapping. */
    if (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && g_confirm_mi >= 0 && e->gbutton.which != g_confirm_pad) {
        input_handle_event(e);
        menu_disarm_confirm();
        return;
    }
    /* Controller hot-plug while the menu is open (plat_poll does not run): keep input.c's list current, and
     * disarm a prompt whose controller went away (F8: a reset armed for it must not fall to another one). */
    if (e->type == SDL_EVENT_JOYSTICK_ADDED || e->type == SDL_EVENT_GAMEPAD_ADDED ||
        e->type == SDL_EVENT_GAMEPAD_REMOVED || e->type == SDL_EVENT_GAMEPAD_REMAPPED) {
        input_handle_event(e);
        if (e->type == SDL_EVENT_GAMEPAD_REMOVED && g_confirm_mi >= 0 && e->gdevice.which == g_confirm_pad)
            menu_disarm_confirm();
        return;
    }
    /* Keep the active controller and axis threshold state current during navigation. */
    uint32_t active_before = input_active_pad(NULL, 0);
    if (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e->type == SDL_EVENT_GAMEPAD_AXIS_MOTION)
        input_handle_event(e);
    /* A stick or trigger crossing on another controller makes that one active: the prompt's legend and the Target
     * device row would then describe it while the prompt still belongs to the controller it was armed with, so it
     * disarms, as for another controller's button above. Only this event's switch counts: drift below the press
     * threshold changes nothing, and a prompt armed with no controller stays armed when the first one connects and
     * becomes active (F8 round 2) */
    if (e->type == SDL_EVENT_GAMEPAD_AXIS_MOTION && g_confirm_mi >= 0 &&
        input_active_pad_left(g_confirm_pad, active_before, input_active_pad(NULL, 0)))
        menu_disarm_confirm();
    int items[UI_MAX_VISIBLE_ROWS];
    int n = menu_collect_items(g_menu_cur, items, UI_MAX_VISIBLE_ROWS);
    SDL_Window *mw = menu_window();
    SDL_WindowID mwid = mw ? SDL_GetWindowID(mw) : 0;
    float pd = SDL_GetWindowPixelDensity(mw);
    if (g_search_on && menu_search_event(e, items, n)) return;

    switch (e->type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        g_quit_req = 1; g_zoom_preview_active = 0; g_menu_open = 0; return;
    case SDL_EVENT_KEY_DOWN: {
        g_input_hint_kind = 0;
        SDL_Keycode k = e->key.key;
        SDL_Keymod mod = e->key.mod;
        int shift = (mod & SDL_KMOD_SHIFT) != 0;
        int alt = (mod & SDL_KMOD_ALT) != 0;
        int ctrl_gui = (mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;

        if (!e->key.repeat && (k == SDLK_F11 || (alt && !ctrl_gui && (k == SDLK_RETURN || k == SDLK_KP_ENTER)))) {
            plat_fullscreen_toggle((int)e->key.scancode);
            return;
        }
        if (k == SDLK_ESCAPE) {
            if (!e->key.repeat) {
                if (g_confirm_mi >= 0) menu_disarm_confirm();
                else { g_zoom_preview_active = 0; g_menu_open = 0; }
            }
            return;
        }
        if (k == SDLK_BACKSPACE) {
            if (!e->key.repeat && g_menu_sel >= 0 && g_menu_sel < n)
                menu_reset_item(items[g_menu_sel]);
            return;
        }
        if (k == SDLK_UP) menu_move(-1);
        else if (k == SDLK_DOWN) menu_move(1);
        else if (k == SDLK_LEFT) menu_adjust(-1);
        else if (k == SDLK_RIGHT) menu_adjust(1);
        else if (k == SDLK_TAB) menu_switch(shift ? -1 : 1);
        else if (k == SDLK_PAGEUP) {
            if (g_menu_cur == UI_SEC_DISPLAY && g_menu_sel >= 0 && g_menu_sel < n && items[g_menu_sel] == MI_ZOOM)
                menu_activate(MI_ZOOM, -1);
            else menu_move(-5);
        }
        else if (k == SDLK_PAGEDOWN) {
            if (g_menu_cur == UI_SEC_DISPLAY && g_menu_sel >= 0 && g_menu_sel < n && items[g_menu_sel] == MI_ZOOM)
                menu_activate(MI_ZOOM, 1);
            else menu_move(5);
        }
        else if (k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE) {
            if (!e->key.repeat && g_menu_sel >= 0 && g_menu_sel < n)
                menu_accept(items[g_menu_sel], shift ? -1 : 1);
        }
        else if ((k == SDLK_PLUS || k == SDLK_EQUALS || k == SDLK_KP_PLUS) && !e->key.repeat) {
            menu_adjust(1);
        }
        else if ((k == SDLK_MINUS || k == SDLK_KP_MINUS) && !e->key.repeat) {
            menu_adjust(-1);
        }
        else if (k == SDLK_DELETE && !e->key.repeat) {
            if (g_menu_sel >= 0 && g_menu_sel < n) {
                int mi = items[g_menu_sel];
                if (mi >= MI_BIND_BASE && mi < MI_BIND_BASE + IN_ACTION_COUNT)
                    bind_set(mi - MI_BIND_BASE, "");
                else
                    menu_adjust(-1);
            }
        }
        else if ((k == SDLK_P) && !e->key.repeat && g_menu_cur == UI_SEC_DISPLAY &&
                 g_menu_sel >= 0 && g_menu_sel < n &&
                 (items[g_menu_sel] == MI_ZOOM || items[g_menu_sel] == MI_ZOOM_PREVIEW)) {
            menu_enter_zoom_preview();
        }
        else if ((k == SDLK_F5 || k == SDLK_F9 || k == SDLK_F10) && !e->key.repeat) {
            plat_layout_event(e);
        }
        else if (!e->key.repeat && (k == SDLK_SLASH || (k == SDLK_F && ctrl_gui))) {
            menu_search_open(1);
        }
        else if (k == SDLK_T && !e->key.repeat && g_menu_sel >= 0 && g_menu_sel < n) {
            menu_toggle_hold(items[g_menu_sel]);
        }
        return;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        g_input_hint_kind = 1;
        switch (input_menu_button(e->gbutton.which, e->gbutton.button)) {
        case SDL_GAMEPAD_BUTTON_DPAD_UP: menu_move(-1); break;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN: menu_move(1); break;
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT: menu_adjust(-1); break;
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: menu_adjust(1); break;
        case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: menu_switch(-1); break;
        case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: menu_switch(1); break;
        case SDL_GAMEPAD_BUTTON_SOUTH:
            if (g_menu_sel >= 0 && g_menu_sel < n) menu_accept(items[g_menu_sel], 1);
            break;
        case SDL_GAMEPAD_BUTTON_WEST:
            if (g_menu_sel >= 0 && g_menu_sel < n) menu_reset_item(items[g_menu_sel]);
            break;
        case SDL_GAMEPAD_BUTTON_NORTH:
            if (g_menu_cur == UI_SEC_DISPLAY && g_menu_sel >= 0 && g_menu_sel < n &&
                (items[g_menu_sel] == MI_ZOOM || items[g_menu_sel] == MI_ZOOM_PREVIEW))
                menu_enter_zoom_preview();
            else
                menu_adjust(-1);
            break;
        case SDL_GAMEPAD_BUTTON_EAST:
        case SDL_GAMEPAD_BUTTON_START:
            if (g_confirm_mi >= 0) menu_disarm_confirm();
            else { g_zoom_preview_active = 0; g_menu_open = 0; }
            break;
        case SDL_GAMEPAD_BUTTON_LEFT_STICK:
            if (g_confirm_mi >= 0) menu_disarm_confirm();
            else {
                input_suppress_pad_button_until_release(SDL_GAMEPAD_BUTTON_LEFT_STICK);
                g_zoom_preview_active = 0;
                g_menu_open = 0;
            }
            break;
        case SDL_GAMEPAD_BUTTON_BACK: menu_search_pad(); break;
        case SDL_GAMEPAD_BUTTON_RIGHT_STICK:
            /* R3 just after opening is the tail of an L3+R3 habit (the old MENU chord), not a
             * hold-to-toggle change that would be saved to input.cfg */
            if (plat_ticks_ns() - g_menu_opened_ns < MENU_R3_GRACE_NS) break;
            if (g_menu_sel >= 0 && g_menu_sel < n) menu_toggle_hold(items[g_menu_sel]);
            break;
        default: break;
        }
        return;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        static int pad_axis_lock;
        int ax = e->gaxis.axis, v = e->gaxis.value;
        if (ax == SDL_GAMEPAD_AXIS_LEFTX || ax == SDL_GAMEPAD_AXIS_LEFTY) {
            int dir = (v > 20000) ? 1 : (v < -20000 ? -1 : 0);
            int bit = (ax == SDL_GAMEPAD_AXIS_LEFTX ? 2 : 1);
            if (!dir) { pad_axis_lock &= ~bit; return; }
            if (pad_axis_lock & bit) return;
            pad_axis_lock |= bit;
            g_input_hint_kind = 1;
            if (ax == SDL_GAMEPAD_AXIS_LEFTY) menu_move(dir);
            else menu_adjust(dir);
        }
        return;
    }
    case SDL_EVENT_MOUSE_MOTION:
        if (!g_menu_wl_valid || (mwid && e->motion.windowID != mwid)) return;
        if ((g_slider_drag_mi >= 0 || g_scroll_drag) && !(e->motion.state & SDL_BUTTON_LMASK)) {
            g_slider_drag_mi = -1;
            g_scroll_drag = 0;
        }
        {
            float mx = e->motion.x * pd, my = e->motion.y * pd;
            if (g_slider_drag_mi >= 0) {
                for (int r = 0; r < g_menu_wl.row_count && r < n; r++) {
                    if (items[r] == g_slider_drag_mi && g_menu_wl.rows[r].slider_track.w > 0.0f) {
                        UiRect tr = g_menu_wl.rows[r].slider_track;
                        float t = uid_clampf((mx - tr.x) / tr.w, 0.0f, 1.0f);
                        int lo, hi, step;
                        if (slider_ptr(g_slider_drag_mi, &lo, &hi, &step))
                            menu_slider_set(g_slider_drag_mi, lo + (int)((float)(hi - lo) * t + 0.5f));
                        break;
                    }
                }
                return;
            }
            if (g_scroll_drag && g_menu_wl.scrollbar_track.h > 0.0f) {
                float t = uid_clampf((my - g_menu_wl.scrollbar_track.y) / g_menu_wl.scrollbar_track.h, 0.0f, 1.0f);
                g_menu_scroll_y = t * g_menu_wl.max_scroll_y;
                return;
            }
            UiHitResult hr = ui_workspace_hit(&g_menu_wl, mx, my);
            g_hover_sec = (hr.kind == UI_HIT_SECTION) ? hr.index : -1;
            g_hover_row = (hr.index >= 0 && hr.kind >= UI_HIT_ROW && hr.kind <= UI_HIT_ROW_CANCEL) ? hr.index : -1;
            if (g_hover_row >= 0 && g_hover_row < n)
                g_menu_sel = g_hover_row; /* highlight matches hover cleanly, NEVER switches tabs! */
        }
        return;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e->button.which != SDL_TOUCH_MOUSEID) g_input_hint_kind = 0;
        if (!g_menu_wl_valid || (mwid && e->button.windowID != mwid)) return;
        if (e->button.button == SDL_BUTTON_LEFT || e->button.button == SDL_BUTTON_RIGHT) {
            float mx = e->button.x * pd, my = e->button.y * pd;
            int back = (e->button.button == SDL_BUTTON_RIGHT);
            if (!back && menu_hit_search_pill(mx, my)) {
                menu_search_open(1);
                return;
            }
            UiHitResult hr = ui_workspace_hit(&g_menu_wl, mx, my);
            switch (hr.kind) {
            case UI_HIT_OUTSIDE:
            case UI_HIT_CLOSE:
                menu_disarm_confirm(); g_zoom_preview_active = 0; g_menu_open = 0;
                break;
            case UI_HIT_SECTION:
                menu_switch(hr.index - g_menu_cur);
                break;
            case UI_HIT_SCROLLBAR:
                if (g_menu_wl.max_scroll_y > 0.0f) {
                    g_scroll_drag = 1;
                    g_menu_scroll_y = hr.slider_t * g_menu_wl.max_scroll_y;
                }
                break;
            case UI_HIT_PREVIEW:
                if (g_slot_preview_shown) break;   /* the slot card: no flip, no zoom preview */
                if (g_menu_cur == UI_SEC_DISPLAY && g_menu_sel >= 0 && g_menu_sel < n &&
                    (items[g_menu_sel] == MI_ZOOM || items[g_menu_sel] == MI_ZOOM_PREVIEW))
                    menu_enter_zoom_preview();
                else if (g_layout_cfg.single_screen)
                    plat_single_screen_flip();
                break;
            case UI_HIT_ROW_CONFIRM:
                if (back && g_confirm_mi == MI_LANG) break;
                if (hr.index >= 0 && hr.index < n && menu_confirm_click_ready()) menu_exec_confirm(items[hr.index]);
                break;
            case UI_HIT_ROW_CANCEL:
                menu_disarm_confirm();
                break;
            case UI_HIT_ROW_RESET:
                if (hr.index >= 0 && hr.index < n) menu_reset_item(items[hr.index]);
                break;
            case UI_HIT_ROW_DEC:
                if (hr.index >= 0 && hr.index < n) { g_menu_sel = hr.index; menu_activate(items[hr.index], -1); }
                break;
            case UI_HIT_ROW_INC:
                if (hr.index >= 0 && hr.index < n) { g_menu_sel = hr.index; menu_activate(items[hr.index], 1); }
                break;
            case UI_HIT_ROW_SLIDER:
                if (hr.index >= 0 && hr.index < n) {
                    int mi = items[hr.index];
                    int lo, hi, step;
                    g_menu_sel = hr.index;
                    if (slider_ptr(mi, &lo, &hi, &step)) {
                        menu_slider_set(mi, lo + (int)((float)(hi - lo) * hr.slider_t + 0.5f));
                        if (!back) g_slider_drag_mi = mi;
                    }
                }
                break;
            case UI_HIT_ROW_VALUE:
            case UI_HIT_ROW:
                if (hr.index >= 0 && hr.index < n) {
                    g_menu_sel = hr.index;
                    if (g_confirm_mi != items[hr.index])
                        menu_activate(items[hr.index], back ? -1 : 1);
                }
                break;
            default: break;
            }
        }
        return;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e->button.button == SDL_BUTTON_LEFT) { g_slider_drag_mi = -1; g_scroll_drag = 0; }
        return;
    case SDL_EVENT_MOUSE_WHEEL:
        if (mwid && e->wheel.windowID != mwid) return;
        menu_wheel_scroll(e->wheel.y < 0 ? 1 : (e->wheel.y > 0 ? -1 : 0));
        return;
    default:
        input_handle_event(e);
        if (e->type == SDL_EVENT_WINDOW_MOVED || e->type == SDL_EVENT_WINDOW_RESIZED ||
            e->type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
            plat_window_geom_event(e->window.windowID);
            if (!g_separate) plat_layout_update();
        }
        if (e->type == SDL_EVENT_WINDOW_DISPLAY_CHANGED || e->type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED)
            plat_check_display_vsync();
        return;
    }
}

/* ------------------------------------------------------------------ Workspace Rendering */
/* PR #152 D1: the controller legends name the buttons that really confirm, cancel, reset and do the
 * alternate action (input_menu_labels: the effective mapping, as the active controller prints them), so a
 * Nintendo-layout game on an Xbox pad (Android: east confirms) says "B Restart   A Cancel". */
enum { LEG_MAIN, LEG_COMPACT, LEG_ZOOM, LEG_LANG, LEG_NAME };
static MENU_NOINLINE const char *menu_pad_legend(char *buf, size_t n, int which) {
    InputMenuLabels L;
    input_menu_labels(input_active_pad(NULL, 0), &L);
    switch (which) {
    case LEG_COMPACT:
        snprintf(buf, n, "D-Pad Nav   |   LB/RB Tab   |   %s Act   |   %s/Start/L3 Close", L.confirm, L.cancel);
        break;
    case LEG_ZOOM:
        snprintf(buf, n, "Left/Right Zoom   |   %s Preview In-Game   |   %s Reset 100%%   |   %s Close",
                 L.alt, L.reset, L.cancel);
        break;
    case LEG_LANG:
        snprintf(buf, n, "Unsaved progress will be lost!   %s Restart   %s Cancel", L.confirm, L.cancel);
        break;
    case LEG_NAME:
        snprintf(buf, n, "Type name / Enter OK / Esc Cancel   |   Pad: Up/Down letter, Right/%s add, Left/%s del, Start OK",
                 L.confirm, L.cancel);
        break;
    default:
        snprintf(buf, n, "D-Pad Nav / Adjust   |   LB/RB Sections   |   %s Activate   |   %s Reset Default   |   "
                 "%s/Start/L3 Close", L.confirm, L.reset, L.cancel);
        break;
    }
    return buf;
}

static MENU_NOINLINE void menu_draw(int ww, int wh) {
    if (ww <= 0 || wh <= 0) return;

    static int items[UI_MAX_VISIBLE_ROWS];
    static char lbls[UI_MAX_VISIBLE_ROWS][96];
    static char vals[UI_MAX_VISIBLE_ROWS][96];
    static UiRowSpec specs[UI_MAX_VISIBLE_ROWS];
    int n = menu_collect_items(g_menu_cur, items, UI_MAX_VISIBLE_ROWS);
    if (g_menu_sel >= n) g_menu_sel = n > 0 ? n - 1 : 0;

    for (int i = 0; i < n; i++)
        menu_describe_row(items[i], lbls[i], sizeof lbls[i], vals[i], sizeof vals[i], &specs[i]);

    UiMetrics m;
    ui_get_window_metrics(menu_window(), ww, wh, &m);
    if (!g_layout_cfg.menu_centered && m.bp == UI_BP_DESKTOP)
        m.bp = UI_BP_HANDHELD; /* Compact style option selects cleaner 2-pane compact bar view */

    int prev_mask = 3;
    if (g_layout_cfg.single_screen)
        prev_mask = g_layout_cfg.show_bottom ? 2 : 1;
    else if (g_separate) {
        int t = layout_separate_visible(&g_layout_cfg, SCREEN_TOP);
        int b = layout_separate_visible(&g_layout_cfg, SCREEN_BOTTOM);
        prev_mask = (t ? 1 : 0) | (b ? 2 : 0);
        if (!prev_mask) prev_mask = 1;
    } else if (g_layout_cfg.preset == LAYOUT_TOP_ONLY) prev_mask = 1;
    else if (g_layout_cfg.preset == LAYOUT_BOTTOM_ONLY) prev_mask = 2;
    if (plat_widescreen_effective()) prev_mask |= UI_PREVIEW_WIDESCREEN;

    ui_workspace_compute(&g_menu_wl, &m, specs, n, g_menu_scroll_y, prev_mask);
    if (g_menu_cur != g_menu_ensured_sec || g_menu_sel != g_menu_ensured_sel) {
        g_menu_scroll_y = ui_workspace_ensure_visible(&g_menu_wl, g_menu_sel, g_menu_scroll_y);
        ui_workspace_compute(&g_menu_wl, &m, specs, n, g_menu_scroll_y, prev_mask);
        g_menu_ensured_sec = g_menu_cur;
        g_menu_ensured_sel = g_menu_sel;
    }
    g_menu_scroll_y = g_menu_wl.scroll_y;
    g_menu_wl_valid = 1;

    float dp = m.scale;
    float body_px = m.body_px;
    float title_px = uid_maxf(18.0f * dp, 18.0f);
    float sub_px = uid_maxf(12.0f * dp, 12.0f);
    float val_px = uid_maxf(13.0f * dp, 13.0f);

    if (!ui_begin(ww, wh)) return;

    /* Dim backdrop */
    ui_rect((UiRect){ 0.0f, 0.0f, (float)ww, (float)wh }, UI_COL_BACKDROP);

    /* Outer Obsidian Workspace Shell */
    ui_round_rect(g_menu_wl.outer, 14.0f * dp, UI_COL_PANEL);
    ui_round_rect_outline(g_menu_wl.outer, 14.0f * dp, 1.2f * dp, UI_COL_BORDER_HI);

    /* Header: Title + active section + Search pill + Close pill */
    ui_text_clipped_left(g_menu_wl.header, 4.0f * dp, title_px, UI_COL_INK, "ALBW Workspace");
    {
        float tw = ui_text_width("ALBW Workspace", title_px) + 18.0f * dp;
        UiRect stag = { g_menu_wl.header.x + tw, g_menu_wl.header.y + 8.0f * dp, 120.0f * dp, 24.0f * dp };
        /* search pill, left of the close pill: "Search  /" or the query being typed */
        char sq[96];
        if (g_search_on) snprintf(sq, sizeof sq, "%s_", g_search_q[0] ? g_search_q : "Type to search ");
        else snprintf(sq, sizeof sq, "Search  /");
        float pw = ui_text_width(sq, sub_px) + 24.0f * dp;
        if (g_search_on && pw < 180.0f * dp) pw = 180.0f * dp;
        UiRect pill = { g_menu_wl.close_btn.x - 10.0f * dp - pw, g_menu_wl.close_btn.y, pw, g_menu_wl.close_btn.h };
        int tag_fits = stag.x + stag.w < pill.x - 10.0f * dp;
        if (!tag_fits && !g_search_on && stag.x + stag.w < g_menu_wl.close_btn.x - 10.0f * dp)
            pill.w = 0.0f;   /* narrow: the section tag wins; / and Ctrl+F still search */
        if (pill.x < g_menu_wl.header.x + tw) pill.w = 0.0f;
        if (pill.w > 0.0f) {
            ui_round_rect(pill, 8.0f * dp, g_search_on ? UI_COL_GOLD_SOFT : UI_COL_SURFACE_ALT);
            ui_round_rect_outline(pill, 8.0f * dp, 1.0f * dp, g_search_on ? UI_COL_GOLD : UI_COL_BORDER);
            ui_text_centered_y(pill, 0, 12.0f * dp, sub_px, g_search_on ? UI_COL_GOLD : UI_COL_INK_MUTED, sq);
        }
        g_search_pill = pill;
        if (stag.x + stag.w < (pill.w > 0.0f ? pill.x : g_menu_wl.close_btn.x) - 10.0f * dp) {
            ui_round_rect(stag, 6.0f * dp, UI_COL_GOLD_SOFT);
            ui_text_centered_y(stag, 0, 6.0f * dp, sub_px, UI_COL_GOLD, g_search_on ? "Search" : UI_SEC_NAMES[g_menu_cur]);
        }
    }
    ui_round_rect(g_menu_wl.close_btn, 8.0f * dp, UI_COL_SURFACE_ALT);
    ui_round_rect_outline(g_menu_wl.close_btn, 8.0f * dp, 1.0f * dp, UI_COL_BORDER);
    ui_text_centered_y(g_menu_wl.close_btn, 0, 2.0f * dp, body_px, UI_COL_INK_MUTED, "X");

    /* Section Rail / Tabs */
    if (g_menu_wl.rail.w > 0.0f) {
        ui_round_rect(g_menu_wl.rail, 10.0f * dp, UI_COL_SURFACE);
        ui_round_rect_outline(g_menu_wl.rail, 10.0f * dp, 1.0f * dp, UI_COL_BORDER);
    }
    for (int s = 0; s < UI_SEC_COUNT; s++) {
        UiRect tr = g_menu_wl.section_tab[s];
        if (tr.w <= 0.0f) continue;
        int cur = (s == g_menu_cur);
        int hov = (s == g_hover_sec);
        UiCol bg = cur ? UI_COL_GOLD_SOFT : (hov ? UI_COL_SURFACE_ALT : (g_menu_wl.rail.w > 0 ? (UiCol){0,0,0,0} : UI_COL_SURFACE));
        if (bg.a > 0.01f) ui_round_rect(tr, 8.0f * dp, bg);
        if (cur) {
            ui_round_rect_outline(tr, 8.0f * dp, 1.2f * dp, UI_COL_GOLD);
            if (g_menu_wl.rail.w > 0.0f)
                ui_round_rect((UiRect){ tr.x + 3.0f * dp, tr.y + 7.0f * dp, 3.5f * dp, tr.h - 14.0f * dp }, 2.0f * dp, UI_COL_GOLD);
        }
        int align = (g_menu_wl.rail.w > 0.0f) ? -1 : 0;
        float pad = (g_menu_wl.rail.w > 0.0f) ? 14.0f * dp : 4.0f * dp;
        float tab_px = (g_menu_wl.m.bp == UI_BP_COMPACT) ? uid_clampf(body_px * 0.90f, 12.5f, 14.5f) : body_px;
        ui_text_centered_y(tr, align, pad, tab_px, cur ? UI_COL_GOLD : (hov ? UI_COL_INK : UI_COL_INK_MUTED), UI_SEC_NAMES[s]);
    }

    /* Center Settings Card & Scissored Scrollable Rows */
    ui_round_rect(g_menu_wl.body, 10.0f * dp, UI_COL_SURFACE);
    ui_round_rect_outline(g_menu_wl.body, 10.0f * dp, 1.0f * dp, UI_COL_BORDER);

    const char *reset_clipped = NULL;   /* the armed reset prompt's label, when its row cuts it */
    ui_push_scissor(g_menu_wl.body_clip);
    for (int i = 0; i < n && i < UI_MAX_VISIBLE_ROWS; i++) {
        const UiRowLayout *rl = &g_menu_wl.rows[i];
        if (!rl->active) continue;
        int mi = items[i];
        int sel = (i == g_menu_sel);
        int hov = (i == g_hover_row);
        int conflict = (mi >= MI_BIND_BASE && mi < MI_BIND_BASE + IN_ACTION_COUNT) ? menu_bind_conflict(mi - MI_BIND_BASE, NULL, 0) : 0;

        UiCol row_bg = sel ? UI_COL_SURFACE_ALT : (hov ? ui_col_alpha(UI_COL_SURFACE_ALT, 0.55f) : (UiCol){0,0,0,0});
        if (conflict) row_bg = sel ? UI_COL_CRIMSON_SOFT : ui_col_alpha(UI_COL_CRIMSON, 0.10f);
        if (row_bg.a > 0.01f) ui_round_rect(rl->row, 8.0f * dp, row_bg);
        if (sel) {
            ui_round_rect_outline(rl->row, 8.0f * dp, 1.1f * dp, conflict ? UI_COL_CRIMSON : UI_COL_GOLD);
            ui_round_rect((UiRect){ rl->row.x + 2.5f * dp, rl->row.y + 6.0f * dp, 3.0f * dp, rl->row.h - 12.0f * dp },
                          1.5f * dp, conflict ? UI_COL_CRIMSON : UI_COL_GOLD);
        }

        /* Fable Lorule-violet modified dot */
        float lx = rl->label.x;
        if (rl->spec.modified) {
            ui_circle(lx + 4.0f * dp, rl->label.y + rl->label.h * 0.5f, 3.5f * dp, UI_COL_VIOLET);
            lx += 13.0f * dp;
        }
        UiRect lrect = { lx, rl->label.y, uid_maxf(12.0f, rl->label.x + rl->label.w - lx), rl->label.h };
        UiCol lcol = !rl->spec.enabled ? UI_COL_INK_DIM : (conflict ? UI_COL_CRIMSON : (sel ? UI_COL_INK : UI_COL_INK_MUTED));
        ui_text_clipped_left(lrect, 2.0f * dp, body_px, lcol, lbls[i]);
        if (mi == MI_BIND_RESET && rl->spec.armed && ui_text_width(lbls[i], body_px) > lrect.w - 4.0f * dp)
            reset_clipped = lbls[i];   /* its scope ("... for all controllers?") would be cut off: the footer says it */

        /* Right-hand row controls */
        if (rl->spec.armed) {
            float button_px = val_px;
            if (mi == MI_LANG) {
                float width = uid_maxf(ui_text_width("Restart", val_px), ui_text_width("Cancel", val_px));
                if (width > rl->confirm_btn.w * 0.92f)
                    button_px *= rl->confirm_btn.w * 0.92f / width;
            }
            ui_round_rect(rl->confirm_btn, 6.0f * dp, UI_COL_CRIMSON);
            ui_text_centered_y(rl->confirm_btn, 0, 4.0f * dp, button_px, UI_COL_INK, mi == MI_LANG ? "Restart" : "Confirm");
            ui_round_rect(rl->cancel_btn, 6.0f * dp, UI_COL_SURFACE);
            ui_round_rect_outline(rl->cancel_btn, 6.0f * dp, 1.0f * dp, UI_COL_BORDER_HI);
            ui_text_centered_y(rl->cancel_btn, 0, 4.0f * dp, button_px, UI_COL_INK_MUTED, "Cancel");
        }
        if (!rl->spec.armed || rl->spec.has_stepper) {
            if (rl->spec.modified && rl->reset_btn.w > 0.0f) {
                ui_round_rect(rl->reset_btn, 6.0f * dp, UI_COL_VIOLET_SOFT);
                ui_round_rect_outline(rl->reset_btn, 6.0f * dp, 1.0f * dp, ui_col_alpha(UI_COL_VIOLET, 0.70f));
                ui_text_centered_y(rl->reset_btn, 0, 2.0f * dp, sub_px, UI_COL_VIOLET, "R");
            }
            if (rl->dec_btn.w > 0.0f) {
                ui_round_rect(rl->dec_btn, 6.0f * dp, UI_COL_PANEL);
                ui_round_rect_outline(rl->dec_btn, 6.0f * dp, 1.0f * dp, UI_COL_BORDER);
                ui_text_centered_y(rl->dec_btn, 0, 2.0f * dp, body_px, UI_COL_INK_MUTED, "<");
            }
            if (rl->inc_btn.w > 0.0f) {
                ui_round_rect(rl->inc_btn, 6.0f * dp, UI_COL_PANEL);
                ui_round_rect_outline(rl->inc_btn, 6.0f * dp, 1.0f * dp, UI_COL_BORDER);
                ui_text_centered_y(rl->inc_btn, 0, 2.0f * dp, body_px, UI_COL_INK_MUTED, ">");
            }
            if (rl->slider_track.w > 0.0f) {
                float th = 6.0f * dp;
                UiRect bar = { rl->slider_track.x + 6.0f * dp,
                               rl->slider_track.y + (rl->slider_track.h - th) * 0.5f,
                               uid_maxf(12.0f, rl->slider_track.w - 12.0f * dp),
                               th };
                ui_round_rect(bar, th * 0.5f, UI_COL_PANEL);
                float fw = bar.w * uid_clampf(rl->spec.slider_t, 0.0f, 1.0f);
                if (fw > 0.0f) {
                    UiRect fill = { bar.x, bar.y, uid_maxf(th, fw), th };
                    ui_round_rect(fill, th * 0.5f, sel ? UI_COL_GOLD : UI_COL_EMERALD);
                }
                ui_circle(bar.x + fw, bar.y + th * 0.5f, 6.5f * dp, UI_COL_INK);
            }
            if (rl->value_pill.w > 0.0f && vals[i][0]) {
                int active_bind = (mi >= MI_BIND_BASE && (mi - MI_BIND_BASE) == g_bind_wait);
                UiCol pbg = active_bind ? UI_COL_GOLD_SOFT :
                            (rl->spec.kind == UI_ROW_TOGGLE && (!strcmp(vals[i], "On") || !strcmp(vals[i], "Smooth"))) ? UI_COL_EMERALD_SOFT :
                            UI_COL_PANEL;
                UiCol vcol = active_bind ? UI_COL_GOLD :
                             !rl->spec.enabled ? UI_COL_INK_DIM :
                             conflict ? UI_COL_CRIMSON :
                             (rl->spec.kind == UI_ROW_TOGGLE && (!strcmp(vals[i], "On") || !strcmp(vals[i], "Smooth"))) ? UI_COL_EMERALD :
                             UI_COL_INK;
                ui_round_rect(rl->value_pill, 6.0f * dp, pbg);
                if (active_bind) ui_round_rect_outline(rl->value_pill, 6.0f * dp, 1.0f * dp, UI_COL_GOLD);
                ui_text_clipped_left(rl->value_pill, 8.0f * dp, val_px, vcol, vals[i]);
            }
        }
    }
    ui_pop_scissor();

    /* Scrollbar */
    if (g_menu_wl.scrollbar_track.w > 0.0f && g_menu_wl.scrollbar_thumb.h > 0.0f) {
        ui_round_rect(g_menu_wl.scrollbar_track, 4.0f * dp, UI_COL_PANEL);
        ui_round_rect(g_menu_wl.scrollbar_thumb, 4.0f * dp, UI_COL_BORDER_HI);
    }

    /* Right-hand Inspector: Sol Live Preview + Detail/Conflict Card */
    int sel_mi = (g_menu_sel >= 0 && g_menu_sel < n) ? items[g_menu_sel] : MI_RESUME;
    int slot_row = sel_mi == MI_SS_SLOT ? 0 : sel_mi == MI_SS_SAVE ? 1 : sel_mi == MI_SS_LOAD ? 2 : -1;
    g_slot_preview_shown = slot_row >= 0 && (g_menu_cur == UI_SEC_FILE || g_search_on) && g_menu_wl.preview_card.w > 0.0f;
    plat_qol_slot_preview(&g_menu_wl, g_ss_slot, g_slot_preview_shown ? slot_row : -1);   /* -1: hidden */
    if (!g_slot_preview_shown && g_menu_wl.preview_card.w > 0.0f) {
        char pnote[128] = "Paused at current game frame";
        if (g_menu_cur == UI_SEC_DISPLAY && (sel_mi == MI_ZOOM || sel_mi == MI_ZOOM_PREVIEW))
            snprintf(pnote, sizeof pnote, "Zoom %d%% \xc2\xb7 P / click Preview: in-game", g_layout_cfg.zoom);
        else if (g_layout_cfg.single_screen)
            snprintf(pnote, sizeof pnote, "Single-screen: %s shown (click to flip)",
                     g_layout_cfg.show_bottom ? "Bottom" : "Top");
        ui_draw_live_preview(&g_menu_wl, g_layout_cfg.zoom, pnote, 1);
    }

    if (g_menu_wl.detail_card.w > 0.0f && g_menu_wl.detail_card.h > 30.0f) {
        UiRect dc = g_menu_wl.detail_card;
        float ip = 10.0f * dp;
        ui_round_rect(dc, 10.0f * dp, UI_COL_SURFACE);
        ui_round_rect_outline(dc, 10.0f * dp, 1.0f * dp, UI_COL_BORDER);

        char def_txt[64];
        int mod = menu_item_modified(sel_mi, def_txt, sizeof def_txt);
        char conf_txt[96] = "";
        int has_conf = (sel_mi >= MI_BIND_BASE && sel_mi < MI_BIND_BASE + IN_ACTION_COUNT)
                       ? menu_bind_conflict(sel_mi - MI_BIND_BASE, conf_txt, sizeof conf_txt) : 0;

        float ty = dc.y + ip;
        if (dc.h >= 86.0f * dp) {
            UiRect tr = { dc.x + ip, ty, dc.w - ip * 2.0f, 20.0f * dp };
            ui_text_clipped_left(tr, 0.0f, uid_maxf(14.0f * dp, 14.0f), UI_COL_INK,
                                 (g_menu_sel >= 0 && g_menu_sel < n) ? lbls[g_menu_sel] : "");
            ty += 24.0f * dp;

            if (has_conf) {
                char msg[128];
                UiRect cr = { dc.x + ip, ty, dc.w - ip * 2.0f, 22.0f * dp };
                snprintf(msg, sizeof msg, "Shared key with: %s", conf_txt);
                ui_round_rect(cr, 5.0f * dp, UI_COL_CRIMSON_SOFT);
                ui_text_clipped_left(cr, 6.0f * dp, sub_px, UI_COL_CRIMSON, msg);
                ty += 26.0f * dp;
            } else if (mod && def_txt[0]) {
                UiRect mr = { dc.x + ip, ty, dc.w - ip * 2.0f, 22.0f * dp };
                ui_round_rect(mr, 5.0f * dp, UI_COL_VIOLET_SOFT);
                ui_text_clipped_left(mr, 6.0f * dp, sub_px, UI_COL_VIOLET, def_txt);
                ty += 26.0f * dp;
            }

            if (g_menu_note_live[0]) {
                UiRect nr = { dc.x + ip, ty, dc.w - ip * 2.0f, 20.0f * dp };
                ui_text_clipped_left(nr, 0.0f, sub_px, UI_COL_GOLD, g_menu_note_live);
                ty += 22.0f * dp;
            }
        } else {
            if (has_conf) {
                char msg[128];
                UiRect cr = { dc.x + ip, ty, dc.w - ip * 2.0f, 18.0f * dp };
                snprintf(msg, sizeof msg, "Shared key with: %s", conf_txt);
                ui_text_clipped_left(cr, 0.0f, sub_px, UI_COL_CRIMSON, msg);
                ty += 20.0f * dp;
            } else if (g_menu_note_live[0]) {
                UiRect nr = { dc.x + ip, ty, dc.w - ip * 2.0f, 18.0f * dp };
                ui_text_clipped_left(nr, 0.0f, sub_px, UI_COL_GOLD, g_menu_note_live);
                ty += 20.0f * dp;
            }
        }

        const char *htxt = menu_help(sel_mi);
        if (htxt && ty < dc.y + dc.h - 14.0f * dp) {
            UiRect hb = { dc.x + ip, ty, dc.w - ip * 2.0f, (dc.y + dc.h - ip) - ty };
            ui_draw_wrapped_text(hb, sub_px, UI_COL_INK_MUTED, htxt, 3.0f * dp);
        }
    }

    /* Dynamic KB / Pad / Touch Footer Legend (or transient feedback when detail card is absent) */
    {
        UiRect fr = g_menu_wl.footer;
        ui_rect((UiRect){ fr.x, fr.y, fr.w, 1.0f }, UI_COL_BORDER);
        UiRect lr = { fr.x + 4.0f * dp, fr.y + 4.0f * dp, fr.w - 8.0f * dp, fr.h - 4.0f * dp };
        char padleg[200];
        if (g_confirm_mi == MI_LANG) {
            ui_text_clipped_left(lr, 0.0f, sub_px, UI_COL_GOLD,
                g_input_hint_kind == 1 ? menu_pad_legend(padleg, sizeof padleg, LEG_LANG) :
                                         "Unsaved progress will be lost!   Enter Restart   Esc Cancel");
        } else if (g_confirm_mi == MI_BIND_RESET && reset_clipped) {
            /* the whole label, else (a high pixel density or UI scale: F8 round 2) its scope first, smaller if need
             * be: the scope must not be cut ("Reset bindings f...") */
            const char *const fit[2] = { reset_clipped, !g_bind_reset_pad ? "Reset (keyboard)?"
                                                      : g_bind_reset.own ? "Reset (this controller)?"
                                                      : "Reset (all controllers)?" };
            float fpx = sub_px;
            int k = ui_fit_line(fit, 2, sub_px, 12.0f, lr.w, &fpx);
            ui_text_clipped_left(lr, 0.0f, fpx, UI_COL_GOLD, fit[k]);
        } else if (g_menu_wl.detail_card.w <= 0.0f && g_menu_note_live[0]) {
            ui_text_clipped_left(lr, 0.0f, sub_px, UI_COL_GOLD, g_menu_note_live);
        } else {
            const char *legend =
                g_input_hint_kind == 1 ? menu_pad_legend(padleg, sizeof padleg, LEG_MAIN) :
                g_input_hint_kind == 2 ? "Tap Section / Item   |   Drag Sliders   |   Swipe List   |   Back Close" :
                                         "Up/Down Select   |   Left/Right Adjust   |   Tab Sections   |   Enter Activate   |   Backspace Reset   |   Esc Close";
            if (g_menu_wl.m.bp == UI_BP_COMPACT) {
                legend = g_input_hint_kind == 1 ? menu_pad_legend(padleg, sizeof padleg, LEG_COMPACT) :
                         g_input_hint_kind == 2 ? "Tap Section / Item   |   Swipe List   |   X Close" :
                                                  "Up/Down   |   Tab   |   Enter Act   |   Esc Close";
            } else if (g_menu_cur == UI_SEC_DISPLAY && (sel_mi == MI_ZOOM || sel_mi == MI_ZOOM_PREVIEW)) {
                legend = g_input_hint_kind == 1 ? menu_pad_legend(padleg, sizeof padleg, LEG_ZOOM) :
                                                  "Left/Right Zoom   |   P / Click Preview: Live In-Game   |   Backspace Reset   |   Esc Close";
            }
            ui_text_clipped_left(lr, 0.0f, sub_px, UI_COL_INK_MUTED, legend);
        }
    }

    ui_end();
    plat_qol_menu_drawn(g_menu_wl.m.fb_w, g_menu_wl.m.fb_h);   /* ALBW_QOL_SCRIPT (debug) */
}

/* menu_run is inlined into plat_end_frame (a fixed stack frame): its entry / exit work stays out of line */
static MENU_NOINLINE void menu_run_begin(void) {
#ifdef ALBW_ANDROID
    g_bind_pad = input_pad_count() > 0;
#endif
    g_menu_opened_ns = plat_ticks_ns();
    interp_note_cfg_event(INTERP_CFG_PAUSE);   /* paused: a retained frame is not interpolated across the menu */
}

static MENU_NOINLINE void menu_run_end(void) {
    interp_note_cfg_event(INTERP_CFG_PAUSE);
    g_slider_drag_mi = -1;   /* a drag the close cut short (L3 / B mid-drag) must not keep the cursor shown */
    g_scroll_drag = 0;
    input_require_fresh_press();   /* MENU still held from closing / bind capture: no instant re-open */
}

static void menu_run(void) {
#if defined(__i386__)
    /* Preserve the exact 0x3ec stack frame of baseline fca88606 plat_end_frame() so
     * ss_convert.c callsite_map() converts v0.3.0 save states across builds byte-identically.
     * 0x2f0 since plat_window_layout() became noinline: its LayoutConfig copy (layout_compute_single)
     * left this frame, so LayoutConfig can grow without moving it. */
    char abi_frame_pad[0x2f0];
    __asm__ volatile("" : : "r"(abi_frame_pad) : "memory");
#endif
    plat_rumble_pause_set(RMB_PAUSE_MENU, 1);
    menu_gl_init();
    menu_disarm_confirm();
#ifdef ALBW_ANDROID
    vpad_menu_reset();
#endif
    g_menu_ensured_sec = -1;
    g_menu_ensured_sel = -1;
    g_slider_drag_mi = -1;
    g_scroll_drag = 0;
    g_bind_wait = -1;
    menu_run_begin();
    while (g_menu_open) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) menu_event(&e);
        if (!g_menu_open) break;
        menu_update_sync();
        if (!g_separate) {
            plat_layout_update();
            SDL_GL_MakeCurrent(win, ctx);
            plat_composite(&g_layout);
            menu_draw(g_layout.ww, g_layout.wh);
            SDL_GL_SwapWindow(win);
        } else {
            SDL_Window *mw = menu_window();
            for (int s = SCREEN_BOTTOM; s >= SCREEN_TOP; s--) {
                if (!layout_separate_visible(&g_layout_cfg, s)) continue;
                Layout l;
                SDL_GL_MakeCurrent(plat_window_of(s), ctx);
                plat_window_layout(s, &l);
                plat_composite(&l);
                if (plat_window_of(s) == mw) menu_draw(l.ww, l.wh);
                SDL_GL_SwapWindow(plat_window_of(s));
            }
            SDL_GL_MakeCurrent(win, ctx);
        }
        pace_to(plat_ticks_ns(), 100);
    }
    menu_disarm_confirm();
#ifdef ALBW_ANDROID
    vpad_menu_reset();
#endif
    g_menu_wl_valid = 0;
    menu_run_end();
    plat_rumble_pause_set(RMB_PAUSE_MENU, 0);
    pace_restart();
}

/* ------------------------------------------------------------------ Standalone Banner / Hint / Zoom Pills */
/* Authentic floating ALBW title prompt matched to the 3DS bottom-screen styling
 * (warm orange fill with dark-red outline, inline (A) button medallion, gentle pulse). */
static void menu_title_hint(int ww, int wh, float rx, float ry, float rw, float rh) {
    static const char *const pre = "Press";
    static const char *const post = "or Enter";
    if (ww <= 0 || wh <= 0 || rw <= 0.0f || rh <= 0.0f) return;
    menu_gl_init();

    uint64_t period_ns = 2400000000ULL;
    float phase = (float)(plat_ticks_ns() % period_ns) / (float)period_ns;
    float tri = phase < 0.5f ? phase * 2.0f : (1.0f - phase) * 2.0f;
    float ease = tri * tri * (3.0f - 2.0f * tri);
    float alpha = 0.78f + 0.22f * ease;

    UiCol fill = { 0.96f + 0.04f * ease, 0.58f + 0.11f * ease, 0.24f + 0.11f * ease, alpha };
    UiCol stroke = { 0.306f, 0.071f, 0.031f, alpha };
    UiCol shadow = { 0.140f, 0.030f, 0.015f, 0.45f * alpha };
    UiCol med_bg = { 0.360f, 0.086f, 0.043f, alpha };
    UiCol med_fg = { 1.000f, 0.914f, 0.722f, alpha };

    float cap_em = ui_font_cap_height_em();
    /* Sized like the game's own title-screen lettering: it scales with the top screen (not a
     * fixed UI size), so the prompt keeps its proportion from 720p up to 4K. */
    float px = uid_clampf(rh * 0.068f, 22.0f, 112.0f);
    float pre_w = ui_text_width(pre, px);
    float post_w = ui_text_width(post, px);
    float gap = px * 0.34f;
    float rad = cap_em * px * 0.64f;
    float total_w = pre_w + gap + rad * 2.0f + gap + post_w;
    if (total_w > rw - 24.0f && total_w > 1.0f) {
        float fit = (rw - 24.0f) / total_w;
        px = uid_maxf(12.0f, px * fit);
        pre_w = ui_text_width(pre, px);
        post_w = ui_text_width(post, px);
        gap = px * 0.34f;
        rad = cap_em * px * 0.64f;
        total_w = pre_w + gap + rad * 2.0f + gap + post_w;
    }

    float sc = px / 24.0f;
    float x0 = rx + (rw - total_w) * 0.5f;
    float cap_cy = ry + rh * 0.835f;
    float by = cap_cy + 0.5f * cap_em * px;
    float med_cx = x0 + pre_w + gap + rad;
    float post_x = med_cx + rad + gap;
    float a_px = px * 0.76f;
    float a_w = ui_text_width("A", a_px);
    float a_by = cap_cy + 0.5f * cap_em * a_px;
    float sx = 1.0f * sc, sy = 2.0f * sc;

    if (!ui_begin(ww, wh)) return;
    ui_text_outlined(x0 + sx, by + sy, px, shadow, shadow, pre);
    ui_circle(med_cx + sx, cap_cy + sy, rad + 1.5f * sc, shadow);
    ui_text_outlined(post_x + sx, by + sy, px, shadow, shadow, post);

    ui_text_outlined(x0, by, px, fill, stroke, pre);
    ui_circle(med_cx, cap_cy, rad + 1.5f * sc, stroke);
    ui_circle(med_cx, cap_cy, rad, med_bg);
    ui_circle_ring(med_cx, cap_cy, rad, uid_maxf(1.4f, 1.5f * sc), fill);
    ui_text_outlined(med_cx - a_w * 0.5f, a_by, a_px, med_fg, stroke, "A");
    ui_text_outlined(post_x, by, px, fill, stroke, post);
    ui_end();
}

/* the title toast was drawn this recently (ns): opening the menu then lands on Support (menu_update_opened) */
static uint64_t g_upd_toast_drawn_ns;

/* the menu just opened (platform.c): while the update toast is up, start at Support, on the update row */
static void menu_update_opened(void) {
    if (!g_upd_toast_drawn_ns || plat_ticks_ns() - g_upd_toast_drawn_ns > 500000000ull) return;
    g_upd_toast_drawn_ns = 0;
    g_menu_cur = UI_SEC_SUPPORT;
    g_menu_sel = 0;
    update_ui_toast_end();
}

/* 1 once the top screen shows a picture, not the black of the boot: three rows of its target (at 1/4, 1/2 and
 * 3/4 of its height) read through a readback ring (no pipeline stall; the answer 1-3 frames late) every 6th
 * frame, judged lit when 2 % of the pixels have a channel above 32. Called only while a toast is due and no
 * picture has been seen, so a launch without an update reads nothing. -1: only a synchronous readback is
 * available here (ALBW_NO_ASYNC_READBACK, no fences or PBOs), which would stall the frame: the toast does not
 * wait for a picture then (code review N2). */
static int menu_upd_top_picture(void) {
    static unsigned frame;
    Readback *rb = &g_rb[RB_UPD];
    const Target *t = &screens[SCREEN_TOP];
    int w = t->w, h = t->h;
    rb_mode_init();
    if (rb->sync) return -1;
    if (w <= 0 || h <= 0 || !t->fbo) return 0;
    if (frame++ % 6 == 0 && rb_begin(rb, (size_t)w * 3 * 4, 0)) {
        if (rb->sync) { rb_end(rb); return -1; }   /* rb_begin fell back to synchronous: read nothing */
        glBindFramebuffer(0x8CA8 /* GL_READ_FRAMEBUFFER */, t->fbo);
        for (int r = 0; r < 3; r++) rb_px(rb, (size_t)r * w * 4, 0, h * (r + 1) / 4, w, 1);
        glBindFramebuffer(0x8CA8 /* GL_READ_FRAMEBUFFER */, 0);
        rb_end(rb);
    }
    const uint8_t *px = rb_poll(rb, NULL);
    if (!px) return 0;
    int lit = 0;
    for (int k = 0; k < w * 3; k++) {
        const uint8_t *p = px + (size_t)k * 4;
        lit += p[0] > 32 || p[1] > 32 || p[2] > 32;
    }
    return lit * 50 >= w * 3;
}

static MENU_NOINLINE void menu_update_banner(GLuint fbo, const Layout *l) {
    /* static: frame_rate 120's second composite (g_comp_repeat) draws the text the tick's first one got */
    static char txt[96];
    static int status_shown;
    static uint64_t status_until_ns;   /* the startup status toast is up until then: the update toast waits */
    static int pic_seen, pic_wait;     /* the game has shown a picture / frames the toast has waited for one */
    static int drawn;                  /* the tick's first composite drew the toast (frame_rate 120: g_comp_repeat) */
    if (fbo != 0) return;
    if (g_comp_repeat) {   /* the second composite: what the first one drew - nothing read or counted again */
        if (!drawn || g_menu_open || !l->visible[SCREEN_TOP]) return;
        goto draw;
    }
    drawn = 0;
    update_ui_confirm_boot();
    if (!status_shown) {   /* after an update or a rollback: what the launcher did (SPEC-update-flow 5.2) */
        status_shown = 1;
        int kind = update_ui_startup_status_kind();
        if (kind) {
            ui_osd_toast(kind == 1 ? "Update" : "Update problem", update_ui_startup_status(), kind == 1 ? 1 : 2, 8000);
            fprintf(stderr, "update: %s\n", update_ui_startup_status());
            status_until_ns = plat_ticks_ns() + 8000000000ull;
        }
    }
    if (g_menu_open || !l->visible[SCREEN_TOP]) return;
    menu_update_sync();
    if (status_until_ns && plat_ticks_ns() < status_until_ns) return;   /* the same place on screen */
    if (!at_title()) return;
    /* the toast and its 720 frames wait for the game's first picture: they ran out over the black boot before
       the title otherwise (the headless run). A readback that never answers lets it start after 1800 frames. */
    if (!pic_seen) {
        if (!update_ui_banner_due()) return;
        int pic = menu_upd_top_picture();
        if (!pic && ++pic_wait < 1800) return;
        pic_seen = 1;
        rb_cancel(&g_rb[RB_UPD]);
        fprintf(stderr, "update: the title toast starts (%s)\n", pic > 0 ? "the game shows a picture"
                : pic < 0 ? "no stall-free readback: not waiting for a picture" : "no picture seen in 1800 frames");
    }
    if (!update_ui_banner_text(txt, sizeof txt)) return;
    drawn = 1;
    g_upd_toast_drawn_ns = plat_ticks_ns();
draw:
    menu_gl_init();
    UiMetrics m;
    ui_get_window_metrics(win, l->ww, l->wh, &m);
    float dp = m.scale;
    float px = uid_maxf(13.0f * dp, 13.0f);
    float rw = l->r[SCREEN_TOP].w;
    float pw = uid_minf(ui_text_width(txt, px) + 28.0f * dp, rw - 16.0f * dp);
    float ph = 28.0f * dp;
    UiRect pill = { l->r[SCREEN_TOP].x + (rw - pw) * 0.5f, l->r[SCREEN_TOP].y + 10.0f * dp, pw, ph };
    if (!ui_begin(l->ww, l->wh)) return;
    ui_round_rect(pill, ph * 0.5f, ui_col_alpha(UI_COL_PANEL, 0.90f));
    ui_round_rect_outline(pill, ph * 0.5f, 1.0f * dp, UI_COL_GOLD);
    ui_text_clipped_left(pill, 12.0f * dp, px, UI_COL_GOLD, txt);
    ui_end();
}

/* ------------------------------------------------------------------ Name Entry (MTSDF + On-screen Keypad) */
static char g_ne_text[64], g_ne_old[64];
static unsigned g_ne_max;
static volatile int g_ne_state;
static int g_ne_ok, g_ne_fresh;
static SDL_Mutex *g_ne_mu;
static SDL_Condition *g_ne_cv;
static const char ne_chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 .-'!?";

static UiNeLayout g_ne_layout;
static int g_ne_open;

static void ne_add(char c) {
    if (g_ne_fresh) g_ne_text[0] = 0, g_ne_fresh = 0;
    size_t n = strlen(g_ne_text);
    if (n < g_ne_max && n + 1 < sizeof g_ne_text && c >= 0x20 && c < 0x7F)
        g_ne_text[n] = c, g_ne_text[n + 1] = 0;
}

static void ne_del(void) {
    if (g_ne_fresh) { g_ne_text[0] = 0, g_ne_fresh = 0; return; }
    size_t n = strlen(g_ne_text);
    if (n) g_ne_text[n - 1] = 0;
}

static void ne_cycle(int d) {
    g_ne_fresh = 0;
    size_t n = strlen(g_ne_text);
    if (!n) { ne_add(d > 0 ? 'A' : '!'); return; }
    const char *p = strchr(ne_chars, g_ne_text[n - 1]);
    int k = p ? (int)(p - ne_chars) : 0, m = (int)sizeof ne_chars - 1;
    g_ne_text[n - 1] = ne_chars[((k + d) % m + m) % m];
}

static void ne_finish(int ok) {
    g_ne_ok = ok;
    if (!ok) snprintf(g_ne_text, sizeof g_ne_text, "%s", g_ne_old);
    g_ne_open = 0;
}

static int ne_in_rect(UiRect r, float x, float y) {
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

static MENU_NOINLINE void ne_hit_tap(float mx, float my) {
    for (int k = 0; k < g_ne_layout.nkeys; k++) {
        if (ne_in_rect(g_ne_layout.keys[k], mx, my)) { ne_add(g_ne_layout.key_ch[k]); return; }
    }
    if (ne_in_rect(g_ne_layout.space_btn, mx, my)) { ne_add(' '); return; }
    if (ne_in_rect(g_ne_layout.del_btn, mx, my)) { ne_del(); return; }
    if (ne_in_rect(g_ne_layout.ok_btn, mx, my)) { ne_finish(1); return; }
    if (ne_in_rect(g_ne_layout.cancel_btn, mx, my)) { ne_finish(0); return; }
}

static MENU_NOINLINE void ne_event(const SDL_Event *e) {
    SDL_Window *tw = menu_window();
    float pd = SDL_GetWindowPixelDensity(tw);
    plat_qol_event(e);   /* background mute and cursor auto-hide while Name Entry is up, as in menu_event */
    switch (e->type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        g_quit_req = 1; ne_finish(0); return;
    case SDL_EVENT_TEXT_INPUT:
        for (const char *t = e->text.text; *t; t++) ne_add(*t);
        return;
    case SDL_EVENT_KEY_DOWN: {
        SDL_Keycode k = e->key.key;
        SDL_Keymod mod = e->key.mod;
        int alt = (mod & SDL_KMOD_ALT) != 0;
        int ctrl_gui = (mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
        if (k == SDLK_F11 || (alt && !ctrl_gui && (k == SDLK_RETURN || k == SDLK_KP_ENTER))) {
            if (!e->key.repeat) plat_fullscreen_toggle((int)e->key.scancode);
            else input_suppress_scancode_until_release((int)e->key.scancode);
            return;
        }
        switch (k) {
        case SDLK_RETURN: case SDLK_KP_ENTER: if (!e->key.repeat) ne_finish(1); break;
        case SDLK_ESCAPE: case SDLK_AC_BACK: if (!e->key.repeat) ne_finish(0); break;
        case SDLK_BACKSPACE: ne_del(); break;
        case SDLK_UP: ne_cycle(-1); break;
        case SDLK_DOWN: ne_cycle(1); break;
        default: break;
        }
        return;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        input_handle_event(e);   /* the active controller, whose buttons LEG_NAME names (as menu_event) */
        switch (input_menu_button(e->gbutton.which, e->gbutton.button)) {
        case SDL_GAMEPAD_BUTTON_DPAD_UP: ne_cycle(-1); break;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN: ne_cycle(1); break;
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: case SDL_GAMEPAD_BUTTON_SOUTH: ne_add('A'); break;
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT: case SDL_GAMEPAD_BUTTON_EAST: ne_del(); break;
        case SDL_GAMEPAD_BUTTON_START: ne_finish(1); break;
        case SDL_GAMEPAD_BUTTON_BACK: ne_finish(0); break;
        default: break;
        }
        return;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e->button.button == SDL_BUTTON_LEFT) {
            if (tw && e->button.windowID != SDL_GetWindowID(tw)) return;
            ne_hit_tap(e->button.x * pd, e->button.y * pd);
        }
        return;
    case SDL_EVENT_FINGER_DOWN:
        g_ui_touch_seen = 1;
        if (g_ne_layout.fb_w > 0 && g_ne_layout.fb_h > 0 &&
            (e->tfinger.windowID == 0 || !tw || e->tfinger.windowID == SDL_GetWindowID(tw))) {
            ne_hit_tap(e->tfinger.x * (float)g_ne_layout.fb_w,
                       e->tfinger.y * (float)g_ne_layout.fb_h);
        }
        return;
    default:
        input_handle_event(e);
        if (e->type == SDL_EVENT_WINDOW_MOVED || e->type == SDL_EVENT_WINDOW_RESIZED)
            plat_window_geom_event(e->window.windowID);
        if (e->type == SDL_EVENT_WINDOW_DISPLAY_CHANGED || e->type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED)
            plat_check_display_vsync();
        if (e->type == SDL_EVENT_WINDOW_FOCUS_LOST || e->type == SDL_EVENT_WINDOW_FOCUS_GAINED ||
            e->type == SDL_EVENT_WINDOW_MINIMIZED || e->type == SDL_EVENT_WINDOW_RESTORED)
            plat_rumble_focus_sync();
        return;
    }
}

static MENU_NOINLINE void ne_draw(int ww, int wh) {
    if (ww <= 0 || wh <= 0) return;
    SDL_Window *tw = menu_window();
    UiMetrics m;
    ui_get_window_metrics(tw, ww, wh, &m);
    ui_ne_layout_compute(&g_ne_layout, &m);
    float dp = m.scale;

    if (!ui_begin(ww, wh)) return;
    ui_rect((UiRect){ 0.0f, 0.0f, (float)ww, (float)wh }, UI_COL_BACKDROP);
    ui_round_rect(g_ne_layout.outer, 12.0f * dp, UI_COL_PANEL);
    ui_round_rect_outline(g_ne_layout.outer, 12.0f * dp, 1.2f * dp, UI_COL_BORDER_HI);

    ui_text_clipped_left(g_ne_layout.title, 0.0f, uid_maxf(16.0f * dp, 14.0f), UI_COL_GOLD, "Enter Name");

    ui_round_rect(g_ne_layout.field, 8.0f * dp, UI_COL_BEZEL);
    ui_round_rect_outline(g_ne_layout.field, 8.0f * dp, 1.2f * dp, UI_COL_GOLD);
    char box[80];
    snprintf(box, sizeof box, "%s%s", g_ne_text, (SDL_GetTicks() / 500) % 2 ? "_" : " ");
    ui_text_clipped_left(g_ne_layout.field, 12.0f * dp, uid_maxf(16.0f * dp, 14.0f),
                         g_ne_fresh ? UI_COL_INK_MUTED : UI_COL_INK, box);

    float kpx = uid_maxf(12.0f * dp, 12.0f);
    for (int k = 0; k < g_ne_layout.nkeys; k++) {
        char chs[2] = { g_ne_layout.key_ch[k], 0 };
        ui_round_rect(g_ne_layout.keys[k], 5.0f * dp, UI_COL_SURFACE);
        ui_round_rect_outline(g_ne_layout.keys[k], 5.0f * dp, 0.8f * dp, UI_COL_BORDER);
        ui_text_centered_y(g_ne_layout.keys[k], 0, 1.0f, kpx, UI_COL_INK, chs);
    }

    ui_round_rect(g_ne_layout.space_btn, 6.0f * dp, UI_COL_SURFACE_ALT);
    ui_text_centered_y(g_ne_layout.space_btn, 0, 2.0f, kpx, UI_COL_INK_MUTED, "Space");
    ui_round_rect(g_ne_layout.del_btn, 6.0f * dp, UI_COL_SURFACE_ALT);
    ui_text_centered_y(g_ne_layout.del_btn, 0, 2.0f, kpx, UI_COL_CRIMSON, "Delete");
    ui_round_rect(g_ne_layout.cancel_btn, 6.0f * dp, UI_COL_SURFACE);
    ui_round_rect_outline(g_ne_layout.cancel_btn, 6.0f * dp, 1.0f * dp, UI_COL_BORDER);
    ui_text_centered_y(g_ne_layout.cancel_btn, 0, 2.0f, kpx, UI_COL_INK_MUTED, "Cancel");
    ui_round_rect(g_ne_layout.ok_btn, 6.0f * dp, UI_COL_EMERALD_SOFT);
    ui_round_rect_outline(g_ne_layout.ok_btn, 6.0f * dp, 1.1f * dp, UI_COL_EMERALD);
    ui_text_centered_y(g_ne_layout.ok_btn, 0, 2.0f, kpx, UI_COL_EMERALD, "OK");

    if (g_ne_layout.hint.h > 0.0f) {
        char padleg[200];
        ui_text_clipped_left(g_ne_layout.hint, 0.0f, uid_maxf(11.0f * dp, 11.0f), UI_COL_INK_DIM,
                             menu_pad_legend(padleg, sizeof padleg, LEG_NAME));
    }
    ui_end();
}

static void ne_run(void) {
    plat_rumble_pause_set(RMB_PAUSE_NE, 1);
    menu_gl_init();
    SDL_Window *tw = menu_window();
    SDL_StartTextInput(tw);
    g_ne_open = 1;
    while (g_ne_open) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) ne_event(&e);
        if (!g_ne_open) break;
        if (!g_separate) {
            plat_layout_update();
            SDL_GL_MakeCurrent(win, ctx);
            plat_composite(&g_layout);
            ne_draw(g_layout.ww, g_layout.wh);
            SDL_GL_SwapWindow(win);
        } else {
            for (int s = SCREEN_BOTTOM; s >= SCREEN_TOP; s--) {
                if (!layout_separate_visible(&g_layout_cfg, s)) continue;
                Layout l;
                SDL_GL_MakeCurrent(plat_window_of(s), ctx);
                plat_window_layout(s, &l);
                plat_composite(&l);
                if (plat_window_of(s) == tw) ne_draw(l.ww, l.wh);
                SDL_GL_SwapWindow(plat_window_of(s));
            }
            SDL_GL_MakeCurrent(win, ctx);
        }
        pace_to(plat_ticks_ns(), 100);
    }
    SDL_StopTextInput(tw);
    input_require_fresh_press();   /* L3 held through Name Entry (it ignores L3): no pause menu after OK */
    plat_rumble_pause_set(RMB_PAUSE_NE, 0);
    pace_restart();
}

static void ne_service(void) {
    if (g_ne_state != 1) return;
    g_ne_state = 2;
    ne_run();
    SDL_LockMutex(g_ne_mu);
    g_ne_state = 3;
    SDL_BroadcastCondition(g_ne_cv);
    SDL_UnlockMutex(g_ne_mu);
}

int plat_text_entry(const char *initial, char *out, size_t n, unsigned max_len) {
    if (!win || !ctx || !n) return -1;
    if (!g_ne_mu) { g_ne_mu = SDL_CreateMutex(); g_ne_cv = SDL_CreateCondition(); }
    if (!g_ne_mu || !g_ne_cv) return -1;
    g_ne_max = max_len && max_len < sizeof g_ne_text - 1 ? max_len : sizeof g_ne_text - 1;
    snprintf(g_ne_old, sizeof g_ne_old, "%s", initial ? initial : "");
    snprintf(g_ne_text, sizeof g_ne_text, "%s", g_ne_old);
    g_ne_fresh = 1;
    fprintf(stderr, "name entry: open (\"%s\", up to %u letters)\n", g_ne_old, g_ne_max);
    if (SDL_GL_GetCurrentContext() == ctx) {
        ne_run();
    } else {
        SDL_LockMutex(g_ne_mu);
        g_ne_state = 1;
        albw_sched_block_begin();
        while (g_ne_state != 3) SDL_WaitCondition(g_ne_cv, g_ne_mu);
        g_ne_state = 0;
        SDL_UnlockMutex(g_ne_mu);
        albw_sched_block_end();
    }
    snprintf(out, n, "%s", g_ne_text);
    return g_ne_ok;
}
