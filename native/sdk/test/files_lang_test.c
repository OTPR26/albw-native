/* Translation files the player supplies (sdk/fs.c): which folder is used, and which files of the other release are
 * converted. A made-up RomFS; region_archive is a stand-in that refuses files starting with "BAD". No ROM needed.
 *   files_lang_test <scratch folder> */
#define _GNU_SOURCE
#include <SDL3/SDL.h>
/* no window in a test; a macro, so that this also compiles with run_host_tests.sh's stand-in for SDL.h */
#define SDL_ShowSimpleMessageBox(...) ((void)0)
#include "../fs.c"
#include <assert.h>

int albw_arabic, albw_files_lang = FILES_LANG_CHINESE;
int cfg_language(void) { return 1; }
size_t arabic_archive_count(void) { return 0; }
size_t arabic_archive_size(const char *path) { (void)path; return 0; }
uint8_t *arabic_archive(const char *path, const uint8_t *src, size_t *size) { (void)path; (void)src; (void)size; return NULL; }
static int converted;
uint8_t *region_archive(const uint8_t *f, size_t n, const uint8_t *r, size_t m, size_t *o) {
    (void)r; (void)m;
    if (n >= 3 && !memcmp(f, "BAD", 3)) return NULL;
    converted++;
    uint8_t *p = malloc(n);
    assert(p);
    memcpy(p, f, n);
    *o = n;
    return p;
}

static void put(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint32_t name16(uint8_t *p, const char *s) {
    uint32_t n = 0;
    for (; s[n]; n++) p[2 * n] = (uint8_t)s[n];
    return 2 * n;
}

/* level 3: the root with three folders, each holding LanguageBoot.szs (4 bytes) */
static void make_romfs(const char *dir, const char *region) {
    static uint8_t b[0x1000];
    enum { DM = 0x40, FM = 0x200, DATA = 0x400 };
    static const char *const lang[] = {"", "_English", "_French"};
    char p[PATH_MAX], name[32];
    memset(b, 0, sizeof b);
    uint32_t h[] = {0x28, 0x28, 4, DM, 0x100, 0x30, 4, FM, 0x100, DATA};
    for (int i = 0; i < 10; i++) put(b + 4 * i, h[i]);
    uint8_t *d = b + DM, *f = b + FM;
    put(d + 4, ~0u); put(d + 8, 0x18); put(d + 12, ~0u); put(d + 16, ~0u);
    for (uint32_t i = 0; i < 3; i++) {
        uint32_t at = 0x18 + 0x38 * i, fat = 0x48 * i;
        snprintf(name, sizeof name, "%s%s", region, lang[i]);
        put(d + at + 4, i < 2 ? at + 0x38 : ~0u); put(d + at + 8, ~0u); put(d + at + 12, fat); put(d + at + 16, ~0u);
        put(d + at + 20, name16(d + at + 24, name));
        put(f + fat, at); put(f + fat + 4, ~0u); put(f + fat + 8, 16 * i); put(f + fat + 16, 4); put(f + fat + 24, ~0u);
        put(f + fat + 28, name16(f + fat + 32, "LanguageBoot.szs"));
    }
    snprintf(p, sizeof p, "%s/romfs.bin", dir);
    FILE *o = fopen(p, "wb");
    assert(o && fwrite(b, 1, sizeof b, o) == sizeof b && !fclose(o));
    if (rom.fd > 0) close(rom.fd);
    rom.fd = open(p, O_RDONLY);
    assert(rom.fd > 0);
    rom.romfs_l3_off = 0;
    rom.romfs_l3_size = sizeof b;
    rom.usa = region[0] == 'U';
}

static char base[PATH_MAX / 2];
static void put_file(const char *sub, const char *folder, const char *text) {
    char p[PATH_MAX];
    snprintf(p, sizeof p, "%s/albw-port/chinese%s/%s/LanguageBoot.szs", base, sub, folder);
    for (char *c = p + strlen(base) + 1; *c; c++)
        if (*c == '/') { *c = 0; mkdir(p, 0755); *c = '/'; }
    FILE *f = fopen(p, "w");
    assert(f && fputs(text, f) >= 0 && !fclose(f));
}
static void unmount(void) {
    vrom_free_extents(vrom.extents, vrom.n_extents);
    free(vrom.meta);
    memset(&vrom, 0, sizeof vrom);
    converted = 0;
}
static void start(const char *scratch, const char *name) {
    unmount();
    snprintf(base, sizeof base, "%s/%s", scratch, name);
    mkdir(base, 0755);
    setenv("XDG_DATA_HOME", base, 1);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    static const char *const luma[] = {"/luma/titles/00040000000EC400/romfs", "/luma/titles/00040000000EC300/romfs"};
    for (int usa = 0; usa < 2; usa++) {
        const char *own = usa ? "US" : "EU", *other = usa ? "EU" : "US";
        char own_en[16], other_en[16], other_fr[16], root[PATH_MAX], name[16];
        snprintf(own_en, sizeof own_en, "%s_English", own);
        snprintf(other_en, sizeof other_en, "%s_English", other);
        snprintf(other_fr, sizeof other_fr, "%s_French", other);
        make_romfs(argv[1], own);
        int convert;

        /* both releases' files there: this ROM's own, whichever folder they are in */
        snprintf(name, sizeof name, "both%d", usa);
        start(argv[1], name);
        put_file(luma[!usa], other_en, "BAD");
        put_file(luma[usa], own_en, "text");
        convert = -1;
        assert(!files_lang_root(root, sizeof root, &convert) && !convert && strstr(root, luma[usa]));
        put_file("", other_en, "BAD");
        assert(!files_lang_root(root, sizeof root, &convert) && !convert && strstr(root, luma[usa]));
        assert(!vrom_mount_locked() && vrom.n_extents == 1 && !converted);

        /* only the other release's: its region and English folders, and its French one is left alone */
        snprintf(name, sizeof name, "other%d", usa);
        start(argv[1], name);
        put_file("/romfs", other, "font");
        put_file("/romfs", other_en, "text");
        put_file("/romfs", other_fr, "BAD");
        assert(!files_lang_root(root, sizeof root, &convert) && convert == 1);
        assert(!vrom_mount_locked() && vrom.n_extents == 2 && converted == 2);

        /* a translated file that does not fit: no half translation */
        unmount();
        put_file("/romfs", other, "BAD");
        assert(vrom_mount_locked() && !vrom.active);

        snprintf(name, sizeof name, "none%d", usa);
        start(argv[1], name);
        assert(files_lang_root(root, sizeof root, &convert));
    }
    puts("files_lang_test: ok");
    return 0;
}
