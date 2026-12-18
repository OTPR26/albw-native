/* Save states of the native port (design: native/SAVESTATES.md).
 *
 * A state is the whole game at the end of a frame, written to <state dir>/slot<N>.state and loadable
 * by any later run of the same binary:
 *  - game memory: the heap and device-memory regions, VRAM, the game's data / bss and the static
 *    data of every native module that holds game state (<binary>.ssmap from the link map, plus
 *    ranges modules register: the sound voices);
 *  - the fixed arena (runtime/pmem.c): kernel objects, scheduler records, command lists and
 *    buffers, display buffers, model vertex layouts and blob ops, decoder tables;
 *  - by value: the kernel tables and every game thread's registers, stack and thread-locals
 *    (sdk/os.c), the nngx state (sdk/gfx.c), the file tables (sdk/fs.c), the renderer's op pool,
 *    model-blob registry, lighting LUT / material registries and light side table;
 *  - the main thread's registers and stack, taken here at the frame end.
 * Everything a state points into is at a fixed address in every run (non-PIE binary, VRAM at its
 * 3DS address, pmem areas), so loading is: check everything, write it all back, let every thread
 * jump back into its saved frame. The renderer re-reads textures; host state (window, GL objects,
 * audio device, input) is never part of a state.
 *
 * Requests (F6 / F7 / F8, Esc menu File, ALBW_SS_AT) run at the next frame end on the main thread
 * (albw_ss_frame_point, from plat_end_frame). A state from another build is converted on load
 * (ss_convert.c: symbols, ranges and code recorded in a trailer at save time). */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

#include "../assets/romfs.h"
#include "../assets/sarc.h"
#include "../assets/yaz0.h"
#include "runtime.h"
#include "savestate.h"
#include "ss_convert.h"
#include "state_dir.h"   /* ss_state_dir_for, mkdirs */

/* the parts (sdk/os.c, sdk/gfx.c, sdk/fs.c, sdk/memory.c, sdk/light.c, render/) */
int albw_os_ss_park_all(int timeout_ms, char *why, size_t whylen);
void albw_os_ss_release_all(void);
void albw_os_ss_write(SsBuf *b);
int albw_os_ss_check(SsBuf *b, char *why, size_t whylen);
void albw_os_ss_load(SsBuf *b);
int albw_os_ss_persistent(void);
void albw_os_ss_main_tls(void *buf, size_t n, int restore);
size_t albw_os_ss_main_tls_size(void);
void albw_gfx_ss_write(SsBuf *b);
void albw_os_ss_thr_layout(uint32_t *size, uint32_t *len_off, uint32_t *sp_off);
int albw_gfx_ss_check(SsBuf *b, char *why, size_t whylen);
void albw_gfx_ss_load(SsBuf *b);
void albw_gfx_vram(uint8_t **base, size_t *size);
void albw_fs_ss_write(SsBuf *b);
int albw_fs_ss_check(SsBuf *b, char *why, size_t whylen);
void albw_fs_ss_load(SsBuf *b);
int albw_mem_ss_region(int i, uint8_t **base, uint32_t *committed);
int albw_mem_ss_resize(int i, uint32_t committed);
size_t light_ss_export(void **out);
int light_ss_check(const void *in, size_t n);
int light_ss_import(const void *in, size_t n);
size_t render_pool_export(void **out);
int render_pool_check(const void *in, size_t n);
int render_pool_import(const void *in, size_t n);
size_t fraglight_export(void **out);
int fraglight_check(const void *in, size_t n);
int fraglight_import(const void *in, size_t n);
size_t h3d_ss_state(void *buf, size_t n, int restore);
void render_ss_loaded(void);
extern void plat_ss_loaded(void) __attribute__((weak));
/* a save is on disk under its final name (path): the file is hdr (the 56-byte FileHdr) then payload
 * (hdr->packed bytes). The platform layer writes the slot's picture from it (qol_plat.c); absent
 * without that layer. No slot argument: do_save receives slot in a register, and keeping it live past
 * the calls before this one would spill it and grow do_save's frame (the callback matches path). */
extern void albw_ss_committed(const char *path, const void *hdr, const void *payload) __attribute__((weak));
const char *albw_rom_path(void);
extern char data_00709DF8[] __attribute__((weak));   /* scene manager: +0x18 s8 course, +0x1C s32 scene */

/* ------------------------------------------------------------------ ranges */
typedef struct { const char *name; uint8_t *p; size_t n; } Range;
static Range g_ranges[SS_MAX_RANGES];
static int g_nranges, g_ranges_overflow, g_ranges_ok = -1;
static char g_ranges_err[200];
static pthread_mutex_t g_reg_m = PTHREAD_MUTEX_INITIALIZER;

static __attribute__((noinline)) int ss_add_range_checked(const char *name, void *p, size_t n) {
    int rc = 0;
    pthread_mutex_lock(&g_reg_m);
    if (!g_ranges_overflow && g_nranges < SS_MAX_RANGES) {
        g_ranges[g_nranges++] = (Range){name, p, n};
    } else {
        g_ranges_overflow++;
        rc = -1;
        fprintf(stderr, "savestate: ERROR: range table overflow (limit %d, dropped '%s' %p+%zu)\n",
                SS_MAX_RANGES, name ? name : "?", p, n);
    }
    pthread_mutex_unlock(&g_reg_m);
    return rc;
}

void albw_ss_add_range(const char *name, void *p, size_t n) {
    (void)ss_add_range_checked(name, p, n);
}

extern char albw_data[];
static char g_exe[4096];
static char *g_ssmap_text;   /* <binary>.ssmap as read at startup (ss_preload) */
static size_t g_ssmap_len;
static int load_ssmap(void) {
    char path[4200];
    snprintf(g_exe, sizeof g_exe, "%s", albw_exe_path());
    if (!g_exe[0]) { snprintf(g_ranges_err, sizeof g_ranges_err, "cannot find the binary"); return -1; }
    snprintf(path, sizeof path, "%s.ssmap", g_exe);
#ifdef ALBW_ANDROID
    /* Android: the map is an asset of the APK (packaging/android/build_apk.sh); a relative path reads
     * the APK's assets through SDL */
    if (!g_ssmap_text) {
        void *SDL_LoadFile(const char *file, size_t *datasize);
        g_ssmap_text = SDL_LoadFile("libmain.so.ssmap", &g_ssmap_len);
    }
#endif
    /* the copy read at startup (ss_preload): the file may be gone by now (relinked meanwhile) */
    FILE *f = g_ssmap_text ? fmemopen(g_ssmap_text, g_ssmap_len, "r") : fopen(path, "r");
    if (!f) { snprintf(g_ranges_err, sizeof g_ranges_err, "no %s (relink with tools/link.sh)", path); return -1; }
    char line[600], name[512];
    unsigned long a, s;
    int ok = 0, nr = 0;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "albw_data %lx", &a) == 1) { ok = a == (unsigned long)(uintptr_t)albw_data; continue; }
        if (sscanf(line, "%lx %lx %511s", &a, &s, name) == 3 && s) {
            if (ss_add_range_checked("static", (void *)(uintptr_t)a, s) != 0) {
                fclose(f);
                snprintf(g_ranges_err, sizeof g_ranges_err, "%s exceeds %d save-state ranges", path, SS_MAX_RANGES);
                return -1;
            }
            nr++;
        }
    }
    fclose(f);
    if (g_ranges_overflow) {
        snprintf(g_ranges_err, sizeof g_ranges_err, "range table overflow (%d dropped, limit %d)",
                 g_ranges_overflow, SS_MAX_RANGES);
        return -1;
    }
    if (!ok) { snprintf(g_ranges_err, sizeof g_ranges_err, "%s is from another build (relink)", path); return -1; }
    if (!nr) { snprintf(g_ranges_err, sizeof g_ranges_err, "%s lists no ranges", path); return -1; }
    return 0;
}

/* the binary's identity: FNV-1a 64 of its file (a state only fits the build that wrote it) */
static uint64_t g_build;
static uint64_t build_hash(void) {
    if (g_build) return g_build;
    FILE *f = fopen(g_exe, "rb");
    uint64_t h = 1469598103934665603ull;
    if (f) {
        static uint8_t buf[1 << 16];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0)
            for (size_t i = 0; i < n; i++) { h ^= buf[i]; h *= 1099511628211ull; }
        fclose(f);
    }
    return g_build = h | 1;
}
/* Read <binary>.ssmap and hash the binary at startup. Both used to be read at the first save /
 * load: a relink while the game ran replaced build/albw, the running binary's path became
 * "build/albw (deleted)" and save states stopped with "no ... (deleted).ssmap" (user report).
 * Only the file is read here; load_ssmap still parses it at the first save / load (same range
 * order as before), and albw_ss_frame_point is unchanged: states are saved from inside it. */
__attribute__((constructor)) static void ss_preload(void) {
    snprintf(g_exe, sizeof g_exe, "%s", albw_exe_path());
    if (!g_exe[0]) return;
    char path[4200];
    snprintf(path, sizeof path, "%s.ssmap", g_exe);
    FILE *f = fopen(path, "rb");
    if (f) {
        fseek(f, 0, SEEK_END);
        long len = ftell(f);
        fseek(f, 0, SEEK_SET);
        char *t = len > 0 ? malloc((size_t)len) : NULL;
        if (t && fread(t, 1, (size_t)len, f) == (size_t)len) { g_ssmap_text = t; g_ssmap_len = (size_t)len; }
        else free(t);
        fclose(f);
    }
    build_hash();
}
static uint64_t g_session;   /* states of a run without fixed addresses load only in that run */

/* ALBW_SS_VRAM_BEGIN (tools/run_host_tests.sh: native/runtime/test/ss_vram_test.c) */
/* PR #152 D3. The session a state is saved with: 0 (any later run of this build may load it) only when every
 * address it holds is the same in every run: the fixed memory areas (pmem), the OS layer's persistent state,
 * and VRAM at its fixed address (runtime.h ALBW_VRAM_HOME). Otherwise this run's session: this run only. */
static uint64_t ss_state_session(int pmem_is_fixed, int os_persistent, int vram_is_fixed, uint64_t session) {
    return pmem_is_fixed && os_persistent && vram_is_fixed ? 0 : session;
}
/* The VRAM base a state was saved with (its VBAS section: saved, n bytes) against this run's (now): a state
 * whose VRAM was elsewhere holds pointers into that other place, so it is refused, never loaded silently.
 * 0, or -1 with the reason in why. */
static int ss_vram_base_check(const void *saved, size_t n, uint64_t now, char *why, size_t whylen) {
    uint64_t was;
    if (!saved || n != sizeof was) {
        snprintf(why, whylen, "no graphics memory address in the state (an older build's state?)");
        return -1;
    }
    memcpy(&was, saved, sizeof was);
    if (was != now) {
        snprintf(why, whylen, "made with graphics memory at %#llx, this run has it at %#llx",
                 (unsigned long long)was, (unsigned long long)now);
        return -1;
    }
    return 0;
}
/* ALBW_SS_VRAM_END */

/* ------------------------------------------------------------------ host threads (sound) */
static pthread_mutex_t g_host_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_host_cv = PTHREAD_COND_INITIALIZER;
static int g_host_busy, g_host_hold;

void albw_ss_host_enter(void) {
    pthread_mutex_lock(&g_host_m);
    while (g_host_hold) pthread_cond_wait(&g_host_cv, &g_host_m);
    g_host_busy++;
    pthread_mutex_unlock(&g_host_m);
}
void albw_ss_host_leave(void) {
    pthread_mutex_lock(&g_host_m);
    g_host_busy--;
    pthread_cond_broadcast(&g_host_cv);
    pthread_mutex_unlock(&g_host_m);
}
static void host_hold(int on) {
    pthread_mutex_lock(&g_host_m);
    g_host_hold = on;
    if (on) while (g_host_busy) pthread_cond_wait(&g_host_cv, &g_host_m);
    pthread_cond_broadcast(&g_host_cv);
    pthread_mutex_unlock(&g_host_m);
}

/* ------------------------------------------------------------------ files */
typedef struct {
    char magic[8];             /* "ALBWSTA1" */
    uint64_t build, session;   /* session 0: loadable by any run of the build */
    int64_t when;
    int64_t frame;
    uint64_t raw, packed;
} FileHdr;

/* the folder of this run's states (state_dir.h: ALBW_STATE_DIR, else states / states-usa by the ROM's region),
 * named once at the first slot lookup (qol_clean_tmp at the start, then the menu, F6 / F7, ALBW_SS_AT): portable
 * mode has set XDG_DATA_HOME by then and the ROM is open. savestate.o's statics are not part of a state
 * (tools/gen_ssmap.py leaves savestate.o out), so a load keeps this run's folder. Named outside do_save's frame
 * (noinline). NULL (errno ENAMETOOLONG) when the name does not fit: no state is saved or loaded in this run. */
int albw_rom_usa(void);   /* sdk/fs.c (weak default 0 in platform/platform.c) */
static char g_state_dir[3800];
static int g_state_dir_named;   /* 1 named, -1 the name did not fit (kept for the run too) */
static __attribute__((noinline)) const char *ss_state_dir(void) {
    if (!g_state_dir_named)
        g_state_dir_named = ss_state_dir_for(g_state_dir, sizeof g_state_dir, albw_rom_usa()) == 0 ? 1 : -1;
    if (g_state_dir_named > 0) return g_state_dir;
    errno = ENAMETOOLONG;
    return NULL;
}
/* 0, or -1 with errno (ENAMETOOLONG). noinline: do_save's frame stays as it was */
static __attribute__((noinline)) int state_dir(char *out, size_t n) {
    const char *d = ss_state_dir();
    int k = d ? snprintf(out, n, "%s", d) : -1;
    if (k >= 0 && (size_t)k < n) return 0;
    if (n) out[0] = 0;
    errno = ENAMETOOLONG;
    return -1;
}
static int slot_path(int slot, char *out, size_t n) {
    char d[3800];
    int k = state_dir(d, sizeof d) ? -1 : snprintf(out, n, "%s/slot%d.state", d, slot + 1);
    if (k >= 0 && (size_t)k < n) return 0;
    if (n) out[0] = 0;
    errno = ENAMETOOLONG;
    return -1;
}
/* the bytes are on disk before the rename puts the file in place (a crash then leaves the old state
 * or the new one, never a torn file). noinline: do_save's stack frame stays as it is. 1 = ok */
static __attribute__((noinline)) int ss_file_sync(FILE *f) {
    if (fflush(f) != 0) return 0;
    int fd = fileno(f);
    if (fd < 0) return 0;
    if (fsync(fd) == 0) return 1;
    return errno == EINVAL || errno == ENOTSUP
#if defined(EOPNOTSUPP) && EOPNOTSUPP != ENOTSUP
        || errno == EOPNOTSUPP
#endif
        ;
}
/* exclusively created per-writer temp file so concurrent runs cannot clobber each other; noinline
 * so do_save's stack frame stays unchanged */
static __attribute__((noinline)) FILE *ss_open_tmp(const char *path, char *tmp, size_t cap) {
    static unsigned seq;
    unsigned pid = (unsigned)getpid();
    tmp[0] = 0;
    for (int tries = 0; tries < 64; tries++) {
        if (snprintf(tmp, cap, "%s.tmp.%u.%u", path, pid, ++seq) >= (int)cap) { tmp[0] = 0; errno = ENAMETOOLONG; return NULL; }
        int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0666);
        if (fd >= 0) {
            FILE *f = fdopen(fd, "wb");
            if (!f) { int e = errno; close(fd); unlink(tmp); tmp[0] = 0; errno = e; }
            return f;
        }
        if (errno != EEXIST) { tmp[0] = 0; return NULL; }
    }
    tmp[0] = 0;
    errno = EEXIST;
    return NULL;
}
static void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* why a save could not open its file (do_save's first step: name, folder, temp file), said before any temp file
 * is opened (PR #168 F1, F3). stage 0: the name does not fit, 1: the folder cannot be made, 2: the temp file.
 * noinline: do_save's stack frame stays as it is */
static __attribute__((noinline)) void ss_save_failed(int slot, int stage, const char *what) {
    const char *err = strerror(errno);
    if (stage == 0)
        note("Save state %d failed: the save-state folder's name is too long (ALBW_STATE_DIR / XDG_DATA_HOME)", slot + 1);
    else
        note("Save state %d failed: cannot %s %s (%s)", slot + 1, stage == 1 ? "make the folder" : "write", what, err);
}
/* slot_path out of line, for do_save (its frame stays as it was; the other callers keep theirs) */
static __attribute__((noinline)) int ss_save_slot_path(int slot, char *out, size_t n) { return slot_path(slot, out, n); }
/* do_save's first step: names the slot's file, makes its folder and opens the temp file next to it; NULL (having
 * said why) when one of them fails. always_inline: part of do_save, whose frame stays as it was */
static inline __attribute__((always_inline)) FILE *ss_save_open(int slot, char *dir, size_t dn, char *path, size_t pn,
                                                                char *tmp, size_t tn) {
    FILE *f = NULL;
    tmp[0] = 0;
    if (state_dir(dir, dn) || ss_save_slot_path(slot, path, pn)) ss_save_failed(slot, 0, "");
    else if (mkdirs(dir)) ss_save_failed(slot, 1, dir);
    else if (!(f = ss_open_tmp(path, tmp, tn))) ss_save_failed(slot, 2, path);
    return f;
}
/* rename tmp -> path and persist the parent directory entry on POSIX (Windows lx_rename uses
 * MOVEFILE_WRITE_THROUGH); unlinks tmp if rename fails. noinline so do_save's stack frame stays
 * unchanged. 1 = ok */
static __attribute__((noinline)) int ss_commit_tmp(const char *tmp, const char *path) {
    if (rename(tmp, path) != 0) {
        int err = errno;
        unlink(tmp);
        errno = err;
        return 0;
    }
#ifdef ALBW_WINDOWS
    return 1;
#else
    char dir[4200];
    if (snprintf(dir, sizeof dir, "%s", path) >= (int)sizeof dir) return 1;
    char *sl = strrchr(dir, '/');
    if (sl) { if (sl == dir) sl[1] = 0; else *sl = 0; }
    else snprintf(dir, sizeof dir, ".");
    int dfd = open(dir, O_RDONLY);
    if (dfd < 0) return 1;
    int r = fsync(dfd), err = errno;
    close(dfd);
    if (r == 0 || err == EINVAL || err == ENOTSUP
#if defined(EOPNOTSUPP) && EOPNOTSUPP != ENOTSUP
        || err == EOPNOTSUPP
#endif
        || err == EBADF || err == EROFS)
        return 1;
    errno = err;
    return 0;
#endif
}

/* ------------------------------------------------------------------ state */
static int g_req, g_req_slot;
static char g_note[240];
static uint32_t g_note_seq;
static uintptr_t g_main_base;
static uint8_t *g_main_alt;
#define MAIN_ALT (512u << 10)
#define REDZONE 256u
extern long g_plat_frames __attribute__((weak));

void albw_ss_set_main_base(uintptr_t base) { g_main_base = base; }

static void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void note(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_note, sizeof g_note, fmt, ap);
    va_end(ap);
    g_note_seq++;
    fprintf(stderr, "savestate: %s\n", g_note);
}

/* ------------------------------------------------------------------ old states: effect textures
 * The effect library builds a texture command block for each emitter of JackAll.ptcl when the
 * game boots (003F8674, from the file's texture records):
 *   {0x11001 -> 0x80} {0 -> 0x81} {size -> 0x82} {sampler -> 0x83} {0 -> 0x84} {address >> 3 -> 0x85} ...
 * States saved by builds before 160aw hold blocks whose address points at the wrong data (not a
 * texture), so glows were drawn as solid squares (Yuga's aura, the arrow flash) for as long as
 * one played from such a state - re-saving keeps them, because the blocks are only built at boot.
 * The blocks sit at the same addresses in every boot, so a load repairs them: before the state's
 * memory is written back, the current (freshly booted) blocks pointing into JackAll's texture
 * section are recorded; afterwards, a block at the same place with the same layout, size, sampler
 * and format but another address gets the recorded address back. */
/* both weak (one attribute after a declarator list covers only the last name: g_eft_tex_lo was strong,
 * so every &g_eft_tex_lo test was always true) */
extern uint32_t g_eft_tex_lo __attribute__((weak));
extern uint32_t g_eft_tex_hi __attribute__((weak));
typedef struct { uint32_t off, addr, size, samp, fmt; } EftTex;
static int eft_block_at(const uint32_t *w, size_t i, size_t n) {
    return i >= 11 && i + 3 < n && w[i + 1] == 0x000F0085u && w[i - 1] == 0x000F0084u && w[i - 3] == 0x000F0083u &&
           w[i - 5] == 0x000F0082u && w[i - 7] == 0x000F0081u && w[i - 9] == 0x000F0080u && w[i + 3] == 0x000F008Eu;
}
static EftTex *eft_texture_scan(const uint8_t *base, size_t bytes, size_t *count) {
    *count = 0;
    if (!&g_eft_tex_lo || !g_eft_tex_lo) return NULL;
    const uint32_t *w = (const uint32_t *)base;
    size_t n = bytes / 4, cap = 0;
    EftTex *out = NULL;
    for (size_t i = 11; i + 3 < n; i++) {
        if (w[i + 1] != 0x000F0085u || !eft_block_at(w, i, n)) continue;
        uint32_t a = w[i] << 3;
        if (a < g_eft_tex_lo || a >= g_eft_tex_hi) continue;
        if (*count == cap) { cap = cap ? cap * 2 : 256; EftTex *t = realloc(out, cap * sizeof *out); if (!t) break; out = t; }
        out[(*count)++] = (EftTex){(uint32_t)(i * 4), w[i], w[i - 6], w[i - 4], w[i + 2]};
    }
    return out;
}
static int eft_texture_repair(uint8_t *base, size_t bytes, const EftTex *t, size_t count) {
    uint32_t *w = (uint32_t *)base;
    size_t n = bytes / 4;
    int fixed = 0;
    static int off = -1, log = -1;   /* debug: ALBW_SS_NO_EFT_REPAIR=1 skips it, ALBW_SS_EFT_REPAIR_LOG=1 lists each block */
    if (off < 0) { off = getenv("ALBW_SS_NO_EFT_REPAIR") != NULL; log = getenv("ALBW_SS_EFT_REPAIR_LOG") != NULL; }
    for (size_t k = 0; k < count; k++) {
        size_t i = t[k].off / 4;
        if (!eft_block_at(w, i, n) || w[i] == t[k].addr) continue;
        if (w[i - 6] != t[k].size || w[i - 4] != t[k].samp || w[i + 2] != t[k].fmt) continue;
        if (log)
            fprintf(stderr, "savestate: eft repair at +%#x (%p): address %#x -> %#x (size %#x fmt %#x)%s\n", t[k].off,
                    (void *)(base + t[k].off), w[i] << 3, t[k].addr << 3, t[k].size, t[k].fmt, off ? " - skipped" : "");
        if (off) continue;
        w[i] = t[k].addr;
        fixed++;
    }
    return fixed;
}

/* ------------------------------------------------------------------ old states: KCL prisms
 * Older ss_convert runs mistook packed KCL prism tail words ((attr << 16) | enrm3_i, e.g.
 * 0x08E1xxxx / 0x08E4xxxx) for .rodata symbol or string-literal addresses and rewrote them,
 * causing out-of-bounds normal reads (NaN) during collision sweeps. Scan restored memory for
 * both loaded (pos_p == va + 0x3C) and cached raw (pos_p == 0x3C) KCLs; on clean states (0
 * out-of-range prisms) return immediately with zero ROM I/O. When any bad prism is found,
 * transiently open the ROM, match each broken KCL by header and vertex/normal payload, and
 * restore every corrupted 16-byte prism bit-for-bit from the ROM. */
static uint16_t ss_rd16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint32_t ss_rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

static uint8_t *ss_region_ptr(uint8_t *const bases[2], const size_t lens[2], uint32_t va, uint64_t need) {
    for (int r = 0; r < 2; r++) {
        if (!bases[r] || lens[r] == 0) continue;
        uint64_t rva = (uint64_t)(uintptr_t)bases[r];
        if ((uint64_t)va >= rva && (uint64_t)va - rva <= (uint64_t)lens[r] &&
            need <= (uint64_t)lens[r] - ((uint64_t)va - rva))
            return bases[r] + ((uint64_t)va - rva);
    }
    return NULL;
}

static int ss_env_on(const char *name) {
    const char *v = getenv(name);
    return v && *v && strcmp(v, "0") != 0;
}

static int kcl_prism_bad(const uint8_t *pr, uint32_t n_pos, uint32_t n_nrm) {
    if (!ss_kcl_f32_finite(ss_rd32(pr + 0x00))) return 1;
    if (ss_rd16(pr + 0x04) >= n_pos) return 1;
    if (ss_rd16(pr + 0x06) >= n_nrm) return 1;
    if (ss_rd16(pr + 0x08) >= n_nrm) return 1;
    if (ss_rd16(pr + 0x0A) >= n_nrm) return 1;
    if (ss_rd16(pr + 0x0C) >= n_nrm) return 1;
    return 0;
}

static uint64_t kcl_fnv1a64(const uint8_t *p, size_t n) {
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i < n; i++) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ull;
    }
    return h;
}

static int kcl_ends_with(const char *s, const char *suf) {
    size_t sl = strlen(s), sufl = strlen(suf);
    return sl >= sufl && memcmp(s + sl - sufl, suf, sufl) == 0;
}

typedef struct {
    uint8_t *hdr;
    uint32_t va, nrm_o, prm_o, oct_o;
    uint32_t n_pos, n_nrm, n_prm;
    uint64_t vn_hash;
    int bad;
    int matched;
} KclMesh;

static void kcl_try_rom_blob(const uint8_t *raw, size_t raw_sz, const char *src_path, uint32_t sarc_hash,
                             KclMesh *meshes, int nmeshes, int *remaining, int *remaining_bad,
                             int *repaired_kcls, int *repaired_prisms, int log) {
    KclHdr kh;
    if (!ss_kcl_parse_hdr(raw, raw_sz, 0u, &kh)) return;
    size_t vn_len = (size_t)(kh.prm_o + 16u - 0x3Cu);
    int hashed = 0;
    uint64_t vn_hash = 0;
    for (int i = 0; i < nmeshes; i++) {
        KclMesh *bk = &meshes[i];
        if (bk->matched) continue;
        if (bk->nrm_o != kh.nrm_o || bk->prm_o != kh.prm_o || bk->oct_o != kh.oct_o) continue;
        if (memcmp(bk->hdr + 0x10, raw + 0x10, 0x2Cu) != 0) continue;
        if (!hashed) {
            vn_hash = kcl_fnv1a64(raw + 0x3C, vn_len);
            hashed = 1;
        }
        if (vn_hash != bk->vn_hash) continue;
        if (memcmp(bk->hdr + 0x3C, raw + 0x3C, vn_len) != 0) continue;
        int fixed_here = 0;
        for (uint32_t pi = 1; pi <= bk->n_prm; pi++) {
            uint8_t *mp = bk->hdr + bk->prm_o + (size_t)pi * 16u;
            const uint8_t *rp = raw + kh.prm_o + (size_t)pi * 16u;
            if (memcmp(mp, rp, 16u) != 0) {
                if (log)
                    fprintf(stderr,
                            "savestate: KCL repair VA %#x prism[%u] (%s hash_%08x): "
                            "tail %#08x -> %#08x (enrm3 %u -> %u, attr %#04x -> %#04x)\n",
                            bk->va, pi, src_path, sarc_hash,
                            ss_rd32(mp + 0x0C), ss_rd32(rp + 0x0C),
                            ss_rd16(mp + 0x0C), ss_rd16(rp + 0x0C),
                            ss_rd16(mp + 0x0E), ss_rd16(rp + 0x0E));
                memcpy(mp, rp, 16u);
                fixed_here++;
            }
        }
        bk->matched = 1;
        (*remaining)--;
        if (bk->bad > 0) (*remaining_bad)--;
        if (fixed_here > 0) {
            (*repaired_kcls)++;
            *repaired_prisms += fixed_here;
        }
    }
}

static void kcl_try_archive(const char *rom_path, KclMesh *meshes, int nmeshes, int *remaining,
                            int *remaining_bad, int *repaired_kcls, int *repaired_prisms, int log) {
    size_t raw_n = 0;
    uint8_t *raw = romfs_read(rom_path, &raw_n);
    if (!raw) return;
    uint8_t *buf = raw;
    size_t len = raw_n;
    if (yaz0_is(raw, raw_n)) {
        size_t dec_n = 0;
        uint8_t *dec = yaz0_decompress_alloc(raw, raw_n, &dec_n);
        free(raw);
        if (!dec) return;
        buf = dec;
        len = dec_n;
    }
    if (sarc_is(buf, len)) {
        Sarc s;
        if (sarc_open(&s, buf, len) == 0) {
            for (size_t i = 0; i < s.count && *remaining > 0; i++)
                kcl_try_rom_blob(s.files[i].data, s.files[i].size, rom_path, s.files[i].hash,
                                 meshes, nmeshes, remaining, remaining_bad, repaired_kcls, repaired_prisms, log);
            sarc_close(&s);
        }
    } else {
        kcl_try_rom_blob(buf, len, rom_path, 0u, meshes, nmeshes, remaining, remaining_bad,
                         repaired_kcls, repaired_prisms, log);
    }
    free(buf);
}

static __attribute__((noinline)) void kcl_prism_repair(const size_t lens[2]) {
    static int skip = -1, log = -1;
    if (skip < 0) {
        skip = ss_env_on("ALBW_SS_NO_KCL_REPAIR");
        log = ss_env_on("ALBW_SS_KCL_REPAIR_LOG");
    }
    if (skip) return;

    uint8_t *bases[2] = {NULL, NULL};
    for (int r = 0; r < 2; r++) {
        uint32_t c = 0;
        albw_mem_ss_region(r, &bases[r], &c);
    }

    KclMesh *meshes = NULL;
    int nmeshes = 0, nbad_meshes = 0, cap = 0;
    for (int r = 0; r < 2; r++) {
        uint8_t *base = bases[r];
        size_t bytes = lens[r];
        if (!base || bytes < 0x60u) continue;
        uintptr_t base_va = (uintptr_t)base;
        /* Note: scans at 4-byte alignment (matching heap/SARC alignment and ss_convert's
         * 4-byte word relocation); a raw KCL at a non-4-aligned offset is not matched. */
        for (size_t off = 0; off + 0x60u <= bytes; off += 4u) {
            uint64_t va64 = (uint64_t)base_va + (uint64_t)off;
            if (va64 > 0xFFFFFFFFull) break;
            uint32_t va = (uint32_t)va64;
            uint8_t *hdr = base + off;
            uint32_t pos_p = ss_rd32(hdr + 0x00);
            uint32_t kcl_base;
            if (va <= 0xFFFFFFFFu - 0x3Cu && pos_p == va + 0x3Cu) kcl_base = va;
            else if (pos_p == 0x3Cu) kcl_base = 0u;
            else continue;
            KclHdr kh;
            if (!ss_kcl_parse_hdr(hdr, bytes - off, kcl_base, &kh))
                continue;
            int bad = 0;
            for (uint32_t pi = 1; pi <= kh.n_prm; pi++) {
                if (kcl_prism_bad(hdr + kh.prm_o + (size_t)pi * 16u, kh.n_pos, kh.n_nrm)) bad++;
            }
            if (bad > 0) nbad_meshes++;
            if (nmeshes == cap) {
                int ncap = cap ? cap * 2 : 16;
                KclMesh *tmp = realloc(meshes, (size_t)ncap * sizeof *meshes);
                if (!tmp) break;
                meshes = tmp;
                cap = ncap;
            }
            meshes[nmeshes++] = (KclMesh){
                hdr, va, kh.nrm_o, kh.prm_o, kh.oct_o, kh.n_pos, kh.n_nrm, kh.n_prm,
                0ull, bad, 0
            };
            size_t adv = (size_t)kh.oct_o & ~(size_t)3u;
            if (adv >= 4u) off += adv - 4u;
        }
    }
    /* fast path: clean state -> zero ROM I/O, zero hashing, zero mutations */
    if (nbad_meshes == 0) {
        free(meshes);
        return;
    }

    /* Once the state is known to have corrupted KCL prisms and the ROM is opened, hash and
     * byte-compare every parsed KCL mesh (not only those whose corrupted index landed out of
     * range) so meshes whose rewritten tail word stayed below n_nrm are repaired too. */
    for (int i = 0; i < nmeshes; i++)
        meshes[i].vn_hash = kcl_fnv1a64(meshes[i].hdr + 0x3C, (size_t)(meshes[i].prm_o + 16u - 0x3Cu));

    struct timespec ts0, ts1;
    clock_gettime(CLOCK_MONOTONIC, &ts0);

    int was_open = romfs_count() > 0;
    if (!was_open && romfs_open(albw_rom_path()) != 0) {
        fprintf(stderr, "savestate: %d KCL mesh(es) have corrupted prisms, but ROM could not be opened for repair\n",
                nbad_meshes);
        free(meshes);
        return;
    }

    int remaining = nmeshes, remaining_bad = nbad_meshes, repaired_kcls = 0, repaired_prisms = 0;
    int used_fallback = 0;
    char tried_stage[96] = {0}, tried_common[96] = {0};

    /* try the restored scene's stage archive first for speed (course order = EU 0x120398) */
    static const char *const kcl_courses[] = {
        "FieldLight", "FieldDark", "IndoorLight", "IndoorDark",
        "CaveLight", "CaveDark", "Dummy7", "CrossBattle", "Demo",
        "DungeonEast", "DungeonWind", "DungeonHera", "DungeonCastle",
        "DungeonDark", "DungeonWater", "DungeonDokuro", "DungeonHagure",
        "DungeonIce", "DungeonSand", "DungeonKame", "DungeonGanon",
        "DungeonBoss", "AttractionLight", "AttractionDark"
    };
    uint32_t mgr_va = &data_00709DF8 ? ss_rd32((const uint8_t *)data_00709DF8) : 0;
    const uint8_t *sm = mgr_va ? ss_region_ptr(bases, lens, mgr_va, 0x20u) : NULL;
    if (sm) {
        int course = (int)(int8_t)sm[0x18];
        int room = (int)(int32_t)ss_rd32(sm + 0x1C) + 1;
        if (course >= 0 && course < (int)(sizeof kcl_courses / sizeof kcl_courses[0]) && room >= 1 && room <= 99) {
            snprintf(tried_stage, sizeof tried_stage, "Archive/%s%d.szs", kcl_courses[course], room);
            if (romfs_find(tried_stage))
                kcl_try_archive(tried_stage, meshes, nmeshes, &remaining, &remaining_bad,
                                &repaired_kcls, &repaired_prisms, log);
            if (remaining > 0) {
                snprintf(tried_common, sizeof tried_common, "Archive/%sCommon.szs", kcl_courses[course]);
                if (romfs_find(tried_common))
                    kcl_try_archive(tried_common, meshes, nmeshes, &remaining, &remaining_bad,
                                    &repaired_kcls, &repaired_prisms, log);
            }
        }
    }

    /* fallback: scan remaining Archive/ and World/Stage entries until every KCL is matched */
    size_t nrom = romfs_count();
    for (size_t i = 0; i < nrom && remaining > 0; i++) {
        const RomfsFile *rf = romfs_file(i);
        if (!rf || !rf->path) continue;
        const char *p = rf->path;
        if (tried_stage[0] && !strcmp(p, tried_stage)) continue;
        if (tried_common[0] && !strcmp(p, tried_common)) continue;
        int want = 0;
        if (!strncmp(p, "Archive/", 8) && (kcl_ends_with(p, ".szs") ||
            (kcl_ends_with(p, ".arc") && strncmp(p, "Archive/Lyt_", 12) != 0)))
            want = 1;
        else if (!strncmp(p, "World/Stage", 11))
            want = 1;
        if (!want) continue;
        used_fallback = 1;
        kcl_try_archive(p, meshes, nmeshes, &remaining, &remaining_bad,
                        &repaired_kcls, &repaired_prisms, log);
    }

    if (!was_open) romfs_close();

    clock_gettime(CLOCK_MONOTONIC, &ts1);
    double elapsed_ms = (double)(ts1.tv_sec - ts0.tv_sec) * 1000.0 +
                        (double)(ts1.tv_nsec - ts0.tv_nsec) / 1e6;

    if (repaired_prisms > 0)
        fprintf(stderr, "savestate: %d KCL collision prism(s) across %d mesh(es) repaired from ROM in %.1f ms%s\n",
                repaired_prisms, repaired_kcls, elapsed_ms, used_fallback ? " (fallback scan)" : "");
    if (remaining_bad > 0)
        fprintf(stderr, "savestate: warning: %d KCL mesh(es) with corrupted prisms had no ROM match (%.1f ms)\n",
                remaining_bad, elapsed_ms);
    free(meshes);
}

/* ------------------------------------------------------------------ old states: RomFS tables
 * Older ss_convert runs took file data offsets in the game's cached RomFS metadata tables for
 * addresses in the binary and rewrote them (ss_convert.h). The game then reads the wrong bytes for
 * that file: a state with FieldDark12.szs moved by +0x231C0 fails the stage archive load on the
 * next area change and USA 002761A0 dereferences the NULL stage BYAML. The tables are byte copies
 * of the level-3 tables the game read when it mounted the RomFS, so compare them with the RomFS
 * (as fs.c serves it, overrides included) and restore what differs: about 100 KB of reads per load.
 * ALBW_SS_NO_ROMFS_REPAIR=1 turns it off. Kept noinline so albw_ss_frame_point's frame is unchanged. */
int albw_fs_romfs_read(uint64_t off, void *buf, size_t n);

static __attribute__((noinline)) void romfs_table_repair(const size_t lens[2]) {
    static int skip = -1;
    if (skip < 0) skip = ss_env_on("ALBW_SS_NO_ROMFS_REPAIR");
    if (skip) return;
    const uint8_t *arch = (const uint8_t *)albw_data + SS_ROMFS_ARCH_OFF;
    SsSpan t[SS_ROMFS_NTABLES];
    if (!ss_romfs_tables(arch, (uint32_t)(uintptr_t)arch, t)) return;   /* RomFS not mounted yet */
    uint32_t hdr[10];   /* level-3 header: size, then {offset, size} x 4 tables, file data offset */
    if (albw_fs_romfs_read(0, hdr, sizeof hdr) || !ss_romfs_hdr_ok(hdr, ss_rd32(arch + 0xB0), t)) {
        fprintf(stderr, "savestate: the cached RomFS tables were not checked (RomFS header unreadable or different)\n");
        return;
    }
    uint8_t *bases[2] = {NULL, NULL};
    for (int r = 0; r < 2; r++) {
        uint32_t c = 0;
        albw_mem_ss_region(r, &bases[r], &c);
    }
    size_t fixed = 0;
    for (int i = 0; i < SS_ROMFS_NTABLES; i++) {
        uint8_t *live = ss_region_ptr(bases, lens, t[i].va, t[i].size);
        uint8_t *want = live ? malloc(t[i].size) : NULL;
        if (want && albw_fs_romfs_read(hdr[1 + 2 * i], want, t[i].size) == 0)
            fixed += ss_restore_bytes(live, want, t[i].size);
        else
            fprintf(stderr, "savestate: cached RomFS table %d at 0x%08x not checked\n", i, t[i].va);
        free(want);
    }
    if (fixed) fprintf(stderr, "savestate: %zu byte(s) of the cached RomFS tables repaired (older conversion)\n", fixed);
}

/* ------------------------------------------------------------------ old states: EnemyBlackShueyes PMFs
 * Older builds emitted raw 3DS EU ARM code addresses into five .bss PMF slots of EnemyBlackShueyes
 * (states 3 and 6 in data_00737FB0, from tools/decomp_initializer.py mis-tagging vldmia {s*} copies
 * as float literals in native/game/func_005E54B8.c). States saved by those builds carry the raw ARM
 * values inside the saved albw_bss range (ss_convert leaves them untouched because they are not in
 * the saving build's .text). Repair each slot on load when it still holds the raw EU address with a
 * zero PMF delta. Kept noinline so albw_ss_frame_point's stack frame stays unchanged. */
extern uint32_t data_00737FF8 __attribute__((weak));
extern uint32_t data_00737FFC __attribute__((weak));
extern uint32_t data_00738000 __attribute__((weak));
extern uint32_t data_00738004 __attribute__((weak));
extern uint32_t data_00738040 __attribute__((weak));
extern uint32_t data_00738044 __attribute__((weak));
extern uint32_t data_00738048 __attribute__((weak));
extern uint32_t data_0073804C __attribute__((weak));
extern uint32_t data_00738050 __attribute__((weak));
extern uint32_t data_00738054 __attribute__((weak));
extern void func_0036EAB4(void) __attribute__((weak));
extern void func_0036E560(void) __attribute__((weak));
extern void func_0036E9E0(void) __attribute__((weak));
extern void func_0036E0EC(void) __attribute__((weak));
extern void func_0032BFEC(void) __attribute__((weak));

static __attribute__((noinline)) void black_shueyes_pmf_repair(void) {
    struct { uint32_t *slot, *delta; uint32_t raw_eu; void (*fn)(void); } fixes[] = {
        { &data_00737FF8, &data_00737FFC, 0x0036EA90u, func_0036EAB4 },
        { &data_00738000, &data_00738004, 0x0036E53Cu, func_0036E560 },
        { &data_00738040, &data_00738044, 0x0036E9BCu, func_0036E9E0 },
        { &data_00738048, &data_0073804C, 0x0036E0C8u, func_0036E0EC },
        { &data_00738050, &data_00738054, 0x0032BFC8u, func_0032BFEC },
    };
    int fixed = 0;
    for (size_t i = 0; i < sizeof fixes / sizeof fixes[0]; i++) {
        if (!fixes[i].slot || !fixes[i].delta || !fixes[i].fn) continue;
        if (*fixes[i].slot == fixes[i].raw_eu && *fixes[i].delta == 0u) {
            *fixes[i].slot = (uint32_t)(uintptr_t)fixes[i].fn;
            fixed++;
        }
    }
    if (fixed)
        fprintf(stderr, "savestate: %d EnemyBlackShueyes state-table pointer(s) from an older build repaired\n", fixed);
}

/* ------------------------------------------------------------------ old states: ObjIceFloor size
 * Older builds suffered a Ghidra stack-spill bug in func_001920E4 that overwrote size=2.0f with
 * ActorCreateParams's default 1.0f, spawning ObjIceFloor actors with a 1.0 x 0.5 x 1.0 OBB collider
 * inside a 2.0 x 2.0 platform model and leaving a 1.0-unit lava gap between adjacent tiles. On
 * load of a pre-fix state, repair active ObjIceFloor instances (and their attached OBB shape +
 * world AABB) matching the strict 1.0f fingerprint back to 2.0f. Kept noinline so
 * albw_ss_frame_point's stack frame stays unchanged. */
extern char data_006CD980[] __attribute__((weak));   /* ObjIceFloor vtable */
extern char data_006ED880[] __attribute__((weak));   /* ColComp vtable */

static void ss_wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void ss_wr_f32(uint8_t *p, float v) { memcpy(p, &v, 4); }
static float ss_absf(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    u &= 0x7FFFFFFFu;
    memcpy(&f, &u, 4);
    return f;
}

static __attribute__((noinline)) void icefloor_size_repair(const size_t lens[2]) {
    if (!&data_006CD980 || !&data_006ED880) return;
    uintptr_t ice_vt_p = (uintptr_t)data_006CD980;
    uintptr_t col_vt_p = (uintptr_t)data_006ED880;
    if (!ice_vt_p || !col_vt_p || ice_vt_p > 0xFFFFFFFFu || col_vt_p > 0xFFFFFFFFu) return;
    uint32_t vt_icefloor = (uint32_t)ice_vt_p;
    uint32_t vt_colcomp = (uint32_t)col_vt_p;

    uint8_t *bases[2] = {NULL, NULL};
    for (int r = 0; r < 2; r++) {
        uint32_t c = 0;
        albw_mem_ss_region(r, &bases[r], &c);
    }

    int fixed = 0;
    for (int r = 0; r < 2; r++) {
        if (!bases[r] || lens[r] < 0x42Au) continue;
        for (size_t off = 0; off + 0x42Au <= lens[r]; off += 4u) {
            uint8_t *a = bases[r] + off;
            if (ss_rd32(a + 0x000) != vt_icefloor) continue;
            if (ss_rd32(a + 0x320) != vt_icefloor + 0x54u) continue;
            if (ss_rd32(a + 0x414) != 0x3F800000u) continue;   /* size == 1.0f */
            uint32_t col_va = ss_rd32(a + 0x40C);
            uint32_t eff_va = ss_rd32(a + 0x410);
            const uint8_t *col = ss_region_ptr(bases, lens, col_va, 0x48u);
            uint8_t *eff = ss_region_ptr(bases, lens, eff_va, 0x88u);
            if (!col || !eff) continue;
            if (ss_rd32(col + 0x00) != vt_colcomp || ss_rd32(col + 0x18) != eff_va) continue;
            if (ss_rd16(eff + 0x54) != 8u || ss_rd16(eff + 0x28) != 0x02C1u) continue;
            if (ss_rd32(eff + 0x58) != 0x3F800000u || ss_rd32(eff + 0x5C) != 0x3F000000u ||
                ss_rd32(eff + 0x60) != 0x3F800000u)
                continue;
            if (!ss_kcl_f32_finite(ss_rd32(eff + 0x04)) || !ss_kcl_f32_finite(ss_rd32(eff + 0x08)) ||
                !ss_kcl_f32_finite(ss_rd32(eff + 0x0C)))
                continue;
            int m_ok = 1;
            float m[9];
            for (int k = 0; k < 9; k++) {
                uint32_t bits = ss_rd32(eff + 0x64 + (size_t)k * 4u);
                if (!ss_kcl_f32_finite(bits)) { m_ok = 0; break; }
                m[k] = ss_kcl_rd_f32(eff + 0x64 + (size_t)k * 4u);
            }
            if (!m_ok) continue;

            float pos[3] = {
                ss_kcl_rd_f32(eff + 0x04),
                ss_kcl_rd_f32(eff + 0x08),
                ss_kcl_rd_f32(eff + 0x0C),
            };
            ss_wr32(a + 0x414, 0x40000000u);     /* 2.0f */
            ss_wr32(eff + 0x58, 0x40000000u);    /* 2.0f */
            ss_wr32(eff + 0x60, 0x40000000u);    /* 2.0f */
            float ex = ss_absf(m[0]) * 1.0f + ss_absf(m[1]) * 0.25f + ss_absf(m[2]) * 1.0f;
            float ey = ss_absf(m[3]) * 1.0f + ss_absf(m[4]) * 0.25f + ss_absf(m[5]) * 1.0f;
            float ez = ss_absf(m[6]) * 1.0f + ss_absf(m[7]) * 0.25f + ss_absf(m[8]) * 1.0f;
            ss_wr_f32(eff + 0x34, pos[0] - ex);
            ss_wr_f32(eff + 0x38, pos[1] - ey);
            ss_wr_f32(eff + 0x3C, pos[2] - ez);
            ss_wr_f32(eff + 0x40, pos[0] + ex);
            ss_wr_f32(eff + 0x44, pos[1] + ey);
            ss_wr_f32(eff + 0x48, pos[2] + ez);
            fixed++;
        }
    }
    if (fixed)
        fprintf(stderr, "savestate: %d ObjIceFloor collider(s) from an older build repaired (size 1.0 -> 2.0)\n", fixed);
}

typedef struct { AlbwCtx ctx; uintptr_t sp, base; uint32_t len; } MainHdr;

/* for ss_convert.c: the records' layout and the saved ranges */
static void ss_layout(SsLayout *l) {
    l->mh_size = sizeof(MainHdr);
    l->mh_len_off = offsetof(MainHdr, len);
    l->mh_sp_off = offsetof(MainHdr, sp);
    albw_os_ss_thr_layout(&l->th_size, &l->th_len_off, &l->th_sp_off);
}
static SsRangeInfo *ss_range_info(void) {
    SsRangeInfo *r = calloc(g_nranges ? g_nranges : 1, sizeof *r);
    for (int i = 0; r && i < g_nranges; i++)
        r[i] = (SsRangeInfo){(uint32_t)(uintptr_t)g_ranges[i].p, (uint32_t)g_ranges[i].n, g_ranges[i].name};
    return r;
}
#define TAG(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)

static void put_blob(SsBuf *b, uint32_t tag, void *p, size_t n) { ss_section(b, tag, p, n); free(p); }

/* the main thread's TLS block (MTLS, right after MAIN). Out of line so do_save's frame and its
 * post-albw_ctx_save resume path keep the layout of the builds whose states it resumes. */
static __attribute__((noinline)) void write_main_tls(SsBuf *b, size_t tls_n) {
    if (b->err) return;
    void *tls = tls_n ? calloc(1, tls_n) : NULL;
    if (tls_n && !tls) { b->err = 1; return; }   /* out of memory: the save fails (do_save checks b->err) */
    albw_os_ss_main_tls(tls, tls_n, 0);
    put_blob(b, TAG('M', 'T', 'L', 'S'), tls, tls_n);
}

/* everything except the main thread (MAIN, written first by do_save) */
static void write_body(SsBuf *b) {
    if (b->err) return;
    ss_put_u32(b, TAG('R', 'N', 'G', 'S'));
    ss_put_u32(b, (uint32_t)g_nranges);
    for (int i = 0; i < g_nranges; i++) { ss_put_u32(b, (uint32_t)g_ranges[i].n); ss_put(b, g_ranges[i].p, g_ranges[i].n); }
    for (int i = 0; i < 2; i++) {
        uint8_t *base; uint32_t n;
        albw_mem_ss_region(i, &base, &n);
        ss_section(b, TAG('M', 'E', 'M', '0' + i), base, n);
    }
    uint8_t *vb; size_t vn;
    albw_gfx_vram(&vb, &vn);
    ss_section(b, TAG('V', 'R', 'A', 'M'), vb, vn);
    uint64_t vbase = (uint64_t)(uintptr_t)vb;   /* checked on load: ss_vram_base_check */
    ss_section(b, TAG('V', 'B', 'A', 'S'), &vbase, sizeof vbase);
    size_t an = pmem_arena_used();
    size_t asz;
    ss_section(b, TAG('A', 'R', 'N', 'A'), pmem_area(PMEM_ARENA, &asz), an);
    size_t hn = h3d_ss_state(NULL, 0, 0);
    void *hs = hn ? malloc(hn) : NULL;
    if (hn && !hs) { b->err = 1; return; }   /* out of memory: the save fails (do_save checks b->err) */
    if (hs) h3d_ss_state(hs, hn, 0);
    put_blob(b, TAG('H', '3', 'D', 'R'), hs, hn);
    void *p;
    size_t n = render_pool_export(&p);
    put_blob(b, TAG('P', 'O', 'O', 'L'), p, n);
    n = fraglight_export(&p);
    /* FLR2: sign-magnitude LUT deltas (render/fraglight_lut.h). A new tag, so that builds before them refuse the
       state at the section check rather than fail fraglight_import after the game state is replaced */
    put_blob(b, TAG('F', 'L', 'R', '2'), p, n);
    n = light_ss_export(&p);
    put_blob(b, TAG('L', 'S', 'I', 'D'), p, n);
    albw_fs_ss_write(b);
    albw_gfx_ss_write(b);
    albw_os_ss_write(b);
}

static __attribute__((noinline)) void do_save(int slot) {
    MainHdr mh;
    size_t tls_n = albw_os_ss_main_tls_size();
    if (albw_ctx_save(&mh.ctx) != 0) {   /* here again through a load of this state */
        render_ss_loaded();
        note("Loaded state %d", slot + 1);
        return;
    }
    mh.sp = albw_ctx_sp(&mh.ctx) - REDZONE;
    mh.base = g_main_base;
    mh.len = (uint32_t)(mh.base - mh.sp);
    SsBuf b = {0};
    ss_put_u32(&b, TAG('M', 'A', 'I', 'N'));
    ss_put(&b, &mh, sizeof mh);
    ss_put(&b, (const void *)mh.sp, mh.len);
    write_main_tls(&b, tls_n);
    write_body(&b);
    {   /* what a later build needs to convert this state */
        SsLayout lay;
        ss_layout(&lay);
        SsRangeInfo *ri = ss_range_info();
        if (ri) ss_convert_write_trailer(&b, &lay, ri, g_nranges);
        free(ri);
    }
    if (b.err) { free(b.p); note("Save state %d failed: cannot write state", slot + 1); return; }
    uLongf packed = compressBound(b.n);
    uint8_t *z = malloc(packed);
    if (!z || compress2(z, &packed, b.p, b.n, 1) != Z_OK) {
        free(z); free(b.p);
        note("Save state %d failed: compression", slot + 1);
        return;
    }
    FileHdr h = {"ALBWSTA", build_hash(), ss_state_session(pmem_fixed(), albw_os_ss_persistent(), albw_vram_fixed(), g_session),
                 (int64_t)time(NULL),
                 &g_plat_frames ? g_plat_frames : 0, b.n, packed};
    memcpy(h.magic, "ALBWSTA1", 8);
    char path[4200], tmp[4300], dir[3800];
    FILE *f = ss_save_open(slot, dir, sizeof dir, path, sizeof path, tmp, sizeof tmp);
    if (!f) { free(z); free(b.p); return; }   /* (ss_save_open said why) */
    int ok = fwrite(&h, sizeof h, 1, f) == 1 && fwrite(z, 1, packed, f) == packed && ss_file_sync(f);
    if (fclose(f)) ok = 0;
    if (ok) ok = ss_commit_tmp(tmp, path);
    else unlink(tmp);
    if (ok) {   /* (ok is not live after this branch: do_save's frame stays as it was) */
        note("Saved state %d (%.0f MB)%s", slot + 1, packed / 1048576.0, h.session ? " - this run only" : "");
        if (albw_ss_committed) albw_ss_committed(path, &h, z);
    } else note("Save state %d failed: cannot write %s (%s)", slot + 1, path, strerror(errno));
    free(z);
    free(b.p);
}

/* ALBW_SSRESIZE_BLOCK_BEGIN: ss_sizes_check and ss_resize_regions, up to ALBW_SSRESIZE_BLOCK_END, build on their own
 * (runtime/test/ss_resize_test.c, extracted by tools/run_host_tests.sh) */
/* a state's memory and VRAM sizes, checked before anything changes. NULL = fine, else why it is refused.
 * VRAM is 6 MB in every build that has save states: any other size is a damaged state (it was copied short
 * or cut down, half this session's VRAM). A memory region is resized in whole pages: memory.c commits and
 * decommits pages and keeps the size it is given, so a size that is not a page multiple (only a hand-made
 * state has one: do_save writes the committed sizes) would decommit the page under the copy's last bytes
 * (Windows) or leave the region's size unaligned, failing every later grow (Linux) */
static const char *ss_sizes_check(const size_t memn[2], size_t vn, size_t vsz) {
    if (vn != vsz) return "damaged state (VRAM)";
    for (int i = 0; i < 2; i++)
        if (memn[i] & 0xFFF) return "damaged state (memory)";
    return NULL;
}
/* grow first, shrink last: growing can fail (over the 64 MiB limit, no memory), shrinking cannot, and it
   discards this session's pages. A failed grow takes back the ones already grown (new, zero pages), so a
   refused load leaves both regions as they were (was[]: their sizes before). 0 = done, -1 = refused */
static int ss_resize_regions(const size_t memn[2], const uint32_t was[2], int (*resize)(int i, uint32_t committed)) {
    for (int i = 0; i < 2; i++)
        if (memn[i] > was[i] && resize(i, (uint32_t)memn[i])) {
            for (int j = 0; j < i; j++)
                if (memn[j] > was[j]) (void)resize(j, was[j]);
            return -1;
        }
    for (int i = 0; i < 2; i++)
        if (memn[i] < was[i] && resize(i, (uint32_t)memn[i])) return -1;
    return 0;
}
/* ALBW_SSRESIZE_BLOCK_END */

/* ---- load */
static SsBuf g_lb;            /* the state being loaded (alive while threads restore from it) */
static const MainHdr *g_lmh;
static const uint8_t *g_lmain;

uintptr_t albw_os_ss_canary(void);
static void main_restore_tramp(void *p) {
    (void)p;
    albw_canary_set(albw_os_ss_canary());   /* the restored frames carry the saving run's canary */
    memcpy((void *)g_lmh->sp, g_lmain, g_lmh->len);
    albw_ctx_jump(&g_lmh->ctx, 1);
}

static int read_state(int slot, SsBuf *b, char *why, size_t whylen, int *other_build) {
    char path[4200];
    if (slot_path(slot, path, sizeof path)) { snprintf(why, whylen, "the save-state folder's name is too long"); return -1; }
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(why, whylen, "empty"); return -1; }
    FileHdr h;
    if (fread(&h, sizeof h, 1, f) != 1 || memcmp(h.magic, "ALBWSTA1", 8)) { fclose(f); snprintf(why, whylen, "not a state file"); return -1; }
    *other_build = h.build != build_hash();
    if (h.session && h.session != g_session) { fclose(f); snprintf(why, whylen, "made by an earlier run that had no fixed addresses"); return -1; }
    uint8_t *z = malloc(h.packed ? h.packed : 1);
    b->p = malloc(h.raw ? h.raw : 1);
    if (!z || !b->p || fread(z, 1, h.packed, f) != h.packed) {
        fclose(f); free(z); free(b->p); b->p = NULL;
        snprintf(why, whylen, "cannot read the file");
        return -1;
    }
    fclose(f);
    uLongf raw = h.raw;
    int zr = uncompress(b->p, &raw, z, h.packed);
    free(z);
    if (zr != Z_OK || raw != h.raw) { free(b->p); b->p = NULL; snprintf(why, whylen, "damaged file"); return -1; }
    b->n = b->cap = raw;
    b->rd = 0;
    b->err = 0;
    return 0;
}

static void do_load(int slot) {
    char why[200];
    free(g_lb.p);
    memset(&g_lb, 0, sizeof g_lb);
    int other = 0;
    if (read_state(slot, &g_lb, why, sizeof why, &other)) { note("Cannot load state %d: %s", slot + 1, why); return; }
    if (other) {   /* another build: rewrite it for this one (ss_convert.c) */
        SsLayout lay;
        ss_layout(&lay);
        SsRangeInfo *ri = ss_range_info();
        int bad = !ri || ss_convert(&g_lb, &lay, ri, g_nranges, why, sizeof why);
        free(ri);
        if (bad) {
            note("Cannot load state %d: %s", slot + 1, why);
            free(g_lb.p);
            memset(&g_lb, 0, sizeof g_lb);
            return;
        }
    }
    SsBuf *b = &g_lb;
    /* 1. check every part before anything changes */
    size_t n;
#define FAIL(...) do { snprintf(why, sizeof why, __VA_ARGS__); goto fail; } while (0)
    if (ss_get_u32(b) != TAG('M', 'A', 'I', 'N')) FAIL("damaged state");
    g_lmh = ss_peek(b, sizeof(MainHdr));
    if (!g_lmh || !(g_lmain = ss_peek(b, g_lmh->len))) FAIL("damaged state (main thread)");
    if (g_lmh->base != g_main_base) FAIL("the main thread's stack differs (another build?)");
    const void *mtls = ss_get_section(b, TAG('M', 'T', 'L', 'S'), &n);
    if (!mtls || n != albw_os_ss_main_tls_size()) FAIL("damaged state (main thread)");
    if (ss_get_u32(b) != TAG('R', 'N', 'G', 'S') || ss_get_u32(b) != (uint32_t)g_nranges) FAIL("the saved data ranges differ");
    size_t rng_at = b->rd;
    for (int i = 0; i < g_nranges; i++)
        if (ss_get_u32(b) != g_ranges[i].n || !ss_peek(b, g_ranges[i].n)) FAIL("the saved data ranges differ");
    const void *mem[2];
    size_t memn[2];
    for (int i = 0; i < 2; i++)
        if (!(mem[i] = ss_get_section(b, TAG('M', 'E', 'M', '0' + i), &memn[i]))) FAIL("damaged state (memory)");
    size_t vn;
    const void *vram = ss_get_section(b, TAG('V', 'R', 'A', 'M'), &vn);
    {
        size_t vbn = 0;
        const void *vbas = vram ? ss_get_section(b, TAG('V', 'B', 'A', 'S'), &vbn) : NULL;
        uint8_t *vb_now; size_t vsz_now;
        albw_gfx_vram(&vb_now, &vsz_now);
        if (vram && ss_vram_base_check(vbas, vbn, (uint64_t)(uintptr_t)vb_now, why, sizeof why)) goto fail;
    }
    size_t an;
    const void *arena = ss_get_section(b, TAG('A', 'R', 'N', 'A'), &an);
    size_t hn;
    const void *h3 = ss_get_section(b, TAG('H', '3', 'D', 'R'), &hn);
    size_t pn, fn, ln;
    const void *pool = ss_get_section(b, TAG('P', 'O', 'O', 'L'), &pn);
    size_t flr_at = b->rd;
    const void *flr = ss_get_section(b, TAG('F', 'L', 'R', '2'), &fn);
    if (!flr && b->rd == flr_at + 8) {   /* not FLR2 (and not past the end): an older build's FLRG (fraglight_import repairs it) */
        b->rd = flr_at;
        b->err = 0;
        flr = ss_get_section(b, TAG('F', 'L', 'R', 'G'), &fn);
    }
    const void *lsd = ss_get_section(b, TAG('L', 'S', 'I', 'D'), &ln);
    if (!vram || !arena || !h3 || !pool || !flr || !lsd || b->err) FAIL("damaged state");
    uint8_t *vb; size_t vsz;
    albw_gfx_vram(&vb, &vsz);
    const char *bad_size = ss_sizes_check(memn, vn, vsz);
    if (bad_size) FAIL("%s", bad_size);
    if (hn != h3d_ss_state(NULL, 0, 0)) FAIL("damaged state (models)");
    /* the renderer sections' own contents too, while the load can still be refused: their imports run
       after the write-back below, where a bad one could only be fatal (GitHub #119) */
    if (render_pool_check(pool, pn) || fraglight_check(flr, fn) || light_ss_check(lsd, ln))
        FAIL("damaged state (renderer)");
    size_t fs_at = b->rd;
    if (albw_fs_ss_check(b, why, sizeof why) || albw_gfx_ss_check(b, why, sizeof why)) goto fail;
    size_t os_at = b->rd;
    if (albw_os_ss_check(b, why, sizeof why)) goto fail;
    uint32_t was[2];
    for (int i = 0; i < 2; i++) { uint8_t *base; albw_mem_ss_region(i, &base, &was[i]); }
    if (ss_resize_regions(memn, was, albw_mem_ss_resize)) FAIL("memory resize failed");
    /* the freshly booted effect texture blocks, for eft_texture_repair below */
    EftTex *eft[2];
    size_t neft[2];
    for (int i = 0; i < 2; i++) {
        uint8_t *base; uint32_t c;
        albw_mem_ss_region(i, &base, &c);
        eft[i] = eft_texture_scan(base, c < memn[i] ? c : memn[i], &neft[i]);
    }
    /* 2. write back (no way back from here) */
    int eft_fixed = 0;
    for (int i = 0; i < 2; i++) {
        uint8_t *base; uint32_t c;
        albw_mem_ss_region(i, &base, &c);
        memcpy(base, mem[i], memn[i]);
        eft_fixed += eft_texture_repair(base, memn[i], eft[i], neft[i]);
        free(eft[i]);
    }
    if (eft_fixed) fprintf(stderr, "savestate: %d effect texture blocks from an older build repaired\n", eft_fixed);
    memcpy(vb, vram, vsz);
    b->rd = rng_at;
    uint32_t eft_lo = &g_eft_tex_lo ? g_eft_tex_lo : 0, eft_hi = &g_eft_tex_hi ? g_eft_tex_hi : 0;
    for (int i = 0; i < g_nranges; i++) { ss_get_u32(b); memcpy(g_ranges[i].p, ss_peek(b, g_ranges[i].n), g_ranges[i].n); }
    /* the effect texture section is this boot's (states from older builds hold 0 here): keep it for
       the next load's repair */
    if (&g_eft_tex_lo && eft_lo) { g_eft_tex_lo = eft_lo; g_eft_tex_hi = eft_hi; }
    kcl_prism_repair(memn);
    black_shueyes_pmf_repair();
    icefloor_size_repair(memn);
    pmem_arena_restore(arena, an);
    h3d_ss_state((void *)h3, hn, 1);
    if (render_pool_import(pool, pn) || fraglight_import(flr, fn) || light_ss_import(lsd, ln))
        runtime_fatal("savestate: renderer state of slot %d is damaged (the game state is already replaced)", slot + 1);
    b->rd = fs_at;
    albw_fs_ss_load(b);
    romfs_table_repair(memn);
    albw_gfx_ss_load(b);
    b->rd = os_at;
    albw_os_ss_load(b);   /* the other threads are back in their saved waits (still parked) */
    albw_os_ss_main_tls((void *)mtls, albw_os_ss_main_tls_size(), 1);
    if (plat_ss_loaded) plat_ss_loaded();
    albw_ctx_run_on(g_main_alt + MAIN_ALT, main_restore_tramp, NULL);   /* -> do_save's second return */
fail:
    note("Cannot load state %d: %s", slot + 1, why);
    free(g_lb.p);
    memset(&g_lb, 0, sizeof g_lb);
#undef FAIL
}

/* main game thread, end of a frame (plat_end_frame), holding the app core */
void albw_ss_frame_point(void) {
    if (!g_req) return;
    int op = g_req, slot = g_req_slot;
    g_req = 0;
    if (g_ranges_ok < 0) {
        g_ranges_ok = load_ssmap() == 0;
        while (!g_session) g_session = ((uint64_t)rand() << 32 ^ (uint64_t)time(NULL) << 16 ^ (uint64_t)getpid()) | 1;
    }
    if (!g_ranges_ok) { note("Save states unavailable: %s", g_ranges_err); return; }
    if (!g_main_base) { note("Save states unavailable: no main stack bounds"); return; }
    if (!g_main_alt && !(g_main_alt = malloc(MAIN_ALT))) { note("Save states unavailable: out of memory"); return; }
    char why[200];
    host_hold(1);
    if (albw_os_ss_park_all(3000, why, sizeof why)) {
        host_hold(0);
        note("Cannot %s state %d now: %s", op == SS_SAVE ? "save" : "load", slot + 1, why);
        return;
    }
    if (op == SS_SAVE) do_save(slot);
    else do_load(slot);
    albw_os_ss_release_all();
    host_hold(0);
}

/* Resuming a state whose albw_ss_frame_point had a different stack frame (states saved by the
 * short-lived build of 160ap's first attempt, 2026-11-19 21:00-21:15, frame 0x209C instead of
 * 0x21DC): ss_convert.c maps the return address after do_save / do_load to albw_ss_fp_tail, which
 * does what albw_ss_frame_point does after that call, then unwinds the OLD frame (size in
 * g_ss_fp_tail_frame, set by the converter; savestate.c data is not part of a state) and returns
 * to its caller (plat_end_frame). Prologue of both versions: push ebp, ebx, edi, esi; sub F, esp. */
uint32_t g_ss_fp_tail_frame;
void albw_ss_fp_tail_work(void) {
    albw_os_ss_release_all();
    host_hold(0);
}
#if defined(__i386__)   /* only i386 states had that frame (ss_convert.c frame_point_tail) */
__asm__(".text\n.globl albw_ss_fp_tail\n.type albw_ss_fp_tail, @function\nalbw_ss_fp_tail:\n"
        "    call albw_ss_fp_tail_work\n"
        "    addl g_ss_fp_tail_frame, %esp\n"
        "    popl %esi\n    popl %edi\n    popl %ebx\n    popl %ebp\n    ret\n"
        ".size albw_ss_fp_tail, .-albw_ss_fp_tail\n");
#endif

void albw_ss_request(int op, int slot) {
    if (slot < 0 || slot >= SS_SLOTS) return;
    pthread_mutex_lock(&g_reg_m);
    int overflowed = g_ranges_overflow;
    pthread_mutex_unlock(&g_reg_m);
    if (overflowed) {
        note("Cannot %s state %d: range table overflow (%d dropped, limit %d)",
             op == SS_SAVE ? "save" : "load", slot + 1, overflowed, SS_MAX_RANGES);
        return;
    }
    ss_state_dir();   /* named here, before the request runs inside do_save / do_load */
    g_req_slot = slot;
    g_req = op;
}

int albw_ss_slot_info(int slot, char *buf, size_t n) {
    char path[4200];
    if (slot_path(slot, path, sizeof path)) { snprintf(buf, n, "folder name too long"); return 0; }
    FILE *f = fopen(path, "rb");
    FileHdr h;
    if (!f || fread(&h, sizeof h, 1, f) != 1 || memcmp(h.magic, "ALBWSTA1", 8)) {
        if (f) fclose(f);
        snprintf(buf, n, "empty");
        return 0;
    }
    fclose(f);
    struct tm tm;
    time_t w = (time_t)h.when;
    const char *older = g_exe[0] && h.build != build_hash() ? " (older build)" : "";
    if (!localtime_r(&w, &tm)) snprintf(buf, n, "unknown date%s", older);   /* a time the C library cannot map */
    else snprintf(buf, n, "%04d-%02d-%02d %02d:%02d%s", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                  tm.tm_min, older);
    return 1;
}

int albw_ss_slot_path(int slot, char *buf, size_t n) {
    if (slot < 0 || slot >= SS_SLOTS || !buf || !n) return -1;
    return slot_path(slot, buf, n);   /* -1: the name does not fit (no cut name) */
}

const char *albw_ss_note(void) { return g_note; }
uint32_t albw_ss_note_seq(void) { return g_note_seq; }
