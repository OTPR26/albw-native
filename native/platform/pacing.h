/* The 60 Hz master clock and the frame pacer's arithmetic: pure C (no SDL, no GL, no clock reads,
 * no sleeps), so native/platform/test/pacing_test.c runs it on the host, 32- and 64-bit.
 *
 * One clock for the whole frame: platform.c's pacer (plat_end_frame, the Esc menu / name entry loops)
 * and sdk/gfx.c's vblank counter (nngxCheckVSync / WaitVSync, through plat_vblank_count /
 * plat_vblank_until) read the same PaceClock on the plat_ticks_ns() timeline, so the game's vblank
 * steps exactly where the pacer wakes (software pacing) or where the swap returns (vsync lock).
 *
 * The grid is exact: vblank n of a segment is at epoch + ceil(n * 1e9 / 60) ns (speed 100), computed
 * by quotient / remainder so it neither drifts (no 16.667 ms truncation) nor overflows 64 bits.
 * Debug > Speed scales the rate (percent of 60 Hz); a segment starts again (epoch, base) when the
 * pacer re-anchors it, and the count never goes back.
 *
 * Callers pass `now`; nothing here allocates or blocks. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define PACE_NS_PER_S      1000000000ull
#define PACE_PERIOD_NS     16666667ull     /* one 60 Hz frame, rounded up (the default lock period) */
#define PACE_SPEED_MAX     10000           /* Debug > Speed: percent of 60 Hz, clamped for the grid */
#define PACE_CATCHUP_NS    100000000ull    /* a frame later than this re-phases the grid at now */
#define PACE_SPIN_US_DEFAULT 1200          /* ALBW_PACE_SPIN_US: the spin tail before a wake */
#define PACE_SPIN_US_MAX   4000
#define PACE_HEADROOM_NS   2500000ull      /* late start: kept free before the vblank */
#define PACE_WORK_FLOOR_NS 1000000ull      /* late start: the work estimate is never below 1 ms */
#define PACE_LATE_MIN_NS   500000ull       /* late start: a shorter delay is not worth taking */
#define PACE_WARMUP        30              /* late start: frames measured before any delay */
#define PACE_SPIKE_HOLD    30              /* late start: frames without delay after a work spike */
#define PACE_MISS_HOLD     120             /* ... after a missed / late frame */
#define PACE_MISS_WIDEN_NS 2000000ull      /* late start: a miss widens the headroom by 2 ms (at most a period) */
#define PACE_CLEAN_FRAMES  1800            /* ... and 30 s without one narrow it again */
#define PACE_CLEAN_NARROW_NS 500000ull     /* ... by 0.5 ms */
#define PACE_SWAP_FAST_NS  500000ull       /* a swap back within 0.5 ms of the submit did not wait */

/* ------------------------------------------------------------------ the exact grid */

/* the grid rate: Debug > Speed percent, unlimited (0) and nonsense counted as 100 */
static inline int pace_speed_grid(int speed) {
    return speed <= 0 ? 100 : speed > PACE_SPEED_MAX ? PACE_SPEED_MAX : speed;
}

/* offset of grid point n: ceil(n * 1e9 * 100 / (60 * speed)) = ceil(n * 5e9 / (3 * speed)) ns;
 * saturates instead of wrapping (n beyond ~10^14 frames) */
static inline uint64_t pace_grid_ns(uint64_t n, int speed) {
    const uint64_t num = 5000000000ull, den = 3ull * (uint64_t)pace_speed_grid(speed);
    uint64_t q = n / den, r = n % den;
    if (q >= UINT64_MAX / num - 1) return UINT64_MAX;
    return q * num + (r * num + den - 1) / den;
}

/* grid points passed after dt ns: the largest n with pace_grid_ns(n) <= dt (its exact inverse) */
static inline uint64_t pace_grid_index(uint64_t dt, int speed) {
    const uint64_t num = 5000000000ull, den = 3ull * (uint64_t)pace_speed_grid(speed);
    return (dt / num) * den + (dt % num) * den / num;
}

/* ------------------------------------------------------------------ the clock */

typedef struct PaceClock {
    uint64_t epoch_ns;   /* the time of vblank `base` (the segment's start) */
    uint64_t base;       /* the vblank count at epoch_ns */
    int speed;           /* the segment's rate (pace_speed_grid) */
} PaceClock;

/* vblanks so far at `now` (monotonic in now) */
static inline uint64_t pace_clock_count(const PaceClock *c, uint64_t now) {
    return now <= c->epoch_ns ? c->base : c->base + pace_grid_index(now - c->epoch_ns, c->speed);
}

/* when the count reaches n (n <= base: the segment's start) */
static inline uint64_t pace_clock_time(const PaceClock *c, uint64_t n) {
    if (n <= c->base) return c->epoch_ns;
    uint64_t off = pace_grid_ns(n - c->base, c->speed);
    return off > UINT64_MAX - c->epoch_ns ? UINT64_MAX : c->epoch_ns + off;
}

/* a new segment: vblank n at `now`, at `speed`; n below the count at now is raised to it, so the count
 * never goes back */
static inline uint64_t pace_clock_anchor(PaceClock *c, uint64_t now, uint64_t n, int speed) {
    uint64_t cur = pace_clock_count(c, now);
    if (n < cur) n = cur;
    c->epoch_ns = now;
    c->base = n;
    c->speed = pace_speed_grid(speed);
    return n;
}

/* the grid restarts at now (Debug > Speed changed, a pause ended): the nearer of the last and the next
 * vblank moves to now; returns the count at now */
static inline uint64_t pace_clock_snap(PaceClock *c, uint64_t now, int speed) {
    uint64_t n = pace_clock_count(c, now);
    uint64_t tp = pace_clock_time(c, n), tn = pace_clock_time(c, n + 1);
    if (tp > now) tp = now;
    if (tn > now && tn - now < now - tp) n++;
    return pace_clock_anchor(c, now, n, speed);
}

/* a vblank now (unlimited speed: every frame; a frame over PACE_CATCHUP_NS late): the count steps */
static inline uint64_t pace_clock_step(PaceClock *c, uint64_t now, int speed) {
    return pace_clock_anchor(c, now, pace_clock_count(c, now) + 1, speed);
}

/* vsync lock: the swap returned at now, at the panel's vblank. The nearer grid vblank moves to now (the
 * next one steps now, a missed refresh two), so the grid follows the panel and the game's vblank is the
 * panel's (within about 1 %: the lock needs the panel at k x 60 Hz). Every locked swap is a vblank past
 * the last one's (*frame): a swap that did not wait, nearer the last vblank, still steps the count, so
 * the game's vblank wait ends with it (not a period later) and pace_lock_step sees the short frames and
 * drops the lock within 3. *frame = the swap's vblank; returns it (the count at now). */
static inline uint64_t pace_clock_lock(PaceClock *c, uint64_t *frame, uint64_t now) {
    uint64_t n = pace_clock_count(c, now);
    uint64_t tp = pace_clock_time(c, n), tn = pace_clock_time(c, n + 1);
    if (tp > now) tp = now;
    if (tn > now && tn - now < now - tp) n++;
    if (n <= *frame) n = *frame + 1;
    *frame = pace_clock_anchor(c, now, n, 100);
    return *frame;
}

/* ------------------------------------------------------------------ software pacing */

enum { PACE_SOFT_WAIT = 0, PACE_SOFT_LATE = 1, PACE_SOFT_REPHASE = 2, PACE_SOFT_UNLIMITED = 3, PACE_SOFT_SPEED = 4 };

/* one frame of the software pacer at `now` (Debug > Speed `speed`, 0 = unlimited). *frame is the
 * vblank of its last frame. Returns the time to sleep until (0: none) and *ev what happened:
 *   WAIT       the next vblank after the last frame's, on the grid
 *   LATE       that vblank passed: the next one after now (a late frame waits for the next vblank, as
 *              on the console; nothing bursts to catch up and the grid's phase stays)
 *   REPHASE    more than PACE_CATCHUP_NS late: a vblank now, the grid starts again here, no sleep
 *   UNLIMITED  speed 0: a vblank every frame, no sleep (the game's vblank waits pass at once)
 *   SPEED      Debug > Speed changed: the grid restarts at now at the new rate (then as WAIT) */
static inline uint64_t pace_soft_step(PaceClock *c, uint64_t *frame, uint64_t now, int speed, int *ev) {
    int e = PACE_SOFT_WAIT;
    if (speed <= 0) {
        *frame = pace_clock_step(c, now, 100);
        if (ev) *ev = PACE_SOFT_UNLIMITED;
        return 0;
    }
    if (pace_speed_grid(speed) != c->speed) {
        *frame = pace_clock_snap(c, now, speed);
        e = PACE_SOFT_SPEED;
    }
    uint64_t n = *frame + 1, t = pace_clock_time(c, n);
    if (t <= now) {
        if (now - t > PACE_CATCHUP_NS) {
            *frame = pace_clock_step(c, now, speed);
            if (ev) *ev = PACE_SOFT_REPHASE;
            return 0;
        }
        n = pace_clock_count(c, now) + 1;
        t = pace_clock_time(c, n);
        e = PACE_SOFT_LATE;
    }
    *frame = n;
    if (ev) *ev = e;
    return t;
}

/* ALBW_PACE_LATE_NOW (platform.c pace_soft; on by default on Android): a LATE frame is shown at once instead of
 * waiting for the vblank after now - the vblank that just passed is this frame's. Applied to pace_soft_step's
 * result: for a LATE event *frame becomes the vblank count at now and there is no sleep (0); every other event
 * keeps its target, so frames that make the deadline stay on the grid and the grid keeps its phase. */
static inline uint64_t pace_soft_late_now(const PaceClock *c, uint64_t *frame, uint64_t now, int ev, uint64_t target) {
    if (ev != PACE_SOFT_LATE) return target;
    *frame = pace_clock_count(c, now);
    return 0;
}

/* two-stage wake: the coarse sleep that ends spin_ns before target (all of it with spin_ns 0) */
static inline uint64_t pace_coarse_ns(uint64_t now, uint64_t target, uint64_t spin_ns) {
    if (target <= now) return 0;
    uint64_t left = target - now;
    return left > spin_ns ? left - spin_ns : 0;
}

static inline void pace_cpu_relax(void) {
#if defined(__i386__) || defined(__x86_64__)
    __builtin_ia32_pause();
#elif defined(__aarch64__) || (defined(__arm__) && defined(__ARM_ARCH) && __ARM_ARCH >= 7)
    __asm__ volatile("yield");
#endif
}

/* ------------------------------------------------------------------ vsync lock */

/* k >= 1 with |hz / k - 60| < 0.75 (the game's speed within about 1 % of 60 Hz when the swap paces
 * it), 1 for an unknown rate, 0 for none (144, 165, 75, 50 Hz ...) */
static inline int pace_vsync_multiple(float hz) {
    if (hz <= 0) return 1;
    int k = (int)(hz / 60.0f + 0.5f);
    if (k < 1 || k > 8) return 0;
    float d = hz / (float)k - 60.0f;
    return d < 0.75f && d > -0.75f ? k : 0;
}

/* the swap alone can pace 60 Hz: the driver runs the interval asked for (not a clamped one) and it is
 * a 60 Hz multiple of the panel */
static inline int pace_vsync_lockable(int got, int want, float hz) {
    return got >= 1 && got == want && (hz <= 0 || pace_vsync_multiple(hz) == got);
}

/* vsync auto's swap interval (plat_apply_vsync): k refreshes per swap on a display at about k x 60 Hz, so
 * the swap paces 60 Hz (pace_vsync_lockable), 0 on any other rate (the software pacer alone).
 * one_refresh (the Windows build, PACE_VSYNC_AUTO_ONE_REFRESH): at most 1, so 120 / 180 / 240 Hz run one
 * refresh per swap plus the 60 Hz software pacer, as VSync On does. Interval 2 there came back every
 * 20.8 ms (Windows 11, NVIDIA, G-Sync: a 48 Hz VRR floor) and the lock, which drops only on swaps that are
 * too fast, kept the game at 48 fps and about 80 % speed. Linux keeps k until there is data. */
static inline int pace_vsync_auto(float hz, int one_refresh) {
    int k = pace_vsync_multiple(hz);
    return one_refresh && k > 1 ? 1 : k;
}
#ifdef ALBW_WINDOWS
#define PACE_VSYNC_AUTO_ONE_REFRESH 1
#else
#define PACE_VSYNC_AUTO_ONE_REFRESH 0
#endif

/* VSync Auto (auto_mode) was capped to one refresh per swap: pace_vsync_auto asks for fewer refreshes than the
 * display's 60 Hz multiple (Windows at 120 / 180 / 240 Hz) and the driver runs that interval (got, the |interval|
 * it reports). 0 for VSync On / Off, 60 Hz, 144 / 165 Hz, an unknown rate, a refused interval (got 0: no vsync,
 * the pacer alone, as VSync Off), and every rate on other builds (one_refresh 0). */
static inline int pace_vsync_auto_capped(int auto_mode, float hz, int one_refresh, int got) {
    int want = pace_vsync_auto(hz, one_refresh);
    return auto_mode && got >= 1 && got == want && want < pace_vsync_multiple(hz);
}

/* whether the software pacer shows a LATE frame at once (pace_soft_late_now). flag: ALBW_PACE_LATE_NOW, or the
 * platform's default when unset (on for Android); flag_set: the variable was given. Unset, capped Auto turns it on
 * too: a driver whose interval-1 swap blocks until the next refresh returns a frame that missed its 60 Hz vblank
 * past it, and waiting for the vblank after that holds a 10-16 ms frame for 4 refreshes (30 fps on a 120 Hz
 * laptop panel). ALBW_PACE_LATE_NOW=0 keeps the wait. */
static inline int pace_late_now_on(int flag, int flag_set, int auto_capped) {
    return flag || (!flag_set && auto_capped);
}

/* one locked swap: k refreshes */
static inline uint64_t pace_lock_period(int k, float hz) {
    return hz > 0 && k > 0 ? (uint64_t)(k * 1e9 / hz) : PACE_PERIOD_NS;
}

/* the lock's state: last = the previous frame's time (0: none, the next frame measures nothing);
 * fast = frames in a row faster than the panel; ok = frames on the panel's clock since the last
 * failure; wait = frames before the next try */
typedef struct PaceLock { uint64_t last; int locked, fails, ok, fast; long wait; } PaceLock;

enum { PACE_LOCK_HOLD = 0, PACE_LOCK_LOST = 1, PACE_LOCK_TRY = 2 };

/* one frame at `now` while the lock is possible (speed 100, the swap interval a 60 Hz multiple): the
 * lock stays while frames come at the panel's period or slower, ends after 3 in a row shorter than
 * 92 % of it (LOST: retried after 60 << fails frames, fails reset by 600 frames = 10 s on the panel's
 * clock), and is tried again when the wait ends (TRY). fast_swap: this swap came back without waiting
 * (pace_swap_fast); then a frame under 96 % is short too (the late start's delay and a late wake can
 * pad a non-waiting frame to over 92 %). *d = the frame time measured (0: none). */
static inline int pace_lock_step(PaceLock *p, uint64_t now, uint64_t period, int fast_swap, uint64_t *d_out) {
    uint64_t d = p->last && now > p->last ? now - p->last : 0;
    int ev = PACE_LOCK_HOLD;
    p->last = now;
    if (p->locked && d) {
        int fast = d * 100 < period * 92 || (fast_swap && d * 100 < period * 96);
        if (fast) p->fast++;
        else p->fast = 0;
        if (!fast && d * 100 <= period * 108 && ++p->ok == 600) p->fails = 0;
    }
    if (p->locked && p->fast >= 3) {
        p->locked = 0;
        p->ok = p->fast = 0;
        p->wait = 60l << (p->fails < 6 ? p->fails : 6);
        p->fails++;
        ev = PACE_LOCK_LOST;
    } else if (!p->locked) {
        if (p->wait > 0) p->wait--;
        else p->locked = 1, p->fast = 0, ev = PACE_LOCK_TRY;
    }
    if (d_out) *d_out = d;
    return ev;
}

/* ------------------------------------------------------------------ adaptive late start */

/* the game's work per frame: start = when the pacer returned to the game, end = its frame submitted
 * (the last composite before the swap); skip = this frame paused (Esc menu, name entry, prewarm),
 * so it measures nothing */
typedef struct PaceWork { uint64_t start, end; int skip; } PaceWork;

/* this frame's work sample (1) or none (0); starts the next frame's measurement empty */
static inline int pace_work_take(PaceWork *w, uint64_t *work) {
    int ok = !w->skip && w->start && w->end > w->start;
    if (ok) *work = w->end - w->start;
    w->skip = 0;
    w->end = 0;
    return ok;
}

/* the smoothed work estimate: rises at once to a longer frame, falls by 1/32 of the gap per frame;
 * hold = frames left without any delay (after a spike or a missed frame); headroom_extra = headroom
 * added by misses (a GPU-bound game: its frame needs more than the work the CPU measures), narrowed
 * again by clean_frames = frames without a miss */
typedef struct PaceLate {
    uint64_t est, headroom_extra;
    int samples, hold;
    unsigned spikes, misses, clean_frames;
} PaceLate;

static inline void pace_late_reset(PaceLate *l) {
    l->est = 0;
    l->samples = 0;
    l->hold = 0;
    l->headroom_extra = 0;
    l->clean_frames = 0;
}

/* a missed or late frame (the swap came a refresh late): no delay for PACE_MISS_HOLD frames, and 2 ms
 * more headroom from then on (at most a period), so a GPU-bound frame does not miss again every
 * PACE_MISS_HOLD frames (a stutter every 2 s) */
static inline void pace_late_miss(PaceLate *l) {
    l->misses++;
    if (l->hold < PACE_MISS_HOLD) l->hold = PACE_MISS_HOLD;
    l->headroom_extra += PACE_MISS_WIDEN_NS;
    if (l->headroom_extra > PACE_PERIOD_NS) l->headroom_extra = PACE_PERIOD_NS;
    l->clean_frames = 0;
}

/* one frame's work; spike = over the estimate by a quarter + 0.5 ms (no delay for PACE_SPIKE_HOLD).
 * The spike sees the raw work; the estimate takes at most a period of it, so a multi-second frame (a
 * window drag, a keepalive present) does not keep the late start off for seconds after the hold. */
static inline void pace_late_sample(PaceLate *l, uint64_t work, int missed) {
    uint64_t w = work > PACE_PERIOD_NS ? PACE_PERIOD_NS : work;
    if (!l->samples) {
        l->est = w;
    } else if (work > l->est) {
        if (work > l->est + l->est / 4 + PACE_LATE_MIN_NS) {
            l->spikes++;
            if (l->hold < PACE_SPIKE_HOLD) l->hold = PACE_SPIKE_HOLD;
        }
        l->est = w;
    } else {
        l->est -= (l->est - w) / 32;
    }
    if (l->samples < 1000000) l->samples++;
    if (missed) pace_late_miss(l);
}

/* the delay before the next frame starts (after the swap returned): period - (work + headroom +
 * headroom_extra), 0 while warming up, holding off, or without room; at most 3/4 of the period. Call
 * once per frame. Every frame past the hold and the warm-up is a clean one (with or without room for a
 * delay, so a wide headroom cannot stick); PACE_CLEAN_FRAMES of them narrow headroom_extra by
 * PACE_CLEAN_NARROW_NS. */
static inline uint64_t pace_late_delay(PaceLate *l, uint64_t period, uint64_t headroom) {
    if (l->hold > 0) {
        l->hold--;
        return 0;
    }
    if (l->samples < PACE_WARMUP) return 0;
    if (l->headroom_extra && ++l->clean_frames >= PACE_CLEAN_FRAMES) {
        l->headroom_extra = l->headroom_extra > PACE_CLEAN_NARROW_NS ? l->headroom_extra - PACE_CLEAN_NARROW_NS : 0;
        l->clean_frames = 0;
    }
    headroom += l->headroom_extra;
    uint64_t est = l->est < PACE_WORK_FLOOR_NS ? PACE_WORK_FLOOR_NS : l->est;
    if (period <= est + headroom) return 0;
    uint64_t d = period - est - headroom, cap = period / 4 * 3;
    if (d > cap) d = cap;
    return d < PACE_LATE_MIN_NS ? 0 : d;
}

/* the swap came back within PACE_SWAP_FAST_NS of the frame's submit (work_end, 0: none): it did not
 * wait for a refresh */
static inline int pace_swap_fast(uint64_t work_end, uint64_t now) {
    return work_end && now >= work_end && now - work_end < PACE_SWAP_FAST_NS;
}

/* a swap after a late-started frame (prev_delay: the delay that frame took) came back without waiting:
 * the delay hides it from pace_lock_step (delay + work + a late wake is about a period), so the late
 * start stops (a miss: PACE_MISS_HOLD frames without delay, which show the raw frame time). Returns 1
 * for that miss. */
static inline int pace_late_check_swap(PaceLate *l, uint64_t prev_delay, int fast_swap) {
    if (!prev_delay || !fast_swap) return 0;
    pace_late_miss(l);
    return 1;
}

/* the late start runs only on the unified pacer (not ALBW_PACING_LEGACY=1), with ALBW_LOW_LATENCY on,
 * while the swap paces the game (vsync lock) at 100 % speed */
static inline int pace_late_allowed(int legacy, int low_latency, int locked, int speed) {
    return !legacy && low_latency && locked && speed == 100;
}

/* ------------------------------------------------------------------ locked 120 Hz: two presents per guest tick
 *
 * frame_rate 120 (layout.cfg, Esc > Display > Frame rate; docs/specs/SPEC-frame-interpolation.md 7.1, D8). The game
 * still runs exactly 60 ticks a second on the software grid above; each tick is presented twice on a ~120 Hz display
 * that waits for vsync at swap interval 1: first the frame interpolation's in-between picture (alpha 0.5 between the
 * previous tick and this one, render/interp.h), then the canonical picture of this tick, so the display shows them on
 * two consecutive refreshes.
 *
 * The two clocks stay apart. The guest clock is the software pacer's grid (pace_soft_step, with pace_soft_late_now: a
 * late tick starts at once instead of waiting a whole tick): no swap's return ever moves it (the 60 Hz vsync lock's
 * pace_clock_lock is not used), so the game's vblank never follows a present. Its only re-anchors are the software
 * pacer's own: Debug > Speed, a pause (pace_restart) and a tick over PACE_CATCHUP_NS late. The display keeps its own
 * phase: presents queue in the driver and are shown at its refreshes.
 *
 * Because the two run on different crystals (an exact 60 Hz grid, a 119.88 or 120.0x Hz panel), the presentation slips
 * by a refresh now and then. A display slower than two refreshes per tick makes the tick's presents come back later
 * and later (the second swap waits for the first picture's refresh); once a tick that showed an in-between picture
 * comes back more than PACE_SUB_LATE_DROP_NS past the next guest vblank (or, when the game itself waited inside the tick
 * for that vblank or a later one, past the vblank after the one it waited for: pace_sub_frame), the next tick drops its
 * in-between picture (one present: a slot is given back). The drop is decided at the end of a tick for the next one, so the tick that came
 * back late is late by up to about a refresh (the 119.88 Hz simulation in pacing_test bounds it below half a tick);
 * the guest never steps twice, and the driver's queue does not grow. A faster display shows the canonical picture for
 * an extra refresh now and then. PACE_SUB_LOST_DROPS such ticks within PACE_SUB_LOST_WINDOW ticks whose
 * presents made them late (pace_sub_late_present: frames too slow for two presents a tick - not a tick whose own work
 * ran to or past the vblank, which is late with or without an in-between picture: every tick's presents have until the
 * later of the vblank and its submit plus one refresh, the canonical swap's wait for the in-between picture's
 * refresh) - lateness that persists, not a few transient one-refresh slips, which the drops alone absorb (PR #157 r4) - lose the schedule for
 * 60 << fails ticks (at most PACE_SUB_RETRY_CAP), the last of which tries again; PACE_SUB_FORGIVE ticks in the
 * schedule forgive the failures. A transient episode does not count: a hitch (a tick whose own work ran more than PACE_SUB_LATE_DROP_NS past
 * the vblank: an area load, a texture decode, a shader compile) or a snapped replay (the scene changed) clears the loss
 * window and opens PACE_SUB_GRACE ticks whose late presents still drop but are excused (pace_sub_grace). An episode's
 * grace lasts PACE_SUB_GRACE_MAX ticks at most, and the next one waits for PACE_SUB_GRACE_COOL ticks judged without
 * one, so a display too slow for two presents a tick cannot hide behind hitches or snaps that keep coming; ticks in a
 * grace do not count toward PACE_SUB_FORGIVE.
 * While lost, every tick presents the canonical picture alone at the same swap interval 1 on the
 * same software grid (pace_sub_asks_interval1): no loss or retry changes the swap interval or re-anchors the guest
 * clock, and the 60 Hz vsync lock never runs for it (on a VRR panel its interval 2 waits for the panel's minimum rate,
 * 48 Hz on a 48-120 Hz panel, and the lock only drops swaps that are too fast: PR #157's 48 fps).
 *
 * A tick shows the canonical picture alone when the replay snapped or failed (no in-between picture: counted as a
 * snap), when its present is not exactly one guest vblank after the previous one (a 30 Hz scene, a slow tick: an
 * alpha 0.5 picture would not lie halfway between the two presents), on a drop, and while the caller says the tick
 * may not show one (Debug > Speed, the Esc menu). Maintenance (render_frame_end: shader steps, texture-pack drain,
 * prewarm, op-pool GC, each bounded and resumed on the next tick) runs once per tick after both presents whatever the
 * tick showed, so it always progresses and never writes a texture between the two pictures of a tick. */

#define PACE_SUB_LATE_DROP_NS 4000000ull   /* a sub-frame tick back this late past the next guest vblank: drop the next one */
/* late-from-the-presents ticks within the last PACE_SUB_LOST_WINDOW ticks of the schedule that lose it (every tick
   not lost ages the window, judged or not: a menu's too). PR #157 r4 (Sean's log,
   G-Sync at 120 Hz): 3 within 60 lost it on 3 one-refresh slips in steady play, twice, with nothing late after them;
   each slip's drop had already given its slot back. 6 within 120 (2 s) is lateness that persists: a display too slow
   for two presents a tick (late every other tick) loses within 11 ticks, slips every 24 ticks or more never do */
#define PACE_SUB_LOST_DROPS   6
#define PACE_SUB_LOST_WINDOW  120          /* (at most 128: PaceSub.drops_win) */
#define PACE_SUB_FORGIVE      300          /* ticks in the schedule without a loss that reset the backoff (5 s) */
#define PACE_SUB_RETRY_MAX    3            /* the retry after a loss: 60 << min(fails, PACE_SUB_RETRY_MAX) ticks ... */
#define PACE_SUB_RETRY_CAP    300          /* ... at most 5 s (60, 120, 240, 300, 300 ...) */
#define PACE_SUB_GRACE        60           /* ticks after a hitch or a snap whose late presents do not count */
#define PACE_SUB_GRACE_MAX    180          /* one episode's grace at most, however many hitches renew it (3 s) */
/* ticks after a grace (every tick not lost, judged or not) before the next episode may open one: a whole loss window, so that the late ticks a
   next episode would clear can reach PACE_SUB_LOST_DROPS first (Codex 2026-12-15, loss persistence, F1: 60 with a
   120-tick window let a snap every 30 ticks hide a display slipping 5 times a second) */
#define PACE_SUB_GRACE_COOL   PACE_SUB_LOST_WINDOW
#define PACE_SUB_ALPHA        0.5f         /* the in-between picture: halfway between the previous tick and this one */

/* pace_sub_eligible: why the 2:1 schedule cannot run (PACE_SUB_OK: it can) */
enum {
    PACE_SUB_OK = 0,
    PACE_SUB_OFF,         /* frame_rate 60 */
    PACE_SUB_NO_INTERP,   /* no frame interpolation here (Qt frontend, Android, no renderer) */
    PACE_SUB_LEGACY,      /* ALBW_PACING_LEGACY=1 */
    PACE_SUB_VSYNC_OFF,   /* vsync off (layout.cfg vsync off, --no-vsync) */
    PACE_SUB_HZ,          /* the display does not run at about 120 Hz (an unknown rate included) */
    PACE_SUB_INTERVAL,    /* the driver does not run swap interval 1 */
    PACE_SUB_WINDOW,      /* the top screen is not in the window that waits for vsync (two windows, top hidden; DRM lease) */
    PACE_SUB_REASONS
};

static inline const char *pace_sub_reason_name(int r) {
    static const char *const N[PACE_SUB_REASONS] = {"ok", "frame rate 60", "no frame interpolation here",
                                                    "legacy pacing", "vsync off", "not a 120 Hz display",
                                                    "swap interval 1 refused", "the top screen's window does not wait for vsync"};
    return r >= 0 && r < PACE_SUB_REASONS ? N[r] : "?";
}

/* want: frame_rate 120; interp_ok: frame interpolation runs here; vsync_on: the vsync setting is not off (nor
 * --no-vsync); hz: the primary window's display (0: unknown); interval: the swap interval the driver runs for it (-1:
 * not set yet - everything else is checked); window_ok: the top screen is in that window. force (ALBW_FPS_FORCE, the
 * headless gates): the display checks (vsync, rate, interval) are skipped */
static inline int pace_sub_eligible(int want, int interp_ok, int legacy, int vsync_on, float hz, int interval, int window_ok,
                                    int force) {
    if (!want) return PACE_SUB_OFF;
    if (!interp_ok) return PACE_SUB_NO_INTERP;
    if (legacy) return PACE_SUB_LEGACY;
    if (!force) {
        if (!vsync_on) return PACE_SUB_VSYNC_OFF;
        if (hz <= 0 || pace_vsync_multiple(hz) != 2) return PACE_SUB_HZ;
        if (interval >= 0 && interval != 1) return PACE_SUB_INTERVAL;
    }
    if (!window_ok) return PACE_SUB_WINDOW;
    return PACE_SUB_OK;
}

/* pace_sub_eligible's window_ok: the top screen is in the window whose swaps wait for vsync. separate: two windows;
 * top_waits: the top window is the one that waits (plat_vsync_window: the top one is shown); shared_interval: the video
 * driver keeps one swap interval for all windows (SDL 3's Wayland backend), so with two windows neither waits; lease: a
 * DRM lease (its panel flips on its own) */
static inline int pace_sub_window_ok(int separate, int top_waits, int shared_interval, int lease) {
    if (lease) return 0;
    if (!separate) return 1;
    return top_waits && !shared_interval;   /* shared: the other window's interval 0 is the top one's too */
}

/* plat_apply_vsync's `sub` for pace_vsync_ask: frame_rate 120 keeps plain swap interval 1 whenever its schedule may run
 * (eligible), lost or not. A lost schedule presents one picture a tick on the same software grid, so a loss or a retry
 * never changes the interval. (It used to ask vsync auto's interval 2 and run the 60 Hz vsync lock while lost: on a VRR
 * panel an interval-2 swap waits for the panel's own refresh at its minimum rate, 20.83 ms on a 48-120 Hz panel, a slow
 * swap pace_lock_step does not drop, and the guest clock followed it - 48 ticks a second, PR #157.) */
static inline int pace_sub_asks_interval1(int eligible, int lost) {
    (void)lost;
    return eligible;
}

/* plat_apply_vsync: the swap interval asked for the primary window (0: none) and, in *adaptive, whether an adaptive
 * one (-interval: a late swap tears instead of waiting) is tried first. off: vsync off (layout.cfg, --no-vsync); on:
 * vsync on (else auto); sub: frame_rate 120's 2:1 schedule may run, also while lost (pace_sub_asks_interval1); hz: the
 * primary window's display (0: unknown); one_refresh: vsync auto's build rule (PACE_VSYNC_AUTO_ONE_REFRESH,
 * pace_vsync_auto: at most one refresh on Windows, PR #159).
 * The 2:1 schedule asks for plain interval 1: an adaptive swap that misses its refresh tears and returns at once, so a
 * late in-between picture would never make its tick come back late - no drop, no loss (pace_sub_end), and a torn
 * picture every tick while frames are too slow for two presents. A missed refresh waits instead (SPEC 7.1: the display
 * phase advances over a missed slot) */
static inline int pace_vsync_ask(int off, int on, int sub, float hz, int one_refresh, int *adaptive) {
    int want = off ? 0 : sub ? 1 : on ? 1 : pace_vsync_auto(hz, one_refresh);
    *adaptive = want != 0 && !sub;
    return want;
}

/* the Esc menu's Frame rate row with frame_rate 120: in-between pictures now (ON), the normal 60 Hz pacing until the
 * retry (LOST), or none here (INACTIVE). speed: Debug > Speed; force: ALBW_FPS_FORCE */
enum { PACE_SUB_ST_ON = 0, PACE_SUB_ST_LOST, PACE_SUB_ST_INACTIVE };
static inline int pace_sub_status(int active, int lost, int speed, int force) {
    if (!active || (speed != 100 && !force)) return PACE_SUB_ST_INACTIVE;   /* (another speed: no in-between pictures) */
    return lost ? PACE_SUB_ST_LOST : PACE_SUB_ST_ON;
}

/* the swap-to-swap series (frame_rate 120's histogram, interp_perf's present series): prev = the last swap's return (0:
 * none), restart = when the last pause ended (pace_restart) */
typedef struct PaceSwapSeries { uint64_t prev, restart; } PaceSwapSeries;
static inline void pace_series_restart(PaceSwapSeries *s, uint64_t now) {
    s->prev = 0;
    s->restart = now;
}
/* no sample across what follows (a lost schedule, Debug > Speed: no swaps noted meanwhile) */
static inline void pace_series_stop(PaceSwapSeries *s) { s->prev = 0; }
/* a swap returned at t: the interval since the previous one (0: none). A swap that returned before the last pause ended
 * is from before it (plat_end_frame swaps, then the Esc menu, the name entry or the background pause holds the game, then
 * the pacer notes the swap): it neither gives an interval nor starts the next one, so no pause shows up as an interval */
static inline uint64_t pace_series_note(PaceSwapSeries *s, uint64_t t) {
    if (t <= s->restart) return 0;
    uint64_t d = s->prev && t > s->prev ? t - s->prev : 0;
    s->prev = t;
    return d;
}

enum { PACE_SUB_EV_NONE = 0, PACE_SUB_EV_DROP = 1, PACE_SUB_EV_LOST = 2, PACE_SUB_EV_TRY = 3 };

/* the schedule's state (platform.c, the main thread) */
typedef struct PaceSub {
    int active;            /* pace_sub_eligible said PACE_SUB_OK at the last apply */
    int force;             /* ALBW_FPS_FORCE: never lost */
    int lost;              /* lost: the canonical picture alone until `wait` runs out */
    long wait;             /* ticks before the next try */
    int fails;             /* losses since the last forgiveness */
    int ok;                /* ticks in the schedule since the last loss or forgiveness */
    int counted;           /* this tick is one of the schedule's (pace_sub_show: may show one; pace_sub_end: its ok) */
    int drop_next;         /* the next tick presents the canonical picture alone */
    int have_last;         /* last_count holds the guest vblank of the previous present */
    uint64_t last_count;
    uint64_t drops_win[2]; /* bit i (of 128, [0] the low word): the tick i ticks ago came back late after a sub-frame,
                              because of its presents (pace_sub_win_*; every tick not lost shifts it, judged or not) */
    /* counts: ticks of the schedule (not lost, may show one), in-between pictures shown, ticks without one (by reason),
       late sub-frame ticks, those of them late because of their presents, losses, ticks while lost */
    uint64_t ticks, subs, snaps, gaps, drops, late_ticks, present_late, losses, lost_ticks;
    int grace;             /* ticks left in which late presents are excused (pace_sub_grace) */
    int grace_run;         /* ticks of the current episode's grace so far (at most PACE_SUB_GRACE_MAX) */
    int grace_cool;        /* ticks before another episode may open a grace (PACE_SUB_GRACE_COOL ticks not lost) */
    uint64_t excused;      /* late-from-the-presents ticks in a grace (a hitch's or a scene change's: not counted) */
    /* the game's own vblank wait (pace_sub_frame): ticks of the schedule whose game waited inside the tick for the
       pacer's vblank or a later one, and sub-frame ticks back past the pacer's vblank by more than
       PACE_SUB_LATE_DROP_NS but in time for the one after the game's wait (their next in-between picture kept: the
       drops it excused) */
    uint64_t vwait_ticks, vwait_kept;
    /* ticks of the running schedule (not lost) the caller let show no in-between picture (pace_sub_show's tick_ok 0:
       a menu or overlay, layout editing, a hidden top screen, Debug > Speed): not judged (telemetry, PR #157 r6) */
    uint64_t unjudged;
} PaceSub;

_Static_assert(PACE_SUB_LOST_WINDOW > 0 && PACE_SUB_LOST_WINDOW <= 128, "PaceSub.drops_win holds 128 ticks");
_Static_assert(PACE_SUB_LOST_DROPS > 0 && PACE_SUB_LOST_DROPS <= PACE_SUB_LOST_WINDOW, "PACE_SUB_LOST_DROPS");
_Static_assert(PACE_SUB_GRACE_COOL >= PACE_SUB_LOST_WINDOW, "a grace's cool-down judges a whole loss window");

/* the loss window (drops_win): clear it, age it by a tick (pace_sub_end: every tick not lost), count the late ticks in
   its PACE_SUB_LOST_WINDOW */
static inline void pace_sub_win_clear(PaceSub *s) { s->drops_win[0] = s->drops_win[1] = 0; }
static inline void pace_sub_win_shift(PaceSub *s) {
    s->drops_win[1] = s->drops_win[1] << 1 | s->drops_win[0] >> 63;
    s->drops_win[0] <<= 1;
}
static inline int pace_sub_win_count(const PaceSub *s) {
    const int w = PACE_SUB_LOST_WINDOW;
    uint64_t lo = w >= 64 ? ~0ull : (1ull << (w % 64)) - 1, hi = w >= 128 ? ~0ull : w > 64 ? (1ull << (w % 64)) - 1 : 0;
    return __builtin_popcountll(s->drops_win[0] & lo) + __builtin_popcountll(s->drops_win[1] & hi);
}

static inline void pace_sub_reset(PaceSub *s, int active, int force) {
    for (size_t i = 0; i < sizeof *s; i++) ((unsigned char *)s)[i] = 0;
    s->active = active != 0;
    s->force = force != 0;
}

/* the schedule runs again after a pause in it (inactive: another display, vsync, the setting; platform.c also on a
 * move to another monitor): no previous present to measure a gap from, nothing to drop, and the late ticks from before
 * do not count toward a loss. A loss from before ends too (the display it was measured on may be another one now: a new
 * trial, Codex 2026-12-15 F4); its backoff count (fails) and the counts stay */
static inline void pace_sub_restart(PaceSub *s) {
    s->have_last = 0;
    s->drop_next = 0;
    pace_sub_win_clear(s);
    s->grace = 0;
    s->grace_run = 0;
    s->grace_cool = 0;
    s->lost = 0;
    s->wait = 0;
    s->counted = 0;
}

/* a transient episode began (a hitch: pace_sub_note_work; a snapped replay: pace_sub_show): the late ticks in the loss
 * window were its own (the queued pictures of a load, its uploads waited for in the swaps), and for PACE_SUB_GRACE ticks
 * late presents drop the next in-between picture without counting toward a loss. PR #157 r2: Sean's log lost the
 * schedule 10 times in 205 s, mostly at the title, the file select and area changes, and the doubling backoff then kept
 * 120 off for 70 s. A display too slow for two presents a tick is too slow outside such episodes too: it still loses.
 * Bounded (Codex 2026-12-15, overlay + loss tuning, F1): a hitch or snap within a grace extends it, but an episode's
 * grace ends after PACE_SUB_GRACE_MAX ticks, and the next episode may start only after PACE_SUB_GRACE_COOL ticks
 * judged without a grace - a hitch every 30 ticks (a load that never ends, or late starts a too-slow display makes
 * itself) would otherwise excuse every late present for ever */
static inline void pace_sub_grace(PaceSub *s) {
    if (!s->active || s->lost) return;
    if (!s->grace) {   /* a new episode */
        if (s->grace_cool > 0) return;
        s->grace_run = 0;
        pace_sub_win_clear(s);
    }
    int left = PACE_SUB_GRACE_MAX - s->grace_run;
    s->grace = PACE_SUB_GRACE < left ? PACE_SUB_GRACE : left;
}

/* the tick's submit was work_late past the next guest vblank (pace_sub_work_late; call before pace_sub_end): more than
 * PACE_SUB_LATE_DROP_NS is a hitch. A submit a little past it (a game that waits for the vblank inside its frame, then
 * draws: the title, the file select) is none: pace_sub_late_present gives every tick's presents a refresh after the
 * submit instead */
static inline void pace_sub_note_work(PaceSub *s, uint64_t work_late) {
    if (work_late > PACE_SUB_LATE_DROP_NS) pace_sub_grace(s);
}

/* the next tick should replay its in-between picture (render/interp.h: the sub-frame alpha, 0 otherwise) */
static inline int pace_sub_want_next(const PaceSub *s) {
    return s->active && !s->lost && !s->drop_next;
}

/* at a present: show the in-between picture first (1) or the canonical picture alone (0). have_sub: this tick's replay
 * produced one (paired, published); count: the guest vblank count at the present; tick_ok: the caller lets this tick
 * show one (Debug > Speed 100 %, no Esc menu ...) */
static inline int pace_sub_show(PaceSub *s, int have_sub, uint64_t count, int tick_ok) {
    if (!s->active) return 0;
    int step1 = !s->have_last || count == s->last_count + 1;
    s->last_count = count;
    s->have_last = 1;
    if (s->lost) return 0;
    if (!tick_ok) {
        s->unjudged++;
        return 0;
    }
    s->ticks++;
    s->counted = 1;
    if (s->drop_next) {
        s->drop_next = 0;
        s->drops++;
        return 0;
    }
    if (!have_sub) {   /* (a snap: the scene changed, an area load follows) */
        s->snaps++;
        pace_sub_grace(s);
        return 0;
    }
    if (!step1) {
        s->gaps++;
        return 0;
    }
    s->subs++;
    return 1;
}

/* at the end of a tick (after its presents, at the pacer): late = how far past the next guest vblank the tick came
 * back (pace_sub_late), late_present = the part of it its presents added (pace_sub_late_present); showed_sub: it showed
 * an in-between picture. A late sub-frame tick drops the next tick's in-between picture whatever made it late; only one
 * its presents made late counts toward a loss. Returns PACE_SUB_EV_DROP (the next tick shows the canonical picture
 * alone), _LOST (the canonical picture alone until the retry), _TRY (the backoff ran out: the schedule again from the
 * next tick) or _NONE */
static inline int pace_sub_end(PaceSub *s, int showed_sub, uint64_t late, uint64_t late_present) {
    if (!s->active) return PACE_SUB_EV_NONE;
    int counted = s->counted;
    s->counted = 0;
    if (s->lost) {   /* `wait` ticks of the canonical picture alone: the last of them tries again */
        s->lost_ticks++;
        if (--s->wait > 0) return PACE_SUB_EV_NONE;
        s->lost = 0;
        s->ok = 0;
        s->drop_next = 0;
        pace_sub_win_clear(s);
        return PACE_SUB_EV_TRY;
    }
    pace_sub_win_shift(s);
    int ev = PACE_SUB_EV_NONE, grace = s->grace > 0;
    if (grace) {
        s->grace_run++;
        if (--s->grace == 0) s->grace_cool = PACE_SUB_GRACE_COOL;   /* the next episode after this many ticks */
    } else if (s->grace_cool > 0) {
        s->grace_cool--;
    }
    if (showed_sub && late > PACE_SUB_LATE_DROP_NS) {
        s->late_ticks++;
        if (late_present > PACE_SUB_LATE_DROP_NS) {
            s->present_late++;
            if (grace) s->excused++;   /* a hitch's or a scene change's: drops, does not count */
            else s->drops_win[0] |= 1;
        }
        if (!s->force && (s->drops_win[0] & 1) && pace_sub_win_count(s) >= PACE_SUB_LOST_DROPS) {
            s->lost = 1;
            s->losses++;
            s->wait = 60l << (s->fails < PACE_SUB_RETRY_MAX ? s->fails : PACE_SUB_RETRY_MAX);
            if (s->wait > PACE_SUB_RETRY_CAP) s->wait = PACE_SUB_RETRY_CAP;
            s->fails++;
            s->ok = 0;
            s->drop_next = 0;
            pace_sub_win_clear(s);
            return PACE_SUB_EV_LOST;
        }
        s->drop_next = 1;
        ev = PACE_SUB_EV_DROP;
    }
    /* only ticks of the schedule forgive (not a minimized window's, Debug > Speed's or the Esc menu's: Codex 2026-12-15
       F6), and only judged ones (not a grace's, whose late presents were excused: Codex overlay + loss tuning F4) */
    if (counted && !grace && ++s->ok >= PACE_SUB_FORGIVE) {
        s->fails = 0;
        s->ok = 0;
    }
    return ev;
}

/* the frame a tick's deadline follows (pace_sub_late, pace_sub_late_present, pace_sub_work_late: the guest vblank after
 * it): the pacer's last frame or, when the game itself waited inside the tick for a later guest vblank, that one.
 * waited: the vblank the game's own wait waited for (platform.c plat_vblank_waited: sdk/gfx.c wait_vblank_paced with
 * nothing presented, on the presenting thread; 0: none this tick). work: the tick's own work, from the pacer's return
 * to its submit less the time it blocked in those waits (platform.c g_work, g_sub_blocked; 0: unknown). Such a tick's
 * frame began at that vblank, as a tick the pacer wakes there does, and it has until the next one (plus
 * PACE_SUB_LATE_DROP_NS) - if its own work fit in that: more than a tick of the guest clock plus PACE_SUB_LATE_DROP_NS
 * is a lag whatever it waited for (GPT review 2026-12-15 F1: work until just before the pacer's vblank, a wait for it
 * that ends at once, then 14 ms of draws is about 25 ms of work, and the presents bunch: judged from the pacer's
 * vblank, it drops the next in-between picture). Its submit just past the
 * pacer's vblank is the game's own wait, not a lag, and its presents keep a steady 2:1 cadence. PR #157 r3, Sean's log
 * (120 Hz, G-Sync): in the scenes where the game waits for the vblank at the start of its frame (the title, the file
 * select, several areas) every tick came back 4-6 ms past the pacer's vblank, so every tick that showed an in-between
 * picture dropped the next one - 4033 of 13866, exactly 300 per 600 ticks there, 90 pictures a second. A lag of the work
 * is still judged from the pacer's vblank (no wait, or one that ended before it), and a lag of the draws after the wait
 * from the vblank after the one it waited for (or it presents a vblank late: a gap, pace_sub_show) */
static inline uint64_t pace_sub_frame(const PaceClock *c, uint64_t frame, uint64_t waited, uint64_t work) {
    if (waited <= frame) return frame;
    uint64_t tick = pace_clock_time(c, frame + 1) - pace_clock_time(c, frame);
    return work && work > tick + PACE_SUB_LATE_DROP_NS ? frame : waited;
}

/* telemetry, before pace_sub_end: waited_past = the game's wait this tick ran to the pacer's vblank or past it
 * (pace_sub_frame moved the deadline); late_vblank = how far the tick came back past the pacer's vblank, late = past
 * the deadline pace_sub_frame gave it. A sub-frame tick late from the first and not from the second kept its next
 * in-between picture: a drop the game's wait excused */
static inline void pace_sub_note_vwait(PaceSub *s, int showed_sub, int waited_past, uint64_t late_vblank, uint64_t late) {
    if (!s->active || s->lost || !s->counted) return;
    if (waited_past) s->vwait_ticks++;
    if (showed_sub && late_vblank > PACE_SUB_LATE_DROP_NS && late <= PACE_SUB_LATE_DROP_NS) s->vwait_kept++;
}

/* how far `now` is past the guest vblank after `frame` (the pacer's last frame): 0 in time */
static inline uint64_t pace_sub_late(const PaceClock *c, uint64_t frame, uint64_t now) {
    uint64_t t = pace_clock_time(c, frame + 1);
    return now > t ? now - t : 0;
}

/* how far the tick's submit (work_end, platform.c g_work.end; 0: unknown) was past the guest vblank after `frame` */
static inline uint64_t pace_sub_work_late(const PaceClock *c, uint64_t frame, uint64_t work_end) {
    uint64_t t = pace_clock_time(c, frame + 1);
    return work_end > t ? work_end - t : 0;
}

/* the part of that lateness the tick's presents added (pace_sub_end's loss window): how far `swap_ret` (platform.c: the
 * canonical swap's return, not `now` after the work that follows it - the Esc menu, plat_qol_frame, a render-scale
 * change: Codex 2026-12-15 F2) is past the tick's deadline for its presents: the later of the guest vblank after
 * `frame` and the submit plus one display refresh (work_end: the tick's last composite before the swaps, platform.c
 * g_work.end; 0, or after swap_ret: unknown, the vblank alone; refresh: 0 unknown). Once the frame is submitted the two
 * presents follow: the in-between picture is shown at the next refresh and the canonical swap may wait for it (and
 * the second composite runs between them) - up to a refresh after the submit on a display that keeps up, wherever the
 * submit fell. A tick whose own work ran up to the vblank or past it is late with or without an in-between picture;
 * only what the swaps added beyond that refresh counts. (PR #157 r2, Sean's log: at the title and the file select the
 * game waits for the vblank inside its frame and submits just past it; that refresh was counted, and lost the
 * schedule. r6: the refresh was given only to a submit past the vblank, so one just before it had none - a step of a
 * whole refresh at the vblank - and in 1:3, on swaps that never waited, the 4-4.5 ms second composite and flip of
 * ticks submitted a little early counted, and lost the schedule twice.) A display too slow for two presents a tick
 * makes the canonical swap return more than a refresh after the submit, which counts */
static inline uint64_t pace_sub_late_present(const PaceClock *c, uint64_t frame, uint64_t work_end, uint64_t swap_ret,
                                             uint64_t refresh) {
    uint64_t t = pace_clock_time(c, frame + 1);
    if (work_end && work_end <= swap_ret && work_end + refresh > t) t = work_end + refresh;
    return swap_ret > t ? swap_ret - t : 0;
}

/* telemetry: the canonical swap's return (swap_ret) modulo the display refresh, from the guest vblank the tick started
 * at (frame, the pacer's). On a present path whose swaps return at their own latch on a fixed refresh cadence (PR
 * #164's 2f2-r1 run) it is the display's slot phase against the guest grid: a tight value that drifts slowly with the
 * two crystals, and a submit past the in-between picture's slot slips a refresh. Spread out on VRR or on swaps that
 * never wait. 0: before the vblank, or no refresh known */
static inline uint64_t pace_sub_slot_phase(const PaceClock *c, uint64_t frame, uint64_t swap_ret, uint64_t refresh) {
    uint64_t t = pace_clock_time(c, frame);
    return refresh && swap_ret > t ? (swap_ret - t) % refresh : 0;
}

/* the FPS overlay / title: game frames (ticks) and pictures presented a second, over windows of at least
 * PACE_RATE_WINDOW_NS that end at a tick's first picture. repeat: frame_rate 120's second picture of a tick (the
 * canonical one after the in-between one: platform.c g_comp_repeat). PR #157 r2: the overlay counted the ticks alone
 * and read 60 while 120 pictures a second were shown */
#define PACE_RATE_WINDOW_NS 500000000ull
typedef struct PaceRate {
    uint64_t t0;            /* the window's first tick (0: none yet) */
    unsigned ticks, pics;   /* in the window so far */
    float tick_hz, pic_hz;  /* the last full window's */
} PaceRate;
static inline void pace_rate_note(PaceRate *r, uint64_t now, int repeat) {
    if (!repeat) {
        if (!r->t0) {
            r->t0 = now;
        } else if (now > r->t0 && now - r->t0 >= PACE_RATE_WINDOW_NS) {
            double dt = (double)(now - r->t0);
            r->tick_hz = (float)(r->ticks * 1e9 / dt);
            r->pic_hz = (float)(r->pics * 1e9 / dt);
            r->t0 = now;
            r->ticks = r->pics = 0;
        }
        r->ticks++;
    }
    r->pics++;
}
/* "60.0 FPS", or with frame_rate 120's schedule running (sub) "60.0 FPS | 120 Hz": game frames, then pictures presented a
 * second (60 while lost). Returns snprintf's */
static inline int pace_rate_label(char *b, size_t n, const PaceRate *r, int sub) {
    if (sub) return snprintf(b, n, "%.1f FPS | %.0f Hz", (double)r->tick_hz, (double)r->pic_hz);
    return snprintf(b, n, "%.1f FPS", (double)r->tick_hz);
}

/* swap-timing histogram (SPEC 8.4 gate (2): no platform gives presentation timestamps, so the swaps' returns are
 * measured): PACE_HIST_BIN_NS bins, the last one open-ended; min / max exact */
#define PACE_HIST_BINS   2048
#define PACE_HIST_BIN_NS 20000ull   /* 0.02 ms: 0 .. 40.96 ms */
typedef struct PaceHist {
    uint32_t bin[PACE_HIST_BINS];
    uint64_t n, sum, min, max;
} PaceHist;

static inline void pace_hist_reset(PaceHist *h) {
    for (size_t i = 0; i < sizeof *h; i++) ((unsigned char *)h)[i] = 0;
}
static inline void pace_hist_add(PaceHist *h, uint64_t ns) {
    uint64_t b = ns / PACE_HIST_BIN_NS;
    h->bin[b < PACE_HIST_BINS ? b : PACE_HIST_BINS - 1]++;
    if (!h->n || ns < h->min) h->min = ns;
    if (ns > h->max) h->max = ns;
    h->n++;
    h->sum += ns;
}
/* nearest-rank percentile (1..100): the middle of its bin, within [min, max]; in the open-ended bin: max */
static inline uint64_t pace_hist_pct(const PaceHist *h, unsigned pct) {
    if (!h->n) return 0;
    uint64_t k = (h->n * (pct > 100 ? 100 : pct) + 99) / 100, acc = 0;
    if (!k) k = 1;
    for (unsigned i = 0; i < PACE_HIST_BINS; i++) {
        acc += h->bin[i];
        if (acc < k) continue;
        if (i == PACE_HIST_BINS - 1) return h->max;
        uint64_t v = (uint64_t)i * PACE_HIST_BIN_NS + PACE_HIST_BIN_NS / 2;
        return v < h->min ? h->min : v > h->max ? h->max : v;
    }
    return h->max;
}

/* samples of ns or more (to the bin: the whole bin holding ns counts; the open-ended bin's by the max) */
static inline uint64_t pace_hist_over(const PaceHist *h, uint64_t ns) {
    if (!h->n || h->max < ns) return 0;
    uint64_t b = ns / PACE_HIST_BIN_NS, acc = 0;
    if (b >= PACE_HIST_BINS - 1) return h->bin[PACE_HIST_BINS - 1];
    for (uint64_t i = b; i < PACE_HIST_BINS; i++) acc += h->bin[i];
    return acc;
}

/* ------------------------------------------------------------------ settings */

/* an on/off environment switch: unset or empty = dflt, "0..." = off, anything else = on */
static inline int pace_env_flag(const char *v, int dflt) {
    if (!v || !*v) return dflt;
    return *v != '0';
}

/* ALBW_PACE_SPIN_US: microseconds, default PACE_SPIN_US_DEFAULT, at most PACE_SPIN_US_MAX, 0 = no spin;
 * anything but digits gives the default */
static inline int pace_parse_spin_us(const char *v) {
    if (!v || !*v) return PACE_SPIN_US_DEFAULT;
    long n = 0;
    for (const char *p = v; *p; p++) {
        if (*p < '0' || *p > '9') return PACE_SPIN_US_DEFAULT;
        if (n <= PACE_SPIN_US_MAX) n = n * 10 + (*p - '0');
    }
    return n > PACE_SPIN_US_MAX ? PACE_SPIN_US_MAX : (int)n;
}
