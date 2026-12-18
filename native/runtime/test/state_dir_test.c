/* The save-state folder (runtime/state_dir.h): the European ROM keeps <data>/albw-port/states, the American one
 * gets <data>/albw-port/states-usa, ALBW_STATE_DIR wins, portable mode (runtime/entry.c albw_portable_dirs, cut
 * out of entry.c by tools/run_host_tests.sh) moves both, and the folder is made at the first save, not before.
 *   state_dir_test <scratch folder>      (needs portable_dirs_block.inc on the include path) */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../state_dir.h"

static char g_exe[4096];
const char *albw_exe_path(void) { return g_exe; }
#include "portable_dirs_block.inc"

static int fails;
static void expect(const char *what, const char *got, const char *want) {
    if (strcmp(got, want)) { printf("state_dir_test: %s: %s, expected %s\n", what, got, want); fails++; }
}
static int is_dir(const char *p) { struct stat st; return !stat(p, &st) && S_ISDIR(st.st_mode); }
static void clean_env(const char *home) {
    unsetenv("ALBW_STATE_DIR");
    unsetenv("ALBW_DATA_DIR");
    unsetenv("ALBW_SAVE_DIR");
    unsetenv("APPIMAGE");
    unsetenv("XDG_DATA_HOME");
    unsetenv("XDG_CONFIG_HOME");
    unsetenv("XDG_STATE_HOME");
    setenv("HOME", home, 1);
}
static void dir_for(char *out, size_t n, int usa) { ss_state_dir_for(out, n, usa); }

int main(int argc, char **argv) {
    if (argc != 2) { fprintf(stderr, "usage: state_dir_test <scratch folder>\n"); return 2; }
    const char *T = argv[1];
    char home[4096], want[4300], got[3800], p[4400];
    snprintf(home, sizeof home, "%s/home", T);
    mkdir(home, 0755);
    snprintf(g_exe, sizeof g_exe, "%s/game/albw", T);

    /* European / American ROM, the default data folder (Linux, and Windows: the loader sets HOME) */
    clean_env(home);
    dir_for(got, sizeof got, 0);
    snprintf(want, sizeof want, "%s/.local/share/albw-port/states", home);
    expect("European ROM", got, want);
    dir_for(got, sizeof got, 1);
    snprintf(want, sizeof want, "%s/.local/share/albw-port/states-usa", home);
    expect("American ROM", got, want);
    /* only named: nothing is made before the first save */
    if (is_dir(got)) { printf("state_dir_test: %s exists before the first save\n", got); fails++; }

    /* XDG_DATA_HOME (Android points it at its data folder) */
    snprintf(p, sizeof p, "%s/xdg", T);
    setenv("XDG_DATA_HOME", p, 1);
    dir_for(got, sizeof got, 1);
    snprintf(want, sizeof want, "%s/xdg/albw-port/states-usa", T);
    expect("American ROM, XDG_DATA_HOME", got, want);
    dir_for(got, sizeof got, 0);
    snprintf(want, sizeof want, "%s/xdg/albw-port/states", T);
    expect("European ROM, XDG_DATA_HOME", got, want);

    /* an explicit ALBW_STATE_DIR wins for both */
    snprintf(p, sizeof p, "%s/mine", T);
    setenv("ALBW_STATE_DIR", p, 1);
    dir_for(got, sizeof got, 1);
    expect("American ROM, ALBW_STATE_DIR", got, p);
    dir_for(got, sizeof got, 0);
    expect("European ROM, ALBW_STATE_DIR", got, p);

    /* portable mode, ALBW_DATA_DIR: resolved after albw_portable_dirs, so inside the portable folder */
    clean_env(home);
    snprintf(p, sizeof p, "%s/elsewhere", T);
    setenv("XDG_DATA_HOME", p, 1);                      /* replaced by portable mode */
    snprintf(p, sizeof p, "%s/portable", T);
    setenv("ALBW_DATA_DIR", p, 1);
    albw_portable_dirs();
    dir_for(got, sizeof got, 1);
    snprintf(want, sizeof want, "%s/portable/share/albw-port/states-usa", T);
    expect("American ROM, ALBW_DATA_DIR", got, want);
    dir_for(got, sizeof got, 0);
    snprintf(want, sizeof want, "%s/portable/share/albw-port/states", T);
    expect("European ROM, ALBW_DATA_DIR", got, want);
    /* portable mode with an explicit ALBW_STATE_DIR: that still wins */
    snprintf(p, sizeof p, "%s/mine", T);
    setenv("ALBW_STATE_DIR", p, 1);
    dir_for(got, sizeof got, 1);
    expect("American ROM, ALBW_DATA_DIR + ALBW_STATE_DIR", got, p);

    /* portable mode, an albw-data folder next to the program */
    clean_env(home);
    snprintf(p, sizeof p, "%s/game", T);
    mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/game/albw-data", T);
    mkdir(p, 0755);
    albw_portable_dirs();
    dir_for(got, sizeof got, 1);
    snprintf(want, sizeof want, "%s/game/albw-data/share/albw-port/states-usa", T);
    expect("American ROM, albw-data folder", got, want);
    dir_for(got, sizeof got, 0);
    snprintf(want, sizeof want, "%s/game/albw-data/share/albw-port/states", T);
    expect("European ROM, albw-data folder", got, want);

    /* the first save makes the folder and its parents (do_save: mkdirs, then the slot file), a second one finds it */
    clean_env(home);
    snprintf(p, sizeof p, "%s/fresh", T);
    setenv("XDG_DATA_HOME", p, 1);
    dir_for(got, sizeof got, 1);
    snprintf(p, sizeof p, "%s/fresh/albw-port", T);
    if (is_dir(p)) { printf("state_dir_test: %s exists before the first save\n", p); fails++; }
    if (mkdirs(got) || !is_dir(got)) { printf("state_dir_test: first save: %s not made\n", got); fails++; }
    snprintf(p, sizeof p, "%s/slot1.state", got);
    FILE *f = fopen(p, "wb");
    if (!f || fputs("x", f) < 0 || fclose(f)) { printf("state_dir_test: cannot write %s\n", p); fails++; }
    if (mkdirs(got)) { printf("state_dir_test: second save: mkdirs(%s) failed\n", got); fails++; }
    snprintf(p, sizeof p, "%s/fresh/albw-port/states", T);
    if (is_dir(p)) { printf("state_dir_test: an American save made the European folder %s\n", p); fails++; }

    /* a file where the folder should be: refused (ENOTDIR), so a save says so before it opens a temp file (F3) */
    snprintf(p, sizeof p, "%s/afile", T);
    f = fopen(p, "wb");
    if (!f || fclose(f)) { printf("state_dir_test: cannot write %s\n", p); fails++; }
    errno = 0;
    int r = mkdirs(p);
    if (r != -1 || errno != ENOTDIR) { printf("state_dir_test: mkdirs(a file): %d (%s), expected -1 (ENOTDIR)\n", r, strerror(errno)); fails++; }
    snprintf(p, sizeof p, "%s/afile/states", T);
    errno = 0;
    r = mkdirs(p);
    if (r != -1 || errno != ENOTDIR) { printf("state_dir_test: mkdirs(below a file): %d (%s), expected -1 (ENOTDIR)\n", r, strerror(errno)); fails++; }
    /* a trailing '/' and doubled ones */
    snprintf(p, sizeof p, "%s/slash//states/", T);
    if (mkdirs(p) || !is_dir(p)) { printf("state_dir_test: mkdirs(%s) failed\n", p); fails++; }

    if (fails) return 1;
    puts("state_dir_test: ok");
    return 0;
}
