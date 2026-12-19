/* Save files survive a lost format record, a damaged / missing file, a format and a full disk (GitHub #139).
 * Drives the fs:USER functions of sdk/fs.c that the game calls, one process per case. No ROM needed. */
#include <assert.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdlib.h>
#include <sys/wait.h>
#include "../../runtime/runtime.h"
#include "../save_guard.h"

/* what fs.c's ROM side needs, never reached here */
int albw_arabic, albw_files_lang;
uint8_t *region_archive(const uint8_t *f, size_t n, const uint8_t *r, size_t m, size_t *o) { (void)f; (void)n; (void)r; (void)m; (void)o; return NULL; }
const char *region_archive_check(const uint8_t *f, size_t n) { (void)f; (void)n; return NULL; }
int cfg_language(void) { return 1; }
size_t arabic_archive_count(void) { return 0; }
size_t arabic_archive_size(const char *path) { (void)path; return 0; }
uint8_t *arabic_archive(const char *path, const uint8_t *src, size_t *size) { (void)path; (void)src; (void)size; return NULL; }
bool SDL_ShowSimpleMessageBox(uint32_t flags, const char *title, const char *text, void *window) { (void)flags; (void)title; (void)text; (void)window; return false; }

static jmp_buf fatal_jmp;
static char fatal_msg[8192];
_Noreturn void runtime_fatal(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(fatal_msg, sizeof fatal_msg, fmt, ap);
    va_end(ap);
    longjmp(fatal_jmp, 1);
}
int32_t func_003C9764(const uint32_t *, uint32_t *, uint32_t, uint32_t, const void *, uint32_t);
int32_t func_003C97F4(const uint32_t *, uint32_t *, uint32_t *, uint32_t *, uint8_t *, uint32_t, uint32_t, const void *, uint32_t);
int32_t func_003C98E4(const uint32_t *, uint32_t, uint32_t, uint32_t, uint32_t, const void *, uint32_t, void *, uint32_t);
int32_t func_003C9950(const uint32_t *, uint32_t, uint32_t, const void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);

static char root[PATH_MAX], data[PATH_MAX];
static const char *at(const char *rel) { static char b[4][PATH_MAX]; static int i; char *p = b[i++ & 3]; snprintf(p, PATH_MAX, "%s/%s", root, rel); return p; }
static void make(SgFile *s, int f, uint8_t seed) {
    memset(s, 0, sizeof *s);
    s->n = f == SG_COMMON ? SG_COMMON_SIZE : SG_SLOT_SIZE;
    memset(s->b, seed, s->n);
    uint32_t sum = f == SG_COMMON ? 0x1FC : 0xDFC;
    if (f == SG_COMMON) { uint32_t v = 4; memcpy(s->b, &v, 4); }
    uint32_t c = sg_crc(s->b, sum);
    memcpy(s->b + sum, &c, 4);
    assert(sg_valid(f, s->b, s->n));
}
static void put(const char *dir, int f, uint8_t seed) { SgFile s; make(&s, f, seed); assert(!sg_write(dir, f, &s)); }
static void put_all(uint8_t seed) { for (int f = 0; f < SG_FILES; f++) put(data, f, (uint8_t)(seed + f)); }
static int is(const char *dir, int f, uint8_t seed) { SgFile a, b; make(&a, f, seed); sg_read(dir, f, &b); return b.st == SG_GOOD && !memcmp(a.b, b.b, a.n); }
static int all(const char *dir, uint8_t seed) { for (int f = 0; f < SG_FILES; f++) if (!is(dir, f, (uint8_t)(seed + f))) return 0; return 1; }
static void record(void) { FILE *f = fopen(at("savedata.format"), "w"); fputs("block_size 512\ndirs 1\nfiles 4\ndir_buckets 3\nfile_buckets 5\nduplicate 1\n", f); fclose(f); }
static void cut(int f, long n) { char p[PATH_MAX]; sg_path(p, data, sg_names[f]); assert(!truncate(p, n)); }
static void del(int f) { char p[PATH_MAX]; sg_path(p, data, sg_names[f]); assert(!unlink(p)); }
static int find(const char *prefix, char *out) {   /* the one folder backup/<prefix>* */
    char cmd[PATH_MAX + 64]; int n = 0; char line[PATH_MAX];
    snprintf(cmd, sizeof cmd, "ls -d '%s'/backup/%s* 2>/dev/null", root, prefix);
    FILE *p = popen(cmd, "r");
    while (fgets(line, sizeof line, p)) { line[strcspn(line, "\n")] = 0; snprintf(out, PATH_MAX, "%s", line); n++; }
    pclose(p);
    return n;
}

static int32_t info(void) { uint32_t t, d = 0, f = 0; uint8_t dup = 0; int32_t r = func_003C97F4(0, &t, &d, &f, &dup, 4, 1, "", 1); assert(r < 0 || (d == 1 && f == 4 && dup == 1)); return r; }
static uint32_t h[2];
static int32_t mount(void) { return func_003C9764(0, h, 4, 1, "", 1); }
static int32_t commit(void) { return func_003C98E4(0, 0, h[0], h[1], 0, 0, 0, 0, 0); }
static int32_t format(void) { return func_003C9950(0, 4, 1, "", 1, 512, 1, 4, 3, 5, 1); }

static void t_new_player(void) {
    assert((uint32_t)info() == 0xC8A04554u && (uint32_t)mount() == 0xC8A04554u);
    assert(!format() && !info() && !mount());
    char d[PATH_MAX];
    assert(!find("", d));
    assert(!commit() && !find("latest", d));   /* no saves yet: nothing to remember */
    put_all(1);
    assert(!commit() && all(at("backup/latest"), 1));
}
static void t_lost_record(void) { put_all(1); assert(!info() && !mount() && all(data, 1)); }
static void t_empty_record(void) { put_all(1); fclose(fopen(at("savedata.format"), "w")); assert(!mount() && !info() && all(data, 1)); }
static void t_cut_slot(void) {
    put_all(1); record(); put_all(9);
    assert(!mkdir(at("backup"), 0755) && !mkdir(at("backup/latest"), 0755));
    for (int f = 0; f < SG_FILES; f++) put(at("backup/latest"), f, (uint8_t)(9 + f));
    put(data, 0, 50);   /* a newer good slot is not rolled back with the damaged one */
    cut(1, 0);
    del(2);
    assert(!mount() && is(data, 0, 50) && is(data, 1, 10) && is(data, 2, 11) && is(data, 3, 12));
    char d[PATH_MAX];
    SgFile s;
    assert(find("damaged-", d) == 1 && is(d, 0, 50));
    sg_read(d, 1, &s); assert(s.st == SG_BAD && s.n == 0);
    sg_read(d, 2, &s); assert(s.st == SG_MISSING);
}
static void t_older_backup(void) {   /* latest is damaged as well: the start-up copies are next */
    put_all(1); record();
    assert(!mkdir(at("backup"), 0755) && !mkdir(at("backup/latest"), 0755) && !mkdir(at("backup/auto-03"), 0755));
    fclose(fopen(at("backup/latest/Save_1.bin"), "w"));
    put(at("backup/auto-03"), 1, 77);
    cut(1, 100);
    assert(!mount() && is(data, 0, 1) && is(data, 1, 77) && is(data, 2, 3));
}
static void t_common_rebuilt(void) { put_all(1); record(); del(SG_COMMON); assert(!mount()); SgFile s; sg_read(data, SG_COMMON, &s); assert(s.st == SG_GOOD && is(data, 0, 1) && is(data, 1, 2) && is(data, 2, 3)); }
static void t_no_backup(void) {   /* only the damaged slot becomes empty, the others are kept */
    put_all(1); record(); cut(1, 10);
    assert(!mount() && is(data, 0, 1) && is(data, 2, 3) && is(data, 3, 4));
    char d[PATH_MAX];
    assert(find("damaged-", d) == 1 && is(d, 0, 1) && is(d, 2, 3));
    SgFile s;
    sg_read(data, 1, &s);
    assert(s.st == SG_GOOD && s.b[0] == 8 && s.b[0x1600] == 1 && !s.b[0xD60] && (s.b[0x260] || s.b[0x261]));
}
static void t_empty_slots(void) {   /* three slots made at once have different ids; each section has its CRC */
    put_all(1); record(); cut(0, 0); cut(1, 0); del(2);
    assert(!mount() && is(data, 3, 4));
    uint16_t id[3];
    for (int f = 0; f < 3; f++) {
        SgFile s;
        sg_read(data, f, &s);
        assert(s.st == SG_GOOD && sg_rd32(s.b + 0x13FC) == 0x28F175ADu && sg_rd32(s.b + 0x15FC) == 0x0FBB6D54u);   /* as the game writes */
        memcpy(&id[f], s.b + 0x260, 2);
        assert(id[f]);
    }
    assert(id[0] != id[1] && id[0] != id[2] && id[1] != id[2]);
}
static void t_format_keeps_copy(void) { put_all(1); record(); assert(!mount() && !format()); char d[PATH_MAX]; assert(find("reset-", d) == 1 && all(d, 1)); SgFile s; sg_read(data, 0, &s); assert(s.st == SG_MISSING); }
static void t_format_refused(void) {   /* no room for the copy: nothing is deleted */
    put_all(1); record();
    fclose(fopen(at("backup"), "w"));
    if (setjmp(fatal_jmp)) { assert(strstr(fatal_msg, "not changed") && all(data, 1)); return; }
    format();
    assert(!"formatted without a backup");
}
static void t_unreadable(void) {
    put_all(1); record();
    char p[PATH_MAX];
    sg_path(p, data, sg_names[1]);
    assert(!unlink(p) && !mkdir(p, 0755));   /* open works, read fails (also for root) */
    if (setjmp(fatal_jmp)) { assert(strstr(fatal_msg, "Save_1.bin") && is(data, 0, 1) && is(data, 2, 3)); return; }
    mount();
    assert(!"went on with an unreadable save");
}
static void t_commit_partial(void) {   /* a damaged set never replaces the good copy */
    put_all(1); record();
    assert(!mount() && !commit() && all(at("backup/latest"), 1));
    cut(0, 5);
    assert(!commit() && all(at("backup/latest"), 1));
}
static void t_rotation(void) {
    char msg[256], d[PATH_MAX];
    for (int i = 0; i < 14; i++) { put_all((uint8_t)(10 * i + 1)); assert(sg_start(root, msg, sizeof msg) == 4 && sg_start(root, msg, sizeof msg) == 4); }
    assert(find("auto-", d) == SG_AUTO && all(at("backup/auto-01"), 131) && all(at("backup/auto-10"), 41));
}

int main(int argc, char **argv) {
    (void)argc;
    static const struct { const char *n; void (*f)(void); } t[] = {
        {"new player", t_new_player}, {"lost format record", t_lost_record}, {"empty format record", t_empty_record},
        {"cut and missing slots", t_cut_slot}, {"older backup", t_older_backup}, {"SaveCommon rebuilt", t_common_rebuilt},
        {"no backup", t_no_backup}, {"empty slots", t_empty_slots}, {"format keeps a copy", t_format_keeps_copy}, {"format refused", t_format_refused},
        {"unreadable file", t_unreadable}, {"partial commit", t_commit_partial}, {"rotation", t_rotation}};
    int bad = 0, n = sizeof t / sizeof *t;
    for (int i = 0; i < n; i++) {
        fflush(stdout);
        pid_t pid = fork();
        if (!pid) {
            snprintf(root, sizeof root, "%s/case%d", argv[1], i);
            snprintf(data, sizeof data, "%s/savedata", root);
            if (mkdir(root, 0755) || mkdir(data, 0755) || setenv("ALBW_SAVE_DIR", root, 1)) _exit(2);
            if (!freopen(at("log"), "w", stderr)) _exit(2);
            t[i].f();
            fflush(NULL);
            _exit(0);
        }
        int st;
        waitpid(pid, &st, 0);
        if (st) { printf("save_guard_test: FAIL %s (status 0x%x)\n", t[i].n, st); bad++; }
    }
    printf("save_guard_test: %d cases, %d failed\n", n, bad);
    return bad != 0;
}
