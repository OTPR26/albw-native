/* SDL3 + OpenGL 3.3 platform layer. */
#include "platform.h"
#include "pacing.h"   /* the 60 Hz master clock and the pacer's arithmetic (pacing_test.c) */
#include "perf.h"     /* perf metrics scopes and hooks (perf.c, #included after qol_plat.c) */
/* native/sdk/os.c (app-core scheduler) in the game build; weak no-ops here so the platform layer
 * also links on its own (asset viewer, Qt frontend, tests) */
__attribute__((weak)) void albw_sched_block_begin(void) {}
__attribute__((weak)) void albw_sched_block_end(void) {}
/* the same for the renderer (native/render/render.c: internal resolution) and the profiler
 * (native/runtime/prof.c), which builds without them (asset viewer, render tests) lack */
#include "../render/render.h"
#include "../render/interp.h"   /* render_cfg_gen bumps (interp_note_cfg_event): resize, zoom, pause, display; debug present */
#include "../render/prog_cache.h"
/* render/interp.c's render_cfg_gen bumps: no-ops in builds without the renderer (asset viewer) */
__attribute__((weak)) void interp_note_cfg_event(InterpCfgEvent ev) { (void)ev; }
__attribute__((weak)) int interp_note_present_geom(const int *sig, int n) { (void)sig; (void)n; return 0; }
__attribute__((weak)) unsigned interp_present_take(void) { return 0; }   /* no renderer: the canonical top target */
/* frame_rate 120 (render/interp.h interp_subframes_enable): no renderer, no in-between pictures */
__attribute__((weak)) int interp_subframes_enable(int on) { (void)on; return 0; }
__attribute__((weak)) void interp_subframe_alpha(float a) { (void)a; }
__attribute__((weak)) void interp_perf_note_present(uint64_t d, uint32_t q, uint32_t m, uint64_t g) { (void)d; (void)q; (void)m; (void)g; }
__attribute__((weak)) void interp_camtrace_present(int s, uint64_t c, uint64_t r) { (void)s; (void)c; (void)r; }
/* sdk/gfx.c (ALBW_RENDER_EARLY): no game, no frame interpolation producer */
__attribute__((weak)) int albw_gfx_render_early_enabled(void) { return 0; }
__attribute__((weak)) int render_ready(void) { return 0; }
__attribute__((weak)) int render_get_scale(void) { return 1; }
__attribute__((weak)) void render_set_scale(int scale) { (void)scale; }
__attribute__((weak)) void render_set_widescreen(int rows) { (void)rows; }
__attribute__((weak)) void prof_frame(void) {}
/* sdk/fs.c: 1 = the American ROM (menu.c's language choice); no game, the European one */
__attribute__((weak)) int albw_rom_usa(void) { return 0; }
#include <SDL3/SDL.h>
#include <stdio.h>
#include <time.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/stat.h>
#include <signal.h>
#ifndef ALBW_WINDOWS
#include "video_driver.h"   /* plat_init's second SDL_Init: SDL's own environment copy (GitHub #81) */
#endif

/* Screen layout engine (presets, custom layout, touch mapping), shared with the Qt frontend.
 * Compiled into this translation unit so the build scripts that compile platform.c alone
 * (tools/link.sh, native/assets/build.sh, native/render/test/build.sh) need no change.
 * A build that compiles layout.c separately defines PLAT_LAYOUT_SEPARATE. */
#ifndef PLAT_LAYOUT_SEPARATE
#include "layout.c"
#else
#include "layout.h"
#endif
#include "drmlease.h"   /* the bottom screen on a leased panel (Armada Game Mode on the AYN Thor) */

/* Keyboard + game controller input (input.h), compiled in the same way as layout.c; a build
 * that compiles input.c separately defines PLAT_INPUT_SEPARATE. */
#ifndef PLAT_INPUT_SEPARATE
#include "input.c"
#else
#include "input.h"
#endif

/* Quality-of-life helpers without SDL / GL (qol.h: input record / replay, colour vision, search,
 * hold-to-toggle, controller light, bug-report helpers, durable writes), compiled in the same way;
 * the SDL side of those features is qol_plat.c, #included after menu.c. */
#ifndef PLAT_QOL_SEPARATE
#include "qol.c"
#else
#include "qol.h"
#endif
_Static_assert(KEY_A == 1u << 0 && KEY_L == 1u << 9 && KEY_ZL == 1u << 14 && KEY_CPAD_DOWN == 1u << 31,
               "qol.c names the 3DS button bits of platform.h");

/* Dual-motor controller rumble mixer & host observers (rumble.c / rumble_hooks.c), compiled in
 * the same way as layout.c and input.c. */
#ifndef PLAT_RUMBLE_SEPARATE
#include "rumble.c"
#include "rumble_hooks.c"
#else
#include "rumble.h"
#include "rumble_hooks.h"
#endif

/* hidden (gl.h GL_HIDDEN): never exported from the executable, where they would interpose libGL (#82) */
#define GL_DEFINE(ret, name, args) GL_HIDDEN ret (GLPCS *name) args;
GL_FUNCS(GL_DEFINE)
#undef GL_DEFINE

/* Optional GL extension / core-beyond-gl.h procs resolved lazily once per context */
static void *(*g_gl_get_proc)(const char *);
static int g_gl_ext_inited;
static int g_gl_parallel_compile;
static int g_gl_program_binary;

static void (GLPCS *p_glDetachShader)(GLuint, GLuint);
static void (GLPCS *p_glDeleteProgram)(GLuint);
static void (GLPCS *p_glBlendEquationSeparate)(GLenum, GLenum);
static void (GLPCS *p_glProgramParameteri)(GLuint, GLenum, GLint);
static void (GLPCS *p_glGetProgramBinary)(GLuint, GLsizei, GLsizei *, GLenum *, void *);
static void (GLPCS *p_glProgramBinary)(GLuint, GLenum, const void *, GLsizei);
static void (GLPCS *p_glMaxShaderCompilerThreads)(GLuint);

int gl_load(void *(*get_proc)(const char *)) {
    int missing = 0;
    g_gl_get_proc = get_proc;
    g_gl_ext_inited = 0;
    g_gl_parallel_compile = 0;
    g_gl_program_binary = 0;
    p_glDetachShader = NULL;
    p_glDeleteProgram = NULL;
    p_glBlendEquationSeparate = NULL;
    p_glProgramParameteri = NULL;
    p_glGetProgramBinary = NULL;
    p_glProgramBinary = NULL;
    p_glMaxShaderCompilerThreads = NULL;
#define GL_LOAD(ret, name, args) \
    name = (ret(GLPCS *) args)get_proc(#name); \
    if (!name) { fprintf(stderr, "GL: missing %s\n", #name); missing++; }
    GL_FUNCS(GL_LOAD)
#undef GL_LOAD
    return missing;
}

static void *gl_resolve_opt(const char *name) {
    if (g_gl_get_proc) return g_gl_get_proc(name);
    return (void *)(uintptr_t)SDL_GL_GetProcAddress(name);
}


static void gl_ext_init(void) {
    if (g_gl_ext_inited) return;
    g_gl_ext_inited = 1;
    p_glDetachShader = (void (GLPCS *)(GLuint, GLuint))gl_resolve_opt("glDetachShader");
    p_glDeleteProgram = (void (GLPCS *)(GLuint))gl_resolve_opt("glDeleteProgram");
    p_glBlendEquationSeparate = (void (GLPCS *)(GLenum, GLenum))gl_resolve_opt("glBlendEquationSeparate");
    p_glProgramParameteri = (void (GLPCS *)(GLuint, GLenum, GLint))gl_resolve_opt("glProgramParameteri");
    p_glGetProgramBinary = (void (GLPCS *)(GLuint, GLsizei, GLsizei *, GLenum *, void *))gl_resolve_opt("glGetProgramBinary");
    p_glProgramBinary = (void (GLPCS *)(GLuint, GLenum, const void *, GLsizei))gl_resolve_opt("glProgramBinary");

    int has_khr = SDL_GL_ExtensionSupported("GL_KHR_parallel_shader_compile") ? 1 : 0;
    int has_arb = (!has_khr && SDL_GL_ExtensionSupported("GL_ARB_parallel_shader_compile")) ? 1 : 0;
    if (has_khr || has_arb) {
        g_gl_parallel_compile = 1;
        p_glMaxShaderCompilerThreads = (void (GLPCS *)(GLuint))gl_resolve_opt(
            has_khr ? "glMaxShaderCompilerThreadsKHR" : "glMaxShaderCompilerThreadsARB");
        if (!p_glMaxShaderCompilerThreads) {
            p_glMaxShaderCompilerThreads = (void (GLPCS *)(GLuint))gl_resolve_opt(
                has_khr ? "glMaxShaderCompilerThreadsARB" : "glMaxShaderCompilerThreadsKHR");
        }
        if (p_glMaxShaderCompilerThreads)
            p_glMaxShaderCompilerThreads(0xFFFFFFFFu);
    }

    if (p_glGetProgramBinary && p_glProgramBinary && p_glProgramParameteri && glGetIntegerv) {
        GLint major = 0, minor = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        glGetIntegerv(GL_MINOR_VERSION, &minor);
        if (g_gl_es || major * 10 + minor >= 41 || SDL_GL_ExtensionSupported("GL_ARB_get_program_binary")) {
            (void)gl_err_drain();
            GLint nfmt = 0;
            glGetIntegerv(ALBW_GL_NUM_PROGRAM_BINARY_FORMATS, &nfmt);
            GLenum err = gl_err_drain();
            if (err == 0 && nfmt > 0) g_gl_program_binary = 1;
        }
    }
}

/* KHR_debug (core in 4.3, extension on most 3.3 drivers): optional, never required */
typedef void (GLPCS *GLDebugProc)(GLenum, GLenum, GLuint, GLenum, GLsizei, const GLchar *, const void *);
static void GLPCS debug_cb(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei len, const GLchar *msg,
                     const void *user) {
    if (severity == 0x826B) return;  /* GL_DEBUG_SEVERITY_NOTIFICATION */
    fprintf(stderr, "GL debug [type %#x sev %#x]: %s\n", type, severity, msg);
}

void gl_enable_debug(void *(*get_proc)(const char *)) {
    void (GLPCS *cb)(GLDebugProc, const void *) = (void (GLPCS *)(GLDebugProc, const void *))get_proc("glDebugMessageCallback");
    if (!cb) {
        fprintf(stderr, "GL: KHR_debug not available, ALBW_GL_DEBUG ignored\n");
        return;
    }
    glEnable(0x92E0);  /* GL_DEBUG_OUTPUT */
    glEnable(0x8242);  /* GL_DEBUG_OUTPUT_SYNCHRONOUS */
    cb(debug_cb, NULL);
    fprintf(stderr, "GL: debug output enabled\n");
}

int g_gl_es;
/* gl.h gl_err_take / gl_err_drain: the frame-interpolation capture window and its sticky error flag */
int g_gl_err_window;
unsigned g_gl_err_seen;

/* "#version 330 core" -> ES 3.20 with default precisions (ES has none for these in a fragment shader).
 * Bump ALBW_ES_REWRITE_VER in platform.h if this rewrite changes so programs.bin invalidates. */
static const char *es_source(const char *src, char **owned) {
    static const char V[] = "#version 330 core\n";
    static const char ES[] = "#version 320 es\n"
        "precision highp float;\nprecision highp int;\nprecision highp sampler2D;\nprecision highp samplerCube;\n"
        "precision highp usampler2D;\nprecision highp isampler2D;\nprecision highp sampler2DArray;\n"
        "precision highp sampler3D;\nprecision highp sampler2DShadow;\n";
    *owned = NULL;
    if (!g_gl_es || strncmp(src, V, sizeof V - 1)) return src;
    size_t n = strlen(src) - (sizeof V - 1);
    char *o = malloc(sizeof ES + n);
    if (!o) return src;
    memcpy(o, ES, sizeof ES - 1);
    memcpy(o + sizeof ES - 1, src + sizeof V - 1, n + 1);
    return *owned = o;
}

/* perf metrics: compile, link and binary-load time is the "shader" cause wherever it runs (a driver may
 * spend the whole compile in glCompileShader / glLinkProgram, or in the status query that waits for it) */
GLuint gl_shader_start(GLenum type, const char *src) {
    albw_perf_scope_begin(PS_SHADER);
    GLuint s = glCreateShader(type);
    if (!s) { albw_perf_scope_end(PS_SHADER); return 0; }
    char *owned = NULL;
    const char *gl_src = es_source(src, &owned);
    glShaderSource(s, 1, &gl_src, NULL);
    glCompileShader(s);
    free(owned);
    albw_perf_scope_end(PS_SHADER);
    return s;
}

static int gl_shader_finish_body(GLuint shader, const char *src, int abort_on_fail);
int gl_shader_finish(GLuint shader, const char *src, int abort_on_fail) {
    albw_perf_scope_begin(PS_SHADER);
    int ok = gl_shader_finish_body(shader, src, abort_on_fail);
    albw_perf_scope_end(PS_SHADER);
    return ok;
}
static int gl_shader_finish_body(GLuint shader, const char *src, int abort_on_fail) {
    GLint ok = 0;
    if (shader) glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        log[0] = '\0';
        if (shader) glGetShaderInfoLog(shader, sizeof log, NULL, log);
        fprintf(stderr, "shader compile failed:\n%s\n", log);
        if (g_gl_es && src) {
            char *owned = NULL;
            const char *es_src = es_source(src, &owned);
            fprintf(stderr, "source:\n%s\n", es_src);
            free(owned);
        }
        if (abort_on_fail) abort();
    }
    return ok != 0;
}

GLuint gl_program_start(GLuint vs_obj, GLuint fs_obj, int binary_retrievable) {
    gl_ext_init();
    albw_perf_scope_begin(PS_SHADER);
    GLuint p = glCreateProgram();
    if (!p) { albw_perf_scope_end(PS_SHADER); return 0; }
    if (binary_retrievable && g_gl_program_binary && p_glProgramParameteri)
        p_glProgramParameteri(p, ALBW_GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
    if (vs_obj) glAttachShader(p, vs_obj);
    if (fs_obj) glAttachShader(p, fs_obj);
    glLinkProgram(p);
    albw_perf_scope_end(PS_SHADER);
    return p;
}

static int gl_program_finish_body(GLuint prog, GLuint vs_obj, GLuint fs_obj, int abort_on_fail);
int gl_program_finish(GLuint prog, GLuint vs_obj, GLuint fs_obj, int abort_on_fail) {
    albw_perf_scope_begin(PS_SHADER);
    int ok = gl_program_finish_body(prog, vs_obj, fs_obj, abort_on_fail);
    albw_perf_scope_end(PS_SHADER);
    return ok;
}
static int gl_program_finish_body(GLuint prog, GLuint vs_obj, GLuint fs_obj, int abort_on_fail) {
    gl_ext_init();
    GLint ok = 0;
    if (prog) glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        log[0] = '\0';
        if (prog) glGetProgramInfoLog(prog, sizeof log, NULL, log);
        fprintf(stderr, "program link failed:\n%s\n", log);
        if (abort_on_fail) abort();
    }
    if (prog && vs_obj && p_glDetachShader) p_glDetachShader(prog, vs_obj);
    if (fs_obj) {
        if (prog && p_glDetachShader) p_glDetachShader(prog, fs_obj);
        glDeleteShader(fs_obj);
    }
    if (!ok && prog && p_glDeleteProgram) p_glDeleteProgram(prog);
    return ok != 0;
}

void gl_delete_program(GLuint prog) {
    if (!prog) return;
    gl_ext_init();
    if (p_glDeleteProgram) p_glDeleteProgram(prog);
}

int gl_has_parallel_compile(void) {
    gl_ext_init();
    return g_gl_parallel_compile;
}

int gl_program_poll_ready(GLuint prog) {
    if (!prog) return 1;
    gl_ext_init();
    if (!g_gl_parallel_compile) return 1;
    GLint done = GL_TRUE;
    glGetProgramiv(prog, ALBW_GL_COMPLETION_STATUS_KHR, &done);
    return done != 0;
}

int gl_program_binary_supported(void) {
    gl_ext_init();
    return g_gl_program_binary;
}

/* ALBW_PROGBIN_BLOCK_BEGIN: gl_get_program_binary up to ALBW_PROGBIN_BLOCK_END builds on its own against gl.h
   (needs g_gl_program_binary, gl_ext_init, p_glGetProgramBinary and ALBW_GL_PROGRAM_BINARY_LENGTH): tools/run_host_tests.sh
   and native/render/test/build.sh extract it for interp_sandbox_test, which runs this production error bracket */
int gl_get_program_binary(GLuint prog, GLsizei buf_size, GLsizei *len, GLenum *fmt, void *bin) {
    if (len) *len = 0;
    if (fmt) *fmt = 0;
    gl_ext_init();
    if (!g_gl_program_binary || !prog || !len || !fmt) return 0;
    GLint bin_len = 0;
    glGetProgramiv(prog, ALBW_GL_PROGRAM_BINARY_LENGTH, &bin_len);
    if (bin_len <= 0) return 0;
    if (!bin || bin_len > buf_size) {
        *len = (GLsizei)bin_len;
        return 0;
    }
    (void)gl_err_drain();
    GLsizei got = 0;
    GLenum f = 0;
    p_glGetProgramBinary(prog, buf_size, &got, &f, bin);
    GLenum err = gl_err_drain();
    if (err != 0 || got <= 0 || got > buf_size) return 0;
    *len = got;
    *fmt = f;
    return 1;
}
/* ALBW_PROGBIN_BLOCK_END */

int gl_load_program_binary(GLuint prog, GLenum fmt, const void *bin, GLsizei len) {
    gl_ext_init();
    if (!g_gl_program_binary || !prog || !bin || len <= 0) return 0;
    albw_perf_scope_begin(PS_SHADER);   /* perf: a binary-cache load is shader time too */
    (void)gl_err_drain();
    p_glProgramBinary(prog, fmt, bin, len);
    GLenum err = gl_err_drain();
    GLint ok = 0;
    if (err == 0) glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    albw_perf_scope_end(PS_SHADER);
    return ok != 0;
}

GLuint gl_program(const char *vs, const char *fs) {
    GLuint v = gl_shader_start(GL_VERTEX_SHADER, vs);
    GLuint f = gl_shader_start(GL_FRAGMENT_SHADER, fs);
    gl_shader_finish(v, vs, 1);
    gl_shader_finish(f, fs, 1);
    GLuint p = gl_program_start(v, f, 0);
    gl_program_finish(p, v, f, 1);
    glDeleteShader(v);
    return p;
}

/* ------------------------------------------------------------------ state */
/* Windows: "separate" (default) = one window per screen, "joined" = both screens in one window
 * (see the window mode section below). `win` always exists and owns the GL context: it is the
 * joined window, or the top screen's window; `win_bottom` exists only while separate. Both
 * windows share the one context (SDL_GL_MakeCurrent per window before drawing into it). */
static SDL_Window *win;
static SDL_Window *win_bottom;
static int g_separate;               /* current mode; layout.cfg "windows" is the saved choice */
static int g_gamescope;   /* Steam Deck Game Mode / gamescope session (plat_init) */
static int g_joined_w, g_joined_h;   /* joined window size (points), restored when joining again */
static int g_last_two_preset = LAYOUT_DEFAULT;  /* separate F2: "both windows" returns to it */
static uint64_t g_geom_dirty_ns;     /* a separate window moved/resized: save once it settles */
static SDL_GLContext ctx;
static PlatConfig cfg;
static PlatInput in;
static uint64_t next_frame_ns;   /* ALBW_PACING_LEGACY=1: the old pacer's last grid point (pace_to) */
static void pace_restart(void);   /* the pacing section below */
static void pace_mark_work_end(void);
static void plat_frame_rate_init(void);    /* frame_rate 120: the pacing section below */
static int plat_frame_rate(void);
static void plat_apply_vsync(void);
static void plat_sub_final_report(void);
/* screen layout state (see the layout section below) */
static LayoutConfig g_layout_cfg;
static int g_menu_overlay; /* transient, never persisted to layout.cfg */

static void overlay_layout(int ww, int wh, Layout *l)
{
    LayoutConfig c = g_layout_cfg;
    c.single_screen = c.show_bottom = 1;
    layout_compute(&c, ww, wh, l);
}
static Layout g_layout;
static LayoutEdit g_layout_edit;
static int g_layout_editing;
static char g_layout_base_title[256];
static SDL_Cursor *g_layout_cursor[4];   /* default, move, nwse, nesw */
static void plat_layout_title(void);
static int plat_windows_init(void);
static void plat_set_windows(int separate, int save);
static void plat_layout_changed(void);
static void plat_layout_cursor(int which);
static int g_menu_open, g_menu_sel, g_menu_cur, g_quit_req;   /* Esc menu bar (menu.c): open, item, menu */
static char g_menu_note[160];
/* quality-of-life features (qol_plat.c, #included after menu.c); noinline, so plat_end_frame's
 * stack frame stays as it is (save states record it) */
static void plat_qol_init(void);
static void plat_qol_event(const SDL_Event *e);
static int plat_qol_replaying(void);
static void plat_qol_input(PlatInput *pi);
static void plat_qol_rec_menu(int used);
static void plat_qol_menu_opened(void);
static void plat_qol_frame(void);
static void plat_qol_shutdown(void);
static void plat_qol_bg_sync(void);
static void plat_qol_report(void);
static void plat_qol_prewarm_done(void);
static void plat_qol_ss_loaded(void);
static void plat_qol_gl_reset(void);
static void plat_qol_cursor_show(void);
/* perf metrics (perf.c, #included after qol_plat.c) */
static void perf_init(void);
static void perf_present_snap(void);
static void perf_present_begin(void);
static void perf_present_end(uint64_t t);
static void perf_pace_begin(void);
static void perf_pace_end(void);
static void perf_core_wait_begin(void);
static void perf_frame_start(void);
static void perf_ss_loaded(void);
static void perf_shutdown(void);
/* native/audio/output.c (audio.h); qol_plat.c has silent weak defaults for builds without it */
void aud_out_set_volume(float gain);
void aud_out_set_mute(int on);
int aud_out_list_devices(char (*names)[128], int max);
int aud_out_set_device(const char *name);

/* Rumble lifecycle helpers (noinline: keep plat_end_frame's stack frame unchanged). */
static unsigned g_rumble_pause_mask;
enum { RMB_PAUSE_MENU = 1u, RMB_PAUSE_NE = 2u, RMB_PAUSE_FOCUS = 4u };
static uint64_t g_rumble_last_ns;
static __attribute__((noinline)) void plat_rumble_pause_set(unsigned bit, int on) {
    unsigned was = g_rumble_pause_mask;
    if (on) g_rumble_pause_mask |= bit;
    else g_rumble_pause_mask &= ~bit;
    if (was && !g_rumble_pause_mask) g_rumble_last_ns = 0;
    rumble_set_paused(g_rumble_pause_mask != 0);
}
static __attribute__((noinline)) void plat_rumble_focus_sync(void) {
    SDL_WindowFlags wf = win ? SDL_GetWindowFlags(win) : 0;
    SDL_WindowFlags bf = win_bottom ? SDL_GetWindowFlags(win_bottom) : 0;
    int focused = ((wf & SDL_WINDOW_INPUT_FOCUS) && !(wf & SDL_WINDOW_MINIMIZED)) ||
                  ((bf & SDL_WINDOW_INPUT_FOCUS) && !(bf & SDL_WINDOW_MINIMIZED));
    plat_rumble_pause_set(RMB_PAUSE_FOCUS, !focused);
}
static __attribute__((noinline)) void plat_rumble_frame(void) {
    uint64_t now = plat_ticks_ns();
    float dt_ms = (g_rumble_last_ns && now > g_rumble_last_ns) ? (float)(now - g_rumble_last_ns) * 1e-6f : 16.6667f;
    g_rumble_last_ns = now;
    if (!rumble_is_active_target()) {
        rumble_hooks_reset();
        rumble_tick(dt_ms);
        return;
    }
    rumble_hooks_tick(dt_ms);
    rumble_tick(dt_ms);
}
static void plat_ss_reset_ui(void);
void plat_ss_loaded(void) {
    g_rumble_last_ns = 0;
    rumble_hard_stop(true);
    rumble_hooks_reset();
    plat_qol_ss_loaded();   /* controller light & slot picture: loaded health is no damage, no frame presented yet */
    plat_ss_reset_ui();
    perf_ss_loaded();   /* the frame is excluded (V), the loading process's open scopes dropped */
    pace_restart();   /* the loaded state's frame measures no frame time and no work */
}
/* Debug menu switches (menu.c): read by sdk/eft.c and render/render.c through weak references, so
 * builds without the platform layer see them as off. Speed: percent of 60 Hz, 0 = unlimited. */
int g_dbg_eft_off, g_dbg_fog_off;
static int g_dbg_show_fps, g_dbg_speed = 100;
/* save states (native/runtime/savestate.c; weak: the asset viewer has none): F6 save, F7 load,
 * F8 next slot, File menu */
__attribute__((weak)) void albw_ss_request(int op, int slot);
__attribute__((weak)) void albw_ss_frame_point(void);
__attribute__((weak)) int albw_ss_slot_info(int slot, char *buf, size_t n);
__attribute__((weak)) int albw_ss_slot_path(int slot, char *buf, size_t n);
__attribute__((weak)) const char *albw_ss_note(void);
__attribute__((weak)) uint32_t albw_ss_note_seq(void) { return 0; }
#define SS_SLOTS_UI 10
static int g_ss_slot;
static char g_title_fps[160];
static const char *g_title_msg;   /* save-state outcome, shown for a few seconds */
static int g_title_dirty;   /* " - 59.9 fps" while Debug > Show FPS is on, + a save-state message */

/* filt: the colour texture's GL_TEXTURE_MIN / MAG_FILTER as last set (target_init: GL_LINEAR), so the
 * composite calls glTexParameteri only when the Filter setting changes (target_filter) */
typedef struct { GLuint fbo, color, depth; int w, h; GLint filt; } Target;
static Target screens[2];
/* frame interpolation's debug present (ALBW_INTERP_ALPHA, render/interp.h): the texture plat_end_frame's composites show
   in place of the top screen target this present, 0 for the canonical target. Taken once per plat_end_frame, cleared
   after its composites (the Esc menu's composites inside plat_end_frame show the canonical targets). screens[] are never
   written by it: ALBW_SHOT and save thumbnails read the canonical targets */
static GLuint g_present_top;
/* frame_rate 120 (pacing.h "locked 120 Hz"): a tick is composited twice, its in-between picture (g_comp_sub: the top
   screen from interp_present_take) then its canonical picture (g_comp_repeat). The second composite draws the overlays
   the first one decided on (title hint, X / Y / B items, Skip button, update banner) without their readbacks or game
   memory reads: those run once per 60 Hz tick (SPEC 2.5), and the second composite runs while the app core is released */
static int g_comp_sub, g_comp_repeat;
static GLuint blit_prog, blit_vao;
static GLint blit_rect_loc = -1, blit_pic_loc = -1;   /* looked up once, at plat_init */
static const char *BLIT_VS =
    "#version 330 core\n"
    "uniform vec4 rect; out vec2 uv;\n"
    "void main(){ vec2 p = vec2(gl_VertexID & 1, gl_VertexID >> 1); uv = p;\n"
    "  gl_Position = vec4(rect.xy + p * rect.zw, 0, 1); }\n";
/* Picture adjustment (layout.cfg brightness / contrast, Esc > Display): pic = (brightness - 1, contrast - 1,
 * colour-vision mode), so an unset uniform (0, 0, 0) changes nothing (selector.c and the DRM lease share
 * BLIT_FS without it). The colour-vision correction (layout.cfg color_vision, qol.h) runs after it. */
#define PIC_GLSL "uniform vec3 pic;\n" QOL_CVD_GLSL \
    "vec3 pic_adjust(vec3 c){\n" \
    "  return cvd_adjust(clamp((c * (1.0 + pic.x) - 0.5) * (1.0 + pic.y) + 0.5, 0.0, 1.0), pic.z); }\n"
static const char *BLIT_FS =
    "#version 330 core\n"
    "in vec2 uv; out vec4 o; uniform sampler2D tex;\n" PIC_GLSL
    "void main(){ o = texture(tex, uv); o.rgb = pic_adjust(o.rgb); }\n";
static void pic_uniform(GLint loc) {   /* loc: the program's "pic", cached when it was built */
    glUniform3f(loc, g_layout_cfg.brightness / 100.0f - 1.0f, g_layout_cfg.contrast / 100.0f - 1.0f,
                (float)((unsigned)g_layout_cfg.cvd < LAYOUT_CVD_COUNT ? g_layout_cfg.cvd : 0));
}

/* ALBW_RB_BLOCK_BEGIN: the readback ring up to ALBW_RB_BLOCK_END builds on its own against gl.h (needs only
 * gl_resolve_opt / gl.h gl_err_drain and the C library): a mock-GL unit test extracts it as is */
/* ------------------------------------------------------------------ asynchronous pixel readback
 * The single-screen helpers (title_composite, items_composite, skip_composite)
 * judge a few pixels of the bottom screen's target. glReadPixels into client memory waits for the GPU to
 * finish everything queued before it: a pipeline stall each time. Each helper owns a Readback ring instead:
 * its glReadPixels go into a pixel-pack buffer (PBO) with a fence after them, and the bytes are copied out
 * a frame or two later, once the fence has signalled (glClientWaitSync with a zero timeout: never waits).
 * The helper judges that copy: the very pixels it read, 1-3 frames late. Until a ring's first copy arrives
 * (warm-up, or after rb_cancel) rb_poll returns NULL and the helper keeps the state it had.
 * Buffers are made once and only grown (a larger render scale): no malloc / free per frame.
 * GL_PIXEL_PACK_BUFFER is bound only between rb_begin and rb_end and around a copy-out, then put back to
 * 0, so every other glReadPixels (screenshots, render.c) reads into client memory as before.
 * A new screen target (target_init: start-up, internal resolution, widescreen, the leased panel) bumps
 * g_target_gen: readbacks issued before it are dropped (never judged against the new size) and the ring's
 * PBOs deleted, re-made at its next use. plat_shutdown deletes them all before the context goes.
 * Synchronous fallback (the old behaviour, the result in the same frame, read into the ring's persistent
 * CPU buffer): ALBW_NO_ASYNC_READBACK set to anything but "" or "0"; a GL without glFenceSync /
 * glClientWaitSync / glDeleteSync / glMapBufferRange / glUnmapBuffer (GL 3.2 / ES 3.0 core: present on the
 * 3.3 / ES 3.2 contexts plat_init requires); a PBO or fence that cannot be made (that ring only). */
#define RB_PIXEL_PACK_BUFFER 0x88EB
#define RB_STREAM_READ 0x88E1
#define RB_MAP_READ_BIT 0x0001
#define RB_SYNC_GPU_COMMANDS_COMPLETE 0x9117
#define RB_SYNC_FLUSH_COMMANDS_BIT 0x00000001
#define RB_ALREADY_SIGNALED 0x911A
#define RB_TIMEOUT_EXPIRED 0x911B
#define RB_CONDITION_SATISFIED 0x911C
enum { RB_SLOTS = 3,     /* readbacks in flight per ring; a full ring skips a sample, it never waits */
       RB_STALE = 120 }; /* polls after which a fence that never signals is given up (driver trouble) */
typedef struct {
    GLuint pbo[RB_SLOTS];
    void *fence[RB_SLOTS];          /* GLsync; non-NULL = the slot's readback is in flight */
    size_t cap[RB_SLOTS], len[RB_SLOTS];   /* the PBO's storage / the bytes of its readback */
    uint32_t tag[RB_SLOTS];         /* the caller's tag for the readback (rb_begin), given back by rb_poll */
    unsigned gen[RB_SLOTS];         /* g_target_gen when it was issued */
    int age[RB_SLOTS];              /* polls it has been seen unfinished */
    int head;                       /* the slot the next readback goes into (the oldest in flight after it) */
    int sync;                       /* this ring reads synchronously */
    int issuing;                    /* between rb_begin and rb_end */
    int fresh;                      /* synchronous: a result rb_poll has not returned yet */
    int fail_streak;                /* consecutive wait / map / unmap failures -> sync fallback at 3 */
    unsigned gen_cur;               /* the g_target_gen the PBOs were made under */
    size_t issue_len;               /* bytes of the readback being issued (rb_px bounds) */
    uint32_t ctag;                  /* tag of the result in cpu */
    uint8_t *cpu;                   /* persistent: synchronous target / asynchronous copy-out */
    size_t cpu_cap;
} Readback;
enum { RB_TITLE, RB_ITEMS, RB_SKIP, RB_SEL, RB_UPD /* menu.c: the update toast waits for a picture */, RB_COUNT };
static Readback g_rb[RB_COUNT];
static unsigned g_target_gen = 1;   /* bumped by target_init */
static int g_rb_mode;               /* this context: 0 not looked at yet, 1 asynchronous, -1 synchronous */
static void *(GLPCS *p_glFenceSync)(GLenum, GLbitfield);
static GLenum (GLPCS *p_glClientWaitSync)(void *, GLbitfield, uint64_t);
static void (GLPCS *p_glDeleteSync)(void *);
static void *(GLPCS *p_glMapBufferRange)(GLenum, GLintptr, GLsizeiptr, GLbitfield);
static GLboolean (GLPCS *p_glUnmapBuffer)(GLenum);

static __attribute__((noinline)) void rb_mode_init(void) {
    if (g_rb_mode) return;
    p_glFenceSync = (void *(GLPCS *)(GLenum, GLbitfield))gl_resolve_opt("glFenceSync");
    p_glClientWaitSync = (GLenum (GLPCS *)(void *, GLbitfield, uint64_t))gl_resolve_opt("glClientWaitSync");
    p_glDeleteSync = (void (GLPCS *)(void *))gl_resolve_opt("glDeleteSync");
    p_glMapBufferRange = (void *(GLPCS *)(GLenum, GLintptr, GLsizeiptr, GLbitfield))gl_resolve_opt("glMapBufferRange");
    p_glUnmapBuffer = (GLboolean (GLPCS *)(GLenum))gl_resolve_opt("glUnmapBuffer");
    int procs = p_glFenceSync && p_glClientWaitSync && p_glDeleteSync && p_glMapBufferRange && p_glUnmapBuffer;
    const char *off = getenv("ALBW_NO_ASYNC_READBACK");
    int forced = off && *off && strcmp(off, "0") != 0;
    g_rb_mode = procs && !forced ? 1 : -1;
    if (g_rb_mode < 0)
        fprintf(stderr, "platform: synchronous pixel readback (%s)\n",
                forced ? "ALBW_NO_ASYNC_READBACK" : "no glFenceSync / glClientWaitSync / glMapBufferRange");
    for (int i = 0; i < RB_COUNT; i++) g_rb[i].sync = g_rb_mode < 0;
}

/* forget slot i's readback (its PBO stays) */
static __attribute__((noinline)) void rb_drop(Readback *rb, int i) {
    if (rb->fence[i] && p_glDeleteSync) p_glDeleteSync(rb->fence[i]);
    rb->fence[i] = NULL;
    rb->age[i] = 0;
}

/* every readback dropped and the PBOs deleted (a new target size, a failure, shutdown) */
static __attribute__((noinline)) void rb_free_gl(Readback *rb) {
    for (int i = 0; i < RB_SLOTS; i++) {
        rb_drop(rb, i);
        if (rb->pbo[i]) glDeleteBuffers(1, &rb->pbo[i]);
        rb->pbo[i] = 0;
        rb->cap[i] = rb->len[i] = 0;
    }
    rb->head = 0;
}

/* the CPU buffer holds at least n bytes: grown only (a larger render scale), never shrunk per frame */
static __attribute__((noinline)) int rb_cpu_reserve(Readback *rb, size_t n) {
    if (rb->cpu_cap >= n) return 1;
    size_t cap = (n + 4095) & ~(size_t)4095;
    uint8_t *p = (uint8_t *)realloc(rb->cpu, cap);
    if (!p) return 0;
    rb->cpu = p;
    rb->cpu_cap = cap;
    return 1;
}

static __attribute__((noinline)) void rb_fail_async(Readback *rb, const char *what) {
    fprintf(stderr, "platform: %s failed: this pixel readback goes synchronous\n", what);
    glBindBuffer(RB_PIXEL_PACK_BUFFER, 0);
    rb_free_gl(rb);
    rb->fail_streak = 0;
    rb->sync = 1;
}

/* retire a slot whose fence failed, timed out past RB_STALE, or failed map/unmap: delete the PBO so a
   possibly live or wedged buffer is never reused, and fall back to sync after 3 consecutive failures */
static __attribute__((noinline)) void rb_retire(Readback *rb, int i, const char *what) {
    rb_drop(rb, i);
    if (rb->pbo[i]) glDeleteBuffers(1, &rb->pbo[i]);
    rb->pbo[i] = 0;
    rb->cap[i] = rb->len[i] = 0;
    if (++rb->fail_streak >= 3) rb_fail_async(rb, what);
}

/* start a readback of `bytes` bytes (RGBA8 pixels at the offsets the caller gives rb_px), tagged `tag`.
 * 0: no readback this time (nothing to read, no memory, or all slots still in flight); rb_px / rb_end are
 * then no-ops. 1: rb_px the pixels, then rb_end. */
static __attribute__((noinline)) int rb_begin(Readback *rb, size_t bytes, uint32_t tag) {
    rb_mode_init();
    if (rb->issuing || !bytes) return 0;
    if (rb->gen_cur != g_target_gen) {   /* the targets were re-made: what was read before is another size */
        rb_free_gl(rb);
        rb->fresh = 0;
        rb->gen_cur = g_target_gen;
    }
    if (!rb_cpu_reserve(rb, bytes)) return 0;   /* the copy-out (asynchronous) or the target (synchronous) */
    if (!rb->sync) {
        int i = rb->head;
        if (rb->fence[i]) return 0;   /* all slots in flight: skip this sample, never wait */
        if (!rb->pbo[i]) glGenBuffers(1, &rb->pbo[i]);
        if (!rb->pbo[i]) { rb_fail_async(rb, "glGenBuffers"); return rb_begin(rb, bytes, tag); }
        glBindBuffer(RB_PIXEL_PACK_BUFFER, rb->pbo[i]);
        if (rb->cap[i] < bytes) {   /* first use, or a larger render scale: (re)specify its storage */
            (void)gl_err_drain();
            glBufferData(RB_PIXEL_PACK_BUFFER, (GLsizeiptr)bytes, NULL, RB_STREAM_READ);
            if (gl_err_drain()) { rb_fail_async(rb, "glBufferData(GL_PIXEL_PACK_BUFFER)"); return rb_begin(rb, bytes, tag); }
            rb->cap[i] = bytes;
        }
        rb->len[i] = bytes;
        rb->tag[i] = tag;
    } else {
        memset(rb->cpu, 0, bytes);   /* as the old zeroed locals: a pixel not read reads as 0 */
        rb->ctag = tag;
    }
    rb->issue_len = bytes;
    rb->issuing = 1;
    return 1;
}

/* read the w x h block at (x, y) of the bound read framebuffer to byte offset off of the readback */
static __attribute__((noinline)) void rb_px(Readback *rb, size_t off, int x, int y, int w, int h) {
    if (!rb->issuing || w <= 0 || h <= 0 || off + (size_t)w * h * 4 > rb->issue_len) return;
    if (rb->sync) glReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rb->cpu + off);
    else glReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, (void *)(uintptr_t)off);   /* into the PBO */
}

static __attribute__((noinline)) void rb_end(Readback *rb) {
    if (!rb->issuing) return;
    rb->issuing = 0;
    if (rb->sync) { rb->fresh = 1; return; }
    int i = rb->head;
    void *f = p_glFenceSync(RB_SYNC_GPU_COMMANDS_COMPLETE, 0);
    glBindBuffer(RB_PIXEL_PACK_BUFFER, 0);
    if (!f) { rb_fail_async(rb, "glFenceSync"); return; }   /* this sample is lost; the next one is read synchronously */
    rb->fence[i] = f;
    rb->age[i] = 0;
    rb->gen[i] = g_target_gen;
    rb->head = (i + 1) % RB_SLOTS;
}

/* the newest finished readback not returned before (its bytes, valid until the ring's next rb_begin; *tag
 * its tag), or NULL: none finished yet. Never waits: readbacks finish in order, the first unfinished one
 * ends the look. Readbacks from before a new target size are dropped unread. */
static __attribute__((noinline)) const uint8_t *rb_poll(Readback *rb, uint32_t *tag) {
    if (rb->issuing) return NULL;
    if (rb->sync) {
        if (!rb->fresh || rb->gen_cur != g_target_gen) return NULL;
        rb->fresh = 0;
        if (tag) *tag = rb->ctag;
        return rb->cpu;
    }
    int last = -1;
    for (int k = 0; k < RB_SLOTS; k++) {   /* from the oldest in flight to the newest */
        int i = (rb->head + k) % RB_SLOTS;
        if (!rb->fence[i]) continue;
        if (rb->gen[i] != g_target_gen) { rb_drop(rb, i); continue; }
        /* no flush at first (the frame's swap flushes; a flush mid-frame splits a tiler's pass); a fence
           still unfinished after two looks gets one so it cannot wait on unsubmitted commands */
        GLenum r = p_glClientWaitSync(rb->fence[i], rb->age[i] >= 2 ? RB_SYNC_FLUSH_COMMANDS_BIT : 0, 0);
        if (r == RB_ALREADY_SIGNALED || r == RB_CONDITION_SATISFIED) {
            if (last >= 0) rb_drop(rb, last);   /* superseded by a newer finished one */
            last = i;
            continue;
        }
        if (r == RB_TIMEOUT_EXPIRED && ++rb->age[i] < RB_STALE) break;
        rb_retire(rb, i, r == RB_TIMEOUT_EXPIRED ? "glClientWaitSync(stale)" : "glClientWaitSync");
        if (rb->sync) return NULL;
    }
    if (last < 0) return NULL;
    const uint8_t *out = NULL;
    int mapped_ok = 0;
    size_t n = rb->len[last];
    glBindBuffer(RB_PIXEL_PACK_BUFFER, rb->pbo[last]);
    const void *p = p_glMapBufferRange(RB_PIXEL_PACK_BUFFER, 0, (GLsizeiptr)n, RB_MAP_READ_BIT);
    if (p) {
        if (rb_cpu_reserve(rb, n)) { memcpy(rb->cpu, p, n); out = rb->cpu; }
        if (p_glUnmapBuffer(RB_PIXEL_PACK_BUFFER)) mapped_ok = 1;
        else out = NULL;   /* contents lost (e.g. a mode switch): skip it */
    } else {
        (void)gl_err_drain();
    }
    glBindBuffer(RB_PIXEL_PACK_BUFFER, 0);
    if (out) rb->ctag = rb->tag[last];
    if (!p || !mapped_ok) {
        rb_retire(rb, last, !p ? "glMapBufferRange" : "glUnmapBuffer");
    } else {
        rb->fail_streak = 0;
        rb_drop(rb, last);
    }
    if (out && tag) *tag = rb->ctag;
    return out;
}

/* the helper stopped looking (its screen is not up): drop what is in flight so that a later start does
 * not judge pixels from back then. Cheap when nothing is. */
static __attribute__((noinline)) void rb_cancel(Readback *rb) {
    if (rb->issuing) {
        rb->issuing = 0;
        if (!rb->sync) glBindBuffer(RB_PIXEL_PACK_BUFFER, 0);
    }
    rb->fresh = 0;
    for (int i = 0; i < RB_SLOTS; i++)
        if (rb->fence[i]) rb_drop(rb, i);
}

/* save state loaded: discard every pending readback across all rings (from before the load) */
static __attribute__((noinline)) void rb_invalidate_all(void) {
    for (int k = 0; k < RB_COUNT; k++) rb_cancel(&g_rb[k]);
}

/* plat_shutdown, the context still current (have_ctx): every ring's GL objects and CPU buffer go; the next
 * context looks at the GL again */
static __attribute__((noinline)) void rb_shutdown_all(int have_ctx) {
    for (int k = 0; k < RB_COUNT; k++) {
        Readback *rb = &g_rb[k];
        if (have_ctx) {
            if (rb->issuing && !rb->sync) glBindBuffer(RB_PIXEL_PACK_BUFFER, 0);
            rb_free_gl(rb);
        }
        free(rb->cpu);
        memset(rb, 0, sizeof *rb);
    }
    g_rb_mode = 0;
}
/* ALBW_RB_BLOCK_END */

static void target_init(Target *t, int w, int h) {
    g_target_gen++;   /* readbacks of the old targets are dropped (Readback above) */
    t->w = w;
    t->h = h;
    glGenTextures(1, &t->color);
    glBindTexture(GL_TEXTURE_2D, t->color);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    t->filt = GL_LINEAR;   /* a new texture (start-up, resolution, widescreen): the shadow starts over */
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenRenderbuffers(1, &t->depth);
    glBindRenderbuffer(GL_RENDERBUFFER, t->depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h);
    glGenFramebuffers(1, &t->fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->color, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, t->depth);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        fprintf(stderr, "screen render target incomplete\n");
        abort();
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

/* the min / mag filter of t's texture, which the caller has bound to GL_TEXTURE_2D: set only when it
 * differs from the last one set (every writer of a screen texture's filter goes through here) */
static void target_filter(Target *t, GLint f) {
    if (t->filt == f) return;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
    t->filt = f;
}

static void plat_composite_to(GLuint fbo, const Layout *l);
#ifdef ALBW_ANDROID
#include <jni.h>   /* plat_restart: the activity's albwRestart */
/* on-screen controls (vpad.c, #included after menu.c) */
static void vpad_layout(int ww, int wh, Layout *l);
static int vpad_event(const SDL_Event *e);
static uint32_t vpad_keys(void);
static int vpad_stick(int16_t *sx, int16_t *sy);
static int vpad_touch(int *tx, int *ty);
static void vpad_draw(void);
static int vpad_menu_tap(void);
static int vpad_screen_tap(void);
static void vpad_poll(void);
static int vpad_portrait_both(void);
/* the bottom screen on a second display (screen2.c, #included after vpad.c) */
static int s2_active(void);
static void s2_apply(void);
static void s2_draw(void);
static int s2_touch(int *tx, int *ty);
static int s2_geom(int *w, int *h);
#endif

/* ------------------------------------------------------------------ leased bottom panel (drmlease.h)
 * Armada's Game Mode on the AYN Thor: gamescope shows the top panel only and leases the bottom one to
 * a program that asks. ALBW_DRM_LEASE=<connector>|auto (a launcher sets it there) puts the bottom
 * screen on the leased panel: it is composited upright at the panel's size as in a window, then
 * drawn turned straight into the panel's buffer (imported as an EGL image: SDL runs on EGL then), and
 * the flip waits in the kernel for the GPU's fence. The CPU copies nothing and waits for nothing: the
 * window shows the top screen alone, with no added delay, and the panel the same frame's bottom screen.
 * Touches come from the panel's own touchscreen, ALBW_TOUCH_DEVICE (its axes turned as the panel is,
 * ALBW_TOUCH_ROTATE=0|90|180|270 overrides). Without a lease nothing changes. */
#ifdef ALBW_DRM_LEASE
#include <SDL3/SDL_egl.h>
#include <unistd.h>
static int g_lease;
static Target lease_target;   /* the bottom screen, upright, at the panel's size */
static struct { GLuint tex, fbo; EGLImageKHR image; } lease_buf[DRMLEASE_BUFFERS];   /* the panel's buffers */
static int lease_panel_w, lease_panel_h;   /* the panel's own size (unturned) */
static GLuint lease_prog;
static GLint lease_s, lease_t;
static EGLDisplay lease_dpy;
static PFNEGLCREATESYNCKHRPROC lease_create_sync;
static PFNEGLDESTROYSYNCKHRPROC lease_destroy_sync;
static PFNEGLDUPNATIVEFENCEFDANDROIDPROC lease_dup_fence;

/* the upright picture turned onto the panel: the panel's point p (0..1, row 0 = the buffer's first =
 * the panel's top) samples the picture at (dot(s.xy, p) + s.z, dot(t.xy, p) + t.z), by the turns in
 * drmlease.c (270: u = y, v = pw-1-x). The picture's texture has its bottom row first. */
static const char *LEASE_VS =
    "#version 330 core\n"
    "uniform vec3 s, t; out vec2 uv;\n"
    "void main(){ vec2 p = vec2(gl_VertexID & 1, gl_VertexID >> 1);\n"
    "  uv = vec2(dot(s.xy, p) + s.z, dot(t.xy, p) + t.z); gl_Position = vec4(p * 2.0 - 1.0, 0, 1); }\n";

/* SDL on EGL (the panel's buffers are EGL images): before the first window */
static void plat_lease_prefer_egl(void) {
    const char *want = getenv("ALBW_DRM_LEASE");
    if ((want && *want) || getenv("ALBW_DRM_LEASE_TEST")) SDL_SetHint(SDL_HINT_VIDEO_FORCE_EGL, "1");
}

static int plat_lease_import(int i) {
    int fd, pitch, w, h;
    drmlease_buffer(i, &fd, &pitch, &w, &h);
    lease_panel_w = w, lease_panel_h = h;
    PFNEGLCREATEIMAGEKHRPROC create_image = (PFNEGLCREATEIMAGEKHRPROC)SDL_EGL_GetProcAddress("eglCreateImageKHR");
    void (GLPCS *target_texture)(GLenum, void *) = (void (GLPCS *)(GLenum, void *))SDL_GL_GetProcAddress("glEGLImageTargetTexture2DOES");
    if (!create_image || !target_texture) return 0;
    const EGLint attrs[] = {EGL_WIDTH, w, EGL_HEIGHT, h, EGL_LINUX_DRM_FOURCC_EXT, 0x34325258 /* XRGB8888 */,
                            EGL_DMA_BUF_PLANE0_FD_EXT, fd, EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0,
                            EGL_DMA_BUF_PLANE0_PITCH_EXT, pitch, EGL_NONE};
    lease_buf[i].image = create_image(lease_dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, attrs);
    if (lease_buf[i].image == EGL_NO_IMAGE_KHR) return 0;
    glGenTextures(1, &lease_buf[i].tex);
    glBindTexture(GL_TEXTURE_2D, lease_buf[i].tex);
    target_texture(GL_TEXTURE_2D, lease_buf[i].image);
    glGenFramebuffers(1, &lease_buf[i].fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, lease_buf[i].fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, lease_buf[i].tex, 0);
    int ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return ok;
}

static void plat_lease_init(void) {
    const char *want = getenv("ALBW_DRM_LEASE");
    if ((!want || !*want) && !getenv("ALBW_DRM_LEASE_TEST")) return;
    lease_dpy = SDL_EGL_GetCurrentDisplay();
    lease_create_sync = (PFNEGLCREATESYNCKHRPROC)SDL_EGL_GetProcAddress("eglCreateSyncKHR");
    lease_destroy_sync = (PFNEGLDESTROYSYNCKHRPROC)SDL_EGL_GetProcAddress("eglDestroySyncKHR");
    lease_dup_fence = (PFNEGLDUPNATIVEFENCEFDANDROIDPROC)SDL_EGL_GetProcAddress("eglDupNativeFenceFDANDROID");
    if (!lease_dpy || !lease_create_sync || !lease_destroy_sync || !lease_dup_fence) {
        fprintf(stderr, "platform: no EGL with native fences (%s): the bottom screen stays in the window\n",
                lease_dpy ? "eglDupNativeFenceFDANDROID missing" : "SDL is not on EGL");
        return;
    }
    int w, h;
    if (!drmlease_open(want, &w, &h)) return;
    int imported = 0;
    while (imported < DRMLEASE_BUFFERS && plat_lease_import(imported)) imported++;
    if (imported < DRMLEASE_BUFFERS) {   /* (a buffer left out would be framebuffer 0: the window) */
        fprintf(stderr, "platform: the panel's buffers cannot be drawn into (EGL image or framebuffer refused): the bottom screen stays in the window\n");
        drmlease_close();
        return;
    }
    target_init(&lease_target, w, h);
    lease_prog = gl_program(LEASE_VS, BLIT_FS);
    lease_s = glGetUniformLocation(lease_prog, "s");
    lease_t = glGetUniformLocation(lease_prog, "t");
    g_lease = 1;
    fprintf(stderr, "platform: bottom screen on the leased panel (%dx%d), the window shows the top screen\n", w, h);
}

/* the bottom screen in the upright picture (layout_compute_single at the panel's upright size) */
static void plat_lease_layout(Layout *l) { layout_compute_single(&g_layout_cfg, SCREEN_BOTTOM, lease_target.w, lease_target.h, l); }

/* After the window's picture, before its swap: this frame's bottom screen onto the panel. Skipped
 * while the last flip is still on its way (the panel then keeps the frame before). */
static void plat_lease_draw(void) {
    int i = drmlease_free_buffer();
    if (i < 0) return;
    Layout l;
    plat_lease_layout(&l);
    plat_composite_to(lease_target.fbo, &l);
    static const float turns[4][6] = {   /* s, t for rotations 0, 90, 180, 270 */
        {1, 0, 0, 0, -1, 1}, {0, -1, 1, -1, 0, 1}, {-1, 0, 1, 0, 1, 0}, {0, 1, 0, 1, 0, 0}};
    const float *m = turns[(drmlease_rotation() / 90) & 3];
    glBindFramebuffer(GL_FRAMEBUFFER, lease_buf[i].fbo);
    glViewport(0, 0, lease_panel_w, lease_panel_h);
    glUseProgram(lease_prog);
    glUniform3f(lease_s, m[0], m[1], m[2]);
    glUniform3f(lease_t, m[3], m[4], m[5]);
    glBindVertexArray(blit_vao);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, lease_target.color);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    EGLSyncKHR sync = lease_create_sync(lease_dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, NULL);
    glFlush();   /* the fence's file exists once the commands are flushed */
    int fence = sync != EGL_NO_SYNC_KHR ? lease_dup_fence(lease_dpy, sync) : EGL_NO_NATIVE_FENCE_FD_ANDROID;
    if (sync != EGL_NO_SYNC_KHR) lease_destroy_sync(lease_dpy, sync);
    drmlease_flip(i, fence);
}

/* the panel's touchscreen as the bottom screen's touch: *pressed, *inside and the 3DS point */
static int plat_lease_touch(int *pressed, int *inside, int *tx, int *ty) {
    const char *dev = getenv("ALBW_TOUCH_DEVICE");
    const char *rot = getenv("ALBW_TOUCH_ROTATE");
    int down;
    float nx, ny;
    if (!dev || !*dev || !lease_touch_poll(dev, rot ? atoi(rot) : (360 - drmlease_rotation()) % 360, &down, &nx, &ny))
        return 0;
    Layout l;
    plat_lease_layout(&l);
    *inside = layout_to_screen(&l, SCREEN_BOTTOM, nx * lease_target.w, ny * lease_target.h, tx, ty);
    *pressed = down;
    return 1;
}
#endif

/* Internal resolution (Esc menu, layout.cfg render_scale, --render-scale, ALBW_RENDER_SCALE):
 * the renderer's surfaces and these screen targets are re-created at the new multiple. */
static int g_want_render_scale;
static void plat_apply_render_scale(int r) {
    if (r < 1 || r > 8) return;
    render_set_scale(r);
    if (render_get_scale() != r) return;
    for (int i = 0; i < 2; i++) {
        Target *t = &screens[i];
        glDeleteFramebuffers(1, &t->fbo);
        glDeleteRenderbuffers(1, &t->depth);
        glDeleteTextures(1, &t->color);
        target_init(t, (i == SCREEN_TOP ? TOP_W : BOTTOM_W) * r, SCREEN_H * r);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    cfg.render_scale = r;
}


#ifndef ALBW_WINDOWS
/* Hybrid laptops (Intel / AMD graphics + an NVIDIA GPU, "Optimus"): OpenGL runs on the built-in GPU
 * unless the program asks for the NVIDIA one (GitHub issue 5). Ask the way NVIDIA's prime-run does:
 * __NV_PRIME_RENDER_OFFLOAD=1 and __GLX_VENDOR_LIBRARY_NAME=nvidia, set before SDL loads OpenGL.
 * Only when the machine has an NVIDIA GPU and another one; a value the user already set wins.
 * ALBW_GPU=integrated keeps the built-in GPU, ALBW_GPU=nvidia forces the offload. */
static void plat_pick_hybrid_gpu(void) {
    const char *want = getenv("ALBW_GPU");
    if (want && !strcmp(want, "integrated")) return;
    int nvidia = 0, other = 0;
    for (int i = 0; i < 8; i++) {
        char path[64];
        snprintf(path, sizeof path, "/sys/class/drm/card%d/device/vendor", i);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        unsigned vendor = 0;
        if (fscanf(f, "%x", &vendor) == 1) {
            if (vendor == 0x10de) nvidia = 1;            /* NVIDIA */
            else if (vendor == 0x8086 || vendor == 0x1002) other = 1;   /* Intel, AMD */
        }
        fclose(f);
    }
    if (!(nvidia && other) && !(want && !strcmp(want, "nvidia"))) return;
    /* the game is a 32-bit program: it needs the 32-bit NVIDIA OpenGL library */
    if (access("/usr/lib32/libGLX_nvidia.so.0", F_OK) != 0 &&
        access("/usr/lib/i386-linux-gnu/libGLX_nvidia.so.0", F_OK) != 0) {
        fprintf(stderr, "platform: hybrid GPU, but the 32-bit NVIDIA OpenGL library is missing: running on the\n"
                        "    built-in GPU. Install it (Arch: lib32-nvidia-utils; Ubuntu / Debian: libnvidia-gl-<version>:i386).\n");
        return;
    }
    setenv("__NV_PRIME_RENDER_OFFLOAD", "1", 0);
    setenv("__GLX_VENDOR_LIBRARY_NAME", "nvidia", 0);
    fprintf(stderr, "platform: hybrid GPU: using the NVIDIA GPU (ALBW_GPU=integrated to keep the built-in one)\n");
}
#endif

int plat_init(const char *title, const PlatConfig *c) {
    cfg = *c;
    if (cfg.scale < 1) cfg.scale = 2;
#ifndef ALBW_WINDOWS   /* Linux only (the Windows build, windows/README.md, uses SDL's own driver) */
    {
        /* GPU on NVIDIA + Wayland: this 32-bit build's EGL needs the 32-bit egl-wayland platform
         * library; without it EGL falls back to Mesa's software rasteriser (llvmpipe: ~20-25 fps,
         * every core busy). X11 (XWayland) reaches the GPU through the 32-bit NVIDIA GLX, so
         * prefer it in that case unless the user chose a driver (SDL_VIDEO_DRIVER). */
        const char *drv = getenv("SDL_VIDEO_DRIVER");
        plat_pick_hybrid_gpu();
        if ((!drv || !*drv) && getenv("DISPLAY") && access("/proc/driver/nvidia/version", F_OK) == 0) {
            const char *libs[] = {"/usr/lib32/libnvidia-egl-wayland.so.1", "/usr/lib/i386-linux-gnu/libnvidia-egl-wayland.so.1"};
            int have = 0;
            for (size_t i = 0; i < sizeof libs / sizeof *libs; i++) have |= access(libs[i], F_OK) == 0;
            if (!have) {
                SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11,wayland");
                fprintf(stderr, "platform: NVIDIA without 32-bit egl-wayland: using X11 for GPU OpenGL\n");
            }
        }
        /* Wayland needs EGL, and this 32-bit build the 32-bit libEGL (GitHub #33, Fedora without
         * mesa-libEGL.i686: "SDL_CreateWindow: Could not load EGL library"). X11 uses GLX: prefer it
         * when the 32-bit libEGL does not load and an X display is there. */
        if ((!drv || !*drv) && !SDL_GetHint(SDL_HINT_VIDEO_DRIVER) && getenv("WAYLAND_DISPLAY") && getenv("DISPLAY")) {
            SDL_SharedObject *egl = SDL_LoadObject("libEGL.so.1");
            if (egl) SDL_UnloadObject(egl);
            else {
                SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11,wayland");
                fprintf(stderr, "platform: no 32-bit libEGL (%s): using X11 (GLX) instead of Wayland\n", SDL_GetError());
            }
        }
        /* gamescope's Wayland socket is the only display: SDL needs it as WAYLAND_DISPLAY (no driver is named
         * here, so the retry below, which offers it too, would not run) */
        if (plat_gamescope_wayland(true))
            fprintf(stderr, "platform: WAYLAND_DISPLAY=%s (gamescope's socket, no other display)\n", getenv("WAYLAND_DISPLAY"));
    }
#endif
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
#ifndef ALBW_WINDOWS
        /* say why (issue 8: "x11 not available" in Steam Game Mode): can the X11 libraries load, can the display open? */
        {
            const char *xl[] = {"libX11.so.6", "libXext.so.6", "libXcursor.so.1", "libXi.so.6", "libXfixes.so.3",
                                "libXrandr.so.2", "libXrender.so.1", "libXss.so.1", "libxkbcommon.so.0"};
            for (size_t i = 0; i < sizeof xl / sizeof *xl; i++) {
                SDL_SharedObject *h = SDL_LoadObject(xl[i]);
                fprintf(stderr, "platform: %s: %s\n", xl[i], h ? "loads" : SDL_GetError());
                if (h && i == 0) {
                    void *(*xod)(const char *) = (void *(*)(const char *))SDL_LoadFunction(h, "XOpenDisplay");
                    void *dpy = xod ? xod(getenv("DISPLAY")) : NULL;
                    fprintf(stderr, "platform: XOpenDisplay(%s): %s\n", getenv("DISPLAY") ? getenv("DISPLAY") : "(null)",
                            dpy ? "ok" : "failed");
                }
            }
        }
        /* second try: let SDL choose among all its drivers (Wayland on gamescope's own socket if that is all there is).
         * SDL keeps its own copy of the environment and an environment variable outranks a normal hint, so
         * unsetenv + SDL_SetHint asked for the same driver again (#81): video_driver.h changes both copies. */
        if (getenv("SDL_VIDEO_DRIVER") || SDL_GetHint(SDL_HINT_VIDEO_DRIVER)) {
            fprintf(stderr, "platform: retrying with SDL's automatic video driver choice\n");
            if (!plat_video_driver_force("")) fprintf(stderr, "platform: video driver hint: %s\n", SDL_GetError());
            plat_gamescope_wayland(false);
            if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) goto sdl_ok;
            fprintf(stderr, "SDL_Init (retry): %s\n", SDL_GetError());
        }
#endif
        return -1;
    }
#ifndef ALBW_WINDOWS
sdl_ok:
#endif
    rumble_init(); /* before input_init() so already-connected gamepads attach to rumble */
    input_init();  /* keyboard + controllers: config, mapping DB, already connected pads */
    int debug = getenv("ALBW_GL_DEBUG") != NULL;
#ifdef ALBW_GLES
    g_gl_es = 1;
#else
    g_gl_es = getenv("ALBW_GLES") && strcmp(getenv("ALBW_GLES"), "0");
#endif
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, g_gl_es ? 2 : 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, g_gl_es ? SDL_GL_CONTEXT_PROFILE_ES : SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, (g_gl_es ? 0 : SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG) |
                                              (debug ? SDL_GL_CONTEXT_DEBUG_FLAG : 0));
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    /* the window needs no depth/stencil: the game renders into the screen targets */
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
    snprintf(g_layout_base_title, sizeof g_layout_base_title, "%s", title);
    int have_layout_cfg = layout_load(&g_layout_cfg, NULL) == 0;  /* defaults if there is no layout.cfg yet */
    plat_frame_rate_init();   /* frame_rate 120 (ALBW_FPS): frame interpolation on before the game starts */
    g_dbg_show_fps = (g_layout_cfg.fps_mode == LAYOUT_FPS_TITLE);
    rumble_set_level(g_layout_cfg.rumble);
    rumble_set_sustain(g_layout_cfg.rumble_sustain / 100.0f);
    rumble_hooks_set_low_hp(g_layout_cfg.rumble_low_hp);
    /* Steam Deck Game Mode / any gamescope session: one window is shown at a time, full screen, and
     * there may be no keyboard. Joined window, full screen (this run only); on the first start the
     * large-top layout (the bottom screen stays reachable through the touchscreen). */
    const char *xdg_desk = getenv("XDG_CURRENT_DESKTOP");
    g_gamescope = getenv("GAMESCOPE_WAYLAND_DISPLAY") || (xdg_desk && strstr(xdg_desk, "gamescope")) ||
                  (getenv("SteamDeck") && getenv("SteamGamepadUI"));
    if (g_gamescope && !have_layout_cfg) g_layout_cfg.preset = LAYOUT_LARGE_TOP;
    {   /* internal resolution: ALBW_RENDER_SCALE, else --render-scale, else layout.cfg render_scale */
        const char *rs = getenv("ALBW_RENDER_SCALE");
        int r = rs && atoi(rs) >= 1 && atoi(rs) <= 8 ? atoi(rs) : c->render_scale >= 1 ? c->render_scale : g_layout_cfg.render_scale;
        cfg.render_scale = r >= 1 && r <= 8 ? r : 1;
        g_want_render_scale = cfg.render_scale;
    }
    g_separate = g_layout_cfg.separate;
    const char *wm = getenv("ALBW_WINDOWS");  /* for this run only: not written to layout.cfg */
    if (wm && *wm) {
        int v = layout_windows_from_key(wm);
        if (v >= 0) g_separate = v;
        else fprintf(stderr, "ALBW_WINDOWS=%s: expected separate or joined\n", wm);
    }
    if (g_layout_cfg.single_screen) g_separate = 0;   /* single-screen mode: one window (saved choice kept) */
    if (g_gamescope) g_separate = 0;
    if (g_layout_cfg.widescreen) { layout_set_top_w(LAYOUT_WIDE_TOP_W); render_set_widescreen(LAYOUT_WIDE_TOP_W); }
    if (g_layout_cfg.preset != LAYOUT_TOP_ONLY && g_layout_cfg.preset != LAYOUT_BOTTOM_ONLY)
        g_last_two_preset = g_layout_cfg.preset;
    g_joined_w = TOP_W * cfg.scale;
    g_joined_h = SCREEN_H * 2 * cfg.scale;
#ifdef ALBW_DRM_LEASE
    plat_lease_prefer_egl();
#endif
    if (plat_windows_init()) return -1;
    ctx = SDL_GL_CreateContext(win);
    if (!ctx) {
        fprintf(stderr, "Could not create an OpenGL 3.3 core context (%s).\n"
                "This port needs OpenGL 3.3: any Intel GPU since 2011 (HD 2000+), AMD since 2009 (HD 5000+)\n"
                "or NVIDIA since 2008 (GeForce 400+), with Mesa or the vendor driver.\n", SDL_GetError());
        return -1;
    }
    if (gl_load((void *(*)(const char *))SDL_GL_GetProcAddress)) return -1;
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    fprintf(stderr, "GL: %s | %s | %s (context %d.%d)\n", glGetString(GL_VENDOR), glGetString(GL_RENDERER),
            glGetString(GL_VERSION), major, minor);
    {
        const char *rnd = (const char *)glGetString(GL_RENDERER);
        if (rnd && (strstr(rnd, "llvmpipe") || strstr(rnd, "softpipe") || strstr(rnd, "SWR")))
            fprintf(stderr, "GL: WARNING: software rasteriser (%s): expect ~20-25 fps and every core busy.\n"
                    "    On NVIDIA + Wayland the 32-bit EGL needs lib32 egl-wayland; or run with SDL_VIDEO_DRIVER=x11.\n", rnd);
    }
    if (g_gl_es && major * 10 + minor < 32) {
        fprintf(stderr, "OpenGL ES %d.%d is too old: 3.2 is required.\n", major, minor);
        return -1;
    }
    if (!g_gl_es && major * 10 + minor < 33) {
        fprintf(stderr, "OpenGL %d.%d is too old: 3.3 is required.\n", major, minor);
        return -1;
    }
    if (debug) gl_enable_debug((void *(*)(const char *))SDL_GL_GetProcAddress);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);

    target_init(&screens[SCREEN_TOP], TOP_W * cfg.render_scale, SCREEN_H * cfg.render_scale);
    target_init(&screens[SCREEN_BOTTOM], BOTTOM_W * cfg.render_scale, SCREEN_H * cfg.render_scale);
    blit_prog = gl_program(BLIT_VS, BLIT_FS);
    blit_rect_loc = glGetUniformLocation(blit_prog, "rect");
    blit_pic_loc = glGetUniformLocation(blit_prog, "pic");
    glGenVertexArrays(1, &blit_vao);
    /* separate: the bottom screen's window (shares ctx); sets the swap intervals in both modes */
    plat_set_windows(g_separate, 0);
#ifdef ALBW_DRM_LEASE
    if (!g_separate) plat_lease_init();
    if (g_lease && plat_frame_rate() == 120) plat_apply_vsync();   /* no 2:1 schedule with the lease (plat_sub_window_ok) */
#endif
    if (g_gamescope) {
        SDL_SetWindowFullscreen(win, true);
        fprintf(stderr, "platform: gamescope / Steam Deck Game Mode: one full-screen window; "
                "menu: left stick click (L3) or Guide\n");
    } else if (g_layout_cfg.fullscreen) {
        SDL_SetWindowFullscreen(win, true);
    }
    perf_init();      /* perf metrics: settings, the main thread, the clock origin (GL renderer known) */
    plat_qol_init();
    pace_restart();   /* the frame grid starts here */
    return 0;
}

void texpack_shutdown_bounded(void) __attribute__((weak));
static __attribute__((noinline)) void ui_gl_reset(void);

void plat_shutdown(void) {
    perf_shutdown();   /* the "perf: total" line */
    plat_sub_final_report();   /* frame_rate 120: the swap cadence of the whole run (nothing if it never ran) */
    if (texpack_shutdown_bounded) texpack_shutdown_bounded();
    plat_qol_shutdown();   /* recording flushed, controller light back to rest */
    rumble_hard_stop(true);
    rumble_set_gamepad(NULL);
    input_shutdown();
#ifdef ALBW_DRM_LEASE
    if (g_lease) drmlease_close();
#endif
    if (g_geom_dirty_ns && layout_save(&g_layout_cfg, NULL)) fprintf(stderr, "layout: cannot save %s\n", layout_default_path());
    if (win && ctx) SDL_GL_MakeCurrent(win, ctx);
    if (win && ctx) ui_gl_reset();
    rb_shutdown_all(win && ctx);   /* the readback PBOs / fences, while the context is current */
    if (win_bottom) SDL_DestroyWindow(win_bottom);
    if (ctx) SDL_GL_DestroyContext(ctx);
    if (win) SDL_DestroyWindow(win);
    SDL_Quit();
}

uint64_t plat_ticks_ns(void) { return SDL_GetTicksNS(); }

/* ------------------------------------------------------------------ window mode
 * Separate (default): the top screen in its own window (400x240 x scale), the bottom screen in
 * another (320x240 x scale), each resizable, the screen letterboxed in it; the mouse touches the
 * bottom screen in the bottom window. Joined: one window, laid out by the presets / custom
 * layout below, exactly as before separate windows existed.
 *   F5              join / separate the windows (saved in layout.cfg "windows")
 *   ALBW_WINDOWS=separate|joined   overrides layout.cfg for one run (not saved unless F5 is used)
 * With separate windows the presets that place two screens in one window have no effect (they
 * stay the joined layout); top_only / bottom_only hide the other screen's window, and F2 cycles
 * both windows -> top only -> bottom only. F3 joins the windows and opens the layout editor; F4
 * (swap) and Ctrl+drag only apply to the joined window. Keyboard, controllers, the frontend
 * menu binding and the F-keys work from either window (SDL keyboard state is global); closing
 * either window quits. Each separate window's size (and position, where the windowing system
 * reports one: not Wayland) is remembered in layout.cfg. */

#define PLAT_WINDOW_FLAGS (SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY)

static SDL_Window *plat_window_of(int screen) { return screen == SCREEN_TOP ? win : win_bottom; }

/* Wayland neither reports nor lets clients choose window positions */
static int plat_pos_known(void) {
    const char *d = SDL_GetCurrentVideoDriver();
    return !d || strcmp(d, "wayland") != 0;
}

static void plat_separate_size(int s, int *w, int *h) {
    const LayoutWindowGeom *g = &g_layout_cfg.window[s];
    if (g->has_size) {
        *w = g->w;
        *h = g->h;
    } else {
        *w = (s == SCREEN_TOP ? TOP_W : BOTTOM_W) * cfg.scale;
        *h = SCREEN_H * cfg.scale;
    }
}

/* a saved position is used only if the window would still be on a connected display */
static int plat_saved_pos(int s, int *x, int *y) {
    const LayoutWindowGeom *g = &g_layout_cfg.window[s];
    if (!g->has_pos || !plat_pos_known()) return 0;
    int w, h, n = 0, ok = 0;
    plat_separate_size(s, &w, &h);
    SDL_DisplayID *ids = SDL_GetDisplays(&n);
    for (int i = 0; ids && i < n && !ok; i++) {
        SDL_Rect r;
        int cx = g->x + w / 2;
        if (SDL_GetDisplayUsableBounds(ids[i], &r) && cx >= r.x && cx < r.x + r.w && g->y >= r.y && g->y < r.y + r.h) ok = 1;
    }
    SDL_free(ids);
    if (ok) {
        *x = g->x;
        *y = g->y;
    }
    return ok;
}

static void plat_set_size_restored(SDL_Window *w, int ww, int wh) {
    if (SDL_GetWindowFlags(w) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN)) SDL_RestoreWindow(w);
    SDL_SetWindowSize(w, ww, wh);
}

/* the window that shows screen s opens at, and saves, layout.cfg window_size / window_pos of s: the
 * separate windows, and the single-screen window (the top screen's entry, which turning the mode on at
 * run time sizes it to: plat_single_screen_set). Not the joined two-screen window, nor gamescope's
 * full-screen one or Android's. */
static int plat_geom_tracked(int s) {
#ifdef ALBW_ANDROID
    if (!g_separate) return 0;
#endif
    return !g_gamescope && layout_window_geom_tracked(&g_layout_cfg, g_separate, s);
}

/* First window: the joined window, or the top screen's window. Created hidden so that it can be
 * placed before it is mapped (window managers honour a position best at map time). */
static int plat_windows_init(void) {
    int w = g_joined_w, h = g_joined_h, x, y;
    int tracked = plat_geom_tracked(SCREEN_TOP);   /* separate, or single-screen: the saved size and place */
    if (tracked) plat_separate_size(SCREEN_TOP, &w, &h);
    win = SDL_CreateWindow(g_layout_base_title, w, h, PLAT_WINDOW_FLAGS | SDL_WINDOW_HIDDEN);
    if (!win) {
        fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
        return -1;
    }
    if (tracked && plat_saved_pos(SCREEN_TOP, &x, &y)) {
        SDL_SetWindowPosition(win, x, y);
    } else if (g_separate && plat_pos_known()) {
        /* first separate run: centre the pair (top above bottom) on the primary display */
        int bw, bh;
        SDL_Rect u;
        plat_separate_size(SCREEN_BOTTOM, &bw, &bh);
        int pair_h = h + bh + 2 * 32;   /* both windows + typical title bars (positions are the client area's) */
        if (SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &u) && pair_h <= u.h)
            SDL_SetWindowPosition(win, u.x + (u.w - w) / 2, u.y + (u.h - pair_h) / 2 + 32);
        else
            SDL_SetWindowPosition(win, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    }
    if (!g_separate || layout_separate_visible(&g_layout_cfg, SCREEN_TOP)) SDL_ShowWindow(win);
    return 0;
}

/* default place of the bottom window: under the top one (centred), or to its right if the
 * display has no room below */
static void plat_place_bottom(void) {
    int x, y;
    if (plat_saved_pos(SCREEN_BOTTOM, &x, &y)) {
        SDL_SetWindowPosition(win_bottom, x, y);
        return;
    }
    if (!plat_pos_known()) return;
    int tx, ty, tw, th, bw, bh, bt = 0, bl = 0, bb = 0, br = 0;
    SDL_SyncWindow(win);  /* the window manager has placed (and decorated) the top window */
    SDL_GetWindowPosition(win, &tx, &ty);
    SDL_GetWindowSize(win, &tw, &th);
    SDL_GetWindowSize(win_bottom, &bw, &bh);
    if (!SDL_GetWindowBordersSize(win, &bt, &bl, &bb, &br)) bt = 30;  /* unknown: a typical title bar */
    x = tx + (tw - bw) / 2;
    y = ty + th + bb + bt;   /* the bottom window's title bar just below the top window's frame */
    SDL_Rect u;
    SDL_DisplayID d = SDL_GetDisplayForWindow(win);
    if (d && SDL_GetDisplayUsableBounds(d, &u) && y + bh > u.y + u.h) {
        x = tx + tw + br + bl;
        y = ty;
    }
    SDL_SetWindowPosition(win_bottom, x, y);
}

/* Swap intervals (layout.cfg vsync, Esc > Display > VSync; --no-vsync turns it off for the run): only one
 * window waits for vsync (the top one, or the bottom one while the top is hidden); the other presents
 * immediately (interval 0), so two swaps per frame never wait twice.
 *   off   interval 0: the 60 Hz software pacer alone (plat_end_frame, pace_to)
 *   on    adaptive (-1) if the driver has it, else 1, else 0 (at any refresh rate)
 *   auto  a display at about k x 60 Hz (|refresh / k - 60| < 0.75 Hz, about 1 %: 59.94, 60, 119.88, 120,
 *         180, 240 ...): adaptive -k, else k, else 0, so one swap waits k refreshes = one 60 Hz game frame.
 *         Windows: k is at most 1 (pace_vsync_auto), so 120 / 180 / 240 Hz run as VSync On does: interval 1
 *         plus the 60 Hz pacer, never the interval-k lock. Capped so, with the driver running interval 1
 *         (g_vsync_auto_capped), the frame after a late swap starts at once (pace_late_now_on): with a swap
 *         that blocks to the next refresh, waiting for the next 60 Hz vblank would hold 10-16 ms frames to 30 fps.
 *         Any other rate (144, 165, 75, 50 Hz) or k refused: interval 0, the pacer alone (vsync there shows
 *         frames for 2 then 3 refreshes: judder). An unknown rate counts as 60 Hz.
 * The interval the driver reports back (SDL_GL_GetSwapInterval; GLX reads it from the drawable) is the
 * one used: a driver that accepted k but runs another one gets the software pacer on top.
 * g_vsync_k: refreshes per swap of the primary window (0 = no vsync); g_vsync_lock: the refresh is about
 * g_vsync_k x 60 Hz (or unknown), so the swap alone can pace the game at 60 Hz (pace_to). */
static int g_vsync_k, g_vsync_lock;
static float g_vsync_hz;   /* the primary window's display refresh rate at the last apply, 0 = unknown */
static SDL_DisplayID g_vsync_display;   /* ... and its display (frame_rate 120: a move to another monitor) */
static int g_vsync_auto_capped;   /* vsync auto runs 1 refresh, not k (Windows): no wait after a late frame (pace_to) */
static int g_vsync_adaptive;   /* ... the primary window's interval is adaptive (-k): the log line follows it */
/* pace_to: last = the previous call's time (0: none, the next call measures nothing); fast = frames in a
 * row faster than the panel; ok = frames on the panel's clock since the last failure (pacing.h) */
static PaceLock g_pace;

static SDL_Window *plat_vsync_window(void) {
    if (g_separate && win_bottom && !layout_separate_visible(&g_layout_cfg, SCREEN_TOP)) return win_bottom;
    return win;
}
static float plat_refresh_hz(SDL_Window *w) {
    SDL_DisplayID d = w ? SDL_GetDisplayForWindow(w) : 0;
    const SDL_DisplayMode *m = d ? SDL_GetCurrentDisplayMode(d) : NULL;
    return m && m->refresh_rate > 0 ? m->refresh_rate : 0.0f;
}
/* frame_rate 120 (the pacing section below): may the 2:1 schedule run (interval -1: before the driver answered), and
 * its state after plat_apply_vsync set the intervals */
static int plat_sub_check(int mode, float hz, int interval);
static void plat_sub_apply(int mode, float hz, int got);
static int plat_sub_lost(void);
static void plat_sub_new_display(void);
static void plat_apply_vsync(void) {
    SDL_Window *primary = plat_vsync_window();
    int mode = cfg.vsync ? g_layout_cfg.vsync : LAYOUT_VSYNC_OFF;
    float hz = plat_refresh_hz(primary);
    /* frame_rate 120 on a ~120 Hz display: one refresh per present (two presents per 60 Hz tick), whatever the mode
     * (auto would wait two on Linux); also while the schedule is lost (one present a tick on the same grid: never
     * auto's interval 2 and the vsync lock, pace_sub_asks_interval1). Otherwise auto asks the build's own rule
     * (pace_vsync_auto: at most one refresh on Windows) */
    int sub = pace_sub_asks_interval1(plat_sub_check(mode, hz, -1) == PACE_SUB_OK, plat_sub_lost());
    int try_adaptive;
    int want = pace_vsync_ask(mode == LAYOUT_VSYNC_OFF, mode == LAYOUT_VSYNC_ON, sub, hz, PACE_VSYNC_AUTO_ONE_REFRESH,
                              &try_adaptive);
    int got = 0, adaptive = 0;
    SDL_Window *ws[2] = {win, win_bottom};
    for (int i = 0; i < 2; i++) {
        if (!ws[i]) continue;
        SDL_GL_MakeCurrent(ws[i], ctx);
        if (ws[i] == primary && want) {   /* adaptive if the driver has it (and may), else plain, else none */
            if (try_adaptive && SDL_GL_SetSwapInterval(-want)) got = want, adaptive = 1;
            else if (SDL_GL_SetSwapInterval(want)) got = want;
            else SDL_GL_SetSwapInterval(0);
            int actual;   /* what the driver says it runs (a clamped k: 1, or 0) */
            if (got && SDL_GL_GetSwapInterval(&actual)) {
                adaptive = actual < 0;
                got = actual < 0 ? -actual : actual;
            }
        } else {
            SDL_GL_SetSwapInterval(0);
        }
    }
    SDL_GL_MakeCurrent(win, ctx);
    int lock = pace_vsync_lockable(got, want, hz);
    /* (not while frame_rate 120's schedule set the interval: its interval 1 is not auto's cap, and it paces late-now
     * itself, plat_sub_pace) */
    int capped_was = g_vsync_auto_capped;
    g_vsync_auto_capped = pace_vsync_auto_capped(mode == LAYOUT_VSYNC_AUTO && !sub, hz, PACE_VSYNC_AUTO_ONE_REFRESH, got);
    /* (also when only the sign or the cap changed: frame_rate 120's plain 1 <-> auto's adaptive -1 on Windows) */
    if (got != g_vsync_k || lock != g_vsync_lock || hz != g_vsync_hz || adaptive != g_vsync_adaptive ||
        g_vsync_auto_capped != capped_was) {
        static const char *const MODE[3] = {"off", "on", "auto"};
        if (got) fprintf(stderr, "platform: vsync %s: %.2f Hz display, swap interval %s%d (%s)\n", MODE[mode],
                         (double)hz, adaptive ? "-" : "", got, lock ? "the swap paces 60 Hz" : "plus the 60 Hz pacer");
        else fprintf(stderr, "platform: vsync %s: %.2f Hz display, no vsync%s: the 60 Hz software pacer\n", MODE[mode],
                     (double)hz, want ? " (swap interval refused)" : mode == LAYOUT_VSYNC_AUTO ? " (not a multiple of 60 Hz)" : "");
        if (got && got != want) fprintf(stderr, "platform: vsync: asked for swap interval %d, the driver runs %d\n", want, got);
        if (g_vsync_auto_capped)
            fprintf(stderr, "platform: vsync auto: asks for one refresh per swap on Windows (not %d: a VRR panel can "
                            "stretch a longer swap wait and slow the game); after a late frame the next starts at once "
                            "(ALBW_PACE_LATE_NOW=0: it waits for the next 60 Hz vblank)\n", pace_vsync_multiple(hz));
    }
    g_vsync_k = got;
    g_vsync_lock = lock;
    g_vsync_hz = hz;
    g_vsync_adaptive = adaptive;
    g_vsync_display = primary ? SDL_GetDisplayForWindow(primary) : 0;
    memset(&g_pace, 0, sizeof g_pace);   /* the swap's cadence is measured afresh */
    plat_sub_apply(mode, hz, adaptive ? 0 : got);   /* (an adaptive interval is not the 2:1 schedule's plain 1) */
}
/* SDL_EVENT_WINDOW_DISPLAY_CHANGED / SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED (the game's, the Esc menu's and
 * the name entry's event loops): vsync follows the primary window's display and its refresh rate.
 * noinline: menu_event is inlined into plat_end_frame (whose stack frame must not change) */
static __attribute__((noinline)) void plat_check_display_vsync(void) {
    interp_note_cfg_event(INTERP_CFG_DISPLAY);
    SDL_Window *w = plat_vsync_window();
    SDL_DisplayID d = w ? SDL_GetDisplayForWindow(w) : 0;
    if (d != g_vsync_display) {   /* another monitor (at the same rate too) */
        g_vsync_display = d;
        plat_sub_new_display();
    }
    if (plat_refresh_hz(w) != g_vsync_hz) plat_apply_vsync();
}

/* separate: show the windows of the screens top_only / bottom_only leave visible */
static void plat_windows_visibility(void) {
    if (!g_separate || !win_bottom) {
        SDL_ShowWindow(win);
        return;
    }
    SDL_Window *focus = SDL_GetKeyboardFocus();
    for (int s = 0; s < 2; s++) {
        SDL_Window *w = plat_window_of(s);
        if (layout_separate_visible(&g_layout_cfg, s)) SDL_ShowWindow(w);
        else SDL_HideWindow(w);
    }
    /* keep the keyboard on one of our windows when the focused one was hidden */
    for (int s = 0; s < 2; s++)
        if (focus == plat_window_of(s) && !layout_separate_visible(&g_layout_cfg, s))
            SDL_RaiseWindow(plat_window_of(1 - s));
}

/* Switch between joined and separate. save: also make it the saved choice (F5); at start-up the
 * mode comes from layout.cfg / ALBW_WINDOWS and nothing is written. */
static void plat_set_windows(int separate, int save) {
    int was = g_separate && win_bottom;
    SDL_Window *focus = SDL_GetKeyboardFocus();
    int had_focus = focus && (focus == win || focus == win_bottom);
    if (separate && !was) {
        if (win_bottom == NULL && !(SDL_GetWindowFlags(win) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN)) &&
            !g_separate)
            SDL_GetWindowSize(win, &g_joined_w, &g_joined_h);   /* runtime split: remember the joined size */
        if (g_layout_editing) {
            g_layout_editing = 0;
            layout_edit_end(&g_layout_edit);
            plat_layout_cursor(0);
        }
        int bw, bh, x, y;
        plat_separate_size(SCREEN_BOTTOM, &bw, &bh);
        win_bottom = SDL_CreateWindow(g_layout_base_title, bw, bh, PLAT_WINDOW_FLAGS | SDL_WINDOW_HIDDEN);
        if (!win_bottom) {
            fprintf(stderr, "SDL_CreateWindow (bottom screen): %s; keeping one window\n", SDL_GetError());
            g_separate = 0;
        } else {
            if (!g_separate) {   /* runtime split: the joined window becomes the top screen's window */
                int tw, th;
                plat_separate_size(SCREEN_TOP, &tw, &th);
                plat_set_size_restored(win, tw, th);
                if (plat_saved_pos(SCREEN_TOP, &x, &y)) SDL_SetWindowPosition(win, x, y);
            }
            g_separate = 1;
            SDL_SetWindowMinimumSize(win, TOP_W / 4, SCREEN_H / 4);
            SDL_SetWindowMinimumSize(win_bottom, BOTTOM_W / 4, SCREEN_H / 4);
            plat_place_bottom();
        }
    } else if (!separate && (was || g_separate)) {
        SDL_GL_MakeCurrent(win, ctx);   /* never leave the context current on a destroyed window */
        if (win_bottom) SDL_DestroyWindow(win_bottom);
        win_bottom = NULL;
        g_separate = 0;
        plat_set_size_restored(win, g_joined_w, g_joined_h);
    }
    plat_windows_visibility();
    /* keep the keyboard on our side: window managers may focus the new bottom window, or another
     * application when the focused bottom window goes away */
    if (had_focus) {
        SDL_Window *keep = focus == win_bottom ? win_bottom : win;   /* win_bottom is NULL once joined */
        if (g_separate && !layout_separate_visible(&g_layout_cfg, SCREEN_TOP)) keep = win_bottom;
        SDL_RaiseWindow(keep);
    }
    plat_apply_vsync();
    if (save) {
        g_layout_cfg.separate = g_separate;
        plat_layout_changed();
    } else {
        plat_layout_title();
    }
}

/* the layout inside the window of one separate screen */
/* noinline: layout_compute_single() copies the whole LayoutConfig; out of line, that copy stays out
 * of plat_end_frame's stack frame (save states record its size) whatever LayoutConfig grows to */
static __attribute__((noinline)) void plat_window_layout(int s, Layout *l) {
    int ww, wh;
    SDL_GetWindowSizeInPixels(plat_window_of(s), &ww, &wh);
    if (g_menu_overlay && s == SCREEN_TOP) overlay_layout(ww, wh, l);
    else layout_compute_single(&g_layout_cfg, s, ww, wh, l);
}

/* separate or single-screen window moved / resized: remember it (layout.cfg, written once it settles).
 * noinline: out of line as before (menu_event, inlined into plat_end_frame, calls it) */
static __attribute__((noinline)) void plat_window_geom_event(SDL_WindowID id) {
    for (int s = 0; s < 2; s++) {
        SDL_Window *w = plat_window_of(s);
        if (!w || SDL_GetWindowID(w) != id || !plat_geom_tracked(s)) continue;
        if (SDL_GetWindowFlags(w) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN))
            return;
        LayoutWindowGeom g = g_layout_cfg.window[s];
        SDL_GetWindowSize(w, &g.w, &g.h);
        g.has_size = 1;
        if (plat_pos_known()) {
            SDL_GetWindowPosition(w, &g.x, &g.y);
            g.has_pos = 1;
        }
        if (memcmp(&g, &g_layout_cfg.window[s], sizeof g)) {
            g_layout_cfg.window[s] = g;
            g_geom_dirty_ns = plat_ticks_ns();
        }
    }
}

/* separate F2: both windows -> top only -> bottom only (Shift: backwards). "Both" restores the
 * two-screen preset of the joined window, so the joined layout is not lost on the way. */
static void plat_separate_cycle(int back) {
    int p = g_layout_cfg.preset, idx = p == LAYOUT_TOP_ONLY ? 1 : p == LAYOUT_BOTTOM_ONLY ? 2 : 0;
    if (idx == 0) g_last_two_preset = p;
    static const int ONE[3] = {-1, LAYOUT_TOP_ONLY, LAYOUT_BOTTOM_ONLY};
    idx = (idx + (back ? 2 : 1)) % 3;
    g_layout_cfg.preset = idx ? ONE[idx] : g_last_two_preset;
    plat_windows_visibility();
    plat_apply_vsync();
    plat_layout_changed();
}

/* ------------------------------------------------------------------ screen layout (layout.c)
 * Where the two screens go in the joined window: presets or a custom layout, saved in layout.cfg.
 * (F5 and the separate-window meaning of F2-F4: see the window mode section above.)
 *   F1              frontend menu (input.cfg binding; input.c)
 *   Escape          Esc menu: pause + window / layout / filter / fullscreen options, quit
 *                   (menu.c; QUIT binding of input.cfg; ALBW_ESC_QUITS=1 restores quit-on-Esc)
 *   F2 / Shift+F2   next / previous preset
 *   F3              custom layout editor on/off (Esc also leaves it). In the editor:
 *                   left drag = move a screen, drag a corner or right drag = resize,
 *                   wheel = scale, Shift = free aspect, Alt = no snapping
 *   F4              swap the screens (presets) / bring the other screen to the front (custom)
 *   F5              separate windows / one joined window
 *   F9              single-screen mode on / off (SCREEN binding, Tab: bottom menu)
 *   Ctrl + left/right drag   move/resize a screen without entering the editor (-> custom) */

#define LAYOUT_HANDLE 10.0f      /* corner handle size, window points */

/* Bottom screen brought up for the title's file select (see plat_poll): while set, the game keeps
 * Start and the D-pad (its own file cursor), the bottom-screen selector stays off, and the top
 * screen comes back by itself when the opening demo or field starts. */
static int g_ss_front;
static int plat_single_screen_active(void);

static void plat_layout_update(void) {
    int ww, wh;
    SDL_GetWindowSizeInPixels(win, &ww, &wh);
    if (g_menu_overlay) overlay_layout(ww, wh, &g_layout);
    else layout_compute(&g_layout_cfg, ww, wh, &g_layout);
#ifdef ALBW_ANDROID
    /* the half-size file list over the top screen's file bar (PR #152 D2: Android only until a desktop
       single-screen check, e.g. on the Deck) */
    if (!g_menu_overlay && g_ss_front && g_layout_cfg.show_bottom && plat_single_screen_active())
        layout_file_select(&g_layout);
#endif
#ifdef ALBW_ANDROID
    if (s2_active()) layout_compute_single(&g_layout_cfg, SCREEN_TOP, ww, wh, &g_layout);   /* bottom: second display */
    vpad_layout(ww, wh, &g_layout);   /* portrait: screens at the top, controls below */
#endif
}

static void plat_layout_title(void) {
    char t[512];
    if (g_separate && win_bottom) {
        snprintf(t, sizeof t, "%s - Top%s", g_layout_base_title, g_title_fps);
        SDL_SetWindowTitle(win, t);
        snprintf(t, sizeof t, "%s - Bottom%s", g_layout_base_title, g_title_fps);
        SDL_SetWindowTitle(win_bottom, t);
        return;
    }
    if (!g_layout_editing && g_layout_cfg.preset == LAYOUT_DEFAULT && !g_layout_cfg.swap) snprintf(t, sizeof t, "%s%s", g_layout_base_title, g_title_fps);
    else snprintf(t, sizeof t, "%s%s  [%s%s]%s", g_layout_base_title, g_title_fps, layout_preset_name(g_layout_cfg.preset),
                  g_layout_cfg.swap && g_layout_cfg.preset != LAYOUT_CUSTOM ? ", swapped" : "",
                  g_layout_editing ? "  LAYOUT EDITOR: drag = move, corner/right-drag = resize, wheel = scale, "
                               "Shift = free aspect, Alt = no snap, F3 = done" : "");
    SDL_SetWindowTitle(win, t);
}

static void plat_layout_changed(void) {
    interp_note_cfg_event(INTERP_CFG_RESIZE);   /* screen placement / layout setting changed */
    plat_layout_update();
    plat_layout_title();
    if (layout_save(&g_layout_cfg, NULL)) fprintf(stderr, "layout: cannot save %s\n", layout_default_path());
}

/* single-screen mode (layout.cfg single_screen, F9, Esc menu > Screens): one screen at a time, the
 * top one; the SCREEN binding (Tab / right-stick click) opens the bottom menu and goes
 * back. Touch follows the screen that is shown (layout_hit). */
/* At the title or the file select: no player, or the title's hidden player, which the game parks at
 * (1000, 1000, 1000). Used by the single-screen file-select switch (plat_poll). */
static int opening_demo_active(void);
static int player_missing(void) {
    const float *albw_debug_player_pos(void);
    const float *p = albw_debug_player_pos();
    return (!p || (p[0] == 1000.0f && p[1] == 1000.0f && p[2] == 1000.0f)) && !opening_demo_active();
}

/* Standalone builds retain the original title heuristic. */
__attribute__((weak)) int albw_menu_context(int no_player) {
    return no_player ? MENU_TITLE : MENU_FIELD;
}

/* sdk/menu_control.c: a cutscene, dialogue or other event is running, or there is no player. */
__attribute__((weak)) int albw_menu_event(int context) { return context != MENU_FIELD; }
__attribute__((weak)) int albw_menu_page(void) { return ALBW_PAGE_NONE; }
__attribute__((weak)) void albw_menu_info_key(PlatInput *p, int on) { (void)p; (void)on; }
__attribute__((weak)) void albw_menu_ss_loaded(void) {}
__attribute__((weak)) int albw_menu_info_open(void) { return 0; }
__attribute__((weak)) int albw_strip_has_pouch(void) { return 0; }
static void pause_view_update(int menu_open);   /* pause_view.c */
static void pause_view_reset(void);
__attribute__((weak)) int albw_gfx_screens_shown(void);   /* sdk/gfx.c (qol_plat.c: 1 without it) */
static Target *pause_backdrop(void);
static void pause_view_draw(GLuint fbo, const Layout *l);
static int g_not_playing;   /* an event or the game's pause menu; set by plat_poll */

static int at_title(void) {
    return albw_menu_context(player_missing()) == MENU_TITLE;
}

/* 1 when single-screen mode is actually in effect (one screen shown at a time). Android portrait
 * touch controls draw both screens stacked (vpad.c), and a second display (Android s2_active /
 * Linux DRM lease) shows the bottom screen on its own panel. */
static int plat_single_screen_active(void) {
    if (!g_layout_cfg.single_screen) return 0;
#ifdef ALBW_ANDROID
    if (s2_active() || vpad_portrait_both()) return 0;
#endif
#ifdef ALBW_DRM_LEASE
    if (g_lease) return 0;
#endif
    return 1;
}

/* Game's Pause menu (UIMgrGame *data_007142C8 -> +0xEC, StateFlag bytes +0xD current / +0xE next:
 * 0/0 = closed, 1 = opening, 3 = open, 2/4 = closing; func_00442C8C / func_00518FA4 / func_0051C54C /
 * func_0012C85C). Weak reference so standalone platform/render builds without albw_game.o still link. */
extern char data_007142C8[] __attribute__((weak));
static int game_pause_open(void) {
    if (!data_007142C8 || at_title()) return 0;
    uint32_t ui = *(uint32_t *)data_007142C8;
    if (!ui) return 0;
    uint32_t pause = *(uint32_t *)(uintptr_t)(ui + 0xEC);
    if (!pause) return 0;
    const uint8_t *p = (const uint8_t *)(uintptr_t)pause;
    return p[0xD] != 0 || p[0xE] != 0;
}

/* Title in single-screen mode (BOOT_LOG: first press left a blank screen). The game's title shows "Press A" on the
 * BOTTOM screen, which single-screen mode does not show, and a press made before that prompt was up (the boot, the
 * logo) flipped to a black bottom screen. Now: while the prompt is up, the top screen carries the same text; a press
 * at the title is passed to the game and the bottom screen comes up only once the file list is actually there. */
static int g_title_prompt;     /* the bottom screen shows "Press A" */
static long g_title_pending;   /* frame of the press that is waiting for the file list, 0 = none */
static void menu_title_hint(int ww, int wh, float rx, float ry, float rw, float rh);
static __attribute__((noinline)) void menu_update_banner(GLuint fbo, const Layout *l);
static __attribute__((noinline)) void ui_osd_toast(const char *label, const char *value, int kind, int duration_ms);
static void menu_update_opened(void);   /* menu.c */
static __attribute__((noinline)) void ui_osd_draw(const Layout *l);
static __attribute__((noinline)) void ui_draw_prewarm_card(SDL_Window *target, int ww, int wh, int done, int total);
static __attribute__((noinline)) int plat_fullscreen_toggle(int scancode_to_suppress);
static void plat_single_screen_flip(void);
static unsigned g_title_rb_frame;
static int g_title_hint_drawn;   /* the tick's first composite drew the hint (g_comp_repeat draws it again) */
static __attribute__((noinline)) void title_composite(const Layout *l) {
    extern long g_plat_frames;
    if (g_comp_repeat) {   /* frame_rate 120, the tick's second composite: what the first one drew, nothing read */
        if (g_title_hint_drawn && l->visible[SCREEN_TOP])
            menu_title_hint(l->ww, l->wh, l->r[SCREEN_TOP].x, l->r[SCREEN_TOP].y, l->r[SCREEN_TOP].w, l->r[SCREEN_TOP].h);
        return;
    }
    g_title_hint_drawn = 0;
    Readback *rb = &g_rb[RB_TITLE];
    if (g_menu_overlay || !plat_single_screen_active() || g_layout_cfg.show_bottom || g_ss_front || !at_title()) {
        g_title_prompt = 0; g_title_pending = 0;
        rb_cancel(rb);
        return;
    }
    const Target *bt = &screens[SCREEN_BOTTOM];
    int w = bt->w, h = bt->h;
    /* readback (Readback): [0] file list parchment, [4] the same lower down, [8] the "Press A" block */
    int rw = 60 * w / 320 > 0 ? 60 * w / 320 : 1, rh = 14 * h / 240 > 0 ? 14 * h / 240 : 1;
    if (w > 0 && h > 0 && g_title_rb_frame++ % 6 == 0 && rb_begin(rb, (size_t)(2 + rw * rh) * 4, 0)) {
        glBindFramebuffer(0x8CA8 /* GL_READ_FRAMEBUFFER */, bt->fbo);
        rb_px(rb, 0, 160 * w / 320, h - 1 - 70 * h / 240, 1, 1);    /* file list: parchment */
        rb_px(rb, 4, 160 * w / 320, h - 1 - 130 * h / 240, 1, 1);
        rb_px(rb, 8, 130 * w / 320, h - 1 - 127 * h / 240, rw, rh);   /* the orange "Press A" text, centre of the screen */
        glBindFramebuffer(0x8CA8 /* GL_READ_FRAMEBUFFER */, 0);
        rb_end(rb);
    }
    const uint8_t *px = w > 0 && h > 0 ? rb_poll(rb, NULL) : NULL;   /* a sample read 0-3 frames ago */
    if (px) {
        const uint8_t *pa = px, *pb = px + 4, *reg = px + 8;
        int orange = 0;
        for (int k = 0; k < rw * rh; k++) if (reg[k * 4] > 190 && reg[k * 4 + 1] > 50 && reg[k * 4 + 1] < 150 && reg[k * 4 + 2] < 70) orange++;
        int list = pa[0] > 150 && pa[1] > 120 && pa[2] < 130 && pb[0] > 150 && pb[1] > 120 && pb[2] < 130;
        g_title_prompt = orange >= 8 && !list;
        if (g_title_pending && list) {   /* the file list is up: show it */
            g_title_pending = 0;
            plat_single_screen_flip();
            g_ss_front = 1;
            return;
        }
        if (g_title_pending && g_plat_frames - g_title_pending > 900) {   /* 15 s and no list */
            g_title_pending = 0;
            if (!g_title_prompt) { plat_single_screen_flip(); g_ss_front = 1; return; }   /* prompt not recognised: do not leave the player stuck */
        }
    }
    if (g_title_prompt && (!g_title_pending || g_plat_frames - g_title_pending > 180) && l->visible[SCREEN_TOP]) {
        menu_title_hint(l->ww, l->wh, l->r[SCREEN_TOP].x, l->r[SCREEN_TOP].y, l->r[SCREEN_TOP].w, l->r[SCREEN_TOP].h);
        g_title_hint_drawn = 1;
    }
}

/* ---- Corner item icons (single-screen mode) ----
 * The game shows the equipped X / Y / B items on the bottom screen, which is hidden in this mode.
 * During play they are copied to the top screen as small round icons, left of the A-button prompt.
 * Setting: ss_items, Esc > Screens > Corner X/Y/B HUD items. */
static GLuint icon_prog;
static GLint icon_src_loc = -1, icon_rect_loc = -1, icon_pic_loc = -1;   /* looked up once, with icon_prog */
static const char *ICON_FS =
    "#version 330 core\n"
    "in vec2 uv; out vec4 o; uniform sampler2D tex; uniform vec4 src;\n" PIC_GLSL
    "void main(){ float a = clamp((1.0 - length(uv * 2.0 - 1.0)) * 10.0, 0.0, 1.0); if (a <= 0.0) discard;\n"
    "  o = vec4(pic_adjust(texture(tex, src.xy + uv * src.zw).rgb), a); }\n";
/* Where a slot is on the bottom screen (3DS pixels, y down): the slot, then its button-letter badge. */
typedef struct { float cx, cy, r, lx, ly, lr; } ItemSlot;
static const ItemSlot item_slots[3] = {
    {289, 72, 25, 265, 49, 8},     /* X */
    {289, 137, 25, 265, 113, 8},   /* Y */
    {299, 191, 14, 286, 179, 6},   /* B */
};

/* source circle (cx, cy, r) of the bottom screen -> window circle centre (x, y) (window pixels, y down), radius rd */
static void icon_disc(const Layout *l, float cx, float cy, float r, float x, float y, float rd) {
    float src[4] = {(cx - r) / 320.0f, 1.0f - (cy + r) / 240.0f, 2 * r / 320.0f, 2 * r / 240.0f};
    float rect[4] = {(x - rd) / l->ww * 2 - 1, 1 - (y + rd) / l->wh * 2, 2 * rd / l->ww * 2, 2 * rd / l->wh * 2};
    glUniform4fv(icon_src_loc, 1, src);
    glUniform4fv(icon_rect_loc, 1, rect);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

/* the block inside item slot i's ring that items_composite reads (bottom-screen target pixels, GL rows up) */
static void item_region(const Target *bt, int i, int *x0, int *y0, int *w, int *h) {
    const ItemSlot *s = &item_slots[i];
    float rr = s->r * 0.7f;   /* inside the ring */
    *x0 = (int)((s->cx - rr) * bt->w / 320), *y0 = bt->h - (int)((s->cy + rr) * bt->h / 240);
    *w = (int)(2 * rr * bt->w / 320), *h = (int)(2 * rr * bt->h / 240);
}

static int g_items_have[3];        /* slot holds an item */
static unsigned g_items_rb_frame;

/* The ZL / ZR item strip is open. */
__attribute__((weak)) int albw_strip_active(void) { return 0; }

static int g_items_drawn;   /* the tick's first composite drew the icons (g_comp_repeat draws them again) */
/* the icons of the slots g_items_have marks, in the top screen's corner */
static void items_draw(GLuint fbo, const Layout *l) {
    Target *bt = &screens[SCREEN_BOTTOM];
    const LayoutRect *r = &l->r[SCREEN_TOP];
    float u = r->h / 240.0f, k = 0.7f * u;   /* window pixels per 3DS pixel; the icons' scale */
    float right = r->x + r->w - 72 * u, base = r->y + r->h - 5 * u;   /* left of the A prompt, 5 px above the bottom */
    float cx[3], cy[3];
    cx[2] = right - item_slots[2].r * k, cy[2] = base - item_slots[2].r * k;
    cx[1] = cx[2] - (item_slots[2].r + 4 + item_slots[1].r) * k, cy[1] = base - item_slots[1].r * k;
    cx[0] = cx[1] - (item_slots[1].r + 4 + item_slots[0].r) * k, cy[0] = base - item_slots[0].r * k;
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(icon_prog);
    pic_uniform(icon_pic_loc);
    glBindVertexArray(blit_vao);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, bt->color);
    target_filter(bt, GL_LINEAR);
    for (int i = 0; i < 3; i++) {
        if (!g_items_have[i]) continue;
        const ItemSlot *s = &item_slots[i];
        icon_disc(l, s->cx, s->cy, s->r, cx[i], cy[i], s->r * k);
        icon_disc(l, s->lx, s->ly, s->lr, cx[i] + (s->lx - s->cx) * k, cy[i] + (s->ly - s->cy) * k, s->lr * k);
    }
    glDisable(GL_BLEND);
    glUseProgram(blit_prog);
}

/* A text box covered the corner in this frame or the last one. After a save state is loaded the mark can
 * be ahead of the frame counter; that one is old and ignored. */
static int items_under_text_box(void) {
    extern long albw_ui_corner_frame, g_plat_frames;   /* sdk/lyt.c */
    long since = g_plat_frames - albw_ui_corner_frame;
    return since == 0 || since == 1;
}

static int items_hidden(const Layout *l) {
    if (!plat_single_screen_active() || !g_layout_cfg.ss_items) return 1;
    if (!l->visible[SCREEN_TOP]) return 1;
    if (g_layout_cfg.show_bottom || g_ss_front) return 1;   /* the bottom screen itself is up */
    if (g_menu_overlay || albw_strip_active()) return 1;    /* a menu is open */
    if (g_not_playing) return 1;
    return items_under_text_box();
}

static void items_reset(Readback *rb) {
    memset(g_items_have, 0, sizeof g_items_have);
    g_items_rb_frame = 0;
    rb_cancel(rb);
}

static int items_prepare_program(void) {
    if (icon_prog) return 1;
    icon_prog = gl_program(BLIT_VS, ICON_FS);
    if (!icon_prog) return 0;
    icon_src_loc = glGetUniformLocation(icon_prog, "src");
    icon_rect_loc = glGetUniformLocation(icon_prog, "rect");
    icon_pic_loc = glGetUniformLocation(icon_prog, "pic");
    return 1;
}

/* Ask for the pixels inside the three slots, one block after the other. */
static void items_request_pixels(Readback *rb, const Target *bt, GLuint fbo) {
    int x, y, w, h;
    size_t bytes = 0, off = 0;
    for (int i = 0; i < 3; i++) {
        item_region(bt, i, &x, &y, &w, &h);
        if (w > 0 && h > 0) bytes += (size_t)w * h * 4;
    }
    if (!rb_begin(rb, bytes, 0)) return;
    glBindFramebuffer(0x8CA8 /* GL_READ_FRAMEBUFFER */, bt->fbo);
    for (int i = 0; i < 3; i++) {
        item_region(bt, i, &x, &y, &w, &h);
        if (w <= 0 || h <= 0) continue;
        rb_px(rb, off, x, y, w, h);
        off += (size_t)w * h * 4;
    }
    rb_end(rb);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
}

/* An item picture has contrast; an empty slot is one flat colour. The game dims the whole bottom screen
 * during dialogue, so a slot with no bright pixel does not count either. */
static int item_in_pixels(const uint8_t *px, int w, int h) {
    double sum = 0, squares = 0;
    int n = 0, peak = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float dx = (x + 0.5f) / w * 2 - 1, dy = (y + 0.5f) / h * 2 - 1;
            if (dx * dx + dy * dy > 1) continue;   /* outside the round slot */
            const uint8_t *q = px + ((size_t)y * w + x) * 4;
            for (int c = 0; c < 3; c++)
                if (q[c] > peak) peak = q[c];
            double v = (q[0] + q[1] + q[2]) / 3.0;
            sum += v;
            squares += v * v;
            n++;
        }
    if (!n) return 0;
    double mean = sum / n, variance = squares / n - mean * mean;
    return peak >= 128 && variance > 12.0 * 12.0;
}

static void items_read_pixels(const uint8_t *px, const Target *bt) {
    for (int i = 0; i < 3; i++) {
        int x, y, w, h;
        item_region(bt, i, &x, &y, &w, &h);
        g_items_have[i] = 0;
        if (w <= 0 || h <= 0) continue;
        g_items_have[i] = item_in_pixels(px, w, h);
        px += (size_t)w * h * 4;
    }
}

static void items_composite(GLuint fbo, const Layout *l) {
    if (g_comp_repeat) {   /* 120 Hz: the second picture of a tick repeats the first */
        if (g_items_drawn) items_draw(fbo, l);
        return;
    }
    g_items_drawn = 0;
    Readback *rb = &g_rb[RB_ITEMS];
    const Target *bt = &screens[SCREEN_BOTTOM];
    if (items_hidden(l) || bt->w <= 0 || bt->h <= 0) {
        items_reset(rb);
        return;
    }
    if (!items_prepare_program()) return;

    if (g_items_rb_frame++ % 6 == 0) items_request_pixels(rb, bt, fbo);
    const uint8_t *px = rb_poll(rb, NULL);   /* arrives up to 3 frames later */
    if (px) items_read_pixels(px, bt);

    if (!g_items_have[0] && !g_items_have[1] && !g_items_have[2]) return;
    g_items_drawn = 1;
    items_draw(fbo, l);
}

/* Single-screen mode, top screen up: the opening's "Skip" button (a grey pill alone in the middle of an
 * otherwise black bottom screen, 3DS pixels x 94..226, y 103..137) is not shown, and flipping to the bottom screen
 * replaced the whole cutscene with black (user). While the game shows it, only the button is drawn at the bottom of
 * the top screen (the black around it left out); clicking it taps it (plat_poll: skip_input). */
static GLuint skip_prog;
static GLint skip_src_loc = -1, skip_rect_loc = -1, skip_pic_loc = -1;   /* looked up once, with skip_prog */
static const char *SKIP_FS =
    "#version 330 core\n"
    "in vec2 uv; out vec4 o; uniform sampler2D tex; uniform vec4 src;\n" PIC_GLSL
    "void main(){ vec3 c = texture(tex, src.xy + uv * src.zw).rgb;\n"
    /* capsule of the pill in source 3DS pixels (the source rect is SKIP_X0..X1 x SKIP_Y0..Y1, uv.y up) */
    "  vec2 p = vec2(88.0 + uv.x * 144.0, 144.0 - uv.y * 48.0);\n"
    "  vec2 q = vec2(clamp(p.x, 111.0, 209.0), 120.0);\n"
    "  float inside = clamp((17.5 - length(p - q)) * 1.5, 0.0, 1.0);\n"
    "  float a = max(inside, clamp(max(c.r, max(c.g, c.b)) * 2.5, 0.0, 1.0));\n"   /* the glow fades into the scene */
    "  if (a <= 0.0) discard; o = vec4(pic_adjust(c), a); }\n";
enum { SKIP_X0 = 88, SKIP_Y0 = 96, SKIP_W = 144, SKIP_H = 48 };   /* source rect on the bottom screen (3DS px, y down) */
static int g_skip_shown;          /* the button is drawn this frame */
static float g_skip_win[4];       /* where: window pixels x, y, w, h */
static int g_skip_tap;            /* frames left of a mouse tap */

/* the readback's probes (Readback, 4 bytes each): 8 that must be dark, the white rim above (10) and below (10)
 * the pill's middle, its fill */
enum { SKIP_P_DARK = 0, SKIP_P_TOP = 8, SKIP_P_BOT = 18, SKIP_P_FILL = 28, SKIP_PROBES = 29 };
static void skip_px(Readback *rb, const Target *bt, int probe, int x, int y) {   /* one bottom-screen pixel, 3DS coordinates */
    rb_px(rb, (size_t)probe * 4, x * bt->w / 320, bt->h - 1 - y * bt->h / 240, 1, 1);
}
static int skip_lum(const uint8_t *px, int probe) {
    const uint8_t *q = px + probe * 4;
    return (q[0] + q[1] + q[2]) / 3;
}

static int g_skip_seen;
static unsigned g_skip_rb_frame;

/* the pill at the bottom of the top screen (skip_prog made) */
static void skip_draw(GLuint fbo, const Layout *l) {
    Target *bt = &screens[SCREEN_BOTTOM];
    const LayoutRect *r = &l->r[SCREEN_TOP];
    float u = r->h / 240.0f * 0.75f;   /* three quarters of its size on the 3DS */
    float w = SKIP_W * u, h = SKIP_H * u;
    float x = r->x + (r->w - w) * 0.5f, y = r->y + r->h - h - 4 * u;   /* bottom centre (the hearts are at the top) */
    g_skip_win[0] = x, g_skip_win[1] = y, g_skip_win[2] = w, g_skip_win[3] = h;
    float src[4] = {SKIP_X0 / 320.0f, 1.0f - (SKIP_Y0 + SKIP_H) / 240.0f, SKIP_W / 320.0f, SKIP_H / 240.0f};
    float rect[4] = {x / l->ww * 2 - 1, 1 - (y + h) / l->wh * 2, w / l->ww * 2, h / l->wh * 2};
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(skip_prog);
    pic_uniform(skip_pic_loc);
    glBindVertexArray(blit_vao);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, bt->color);
    target_filter(bt, GL_LINEAR);
    glUniform4fv(skip_src_loc, 1, src);
    glUniform4fv(skip_rect_loc, 1, rect);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDisable(GL_BLEND);
    glUseProgram(blit_prog);
}

static void skip_composite(GLuint fbo, const Layout *l) {
    if (g_comp_repeat) {   /* frame_rate 120, the tick's second composite: what the first one drew, nothing read */
        if (g_skip_shown && skip_prog) skip_draw(fbo, l);
        return;
    }
    Readback *rb = &g_rb[RB_SKIP];
    if (g_menu_overlay || !plat_single_screen_active() || g_layout_cfg.show_bottom || g_ss_front || !l->visible[SCREEN_TOP] || at_title()) {
        g_skip_shown = 0;
        g_skip_seen = 0;
        rb_cancel(rb);
        return;
    }
    Target *bt = &screens[SCREEN_BOTTOM];
    if (bt->w <= 0 || bt->h <= 0) { g_skip_shown = 0; g_skip_seen = 0; rb_cancel(rb); return; }
    /* the bottom screen: black everywhere but the pill, white rim above and below its middle */
    static const short dark[][2] = {{160, 40}, {160, 200}, {30, 120}, {290, 120}, {20, 20}, {300, 220}, {60, 60}, {260, 180}};
    if (g_skip_rb_frame++ % 6 == 0 && rb_begin(rb, SKIP_PROBES * 4, 0)) {
        glBindFramebuffer(0x8CA8 /* GL_READ_FRAMEBUFFER */, bt->fbo);
        for (int i = 0; i < 8; i++) skip_px(rb, bt, SKIP_P_DARK + i, dark[i][0], dark[i][1]);
        for (int k = 0; k < 10; k++) skip_px(rb, bt, SKIP_P_TOP + k, 135, 99 + k);
        for (int k = 0; k < 10; k++) skip_px(rb, bt, SKIP_P_BOT + k, 135, 132 + k);
        skip_px(rb, bt, SKIP_P_FILL, 120, 122);
        rb_end(rb);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    }
    const uint8_t *px = rb_poll(rb, NULL);   /* a sample read 0-3 frames ago */
    if (px) {
        int ok = 1;
        for (int i = 0; i < 8 && ok; i++) ok = skip_lum(px, SKIP_P_DARK + i) < 12;
        int top = 0, bot = 0;
        for (int k = 0; ok && k < 10; k++) { int v = skip_lum(px, SKIP_P_TOP + k); if (v > top) top = v; }
        for (int k = 0; ok && k < 10; k++) { int v = skip_lum(px, SKIP_P_BOT + k); if (v > bot) bot = v; }
        int fill = ok ? skip_lum(px, SKIP_P_FILL) : 0;
        g_skip_seen = ok && top > 140 && bot > 140 && fill > 15 && fill < 110;
    }
    g_skip_shown = g_skip_seen;
    if (!g_skip_seen) return;
    if (!skip_prog) {
        skip_prog = gl_program(BLIT_VS, SKIP_FS);
        if (!skip_prog) { g_skip_shown = 0; return; }
        skip_src_loc = glGetUniformLocation(skip_prog, "src");
        skip_rect_loc = glGetUniformLocation(skip_prog, "rect");
        skip_pic_loc = glGetUniformLocation(skip_prog, "pic");
    }
    skip_draw(fbo, l);
}

/* The game wants a press and a release on the opening Skip button. */
static void skip_input(SDL_MouseButtonFlags mb, float mx, float my) {
    static int mouse_prev;
    int click = (mb & SDL_BUTTON_LMASK) != 0;
    if (g_skip_shown && !g_separate) {
        float pd = SDL_GetWindowPixelDensity(win), px = mx * pd, py = my * pd;
        int on = px >= g_skip_win[0] && px < g_skip_win[0] + g_skip_win[2] && py >= g_skip_win[1] && py < g_skip_win[1] + g_skip_win[3];
        if (click && !mouse_prev && on && !g_skip_tap) g_skip_tap = 6;
    }
    mouse_prev = click;
    if (g_skip_tap > 0) {
        g_skip_tap--;
        if (g_skip_tap > 0) { in.touch = 1; in.touch_x = 160; in.touch_y = 120; }   /* the last frame: released */
    }
}

static void plat_single_screen_set(int on) {
    g_layout_cfg.single_screen = on != 0;
    g_layout_cfg.show_bottom = 0;
    g_ss_front = 0;
    if (on) {
        /* always one window: join separate windows (not saved: turning the mode off restores
         * them) and size it for one screen */
        if (g_separate) plat_set_windows(0, 0);
        if (!(SDL_GetWindowFlags(win) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN))) {
            int tw, th;
            plat_separate_size(SCREEN_TOP, &tw, &th);
            plat_set_size_restored(win, tw, th);
        }
    } else if (g_layout_cfg.separate && !g_separate) {
        plat_set_windows(1, 0);
    } else if (!g_separate && !(SDL_GetWindowFlags(win) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN))) {
        plat_set_size_restored(win, g_joined_w, g_joined_h);
    }
    plat_windows_visibility();
    plat_layout_changed();
    fprintf(stderr, "layout: single-screen mode %s\n", on ? "on (Tab / right-stick click: bottom menu)" : "off");
}
/* widescreen (layout.cfg widescreen, F10, Esc menu > Display): a 16:9 top screen. The renderer
 * draws the top screen LAYOUT_WIDE_TOP_W wide and the game widens its projections to match
 * (render.c albw_ws_factor): more of the world at the sides, nothing stretched. */
static int g_ws_pending;   /* 1 off, 2 on: applied between frames (plat_frame_end_hook) */
static int plat_widescreen_effective(void) { return g_ws_pending ? (g_ws_pending == 2) : g_layout_cfg.widescreen; }
static void plat_widescreen_apply(int on);
static void plat_widescreen_set(int on) {
    g_ws_pending = on ? 2 : 1;
    if (!render_ready()) { g_ws_pending = 0; plat_widescreen_apply(on); }
}
/* fullscreen (layout.cfg fullscreen, Esc > Display, F11 / Alt+Enter): persisted across boots; noinline for menu_activate */
static __attribute__((noinline)) void plat_fullscreen_set(int on) {
    g_layout_cfg.fullscreen = on ? 1 : 0;
    if (win) SDL_SetWindowFullscreen(win, on != 0);
    plat_layout_changed();
}
static __attribute__((noinline)) int plat_fullscreen_toggle(int scancode_to_suppress) {
    if (scancode_to_suppress > 0) input_suppress_scancode_until_release(scancode_to_suppress);
#ifdef ALBW_ANDROID
    return 0;
#else
    if (!win || g_gamescope || g_layout_edit.mode != LAYOUT_EDIT_NONE) return 0;
    if (g_separate && !layout_separate_visible(&g_layout_cfg, SCREEN_TOP)) return 0;
    int on = !(SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN);
    plat_fullscreen_set(on);
    ui_osd_toast("Fullscreen", on ? "On" : "Off", on ? 1 : 0, 1600);
    return 1;
#endif
}
/* zoom out (layout.cfg zoom, Esc menu > Display, PageUp / PageDown, Ctrl + mouse wheel): the game builds its
 * top-screen projections for a wider view (gameplay/view_projection.c) */
static float g_view_zoom = 1.0f;   /* the value in use; follows the setting between frames */
float albw_view_zoom(void) { return g_view_zoom; }
static int g_zoom_preview_active;  /* Display > Zoom live in-game preview mode */
static int plat_zoom_set(int percent) {
    if (percent < LAYOUT_ZOOM_MIN) percent = LAYOUT_ZOOM_MIN;
    if (percent > LAYOUT_ZOOM_MAX) percent = LAYOUT_ZOOM_MAX;
    if (percent == g_layout_cfg.zoom) return 0;
    g_layout_cfg.zoom = percent;
    plat_layout_changed();
    fprintf(stderr, "layout: zoom %d %%\n", percent);
    return 1;
}
static void plat_zoom_key(int step) {
    plat_zoom_set(g_layout_cfg.zoom + step);
    if (!g_zoom_preview_active) {
        char zbuf[16];
        snprintf(zbuf, sizeof zbuf, "%d%%", g_layout_cfg.zoom);
        ui_osd_toast("Zoom", zbuf, 0, 1500);
    }
}
/* render.c render_frame_end: after the present, before the next frame's game update builds its
 * projections (pumping events can happen mid-frame) */
void albw_neighbour_terrain_frame(void) __attribute__((weak));   /* runtime/neighbour_terrain.c */
void plat_frame_end_hook(void) {
    float z = (float)g_layout_cfg.zoom / 100.0f;
    if (z != g_view_zoom) interp_note_cfg_event(INTERP_CFG_ZOOM);   /* projections change from the next frame */
    g_view_zoom = z;
    /* zoom-out: load / drop / hide the terrain of the areas around the current one
     * (native/NEIGHBOUR_TERRAIN.md); between two game frames, like the save states */
    if (albw_neighbour_terrain_frame) albw_neighbour_terrain_frame();
    if (!g_ws_pending) return;
    int on = g_ws_pending == 2;
    g_ws_pending = 0;
    if (on != g_layout_cfg.widescreen) plat_widescreen_apply(on);
}
static void plat_widescreen_apply(int on) {
    g_layout_cfg.widescreen = on != 0;
    int old_w = TOP_W;
    int w = on ? LAYOUT_WIDE_TOP_W : 400;
    layout_set_top_w(w);
    render_set_widescreen(w);
    Target *t = &screens[SCREEN_TOP];
    glDeleteFramebuffers(1, &t->fbo);
    glDeleteRenderbuffers(1, &t->depth);
    glDeleteTextures(1, &t->color);
    target_init(t, TOP_W * cfg.render_scale, SCREEN_H * cfg.render_scale);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    g_joined_w = TOP_W * cfg.scale;
    SDL_Window *tw = win;   /* the top screen's window in both modes */
    if (!(SDL_GetWindowFlags(tw) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN))) {
        int ww, wh;
        if (g_separate || g_layout_cfg.single_screen) {
            /* keep the user's window size, only widened / narrowed with the screen */
            LayoutWindowGeom *gw = &g_layout_cfg.window[SCREEN_TOP];
            if (gw->has_size) gw->w = (int)((long)gw->w * w / old_w);
            plat_separate_size(SCREEN_TOP, &ww, &wh);
            if (!(g_layout_cfg.single_screen && g_layout_cfg.show_bottom))   /* bottom shown: its size stays */
                plat_set_size_restored(tw, ww, wh);
        } else {
            plat_set_size_restored(tw, g_joined_w, g_joined_h);
        }
    }
    plat_layout_changed();
    fprintf(stderr, "layout: widescreen %s (top screen %dx240)\n", on ? "on" : "off", w);
}
/* Esc > File > Reset game: like the console's reset, the game starts over from the boot (what was
 * not saved in game is lost; save files and save states stay). Two presses within 3 s. The
 * process restarts itself (same arguments, environment and working directory): a clean boot,
 * nothing of the running game's memory or threads carried over. */
extern char **albw_argv;
static uint64_t g_reset_armed_ns;
static int plat_reset_armed(void) { return g_reset_armed_ns && plat_ticks_ns() - g_reset_armed_ns < 3000000000ull; }
static void route_saveset(const char *name);   /* menu.c */
static void plat_restart(void) {
    fprintf(stderr, "menu: restarting\n");
    fflush(NULL);
    plat_shutdown();
#ifdef ALBW_ANDROID
    {   /* the activity's albwRestart (packaging/android/java): another process ends this one and
         * starts the game again; wait for it */
        JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
        jobject act = (jobject)SDL_GetAndroidActivity();
        jclass cls = env && act ? (*env)->GetObjectClass(env, act) : NULL;
        jmethodID m = cls ? (*env)->GetMethodID(env, cls, "albwRestart", "()V") : NULL;
        if (m) {
            (*env)->CallVoidMethod(env, act, m);
            for (int i = 0; i < 100; i++) SDL_Delay(100);
        }
        fprintf(stderr, "menu: restart failed: start the game again\n");
        _exit(0);
    }
#endif
    const char *exe = getenv("ALBW_EXE");
    if (exe && *exe) {   /* started through a bundled loader (/proc/self/exe): the loader again, then the program */
        int argc = 0;
        while (albw_argv[argc]) argc++;
        char **av = calloc((size_t)argc + 2, sizeof *av);
        if (av) {
            av[0] = "/proc/self/exe";
            av[1] = (char *)exe;
            for (int i = 1; i < argc; i++) av[i + 1] = albw_argv[i];
            execv("/proc/self/exe", av);
        }
    } else
        execv("/proc/self/exe", albw_argv);
    fprintf(stderr, "menu: restart failed (%s)\n", strerror(errno));
    _exit(1);
}
static void plat_reset_press(void) {
    if (!plat_reset_armed()) { g_reset_armed_ns = plat_ticks_ns(); return; }
    fprintf(stderr, "menu: reset game\n");
    plat_restart();
}
/* ALBW_SSFLIP_BLOCK_BEGIN: ss_screen_flips up to ALBW_SSFLIP_BLOCK_END builds on its own (ss_flip_test.c).
 * Single-screen mode, SCREEN (Tab / right-stick click) pressed: 1 when it flips the shown screen. */
static int ss_screen_flips(int title_ui, int paused, int show_bottom, int ss_front, int overlay) {
    if (paused) return 0;
    if (title_ui) return 1;
    /* Past the title SCREEN opens the bottom menu (albw_menu_input). A bottom screen shown by hand
     * (Tab at the title, the Esc menu's preview) goes back to the top first, else nothing would; the
     * file-select switch (ss_front) returns by itself, and an open bottom menu takes SCREEN to close. */
    return show_bottom && !ss_front && !overlay;
}
/* ALBW_SSFLIP_BLOCK_END */
static void plat_single_screen_flip(void) {
    if (!plat_single_screen_active()) return;
    g_layout_cfg.show_bottom ^= 1;
    g_ss_front = 0;   /* a manual flip takes over from the file-select switch */
    extern long g_plat_frames;
    if (getenv("ALBW_SEL_TRACE")) fprintf(stderr, "selector: f=%ld single-screen shows the %s screen\n", g_plat_frames, g_layout_cfg.show_bottom ? "bottom" : "top");
    plat_windows_visibility();
    plat_layout_update();
    plat_layout_title();
}

static void plat_layout_cursor(int which) {
    static const SDL_SystemCursor ids[4] = {SDL_SYSTEM_CURSOR_DEFAULT, SDL_SYSTEM_CURSOR_MOVE,
                                            SDL_SYSTEM_CURSOR_NWSE_RESIZE, SDL_SYSTEM_CURSOR_NESW_RESIZE};
    if (!g_layout_cursor[which]) g_layout_cursor[which] = SDL_CreateSystemCursor(ids[which]);
    if (g_layout_cursor[which]) SDL_SetCursor(g_layout_cursor[which]);
}

/* ALBW_MKDIRS_BLOCK_BEGIN: plat_mkdirs up to ALBW_MKDIRS_BLOCK_END builds on its own (mkdirs_test.c) */
/* mkdir -p without a shell: every level of dir, then a check that it is a folder. Each mkdir's error is
 * ignored ("exists" reads differently through the Windows loader); stat decides. Not system("mkdir -p"):
 * a quote in the path broke it, and the Windows loader had to parse that exact command. 0 = ok.
 * '\\' separates and a bare drive ("C:") is skipped only in the Windows build: on POSIX both ':' and '\\'
 * are ordinary name bytes. Mode 0777: the umask decides, as it did for mkdir -p. */
#ifdef ALBW_WINDOWS
#define PLAT_DIRSEP(c) ((c) == '/' || (c) == '\\')
#else
#define PLAT_DIRSEP(c) ((c) == '/')
#endif
static int plat_mkdirs(const char *dir) {
    char d[600];
    if (snprintf(d, sizeof d, "%s", dir) >= (int)sizeof d || !d[0]) return -1;
    /* no trailing separator: MSVCRT's stat (the Windows loader's) answers ENOENT for "C:/dir/". The root
       ("/") and a drive root ("C:/", not "C:": that is the drive's current folder) keep theirs */
    size_t n = strlen(d);
    while (n > 1 && PLAT_DIRSEP(d[n - 1])
#ifdef ALBW_WINDOWS
           && !(n == 3 && d[1] == ':')
#endif
          )
        d[--n] = 0;
    for (char *p = d + 1; *p; p++)
        if (PLAT_DIRSEP(*p)) {
            char c = *p;
            *p = 0;
#ifdef ALBW_WINDOWS
            if (!(p == d + 2 && d[1] == ':'))   /* not a bare drive ("C:") */
#endif
                (void)mkdir(d, 0777);
            *p = c;
        }
    (void)mkdir(d, 0777);
    struct stat st;
    /* EOVERFLOW: it is there, but the 32-bit build's stat cannot report a 64-bit inode number (XFS inode64);
       opening the screenshot file decides */
    if (stat(d, &st) != 0) return errno == EOVERFLOW ? 0 : -1;
    return S_ISDIR(st.st_mode) ? 0 : -1;
}

/* the screenshot folder: $XDG_DATA_HOME/albw-port/screenshots, else ~/.local/share/albw-port/screenshots.
   0 = ok, -1 = it does not fit in n (an error, not a cut-off folder) */
static int plat_shot_dir(char *dir, size_t n, const char *xdg, const char *home) {
    int len = xdg && *xdg ? snprintf(dir, n, "%s/albw-port/screenshots", xdg)
                          : snprintf(dir, n, "%s/.local/share/albw-port/screenshots", home ? home : ".");
    return len < 0 || (size_t)len >= n ? -1 : 0;
}
/* ALBW_MKDIRS_BLOCK_END */

/* F12: save both screens (the last finished frame) to ~/.local/share/albw-port/screenshots/
 * shot_<time>_top.ppm / _bottom.ppm. Kept out of plat_end_frame (save states record its code).
 * Returns bitmask of saved screens: bit 0 = top, bit 1 = bottom. */
static int __attribute__((noinline)) plat_screenshot_now(void) {
    const char *home = getenv("HOME"), *xdg = getenv("XDG_DATA_HOME");
    char dir[600];
    if (plat_shot_dir(dir, sizeof dir, xdg, home) || plat_mkdirs(dir)) return 0;
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y%m%d_%H%M%S", &tmv);
    int saved = 0;
    for (int i = 0; i < 2; i++) {
        Target *t = &screens[i];
        if (t->w <= 0 || t->h <= 0 || !t->fbo) continue;
        unsigned char *px = malloc((size_t)t->w * t->h * 4);
        if (!px) continue;
        glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
        glReadPixels(0, 0, t->w, t->h, 0x1908 /*GL_RGBA*/, 0x1401 /*GL_UNSIGNED_BYTE*/, px);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        char path[760];
        snprintf(path, sizeof path, "%s/shot_%s_%s.ppm", dir, stamp, i ? "bottom" : "top");
        FILE *f = fopen(path, "wb");
        if (f) {
            fprintf(f, "P6\n%d %d\n255\n", t->w, t->h);
            for (int y = t->h - 1; y >= 0; y--)
                for (int x = 0; x < t->w; x++) fwrite(px + ((size_t)y * t->w + x) * 4, 1, 3, f);
            int ok = !ferror(f);
            if (fclose(f) != 0) ok = 0;
            if (ok) {
                saved |= (1 << i);
                fprintf(stderr, "screenshot: %s\n", path);
            }
        }
        free(px);
    }
    return saved;
}

/* Layout keys and mouse editing. Returns 1 if the event was consumed (not passed to the game). */
static int plat_layout_event(const SDL_Event *e) {
    float pd = SDL_GetWindowPixelDensity(win);
    SDL_Keymod mod = SDL_GetModState();
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN: {
        int alt = (mod & SDL_KMOD_ALT) != 0;
        int ctrl_gui = (mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
        if (alt && !ctrl_gui && (e->key.key == SDLK_RETURN || e->key.key == SDLK_KP_ENTER)) {
            if (!e->key.repeat) plat_fullscreen_toggle((int)e->key.scancode);
            else input_suppress_scancode_until_release((int)e->key.scancode);
            return 1;
        }
        if (e->key.key == SDLK_F11 && !input_key_is_bound((int)e->key.scancode)) {
            if (!e->key.repeat) plat_fullscreen_toggle(0);
            return 1;
        }
        if (g_zoom_preview_active) {
            if (e->key.key == SDLK_LEFT || e->key.key == SDLK_RIGHT) {
                input_suppress_scancode_until_release((int)e->key.scancode);
                plat_zoom_key(e->key.key == SDLK_RIGHT ? 10 : -10);
                return 1;
            }
            if (e->key.key == SDLK_ESCAPE || e->key.key == SDLK_RETURN || e->key.key == SDLK_KP_ENTER) {
                input_suppress_scancode_until_release((int)e->key.scancode);
                if (!e->key.repeat) {
                    g_zoom_preview_active = 0;
                    g_menu_open = 1;
                }
                return 1;
            }
        }
        if (e->key.key == SDLK_F5) {
            if (!e->key.repeat) {
                if (g_layout_cfg.single_screen) plat_single_screen_set(0);   /* F5 leaves single-screen mode */
                else plat_set_windows(!g_separate, 1);
                ui_osd_toast("Windows", g_layout_cfg.single_screen ? "Single" : (g_separate ? "Two windows" : "Joined"), 0, 1600);
            }
            return 1;
        }
        if (e->key.key == SDLK_F6 || e->key.key == SDLK_F7) {   /* save / load state (current slot) */
            if (!e->key.repeat && albw_ss_request) albw_ss_request(e->key.key == SDLK_F6 ? 1 : 2, g_ss_slot);
            return 1;
        }
        if (e->key.key == SDLK_F8) {   /* next save-state slot (Shift: previous) */
            if (!e->key.repeat) {
                char sbuf[32];
                g_ss_slot = (g_ss_slot + ((mod & SDL_KMOD_SHIFT) ? SS_SLOTS_UI - 1 : 1)) % SS_SLOTS_UI;
                snprintf(sbuf, sizeof sbuf, "Slot %d", g_ss_slot + 1);
                ui_osd_toast("Save Slot", sbuf, 0, 1500);
                fprintf(stderr, "savestate: slot %d\n", g_ss_slot + 1);
            }
            return 1;
        }
        if (e->key.key == SDLK_F12) {   /* screenshot of both screens */
            if (!e->key.repeat) {
                int res = plat_screenshot_now();
                if (res == 3) ui_osd_toast("Screenshot", "Saved top & bottom", 1, 1800);
                else if (res == 1) ui_osd_toast("Screenshot", "Saved top only", 0, 1800);
                else if (res == 2) ui_osd_toast("Screenshot", "Saved bottom only", 0, 1800);
                else ui_osd_toast("Screenshot", "Save failed", 2, 1800);
            }
            return 1;
        }
        if (e->key.key == SDLK_F10) {   /* widescreen on / off */
            if (!e->key.repeat) {
                int on = !plat_widescreen_effective();
                plat_widescreen_set(on);
                ui_osd_toast("Widescreen", on ? "16:9 On" : "4:3 Off", on ? 1 : 0, 1600);
            }
            return 1;
        }
        if (e->key.key == SDLK_PAGEDOWN || e->key.key == SDLK_PAGEUP) {   /* zoom out / back in (a held key repeats) */
            plat_zoom_key(e->key.key == SDLK_PAGEDOWN ? 10 : -10);
            return 1;
        }
        if (e->key.key == SDLK_F9) {   /* single-screen mode on / off */
            if (!e->key.repeat) {
                plat_single_screen_set(!g_layout_cfg.single_screen);
                ui_osd_toast("Single-Screen", g_layout_cfg.single_screen ? "On" : "Off", g_layout_cfg.single_screen ? 1 : 0, 1600);
            }
            return 1;
        }
        if (e->key.key == SDLK_F2 && g_separate) {
            if (!e->key.repeat) {
                plat_separate_cycle((mod & SDL_KMOD_SHIFT) != 0);
                int t = layout_separate_visible(&g_layout_cfg, SCREEN_TOP);
                int b = layout_separate_visible(&g_layout_cfg, SCREEN_BOTTOM);
                ui_osd_toast("Windows", (t && b) ? "Both" : t ? "Top only" : "Bottom only", 0, 1500);
            }
            return 1;
        }
        if (e->key.key == SDLK_F2) {
            if (!e->key.repeat) {
                int n = LAYOUT_PRESET_COUNT, step = (mod & SDL_KMOD_SHIFT) ? n - 1 : 1;
                g_layout_cfg.preset = (g_layout_cfg.preset + step) % n;
                plat_layout_changed();
                ui_osd_toast("Layout", layout_preset_name(g_layout_cfg.preset), 0, 1500);
            }
            return 1;
        }
        if (e->key.key == SDLK_F3) {
            if (!e->key.repeat) {
                if (g_separate) plat_set_windows(0, 1);  /* the editor arranges the joined window */
                g_layout_editing = !g_layout_editing;
                plat_layout_update();
                if (g_layout_editing) {
                    layout_make_custom(&g_layout_cfg, &g_layout);
                    plat_qol_cursor_show();
                }
                layout_edit_end(&g_layout_edit);
                plat_layout_cursor(0);
                plat_layout_changed();
                ui_osd_toast("Layout Editor", g_layout_editing ? "On (drag screens)" : "Saved", g_layout_editing ? 0 : 1, 1800);
            }
            return 1;
        }
        if (e->key.key == SDLK_F4 && g_separate) {
            if (!e->key.repeat) {
                fprintf(stderr, "layout: F4 (swap) applies to the joined window (F5 joins)\n");
                ui_osd_toast("Swap Screens", "Join windows first (F5)", 0, 1600);
            }
            return 1;
        }
        if (e->key.key == SDLK_F4) {
            if (!e->key.repeat) {
                if (g_layout_cfg.preset == LAYOUT_CUSTOM) g_layout_cfg.custom_front ^= 1;
                else g_layout_cfg.swap ^= 1;
                plat_layout_changed();
                ui_osd_toast("Swap Screens", (g_layout_cfg.preset == LAYOUT_CUSTOM ? (g_layout_cfg.custom_front ? "Bottom front" : "Top front") : (g_layout_cfg.swap ? "Swapped" : "Default")), 0, 1500);
            }
            return 1;
        }
        if (e->key.key == SDLK_ESCAPE && g_layout_editing) {  /* leave the editor instead of quitting */
            g_layout_editing = 0;
            layout_edit_end(&g_layout_edit);
            plat_layout_cursor(0);
            plat_layout_changed();
            ui_osd_toast("Layout Editor", "Saved", 1, 1500);
            return 1;
        }
        return 0;
    }
    case SDL_EVENT_WINDOW_MOVED:
    case SDL_EVENT_WINDOW_RESIZED:
        plat_window_geom_event(e->window.windowID);
        return 0;
    case SDL_EVENT_WINDOW_DISPLAY_CHANGED:         /* vsync auto: the window went to another display, */
    case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:   /* or its refresh rate changed */
        plat_check_display_vsync();
        return 0;
    case SDL_EVENT_MOUSE_WHEEL:   /* Ctrl + wheel: zoom (without Ctrl: the layout editor, below) */
        if ((mod & SDL_KMOD_CTRL) && !g_layout_editing && e->wheel.y != 0) {
            plat_zoom_key(e->wheel.y < 0 ? 5 : -5);
            return 1;
        }
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        if (g_zoom_preview_active) {
            int btn = (int)e->gbutton.button;
            /* what the button means in the menus (Android maps a Nintendo-layout pad's face buttons:
             * input_menu_button), so it cancels with the button the HUD names (ui_draw.c); suppressed
             * by its physical number */
            int mb = input_menu_button(e->gbutton.which, btn);
            if (mb == SDL_GAMEPAD_BUTTON_DPAD_LEFT || mb == SDL_GAMEPAD_BUTTON_DPAD_RIGHT) {
                input_suppress_pad_button_until_release(btn);
                plat_zoom_key(mb == SDL_GAMEPAD_BUTTON_DPAD_RIGHT ? 10 : -10);
                return 1;
            }
            if (mb == SDL_GAMEPAD_BUTTON_EAST || mb == SDL_GAMEPAD_BUTTON_START ||
                mb == SDL_GAMEPAD_BUTTON_LEFT_STICK) {
                input_suppress_pad_button_until_release(btn);
                g_zoom_preview_active = 0;
                g_menu_open = 1;
                return 1;
            }
        }
        return 0;
    default:
        break;
    }
    if (g_separate) return 0;   /* the mouse only touches the bottom screen (plat_poll) */
    switch (e->type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e->button.button != SDL_BUTTON_LEFT && e->button.button != SDL_BUTTON_RIGHT) return g_layout_editing;
        if (!g_layout_editing && !(mod & SDL_KMOD_CTRL)) return 0;
        plat_layout_update();
        if (layout_edit_begin(&g_layout_edit, &g_layout_cfg, &g_layout, e->button.x * pd, e->button.y * pd, LAYOUT_HANDLE * pd,
                              e->button.button == SDL_BUTTON_RIGHT)) {
            plat_layout_title();
            return 1;
        }
        return g_layout_editing;
    case SDL_EVENT_MOUSE_MOTION:
        if (g_layout_edit.mode != LAYOUT_EDIT_NONE) {
            plat_layout_update();
            layout_edit_update(&g_layout_edit, &g_layout_cfg, &g_layout, e->motion.x * pd, e->motion.y * pd, (mod & SDL_KMOD_SHIFT) != 0,
                               (mod & SDL_KMOD_ALT) != 0);
            /* the composited rectangles move with the drag, not at mouse-up (plat_layout_changed): a frame retained
               before must not be shown in the new placement (#102). One atomic add */
            interp_note_cfg_event(INTERP_CFG_RESIZE);
            return 1;
        }
        if (g_layout_editing) {
            int s, c;
            plat_layout_update();
            int m = layout_edit_hit(&g_layout, e->motion.x * pd, e->motion.y * pd, LAYOUT_HANDLE * pd, &s, &c);
            plat_layout_cursor(m == LAYOUT_EDIT_RESIZE ? (c == 0 || c == 3 ? 2 : 3) : m == LAYOUT_EDIT_MOVE ? 1 : 0);
        }
        return 0;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (g_layout_edit.mode != LAYOUT_EDIT_NONE) {
            layout_edit_end(&g_layout_edit);
            plat_layout_changed();
            return 1;
        }
        return g_layout_editing;
    case SDL_EVENT_MOUSE_WHEEL:
        if (g_layout_editing && e->wheel.y != 0) {
            plat_layout_update();
            int s = layout_hit(&g_layout, e->wheel.mouse_x * pd, e->wheel.mouse_y * pd);
            if (s >= 0) {
                layout_edit_scale(&g_layout_cfg, &g_layout, s, e->wheel.y > 0 ? 1.1f : 1 / 1.1f);
                plat_layout_changed();
            }
            return 1;
        }
        return 0;
    default:
        return 0;
    }
}

/* editor overlay: outlines, corner handles and snap guides, drawn with scissored clears */
static void plat_layout_fill(int x, int y, int w, int h, float r, float g, float b) {
    if (w <= 0 || h <= 0) return;
    glScissor(x, g_layout.wh - (y + h), w, h);
    glClearColor(r, g, b, 1);
    glClear(GL_COLOR_BUFFER_BIT);
}

static void plat_layout_overlay(void) {
    float pd = SDL_GetWindowPixelDensity(win);
    int t = pd > 1.5f ? 3 : 2, hs = (int)(LAYOUT_HANDLE * pd);
    glEnable(GL_SCISSOR_TEST);
    for (int k = 0; k < 2; k++) {
        int s = g_layout.order[k];
        if (!g_layout.visible[s]) continue;
        int x = (int)g_layout.r[s].x, y = (int)g_layout.r[s].y, w = (int)g_layout.r[s].w, h = (int)g_layout.r[s].h;
        float cr = s ? 0.3f : 1.0f, cg = s ? 0.8f : 0.75f, cb = s ? 1.0f : 0.2f;  /* top amber, bottom blue */
        plat_layout_fill(x, y, w, t, cr, cg, cb);
        plat_layout_fill(x, y + h - t, w, t, cr, cg, cb);
        plat_layout_fill(x, y, t, h, cr, cg, cb);
        plat_layout_fill(x + w - t, y, t, h, cr, cg, cb);
        for (int c = 0; c < 4; c++)
            plat_layout_fill((c & 1 ? x + w : x) - hs / 2, (c & 2 ? y + h : y) - hs / 2, hs, hs, 1, 1, 1);
    }
    if (g_layout_edit.guide_x >= 0) plat_layout_fill((int)g_layout_edit.guide_x - 1, 0, 2, g_layout.wh, 1, 0.2f, 0.8f);
    if (g_layout_edit.guide_y >= 0) plat_layout_fill(0, (int)g_layout_edit.guide_y - 1, g_layout.ww, 2, 1, 0.2f, 0.8f);
    glDisable(GL_SCISSOR_TEST);
}

/* presented frames (plat_end_frame calls), the frame numbers of ALBW_SHOT and ALBW_PRESS */
long g_plat_frames; /* platform frame counter (also read by debug traces) */

/* ALBW_PRESS=<frame>:<button>[:<frames>][,...] (debug aid, headless runs): hold a 3DS button from
 * that presented frame on for <frames> frames (default 6). Buttons: A B X Y L R START SELECT UP
 * DOWN LEFT RIGHT; circle pad: CUP CDOWN CLEFT CRIGHT (full deflection + the direction bits,
 * combinable for diagonals). Example: ALBW_PRESS=1800:A,2400:START,3000:CUP:120 */
static uint32_t scripted_keys(void) {
    static const char *spec;
    static int init;
    if (!init) { init = 1; spec = getenv("ALBW_PRESS"); }
    if (!spec) return 0;
    static const struct { const char *name; uint32_t bit; } names[] = {
        {"A", KEY_A}, {"B", KEY_B}, {"X", KEY_X}, {"Y", KEY_Y}, {"L", KEY_L}, {"R", KEY_R},
        {"START", KEY_START}, {"SELECT", KEY_SELECT}, {"UP", KEY_DUP}, {"DOWN", KEY_DDOWN},
        {"LEFT", KEY_DLEFT}, {"RIGHT", KEY_DRIGHT},
        {"CUP", KEY_CPAD_UP}, {"CDOWN", KEY_CPAD_DOWN}, {"CLEFT", KEY_CPAD_LEFT}, {"CRIGHT", KEY_CPAD_RIGHT}};
    uint32_t keys = 0;
    for (const char *s = spec; *s;) {
        char *e;
        long f = strtol(s, &e, 10);
        if (e == s || *e != ':') break;
        const char *b = e + 1;
        size_t n = strcspn(b, ":,");
        long len = 6;
        const char *t = b + n;
        if (*t == ':') { len = strtol(t + 1, &e, 10); t = e; }
        for (size_t k = 0; k < sizeof names / sizeof names[0]; k++)
            if (strlen(names[k].name) == n && !strncmp(names[k].name, b, n) && g_plat_frames >= f &&
                g_plat_frames < f + len)
                keys |= names[k].bit;
        s = (*t == ',') ? t + 1 : t;
        if (!*t) break;
    }
    return keys;
}

/* ALBW_ROUTE (debug aid, headless runs): a closed-loop input script that steers Link by his real
 * position, so it reaches the same spot whatever the timing variance (blind ALBW_PRESS routes miss:
 * DIDNT_WORK iteration 17). Steps separated by ';', run one after another:
 *   at F            wait for presented frame F
 *   goto X Z [TOL]  circle pad towards world (X, Z) until within TOL (default 0.3); when Link stops
 *                   getting closer for 90 frames (walked into something) it prints "route: blocked"
 *                   and goes on; after 1800 frames it gives up (prints "route: FAILED", route stops)
 *   wait N          N frames
 *   press BTN [N]   hold a button (ALBW_PRESS names, incl. CUP..) N frames (default 6), then 1 frame off
 *   spawn NAME [DX DZ]  spawn actor profile NAME (e.g. EnemyKeese) at Link + (DX, 0, DZ) (default 0 2)
 *   profiles        list the registered actor profile names
 *   warp X Y Z      set Link's position (debug)
 *   event NAME      start a scripted sequence by flowchart entry name (debug)
 *   actors          list live actors (profile, position)
 *   touch X Y [N]   touch the bottom screen at (X, Y) (0..319, 0..239) for N frames (default 6), then
 *                   1 frame off
 *   save S | load S save state slot S
 *   zoom P          Esc > Display > Camera zoom out at P percent (100 = off; 200: native/NEIGHBOUR_TERRAIN.md)
 *   log             print Link's position
 *   quit            leave the game
 * Link's position: the object of the player update 001EA96C (albw_dbg_player), +0x30 x / y / z
 * (the words its velocity step integrates).
 * Pad mapping (screen up = -Z, right = +X) can be flipped with ALBW_ROUTE_AXES=<sx><sz>, e.g. "+-".
 * ALBW_PLAYER_LOG=N prints the position every N frames. Example (yard state -> vane):
 *   ALBW_ROUTE='at 30;goto 4 12;goto 4 15 0.2;press CDOWN 10;press A;wait 120;save 9;quit' */
__attribute__((weak)) void *albw_dbg_player;
const float *albw_debug_player_pos(void);                         /* runtime/debug_spawn.c */
void *albw_debug_spawn(const char *name, float dx, float dz);
void albw_debug_list_profiles(void);
int albw_debug_preload(const char *name);
void albw_debug_list_actors(void);
void albw_debug_area_check(void);
static long g_spawn_wait = 45;   /* ALBW_SPAWN_WAIT: frames between the resource request and the create */
static const float *route_player_pos(void) {
    /* the game's own player position (00520FC0); the player-update object + 0x30 used before went
     * stale in Lorule Castle */
    const float *p = albw_debug_player_pos();
    if (p) return p;
    return albw_dbg_player ? (const float *)((const char *)albw_dbg_player + 0x30) : NULL;
}
static uint32_t route_button(const char *name, size_t n) {
    static const struct { const char *name; uint32_t bit; } names[] = {
        {"A", KEY_A}, {"B", KEY_B}, {"X", KEY_X}, {"Y", KEY_Y}, {"L", KEY_L}, {"R", KEY_R},
        {"START", KEY_START}, {"SELECT", KEY_SELECT}, {"UP", KEY_DUP}, {"DOWN", KEY_DDOWN},
        {"LEFT", KEY_DLEFT}, {"RIGHT", KEY_DRIGHT},
        {"CUP", KEY_CPAD_UP}, {"CDOWN", KEY_CPAD_DOWN}, {"CLEFT", KEY_CPAD_LEFT}, {"CRIGHT", KEY_CPAD_RIGHT}};
    for (size_t k = 0; k < sizeof names / sizeof names[0]; k++)
        if (strlen(names[k].name) == n && !strncmp(names[k].name, name, n)) return names[k].bit;
    return 0;
}
static int g_route_touch, g_route_tx, g_route_ty;   /* touch step: applied in plat_poll */
#include "debugtools.c"   /* warp / spawn: the Debug menu and the route steps */
/* returns the buttons to hold this frame; *pad_x / *pad_y get an analogue circle pad (or stay 0) */
static uint32_t route_step(int *pad_x, int *pad_y) {
    static const char *spec, *cur;
    static int init, sx = 1, sz = -1;
    static long t0 = -1, best_f;
    static float best_d;
    *pad_x = *pad_y = 0;
    if (!init) {
        init = 1;
        cur = spec = getenv("ALBW_ROUTE");
        const char *ax = getenv("ALBW_ROUTE_AXES");
        if (ax && ax[0] && ax[1]) { sx = ax[0] == '-' ? -1 : 1; sz = ax[1] == '-' ? -1 : 1; }
    }
    const char *pl = getenv("ALBW_PLAYER_LOG");   /* each call: a cached static comes back from save states */
    long log_every = pl ? atol(pl) : 0;
    const float *pp = route_player_pos();
    if (log_every > 0 && pp && g_plat_frames % log_every == 0)
        fprintf(stderr, "player f=%ld pos %.3f %.3f %.3f obj %p\n", g_plat_frames, pp[0], pp[1], pp[2], albw_dbg_player);
    if (!cur || !*cur) return 0;
    while (*cur == ';' || *cur == ' ') cur++;
    if (!*cur) return 0;
    char op[16] = {0}, arg[16] = {0};
    double a = 0, b = 0, c = 0;
    int n = sscanf(cur, " %15[^ ;]", op);
    const char *rest = cur + strcspn(cur, " ;");
    size_t len = strcspn(cur, ";");
    char step[128];
    snprintf(step, sizeof step, "%.*s", (int)(len < 127 ? len : 127), cur);
    if (t0 < 0) { t0 = g_plat_frames; best_d = 1e30f; best_f = g_plat_frames; }
    long el = g_plat_frames - t0;
    int done = 0;
    uint32_t keys = 0;
    (void)n;
    g_route_touch = 0;
    if (!strcmp(op, "touch")) {
        long hold = 6;
        int tx = 0, ty = 0;
        int k = sscanf(rest, " %d %d %ld", &tx, &ty, &hold);
        if (k < 3) hold = 6;
        if (el < hold) { g_route_touch = 1; g_route_tx = tx; g_route_ty = ty; }
        done = el >= hold + 1;
    } else if (!strcmp(op, "spawn")) {
        char nm[64] = {0};
        double dx = 0, dz = 2;
        sscanf(rest, " %63[^ ;] %lf %lf", nm, &dx, &dz);
        if (el == 0) { albw_debug_preload(nm); const char *w = getenv("ALBW_SPAWN_WAIT"); if (w) g_spawn_wait = atol(w); }
        if (el >= g_spawn_wait) { albw_debug_spawn(nm, (float)dx, (float)dz); done = 1; }
    } else if (!strcmp(op, "warp")) {   /* debug: set Link's position (x y z) */
        double wx = 0, wy = 0, wz = 0;
        sscanf(rest, " %lf %lf %lf", &wx, &wy, &wz);
        float *pp = (float *)albw_debug_player_pos();
        if (pp) { pp[0] = (float)wx; pp[1] = (float)wy; pp[2] = (float)wz; }
        fprintf(stderr, "route: warp to %.2f %.2f %.2f%s\n", wx, wy, wz, pp ? "" : " (no player)");
        done = 1;
    } else if (!strcmp(op, "scene")) {
        /* debug: scene COURSE SCENE POINT [TRANSITION] - SCENE as in the file names (DungeonEast3 = 3);
         * COURSE: a number or a name (FieldLight .. AttractionDark). See debugtools.c. */
        char cn[32] = "";
        int scene = 1, point = 0, tr = 0;
        sscanf(rest, " %31s %d %d %d", cn, &scene, &point, &tr);
        int course = -1;
        for (int i = 0; i < DBG_COURSES; i++)
            if (!strcasecmp(cn, dbg_courses[i].name)) course = i;
        if (course < 0 && cn[0] >= '0' && cn[0] <= '9') course = atoi(cn);
        extern char data_00709DF8[];
        if (course < 0 || !*(uint32_t *)data_00709DF8) {
            fprintf(stderr, "route: scene %s: %s\n", cn, course < 0 ? "unknown course" : "no scene manager");
        } else {
            int ok = dbg_warp(course, scene, point, tr);
            fprintf(stderr, "route: scene: course %d (%s) scene %d point %d transition %d: %s\n", course,
                    course < DBG_COURSES ? dbg_courses[course].name : "?", scene, point, tr,
                    ok ? "requested" : "refused");
        }
        done = 1;
    } else if (!strcmp(op, "event")) {   /* debug: start a flowchart entry (SCRIPTED_EVENTS.md) */
        extern int albw_debug_event(const char *name);
        char nm[128] = "";
        sscanf(rest, " %127[^; ]", nm);
        albw_debug_event(nm);
        done = 1;
    } else if (!strcmp(op, "saveset")) {   /* saveset <name>: Esc > File > Save set, then Load (restarts the game) */
        char nm[64] = "";
        sscanf(rest, " %63[^; ]", nm);
        route_saveset(nm);
        done = 1;
    } else if (!strcmp(op, "zoom")) {   /* zoom <percent>: Esc > Display > Camera zoom out (100 = off) */
        plat_zoom_set(atoi(rest));
        fprintf(stderr, "route: %s at f=%ld\n", step, g_plat_frames);
        done = 1;
    } else if (!strcmp(op, "speed")) {   /* speed <percent>: like ALBW_SPEED, after a state load (0 = unlimited) */
        g_dbg_speed = atoi(rest);
        done = 1;
    } else if (!strcmp(op, "reset")) {   /* Esc > File > Reset game (both presses) */
        plat_reset_press();
        plat_reset_press();
        done = 1;
    } else if (!strcmp(op, "actors")) {
        albw_debug_list_actors();
        done = 1;
    } else if (!strcmp(op, "profiles")) {
        albw_debug_list_profiles();
        done = 1;
    } else if (!strcmp(op, "at")) {
        done = g_plat_frames >= atol(rest);
    } else if (!strcmp(op, "wait")) {
        done = el >= atol(rest);
    } else if (!strcmp(op, "press") || !strcmp(op, "hold")) {   /* hold: no release frame after it */
        long hold = 6;
        int k = sscanf(rest, " %15[^ ;] %ld", arg, &hold);
        if (k < 1) hold = 6;
        uint32_t bit = 0;   /* "A+CDOWN": several buttons at once */
        for (const char *b = arg; *b;) {
            size_t n = strcspn(b, "+");
            bit |= route_button(b, n);
            b += n;
            if (*b == '+') b++;
        }
        if (el < hold) keys = bit;
        done = op[0] == 'h' ? el >= hold - 1 : el >= hold + 1;
        if (bit & (KEY_CPAD_UP | KEY_CPAD_DOWN | KEY_CPAD_LEFT | KEY_CPAD_RIGHT) && el < hold) {
            *pad_x = (bit & KEY_CPAD_RIGHT ? 156 : 0) - (bit & KEY_CPAD_LEFT ? 156 : 0);
            *pad_y = (bit & KEY_CPAD_UP ? 156 : 0) - (bit & KEY_CPAD_DOWN ? 156 : 0);
        }
    } else if (!strcmp(op, "goto")) {
        c = 0.3;
        sscanf(rest, "%lf %lf %lf", &a, &b, &c);
        if (!pp) {
            if (el > 1800) { fprintf(stderr, "route: FAILED %s (no player)\n", step); cur = ""; return 0; }
        } else {
            float dx = (float)a - pp[0], dz = (float)b - pp[2];
            float d = sqrtf(dx * dx + dz * dz);
            if (d < best_d - 0.05f) { best_d = d; best_f = g_plat_frames; }
            if (d <= c) {
                fprintf(stderr, "route: reached (%.2f, %.2f) at f=%ld pos %.3f %.3f %.3f\n", a, b, g_plat_frames,
                        pp[0], pp[1], pp[2]);
                done = 1;
            } else if (el > 1800) {
                fprintf(stderr, "route: FAILED %s at f=%ld pos %.3f %.3f %.3f (timeout)\n", step,
                        g_plat_frames, pp[0], pp[1], pp[2]);
                cur = "";
                return 0;
            } else if (g_plat_frames - best_f > 90) {   /* walked into something: go on from here */
                fprintf(stderr, "route: blocked %s at f=%ld pos %.3f %.3f %.3f\n", step, g_plat_frames, pp[0],
                        pp[1], pp[2]);
                done = 1;
            } else {
                /* full deflection far away, slower in the last unit so it does not overshoot */
                float m = d > 1.0f ? 156.0f : 60.0f + 96.0f * d;
                float px = sx * dx / d * m, py = sz * dz / d * m;
                *pad_x = (int)px;
                *pad_y = (int)py;
                if (*pad_x > 40) keys |= KEY_CPAD_RIGHT;
                if (*pad_x < -40) keys |= KEY_CPAD_LEFT;
                if (*pad_y > 40) keys |= KEY_CPAD_UP;
                if (*pad_y < -40) keys |= KEY_CPAD_DOWN;
            }
        }
    } else if (!strcmp(op, "save") || !strcmp(op, "load")) {
        if (albw_ss_request) albw_ss_request(op[0] == 's' ? 1 : 2, atoi(rest));
        fprintf(stderr, "route: %s at f=%ld\n", step, g_plat_frames);
        done = 1;
    } else if (!strcmp(op, "log")) {
        {   /* + where: the scene manager's current {course, scene} (004EECD4: +0x18 / +0x1C, scene from 0) */
            extern char data_00709DF8[];
            uint32_t mgr = *(uint32_t *)data_00709DF8;
            if (mgr) fprintf(stderr, "route: f=%ld course %d scene %d (file %d)\n", g_plat_frames,
                             *(int8_t *)(uintptr_t)(mgr + 0x18), *(int32_t *)(uintptr_t)(mgr + 0x1C),
                             *(int32_t *)(uintptr_t)(mgr + 0x1C) + 1);
        }
        if (pp) fprintf(stderr, "route: f=%ld pos %.3f %.3f %.3f\n", g_plat_frames, pp[0], pp[1], pp[2]);
        else fprintf(stderr, "route: f=%ld no player\n", g_plat_frames);
        done = 1;
    } else if (!strcmp(op, "quit")) {
        fprintf(stderr, "route: quit at f=%ld\n", g_plat_frames);
        g_quit_req = 1;
        done = 1;
    } else {
        fprintf(stderr, "route: unknown step '%s', route stopped\n", step);
        cur = "";
        return 0;
    }
    if (done) { cur += len; t0 = -1; }
    return keys;
}

/* Standalone platform builds have no game UI. */
__attribute__((weak)) int albw_menu_input(PlatInput *p, int blocked) {
    (void)p;
    (void)blocked;
    return 0;
}

/* Start opens Items in single-screen mode (sdk/menu_control.c) */
__attribute__((weak)) void albw_menu_start(PlatInput *p, int context, int on) {
    (void)p;
    (void)context;
    (void)on;
}

static void plat_ss_reset_ui(void) {
    rb_invalidate_all();
    pause_view_reset();   /* a still picture of the old scene */
    albw_menu_ss_loaded();   /* the held contact against the loaded game's pressed buttons (sdk/menu_control.c) */
    g_title_prompt = 0;
    g_title_pending = 0;
    g_title_rb_frame = 0;
    g_items_have[0] = g_items_have[1] = g_items_have[2] = 0;
    g_items_rb_frame = 0;
    g_skip_seen = 0;
    g_skip_shown = 0;
    g_skip_rb_frame = 0;
}

int plat_poll(void) {
    if (g_quit_req) return 0;   /* "Quit game" in the Esc menu */
    uint32_t prev = in.held;
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST || e.type == SDL_EVENT_WINDOW_FOCUS_GAINED ||
            e.type == SDL_EVENT_WINDOW_MINIMIZED || e.type == SDL_EVENT_WINDOW_RESTORED)
            plat_rumble_focus_sync();
        plat_qol_event(&e);   /* focus / background: pause, mute, toggles; controller light on hotplug */
#ifdef ALBW_ANDROID
        if (vpad_event(&e)) continue;   /* fingers: on-screen controls and the stylus */
#endif
        if (plat_layout_event(&e)) continue;  /* layout keys (F2-F4) and layout editing with the mouse */
        if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) return 0;  /* either window */
        input_handle_event(&e);  /* controller hotplug, MENU/QUIT keys, binding capture */
    }
    /* buttons (keyboard kb, controllers gp), circle pad (+ its direction bits cp), C-stick,
     * motion, frontend menu: input.c, mapping from input.cfg */
    uint32_t kb, gp, cp;
    int quit_ev = !input_update(&in, &kb, &gp, &cp);
    {   /* ALBW_INPUT_TRACE=1: every change of the keyboard / controller button words (which source
         * pressed Start, Select, ...); read per call (a save state restores statics) */
        static uint32_t pkb, pgp;
        if ((kb != pkb || gp != pgp) && getenv("ALBW_INPUT_TRACE"))
            fprintf(stderr, "input: f=%ld keyboard %#x controller %#x%s%s\n", g_plat_frames, kb, gp,
                    ((kb | gp) & KEY_START) ? " START" : "", ((kb | gp) & KEY_SELECT) ? " SELECT" : "");
        pkb = kb; pgp = gp;
    }
    /* QUIT binding (Escape): the Esc menu, not an exit. The MENU binding (controller: Guide, or left
     * stick click; F1) opens it as well: without a keyboard (Steam Deck) it was out of reach */
#ifdef ALBW_ANDROID
    vpad_poll();   /* touch_controls auto: a controller came or went */
    if (vpad_menu_tap()) in.menu = 1;   /* the MENU button of the on-screen controls */
    if (vpad_screen_tap()) in.screen = 1;   /* their SCREEN button (single-screen landscape): the SCREEN binding */
#endif
    if (quit_ev || in.menu) {
        static int esc_quits = -1;
        if (esc_quits < 0) esc_quits = getenv("ALBW_ESC_QUITS") != NULL;
        if (esc_quits && quit_ev) return 0;
        if (g_zoom_preview_active) {
            g_zoom_preview_active = 0;
        } else {
            g_menu_cur = 0;
            g_menu_sel = 0;
            menu_update_opened();   /* the update toast is up: start at Support (SPEC-update-flow 5.2) */
        }
        g_menu_open = 1;
        g_menu_note[0] = 0;
        plat_qol_menu_opened();
    }
    int ss_active = plat_single_screen_active();
    int paused = game_pause_open();
    if (!ss_active && (g_layout_cfg.show_bottom || g_ss_front)) {
        g_layout_cfg.show_bottom = 0;
        g_ss_front = 0;
    }
    if (ss_active && !g_ss_front && g_layout_cfg.show_bottom && paused) {
        plat_single_screen_flip();   /* e.g. save state loaded into Pause while overlay was up */
    }
    int replaying = plat_qol_replaying();
    int context = albw_menu_context(player_missing());
    int title_ui = context == MENU_TITLE;
    g_not_playing = paused || albw_menu_event(context);
    if (!replaying && in.screen && ss_active &&
        ss_screen_flips(title_ui, paused, g_layout_cfg.show_bottom, g_ss_front, g_menu_overlay)) {
        plat_single_screen_flip();
        if (!title_ui) in.screen = 0;   /* consumed: it does not also open the bottom menu */
    }
    if (g_geom_dirty_ns && plat_ticks_ns() - g_geom_dirty_ns > 500000000ull) {  /* moves settled */
        g_geom_dirty_ns = 0;
        if (layout_save(&g_layout_cfg, NULL)) fprintf(stderr, "layout: cannot save %s\n", layout_default_path());
    }

    /* touch: left mouse button on the bottom screen, wherever the layout draws it (separate: in
     * the bottom window, in its own coordinates). A touch starts inside the screen and, while held,
     * follows the pointer clamped to the screen's edges (SDL captures the mouse while a button is
     * held, so the coordinates stay relative to the window the press started in). */
    static int touching;
    float mx, my;
    SDL_MouseButtonFlags mb = SDL_GetMouseState(&mx, &my);
    int tx, ty, inside, pressed;
    if (g_separate) {
        SDL_Window *mw = SDL_GetMouseFocus();
        Layout bl;
        int over_top = g_menu_overlay && mw == win;
        int vis = over_top || (win_bottom && mw == win_bottom && layout_separate_visible(&g_layout_cfg, SCREEN_BOTTOM));
        float pd = vis ? SDL_GetWindowPixelDensity(mw) : 1;
        if (vis) plat_window_layout(over_top ? SCREEN_TOP : SCREEN_BOTTOM, &bl);
        inside = vis && layout_to_screen(&bl, SCREEN_BOTTOM, mx * pd, my * pd, &tx, &ty);
        pressed = vis && (mb & SDL_BUTTON_LMASK);
    } else {
        float pd = SDL_GetWindowPixelDensity(win);
        plat_layout_update();
        inside = layout_to_screen(&g_layout, SCREEN_BOTTOM, mx * pd, my * pd, &tx, &ty);
        pressed = (mb & SDL_BUTTON_LMASK) && !g_layout_editing && g_layout_edit.mode == LAYOUT_EDIT_NONE &&
                  g_layout.visible[SCREEN_BOTTOM];
    }
#ifdef ALBW_DRM_LEASE
    if (g_lease) {
        pressed = inside = 0;
        plat_lease_touch(&pressed, &inside, &tx, &ty);
    }
#endif
    touching = pressed && (inside || touching);
    in.touch = touching;
    if (in.touch) {
        in.touch_x = tx;
        in.touch_y = ty;
    }
#ifdef ALBW_ANDROID
    {   /* on-screen controls: buttons, circle pad, and a finger on the bottom screen as the stylus */
        int vx, vy;
        if (vpad_touch(&vx, &vy)) in.touch = 1, in.touch_x = vx, in.touch_y = vy;
        if (s2_touch(&vx, &vy)) in.touch = 1, in.touch_x = vx, in.touch_y = vy;   /* the second display's panel */
        int16_t px, py;
        if (vpad_stick(&px, &py) && abs(px) + abs(py) >= abs(in.cpad_x) + abs(in.cpad_y)) {
            in.cpad_x = px, in.cpad_y = py;
            cp = (px > 40 ? KEY_CPAD_RIGHT : 0) | (px < -40 ? KEY_CPAD_LEFT : 0) | (py > 40 ? KEY_CPAD_UP : 0) |
                 (py < -40 ? KEY_CPAD_DOWN : 0);
        }
        kb |= vpad_keys();
    }
#endif
    uint32_t sk = scripted_keys();
    if (sk & (KEY_CPAD_UP | KEY_CPAD_DOWN | KEY_CPAD_LEFT | KEY_CPAD_RIGHT)) {  /* scripted circle pad */
        in.cpad_x = (int16_t)((sk & KEY_CPAD_RIGHT ? 156 : 0) - (sk & KEY_CPAD_LEFT ? 156 : 0));
        in.cpad_y = (int16_t)((sk & KEY_CPAD_UP ? 156 : 0) - (sk & KEY_CPAD_DOWN ? 156 : 0));
    }
    int rpx, rpy;
    uint32_t rk = route_step(&rpx, &rpy);   /* ALBW_ROUTE autopilot */
    dbg_tick();   /* warp / spawn asked for in the Debug menu */
    albw_debug_area_check();
    if (rpx || rpy) {
        in.cpad_x = (int16_t)rpx;
        in.cpad_y = (int16_t)rpy;
    }
    sk |= rk;
    if (g_route_touch) {   /* ALBW_ROUTE touch step */
        in.touch = 1;
        in.touch_x = g_route_tx;
        in.touch_y = g_route_ty;
    }
    in.held = kb | gp | cp | (in.touch ? KEY_TOUCH : 0) | sk;
    if (!replaying) skip_input(mb, mx, my);   /* single-screen: the opening's Skip button over the top screen */
    if (in.touch) in.held |= KEY_TOUCH;
    int player_updated = &albw_dbg_player && albw_dbg_player;
    if (player_updated) albw_dbg_player = NULL;
    /* File select: the save list ("Select a file") is on the bottom screen, the top only previews
     * the highlighted file. In single-screen mode, Start or A at the title (no player yet)
     * brings the bottom screen up; Demo1 runs before the first player update, so release the
     * automatic overlay there too. The game keeps its buttons meanwhile (g_ss_front). */
    if (ss_active && !replaying) {
        uint32_t pressed = in.held & ~prev;
        /* at_title(), not "!in_field": during a long
         * cutscene (Yuga's speech) the player update pauses for over 10 s, and every A press to
         * advance the text flipped to the bottom screen - the map covered the scene (user). */
        if (title_ui && !g_layout_cfg.show_bottom && (pressed & (KEY_START | KEY_A))) {
            /* the bottom screen follows once the file list shows
               (title_composite). Before that the press was the boot / logo's and used to leave a blank screen. */
            g_title_pending = g_plat_frames ? g_plat_frames : 1;
        } else if (g_ss_front && (player_updated || !title_ui || opening_demo_active())) {
            plat_single_screen_flip();   /* clears g_ss_front */
        }
    }
    if (!replaying) {
        if (!title_ui && (paused || g_ss_front || g_menu_open)) context = MENU_BLOCKED;
        /* the Pause: Select keeps acting as Start, so it also closes what it opened */
        albw_menu_start(&in, context, ss_active && g_layout_cfg.ss_start && !g_layout_cfg.show_bottom &&
                                      !g_ss_front && !g_menu_open);
        albw_menu_info_key(&in, ss_active);
        g_menu_overlay = albw_menu_input(&in, context);
        plat_qol_rec_menu(g_menu_overlay || albw_strip_active());   /* ALBW_RECORD: not in the recording */
        pause_view_update(ss_active && g_menu_overlay);
    }
    /* ALBW_RECORD snapshots the finalized game input (including mouse Skip & single-screen taps),
     * and ALBW_REPLAY injects recorded game input at the same boundary (once per game frame). The item
     * strip / bottom menu handler above acts on the game directly and is skipped in a replay, so their
     * actions are not recorded (plat_qol_rec_menu warns; qol.h QOL_REC_MENU_START). */
    plat_qol_input(&in);
    in.down = in.held & ~prev;
    in.up = prev & ~in.held;
    return 1;
}

const PlatInput *plat_input(void) { return &in; }

void plat_screen_size(int screen, int *w, int *h) {
    *w = screens[screen].w;
    *h = screens[screen].h;
}

void plat_begin_screen(int screen) {
    Target *t = &screens[screen];
    glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
    glViewport(0, 0, t->w, t->h);
}

/* Debug screenshots: ALBW_SHOT=<frame>[,<frame>...] writes both screen targets as PPM files
 * (ALBW_SHOT_DIR, default ".") when plat_end_frame is called for the n-th time:
 * shot_<frame>_top.ppm / shot_<frame>_bottom.ppm (unrotated screen orientation). */
static void shot_maybe(void) {
    static long frame;
    static const char *spec;
    static int init;
    if (!init) { init = 1; spec = getenv("ALBW_SHOT"); }
    frame++;
    g_plat_frames = frame;
    { void albw_x87_guard(const char *, void *); albw_x87_guard("frame start", 0); }
    plat_rumble_frame();
    { /* ALBW_TRAP_FRAME=<n>: SIGTRAP once at presented frame n (gdb inspection of a given moment) */
        static long trap = -2;
        if (trap == -2) { const char *e = getenv("ALBW_TRAP_FRAME"); trap = e ? atol(e) : -1; }
        if (trap > 0 && frame == trap) raise(SIGTRAP);
    }
    if (!spec) return;
    int hit = 0;
    for (const char *s = spec; *s;) {
        char *e;
        long v = strtol(s, &e, 10);
        if (e == s) break;
        if (v == frame) hit = 1;
        s = (*e == ',') ? e + 1 : e;
    }
    if (!hit) return;
    const char *dir = getenv("ALBW_SHOT_DIR");
    for (int i = 0; i < 2; i++) {
        Target *t = &screens[i];
        unsigned char *px = malloc((size_t)t->w * t->h * 4);
        if (!px) return;
        glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
        glReadPixels(0, 0, t->w, t->h, 0x1908 /*GL_RGBA*/, 0x1401 /*GL_UNSIGNED_BYTE*/, px);
        char path[512];
        snprintf(path, sizeof path, "%s/shot_%ld_%s.ppm", dir ? dir : ".", frame, i ? "bottom" : "top");
        FILE *f = fopen(path, "wb");
        if (f) {
            fprintf(f, "P6\n%d %d\n255\n", t->w, t->h);
            for (int y = t->h - 1; y >= 0; y--)
                for (int x = 0; x < t->w; x++) fwrite(px + ((size_t)y * t->w + x) * 4, 1, 3, f);
            fclose(f);
            fprintf(stderr, "plat: wrote %s\n", path);
        }
        free(px);
    }
}

/* draw the screens of layout l into the current window's default framebuffer */
static void plat_composite_to(GLuint fbo, const Layout *l) {
    glUseProgram(blit_prog);
    glBindVertexArray(blit_vao);
    glActiveTexture(GL_TEXTURE0);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    Target *backdrop = pause_backdrop();   /* single-screen menus: a still of the game behind them */
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, l->ww, l->wh);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(blit_prog);
    pic_uniform(blit_pic_loc);
    glBindVertexArray(blit_vao);
    GLint loc = blit_rect_loc;
    GLint filter = g_layout_cfg.linear_filter ? GL_LINEAR : GL_NEAREST;
    for (int k = 0; k < 2; k++) {
        int i = l->order[k];
        if (!l->visible[i]) continue;
        float rect[4];
        layout_rect_ndc(l, i, rect);
        glActiveTexture(GL_TEXTURE0);
        if (i == SCREEN_TOP && backdrop) {
            glBindTexture(GL_TEXTURE_2D, backdrop->color);
            target_filter(backdrop, filter);
        } else if (i == SCREEN_TOP && g_present_top) {   /* debug present: the replay's scan-out, same size and rotation */
            glBindTexture(GL_TEXTURE_2D, g_present_top);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
        } else {
            glBindTexture(GL_TEXTURE_2D, screens[i].color);
            target_filter(&screens[i], filter);   /* a GL call only when the Filter setting changed */
        }
        glUniform4fv(loc, 1, rect);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    pause_view_draw(fbo, l);
    title_composite(l); /* single-screen title: "Press A" on the top screen, file list switch */
    menu_update_banner(fbo, l);
    items_composite(fbo, l);   /* single-screen: equipped items in the top screen's corner */
    skip_composite(fbo, l);    /* single-screen: the opening's Skip button, without the black around it */
    if (fbo == 0 && !g_menu_open)
        ui_osd_draw(l);
    {   /* debug: ALBW_WIN_SHOT=<frame>[,<frame>...] writes the composed window (both screens, overlays) as
           win_<frame>.ppm in ALBW_SHOT_DIR (default .): ALBW_SHOT only saves the two screen targets */
        extern long g_plat_frames;
        static const char *spec; static int init;
        if (!init) { init = 1; spec = getenv("ALBW_WIN_SHOT"); }
        if (spec) {
            for (const char *q = spec; *q;) {
                char *e; long f = strtol(q, &e, 10);
                if (e == q) break;
                if (f == g_plat_frames && l->ww > 0 && l->wh > 0) {
                    const char *dir = getenv("ALBW_SHOT_DIR");   /* frame_rate 120: the in-between picture is win_<f>_sub */
                    char path[800]; snprintf(path, sizeof path, g_comp_sub ? "%s/win_%ld_sub.ppm" : "%s/win_%ld.ppm", dir ? dir : ".", f);
                    unsigned char *px = malloc((size_t)l->ww * l->wh * 4);
                    FILE *fp = px ? fopen(path, "wb") : NULL;
                    if (fp) {
                        glBindFramebuffer(0x8CA8 /* GL_READ_FRAMEBUFFER */, 0);
                        glReadPixels(0, 0, l->ww, l->wh, 0x1908, 0x1401, px);
                        fprintf(fp, "P6\n%d %d\n255\n", l->ww, l->wh);
                        for (int y = l->wh - 1; y >= 0; y--)
                            for (int x = 0; x < l->ww; x++) fwrite(px + ((size_t)y * l->ww + x) * 4, 1, 3, fp);
                        fclose(fp);
                    }
                    free(px);
                }
                q = *e ? e + 1 : e;
            }
        }
    }
    if (!g_comp_repeat) pace_mark_work_end();   /* the frame is submitted: the late start measures the work up to here */
}

static void plat_composite(const Layout *l) {
    /* perf metrics: render component. Not frame_rate 120's second composite (plat_sub_present): it runs after
       perf_present_begin stamped the present, so its time is the present's (perf_wiring_check P2-1) */
    if (!g_comp_repeat) albw_perf_scope_begin(PS_COMPOSITE);
    plat_composite_to(0, l);
    if (!g_comp_repeat) albw_perf_scope_end(PS_COMPOSITE);
}


/* 60 Hz pacing: plat_end_frame (Debug > Speed: speed percent, 0 = unlimited) and the Esc menu / name entry
 * loops (100), on the master clock of pacing.h: one PaceClock on plat_ticks_ns() that is both the pacer's
 * frame grid and the game's vblank counter (sdk/gfx.c nngxCheckVSync / WaitVSync, plat_vblank_count /
 * plat_vblank_until below), so the game's vblank is where the pacer wakes or where the swap returns.
 *   software   a sleep to the next vblank of an exact rational 60 Hz grid (no drift: vblank n at
 *              epoch + ceil(n * 1e9 / 60)): SDL_DelayNS to ALBW_PACE_SPIN_US (default 1200 us, at most
 *              4000, 0 = none) before it, then a spin on plat_ticks_ns(), so frames on 144 / 165 Hz, VRR,
 *              a clamped interval or vsync off keep sub-millisecond intervals. A late frame waits for the
 *              next vblank (no burst, the grid keeps its phase), or is shown at once with late-now
 *              (pace_late_now_on: ALBW_PACE_LATE_NOW, on by default on Android and for Windows VSync Auto at
 *              120 / 180 / 240 Hz); over 100 ms late, the grid starts again at now. Debug > Speed scales
 *              the grid (the vblank counter too); unlimited: a vblank every frame, no sleep.
 *   vsync lock while the primary window waits for vsync on a display at about k x 60 Hz (g_vsync_lock), a
 *              swap already lasts one game frame by itself (k refreshes: k / refresh rate, 16.667 ms within
 *              about 1 %), and a grid beside it drifts against the panel until a sleep runs over a refresh
 *              every few seconds (a frame shown twice). Then the swap is tried alone: no sleep, the clock
 *              follows the swap (its nearer vblank moves to the swap's return, and every swap is a vblank
 *              past the last one's, so a swap that did not wait ends the game's vblank wait at once). The
 *              lock stays while frames come at the panel's period or slower (a heavy frame, a missed or late
 *              refresh) and ends after 3 frames in a row shorter than 92 % of it, or 96 % with a swap back
 *              within 0.5 ms of the submit (the swap does not wait: a compositor, a hidden window, a driver
 *              ignoring the interval); one short frame (timer jitter, adaptive vsync back
 *              on the refresh after a late frame, a queued frame draining) does not end it. Retried after
 *              1 s, then 2, 4 ... up to about a minute; 10 s on the panel's clock forgive the failures.
 *              Speed != 100 % never locks.
 *   late start (plat_end_frame only, locked at 100 %): after the swap returns, the next frame starts
 *              period - (work + 2.5 ms + extra) later, so the game reads its input that much closer to the
 *              refresh that shows it. work = the game's frame from the pacer's return to the frame's last
 *              composite, smoothed (up at once, down slowly, at most a period); no delay for 30 frames after
 *              a spike, 120 after a missed refresh, a lost lock or a swap that did not wait after a delayed
 *              frame, none until 30 frames are measured, none at other speeds; each miss adds 2 ms to extra
 *              (a GPU-bound frame), 30 s without one take 0.5 ms off; a pause (Esc menu, name entry,
 *              prewarm, a save-state load) measures nothing.
 * ALBW_PACING_LEGACY=1: the old pacer (a sleep on a 16.667 ms grid of its own, next_frame_ns; gfx.c keeps
 * its own vblank counter), no late start. ALBW_LOW_LATENCY=0: no late start. ALBW_PACE_TRACE=1: a "pace:"
 * line on stderr once a second.
 * noinline: plat_end_frame's stack frame must stay as in older builds (save states resume inside it), and
 * menu_run, which calls pace_to too, is inlined into plat_end_frame: every helper below stays out of it. */

/* settings (environment, read once by the pacer's first call) */
static struct { int init, legacy, low_latency, trace, late_now, late_now_set; uint64_t spin_ns; } g_pcfg;
static __attribute__((noinline)) void pace_cfg_load(void) {
    g_pcfg.legacy = pace_env_flag(getenv("ALBW_PACING_LEGACY"), 0);
    g_pcfg.low_latency = pace_env_flag(getenv("ALBW_LOW_LATENCY"), 1);
    g_pcfg.trace = pace_env_flag(getenv("ALBW_PACE_TRACE"), 0);
    g_pcfg.spin_ns = (uint64_t)pace_parse_spin_us(getenv("ALBW_PACE_SPIN_US")) * 1000u;
    /* ALBW_PACE_LATE_NOW: a late frame (software pacer) is shown at once instead of waiting for the next
     * vblank of the 60 Hz grid. On by default on Android only: its panels (90 / 120 Hz) give no 60 Hz vblank
     * to wait for, and a phone that needs 20 ms for a busy frame then runs at ~50 fps, not a locked 30
     * (half-speed movement). Frames that make the deadline are paced on the grid as before. Unset, it is on
     * for Windows VSync Auto at 120 / 180 / 240 Hz too, when the driver runs interval 1 (pace_late_now_on,
     * g_vsync_auto_capped); =0 turns that off. */
    const char *late_now = getenv("ALBW_PACE_LATE_NOW");
    g_pcfg.late_now_set = late_now && *late_now;
#ifdef ALBW_ANDROID
    g_pcfg.late_now = pace_env_flag(getenv("ALBW_PACE_LATE_NOW"), 1);
#else
    g_pcfg.late_now = pace_env_flag(getenv("ALBW_PACE_LATE_NOW"), 0);
#endif
    g_pcfg.init = 1;
    if (g_pcfg.legacy) fprintf(stderr, "platform: pacing: legacy (ALBW_PACING_LEGACY): no late start\n");
    else if (!g_pcfg.low_latency) fprintf(stderr, "platform: pacing: no late start (ALBW_LOW_LATENCY=0)\n");
}

/* the master clock: written by the pacer (the main thread) only, read by every game thread through a
 * sequence lock (a 32-bit counter, odd while a write is in progress: no 64-bit atomics, no library call).
 * A writer samples its time inside the write, so a reader never sees the count go back. */
static PaceClock g_clk = {0, 0, 100};
static unsigned g_clk_seq;
static uint64_t g_clk_frame;   /* the vblank of the pacer's last frame */
static __attribute__((noinline)) uint64_t clk_write_begin(void) {
    __atomic_store_n(&g_clk_seq, g_clk_seq + 1, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    return plat_ticks_ns();
}
static __attribute__((noinline)) void clk_write_end(void) {
    __atomic_store_n(&g_clk_seq, g_clk_seq + 1, __ATOMIC_RELEASE);
}
static __attribute__((noinline)) uint64_t clk_read(PaceClock *c) {
    for (;;) {
        unsigned s = __atomic_load_n(&g_clk_seq, __ATOMIC_ACQUIRE);
        if (!(s & 1)) {
            const volatile PaceClock *v = &g_clk;
            c->epoch_ns = v->epoch_ns;
            c->base = v->base;
            c->speed = v->speed;
            uint64_t now = plat_ticks_ns();
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (__atomic_load_n(&g_clk_seq, __ATOMIC_RELAXED) == s) return now;
        }
        pace_cpu_relax();
    }
}
/* sdk/gfx.c: the vblank counter (nngxCheckVSync) and the wait for the vblank after n (nngxWaitVSync) */
uint64_t plat_vblank_count(void) {
    PaceClock c;
    uint64_t now = clk_read(&c);
    return pace_clock_count(&c, now);
}
uint64_t plat_vblank_until(uint64_t n) {
    PaceClock c;
    uint64_t now = clk_read(&c);
    if (pace_clock_count(&c, now) > n) return 0;
    uint64_t t = pace_clock_time(&c, n + 1);
    return t > now ? t - now : 1;
}

/* the late start's state, the frame cadence and the trace */
static PaceLate g_late;
static PaceWork g_work;
static int g_late_speed = 100;     /* the speed the estimate was measured at */
static uint64_t g_frame_last;      /* the previous frame's swap return (0: none: a pause) */
static uint64_t g_late_prev_delay; /* the late start the previous frame took (0: none, or not locked) */
static uint64_t g_wake_err;        /* the latest wake after a target this trace second */
static uint64_t g_swap_ret;        /* frame_pace's pace_to only: the primary swap's return (0: none, use now) */
static struct { uint64_t t0, dmin, dmax, dsum, delay_sum; unsigned n, frames, late; } g_ptrace;

/* frame_rate 120: the 2:1 schedule (pacing.h "locked 120 Hz"; plat_sub_* below). Main thread only */
static PaceSub g_sub;
static int g_sub_reason = PACE_SUB_OFF;   /* the last apply's pace_sub_eligible (the log, the Esc menu) */
static int g_sub_interp;                  /* frame interpolation gives in-between pictures (interp_subframes_enable) */
static int g_sub_interp_on;               /* ... and frame_rate 120 asked for them (interp_subframes_enable(1)) */
static int g_sub_force;                   /* ALBW_FPS_FORCE=1 (debug, the headless gates): the schedule on any display */
static int g_fps_env;                     /* ALBW_FPS=60|120 for this run (0: layout.cfg frame_rate) */
static int g_sub_ever;                    /* the schedule ran in this process (the final report) */
static int g_sub_tick;                    /* this tick showed its in-between picture (plat_end_frame -> frame_pace) */
static int g_sub_dropped;                 /* ... its in-between slot was given back (a drop; telemetry) */
static uint64_t g_sub_a_call, g_sub_a_ret, g_sub_b_call;   /* this tick's in-between swap, the canonical swap's call */
static uint64_t g_sub_waited;             /* the guest vblank the game's own wait waited for this tick (0: none) */
static uint64_t g_sub_blocked;            /* ... the time those waits blocked (the tick's own work excludes it) */
/* sdk/gfx.c wait_vblank_paced: the presenting thread (this one: plat_end_frame's) waited, with nothing presented, for
 * guest vblank n - the game's own wait inside its frame (the title, the file select, some areas). frame_rate 120's
 * schedule judges this tick from the vblank after it (pacing.h pace_sub_frame); frame_pace takes it once a tick */
void plat_vblank_waited(uint64_t n, uint64_t blocked_ns) {
    if (n > g_sub_waited) g_sub_waited = n;
    g_sub_blocked += blocked_ns;
}
/* swap-timing histograms (SPEC 8.4 gate (2): swap returns, no platform gives presentation times): consecutive primary
   swap returns, the in-between (A) and canonical (B) swaps' waits, and how late the tick came back past its deadline
   (sub-frame ticks; the next guest vblank, or the one after the game's own wait: pace_sub_frame) */
static PaceHist g_swap_hist, g_swapa_hist, g_swapb_hist, g_late_hist;
/* the in-between and canonical swaps' waits since the last pace-sub line (canonical: those after an in-between picture,
   as g_swapb_hist; one shown alone is not sampled) (the cumulative ones above hid the r4 run's
   change of regime: from about s119 the canonical swap waited a refresh, and its cumulative p99 moved only once enough
   of those had piled up) */
static PaceHist g_swapa_win, g_swapb_win;
/* since the last pace-sub line too, ticks that showed an in-between picture (telemetry, PR #157 r6 / PR #164 2f2-r1):
   the tick's submit to the canonical swap's return (what pace_sub_late_present allows a refresh for: the in-between
   swap, the second composite, the canonical swap), the second composite alone (the in-between swap's return to the
   canonical swap's call: r6's driver blocked inside GL calls there), and the display's slot phase
   (pace_sub_slot_phase: tight on a fixed cadence whose swaps return at their latch) */
static PaceHist g_post_win, g_comp2_win, g_phase_win;
/* ... and how many of those were over half a refresh (submit to return, second composite) and over a refresh +
   PACE_SUB_LATE_DROP_NS (submit to return), against each tick's own refresh when it was sampled: not the display's at
   the report, which a move to another monitor changes, nor a histogram bin's width (Codex 2026-12-16 F4) */
static uint64_t g_post_half, g_post_over, g_comp2_half;
/* ticks of the running schedule not judged (pacing.h PaceSub.unjudged), by reason: a menu or overlay, layout editing,
   the top screen hidden, Debug > Speed (the first that applies) */
static uint64_t g_sub_nj[4];
static PaceSwapSeries g_swap_series;      /* the primary swaps' returns (pacing.h: none across a pause) */
static unsigned g_sub_report_n;

/* the game's frame is submitted (plat_composite_to: the last composite before the swap) */
static __attribute__((noinline)) void pace_mark_work_end(void) { g_work.end = plat_ticks_ns(); }

/* two-stage wake: SDL_DelayNS to spin_ns before target, then spin on the clock */
static __attribute__((noinline)) void pace_sleep_until(uint64_t target) {
    uint64_t now = plat_ticks_ns();
    uint64_t coarse = pace_coarse_ns(now, target, g_pcfg.spin_ns);
    if (coarse) SDL_DelayNS(coarse);
    now = plat_ticks_ns();
    if (g_pcfg.spin_ns)
        while (now < target) {
            pace_cpu_relax();
            now = plat_ticks_ns();
        }
    if (now > target && now - target > g_wake_err) g_wake_err = now - target;
}

/* ALBW_PACING_LEGACY=1: the old software pacer, unchanged */
static __attribute__((noinline)) void pace_legacy_grid(uint64_t now, int speed) {
    if (speed > 0) {
        next_frame_ns += 1666666700ull / (uint64_t)speed;
        if (next_frame_ns > now) SDL_DelayNS(next_frame_ns - now);
        else if (now - next_frame_ns > 100000000ull) next_frame_ns = now;
    } else next_frame_ns = now;
}
/* the swap paced the frame: the clock follows it */
static __attribute__((noinline)) void pace_lock_commit(void) {
    uint64_t t = clk_write_begin();
    pace_clock_lock(&g_clk, &g_clk_frame, t);
    clk_write_end();
}
/* the software pacer: to the next vblank on the grid. late_now: ALBW_PACE_LATE_NOW or capped vsync auto (pace_to,
 * pace_late_now_on), always for frame_rate 120's schedule (plat_sub_pace) */
static __attribute__((noinline)) void pace_soft(int speed, int late_now) {
    uint64_t t = clk_write_begin();
    int ev = PACE_SOFT_WAIT;
    uint64_t target = pace_soft_step(&g_clk, &g_clk_frame, t, speed, &ev);
    if (late_now) target = pace_soft_late_now(&g_clk, &g_clk_frame, t, ev, target);   /* a late frame: no wait */
    clk_write_end();
    if (target) pace_sleep_until(target);
}

static __attribute__((noinline)) void pace_to(uint64_t now, int speed) {
    if (!g_pcfg.init) pace_cfg_load();
    if (speed == 100 && g_vsync_lock) {
        uint64_t d;
        /* the swap came back at once (within 0.5 ms of the submit): it did not wait. After a late-started
         * frame that ends the late start (its delay would pad the frame to about a period), and under
         * 96 % of the period the frame counts as short (not ALBW_PACING_LEGACY=1: the old lock rule). The
         * swap's own return when plat_end_frame stamped it: the perf hook after the swap (a summary's sort and
         * stderr write) must not turn a fast swap into a slow one */
        int fast_swap = !g_pcfg.legacy && pace_swap_fast(g_work.end, g_swap_ret ? g_swap_ret : now);
        pace_late_check_swap(&g_late, g_late_prev_delay, fast_swap);
        g_late_prev_delay = 0;
        if (pace_lock_step(&g_pace, now, pace_lock_period(g_vsync_k, g_vsync_hz), fast_swap, &d) == PACE_LOCK_LOST) {
            if (g_pace.fails <= 3)
                fprintf(stderr, "platform: vsync: %.2f ms frames, the swap does not wait: software pacing (retry in %ld frames)\n",
                        d / 1e6, g_pace.wait);
            pace_late_miss(&g_late);
        }
        if (g_pace.locked) {   /* (a try: this frame does not sleep, the next ones decide) */
            if (g_pcfg.legacy) next_frame_ns = now;
            else pace_lock_commit();
            return;
        }
    } else {
        g_pace.locked = 0;
        g_pace.last = 0;
        g_late_prev_delay = 0;
    }
    if (g_pcfg.legacy) pace_legacy_grid(now, speed);
    else pace_soft(speed, pace_late_now_on(g_pcfg.late_now, g_pcfg.late_now_set, g_vsync_auto_capped));
}
/* After a pause (the Esc menu or the name entry closed, without a swap since its last pace_to; the
 * prewarm; plat_init; a save-state load): the grid starts at now (the count never goes back), the next pace_to measures no
 * frame time (the next frame is not "fast"; a lock stays) and the paused frame no work */
static __attribute__((noinline)) void pace_restart(void) {
    albw_perf_discontinuity();   /* perf metrics: the frame in progress is excluded (every pause path) */
    if (!g_pcfg.init) pace_cfg_load();
    next_frame_ns = plat_ticks_ns();
    g_pace.last = 0;
    g_frame_last = 0;
    g_late_prev_delay = 0;
    g_work.skip = 1;
    pace_series_restart(&g_swap_series, next_frame_ns);   /* (now) frame_rate 120's swap histogram measures no pause */
    if (!g_pcfg.legacy) {
        uint64_t t = clk_write_begin();
        g_clk_frame = pace_clock_snap(&g_clk, t, g_clk.speed);
        clk_write_end();
    }
}

/* ALBW_PACE_TRACE=1: once a second */
static __attribute__((noinline)) void pace_trace(uint64_t d, int missed, int locked, int speed, uint64_t delay) {
    uint64_t t = plat_ticks_ns();
    if (!g_ptrace.t0) {
        memset(&g_ptrace, 0, sizeof g_ptrace);
        g_ptrace.t0 = t;
        g_ptrace.dmin = UINT64_MAX;
    }
    g_ptrace.frames++;
    if (d) {
        g_ptrace.n++;
        g_ptrace.dsum += d;
        if (d < g_ptrace.dmin) g_ptrace.dmin = d;
        if (d > g_ptrace.dmax) g_ptrace.dmax = d;
    }
    if (missed) g_ptrace.late++;
    g_ptrace.delay_sum += delay;
    if (t - g_ptrace.t0 < 1000000000ull) return;
    const char *mode = g_pcfg.legacy ? (locked ? "legacy-vsync-lock" : "legacy")
                     : speed <= 0 ? "unlimited" : speed != 100 ? "speed" : locked ? "vsync-lock"
                     : g_sub.active ? (g_sub.lost ? "120-lost" : "120-subframes") : g_vsync_k ? "soft+vsync" : "soft";
    double avg = g_ptrace.n ? (double)g_ptrace.dsum / g_ptrace.n / 1e6 : 0;
    double jit = g_ptrace.n ? (double)(g_ptrace.dmax - g_ptrace.dmin) / 1e6 : 0;
    fprintf(stderr, "pace: mode=%s speed=%d hz=%.2f k=%d work_ms=%.2f late_delay_ms=%.2f (avg %.2f) dt_ms=%.3f "
            "jitter_ms=%.3f [%.3f..%.3f] late_frames=%u wake_err_ms=%.3f spin_us=%u frames=%u\n",
            mode, speed, (double)g_vsync_hz, g_vsync_k, g_late.est / 1e6, delay / 1e6,
            g_ptrace.frames ? (double)g_ptrace.delay_sum / g_ptrace.frames / 1e6 : 0, avg, jit,
            g_ptrace.n ? g_ptrace.dmin / 1e6 : 0, g_ptrace.dmax / 1e6, g_ptrace.late, g_wake_err / 1e6,
            (unsigned)(g_pcfg.spin_ns / 1000), g_ptrace.frames);
    g_ptrace.t0 = 0;
    g_wake_err = 0;   /* the next window's first frame keeps its wake */
}

/* after plat_end_frame's pacing: the work estimate, the late start, the trace. `now` is read here, after
 * pace_to's sleep (the software pacer's wake, the locked swap's return), not before it */
static __attribute__((noinline)) void pace_frame_after(void) {
    uint64_t now = plat_ticks_ns();
    int speed = g_dbg_speed;
    int locked = speed == 100 && g_vsync_lock && g_pace.locked;
    uint64_t period = locked ? pace_lock_period(g_vsync_k, g_vsync_hz) : pace_grid_ns(1, speed);
    uint64_t d = g_frame_last && now > g_frame_last ? now - g_frame_last : 0;
    int missed = speed > 0 && d && d * 2 > period * 3;   /* a refresh (a grid vblank) late */
    uint64_t delay = 0, w;
    g_frame_last = now;
    if (!g_pcfg.legacy) {
        int have = pace_work_take(&g_work, &w);
        if (speed != g_late_speed) {   /* measured at another speed: start again */
            pace_late_reset(&g_late);
            g_late_speed = speed;
        } else if (speed == 100) {
            if (have) pace_late_sample(&g_late, w, locked && missed);
            else if (locked && missed) pace_late_miss(&g_late);
        }
        if (pace_late_allowed(g_pcfg.legacy, g_pcfg.low_latency, locked, speed))
            delay = pace_late_delay(&g_late, period, PACE_HEADROOM_NS);
        if (delay) pace_sleep_until(now + delay);
    }
    g_late_prev_delay = delay;
    if (g_pcfg.trace) pace_trace(d, missed, locked, speed, delay);
    g_work.start = plat_ticks_ns();
}

/* ------------------------------------------------------------------ frame_rate 120: the 2:1 schedule
 * (pacing.h "locked 120 Hz", docs/specs/SPEC-frame-interpolation.md 7). On a display at about 120 Hz with vsync, every
 * 60 Hz tick is presented twice by plat_end_frame: the in-between picture (render/interp.h interp_present_take: the
 * previous tick and this one at alpha 0.5, the top screen only - with two windows, the top window), then the canonical
 * picture, at swap interval 1. The guest clock is the software grid (plat_sub_pace): no present moves it. A tick that
 * may not show an in-between picture, a snapped or failed replay, a gap or a drop shows the canonical picture alone,
 * as does a lost schedule until its retry (same interval 1, same grid); the display rate, vsync off, legacy pacing,
 * the DRM lease and a hidden top window fall back to the normal 60 Hz pacing (plat_apply_vsync, pace_to). Debug > Speed other than 100 % shows
 * no in-between pictures and paces with pace_to (the swap interval stays 1). With frame_rate 60 none of this runs:
 * g_sub.active stays 0. */

static int plat_frame_rate(void) { return g_fps_env ? g_fps_env : g_layout_cfg.frame_rate == 120 ? 120 : 60; }
static int plat_sub_lost(void) { return g_sub.lost; }
/* the primary window moved to another monitor: a loss and its backoff were the old one's (Codex 2026-12-15 F4). A new
   trial; at another rate plat_apply_vsync's apply restarts the schedule as well */
static void plat_sub_new_display(void) {
    if (!g_sub.active) return;
    pace_sub_restart(&g_sub);
    g_sub.fails = g_sub.ok = 0;
}
/* SDL's Wayland backend keeps one swap interval for all windows (SDL_waylandopengles.c egl_swapinterval, read at each
   swap): with two windows, the other window's interval 0 is the top one's too */
static int plat_swap_interval_shared(void) {
    const char *d = SDL_GetCurrentVideoDriver();
    return d && !strcmp(d, "wayland");
}
/* the top screen is in the window that waits for vsync (two windows: the top one is shown) */
static int plat_sub_window_ok(void) {
    int lease = 0;
#ifdef ALBW_DRM_LEASE
    lease = g_lease;   /* the lease's panel flips on its own */
#endif
    return pace_sub_window_ok(g_separate, plat_vsync_window() == win, plat_swap_interval_shared(), lease);
}
static int plat_sub_check(int mode, float hz, int interval) {
    if (plat_frame_rate() != 120) return PACE_SUB_OFF;
    if (!g_pcfg.init) pace_cfg_load();
    return pace_sub_eligible(1, g_sub_interp, g_pcfg.legacy, mode != LAYOUT_VSYNC_OFF, hz, interval, plat_sub_window_ok(),
                             g_sub_force);
}
/* the top screen's window is on screen: a minimized or hidden one shows no picture, so none is made or presented for it */
static int plat_sub_top_shown(void) {
    return win && !(SDL_GetWindowFlags(win) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN));
}
/* the next tick's in-between picture: what the schedule wants (the replay runs in present_now) */
static void plat_sub_alpha(void) {
    if (!g_sub_interp_on) return;   /* frame_rate 60: the present is ALBW_INTERP_ALPHA's, as without frame_rate */
    int want = g_sub.active && pace_sub_want_next(&g_sub) && (g_dbg_speed == 100 || g_sub_force) && plat_sub_top_shown();
    interp_subframe_alpha(want ? PACE_SUB_ALPHA : 0.0f);
}
/* after plat_apply_vsync set the swap intervals (got: what the driver runs for the primary window) */
static __attribute__((noinline)) void plat_sub_apply(int mode, float hz, int got) {
    int pre = plat_sub_check(mode, hz, -1);
    int r = pre != PACE_SUB_OK ? pre : plat_sub_check(mode, hz, got);   /* (lost too: it runs interval 1 as well) */
    int was = g_sub.active;
    g_sub.active = r == PACE_SUB_OK;
    g_sub.force = g_sub_force;
    if (g_sub.active && !was) {   /* (re)started: no gap to measure, nothing to drop, no late ticks from before */
        pace_sub_restart(&g_sub);
        pace_series_stop(&g_swap_series);   /* (no swap noted while it was off) */
        g_sub_ever = 1;
    }
    if (r != g_sub_reason && plat_frame_rate() == 120) {
        if (r == PACE_SUB_OK)
            fprintf(stderr, "platform: frame rate 120: %.2f Hz display, swap interval %d: an in-between picture before every "
                    "60 Hz frame%s\n", (double)hz, got, g_sub_force ? " (ALBW_FPS_FORCE)" : "");
        else
            fprintf(stderr, "platform: frame rate 120 is off here (%s, %.2f Hz display): 60 Hz pacing\n",
                    pace_sub_reason_name(r), (double)hz);
    }
    g_sub_reason = r;
    plat_sub_alpha();
}
/* frame_rate 60 <-> 120 (plat_init, the Esc menu): frame interpolation on / off for it, the swap interval (vsync: once
 * the windows exist) */
static __attribute__((noinline)) void plat_frame_rate_apply(int vsync) {
    int on = plat_frame_rate() == 120;
    /* ALBW_RENDER_EARLY=0 runs no frame interpolation producer (sdk/render_early.c): no in-between picture could ever be
       made, so interpolation stays off and the schedule does not run (no frame interpolation here) */
    int interp = on && albw_gfx_render_early_enabled();
    if (interp || g_sub_interp_on) g_sub_interp = interp_subframes_enable(interp) && interp;
    g_sub_interp_on = interp;
    if (!on) {   /* the schedule's state goes; its counts stay for the final report */
        g_sub.active = g_sub.lost = g_sub.drop_next = g_sub.have_last = 0;
        g_sub.wait = 0;
        g_sub.fails = g_sub.ok = 0;
        pace_sub_win_clear(&g_sub);
    }
    if (vsync && win) plat_apply_vsync();
}
/* plat_init, after layout.cfg: ALBW_FPS=60|120 for this run (over frame_rate), ALBW_FPS_FORCE=1 (debug) */
static __attribute__((noinline)) void plat_frame_rate_init(void) {
    const char *e = getenv("ALBW_FPS");
    if (e && *e) {
        if (!strcmp(e, "60") || !strcmp(e, "120")) g_fps_env = atoi(e);
        else fprintf(stderr, "ALBW_FPS=%s: expected 60 or 120 (ignored)\n", e);
    }
    g_sub_force = pace_env_flag(getenv("ALBW_FPS_FORCE"), 0);
    plat_frame_rate_apply(0);   /* the windows set their swap intervals later (plat_set_windows) */
}
/* a primary swap returned at t: the swap-to-swap histogram. tick_end: the tick's last swap, also the interp_perf
 * "present" series once per tick (its slot missed by a drop, its guest tick's lateness) */
static void plat_swap_note(uint64_t t, int tick_end, uint32_t missed, uint64_t late) {
    uint64_t d = pace_series_note(&g_swap_series, t);
    if (d) {
        pace_hist_add(&g_swap_hist, d);
        if (tick_end) interp_perf_note_present(d, 0, missed, late);   /* queue depth: unknown (no feedback) */
    }
}
/* plat_end_frame, before its composites: this tick's in-between picture first (1), or the canonical picture alone (0:
 * g_present_top cleared - in the schedule the in-between picture is never shown alone) */
static __attribute__((noinline)) int plat_sub_show(void) {
    int top = (g_separate ? layout_separate_visible(&g_layout_cfg, SCREEN_TOP) : g_layout.visible[SCREEN_TOP]) &&
              plat_sub_top_shown();
    int speed_ok = g_dbg_speed == 100 || g_sub_force, menu = g_menu_open || g_menu_overlay,
        editing = g_layout_editing || g_layout_edit.mode != LAYOUT_EDIT_NONE;
    int ok = speed_ok && !menu && !editing && top;
    /* the guest vblank of this present: one past the last one's when the grid is not real time (ALBW_FPS_FORCE at
       another speed: the headless gates run unlimited, where the clock steps at every tick's pacing) */
    uint64_t count = g_dbg_speed == 100 ? pace_clock_count(&g_clk, plat_ticks_ns()) : g_sub.last_count + 1;
    uint64_t drops = g_sub.drops, unjudged = g_sub.unjudged;
    int s = pace_sub_show(&g_sub, g_present_top != 0, count, ok);
    g_sub_dropped = g_sub.drops != drops;   /* this tick's in-between slot was given back (telemetry) */
    if (g_sub.unjudged != unjudged) g_sub_nj[menu ? 0 : editing ? 1 : !top ? 2 : 3]++;   /* (telemetry) */
    if (!s) g_present_top = 0;
    return s;
}
/* plat_end_frame, inside its block (the app core released), right before the canonical swap: present the in-between
 * picture its composite drew into `w`, then draw the canonical composite there (the second composite: overlays as the
 * first one drew them, nothing read). The primary swap that follows presents it */
static __attribute__((noinline)) void plat_sub_present(SDL_Window *w) {
    g_sub_a_call = plat_ticks_ns();
    SDL_GL_SwapWindow(w);
    g_sub_a_ret = plat_ticks_ns();
    interp_camtrace_present(INTERP_CT_SUB, g_sub_a_call, g_sub_a_ret);   /* ALBW_INTERP_CAMTRACE (held, no I/O; no-op without it) */
    pace_hist_add(&g_swapa_hist, g_sub_a_ret - g_sub_a_call);
    pace_hist_add(&g_swapa_win, g_sub_a_ret - g_sub_a_call);
    plat_swap_note(g_sub_a_ret, 0, 0, 0);
    g_comp_repeat = 1;
    if (g_separate) {
        Layout l;
        plat_window_layout(SCREEN_TOP, &l);
        plat_composite(&l);
    } else {
        plat_composite(&g_layout);
    }
    g_comp_repeat = 0;
    g_sub_b_call = plat_ticks_ns();
}
/* a percentile in ms; one in the histogram's open-ended last bin is only a lower bound: ">40.94" */
static const char *plat_pct_ms(char *buf, size_t n, const PaceHist *h, unsigned pct) {
    uint64_t v = pace_hist_pct(h, pct), edge = (uint64_t)(PACE_HIST_BINS - 1) * PACE_HIST_BIN_NS;
    if (h->n && v >= edge) snprintf(buf, n, ">%.2f", edge / 1e6);
    else snprintf(buf, n, "%.3f", v / 1e6);
    return buf;
}
static __attribute__((noinline)) void plat_sub_report(FILE *f, const char *tag) {
    const PaceHist *h = &g_swap_hist, *a = &g_swapa_hist, *b = &g_swapb_hist, *lt = &g_late_hist;
    const PaceHist *wa = &g_swapa_win, *wb = &g_swapb_win, *po = &g_post_win, *c2 = &g_comp2_win, *ph = &g_phase_win;
    uint64_t canon = g_sub.snaps + g_sub.gaps + g_sub.drops;
    /* half a refresh: a swap that waited this long waited for a refresh, not for the driver */
    uint64_t half = g_vsync_hz > 1.0f ? (uint64_t)(0.5e9 / g_vsync_hz) : PACE_PERIOD_NS / 4;
    char p[11][16], q[8][16];
    fprintf(f, "pace-sub: %sframe rate 120 %s | ticks %llu: in-between %llu, canonical only %llu (snapped %llu, gap %llu, "
            "dropped %llu) | late ticks %llu (%llu from the presents, %llu of them excused after a hitch or a scene "
            "change), losses %llu (%llu ticks lost) | game's vblank wait: %llu ticks, %llu drops excused | swaps %llu: "
            "interval p50 %s p95 %s p99 %s ms (min %.3f "
            "max %.3f) | swap wait in-between p50 %s p99 %s, canonical p50 %s p99 %s ms | late p50 %s p99 %s "
            "max %.3f ms | since the last line: swap wait p99 in-between %s, canonical %s ms; waits over half a "
            "refresh: in-between %llu of %llu, canonical %llu of %llu | since the last line, ticks with an in-between "
            "picture: submit to canonical return p50 %s p99 %s ms, over half a refresh %llu, over a refresh + %.0f ms "
            "%llu of %llu; second composite p50 %s p99 %s ms, over half a refresh %llu of %llu; canonical swap wait "
            "p50 %s ms; slot phase p10 %s p50 %s p90 %s ms | not judged %llu (menu or overlay %llu, layout editing "
            "%llu, top screen hidden %llu, Debug > Speed %llu)\n", tag,
            g_sub.active ? (g_sub.lost ? "lost (the canonical picture alone until the retry)" : "on")
                         : pace_sub_reason_name(g_sub_reason),
            (unsigned long long)g_sub.ticks, (unsigned long long)g_sub.subs, (unsigned long long)canon,
            (unsigned long long)g_sub.snaps, (unsigned long long)g_sub.gaps, (unsigned long long)g_sub.drops,
            (unsigned long long)g_sub.late_ticks, (unsigned long long)g_sub.present_late, (unsigned long long)g_sub.excused,
            (unsigned long long)g_sub.losses,
            (unsigned long long)g_sub.lost_ticks, (unsigned long long)g_sub.vwait_ticks,
            (unsigned long long)g_sub.vwait_kept, (unsigned long long)h->n,
            plat_pct_ms(p[0], 16, h, 50), plat_pct_ms(p[1], 16, h, 95), plat_pct_ms(p[2], 16, h, 99), h->min / 1e6,
            h->max / 1e6, plat_pct_ms(p[3], 16, a, 50), plat_pct_ms(p[4], 16, a, 99), plat_pct_ms(p[5], 16, b, 50),
            plat_pct_ms(p[6], 16, b, 99), plat_pct_ms(p[7], 16, lt, 50), plat_pct_ms(p[8], 16, lt, 99), lt->max / 1e6,
            plat_pct_ms(p[9], 16, wa, 99), plat_pct_ms(p[10], 16, wb, 99), (unsigned long long)pace_hist_over(wa, half),
            (unsigned long long)wa->n, (unsigned long long)pace_hist_over(wb, half), (unsigned long long)wb->n,
            plat_pct_ms(q[0], 16, po, 50), plat_pct_ms(q[1], 16, po, 99), (unsigned long long)g_post_half,
            PACE_SUB_LATE_DROP_NS / 1e6, (unsigned long long)g_post_over, (unsigned long long)po->n,
            plat_pct_ms(q[2], 16, c2, 50), plat_pct_ms(q[3], 16, c2, 99), (unsigned long long)g_comp2_half,
            (unsigned long long)c2->n, plat_pct_ms(q[4], 16, wb, 50),
            plat_pct_ms(q[5], 16, ph, 10), plat_pct_ms(q[6], 16, ph, 50), plat_pct_ms(q[7], 16, ph, 90),
            (unsigned long long)g_sub.unjudged, (unsigned long long)g_sub_nj[0], (unsigned long long)g_sub_nj[1],
            (unsigned long long)g_sub_nj[2], (unsigned long long)g_sub_nj[3]);
    pace_hist_reset(&g_swapa_win);   /* the next line's window */
    pace_hist_reset(&g_swapb_win);
    pace_hist_reset(&g_post_win);
    pace_hist_reset(&g_comp2_win);
    pace_hist_reset(&g_phase_win);
    g_post_half = g_post_over = g_comp2_half = 0;
}
static void plat_sub_final_report(void) {
    if (g_sub_ever) plat_sub_report(stderr, "final ");
}
/* plat_sub_pace's end of tick: the loss / retry messages and, with ALBW_PACE_TRACE=1, the pace-sub line every 600
 * ticks */
static void plat_sub_events(int ev) {
    if (ev == PACE_SUB_EV_LOST)
        fprintf(stderr, "platform: frame rate 120: %d ticks within %d came back late from their presents after their "
                "in-between picture: the canonical picture alone (60 Hz, swap interval 1), retry in %ld ticks\n",
                PACE_SUB_LOST_DROPS, PACE_SUB_LOST_WINDOW, g_sub.wait);
    else if (ev == PACE_SUB_EV_TRY)
        fprintf(stderr, "platform: frame rate 120: in-between pictures again\n");
    if (g_pcfg.trace && ++g_sub_report_n % 600 == 0) plat_sub_report(stderr, "");
}
/* frame_rate 120, plat_end_frame's pacing: the schedule's end of tick (and the trace report), then the software grid, a
 * late tick starting at once (pace_soft_late_now: so the report before the sleep never costs a period) and never the
 * vsync lock, so no present moves the guest clock. Lost:
 * the same grid at the same swap interval 1 (pace_sub_asks_interval1), the canonical picture alone, while the retry
 * counts down - a loss or a retry changes neither the interval nor the clock. Debug > Speed other than 100 %: pace_to
 * (the software pacer: interval 1 at ~120 Hz never locks), then the end of tick and the report. now: as
 * frame_pace's; g_swap_ret: the canonical swap's return; g_work.end: the tick's submit (its last composite before the
 * swaps); waited: the guest vblank the game's own wait inside this tick waited for (plat_vblank_waited; 0: none),
 * blocked: how long those waits blocked: the tick is judged from the vblank after it when that is later and the tick's
 * own work (g_work less blocked) fit in a tick (pace_sub_frame) */
static __attribute__((noinline)) void plat_sub_pace(uint64_t now, uint64_t waited, uint64_t blocked) {
    int ev, sub = g_sub_tick && g_swap_ret;   /* (no primary window presented: nothing was shown) */
    if (g_dbg_speed != 100 && !g_sub_force) {
        /* Debug > Speed (no in-between pictures): the normal pacer, as with frame_rate 60 (the swap interval stays 1 at
           another speed: plat_apply_vsync does not follow Debug > Speed). No swap noted meanwhile. The pacer first, as
           before PR #157 r6: without late-now a trace report that ran past the deadline before pace_soft read the
           clock would make the tick wait a whole further period (Codex 2026-12-16 F2) */
        pace_to(now, g_dbg_speed);
        ev = pace_sub_end(&g_sub, 0, 0, 0);
        pace_series_stop(&g_swap_series);
        plat_sub_events(ev);
    } else {
        if (!g_pcfg.init) pace_cfg_load();
        uint64_t late = 0, late_present = 0, late_vblank = 0;
        if (g_dbg_speed == 100) {
            uint64_t ret = g_swap_ret ? g_swap_ret : now;
            /* one refresh of the display: what a tick's presents may take after its submit, the canonical swap waiting
               for the in-between picture's refresh (pace_sub_late_present; unknown rate: half a tick) */
            uint64_t refresh = g_vsync_hz > 1.0f ? (uint64_t)(1e9 / g_vsync_hz) : PACE_PERIOD_NS / 2;
            /* the deadline: the vblank after the pacer's frame, or after the one the game itself waited for inside
               the tick (PR #157 r3: that wait is not a lag) */
            /* the tick's own work: from the pacer's return to its submit, less the game's waits (0: unknown; a
               paused frame's or a resumed state's) - more than a tick of it is a lag whatever it waited for */
            uint64_t span = !g_work.skip && g_work.start && g_work.end > g_work.start ? g_work.end - g_work.start : 0;
            uint64_t work = span > blocked ? span - blocked : 0;
            uint64_t fr = pace_sub_frame(&g_clk, g_clk_frame, waited, work);
            late = pace_sub_late(&g_clk, fr, now);
            late_vblank = pace_sub_late(&g_clk, g_clk_frame, now);
            /* up to the canonical swap's return: not the work after it (Codex 2026-12-15 F2) */
            late_present = pace_sub_late_present(&g_clk, fr, g_work.end, ret, refresh);
            /* a hitch (an area load, a decode, a compile): its late presents are excused for a while (pacing.h) */
            if (g_work.end && g_work.end <= ret) pace_sub_note_work(&g_sub, pace_sub_work_late(&g_clk, fr, g_work.end));
            pace_sub_note_vwait(&g_sub, sub, fr != g_clk_frame, late_vblank, late);
        }
        g_pace.locked = 0;   /* as pace_to without the lock */
        g_pace.last = 0;
        g_late_prev_delay = 0;
        if (g_sub.lost) {
            pace_series_stop(&g_swap_series);   /* (the schedule's swap series: none noted while lost) */
        } else {
            if (g_swap_ret) {
                if (sub) {
                    pace_hist_add(&g_swapb_hist, g_swap_ret - g_sub_b_call);
                    pace_hist_add(&g_swapb_win, g_swap_ret - g_sub_b_call);
                    /* (the refresh pace_sub_late_present allowed this tick) */
                    uint64_t rf = g_vsync_hz > 1.0f ? (uint64_t)(1e9 / g_vsync_hz) : PACE_PERIOD_NS / 2;
                    if (g_sub_b_call > g_sub_a_ret) {
                        pace_hist_add(&g_comp2_win, g_sub_b_call - g_sub_a_ret);
                        g_comp2_half += g_sub_b_call - g_sub_a_ret > rf / 2;
                    }
                    if (g_work.end && g_work.end <= g_swap_ret) {
                        uint64_t post = g_swap_ret - g_work.end;
                        pace_hist_add(&g_post_win, post);
                        g_post_half += post > rf / 2;
                        g_post_over += post > rf + PACE_SUB_LATE_DROP_NS;
                    }
                    if (g_vsync_hz > 1.0f)
                        pace_hist_add(&g_phase_win, pace_sub_slot_phase(&g_clk, g_clk_frame, g_swap_ret, rf));
                }
                /* the guest tick's delay: past the pacer's vblank (not the drop rule's deadline: GPT review F3) */
                plat_swap_note(g_swap_ret, 1, (uint32_t)g_sub_dropped, late_vblank);
            }
            if (sub) pace_hist_add(&g_late_hist, late);
        }
        /* the end of tick (it reads nothing pace_soft changes), its messages and the trace report come before the
           sleep, which absorbs their time: after it they delayed the next tick's start (the report about 1.3 ms
           every 600 ticks, PR #157 r6) */
        ev = pace_sub_end(&g_sub, sub, late, late_present);
        plat_sub_events(ev);
        pace_soft(g_dbg_speed, 1);
    }
    plat_sub_alpha();
}

/* plat_end_frame's pacing (Debug > Speed), out of its stack frame. swap_ret: the primary swap's return (0: no
 * primary swap), for pace_to's fast-swap test only (the Esc menu's own pace_to calls see 0) */
static __attribute__((noinline)) void frame_pace(uint64_t now, uint64_t swap_ret) {
    uint64_t waited = g_sub_waited, blocked = g_sub_blocked;   /* the game's own vblank waits in this tick (once a tick) */
    g_sub_waited = g_sub_blocked = 0;
    g_swap_ret = swap_ret;
    if (g_sub.active) plat_sub_pace(now, waited, blocked);   /* frame_rate 120's schedule (also while lost: its retry) */
    else pace_to(now, g_dbg_speed);
    g_swap_ret = 0;
    pace_frame_after();
}

#include "ui_layout.c" /* Pure-C layout metrics & MTSDF unpacking */
#include "ui_draw.c"   /* OpenGL 6-mode SDF/MTSDF widget kit, live preview & OSD */
#include "menu.c"      /* Pause workspace & Name Entry overlay (pauses inside plat_end_frame) */
#include "pause_view.c" /* single-screen Items / Gear / map: backdrop, description popup, button help */
#include "qol_plat.c"  /* quality-of-life features: background, record / replay, report, light */
#include "perf.c"      /* perf metrics: the summary line, ALBW_FRAME_MS, the total line */
/* Demo1 has no field player. Use the validated scene manager even with metrics off. Android only (PR #152 D2):
 * desktop single-screen keeps the bottom screen up until the first player update, as before, until a desktop
 * check widens it. */
static int opening_demo_active(void) {
#ifdef ALBW_ANDROID
    return perf_area() == PS_AREA(8, 0);
#else
    return 0;
#endif
}

#ifdef ALBW_ANDROID
#include "vpad.c"   /* on-screen controls */
#include "screen2.c"   /* the bottom screen on a second display */
#endif

/* frame interpolation (render/interp.h): once per presented frame, everything the presentation of a retained frame
 * depends on here - each window's drawable pixel size (a separate window can change it at the same logical size), the
 * screen targets, the window mode and which screen is up (a single-screen flip keeps every size), and on Android the
 * second display's EGL surface (attached / resized with single-screen off changes the layout and nothing else here).
 * Called after s2_apply. A change bumps render_cfg_gen. noinline: out of plat_end_frame's stack frame */
static __attribute__((noinline)) void plat_interp_geom(void) {
    int sig[20], n = 0;
    for (int s = 0; s < 2; s++) {
        int w = 0, h = 0;
        SDL_Window *wn = plat_window_of(s);
        if (wn) SDL_GetWindowSizeInPixels(wn, &w, &h);
        sig[n++] = w;
        sig[n++] = h;
        sig[n++] = screens[s].w;
        sig[n++] = screens[s].h;
    }
    sig[n++] = g_separate;
    sig[n++] = plat_single_screen_active();
    sig[n++] = g_layout_cfg.show_bottom;
    sig[n++] = g_layout_cfg.swap;
    sig[n++] = g_layout_cfg.preset;
    sig[n++] = layout_separate_visible(&g_layout_cfg, SCREEN_TOP);
    sig[n++] = layout_separate_visible(&g_layout_cfg, SCREEN_BOTTOM);
#ifdef ALBW_ANDROID
    {
        int w = 0, h = 0;
        sig[n++] = s2_geom(&w, &h);
        sig[n++] = w;
        sig[n++] = h;
    }
#endif
    interp_note_present_geom(sig, n);
}

void plat_end_frame(void) {
    /* save / load state requests (keys, menu) run here: the main game thread still holds the app
     * core (released below for the swap). A load continues from the saved frame's same point. */
    if (albw_ss_request) {   /* ALBW_SS_AT=<frame>:save|load:<slot 1..>[,...] (debug, headless tests) */
        static const char *spec = (const char *)1;
        if (spec == (const char *)1) spec = getenv("ALBW_SS_AT");
        for (const char *q = spec; q && *q;) {
            char *e;
            long f = strtol(q, &e, 10);
            if (e == q || *e != ':') break;
            int op = !strncmp(e + 1, "save", 4) ? 1 : !strncmp(e + 1, "load", 4) ? 2 : 0;
            const char *c = strchr(e + 1, ':');
            int slot = c ? atoi(c + 1) - 1 : 0;
            if (op && f == g_plat_frames + 1) albw_ss_request(op, slot < 0 ? 0 : slot);
            q = strchr(e, ',');
            q = q ? q + 1 : NULL;
        }
    }
    if (albw_ss_frame_point) {
        albw_ss_frame_point();
        static const char *last;
        const char *msg = albw_ss_note ? albw_ss_note() : NULL;
        if (msg && msg[0] && msg != last) { last = msg; }
        {   /* show the outcome in the title for ~3 s */
            static char shown[200];
            static long until;
            if (msg && strcmp(msg, shown)) { snprintf(shown, sizeof shown, "%s", msg); until = 180; g_title_dirty = 1; }
            if (until > 0 && --until == 0) g_title_dirty = 1;
            g_title_msg = until > 0 ? shown : NULL;
        }
    }
    shot_maybe();
    prof_frame();
    SDL_Window *last;   /* presented after the block below starts: may wait for vsync */
#ifdef ALBW_ANDROID
    s2_apply();   /* a second display's Surface came or went */
#endif
    plat_interp_geom();   /* after s2_apply: the second display's surface as this frame presents it */
    g_present_top = interp_present_take();   /* 0 unless ALBW_INTERP_ALPHA's / frame_rate 120's replay succeeded */
    /* frame_rate 120: the in-between picture is composited first and presented before the canonical one
       (plat_sub_present); 0: the canonical picture alone. Never with frame_rate 60 (g_sub.active 0) */
    g_sub_tick = g_sub.active ? plat_sub_show() : 0;
    g_comp_sub = g_sub_tick;
    if (!g_separate) {
        plat_layout_update();
#ifdef ALBW_DRM_LEASE
        if (g_lease) {   /* the window shows the top screen alone, the panel the bottom one */
            int ww, wh;
            SDL_GetWindowSizeInPixels(win, &ww, &wh);
            layout_compute_single(&g_layout_cfg, SCREEN_TOP, ww, wh, &g_layout);
        }
#endif
        plat_composite(&g_layout);
#ifdef ALBW_ANDROID
        vpad_draw();
        s2_draw();   /* the bottom screen on the second display */
#endif
#ifdef ALBW_DRM_LEASE
        if (g_lease) plat_lease_draw();   /* after the top screen: the GPU draws the window first */
#endif
        if (g_layout_editing || g_layout_edit.mode != LAYOUT_EDIT_NONE) plat_layout_overlay();
        last = win;
    } else {
        /* one window per screen, one shared context: the window that does not wait for vsync
         * (plat_apply_vsync) is drawn and presented first, then the one that does */
        int vis[2] = {layout_separate_visible(&g_layout_cfg, SCREEN_TOP), layout_separate_visible(&g_layout_cfg, SCREEN_BOTTOM)};
        int order[2] = {vis[SCREEN_TOP] ? SCREEN_BOTTOM : SCREEN_TOP, vis[SCREEN_TOP] ? SCREEN_TOP : SCREEN_BOTTOM};
        last = NULL;
        for (int k = 0; k < 2; k++) {
            int s = order[k];
            if (!vis[s]) continue;
            Layout l;
            SDL_GL_MakeCurrent(plat_window_of(s), ctx);
            plat_window_layout(s, &l);
            plat_composite(&l);
            if (k == 0) {   /* not a frame: blocked time (a driver ignoring interval 0 waits here) */
                albw_perf_scope_begin(PS_SWAP0);
                SDL_GL_SwapWindow(plat_window_of(s));
                albw_perf_scope_end(PS_SWAP0);
            } else last = plat_window_of(s);
        }
    }
    /* ALBW_INTERP_CAMTRACE: the canonical swap shows the replay in the top screen's place (the debug present) */
    int ct_pic = !g_sub_tick && g_present_top ? INTERP_CT_REPLAY : INTERP_CT_CANON;
    g_present_top = 0;   /* this present's composites are done: never shown again (stale) */
    g_comp_sub = 0;
    /* swap + pacing block the calling thread; when that is a game thread (os.c app-core
     * scheduling) the other game threads run meanwhile, as during a 3DS vblank wait */
    if (last) perf_present_snap();   /* perf metrics: counters and area while the core is still held */
    albw_sched_block_begin();
    uint64_t swap_ret = 0;   /* the primary swap's return: the pacer's fast-swap test (pace_to) */
    if (last) {   /* the primary present: a frame ends here (perf metrics) */
        perf_present_begin();
        if (g_sub_tick) plat_sub_present(last);   /* frame_rate 120: the in-between picture, then the canonical composite */
        SDL_GL_SwapWindow(last);
        swap_ret = plat_ticks_ns();
        perf_present_end(swap_ret);
        /* ALBW_INTERP_CAMTRACE (no-op without it): the swap's call is stamped on in-between ticks only (g_sub_b_call) */
        interp_camtrace_present(ct_pic, g_sub_tick ? g_sub_b_call : 0, swap_ret);
    }
    if (g_want_render_scale && render_ready()) {   /* the start scale, once the renderer is up */
        if (g_want_render_scale != render_get_scale()) plat_apply_render_scale(g_want_render_scale);
        g_want_render_scale = 0;
    }
    {   /* ALBW_RESCALE_AT=<frame>:<scale> (debug): the Esc menu's Resolution change at that frame */
        static long at = -2; static int to;
        static long nf;
        if (at == -2) { const char *e = getenv("ALBW_RESCALE_AT"); at = e ? atol(e) : -1; to = e && strchr(e, ':') ? atoi(strchr(e, ':') + 1) : 0; }
        if (at > 0 && ++nf == at && render_ready()) plat_apply_render_scale(to);
    }
    if (g_menu_open) menu_run();   /* Esc menu: the game is paused here until it closes */
    ne_service();                  /* name entry asked by a game thread (menu.c, sdk/services.c) */
    plat_qol_frame();              /* background pause, controller light, startup timing */

    /* 60 Hz pacing (on top of vsync, which may run at a different refresh rate, or by the swap itself:
     * pace_to); Debug > Speed scales the period, unlimited skips the wait */
    uint64_t now = plat_ticks_ns();
    {   /* ALBW_SPEED=<percent>[:<frame>] (debug, e.g. tools/boot_save.sh): the start speed (0 =
         * unlimited), back to 100 % at <frame> */
        static int init; static long until = -1, nf;
        if (!init) {
            init = 1;
            const char *e = getenv("ALBW_SPEED");
            if (e) { g_dbg_speed = atoi(e); until = strchr(e, ':') ? atol(strchr(e, ':') + 1) : -1; }
        }
        if (until > 0 && ++nf == until) g_dbg_speed = 100;
    }
    perf_pace_begin();
    frame_pace(now, swap_ret);
    perf_pace_end();
    {   /* Debug > Show FPS: game frames per second in the window title, updated twice a second; with frame_rate 120's
           schedule also the pictures presented a second (the in-between ones too: swaps issued; no
           platform reports which ones the compositor showed, SPEC 8.4 gate (2)) */
        static uint64_t t0; static int n, pics, shown;
        n++;
        pics += 1 + (g_sub_tick != 0);
        uint64_t t = plat_ticks_ns();
        if (!t0) t0 = t;
        if (t - t0 >= 500000000ull || shown != g_dbg_show_fps || g_title_dirty) {
            int len = 0;
            g_title_fps[0] = 0;
            double dt = (double)(t - t0 ? t - t0 : 1);
            if (g_dbg_show_fps)
                len = g_sub.active ? snprintf(g_title_fps, sizeof g_title_fps, " - %.1f fps | %.0f Hz", n * 1e9 / dt, pics * 1e9 / dt)
                                   : snprintf(g_title_fps, sizeof g_title_fps, " - %.1f fps", n * 1e9 / dt);
            if (g_title_msg && len >= 0 && (size_t)len < sizeof g_title_fps)
                snprintf(g_title_fps + len, sizeof g_title_fps - (size_t)len, "  [%s]", g_title_msg);
            if (g_dbg_show_fps || shown || g_title_dirty) plat_layout_title();
            g_title_dirty = 0;
            shown = g_dbg_show_fps;
            t0 = t;
            n = pics = 0;
        }
    }
    perf_core_wait_begin();   /* perf metrics: getting the core back is core_wait, not frame work */
    albw_sched_block_end();
    perf_frame_start();   /* the next frame's work starts once the core is back (perf metrics) */
}

/* Prewarm progress bar overlay shown during startup shader pre-loading.
 * Throttled to ~50 ms (draws immediately on first call and completion), keeps the window
 * responsive by pumping SDL events, and returns 1 if quit / window close was requested.
 * Non-window / non-hotplug events (early key/touch inputs during startup) are intentionally
 * discarded here so stale inputs from the loading screen are not replayed on frame 1. */
/* render.c startup_prewarm: build the recorded shaders before the game starts (layout.cfg shader_loading start,
 * the default) or while playing (play). Read once at start-up; the Esc menu setting applies from the next start. */
int plat_shader_startup(void) { return g_layout_cfg.shader_startup; }

int plat_prewarm_progress(int done, int total) {
    if (!win || !ctx) return 0;
    if (g_quit_req) return 1;

    static uint64_t last_ns;
    static int prev_done = -1;
    uint64_t now = plat_ticks_ns();
    int finished = (total <= 0) || (done >= total);
    int first = (last_ns == 0) || (done == 0 && prev_done != 0);
    if (!first && !finished && (now - last_ns) < 50000000ull)
        return 0;

    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_EVENT_QUIT || ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
            g_quit_req = 1;
        } else if (ev.type == SDL_EVENT_WINDOW_MOVED ||
                   ev.type == SDL_EVENT_WINDOW_RESIZED ||
                   ev.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
            plat_window_geom_event(ev.window.windowID);
            if (!g_separate) plat_layout_update();
        } else if (ev.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED ||
                   ev.type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED) {
            plat_check_display_vsync();
        } else if (ev.type == SDL_EVENT_JOYSTICK_ADDED ||
                   ev.type == SDL_EVENT_GAMEPAD_ADDED ||
                   ev.type == SDL_EVENT_GAMEPAD_REMOVED ||
                   ev.type == SDL_EVENT_GAMEPAD_REMAPPED) {
            input_handle_event(&ev);
        }
    }
    if (g_quit_req) {
        last_ns = 0;
        prev_done = -1;
        return 1;
    }

    last_ns = finished ? 0 : now;
    prev_done = finished ? -1 : done;

    int clamped_total = total > 0 ? total : 1;
    int clamped_done = done < 0 ? 0 : (done > clamped_total ? clamped_total : done);

    SDL_Window *target = win;
    if (g_separate && win_bottom && !layout_separate_visible(&g_layout_cfg, SCREEN_TOP))
        target = win_bottom;
    SDL_GL_MakeCurrent(target, ctx);

    int ww = 0, wh = 0;
    SDL_GetWindowSizeInPixels(target, &ww, &wh);
    if (ww > 0 && wh > 0) {
        ui_draw_prewarm_card(target, ww, wh, clamped_done, clamped_total);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        SDL_GL_SwapWindow(target);
    }
    /* a live window and GL context pumping events through the prewarm is a successful boot, whether or not a
     * frame was presented (a minimized window reports a 0x0 size): answer the updater's boot-OK watchdog here
     * too, so a long first-run shader prewarm does not read as a failed update (idempotent, never blocks) */
    update_ui_confirm_boot();

    if (target != win) SDL_GL_MakeCurrent(win, ctx);
    if (finished) {
        plat_qol_prewarm_done();   /* startup timing */
        pace_restart();   /* the grid starts after the prewarm, which measures no frame */
    }
    return 0;
}
