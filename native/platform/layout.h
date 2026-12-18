/* Screen layout engine, shared by the SDL backend (platform.c) and the Qt frontend
 * (native/frontend/qt). Plain C, no GL/SDL/Qt, 32- and 64-bit clean.
 *
 * Windows: "separate" (the default) gives each screen its own window, "joined" draws both into one
 * window. The presets and the custom layout arrange the screens of the joined window; with
 * separate windows each window shows its one screen letterboxed (layout_compute_single), and of
 * the presets only top_only / bottom_only matter: they hide the other screen's window
 * (layout_separate_visible). swap, custom rectangles and custom visibility apply to joined only.
 *
 * It decides where the two 3DS screens are drawn inside the (joined) window:
 *   - presets (top above bottom, side by side, large + small, picture-in-picture, one screen),
 *   - a custom layout: one rectangle per screen, stored normalized to the window (0..1) so it
 *     follows window resizes, edited by dragging/resizing with the mouse (layout_edit_*),
 * and maps window coordinates back to 3DS screen coordinates (bottom-screen touch).
 *
 * All rectangles are in window PIXELS (framebuffer pixels, top-left origin, y down).
 *
 * Config file (text, locale independent), default path:
 *   $ALBW_LAYOUT_CFG, else $XDG_CONFIG_HOME/albw-port/layout.cfg, else ~/.config/albw-port/layout.cfg
 *   # comment
 *   preset default            default | side_by_side | large_top | pip | top_only | bottom_only | custom
 *   swap 0                    1 = exchange the two screens' places in the presets
 *   integer_scale 0           1 = presets scale by whole multiples of the native size
 *   linear_filter 1           1 = bilinear, 0 = nearest-neighbour when scaling the screens
 *   large_ratio 2.50000       large_top / pip: big screen size relative to the small one
 *   keep_aspect 1             custom: keep 5:3 / 4:3 when resizing (and letterbox inside the box)
 *   render_scale 1            internal resolution: 1..8 x the 3DS screens (ALBW_RENDER_SCALE overrides)
 *   menu_style bar            Esc menu: bar (across the top) or centered (a panel in the middle)
 *   snap 1                    custom editor: snap to window edges/centre, the other screen, integer sizes
 *   custom_front bottom       screen drawn last (on top) where custom rectangles overlap
 *   language system           system | en | fr | de | it | es | ar | pt | zh (read at start-up)
 *   widescreen 0              1 = 16:9 top screen: the game draws a wider view (F10)
 *   touch_controls on         Android on-screen controls: on | off | auto (hidden while a controller is
 *                             connected). ALBW_VPAD=0 hides them whatever this says. Esc > Screens
 *   second_screen auto        Android: the bottom screen on a second display (the AYN Thor's bottom panel):
 *                             auto (a built-in second screen only) | on (any presentation display) | off
 *   zoom 100                  how much of the world the top screen shows, percent: 100 (the game's own)
 *                             to 200 (twice as much each way); PageUp / PageDown
 *   brightness 100            picture brightness, percent: 50 .. 150 (Esc > Display)
 *   contrast 100              picture contrast, percent: 50 .. 150 (Esc > Display)
 *   vsync auto                auto | on | off (Esc > Display). auto: wait for every k-th refresh when the
 *                             display runs at about k x 60 Hz (60, 120, 180, 240; on Windows 120 / 180 /
 *                             240 Hz get one refresh plus the 60 Hz software pacer, as on, and after a late
 *                             swap the next frame starts at once: ALBW_PACE_LATE_NOW), else no vsync and the
 *                             60 Hz software pacer alone (144 / 165 Hz: no 2-3 refresh judder); on: vsync
 *                             (adaptive if the driver has it) at any refresh rate; off: never. --no-vsync
 *                             (PlatConfig.vsync = 0) overrides it for that run; older builds ignore the key
 *   frame_rate 60             60 | 120 (Esc > Display > Frame rate). 120: on a display at about 120 Hz with vsync,
 *                             every 60 Hz game frame is shown twice - first an in-between picture interpolated
 *                             from the previous frame (render/interp.h), then the frame itself (pacing.h, "locked
 *                             120 Hz"); the game still runs at 60. Anything else reads as 60. ALBW_FPS=60|120
 *                             overrides it for one run (SDL frontend only; not on Android)
 *   fullscreen 0              1 = start primary window fullscreen (Esc > Display > Fullscreen)
 *   shader_loading start      start | play (Esc > Advanced > Prewarm shaders): build the shaders recorded in
 *                             programs.cache before the game starts (a progress bar; no stutter later), or
 *                             a few per frame while playing (no wait, as before v0.2.30); from the next start.
 *                             ALBW_NO_STARTUP_PREWARM=1 forces play for a run; older builds ignore the key
 *   single_screen 0           1 = show one screen: the top one, and the bottom one in its place while
 *                             the SCREEN binding (Tab / right-stick click) has it toggled up
 *   ss_start 1                single_screen: Start opens the Items menu, Select the game's Pause menu
 *                             (0: only SCREEN, Tab / right-stick click, opens the bottom menu)
 *   ss_items 1                single_screen: the equipped items (X / Y / B) as round icons in the
 *                             bottom-right corner of the top screen, cut out of the bottom screen
 *   update_check 1            1 / on: the launcher (ALBW.exe, the AppImage) looks for a newer release on every
 *                             launch and the game says so (update_ui.h); 0 / off: never. Esc > Support >
 *                             Auto check for updates
 *   rumble high               off | low | medium | high (Esc > Controls). Dual-motor controller rumble
 *                             master intensity; ALBW_RUMBLE overrides it for that run
 *   rumble_sustain 60         0..100 percent intensity for sustained / ambient rumble loops (default 60)
 *   rumble_low_hp 0           1 / on: opt-in low-HP double-heartbeat rumble pulse (plays on the ambient
 *                             bus, scaled by rumble_sustain so rumble_sustain 0 silences it); 0 / off (default)
 *   background_pause 0        1 / on: pause the game while none of its windows has focus (Android: in the background)
 *   background_mute 0         1 / on: silence the sound while none of its windows has focus
 *   background_input 0        1 / on: controllers keep working while another program has focus
 *   color_vision off          off | protan | deutan | tritan: colour-vision correction of the screens
 *                             (Machado et al. 2009 simulation, daltonized; Esc > Display)
 *   volume 100                master volume, percent 0..100 (Esc > Controls > Audio)
 *   audio_device NAME         playback device by name, the rest of the line (missing = the system default)
 *   gamepad_led 0             1 / on: a controller's light bar flashes red on damage and breathes amber at
 *                             low health, resting on dim blue (RGB-LED controllers: DualSense, DualShock 4, ...);
 *                             0 / off (default)
 *   custom top 0.00000 0.00000 1.00000 0.50000 1      x y w h (normalized to the window) visible
 *   custom bottom 0.10000 0.50000 0.80000 0.50000 1
 * Unknown keys are ignored, missing keys keep their defaults. */
#pragma once
#ifdef __cplusplus
extern "C" {
#endif

enum { LAYOUT_TOUCH_OFF, LAYOUT_TOUCH_ON, LAYOUT_TOUCH_AUTO };   /* LayoutConfig.touch_controls */
enum { LAYOUT_S2_OFF, LAYOUT_S2_ON, LAYOUT_S2_AUTO };            /* LayoutConfig.second_screen */
enum { LAYOUT_VSYNC_OFF, LAYOUT_VSYNC_ON, LAYOUT_VSYNC_AUTO };   /* LayoutConfig.vsync */
enum { LAYOUT_RUMBLE_OFF = 0, LAYOUT_RUMBLE_LOW, LAYOUT_RUMBLE_MEDIUM, LAYOUT_RUMBLE_HIGH }; /* LayoutConfig.rumble */
#define LAYOUT_TOP_W (layout_top_w())   /* 400, or wider in widescreen */
int layout_top_w(void);
void layout_set_top_w(int w);
#define LAYOUT_WIDE_TOP_W 427   /* 16:9 at 240 rows */
#define LAYOUT_BOTTOM_W 320
#define LAYOUT_SCREEN_H 240
#define LAYOUT_SCREEN_TOP 0
#define LAYOUT_SCREEN_BOTTOM 1

typedef enum {
    LAYOUT_DEFAULT = 0,      /* top above bottom, bottom centred (the 3DS) */
    LAYOUT_SIDE_BY_SIDE,     /* top left, bottom right */
    LAYOUT_LARGE_TOP,        /* big top, small bottom at its lower right (swap: big bottom) */
    LAYOUT_PIP,              /* top fills the window, small bottom overlaid in the lower right corner */
    LAYOUT_TOP_ONLY,
    LAYOUT_BOTTOM_ONLY,
    LAYOUT_CUSTOM,           /* free rectangles (LayoutConfig.custom) */
    LAYOUT_PRESET_COUNT
} LayoutPreset;

typedef struct { float x, y, w, h; } LayoutRect;

#define LAYOUT_ZOOM_MIN 100
#define LAYOUT_ZOOM_MAX 200
#define LAYOUT_PIC_MIN 50    /* brightness / contrast, percent */
#define LAYOUT_PIC_MAX 150
#define LAYOUT_UI_SCALE_MIN 80
#define LAYOUT_UI_SCALE_MAX 150
enum { LAYOUT_FPS_OFF = 0, LAYOUT_FPS_OVERLAY = 1, LAYOUT_FPS_TITLE = 2 };
enum { LAYOUT_CVD_OFF = 0, LAYOUT_CVD_PROTAN, LAYOUT_CVD_DEUTAN, LAYOUT_CVD_TRITAN, LAYOUT_CVD_COUNT };

/* Remembered geometry of one window (window points): a separate window, or the single-screen window
 * (the top screen's entry; layout_window_geom_tracked). */
typedef struct { int x, y, w, h, has_pos, has_size; } LayoutWindowGeom;

typedef struct {
    int separate;            /* 1 = one window per screen (default), 0 = both screens in one window */
    int preset;              /* LayoutPreset */
    int swap;
    int integer_scale;
    int linear_filter;
    float large_ratio;       /* 1.5 .. 6 */
    int keep_aspect;
    int snap;
    int render_scale;        /* 1..8 internal resolution multiple */
    int menu_centered;       /* Esc menu style: 0 bar across the top, 1 centered panel */
    int custom_front;        /* LAYOUT_SCREEN_TOP / _BOTTOM */
    LayoutRect custom[2];    /* normalized to the window */
    int custom_visible[2];
    LayoutWindowGeom window[2];  /* separate windows, per screen; single_screen: [top] (layout_window_geom_tracked) */
    int single_screen;       /* 1 = one screen at a time (overrides preset / swap / custom) */
    int widescreen;          /* 1 = 16:9 top screen (wider view, not stretched) */
    int language;            /* game language: 0 = the computer's, 1 English, 2 French, 3 German, 4 Italian, 5 Spanish, 6 Arabic, 7 Portuguese, 8 Chinese (read at start-up) */
    int show_bottom;         /* single_screen: the bottom screen is up (runtime only, not saved) */
    int brightness, contrast; /* picture, percent: LAYOUT_PIC_MIN .. LAYOUT_PIC_MAX, 100 = unchanged */
    int zoom;                /* top screen view, percent: LAYOUT_ZOOM_MIN (the game's own) .. LAYOUT_ZOOM_MAX */
    int ss_items;            /* single_screen: the equipped items (X / Y / B) in a corner of the top screen */
    int touch_controls;      /* Android on-screen controls: LAYOUT_TOUCH_OFF / _ON / _AUTO */
    int second_screen;       /* Android: bottom screen on a second display, LAYOUT_S2_OFF / _ON / _AUTO */
    int vsync;               /* LAYOUT_VSYNC_AUTO (default) / _ON / _OFF (platform.c plat_apply_vsync) */
    int frame_rate;          /* 60 (default) or 120: in-between pictures on a 120 Hz display (platform.c, pacing.h) */
    int fullscreen;          /* 1 = start primary window in fullscreen mode; Esc > Display > Fullscreen */
    int shader_startup;      /* 1 (default): shaders built at start-up; 0: while playing (render.c startup_prewarm) */
    int update_check;        /* 1 (default): launcher update check + notice (update_ui.h); 0: off */
    int rumble;              /* LAYOUT_RUMBLE_OFF / _LOW / _MEDIUM / _HIGH (default _HIGH) */
    int rumble_sustain;      /* 0..100 percent for SUSTAIN/AMBIENT buses (default 60) */
    int rumble_low_hp;       /* 1 = opt-in low-HP double-heartbeat pulse, 0 = off (default) */
    int ui_scale;            /* 80..150 UI overlay scale percentage (default 100) */
    int fps_mode;            /* LAYOUT_FPS_OFF (default) / _OVERLAY / _TITLE */
    int bg_pause;            /* 1 = pause while unfocused / in the background (default 0) */
    int bg_mute;             /* 1 = mute while unfocused / in the background (default 0) */
    int bg_input;            /* 1 = controller input while another program has focus (default 0) */
    int cvd;                 /* colour-vision correction: LAYOUT_CVD_OFF (default) / _PROTAN / _DEUTAN / _TRITAN */
    int volume;              /* master volume percent 0..100 (default 100) */
    char audio_device[128];  /* playback device name, "" = the system default */
    /* two shorts in one int: the Esc menu keeps copies of this struct on plat_end_frame's stack, where save
     * states are taken. A struct that grows changes that frame, and every older state is refused */
    short gamepad_led;       /* 1 = health colours on a controller light bar (default 0) */
    short ss_start;          /* single_screen: 1 (default) Start opens Items and Select the game's Pause; 0: Start is the game's */
} LayoutConfig;

/* A computed layout for one window size. */
typedef struct {
    int ww, wh;              /* window size in pixels */
    LayoutRect r[2];         /* pixel-aligned screen rectangles */
    int visible[2];
    int order[2];            /* draw order: order[0] first, order[1] last (on top) */
} Layout;

void layout_defaults(LayoutConfig *c);
void layout_compute(const LayoutConfig *c, int ww, int wh, Layout *out);
/* Apply only to the automatic file picker, after single-screen layout. */
void layout_file_select(Layout *l);

/* Separate windows: the layout of the window that shows only `screen` (letterboxed, centred,
 * integer_scale respected), so layout_to_screen / layout_rect_ndc work on it as on the joined one. */
void layout_compute_single(const LayoutConfig *c, int screen, int ww, int wh, Layout *out);
/* Separate windows: is the window of `screen` shown? (top_only / bottom_only hide the other one) */
int layout_separate_visible(const LayoutConfig *c, int screen);
/* Does the window that shows `screen` keep its size / position in window[screen] (layout.cfg
 * window_size / window_pos), given the current mode (separate: 1 = one window per screen)? Separate:
 * both windows. Single-screen mode: its one window, as the top screen's (it shows the top screen, the
 * bottom one only over it), so it opens at the size and place it had. Joined two-screen window: no. */
int layout_window_geom_tracked(const LayoutConfig *c, int separate, int screen);
/* "separate" / "joined" (ALBW_WINDOWS, layout.cfg "windows"): 1 / 0, -1 if neither */
int layout_windows_from_key(const char *key);

/* Natural canvas of a preset in 3DS pixels (e.g. default 400x480), for "window scale Nx". */
void layout_canvas_size(const LayoutConfig *c, int *w, int *h);

const char *layout_preset_name(int preset);   /* human-readable, e.g. "Side by side" */
const char *layout_preset_key(int preset);    /* config-file key, e.g. "side_by_side" */
const char *layout_cvd_key(int cvd);          /* layout.cfg color_vision: "off" / "protan" / "deutan" / "tritan" */
int layout_preset_from_key(const char *key);  /* -1 if unknown */
/* LayoutConfig.language (0 System .. 8 Chinese) that works with the ROM: the American one (usa 1) has no German,
 * Italian or Arabic; Portuguese and Chinese are the player's files, for either. The Esc menu's next choice from `lang` in direction dir (+1 / -1), skipping the rest. */
int layout_language_available(int lang, int usa);
int layout_language_next(int lang, int dir, int usa);
void layout_native_size(int screen, int *w, int *h);

/* Topmost visible screen under window pixel (x, y), or -1. */
int layout_hit(const Layout *l, float x, float y);
/* Window pixel -> native screen pixel of `screen` (0..399 / 0..319, 0..239), clamped to the screen.
 * Returns 1 if the point is inside the drawn screen. */
int layout_to_screen(const Layout *l, int screen, float x, float y, int *sx, int *sy);
/* Pixel rect -> OpenGL NDC rect (x, y, w, h; bottom-left origin) for a full-window viewport. */
void layout_rect_ndc(const Layout *l, int screen, float ndc[4]);

/* Turn the current layout into the custom one (preset = custom, rects copied). */
void layout_make_custom(LayoutConfig *c, const Layout *l);

/* ---- custom layout editing (mouse drag / resize), shared by both frontends ---- */
enum { LAYOUT_EDIT_NONE = 0, LAYOUT_EDIT_MOVE, LAYOUT_EDIT_RESIZE };
typedef struct {
    int mode;                /* LAYOUT_EDIT_* (NONE = no drag in progress) */
    int screen;
    int corner;              /* resize: 0 top-left, 1 top-right, 2 bottom-left, 3 bottom-right (the dragged one) */
    float mx0, my0;          /* pointer at drag start */
    LayoutRect r0;           /* rectangle at drag start (pixels) */
    float guide_x, guide_y;  /* snap guide lines (pixels) of the last update, < 0 = none */
} LayoutEdit;

/* What a press at (x, y) would do: LAYOUT_EDIT_MOVE / _RESIZE / _NONE; screen and corner out.
 * handle = corner handle size in pixels. */
int layout_edit_hit(const Layout *l, float x, float y, float handle, int *screen, int *corner);
/* Start a drag. force_resize: resize from the nearest corner even if not on a handle (right mouse).
 * Switches the config to the custom preset if needed. Returns 1 if a drag started. */
int layout_edit_begin(LayoutEdit *e, LayoutConfig *c, const Layout *l, float x, float y, float handle,
                      int force_resize);
/* Pointer moved to (x, y). free_aspect: invert keep_aspect for this update (e.g. Shift held);
 * no_snap: disable snapping for this update (e.g. Alt held). Updates c->custom. */
void layout_edit_update(LayoutEdit *e, LayoutConfig *c, const Layout *l, float x, float y, int free_aspect,
                        int no_snap);
void layout_edit_end(LayoutEdit *e);
/* Scale one custom screen around its centre (mouse wheel), factor e.g. 1.1 or 1/1.1. */
void layout_edit_scale(LayoutConfig *c, const Layout *l, int screen, float factor);
/* Set a custom screen's size to n x native (n = 0: as large as fits), keeping its centre. */
void layout_edit_set_size(LayoutConfig *c, const Layout *l, int screen, float n);

/* ---- config file ---- */
const char *layout_default_path(void);
int layout_load(LayoutConfig *c, const char *path);       /* path NULL = default; 0 ok, -1 not found (defaults kept) */
int layout_save(const LayoutConfig *c, const char *path); /* creates the directory; 0 ok */

/* Locale-independent number formatting/parsing for the config files (Qt sets LC_NUMERIC). */
void layout_fmt_float(char *buf, int n, float v);
float layout_parse_float(const char *s, const char **end);

#ifdef __cplusplus
}
#endif
