/* The save-state folder (runtime/savestate.c; tested by native/runtime/test/state_dir_test.c, no game needed).
 *
 * ALBW_STATE_DIR wins. Otherwise the folder follows the ROM's region (states load only with the ROM they were
 * saved with, so each release gets its own slots):
 *   European ROM  <data>/albw-port/states        (the folder every earlier version used: no migration)
 *   American ROM  <data>/albw-port/states-usa
 * <data> is XDG_DATA_HOME, else ~/.local/share. Portable mode (ALBW_DATA_DIR or an albw-data folder) sets
 * XDG_DATA_HOME first thing in main (runtime/entry.c albw_portable_dirs), Android points it at its data folder
 * (platform/android.c) and the Windows loader sets HOME to the user folder when it is unset, so the states follow
 * each of them. This only names the folder: do_save creates it (mkdirs) at the first save, not at startup. */
#ifndef ALBW_STATE_DIR_H
#define ALBW_STATE_DIR_H
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

/* 0, or -1 with errno ENAMETOOLONG when the name does not fit in n: a cut name is never used (a cut
 * ".../states-usa" is ".../states", the other release's folder; PR #168 review F1) */
static int ss_state_dir_for(char *out, size_t n, int usa) {
    const char *e = getenv("ALBW_STATE_DIR");
    int k;
    if (e && *e) k = snprintf(out, n, "%s", e);
    else {
        const char *x = getenv("XDG_DATA_HOME"), *h = getenv("HOME");
        const char *leaf = usa ? "states-usa" : "states";
        if (x && *x) k = snprintf(out, n, "%s/albw-port/%s", x, leaf);
        else k = snprintf(out, n, "%s/.local/share/albw-port/%s", h ? h : ".", leaf);
    }
    if (k >= 0 && (size_t)k < n) return 0;
    if (n) out[0] = 0;
    errno = ENAMETOOLONG;
    return -1;
}

/* a folder separator: '/', and on Windows '\' too (an ALBW_STATE_DIR typed as C:\...\states) */
static int ss_dir_sep(char c) {
#ifdef ALBW_WINDOWS
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}
/* 1 = p is a folder, 0 = something else, -1 = nothing there (or no stat). noinline: no struct stat in the frame of
 * its caller (savestate.c's do_save inlines mkdirs) */
static __attribute__((noinline)) int ss_is_dir(const char *p) {
    struct stat st;
    if (stat(p, &st) != 0) return -1;
    return S_ISDIR(st.st_mode) ? 1 : 0;
}
/* mkdir -p: 0 when p is a folder afterwards, else -1 with errno (ENOTDIR: a file is in the way, ENAMETOOLONG,
 * EACCES, ...). Each parent is tried in turn and its failure ignored: a drive ("C:"), a drive root, a UNC server
 * or share, or a parent that exists but may not be created all fail there harmlessly, and whatever is really
 * wrong makes the last step fail. That step is checked: an existing p must be a folder (stat), not a file. */
static int mkdirs(const char *p) {
    char t[4096];
    int k = snprintf(t, sizeof t, "%s", p);
    if (k < 0 || (size_t)k >= sizeof t) { errno = ENAMETOOLONG; return -1; }
    if (!t[0]) { errno = ENOENT; return -1; }
    for (char *q = t + 1; *q; q++)
        if (ss_dir_sep(*q) && !ss_dir_sep(q[-1])) { char c = *q; *q = 0; mkdir(t, 0755); *q = c; }
    if (mkdir(t, 0755) == 0) return 0;
    int err = errno, d = ss_is_dir(t);
    if (d > 0) return 0;
    errno = d == 0 ? ENOTDIR : err;
    return -1;
}
#endif
