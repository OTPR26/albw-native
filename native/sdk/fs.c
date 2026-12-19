/* Native replacement of the nn::fs layer (file system) of the 3DS SDK.
 *
 * LEVEL CHOSEN
 * The game's nn::fs code is plain user-mode C down to a thin layer of one-function-per-command
 * fs:USER IPC wrappers (each writes one command header to TLS+0x80 and issues svc 0x32).  Above
 * that layer the SDK itself
 *   - parses the RomFS (level-3 header, directory/file hash tables, metadata, file data) through a
 *     generic "file" object whose vtable[0] is "read N bytes at offset X" (USA 0010DC6C reads the
 *     0x28-byte level-3 header at offset 0 of the file opened with OpenFileDirectly(SelfNCCH,
 *     {type 0 = RomFS}); USA 0010F240 builds the RomFS archive on top of that file object), and
 *   - implements archives / mount names / file streams / path conversion for save data.
 * So the RomFS is replaced at the "raw bytes" level: the file opened by OpenFileDirectly on the
 * SelfNCCH archive is the IVFC level-3 region of the user's ROM (the same bytes the 3DS file
 * system service serves), read straight from the .3ds with pread().  Save data and extra data are
 * replaced at the archive/file level by a host directory.  Every replaced function is one of the
 * IPC wrappers (or a destructor that ends in svc CloseHandle); everything above stays decompiled.
 * Nothing here interprets an IPC buffer or a svc: the functions are reimplemented from their
 * meaning (open/read/write/close a file, open/format an archive...).
 *
 * ROM:      env ALBW_ROM, else the path build.sh saved in ~/.config/albw-port/rom_path, else rom.3ds.  NCSD (.3ds/.cci) or bare NCCH
 *           (.cxi), must be decrypted (checked via the plaintext IVFC magic).
 * Save dir: env ALBW_SAVE_DIR (default $HOME/.local/share/albw-port/save):
 *             savedata/             archive 0x4 (SaveData) - the game's "Save_%d.bin" files etc.
 *             savedata.format       format info written by FormatSaveData; absent = not formatted, unless
 *                                   savedata/ holds saves (then it is written again, never a reset)
 *             backup/               copies of the saves (save_guard.h)
 *             extdata/<hi>_<lo>/    archive 0x6 (ExtSaveData), created on open
 *             sharedext/<hi>_<lo>/  archive 0x7 (SharedExtSaveData, e.g. f000000b gamecoin.dat)
 *             sdmc/                 archive 0x9 (SDMC)
 * Logging:  env ALBW_FS_LOG=1 prints every operation to stderr.
 *
 * Handles: file/directory/archive objects live in game memory and only keep a 32-bit handle (file
 * session handle at obj+4 on 3DS, archive handle as a u64 at obj+8).  The native state lives in
 * static tables here; the game only ever sees a small tagged index, so this is 64-bit clean.
 *
 * Argument conventions: callers are decompiled ARM code; a C call passes r0-r3 then the stack
 * words in order.  A u64 argument occupies an even register pair (or 8-aligned stack slot), so the
 * prototypes below contain explicit "pad" words where the ARM ABI skipped a register.  Every
 * signature was read from the EU machine code (eu_code.bin) of the wrapper, not from Ghidra.
 *
 * Result codes (0 = success, negative = failure, layout desc[0:9] module[10:17] summary[21:26]
 * level[27:31]; module 0x11 = FS) are the ones the decompiled callers test:
 *   0025C4BC  open SaveData: desc 0x154..0x18F (not formatted / corrupted) -> FormatSaveData, retry
 *   006522F4  CreateFile:   desc 0xB4..0xC7 (already exists) -> DeleteFile + CreateFile;
 *                            desc 100..0xB3 (not found) tolerated
 *   003CE6EC  CreateFile on SharedExtSaveData f000000b: desc 0xB4..0xC7 tolerated, else fatal
 *   0025C5FC/0025C32C  file open: any negative -> create the file
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <SDL3/SDL.h>
#include "../runtime/runtime.h"
#include "../include/gptr.h"
#include "../arabic/archive.h"
#include "region_sarc.h"

/* ---------------------------------------------------------------------------------------------
 * result codes
 * ------------------------------------------------------------------------------------------- */
#define RES_OK               0
#define RES_FILE_NOT_FOUND   ((int32_t)0xC8804470u) /* desc 112 FileNotFound, NotFound, Status   */
#define RES_PATH_NOT_FOUND   ((int32_t)0xC8804478u) /* desc 120 NotFound (path/archive)          */
#define RES_ALREADY_EXISTS   ((int32_t)0xC82044BEu) /* desc 190 AlreadyExists, NothingHappened   */
#define RES_NOT_FORMATTED    ((int32_t)0xC8A04554u) /* desc 340 NotFormatted, InvalidState       */
#define RES_OUT_OF_RESOURCE  ((int32_t)0xD8604659u) /* the SDK's own FS out-of-memory result     */
#define RES_INVALID_HANDLE   ((int32_t)0xD8E007F7u) /* kernel "invalid handle"                   */
#define RES_ACCESS_DENIED    ((int32_t)0xC8E04582u) /* desc 386 write to read-only, InvalidState */

/* archive ids (nn::fs ArchiveId) */
#define ARCHIVE_SELF_NCCH        0x00000003u
#define ARCHIVE_SAVE_DATA        0x00000004u
#define ARCHIVE_EXT_SAVE_DATA    0x00000006u
#define ARCHIVE_SHARED_EXT_SAVE  0x00000007u
#define ARCHIVE_SDMC             0x00000009u

/* LowPath types */
#define PATH_EMPTY  1u
#define PATH_BINARY 2u
#define PATH_ASCII  3u
#define PATH_UTF16  4u

/* open flags */
#define OPEN_READ   1u
#define OPEN_WRITE  2u
#define OPEN_CREATE 4u

/* ---------------------------------------------------------------------------------------------
 * logging
 * ------------------------------------------------------------------------------------------- */
static int fs_log_level = -1;

static void fs_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void fs_log(const char *fmt, ...) {
    if (fs_log_level < 0) {
        const char *e = getenv("ALBW_FS_LOG");
        fs_log_level = (e && *e && *e != '0') ? 1 : 0;
    }
    if (!fs_log_level)
        return;
    va_list ap;
    va_start(ap, fmt);
    fputs("[fs] ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

static void fs_warn(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void fs_warn(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("[fs] warning: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

static pthread_mutex_t fs_lock = PTHREAD_MUTEX_INITIALIZER;

/* ---------------------------------------------------------------------------------------------
 * the ROM: RomFS level 3 and ExeFS
 * ------------------------------------------------------------------------------------------- */
#define ROM_DEFAULT_PATH "rom.3ds"   /* ALBW_ROM overrides (run.sh / build.sh set it) */

static struct {
    int ready;
    int fd;
    uint64_t romfs_l3_off;  /* absolute file offset of the RomFS level-3 image */
    uint64_t romfs_l3_size;
    uint64_t exefs_off;     /* absolute file offset of the ExeFS header */
    uint64_t exefs_size;
    char path[4096];        /* the file opened (albw_rom_path) */
    int usa;                /* the American release (CTR-P-BZLE): US/ and US_<language>/ folders (albw_rom_usa) */
} rom;

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32; }
static void wr64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (i * 8));
}

static int read_exact(int fd, void *buf, size_t n, uint64_t off) {
    uint8_t *b = buf;
    while (n) {
        ssize_t r = pread(fd, b, n, (off_t)off);
        if (r <= 0) {
            if (r < 0 && errno == EINTR)
                continue;
            return -1;
        }
        b += r;
        n -= (size_t)r;
        off += (uint64_t)r;
    }
    return 0;
}

/* The AppImage and ALBW.exe remember the chosen file (rom_path in the config folder). A file the game cannot use
 * (wrong release, encrypted, not a 3DS image) would be tried again on every start with no way to pick another
 * (issue 11): forget it, so the next start asks again. */
static void rom_forget(const char *path) {
    /* rom_path_usa: run.sh's American ROM. The same path in either file first; the file name alone only when neither
     * has it (the Windows loader writes the path another way), and only for rom_path. */
    static const char *const names[] = {"rom_path", "rom_path_usa"};
    const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
    char f[2][4096];
    int same_name = 0, forgot = 0;
    for (int i = 0; i < 2; i++) {
        char saved[4096] = "";
        if (xdg && *xdg) snprintf(f[i], sizeof f[i], "%s/albw-port/%s", xdg, names[i]);
        else if (home && *home) snprintf(f[i], sizeof f[i], "%s/.config/albw-port/%s", home, names[i]);
        else return;
        FILE *c = fopen(f[i], "r");
        if (!c) continue;
        if (fgets(saved, sizeof saved, c)) saved[strcspn(saved, "\r\n")] = 0;
        fclose(c);
        const char *a = strrchr(saved, '/'), *b = strrchr(path, '/');
        if (!strcmp(saved, path)) forgot |= remove(f[i]) == 0;
        else if (!i && a && b && !strcmp(a, b)) same_name = 1;
    }
    if (!forgot && same_name) forgot = remove(f[0]) == 0;
    if (forgot) fprintf(stderr, "fs: that file was the remembered one: forgotten, the next start asks again\n");
}
/* A game file the port cannot use: say so in plain words in a popup (the player may have no terminal or log
 * open), forget it so the next start asks again, and quit with ALBW_EXIT_BAD_ROM. Not runtime_fatal: that aborts,
 * and the Windows loader / AppImage would then add a "the game stopped, here is the log" box on top. _exit skips
 * that box on Windows (lx__exit); AppRun skips it for this code; launchers map the code to their own message
 * (recomplauncher.json exit_codes). On Android the file is the app's own copy (android.c choose_rom): delete it,
 * or every start loads it again and stops (GitHub issue 24). */
#define ALBW_EXIT_BAD_ROM 3
enum { ROM_WHY_OPEN, ROM_WHY_NOT3DS, ROM_WHY_OTHER_GAME, ROM_WHY_JPN, ROM_WHY_OTHER_RELEASE, ROM_WHY_ENCRYPTED, ROM_WHY_CUT };
__attribute__((noreturn, format(printf, 3, 4))) static void rom_reject(const char *path, int why, const char *fmt, ...) {
    va_list ap;
    fputs("FATAL: ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    rom_forget(path);
    static const char *const what[] = {
        [ROM_WHY_OPEN] = "The game file could not be opened.",
        [ROM_WHY_NOT3DS] = "This file is not a 3DS game file. It won't work.",
        [ROM_WHY_OTHER_GAME] = "This is a different game, not A Link Between Worlds.",
        [ROM_WHY_JPN] = "This is the Japanese version of the game. It won't work.",
        [ROM_WHY_OTHER_RELEASE] = "This release of the game (not the European or American one) won't work.",
        [ROM_WHY_ENCRYPTED] = "This game file is still encrypted. It won't work.",
        [ROM_WHY_CUT] = "This game file is incomplete (cut off). It won't work.",
    };
    char msg[1024];
    snprintf(msg, sizeof msg,
             "%s\n\nUse the European (EUR) or American (USA) version of A Link Between Worlds, decrypted, as a .3ds or .cci "
             "file.\n\n"
#ifdef ALBW_ANDROID
             "Start the app again to choose another file.\n\n"
#else
             "Start the game again to choose another file. (If this file is in the game's roms folder, replace it "
             "there.)\n\n"
#endif
             "File: %s",
             what[why], path);
    fflush(NULL);
    if (!getenv("ALBW_NO_POPUP"))
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "A Link Between Worlds: wrong game file", msg, NULL);
#ifdef ALBW_ANDROID
    const char *base = strrchr(path, '/');
    if (base && !strcmp(base, "/rom.3ds") && remove(path) == 0) fprintf(stderr, "fs: the copied file %s is deleted\n", path);
#endif
    fflush(NULL);
    _exit(ALBW_EXIT_BAD_ROM);
}
#define ROM_FATAL(path, why, ...) rom_reject(path, why, __VA_ARGS__)

/* debug: ALBW_SELFTEST_PREAD=1: four threads read blocks of the ROM at once through one descriptor and compare them
 * with what a single reader got (the Windows loader's pread moved the shared file position: wrong data). */
#define ST_BLOCKS 32
#define ST_SIZE 8192
static struct { int fd; uint64_t base; uint8_t ref[ST_BLOCKS][ST_SIZE]; long bad[4]; } *g_st;
static void *selftest_pread_main(void *arg) {
    int t = (int)(uintptr_t)arg;
    uint8_t b[ST_SIZE];
    uint32_t x = 12345u + (uint32_t)t * 7919u;
    for (int i = 0; i < 4000; i++) {
        x = x * 1103515245u + 12345u;
        int k = (int)((x >> 16) % ST_BLOCKS);
        if (read_exact(g_st->fd, b, ST_SIZE, g_st->base + (uint64_t)k * 65536) != 0 || memcmp(b, g_st->ref[k], ST_SIZE)) g_st->bad[t]++;
    }
    return NULL;
}
static void selftest_pread(int fd, uint64_t base) {
    g_st = calloc(1, sizeof *g_st);
    if (!g_st) return;
    g_st->fd = fd;
    g_st->base = base;
    for (int k = 0; k < ST_BLOCKS; k++) read_exact(fd, g_st->ref[k], ST_SIZE, base + (uint64_t)k * 65536);
    pthread_t th[4];
    for (int t = 0; t < 4; t++) pthread_create(&th[t], NULL, selftest_pread_main, (void *)(uintptr_t)t);
    for (int t = 0; t < 4; t++) pthread_join(th[t], NULL);
    fprintf(stderr, "selftest: concurrent file reads: %ld wrong of 16000\n", g_st->bad[0] + g_st->bad[1] + g_st->bad[2] + g_st->bad[3]);
    free(g_st);
    g_st = NULL;
}

static int is_separator(char c) {
#ifdef ALBW_WINDOWS
    if (c == '\\')
        return 1;
#endif
    return c == '/';
}

/* Drop trailing path separators: Windows' stat() does not find "C:\dir\" (a drive root keeps its
 * separator: "C:" is the drive's current folder, which stat() does not find either). */
static size_t strip_trailing_separators(char *path, size_t len) {
    while (len > 1 && is_separator(path[len - 1])) {
#ifdef ALBW_WINDOWS
        if (path[len - 2] == ':')
            break;
#endif
        path[--len] = 0;
    }
    return len;
}

/* ---------------------------------------------------------------------------------------------
 * Virtual RomFS override (LayeredFS-style host directory: $ALBW_ROMFS_DIR, else
 * $XDG_DATA_HOME/albw-port/romfs, else ~/.local/share/albw-port/romfs).
 * Keeps the original RomFS metadata layout intact and redirects matching files to host files
 * appended virtually after rom.romfs_l3_size.
 * ------------------------------------------------------------------------------------------- */
typedef struct {
    uint8_t *memory;
    uint64_t v_off;
    uint64_t size;
    char *path;
} VromExtent;

static struct {
    int active;
    uint8_t *meta;
    uint64_t meta_size;
    uint64_t total_size;
    VromExtent *extents;
    size_t n_extents;
    size_t cap_extents;
    uint64_t files;         /* VromWalkCtx.files of the mount */
} vrom;

/* Signed 32-bit off_t / Windows loader _stat64->int32_t + pread(long off) ABI ceiling, leaving
 * headroom for a +1 byte EOF probe without overflowing signed 32-bit offsets. */
#define VROM_MAX_FILE_SIZE ((uint64_t)INT32_MAX - 1ULL)

static int vrom_table_ok(uint32_t off, uint32_t sz, uint32_t data_off, int align4) {
    if (sz == 0) return 1;
    if (off < 0x28u || off > data_off || sz > data_off - off) return 0;
    if (align4 && (off & 3u) != 0) return 0;
    return 1;
}

static int vrom_ranges_overlap(uint32_t a_off, uint32_t a_sz, uint32_t b_off, uint32_t b_sz) {
    if (a_sz == 0 || b_sz == 0) return 0;
    uint64_t a_end = (uint64_t)a_off + a_sz;
    uint64_t b_end = (uint64_t)b_off + b_sz;
    return (uint64_t)a_off < b_end && (uint64_t)b_off < a_end;
}

static int vrom_mark_visited(uint8_t *vis, uint32_t off) {
    uint32_t idx = off >> 2;
    uint8_t bit = (uint8_t)(1u << (idx & 7u));
    if (vis[idx >> 3] & bit) return -1;
    vis[idx >> 3] |= bit;
    return 0;
}

/* Decode one RomFS UTF-16LE path component into UTF-8. Rejects odd byte lengths, lone or
 * malformed surrogates, embedded NULs, empty names, path separators, dot components ("." / ".."),
 * and buffer truncation. Returns 0 on success, -1 if invalid. */
static int vrom_utf16_component_to_utf8(const uint8_t *s, uint32_t bytes, char *out, size_t cap) {
    if (bytes == 0 || (bytes & 1u) != 0 || cap == 0)
        return -1;
    size_t n = 0;
    for (uint32_t i = 0; i < bytes; i += 2) {
        uint32_t c = (uint32_t)s[i] | ((uint32_t)s[i + 1] << 8);
        if (c == 0)
            return -1;
        if (c >= 0xD800u && c <= 0xDBFFu) {
            if (i + 2 >= bytes)
                return -1;
            uint32_t c2 = (uint32_t)s[i + 2] | ((uint32_t)s[i + 3] << 8);
            if (c2 < 0xDC00u || c2 > 0xDFFFu)
                return -1;
            c = 0x10000u + ((c - 0xD800u) << 10) + (c2 - 0xDC00u);
            i += 2;
        } else if (c >= 0xDC00u && c <= 0xDFFFu) {
            return -1;
        }
        if (c == '/' || c == '\\')
            return -1;
        char tmp[4];
        size_t k;
        if (c < 0x80u) {
            tmp[0] = (char)c;
            k = 1;
        } else if (c < 0x800u) {
            tmp[0] = (char)(0xC0u | (c >> 6));
            tmp[1] = (char)(0x80u | (c & 63u));
            k = 2;
        } else if (c < 0x10000u) {
            tmp[0] = (char)(0xE0u | (c >> 12));
            tmp[1] = (char)(0x80u | ((c >> 6) & 63u));
            tmp[2] = (char)(0x80u | (c & 63u));
            k = 3;
        } else {
            tmp[0] = (char)(0xF0u | (c >> 18));
            tmp[1] = (char)(0x80u | ((c >> 12) & 63u));
            tmp[2] = (char)(0x80u | ((c >> 6) & 63u));
            tmp[3] = (char)(0x80u | (c & 63u));
            k = 4;
        }
        if (k >= cap || n > cap - 1 - k)
            return -1;
        memcpy(out + n, tmp, k);
        n += k;
    }
    out[n] = 0;
    if (n == 0 || (n == 1 && out[0] == '.') || (n == 2 && out[0] == '.' && out[1] == '.'))
        return -1;
    return 0;
}

typedef struct {
    const char *root;
    const char *root_sep;
    uint8_t *meta;
    uint64_t meta_size;
    uint64_t total_size;
    uint32_t dmeta_off, dmeta_size;
    uint32_t fmeta_off, fmeta_size;
    uint8_t *dvis;
    uint8_t *fvis;
    VromExtent *extents;
    size_t n_extents;
    size_t cap_extents;
    size_t translated;
    uint64_t files;         /* fingerprint of the translation files mounted (vrom_files_mix), for save states */
    int convert;            /* the folder holds the other release's files (region_sarc.h) */
    unsigned need_seen;     /* bit k: the translation's required file files_langs[].need[k] was mounted */
    char rel[PATH_MAX];
    char host[PATH_MAX];
    char name[512];
} VromWalkCtx;

/* why a translation's file was refused (vrom_walk_locked returned -2), for the "not mounted" line */
static char vrom_refused[PATH_MAX + 64];

static void vrom_free_extents(VromExtent *extents, size_t n_extents) {
    if (!extents) return;
    for (size_t i = 0; i < n_extents; i++) {
        free(extents[i].path);
        free(extents[i].memory);
    }
    free(extents);
}

static int vrom_add(VromWalkCtx *ctx, uint8_t *e, const char *rel, const char *host,
                    uint64_t fsz, uint8_t *memory) {
    if (ctx->total_size > UINT64_MAX - 15ULL) {
        fs_warn("romfs override: virtual RomFS size overflow");
        return -1;
    }
    uint64_t v_off = (ctx->total_size + 15ULL) & ~15ULL;
    if (v_off < ctx->meta_size || fsz > UINT64_MAX - v_off) {
        fs_warn("romfs override: virtual RomFS offset overflow for '%s'", rel);
        return -1;
    }
    uint64_t rel_off = v_off - ctx->meta_size;

    if (ctx->n_extents == ctx->cap_extents) {
        if (ctx->cap_extents > SIZE_MAX / 2 / sizeof *ctx->extents)
            return -1;
        size_t nc = ctx->cap_extents ? ctx->cap_extents * 2 : 64;
        VromExtent *ne = realloc(ctx->extents, nc * sizeof *ne);
        if (!ne)
            return -1;
        ctx->extents = ne;
        ctx->cap_extents = nc;
    }
    size_t host_len = strlen(host);
    char *path_copy = malloc(host_len + 1);
    if (!path_copy)
        return -1;
    memcpy(path_copy, host, host_len + 1);

    wr64(e + 8, rel_off);
    wr64(e + 16, fsz);
    ctx->extents[ctx->n_extents].v_off = v_off;
    ctx->extents[ctx->n_extents].size = fsz;
    ctx->extents[ctx->n_extents].memory = memory;
    ctx->extents[ctx->n_extents].path = path_copy;
    ctx->n_extents++;
    ctx->total_size = v_off + fsz;
    fs_log("romfs override: %s (%llu bytes)", rel, (unsigned long long)fsz);
    return 0;
}

/* A translation file's contents, for vrom_files_mix: 8 bytes (little-endian) at a time, each step a bijection of the
 * hash (multiply by an odd constant, fold the high half down), so any one changed word changes the result. Start from
 * VROM_CONTENT_SEED; a file read in parts gives the same value when every part but the last is a multiple of 8 bytes. */
#define VROM_CONTENT_SEED 0xcbf29ce484222325ULL
static uint64_t vrom_content_hash(uint64_t h, const uint8_t *p, size_t n) {
    for (; n >= 8; p += 8, n -= 8) {
        h = (h ^ rd64(p)) * 0x9e3779b97f4a7c15ULL;
        h ^= h >> 32;
    }
    for (; n; p++, n--) {
        h = (h ^ *p) * 0x9e3779b97f4a7c15ULL;
        h ^= h >> 32;
    }
    return h;
}

/* Add a mounted translation file (ctx->host) to ctx->files: its path in the folder, size and contents
 * (vrom_content_hash), FNV-1a, in walk (RomFS) order. A save state made with a files-language records it, so that it is
 * not loaded over another copy of the translation: the font and text in memory are the copy it was made with
 * (albw_fs_ss_check). Not the file times: ALBW.exe's come from msvcrt _stat64, which shifts them by an hour at every
 * summer time switch, and a copy that did not keep them is still the same translation. */
static void vrom_files_mix(VromWalkCtx *ctx, uint64_t size, uint64_t content) {
    uint64_t h = ctx->files, v[2] = {size, content};
    const char *rel = ctx->host + strlen(ctx->root) + strlen(ctx->root_sep);
    do h = (h ^ (uint8_t)*rel) * 0x100000001b3ULL; while (*rel++);
    for (int i = 0; i < 16; i++) h = (h ^ (uint8_t)(v[i / 8] >> (8 * (i % 8)))) * 0x100000001b3ULL;
    ctx->files = h;
}

/* Validate and register one candidate host override file. Returns 0 on success or non-fatal skip
 * (leaving stock ROM metadata untouched), -1 on fatal OOM or virtual RomFS offset overflow. */
static int vrom_try_override_file(VromWalkCtx *ctx, uint8_t *e, const char *rel, const char *host) {
    struct stat lst;
    if (lstat(host, &lst) != 0) {
        if (errno != ENOENT && errno != ENOTDIR)
            fs_warn("romfs override: skipping '%s' (%s)", host, strerror(errno));
        return 0;
    }
    if (!S_ISREG(lst.st_mode)) {
        fs_warn("romfs override: skipping non-regular file '%s'", host);
        return 0;
    }
    int oflags = O_RDONLY | O_CLOEXEC;
#ifdef O_NOFOLLOW
    oflags |= O_NOFOLLOW;
#endif
    int efd = open(host, oflags);
    if (efd < 0) {
        if (errno != ENOENT && errno != ENOTDIR)
            fs_warn("romfs override: skipping unreadable file '%s' (%s)", host, strerror(errno));
        return 0;
    }
    struct stat fst;
    if (fstat(efd, &fst) != 0) {
        fs_warn("romfs override: skipping '%s' (fstat failed: %s)", host, strerror(errno));
        close(efd);
        return 0;
    }
    if (!S_ISREG(fst.st_mode) || fst.st_dev != lst.st_dev || fst.st_ino != lst.st_ino) {
        fs_warn("romfs override: skipping '%s' (not a regular file or changed during scan)", host);
        close(efd);
        return 0;
    }
    if (fst.st_size < 0 || (uint64_t)fst.st_size > VROM_MAX_FILE_SIZE) {
        fs_warn("romfs override: skipping '%s' (file size outside supported 32-bit range)", host);
        close(efd);
        return 0;
    }
    uint64_t fsz = (uint64_t)fst.st_size;
    uint8_t probe = 0;
    if (fsz > 0) {
        ssize_t r;
        do {
            r = pread(efd, &probe, 1, (off_t)(fsz - 1));
        } while (r < 0 && errno == EINTR);
        if (r != 1) {
            fs_warn("romfs override: skipping unreadable or truncated file '%s'", host);
            close(efd);
            return 0;
        }
    }
    {
        ssize_t extra;
        do {
            extra = pread(efd, &probe, 1, (off_t)fsz);
        } while (extra < 0 && errno == EINTR);
        if (extra != 0) {
            fs_warn("romfs override: skipping '%s' (file size exceeds supported 32-bit range or unreadable)", host);
            close(efd);
            return 0;
        }
    }
    /* A files-language's other files (the Chinese pack's Archive/Lyt_Menu.arc) are not read at mount otherwise: read
     * them once here for their contents in the save-state fingerprint. The generic override folder is not read. */
    uint64_t content = VROM_CONTENT_SEED;
    if (albw_files_lang) {
        enum { CHUNK = 64 << 10 };   /* a multiple of 8 (vrom_content_hash) */
        uint8_t *buf = malloc(CHUNK);
        if (!buf) {
            close(efd);
            return -1;
        }
        for (uint64_t off = 0; off < fsz; off += CHUNK) {
            size_t n = fsz - off < CHUNK ? (size_t)(fsz - off) : CHUNK;
            if (read_exact(efd, buf, n, off)) {
                fs_warn("romfs override: skipping unreadable file '%s'", host);
                free(buf);
                close(efd);
                return 0;
            }
            content = vrom_content_hash(content, buf, n);
        }
        free(buf);
    }
    close(efd);

    if (vrom_add(ctx, e, rel, host, fsz, NULL)) return -1;
    vrom_files_mix(ctx, fsz, content);
    return 0;
}

/* rel is in (or is) a release's folder: 1 = EU, US and the English ones, which a translation replaces, 2 = another
 * language's (US_French), 0 = neither */
static int vrom_region_folder(const char *rel) {
    if (strncmp(rel, "EU", 2) && strncmp(rel, "US", 2)) return 0;
    if (!rel[2] || rel[2] == '/') return 1;
    if (rel[2] != '_') return 0;
    return !strncmp(rel + 3, "English", 7) && (!rel[10] || rel[10] == '/') ? 1 : 2;
}

/* ctx->host = the override file for ctx->rel; with ctx->convert, EU / EU_English files stand for US / US_English ones
 * and the other way round */
static int vrom_host_path(VromWalkCtx *ctx) {
    char rel[PATH_MAX];
    memcpy(rel, ctx->rel, sizeof rel);
    if (ctx->convert && vrom_region_folder(rel))
        memcpy(rel, rel[0] == 'E' ? "US" : "EU", 2);
    int r = snprintf(ctx->host, sizeof ctx->host, "%s%s%s", ctx->root, ctx->root_sep, rel);
    return r < 0 || (size_t)r >= sizeof ctx->host;
}

static void vrom_need_mark(VromWalkCtx *ctx);

/* An archive of a region folder from the other release: 0 = added or no such file, -2 = reported. */
static int convert_file(VromWalkCtx *ctx, uint8_t *e) {
    struct stat st;
    if (stat(ctx->host, &st) != 0) return 0;
    uint64_t start = rd64(e + 8), size = rd64(e + 16), available = rom.romfs_l3_size - ctx->meta_size;
    uint8_t *file = NULL, *orig = NULL, *out = NULL;
    size_t n = 0;
    int fd = open(ctx->host, O_RDONLY | O_CLOEXEC);
    if (fd >= 0 && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size <= 32 << 20 && size <= 32u << 20 &&
        start <= available && size <= available - start &&
        (file = malloc((size_t)st.st_size)) && (orig = malloc((size_t)size + 1)) &&
        !read_exact(fd, file, (size_t)st.st_size, 0) &&
        !read_exact(rom.fd, orig, (size_t)size, rom.romfs_l3_off + ctx->meta_size + start))
        out = region_archive(file, (size_t)st.st_size, orig, (size_t)size, &n);
    uint64_t content = out ? vrom_content_hash(VROM_CONTENT_SEED, file, (size_t)st.st_size) : 0;
    if (fd >= 0) close(fd);
    free(file);
    free(orig);
    if (!out) {
        fs_warn("translation: '%s' does not fit this ROM", ctx->host);
        snprintf(vrom_refused, sizeof vrom_refused, "%s does not fit this ROM", ctx->rel);
        return -2;
    }
    if (vrom_add(ctx, e, ctx->rel, ctx->host, n, out)) {
        free(out);
        return -1;
    }
    vrom_files_mix(ctx, (uint64_t)st.st_size, content);
    vrom_need_mark(ctx);
    return 0;
}

/* An archive of a region folder in a files-language folder made for this release: the game trusts its offsets, so a
 * damaged one (a bad download) is refused here, and with it the whole translation. It is read from disk again as the
 * game uses it (vrom_read), without following links, so it is opened here the same way and must be the regular file
 * lstat saw, as vrom_try_override_file requires: a link would mount and then fail every read. 0 = added or no such
 * file, -2 = reported, -1 = out of memory. */
static int check_file(VromWalkCtx *ctx, uint8_t *e) {
    struct stat lst, st;
    if (lstat(ctx->host, &lst) != 0) return 0;
    uint8_t *file = NULL;
    uint64_t content = 0;
    const char *why = "a link or not a regular file";
    int oflags = O_RDONLY | O_CLOEXEC;
#ifdef O_NOFOLLOW
    oflags |= O_NOFOLLOW;
#endif
    int fd = S_ISREG(lst.st_mode) ? open(ctx->host, oflags) : -1;
    if (fd >= 0 && !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_dev == lst.st_dev && st.st_ino == lst.st_ino) {
        why = st.st_size == 0 ? "the file is empty" : "larger than 32 MB";
        if (st.st_size > 0 && st.st_size <= 32 << 20) {
            why = "unreadable";
            if ((file = malloc((size_t)st.st_size)) && !read_exact(fd, file, (size_t)st.st_size, 0) &&
                !(why = region_archive_check(file, (size_t)st.st_size)))
                content = vrom_content_hash(VROM_CONTENT_SEED, file, (size_t)st.st_size);
        }
    }
    if (fd >= 0) close(fd);
    free(file);   /* read from the file as it is used, like the romfs override folder's: no copy kept in memory */
    if (why) {
        fs_warn("translation: '%s' refused (%s)", ctx->host, why);
        snprintf(vrom_refused, sizeof vrom_refused, "%s: %s", ctx->rel, why);
        return -2;
    }
    if (vrom_add(ctx, e, ctx->rel, ctx->host, (uint64_t)st.st_size, NULL)) return -1;
    vrom_files_mix(ctx, (uint64_t)st.st_size, content);
    vrom_need_mark(ctx);
    return 0;
}

/* Arabic owns only the translated paths. Build all of them from the same
 * verified EU image, even if no loose-file directory exists. */
static int translate_file(VromWalkCtx *ctx, uint8_t *e, size_t n) {
    uint64_t start = rd64(e + 8);
    uint64_t available = rom.romfs_l3_size - ctx->meta_size;
    if (start > available || n > available-start || rd64(e + 16) != n) return -1;
    uint8_t *input = malloc(n);
    if (!input) return -1;
    uint8_t *out = NULL;
    size_t size = 0;
    if (!read_exact(rom.fd, input, n, rom.romfs_l3_off + ctx->meta_size + start))
        out = arabic_archive(ctx->rel, input, &size);
    free(input);
    if (!out || vrom_add(ctx, e, ctx->rel, ctx->rel, size, out)) {
        free(out);
        return -1;
    }
    ctx->translated++;
    if (albw_arabic_trace) fprintf(stderr, "arabic: %s %zu -> %zu bytes\n", ctx->rel, n, size);
    return 0;
}

static int vrom_walk_locked(VromWalkCtx *ctx, uint32_t dir, size_t rel_len, int host_ok, int depth) {
    if (depth > 64) return -1;
    if ((dir & 3u) != 0 || ctx->dmeta_size < 0x18u || dir > ctx->dmeta_size - 0x18u) return -1;
    if (vrom_mark_visited(ctx->dvis, dir) != 0) return -1;
    const uint8_t *d = ctx->meta + ctx->dmeta_off + dir;

    for (uint32_t f = rd32(d + 12); f != 0xFFFFFFFFu;) {
        if ((f & 3u) != 0 || ctx->fmeta_size < 0x20u || f > ctx->fmeta_size - 0x20u) return -1;
        if (vrom_mark_visited(ctx->fvis, f) != 0) return -1;
        uint8_t *e = ctx->meta + ctx->fmeta_off + f;
        uint32_t nl = rd32(e + 0x1C);
        if (nl > ctx->fmeta_size - 0x20u - f) return -1;
        if (host_ok || albw_arabic) {
            if (vrom_utf16_component_to_utf8(e + 0x20, nl, ctx->name, sizeof ctx->name) != 0) {
                fs_warn("romfs override: skipping file with invalid RomFS name");
            } else {
                int rr = snprintf(ctx->rel + rel_len, sizeof ctx->rel - rel_len, "%s%s",
                                  rel_len ? "/" : "", ctx->name);
                if (rr < 0 || (size_t)rr >= sizeof ctx->rel - rel_len) {
                    fs_warn("romfs override: skipping file (relative path too long)");
                } else {
                    size_t n = albw_arabic ? arabic_archive_size(ctx->rel) : 0;
                    if (n) {
                        if (translate_file(ctx, e, n)) {
                            fs_warn("Arabic archive mismatch (or out of memory): %s", ctx->rel);
                            return -2;   /* reported here: not a malformed RomFS */
                        }
                    } else if (host_ok) {
                        size_t len = strlen(ctx->rel);
                        if (vrom_host_path(ctx)) {
                            fs_warn("romfs override: skipping '%s' (host path too long)", ctx->rel);
                        } else if (ctx->convert && vrom_region_folder(ctx->rel) && len > 4 && !strcmp(ctx->rel + len - 4, ".szs")) {
                            int cr = convert_file(ctx, e);
                            if (cr) return cr;
                        } else if (albw_files_lang && vrom_region_folder(ctx->rel) == 1 && len > 4 &&
                                   !strcmp(ctx->rel + len - 4, ".szs")) {
                            int cr = check_file(ctx, e);
                            if (cr) return cr;
                        } else if (vrom_try_override_file(ctx, e, ctx->rel, ctx->host) != 0) {
                            ctx->rel[rel_len] = 0;
                            return -1;
                        }
                    }
                }
                ctx->rel[rel_len] = 0;
            }
        }
        f = rd32(e + 4);
    }

    for (uint32_t c = rd32(d + 8); c != 0xFFFFFFFFu;) {
        if ((c & 3u) != 0 || ctx->dmeta_size < 0x18u || c > ctx->dmeta_size - 0x18u) return -1;
        const uint8_t *e = ctx->meta + ctx->dmeta_off + c;
        uint32_t nl = rd32(e + 0x14);
        if (nl > ctx->dmeta_size - 0x18u - c) return -1;
        int child_host_ok = 0;
        size_t child_rel_len = rel_len;
        if (host_ok || albw_arabic) {
            if (vrom_utf16_component_to_utf8(e + 0x18, nl, ctx->name, sizeof ctx->name) != 0) {
                fs_warn("romfs override: skipping directory with invalid RomFS name");
            } else {
                int rr = snprintf(ctx->rel + rel_len, sizeof ctx->rel - rel_len, "%s%s",
                                  rel_len ? "/" : "", ctx->name);
                if (rr < 0 || (size_t)rr >= sizeof ctx->rel - rel_len) {
                    fs_warn("romfs override: skipping directory (relative path too long)");
                    ctx->rel[rel_len] = 0;
                } else {
                    child_rel_len = rel_len + (size_t)rr;
                    if (vrom_host_path(ctx)) {
                        fs_warn("romfs override: skipping directory '%s' (host path too long)", ctx->rel);
                    } else {
                        struct stat dst;
                        if (!host_ok || (ctx->convert && vrom_region_folder(ctx->rel) == 2)) {
                            child_host_ok = 0;   /* the other release's French etc.: not part of the translation */
                        } else if (lstat(ctx->host, &dst) != 0) {
                            if (errno != ENOENT && errno != ENOTDIR)
                                fs_warn("romfs override: skipping unreadable directory '%s' (%s)",
                                        ctx->host, strerror(errno));
                        } else if (!S_ISDIR(dst.st_mode)) {
                            fs_warn("romfs override: skipping non-directory '%s'", ctx->host);
                        } else {
                            child_host_ok = 1;
                        }
                    }
                }
            }
        }
        int rc = vrom_walk_locked(ctx, c, child_rel_len, child_host_ok, depth + 1);
        ctx->rel[rel_len] = 0;
        if (rc != 0) return rc;
        c = rd32(e + 4);
    }
    return 0;
}

/* Translations the player supplies as files (they are not part of the port): they replace the English ones. They go in
 * $XDG_DATA_HOME/albw-port/<dir>: the folder with US_English / EU_English in it, or the download's "romfs" or "luma"
 * folder as it is. Either release's files work with either ROM (*convert). A folder is used only when it holds every
 * file in need[] (after "EU" or "US"), each a non-empty regular file the walk will read: a partial copy falls back to
 * English rather than mixing (Chinese text over the stock font, which has no Chinese letters). NULL = found (root set),
 * else why not. */
static const struct { const char *name, *dir, *need[2]; } files_langs[FILES_LANG_COUNT] = {
    /* JumpManClub Brasil, made for the USA ROM; the stock font has every Portuguese letter */
    [FILES_LANG_PORTUGUESE] = {"Portuguese", "portuguese", {"_English/LanguageBoot.szs"}},
    /* 3DS Hanhuaba & ACG Hanhuazu, for the EU ROM; RegionBoot.szs holds its font */
    [FILES_LANG_CHINESE] = {"Chinese", "chinese", {"_English/LanguageBoot.szs", "/RegionBoot.szs"}},
};
/* need[k] as this ROM's RomFS path ("EU_English/LanguageBoot.szs", "EU/RegionBoot.szs"), NULL past the list */
static const char *files_need_rel(size_t k, char *rel, size_t cap) {
    const char *need = k < sizeof files_langs[0].need / sizeof *files_langs[0].need ? files_langs[albw_files_lang].need[k] : NULL;
    if (!need) return NULL;
    snprintf(rel, cap, "%s%s", rom.usa ? "US" : "EU", need);
    return rel;
}
static void vrom_need_mark(VromWalkCtx *ctx) {
    char rel[64];
    for (size_t k = 0; files_need_rel(k, rel, sizeof rel); k++)
        if (!strcmp(ctx->rel, rel)) ctx->need_seen |= 1u << k;
}

static const char *files_lang_root(char *root, size_t cap, int *convert) {
    const char *dir = files_langs[albw_files_lang].dir;
    char base[PATH_MAX];
    const char *xdg = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
    int r = xdg && *xdg ? snprintf(base, sizeof base, "%s/albw-port/%s", xdg, dir)
                        : snprintf(base, sizeof base, "%s/.local/share/albw-port/%s", home ? home : "", dir);
    if (r < 0 || (size_t)r >= sizeof base) return "the folder's path is too long";
    static const char *const sub[] = {"", "/romfs", "/luma/titles/00040000000EC300/romfs", "/luma/titles/00040000000EC400/romfs"};
    static char why[96];
    why[0] = 0;
    const size_t n = sizeof sub / sizeof *sub;
    for (size_t i = 0; i < 2 * n; i++) {
        int usa = i < n ? rom.usa : !rom.usa;   /* this ROM's own files first, wherever they are */
        const char *region = usa ? "US" : "EU";
        char probe[PATH_MAX];
        struct stat st;
        r = snprintf(probe, sizeof probe, "%s%s/%s_English", base, sub[i % n], region);
        if (r < 0 || (size_t)r >= sizeof probe || lstat(probe, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        const char *missing = NULL;
        for (size_t k = 0; k < sizeof files_langs[0].need / sizeof *files_langs[0].need && !missing; k++) {
            const char *need = files_langs[albw_files_lang].need[k];
            if (!need) break;
            /* as the walk reads it: its folder not through a link (lstat), and the file not through one either when
             * it is this release's (check_file); the other release's is read through one (convert_file) */
            int folder = (int)(strrchr(need, '/') - need);
            r = snprintf(probe, sizeof probe, "%s%s/%s%.*s", base, sub[i % n], region, folder, need);
            int ok = r >= 0 && (size_t)r < sizeof probe && !lstat(probe, &st) && S_ISDIR(st.st_mode);
            r = snprintf(probe, sizeof probe, "%s%s/%s%s", base, sub[i % n], region, need);
            if (!ok || r < 0 || (size_t)r >= sizeof probe || (usa == rom.usa ? lstat(probe, &st) : stat(probe, &st)) != 0 ||
                !S_ISREG(st.st_mode) || st.st_size <= 0)
                missing = need;
        }
        if (missing) {
            fprintf(stderr, "%s: not using %s%s: %s%s is missing, empty or a link\n", files_langs[albw_files_lang].name,
                    base, sub[i % n], region, missing);
            if (!why[0]) snprintf(why, sizeof why, "%s%s is missing, empty or a link", region, missing);
            continue;
        }
        *convert = usa != rom.usa;
        r = snprintf(root, cap, "%s%s", base, sub[i % n]);
        return r < 0 || (size_t)r >= cap ? "the folder's path is too long" : NULL;
    }
    if (why[0]) return why;
    fprintf(stderr, "%s: no US_English or EU_English folder with the translation in %s\n", files_langs[albw_files_lang].name, base);
    return "translation files not found";
}

static const char * vrom_mount_locked(void) {
    char root[PATH_MAX] = "";
    const char *env = getenv("ALBW_ROMFS_DIR");
    int explicit_dir = (env && *env);
    int r = 0, convert = 0;
    if (albw_files_lang) {
        const char *why = files_lang_root(root, sizeof root, &convert);
        if (why) return why;
        explicit_dir = 1;
        r = (int)strlen(root);
    } else if (explicit_dir) {
        r = snprintf(root, sizeof root, "%s", env);
    } else {
        const char *xdg = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
        if (xdg && *xdg) r = snprintf(root, sizeof root, "%s/albw-port/romfs", xdg);
        else if (home && *home) r = snprintf(root, sizeof root, "%s/.local/share/albw-port/romfs", home);
    }
    int host = root[0] != 0;
    if (r < 0 || (size_t)r >= sizeof root) {
        if (explicit_dir)
            fs_warn("ALBW_ROMFS_DIR path is too long");
        root[0] = 0;
        r = host = 0;
    }
    size_t root_len = strip_trailing_separators(root, (size_t)r);
    struct stat st;
    if (host && stat(root, &st) != 0) {
        if (explicit_dir)
            fs_warn("ALBW_ROMFS_DIR '%s' is not accessible (%s)", root, strerror(errno));
        host = 0;
    } else if (host && !S_ISDIR(st.st_mode)) {
        if (explicit_dir)
            fs_warn("ALBW_ROMFS_DIR '%s' is not a directory", root);
        host = 0;
    }
    if (!host && !albw_arabic) return "no overrides";

    uint8_t l3h[0x28];
    if (rom.romfs_l3_size < 0x28 || read_exact(rom.fd, l3h, sizeof l3h, rom.romfs_l3_off) != 0) return "cannot read RomFS header";
    if (rd32(l3h + 0x00) != 0x28u) {
        fs_warn("romfs override disabled: bad RomFS level-3 header size 0x%x", rd32(l3h + 0x00));
        return "invalid RomFS header";
    }
    uint32_t dhash_off = rd32(l3h + 0x04), dhash_size = rd32(l3h + 0x08);
    uint32_t dmeta_off = rd32(l3h + 0x0C), dmeta_size = rd32(l3h + 0x10);
    uint32_t fhash_off = rd32(l3h + 0x14), fhash_size = rd32(l3h + 0x18);
    uint32_t fmeta_off = rd32(l3h + 0x1C), fmeta_size = rd32(l3h + 0x20);
    uint32_t data_off = rd32(l3h + 0x24);
    if (data_off < 0x28u || (uint64_t)data_off > rom.romfs_l3_size || dmeta_size < 0x18u) {
        fs_warn("romfs override disabled: invalid RomFS level-3 layout");
        return "invalid RomFS layout";
    }
    if (!vrom_table_ok(dhash_off, dhash_size, data_off, 0) ||
        !vrom_table_ok(dmeta_off, dmeta_size, data_off, 1) ||
        !vrom_table_ok(fhash_off, fhash_size, data_off, 0) ||
        !vrom_table_ok(fmeta_off, fmeta_size, data_off, 1) ||
        vrom_ranges_overlap(dhash_off, dhash_size, dmeta_off, dmeta_size) ||
        vrom_ranges_overlap(dhash_off, dhash_size, fhash_off, fhash_size) ||
        vrom_ranges_overlap(dhash_off, dhash_size, fmeta_off, fmeta_size) ||
        vrom_ranges_overlap(dmeta_off, dmeta_size, fhash_off, fhash_size) ||
        vrom_ranges_overlap(dmeta_off, dmeta_size, fmeta_off, fmeta_size) ||
        vrom_ranges_overlap(fhash_off, fhash_size, fmeta_off, fmeta_size)) {
        fs_warn("romfs override disabled: overlapping or misaligned RomFS metadata tables");
        return "invalid metadata tables";
    }

    VromWalkCtx *ctx = calloc(1, sizeof *ctx);
    if (!ctx) return "out of memory";
    ctx->root = root;
    ctx->convert = convert;
    ctx->root_sep = (root_len > 0 && is_separator(root[root_len - 1])) ? "" : "/";
    ctx->dmeta_off = dmeta_off;
    ctx->dmeta_size = dmeta_size;
    ctx->fmeta_off = fmeta_off;
    ctx->fmeta_size = fmeta_size;
    ctx->meta_size = data_off;
    ctx->total_size = rom.romfs_l3_size;
    ctx->files = 0xcbf29ce484222325ULL;

    size_t dvis_bytes = (((size_t)dmeta_size / 4u) + 7u) / 8u;
    size_t fvis_bytes = (((size_t)fmeta_size / 4u) + 7u) / 8u;
    ctx->meta = malloc(data_off);
    ctx->dvis = calloc(dvis_bytes ? dvis_bytes : 1u, 1);
    ctx->fvis = calloc(fvis_bytes ? fvis_bytes : 1u, 1);
    if (!ctx->meta || !ctx->dvis || !ctx->fvis ||
        read_exact(rom.fd, ctx->meta, data_off, rom.romfs_l3_off) != 0) {
        free(ctx->meta);
        free(ctx->dvis);
        free(ctx->fvis);
        free(ctx);
        return "cannot load RomFS metadata";
    }

    vrom_refused[0] = 0;
    int rc = vrom_walk_locked(ctx, 0, 0, host, 0);
    /* the translation's required files must be among those mounted: one the walk could not use (in a linked folder), or
     * gone since files_lang_root chose the folder, would leave the Chinese text over the stock font */
    char need[64];
    for (size_t k = 0; !rc && albw_files_lang && files_need_rel(k, need, sizeof need); k++)
        if (!(ctx->need_seen & 1u << k)) {
            fs_warn("translation: %s was not mounted", need);
            snprintf(vrom_refused, sizeof vrom_refused, "%s could not be used", need);
            rc = -2;
        }
    int missing = albw_arabic && ctx->translated != arabic_archive_count();
    free(ctx->dvis);
    free(ctx->fvis);
    if (rc != 0 || missing || ctx->n_extents == 0) {
        if (rc == -1)
            fs_warn("romfs override disabled: malformed RomFS metadata or out of memory");
        vrom_free_extents(ctx->extents, ctx->n_extents);
        free(ctx->meta);
        free(ctx);
        if (rc == -2) return vrom_refused[0] ? vrom_refused : "archive reconstruction failed";
        return rc ? "RomFS walk failed" : "missing translation inputs";
    }

    vrom.meta = ctx->meta;
    vrom.meta_size = ctx->meta_size;
    vrom.total_size = ctx->total_size;
    vrom.extents = ctx->extents;
    vrom.n_extents = ctx->n_extents;
    vrom.cap_extents = ctx->cap_extents;
    vrom.files = ctx->files;
    vrom.active = 1;
    free(ctx);
    fprintf(stderr, "fs: romfs override active: %zu file(s) from %s\n", vrom.n_extents, host ? root : "Arabic");
    return NULL;
}

/* fs.o stays host-side across state loads. */
int albw_arabic_trace;
static void vrom_init_locked(void) {
    const char *trace = getenv("ALBW_ARABIC_TRACE");
    albw_arabic_trace = trace && *trace && *trace != '0';
    cfg_language();
    /* the Arabic overlay translates the European archives (EU/, EU_English/): an American ROM has none of them */
    int usa_arabic = rom.usa && albw_arabic;
    if (usa_arabic) albw_arabic = 0;
    const char *failure = vrom_mount_locked();
    if (usa_arabic) {
        fprintf(stderr, "Arabic: not mounted (it needs the European ROM), using English\n");
    } else if (albw_files_lang) {
        const char *name = files_langs[albw_files_lang].name;
        if (failure) {
            fprintf(stderr, "%s: not mounted (%s), using English\n", name, failure);
            albw_files_lang = FILES_LANG_NONE;
            vrom_mount_locked();
        } else {
            fprintf(stderr, "%s: mounted %u files\n", name, (unsigned)vrom.n_extents);
        }
    } else if (!albw_arabic) {
        fprintf(stderr, "Arabic: not mounted (not selected)\n");
    } else if (failure) {
        fprintf(stderr, "Arabic: not mounted (%s), using English\n", failure);
        albw_arabic = 0;
        vrom_mount_locked();
    } else {
        fprintf(stderr, "Arabic: mounted %u files\n", (unsigned)arabic_archive_count());
    }
}

static int vrom_read(uint64_t off, void *buf, uint64_t want, uint64_t *out_done) {
    if (!vrom.active || !vrom.meta) {
        errno = EIO;
        return -1;
    }
    uint8_t *dst = buf;
    uint64_t done = 0;
    while (done < want) {
        uint64_t cur = off + done;
        uint64_t rem = want - done;
        if (cur < vrom.meta_size) {
            uint64_t chunk = vrom.meta_size - cur;
            if (chunk > rem) chunk = rem;
            memcpy(dst + done, vrom.meta + cur, (size_t)chunk);
            done += chunk;
        } else if (cur < rom.romfs_l3_size) {
            uint64_t chunk = rom.romfs_l3_size - cur;
            if (chunk > rem) chunk = rem;
            ssize_t n = pread(rom.fd, dst + done, (size_t)chunk, (off_t)(rom.romfs_l3_off + cur));
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) return -1;
            if (n == 0) {
                errno = EIO;
                return -1;
            }
            done += (uint64_t)n;
        } else if (cur < vrom.total_size) {
            size_t lo = 0, hi = vrom.n_extents;
            while (lo < hi) {
                size_t mid = lo + (hi - lo) / 2;
                if (vrom.extents[mid].v_off <= cur) lo = mid + 1;
                else hi = mid;
            }
            if (lo > 0 && cur < vrom.extents[lo - 1].v_off + vrom.extents[lo - 1].size) {
                const VromExtent *ext = &vrom.extents[lo - 1];
                uint64_t chunk = (ext->v_off + ext->size) - cur;
                if (chunk > rem) chunk = rem;
                if (ext->memory) {
                    memcpy(dst + done, ext->memory + (cur - ext->v_off), (size_t)chunk);
                    done += chunk;
                    continue;
                }
                int oflags = O_RDONLY | O_CLOEXEC;
#ifdef O_NOFOLLOW
                oflags |= O_NOFOLLOW;
#endif
                int efd = open(ext->path, oflags);
                if (efd < 0) return -1;
                struct stat fst;
                if (fstat(efd, &fst) != 0) {
                    int err = errno;
                    close(efd);
                    errno = err;
                    return -1;
                }
                if (!S_ISREG(fst.st_mode)) {
                    close(efd);
                    errno = EINVAL;
                    return -1;
                }
                uint64_t edone = 0;
                while (edone < chunk) {
                    ssize_t n = pread(efd, dst + done + edone, (size_t)(chunk - edone),
                                      (off_t)(cur - ext->v_off + edone));
                    if (n < 0 && errno == EINTR) continue;
                    if (n <= 0) {
                        int err = (n < 0) ? errno : EIO;
                        if (n == 0)
                            fs_warn("vrom override file '%s' truncated (expected %llu bytes)",
                                    ext->path, (unsigned long long)ext->size);
                        close(efd);
                        errno = err;
                        return -1;
                    }
                    edone += (uint64_t)n;
                }
                close(efd);
                done += edone;
            } else {
                uint64_t next_off = (lo < vrom.n_extents) ? vrom.extents[lo].v_off : vrom.total_size;
                uint64_t chunk = next_off - cur;
                if (chunk > rem) chunk = rem;
                memset(dst + done, 0, (size_t)chunk);
                done += chunk;
            }
        } else {
            break;
        }
    }
    *out_done = done;
    return 0;
}

/* startup timing: the frontend notes when the ROM is ready (platform/qol_plat.c); nothing here */
__attribute__((weak, noinline)) void plat_startup_mark_rom(void) {}

/* Locate the RomFS level-3 image and the ExeFS inside the ROM.  Called with fs_lock held. */
static void rom_open_locked(void) {
    if (rom.ready)
        return;
    const char *path = getenv("ALBW_ROM");
    static char cfg_path[4096];
    if (!path || !*path) {
        /* started without run.sh: the ROM recorded by build.sh ($XDG_CONFIG_HOME or
         * ~/.config/albw-port/rom_path), then rom.3ds in the working directory */
        char f[4096];
        const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
        f[0] = 0;
        if (xdg && *xdg) snprintf(f, sizeof f, "%s/albw-port/rom_path", xdg);
        else if (home && *home) snprintf(f, sizeof f, "%s/.config/albw-port/rom_path", home);
        FILE *cf = f[0] ? fopen(f, "r") : NULL;
        if (cf) {
            if (fgets(cfg_path, sizeof cfg_path, cf)) cfg_path[strcspn(cfg_path, "\r\n")] = 0;
            fclose(cf);
        }
        path = cfg_path[0] ? cfg_path : ROM_DEFAULT_PATH;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        ROM_FATAL(path, ROM_WHY_OPEN, "fs: cannot open the ROM '%s' (%s); set ALBW_ROM to your decrypted .3ds/.cxi",
                      path, strerror(errno));
    uint8_t h[0x200];
    if (read_exact(fd, h, sizeof h, 0) != 0)
        ROM_FATAL(path, ROM_WHY_NOT3DS, "fs: ROM '%s' is too small", path);

    uint64_t ncch;
    if (!memcmp(h + 0x100, "NCSD", 4)) {
        ncch = (uint64_t)rd32(h + 0x120) * 0x200; /* partition 0 (the game, CXI) */
    } else if (!memcmp(h + 0x100, "NCCH", 4)) {
        ncch = 0;                                  /* bare .cxi */
    } else {
        ROM_FATAL(path, ROM_WHY_NOT3DS, "fs: '%s' is neither an NCSD (.3ds) nor an NCCH (.cxi) image", path);
    }
    uint8_t n[0x200];
    if (read_exact(fd, n, sizeof n, ncch) != 0 || memcmp(n + 0x100, "NCCH", 4) != 0)
        ROM_FATAL(path, ROM_WHY_NOT3DS, "fs: ROM '%s': no NCCH header at 0x%llx", path, (unsigned long long)ncch);

    /* product code (NCCH +0x150). The game code is built from the European release (CTR-P-BZLP). The American one
     * (CTR-P-BZLE) has the same World/ and Archive/ files byte for byte; only its region and language folders are
     * named US... (sdk/rom_region.c makes the game ask for those). */
    int usa = 0;
    if (!memcmp(n + 0x150, "CTR-", 4)) {
        if (memcmp(n + 0x150, "CTR-P-BZL", 9))
            ROM_FATAL(path, ROM_WHY_OTHER_GAME, "fs: '%s' is another game (%.10s): the European or American A Link Between Worlds (CTR-P-BZLP / CTR-P-BZLE) is needed", path, (const char *)n + 0x150);
        if (n[0x159] == 'J')
            ROM_FATAL(path, ROM_WHY_JPN, "fs: '%s' is the Japanese release (%.10s): only the European and American ones (CTR-P-BZLP / CTR-P-BZLE) work", path,
                      (const char *)n + 0x150);
        /* only P and E: any other release (Korean K, ...) has other region folders the game would not find */
        if (n[0x159] != 'P' && n[0x159] != 'E')
            ROM_FATAL(path, ROM_WHY_OTHER_RELEASE, "fs: '%s' is another release (%.10s): only the European and American ones (CTR-P-BZLP / CTR-P-BZLE) work",
                      path, (const char *)n + 0x150);
        usa = n[0x159] == 'E';
    }

    rom.exefs_off = ncch + (uint64_t)rd32(n + 0x1A0) * 0x200;
    rom.exefs_size = (uint64_t)rd32(n + 0x1A4) * 0x200;

    uint64_t romfs = ncch + (uint64_t)rd32(n + 0x1B0) * 0x200;
    uint64_t romfs_size = (uint64_t)rd32(n + 0x1B4) * 0x200;
    if (romfs_size == 0)
        ROM_FATAL(path, ROM_WHY_NOT3DS, "fs: ROM '%s' has no RomFS", path);
    uint8_t iv[0x60];
    /* Some decryption tools leave the NCCH NoCrypto flag (0x18F bit 2) clear, so plaintext is
     * detected from the IVFC magic instead. */
    if (read_exact(fd, iv, sizeof iv, romfs) != 0 || memcmp(iv, "IVFC", 4) != 0 ||
        rd32(iv + 4) != 0x10000)
        ROM_FATAL(path, ROM_WHY_ENCRYPTED, "fs: ROM '%s': no plaintext RomFS IVFC header at 0x%llx (encrypted dump?)",
                      path, (unsigned long long)romfs);
    /* IVFC: master hash size at 0x08; level 3 = {u64 logical off, u64 size, u32 log2 block}
     * at 0x3C/0x44/0x4C.  Level 3 data follows the 0x60-byte header and the master hash,
     * aligned to the level-3 block size. */
    uint32_t master = rd32(iv + 0x08);
    uint64_t l3_size = rd64(iv + 0x44);
    uint32_t l3_log2 = rd32(iv + 0x4C);
    if (l3_log2 < 4 || l3_log2 > 24)
        ROM_FATAL(path, ROM_WHY_ENCRYPTED, "fs: ROM '%s': bad IVFC level-3 block size 2^%u", path, l3_log2);
    uint64_t blk = (uint64_t)1 << l3_log2;
    uint64_t l3 = (0x60 + (uint64_t)master + blk - 1) & ~(blk - 1);
    if (l3 + l3_size > romfs_size)
        ROM_FATAL(path, ROM_WHY_CUT, "fs: ROM '%s': RomFS level 3 exceeds the RomFS", path);
    rom.romfs_l3_off = romfs + l3;
    rom.romfs_l3_size = l3_size;

    uint8_t l3h[4];
    if (read_exact(fd, l3h, 4, rom.romfs_l3_off) != 0 || rd32(l3h) != 0x28)
        ROM_FATAL(path, ROM_WHY_ENCRYPTED, "fs: ROM '%s': RomFS level-3 header not found at 0x%llx", path,
                      (unsigned long long)rom.romfs_l3_off);
    uint8_t last;   /* a cut-off dump passes the header checks and fails much later, in the middle of a load */
    if (l3_size && read_exact(fd, &last, 1, rom.romfs_l3_off + l3_size - 1) != 0)
        ROM_FATAL(path, ROM_WHY_CUT, "fs: ROM '%s' is cut off: its data should reach %llu MB (an incomplete dump or copy)", path,
                  (unsigned long long)((rom.romfs_l3_off + l3_size) >> 20));
    rom.fd = fd;
    rom.usa = usa;
    rom.ready = 1;
    plat_startup_mark_rom();
    snprintf(rom.path, sizeof rom.path, "%s", path);
    vrom_init_locked();
    if (getenv("ALBW_SELFTEST_PREAD")) selftest_pread(fd, rom.romfs_l3_off);
    if (usa) fprintf(stderr, "fs: American (USA) release\n");
    fs_log("ROM %s: RomFS level 3 at 0x%llx size 0x%llx, ExeFS at 0x%llx", path,
           (unsigned long long)rom.romfs_l3_off, (unsigned long long)rom.romfs_l3_size,
           (unsigned long long)rom.exefs_off);
}

/* The path of the ROM the game runs from (opened on first use), for native code that reads
 * RomFS files itself: runtime/neighbour_terrain.c through native/assets/romfs.c. */
const char *albw_rom_path(void) {
    pthread_mutex_lock(&fs_lock);
    rom_open_locked();
    pthread_mutex_unlock(&fs_lock);
    return rom.path;
}

/* 1 = the ROM is the American release (opened on first use) */
int albw_rom_usa(void) {
    pthread_mutex_lock(&fs_lock);
    rom_open_locked();
    int usa = rom.usa;
    pthread_mutex_unlock(&fs_lock);
    return usa;
}

/* Find an ExeFS section by name ("icon", "banner", "logo", ".code").  fs_lock held. */
static int rom_exefs_find_locked(const char *name, uint64_t *off, uint64_t *size) {
    uint8_t h[0x200];
    if (rom.exefs_size == 0 || read_exact(rom.fd, h, sizeof h, rom.exefs_off) != 0)
        return -1;
    for (int i = 0; i < 10; i++) {
        const uint8_t *e = h + i * 16;
        if (e[0] && !strncmp((const char *)e, name, 8)) {
            *off = rom.exefs_off + 0x200 + rd32(e + 8);
            *size = rd32(e + 12);
            return 0;
        }
    }
    return -1;
}

/* ---------------------------------------------------------------------------------------------
 * host save directory
 * ------------------------------------------------------------------------------------------- */
static char save_root[PATH_MAX];

static int mkdir_p(const char *path) {
    char tmp[PATH_MAX];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof tmp)
        return -1;
    memcpy(tmp, path, len + 1);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
                return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
        return -1;
    return 0;
}

/* fs_lock held */
/* A save folder that cannot be written ends in the game's own error screen (err:f CACA0005), which does
 * not say why: say why here. A folder that already holds a game and is only read-only still starts, with
 * a warning. */
static void check_save_root(const char *root) {
    struct stat st;
    if (stat(root, &st) != 0 || !S_ISDIR(st.st_mode))
        runtime_fatal("fs: the save directory '%s' is not a folder", root);
    char p[PATH_MAX];
    if (snprintf(p, sizeof p, "%s/.write-test", root) >= (int)sizeof p)
        return;
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        close(fd);
        unlink(p);
        return;
    }
    int err = errno;
    snprintf(p, sizeof p, "%s/savedata.format", root);
    if (stat(p, &st) != 0)
        runtime_fatal("fs: cannot write to the save directory '%s' (%s)", root, strerror(err));
    fs_warn("cannot write to the save directory %s (%s): the game will not be able to save", root, strerror(err));
}

static const char *save_root_locked(void) {
    if (save_root[0])
        return save_root;
    const char *e = getenv("ALBW_SAVE_DIR");
    int r;
    if (e && *e) {
        r = snprintf(save_root, sizeof save_root, "%s", e);
    } else {
        const char *home = getenv("HOME");
        r = snprintf(save_root, sizeof save_root, "%s/.local/share/albw-port/save",
                     home && *home ? home : ".");
    }
    if (r < 0 || (size_t)r >= sizeof save_root)
        runtime_fatal("fs: save directory path too long");
    strip_trailing_separators(save_root, (size_t)r);
    if (mkdir_p(save_root) != 0)
        runtime_fatal("fs: cannot create the save directory '%s' (%s)", save_root,
                      strerror(errno));
    check_save_root(save_root);
    fs_log("save directory %s", save_root);
    return save_root;
}

/* Names of the folders directly inside `dir` (at most `max`, names cut to 63 characters): the
 * Esc > File > Save set list. Returns how many. */
static char (*list_out)[64];
static int list_n, list_max;
static int list_cb(const char *path, const struct stat *st, int type, struct FTW *f) {
    (void)st;
    if (f->level == 1 && (type == FTW_D || type == 5 /* FTW_DP: what the Windows loader's nftw reports for folders */) && list_n < list_max) snprintf(list_out[list_n++], 64, "%s", path + f->base);
    return 0;
}
int albw_list_subdirs(const char *dir, char (*names)[64], int max) {
    list_out = names; list_n = 0; list_max = max;
    nftw(dir, list_cb, 4, FTW_PHYS);
    return list_n;
}

/* The save folder in use (Esc > File > Save set reads and writes the game's save files here). */
const char *albw_save_root(void) {
    pthread_mutex_lock(&fs_lock);
    const char *r = save_root_locked();
    pthread_mutex_unlock(&fs_lock);
    return r;
}

static int rm_entry(const char *p, const struct stat *st, int flag, struct FTW *ftw) {
    (void)st; (void)flag;
    if (ftw->level == 0) return 0;   /* dir itself stays (Windows' remove() refuses a folder: the format then failed) */
    return remove(p);
}

/* delete everything under dir (dir itself is kept / recreated) */
static int wipe_dir(const char *dir) {
    struct stat st;
    if (lstat(dir, &st) == 0 && nftw(dir, rm_entry, 16, FTW_DEPTH | FTW_PHYS) != 0)
        return -1;
    return mkdir_p(dir);
}

/* The parameters the game formats with (003C7C84: 4 files, 1 folder, duplicated) */
static int write_format_record(const char *fmt, uint32_t block_size, uint32_t dirs, uint32_t files,
                               uint32_t dir_buckets, uint32_t file_buckets, uint32_t duplicate) {
    FILE *f = fopen(fmt, "w");
    if (!f) return -1;
    int bad = fprintf(f, "block_size %u\ndirs %u\nfiles %u\ndir_buckets %u\nfile_buckets %u\nduplicate %u\n",
                      block_size, dirs, files, dir_buckets, file_buckets, duplicate) < 0;
    if (!bad) bad = fflush(f) != 0 || fsync(fileno(f)) != 0;
    return fclose(f) != 0 || bad ? -1 : 0;
}
static int format_record_ok(const char *fmt) {
    unsigned v[6];
    FILE *f = fopen(fmt, "r");   /* not stat(): the 32-bit one fails on a file system with large inode numbers */
    if (!f) return 0;
    int n = fscanf(f, "block_size %u dirs %u files %u dir_buckets %u file_buckets %u duplicate %u",
                   &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]);
    fclose(f);
    return n == 6;
}

#include "save_guard.h"
/* fs_lock held. Once per run, before the game looks at its save data: back the saves up, repair a damaged one, and
 * write a lost format record again. Without this the game resets every save (GitHub #139). */
static void saves_ready_locked(void) {
    static int done;
    if (done) return;
    done = 1;
    const char *root = save_root_locked();
    char msg[PATH_MAX + 128], fmt[PATH_MAX];
    int n = sg_start(root, msg, sizeof msg);
    if (n < 0)
        runtime_fatal("fs: %s. Close any program that uses it (a sync or backup tool) and start again. Your saves were not changed.", msg);
    if (!n || snprintf(fmt, sizeof fmt, "%s/savedata.format", root) >= (int)sizeof fmt || format_record_ok(fmt)) return;
    fs_warn("%s is missing or damaged: written again, the saves are kept", fmt);
    if (write_format_record(fmt, 512, 1, 4, 3, 5, 1))
        runtime_fatal("fs: cannot write '%s' (%s). Your saves were not changed.", fmt, strerror(errno));
}

/* Convert a LowPath (ASCII or UTF-16, game memory) to a safe relative host path in out.
 * Leading/duplicate '/' are dropped; "." components skipped; ".." rejected.  Returns 0 or -1. */
static int lowpath_to_rel(uint32_t type, const void *data, uint32_t size, char *out, size_t cap) {
    char utf8[PATH_MAX];
    size_t n = 0;
    if (!data && size)
        return -1;
    if (type == PATH_ASCII) {
        const char *s = data;
        for (uint32_t i = 0; i < size && s[i]; i++) {
            if (n + 1 >= sizeof utf8)
                return -1;
            utf8[n++] = s[i];
        }
    } else if (type == PATH_UTF16) {
        const uint8_t *s = data;
        uint32_t cnt = size / 2;
        for (uint32_t i = 0; i < cnt; i++) {
            uint32_t c = (uint32_t)s[2 * i] | (uint32_t)s[2 * i + 1] << 8;
            if (c == 0)
                break;
            if (c >= 0xD800 && c < 0xDC00 && i + 1 < cnt) {
                uint32_t c2 = (uint32_t)s[2 * i + 2] | (uint32_t)s[2 * i + 3] << 8;
                if (c2 >= 0xDC00 && c2 < 0xE000) {
                    c = 0x10000 + ((c - 0xD800) << 10) + (c2 - 0xDC00);
                    i++;
                }
            }
            if (n + 4 >= sizeof utf8)
                return -1;
            if (c < 0x80) {
                utf8[n++] = (char)c;
            } else if (c < 0x800) {
                utf8[n++] = (char)(0xC0 | c >> 6);
                utf8[n++] = (char)(0x80 | (c & 0x3F));
            } else if (c < 0x10000) {
                utf8[n++] = (char)(0xE0 | c >> 12);
                utf8[n++] = (char)(0x80 | ((c >> 6) & 0x3F));
                utf8[n++] = (char)(0x80 | (c & 0x3F));
            } else {
                utf8[n++] = (char)(0xF0 | c >> 18);
                utf8[n++] = (char)(0x80 | ((c >> 12) & 0x3F));
                utf8[n++] = (char)(0x80 | ((c >> 6) & 0x3F));
                utf8[n++] = (char)(0x80 | (c & 0x3F));
            }
        }
    } else if (type == PATH_EMPTY) {
        n = 0;
    } else {
        return -1;
    }
    utf8[n] = 0;

    size_t o = 0;
    const char *p = utf8;
    while (*p) {
        while (*p == '/' || *p == '\\')
            p++;
        if (!*p)
            break;
        const char *q = p;
        while (*q && *q != '/' && *q != '\\')
            q++;
        size_t len = (size_t)(q - p);
        if (len == 1 && p[0] == '.') {
            p = q;
            continue;
        }
        if (len == 2 && p[0] == '.' && p[1] == '.')
            return -1;
        if (o + len + 2 > cap)
            return -1;
        if (o)
            out[o++] = '/';
        memcpy(out + o, p, len);
        o += len;
        p = q;
    }
    if (cap == 0)
        return -1;
    out[o] = 0;
    return 0;
}

/* ---------------------------------------------------------------------------------------------
 * archive table (archive handle = u64 {lo = ARCH_TAG | index+1, hi = 0})
 * ------------------------------------------------------------------------------------------- */
enum { ARCH_FREE = 0, ARCH_ROM, ARCH_HOST };

#define MAX_ARCHIVES 32
#define ARCH_TAG 0x41000000u

static struct {
    int kind;
    uint32_t id;
    char dir[PATH_MAX]; /* ARCH_HOST: archive root */
} archives[MAX_ARCHIVES];

/* fs_lock held; returns the slot or NULL */
static int arch_lookup_locked(uint32_t lo, uint32_t hi) {
    if (hi != 0 || (lo & 0xFF000000u) != ARCH_TAG)
        return -1;
    uint32_t i = (lo & 0xFFFFFFu) - 1;
    if (i >= MAX_ARCHIVES || archives[i].kind == ARCH_FREE)
        return -1;
    return (int)i;
}

/* Directory of a host-backed archive (fs_lock held).  Returns 0, or a result code. */
static int32_t arch_host_dir_locked(uint32_t id, uint32_t ptype, const void *path, uint32_t psize,
                                    char *dir, size_t cap, int for_open) {
    const char *root = save_root_locked();
    int r;
    switch (id) {
    case ARCHIVE_SAVE_DATA: {
        r = snprintf(dir, cap, "%s/savedata", root);
        if (for_open) {
            char fmt[PATH_MAX];
            saves_ready_locked();
            snprintf(fmt, sizeof fmt, "%s/savedata.format", root);
            if (!format_record_ok(fmt))
                return RES_NOT_FORMATTED;
        }
        break;
    }
    case ARCHIVE_EXT_SAVE_DATA:
    case ARCHIVE_SHARED_EXT_SAVE: {
        /* binary path {u32 media type, u32 save id low, u32 save id high} */
        if (ptype != PATH_BINARY || psize < 12 || !path)
            return RES_PATH_NOT_FOUND;
        const uint8_t *b = path;
        r = snprintf(dir, cap, "%s/%s/%08x_%08x", root,
                     id == ARCHIVE_EXT_SAVE_DATA ? "extdata" : "sharedext", rd32(b + 8),
                     rd32(b + 4));
        break;
    }
    case ARCHIVE_SDMC:
        r = snprintf(dir, cap, "%s/sdmc", root);
        break;
    default:
        return RES_PATH_NOT_FOUND;
    }
    if (r < 0 || (size_t)r >= cap)
        return RES_PATH_NOT_FOUND;
    if (for_open && mkdir_p(dir) != 0) {
        fs_warn("cannot create archive directory %s: %s", dir, strerror(errno));
        return RES_OUT_OF_RESOURCE;
    }
    return RES_OK;
}

/* host path of an archive-relative LowPath (fs_lock held) */
static int32_t arch_host_path_locked(int a, uint32_t ptype, const void *path, uint32_t psize,
                                     char *out, size_t cap) {
    char rel[PATH_MAX];
    if (archives[a].kind != ARCH_HOST || lowpath_to_rel(ptype, path, psize, rel, sizeof rel) != 0)
        return RES_PATH_NOT_FOUND;
    int r = snprintf(out, cap, "%s%s%s", archives[a].dir, rel[0] ? "/" : "", rel);
    if (r < 0 || (size_t)r >= cap)
        return RES_PATH_NOT_FOUND;
    return RES_OK;
}

static int32_t errno_result(int e, int is_file) {
    switch (e) {
    case ENOENT:
        return is_file ? RES_FILE_NOT_FOUND : RES_PATH_NOT_FOUND;
    case ENOTDIR:
    case EISDIR:
        return RES_PATH_NOT_FOUND;
    case EEXIST:
        return RES_ALREADY_EXISTS;
    case EACCES:
    case EPERM:
    case EROFS:
        return RES_ACCESS_DENIED;
    default:
        return RES_OUT_OF_RESOURCE;
    }
}

/* ---------------------------------------------------------------------------------------------
 * file / directory handle table (handle = HANDLE_TAG | index+1)
 * Persisted verbatim in FSH1 save-state sections: keep existing values stable and append new kinds.
 * ------------------------------------------------------------------------------------------- */
enum { H_FREE = 0, H_ROM = 1, H_HOST = 2, H_DIR = 3, H_VROM = 4 };

#define MAX_HANDLES 256
#define HANDLE_TAG 0x46000000u

static struct {
    int kind;
    int closed; /* the session was closed (Close command), slot not yet released (CloseHandle) */
    int fd;     /* H_HOST */
    int writable;
    uint64_t base, size; /* H_ROM: absolute region in the ROM */
} handles[MAX_HANDLES];

/* Read n bytes at off of the RomFS level-3 image matching the currently open RomFS handle
 * (raw ROM for an H_ROM handle, or the virtual override image for an H_VROM handle):
 * runtime/savestate.c repairs the game's cached metadata tables after albw_fs_ss_load() so a
 * stock save loaded while overrides are enabled is never rewritten with virtual offsets. 0 = ok. */
/* Perf metrics (docs/specs/SPEC-perf-metrics.md 4.3): RomFS reads (ROM / VROM handles, any thread) as 32-bit
 * relaxed atomic counters - reads, bytes (wrapping: perf.c takes unsigned deltas per present), microseconds,
 * and microseconds on the main game thread (os.c) - polled by perf.c through albw_fs_romfs_stats. No hook is
 * called from here. Durations on CLOCK_MONOTONIC, never timestamps. */
static uint32_t g_rfs_n, g_rfs_bytes, g_rfs_us, g_rfs_main_us;
int albw_os_is_main_thread(void);   /* sdk/os.c */
static uint64_t rfs_now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000u;
}
static void rfs_note(uint64_t t0_us, uint64_t bytes) {
    uint64_t t = rfs_now_us();
    uint32_t us = t > t0_us ? (uint32_t)(t - t0_us) : 0;
    __atomic_fetch_add(&g_rfs_n, 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_rfs_bytes, (uint32_t)bytes, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_rfs_us, us, __ATOMIC_RELAXED);
    if (albw_os_is_main_thread()) __atomic_fetch_add(&g_rfs_main_us, us, __ATOMIC_RELAXED);
}
void albw_fs_romfs_stats(uint32_t out[4]) {   /* reads, bytes, us, main-thread us */
    out[0] = __atomic_load_n(&g_rfs_n, __ATOMIC_RELAXED);
    out[1] = __atomic_load_n(&g_rfs_bytes, __ATOMIC_RELAXED);
    out[2] = __atomic_load_n(&g_rfs_us, __ATOMIC_RELAXED);
    out[3] = __atomic_load_n(&g_rfs_main_us, __ATOMIC_RELAXED);
}

int albw_fs_romfs_read(uint64_t off, void *buf, size_t n) {
    pthread_mutex_lock(&fs_lock);
    rom_open_locked();
    int has_vrom = 0, has_raw = 0;
    for (int i = 0; i < MAX_HANDLES; i++) {
        if (handles[i].closed) continue;
        if (handles[i].kind == H_VROM) has_vrom = 1;
        else if (handles[i].kind == H_ROM && handles[i].base == rom.romfs_l3_off &&
                 handles[i].size == rom.romfs_l3_size) has_raw = 1;
    }
    int vactive = vrom.active;
    uint64_t vtotal = vrom.total_size;
    uint64_t rsize = rom.romfs_l3_size;
    uint64_t roff = rom.romfs_l3_off;
    pthread_mutex_unlock(&fs_lock);
    if (has_vrom == has_raw || (has_vrom && !vactive)) return -1;
    int use_vrom = has_vrom;
    uint64_t lim = use_vrom ? vtotal : rsize;
    if (off > lim || n > lim - off) return -1;
    uint64_t t0 = rfs_now_us();
    int rc;
    if (!use_vrom) rc = read_exact(rom.fd, buf, n, roff + off);
    else {
        uint64_t done = 0;
        rc = vrom_read(off, buf, n, &done) != 0 || done != n ? -1 : 0;
    }
    rfs_note(t0, n);
    return rc;
}

/* fs_lock held; returns the handle value or 0 */
static uint32_t handle_alloc_locked(int kind) {
    for (int i = 0; i < MAX_HANDLES; i++) {
        if (handles[i].kind == H_FREE) {
            memset(&handles[i], 0, sizeof handles[i]);
            handles[i].kind = kind;
            handles[i].fd = -1;
            return HANDLE_TAG | (uint32_t)(i + 1);
        }
    }
    fs_warn("handle table full (%d open files)", MAX_HANDLES);
    return 0;
}

/* fs_lock held; returns the slot index or -1 */
static int handle_lookup_locked(uint32_t h, int allow_closed) {
    if ((h & 0xFF000000u) != HANDLE_TAG)
        return -1;
    uint32_t i = (h & 0xFFFFFFu) - 1;
    if (i >= MAX_HANDLES || handles[i].kind == H_FREE)
        return -1;
    if (handles[i].closed && !allow_closed)
        return -1;
    return (int)i;
}

static void handle_close_locked(int i) {
    if (handles[i].kind == H_HOST && handles[i].fd >= 0)
        close(handles[i].fd);
    handles[i].fd = -1;
    handles[i].closed = 1;
}

/* ---------------------------------------------------------------------------------------------
 * shared open logic
 * ------------------------------------------------------------------------------------------- */

/* Open an archive by id/path: returns result, *slot on success.  fs_lock held. */
static int32_t archive_open_locked(uint32_t id, uint32_t ptype, const void *path, uint32_t psize,
                                   int *slot) {
    int i;
    for (i = 0; i < MAX_ARCHIVES && archives[i].kind != ARCH_FREE; i++)
        ;
    if (i == MAX_ARCHIVES) {
        fs_warn("archive table full");
        return RES_OUT_OF_RESOURCE;
    }
    if (id == ARCHIVE_SELF_NCCH) {
        rom_open_locked();
        archives[i].kind = ARCH_ROM;
    } else {
        int32_t r = arch_host_dir_locked(id, ptype, path, psize, archives[i].dir,
                                         sizeof archives[i].dir, 1);
        if (r != RES_OK)
            return r;
        archives[i].kind = ARCH_HOST;
    }
    archives[i].id = id;
    *slot = i;
    return RES_OK;
}

/* Open a file inside an open archive.  fs_lock held. */
static int32_t file_open_locked(int a, uint32_t ptype, const void *path, uint32_t psize,
                                uint32_t flags, uint32_t *out) {
    if (archives[a].kind == ARCH_ROM) {
        /* SelfNCCH file path: binary {u32 type, char name[8]}: 0 = RomFS, 1 = ExeFS .code,
         * 2 = ExeFS section by name (the game opens "icon" in 003C7EEC). */
        if (ptype != PATH_BINARY || psize < 4 || !path)
            return RES_PATH_NOT_FOUND;
        const uint8_t *b = path;
        uint32_t type = rd32(b);
        uint64_t off, size;
        if (flags & (OPEN_WRITE | OPEN_CREATE))
            return RES_ACCESS_DENIED;
        if (type == 0) {
            off = rom.romfs_l3_off;
            size = rom.romfs_l3_size;
        } else if (type == 1 || type == 2) {
            char name[9] = ".code";
            if (type == 2) {
                if (psize < 12)
                    return RES_PATH_NOT_FOUND;
                memcpy(name, b + 4, 8);
                name[8] = 0;
            }
            if (rom_exefs_find_locked(name, &off, &size) != 0)
                return RES_FILE_NOT_FOUND;
        } else {
            return RES_PATH_NOT_FOUND;
        }
        uint32_t h = handle_alloc_locked((type == 0 && vrom.active) ? H_VROM : H_ROM);
        if (!h)
            return RES_OUT_OF_RESOURCE;
        int i = handle_lookup_locked(h, 0);
        if (type == 0 && vrom.active) {
            handles[i].base = 0;
            handles[i].size = vrom.total_size;
        } else {
            handles[i].base = off;
            handles[i].size = size;
        }
        *out = h;
        return RES_OK;
    }

    char hp[PATH_MAX];
    int32_t r = arch_host_path_locked(a, ptype, path, psize, hp, sizeof hp);
    if (r != RES_OK)
        return r;
    int oflags = O_CLOEXEC | ((flags & OPEN_WRITE) ? O_RDWR : O_RDONLY);
    if (flags & OPEN_CREATE)
        oflags |= O_CREAT;
    struct stat st;
    if (stat(hp, &st) == 0 && S_ISDIR(st.st_mode))
        return RES_FILE_NOT_FOUND;
    int fd = open(hp, oflags, 0644);
    if (fd < 0)
        return errno_result(errno, 1);
    uint32_t h = handle_alloc_locked(H_HOST);
    if (!h) {
        close(fd);
        return RES_OUT_OF_RESOURCE;
    }
    int i = handle_lookup_locked(h, 0);
    handles[i].fd = fd;
    handles[i].writable = (flags & OPEN_WRITE) != 0;
    *out = h;
    return RES_OK;
}

/* ===========================================================================================
 * fs:USER session commands
 * =========================================================================================== */

/* USA 0010412C (EU 0010412C) fs:USER InitializeWithSdkVersion (cmd 0x08610042).
 * int32 (u32 *session, u32 sdk_version).  asm: r1 -> cmd[1], process-id descriptor.
 * Native: nothing to initialise (the ROM and save dir are opened lazily).  Confidence: high. */
int32_t func_0010412C(const uint32_t *session, uint32_t sdk_version) {
    fs_log("Initialize sdk=0x%08x", sdk_version);
    return RES_OK;
}

/* USA 001020F0 (EU 001020F0) fs:USER SetPriority (cmd 0x08620040).
 * int32 (u32 *session, u32 priority).  Native: no I/O priorities.  Confidence: high. */
int32_t func_001020F0(const uint32_t *session, uint32_t priority) {
    return RES_OK;
}

/* USA 00110740 (EU 00110740) fs:USER GetPriority (cmd 0x08630000).
 * int32 (u32 *session, u32 *out_priority); out = cmd[2].  Confidence: high. */
int32_t func_00110740(const uint32_t *session, uint32_t *out_priority) {
    if (out_priority)
        *out_priority = 0;
    return RES_OK;
}

/* USA 0010F7EC (EU 0010F7EC) fs:USER OpenFileDirectly (cmd 0x08030204).
 * int32 (u32 *session, u32 *out_handle, u32 transaction, u32 archive_id,
 *        u32 arch_path_type, const void *arch_path, u32 arch_path_size,
 *        u32 file_path_type, const void *file_path, u32 file_path_size,
 *        u32 open_flags, u32 attributes)
 * asm: r2,r3 -> cmd[1],cmd[2]; stack0 -> cmd[3]; stack1 -> cmd[10] (buffer of size stack2);
 *      stack2 -> cmd[4]; stack3 -> cmd[5]; stack4 -> cmd[12] (size stack5); stack5 -> cmd[6];
 *      stack6/7 -> cmd[7]/cmd[8]; out handle = cmd[3].
 * Callers: 0010DC6C / 0010EC5C (MountRom: archive 3, empty path, binary {0,0,0} = RomFS),
 *          003C8BF0 (ngword: archive 0x2345678A, another title's content -> not available here).
 * Native: the RomFS "file" is the IVFC level-3 image of the ROM; the SDK parses it itself.
 * Confidence: high. */
int32_t func_0010F7EC(const uint32_t *session, uint32_t *out_handle, uint32_t transaction,
                      uint32_t archive_id, uint32_t arch_path_type, const void *arch_path,
                      uint32_t arch_path_size, uint32_t file_path_type, const void *file_path,
                      uint32_t file_path_size, uint32_t open_flags, uint32_t attributes) {
    pthread_mutex_lock(&fs_lock);
    int a;
    int32_t r = archive_open_locked(archive_id, arch_path_type, arch_path, arch_path_size, &a);
    uint32_t h = 0;
    if (r == RES_OK) {
        r = file_open_locked(a, file_path_type, file_path, file_path_size, open_flags, &h);
        archives[a].kind = ARCH_FREE; /* the temporary archive is not kept */
    }
    pthread_mutex_unlock(&fs_lock);
    fs_log("OpenFileDirectly archive=0x%08x ptype=%u flags=%u -> 0x%08x handle 0x%08x", archive_id,
           file_path_type, open_flags, (uint32_t)r, h);
    if (r == RES_OK && out_handle)
        *out_handle = h;
    return r;
}

/* ===========================================================================================
 * fs:USER archive commands
 * =========================================================================================== */

/* USA 003C9764 (EU 003C9740) fs:USER OpenArchive (cmd 0x080C00C2).
 * int32 (u32 *session, u32 out_archive[2], u32 archive_id, u32 path_type, const void *path,
 *        u32 path_size)
 * asm: r2,r3 -> cmd[1],cmd[2]; stack1 -> cmd[3]; stack0 = path buffer; u64 out = cmd[2..3]
 *      stored with strd to r1.
 * Callers: 003C95F8 (SaveData 4, empty path), 003C9544 (SharedExtSaveData 7, binary path),
 *          003C7EEC (SelfNCCH 3).  Not-formatted SaveData returns desc 0x154 so that 0025C4BC
 *          formats it (first boot).  Confidence: high. */
int32_t func_003C9764(const uint32_t *session, uint32_t *out_archive, uint32_t archive_id,
                      uint32_t path_type, const void *path, uint32_t path_size) {
    pthread_mutex_lock(&fs_lock);
    int a = -1;
    int32_t r = archive_open_locked(archive_id, path_type, path, path_size, &a);
    pthread_mutex_unlock(&fs_lock);
    fs_log("OpenArchive id=0x%08x ptype=%u -> 0x%08x slot %d", archive_id, path_type, (uint32_t)r,
           a);
    if (r == RES_OK && out_archive) {
        out_archive[0] = ARCH_TAG | (uint32_t)(a + 1);
        out_archive[1] = 0;
    }
    return r;
}

/* USA 003C97C4 (EU 003C97A0) fs:USER CloseArchive (cmd 0x080E0080).
 * int32 (u32 *session, u32 pad, u32 archive_lo, u32 archive_hi)
 * asm: r1 is reloaded with the header, stm {r1,r2,r3} -> cmd[0..2]: the u64 archive handle is in
 *      the r2:r3 pair and the caller's r1 is unused.
 * Confidence: high. */
int32_t func_003C97C4(const uint32_t *session, uint32_t pad, uint32_t archive_lo,
                      uint32_t archive_hi) {
    pthread_mutex_lock(&fs_lock);
    int a = arch_lookup_locked(archive_lo, archive_hi);
    if (a >= 0)
        archives[a].kind = ARCH_FREE;
    pthread_mutex_unlock(&fs_lock);
    fs_log("CloseArchive 0x%08x -> %s", archive_lo, a >= 0 ? "ok" : "unknown");
    return a >= 0 ? RES_OK : RES_INVALID_HANDLE;
}

/* USA 003C98E4 (EU 003C98C0) fs:USER ControlArchive (cmd 0x080D0144).
 * int32 (u32 *session, u32 pad, u32 archive_lo, u32 archive_hi, u32 action,
 *        const void *in, u32 in_size, void *out, u32 out_size)
 * asm: cmd[1..3] = r2,r3,stack0; cmd[4] = stack2, cmd[5] = stack4; cmd[7] = stack1 (read buffer),
 *      cmd[9] = stack3 (write buffer).  Caller 003C7C28 uses action 0 = CommitSaveData.
 * Native: writes go straight to the host files, which the game has closed by now: commit puts them on the
 * disk and copies a complete set to backup/latest (save_guard.h).  Confidence: high
 * (signature), medium (semantics: no transactional rollback). */
int32_t func_003C98E4(const uint32_t *session, uint32_t pad, uint32_t archive_lo,
                      uint32_t archive_hi, uint32_t action, const void *in, uint32_t in_size,
                      void *out, uint32_t out_size) {
    pthread_mutex_lock(&fs_lock);
    int a = arch_lookup_locked(archive_lo, archive_hi);
    if (a >= 0 && action == 0) {
        for (int i = 0; i < MAX_HANDLES; i++)
            if (handles[i].kind == H_HOST && !handles[i].closed && handles[i].writable)
                fdatasync(handles[i].fd);
    }
    char root[PATH_MAX] = "";
    if (a >= 0 && action == 0 && archives[a].id == ARCHIVE_SAVE_DATA)
        snprintf(root, sizeof root, "%s", save_root_locked());
    pthread_mutex_unlock(&fs_lock);
    if (root[0]) {   /* outside fs_lock: a slow disk must not hold up the game's other reads */
        static pthread_mutex_t commit_lock = PTHREAD_MUTEX_INITIALIZER;
        pthread_mutex_lock(&commit_lock);
        sg_commit(root);
        pthread_mutex_unlock(&commit_lock);
    }
    fs_log("ControlArchive 0x%08x action=%u", archive_lo, action);
    if (a < 0)
        return RES_INVALID_HANDLE;
    if (out && out_size)
        memset(out, 0, out_size);
    return RES_OK;
}

/* USA 003C9950 (EU 003C992C) fs:USER FormatSaveData (cmd 0x084C0242).
 * int32 (u32 *session, u32 archive_id, u32 path_type, const void *path, u32 path_size,
 *        u32 block_size, u32 dirs, u32 files, u32 dir_buckets, u32 file_buckets, u32 duplicate)
 * asm: cmd[1..8] = r1,r2,stack0..stack5; cmd[9] byte = ldrb stack6; cmd[11] = r3 (path buffer).
 * Caller 003C7C84(files=4, dirs=1, duplicate=1) via 0025C4BC / 0025C280.
 * Native: wipe <save>/savedata and record the format parameters.  Confidence: high. */
int32_t func_003C9950(const uint32_t *session, uint32_t archive_id, uint32_t path_type,
                      const void *path, uint32_t path_size, uint32_t block_size, uint32_t dirs,
                      uint32_t files, uint32_t dir_buckets, uint32_t file_buckets,
                      uint32_t duplicate) {
    if (archive_id != ARCHIVE_SAVE_DATA) {
        fs_warn("FormatSaveData on archive 0x%08x not supported", archive_id);
        return RES_PATH_NOT_FOUND;
    }
    pthread_mutex_lock(&fs_lock);
    char dir[PATH_MAX], fmt[PATH_MAX];
    int32_t r = arch_host_dir_locked(archive_id, path_type, path, path_size, dir, sizeof dir, 0);
    if (r == RES_OK) {
        snprintf(fmt, sizeof fmt, "%s/savedata.format", save_root_locked());
        if (sg_before_format(save_root_locked()))
            runtime_fatal("fs: the game wants to reset its save data, but the saves in '%s' cannot be copied to a backup first (%s). Your saves were not changed.", dir, strerror(errno));
        unlink(fmt);
        if (wipe_dir(dir) != 0) {
            fs_warn("cannot reset %s: %s", dir, strerror(errno));
            r = RES_OUT_OF_RESOURCE;
        } else {
            if (write_format_record(fmt, block_size, dirs, files, dir_buckets, file_buckets, duplicate & 0xFF))
                r = RES_OUT_OF_RESOURCE;
        }
    }
    pthread_mutex_unlock(&fs_lock);
    fs_log("FormatSaveData dirs=%u files=%u dup=%u -> 0x%08x", dirs, files, duplicate & 0xFF,
           (uint32_t)r);
    return r;
}

/* USA 003C97F4 (EU 003C97D0) fs:USER GetFormatInfo (cmd 0x084500C2).
 * int32 (u32 *session, u32 *total_size, u32 *dirs, u32 *files, u8 *duplicate,
 *        u32 archive_id, u32 path_type, const void *path, u32 path_size)
 * asm: cmd[1..3] = stack1, stack2, stack4; buffer stack3; outputs cmd[2]->r1, cmd[3]->r2,
 *      cmd[4]->r3, byte cmd[5]->stack0.
 * Caller 004C36DC: files==4 && dirs==1 && duplicate -> save OK, else "needs format".
 * Confidence: high. */
int32_t func_003C97F4(const uint32_t *session, uint32_t *total_size, uint32_t *dirs,
                      uint32_t *files, uint8_t *duplicate, uint32_t archive_id, uint32_t path_type,
                      const void *path, uint32_t path_size) {
    if (archive_id != ARCHIVE_SAVE_DATA)
        return RES_PATH_NOT_FOUND;
    unsigned bs = 0, d = 0, f = 0, db = 0, fb = 0, dup = 0;
    int32_t r = RES_NOT_FORMATTED;
    pthread_mutex_lock(&fs_lock);
    saves_ready_locked();
    char fmt[PATH_MAX];
    snprintf(fmt, sizeof fmt, "%s/savedata.format", save_root_locked());
    FILE *fp = fopen(fmt, "r");
    if (fp) {
        if (fscanf(fp, "block_size %u dirs %u files %u dir_buckets %u file_buckets %u duplicate %u",
                   &bs, &d, &f, &db, &fb, &dup) == 6)
            r = RES_OK;
        fclose(fp);
    }
    pthread_mutex_unlock(&fs_lock);
    fs_log("GetFormatInfo -> 0x%08x files=%u dirs=%u dup=%u", (uint32_t)r, f, d, dup);
    if (r != RES_OK)
        return r;
    if (total_size)
        *total_size = bs; /* only the block size parameter is known; callers ignore it */
    if (dirs)
        *dirs = d;
    if (files)
        *files = f;
    if (duplicate)
        *duplicate = (uint8_t)dup;
    return RES_OK;
}

/* USA 003C99A8 (EU 003C9984) fs:USER OpenFile (cmd 0x080201C2).
 * int32 (u32 *session, u32 *out_handle, u32 transaction, u32 archive_lo, u32 archive_hi,
 *        u32 path_type, const void *path, u32 path_size, u32 open_flags, u32 attributes)
 * asm: cmd[1] = r2; cmd[2..4] = stack0,stack1,stack2; cmd[5] = stack4; cmd[6] = stack5;
 *      cmd[7] = stack6; cmd[9] = stack3 (path buffer); out = cmd[3].  On ARM r3 is unused (the u64
 *      archive handle is 8-aligned, so it starts at stack0); at the C level that is no parameter:
 *      the converted caller 003C9278 (archive object OpenFile) passes 10 arguments, archive handle
 *      first after the transaction. The earlier 11-parameter form with an explicit `pad` shifted
 *      every argument by one (archive handle 0, path type = the path pointer): fatal D8E007F7 at
 *      003CE074 on a first boot (empty save dir), BOOT_LOG64 stop 11.
 * Confidence: high. */
int32_t func_003C99A8(const uint32_t *session, uint32_t *out_handle, uint32_t transaction,
                      uint32_t archive_lo, uint32_t archive_hi, uint32_t path_type,
                      const void *path, uint32_t path_size, uint32_t open_flags,
                      uint32_t attributes) {
    pthread_mutex_lock(&fs_lock);
    int a = arch_lookup_locked(archive_lo, archive_hi);
    uint32_t h = 0;
    int32_t r = a < 0 ? RES_INVALID_HANDLE
                      : file_open_locked(a, path_type, path, path_size, open_flags, &h);
    pthread_mutex_unlock(&fs_lock);
    if (fs_log_level) {
        char rel[PATH_MAX] = "?";
        lowpath_to_rel(path_type, path, path_size, rel, sizeof rel);
        fs_log("OpenFile archive=0x%08x '%s' flags=%u -> 0x%08x handle 0x%08x", archive_lo, rel,
               open_flags, (uint32_t)r, h);
    }
    if (r == RES_OK && out_handle)
        *out_handle = h;
    return r;
}

/* USA 003C96B8 (EU 003C9694) fs:USER CreateFile (cmd 0x08080202).
 * int32 (u32 *session, u32 transaction, u32 archive_lo, u32 archive_hi, u32 path_type,
 *        const void *path, u32 path_size, u32 attributes, u32 size_lo, u32 size_hi)
 * asm: cmd[1..5] = r1,r2,r3,stack0,stack2; cmd[6] = stack3; cmd[7..8] = stack4,stack5 (u64 size);
 *      cmd[10] = stack1 (path buffer).  Caller 003C8E50 (archive object CreateFile).
 * Native: new zero-filled file of the requested size; "already exists" (desc 190) as the save code
 * 006522F4 expects.  Confidence: high. */
int32_t func_003C96B8(const uint32_t *session, uint32_t transaction, uint32_t archive_lo,
                      uint32_t archive_hi, uint32_t path_type, const void *path, uint32_t path_size,
                      uint32_t attributes, uint32_t size_lo, uint32_t size_hi) {
    uint64_t size = (uint64_t)size_hi << 32 | size_lo;
    char hp[PATH_MAX] = "";
    pthread_mutex_lock(&fs_lock);
    int a = arch_lookup_locked(archive_lo, archive_hi);
    int32_t r = a < 0 ? RES_INVALID_HANDLE
                      : arch_host_path_locked(a, path_type, path, path_size, hp, sizeof hp);
    if (r == RES_OK) {
        int fd = open(hp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd < 0) {
            r = errno_result(errno, 0);
        } else {
            if (ftruncate(fd, (off_t)size) != 0) {
                r = errno_result(errno, 1);
                close(fd);
                unlink(hp);
            } else {
                close(fd);
            }
        }
    }
    pthread_mutex_unlock(&fs_lock);
    fs_log("CreateFile '%s' size=%llu -> 0x%08x", hp, (unsigned long long)size, (uint32_t)r);
    return r;
}

/* USA 003C9714 (EU 003C96F0) fs:USER DeleteFile (cmd 0x08040142).
 * int32 (u32 *session, u32 transaction, u32 archive_lo, u32 archive_hi, u32 path_type,
 *        const void *path, u32 path_size)
 * asm: cmd[1..5] = r1,r2,r3,stack0,stack2; cmd[7] = stack1 (path buffer).  Caller 003C8EC0.
 * Confidence: high. */
int32_t func_003C9714(const uint32_t *session, uint32_t transaction, uint32_t archive_lo,
                      uint32_t archive_hi, uint32_t path_type, const void *path,
                      uint32_t path_size) {
    char hp[PATH_MAX] = "";
    pthread_mutex_lock(&fs_lock);
    int a = arch_lookup_locked(archive_lo, archive_hi);
    int32_t r = a < 0 ? RES_INVALID_HANDLE
                      : arch_host_path_locked(a, path_type, path, path_size, hp, sizeof hp);
    if (r == RES_OK) {
        struct stat st;
        if (stat(hp, &st) == 0 && S_ISDIR(st.st_mode))
            r = RES_FILE_NOT_FOUND;
        else if (unlink(hp) != 0)
            r = errno_result(errno, 1);
    }
    pthread_mutex_unlock(&fs_lock);
    fs_log("DeleteFile '%s' -> 0x%08x", hp, (uint32_t)r);
    return r;
}

/* USA 003C9880 (EU 003C985C) fs:USER OpenDirectory (cmd 0x080B0102).
 * int32 (u32 *session, u32 *out_handle, u32 archive_lo, u32 archive_hi, u32 path_type,
 *        const void *path, u32 path_size)
 * asm: cmd[1..3] = r2,r3,stack0; cmd[4] = stack2; cmd[6] = stack1 (path buffer); out = cmd[3].
 * Caller 003C8F6C.  The game never reads directory entries (no Directory::Read wrapper exists),
 * so the handle only records that the directory exists.  Confidence: high. */
int32_t func_003C9880(const uint32_t *session, uint32_t *out_handle, uint32_t archive_lo,
                      uint32_t archive_hi, uint32_t path_type, const void *path,
                      uint32_t path_size) {
    char hp[PATH_MAX] = "";
    uint32_t h = 0;
    pthread_mutex_lock(&fs_lock);
    int a = arch_lookup_locked(archive_lo, archive_hi);
    int32_t r = a < 0 ? RES_INVALID_HANDLE
                      : arch_host_path_locked(a, path_type, path, path_size, hp, sizeof hp);
    if (r == RES_OK) {
        struct stat st;
        if (stat(hp, &st) != 0 || !S_ISDIR(st.st_mode))
            r = RES_PATH_NOT_FOUND;
        else if (!(h = handle_alloc_locked(H_DIR)))
            r = RES_OUT_OF_RESOURCE;
    }
    pthread_mutex_unlock(&fs_lock);
    fs_log("OpenDirectory '%s' -> 0x%08x", hp, (uint32_t)r);
    if (r == RES_OK && out_handle)
        *out_handle = h;
    return r;
}

/* ===========================================================================================
 * file session commands (the "session" argument is a pointer to the file handle)
 * =========================================================================================== */

/* USA 003C9A84 (EU 003C9A60) File::Read (cmd 0x080200C2).
 * int32 (u32 *handle, u32 *out_read, u32 offset_lo, u32 offset_hi, void *buffer, u32 size)
 * asm: cmd[1..3] = r2,r3,stack1; cmd[5] = stack0 (buffer); out = cmd[2].
 * Caller 003C90F8 (file object vtable[0]); used by the SDK RomFS reader (0010DC6C, 0010F240...)
 * and the save file streams.  Confidence: high. */
int32_t func_003C9A84(const uint32_t *handle, uint32_t *out_read, uint32_t offset_lo,
                      uint32_t offset_hi, void *buffer, uint32_t size) {
    uint64_t off = (uint64_t)offset_hi << 32 | offset_lo;
    pthread_mutex_lock(&fs_lock);
    int i = handle ? handle_lookup_locked(*handle, 0) : -1;
    int kind = i >= 0 ? handles[i].kind : H_FREE;
    int fd = -1;
    uint64_t base = 0, lim = 0;
    if (kind == H_ROM || kind == H_VROM) {
        fd = rom.fd;
        base = handles[i].base;
        lim = handles[i].size;
    } else if (kind == H_HOST) {
        fd = handles[i].fd;
    }
    pthread_mutex_unlock(&fs_lock);
    if (fd < 0)
        return RES_INVALID_HANDLE;

    uint64_t want = size;
    if (kind == H_ROM || kind == H_VROM)
        want = off >= lim ? 0 : (lim - off < want ? lim - off : want);
    /* ALBW_FS_DELAY_US=<n>: sleep n microseconds per RomFS read (debug aid: reproduces the
     * timing of a cold file cache, which exposed load-order races at boot) */
    int romfs = kind == H_ROM || kind == H_VROM;
    uint64_t rfs_t0 = romfs ? rfs_now_us() : 0;   /* perf: the RomFS read's time, the debug delay included */
    static long delay_us = -1;
    if (delay_us < 0) {
        const char *e = getenv("ALBW_FS_DELAY_US");
        delay_us = e ? atol(e) : 0;
    }
    if (delay_us > 0 && (kind == H_ROM || kind == H_VROM))
        nanosleep(&(struct timespec){delay_us / 1000000, (delay_us % 1000000) * 1000}, NULL);
    uint64_t done = 0;
    if (kind == H_VROM) {
        if (vrom_read(off, buffer, want, &done) != 0) {
            fs_warn("vrom read error on handle 0x%08x: %s", *handle, strerror(errno));
            return RES_OUT_OF_RESOURCE;
        }
    } else while (done < want) {
        ssize_t n = pread(fd, (uint8_t *)buffer + done, (size_t)(want - done),
                          (off_t)(base + off + done));
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0) {
            fs_warn("read error on handle 0x%08x: %s", *handle, strerror(errno));
            return RES_OUT_OF_RESOURCE;
        }
        if (n == 0)
            break; /* end of file */
        done += (uint64_t)n;
    }
    if (romfs) rfs_note(rfs_t0, done);
    if (out_read)
        *out_read = (uint32_t)done;
    fs_log("Read handle 0x%08x off 0x%llx size 0x%x -> 0x%llx", handle ? *handle : 0,
           (unsigned long long)off, size, (unsigned long long)done);
    return RES_OK;
}

/* USA 003C9B08 (EU 003C9AE4) File::Write (cmd 0x08030102).
 * int32 (u32 *handle, u32 *out_written, u32 offset_lo, u32 offset_hi, const void *buffer,
 *        u32 size, u32 flags)
 * asm: cmd[1..2] = r2,r3; cmd[3] = stack1; cmd[4] = stack2 (flush flags); cmd[6] = stack0
 *      (buffer); out = cmd[2].  Callers 003C91C0 (vtable[1] write), 003C9138 (flush: size 0,
 *      flags 0x10001).  Confidence: high. */
int32_t func_003C9B08(const uint32_t *handle, uint32_t *out_written, uint32_t offset_lo,
                      uint32_t offset_hi, const void *buffer, uint32_t size, uint32_t flags) {
    uint64_t off = (uint64_t)offset_hi << 32 | offset_lo;
    pthread_mutex_lock(&fs_lock);
    int i = handle ? handle_lookup_locked(*handle, 0) : -1;
    int kind = i >= 0 ? handles[i].kind : H_FREE;
    int fd = kind == H_HOST ? handles[i].fd : -1;
    int writable = kind == H_HOST && handles[i].writable;
    pthread_mutex_unlock(&fs_lock);
    if (kind == H_FREE || kind == H_DIR)
        return RES_INVALID_HANDLE;
    if (!writable)
        return RES_ACCESS_DENIED;
    uint32_t done = 0;
    while (done < size) {
        ssize_t n = pwrite(fd, (const uint8_t *)buffer + done, size - done, (off_t)(off + done));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            fs_warn("write error on handle 0x%08x: %s", *handle, strerror(errno));
            return errno_result(errno, 1);
        }
        done += (uint32_t)n;
    }
    if (flags & 1)
        fdatasync(fd);
    if (out_written)
        *out_written = done;
    return RES_OK;
}

/* USA 003C9B68 (EU 003C9B44) File::GetSize (cmd 0x08040000).
 * int32 (u32 *handle, u32 out_size[2]); u64 out = cmd[2..3] stored with strd.
 * Caller 00561334 (file object vtable[3]).  Confidence: high. */
int32_t func_003C9B68(const uint32_t *handle, uint32_t *out_size) {
    pthread_mutex_lock(&fs_lock);
    int i = handle ? handle_lookup_locked(*handle, 0) : -1;
    int32_t r = RES_OK;
    uint64_t size = 0;
    if (i < 0 || handles[i].kind == H_DIR) {
        r = RES_INVALID_HANDLE;
    } else if (handles[i].kind == H_ROM || handles[i].kind == H_VROM) {
        size = handles[i].size;
    } else {
        struct stat st;
        if (fstat(handles[i].fd, &st) != 0)
            r = errno_result(errno, 1);
        else
            size = (uint64_t)st.st_size;
    }
    pthread_mutex_unlock(&fs_lock);
    if (r == RES_OK && out_size) {
        out_size[0] = (uint32_t)size;
        out_size[1] = (uint32_t)(size >> 32);
    }
    return r;
}

/* USA 003C9ADC (EU 003C9AB8) File::Close (cmd 0x08080000).
 * int32 (u32 *handle).  Caller 003C9058 (vtable+0x30), which then calls the destructor
 * 003C9250 that releases the handle (svc CloseHandle).  Native: close the host file; the slot is
 * released by 003C9250.  Confidence: high. */
int32_t func_003C9ADC(const uint32_t *handle) {
    pthread_mutex_lock(&fs_lock);
    int i = handle ? handle_lookup_locked(*handle, 0) : -1;
    if (i >= 0)
        handle_close_locked(i);
    pthread_mutex_unlock(&fs_lock);
    return i >= 0 ? RES_OK : RES_INVALID_HANDLE;
}

/* USA 003C9A1C (EU 003C99F8) File::SetPriority (cmd 0x080A0040).
 * int32 (u32 *handle, u32 priority).  Caller 003C9038 (vtable[6]).  Confidence: high. */
int32_t func_003C9A1C(const uint32_t *handle, uint32_t priority) {
    return RES_OK;
}

/* USA 003C9A4C (EU 003C9A28) File::OpenLinkFile (cmd 0x080C0000): a second session on the same
 * file.  int32 (u32 *handle, u32 *out_handle); out = cmd[3].  Caller 003C9018 (vtable[9]).
 * Confidence: high. */
int32_t func_003C9A4C(const uint32_t *handle, uint32_t *out_handle) {
    pthread_mutex_lock(&fs_lock);
    int i = handle ? handle_lookup_locked(*handle, 0) : -1;
    int32_t r = RES_OK;
    uint32_t h = 0;
    if (i < 0 || handles[i].kind == H_DIR) {
        r = RES_INVALID_HANDLE;
    } else if (!(h = handle_alloc_locked(handles[i].kind))) {
        r = RES_OUT_OF_RESOURCE;
    } else {
        int j = handle_lookup_locked(h, 0);
        handles[j].base = handles[i].base;
        handles[j].size = handles[i].size;
        handles[j].writable = handles[i].writable;
        if (handles[i].kind == H_HOST && (handles[j].fd = fcntl(handles[i].fd, F_DUPFD_CLOEXEC, 0)) < 0) {
            r = errno_result(errno, 1);
            handles[j].kind = H_FREE;
        }
    }
    pthread_mutex_unlock(&fs_lock);
    if (r == RES_OK && out_handle)
        *out_handle = h;
    return r;
}

/* USA 003C9BA0 (EU 003C9B7C) Directory::Close (directory session cmd 0x08020000).
 * int32 (u32 *handle).  Caller 003C9338 (directory object close, then destructor 003C93A0).
 * Confidence: high (command), medium (directory session: only caller is the dir object). */
int32_t func_003C9BA0(const uint32_t *handle) {
    return func_003C9ADC(handle);
}

/* ===========================================================================================
 * object destructors that end in svc 0x23 (CloseHandle)
 * =========================================================================================== */

/* Layout of the SDK's file and directory server objects: {vtable, u32 session handle}
 * (003C8BF0 / 0010DC6C: obj[0] = vtable 006EFAFC, obj[1] = handle). */
struct fs_server_object {
    void *ALBW_GP vtable; /* 4-byte game word (gptr.h) */
    uint32_t handle;
};

static void release_handle(uint32_t h) {
    pthread_mutex_lock(&fs_lock);
    int i = handle_lookup_locked(h, 1);
    if (i >= 0) {
        handle_close_locked(i);
        handles[i].kind = H_FREE;
    }
    pthread_mutex_unlock(&fs_lock);
}

/* USA 003C9250 (EU 003C922C) file server object destructor body (vtable+0x34):
 * if (obj->handle) { svc CloseHandle(obj->handle); obj->handle = 0; } return obj;
 * Native: release the handle slot.  Confidence: high (5 instructions). */
struct fs_server_object *func_003C9250(struct fs_server_object *obj) {
    if (obj->handle != 0) {
        release_handle(obj->handle);
        obj->handle = 0;
    }
    return obj;
}

/* USA 003C93A0 (EU 003C937C) directory server object destructor body, same shape as 003C9250.
 * Confidence: high. */
struct fs_server_object *func_003C93A0(struct fs_server_object *obj) {
    if (obj->handle != 0) {
        release_handle(obj->handle);
        obj->handle = 0;
    }
    return obj;
}

/* ================================================================== save states (savestate.c)
 * The archive and handle tables. ROM handles are positionless (offset per read), so they come
 * back as they were. Host files (save data, open only while the game writes its save) keep the
 * current descriptor if that slot is still the same open file; otherwise they come back closed. */
#include "../runtime/runtime.h"
/* The translated font and messages in memory must agree with the mounted
 * RomFS, even when the state has no open file handles. Keep FRA1 for stock.
 * A USA ROM's states hold its file offsets and US_ folder names: a tag of their own. */
static const struct { uint32_t tag; int usa; const char *lang; } fs_tags[] = {
    {0x31415246u, 0, NULL},           /* FRA1 */
    {0x41415246u, 0, "Arabic"},       /* FRAA */
    {0x45505246u, 0, "Portuguese"},   /* FRPE */
    {0x45435246u, 0, "Chinese"},      /* FRCE */
    {0x55415246u, 1, NULL},           /* FRAU */
    {0x54505246u, 1, "Portuguese"},   /* FRPT */
    {0x55435246u, 1, "Chinese"},      /* FRCU */
};
static int fs_tag_own(void) {
    const char *lang = albw_files_lang ? files_langs[albw_files_lang].name : albw_arabic ? "Arabic" : NULL;
    int n = (int)(sizeof fs_tags / sizeof *fs_tags);
    for (int i = 0; i < n; i++)
        if (fs_tags[i].usa == rom.usa && (lang ? fs_tags[i].lang && !strcmp(lang, fs_tags[i].lang) : !fs_tags[i].lang)) return i;
    return rom.usa ? 4 : 0;
}
static uint32_t fs_archive_tag(void) { return fs_tags[fs_tag_own()].tag; }
/* "FRTF", after FSH1 while a files-language is mounted: which copy of its files (vrom_files_mix). The tag above already
 * keeps the language itself; states without a files-language, and those from before this section, have none. */
#define FS_FILES_TAG 0x46545246u
/* skip FS_FILES_TAG if it is next: 1 = there (*files = its value, or b->err when damaged), 0 = not */
static int fs_files_get(SsBuf *b, uint64_t *files) {
    SsBuf next = *b;
    size_t n;
    if (ss_get_u32(&next) != FS_FILES_TAG || next.err) return 0;
    const void *p = ss_get_section(b, FS_FILES_TAG, &n);
    if (p && n == sizeof *files) memcpy(files, p, sizeof *files);
    else b->err = 1;
    return 1;
}

void albw_fs_ss_write(SsBuf *b) {
    pthread_mutex_lock(&fs_lock);
    ss_section(b, fs_archive_tag(), archives, sizeof archives);
    ss_section(b, 0x31485346u, handles, sizeof handles);     /* "FSH1" */
    if (albw_files_lang && vrom.active) ss_section(b, FS_FILES_TAG, &vrom.files, sizeof vrom.files);
    pthread_mutex_unlock(&fs_lock);
}

int albw_fs_ss_check(SsBuf *b, char *why, size_t whylen) {
    size_t n1, n2;
    SsBuf probe = *b;
    uint32_t tag = ss_get_u32(&probe);
    int own = fs_tag_own();
    for (size_t i = 0; !probe.err && i < sizeof fs_tags / sizeof *fs_tags; i++) {
        if (fs_tags[i].tag != tag || (int)i == own) continue;
        if (fs_tags[i].usa != rom.usa)
            snprintf(why, whylen, "this state was saved with the %s ROM", fs_tags[i].usa ? "American (USA)" : "European");
        else
            snprintf(why, whylen, "restart with %s %s to load this state", fs_tags[i].lang ? fs_tags[i].lang : fs_tags[own].lang,
                     fs_tags[i].lang ? "on" : "off");
        return -1;
    }
    const __typeof__(archives[0]) *arch = ss_get_section(b, fs_archive_tag(), &n1);
    const __typeof__(handles[0]) *hnd = ss_get_section(b, 0x31485346u, &n2);
    if (!arch || n1 != sizeof archives || !hnd || n2 != sizeof handles) {
        snprintf(why, whylen, "damaged state (files)");
        return -1;
    }
    uint64_t files = 0;
    int has_files = fs_files_get(b, &files);
    if (b->err) {
        snprintf(why, whylen, "damaged state (translation files)");
        return -1;
    }
    for (int i = 0; i < MAX_ARCHIVES; i++) {
        if (arch[i].kind != ARCH_FREE && arch[i].kind != ARCH_ROM && arch[i].kind != ARCH_HOST) {
            snprintf(why, whylen, "damaged state (invalid archive kind)");
            return -1;
        }
        if (arch[i].kind == ARCH_HOST && memchr(arch[i].dir, 0, sizeof arch[i].dir) == NULL) {
            snprintf(why, whylen, "damaged state (unterminated archive path)");
            return -1;
        }
    }
    pthread_mutex_lock(&fs_lock);
    int vrom_active = vrom.active;
    uint64_t vrom_total = vrom.total_size, vrom_files = vrom.files;
    pthread_mutex_unlock(&fs_lock);
    if (has_files && (!albw_files_lang || !vrom_active || files != vrom_files)) {
        snprintf(why, whylen, "the %s%stranslation files changed since this state was saved",
                 albw_files_lang ? files_langs[albw_files_lang].name : "", albw_files_lang ? " " : "");
        return -1;
    }
    for (int i = 0; i < MAX_HANDLES; i++) {
        int k = hnd[i].kind;
        if (k != H_FREE && k != H_ROM && k != H_HOST && k != H_DIR && k != H_VROM) {
            snprintf(why, whylen, "damaged state (invalid file handle kind)");
            return -1;
        }
        if (k == H_VROM && !hnd[i].closed) {
            if (!vrom_active) {
                snprintf(why, whylen, "state requires active RomFS overrides");
                return -1;
            }
            if (hnd[i].base != 0 || hnd[i].size != vrom_total) {
                snprintf(why, whylen, "state uses a different RomFS override layout");
                return -1;
            }
        }
    }
    return 0;
}

void albw_fs_ss_load(SsBuf *b) {
    size_t n;
    const void *arch = ss_get_section(b, fs_archive_tag(), &n);
    const __typeof__(handles[0]) *hnd = ss_get_section(b, 0x31485346u, &n);
    uint64_t files;
    fs_files_get(b, &files);   /* checked by albw_fs_ss_check */
    pthread_mutex_lock(&fs_lock);
    for (int i = 0; i < MAX_HANDLES; i++) {
        int keep = hnd[i].kind == H_HOST && handles[i].kind == H_HOST && handles[i].fd >= 0 && !handles[i].closed;
        if (!keep && handles[i].kind == H_HOST && handles[i].fd >= 0) close(handles[i].fd);
        int fd = keep ? handles[i].fd : -1;
        handles[i] = hnd[i];
        if (handles[i].kind == H_HOST) {
            handles[i].fd = fd;
            if (fd < 0) handles[i].closed = 1;
        } else {
            handles[i].fd = -1;
        }
    }
    memcpy(archives, arch, sizeof archives);
    /* the archive roots were the saving run's ALBW_SAVE_DIR: move them to this run's, so a save after
     * loading a state goes where this run's saves go (suffixes: arch_host_dir_locked) */
    const char *root = save_root_locked();
    for (int i = 0; i < MAX_ARCHIVES; i++) {
        if (archives[i].kind != ARCH_HOST) continue;
        const char *d = archives[i].dir, *suf = NULL;
        static const char *const keys[] = {"/savedata", "/sdmc", "/extdata/", "/sharedext/"};
        for (size_t k = 0; k < sizeof keys / sizeof keys[0]; k++)
            for (const char *q = strstr(d, keys[k]); q; q = strstr(q + 1, keys[k]))
                if (!suf || q > suf) suf = q;
        if (!suf) continue;
        char nd[PATH_MAX];
        if (snprintf(nd, sizeof nd, "%s%s", root, suf) >= (int)sizeof nd) continue;
        if (strcmp(nd, d)) {
            if (!strcmp(suf, "/savedata")) {   /* the format record goes with it (mount check) */
                char of[PATH_MAX], nf[PATH_MAX];
                struct stat st;
                snprintf(of, sizeof of, "%.*s/savedata.format", (int)(suf - d), d);
                snprintf(nf, sizeof nf, "%s/savedata.format", root);
                FILE *in = stat(nf, &st) != 0 ? fopen(of, "rb") : NULL;
                if (in) {
                    FILE *out = fopen(nf, "wb");
                    char buf[4096];
                    size_t k;
                    while (out && (k = fread(buf, 1, sizeof buf, in)) > 0) fwrite(buf, 1, k, out);
                    if (out) fclose(out);
                    fclose(in);
                }
            }
            snprintf(archives[i].dir, sizeof archives[i].dir, "%s", nd);
            if (mkdir_p(nd) != 0) fs_warn("cannot create archive directory %s: %s", nd, strerror(errno));
        }
    }
    pthread_mutex_unlock(&fs_lock);
}
