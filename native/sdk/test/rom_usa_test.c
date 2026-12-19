/* The American (USA) ROM: detection, the folders the game loads from, and save states kept apart from the European
 * ROM's (sdk/fs.c, sdk/rom_region.c). Uses made-up ROM headers, one process per case. No ROM needed.
 *   rom_usa_test <scratch folder> */
#define _GNU_SOURCE
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "../../runtime/runtime.h"
#include "../rom_region.c"

int albw_arabic, albw_files_lang;
uint8_t *region_archive(const uint8_t *f, size_t n, const uint8_t *r, size_t m, size_t *o) { (void)f; (void)n; (void)r; (void)m; (void)o; return NULL; }
const char *region_archive_check(const uint8_t *f, size_t n) { (void)f; (void)n; return NULL; }
static int arabic_chosen;                 /* layout.cfg `language ar`: what services.c's cfg_language sets */
int cfg_language(void) { albw_arabic |= arabic_chosen; return 1; }
size_t arabic_archive_count(void) { return 0; }
size_t arabic_archive_size(const char *path) { (void)path; return 0; }
uint8_t *arabic_archive(const char *path, const uint8_t *src, size_t *size) { (void)path; (void)src; (void)size; return NULL; }
bool SDL_ShowSimpleMessageBox(uint32_t flags, const char *title, const char *text, void *window) { (void)flags; (void)title; (void)text; (void)window; return false; }
void albw_fs_ss_write(SsBuf *);
int albw_fs_ss_check(SsBuf *, char *, size_t);

static int lang;                          /* what the European function finds */
static struct { uint8_t obj[0x80]; char region[16], folder[32]; } *g;
uint32_t func_00297AD8__decomp(uint32_t self) {
    static const char *const names[] = {"", "EU_English", "EU_German", "EU_French", "EU_Spanish", "EU_Italian"};
    ((uint8_t *)(uintptr_t)self)[1] = (uint8_t)lang;
    strcpy(g->region, "EU");
    strcpy(g->folder, names[lang]);
    return 77;
}

static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static char rom_file[4096];
/* a bare .cxi with an empty RomFS: NCCH header, IVFC header at 0x200, level 3 at 0x1200 */
static void make_rom(const char *dir, const char *code) {
    static uint8_t b[0x2400];
    memset(b, 0, sizeof b);
    memcpy(b + 0x100, "NCCH", 4);
    memcpy(b + 0x150, code, strlen(code));
    put32(b + 0x1B0, 1);
    put32(b + 0x1B4, 0x11);
    memcpy(b + 0x200, "IVFC", 4);
    put32(b + 0x204, 0x10000);
    put32(b + 0x244, 0x1000);
    put32(b + 0x24C, 12);
    put32(b + 0x1200, 0x28);
    snprintf(rom_file, sizeof rom_file, "%s/%s.cxi", dir, code);
    FILE *f = fopen(rom_file, "wb");
    assert(f && fwrite(b, 1, sizeof b, f) == sizeof b && !fclose(f));
    setenv("ALBW_ROM", rom_file, 1);
}

static void folders(int l, const char *region, const char *folder, int code) {
    memset(g, 0, sizeof *g);
    put32(g->obj + 12, (uint32_t)(uintptr_t)g->region);
    put32(g->obj + 16, sizeof g->region);
    put32(g->obj + 0x38, (uint32_t)(uintptr_t)g->folder);
    put32(g->obj + 0x3C, sizeof g->folder);
    lang = l;
    assert(func_00297AD8((uint32_t)(uintptr_t)g->obj) == 77);
    assert(!strcmp(g->region, region) && !strcmp(g->folder, folder) && g->obj[1] == code);
}

static void states(const char *own, const char *const *others, const char *word) {
    SsBuf s = {0};
    char why[128] = "";
    albw_fs_ss_write(&s);
    assert(!s.err && !memcmp(s.p, own, 4));
    assert(!albw_fs_ss_check(&s, why, sizeof why) && s.rd == s.n);
    for (; *others; others++) {
        s.rd = 0;
        memcpy(s.p, *others, 4);
        assert(albw_fs_ss_check(&s, why, sizeof why) < 0 && strstr(why, word));
    }
    free(s.p);
}

static void usa(void) {
    assert(albw_rom_usa() == 1);
    folders(1, "US", "US_English", 1);
    folders(3, "US", "US_French", 3);
    folders(4, "US", "US_Spanish", 4);
    folders(2, "US", "US_English", 1);   /* German, Italian: not in this ROM */
    folders(5, "US", "US_English", 1);
    states("FRAU", (const char *const[]){"FRA1", "FRAA", NULL}, "European");
    states("FRAU", (const char *const[]){"FRPT", NULL}, "Portuguese on");
    albw_files_lang = 1;                 /* mounted */
    states("FRPT", (const char *const[]){"FRAU", NULL}, "Portuguese off");
    states("FRPT", (const char *const[]){"FRCU", NULL}, "Chinese on");
    states("FRPT", (const char *const[]){"FRA1", "FRAA", "FRPE", "FRCE", NULL}, "European");
}
static void eur(void) {
    assert(albw_rom_usa() == 0);
    folders(2, "EU", "EU_German", 2);
    folders(1, "EU", "EU_English", 1);
    states("FRA1", (const char *const[]){"FRAU", "FRPT", "FRCU", NULL}, "American");
    states("FRA1", (const char *const[]){"FRCE", NULL}, "Chinese on");
    albw_files_lang = 2;
    states("FRCE", (const char *const[]){"FRA1", NULL}, "Chinese off");
}
/* Portuguese chosen without its files: back to English */
static void no_files(void) { albw_files_lang = 1; albw_rom_usa(); assert(!albw_files_lang); }
static void rejected(void) { albw_rom_usa(); }
/* Arabic chosen with the American ROM: its archives are the European ones, so English, said plainly, and no
 * attempt to build the Arabic overlay from US_ files (which ends in "missing translation inputs") */
static void usa_arabic(void) {
    char log[4096], text[4096] = "";
    snprintf(log, sizeof log, "%s.log", rom_file);
    int keep = dup(2);
    assert(keep >= 0 && freopen(log, "w", stderr));
    arabic_chosen = 1;
    int usa = albw_rom_usa();
    fflush(stderr);
    dup2(keep, 2);
    FILE *f = fopen(log, "r");
    assert(f);
    text[fread(text, 1, sizeof text - 1, f)] = 0;
    fclose(f);
    if (usa != 1 || albw_arabic || !strstr(text, "Arabic: not mounted (it needs the European ROM)") || strstr(text, "not mounted (invalid")) {
        fprintf(stdout, "rom_usa_test: Arabic + USA ROM: usa %d, albw_arabic %d, log:\n%s", usa, albw_arabic, text);
        fflush(stdout);
        _exit(1);
    }
    folders(1, "US", "US_English", 1);
    states("FRAU", (const char *const[]){"FRA1", "FRAA", NULL}, "European");
}

/* a rejected ROM is forgotten where it was recorded; a good one with the same file name elsewhere is kept */
static void record(const char *dir, const char *name, const char *rom) {
    char p[4096];
    snprintf(p, sizeof p, "%s/albw-port", dir);
    mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/albw-port/%s", dir, name);
    FILE *f = fopen(p, "w");
    assert(f && fprintf(f, "%s\n", rom) > 0 && !fclose(f));
}
static int recorded(const char *dir, const char *name) {
    char p[4096];
    snprintf(p, sizeof p, "%s/albw-port/%s", dir, name);
    return !access(p, F_OK);
}

static void run(const char *dir, const char *code, void (*fn)(void), int want) {
    make_rom(dir, code);
    fflush(NULL);
    pid_t p = fork();
    if (!p) { fn(); _exit(0); }
    int st;
    assert(waitpid(p, &st, 0) == p);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != want) {
        fprintf(stderr, "rom_usa_test: %s: status 0x%x, expected exit %d\n", code, st, want);
        exit(1);
    }
}

int main(int argc, char **argv) {
    assert(argc == 2);
    setenv("XDG_CONFIG_HOME", argv[1], 1);
    setenv("XDG_DATA_HOME", argv[1], 1);
    setenv("ALBW_NO_POPUP", "1", 1);
    g = mmap(NULL, sizeof *g, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);   /* 32-bit game addresses */
    assert(g != MAP_FAILED);
    run(argv[1], "CTR-P-BZLE", usa, 0);
    run(argv[1], "CTR-P-BZLE", usa_arabic, 0);
    run(argv[1], "CTR-P-BZLP", eur, 0);
    run(argv[1], "CTR-P-BZLE", no_files, 0);
    run(argv[1], "CTR-P-BZLP", no_files, 0);
    run(argv[1], "CTR-P-BZLJ", rejected, 3);
    run(argv[1], "CTR-P-AAAE", rejected, 3);
    run(argv[1], "CTR-P-BZLK", rejected, 3);      /* only the European and American releases: Korean, */
    run(argv[1], "CTR-P-BZLX", rejected, 3);      /* or any other letter, is refused, not opened as European */
    char bad[4096];
    snprintf(bad, sizeof bad, "%s/CTR-P-BZLJ.cxi", argv[1]);
    record(argv[1], "rom_path", "/good/CTR-P-BZLJ.cxi");
    record(argv[1], "rom_path_usa", bad);
    run(argv[1], "CTR-P-BZLJ", rejected, 3);
    assert(recorded(argv[1], "rom_path") && !recorded(argv[1], "rom_path_usa"));
    run(argv[1], "CTR-P-BZLJ", rejected, 3);      /* the same name only: as before */
    assert(!recorded(argv[1], "rom_path"));
    puts("rom_usa_test: ok");
    return 0;
}
