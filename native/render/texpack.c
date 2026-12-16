/* Replacement textures (see texpack.h). Nothing here lists a directory: the file name is built from what the
 * game uploads (size, format, hash), so it only needs fopen and works with the Windows loader's libc shims. */
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#ifndef ALBW_WINDOWS
#include <dirent.h>
#endif
#include "cityhash.h"
#include "texpack.h"
#ifdef ALBW_ANDROID
#include <unistd.h>
extern int albw_prepare_textures(void);
extern int albw_open_texture(const char *name);
static int g_tree_files;
#endif

#define STBI_ASSERT(x) ((void)0)   /* assert() would need __assert_fail, which the Windows loader does not provide */
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#include "stb_image.h"

static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
/* ALBW_TEXPACK_LOG=1 also reports what the lookups cost (hash of the game's bytes, file read, PNG decode) */
static double st_hash, st_read, st_dec, st_worst;
static long st_n, st_hits, st_miss, st_seenmiss, st_bytes_hashed, st_bytes_png, st_bytes_rgba;
static int g_init, g_on, g_flip = 1, g_log;
static long g_maxpx;   /* ALBW_TEXPACK_MAX (0: off), read once in init() */
/* g_seen and the st_ counters are shared by texpack_load (caller's thread) and the async worker */
static pthread_mutex_t g_seen_mx = PTHREAD_MUTEX_INITIALIZER;
static char g_dir[3][1500];   /* folders to look in, first match wins */
static int g_ndir;

/* hashes already looked up: 1 = found a file, 2 = none (so a texture uploaded again does not hit the disk) */
static struct { uint64_t hash; uint8_t state; } *g_seen;
static size_t g_seen_cap, g_seen_n;

static int file_exists(const char *p) {
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}
static int dir_exists(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}
/* replacement images (tex1_*) directly in dir; -1 = cannot tell (the Windows loader lists no folders) */
static long count_tex_files(const char *dir) {
#ifndef ALBW_WINDOWS
    DIR *dp = opendir(dir);
    if (!dp) return 0;
    long n = 0;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL)
        if (!strncmp(de->d_name, "tex1_", 5)) n++;
    closedir(dp);
    return n;
#else
    (void)dir;
    return -1;
#endif
}
static int try_dir(const char *base, const char *sub) {
    char probe[1700];
    snprintf(probe, sizeof probe, "%s%s%s/pack.json", base, sub[0] ? "/" : "", sub);
    if (!file_exists(probe)) return 0;
    snprintf(g_dir[g_ndir++], sizeof g_dir[0], "%s%s%s", base, sub[0] ? "/" : "", sub);
    return 1;
}
static char *slurp(const char *path, size_t *n, size_t max_bytes) {
    FILE *f;
#ifdef ALBW_ANDROID
    if (g_tree_files > 0) {
        const char *leaf = strrchr(path, '/');
        int fd = albw_open_texture(leaf ? leaf + 1 : path);
        if (fd < 0) return NULL;
        f = fdopen(fd, "rb");
        if (!f) close(fd);
    } else
#endif
    f = fopen(path, "rb");
    if (!f) return NULL;
    long sz = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) {
        /* not seekable (Android: a document provider may hand over a pipe): read to EOF, same cap */
        size_t cap = 0, len = 0;
        char *b = NULL;
        for (;;) {
            if (len == cap) {
                size_t nc = cap ? cap * 2 : 65536;
                if (nc > max_bytes + 1) nc = max_bytes + 1;   /* one byte over: "too big" */
                char *nb = nc > cap ? (char *)realloc(b, nc) : NULL;
                if (!nb) { free(b); b = NULL; break; }
                b = nb, cap = nc;
            }
            size_t got = fread(b + len, 1, cap - len, f);
            len += got;
            if (len > max_bytes || (got == 0 && ferror(f))) { free(b); b = NULL; break; }
            if (got == 0) break;
        }
        fclose(f);
        if (!b || !len) { free(b); return NULL; }
        *n = len;
        return b;
    }
    if (sz <= 0 || (uint64_t)sz > (uint64_t)max_bytes) { fclose(f); return NULL; }
    char *b = (char *)malloc((size_t)sz);
    if (b && fread(b, 1, (size_t)sz, f) != (size_t)sz) { free(b); b = NULL; }
    fclose(f);
    if (b) *n = (size_t)sz;
    return b;
}
static int json_flag(const char *js, const char *key, int dflt) {   /* "key": true|false */
    const char *p = strstr(js, key);
    if (!p) return dflt;
    p = strchr(p, ':');
    if (!p) return dflt;
    while (*++p == ' ' || *p == '\t');
    return !strncmp(p, "true", 4) ? 1 : !strncmp(p, "false", 5) ? 0 : dflt;
}

static void init(void) {
    g_init = 1;
    g_log = getenv("ALBW_TEXPACK_LOG") != NULL;
    { const char *e = getenv("ALBW_TEXPACK_MAX"); g_maxpx = e ? atol(e) : 0; }
    const char *env = getenv("ALBW_TEXTURE_PACK");
    char base[1100] = "";
    if (env && *env) snprintf(base, sizeof base, "%s", env);
    else {
        const char *xdg = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
        if (xdg && *xdg) snprintf(base, sizeof base, "%s/albw-port/texture-pack", xdg);
        else if (home) snprintf(base, sizeof base, "%s/.local/share/albw-port/texture-pack", home);
    }
#ifdef ALBW_ANDROID
    if ((!env || !*env) && (g_tree_files = albw_prepare_textures()) > 0) {
        snprintf(g_dir[g_ndir++], sizeof g_dir[0], "Azahar");
        goto read_manifest;
    }
#endif
    if (!base[0]) return;
    size_t bl = strlen(base);
    while (bl > 1 && (base[bl - 1] == '/' || base[bl - 1] == '\\')) base[--bl] = 0;
    /* where the PNGs may be: the folder itself or the places a pack zip puts them (the folder with pack.json
       is the one that counts; the title id folder name is the game's: 00040000000EC300 for the US game) */
    static const char *const ids[] = {"00040000000EC300", "00040000000EC400", "00040000000EBF00", "00040000000EC200", NULL};
    char sub[300];
    try_dir(base, "");
    for (int i = 0; ids[i] && g_ndir < 3; i++) {
        snprintf(sub, sizeof sub, "user/load/textures/%s", ids[i]);   if (try_dir(base, sub)) break;
        snprintf(sub, sizeof sub, "load/textures/%s", ids[i]);        if (try_dir(base, sub)) break;
        snprintf(sub, sizeof sub, "textures/%s", ids[i]);             if (try_dir(base, sub)) break;
        snprintf(sub, sizeof sub, "%s", ids[i]);                      if (try_dir(base, sub)) break;
    }
    if (!g_ndir) {   /* no pack.json anywhere: still use the folder itself if texture files are there (GitHub #121) */
        long n = dir_exists(base) ? count_tex_files(base) : 0;
        if (!n) {
            fprintf(stderr, "texpack: no texture pack: %s %s (looked for pack.json in it and in its "
                            "[user/][load/]textures/<title id> folders, and for tex1_ files in it)\n",
                    base, dir_exists(base) ? "holds no replacement textures" : "does not exist");
            return;
        }
        snprintf(g_dir[g_ndir++], sizeof g_dir[0], "%s", base);
    }
#ifdef ALBW_ANDROID
read_manifest:
#endif
    for (int i = 0; i < g_ndir; i++) {
        char pj[1700];
        size_t n = 0;
        snprintf(pj, sizeof pj, "%s/pack.json", g_dir[i]);
        char *js = slurp(pj, &n, 1u << 20);
        if (js) {
            char *z = (char *)realloc(js, n + 1);
            if (z) { js = z; js[n] = 0; }
            if (!json_flag(js, "\"use_new_hash\"", 0))
                fprintf(stderr, "texpack: %s uses the old Citra hash (decoded pixels); only packs with \"use_new_hash\": true are supported\n", g_dir[i]);
            else { g_flip = json_flag(js, "\"flip_png_files\"", 1); g_on = 1; }
            free(js);
        } else g_on = 1;   /* a bare folder of tex1_ files: Azahar's defaults (new hash) */
    }
    if (g_on) {
#ifdef ALBW_ANDROID
        long n = g_tree_files > 0 ? g_tree_files : count_tex_files(g_dir[0]);
#else
        long n = count_tex_files(g_dir[0]);
#endif
        if (n >= 0) fprintf(stderr, "texpack: replacement textures from %s (%ld files, flip %d)\n", g_dir[0], n, g_flip);
        else fprintf(stderr, "texpack: replacement textures from %s (flip %d)\n", g_dir[0], g_flip);
    }
}

static uint8_t seen_get(uint64_t h) {
    if (!g_seen_cap) return 0;
    for (size_t i = (size_t)(h * 0x9E3779B97F4A7C15ull >> 20) & (g_seen_cap - 1);; i = (i + 1) & (g_seen_cap - 1)) {
        if (!g_seen[i].state) return 0;
        if (g_seen[i].hash == h) return g_seen[i].state;
    }
}
static void seen_put(uint64_t h, uint8_t st) {
    if (g_seen_cap >= ((size_t)1 << 20) && g_seen_n * 2 >= g_seen_cap) {   /* textures the game changes every frame make a new hash each time: start over rather than grow without end */
        memset(g_seen, 0, g_seen_cap * sizeof *g_seen);
        g_seen_n = 0;
    }
    if (g_seen_n * 2 >= g_seen_cap) {
        size_t oc = g_seen_cap, nc = oc ? oc * 2 : 4096;
        __typeof__(g_seen) next = (__typeof__(g_seen))calloc(nc, sizeof *g_seen);
        if (!next) {   /* out of memory: forget what the table holds (lookups only repeat) rather than grow */
            if (!g_seen || !g_seen_cap) return;   /* no table at all: this hash is simply not remembered */
            memset(g_seen, 0, g_seen_cap * sizeof *g_seen);
            g_seen_n = 0;
        } else {
            __typeof__(g_seen) old = g_seen;
            g_seen = next;
            g_seen_cap = nc;
            g_seen_n = 0;
            /* at most oc / 2 entries into a table of 2 * oc: these inserts never grow it again */
            for (size_t i = 0; i < oc; i++) if (old[i].state) seen_put(old[i].hash, old[i].state);
            free(old);
        }
    }
    size_t i = (size_t)(h * 0x9E3779B97F4A7C15ull >> 20) & (g_seen_cap - 1);
    while (g_seen[i].state && g_seen[i].hash != h) i = (i + 1) & (g_seen_cap - 1);
    if (!g_seen[i].state) g_seen_n++;
    g_seen[i].hash = h;
    g_seen[i].state = st;
}

int texpack_active(void) {
    if (!g_init) init();
    return g_on;
}

/* the lookup of a texture whose raw bytes hash to `hash` (any thread: g_seen and the counters under g_seen_mx;
   the folders and flags are set once by init(), before the worker exists) */
static uint8_t *lookup_hashed(int fmt, int w, int h, uint64_t hash, size_t rawsize, double t0, double t1, int *ow, int *oh) {
    pthread_mutex_lock(&g_seen_mx);
    st_n++; st_hash += t1 - t0; st_bytes_hashed += (long)rawsize;
    if (seen_get(hash) == 2) { st_seenmiss++; pthread_mutex_unlock(&g_seen_mx); return NULL; }
    pthread_mutex_unlock(&g_seen_mx);
    char path[1800];
    size_t n = 0;
    char *png = NULL;
    for (int i = 0; i < g_ndir && !png; i++) {
        snprintf(path, sizeof path, "%s/tex1_%dx%d_%016llX_%d_mip0.png", g_dir[i], w, h, (unsigned long long)hash, fmt);
        png = slurp(path, &n, 64u << 20);
    }
    double t2 = g_log ? now_ms() : 0;
    if (g_log) fprintf(stderr, "texpack: %dx%d fmt %d hash %016llX %s\n", w, h, fmt, (unsigned long long)hash, png ? "FOUND" : "none");
    pthread_mutex_lock(&g_seen_mx);
    st_read += t2 - t1;
    if (!png) { st_miss++; seen_put(hash, 2); pthread_mutex_unlock(&g_seen_mx); return NULL; }
    st_bytes_png += (long)n;
    pthread_mutex_unlock(&g_seen_mx);
    int iw = 0, ih = 0, icomp = 0;
    if (n > (size_t)INT_MAX || !stbi_info_from_memory((const stbi_uc *)png, (int)n, &iw, &ih, &icomp) ||
        iw <= 0 || ih <= 0 || iw > 8192 || ih > 8192 || (uint64_t)iw * (uint64_t)ih > 67108864ull) {
        fprintf(stderr, "texpack: rejecting %s (%dx%d, %zu bytes)\n", path, iw, ih, n);
        free(png);
        pthread_mutex_lock(&g_seen_mx);
        seen_put(hash, 2);
        pthread_mutex_unlock(&g_seen_mx);
        return NULL;
    }
    int cw = 0, ch = 0, comp = 0;
    uint8_t *px = stbi_load_from_memory((const uint8_t *)png, (int)n, &cw, &ch, &comp, 4);
    const char *why = px ? NULL : stbi_failure_reason();
    free(png);
    if (g_log) {
        double t3 = now_ms(), cost = t3 - t0;
        pthread_mutex_lock(&g_seen_mx);
        st_dec += t3 - t2; st_hits++; st_bytes_rgba += (long)cw * ch * 4;
        if (cost > st_worst) st_worst = cost;
        fprintf(stderr, "texpack: load %dx%d %.1f ms (hash %.1f, read %.1f, png decode %.1f); so far: %ld lookups, %ld files loaded, "
                "%ld hash-only misses, %ld new misses; hash %.0f ms (%ld KB), read %.0f ms, decode %.0f ms, worst %.1f ms, png %ld KB, rgba %ld MB\n",
                cw, ch, cost, t1 - t0, t2 - t1, t3 - t2, st_n, st_hits, st_seenmiss, st_miss, st_hash, st_bytes_hashed >> 10, st_read, st_dec, st_worst,
                st_bytes_png >> 10, st_bytes_rgba >> 20);
        pthread_mutex_unlock(&g_seen_mx);
    }
    if (!px || cw < 1 || ch < 1) {
        fprintf(stderr, "texpack: cannot read %s: %s\n", path, why ? why : "empty image");
        if (px) stbi_image_free(px);
        pthread_mutex_lock(&g_seen_mx);
        seen_put(hash, 2);
        pthread_mutex_unlock(&g_seen_mx);
        return NULL;
    }
    pthread_mutex_lock(&g_seen_mx);
    seen_put(hash, 1);
    pthread_mutex_unlock(&g_seen_mx);
    /* a PNG's rows run top to bottom, GL's bottom to top: flip_png_files (Azahar's option; true for this port's
       target pack, checked against the title screen logo) means the rows have to be flipped to get GL order */
    if (g_flip) {
        for (int y = 0; y < ch / 2; y++) {
            uint8_t *a = px + (size_t)y * cw * 4, *b = px + (size_t)(ch - 1 - y) * cw * 4;
            for (int x = 0; x < cw * 4; x++) { uint8_t t = a[x]; a[x] = b[x]; b[x] = t; }
        }
    }
    /* ALBW_TEXPACK_MAX=<pixels>: shrink replacement textures whose width or height is above that by 2x box filters
       (1024 / 2048 for GPUs with little memory: a 4K pack is about 1.9 GB of video memory at full size). Off by default. */
    while (g_maxpx >= 16 && (cw > g_maxpx || ch > g_maxpx) && cw >= 2 && ch >= 2) {
        int nw = cw / 2, nh = ch / 2;
        uint8_t *q = (uint8_t *)malloc((size_t)nw * nh * 4);
        if (!q) break;
        for (int y = 0; y < nh; y++)
            for (int x = 0; x < nw; x++)
                for (int c = 0; c < 4; c++) {
                    const uint8_t *r0 = px + ((size_t)(2 * y) * cw + 2 * x) * 4 + c, *r1 = r0 + (size_t)cw * 4;
                    q[((size_t)y * nw + x) * 4 + c] = (uint8_t)((r0[0] + r0[4] + r1[0] + r1[4] + 2) / 4);
                }
        free(px);
        px = q; cw = nw; ch = nh;
    }
    *ow = cw;
    *oh = ch;
    return px;   /* stbi_image_free == free */
}

uint8_t *texpack_load(int fmt, int w, int h, const void *raw, size_t rawsize, int *ow, int *oh) {
    if (!g_init) init();
    if (!g_on) return NULL;
    double t0 = g_log ? now_ms() : 0;
    uint64_t hash = city_hash64(raw, rawsize);
    double t1 = g_log ? now_ms() : 0;
    return lookup_hashed(fmt, w, h, hash, rawsize, t0, t1, ow, oh);
}

/* ================================================================== asynchronous lookups (texpack.h, T2-4)
 * One worker thread, a bounded FIFO of requests (each with its own copy of the game's bytes) and a bounded FIFO
 * of finished replacements. Everything below is under g_qm. The worker holds back (does not start the next
 * lookup) while the finished results are over their cap, so an unpolled backlog cannot grow without end. */
#define JOB_CAP 256                    /* queued lookups */
#define JOB_BYTES ((size_t)64 << 20)   /* bytes copied into queued lookups */
#define RES_CAP 32                     /* finished, unpolled replacements */
#define RES_BYTES ((size_t)256 << 20)  /* their RGBA bytes (one 4K texture is 64 MiB) */

typedef struct TpJob {
    struct TpJob *next;
    int fmt, w, h;
    uint64_t tag;
    uint32_t seq;
    size_t n;
    uint8_t data[];
} TpJob;
typedef struct TpRes {
    struct TpRes *next;
    TexpackResult r;
    size_t bytes;
} TpRes;

static pthread_mutex_t g_qm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_wcv = PTHREAD_COND_INITIALIZER;      /* worker: a job, room for a result, unpause, stop */
static pthread_cond_t g_idle_cv = PTHREAD_COND_INITIALIZER;  /* texpack_quiesce / shutdown: the worker progressed */
static TpJob *g_jh, *g_jt;
static int g_jn;
static size_t g_jbytes;
static TpRes *g_rh, *g_rt;
static int g_rn;
static size_t g_rbytes;
static int g_busy, g_rwait, g_stop, g_paused, g_started, g_exited, g_shut, g_atexit;
static int g_async = -1;   /* ALBW_NO_ASYNC_TEXPACK unset (decided once) */
static pthread_t g_thr;

static int res_full(void) { return g_rn >= RES_CAP || (g_rn > 0 && g_rbytes >= RES_BYTES); }

/* perf metrics (docs/specs/SPEC-perf-metrics.md 4.3): microseconds the worker spent in lookup_hashed, a 32-bit
 * relaxed atomic counter (wraps; perf.c takes unsigned deltas per present). The synchronous texpack_load,
 * which also calls lookup_hashed, is timed by render.c's texpack_sync scope instead. */
static uint32_t g_worker_us;
uint32_t albw_texpack_worker_us(void) { return __atomic_load_n(&g_worker_us, __ATOMIC_RELAXED); }

static void *tp_worker(void *arg) {
    (void)arg;
    pthread_mutex_lock(&g_qm);
    for (;;) {
        while (!g_stop && (g_paused || !g_jh || res_full())) pthread_cond_wait(&g_wcv, &g_qm);
        if (g_stop) break;
        TpJob *j = g_jh;
        g_jh = j->next;
        if (!g_jh) g_jt = NULL;
        g_jn--;
        g_jbytes -= j->n;
        g_busy = 1;
        pthread_mutex_unlock(&g_qm);

        double t0 = g_log ? now_ms() : 0;
        uint64_t hash = city_hash64(j->data, j->n);
        double t1 = g_log ? now_ms() : 0;
        int cw = 0, ch = 0;
        double tw = now_ms();
        uint8_t *px = lookup_hashed(j->fmt, j->w, j->h, hash, j->n, t0, t1, &cw, &ch);
        tw = now_ms() - tw;   /* perf: the worker's lookup (parallel work, never a main-thread cause) */
        __atomic_fetch_add(&g_worker_us, tw > 0 ? (uint32_t)(tw * 1000.0) : 0u, __ATOMIC_RELAXED);
        TpRes *res = NULL;
        if (px) {
            res = (TpRes *)malloc(sizeof *res);
            if (res) {
                res->next = NULL;
                res->r.tag = j->tag;
                res->r.seq = j->seq;
                res->r.w = cw;
                res->r.h = ch;
                res->r.rgba = px;
                res->bytes = (size_t)cw * (size_t)ch * 4;
            } else free(px);
        }
        free(j);

        pthread_mutex_lock(&g_qm);
        if (res) {
            if (res->bytes > RES_BYTES) {
                static int warned;
                if (!warned++) fprintf(stderr, "texpack: result too large (%zu > %zu bytes); dropping\n", res->bytes, RES_BYTES);
                free(res->r.rgba);
                free(res);
                res = NULL;
            } else if (!g_stop && (g_rn >= RES_CAP || res->bytes > RES_BYTES - g_rbytes)) {
                g_rwait = 1;
                g_busy = 0;
                pthread_cond_broadcast(&g_idle_cv);
                while (!g_stop && (g_rn >= RES_CAP || res->bytes > RES_BYTES - g_rbytes)) pthread_cond_wait(&g_wcv, &g_qm);
                g_rwait = 0;
            }
        }
        g_busy = 0;
        if (res) {
            if (g_stop) { free(res->r.rgba); free(res); }
            else {
                if (g_rt) g_rt->next = res; else g_rh = res;
                g_rt = res;
                g_rn++;
                g_rbytes += res->bytes;
            }
        }
        pthread_cond_broadcast(&g_idle_cv);
    }
    g_busy = 0;
    g_exited = 1;
    pthread_cond_broadcast(&g_idle_cv);
    pthread_mutex_unlock(&g_qm);
    return NULL;
}

static void tp_atexit(void);

int texpack_async_enabled(void) {
    if (!g_init) init();
    if (!g_on) return 0;
    if (g_async < 0) g_async = getenv("ALBW_NO_ASYNC_TEXPACK") == NULL;
    return g_async && !__atomic_load_n(&g_shut, __ATOMIC_ACQUIRE);
}

int texpack_request(int fmt, int w, int h, const void *raw, size_t rawsize, uint64_t tag, uint32_t seq) {
    if (!raw || !rawsize || rawsize > JOB_BYTES || !texpack_async_enabled()) return TEXPACK_SYNC;
    TpJob *j = (TpJob *)malloc(sizeof *j + rawsize);
    if (!j) return TEXPACK_SYNC;
    memcpy(j->data, raw, rawsize);   /* the snapshot: the game may rewrite or free its memory once we return */
    j->next = NULL;
    j->fmt = fmt; j->w = w; j->h = h;
    j->tag = tag; j->seq = seq;
    j->n = rawsize;
    pthread_mutex_lock(&g_qm);
    if (g_shut || g_jn >= JOB_CAP || rawsize > JOB_BYTES - g_jbytes) {
        pthread_mutex_unlock(&g_qm);
        free(j);
        return TEXPACK_SYNC;
    }
    if (!g_started) {
        g_stop = g_exited = 0;
        if (pthread_create(&g_thr, NULL, tp_worker, NULL) != 0) {
            fprintf(stderr, "texpack: no worker thread; loading replacement textures synchronously\n");
            g_async = 0;
            pthread_mutex_unlock(&g_qm);
            free(j);
            return TEXPACK_SYNC;
        }
        g_started = 1;
        if (!g_atexit) { g_atexit = 1; atexit(tp_atexit); }
    }
    if (g_jt) g_jt->next = j; else g_jh = j;
    g_jt = j;
    g_jn++;
    g_jbytes += rawsize;
    pthread_cond_signal(&g_wcv);
    pthread_mutex_unlock(&g_qm);
    return TEXPACK_QUEUED;
}

int texpack_poll(TexpackResult *out) {
    if (!out) return 0;
    pthread_mutex_lock(&g_qm);
    TpRes *res = g_rh;
    if (res) {
        g_rh = res->next;
        if (!g_rh) g_rt = NULL;
        g_rn--;
        g_rbytes -= res->bytes;
        pthread_cond_signal(&g_wcv);
    }
    pthread_mutex_unlock(&g_qm);
    if (!res) return 0;
    *out = res->r;
    free(res);
    return 1;
}

int texpack_pending(void) {
    pthread_mutex_lock(&g_qm);
    int n = g_jn + g_busy + g_rn;
    pthread_mutex_unlock(&g_qm);
    return n;
}

void texpack_quiesce(void) {
    pthread_mutex_lock(&g_qm);
    /* until the worker is idle and can run nothing more (held, out of result room, or nothing queued) */
    while (g_started && !g_exited && !g_rwait && (g_busy || (g_jh && !g_paused && !res_full()))) pthread_cond_wait(&g_idle_cv, &g_qm);
    pthread_mutex_unlock(&g_qm);
}

void texpack_async_pause(int on) {
    pthread_mutex_lock(&g_qm);
    g_paused = on != 0;
    pthread_cond_broadcast(&g_wcv);
    pthread_mutex_unlock(&g_qm);
}

/* bounded: at exit wait at most ~0.5 s for a lookup in progress (a huge PNG decode) rather than hang the exit */
static void tp_stop(int bounded) {
    pthread_mutex_lock(&g_qm);
    __atomic_store_n(&g_shut, 1, __ATOMIC_RELEASE);
    g_stop = 1;
    pthread_cond_broadcast(&g_wcv);
    int started = g_started;
    if (started && bounded) {
        struct timespec dl;
        clock_gettime(CLOCK_REALTIME, &dl);
        dl.tv_nsec += 500000000L;
        if (dl.tv_nsec >= 1000000000L) { dl.tv_sec++; dl.tv_nsec -= 1000000000L; }
        while (!g_exited)
            if (pthread_cond_timedwait(&g_idle_cv, &g_qm, &dl) == ETIMEDOUT) break;
    }
    int join = started && (g_exited || !bounded);
    while (g_jh) { TpJob *j = g_jh; g_jh = j->next; free(j); }
    g_jt = NULL; g_jn = 0; g_jbytes = 0;
    while (g_rh) { TpRes *r = g_rh; g_rh = r->next; free(r->r.rgba); free(r); }
    g_rt = NULL; g_rn = 0; g_rbytes = 0;
    if (join) g_started = 0;
    pthread_mutex_unlock(&g_qm);
    if (join) pthread_join(g_thr, NULL);
}

void texpack_shutdown(void) { tp_stop(0); }
void texpack_shutdown_bounded(void) { tp_stop(1); }
static void tp_atexit(void) { tp_stop(1); }
