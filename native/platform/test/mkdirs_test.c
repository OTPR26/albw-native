/* platform.c plat_mkdirs (ALBW_MKDIRS_BLOCK, extracted by tools/run_host_tests.sh): mkdir -p without a shell.
 * The screenshot folder used system("mkdir -p '<dir>'"), which a quote in the path broke (and the rest of such
 * a path ran as a command). plat_shot_dir (the same block): the folder's path, refused when it does not fit.
 * Built twice: as is, and with -DALBW_WINDOWS ('\\' separates, a bare drive is skipped; run on the host, so only
 * the cases that mean the same on both). */
#define _LARGEFILE64_SOURCE   /* stat64: the test's own checks must not depend on the inode numbers of /tmp */
#include <limits.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* the block's stat(), with one path answering EOVERFLOW: what 32-bit glibc stat does for a 64-bit inode
   number (XFS inode64), although the folder is there. Every other path goes through stat64 (only st_mode is
   used), so a /tmp with 64-bit inode numbers does not fail the -m32 build for the wrong reason */
static const char *g_overflow_path;
/* the path of the block's last stat: the final check must see no trailing separator (MSVCRT's _stat64, which
   the Windows loader's stat calls, answers ENOENT for "C:/dir/" although the folder is there) */
static char g_stat_path[700];
static int test_stat(const char *p, struct stat *st) {
    snprintf(g_stat_path, sizeof g_stat_path, "%s", p);
    if (g_overflow_path && !strcmp(p, g_overflow_path)) { errno = EOVERFLOW; return -1; }
    struct stat64 s64;
    if (stat64(p, &s64) != 0) return -1;
    memset(st, 0, sizeof *st);
    st->st_mode = s64.st_mode;
    return 0;
}
#define stat(p, s) test_stat(p, s)
#include "mkdirs_block.inc"
#undef stat

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "mkdirs_test: %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static int is_dir(const char *p) { struct stat64 st; return stat64(p, &st) == 0 && S_ISDIR(st.st_mode); }

int main(void) {
    char base[] = "/tmp/albw_mkdirs_XXXXXX";
    if (!mkdtemp(base)) { perror("mkdtemp"); return 1; }
    char p[600], q[600];
    /* nested, none there yet */
    snprintf(p, sizeof p, "%s/a/b/c", base);
    CHECK(plat_mkdirs(p) == 0 && is_dir(p));
    /* already there: still fine */
    CHECK(plat_mkdirs(p) == 0);
    /* a quote and a command substitution in the name: made literally, nothing run */
    snprintf(p, sizeof p, "%s/it's $(touch %s/ran)/shots", base, base);
    CHECK(plat_mkdirs(p) == 0 && is_dir(p));
    snprintf(q, sizeof q, "%s/ran", base);
    CHECK(access(q, F_OK) != 0);
    /* a trailing slash: made, and checked without it */
    snprintf(p, sizeof p, "%s/d/e/", base);
    snprintf(q, sizeof q, "%s/d/e", base);
    CHECK(plat_mkdirs(p) == 0 && is_dir(p) && !strcmp(g_stat_path, q));
    snprintf(p, sizeof p, "%s/d/f//", base);
    snprintf(q, sizeof q, "%s/d/f", base);
    CHECK(plat_mkdirs(p) == 0 && is_dir(q) && !strcmp(g_stat_path, q));
    /* the root alone stays the root */
    CHECK(plat_mkdirs("/") == 0 && !strcmp(g_stat_path, "/"));
    CHECK(plat_mkdirs("//") == 0 && !strcmp(g_stat_path, "/"));
    /* a file in the way: an error, not success */
    snprintf(p, sizeof p, "%s/file", base);
    FILE *f = fopen(p, "w");
    if (f) fclose(f);
    snprintf(q, sizeof q, "%s/file/sub", base);
    CHECK(plat_mkdirs(q) != 0);
    CHECK(plat_mkdirs(p) != 0);
    /* empty and too long */
    CHECK(plat_mkdirs("") != 0);
    char lng[700];
    memset(lng, 'x', sizeof lng - 1);
    lng[0] = '/';
    lng[sizeof lng - 1] = 0;
    CHECK(plat_mkdirs(lng) != 0);
#ifndef ALBW_WINDOWS
    /* POSIX names may hold ':' and '\\' (only the Windows build reads '\\' as a separator or skips "C:") */
    snprintf(p, sizeof p, "%s/data:/x", base);
    CHECK(plat_mkdirs(p) == 0 && is_dir(p));
    snprintf(p, sizeof p, "%s/p\\q/r", base);
    snprintf(q, sizeof q, "%s/p", base);
    CHECK(plat_mkdirs(p) == 0 && is_dir(p) && access(q, F_OK) != 0);
#else
    /* Windows: a trailing '\\' is a separator too, and a drive root keeps its separator ("C:" is the drive's
       current folder, not its root). Run inside base: on the host "C:" is an ordinary relative name */
    snprintf(p, sizeof p, "%s/s\\", base);
    snprintf(q, sizeof q, "%s/s", base);
    CHECK(plat_mkdirs(p) == 0 && is_dir(q) && !strcmp(g_stat_path, q));
    char cwd[PATH_MAX];
    if (getcwd(cwd, sizeof cwd) && !chdir(base)) {
        CHECK(plat_mkdirs("C:/") == 0 && !strcmp(g_stat_path, "C:/"));
        CHECK(plat_mkdirs("C:\\") == 0 && !strcmp(g_stat_path, "C:\\"));
        CHECK(plat_mkdirs("C:/w/") == 0 && !strcmp(g_stat_path, "C:/w"));
        CHECK(chdir(cwd) == 0);
    } else {
        CHECK(!"cannot change into the test folder");
    }
#endif
    /* the umask decides the mode, as with mkdir -p (a shared group folder stays group-writable) */
    mode_t um = umask(002);
    snprintf(p, sizeof p, "%s/m/n", base);
    struct stat64 st;
    CHECK(plat_mkdirs(p) == 0 && stat64(p, &st) == 0 && (st.st_mode & 0777) == 0775);
    umask(um);
    /* a folder that 32-bit stat cannot describe (EOVERFLOW) is still there: not an error */
    snprintf(p, sizeof p, "%s/big/ino", base);
    g_overflow_path = p;
    CHECK(plat_mkdirs(p) == 0);
    g_overflow_path = NULL;
    /* the screenshot folder's path: XDG_DATA_HOME, else HOME, else "."; too long is an error, not a cut path */
    char d[600];
    CHECK(plat_shot_dir(d, sizeof d, "/x", "/h") == 0 && !strcmp(d, "/x/albw-port/screenshots"));
    CHECK(plat_shot_dir(d, sizeof d, "", "/h") == 0 && !strcmp(d, "/h/.local/share/albw-port/screenshots"));
    CHECK(plat_shot_dir(d, sizeof d, NULL, NULL) == 0 && !strcmp(d, "./.local/share/albw-port/screenshots"));
    char xl[590];
    memset(xl, 'x', sizeof xl - 1);
    xl[0] = '/';
    xl[sizeof xl - 1] = 0;
    CHECK(plat_shot_dir(d, sizeof d, xl, "/h") != 0);
    char cmd[700];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", base);   /* base is mkdtemp's: no quote in it */
    if (system(cmd)) fprintf(stderr, "mkdirs_test: could not remove %s\n", base);
    if (failures) { fprintf(stderr, "mkdirs_test: %d failed\n", failures); return 1; }
    puts("mkdirs_test: ok");
    return 0;
}
