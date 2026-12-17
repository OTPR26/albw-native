/* Host test for native/platform/pacing.h (the 60 Hz master clock and the frame pacer's arithmetic):
 *   clang -m32|-m64 -std=gnu11 -O2 -Wall -Wextra -Werror native/platform/test/pacing_test.c -o pacing_test
 * No SDL, no GL: time is simulated. */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../pacing.h"

#define VCOUNT_WRAP 0x7FFFFFFFu   /* sdk/gfx.c: the SDK counter wraps like 006020AC */

static int g_fail, g_checks;
#define CHECK(c, ...) do { g_checks++; if (!(c)) { g_fail++; fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #c); \
    fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

static uint64_t u64abs_diff(uint64_t a, uint64_t b) { return a > b ? a - b : b - a; }

/* ------------------------------------------------------------------ grid */
static void test_grid(void) {
    static const int speeds[] = {1, 25, 50, 100, 200, 333, 10000};
    for (unsigned s = 0; s < sizeof speeds / sizeof *speeds; s++) {
        int sp = speeds[s];
        uint64_t prev = 0;
        for (uint64_t n = 0; n < 5000; n++) {
            uint64_t t = pace_grid_ns(n, sp);
            CHECK(pace_grid_index(t, sp) == n, "speed %d n %llu", sp, (unsigned long long)n);
            if (n) {
                CHECK(pace_grid_index(t - 1, sp) == n - 1, "speed %d n %llu (t-1)", sp, (unsigned long long)n);
                CHECK(t > prev, "speed %d not increasing at %llu", sp, (unsigned long long)n);
            }
            prev = t;
        }
    }
    /* exact: 60 frames are exactly 1 s at 100 %, 30 at 50 %, 120 at 200 % */
    CHECK(pace_grid_ns(60, 100) == PACE_NS_PER_S, "60 frames");
    CHECK(pace_grid_ns(30, 50) == PACE_NS_PER_S, "50 %%");
    CHECK(pace_grid_ns(120, 200) == PACE_NS_PER_S, "200 %%");
    CHECK(pace_grid_ns(15, 25) == PACE_NS_PER_S, "25 %%");
    CHECK(pace_grid_ns(1, 0) == pace_grid_ns(1, 100), "unlimited counts as 100");
    CHECK(pace_grid_ns(1, -7) == pace_grid_ns(1, 100), "negative counts as 100");
    /* one hour (216,000 frames), one day, a century: no drift at all */
    CHECK(pace_grid_ns(216000, 100) == 3600ull * PACE_NS_PER_S, "1 h: %llu", (unsigned long long)pace_grid_ns(216000, 100));
    CHECK(pace_grid_ns(5184000, 100) == 86400ull * PACE_NS_PER_S, "1 day");
    uint64_t century = 60ull * 86400ull * 36525ull;
    CHECK(pace_grid_ns(century, 100) == 86400ull * 36525ull * PACE_NS_PER_S, "100 years");
    CHECK(pace_grid_index(86400ull * 36525ull * PACE_NS_PER_S, 100) == century, "100 years index");
    /* the old 16,666,667 ns step drifted 72 us an hour (a frame every ~2.6 days); this one does not */
    CHECK(216000ull * 16666667ull - pace_grid_ns(216000, 100) == 72000ull, "legacy drift reference");
    /* frame by frame over an hour: every interval is 16,666,666 or 16,666,667 ns */
    uint64_t lo = UINT64_MAX, hi = 0;
    for (uint64_t n = 1; n <= 216000; n++) {
        uint64_t d = pace_grid_ns(n, 100) - pace_grid_ns(n - 1, 100);
        if (d < lo) lo = d;
        if (d > hi) hi = d;
    }
    CHECK(lo == 16666666ull && hi == 16666667ull, "interval %llu..%llu", (unsigned long long)lo, (unsigned long long)hi);
    /* overflow safety: saturates, index of the largest time is finite and consistent */
    CHECK(pace_grid_ns(UINT64_MAX, 100) == UINT64_MAX, "saturate");
    CHECK(pace_grid_ns(UINT64_MAX / 2, 1) == UINT64_MAX, "saturate slow");
    uint64_t big = pace_grid_index(UINT64_MAX, 10000);
    CHECK(big > 0 && pace_grid_ns(big, 10000) <= UINT64_MAX, "index of max");
    uint64_t n9 = 1000000000000ull;   /* 10^12 frames (~528 years) */
    CHECK(pace_grid_index(pace_grid_ns(n9, 100), 100) == n9, "10^12 frames");
}

/* ------------------------------------------------------------------ clock */
static void test_clock(void) {
    PaceClock c = {1000, 0, 100};
    CHECK(pace_clock_count(&c, 0) == 0, "before epoch");
    CHECK(pace_clock_count(&c, 1000) == 0, "at epoch");
    CHECK(pace_clock_time(&c, 1) == 1000 + 16666667ull, "time 1");
    CHECK(pace_clock_count(&c, 1000 + 16666666ull) == 0 && pace_clock_count(&c, 1000 + 16666667ull) == 1, "tick 1");
    /* snap: the nearer vblank moves to now, the count never goes back */
    uint64_t now = 1000 + pace_grid_ns(10, 100) + 3000000;   /* 3 ms after vblank 10 */
    uint64_t before = pace_clock_count(&c, now);
    uint64_t n = pace_clock_snap(&c, now, 100);
    CHECK(n == 10 && before == 10 && c.epoch_ns == now, "snap back %llu", (unsigned long long)n);
    CHECK(pace_clock_time(&c, 11) == now + 16666667ull, "snap next");
    now += 14000000;   /* 2.67 ms before vblank 11: snaps forward */
    n = pace_clock_snap(&c, now, 100);
    CHECK(n == 11 && pace_clock_count(&c, now) == 11, "snap forward %llu", (unsigned long long)n);
    /* anchor never lowers the count */
    n = pace_clock_anchor(&c, now, 3, 100);
    CHECK(n == 11, "anchor raise");
    /* step */
    n = pace_clock_step(&c, now + 1, 100);
    CHECK(n == 12 && pace_clock_count(&c, now + 1) == 12, "step");
    /* a stale `now` before the epoch keeps the count */
    CHECK(pace_clock_count(&c, 5) == 12, "before epoch after anchor");
    /* the vcount wraps like the SDK's (mod 0x7FFFFFFF) and stays monotonic modulo the wrap */
    PaceClock w = {0, VCOUNT_WRAP - 3ull, 100};
    uint32_t prev = (uint32_t)(pace_clock_count(&w, 0) % VCOUNT_WRAP);
    int wraps = 0;
    for (uint64_t f = 1; f <= 8; f++) {
        uint32_t v = (uint32_t)(pace_clock_count(&w, pace_grid_ns(f, 100)) % VCOUNT_WRAP);
        uint32_t el = prev > v ? (uint32_t)(0x7FFFFFFE - prev + v) : v - prev;   /* os.c vcount_elapsed */
        if (v < prev) wraps++;
        CHECK(v < VCOUNT_WRAP, "wrap range");
        CHECK(el == 1 || (v < prev && el == 0), "elapsed %u at %llu", el, (unsigned long long)f);
        prev = v;
    }
    CHECK(wraps == 1, "one wrap, got %d", wraps);
}

/* ------------------------------------------------------------------ software pacing */

/* the game on the unified clock: gfx.c wait_vblank takes the count at its entry, presents (the pacer
 * sleeps to its target), then waits until the count passes the entry count. Returns frame starts. */
typedef struct Sim { PaceClock c; uint64_t frame, now; } Sim;

static uint64_t sim_frame(Sim *s, uint64_t work, int speed, int *ev) {
    s->now += work;
    uint64_t entry = pace_clock_count(&s->c, s->now);      /* wait_vblank: the vblank it waits past */
    uint64_t t = pace_soft_step(&s->c, &s->frame, s->now, speed, ev);
    if (t) {
        CHECK(t > s->now, "target in the future");
        s->now = t;                                         /* the two-stage wake lands on the target */
    }
    if (pace_clock_count(&s->c, s->now) <= entry) s->now = pace_clock_time(&s->c, entry + 1);
    return s->now;
}

static void test_soft(void) {
    /* 60 Hz, constant work: the game starts exactly on the grid for an hour (no drift, no 30 fps) */
    Sim s = {{0, 0, 100}, 0, 0};
    int ev;
    uint64_t start = sim_frame(&s, 1000, 100, &ev);
    uint64_t epoch = s.c.epoch_ns, base = s.c.base;
    for (uint64_t f = 1; f <= 216000; f++) {
        uint64_t t = sim_frame(&s, 4000000 + (f % 7) * 1000000, 100, &ev);   /* 4..10 ms work */
        if (t != epoch + pace_grid_ns(f + 1, 100)) {
            CHECK(0, "frame %llu off grid: %llu", (unsigned long long)f, (unsigned long long)t);
            break;
        }
        if (ev != PACE_SOFT_WAIT) { CHECK(0, "frame %llu event %d", (unsigned long long)f, ev); break; }
    }
    CHECK(s.c.epoch_ns == epoch && s.c.base == base, "the grid kept its phase for an hour");
    CHECK(start == epoch + PACE_PERIOD_NS && s.now - start == 3600ull * PACE_NS_PER_S, "1 h of frames = 1 h exactly (%llu)",
          (unsigned long long)(s.now - start));

    /* a late frame (work over the period) waits for the next vblank: no burst, phase unchanged */
    uint64_t t0 = s.now, e0 = s.c.epoch_ns;
    uint64_t t1 = sim_frame(&s, 20000000, 100, &ev);
    CHECK(ev == PACE_SOFT_LATE, "late event %d", ev);
    CHECK(t1 - t0 == pace_grid_ns(2, 100) || t1 - t0 == pace_grid_ns(2, 100) + 1 || t1 - t0 == pace_grid_ns(2, 100) - 1,
          "late frame takes two vblanks (%llu)", (unsigned long long)(t1 - t0));
    uint64_t t2 = sim_frame(&s, 2000000, 100, &ev);
    CHECK(ev == PACE_SOFT_WAIT && u64abs_diff(t2 - t1, PACE_PERIOD_NS) <= 1, "back on the grid (%llu)", (unsigned long long)(t2 - t1));
    CHECK(s.c.epoch_ns == e0, "late frame kept the phase");

    /* > 100 ms over: re-phased at now, no sleep, the count steps (the waiting game goes on) */
    uint64_t cnt = pace_clock_count(&s.c, s.now);
    uint64_t t3 = sim_frame(&s, 250000000, 100, &ev);
    CHECK(ev == PACE_SOFT_REPHASE, "rephase event %d", ev);
    CHECK(s.c.epoch_ns == t3 && pace_clock_count(&s.c, t3) > cnt, "rephased at now");
    uint64_t t4 = sim_frame(&s, 1000000, 100, &ev);
    CHECK(ev == PACE_SOFT_WAIT && t4 - t3 == PACE_PERIOD_NS, "a period after the re-phase (%llu)", (unsigned long long)(t4 - t3));
}

/* ALBW_PACE_LATE_NOW (platform.c pace_soft, the Android default since #126): pace_soft_step, then
 * pace_soft_late_now. The game's next frame starts when the pacer returns (gfx.c wait_vblank_paced: on the GL
 * thread the wait ends with the present). Returns the frame's start. */
static uint64_t sim_frame_late_now(Sim *s, uint64_t work, int speed, int late_now, int *ev) {
    s->now += work;
    uint64_t t = pace_soft_step(&s->c, &s->frame, s->now, speed, ev);
    if (late_now) t = pace_soft_late_now(&s->c, &s->frame, s->now, *ev, t);
    if (t) {
        CHECK(t > s->now, "target in the future");
        s->now = t;
    }
    return s->now;
}

static void test_late_now(void) {
    int ev;
    /* frames that make the deadline: exactly as without it (on the grid, same starts) */
    Sim a = {{0, 0, 100}, 0, 0}, b = {{0, 0, 100}, 0, 0};
    for (uint64_t f = 0; f < 5000; f++) {
        uint64_t w = 4000000 + (f % 7) * 1000000;   /* 4..10 ms */
        uint64_t ta = sim_frame_late_now(&a, w, 100, 0, &ev);
        int eva = ev;
        uint64_t tb = sim_frame_late_now(&b, w, 100, 1, &ev);
        if (ta != tb || eva != ev || a.frame != b.frame) {
            CHECK(0, "on-time frame %llu differs with late-now (%llu / %llu, event %d / %d)", (unsigned long long)f,
                  (unsigned long long)ta, (unsigned long long)tb, eva, ev);
            break;
        }
    }
    CHECK(a.c.epoch_ns == b.c.epoch_ns && a.c.base == b.c.base, "same grid");

    /* alternating slow (20 ms) and fast (5 ms) frames. Without late-now the slow frame waits for the vblank
       after next: 3 periods a pair. With it the slow frame is shown at once (20 ms after its start) and the fast
       one lands on the next grid vblank: 2 periods a pair, the grid's phase unchanged, nothing re-phased */
    for (int late_now = 0; late_now <= 1; late_now++) {
        Sim s = {{0, 0, 100}, 0, 0};
        uint64_t start = sim_frame_late_now(&s, 1000, 100, late_now, &ev);   /* onto the grid */
        uint64_t epoch = s.c.epoch_ns, base = s.c.base, prev = start;
        int ok = 1;
        for (int p = 0; p < 600 && ok; p++) {
            uint64_t t1 = sim_frame_late_now(&s, 20000000, 100, late_now, &ev);
            if (ev != PACE_SOFT_LATE) { CHECK(0, "pair %d: slow frame event %d (late-now %d)", p, ev, late_now); ok = 0; }
            if (late_now) {
                if (t1 != prev + 20000000) { CHECK(0, "pair %d: a late frame waited (%llu)", p, (unsigned long long)(t1 - prev)); ok = 0; }
                if (s.frame != pace_clock_count(&s.c, t1)) { CHECK(0, "pair %d: the late frame's vblank is not the one that passed", p); ok = 0; }
            } else if (t1 != pace_clock_time(&s.c, s.frame) || u64abs_diff(t1 - prev, 2 * PACE_PERIOD_NS) > 1) {
                CHECK(0, "pair %d: a late frame takes two vblanks without late-now (%llu)", p, (unsigned long long)(t1 - prev));
                ok = 0;
            }
            uint64_t t2 = sim_frame_late_now(&s, 5000000, 100, late_now, &ev);
            if (ev != PACE_SOFT_WAIT) { CHECK(0, "pair %d: fast frame event %d (late-now %d)", p, ev, late_now); ok = 0; }
            if (t2 != pace_clock_time(&s.c, s.frame)) { CHECK(0, "pair %d: the fast frame is off the grid", p); ok = 0; }
            if (t2 <= t1) { CHECK(0, "pair %d: time went back", p); ok = 0; }
            prev = t2;
        }
        uint64_t periods = late_now ? 1200 : 1800;
        CHECK(s.now - start == pace_grid_ns(periods, 100), "late-now %d: 600 slow/fast pairs take %llu periods (%llu ns)", late_now,
              (unsigned long long)periods, (unsigned long long)(s.now - start));
        CHECK(s.c.epoch_ns == epoch && s.c.base == base, "late-now %d: the grid kept its phase", late_now);
    }

    /* every frame late (20 ms of work): never a sleep, 50 fps instead of a locked 30; the vblank count still
       advances with the clock and nothing is re-phased */
    Sim s = {{0, 0, 100}, 0, 0};
    uint64_t start = sim_frame_late_now(&s, 1000, 100, 1, &ev);
    uint64_t epoch = s.c.epoch_ns, last = s.frame;
    for (int f = 0; f < 3000; f++) {
        uint64_t t = sim_frame_late_now(&s, 20000000, 100, 1, &ev);
        if (ev != PACE_SOFT_LATE || s.frame <= last || s.frame != pace_clock_count(&s.c, t)) {
            CHECK(0, "late frame %d: event %d frame %llu", f, ev, (unsigned long long)s.frame);
            break;
        }
        last = s.frame;
    }
    CHECK(s.now - start == 3000ull * 20000000ull, "always-late frames never wait (%llu)", (unsigned long long)(s.now - start));
    CHECK(s.c.epoch_ns == epoch, "always late: the grid kept its phase");
    /* far too late is still a re-phase (late-now leaves every event but LATE alone) */
    sim_frame_late_now(&s, 250000000, 100, 1, &ev);
    CHECK(ev == PACE_SOFT_REPHASE && s.c.epoch_ns == s.now, "re-phase with late-now (event %d)", ev);
}

static void test_speed(void) {
    static const int speeds[] = {25, 50, 100, 200};
    Sim s = {{0, 0, 100}, 0, 0};
    int ev;
    sim_frame(&s, 1000, 100, &ev);
    for (unsigned i = 0; i < sizeof speeds / sizeof *speeds; i++) {
        int sp = speeds[i];
        uint64_t c0 = pace_clock_count(&s.c, s.now);
        uint64_t t = sim_frame(&s, 1000000, sp, &ev);
        CHECK(ev == PACE_SOFT_SPEED || sp == 100, "speed %d change event %d", sp, ev);
        CHECK(pace_clock_count(&s.c, t) >= c0, "monotonic across the speed change");
        uint64_t first = t;
        for (int f = 0; f < 600; f++) t = sim_frame(&s, 1000000, sp, &ev);
        uint64_t want = pace_grid_ns(600, sp);
        CHECK(t - first == want, "speed %d: 600 frames in %llu, want %llu", sp, (unsigned long long)(t - first),
              (unsigned long long)want);
    }
    /* unlimited: no sleep, the count steps every frame */
    uint64_t c0 = pace_clock_count(&s.c, s.now), t0 = s.now;
    for (int f = 0; f < 1000; f++) {
        uint64_t before = pace_clock_count(&s.c, s.now + 2000000);
        sim_frame(&s, 2000000, 0, &ev);
        CHECK(ev == PACE_SOFT_UNLIMITED, "unlimited event");
        CHECK(pace_clock_count(&s.c, s.now) == before + 1 || pace_clock_count(&s.c, s.now) == before + 2, "steps");
    }
    CHECK(s.now - t0 == 1000ull * 2000000ull, "unlimited never sleeps (%llu)", (unsigned long long)(s.now - t0));
    CHECK(pace_clock_count(&s.c, s.now) - c0 >= 1000, "a vblank per frame");
    /* back to 100 % */
    uint64_t t = sim_frame(&s, 1000000, 100, &ev);
    CHECK(ev == PACE_SOFT_WAIT || ev == PACE_SOFT_SPEED, "back to 100 event %d", ev);
    uint64_t u = sim_frame(&s, 1000000, 100, &ev);
    CHECK(u - t == PACE_PERIOD_NS || u - t == PACE_PERIOD_NS - 1, "60 Hz again (%llu)", (unsigned long long)(u - t));
}

/* pace_restart after a pause: the grid restarts at now, the next frame a period later */
static void test_restart(void) {
    Sim s = {{0, 0, 100}, 0, 0};
    int ev;
    for (int f = 0; f < 10; f++) sim_frame(&s, 3000000, 100, &ev);
    uint64_t c0 = pace_clock_count(&s.c, s.now);
    s.now += 5 * PACE_NS_PER_S + 1234567;   /* the Esc menu was open (its frames kept the clock running) */
    uint64_t c1 = pace_clock_count(&s.c, s.now);
    s.frame = pace_clock_snap(&s.c, s.now, s.c.speed);
    CHECK(s.frame >= c1 && c1 > c0, "restart monotonic");
    uint64_t r = s.now;
    uint64_t t = sim_frame(&s, 3000000, 100, &ev);
    CHECK(ev == PACE_SOFT_WAIT && t == r + PACE_PERIOD_NS, "a period after the restart (%llu)", (unsigned long long)(t - r));
}

/* ------------------------------------------------------------------ vsync lock */
static void test_vsync_multiple(void) {
    CHECK(pace_vsync_multiple(60.0f) == 1, "60");
    CHECK(pace_vsync_multiple(59.94f) == 1, "59.94");
    CHECK(pace_vsync_multiple(120.0f) == 2, "120");
    CHECK(pace_vsync_multiple(119.88f) == 2, "119.88");
    CHECK(pace_vsync_multiple(180.0f) == 3, "180");
    CHECK(pace_vsync_multiple(240.0f) == 4, "240");
    CHECK(pace_vsync_multiple(480.0f) == 8, "480");
    CHECK(pace_vsync_multiple(540.0f) == 0, "540: k 9");
    CHECK(pace_vsync_multiple(144.0f) == 0, "144");
    CHECK(pace_vsync_multiple(165.0f) == 0, "165");
    CHECK(pace_vsync_multiple(75.0f) == 0, "75");
    CHECK(pace_vsync_multiple(50.0f) == 0, "50");
    CHECK(pace_vsync_multiple(0.0f) == 1, "unknown");
    CHECK(pace_vsync_lockable(1, 1, 60.0f), "60 locks");
    CHECK(pace_vsync_lockable(2, 2, 120.0f), "120 k2 locks");
    CHECK(pace_vsync_lockable(4, 4, 240.0f), "240 k4 locks");
    CHECK(!pace_vsync_lockable(1, 2, 120.0f), "driver clamped k 2 -> 1: software pacer");
    CHECK(!pace_vsync_lockable(1, 1, 144.0f), "144 Hz vsync on: software pacer on top");
    CHECK(!pace_vsync_lockable(1, 1, 165.0f), "165");
    CHECK(!pace_vsync_lockable(0, 0, 60.0f), "vsync off");
    CHECK(pace_vsync_lockable(1, 1, 0.0f), "unknown rate counts as 60");
    CHECK(pace_lock_period(2, 120.0f) == 16666666ull || pace_lock_period(2, 120.0f) == 16666667ull, "120 k2 period");
    CHECK(pace_lock_period(1, 0.0f) == PACE_PERIOD_NS, "unknown period");
}

/* vsync auto at frame rate 60 (plat_apply_vsync): the interval asked for, and whether the swap then paces the
 * game (the vsync lock) if the driver runs it. Windows (one_refresh): never more than one refresh per swap, so a
 * 120 / 180 / 240 Hz display runs interval 1 plus the 60 Hz software pacer, as VSync On does: an interval-2
 * swap there came back every 20.8 ms (a 48 Hz VRR floor) and the lock, which only catches swaps that are too
 * fast, held the game at 48 fps and ~80 % speed. Linux and the rest keep k refreshes and the lock. */
static void test_vsync_auto(void) {
    static const struct { float hz; int linux_k, linux_lock, win_k, win_lock; } t[] = {
        {  60.00f, 1, 1, 1, 1 },   /* one refresh either way: unchanged, the lock at 60 Hz */
        {  59.94f, 1, 1, 1, 1 },
        { 119.88f, 2, 1, 1, 0 },
        { 120.00f, 2, 1, 1, 0 },   /* Sean's 48 fps report: interval 2 + the lock on Windows */
        { 180.00f, 3, 1, 1, 0 },
        { 240.00f, 4, 1, 1, 0 },
        { 144.00f, 0, 0, 0, 0 },   /* not a multiple of 60: no vsync, the software pacer (unchanged) */
        { 165.00f, 0, 0, 0, 0 },
        {  75.00f, 0, 0, 0, 0 },
        {   0.00f, 1, 1, 1, 1 },   /* unknown rate counts as 60 */
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
        float hz = t[i].hz;
        int lk = pace_vsync_auto(hz, 0), wk = pace_vsync_auto(hz, 1);
        CHECK(lk == t[i].linux_k, "linux auto at %.2f Hz: interval %d, want %d", (double)hz, lk, t[i].linux_k);
        CHECK(pace_vsync_lockable(lk, lk, hz) == t[i].linux_lock, "linux auto at %.2f Hz: lock %d, want %d", (double)hz,
              pace_vsync_lockable(lk, lk, hz), t[i].linux_lock);
        CHECK(wk == t[i].win_k, "windows auto at %.2f Hz: interval %d, want %d", (double)hz, wk, t[i].win_k);
        CHECK(pace_vsync_lockable(wk, wk, hz) == t[i].win_lock, "windows auto at %.2f Hz: lock %d, want %d", (double)hz,
              pace_vsync_lockable(wk, wk, hz), t[i].win_lock);
    }
    /* the build's own rule (plat_apply_vsync passes PACE_VSYNC_AUTO_ONE_REFRESH; tools/run_host_tests.sh builds
     * this test with and without -DALBW_WINDOWS and checks that call) */
#ifdef ALBW_WINDOWS
    CHECK(PACE_VSYNC_AUTO_ONE_REFRESH == 1, "the Windows build caps vsync auto at one refresh");
    CHECK(pace_vsync_auto(120.0f, PACE_VSYNC_AUTO_ONE_REFRESH) == 1, "windows build: 120 Hz auto asks for interval 1");
#else
    CHECK(PACE_VSYNC_AUTO_ONE_REFRESH == 0, "other builds keep k refreshes");
    CHECK(pace_vsync_auto(120.0f, PACE_VSYNC_AUTO_ONE_REFRESH) == 2, "this build: 120 Hz auto asks for interval 2");
#endif
}

/* PR #159 F1 (C): Windows VSync Auto at 120 Hz asks for swap interval 1 plus the 60 Hz software pacer. If the
 * driver's swap blocks until the next 120 Hz refresh (Sean's r4 log on #157: swap waits p99 8.35 ms), a frame with
 * 10-16 ms of work that misses its 60 Hz vblank returns from the swap past it, and the pacer then waits for the
 * vblank after that: the whole loop falls to 30-40 fps. With Auto capped, a late frame does not wait
 * (pace_soft_late_now): the next frame starts at the refresh the swap returned on.
 * The model: the frame starts when the pacer returns and works `work` ns; the panel shows it at the first refresh
 * of a 120 Hz panel (refresh m at phase + ceil(m * 1e9 / 120)) strictly after both the submit and the previous
 * frame's refresh. A blocking swap returns at that refresh; a queued one (SIM_QUEUED) at the submit. SIM_HICCUP:
 * one swap (the 300th frame) shows a refresh later than that, as a busy compositor can. Then the pacer runs as
 * platform.c pace_soft does. Counted over 10 s after a 1 s warm-up. */
static uint64_t refresh_after(uint64_t phase, uint64_t t) {
    if (t < phase) return phase;
    uint64_t m = (t - phase) * 3 / 25000000;   /* 1e9 / 120 = 25e6 / 3 ns */
    for (;;) {
        uint64_t r = phase + (m * 25000000 + 2) / 3;
        if (r > t) return r;
        m++;
    }
}
enum { SIM_BLOCKING = 0, SIM_QUEUED = 1, SIM_HICCUP = 2 };
/* iv: present intervals in refreshes (5: 5+); late: the pacer's LATE events */
typedef struct { unsigned frames, iv[6], late; uint64_t sum; int rephased; } BlockRun;
static BlockRun sim_swap(uint64_t work, uint64_t phase, int late_now, int flags) {
    BlockRun r;
    memset(&r, 0, sizeof r);
    PaceClock c = {0, 0, 100};
    uint64_t frame = 0, now = 0, prev = 0;
    const uint64_t t0 = PACE_NS_PER_S, t1 = 11 * PACE_NS_PER_S;
    for (unsigned k = 0; now < t1; k++) {
        uint64_t submit = now + work;
        uint64_t present = refresh_after(phase, submit > prev ? submit : prev);
        if ((flags & SIM_HICCUP) && k == 300) present = refresh_after(phase, present);
        if (present >= t0 && present < t1 && prev) {
            uint64_t n = ((present - prev) * 3 + 12500000) / 25000000;
            r.iv[n > 5 ? 5 : n]++;
            r.frames++;
            r.sum = r.sum * 31 + present;
        }
        prev = present;
        now = (flags & SIM_QUEUED) ? submit : present;   /* the swap returns */
        int ev;
        uint64_t t = pace_soft_step(&c, &frame, now, 100, &ev);
        if (late_now) t = pace_soft_late_now(&c, &frame, now, ev, t);
        if (ev == PACE_SOFT_REPHASE) r.rephased++;
        if (ev == PACE_SOFT_LATE) r.late++;
        if (t > now) now = t;
    }
    return r;
}

static void test_vsync_auto_late_now(void) {
    static const uint64_t phases[] = {0, 300000, 1500000, 2900000, 4166667, 5500000, 7000000, 8200000};
    const int NP = (int)(sizeof phases / sizeof *phases);
    /* the rule: capped Auto (Windows, 120 / 180 / 240 Hz, the driver runs the one refresh asked for) starts the
     * next frame at once after a late one; nothing else changes */
    int capped = pace_vsync_auto_capped(1, 120.0f, 1, 1);
    CHECK(capped == 1, "windows auto at 120 Hz is capped");
    CHECK(pace_vsync_auto_capped(1, 119.88f, 1, 1) && pace_vsync_auto_capped(1, 180.0f, 1, 1) &&
          pace_vsync_auto_capped(1, 240.0f, 1, 1), "windows auto at 119.88 / 180 / 240 Hz is capped");
    CHECK(!pace_vsync_auto_capped(1, 120.0f, 1, 0), "windows auto at 120 Hz, swap interval refused: not capped (no vsync)");
    CHECK(!pace_vsync_auto_capped(0, 120.0f, 1, 1), "VSync On / Off at 120 Hz: not capped");
    CHECK(!pace_vsync_auto_capped(1, 120.0f, 0, 2), "other builds at 120 Hz: not capped (k 2 and the lock)");
    CHECK(!pace_vsync_auto_capped(1, 60.0f, 1, 1) && !pace_vsync_auto_capped(1, 59.94f, 1, 1), "60 Hz: not capped");
    CHECK(!pace_vsync_auto_capped(1, 144.0f, 1, 0) && !pace_vsync_auto_capped(1, 165.0f, 1, 0) &&
          !pace_vsync_auto_capped(1, 75.0f, 1, 0), "144 / 165 / 75 Hz: not capped");
    CHECK(!pace_vsync_auto_capped(1, 0.0f, 1, 1), "unknown rate: not capped");
    CHECK(pace_late_now_on(0, 0, 1) == 1, "capped auto, ALBW_PACE_LATE_NOW unset: late frames at once");
    CHECK(pace_late_now_on(0, 1, 1) == 0, "capped auto, ALBW_PACE_LATE_NOW=0: the old wait");
    CHECK(pace_late_now_on(1, 1, 1) == 1, "capped auto, ALBW_PACE_LATE_NOW=1");
    CHECK(pace_late_now_on(0, 0, 0) == 0 && pace_late_now_on(0, 1, 0) == 0, "not capped: off by default (desktop)");
    CHECK(pace_late_now_on(1, 0, 0) == 1 && pace_late_now_on(1, 1, 0) == 1, "not capped: the flag (Android's default on)");
#ifdef ALBW_WINDOWS
    CHECK(pace_vsync_auto_capped(1, 120.0f, PACE_VSYNC_AUTO_ONE_REFRESH, 1) == 1, "windows build: 120 Hz auto is capped");
#else
    CHECK(pace_vsync_auto_capped(1, 120.0f, PACE_VSYNC_AUTO_ONE_REFRESH, 2) == 0, "this build: 120 Hz auto is never capped");
#endif
    int on = pace_late_now_on(0, 0, capped);

    /* a weak machine (10-16 ms of work, an integrated-GPU laptop with a 120 Hz panel) on a blocking swap: 60,
     * every present 2 refreshes apart (no 1-then-3 alternation that averages 60, no frame held to 4+) */
    static const uint64_t weak[] = {10000000, 12000000, 14000000, 16000000};
    for (unsigned w = 0; w < sizeof weak / sizeof *weak; w++)
        for (int p = 0; p < NP; p++) {
            BlockRun r = sim_swap(weak[w], phases[p], on, SIM_BLOCKING);
            CHECK(r.frames >= 599 && r.iv[2] == r.frames && !r.rephased,
                  "capped auto, %.0f ms work, refresh phase %.2f ms: %.1f fps (want 60), intervals 1/2/3/4/5+ refreshes "
                  "%u/%u/%u/%u/%u", weak[w] / 1e6, phases[p] / 1e6, r.frames / 10.0, r.iv[1], r.iv[2], r.iv[3], r.iv[4],
                  r.iv[5]);
        }
    /* control: 5-8 ms of work is exactly 60 with or without the rule: every present 2 refreshes apart, none
     * extra (1 refresh apart), the same presents */
    static const uint64_t light[] = {5000000, 6000000, 7000000, 8000000};
    for (unsigned w = 0; w < sizeof light / sizeof *light; w++)
        for (int p = 0; p < NP; p++) {
            BlockRun a = sim_swap(light[w], phases[p], on, SIM_BLOCKING), b = sim_swap(light[w], phases[p], 0, SIM_BLOCKING);
            CHECK(a.frames == 600 && a.iv[2] == 600 && a.iv[1] == 0, "capped auto, %.0f ms work, phase %.2f ms: %u frames, "
                  "%u at 2 refreshes, %u at 1", light[w] / 1e6, phases[p] / 1e6, a.frames, a.iv[2], a.iv[1]);
            CHECK(a.frames == b.frames && a.sum == b.sum, "%.0f ms work, phase %.2f ms: the rule changes on-time frames",
                  light[w] / 1e6, phases[p] / 1e6);
        }
    /* control: a queued swap (returns at the submit, the panel shows it later) never returns late for 5-16 ms of
     * work, so the rule changes nothing there: the same presents, every one 2 refreshes apart */
    static const uint64_t any[] = {5000000, 8000000, 10000000, 12000000, 14000000, 16000000};
    for (unsigned w = 0; w < sizeof any / sizeof *any; w++)
        for (int p = 0; p < NP; p++) {
            BlockRun a = sim_swap(any[w], phases[p], on, SIM_QUEUED), b = sim_swap(any[w], phases[p], 0, SIM_QUEUED);
            CHECK(a.frames == 600 && a.iv[2] == 600 && !a.late && a.sum == b.sum,
                  "queued swap, %.0f ms work, phase %.2f ms: %u frames, %u at 2 refreshes, %u late, same presents %d",
                  any[w] / 1e6, phases[p] / 1e6, a.frames, a.iv[2], a.late, a.sum == b.sum);
        }
    /* a fast machine (5 ms) whose blocking swap once shows a refresh late (Codex review of F1 (C), #1): that frame
     * is held 3 refreshes and the next one shows 1 refresh later, then 2 again. When the late swap still returns
     * before the next 60 Hz vblank, the old pacer does exactly that too. When it returns past it, the rule keeps
     * that same 3-then-1 (the next frame starts at once in the game's 60 Hz slot that just began: no game frame
     * dropped), where the old pacer holds it 3 more refreshes and skips one game frame. Never a 4+ hold. */
    int crossed = 0;
    for (int p = 0; p < NP; p++) {
        BlockRun a = sim_swap(5000000, phases[p], on, SIM_HICCUP), b = sim_swap(5000000, phases[p], 0, SIM_HICCUP);
        CHECK(a.late <= 1 && a.frames == 600 && a.iv[1] == 1 && a.iv[3] == 1 && a.iv[2] == 598 && !a.iv[4] && !a.iv[5],
              "capped auto, one late swap, phase %.2f ms: %u frames, intervals 1/2/3/4/5+ %u/%u/%u/%u/%u", phases[p] / 1e6,
              a.frames, a.iv[1], a.iv[2], a.iv[3], a.iv[4], a.iv[5]);
        if (b.late) {
            crossed++;
            CHECK(b.late == 1 && b.frames == 599 && b.iv[3] == 2 && b.iv[2] == 597 && !b.iv[1] && !b.iv[4],
                  "old pacer, a late swap past the 60 Hz vblank, phase %.2f ms: %u frames, intervals 1/2/3/4/5+ "
                  "%u/%u/%u/%u/%u", phases[p] / 1e6, b.frames, b.iv[1], b.iv[2], b.iv[3], b.iv[4], b.iv[5]);
        } else {
            CHECK(!a.late && a.sum == b.sum, "a late swap before the 60 Hz vblank, phase %.2f ms: the rule changes nothing",
                  phases[p] / 1e6);
        }
    }
    CHECK(crossed > 0 && crossed < NP, "the late swap crosses the 60 Hz vblank in some phases only: %d of %d", crossed, NP);
    /* control: not capped (VSync On at 120 Hz on Windows, Linux, 144 Hz ...) keeps the old pacer, frame for frame */
    int off = pace_late_now_on(0, 0, pace_vsync_auto_capped(0, 120.0f, 1, 1));
    CHECK(off == 0, "VSync On: late-now stays off");
    off |= pace_late_now_on(0, 0, pace_vsync_auto_capped(1, 120.0f, 1, 0));
    CHECK(off == 0, "Auto, swap interval refused: late-now stays off");
    for (int p = 0; p < NP; p++) {
        BlockRun a = sim_swap(14000000, phases[p], off, SIM_BLOCKING), b = sim_swap(14000000, phases[p], 0, SIM_BLOCKING);
        CHECK(a.frames == b.frames && a.sum == b.sum, "not capped, phase %.2f ms: the old pacer", phases[p] / 1e6);
    }
}

static void test_lock_machine(void) {
    PaceLock p;
    memset(&p, 0, sizeof p);
    const uint64_t T = pace_lock_period(2, 120.0f);
    uint64_t now = 1000, d;
    int ev = pace_lock_step(&p, now, T, 0, &d);
    CHECK(ev == PACE_LOCK_TRY && p.locked, "first frame tries the lock");
    for (int i = 0; i < 100; i++) {
        now += T;
        ev = pace_lock_step(&p, now, T, 0, &d);
        CHECK(ev == PACE_LOCK_HOLD && p.locked && d == T, "holds at the panel period");
    }
    /* one or two fast frames (timer jitter, a queued frame draining) keep it */
    now += T / 2; pace_lock_step(&p, now, T, 0, &d);
    now += T / 2; pace_lock_step(&p, now, T, 0, &d);
    now += T; pace_lock_step(&p, now, T, 0, &d);
    CHECK(p.locked && p.fast == 0, "two fast frames keep the lock");
    /* backoff: 3 fast frames lose it, retried after 60 << fails frames, capped at 60 << 6 */
    long expect[] = {60, 120, 240, 480, 960, 1920, 3840, 3840};
    for (int round = 0; round < 8; round++) {
        for (int i = 0; i < 3; i++) {
            now += T / 3;
            ev = pace_lock_step(&p, now, T, 0, &d);
        }
        CHECK(ev == PACE_LOCK_LOST && !p.locked && p.fails == round + 1, "round %d lost (ev %d fails %d)", round, ev, p.fails);
        CHECK(p.wait == expect[round], "round %d wait %ld", round, p.wait);
        long frames = 0;
        do { now += T; ev = pace_lock_step(&p, now, T, 0, &d); frames++; } while (ev != PACE_LOCK_TRY && frames < 100000);
        CHECK(frames == expect[round] + 1, "round %d retried after %ld frames", round, frames);
    }
    /* 10 s on the panel's clock (600 frames) forgives the failures */
    for (int i = 0; i < 600; i++) { now += T; pace_lock_step(&p, now, T, 0, &d); }
    CHECK(p.fails == 0 && p.locked, "10 s recovery (fails %d)", p.fails);
    for (int i = 0; i < 3; i++) { now += T / 3; ev = pace_lock_step(&p, now, T, 0, &d); }
    CHECK(ev == PACE_LOCK_LOST && p.wait == 60, "after recovery the backoff starts again at 1 s (%ld)", p.wait);
    /* last = 0 (a pause / pace_restart): the next frame measures nothing */
    p.last = 0;
    ev = pace_lock_step(&p, now + 1, T, 0, &d);
    CHECK(d == 0, "no measurement after a restart");
}

/* the clock follows the swap while locked */
static void test_clock_lock(void) {
    static const double hz[] = {59.94, 60.0, 60.06, 119.88, 120.0, 240.0};
    static const int ks[] = {1, 1, 1, 2, 2, 4};
    for (unsigned i = 0; i < sizeof hz / sizeof *hz; i++) {
        PaceClock c = {0, 0, 100};
        uint64_t P = (uint64_t)(ks[i] * 1e9 / hz[i]);
        uint64_t now = 5000000, frame = 0;   /* the grid starts 5 ms off the panel: the first swap syncs it */
        uint64_t last = pace_clock_lock(&c, &frame, now);
        CHECK(c.epoch_ns == now, "%.2f Hz: synced on the first swap", hz[i]);
        int bad = 0;
        for (int f = 0; f < 36000; f++) {   /* 10 min */
            uint64_t entry = pace_clock_count(&c, now + P / 3);   /* the game waits past this one */
            now += P;
            uint64_t n = pace_clock_lock(&c, &frame, now);
            if (n != last + 1 || frame != n || pace_clock_count(&c, now) <= entry || c.epoch_ns != now) bad++;
            last = n;
        }
        CHECK(!bad, "%.2f Hz: %d frames off the swap", hz[i], bad);
        /* a missed refresh: two vblanks */
        now += 2 * P;
        uint64_t n = pace_clock_lock(&c, &frame, now);
        CHECK(n == last + 2 && frame == n, "%.2f Hz missed refresh: %llu", hz[i], (unsigned long long)(n - last));
        /* a swap that did not wait (a third of a period later): it is a vblank all the same (the count
         * steps past the last swap's), so the game goes on at once and pace_lock_step sees the short
         * frame (F1); the next vblank a period on */
        uint64_t n2 = pace_clock_lock(&c, &frame, now + P / 3);
        CHECK(n2 == n + 1 && frame == n2 && pace_clock_count(&c, now + P / 3) == n2 &&
              pace_clock_time(&c, n2 + 1) == now + P / 3 + PACE_PERIOD_NS, "%.2f Hz: non-waiting swap", hz[i]);
        /* a *frame ahead of the count (the software pacer's target): the count goes past it */
        frame = n2 + 5;
        uint64_t n3 = pace_clock_lock(&c, &frame, now + P / 3 + P);
        CHECK(n3 == n2 + 6 && frame == n3, "%.2f Hz: past the pacer's frame", hz[i]);
    }
}

/* ------------------------------------------------------------------ two-stage wake */
static void test_sleep_split(void) {
    const uint64_t spin = (uint64_t)pace_parse_spin_us(NULL) * 1000;
    CHECK(spin == 1200000ull, "default spin %llu", (unsigned long long)spin);
    CHECK(pace_coarse_ns(0, 16666667, spin) == 16666667ull - 1200000ull, "coarse");
    CHECK(pace_coarse_ns(0, 1000000, spin) == 0, "short wait: spin only");
    CHECK(pace_coarse_ns(10, 5, spin) == 0, "past target");
    CHECK(pace_coarse_ns(0, 16666667, 0) == 16666667ull, "spin 0: one sleep");
    CHECK(pace_parse_spin_us("") == PACE_SPIN_US_DEFAULT, "empty");
    CHECK(pace_parse_spin_us("0") == 0, "0 disables");
    CHECK(pace_parse_spin_us("500") == 500, "500");
    CHECK(pace_parse_spin_us("99999999999999999999") == PACE_SPIN_US_MAX, "clamped");
    CHECK(pace_parse_spin_us("4001") == PACE_SPIN_US_MAX, "4001");
    CHECK(pace_parse_spin_us("-3") == PACE_SPIN_US_DEFAULT, "negative");
    CHECK(pace_parse_spin_us("1.5") == PACE_SPIN_US_DEFAULT, "junk");
}

/* ------------------------------------------------------------------ late start */
static void test_late(void) {
    const uint64_t T = PACE_PERIOD_NS, H = PACE_HEADROOM_NS;
    PaceLate l;
    memset(&l, 0, sizeof l);
    int f;
    for (f = 0; f < PACE_WARMUP - 1; f++) {
        pace_late_sample(&l, 4000000, 0);
        CHECK(pace_late_delay(&l, T, H) == 0, "warming up %d", f);
    }
    pace_late_sample(&l, 4000000, 0);
    CHECK(pace_late_delay(&l, T, H) == T - 4000000 - H, "delay %llu", (unsigned long long)pace_late_delay(&l, T, H));
    /* a smaller frame lowers the estimate slowly */
    pace_late_sample(&l, 2000000, 0);
    CHECK(l.est == 4000000 - 2000000 / 32, "slow decay %llu", (unsigned long long)l.est);
    /* a larger one raises it at once (a small rise is no spike) */
    pace_late_sample(&l, 4300000, 0);
    CHECK(l.est == 4300000 && l.hold == 0, "fast attack");
    /* a spike: no delay right away, for PACE_SPIKE_HOLD frames */
    pace_late_sample(&l, 9000000, 0);
    CHECK(l.est == 9000000 && l.spikes == 1, "spike");
    for (f = 0; f < PACE_SPIKE_HOLD; f++) {
        CHECK(pace_late_delay(&l, T, H) == 0, "spike hold %d", f);
        pace_late_sample(&l, 4000000, 0);
    }
    uint64_t d = pace_late_delay(&l, T, H);
    CHECK(d > 0 && d < T - 4000000 - H, "back, still conservative (%llu)", (unsigned long long)d);
    /* a missed frame: no delay for PACE_MISS_HOLD frames */
    pace_late_sample(&l, 4000000, 1);
    for (f = 0; f < PACE_MISS_HOLD; f++) {
        CHECK(pace_late_delay(&l, T, H) == 0, "miss hold %d", f);
        pace_late_sample(&l, 4000000, 0);
    }
    CHECK(pace_late_delay(&l, T, H) > 0 && l.misses == 1, "after the miss hold");
    pace_late_miss(&l);
    CHECK(pace_late_delay(&l, T, H) == 0 && l.misses == 2, "miss without a sample");
    /* no room: work + headroom >= period */
    PaceLate h;
    memset(&h, 0, sizeof h);
    for (f = 0; f < 60; f++) pace_late_sample(&h, 14500000, 0);
    CHECK(pace_late_delay(&h, T, H) == 0, "no room");
    /* tiny work: the floor and the 3/4 cap */
    memset(&h, 0, sizeof h);
    for (f = 0; f < 60; f++) pace_late_sample(&h, 100000, 0);
    CHECK(pace_late_delay(&h, T, H) == T / 4 * 3, "cap %llu", (unsigned long long)pace_late_delay(&h, T, H));
    /* below the minimum worth taking */
    memset(&h, 0, sizeof h);
    for (f = 0; f < 60; f++) pace_late_sample(&h, T - H - 300000, 0);
    CHECK(pace_late_delay(&h, T, H) == 0, "under the minimum");
    /* 120 Hz k 2 and 240 Hz k 4 periods work the same */
    memset(&h, 0, sizeof h);
    for (f = 0; f < 60; f++) pace_late_sample(&h, 5000000, 0);
    CHECK(pace_late_delay(&h, pace_lock_period(4, 240.0f), H) == pace_lock_period(4, 240.0f) - 5000000 - H, "240 Hz");
    /* reset (speed change) starts the warm-up again */
    pace_late_reset(&h);
    pace_late_sample(&h, 5000000, 0);
    CHECK(pace_late_delay(&h, T, H) == 0, "reset warms up again");

    /* pause immunity: a paused frame measures nothing, the next one does */
    PaceWork w = {1000, 0, 0};
    uint64_t s = 0;
    w.end = 5001000;
    CHECK(pace_work_take(&w, &s) && s == 5000000, "work sample");
    w.start = 6000000; w.end = 900000000; w.skip = 1;   /* the Esc menu was open */
    CHECK(!pace_work_take(&w, &s), "paused frame skipped");
    w.start = 900000000; w.end = 904000000;
    CHECK(pace_work_take(&w, &s) && s == 4000000 && !w.skip, "after the pause");
    w.start = 950000000;   /* no composite since: no sample */
    CHECK(!pace_work_take(&w, &s), "no end mark");
    w.start = 0; w.end = 5;
    CHECK(!pace_work_take(&w, &s), "no start mark");

    /* switches: ALBW_LOW_LATENCY=0 turns only the late start off, ALBW_PACING_LEGACY=1 all of it */
    int ll = pace_env_flag("0", 1), legacy = pace_env_flag("1", 0);
    CHECK(!ll && legacy, "flags");
    CHECK(pace_env_flag(NULL, 1) && pace_env_flag("", 1) && !pace_env_flag(NULL, 0) && pace_env_flag("yes", 0), "flag defaults");
    CHECK(pace_late_allowed(0, 1, 1, 100), "allowed when locked at 100 %%");
    CHECK(!pace_late_allowed(0, ll, 1, 100), "ALBW_LOW_LATENCY=0");
    CHECK(!pace_late_allowed(legacy, 1, 1, 100), "ALBW_PACING_LEGACY=1");
    CHECK(!pace_late_allowed(0, 1, 0, 100), "software paced (144 / 165 Hz, VRR, clamped k, vsync off)");
    static const int sp[] = {0, 25, 50, 200};
    for (unsigned i = 0; i < sizeof sp / sizeof *sp; i++) CHECK(!pace_late_allowed(0, 1, 1, sp[i]), "speed %d", sp[i]);
}

/* the locked game with the late start: the frame still makes the next refresh, and starts later */
static void test_late_locked_sim(void) {
    const uint64_t P = pace_lock_period(1, 59.94f), W = 4000000;
    PaceClock c = {0, 0, 100};
    PaceLate l;
    memset(&l, 0, sizeof l);
    uint64_t vblank = 100000000, start = vblank, missed = 0, lat_sum = 0, frames = 0, cf = 0;
    for (int f = 0; f < 3600; f++) {
        uint64_t submit = start + W + (uint64_t)(f % 5) * 200000;   /* 4..4.8 ms of work */
        uint64_t next = vblank + P;
        if (submit + 1000000 > next) { missed++; next += P; }        /* 1 ms of GPU after the submit */
        uint64_t entry = pace_clock_count(&c, submit);
        pace_clock_lock(&c, &cf, next);
        CHECK(pace_clock_count(&c, next) > entry, "the game's vblank wait passes at the swap");
        uint64_t d = next - vblank;
        pace_late_sample(&l, submit - start, d * 2 > P * 3);
        uint64_t delay = pace_late_delay(&l, P, PACE_HEADROOM_NS);
        if (f >= 200) { lat_sum += next + P - (next + delay); frames++; }   /* input read -> next refresh */
        vblank = next;
        start = next + delay;
    }
    CHECK(missed == 0, "no missed refresh (%llu)", (unsigned long long)missed);
    uint64_t avg = lat_sum / frames;
    CHECK(avg < 8000000, "input to refresh %.2f ms (16.7 without the late start)", avg / 1e6);
}

/* ------------------------------------------------------------------ review fixes (F1..F7) */

/* sdk/gfx.c wait_vblank_paced (F2): on the GL thread a present already paced the frame (plat_end_frame:
 * the pacer's sleep or the locked swap), so the wait ends with it; otherwise (another thread, nothing
 * to present) it waits until the count passes the one at its entry. Returns when it returns. */
static uint64_t sim_wait_vblank_paced(const PaceClock *c, uint64_t now, int presented) {
    if (presented) return now;
    return pace_clock_time(c, pace_clock_count(c, now) + 1);
}

/* the game spinning on CheckVSync (os.c sead loops; also the W3-A wait_vblank before F2): the count at
 * its entry, the present, then on once the count passes the entry count */
static uint64_t sim_spin_vcount(const PaceClock *c, uint64_t now, uint64_t entry) {
    return pace_clock_count(c, now) > entry ? now : pace_clock_time(c, entry + 1);
}

/* F1: a locked swap that does not wait steps the count at once (no extra period in the game's vblank
 * wait), so the frames come at the work's rate and pace_lock_step drops the lock within 3 frames */
static void test_f1_nonwaiting_lock(void) {
    static const float hz[] = {60.0f, 59.94f, 120.0f};
    static const int ks[] = {1, 1, 2};
    for (unsigned i = 0; i < sizeof hz / sizeof *hz; i++) {
        const uint64_t P = pace_lock_period(ks[i], hz[i]);
        PaceClock c = {0, 0, 100};
        PaceLock p;
        memset(&p, 0, sizeof p);
        uint64_t now = 1000000, frame = 0, d = 0;
        /* 20 frames on the panel's clock: locked, the game's wait passes at each swap */
        for (int f = 0; f < 20; f++) {
            uint64_t entry = pace_clock_count(&c, now + 5000000);
            now += P;   /* the swap waited for the refresh */
            pace_lock_step(&p, now, P, 0, &d);
            if (p.locked) pace_clock_lock(&c, &frame, now);
            CHECK(p.locked, "%.2f Hz: locked at frame %d", (double)hz[i], f);
            CHECK(sim_spin_vcount(&c, now, entry) == now, "%.2f Hz: the game's wait ends at the swap (%d)", (double)hz[i], f);
        }
        /* the swap stops waiting (a compositor, a hidden window): 6 ms of work, 0.2 ms swaps */
        int lost_at = -1;
        for (int f = 0; f < 10 && lost_at < 0; f++) {
            uint64_t start = now;
            now += 6000000;
            uint64_t entry = pace_clock_count(&c, now);
            now += 200000;   /* the swap returns at once */
            int ev = pace_lock_step(&p, now, P, 0, &d);
            if (ev == PACE_LOCK_LOST) lost_at = f;
            if (!p.locked) break;   /* lost: the software pacer takes this frame (pace_soft) */
            pace_clock_lock(&c, &frame, now);
            uint64_t back = sim_spin_vcount(&c, now, entry);
            CHECK(back == now, "%.2f Hz frame %d: the non-waiting swap is a vblank (%.2f ms more)", (double)hz[i], f,
                  (back - now) / 1e6);
            now = back;
            CHECK(now - start < P / 2, "%.2f Hz frame %d: no extra period", (double)hz[i], f);
        }
        CHECK(lost_at >= 0 && lost_at <= 2, "%.2f Hz: lock lost at frame %d (want within 3)", (double)hz[i], lost_at);
    }
}

/* F2: 59.94 Hz with adaptive vsync, a late frame tears (the swap returns at once, off the grid): the GL
 * thread's wait ends with the present, and the count has stepped past the game's entry, so the next
 * frame is not dropped too; the lock stays */
static void test_f2_adaptive_double_drop(void) {
    const uint64_t P = pace_lock_period(1, 59.94f);
    PaceClock c = {0, 0, 100};
    PaceLock p;
    memset(&p, 0, sizeof p);
    uint64_t now = 3000000, frame = 0, d = 0, prev_swap = now;
    int late = 0;
    for (int f = 0; f < 600; f++) {
        uint64_t work = f % 97 == 50 ? P + 3000000 : 7000000;   /* now and then a frame over the period */
        uint64_t end = now + work, swap = end;
        uint64_t entry = pace_clock_count(&c, end);
        if (swap < prev_swap + P) swap = prev_swap + P;           /* on time: waits for the refresh */
        else swap += 100000, late++;                              /* late: adaptive vsync tears at once */
        int ev = pace_lock_step(&p, swap, P, pace_swap_fast(end, swap), &d);
        CHECK(ev != PACE_LOCK_LOST, "frame %d: adaptive vsync keeps the lock", f);
        pace_clock_lock(&c, &frame, swap);
        uint64_t back = sim_wait_vblank_paced(&c, swap, 1);
        CHECK(back == swap, "frame %d: the GL thread's wait ends with the present", f);
        CHECK(sim_spin_vcount(&c, swap, entry) == swap || work >= P, "frame %d: a CheckVSync spinner goes on at the swap", f);
        prev_swap = swap;
        now = back;
    }
    CHECK(late >= 5 && p.locked, "late frames %d, locked %d", late, p.locked);
    /* another thread waiting (no present): the next vblank after its call */
    uint64_t t = now + 4000000;
    uint64_t w = sim_wait_vblank_paced(&c, t, 0);
    CHECK(w > t && w - t <= PACE_PERIOD_NS && pace_clock_count(&c, w) == pace_clock_count(&c, t) + 1,
          "a secondary thread waits a vblank");
}

/* F4: the late start's delay plus a wake overshoot add up to about a period, so a swap that stopped
 * waiting would look like a panel-period frame (over 92 %) for ever. The swap returning within 0.5 ms
 * of the submit after a delayed frame ends the late start (a miss: the next frames show the raw work)
 * and counts as fast under 96 %: the lock drops within 3 frames. */
static void test_f4_late_masks_nonwaiting(void) {
    const uint64_t P = pace_lock_period(1, 60.0f), W = 4000000, OVERSHOOT = 1500000, S = 200000;
    PaceLock p;
    PaceLate l;
    PaceClock c = {0, 0, 100};
    memset(&p, 0, sizeof p);
    memset(&l, 0, sizeof l);
    uint64_t now = 2000000, frame = 0, d = 0, delay = 0, prev_delay = 0;
    for (int f = 0; f < 200; f++) {   /* locked, the late start warmed up */
        uint64_t end = now + delay + W;
        now += P;
        int fast = pace_swap_fast(end, now);
        CHECK(!fast, "frame %d: a waiting swap is not fast", f);
        pace_late_check_swap(&l, prev_delay, fast);
        pace_lock_step(&p, now, P, fast, &d);
        pace_clock_lock(&c, &frame, now);
        pace_late_sample(&l, W, 0);
        prev_delay = delay = pace_late_delay(&l, P, PACE_HEADROOM_NS);
    }
    CHECK(p.locked && delay > 0 && delay == P - W - PACE_HEADROOM_NS, "late start active (%llu)", (unsigned long long)delay);
    unsigned misses0 = l.misses;
    int lost_at = -1;
    uint64_t d_first = 0;
    for (int f = 0; f < 10 && lost_at < 0; f++) {   /* the swap stops waiting */
        uint64_t end = now + delay + OVERSHOOT + W;
        now = end + S;
        int fast = pace_swap_fast(end, now);
        CHECK(fast, "frame %d: a swap %llu ns after the submit is fast", f, (unsigned long long)S);
        pace_late_check_swap(&l, prev_delay, fast);
        if (pace_lock_step(&p, now, P, fast, &d) == PACE_LOCK_LOST) lost_at = f;
        if (f == 0) d_first = d;
        pace_late_sample(&l, W, 0);
        prev_delay = delay = pace_late_delay(&l, P, PACE_HEADROOM_NS);
        CHECK(delay == 0, "frame %d: no late start after a non-waiting swap", f);
    }
    CHECK(d_first * 100 >= P * 92 && d_first * 100 < P * 96, "the first frame looks like the panel's (%.2f ms)",
          d_first / 1e6);
    CHECK(l.misses == misses0 + 1, "one miss: the late start stops (%u)", l.misses - misses0);
    CHECK(lost_at >= 0 && lost_at <= 2, "lock lost at frame %d (want within 3)", lost_at);
    /* a fast swap after an undelayed frame is no miss; a waiting swap after a delayed one neither */
    PaceLate q;
    memset(&q, 0, sizeof q);
    CHECK(!pace_late_check_swap(&q, 0, 1) && !pace_late_check_swap(&q, 5000000, 0) && q.misses == 0, "no false miss");
    CHECK(pace_late_check_swap(&q, 5000000, 1) && q.misses == 1 && q.hold == PACE_MISS_HOLD, "the miss");
    CHECK(!pace_swap_fast(0, 100) && pace_swap_fast(100, 100) && pace_swap_fast(100, 100 + 499999) &&
          !pace_swap_fast(100, 100 + 500000) && !pace_swap_fast(200, 100), "pace_swap_fast edges");
    /* the 96 % rule only with the hint: 94 % alone is a panel frame */
    PaceLock r;
    memset(&r, 0, sizeof r);
    uint64_t t = 1000;
    pace_lock_step(&r, t, P, 0, &d);
    for (int i = 0; i < 5; i++) { t += P * 94 / 100; pace_lock_step(&r, t, P, 0, &d); }
    CHECK(r.locked && r.fast == 0, "94 %% frames without the hint keep the lock");
    for (int i = 0; i < 3; i++) { t += P * 94 / 100; pace_lock_step(&r, t, P, 1, &d); }
    CHECK(!r.locked, "94 %% frames with a non-waiting swap lose it");
}

/* a locked game with GPU time after the submit: a frame misses its refresh when submit + gpu passes it */
static int sim_gpu_bound(PaceLate *l, int frames, uint64_t gpu, int *min_gap_after) {
    const uint64_t P = PACE_PERIOD_NS, W = 4000000;
    uint64_t vblank = 0, start = 0;
    int misses = 0, last = -1, gap = 1 << 30;
    for (int f = 0; f < frames; f++) {
        uint64_t next = vblank + P;
        int missed = start + W + gpu > next;
        if (missed) {
            next += P;
            if (last >= 600 && f - last < gap) gap = f - last;
            last = f;
            misses++;
        }
        pace_late_sample(l, W, missed);
        uint64_t delay = pace_late_delay(l, P, PACE_HEADROOM_NS);
        vblank = next;
        start = next + delay;
    }
    if (min_gap_after) *min_gap_after = gap;
    return misses;
}

/* F6: a GPU-bound frame (5 ms of GPU after the submit) misses with the fixed 2.5 ms headroom, holds
 * 120 frames, then misses again: a stutter every 2 s. Each miss widens the headroom by 2 ms, so the
 * misses stop; 1800 clean frames (30 s) narrow it by 0.5 ms. */
static void test_f6_headroom_adapts(void) {
    PaceLate l;
    memset(&l, 0, sizeof l);
    int gap;
    int misses = sim_gpu_bound(&l, 36000, 5000000, &gap);   /* 10 minutes */
    CHECK(misses <= 12, "GPU-bound: %d misses in 10 min (the fixed headroom: one every 2 s, ~290)", misses);
    CHECK(gap >= 1800, "after the first 10 s the misses are 30 s apart or more (%d frames)", gap);
    CHECK(l.headroom_extra <= PACE_PERIOD_NS, "bounded (%llu)", (unsigned long long)l.headroom_extra);
    /* a miss widens by 2 ms (capped at a period) and restarts the clean count */
    PaceLate m;
    memset(&m, 0, sizeof m);
    m.clean_frames = 77;
    pace_late_miss(&m);
    CHECK(m.headroom_extra == 2000000ull && m.clean_frames == 0 && m.hold == PACE_MISS_HOLD, "a miss widens 2 ms");
    for (int i = 0; i < 20; i++) pace_late_miss(&m);
    CHECK(m.headroom_extra == PACE_PERIOD_NS, "capped at a period (%llu)", (unsigned long long)m.headroom_extra);
    /* 1800 clean frames narrow it by 0.5 ms */
    PaceLate k;
    memset(&k, 0, sizeof k);
    for (int i = 0; i < 60; i++) pace_late_sample(&k, 4000000, 0);
    pace_late_miss(&k);
    pace_late_miss(&k);   /* 4 ms more */
    for (int i = 0; i < PACE_MISS_HOLD; i++) CHECK(pace_late_delay(&k, PACE_PERIOD_NS, PACE_HEADROOM_NS) == 0, "hold %d", i);
    uint64_t d0 = pace_late_delay(&k, PACE_PERIOD_NS, PACE_HEADROOM_NS);
    CHECK(d0 == PACE_PERIOD_NS - 4000000 - PACE_HEADROOM_NS - 4000000, "the delay keeps the extra headroom (%llu)",
          (unsigned long long)d0);
    for (int i = 1; i < 1799; i++) pace_late_delay(&k, PACE_PERIOD_NS, PACE_HEADROOM_NS);
    CHECK(k.headroom_extra == 4000000ull && k.clean_frames == 1799, "1799 clean frames: unchanged (%u)", k.clean_frames);
    pace_late_delay(&k, PACE_PERIOD_NS, PACE_HEADROOM_NS);
    CHECK(k.headroom_extra == 3500000ull && k.clean_frames == 0, "1800 clean frames: -0.5 ms (%llu)",
          (unsigned long long)k.headroom_extra);
    for (int i = 0; i < 1800 * 8; i++) pace_late_delay(&k, PACE_PERIOD_NS, PACE_HEADROOM_NS);
    CHECK(k.headroom_extra == 0 && pace_late_delay(&k, PACE_PERIOD_NS, PACE_HEADROOM_NS) ==
          PACE_PERIOD_NS - 4000000 - PACE_HEADROOM_NS, "decays to none (%llu)", (unsigned long long)k.headroom_extra);
    /* no room with the extra headroom (no delay) still counts as clean, so the extra cannot stick */
    PaceLate n;
    memset(&n, 0, sizeof n);
    for (int i = 0; i < 60; i++) pace_late_sample(&n, 9000000, 0);
    for (int i = 0; i < 3; i++) pace_late_miss(&n);   /* 6 ms more: 9 + 2.5 + 6 > 16.7 */
    for (int i = 0; i < PACE_MISS_HOLD; i++) pace_late_delay(&n, PACE_PERIOD_NS, PACE_HEADROOM_NS);
    for (int i = 0; i < 1800; i++) CHECK(pace_late_delay(&n, PACE_PERIOD_NS, PACE_HEADROOM_NS) == 0, "no room %d", i);
    CHECK(n.headroom_extra == 5500000ull, "no-room frames narrow it too (%llu)", (unsigned long long)n.headroom_extra);
    /* warming up counts nothing; reset clears both */
    PaceLate z;
    memset(&z, 0, sizeof z);
    pace_late_miss(&z);
    z.hold = 0;
    for (int i = 0; i < 2000; i++) pace_late_delay(&z, PACE_PERIOD_NS, PACE_HEADROOM_NS);
    CHECK(z.headroom_extra == 2000000ull && z.clean_frames == 0, "no samples: no decay");
    pace_late_reset(&n);
    CHECK(n.headroom_extra == 0 && n.clean_frames == 0, "reset");
}

/* F7: a multi-second frame (a window drag, a keepalive) is a spike but feeds at most a period into the
 * estimate, so the late start comes back after the hold instead of seconds later */
static void test_f7_work_clamp(void) {
    PaceLate l;
    memset(&l, 0, sizeof l);
    for (int i = 0; i < 60; i++) pace_late_sample(&l, 4000000, 0);
    pace_late_sample(&l, 3ull * PACE_NS_PER_S, 0);
    CHECK(l.spikes == 1 && l.hold == PACE_SPIKE_HOLD, "the raw sample is a spike");
    CHECK(l.est == PACE_PERIOD_NS, "the estimate is clamped to a period (%llu)", (unsigned long long)l.est);
    for (int i = 0; i < 150; i++) pace_late_sample(&l, 4000000, 0);
    CHECK(l.est < 4500000, "back near the work in 150 frames (%.2f ms)", l.est / 1e6);
    /* the first sample is clamped too, and a raw miss still counts */
    PaceLate f;
    memset(&f, 0, sizeof f);
    pace_late_sample(&f, 2ull * PACE_NS_PER_S, 0);
    CHECK(f.est == PACE_PERIOD_NS, "first sample clamped");
    pace_late_sample(&f, 5ull * PACE_NS_PER_S, 1);
    CHECK(f.misses == 1 && f.est == PACE_PERIOD_NS, "a miss with a clamped sample");
}


/* ------------------------------------------------------------------ locked 120 Hz (2:1) sub-frames */

static void test_sub_eligible(void) {
    /* want, interp_ok, legacy, vsync_on, hz, interval (-1: not set yet), window_ok, force */
    CHECK(pace_sub_eligible(1, 1, 0, 1, 120.0f, 1, 1, 0) == PACE_SUB_OK, "120 Hz, interval 1");
    CHECK(pace_sub_eligible(1, 1, 0, 1, 119.88f, 1, 1, 0) == PACE_SUB_OK, "119.88 Hz");
    CHECK(pace_sub_eligible(1, 1, 0, 1, 120.0f, -1, 1, 0) == PACE_SUB_OK, "before the interval is set");
    CHECK(pace_sub_eligible(0, 1, 0, 1, 120.0f, 1, 1, 0) == PACE_SUB_OFF, "frame_rate 60");
    CHECK(pace_sub_eligible(0, 1, 0, 1, 120.0f, 1, 1, 1) == PACE_SUB_OFF, "frame_rate 60 even when forced");
    CHECK(pace_sub_eligible(1, 0, 0, 1, 120.0f, 1, 1, 0) == PACE_SUB_NO_INTERP, "no replay (Qt, Android)");
    CHECK(pace_sub_eligible(1, 0, 0, 1, 120.0f, 1, 1, 1) == PACE_SUB_NO_INTERP, "no replay even when forced");
    CHECK(pace_sub_eligible(1, 1, 1, 1, 120.0f, 1, 1, 0) == PACE_SUB_LEGACY, "ALBW_PACING_LEGACY");
    CHECK(pace_sub_eligible(1, 1, 0, 0, 120.0f, 0, 1, 0) == PACE_SUB_VSYNC_OFF, "vsync off");
    static const float not120[] = {60.0f, 59.94f, 144.0f, 165.0f, 240.0f, 180.0f, 100.0f, 75.0f, 0.0f};
    for (unsigned i = 0; i < sizeof not120 / sizeof *not120; i++)
        CHECK(pace_sub_eligible(1, 1, 0, 1, not120[i], 1, 1, 0) == PACE_SUB_HZ, "%.2f Hz is not a 120 Hz display",
              (double)not120[i]);
    CHECK(pace_sub_eligible(1, 1, 0, 1, 120.0f, 0, 1, 0) == PACE_SUB_INTERVAL, "the driver refused interval 1");
    CHECK(pace_sub_eligible(1, 1, 0, 1, 120.0f, 2, 1, 0) == PACE_SUB_INTERVAL, "the driver runs interval 2");
    CHECK(pace_sub_eligible(1, 1, 0, 1, 120.0f, 1, 0, 0) == PACE_SUB_WINDOW, "the top window does not wait for vsync");
    /* forced (ALBW_FPS_FORCE, headless gates): the display checks are skipped, the rest stay */
    CHECK(pace_sub_eligible(1, 1, 0, 0, 0.0f, 0, 1, 1) == PACE_SUB_OK, "forced: no vsync, unknown rate");
    CHECK(pace_sub_eligible(1, 1, 1, 1, 120.0f, 1, 1, 1) == PACE_SUB_LEGACY, "forced: legacy pacing still refuses");
    CHECK(pace_sub_eligible(1, 1, 0, 1, 120.0f, 1, 0, 1) == PACE_SUB_WINDOW, "forced: the window still refuses");
    for (int r = 0; r < PACE_SUB_REASONS; r++) CHECK(pace_sub_reason_name(r)[0] != 0, "reason %d has a name", r);
}

/* the 2:1 scheduler's state machine, tick by tick */
static void test_sub_state(void) {
    PaceSub s;
    pace_sub_reset(&s, 1, 0);
    CHECK(s.active && pace_sub_want_next(&s), "active: the first tick wants a sub-frame");
    /* the first present has no previous one: the gap is unknown, the sub-frame is shown */
    CHECK(pace_sub_show(&s, 1, 100, 1) == 1 && s.subs == 1, "first tick shows its sub-frame");
    CHECK(pace_sub_end(&s, 1, 0, 0) == PACE_SUB_EV_NONE, "in time");
    CHECK(pace_sub_show(&s, 1, 101, 1) == 1, "next guest vblank: shown");
    CHECK(pace_sub_end(&s, 1, 0, 0) == PACE_SUB_EV_NONE, "in time");
    /* the replay snapped or failed: canonical only, no drop, no loss */
    CHECK(pace_sub_show(&s, 0, 102, 1) == 0 && s.snaps == 1, "no sub-frame: canonical, counted as a snap");
    CHECK(pace_sub_end(&s, 0, 9000000, 9000000) == PACE_SUB_EV_NONE && !s.drop_next, "a late canonical-only tick drops nothing");
    /* a present two guest vblanks after the last one (a 30 Hz scene, a slow frame): the 0.5 sub-frame would lie */
    CHECK(pace_sub_show(&s, 1, 104, 1) == 0 && s.gaps == 1, "gap 2: canonical");
    pace_sub_end(&s, 0, 0, 0);
    CHECK(pace_sub_show(&s, 1, 105, 1) == 1, "gap 1 again: shown");
    /* a sub-frame tick that came back late past the next guest vblank: the next tick drops its sub-frame */
    CHECK(pace_sub_end(&s, 1, PACE_SUB_LATE_DROP_NS + 1, PACE_SUB_LATE_DROP_NS + 1) == PACE_SUB_EV_DROP && s.drop_next, "late: drop next");
    CHECK(!pace_sub_want_next(&s), "the next tick wants no replay");
    CHECK(pace_sub_show(&s, 0, 106, 1) == 0 && s.drops == 1 && !s.drop_next, "the drop is taken (and not a snap)");
    CHECK(s.snaps == 1, "a drop is no snap");
    CHECK(pace_sub_end(&s, 0, 0, 0) == PACE_SUB_EV_NONE && pace_sub_want_next(&s), "back to sub-frames");
    /* exactly at the threshold is in time */
    CHECK(pace_sub_show(&s, 1, 107, 1) == 1, "shown");
    CHECK(pace_sub_end(&s, 1, PACE_SUB_LATE_DROP_NS, PACE_SUB_LATE_DROP_NS) == PACE_SUB_EV_NONE, "at the threshold: kept");
    /* a tick that may not show one (Debug > Speed, the Esc menu): canonical, not a drop, not a snap */
    uint64_t sn = s.snaps, dr = s.drops;
    CHECK(pace_sub_show(&s, 1, 108, 0) == 0 && s.snaps == sn && s.drops == dr, "tick not ok: canonical, uncounted");
    pace_sub_end(&s, 0, 0, 0);
    /* the snap above opened a grace (a scene change: its late presents drop but do not count): let it run out */
    uint64_t n = 109;
    CHECK(s.grace > 0, "the snap opened a grace (%d)", s.grace);
    for (int i = 0; i < PACE_SUB_GRACE; i++) { pace_sub_show(&s, 1, n++, 1); pace_sub_end(&s, 0, 0, 0); }
    CHECK(s.grace == 0 && s.losses == 0, "grace over (%d)", s.grace);
    /* three drops within PACE_SUB_LOST_WINDOW ticks lose the schedule: 60 Hz pacing, retried after 60 << fails ticks */
    int ev = PACE_SUB_EV_NONE;
    for (int d = 0; d < PACE_SUB_LOST_DROPS && ev != PACE_SUB_EV_LOST; d++) {
        CHECK(pace_sub_show(&s, 1, n++, 1) == 1, "drop round %d: shown", d);
        ev = pace_sub_end(&s, 1, 6000000, 6000000);
        if (ev == PACE_SUB_EV_LOST) break;
        CHECK(ev == PACE_SUB_EV_DROP, "drop round %d", d);
        pace_sub_show(&s, 0, n++, 1);
        ev = pace_sub_end(&s, 0, 0, 0);
    }
    CHECK(ev == PACE_SUB_EV_LOST && s.lost && s.losses == 1 && s.wait == 60, "lost after %d drops (wait %ld)",
          PACE_SUB_LOST_DROPS, s.wait);
    CHECK(!pace_sub_want_next(&s), "lost: no replay");
    CHECK(pace_sub_show(&s, 1, n++, 1) == 0, "lost: canonical");
    long ticks = 0;
    do { ev = pace_sub_end(&s, 0, 0, 0); ticks++; if (ev != PACE_SUB_EV_TRY) pace_sub_show(&s, 0, n++, 1); }
    while (ev != PACE_SUB_EV_TRY && ticks < 100000);
    /* (Codex F12) exactly `wait` ticks of the normal pacing after the loss: the last of them tries again, so the next
       tick is the schedule's */
    CHECK(ticks == 60 && !s.lost && pace_sub_want_next(&s), "retried after 60 ticks (%ld)", ticks);
    /* the backoff doubles, capped at 5 s (PR #157 r2, Sean's log: startup losses escalated it to 1920 ticks, 32 s at 60
       before the next try, and a minute and a half of 120 was lost in all) */
    static const long expect[] = {120, 240, 300, 300, 300, 300, 300};
    for (int round = 0; round < 7; round++) {
        ev = PACE_SUB_EV_NONE;
        for (int d = 0; d < 10 && ev != PACE_SUB_EV_LOST; d++) {
            pace_sub_show(&s, 1, n++, 1);
            ev = pace_sub_end(&s, 1, 6000000, 6000000);
            if (ev == PACE_SUB_EV_LOST) break;
            pace_sub_show(&s, 0, n++, 1);
            ev = pace_sub_end(&s, 0, 0, 0);
        }
        CHECK(ev == PACE_SUB_EV_LOST && s.wait == expect[round], "round %d: wait %ld (want %ld)", round, s.wait, expect[round]);
        long lost_ticks = 0;
        do { ev = pace_sub_end(&s, 0, 0, 0); lost_ticks++; if (ev != PACE_SUB_EV_TRY) pace_sub_show(&s, 0, n++, 1); }
        while (ev != PACE_SUB_EV_TRY && lost_ticks < 100000);
        CHECK(lost_ticks == expect[round], "round %d: %ld ticks of 60 Hz pacing (want %ld)", round, lost_ticks, expect[round]);
    }
    /* 5 s in the schedule without a loss forgive the failures */
    for (int i = 0; i < 300; i++) { pace_sub_show(&s, 1, n++, 1); pace_sub_end(&s, 1, 0, 0); }
    CHECK(s.fails == 0, "forgiven after 300 ticks in the schedule (fails %d)", s.fails);
    /* drops spread out (one per 100 ticks, a slower display's slips) never lose it */
    PaceSub q;
    pace_sub_reset(&q, 1, 0);
    uint64_t m = 1;
    for (int i = 0; i < 6000; i++) {
        int shown = pace_sub_show(&q, 1, m++, 1);
        uint64_t lt = shown && i % 100 == 50 ? 5000000 : 0;
        ev = pace_sub_end(&q, shown, lt, lt);
        CHECK(ev != PACE_SUB_EV_LOST, "spread drops lose nothing (tick %d)", i);
        if (ev == PACE_SUB_EV_LOST) break;
    }
    CHECK(q.drops >= 55, "the slips were dropped (%llu)", (unsigned long long)q.drops);
    /* forced (headless gates): never lost */
    PaceSub f;
    pace_sub_reset(&f, 1, 1);
    for (int i = 0; i < 100; i++) {
        int shown = pace_sub_show(&f, 1, (uint64_t)i + 1, 1);
        CHECK(pace_sub_end(&f, shown, 50000000, 50000000) != PACE_SUB_EV_LOST, "forced: never lost");
    }
    /* a restart (the schedule active again after a display / eligibility change) forgets the late ticks from before:
       PACE_SUB_LOST_DROPS - 1 late ticks, the restart, one more late tick is a drop - not the last of those that lose
       the schedule */
    PaceSub r;
    pace_sub_reset(&r, 1, 0);
    uint64_t rc = 1;
    for (int i = 0; i < PACE_SUB_LOST_DROPS - 1; i++) {
        CHECK(pace_sub_show(&r, 1, rc++, 1) == 1, "restart: shown %d", i);
        CHECK(pace_sub_end(&r, 1, 6000000, 6000000) == PACE_SUB_EV_DROP, "restart: drop %d", i);
        pace_sub_show(&r, 0, rc++, 1);
        pace_sub_end(&r, 0, 0, 0);
    }
    pace_sub_restart(&r);
    CHECK(!r.drop_next && !r.have_last && r.drops == PACE_SUB_LOST_DROPS - 1 && pace_sub_win_count(&r) == 0,
          "restart keeps the counts, drops the window");
    CHECK(pace_sub_show(&r, 1, 500, 1) == 1, "after a restart: no gap to the last present before it");
    CHECK(pace_sub_end(&r, 1, 6000000, 6000000) == PACE_SUB_EV_DROP && !r.lost, "after a restart one late tick is a drop, not a loss");
    /* without the restart the same late tick within the window loses it */
    PaceSub nr;
    pace_sub_reset(&nr, 1, 0);
    rc = 1;
    for (int i = 0; i < PACE_SUB_LOST_DROPS - 1; i++) {
        pace_sub_show(&nr, 1, rc++, 1);
        pace_sub_end(&nr, 1, 6000000, 6000000);
        pace_sub_show(&nr, 0, rc++, 1);
        pace_sub_end(&nr, 0, 0, 0);
    }
    pace_sub_show(&nr, 1, rc++, 1);
    CHECK(pace_sub_end(&nr, 1, 6000000, 6000000) == PACE_SUB_EV_LOST, "the last late tick in the window loses it");
    /* PR #157 (Sean's log: a loss right after each area change, swaps that never waited): ticks whose own work ran past
       the next guest vblank (an area load, a texture decode) are late with or without an in-between picture. Each still
       drops the next in-between picture, but only what the presents added after the submit counts toward a loss */
    PaceSub h;
    pace_sub_reset(&h, 1, 0);
    uint64_t hc = 1;
    ev = PACE_SUB_EV_NONE;
    for (int i = 0; i < 12 && ev != PACE_SUB_EV_LOST; i++) {
        int sh = pace_sub_show(&h, 1, hc++, 1);
        ev = pace_sub_end(&h, sh, sh ? 9000000 : 0, sh ? 300000 : 0);   /* 9 ms late, 0.3 ms of it after the submit */
    }
    CHECK(ev != PACE_SUB_EV_LOST && h.losses == 0 && !h.lost, "a load burst lost the schedule (losses %llu)",
          (unsigned long long)h.losses);
    CHECK(h.drops >= 5 && h.late_ticks >= 6, "the load burst's late ticks still drop (drops %llu, late %llu)",
          (unsigned long long)h.drops, (unsigned long long)h.late_ticks);
    /* the same lateness from the presents (swaps that waited past the vblank) loses it */
    pace_sub_reset(&h, 1, 0);
    ev = PACE_SUB_EV_NONE;
    for (int i = 0; i < 12 && ev != PACE_SUB_EV_LOST; i++) {
        int sh = pace_sub_show(&h, 1, hc++, 1);
        ev = pace_sub_end(&h, sh, sh ? 9000000 : 0, sh ? 6000000 : 0);
    }
    CHECK(ev == PACE_SUB_EV_LOST, "late presents lose the schedule");
    /* Codex 2026-12-15 F4: the schedule active again after a pause in it (another display and back, a monitor move)
       is a new trial: a loss from before does not carry over, its backoff count does */
    long fails0 = h.fails;
    CHECK(h.lost, "lost before the restart");
    pace_sub_restart(&h);
    CHECK(!h.lost && h.wait == 0 && pace_sub_want_next(&h) && h.fails == fails0,
          "a restart keeps the loss from before (lost %d wait %ld fails %ld)", h.lost, h.wait, (long)h.fails);
    /* Codex 2026-12-15 F6: ticks that may not show an in-between picture (minimized, Debug > Speed, the Esc menu)
       are no ticks in the schedule: they do not forgive the failures */
    PaceSub g;
    pace_sub_reset(&g, 1, 0);
    uint64_t gc = 1;
    ev = PACE_SUB_EV_NONE;
    for (int i = 0; i < 12 && ev != PACE_SUB_EV_LOST; i++) {
        int sh = pace_sub_show(&g, 1, gc++, 1);
        ev = pace_sub_end(&g, sh, sh ? 6000000 : 0, sh ? 6000000 : 0);
    }
    for (long i = 0, w = g.wait; i < w + 5; i++) { pace_sub_show(&g, 1, gc++, 1); pace_sub_end(&g, 0, 0, 0); }
    CHECK(ev == PACE_SUB_EV_LOST && !g.lost && g.fails == 1, "lost once, retried (fails %ld)", (long)g.fails);
    for (int i = 0; i < 2 * PACE_SUB_FORGIVE; i++) { pace_sub_show(&g, 1, gc++, 0); pace_sub_end(&g, 0, 0, 0); }
    CHECK(g.fails == 1, "%d suppressed ticks forgave the failures (fails %ld)", 2 * PACE_SUB_FORGIVE, (long)g.fails);
    for (int i = 0; i < PACE_SUB_FORGIVE; i++) { int sh = pace_sub_show(&g, 1, gc++, 1); pace_sub_end(&g, sh, 0, 0); }
    CHECK(g.fails == 0, "ticks in the schedule forgive them (fails %ld)", (long)g.fails);
    /* inactive: nothing is shown or wanted, and nothing is counted as a tick of the schedule */
    PaceSub z;
    pace_sub_reset(&z, 0, 0);
    CHECK(!pace_sub_want_next(&z) && pace_sub_show(&z, 1, 5, 1) == 0 && pace_sub_end(&z, 0, 0, 0) == PACE_SUB_EV_NONE &&
          z.subs == 0 && z.snaps == 0, "inactive");
}

static void test_sub_late(void) {
    PaceClock c = {1000, 10, 100};
    uint64_t next = pace_clock_time(&c, 11);
    CHECK(pace_sub_late(&c, 10, next - 5) == 0, "before the next vblank: in time");
    CHECK(pace_sub_late(&c, 10, next) == 0, "at it: in time");
    CHECK(pace_sub_late(&c, 10, next + 7) == 7, "7 ns past it");
    CHECK(pace_sub_late(&c, 10, 0) == 0, "a stale now");
}

/* PR #157 r2 (Sean's log, RTX 3090 at 120 Hz): at the title, the file select and after area loads the tick's submit
 * lands at or past the next guest vblank (the game waits for the vblank inside its frame: the pacer's work estimate sat
 * at 16.67 ms while perf's work99, which leaves the waits out, read 9-10 ms; sub-frame ticks came back 2.2 ms past the
 * vblank at p50). The two presents then start at the deadline, and the canonical swap waits for the in-between
 * picture's refresh - up to one refresh on a display that keeps up - which was counted as lateness from the presents:
 * 10 losses, the backoff up to 1920 ticks. A tick submitted past the vblank gives its presents one refresh.
 * PR #157 r6 (Sean's log, the 1:3 stretch, swaps that never waited): the refresh was given only to a submit past the
 * vblank, so a tick submitted just before it had none, and its usual 4-4.5 ms of second composite and flip counted
 * as late from the presents - 6 within 120 ticks lost the schedule. The allowance is continuous: every tick's presents
 * get until the later of the vblank and the submit plus one refresh */
static void test_sub_late_present(void) {
    PaceClock c = {1000, 10, 100};
    uint64_t next = pace_clock_time(&c, 11), R = 8333333;
    /* submitted well before the vblank (the submit plus a refresh is before it): the vblank is the deadline */
    CHECK(pace_sub_late_present(&c, 10, next - 10000000, next + 5000000, R) == 5000000, "early submit: 5 ms late");
    CHECK(pace_sub_late_present(&c, 10, next - 2000000, next - 1000000, R) == 0, "early submit, in time");
    /* r6: submitted 1 ms before the vblank, the canonical swap back 6.1 ms after the submit (the second composite and
       its flip): within a refresh of the submit, not late from the presents (it used to count 5.1 ms) */
    CHECK(pace_sub_late_present(&c, 10, next - 1000000, next + 5100000, R) == 0,
          "submit 1 ms before the vblank, swap back 6.1 ms after it: within the refresh (got %llu)",
          (unsigned long long)pace_sub_late_present(&c, 10, next - 1000000, next + 5100000, R));
    /* ... but a swap back 14 ms after a submit 1 ms before the vblank waited more than a refresh: the rest counts */
    CHECK(pace_sub_late_present(&c, 10, next - 1000000, next + 13000000, R) == 14000000 - R,
          "submit 1 ms early, swap back 14 ms after it: past the refresh counts (got %llu)",
          (unsigned long long)pace_sub_late_present(&c, 10, next - 1000000, next + 13000000, R));
    /* continuity: the allowance has no step at the vblank. For a swap back X after the submit, sweeping the submit from
       2 refreshes before the vblank to 2 after it moves the result by at most the sweep's step, and wherever the submit
       plus a refresh reaches the vblank the result is X less a refresh (0 within it). The step rule jumped by min(X, R)
       there: 4.5 ms for X = 4.5, a whole refresh for X >= R */
    static const uint64_t xs[] = {4500000, 6000000, 8333333, 12000000, 14000000};
    const uint64_t step = 100000;
    for (unsigned xi = 0; xi < sizeof xs / sizeof *xs; xi++) {
        uint64_t X = xs[xi], prev = 0, worst = 0, off = 0;
        int have = 0;
        for (uint64_t w = next - 2 * R; w <= next + 2 * R; w += step) {
            uint64_t r = pace_sub_late_present(&c, 10, w, w + X, R);
            if (have) {
                uint64_t d = r > prev ? r - prev : prev - r;
                if (d > worst) worst = d;
            }
            if (w + R >= next && r != (X > R ? X - R : 0)) off++;
            prev = r;
            have = 1;
        }
        CHECK(worst <= step, "X %.2f ms: the result steps by %.3f ms between submits %.1f ms apart", X / 1e6,
              worst / 1e6, step / 1e6);
        CHECK(off == 0, "X %.2f ms: %llu submits within a refresh of the vblank not judged from the submit plus a refresh",
              X / 1e6, (unsigned long long)off);
    }
    /* submitted 1 ms past the vblank: the canonical swap back 7 ms after the submit waited for the in-between
       picture's refresh, nothing more */
    CHECK(pace_sub_late_present(&c, 10, next + 1000000, next + 8000000, R) == 0,
          "late submit: one refresh for the presents (got %llu)",
          (unsigned long long)pace_sub_late_present(&c, 10, next + 1000000, next + 8000000, R));
    /* ... but a swap back 14 ms after the submit waited more than a refresh: the rest counts */
    CHECK(pace_sub_late_present(&c, 10, next + 1000000, next + 15000000, R) == 14000000 - R,
          "late submit: past the refresh counts (got %llu)",
          (unsigned long long)pace_sub_late_present(&c, 10, next + 1000000, next + 15000000, R));
    /* refresh unknown (0): only the submit (as before) */
    CHECK(pace_sub_late_present(&c, 10, next + 1000000, next + 8000000, 0) == 7000000, "refresh 0: from the submit");
    /* no submit stamp: from the vblank */
    CHECK(pace_sub_late_present(&c, 10, 0, next + 6000000, R) == 6000000, "no submit: from the vblank");
    /* how far the submit was past the vblank (pace_sub_note_work's hitch) */
    CHECK(pace_sub_work_late(&c, 10, next - 5) == 0 && pace_sub_work_late(&c, 10, 0) == 0, "submit in time: 0");
    CHECK(pace_sub_work_late(&c, 10, next + 7000000) == 7000000, "submit 7 ms past the vblank");
}

/* telemetry (no behaviour change). PR #157 r6: about 1639 ticks were not judged (the Items / Map page, a menu): a tick
 * the caller lets show no in-between picture while the schedule runs and is not lost is counted (unjudged), and
 * nothing else changes - not the counts of the schedule's ticks, not what is shown. PR #164's 2f2-r1: the canonical
 * swap's return modulo the refresh, from the vblank the tick started at, is the display's slot phase there */
static void test_sub_telemetry(void) {
    PaceSub a;
    pace_sub_reset(&a, 1, 0);
    uint64_t n = 1;
    /* every tick has its in-between picture, one guest vblank after the last, nothing late: each tick the caller lets
       show one shows it, the others show none (expected values, not a second scheduler: Codex 2026-12-16 F6) */
    for (int i = 0; i < 300; i++, n++) {
        int ok = i % 3 != 1;
        int sa = pace_sub_show(&a, 1, n, ok);
        CHECK(sa == ok, "tick %d: shown %d, the caller allowed %d", i, sa, ok);
        pace_sub_end(&a, sa, 0, 0);
    }
    CHECK(a.unjudged == 100 && a.ticks == 200 && a.subs == 200, "not judged %llu, ticks %llu, in-between %llu",
          (unsigned long long)a.unjudged, (unsigned long long)a.ticks, (unsigned long long)a.subs);
    /* a drop decided before a tick not judged waits for the next judged tick (as before the counter) */
    PaceSub d;
    pace_sub_reset(&d, 1, 0);
    uint64_t dn = 1;
    CHECK(pace_sub_show(&d, 1, dn++, 1) == 1, "first tick shows");
    CHECK(pace_sub_end(&d, 1, PACE_SUB_LATE_DROP_NS + 1000000, 0) == PACE_SUB_EV_DROP, "late: the next one drops");
    CHECK(pace_sub_show(&d, 1, dn++, 0) == 0 && d.unjudged == 1 && d.drops == 0 && d.drop_next,
          "not judged: the drop is still pending (unjudged %llu, drops %llu)", (unsigned long long)d.unjudged,
          (unsigned long long)d.drops);
    pace_sub_end(&d, 0, 0, 0);
    CHECK(pace_sub_show(&d, 1, dn++, 1) == 0 && d.drops == 1 && !d.drop_next, "the next judged tick drops");
    pace_sub_end(&d, 0, 0, 0);
    CHECK(pace_sub_show(&d, 1, dn++, 1) == 1, "then shows again");
    pace_sub_end(&d, 1, 0, 0);
    /* the loss window ages on ticks not judged: 5 ticks late from their presents, then `gap` ticks not judged, then a
       sixth: within the window it loses the schedule, after 120 ticks not judged the five have aged out */
    static const int gaps[] = {10, 120};
    for (int gi = 0; gi < 2; gi++) {
        PaceSub w;
        pace_sub_reset(&w, 1, 0);
        uint64_t wn = 1;
        const uint64_t L = PACE_SUB_LATE_DROP_NS + 1000000;
        int ev = 0;
        for (int k = 0; k < PACE_SUB_LOST_DROPS; k++) {
            if (k == PACE_SUB_LOST_DROPS - 1)
                for (int j = 0; j < gaps[gi]; j++) {
                    pace_sub_show(&w, 1, wn++, 0);
                    pace_sub_end(&w, 0, 0, 0);
                }
            CHECK(pace_sub_show(&w, 1, wn++, 1) == 1, "gap %d: late tick %d shows", gaps[gi], k);
            ev = pace_sub_end(&w, 1, L, L);
            if (k < PACE_SUB_LOST_DROPS - 1) {   /* its drop */
                pace_sub_show(&w, 1, wn++, 1);
                pace_sub_end(&w, 0, 0, 0);
            }
        }
        if (gaps[gi] < PACE_SUB_LOST_WINDOW - 2 * PACE_SUB_LOST_DROPS)
            CHECK(ev == PACE_SUB_EV_LOST && w.losses == 1, "gap %d: within the window, lost (ev %d)", gaps[gi], ev);
        else
            CHECK(ev == PACE_SUB_EV_DROP && w.losses == 0 && w.present_late == PACE_SUB_LOST_DROPS,
                  "gap %d: the first five aged out on ticks not judged (ev %d, losses %llu)", gaps[gi], ev,
                  (unsigned long long)w.losses);
    }
    a.lost = 1;
    pace_sub_show(&a, 1, n++, 0);
    CHECK(a.unjudged == 100, "a lost tick is not counted as not judged");
    PaceSub z;
    pace_sub_reset(&z, 0, 0);
    pace_sub_show(&z, 1, 1, 0);
    CHECK(z.unjudged == 0, "an inactive schedule counts nothing");
    PaceClock c = {1000, 10, 100};
    uint64_t v = pace_clock_time(&c, 10), R = 8333333;
    CHECK(pace_sub_slot_phase(&c, 10, v + 6600000, R) == 6600000, "a return 6.6 ms after the vblank: phase 6.6 ms");
    CHECK(pace_sub_slot_phase(&c, 10, v + R + 6600000, R) == 6600000, "a refresh later: the same phase");
    CHECK(pace_sub_slot_phase(&c, 10, v + 2 * R + 100, R) == 100, "two refreshes later");
    CHECK(pace_sub_slot_phase(&c, 10, v - 5, R) == 0 && pace_sub_slot_phase(&c, 10, v + 5, 0) == 0,
          "before the vblank, or no refresh: 0");
}

/* PR #157 r3: the tick's deadline follows the game's own vblank wait. waited: the guest vblank the game waited for inside
 * the tick (platform.c plat_vblank_waited; 0: none). A wait that ended before the pacer's vblank changes nothing; one
 * that ran to it (or past it) gives the tick until the vblank after it, as a tick the pacer woke there has */
static void test_sub_vwait(void) {
    PaceClock c = {1000, 10, 100};
    const uint64_t w8 = 8000000;   /* 8 ms of the tick's own work */
    CHECK(pace_sub_frame(&c, 10, 0, w8) == 10 && pace_sub_frame(&c, 10, 7, w8) == 10 &&
          pace_sub_frame(&c, 10, 10, w8) == 10, "no wait, or one before the pacer's vblank: the pacer's frame");
    CHECK(pace_sub_frame(&c, 10, 11, w8) == 11, "the game waited for the pacer's vblank: its deadline is the next one "
          "(got %llu)", (unsigned long long)pace_sub_frame(&c, 10, 11, w8));
    CHECK(pace_sub_frame(&c, 10, 12, w8) == 12, "a wait past it: from the one it waited for");
    CHECK(pace_sub_frame(&c, 10, 11, 0) == 11, "the work unknown: from the one it waited for");
    /* GPT review 2026-12-15 F1: the tick's own work (less the wait) more than a tick plus PACE_SUB_LATE_DROP_NS is a lag
       whatever it waited for: the pacer's frame */
    uint64_t tick = pace_clock_time(&c, 11) - pace_clock_time(&c, 10);
    CHECK(pace_sub_frame(&c, 10, 11, tick + PACE_SUB_LATE_DROP_NS) == 11, "a tick of work plus the margin: still excused");
    CHECK(pace_sub_frame(&c, 10, 11, tick + PACE_SUB_LATE_DROP_NS + 1) == 10 &&
          pace_sub_frame(&c, 10, 12, 25000000) == 10, "25 ms of the tick's own work around the wait: a lag");
    uint64_t v11 = pace_clock_time(&c, 11);
    /* back 5.5 ms past the pacer's vblank after waiting for it: in time for the next one */
    CHECK(pace_sub_late(&c, pace_sub_frame(&c, 10, 11, w8), v11 + 5500000) == 0, "after the game's wait: in time");
    CHECK(pace_sub_late(&c, pace_sub_frame(&c, 10, 0, w8), v11 + 5500000) == 5500000, "no wait: 5.5 ms late");
    /* the count: a sub-frame tick past the pacer's vblank, in time after the game's wait (a drop excused) */
    PaceSub s;
    pace_sub_reset(&s, 1, 0);
    CHECK(pace_sub_show(&s, 1, 5, 1) == 1, "shows its in-between picture");
    pace_sub_note_vwait(&s, 1, 1, 5500000, 0);
    CHECK(pace_sub_end(&s, 1, 0, 0) == PACE_SUB_EV_NONE && !s.drop_next, "no drop");
    CHECK(s.vwait_ticks == 1 && s.vwait_kept == 1, "counted: %llu waits, %llu kept", (unsigned long long)s.vwait_ticks,
          (unsigned long long)s.vwait_kept);
    /* a genuine lag after the wait (late even from the vblank after it): dropped, not counted as kept */
    CHECK(pace_sub_show(&s, 1, 6, 1) == 1, "shows its in-between picture (2)");
    pace_sub_note_vwait(&s, 1, 1, 22000000, 5300000);
    CHECK(pace_sub_end(&s, 1, 5300000, 0) == PACE_SUB_EV_DROP && s.vwait_kept == 1 && s.vwait_ticks == 2,
          "a lag after the wait still drops (kept %llu)", (unsigned long long)s.vwait_kept);
    /* the dropped tick (no in-between picture) and a lost schedule count nothing as kept */
    CHECK(pace_sub_show(&s, 1, 7, 1) == 0, "dropped");
    pace_sub_note_vwait(&s, 0, 1, 5500000, 0);
    pace_sub_end(&s, 0, 0, 0);
    CHECK(s.vwait_kept == 1 && s.vwait_ticks == 3, "a tick without an in-between picture keeps none");
    s.lost = 1;
    s.wait = 100;
    pace_sub_show(&s, 1, 8, 1);
    pace_sub_note_vwait(&s, 1, 1, 5500000, 0);
    pace_sub_end(&s, 1, 0, 0);
    CHECK(s.vwait_kept == 1 && s.vwait_ticks == 3, "lost: nothing counted");
}

/* PR #157 r2: transient episodes (an area load, a texture decode, a scene change) do not count toward a loss. A tick
 * whose own work ran more than PACE_SUB_LATE_DROP_NS past the vblank (a hitch), or a snapped replay (the scene
 * changed), clears the loss window and opens PACE_SUB_GRACE ticks in which late presents still drop the next
 * in-between picture but do not count. A display too slow outside such episodes still loses the schedule */
static void test_sub_grace(void) {
    PaceSub s;
    pace_sub_reset(&s, 1, 0);
    uint64_t n = 1;
    int ev = PACE_SUB_EV_NONE;
    /* a hitch, then ten ticks whose presents came back 6 ms late (the load's uploads in the swaps) */
    pace_sub_show(&s, 1, n++, 1);
    pace_sub_note_work(&s, 30000000);
    pace_sub_end(&s, 1, 30000000, 0);
    for (int i = 0; i < 20 && ev != PACE_SUB_EV_LOST; i++) {
        int sh = pace_sub_show(&s, 1, n++, 1);
        ev = pace_sub_end(&s, sh, sh ? 6000000 : 0, sh ? 6000000 : 0);
    }
    CHECK(ev != PACE_SUB_EV_LOST && s.losses == 0, "late presents after a hitch lost the schedule (losses %llu)",
          (unsigned long long)s.losses);
    CHECK(s.drops >= 9 && s.excused >= 9, "they still drop (drops %llu, excused %llu)", (unsigned long long)s.drops,
          (unsigned long long)s.excused);
    /* the grace runs out: the same late presents lose it */
    for (int i = 0; i < PACE_SUB_GRACE; i++) { pace_sub_show(&s, 1, n++, 1); pace_sub_end(&s, 0, 0, 0); }
    for (int i = 0; i < 20 && ev != PACE_SUB_EV_LOST; i++) {
        int sh = pace_sub_show(&s, 1, n++, 1);
        ev = pace_sub_end(&s, sh, sh ? 6000000 : 0, sh ? 6000000 : 0);
    }
    CHECK(ev == PACE_SUB_EV_LOST, "after the grace late presents lose the schedule");
    /* a submit a little past the vblank (the game's own vblank wait) is no hitch */
    pace_sub_reset(&s, 1, 0);
    ev = PACE_SUB_EV_NONE;
    for (int i = 0; i < 20 && ev != PACE_SUB_EV_LOST; i++) {
        int sh = pace_sub_show(&s, 1, n++, 1);
        pace_sub_note_work(&s, PACE_SUB_LATE_DROP_NS);
        ev = pace_sub_end(&s, sh, sh ? 6000000 : 0, sh ? 6000000 : 0);
    }
    CHECK(ev == PACE_SUB_EV_LOST, "a submit at the threshold opened a grace");
    /* a hitch clears the window: PACE_SUB_LOST_DROPS - 1 late ticks, the hitch, then as many more (all within the
       window) are not PACE_SUB_LOST_DROPS */
    pace_sub_reset(&s, 1, 0);
    for (int i = 0; i < PACE_SUB_LOST_DROPS - 1; i++) {
        pace_sub_show(&s, 1, n++, 1);
        pace_sub_end(&s, 1, 6000000, 6000000);
        pace_sub_show(&s, 0, n++, 1);
        pace_sub_end(&s, 0, 0, 0);
    }
    pace_sub_show(&s, 1, n++, 1);
    /* (Codex overlay + loss tuning F7: checked at the hitch itself - the loop below ages the late ticks out of the
       window on its own) */
    CHECK(pace_sub_win_count(&s) == PACE_SUB_LOST_DROPS - 1, "%d late ticks in the window before the hitch",
          pace_sub_win_count(&s));
    pace_sub_note_work(&s, 20000000);
    CHECK(pace_sub_win_count(&s) == 0, "the hitch cleared the window (%d)", pace_sub_win_count(&s));
    pace_sub_end(&s, 1, 20000000, 0);
    for (int i = 0; i < PACE_SUB_GRACE; i++) { pace_sub_show(&s, 1, n++, 1); pace_sub_end(&s, 0, 0, 0); }
    ev = PACE_SUB_EV_NONE;
    for (int i = 0; i < PACE_SUB_LOST_DROPS - 1; i++) {
        pace_sub_show(&s, 1, n++, 1);
        ev = pace_sub_end(&s, 1, 6000000, 6000000);
        pace_sub_show(&s, 0, n++, 1);
        pace_sub_end(&s, 0, 0, 0);
    }
    CHECK(ev == PACE_SUB_EV_DROP && s.losses == 0, "the hitch cleared the late ticks before it (losses %llu)",
          (unsigned long long)s.losses);
    /* a snapped replay (a scene change: an area load follows) opens the grace too */
    pace_sub_reset(&s, 1, 0);
    CHECK(pace_sub_show(&s, 0, n++, 1) == 0 && s.snaps == 1, "snap");
    pace_sub_end(&s, 0, 0, 0);
    ev = PACE_SUB_EV_NONE;
    for (int i = 0; i < 20 && ev != PACE_SUB_EV_LOST; i++) {
        int sh = pace_sub_show(&s, 1, n++, 1);
        ev = pace_sub_end(&s, sh, sh ? 6000000 : 0, sh ? 6000000 : 0);
    }
    CHECK(s.losses == 0, "late presents after a scene change lost the schedule (losses %llu)", (unsigned long long)s.losses);
    /* while lost a hitch changes nothing: the retry comes as counted */
    pace_sub_reset(&s, 1, 0);
    ev = PACE_SUB_EV_NONE;
    for (int i = 0; i < 20 && ev != PACE_SUB_EV_LOST; i++) {
        int sh = pace_sub_show(&s, 1, n++, 1);
        ev = pace_sub_end(&s, sh, sh ? 6000000 : 0, sh ? 6000000 : 0);
    }
    long w = s.wait;
    pace_sub_note_work(&s, 50000000);
    CHECK(s.lost && s.wait == w && s.grace == 0, "a hitch while lost (wait %ld, grace %d)", s.wait, s.grace);
}

/* Codex 2026-12-15 (overlay + loss tuning) F1: a grace must not be renewable for ever. A display too slow for two
 * presents a tick, with a hitch (or a snapped replay) every 30 ticks - a load that never ends, or late starts of its
 * own making - kept every late present excused and never lost the schedule. An episode's grace is bounded, and a new
 * one waits until PACE_SUB_LOST_WINDOW ticks have been judged without one: such a display still loses it */
static void test_sub_grace_bounded(void) {
    for (int snap = 0; snap < 2; snap++) {
        PaceSub s;
        pace_sub_reset(&s, 1, 0);
        uint64_t n = 1;
        int lost_at = -1;
        for (int i = 0; i < 1200 && lost_at < 0; i++) {
            /* (a snap on two ticks running: one of them is not a drop's) */
            int sh = pace_sub_show(&s, snap && i % 30 <= 1 ? 0 : 1, n++, 1);
            if (!snap && i % 30 == 0) pace_sub_note_work(&s, 20000000);
            if (pace_sub_end(&s, sh, sh ? 6000000 : 0, sh ? 6000000 : 0) == PACE_SUB_EV_LOST) lost_at = i;
        }
        CHECK(lost_at >= 0 && lost_at < 300, "%s every 30 ticks hid a display too slow for two presents (lost at tick %d, "
              "excused %llu)", snap ? "a snap" : "a hitch", lost_at, (unsigned long long)s.excused);
    }
    /* Codex 2026-12-15 (loss persistence) F1: the cool-down between two episodes must judge a whole loss window. A snap
       every 30 ticks renews a grace to its 180-tick cap; a display slipping every 12 ticks (5 a second) then had 60
       judged ticks to reach 6 slips within 120 before the next snap cleared the window, so it reached 5 and was never
       lost */
    for (int snap = 0; snap < 2; snap++) {
        PaceSub s;
        pace_sub_reset(&s, 1, 0);
        uint64_t n = 1;
        int lost_at = -1;
        for (int i = 0; i < 2400 && lost_at < 0; i++) {
            int sh = pace_sub_show(&s, snap && i % 30 == 0 ? 0 : 1, n++, 1);
            if (!snap && i % 30 == 0) pace_sub_note_work(&s, 20000000);
            uint64_t lt = sh && i % 12 == 3 ? 8333333ull : 0;
            if (pace_sub_end(&s, sh, lt, lt) == PACE_SUB_EV_LOST) lost_at = i;
        }
        CHECK(lost_at >= 0 && lost_at < 600, "%s every 30 ticks hid slips every 12 ticks (lost at tick %d, excused %llu, "
              "late from the presents %llu)", snap ? "a snap" : "a hitch", lost_at, (unsigned long long)s.excused,
              (unsigned long long)s.present_late);
    }
    /* F4: ticks in a grace (their late presents excused) do not forgive the failures: lose once, then a hitch whose
       grace excuses late presents, then clean ticks - 300 counted ticks in all, but not 300 judged ones */
    PaceSub g;
    pace_sub_reset(&g, 1, 0);
    uint64_t gc = 1;
    int ev = PACE_SUB_EV_NONE;
    for (int i = 0; i < 12 && ev != PACE_SUB_EV_LOST; i++) {
        int sh = pace_sub_show(&g, 1, gc++, 1);
        ev = pace_sub_end(&g, sh, sh ? 6000000 : 0, sh ? 6000000 : 0);
    }
    while (g.lost) { pace_sub_show(&g, 1, gc++, 1); pace_sub_end(&g, 0, 0, 0); }
    CHECK(ev == PACE_SUB_EV_LOST && g.fails == 1, "lost once (fails %d)", g.fails);
    for (int i = 0; i < PACE_SUB_FORGIVE; i++) {
        int sh = pace_sub_show(&g, 1, gc++, 1);
        if (i == 0) pace_sub_note_work(&g, 20000000);
        int bad = sh && i < PACE_SUB_GRACE;
        pace_sub_end(&g, sh, bad ? 6000000 : 0, bad ? 6000000 : 0);
    }
    CHECK(g.losses == 1 && g.excused > 0, "the grace excused its late presents (losses %llu, excused %llu)",
          (unsigned long long)g.losses, (unsigned long long)g.excused);
    CHECK(g.fails == 1, "ticks in a grace forgave the failures (fails %d)", g.fails);
    for (int i = 0; i < PACE_SUB_FORGIVE; i++) { int sh = pace_sub_show(&g, 1, gc++, 1); pace_sub_end(&g, sh, 0, 0); }
    CHECK(g.fails == 0, "judged ticks forgive them (fails %d)", g.fails);
}

/* one tick of the schedule at the state machine: slip = the tick came back a refresh past its deadline because of its
 * presents (a 25.0 ms tick at 120 Hz), if it showed an in-between picture. Returns pace_sub_end's event */
#define SLIP_NS 8333333ull
static int sub_tick(PaceSub *s, uint64_t *n, int slip) {
    int sh = pace_sub_show(s, 1, (*n)++, 1);
    uint64_t lt = sh && slip ? SLIP_NS : 0;
    return pace_sub_end(s, sh, lt, lt);
}
/* ticks [0, len) with a slip at each tick listed in at[] (sorted, -1 ends it); returns the losses */
static uint64_t sub_run(PaceSub *s, uint64_t *n, int len, const int *at) {
    uint64_t l0 = s->losses;
    for (int t = 0, k = 0; t < len; t++) {
        int slip = at[k] == t;
        if (slip) k++;
        sub_tick(s, n, slip);
    }
    return s->losses - l0;
}

/* PR #157 r4 (Sean's log, RTX 3090, G-Sync at 120 Hz, 196 s): late in the run the canonical swap began waiting about a
 * refresh (the cumulative canonical swap wait p99 0.11 -> 8.31 ms within 600 ticks from about s119: 120 presents a
 * second on a panel capped at 120 Hz leave no slack), and single one-refresh slips (25.0 ms ticks) came in steady play.
 * Each slip drops the next in-between picture (its slot given back), which is all a transient slip needs, but 3
 * within 60 ticks lost the schedule: losses 3 and 4 were 3 counted slips each and nothing after them, and each cost
 * 60 ticks of the canonical picture alone (the G-Sync panel down at about 60 Hz for a second). A loss now needs
 * persistent lateness: PACE_SUB_LOST_DROPS late-from-the-presents ticks within PACE_SUB_LOST_WINDOW judged ticks */
static void test_sub_transient_slips(void) {
    PaceSub s;
    uint64_t n = 1;
    /* 3 one-refresh slips, then 600 clean ticks: 3 drops, no loss */
    pace_sub_reset(&s, 1, 0);
    static const int three[] = {0, 10, 20, -1};
    CHECK(sub_run(&s, &n, 620, three) == 0 && s.losses == 0, "3 one-refresh slips lost the schedule (losses %llu)",
          (unsigned long long)s.losses);
    CHECK(s.drops == 3 && s.present_late == 3 && s.subs == 617, "3 slips: drops %llu, late from the presents %llu, "
          "in-between %llu", (unsigned long long)s.drops, (unsigned long long)s.present_late,
          (unsigned long long)s.subs);
    /* any 3 slips within 60 ticks, wherever they fall (each drop given its tick): no loss */
    uint64_t lost_any = 0, combos = 0;
    for (int a = 0; a < 56; a++)
        for (int b = a + 2; b < 58; b++)
            for (int c = b + 2; c < 60; c++) {
                const int at[] = {a, b, c, -1};
                pace_sub_reset(&s, 1, 0);
                lost_any += sub_run(&s, &n, 70, at) != 0;
                combos++;
            }
    CHECK(lost_any == 0, "%llu of %llu placements of 3 slips within 60 ticks lost the schedule",
          (unsigned long long)lost_any, (unsigned long long)combos);
    /* Sean's loss 3: steady play (work 5 ms, the trace second before it 16.50-16.84 ms a tick), 3 slips within a
       second, then clean: the retry found nothing late again */
    pace_sub_reset(&s, 1, 0);
    static const int loss3[] = {300, 318, 341, -1};
    CHECK(sub_run(&s, &n, 1000, loss3) == 0 && s.drops == 3, "Sean's loss 3 pattern: losses %llu, drops %llu",
          (unsigned long long)s.losses, (unsigned long long)s.drops);
    /* Sean's loss 4: an area change (a snapped replay and a hitch: the grace, nothing excused in it), then one slip
       about every 25 ticks (trace seconds after the change: longest tick 27.3, 25.0, 25.0 ms), then clean */
    pace_sub_reset(&s, 1, 0);
    static const int none[] = {-1};
    sub_run(&s, &n, 300, none);
    pace_sub_show(&s, 0, n++, 1);   /* the snap (prev-gens) */
    pace_sub_end(&s, 0, 0, 0);
    pace_sub_show(&s, 1, n++, 1);   /* the area load's hitch */
    pace_sub_note_work(&s, 30000000);
    pace_sub_end(&s, 1, 30000000, 0);
    static const int loss4[] = {75, 100, 125, 150, -1};
    CHECK(sub_run(&s, &n, 800, loss4) == 0 && s.losses == 0 && s.drops == 5 && s.excused == 0,
          "Sean's loss 4 pattern: losses %llu, drops %llu (the hitch's and 4 slips'), excused %llu",
          (unsigned long long)s.losses, (unsigned long long)s.drops, (unsigned long long)s.excused);
    /* the two back to back, as in the log (loss 3, a few seconds, then loss 4's area change): no loss either */
    pace_sub_reset(&s, 1, 0);
    uint64_t lost = sub_run(&s, &n, 400, loss3);
    pace_sub_show(&s, 0, n++, 1);
    pace_sub_end(&s, 0, 0, 0);
    lost += sub_run(&s, &n, 400, loss4);
    CHECK(lost == 0 && s.drops == 7, "losses 3 and 4 back to back: losses %llu, drops %llu", (unsigned long long)lost,
          (unsigned long long)s.drops);
    /* persistent lateness still loses: a slip every 10 ticks (6 a second) within 2 s, every other tick (a display too
       slow for two presents a tick) within a quarter second */
    for (int every = 2; every <= 10; every += 8) {
        pace_sub_reset(&s, 1, 0);
        int lost_at = -1;
        for (int t = 0; t < 600 && lost_at < 0; t++)
            if (sub_tick(&s, &n, t % every == 0) == PACE_SUB_EV_LOST) lost_at = t;
        CHECK(lost_at >= 0 && lost_at <= (every == 2 ? 15 : PACE_SUB_LOST_WINDOW), "a slip every %d ticks: lost at %d",
              every, lost_at);
    }
    /* the window's far edge (Codex 2026-12-15, loss persistence, F6: drops_win's upper word): 6 slips spanning
       PACE_SUB_LOST_WINDOW ticks lose the schedule, the same 6 spanning one tick more do not */
    static const int edge_in[] = {0, 24, 48, 72, 96, PACE_SUB_LOST_WINDOW - 1, -1};
    static const int edge_out[] = {0, 24, 48, 72, 96, PACE_SUB_LOST_WINDOW, -1};
    pace_sub_reset(&s, 1, 0);
    CHECK(sub_run(&s, &n, 200, edge_in) == 1, "6 slips within %d ticks: losses %llu", PACE_SUB_LOST_WINDOW,
          (unsigned long long)s.losses);
    pace_sub_reset(&s, 1, 0);
    CHECK(sub_run(&s, &n, 200, edge_out) == 0, "6 slips within %d ticks: losses %llu", PACE_SUB_LOST_WINDOW + 1,
          (unsigned long long)s.losses);
}

/* PR #157 r2: the FPS overlay counted game frames only, so it read 60 while 120 pictures a second were shown. It
 * counts both: the game's ticks (the first composite of a tick) and every picture presented (the in-between one and
 * the canonical one), and shows both while frame rate 120 runs */
static void test_rate(void) {
    PaceRate r;
    memset(&r, 0, sizeof r);
    uint64_t t = 5000000000ull;
    for (int i = 0; i < 180; i++) {   /* 3 s of the schedule: an in-between picture, then the canonical one */
        pace_rate_note(&r, t, 0);
        pace_rate_note(&r, t + 8333333, 1);
        t += PACE_PERIOD_NS;
    }
    CHECK(r.tick_hz > 59.5f && r.tick_hz < 60.5f, "schedule: %.2f game frames a second", r.tick_hz);
    CHECK(r.pic_hz > 119.0f && r.pic_hz < 121.0f, "schedule: %.2f pictures a second", r.pic_hz);
    char b[64];
    pace_rate_label(b, sizeof b, &r, 1);
    CHECK(!strcmp(b, "60.0 FPS | 120 Hz"), "label while frame rate 120 runs: '%s'", b);
    for (int i = 0; i < 180; i++) {   /* lost: the canonical picture alone */
        pace_rate_note(&r, t, 0);
        t += PACE_PERIOD_NS;
    }
    CHECK(r.tick_hz > 59.5f && r.tick_hz < 60.5f && r.pic_hz > 59.5f && r.pic_hz < 60.5f, "lost: %.2f / %.2f",
          r.tick_hz, r.pic_hz);
    pace_rate_label(b, sizeof b, &r, 1);
    CHECK(!strcmp(b, "60.0 FPS | 60 Hz"), "label while lost: '%s'", b);
    pace_rate_label(b, sizeof b, &r, 0);
    CHECK(!strcmp(b, "60.0 FPS"), "label at frame rate 60: '%s'", b);
    /* every other tick with its in-between picture (drops): 90 a second */
    for (int i = 0; i < 180; i++) {
        pace_rate_note(&r, t, 0);
        if (i & 1) pace_rate_note(&r, t + 8333333, 1);
        t += PACE_PERIOD_NS;
    }
    CHECK(r.pic_hz > 89.0f && r.pic_hz < 91.0f, "half the in-between pictures: %.2f a second", r.pic_hz);
}

/* Codex F1: the top screen's window must be the one whose swaps wait. SDL's Wayland backend keeps one swap interval for
 * all windows, so with two windows the bottom one's interval 0 is the top one's too: neither waits, and the two
 * pictures of a tick would go to the compositor back to back (the in-between one mostly never shown) */
static void test_sub_window_ok(void) {
    /* separate, top_waits, shared_interval, lease */
    CHECK(pace_sub_window_ok(0, 1, 0, 0), "one window");
    CHECK(pace_sub_window_ok(0, 1, 1, 0), "one window on Wayland: its interval is its own");
    CHECK(pace_sub_window_ok(1, 1, 0, 0), "two windows, the top one waits");
    CHECK(!pace_sub_window_ok(1, 0, 0, 0), "two windows, the top one hidden: the bottom one waits");
    CHECK(!pace_sub_window_ok(1, 1, 1, 0), "two windows on Wayland: one shared interval, the bottom's 0 wins");
    CHECK(!pace_sub_window_ok(0, 1, 0, 1), "a DRM lease");
}

/* Codex F2: the swap interval plat_apply_vsync asks for. frame_rate 60 keeps the rule it had (adaptive first where the
 * driver has it); the 2:1 schedule asks for plain interval 1: an adaptive swap that misses its refresh tears and returns
 * at once, so a tick whose in-between picture is late never comes back late - no drop, no loss, a torn picture every
 * tick while frames are too slow for two presents */
static void test_vsync_ask(void) {
    int ad = -1;
    /* off, on, sub, hz, one_refresh (0: the other builds' vsync auto rule, k refreshes) */
    CHECK(pace_vsync_ask(1, 0, 0, 120.0f, 0, &ad) == 0 && !ad, "off: none");
    CHECK(pace_vsync_ask(1, 0, 1, 120.0f, 0, &ad) == 0 && !ad, "off wins over the schedule");
    CHECK(pace_vsync_ask(0, 1, 0, 144.0f, 0, &ad) == 1 && ad, "on: 1, adaptive first");
    CHECK(pace_vsync_ask(0, 0, 0, 120.0f, 0, &ad) == 2 && ad, "auto at 120 Hz: 2, adaptive first");
    CHECK(pace_vsync_ask(0, 0, 0, 60.0f, 0, &ad) == 1 && ad, "auto at 60 Hz: 1, adaptive first");
    CHECK(pace_vsync_ask(0, 0, 0, 144.0f, 0, &ad) == 0 && !ad, "auto at 144 Hz: none");
    CHECK(pace_vsync_ask(0, 0, 0, 0.0f, 0, &ad) == 1 && ad, "auto, unknown rate: 1, adaptive first");
    CHECK(pace_vsync_ask(0, 0, 1, 120.0f, 0, &ad) == 1 && !ad, "the 2:1 schedule (auto): plain interval 1");
    CHECK(pace_vsync_ask(0, 1, 1, 120.0f, 0, &ad) == 1 && !ad, "the 2:1 schedule (on): plain interval 1");
    /* PR #157 (Sean's 48 fps): a lost schedule keeps plain interval 1 and the software grid. It asked vsync auto's
       adaptive interval 2 and ran the 60 Hz vsync lock, which a VRR panel turned into 20.83 ms swaps (its 48 Hz floor)
       that the lock never drops, and every loss and retry changed the interval */
    CHECK(pace_sub_asks_interval1(1, 0) && !pace_sub_asks_interval1(0, 0) && !pace_sub_asks_interval1(0, 1),
          "interval 1 while the schedule may run");
    CHECK(pace_sub_asks_interval1(1, 1), "a lost schedule keeps interval 1");
    int k = pace_vsync_ask(0, 0, pace_sub_asks_interval1(1, 1), 120.0f, 0, &ad);
    CHECK(k == 1 && !ad && !pace_vsync_lockable(k, k, 120.0f),
          "lost at 120 Hz: interval %d (adaptive %d), no vsync lock - the software grid paces it", k, ad);
    /* PR #159 merged: vsync auto's term is pace_vsync_auto with the build's rule. Windows (one_refresh 1) asks one
       refresh at 120 / 180 / 240 Hz, adaptive first, never the lock; the 2:1 schedule is unchanged (plain 1) and its
       interval 1 is not auto's cap (plat_apply_vsync passes mode == LAYOUT_VSYNC_AUTO && !sub) */
    CHECK(pace_vsync_ask(0, 0, 0, 120.0f, 1, &ad) == 1 && ad, "windows auto at 120 Hz: 1, adaptive first");
    CHECK(!pace_vsync_lockable(1, 1, 120.0f), "windows auto at 120 Hz: no vsync lock");
    CHECK(pace_vsync_ask(0, 0, 0, 119.88f, 1, &ad) == 1 && ad && pace_vsync_ask(0, 0, 0, 180.0f, 1, &ad) == 1 && ad &&
          pace_vsync_ask(0, 0, 0, 240.0f, 1, &ad) == 1 && ad, "windows auto at 119.88 / 180 / 240 Hz: 1, adaptive first");
    CHECK(pace_vsync_ask(0, 0, 0, 60.0f, 1, &ad) == 1 && ad, "windows auto at 60 Hz: 1, adaptive first");
    CHECK(pace_vsync_ask(0, 0, 0, 144.0f, 1, &ad) == 0 && !ad, "windows auto at 144 Hz: none");
    CHECK(pace_vsync_ask(0, 0, 0, 0.0f, 1, &ad) == 1 && ad, "windows auto, unknown rate: 1, adaptive first");
    CHECK(pace_vsync_ask(0, 1, 0, 120.0f, 1, &ad) == 1 && ad && pace_vsync_ask(1, 0, 0, 120.0f, 1, &ad) == 0 && !ad,
          "windows on / off at 120 Hz: as the other builds");
    CHECK(pace_vsync_ask(0, 0, 1, 120.0f, 1, &ad) == 1 && !ad && pace_vsync_ask(0, 1, 1, 120.0f, 1, &ad) == 1 && !ad,
          "windows, the 2:1 schedule: plain interval 1");
    k = pace_vsync_ask(0, 0, pace_sub_asks_interval1(1, 1), 120.0f, 1, &ad);
    CHECK(k == 1 && !ad && !pace_vsync_lockable(k, k, 120.0f), "windows, lost at 120 Hz: plain interval 1, no lock");
    int auto_mode = 1, sub = 1;   /* VSync Auto, the 2:1 schedule may run */
    CHECK(!pace_vsync_auto_capped(auto_mode && !sub, 120.0f, 1, k),
          "windows, the 2:1 schedule's interval 1 is not a capped auto");
    sub = 0;
    CHECK(pace_vsync_auto_capped(auto_mode && !sub, 120.0f, 1, pace_vsync_ask(0, 0, sub, 120.0f, 1, &ad)),
          "windows, frame rate 60 (or 120 inactive): auto at 120 Hz is capped");
    /* the build's own rule (PACE_VSYNC_AUTO_ONE_REFRESH, as plat_apply_vsync passes it) */
    k = pace_vsync_ask(0, 0, 0, 120.0f, PACE_VSYNC_AUTO_ONE_REFRESH, &ad);
#ifdef ALBW_WINDOWS
    CHECK(k == 1 && ad, "windows build: auto at 120 Hz asks 1 (got %d)", k);
#else
    CHECK(k == 2 && ad, "this build: auto at 120 Hz asks 2 (got %d)", k);
#endif
}

/* Codex F10: the Esc menu's Frame rate row. Debug > Speed other than 100 % shows no in-between pictures, so the row says
 * inactive (README "120 Hz frame rate"), unless ALBW_FPS_FORCE runs them at any speed */
static void test_sub_status(void) {
    /* active, lost, speed, force */
    CHECK(pace_sub_status(1, 0, 100, 0) == PACE_SUB_ST_ON, "on");
    CHECK(pace_sub_status(1, 1, 100, 0) == PACE_SUB_ST_LOST, "lost");
    CHECK(pace_sub_status(0, 0, 100, 0) == PACE_SUB_ST_INACTIVE, "not eligible");
    CHECK(pace_sub_status(1, 0, 50, 0) == PACE_SUB_ST_INACTIVE, "Debug > Speed 50 %%");
    CHECK(pace_sub_status(1, 0, 200, 0) == PACE_SUB_ST_INACTIVE, "Debug > Speed 200 %%");
    CHECK(pace_sub_status(1, 0, 0, 0) == PACE_SUB_ST_INACTIVE, "Debug > Speed unlimited");
    CHECK(pace_sub_status(1, 1, 50, 0) == PACE_SUB_ST_INACTIVE, "lost at another speed: inactive");
    CHECK(pace_sub_status(1, 0, 0, 1) == PACE_SUB_ST_ON, "forced: on at any speed");
}

/* Codex F11: the swap-to-swap series across a pause. plat_end_frame swaps, then the Esc menu (or the name entry, the
 * background pause) holds the game for seconds and pace_restart ends the pause, and only then does the pacer note the
 * swap from before it: that swap must start nothing, or the next swap's interval is the whole pause */
static void test_swap_series(void) {
    PaceSwapSeries s = {0, 0};
    CHECK(pace_series_note(&s, 1000) == 0, "the first swap: no interval");
    CHECK(pace_series_note(&s, 9333) == 8333, "8.333 us");
    CHECK(pace_series_note(&s, 17666) == 8333, "again");
    /* a swap at 25999, the menu open for 5 s, its pace_restart at 5000025999, then the pacer notes the swap */
    pace_series_restart(&s, 5000025999ull);
    CHECK(pace_series_note(&s, 25999) == 0, "the swap from before the pause: no interval");
    uint64_t d = pace_series_note(&s, 5000030000ull);
    CHECK(d == 0, "the first swap after the pause measures nothing (got %llu ns)", (unsigned long long)d);
    CHECK(pace_series_note(&s, 5000038333ull) == 8333, "then the series goes on");
    /* a pause that ended before the swap (a state load at the frame point): the swap starts the series again */
    pace_series_restart(&s, 6000000000ull);
    CHECK(pace_series_note(&s, 6000004000ull) == 0, "the first swap after a restart measures nothing");
    CHECK(pace_series_note(&s, 6000012333ull) == 8333, "the next one does");
    /* stop (a lost schedule, Debug > Speed): no interval across it */
    pace_series_stop(&s);
    CHECK(pace_series_note(&s, 9000000000ull) == 0, "after a stop");
    CHECK(pace_series_note(&s, 9000008333ull) == 8333, "then again");
}

static void test_hist(void) {
    PaceHist h;
    pace_hist_reset(&h);
    CHECK(pace_hist_pct(&h, 50) == 0 && h.n == 0, "empty");
    for (int i = 0; i < 98; i++) pace_hist_add(&h, 8333333);
    pace_hist_add(&h, 16666667);
    pace_hist_add(&h, 90000000);   /* past the last bin: open-ended, max exact */
    CHECK(h.n == 100 && h.min == 8333333 && h.max == 90000000, "n / min / max");
    uint64_t p50 = pace_hist_pct(&h, 50), p99 = pace_hist_pct(&h, 99), p100 = pace_hist_pct(&h, 100);
    CHECK(u64abs_diff(p50, 8333333) <= PACE_HIST_BIN_NS, "p50 %llu", (unsigned long long)p50);
    CHECK(u64abs_diff(p99, 16666667) <= PACE_HIST_BIN_NS, "p99 %llu", (unsigned long long)p99);
    CHECK(p100 == 90000000, "p100 is the max (%llu)", (unsigned long long)p100);
    CHECK(pace_hist_pct(&h, 1) == p50, "p1");
    /* samples of at least a value (the pace-sub line's waits over half a refresh) */
    CHECK(pace_hist_over(&h, 10000000) == 2 && pace_hist_over(&h, 0) == 100 && pace_hist_over(&h, 8333333) == 100,
          "over: %llu %llu", (unsigned long long)pace_hist_over(&h, 10000000),
          (unsigned long long)pace_hist_over(&h, 8333333));
    CHECK(pace_hist_over(&h, 50000000) == 1 && pace_hist_over(&h, 90000001) == 0, "over, in the open-ended bin");
    pace_hist_reset(&h);
    CHECK(pace_hist_over(&h, 0) == 0, "over, empty");
    pace_hist_add(&h, 0);
    CHECK(pace_hist_pct(&h, 50) == 0, "a zero sample");
}

/* ---- the platform's 120 Hz loop (plat_end_frame) on a simulated display
 * Display: vblank j at phase + j * R. A swap at t first retires the frames already latched; with Q frames still waiting it
 * blocks until the oldest latches. Its frame latches at the first vblank after the swap returned, and never at a vblank
 * another frame already took. The scanned-out picture of each refresh is the frame latched last. */
#define SIM_MAXF 4
typedef struct {
    uint64_t R, phase;
    uint64_t floor;   /* 0: a fixed refresh every R. Else VRR: a refresh when a frame comes (not sooner than R after the
                         last), the panel's own one `floor` after the last when none comes (its minimum rate) */
    int Q;
    int own;          /* a swap returns when its own frame latches (a driver that blocks every present until it is
                         shown: PR #164's 2f2-r1 run, where the canonical swap waited about a refresh on every tick) */
    int nb;           /* swaps never wait: a swap with Q frames waiting queues its frame anyway, and the next GL call
                         (disp_gl: the composite before the submit, the second composite between the swaps) waits until
                         fewer than Q are waiting (r6, NVIDIA: the driver blocks inside GL calls, not in the swap) */
    uint64_t pend[SIM_MAXF];
    int npend;
    uint64_t last_latch;
    /* every latched frame: its latch time and tag (tick << 1 | canonical) */
    uint64_t *lt;
    uint32_t *tag;
    size_t nl, cap;
    int qmax;
    uint64_t wait_max;   /* the longest a swap call waited (its return less its call and the call's own 0.05 ms) */
} SimDisp;

static uint64_t disp_vblank_after(const SimDisp *d, uint64_t t) {
    if (t < d->phase) return d->phase;
    uint64_t j = (t - d->phase) / d->R + 1;
    return d->phase + j * d->R;
}
static void disp_retire(SimDisp *d, uint64_t t) {
    int k = 0;
    while (k < d->npend && d->pend[k] <= t) k++;
    if (k) {
        memmove(d->pend, d->pend + k, (size_t)(d->npend - k) * sizeof *d->pend);
        d->npend -= k;
    }
}
/* the swap's return; interval: refreshes the frame waits after the previous one (swap interval 1, or 2: the 60 Hz path's
 * auto interval on a 120 Hz panel) */
/* a GL call at t (nb: the queue's back-pressure lands here); returns when it can go on */
static uint64_t disp_gl(SimDisp *d, uint64_t t) {
    if (!d->nb) return t;
    disp_retire(d, t);
    if (d->npend >= d->Q) {   /* until fewer than Q frames wait */
        t = d->pend[d->npend - d->Q] + 20000;
        disp_retire(d, t);
    }
    return t;
}
static uint64_t disp_swap_n(SimDisp *d, uint64_t t, uint32_t tag, int interval) {
    const uint64_t t_call = t;
    disp_retire(d, t);
    if (!d->nb && d->npend >= d->Q) {   /* blocks until the oldest waiting frame latches */
        t = d->pend[0] + 20000;
        disp_retire(d, t);
    }
    uint64_t at;
    if (d->floor) {   /* VRR: interval 2 waits for a second refresh after the last frame's, which is the panel's own */
        uint64_t lo = d->nl ? d->last_latch + (interval >= 2 ? d->floor : d->R) : t;
        at = t > lo ? t : lo;
    } else {
        at = disp_vblank_after(d, t);
        if (d->nl && at < d->last_latch + (uint64_t)interval * d->R) at = d->last_latch + (uint64_t)interval * d->R;
    }
    d->last_latch = at;
    if (d->npend == SIM_MAXF) {   /* (nb with Q = SIM_MAXF: the oldest is dropped from the model, not the display) */
        memmove(d->pend, d->pend + 1, (SIM_MAXF - 1) * sizeof *d->pend);
        d->npend--;
    }
    d->pend[d->npend++] = at;
    if (d->npend > d->qmax) d->qmax = d->npend;
    if (d->nl == d->cap) {
        d->cap = d->cap ? d->cap * 2 : 4096;
        d->lt = realloc(d->lt, d->cap * sizeof *d->lt);
        d->tag = realloc(d->tag, d->cap * sizeof *d->tag);
    }
    d->lt[d->nl] = at;
    d->tag[d->nl++] = tag;
    uint64_t ret = d->own ? at : t;
    if (ret - t_call > d->wait_max) d->wait_max = ret - t_call;
    return ret + 50000;   /* the swap call itself (own: at its frame's latch) */
}
static uint64_t disp_swap(SimDisp *d, uint64_t t, uint32_t tag) { return disp_swap_n(d, t, tag, 1); }

typedef struct {
    PaceClock c;
    uint64_t frame, now;
    PaceSub s;
    SimDisp d;
    uint64_t ticks, maint, epoch0, base0, max_step, max_late, rephases, lost_ticks;
    uint64_t prev_count;
    double hz;              /* the display rate platform.c reads (g_vsync_hz): the lost path's interval, and the refresh
                               pace_sub_late_present allows; sim120_init: the display's own (sim120_shown_as: another) */
    uint64_t compB;         /* the second composite, between the in-between swap's return and the canonical swap (0:
                               0.3 ms; r6: the driver blocks inside GL calls there, 4-4.5 ms) */
    int vbl_skip;           /* with vbl_wait: the game's own wait waits for this many guest vblanks (0: 1) */
    int lost_interval;      /* the largest swap interval a lost tick ran */
    uint64_t lost_ns;       /* time spent in lost ticks */
    /* guest clock re-anchors (epoch / base changed) by a tick of the schedule, and by a lost tick (the 60 Hz path's
       vsync lock, which follows the swap: allowed there) */
    uint64_t anchors_sub, anchors_lost;
    uint64_t post;          /* the main thread's work after the canonical swap, before the pacer (platform.c: the Esc
                               menu, plat_qol_frame, a render-scale change), this tick */
    uint64_t vbl_wait;      /* 0, or the game waits for the next guest vblank inside its frame (wait_vblank_paced with
                               nothing presented yet: the title, the file select) and draws for this long after it */
    uint64_t late_vblank_ticks;   /* ticks of the schedule back more than PACE_SUB_LATE_DROP_NS past the pacer's vblank */
} Sim120;

static void sim120_init(Sim120 *m, double hz, uint64_t phase, int Q) {
    memset(m, 0, sizeof *m);
    m->c = (PaceClock){0, 0, 100};
    m->hz = hz;
    m->d.R = (uint64_t)(1e9 / hz + 0.5);
    m->d.phase = phase;
    m->d.Q = Q;
    pace_sub_reset(&m->s, 1, 0);
    m->now = 3000000;
    m->frame = pace_clock_snap(&m->c, m->now, 100);   /* plat_init's pace_restart: the grid starts here */
    m->epoch0 = m->c.epoch_ns;
    m->base0 = m->c.base;
}

/* a display that does not run at the rate the platform reads (a compositor at 60 Hz, a panel at 100 Hz, presents
 * slower than one a tick: the Game Over screen of PR #164's 2f2-r1 run): pictures are shown at the display's own
 * refreshes (sim120_init's hz), the platform believes `hz` */
static void sim120_shown_as(Sim120 *m, double hz) { m->hz = hz; }

/* one guest tick: the game's work, the presents (sub-frame then canonical, or canonical alone), the pacer (the
 * software grid with late-now, never re-anchored by a present), the scheduler's end of tick, then render_frame_end's
 * maintenance (one step a tick). replay_ok: the replay of this tick succeeded (0: snapped / failed). A lost schedule
 * presents the canonical picture alone at the swap interval platform.c's plat_apply_vsync asks then (pace_vsync_ask,
 * vsync auto, with pace_sub_asks_interval1) and paces it as pace_to would: the vsync lock (which re-anchors the clock
 * at the swap's return, pace_clock_lock) where that interval paces 60 Hz by itself, else the software grid */
static void sim120_tick(Sim120 *m, uint64_t work, int replay_ok, uint64_t stall) {
    int want = pace_sub_want_next(&m->s), lost = m->s.lost;
    uint64_t e0 = m->c.epoch_ns, b0 = m->c.base, t0 = m->now, waited = 0, blocked = 0;
    m->now += work;
    if (m->vbl_wait) {   /* the game's own vblank wait, then its draws: the submit lands just past the guest vblank */
        uint64_t skip = m->vbl_skip > 1 ? (uint64_t)m->vbl_skip : 1;
        uint64_t vn = pace_clock_count(&m->c, m->now), w1 = pace_clock_time(&m->c, vn + skip);
        waited = vn + skip;   /* platform.c plat_vblank_waited: the vblank it waited for, and how long it blocked */
        blocked = w1 > m->now ? w1 - m->now : 0;
        m->now = w1 + m->vbl_wait;
    }
    m->now = disp_gl(&m->d, m->now);     /* (nb: the composite's GL calls wait for the driver's queue) */
    uint64_t submit = m->now + 300000;   /* the composite: the tick's submit (platform.c g_work.end) */
    uint64_t own = submit - t0 - blocked;   /* the tick's own work (platform.c plat_sub_pace) */
    uint64_t count = pace_clock_count(&m->c, m->now);
    if (m->ticks && count - m->prev_count > m->max_step) m->max_step = count - m->prev_count;
    m->prev_count = count;
    int shown = pace_sub_show(&m->s, want && replay_ok, count, 1);
    uint32_t tk = (uint32_t)(m->ticks << 1);
    int lock = 0;
    if (lost) {
        int ad, k = pace_vsync_ask(0, 0, pace_sub_asks_interval1(1, 1), (float)m->hz, PACE_VSYNC_AUTO_ONE_REFRESH, &ad);
        lock = pace_vsync_lockable(k, k, (float)m->hz);
        if (k > m->lost_interval) m->lost_interval = k;
        m->now = disp_swap_n(&m->d, submit, tk | 1, k) + stall;
        if (lock) pace_clock_lock(&m->c, &m->frame, m->now);
    } else if (shown) {
        m->now = disp_swap(&m->d, submit, tk) + stall;
        m->now = disp_swap(&m->d, disp_gl(&m->d, m->now + (m->compB ? m->compB : 300000)), tk | 1);
    } else {
        m->now = disp_swap(&m->d, submit, tk | 1) + stall;
    }
    uint64_t swap_ret = m->now;   /* the canonical swap's return (platform.c g_swap_ret) */
    m->now += m->post;
    uint64_t late = 0, late_present = 0;
    int ev = PACE_SOFT_WAIT;
    if (!lock) {   /* (platform.c plat_sub_pace) */
        uint64_t fr = pace_sub_frame(&m->c, m->frame, waited, own), late_vblank = pace_sub_late(&m->c, m->frame, m->now);
        late = pace_sub_late(&m->c, fr, m->now);
        late_present = pace_sub_late_present(&m->c, fr, submit, swap_ret, (uint64_t)(1e9 / m->hz + 0.5));
        pace_sub_note_work(&m->s, pace_sub_work_late(&m->c, fr, submit));
        pace_sub_note_vwait(&m->s, shown, fr != m->frame, late_vblank, late);
        if (!lost && late_vblank > PACE_SUB_LATE_DROP_NS) m->late_vblank_ticks++;
        if (!lost && late > m->max_late) m->max_late = late;
        uint64_t t = pace_soft_step(&m->c, &m->frame, m->now, 100, &ev);
        t = pace_soft_late_now(&m->c, &m->frame, m->now, ev, t);
        if (t) m->now = t;
    }
    if (ev == PACE_SOFT_REPHASE) m->rephases++;
    if (m->c.epoch_ns != e0 || m->c.base != b0) {
        if (lost) m->anchors_lost++;
        else m->anchors_sub++;
    }
    int sev = pace_sub_end(&m->s, shown, late, late_present);
    if (lost) m->lost_ticks++;   /* a tick at 60: lost when it started (pace_sub_end's lost_ticks) */
    (void)sev;
    m->maint++;              /* render_frame_end: maintenance, once a tick whatever was presented */
    m->now += 200000;
    if (lost) m->lost_ns += m->now - t0;
    m->ticks++;
}

/* 2:1 cadence on the display: each tick whose sub-frame was shown latched it one refresh before its canonical frame;
 * returns ticks checked, *bad the ones that were not */
static uint64_t sim120_cadence(const SimDisp *d, uint64_t *bad, uint64_t *repeats) {
    uint64_t n = 0;
    *bad = 0;
    *repeats = 0;
    for (size_t i = 0; i + 1 < d->nl; i++) {
        if (d->lt[i + 1] - d->lt[i] > d->R) (*repeats)++;   /* a refresh without a new frame */
        if (d->tag[i] & 1) continue;                          /* a sub-frame: its canonical frame must follow */
        n++;
        if (d->tag[i + 1] != (d->tag[i] | 1) || d->lt[i + 1] - d->lt[i] != d->R) (*bad)++;
    }
    return n;
}

static void sim120_free(Sim120 *m) {
    free(m->d.lt);
    free(m->d.tag);
}

/* a display at exactly 120 Hz: every tick shows its sub-frame and its canonical frame on consecutive refreshes, the
 * guest clock keeps its first anchor for 10 minutes (no present moves it), one maintenance step per tick */
static void test_sub_sim_matched(void) {
    static const int qs[] = {1, 2, 3};
    static const uint64_t phases[] = {0, 2100000, 4200000, 6300000, 8000000};
    for (unsigned qi = 0; qi < sizeof qs / sizeof *qs; qi++)
        for (unsigned pi = 0; pi < sizeof phases / sizeof *phases; pi++) {
            Sim120 m;
            sim120_init(&m, 120.0, phases[pi], qs[qi]);
            for (int t = 0; t < 36000; t++) sim120_tick(&m, 3000000 + (uint64_t)(t % 5) * 1000000, 1, 0);
            uint64_t bad, rep;
            uint64_t n = sim120_cadence(&m.d, &bad, &rep);
            CHECK(m.c.epoch_ns == m.epoch0 && m.c.base == m.base0, "Q %d phase %llu: the guest clock was re-anchored",
                  qs[qi], (unsigned long long)phases[pi]);
            CHECK(m.max_step == 1, "Q %d phase %llu: a guest vblank step of %llu between presents", qs[qi],
                  (unsigned long long)phases[pi], (unsigned long long)m.max_step);
            CHECK(m.s.subs >= 35990 && m.s.drops == 0 && m.s.losses == 0, "Q %d phase %llu: subs %llu drops %llu losses %llu",
                  qs[qi], (unsigned long long)phases[pi], (unsigned long long)m.s.subs, (unsigned long long)m.s.drops,
                  (unsigned long long)m.s.losses);
            CHECK(n >= 35990 && bad == 0, "Q %d phase %llu: 2:1 cadence %llu of %llu ticks broken", qs[qi],
                  (unsigned long long)phases[pi], (unsigned long long)bad, (unsigned long long)n);
            CHECK(m.maint == 36000, "one maintenance step a tick");
            CHECK(m.d.qmax <= qs[qi], "queue within the driver's %d", qs[qi]);
            /* 2 refreshes per tick: 10 min of ticks are 10 min of refreshes on the display */
            uint64_t span = m.d.lt[m.d.nl - 1] - m.d.lt[0];
            CHECK(u64abs_diff(span, 36000ull * 2 * m.d.R) <= 3 * m.d.R, "Q %d: %llu refreshes for 36000 ticks", qs[qi],
                  (unsigned long long)(span / m.d.R));
            sim120_free(&m);
        }
}

/* a 119.88 Hz panel: two refreshes take 16.683 ms, the exact 60 Hz guest tick 16.667 ms. The presentation falls behind
 * by a refresh every ~500 ticks; the scheduler drops one sub-frame then, so the guest clock is never re-anchored, never
 * steps twice between presents, and the schedule is never lost */
static void test_sub_sim_slow_display(void) {
    static const int qs[] = {1, 2, 3};
    for (unsigned qi = 0; qi < sizeof qs / sizeof *qs; qi++) {
        Sim120 m;
        sim120_init(&m, 119.88, 1000000, qs[qi]);
        for (int t = 0; t < 36000; t++) sim120_tick(&m, 3000000 + (uint64_t)(t % 7) * 700000, 1, 0);
        uint64_t bad, rep;
        sim120_cadence(&m.d, &bad, &rep);
        CHECK(m.c.epoch_ns == m.epoch0 && m.c.base == m.base0 && m.rephases == 0, "Q %d: re-anchored (rephases %llu)",
              qs[qi], (unsigned long long)m.rephases);
        CHECK(m.max_step == 1, "Q %d: a guest vblank step of %llu", qs[qi], (unsigned long long)m.max_step);
        CHECK(m.s.drops >= 36 && m.s.drops <= 90, "Q %d: %llu drops in 36000 ticks (a slip every ~500)", qs[qi],
              (unsigned long long)m.s.drops);
        CHECK(m.s.losses == 0, "Q %d: never lost (%llu)", qs[qi], (unsigned long long)m.s.losses);
        CHECK(m.max_late < PACE_PERIOD_NS / 2, "Q %d: lateness bounded (%.2f ms)", qs[qi], m.max_late / 1e6);
        CHECK(m.d.qmax <= qs[qi], "Q %d: queue within the driver's", qs[qi]);
        CHECK(bad == 0, "Q %d: 2:1 cadence broken %llu times", qs[qi], (unsigned long long)bad);
        CHECK(m.maint == 36000, "one maintenance step a tick");
        sim120_free(&m);
    }
}

/* a 120.1 Hz panel: the presentation runs ahead; a refresh now and then shows the canonical frame once more (the
 * display waits for the guest), nothing is dropped and the guest clock is never moved */
static void test_sub_sim_fast_display(void) {
    Sim120 m;
    sim120_init(&m, 120.1, 500000, 1);
    for (int t = 0; t < 36000; t++) sim120_tick(&m, 4000000, 1, 0);
    uint64_t bad, rep;
    sim120_cadence(&m.d, &bad, &rep);
    CHECK(m.c.epoch_ns == m.epoch0 && m.c.base == m.base0, "re-anchored");
    CHECK(m.s.drops == 0 && m.s.losses == 0 && m.max_step == 1, "drops %llu losses %llu step %llu",
          (unsigned long long)m.s.drops, (unsigned long long)m.s.losses, (unsigned long long)m.max_step);
    CHECK(rep >= 20 && rep <= 80, "a repeated refresh every ~20 s (%llu)", (unsigned long long)rep);
    CHECK(bad == 0, "2:1 cadence broken %llu times", (unsigned long long)bad);
    sim120_free(&m);
}

/* heavy but in step (Q 1, 13 ms of work at this phase): the in-between picture's refresh is the one after the submit, and
 * the canonical swap waits for it, so every tick that shows one comes back about 5 ms past the guest vblank - within a
 * refresh of its submit: the display keeps up with the presents, the work is what is late. Each such tick drops the
 * next in-between picture (and the tick after that, started late, presents a guest vblank late: a gap), none counts
 * toward a loss, and the guest clock keeps its anchor. (It used to be lost within 60 ticks here: the late-present allowance stepped at the vblank, PR #157 r6. A
 * display too slow for two presents a tick still loses: test_sub_sim_slow_display_real) */
static void test_sub_sim_heavy(void) {
    Sim120 m;
    /* the grid starts at 3 ms; a vblank 13.2 ms into every tick: the sub-frame's refresh is the one after the work */
    sim120_init(&m, 120.0, 7866667, 1);
    for (int t = 0; t < 600; t++) sim120_tick(&m, 13000000, 1, 0);
    CHECK(m.s.losses == 0 && m.lost_ticks == 0 && m.s.present_late == 0,
          "heavy but in step: losses %llu (%llu ticks at 60), %llu late from the presents",
          (unsigned long long)m.s.losses, (unsigned long long)m.lost_ticks, (unsigned long long)m.s.present_late);
    CHECK(m.s.late_ticks >= 150 && m.s.drops == m.s.late_ticks && m.s.subs + m.s.drops + m.s.gaps + m.s.snaps == 600,
          "every late tick drops the next in-between picture (late %llu, drops %llu, in-between %llu)",
          (unsigned long long)m.s.late_ticks, (unsigned long long)m.s.drops, (unsigned long long)m.s.subs);
    CHECK(m.anchors_sub == 0 && m.rephases == 0, "the guest clock was re-anchored (%llu, rephases %llu)",
          (unsigned long long)m.anchors_sub, (unsigned long long)m.rephases);
    CHECK(m.maint == 600, "maintenance went on every tick");
    sim120_free(&m);
}

/* PR #157 r6 (Sean's log, NVIDIA / G-Sync: swaps that never wait, the second composite and its flip 4-4.5 ms because
 * the driver blocks inside GL calls): a tick submitted just before the guest vblank came back a few ms past it and
 * counted as late from the presents, while one submitted just past it got a refresh - the step in the late-present
 * allowance lost the schedule. Every tick here submits 1 ms before its vblank and its canonical swap returns 6.1 ms
 * after the submit: never late from the presents, never lost. The trade-off, as for a submit past the vblank (SPEC 8.4
 * r2): each such tick is late and drops the next in-between picture, every other one - about 90 pictures a second */
static void test_sub_sim_near_deadline(void) {
    static const uint64_t phases[] = {0, 2100000, 4200000, 6300000};
    for (unsigned pi = 0; pi < sizeof phases / sizeof *phases; pi++) {
        Sim120 m;
        sim120_init(&m, 120.0, phases[pi], 3);
        m.compB = 6000000;
        for (int t = 0; t < 1200; t++) {
            uint64_t dl = pace_clock_time(&m.c, m.frame + 1);   /* submit (work + the 0.3 ms composite) 1 ms early */
            sim120_tick(&m, dl > m.now + 1300000 ? dl - m.now - 1300000 : 1000000, 1, 0);
        }
        CHECK(m.s.losses == 0 && m.lost_ticks == 0 && m.s.present_late == 0, "phase %llu: a submit 1 ms before the "
              "vblank: losses %llu (%llu ticks at 60), %llu late from the presents", (unsigned long long)phases[pi],
              (unsigned long long)m.s.losses, (unsigned long long)m.lost_ticks, (unsigned long long)m.s.present_late);
        CHECK(m.s.drops == m.s.late_ticks && m.s.drops >= 590 && m.s.drops <= 600 && m.s.subs >= 590,
              "phase %llu: every other in-between picture dropped (late %llu, drops %llu, in-between %llu)",
              (unsigned long long)phases[pi], (unsigned long long)m.s.late_ticks, (unsigned long long)m.s.drops,
              (unsigned long long)m.s.subs);
        CHECK(m.c.epoch_ns == m.epoch0 && m.c.base == m.base0 && m.rephases == 0 && m.max_step == 1,
              "phase %llu: clock re-anchored or stepped %llu", (unsigned long long)phases[pi],
              (unsigned long long)m.max_step);
        sim120_free(&m);
    }
}

/* a display too slow for two presents a tick: the platform reads 120 Hz (a refresh of 8.33 ms allowed) but pictures
 * are shown at 60 or 100 Hz (a compositor at 60, a panel that is not what it says), with light work (4 ms), on a driver
 * whose canonical swap waits for the in-between picture's latch (Q 1), one with a deeper queue whose swaps wait only
 * when 3 frames are waiting (Q 3), one whose swaps return at their own latch, and (at 60 Hz) one whose swaps never
 * wait, its GL calls waiting for the queue instead (nb, Q 2: r6's NVIDIA path; Codex 2026-12-16 F3 - the Q 3 driver's
 * swaps do wait, 16 ms). The presents fall behind by more than a refresh after the submit, so the schedule is lost
 * within a second (swaps that never wait: within the 3 s a hitch's grace lasts at most) and stays mostly lost (retried
 * with the backoff), at swap interval 1, the guest clock never moved.
 * This is the guarantee test_sub_sim_heavy gave before the continuous allowance - for light work: with heavier work, or
 * swaps that never wait, a 100 Hz display keeps the schedule at its own capacity (test_sub_sim_display_capacity) */
static void test_sub_sim_slow_display_real(void) {
    static const double real[] = {60.0, 100.0};
    for (unsigned ri = 0; ri < sizeof real / sizeof *real; ri++)
        for (int drv = 0; drv < 4; drv++) {
            if (drv == 3 && real[ri] != 60.0) continue;
            const char *dn = drv == 0 ? "Q1" : drv == 1 ? "Q3" : drv == 2 ? "own-latch" : "swaps never wait";
            Sim120 m;
            sim120_init(&m, real[ri], 2100000, drv == 1 ? 3 : drv == 3 ? 2 : 1);
            sim120_shown_as(&m, 120.0);
            m.d.own = drv == 2;
            m.d.nb = drv == 3;
            uint64_t lost_at = 0;
            for (int t = 0; t < 3600; t++) {
                sim120_tick(&m, 4000000, 1, 0);
                if (m.s.losses && !lost_at) lost_at = (uint64_t)t + 1;
            }
            /* (swaps that never wait: the queue's wait lands before the submit, so the first ticks look like a hitch -
               work more than 4 ms past the vblank - and their late presents are excused for the grace's 3 s at most;
               the step rule did the same) */
            uint64_t within = drv == 3 ? PACE_SUB_GRACE_MAX + 30 : 60;
            CHECK(lost_at > 0 && lost_at <= within, "%.0f Hz shown as 120, %s: lost after %llu ticks", real[ri], dn,
                  (unsigned long long)lost_at);
            CHECK(m.s.losses >= 10 && m.lost_ticks >= 3000, "%.0f Hz shown as 120, %s: losses %llu, %llu of 3600 ticks "
                  "at 60", real[ri], dn, (unsigned long long)m.s.losses, (unsigned long long)m.lost_ticks);
            CHECK(m.s.present_late >= 3 * m.s.losses, "%.0f Hz, %s: the presents made those ticks late (%llu of %llu)",
                  real[ri], dn, (unsigned long long)m.s.present_late, (unsigned long long)m.s.late_ticks);
            /* the simulator's ticks at 60 are pace_sub_end's (ticks lost when they started: not the one that lost the
               schedule, which showed both pictures, but the retry's, which showed one - Codex 2026-12-16 F5) */
            CHECK(m.lost_ticks == m.s.lost_ticks, "%.0f Hz, %s: %llu ticks at 60 counted, pace_sub_end's %llu", real[ri],
                  dn, (unsigned long long)m.lost_ticks, (unsigned long long)m.s.lost_ticks);
            if (drv == 3)   /* the driver whose swaps never wait (Codex 2026-12-16 F3) */
                CHECK(m.d.wait_max == 0, "%.0f Hz, %s: a swap waited %.2f ms", real[ri], dn, m.d.wait_max / 1e6);
            CHECK(m.anchors_sub == 0 && m.anchors_lost == 0 && m.rephases == 0 && m.lost_interval == 1,
                  "%.0f Hz, %s: anchors %llu / %llu, rephases %llu, lost interval %d", real[ri], dn,
                  (unsigned long long)m.anchors_sub, (unsigned long long)m.anchors_lost,
                  (unsigned long long)m.rephases, m.lost_interval);
            sim120_free(&m);
        }
}

/* KNOWN BEHAVIOUR, not a goal (SPEC 8.4, fork F3; Codex 2026-12-16 F1). A display that can show more than one
 * picture a tick but not two - 100 Hz that the platform reads as 120 - keeps the schedule when its presents come back
 * within a refresh plus 4 ms of the submit: with 10 ms of work on Q 1 (the canonical swap 9.5 ms after the submit), or
 * with any work on swaps that never wait (the queue's wait lands before the submit). Each late tick drops the next
 * in-between picture, so the presents settle at the display's own capacity: about 100 pictures a second, 2400
 * in-between pictures in 3600 ticks, the guest at 60 ticks a second, the queue never past the driver's, the guest clock
 * never moved. The step rule lost both (13 losses, about 3350 of 3600 ticks at 60). If a rule that loses here is
 * chosen, this becomes its red test */
static void test_sub_sim_display_capacity(void) {
    for (int drv = 0; drv < 2; drv++) {
        const char *dn = drv ? "swaps never wait, 4 ms" : "Q1, 10 ms";
        Sim120 m;
        sim120_init(&m, 100.0, 2100000, drv ? 2 : 1);
        sim120_shown_as(&m, 120.0);
        m.d.nb = drv;
        uint64_t t0 = m.now;
        for (int t = 0; t < 3600; t++) sim120_tick(&m, drv ? 4000000 : 10000000, 1, 0);
        double secs = (m.now - t0) / 1e9;
        CHECK(m.s.losses == 0 && m.lost_ticks == 0 && m.s.present_late == 0, "%s: losses %llu, late from the presents "
              "%llu", dn, (unsigned long long)m.s.losses, (unsigned long long)m.s.present_late);
        CHECK(m.s.subs >= 2390 && m.s.subs <= 2410 && m.s.drops >= 1190 && m.s.drops == m.s.late_ticks,
              "%s: in-between %llu, drops %llu, late %llu", dn, (unsigned long long)m.s.subs,
              (unsigned long long)m.s.drops, (unsigned long long)m.s.late_ticks);
        CHECK(3600 / secs > 59.9 && m.d.nl / secs > 99.0 && m.d.nl / secs < 100.5, "%s: %.2f ticks, %.1f pictures a "
              "second", dn, 3600 / secs, m.d.nl / secs);
        CHECK(m.d.qmax <= m.d.Q && m.anchors_sub == 0 && m.rephases == 0 && m.max_step == 1, "%s: queue %d, anchors "
              "%llu, rephases %llu, step %llu", dn, m.d.qmax, (unsigned long long)m.anchors_sub,
              (unsigned long long)m.rephases, (unsigned long long)m.max_step);
        sim120_free(&m);
    }
}

/* PR #164's 2f2-r1 run, the Game Over screen: every present took about 20 ms, one a tick or two (51-52 ticks a second
 * in the schedule and lost alike), on light work. The schedule is lost (presents slower than one a tick: the rule
 * working as designed), and a loss never slows the game: lost all along ticks at least as fast as the schedule */
static void test_sub_sim_present_bound(void) {
    Sim120 m, l;
    sim120_init(&m, 51.0, 2100000, 3);
    sim120_shown_as(&m, 120.0);
    m.d.own = 1;
    sim120_init(&l, 51.0, 2100000, 3);
    sim120_shown_as(&l, 120.0);
    l.d.own = 1;
    l.s.lost = 1;   /* lost for the whole run: the canonical picture alone */
    l.s.wait = 1000000;
    uint64_t t0 = m.now, l0 = l.now;
    for (int t = 0; t < 600; t++) {
        sim120_tick(&m, 5000000, 1, 0);
        sim120_tick(&l, 5000000, 1, 0);
    }
    double hz_sched = 600 / ((m.now - t0) / 1e9), hz_lost = 600 / ((l.now - l0) / 1e9);
    CHECK(m.s.losses >= 1, "presents slower than one a tick kept the schedule (late from the presents %llu, excused "
          "%llu)", (unsigned long long)m.s.present_late, (unsigned long long)m.s.excused);
    CHECK(hz_lost >= hz_sched && hz_lost >= 50.0 && hz_lost <= 52.0, "lost: %.1f ticks a second, the schedule %.1f",
          hz_lost, hz_sched);
    sim120_free(&m);
    sim120_free(&l);
}

/* the game waits 2 guest vblanks a tick (a 30 Hz scene paced by the game itself), then draws 5 ms: every present is 2
 * vblanks after the last one, so every tick shows its canonical picture alone (a gap, not judged): nothing late, no
 * loss. Interpolating across such a tick would be a new feature, not a pacing fix (PR #164's 2f2-r1 Game Over was not
 * this: the game's vblank wait did not run there) */
static void test_sub_sim_game_waits_two(void) {
    for (int own = 0; own <= 1; own++) {
        Sim120 m;
        sim120_init(&m, 120.0, 2100000, own ? 3 : 1);
        m.d.own = own;
        m.vbl_wait = 5000000;
        m.vbl_skip = 2;
        for (int t = 0; t < 1200; t++) sim120_tick(&m, 2000000, 1, 0);
        CHECK(m.s.gaps >= 1199 && m.s.subs <= 1, "%s: gaps %llu, in-between %llu", own ? "own-latch" : "Q1",
              (unsigned long long)m.s.gaps, (unsigned long long)m.s.subs);
        CHECK(m.s.late_ticks == 0 && m.s.present_late == 0 && m.s.losses == 0 && m.s.drops == 0,
              "%s: late %llu (presents %llu), losses %llu, drops %llu", own ? "own-latch" : "Q1",
              (unsigned long long)m.s.late_ticks, (unsigned long long)m.s.present_late,
              (unsigned long long)m.s.losses, (unsigned long long)m.s.drops);
        CHECK(m.c.epoch_ns == m.epoch0 && m.c.base == m.base0, "%s: the guest clock was re-anchored",
              own ? "own-latch" : "Q1");
        sim120_free(&m);
    }
}

/* KNOWN BEHAVIOUR, not a goal (SPEC 8.4, fork F1). PR #164's 2f2-r1 run: a fixed 120 Hz cadence, swaps that return at
 * their own latch, light work (4-7.5 ms) whose submit straddles the in-between picture's display slot phi after the
 * guest vblank. A tick submitted past phi slips a refresh: its canonical swap returns phi past the deadline, and phi
 * over PACE_SUB_LATE_DROP_NS counts as late from the presents - the submit plus a refresh is still before the
 * deadline, so the continuous allowance judges these ticks as the step rule did. The schedule is lost again and again
 * when phi lies inside the work range and over 4 ms, never when it lies outside it. A rule that keeps the schedule
 * here needs its own design (tolerating a steady one-refresh delay hid a 60 Hz display: 40 ticks a second); if one
 * is chosen, this becomes its red test */
static void test_sub_sim_fixed_cadence_slips(void) {
    static const uint64_t phis[] = {3500000, 5000000, 6500000, 8000000};
    for (unsigned pi = 0; pi < sizeof phis / sizeof *phis; pi++) {
        Sim120 m;
        sim120_init(&m, 120.0, 3000000 + phis[pi], 3);   /* the grid starts at 3 ms: slot phi - 0.3 ms after it */
        m.d.own = 1;
        uint32_t rng = 11;
        for (int t = 0; t < 3600; t++) {
            rng = rng * 1664525u + 1013904223u;
            sim120_tick(&m, 4000000 + (uint64_t)(rng >> 8) % 3500001, 1, 0);
        }
        int inside = phis[pi] > PACE_SUB_LATE_DROP_NS && phis[pi] < 7500000;
        if (inside)
            CHECK(m.s.losses >= 10 && m.s.present_late >= 60, "phi %.1f ms (inside the work): losses %llu, late from "
                  "the presents %llu", phis[pi] / 1e6, (unsigned long long)m.s.losses,
                  (unsigned long long)m.s.present_late);
        else
            CHECK(m.s.losses == 0 && m.s.late_ticks == 0 && m.s.subs == 3600, "phi %.1f ms (outside it): losses "
                  "%llu, late %llu, in-between %llu", phis[pi] / 1e6, (unsigned long long)m.s.losses,
                  (unsigned long long)m.s.late_ticks, (unsigned long long)m.s.subs);
        CHECK(m.c.epoch_ns == m.epoch0 && m.anchors_sub == 0, "phi %.1f ms: clock", phis[pi] / 1e6);
        sim120_free(&m);
    }
}

/* the replay snapped or failed every few ticks: those ticks show the canonical frame alone, nothing else changes */
static void test_sub_sim_snaps(void) {
    Sim120 m;
    sim120_init(&m, 120.0, 3000000, 1);
    for (int t = 0; t < 6000; t++) sim120_tick(&m, 4000000, t % 7 != 3, 0);
    CHECK(m.s.snaps >= 850 && m.s.snaps <= 860 && m.s.drops == 0 && m.s.losses == 0, "snaps %llu drops %llu",
          (unsigned long long)m.s.snaps, (unsigned long long)m.s.drops);
    CHECK(m.c.epoch_ns == m.epoch0 && m.max_step == 1, "clock");
    sim120_free(&m);
}

/* one 250 ms stall in a swap (a compositor hiccup): the guest re-phases once (more than 100 ms late: the software
 * pacer's catch-up rule, not a present's timestamp), the next tick drops its sub-frame, then the schedule goes on;
 * maintenance never stops */
static void test_sub_sim_stall(void) {
    Sim120 m;
    sim120_init(&m, 120.0, 0, 1);
    for (int t = 0; t < 3000; t++) sim120_tick(&m, 4000000, 1, t == 1500 ? 250000000 : 0);
    CHECK(m.rephases == 1, "one re-phase (%llu)", (unsigned long long)m.rephases);
    CHECK(m.s.drops == 1 && m.s.losses == 0, "drops %llu losses %llu", (unsigned long long)m.s.drops,
          (unsigned long long)m.s.losses);
    CHECK(m.s.subs >= 2990, "sub-frames again after it (%llu)", (unsigned long long)m.s.subs);
    CHECK(m.maint == 3000, "maintenance");
    sim120_free(&m);
}

/* PR #157, Sean's 48 fps (RTX 3090, a 48-120 Hz VRR panel set to 120 Hz): a lost schedule ran vsync auto's interval 2
 * and the 60 Hz vsync lock. On a VRR panel the second refresh an interval-2 swap waits for is the panel's own at its
 * minimum rate, so every swap took 20.83 ms; the lock only drops swaps that are too fast, and the guest clock followed
 * the swap: 48 ticks a second (the game at 80 % speed). A lost schedule must tick at 60 a second on any panel, at swap
 * interval 1 on the software grid, without re-anchoring the guest clock */
static void test_sub_sim_vrr_lost(void) {
    static const uint64_t floors[] = {0, 20833333};   /* a fixed 120 Hz panel; a 48-120 Hz VRR one */
    for (unsigned fi = 0; fi < sizeof floors / sizeof *floors; fi++) {
        Sim120 m;
        sim120_init(&m, 120.0, 1000000, 1);
        m.d.floor = floors[fi];
        m.s.lost = 1;           /* lost for the whole run */
        m.s.wait = 1000000;
        uint64_t t0 = m.now, c0 = pace_clock_count(&m.c, m.now);
        for (int t = 0; t < 600; t++) sim120_tick(&m, 4000000, 1, 0);
        uint64_t span = m.now - t0, vb = pace_clock_count(&m.c, m.now) - c0;
        CHECK(m.lost_ticks == 600 && m.lost_interval == 1, "floor %llu: lost ticks ran swap interval %d (want 1)",
              (unsigned long long)floors[fi], m.lost_interval);
        CHECK(span <= 10ull * PACE_NS_PER_S + 2 * PACE_PERIOD_NS, "floor %llu: 600 lost ticks took %.3f s (%.2f a second)",
              (unsigned long long)floors[fi], span / 1e9, 600 / (span / 1e9));
        CHECK(vb >= 599 && vb <= 601, "floor %llu: %llu guest vblanks for 600 ticks", (unsigned long long)floors[fi],
              (unsigned long long)vb);
        CHECK(m.anchors_lost == 0, "floor %llu: the lost ticks re-anchored the guest clock %llu times (the vsync lock)",
              (unsigned long long)floors[fi], (unsigned long long)m.anchors_lost);
        sim120_free(&m);
    }
}

/* PR #157, Sean's log: the schedule was lost right after each area change, on swaps that never waited (wait p99 1.27
 * ms), then retried into the same load with a doubling backoff. A load burst (10 ticks of 20 ms of work every 20 s) on a
 * matched 120 Hz panel whose driver queues both presents drops in-between pictures but never loses the schedule */
static void test_sub_sim_load_bursts(void) {
    Sim120 m;
    sim120_init(&m, 120.0, 2100000, 2);
    for (int t = 0; t < 7200; t++) sim120_tick(&m, t % 1200 >= 600 && t % 1200 < 610 ? 20000000 : 4000000, 1, 0);
    CHECK(m.s.losses == 0 && m.lost_ticks == 0, "load bursts lost the schedule %llu times (%llu ticks at 60 Hz)",
          (unsigned long long)m.s.losses, (unsigned long long)m.lost_ticks);
    CHECK(m.s.drops >= 6 && m.s.subs >= 7100, "drops %llu, in-between pictures %llu", (unsigned long long)m.s.drops,
          (unsigned long long)m.s.subs);
    CHECK(m.anchors_sub == 0 && m.rephases == 0, "the guest clock was re-anchored");
    sim120_free(&m);
}

/* Codex 2026-12-15 F2: plat_end_frame runs the Esc menu, plat_qol_frame (background pause, the controller light) and a
 * render-scale change after the canonical swap and before the pacer. A few ticks of that work (20 ms after swaps that came
 * back in time) are late, and drop the next in-between picture, but their presents made nothing late: no loss */
static void test_sub_sim_post_swap(void) {
    static const int qs[] = {1, 2};
    for (unsigned qi = 0; qi < sizeof qs / sizeof *qs; qi++) {
        Sim120 m;
        sim120_init(&m, 120.0, 2100000, qs[qi]);
        for (int t = 0; t < 7200; t++) {
            m.post = t % 600 >= 300 && t % 600 < 310 ? 20000000 : 0;
            sim120_tick(&m, 4000000, 1, 0);
        }
        CHECK(m.s.losses == 0 && m.lost_ticks == 0, "Q %d: work after the swap lost the schedule %llu times", qs[qi],
              (unsigned long long)m.s.losses);
        CHECK(m.s.drops >= 12 && m.s.present_late == 0, "Q %d: drops %llu, late from the presents %llu", qs[qi],
              (unsigned long long)m.s.drops, (unsigned long long)m.s.present_late);
        sim120_free(&m);
    }
}

/* PR #157 r2, Sean's log: at the title and the file select the game waits for the guest vblank inside its frame and
 * submits just past it. On a matched 120 Hz panel the two presents then take up to a refresh after the submit (the
 * canonical swap waits for the in-between picture's refresh): that is the display keeping up, not falling behind. At
 * any display phase and driver queue depth the schedule must not be lost; the guest clock is never moved */
static void test_sub_sim_vblank_wait(void) {
    static const int qs[] = {1, 2};
    static const uint64_t phases[] = {0, 1400000, 2800000, 4200000, 5600000, 7000000};
    for (unsigned qi = 0; qi < sizeof qs / sizeof *qs; qi++)
        for (unsigned pi = 0; pi < sizeof phases / sizeof *phases; pi++) {
            Sim120 m;
            sim120_init(&m, 120.0, phases[pi], qs[qi]);
            m.vbl_wait = 1000000;
            for (int t = 0; t < 3600; t++) sim120_tick(&m, 3000000 + (uint64_t)(t % 3) * 1500000, 1, 0);
            CHECK(m.s.losses == 0 && m.lost_ticks == 0, "Q %d phase %llu: the game's vblank wait lost the schedule %llu "
                  "times (%llu ticks at 60, %llu late from the presents)", qs[qi], (unsigned long long)phases[pi],
                  (unsigned long long)m.s.losses, (unsigned long long)m.lost_ticks, (unsigned long long)m.s.present_late);
            CHECK(m.c.epoch_ns == m.epoch0 && m.c.base == m.base0 && m.max_step == 1,
                  "Q %d phase %llu: clock re-anchored or stepped %llu", qs[qi], (unsigned long long)phases[pi],
                  (unsigned long long)m.max_step);
            CHECK(m.d.qmax <= qs[qi], "Q %d: queue within the driver's", qs[qi]);
            sim120_free(&m);
        }
}

/* PR #157 r3, Sean's log (RTX 3090, 120 Hz, G-Sync): 4033 of 13866 ticks dropped their in-between picture, every one
 * after a late tick, 0 of them late from the presents, exactly 300 per 600 ticks in whole scenes (the title, the file
 * select, areas 1:17, 1:26, 1:31, 1:24, 1:23; none in 1:32 or 1:15): 90 pictures a second. In those scenes the game
 * waits for the guest vblank at the start of its frame and works about 5 ms after it (late p50 3.9-5.8 ms; swap waits
 * 0.03 ms: the driver queues both presents), so every tick ends past the pacer's vblank; only the ones that showed an
 * in-between picture are judged, so every other one dropped. That is the game's own wait, not a lag: the presents keep
 * a steady 2:1 cadence. The deadline follows the vblank the game waited for (pace_sub_frame): no drop at any display
 * phase or queue depth, each in-between picture latched a refresh before its canonical one. Controls: a lag of the
 * game's work (22 ms without the wait, or 25 ms of draws after it) still drops the next in-between picture */
static void test_sub_sim_vblank_wait_drops(void) {
    static const int qs[] = {1, 2, 3};
    static const uint64_t phases[] = {0, 2100000, 4200000, 6300000};
    for (unsigned qi = 0; qi < sizeof qs / sizeof *qs; qi++)
        for (unsigned pi = 0; pi < sizeof phases / sizeof *phases; pi++) {
            Sim120 m;
            sim120_init(&m, 120.0, phases[pi], qs[qi]);
            for (int t = 0; t < 3600; t++) {
                m.vbl_wait = 4500000 + (uint64_t)(t % 5) * 500000;   /* 4.5-6.5 ms after the wait */
                sim120_tick(&m, 1500000, 1, 0);
            }
            uint64_t bad, rep;
            uint64_t n = sim120_cadence(&m.d, &bad, &rep);
            CHECK(m.late_vblank_ticks >= 3000, "Q %d phase %llu: the model: ticks back past the pacer's vblank (%llu)",
                  qs[qi], (unsigned long long)phases[pi], (unsigned long long)m.late_vblank_ticks);
            CHECK(m.s.drops == 0 && m.s.subs >= 3599, "Q %d phase %llu: the game's vblank wait dropped %llu of %llu "
                  "in-between pictures (%llu shown)", qs[qi], (unsigned long long)phases[pi],
                  (unsigned long long)m.s.drops, (unsigned long long)m.s.ticks, (unsigned long long)m.s.subs);
            CHECK(m.s.vwait_ticks >= 3599 && m.s.vwait_kept >= 3599,
                  "Q %d phase %llu: counted %llu waits, %llu kept of %llu", qs[qi], (unsigned long long)phases[pi],
                  (unsigned long long)m.s.vwait_ticks, (unsigned long long)m.s.vwait_kept,
                  (unsigned long long)m.late_vblank_ticks);
            CHECK(n >= 3599 && bad == 0, "Q %d phase %llu: 2:1 cadence on the display: %llu of %llu not", qs[qi],
                  (unsigned long long)phases[pi], (unsigned long long)bad, (unsigned long long)n);
            CHECK(m.s.losses == 0 && m.c.epoch_ns == m.epoch0 && m.max_step == 1 && m.d.qmax <= qs[qi],
                  "Q %d phase %llu: losses %llu, clock, queue", qs[qi], (unsigned long long)phases[pi],
                  (unsigned long long)m.s.losses);
            sim120_free(&m);
        }
    /* controls: genuine lags in the same scene still give a slot back, so the presentation catches up. A lag of the
       work (22 ms, no vblank wait in that tick) is judged late and drops the next in-between picture; a lag of the draws
       after the wait (25 ms) presents a vblank later than the one after the last present, so that tick shows its
       canonical picture alone (a gap) */
    for (unsigned qi = 0; qi < sizeof qs / sizeof *qs; qi++) {
        Sim120 m;
        sim120_init(&m, 120.0, 2100000, qs[qi]);
        uint64_t lag_work_n = 0, lag_draw_n = 0;
        for (int t = 0; t < 3600; t++) {
            int k = t % 300, lag_work = t && k == 100, lag_draw = k == 200;
            m.vbl_wait = lag_work ? 0 : lag_draw ? 25000000 : 5000000;
            sim120_tick(&m, lag_work ? 22000000 : 1500000, 1, 0);
            lag_work_n += (uint64_t)lag_work;
            lag_draw_n += (uint64_t)lag_draw;
        }
        CHECK(m.s.drops == lag_work_n && m.s.late_ticks == lag_work_n, "Q %d: %llu lags of the work: %llu drops, %llu "
              "late", qs[qi], (unsigned long long)lag_work_n, (unsigned long long)m.s.drops,
              (unsigned long long)m.s.late_ticks);
        CHECK(m.s.gaps == lag_draw_n, "Q %d: %llu lags of the draws after the wait: %llu gaps", qs[qi],
              (unsigned long long)lag_draw_n, (unsigned long long)m.s.gaps);
        CHECK(m.s.losses == 0 && m.s.subs == 3600 - m.s.drops - m.s.gaps, "Q %d: losses %llu, in-between %llu", qs[qi],
              (unsigned long long)m.s.losses, (unsigned long long)m.s.subs);
        sim120_free(&m);
    }
    /* control (GPT review 2026-12-15 F1): a lag of the work around a wait that barely blocked. The game works until 0.07 ms
       before the pacer's vblank, its wait for that vblank ends at once, then it draws 14 ms: its own work (about 25 ms)
       overran the tick, and the vblank it "waited" for explains none of that. The tick shows its in-between picture
       (its presents come at the next guest count), so the rule must judge it late from the pacer's vblank and drop the
       next in-between picture, as for the same work without the wait */
    uint64_t stalls_all = 0;
    for (unsigned qi = 0; qi < sizeof qs / sizeof *qs; qi++)
        for (unsigned pi = 0; pi < sizeof phases / sizeof *phases; pi++) {
            Sim120 m;
            sim120_init(&m, 120.0, phases[pi], qs[qi]);
            uint64_t stalls = 0, judged = 0, drops_after = 0;
            int pending = 0;
            for (int t = 0; t < 3600; t++) {
                if (t && t % 300 == 100) pending = 1;
                uint64_t pre = 1500000, rem = 0, d0 = m.s.drops;
                m.vbl_wait = 5000000;
                if (pending && !m.s.drop_next && pace_sub_want_next(&m.s)) {
                    uint64_t dl = pace_clock_time(&m.c, m.frame + 1);
                    rem = dl > m.now ? dl - m.now : 0;
                }
                int stall = rem >= 6500000;   /* room for 6.4 ms of work before the wait: the tick's own ~21+ ms */
                if (stall) {
                    pre = rem - 70000;
                    m.vbl_wait = 14000000;
                    pending = 0;
                }
                uint64_t subs0 = m.s.subs;
                sim120_tick(&m, pre, 1, 0);
                if (stall) {
                    stalls++;
                    if (m.s.subs > subs0) judged++;
                    sim120_tick(&m, 1500000, 1, 0);   /* the next tick: its in-between picture given back */
                    t++;
                    drops_after += m.s.drops > d0;
                }
            }
            stalls_all += stalls;   /* (where the display holds the tick's start back, no room for the stall's work) */
            CHECK(judged == stalls, "Q %d phase %llu: the model: %llu stalls, %llu showed an in-between "
                  "picture", qs[qi], (unsigned long long)phases[pi], (unsigned long long)stalls,
                  (unsigned long long)judged);
            CHECK(drops_after == judged && m.s.drops == judged, "Q %d phase %llu: %llu lags around a wait that barely "
                  "blocked: %llu dropped the next in-between picture (%llu drops)", qs[qi],
                  (unsigned long long)phases[pi], (unsigned long long)judged, (unsigned long long)drops_after,
                  (unsigned long long)m.s.drops);
            CHECK(m.s.losses == 0 && m.c.epoch_ns == m.epoch0, "Q %d phase %llu: losses %llu, clock", qs[qi],
                  (unsigned long long)phases[pi], (unsigned long long)m.s.losses);
            sim120_free(&m);
        }
    CHECK(stalls_all >= 80, "the model: %llu stalls around a wait that barely blocked", (unsigned long long)stalls_all);
}

/* PR #157 r2, Sean's log: an area change (a hitch of 30 ms of work), then 20 ticks whose swaps wait 18 ms for the GPU
 * (the new area's texture uploads), every 20 s: the schedule must ride it out (drops, no loss). The same swap waits
 * without a hitch or scene change before them are a display too slow, and still lose it (the control below) */
static void test_sub_sim_load_gpu(void) {
    static const int qs[] = {1, 2};
    for (unsigned qi = 0; qi < sizeof qs / sizeof *qs; qi++) {
        Sim120 m;
        sim120_init(&m, 120.0, 2100000, qs[qi]);
        for (int t = 0; t < 7200; t++) {
            int k = t % 1200 - 600;
            sim120_tick(&m, k == 0 ? 30000000 : 4000000, 1, k > 0 && k <= 20 ? 18000000 : 0);
        }
        CHECK(m.s.losses == 0 && m.lost_ticks == 0, "Q %d: area loads lost the schedule %llu times (%llu ticks at 60)",
              qs[qi], (unsigned long long)m.s.losses, (unsigned long long)m.lost_ticks);
        CHECK(m.s.present_late >= 6 && m.s.excused == m.s.present_late, "Q %d: late from the presents %llu, excused %llu",
              qs[qi], (unsigned long long)m.s.present_late, (unsigned long long)m.s.excused);
        CHECK(m.anchors_sub == 0, "Q %d: the guest clock was re-anchored", qs[qi]);
        sim120_free(&m);
    }
    /* control: the same swap waits, no hitch before them, lose it */
    Sim120 m;
    sim120_init(&m, 120.0, 2100000, 1);
    for (int t = 0; t < 1200; t++) sim120_tick(&m, 4000000, 1, t >= 600 && t < 620 ? 18000000 : 0);
    CHECK(m.s.losses >= 1, "a display too slow without a hitch before it kept the schedule");
    sim120_free(&m);
}

/* the same in the display model: a 120 Hz panel whose swaps wait 18 ms on every tick with an in-between picture (too
 * slow for two presents a tick) and a 30 ms hitch every 30 ticks still loses the schedule, most of the time at 60 */
static void test_sub_sim_hitch_slow(void) {
    Sim120 m;
    sim120_init(&m, 120.0, 2100000, 1);
    for (int t = 0; t < 3600; t++) {
        int sub = pace_sub_want_next(&m.s);
        sim120_tick(&m, t % 30 == 0 ? 30000000 : 4000000, 1, sub ? 18000000 : 0);
    }
    CHECK(m.s.losses >= 3 && m.lost_ticks >= 1800, "periodic hitches kept a too-slow display in the schedule (losses "
          "%llu, %llu ticks at 60, excused %llu)", (unsigned long long)m.s.losses, (unsigned long long)m.lost_ticks,
          (unsigned long long)m.s.excused);
    sim120_free(&m);
}

/* PR #157 r4 in the display model: a matched 120 Hz panel, 4-5 ms of work, and 3 ticks whose presents come back about a
 * refresh past the guest vblank (the in-between swap held 20 ms: about a 25 ms tick, as in Sean's log; 1 to 1.5
 * refreshes late at the phases below), 15 ticks apart, then 10 s of clean ticks. Each slip drops the next in-between
 * picture and the presentation is back in step at once; the schedule is not lost at any display phase or queue depth */
static void test_sub_sim_slips(void) {
    static const int qs[] = {1, 2};
    static const uint64_t phases[] = {0, 2100000, 4200000, 6300000};
    for (unsigned qi = 0; qi < sizeof qs / sizeof *qs; qi++)
        for (unsigned pi = 0; pi < sizeof phases / sizeof *phases; pi++) {
            Sim120 m;
            sim120_init(&m, 120.0, phases[pi], qs[qi]);
            uint64_t max_late = 0;
            for (int t = 0; t < 1300; t++) {
                int slip = t == 600 || t == 615 || t == 630;
                sim120_tick(&m, 4000000 + (uint64_t)(t % 3) * 500000, 1, slip ? 20000000 : 0);
                if (slip && m.max_late > max_late) max_late = m.max_late;
            }
            CHECK(m.s.present_late == 3 && max_late > PACE_SUB_LATE_DROP_NS && max_late < 12500000,
                  "Q %d phase %llu: the model: %llu ticks late from the presents, %.2f ms late", qs[qi],
                  (unsigned long long)phases[pi], (unsigned long long)m.s.present_late, max_late / 1e6);
            CHECK(m.s.losses == 0 && m.lost_ticks == 0 && m.s.drops == 3, "Q %d phase %llu: 3 one-refresh slips: "
                  "losses %llu (%llu ticks at 60), drops %llu", qs[qi], (unsigned long long)phases[pi],
                  (unsigned long long)m.s.losses, (unsigned long long)m.lost_ticks, (unsigned long long)m.s.drops);
            CHECK(m.c.epoch_ns == m.epoch0 && m.max_step == 1, "Q %d phase %llu: clock", qs[qi],
                  (unsigned long long)phases[pi]);
            sim120_free(&m);
        }
}

int main(void) {
    test_grid();
    test_clock();
    test_soft();
    test_speed();
    test_late_now();
    test_restart();
    test_vsync_multiple();
    test_vsync_auto();
    test_vsync_auto_late_now();
    test_lock_machine();
    test_clock_lock();
    test_sleep_split();
    test_late();
    test_late_locked_sim();
    test_f1_nonwaiting_lock();
    test_f2_adaptive_double_drop();
    test_f4_late_masks_nonwaiting();
    test_f6_headroom_adapts();
    test_f7_work_clamp();
    test_sub_eligible();
    test_sub_state();
    test_sub_late();
    test_sub_late_present();
    test_sub_vwait();
    test_sub_telemetry();
    test_sub_grace();
    test_sub_grace_bounded();
    test_sub_transient_slips();
    test_rate();
    test_sub_window_ok();
    test_vsync_ask();
    test_sub_status();
    test_swap_series();
    test_hist();
    test_sub_sim_matched();
    test_sub_sim_slow_display();
    test_sub_sim_fast_display();
    test_sub_sim_heavy();
    test_sub_sim_near_deadline();
    test_sub_sim_slow_display_real();
    test_sub_sim_display_capacity();
    test_sub_sim_present_bound();
    test_sub_sim_game_waits_two();
    test_sub_sim_fixed_cadence_slips();
    test_sub_sim_snaps();
    test_sub_sim_stall();
    test_sub_sim_vrr_lost();
    test_sub_sim_load_bursts();
    test_sub_sim_post_swap();
    test_sub_sim_vblank_wait();
    test_sub_sim_vblank_wait_drops();
    test_sub_sim_load_gpu();
    test_sub_sim_hitch_slow();
    test_sub_sim_slips();
    if (g_fail) {
        fprintf(stderr, "pacing_test: %d of %d checks failed\n", g_fail, g_checks);
        return 1;
    }
    printf("pacing_test: %d checks passed (%d-bit)\n", g_checks, (int)(sizeof(void *) * 8));
    return 0;
}
