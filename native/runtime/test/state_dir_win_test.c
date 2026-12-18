/* mkdirs (runtime/state_dir.h) as the Windows build compiles it (ALBW_WINDOWS): '\' separates folders too, and a
 * drive, a drive root or a UNC server / share is never a folder it fails on (PR #168 review F3). mkdir and stat
 * are a made-up Windows file system here, a list of folders and files, so this runs on any host. No game needed.
 *   state_dir_win_test */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* the made-up file system: case-insensitive names, '/' and '\' alike (as Windows) */
static char g_dirs[64][256], g_files[8][256];
static int g_ndirs, g_nfiles;
static int same(const char *a, const char *b) {
    for (;; a++, b++) {
        char x = *a == '\\' ? '/' : *a, y = *b == '\\' ? '/' : *b;
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return 0;
        if (!x) return 1;
    }
}
static int find(char (*list)[256], int n, const char *p) {
    for (int i = 0; i < n; i++) if (same(list[i], p)) return 1;
    return 0;
}
/* the parent of p ("" for a drive or a UNC share: they exist or not by themselves) */
static void parent(const char *p, char *out, size_t n) {
    snprintf(out, n, "%s", p);
    char *s = NULL;
    for (char *q = out; *q; q++) if (*q == '/' || *q == '\\') s = q;
    if (s) *s = 0; else out[0] = 0;
}
/* the loader's lx_mkdir: _mkdir, and a drive or a root that already is a folder answers EEXIST */
static int mock_mkdir(const char *p, int mode) {
    (void)mode;
    char up[256];
    if (find(g_dirs, g_ndirs, p) || find(g_files, g_nfiles, p)) { errno = EEXIST; return -1; }
    parent(p, up, sizeof up);
    if (!up[0] || !strcmp(up, "\\") || (!find(g_dirs, g_ndirs, up))) { errno = up[0] && find(g_files, g_nfiles, up) ? ENOTDIR : ENOENT; return -1; }
    snprintf(g_dirs[g_ndirs++], sizeof g_dirs[0], "%s", p);
    return 0;
}
static int mock_stat(const char *p, struct stat *st) {
    memset(st, 0, sizeof *st);
    if (find(g_dirs, g_ndirs, p)) { st->st_mode = S_IFDIR | 0755; return 0; }
    if (find(g_files, g_nfiles, p)) { st->st_mode = S_IFREG | 0644; return 0; }
    errno = ENOENT;
    return -1;
}
#define mkdir(p, m) mock_mkdir(p, m)
#define stat(p, s) mock_stat(p, s)
#define ALBW_WINDOWS 1
#include "../state_dir.h"
#undef mkdir
#undef stat

static int fails;
static void reset(void) {
    static const char *const dirs[] = {"C:", "C:\\", "C:\\Users", "C:\\Users\\me", "\\\\server\\share", "D:"};
    g_ndirs = g_nfiles = 0;
    for (size_t i = 0; i < sizeof dirs / sizeof dirs[0]; i++) snprintf(g_dirs[g_ndirs++], sizeof g_dirs[0], "%s", dirs[i]);
    snprintf(g_files[g_nfiles++], sizeof g_files[0], "C:\\Users\\me\\afile");
}
static void expect_made(const char *p) {
    reset();
    errno = 0;
    int r = mkdirs(p);
    if (r != 0 || !find(g_dirs, g_ndirs, p)) { printf("state_dir_win_test: mkdirs(%s): %d (%s), not made\n", p, r, strerror(errno)); fails++; }
}
static void expect_refused(const char *p, int err) {
    reset();
    errno = 0;
    int r = mkdirs(p);
    if (r != -1 || errno != err) { printf("state_dir_win_test: mkdirs(%s): %d (%s), expected -1 (%s)\n", p, r, strerror(errno), strerror(err)); fails++; }
}

int main(void) {
    expect_made("C:\\Users\\me\\saves\\albw\\states");                    /* an ALBW_STATE_DIR with '\' */
    expect_made("C:\\Users\\me/.local/share/albw-port/states-usa");      /* HOME from %USERPROFILE%, then '/' */
    expect_made("C:/Users/me/new/states");
    expect_made("D:\\states");                                             /* at a drive root */
    expect_made("\\\\server\\share\\albw\\states");                       /* UNC */
    expect_made("C:\\Users\\me\\trailing\\");
    expect_refused("C:\\Users\\me\\afile", ENOTDIR);                      /* a file in the way */
    expect_refused("C:\\Users\\me\\afile\\states", ENOTDIR);
    expect_refused("Q:\\states", ENOENT);                                  /* no such drive */
    if (fails) return 1;
    puts("state_dir_win_test: ok");
    return 0;
}
