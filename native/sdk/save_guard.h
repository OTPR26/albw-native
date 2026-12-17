/* Protects the game's save files (GitHub #139: every save lost after a crash). Included by fs.c.
 *
 * At start-up the game (0025C9CC) reads SaveCommon.bin and Save_0..2.bin. If ONE of them is missing, short or
 * fails its checksum, it resets and rewrites ALL of them (0025CF08). On the 3DS the save archive is journaled, so
 * a half-written file cannot happen there; on a PC it can (power cut, system crash, a sync tool, a full disk).
 * So, in <save>/backup:
 *   latest/            the last complete set the game committed; a bad file is put back from here
 *                      (no backup of it at all: an empty slot, so the other slots are kept)
 *   auto-01 .. auto-10 the set found at each start, newest first, only when it changed
 *   damaged-<time>/    the files as they were before a repair
 *   reset-<time>/      the files as they were before the game formatted its save data
 * Host files only: no game memory, nothing to keep in save states. */
#pragma once
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define SG_FILES 4
#define SG_AUTO 10
#define SG_COMMON 3
#define SG_SLOT_SIZE 0x1604u
#define SG_COMMON_SIZE 0x200u
#ifndef SG_READ_TRIES
#define SG_READ_TRIES 30   /* x 100 ms: a file another program holds open for a moment (Windows) */
#endif
static const char *const sg_names[SG_FILES] = {"Save_0.bin", "Save_1.bin", "Save_2.bin", "SaveCommon.bin"};

enum { SG_GOOD, SG_MISSING, SG_BAD, SG_UNREADABLE };
typedef struct { int st; int err; uint32_t n; uint8_t b[SG_SLOT_SIZE]; } SgFile;

static uint32_t sg_rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint32_t sg_crc(const uint8_t *p, size_t n) {   /* CRC-32, as the game's 004A143C */
    uint32_t c = ~0u;
    while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & -(c & 1)); }
    return ~c;
}
/* The game's own test (0025C9CC). The two later sections of a slot are not checked: the game resets only that
 * section when one of them is wrong. */
static int sg_valid(int f, const uint8_t *b, uint32_t n) {
    if (f == SG_COMMON) return n == SG_COMMON_SIZE && sg_rd32(b) == 4 && sg_rd32(b + 0x1FC) == sg_crc(b, 0x1FC);
    return n == SG_SLOT_SIZE && sg_rd32(b + 0xDFC) == sg_crc(b, 0xDFC);
}

static int sg_path(char *out, const char *dir, const char *name) {
    int r = snprintf(out, PATH_MAX, "%s/%s", dir, name);
    return r < 0 || r >= PATH_MAX ? -1 : 0;
}
static void sg_read(const char *dir, int f, SgFile *o) {
    char p[PATH_MAX];
    memset(o, 0, sizeof *o);
    o->st = SG_UNREADABLE;
    if (sg_path(p, dir, sg_names[f])) { o->err = ENAMETOOLONG; return; }
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { o->err = errno; if (errno == ENOENT || errno == ENOTDIR) o->st = SG_MISSING; return; }
    uint32_t want = f == SG_COMMON ? SG_COMMON_SIZE : SG_SLOT_SIZE;
    while (o->n < want) {
        ssize_t k = read(fd, o->b + o->n, want - o->n);
        if (k < 0 && errno == EINTR) continue;
        if (k < 0) { o->err = errno; close(fd); return; }
        if (!k) break;
        o->n += (uint32_t)k;
    }
    close(fd);
    o->st = sg_valid(f, o->b, o->n) ? SG_GOOD : SG_BAD;
}

static int sg_mkdir(const char *p) { return mkdir(p, 0755) && errno != EEXIST ? -1 : 0; }
/* complete or not at all: temporary file, flushed, renamed over the old one */
static int sg_write(const char *dir, int f, const SgFile *s) {
    char p[PATH_MAX], t[PATH_MAX], name[32];
    snprintf(name, sizeof name, "%s.tmp", sg_names[f]);
    if (sg_path(p, dir, sg_names[f]) || sg_path(t, dir, name)) return -1;
    int fd = open(t, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    uint32_t at = 0;
    while (at < s->n) {
        ssize_t k = write(fd, s->b + at, s->n - at);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) break;
        at += (uint32_t)k;
    }
    int ok = at == s->n && !fsync(fd);
    if (close(fd)) ok = 0;
    if (!ok || rename(t, p)) { unlink(t); return -1; }
    return 0;
}
/* write a set into dir, leaving files that are already the same; a file the set lacks is removed */
static int sg_write_set(const char *dir, const SgFile *s) {
    if (sg_mkdir(dir)) return -1;
    for (int f = 0; f < SG_FILES; f++) {
        SgFile old;
        sg_read(dir, f, &old);
        if (s[f].st == SG_MISSING) {
            char p[PATH_MAX];
            if (old.st != SG_MISSING && (sg_path(p, dir, sg_names[f]) || unlink(p))) return -1;
            continue;
        }
        if ((old.st == SG_GOOD || old.st == SG_BAD) && old.n == s[f].n && !memcmp(old.b, s[f].b, old.n)) continue;
        if (sg_write(dir, f, &s[f])) return -1;
    }
    return 0;
}
static int sg_same_set(const char *dir, const SgFile *s) {
    for (int f = 0; f < SG_FILES; f++) {
        SgFile o;
        sg_read(dir, f, &o);
        if (o.st != s[f].st || o.n != s[f].n || memcmp(o.b, s[f].b, o.n)) return 0;
    }
    return 1;
}
static void sg_auto_name(char *out, const char *bk, int i) {
    char n[16];
    snprintf(n, sizeof n, "auto-%02d", i);
    if (sg_path(out, bk, n)) out[0] = 0;
}
/* keep a copy of the set the files hold now, under <kind>-<time>; dir receives the folder */
static int sg_keep(const char *bk, const char *kind, const SgFile *s, char *dir) {
    char name[80], when[32] = "0";
    time_t now = time(NULL);
    struct tm tm;
    if (localtime_r(&now, &tm)) strftime(when, sizeof when, "%Y%m%d-%H%M%S", &tm);
    for (int i = 0; i < 100; i++) {
        snprintf(name, sizeof name, i ? "%s-%s-%d" : "%s-%s", kind, when, i);
        if (sg_path(dir, bk, name)) return -1;
        if (!mkdir(dir, 0755)) return sg_write_set(dir, s);
        if (errno != EEXIST) return -1;
    }
    return -1;
}
static int sg_paths(const char *root, char *data, char *bk) {
    return sg_path(data, root, "savedata") || sg_path(bk, root, "backup") ? -1 : 0;
}
/* Read the set. Returns the number of files that exist, or -1 when one exists but cannot be read (*bad = which). */
static int sg_load(const char *data, SgFile *s, int *bad) {
    int n = 0;
    for (int f = 0; f < SG_FILES; f++) {
        for (int t = 0; ; t++) {
            sg_read(data, f, &s[f]);
            if (s[f].st != SG_UNREADABLE || t >= SG_READ_TRIES) break;
            nanosleep(&(struct timespec){0, 100000000}, NULL);
        }
        if (s[f].st == SG_UNREADABLE) { *bad = f; return -1; }
        n += s[f].st != SG_MISSING;
    }
    return n;
}

/* An empty slot as the game makes one (0029386C). id: random, different in each slot, never 0. */
static void sg_empty_slot(SgFile *s, uint16_t id) {
    static const struct { uint16_t at; uint8_t v; } set[] = {
        {0, 8}, {0xC0, 12}, {0xC1, 12}, {0xE7, 2}, {0x188, 255}, {0x189, 255}, {0x18A, 255}, {0x1600, 1}};
    memset(s, 0, sizeof *s);
    s->st = SG_GOOD;
    s->n = SG_SLOT_SIZE;
    for (size_t i = 0; i < sizeof set / sizeof *set; i++) s->b[set[i].at] = set[i].v;
    memcpy(s->b + 0x260, &id, 2);
    for (int i = 0; i < 19; i++) s->b[0x451 + i] = (uint8_t)(i + 1);
    for (int i = 0; i < 20; i++) s->b[0xE34 + 0x38 * i] = 255;
    uint32_t c = sg_crc(s->b, 0xDFC);
    memcpy(s->b + 0xDFC, &c, 4);
    c = sg_crc(s->b + 0xE00, 0x5FC);
    memcpy(s->b + 0x13FC, &c, 4);
    c = sg_crc(s->b + 0x1400, 0x1FC);
    memcpy(s->b + 0x15FC, &c, 4);
}
static uint16_t sg_slot_id(const SgFile *s) {
    uint16_t id = (uint16_t)time(NULL);
    for (int f = 0; f < SG_COMMON; f++) {
        uint16_t v;
        memcpy(&v, s[f].b + 0x260, 2);
        if (!id || (s[f].st == SG_GOOD && v == id)) { id++; f = -1; }
    }
    return id;
}

/* Before the game reads its saves. Returns how many files exist, -1 = one cannot be read (msg says which: the game
 * would take it for damaged and reset every save, so the caller must stop). */
static int sg_start(const char *root, char *msg, size_t msgn) {
    char data[PATH_MAX], bk[PATH_MAX], dir[PATH_MAX];
    SgFile s[SG_FILES];
    int bad = 0;
    msg[0] = 0;
    if (sg_paths(root, data, bk)) return 0;
    int n = sg_load(data, s, &bad);
    if (n < 0) {
        snprintf(msg, msgn, "cannot read the save file %s/%s (%s)", data, sg_names[bad], strerror(s[bad].err));
        return -1;
    }
    if (!n) return 0;   /* a new player, or saves removed on purpose */
    sg_mkdir(bk);
    int wrong = 0;
    for (int f = 0; f < SG_FILES; f++) wrong += s[f].st != SG_GOOD;
    if (wrong) {
        if (sg_keep(bk, "damaged", s, dir)) fprintf(stderr, "saves: cannot keep a copy of the damaged files: %s\n", strerror(errno));
        else fprintf(stderr, "saves: %d of the save files missing or damaged; the files as found are kept in %s\n", wrong, dir);
        for (int f = 0; f < SG_FILES; f++) {
            if (s[f].st == SG_GOOD) continue;
            SgFile g;
            g.st = SG_MISSING;
            for (int i = 0; i <= SG_AUTO && g.st != SG_GOOD; i++) {
                if (i) sg_auto_name(dir, bk, i);
                else if (sg_path(dir, bk, "latest")) continue;
                sg_read(dir, f, &g);
            }
            if (g.st != SG_GOOD && f == SG_COMMON) {   /* only shared settings: the game's own empty one (0029386C) */
                memset(&g, 0, sizeof g);
                g.n = SG_COMMON_SIZE;
                g.b[0] = 4;
                uint32_t c = sg_crc(g.b, 0x1FC);
                memcpy(g.b + 0x1FC, &c, 4);
                snprintf(dir, sizeof dir, "an empty one");
                g.st = SG_GOOD;
            }
            if (g.st != SG_GOOD) {   /* only this slot is lost: left as it is, the game would reset the others too */
                sg_empty_slot(&g, sg_slot_id(s));
                snprintf(dir, sizeof dir, "an empty one (no backup of it)");
            }
            if (sg_write(data, f, &g)) { fprintf(stderr, "saves: cannot restore %s: %s\n", sg_names[f], strerror(errno)); continue; }
            fprintf(stderr, "saves: %s restored from %s\n", sg_names[f], dir);
            s[f] = g;
            wrong--;
        }
    }
    if (wrong) return n;
    sg_auto_name(dir, bk, 1);
    if (!sg_same_set(dir, s)) {   /* the oldest folder is reused as the newest (no folder is ever deleted) */
        char from[PATH_MAX], to[PATH_MAX], spare[PATH_MAX];
        if (!sg_path(spare, bk, "auto-new")) {
            sg_auto_name(from, bk, SG_AUTO);
            rename(from, spare);
            if (sg_write_set(spare, s)) fprintf(stderr, "saves: cannot write a backup to %s: %s\n", bk, strerror(errno));
            else {
                for (int i = SG_AUTO - 1; i >= 1; i--) {
                    sg_auto_name(from, bk, i);
                    sg_auto_name(to, bk, i + 1);
                    rename(from, to);
                }
                rename(spare, dir);
            }
        }
    }
    return n;
}

/* Before the game formats its save data: 0 = nothing to lose or a copy is kept, -1 = do not format. */
static int sg_before_format(const char *root) {
    char data[PATH_MAX], bk[PATH_MAX], dir[PATH_MAX];
    SgFile s[SG_FILES];
    int bad, n;
    if (sg_paths(root, data, bk) || (n = sg_load(data, s, &bad)) < 0) return -1;
    if (!n) return 0;
    if (sg_mkdir(bk) || sg_keep(bk, "reset", s, dir)) return -1;
    fprintf(stderr, "saves: the game is resetting its save data; the files are kept in %s\n", dir);
    return 0;
}

/* CommitSaveData: the game has closed its files. Put them on the disk, then remember the set if it is complete. */
static void sg_commit(const char *root) {
    char data[PATH_MAX], bk[PATH_MAX], dir[PATH_MAX], p[PATH_MAX];
    SgFile s[SG_FILES];
    if (sg_paths(root, data, bk) || sg_path(dir, bk, "latest")) return;
    for (int f = 0; f < SG_FILES; f++) {
        if (sg_path(p, data, sg_names[f])) return;
        int fd = open(p, O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;
        if (fsync(fd)) fprintf(stderr, "saves: cannot flush %s: %s\n", p, strerror(errno));
        close(fd);
    }
    for (int f = 0; f < SG_FILES; f++) {
        sg_read(data, f, &s[f]);
        if (s[f].st != SG_GOOD) return;
    }
    if (sg_mkdir(bk) || sg_write_set(dir, s)) fprintf(stderr, "saves: cannot update %s: %s\n", dir, strerror(errno));
}
