/* android.c albw_android_setup: the folders a player adds files to over USB / adb (its ALBW_ANDROID_SHARED_DIRS
 * block, cut out by tools/run_host_tests.sh). Each must exist from the first start, group-writable (02775), so a
 * save set, a texture pack or a translation copied in from outside can be read and replaced: the Portuguese and
 * Chinese folders were missing, and nothing on a phone said where they go.
 *   android_dirs_test <scratch folder> */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static char g_base[1024];

static void shared_dirs(void) {
    char d[1200];
#include "android_dirs_block.inc"
}

static int failures;
#define CHECK(c, p) do { if (!(c)) { fprintf(stderr, "android_dirs_test: %s: %s\n", p, #c); failures++; } } while (0)

int main(int argc, char **argv) {
    if (argc != 2) { fprintf(stderr, "usage: android_dirs_test <scratch folder>\n"); return 2; }
    static const char *const want[] = {".local", ".local/share"};
    for (size_t i = 0; i < sizeof want / sizeof *want; i++) {   /* albw_android_setup makes these first */
        char p[1200];
        snprintf(p, sizeof p, "%s/%s", argv[1], want[i]);
        if (mkdir(p, 0755) && errno != EEXIST) { perror(p); return 2; }
    }
    snprintf(g_base, sizeof g_base, "%s", argv[1]);
    shared_dirs();
    /* a folder already there (made over USB before this version, say) is opened up the same way */
    char p[1200];
    snprintf(p, sizeof p, "%s/.local/share/albw-port/chinese", g_base);
    if (chmod(p, 0700) == 0) shared_dirs();

    static const char *const dirs[] = {".local/share/albw-port", ".local/share/albw-port/save-sets",
                                       ".local/share/albw-port/texture-pack", ".local/share/albw-port/portuguese",
                                       ".local/share/albw-port/chinese"};
    for (size_t i = 0; i < sizeof dirs / sizeof *dirs; i++) {
        struct stat st;
        snprintf(p, sizeof p, "%s/%s", g_base, dirs[i]);
        int folder_exists = stat(p, &st) == 0 && S_ISDIR(st.st_mode);
        CHECK(folder_exists, dirs[i]);
        if (folder_exists) CHECK((st.st_mode & 07777) == 02775, dirs[i]);
    }
    /* a file where a folder goes (a translation copied as a single file, say) is left as it was: chmod 02775 on it
     * made it group-writable and executable (review round 2 F3) */
    char root[1200];
    snprintf(root, sizeof root, "%s/file-case", argv[1]);
    static const char *const made[] = {"", "/.local", "/.local/share", "/.local/share/albw-port"};
    for (size_t i = 0; i < sizeof made / sizeof *made; i++) {
        snprintf(p, sizeof p, "%s%s", root, made[i]);
        if (mkdir(p, 0755) && errno != EEXIST) { perror(p); return 2; }
    }
    snprintf(p, sizeof p, "%s/.local/share/albw-port/portuguese", root);
    FILE *f = fopen(p, "w");
    if (!f || fclose(f) || chmod(p, 0644)) { perror(p); return 2; }
    snprintf(g_base, sizeof g_base, "%s", root);
    shared_dirs();
    struct stat st;
    int file_kept = stat(p, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 07777) == 0644;
    CHECK(file_kept, "a file at .local/share/albw-port/portuguese");
    if (!file_kept && stat(p, &st) == 0) fprintf(stderr, "android_dirs_test: its mode is now %04o\n", (unsigned)(st.st_mode & 07777));
    snprintf(p, sizeof p, "%s/.local/share/albw-port/chinese", root);   /* the others are still made */
    CHECK(stat(p, &st) == 0 && S_ISDIR(st.st_mode) && (st.st_mode & 07777) == 02775, ".local/share/albw-port/chinese beside it");

    if (failures) return 1;
    printf("android_dirs_test: %zu folders made group-writable\n", sizeof dirs / sizeof *dirs);
    return 0;
}
