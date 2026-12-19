/* Translation files the player supplies (sdk/fs.c): which folder is used, and which files of the other release are
 * converted or checked. A made-up RomFS; region_archive and region_archive_check are stand-ins that refuse files starting
 * with "BAD". No ROM needed.
 *   files_lang_test <scratch folder> */
#define _GNU_SOURCE
#include <SDL3/SDL.h>
/* no window in a test; a macro, so that this also compiles with run_host_tests.sh's stand-in for SDL.h */
#define SDL_ShowSimpleMessageBox(...) ((void)0)
#include "../fs.c"
#include <assert.h>

int albw_arabic, albw_files_lang = FILES_LANG_CHINESE;
_Noreturn void runtime_fatal(const char *fmt, ...) {   /* albw_fs_ss_load's save folder: not expected here */
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    abort();
}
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

/* stand-in for the SARC check: files starting with "BAD" are damaged */
static int checked;
const char *region_archive_check(const uint8_t *f, size_t n) {
    checked++;
    return n >= 3 && !memcmp(f, "BAD", 3) ? "damaged" : NULL;
}

static void put(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint32_t name16(uint8_t *p, const char *s) {
    uint32_t n = 0;
    for (; s[n]; n++) p[2 * n] = (uint8_t)s[n];
    return 2 * n;
}

/* level 3: the root with three folders: EU (or US) holding RegionBoot.szs (rom_font), EU_English and EU_French each
 * holding LanguageBoot.szs (4 bytes each) */
static const char *rom_font = "RegionBoot.szs";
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
        put(f + fat + 28, name16(f + fat + 32, i ? "LanguageBoot.szs" : rom_font));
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
/* p = <the selected translation's folder><sub>/<folder>/<file>, its folders made and whatever was there removed (a
 * link left by link_in is replaced, not written through) */
static void path_in(char *p, const char *sub, const char *folder, const char *file) {
    snprintf(p, PATH_MAX, "%s/albw-port/%s%s/%s/%s", base, files_langs[albw_files_lang].dir, sub, folder, file);
    for (char *c = p + strlen(base) + 1; *c; c++)
        if (*c == '/') { *c = 0; mkdir(p, 0755); *c = '/'; }
    unlink(p);
}
/* a file of the selected translation; "" = an empty file */
static void put_in(const char *sub, const char *folder, const char *file, const char *text) {
    char p[PATH_MAX];
    path_in(p, sub, folder, file);
    FILE *f = fopen(p, "w");
    assert(f && fputs(text, f) >= 0 && !fclose(f));
}
/* ... or a symbolic link to <target> in its place */
static void link_in(const char *sub, const char *folder, const char *file, const char *target) {
    char p[PATH_MAX];
    path_in(p, sub, folder, file);
    assert(!symlink(target, p));
}
static void put_file(const char *sub, const char *folder, const char *text) { put_in(sub, folder, "LanguageBoot.szs", text); }
static void put_font(const char *sub, const char *folder, const char *text) { put_in(sub, folder, "RegionBoot.szs", text); }
static void unmount(void) {
    vrom_free_extents(vrom.extents, vrom.n_extents);
    free(vrom.meta);
    memset(&vrom, 0, sizeof vrom);
    converted = checked = 0;
}
static void start(const char *scratch, const char *name) {
    unmount();
    snprintf(base, sizeof base, "%s/%s", scratch, name);
    mkdir(base, 0755);
    setenv("XDG_DATA_HOME", base, 1);
}

/* a file of the selected translation with a set modification time (seconds) */
static void put_at(const char *sub, const char *folder, const char *file, const char *text, time_t when) {
    char p[PATH_MAX];
    put_in(sub, folder, file, text);
    snprintf(p, sizeof p, "%s/albw-port/%s%s/%s/%s", base, files_langs[albw_files_lang].dir, sub, folder, file);
    struct timespec t[2] = {{when, 0}, {when, 0}};
    assert(!utimensat(AT_FDCWD, p, t, 0));
}

/* Save states and the mounted translation files (F3 of the #169 review): a state made with one copy of a translation's
 * files keeps that copy's font and text in memory, so it is refused once the files' contents changed, even at the same
 * size and time; the same files load it, also with other times (a copy that did not keep them, or ALBW.exe's file
 * times after a summer time switch), and states made without a translation, or before this check, load as before. */
static void states(const char *scratch, const char *own, const char *own_en, int usa) {
    char name[16], why[160], own_fr[16], other[8], other_en[16];
    snprintf(own_fr, sizeof own_fr, "%s_French", own);
    snprintf(other, sizeof other, "%s", usa ? "EU" : "US");
    snprintf(other_en, sizeof other_en, "%s_English", other);
    snprintf(name, sizeof name, "state%d", usa);
    start(scratch, name);
    put_at("", own, "RegionBoot.szs", "font", 1000000000);
    put_at("", own_en, "LanguageBoot.szs", "text", 1000000000);
    /* a file mounted as it is, not checked (in the Chinese pack, Archive/Lyt_Menu.arc) */
    put_at("", own_fr, "LanguageBoot.szs", "menu", 1000000000);
    assert(!vrom_mount_locked() && vrom.active && vrom.n_extents == 3 && checked == 2);
    SsBuf a = {0};
    albw_fs_ss_write(&a);
    assert(!a.err && !memcmp(a.p, usa ? "FRCU" : "FRCE", 4));
    size_t plain = 8 + sizeof archives + 8 + sizeof handles;   /* the two sections every state has */
    assert(a.n > plain);
    assert(!albw_fs_ss_check(&a, why, sizeof why) && a.rd == a.n);
    a.rd = 0;
    albw_fs_ss_load(&a);
    assert(!a.err && a.rd == a.n);

    /* the same files, mounted again (a restart): loads */
    unmount();
    assert(!vrom_mount_locked());
    a.rd = 0;
    assert(!albw_fs_ss_check(&a, why, sizeof why) && a.rd == a.n);

    /* a file mounted as it is, changed at the same size and time: refused */
    unmount();
    put_at("", own_fr, "LanguageBoot.szs", "MENU", 1000000000);
    assert(!vrom_mount_locked() && vrom.active);
    a.rd = 0;
    assert(albw_fs_ss_check(&a, why, sizeof why) < 0 && strstr(why, "Chinese translation files changed"));
    put_at("", own_fr, "LanguageBoot.szs", "menu", 1000000000);

    /* another revision of the pack, the same size and time: refused, and the reason says so */
    unmount();
    put_at("", own_en, "LanguageBoot.szs", "TEXT", 1000000000);
    assert(!vrom_mount_locked() && vrom.active);
    a.rd = 0;
    why[0] = 0;
    assert(albw_fs_ss_check(&a, why, sizeof why) < 0 && strstr(why, "Chinese translation files changed"));
    /* ... and the other way round: a state made with it, loaded with the first files */
    SsBuf b = {0};
    albw_fs_ss_write(&b);
    unmount();
    put_at("", own_en, "LanguageBoot.szs", "text", 1000000000);
    assert(!vrom_mount_locked());
    assert(albw_fs_ss_check(&b, why, sizeof why) < 0 && strstr(why, "translation files changed"));

    /* the same files with other times: loads */
    unmount();
    put_at("", own, "RegionBoot.szs", "font", 1000000100);
    put_at("", own_en, "LanguageBoot.szs", "text", 999996400);
    put_at("", own_fr, "LanguageBoot.szs", "menu", 1000003600);
    assert(!vrom_mount_locked() && vrom.active);
    a.rd = 0;
    why[0] = 0;
    assert(!albw_fs_ss_check(&a, why, sizeof why) && a.rd == a.n);

    /* a state made before this check (no record of the files): loads as before */
    a.rd = 0;
    a.n = plain;
    assert(!albw_fs_ss_check(&a, why, sizeof why) && a.rd == a.n);
    a.rd = 0;
    albw_fs_ss_load(&a);
    assert(!a.err && a.rd == a.n);
    free(a.p);
    free(b.p);

    /* a damaged record: refused */
    SsBuf d = {0};
    albw_fs_ss_write(&d);
    d.n -= 4;
    assert(albw_fs_ss_check(&d, why, sizeof why) < 0);
    free(d.p);

    /* the translation's state with no translation mounted, and a plain state with it mounted: the language tag
     * already refuses both */
    SsBuf t = {0};
    albw_fs_ss_write(&t);
    unmount();
    albw_files_lang = FILES_LANG_NONE;
    assert(vrom_mount_locked() && !vrom.active);
    assert(albw_fs_ss_check(&t, why, sizeof why) < 0 && strstr(why, "Chinese on"));
    free(t.p);

    /* without a translation: the state is exactly the two sections, as before, and loads */
    SsBuf n = {0};
    albw_fs_ss_write(&n);
    assert(!n.err && n.n == plain && !memcmp(n.p, usa ? "FRAU" : "FRA1", 4));
    assert(!albw_fs_ss_check(&n, why, sizeof why) && n.rd == n.n);
    n.rd = 0;
    albw_fs_ss_load(&n);
    assert(!n.err && n.rd == n.n);
    albw_files_lang = FILES_LANG_CHINESE;
    assert(!vrom_mount_locked() && vrom.active);
    n.rd = 0;
    assert(albw_fs_ss_check(&n, why, sizeof why) < 0 && strstr(why, "Chinese off"));
    free(n.p);

    /* the other release's files (converted at mount): the same rules */
    snprintf(name, sizeof name, "statex%d", usa);
    start(scratch, name);
    put_at("", other, "RegionBoot.szs", "font", 1000000000);
    put_at("", other_en, "LanguageBoot.szs", "text", 1000000000);
    assert(!vrom_mount_locked() && vrom.active && converted == 2);
    SsBuf c = {0};
    albw_fs_ss_write(&c);
    assert(!c.err && c.n > plain);
    unmount();
    put_at("", other_en, "LanguageBoot.szs", "TEXT", 1000000000);
    assert(!vrom_mount_locked() && vrom.active && converted == 2);
    assert(albw_fs_ss_check(&c, why, sizeof why) < 0 && strstr(why, "Chinese translation files changed"));
    unmount();
    put_at("", other_en, "LanguageBoot.szs", "text", 1000007200);
    assert(!vrom_mount_locked() && vrom.active && converted == 2);
    c.rd = 0;
    assert(!albw_fs_ss_check(&c, why, sizeof why) && c.rd == c.n);
    free(c.p);
    unmount();
}

int main(int argc, char **argv) {
    assert(argc == 2);
    char saves[PATH_MAX];
    snprintf(saves, sizeof saves, "%s/saves", argv[1]);
    setenv("ALBW_SAVE_DIR", saves, 1);   /* albw_fs_ss_load moves the saved archive roots here */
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
        put_font(luma[usa], own, "font");
        put_file(luma[usa], own_en, "text");
        convert = -1;
        assert(!files_lang_root(root, sizeof root, &convert) && !convert && strstr(root, luma[usa]));
        put_file("", other_en, "BAD");
        assert(!files_lang_root(root, sizeof root, &convert) && !convert && strstr(root, luma[usa]));
        assert(!vrom_mount_locked() && vrom.n_extents == 2 && !converted && checked == 2);

        /* this ROM's own files are checked too: a damaged one (a bad download) refuses the whole translation, as a
         * converted one does, rather than the game reading past it */
        unmount();
        put_file(luma[usa], own_en, "BAD");
        const char *why = vrom_mount_locked();
        assert(why && strstr(why, "LanguageBoot.szs") && !vrom.active);

        /* a symbolic link in place of a file this ROM's translation needs: the game's reads of the romfs override
         * folder do not follow links (O_NOFOLLOW), so it would mount and then fail every read. Refused at mount, and
         * the reason names the file. */
        snprintf(name, sizeof name, "link%d", usa);
        start(argv[1], name);
        char target[PATH_MAX];
        snprintf(target, sizeof target, "%s/real.szs", base);
        FILE *real = fopen(target, "w");
        assert(real && fputs("text", real) >= 0 && !fclose(real));
        put_font("", own, "font");
        link_in("", own_en, "LanguageBoot.szs", target);
        why = files_lang_root(root, sizeof root, &convert);   /* not a usable folder: the walk would not read the link */
        assert(why && strstr(why, "LanguageBoot.szs"));
        why = vrom_mount_locked();
        assert(why && strstr(why, "LanguageBoot.szs") && !vrom.active);
        unmount();
        put_file("", own_en, "text");
        link_in("", own, "RegionBoot.szs", target);
        why = vrom_mount_locked();
        assert(why && strstr(why, "RegionBoot.szs") && !vrom.active);
        unmount();
        put_font("", own, "font");   /* the same files as regular ones mount */
        assert(!vrom_mount_locked() && vrom.n_extents == 2 && checked == 2);

        /* a symbolic link in place of this ROM's region folder: the walk does not follow linked folders (lstat), so
         * RegionBoot.szs in it would never be mounted, and the Chinese text would show over the stock font. The folder
         * is not used, and the reason names the file. */
        snprintf(name, sizeof name, "dirlink%d", usa);
        start(argv[1], name);
        char real_dir[PATH_MAX], linked[PATH_MAX];
        snprintf(real_dir, sizeof real_dir, "%s/real", base);
        mkdir(real_dir, 0755);
        snprintf(target, sizeof target, "%s/RegionBoot.szs", real_dir);
        real = fopen(target, "w");
        assert(real && fputs("font", real) >= 0 && !fclose(real));
        put_file("", own_en, "text");
        snprintf(linked, sizeof linked, "%s/albw-port/%s/%s", base, files_langs[albw_files_lang].dir, own);
        assert(!symlink(real_dir, linked));
        why = files_lang_root(root, sizeof root, &convert);
        assert(why && strstr(why, "RegionBoot.szs"));
        why = vrom_mount_locked();
        assert(why && strstr(why, "RegionBoot.szs") && !vrom.active);

        /* ... nor does it hide a complete copy of the other release's files: that one is used (a linked file, too) */
        snprintf(name, sizeof name, "alt%d", usa);
        start(argv[1], name);
        put_file(luma[usa], own_en, "text");
        snprintf(linked, sizeof linked, "%s/albw-port/%s%s/%s", base, files_langs[albw_files_lang].dir, luma[usa], own);
        assert(!symlink(real_dir, linked));
        put_font("/romfs", other, "font");
        put_file("/romfs", other_en, "text");
        convert = -1;
        assert(!files_lang_root(root, sizeof root, &convert) && convert == 1 && strstr(root, "/romfs") && !strstr(root, "luma"));
        assert(!vrom_mount_locked() && vrom.n_extents == 2 && converted == 2);
        unmount();
        assert(!unlink(linked));
        put_font(luma[usa], own, "font");
        link_in(luma[usa], own_en, "LanguageBoot.szs", target);
        convert = -1;
        assert(!files_lang_root(root, sizeof root, &convert) && convert == 1 && strstr(root, "/romfs") && !strstr(root, "luma"));
        assert(!vrom_mount_locked() && vrom.n_extents == 2 && converted == 2);

        /* a required file that the walk did not mount after all (here: this ROM has no file of that name; or it went
         * away between the folder's choice and the walk): refused rather than mounted without it */
        snprintf(name, sizeof name, "unreg%d", usa);
        start(argv[1], name);
        rom_font = "RegionBoot.bin";
        make_romfs(argv[1], own);
        put_font("", own, "font");
        put_file("", own_en, "text");
        assert(!files_lang_root(root, sizeof root, &convert) && !convert);
        why = vrom_mount_locked();
        assert(why && strstr(why, "RegionBoot.szs") && !vrom.active);
        unmount();
        rom_font = "RegionBoot.szs";
        make_romfs(argv[1], own);

        /* only the other release's: its region and English folders, and its French one is left alone */
        snprintf(name, sizeof name, "other%d", usa);
        start(argv[1], name);
        put_font("/romfs", other, "font");
        put_file("/romfs", other_en, "text");
        put_file("/romfs", other_fr, "BAD");
        assert(!files_lang_root(root, sizeof root, &convert) && convert == 1);
        assert(!vrom_mount_locked() && vrom.n_extents == 2 && converted == 2);

        /* a translated file that does not fit: no half translation */
        unmount();
        put_font("/romfs", other, "BAD");
        assert(vrom_mount_locked() && !vrom.active);

        /* Chinese without its font (RegionBoot.szs): the text would show over the stock font, which has no Chinese
         * letters. Not used, and the reason names the missing file. */
        snprintf(name, sizeof name, "nofont%d", usa);
        start(argv[1], name);
        put_file(luma[usa], own_en, "text");
        why = files_lang_root(root, sizeof root, &convert);
        assert(why && strstr(why, "RegionBoot.szs"));
        assert(vrom_mount_locked() && !vrom.active);

        /* a complete install of the other release wins over an incomplete one of this ROM's */
        snprintf(name, sizeof name, "pick%d", usa);
        start(argv[1], name);
        put_file(luma[usa], own_en, "text");
        put_font("/romfs", other, "font");
        put_file("/romfs", other_en, "text");
        convert = -1;
        assert(!files_lang_root(root, sizeof root, &convert) && convert == 1 && strstr(root, "/romfs") && !strstr(root, "luma"));

        /* an empty LanguageBoot.szs (a failed copy or download) is not a translation */
        snprintf(name, sizeof name, "empty%d", usa);
        start(argv[1], name);
        put_font("", own, "font");
        put_file("", own_en, "");
        why = files_lang_root(root, sizeof root, &convert);
        assert(why && strstr(why, "LanguageBoot.szs"));
        put_file("", own_en, "text");
        put_font("", own, "");   /* and an empty font */
        why = files_lang_root(root, sizeof root, &convert);
        assert(why && strstr(why, "RegionBoot.szs"));

        /* Portuguese keeps the stock font (it has every Portuguese letter): LanguageBoot.szs alone is complete */
        albw_files_lang = FILES_LANG_PORTUGUESE;
        snprintf(name, sizeof name, "pt%d", usa);
        start(argv[1], name);
        put_file("", own_en, "");
        assert(files_lang_root(root, sizeof root, &convert));
        put_file("", own_en, "text");
        assert(!files_lang_root(root, sizeof root, &convert) && !convert);
        assert(!vrom_mount_locked() && vrom.n_extents == 1 && !converted && checked == 1);
        unmount();
        put_font("", own, "");   /* an empty archive that is not required: refused too, not passed to the game */
        assert(vrom_mount_locked() && !vrom.active);
        albw_files_lang = FILES_LANG_CHINESE;

        snprintf(name, sizeof name, "none%d", usa);
        start(argv[1], name);
        assert(files_lang_root(root, sizeof root, &convert));
        states(argv[1], own, own_en, usa);
    }
    puts("files_lang_test: ok");
    return 0;
}
