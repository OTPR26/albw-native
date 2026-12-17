/* Performance metrics, Phase 1a (docs/specs/SPEC-perf-metrics.md): the rolling "perf:" summary line, the
 * ALBW_FRAME_MS slow-frame breakdown and the "perf: total" line at shutdown. #included by platform.c (after
 * qol_plat.c): a module save states never capture, so none of this state is saved and no timestamp lives in a
 * plat_end_frame local. The arithmetic, attribution, state machine and strings are perfstats.h (host-tested);
 * this file is the glue: the clock (plat_ticks_ns), the hooks, the counters' snapshots and stderr.
 *
 *   ALBW_PERF=0|1|2        summary off / on (default; printed per the D3 policy) / every window
 *   ALBW_PERF_INTERVAL=<s> summary window, whole seconds 1..3600 (default 10)
 *   ALBW_FRAME_MS=<ms>     a "frame-ms:" breakdown for every frame longer than that (at most 1000 lines)
 * With either on, a "perf: area A->B f=N" marker at every area change.
 *
 * Hooks run on the main/GL thread only (the one that ran plat_init; any other caller is ignored). With
 * ALBW_PERF=0 and no ALBW_FRAME_MS every hook returns on one static flag. */
#include <pthread.h>
#include "perfstats.h"

/* the off-thread producers' counters (sdk/os.c, sdk/fs.c, render/texpack.c); zeros without them */
__attribute__((weak)) void albw_os_main_waits(uint64_t out[3]) { out[0] = out[1] = out[2] = 0; }
__attribute__((weak)) void albw_fs_romfs_stats(uint32_t out[4]) { out[0] = out[1] = out[2] = out[3] = 0; }
__attribute__((weak)) uint32_t albw_texpack_worker_us(void) { return 0; }
extern int albw_mem_ss_region(int i, uint8_t **base, uint32_t *committed) __attribute__((weak));

#define PERF_FRAME_MS_LINES 1000

static struct {
    int on;                 /* any hook does anything (summary or ALBW_FRAME_MS) */
    int summary, every;     /* ALBW_PERF != 0, == 2 */
    long frame_ms_lim;      /* ALBW_FRAME_MS, -1 = off */
    uint64_t interval_ns;
    uint64_t t_init;
    pthread_t tid;          /* the main/GL thread */
    int gpu_sw;             /* llvmpipe / softpipe */
    int done;               /* the total line was printed */
    long fm_lines;
    /* counter snapshots: at the last present (any thread) and at the frame start (main thread); c_snap and
     * area_snap are this present's, taken before the core is released for the swap (perf_present_snap) */
    PsCounters c_pres, c_start, c_snap;
    int32_t area_snap;
    uint64_t t_pres;        /* the primary present's stamp (taken just before the swap) */
    uint64_t pace_t0;
    uint64_t core_t0;       /* perf_core_wait_begin's stamp (0: none since the last frame start) */
} g_perf;
static PsFrameState g_pf;
static PsWindow g_pwin;
static PsPolicy g_ppol;
static PsSession g_psess;
static PsSelf g_pself;      /* perf.c's own cost: the "self=" of the total line */

#define PERF_MAIN() (g_perf.on && pthread_self() == g_perf.tid)

void albw_perf_scope_begin(int id) {
    if (PERF_MAIN()) { ps_self_event(&g_pself); ps_scope_push(&g_pf.sc, id, plat_ticks_ns()); }
}
void albw_perf_scope_end(int id) {
    if (PERF_MAIN()) { ps_self_event(&g_pself); ps_scope_pop(&g_pf.sc, id, plat_ticks_ns()); }
}
void albw_perf_shader_note(int binary) {
    if (PERF_MAIN()) { ps_self_event(&g_pself); ps_frame_shader(&g_pf, binary); }
}
/* pace_restart (Esc menu, name entry, prewarm, plat_init, state load, background pause): every pause path */
void albw_perf_discontinuity(void) {
    if (g_perf.on) ps_frame_discontinuity(&g_pf);
}
/* albw_ss_committed (do_save, synchronously on the main thread): the frame in progress saved a state */
void albw_perf_ss_saved(void) {
    if (g_perf.on) ps_frame_saved(&g_pf);
}

/* the pacer's mode, in the "pace:" names (pace_trace) */
static const char *perf_mode(void) {
    int speed = g_dbg_speed;
    int locked = speed == 100 && g_vsync_lock && g_pace.locked;
    return g_pcfg.legacy ? (locked ? "legacy-vsync-lock" : "legacy")
         : speed <= 0 ? "unlimited" : speed != 100 ? "speed" : locked ? "vsync-lock"
         : g_sub.active ? (g_sub.lost ? "120-lost" : "120-subframes") : g_vsync_k ? "soft+vsync" : "soft";
}
/* the pacer's period P (pace_frame_after), 0 when unlimited */
static uint64_t perf_period_ns(void) {
    int speed = g_dbg_speed;
    if (speed <= 0) return 0;
    int locked = speed == 100 && g_vsync_lock && g_pace.locked;
    return locked ? pace_lock_period(g_vsync_k, g_vsync_hz) : pace_grid_ns(1, speed);
}

/* the scene manager's {course, scene} (data_00709DF8: a guest pointer; +0x18 s8, +0x1C s32), validated as
 * runtime/debug_spawn.c dbg_guest_ptr does; -1 when there is none */
static int32_t perf_area(void) {
    extern char data_00709DF8[];
    uint32_t mgr = 0;
    memcpy(&mgr, data_00709DF8, 4);
    if (!mgr) return -1;
    const uint8_t *mp = NULL;
    if (albw_mem_ss_region) {
        for (int r = 0; r < 2 && !mp; r++) {
            uint8_t *base = NULL;
            uint32_t committed = 0;
            if (albw_mem_ss_region(r, &base, &committed) != 0 || !base || committed < 0x20u) continue;
            uint64_t rva = (uint64_t)(uintptr_t)base;
            if ((uint64_t)mgr >= rva && (uint64_t)mgr - rva <= (uint64_t)committed - 0x20u) mp = base + ((uint64_t)mgr - rva);
        }
        if (!mp) return -1;
    } else mp = (const uint8_t *)(uintptr_t)mgr;
    int32_t scene = 0;
    memcpy(&scene, mp + 0x1C, 4);
    return PS_AREA((int8_t)mp[0x18], scene);
}

/* the price of one scope / note hook call for self= (4.9): the same thread check, clock read and push / pop,
 * timed once at init (timing every call would double its cost) */
static double perf_hook_ns(void) {
    enum { K = 256 };
    PsScopes sc;
    ps_scope_reset(&sc);
    uint64_t a = plat_ticks_ns();
    for (int i = 0; i < K; i++) {
        if (pthread_self() == g_perf.tid) ps_scope_push(&sc, PS_EXEC, plat_ticks_ns());
        if (pthread_self() == g_perf.tid) ps_scope_pop(&sc, PS_EXEC, plat_ticks_ns());
    }
    return (double)(plat_ticks_ns() - a) / (2.0 * K);
}
/* the producers' counters (4.3) */
static void perf_counters(PsCounters *c) {
    albw_os_main_waits(c->mw);
    albw_fs_romfs_stats(c->rfs);
    c->tpw = albw_texpack_worker_us();
    c->tex = render_stats().tex_uploads;
}

/* one output line, newline added, in a single fwrite: on Windows stderr is unbuffered (loader.c) and redirected to
 * albw.log, and msvcrt's fprintf then writes a byte at a time (about 0.7 ms for a frame-ms line on the main
 * thread, against 6 us for one fwrite: review round 5). b (cap bytes) holds a line formatted into at most
 * cap - 1 bytes (PERF_FMT), so the newline replaces its NUL and no byte of the line is lost */
#define PERF_FMT(b) (b), (sizeof(b) - 1)
static void perf_emit(char *b, size_t cap) {
    if (cap < 2) return;
    size_t n = strnlen(b, cap - 2);
    b[n] = '\n';
    fwrite(b, 1, n + 1, stderr);
}

/* a start-up notice, through perf_emit like every other perf.c line */
static void perf_note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void perf_note(const char *fmt, ...) {
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(PERF_FMT(b), fmt, ap);
    va_end(ap);
    perf_emit(b, sizeof b);
}
static void perf_env_notice(const char *name, const char *v, const char *want) {
    perf_note("platform: perf: ignoring %s=%.16s (%s)", name, v, want);
}

/* plat_init, the GL context current: settings (read once), the main thread, the clock origin */
static void perf_init(void) {
    int bad = 0;
    const char *e = getenv("ALBW_PERF");
    long mode = ps_env_long(e, 0, 2, 1, &bad);
    if (bad) perf_env_notice("ALBW_PERF", e, "0, 1 or 2");
    bad = 0;
    e = getenv("ALBW_PERF_INTERVAL");
    long iv = ps_env_long(e, 1, 3600, 10, &bad);
    if (bad) perf_env_notice("ALBW_PERF_INTERVAL", e, "whole seconds 1..3600");
    bad = 0;
    e = getenv("ALBW_FRAME_MS");
    long fm = ps_env_long(e, 0, 100000, -1, &bad);
    if (bad) perf_env_notice("ALBW_FRAME_MS", e, "milliseconds 0..100000");
    memset(&g_perf, 0, sizeof g_perf);
    g_perf.summary = mode != 0;
    g_perf.every = mode == 2;
    g_perf.frame_ms_lim = fm;
    g_perf.interval_ns = (uint64_t)iv * 1000000000ull;
    g_perf.on = g_perf.summary || fm >= 0;
    g_perf.tid = pthread_self();
    g_perf.t_init = plat_ticks_ns();
    const char *rnd = (const char *)glGetString(GL_RENDERER);
    g_perf.gpu_sw = rnd && (strstr(rnd, "llvmpipe") || strstr(rnd, "softpipe"));
    ps_frame_init(&g_pf);
    ps_window_reset(&g_pwin);
    memset(&g_ppol, 0, sizeof g_ppol);
    memset(&g_psess, 0, sizeof g_psess);
    ps_self_init(&g_pself, g_perf.on ? perf_hook_ns() : 0.0);
    if (!g_perf.summary) perf_note("platform: perf: summary off (ALBW_PERF=0)");
    else if (g_perf.every) perf_note("platform: perf: every summary window printed (ALBW_PERF=2)");
    if (g_perf.summary && iv != 10) perf_note("platform: perf: summary window %ld s (ALBW_PERF_INTERVAL)", iv);
    if (fm >= 0) perf_note("platform: perf: slow-frame breakdown over %ld ms (ALBW_FRAME_MS)", fm);
}

/* plat_end_frame, before albw_sched_block_begin: the main thread still holds the app core, so no other game
 * thread runs. The counters and the area at the present boundary: worker RomFS reads / texpack lookups done
 * during the swap belong to the next frame, and a course change on a game thread during the swap can neither
 * land in this frame nor tear the {course, scene} read */
static void perf_present_snap(void) {
    if (!g_perf.on) return;
    uint64_t t = plat_ticks_ns();
    perf_counters(&g_perf.c_snap);
    g_perf.area_snap = perf_area();
    ps_self_add(&g_pself, plat_ticks_ns() - t);
}
/* immediately before the primary swap: only the stamp t_pres. Frame n's record is built after the swap returns
 * (perf_present_end), so formatting, printing and a window close's sorting never delay the swap itself */
static void perf_present_begin(void) {
    if (!g_perf.on) return;
    ps_self_event(&g_pself);
    g_perf.t_pres = plat_ticks_ns();
}
/* after the primary swap returned at t (plat_end_frame's stamp, which the pacer's fast-swap test also reads, so
 * this hook's own work never delays it): frame n's record (it ends at t_pres) from perf_present_snap's
 * counters and area, the swap's duration, the slow-frame line, the summary window. This work falls in frame
 * n+1's wait part, ahead of the pacer's sleep */
static void perf_present_end(uint64_t t) {
    if (!g_perf.on) return;
    PsIn in;
    memset(&in, 0, sizeof in);
    in.frame = g_plat_frames;
    ps_counters_in(&g_perf.c_snap, &g_perf.c_pres, &g_perf.c_start, &in);
    g_perf.c_pres = g_perf.c_snap;
    in.period_ns = perf_period_ns();   /* used only when no frame_pace ran since the last present */
    in.speed = g_dbg_speed;
    in.area = g_perf.area_snap;
    PsFrame fr;
    ps_frame_present(&g_pf, g_perf.t_pres, &in, &fr);
    ps_frame_swapped(&g_pf, t);
    char line[PS_LINE_MAX];
    if (fr.flags & PF_A) {   /* every area change, whatever the frame time: a suite windows the frames after it */
        ps_format_area_marker(PERF_FMT(line), &fr);
        perf_emit(line, sizeof line);
    }
    if (g_perf.frame_ms_lim >= 0 && !(fr.flags & PF_X) && fr.frame_ms > (double)g_perf.frame_ms_lim) {
        if (g_perf.fm_lines < PERF_FRAME_MS_LINES) {
            ps_format_frame_ms(PERF_FMT(line), &fr);
            perf_emit(line, sizeof line);
        } else if (g_perf.fm_lines == PERF_FRAME_MS_LINES) {
            snprintf(PERF_FMT(line), "frame-ms: further lines suppressed");
            perf_emit(line, sizeof line);
        }
        g_perf.fm_lines++;
    }
    if (g_perf.summary) {
        PsStats st;
        ps_session_add(&g_psess, &fr);
        if (ps_window_add(&g_pwin, &fr, g_perf.interval_ns, &st) &&
            ps_policy_print(&g_ppol, &st, g_perf.t_pres, g_perf.every)) {
            ps_format_summary(PERF_FMT(line), (long)((g_perf.t_pres - g_perf.t_init) / 1000000000ull), &st, perf_mode(),
                              g_dbg_speed, g_perf.gpu_sw);
            perf_emit(line, sizeof line);
        }
    }
    /* perf.c's own cost this frame: this hook and the frame-start hook measured, every other hook call priced */
    ps_self_add(&g_pself, plat_ticks_ns() - t);
    ps_self_frame(&g_pself);
}
/* around frame_pace (the pacer's sleep, spin and late-start delay). At its end, the period and speed it paced
 * with (g_pace.locked as pace_frame_after saw it): the interval ending at the next present is judged by them */
static void perf_pace_begin(void) {
    if (!g_perf.on) return;
    ps_self_event(&g_pself);
    g_perf.pace_t0 = plat_ticks_ns();
}
static void perf_pace_end(void) {
    if (!g_perf.on) return;
    ps_self_event(&g_pself);
    uint64_t t = plat_ticks_ns();
    ps_frame_paced(&g_pf, t > g_perf.pace_t0 ? t - g_perf.pace_t0 : 0, perf_period_ns(), g_dbg_speed);
}
/* immediately before albw_sched_block_end: the wait to get the app core back starts (core_wait) */
static void perf_core_wait_begin(void) {
    if (!g_perf.on) return;
    ps_self_event(&g_pself);
    g_perf.core_t0 = plat_ticks_ns();
}
/* the last statement of plat_end_frame, after albw_sched_block_end: the next frame's work starts */
static void perf_frame_start(void) {
    if (!g_perf.on) return;
    uint64_t t = plat_ticks_ns();
    ps_frame_core_waited(&g_pf, g_perf.core_t0 && t > g_perf.core_t0 ? t - g_perf.core_t0 : 0);
    g_perf.core_t0 = 0;
    ps_frame_start(&g_pf, t);
    albw_os_main_waits(g_perf.c_start.mw);
    albw_fs_romfs_stats(g_perf.c_start.rfs);
    ps_self_add(&g_pself, plat_ticks_ns() - t);
}
/* plat_ss_loaded: the loading process's open scopes are gone; the frame is excluded */
static void perf_ss_loaded(void) {
    if (g_perf.on) ps_frame_loaded(&g_pf);
}
/* plat_shutdown (window close, quit, ALBW_ROUTE ...;quit, the update handoff, Reset game): the session */
static void perf_shutdown(void) {
    if (!g_perf.summary || g_perf.done) return;
    g_perf.done = 1;
    PsStats st;
    ps_session_stats(&g_psess, &st);
    char line[PS_LINE_MAX];
    ps_format_total(PERF_FMT(line), (long)((plat_ticks_ns() - g_perf.t_init) / 1000000000ull), &st, perf_mode(),
                    ps_self_mean_us(&g_pself), ps_self_max_us(&g_pself));
    perf_emit(line, sizeof line);
}
