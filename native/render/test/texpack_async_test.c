/* Headless unit test of the asynchronous texture-pack worker (texpack.c, T2-4) against a real pack folder:
 * a pack.json and tex1_ PNGs this test writes (stored-deflate PNG encoder below) into a temporary directory.
 *   - texpack_load (synchronous) finds and decodes a replacement
 *   - texpack_request snapshots the caller's bytes (the buffer is overwritten and freed at once) and the result
 *     comes back through texpack_poll with its tag / seq; a miss never does
 *   - texpack_async_pause / texpack_quiesce / texpack_pending; FIFO order
 *   - bounded queues: the 257th queued lookup answers TEXPACK_SYNC; at most 32 unpolled results are held
 *   - texpack_shutdown drops queued work, joins the worker, later requests answer TEXPACK_SYNC
 *   - ALBW_NO_ASYNC_TEXPACK=1 and "no pack" (forked children: texpack reads its environment once)
 * Build: clang -m32|-m64 -std=gnu11 -Wall -Wextra -Werror native/render/texpack.c native/render/cityhash.c
 *        native/render/test/texpack_async_test.c -lm -lpthread
 */
#define _GNU_SOURCE
#include "../cityhash.h"
#include "../texpack.h"

#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_failures;
#define CHECK(cond)                                                                           \
    do {                                                                                      \
        if (!(cond)) {                                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                   \
            g_failures++;                                                                     \
        }                                                                                     \
    } while (0)

/* ================================================================== a minimal PNG writer (RGBA8, stored deflate) */

static uint32_t crc_table[256];
static void crc_init(void) {
    for (uint32_t n = 0; n < 256; n++) {
        uint32_t c = n;
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crc_table[n] = c;
    }
}
static uint32_t crc_update(uint32_t c, const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) c = crc_table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c;
}
static void put_be32(FILE *f, uint32_t v) {
    uint8_t b[4] = {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
    fwrite(b, 1, 4, f);
}
static void chunk(FILE *f, const char *type, const uint8_t *data, uint32_t n) {
    put_be32(f, n);
    fwrite(type, 1, 4, f);
    if (n) fwrite(data, 1, n, f);
    uint32_t c = crc_update(0xFFFFFFFFu, (const uint8_t *)type, 4);
    c = crc_update(c, data, n);
    put_be32(f, c ^ 0xFFFFFFFFu);
}
/* rgba: w x h, rows top first (PNG order) */
static int write_png(const char *path, const uint8_t *rgba, int w, int h) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    fwrite(sig, 1, 8, f);
    uint8_t ihdr[13] = {(uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w,
                        (uint8_t)(h >> 24), (uint8_t)(h >> 16), (uint8_t)(h >> 8), (uint8_t)h, 8, 6, 0, 0, 0};
    chunk(f, "IHDR", ihdr, 13);
    size_t raw_n = (size_t)h * (1 + (size_t)w * 4);   /* filter byte 0 + row */
    uint8_t *raw = malloc(raw_n);
    for (int y = 0; y < h; y++) {
        raw[(size_t)y * (1 + (size_t)w * 4)] = 0;
        memcpy(raw + (size_t)y * (1 + (size_t)w * 4) + 1, rgba + (size_t)y * w * 4, (size_t)w * 4);
    }
    /* zlib: header, one stored block per 65535 bytes, adler32 */
    size_t nblk = (raw_n + 65534) / 65535;
    size_t z_n = 2 + raw_n + nblk * 5 + 4;
    uint8_t *z = malloc(z_n), *q = z;
    *q++ = 0x78; *q++ = 0x01;
    for (size_t off = 0; off < raw_n; off += 65535) {
        size_t len = raw_n - off < 65535 ? raw_n - off : 65535;
        *q++ = off + len == raw_n ? 1 : 0;
        *q++ = (uint8_t)len; *q++ = (uint8_t)(len >> 8);
        *q++ = (uint8_t)~len; *q++ = (uint8_t)(~len >> 8);
        memcpy(q, raw + off, len);
        q += len;
    }
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < raw_n; i++) { a = (a + raw[i]) % 65521; b = (b + a) % 65521; }
    uint32_t ad = b << 16 | a;
    *q++ = (uint8_t)(ad >> 24); *q++ = (uint8_t)(ad >> 16); *q++ = (uint8_t)(ad >> 8); *q++ = (uint8_t)ad;
    chunk(f, "IDAT", z, (uint32_t)(q - z));
    chunk(f, "IEND", NULL, 0);
    free(raw);
    free(z);
    return fclose(f) == 0;
}

/* ================================================================== fixtures */

#define RAW_N (16 * 16 * 4)   /* a 16x16 RGBA8 texture's level 0 (PICA format 0) */
#define NHIT 300              /* textures with a replacement in the pack */
static char g_dir[512];
static uint8_t g_png[NHIT][4 * 2 * 4];   /* replacement k: 4x2, top row first */

static void raw_bytes(int k, uint8_t *out) {
    for (int i = 0; i < RAW_N; i++) out[i] = (uint8_t)(k * 31 + i * 7 + (i >> 8));
    out[0] = (uint8_t)k;   /* unique for every k */
    out[1] = (uint8_t)(k >> 8);
}
static void png_pixels(int k, uint8_t *out) {
    for (int i = 0; i < 4 * 2 * 4; i++) out[i] = (uint8_t)(k * 11 + i * 3 + 1);
}
static void make_pack(void) {
    snprintf(g_dir, sizeof g_dir, "/tmp/albw_texpack_test_XXXXXX");
    if (!mkdtemp(g_dir)) { perror("mkdtemp"); exit(2); }
    char p[700];
    snprintf(p, sizeof p, "%s/pack.json", g_dir);
    FILE *f = fopen(p, "w");
    fputs("{ \"use_new_hash\": true, \"flip_png_files\": false }\n", f);
    fclose(f);
    uint8_t raw[RAW_N];
    for (int k = 0; k < NHIT; k++) {
        raw_bytes(k, raw);
        png_pixels(k, g_png[k]);
        snprintf(p, sizeof p, "%s/tex1_16x16_%016llX_0_mip0.png", g_dir, (unsigned long long)city_hash64(raw, RAW_N));
        if (!write_png(p, g_png[k], 4, 2)) { fprintf(stderr, "cannot write %s\n", p); exit(2); }
    }
}
static void remove_pack(void) {
    char cmd[700];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", g_dir);
    if (system(cmd) != 0) fprintf(stderr, "warning: could not remove %s\n", g_dir);
}
/* the decoded replacement equals replacement k (flip_png_files false: rows as in the PNG) */
static int pixels_ok(int k, const uint8_t *rgba, int w, int h) {
    return w == 4 && h == 2 && rgba && !memcmp(rgba, g_png[k], sizeof g_png[k]);
}
static int request_k(int k, uint64_t tag, uint32_t seq) {
    uint8_t *raw = malloc(RAW_N);
    raw_bytes(k, raw);
    int r = texpack_request(0, 16, 16, raw, RAW_N, tag, seq);
    memset(raw, 0xEE, RAW_N);   /* the game rewrites / frees its memory right away */
    free(raw);
    return r;
}

/* ================================================================== tests */

static void test_sync_load(void) {
    uint8_t raw[RAW_N];
    raw_bytes(3, raw);
    int w = 0, h = 0;
    uint8_t *px = texpack_load(0, 16, 16, raw, RAW_N, &w, &h);
    CHECK(pixels_ok(3, px, w, h));
    free(px);
    raw[0] ^= 1;   /* no such file */
    CHECK(texpack_load(0, 16, 16, raw, RAW_N, &w, &h) == NULL);
}

static void test_async_snapshot_and_poll(void) {
    CHECK(texpack_async_enabled() == 1);
    CHECK(request_k(5, 77, 9) == TEXPACK_QUEUED);
    texpack_quiesce();
    TexpackResult r;
    CHECK(texpack_poll(&r) == 1);
    CHECK(r.tag == 77 && r.seq == 9);
    CHECK(pixels_ok(5, r.rgba, r.w, r.h));
    free(r.rgba);
    CHECK(texpack_poll(&r) == 0);

    /* a miss produces no result */
    uint8_t raw[RAW_N];
    raw_bytes(NHIT + 50, raw);
    CHECK(texpack_request(0, 16, 16, raw, RAW_N, 1, 1) == TEXPACK_QUEUED);
    texpack_quiesce();
    CHECK(texpack_poll(&r) == 0);
    CHECK(texpack_pending() == 0);

    /* bad arguments are not queued */
    CHECK(texpack_request(0, 16, 16, NULL, RAW_N, 1, 1) == TEXPACK_SYNC);
    CHECK(texpack_request(0, 16, 16, raw, 0, 1, 1) == TEXPACK_SYNC);
    CHECK(texpack_poll(NULL) == 0);
}

static void test_pause_fifo(void) {
    texpack_async_pause(1);
    for (int k = 0; k < 3; k++) CHECK(request_k(10 + k, (uint64_t)(100 + k), (uint32_t)k + 1) == TEXPACK_QUEUED);
    texpack_quiesce();   /* held: returns at once */
    CHECK(texpack_pending() == 3);
    TexpackResult r;
    CHECK(texpack_poll(&r) == 0);
    texpack_async_pause(0);
    texpack_quiesce();
    for (int k = 0; k < 3; k++) {
        CHECK(texpack_poll(&r) == 1);
        CHECK(r.tag == (uint64_t)(100 + k) && r.seq == (uint32_t)k + 1);
        CHECK(pixels_ok(10 + k, r.rgba, r.w, r.h));
        free(r.rgba);
    }
    CHECK(texpack_pending() == 0);
}

static void test_bounded_queues(void) {
    texpack_async_pause(1);
    int queued = 0;
    for (int k = 0; k < 256; k++) queued += request_k(k, (uint64_t)k, 1) == TEXPACK_QUEUED;
    CHECK(queued == 256);
    CHECK(request_k(256, 256, 1) == TEXPACK_SYNC);   /* JOB_CAP */
    CHECK(texpack_pending() == 256);
    texpack_async_pause(0);
    texpack_quiesce();   /* stops at the result cap */
    CHECK(texpack_pending() == 256);
    TexpackResult r;
    int got = 0, ok = 1;
    uint64_t next = 0;
    for (int spins = 0; got < 256 && spins < 100000; spins++) {
        if (!texpack_poll(&r)) { texpack_quiesce(); continue; }
        if (got == 0) CHECK(texpack_pending() == 255);   /* 31 held results + the rest still queued */
        ok &= r.tag == next && pixels_ok((int)r.tag, r.rgba, r.w, r.h);
        next++;
        free(r.rgba);
        got++;
    }
    CHECK(got == 256 && ok);
    CHECK(texpack_pending() == 0);
}

static void test_result_cap_holds_worker(void) {
    /* 40 hits, nothing polled: the worker stops after 32 results with 8 lookups still queued */
    for (int k = 0; k < 40; k++) CHECK(request_k(k, (uint64_t)k, 2) == TEXPACK_QUEUED);
    texpack_quiesce();
    CHECK(texpack_pending() == 40);
    TexpackResult r;
    int n = 0;
    while (texpack_poll(&r)) { free(r.rgba); n++; if (n == 32) texpack_quiesce(); }
    CHECK(n == 40);
}

static void test_shutdown(void) {
    texpack_async_pause(1);
    for (int k = 0; k < 5; k++) CHECK(request_k(k, (uint64_t)k, 3) == TEXPACK_QUEUED);
    texpack_shutdown();
    CHECK(texpack_pending() == 0);
    CHECK(texpack_async_enabled() == 0);
    CHECK(request_k(1, 1, 1) == TEXPACK_SYNC);
    TexpackResult r;
    CHECK(texpack_poll(&r) == 0);
    texpack_shutdown();   /* twice: harmless */
    test_sync_load();     /* the synchronous path still works */
}

static int child_no_async(void) {
    setenv("ALBW_NO_ASYNC_TEXPACK", "1", 1);
    CHECK(texpack_active() == 1);
    CHECK(texpack_async_enabled() == 0);
    CHECK(request_k(3, 1, 1) == TEXPACK_SYNC);
    CHECK(texpack_pending() == 0);
    test_sync_load();
    return g_failures ? 1 : 0;
}
static int child_no_pack(void) {
    char p[700];
    snprintf(p, sizeof p, "%s/does-not-exist", g_dir);
    setenv("ALBW_TEXTURE_PACK", p, 1);
    setenv("HOME", p, 1);
    unsetenv("XDG_DATA_HOME");
    CHECK(texpack_active() == 1 || texpack_active() == 0);   /* a bare folder path is still tried */
    /* no folder: lookups miss, async lookups queue and produce nothing */
    uint8_t raw[RAW_N];
    raw_bytes(3, raw);
    int w, h;
    CHECK(texpack_load(0, 16, 16, raw, RAW_N, &w, &h) == NULL);
    if (texpack_async_enabled()) {
        CHECK(texpack_request(0, 16, 16, raw, RAW_N, 1, 1) == TEXPACK_QUEUED);
        texpack_quiesce();
        TexpackResult r;
        CHECK(texpack_poll(&r) == 0);
    }
    return g_failures ? 1 : 0;
}
static int child_no_dir(void) {
    unsetenv("ALBW_TEXTURE_PACK");
    unsetenv("XDG_DATA_HOME");
    unsetenv("HOME");
    CHECK(texpack_active() == 0);
    CHECK(texpack_async_enabled() == 0);
    CHECK(request_k(3, 1, 1) == TEXPACK_SYNC);
    return g_failures ? 1 : 0;
}
/* a replacement read through a non-seekable descriptor (Android: a document provider may hand
 * texpack a pipe, PR #152 review astra-7): the PNG arrives through a FIFO, read to EOF */
static int child_stream(void) {
    alarm(20);
    char dir[512], p[700], src[700];
    snprintf(dir, sizeof dir, "/tmp/albw_texpack_fifo_XXXXXX");
    if (!mkdtemp(dir)) return 2;
    snprintf(p, sizeof p, "%s/pack.json", dir);
    FILE *f = fopen(p, "w");
    fputs("{ \"use_new_hash\": true, \"flip_png_files\": false }\n", f);
    fclose(f);
    snprintf(src, sizeof src, "%s/src.bin", dir);
    if (!write_png(src, g_png[7], 4, 2)) return 2;
    uint8_t raw[RAW_N];
    raw_bytes(7, raw);
    snprintf(p, sizeof p, "%s/tex1_16x16_%016llX_0_mip0.png", dir, (unsigned long long)city_hash64(raw, RAW_N));
    if (mkfifo(p, 0600)) return 2;
    pid_t w = fork();
    if (w == 0) {   /* the provider: one PNG down the pipe */
        alarm(10);
        FILE *in = fopen(src, "rb"), *out = fopen(p, "wb");
        char b[256];
        size_t n;
        while (in && out && (n = fread(b, 1, sizeof b, in)) > 0) fwrite(b, 1, n, out);
        if (out) fclose(out);   /* _exit does not flush */
        _exit(0);
    }
    setenv("ALBW_TEXTURE_PACK", dir, 1);
    setenv("ALBW_NO_ASYNC_TEXPACK", "1", 1);
    int pw = 0, ph = 0;
    uint8_t *px = texpack_load(0, 16, 16, raw, RAW_N, &pw, &ph);
    CHECK(pixels_ok(7, px, pw, ph));
    free(px);
    kill(w, SIGKILL);
    waitpid(w, NULL, 0);
    snprintf(p, sizeof p, "rm -rf '%s'", dir);
    if (system(p) != 0) fprintf(stderr, "warning: could not remove %s\n", dir);
    return g_failures ? 1 : 0;
}
static void run_child(int (*fn)(void)) {
    fflush(NULL);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) _exit(fn());
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

int main(void) {
    crc_init();
    make_pack();
    setenv("ALBW_TEXTURE_PACK", g_dir, 1);
    unsetenv("ALBW_NO_ASYNC_TEXPACK");
    unsetenv("ALBW_TEXPACK_LOG");
    unsetenv("ALBW_TEXPACK_MAX");

    /* environment variants first: forked before this process starts the worker */
    run_child(child_no_async);
    run_child(child_no_pack);
    run_child(child_no_dir);
    run_child(child_stream);

    CHECK(texpack_active() == 1);
    test_sync_load();
    test_async_snapshot_and_poll();
    test_pause_fifo();
    test_bounded_queues();
    test_result_cap_holds_worker();
    test_shutdown();

    remove_pack();
    if (g_failures) {
        fprintf(stderr, "texpack_async_test (%zu-bit): %d FAILED\n", sizeof(void *) * 8, g_failures);
        return 1;
    }
    printf("texpack_async_test (%zu-bit): ALL PASSED\n", sizeof(void *) * 8);
    return 0;
}
