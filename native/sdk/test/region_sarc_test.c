/* A translated archive made for the other release gets this release's file hashes (sdk/region_sarc.c). Made-up archives,
 * no ROM needed. With arguments: region_sarc_test FILE ROM_FILE converts real ones (exit 1 = no fit), region_sarc_test FILE
 * checks one (exit 1 = damaged). */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../region_sarc.h"
#include "../../assets/yaz0.h"

static uint32_t hash(const char *s) { uint32_t h = 0; while (*s) h = h * 101 + (uint8_t)*s++; return h; }
static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint32_t get32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static int cmp(const void *a, const void *b) { uint32_t x = get32(a), y = get32(b); return x < y ? -1 : x > y; }

/* A SARC as the game's own: header (version 0x100, the size), SFAT, an empty SFNT block, then every file's data, one
 * word: seed + its index in names. Returns the decoded size; d holds 1024 bytes. */
static size_t raw(const char *const *names, int n, uint32_t seed, uint8_t *d) {
    memset(d, 0, 1024);
    memcpy(d, "SARC\x14\0\xFF\xFE", 8);
    d[0x11] = 1;   /* version 0x100 */
    memcpy(d + 0x14, "SFAT\x0C", 5);
    d[0x1A] = (uint8_t)n;
    put32(d + 0x1C, 101);
    uint32_t sfnt = 0x20 + 16 * (uint32_t)n, data = sfnt + 8;
    memcpy(d + sfnt, "SFNT\x08", 5);
    put32(d + 12, data);
    for (int i = 0; i < n; i++) {
        uint8_t *e = d + 0x20 + 16 * i;
        put32(e, hash(names[i]));
        put32(e + 8, 4 * (uint32_t)i);
        put32(e + 12, 4 * (uint32_t)i + 4);
        put32(d + data + 4 * i, seed + (uint32_t)i);
    }
    qsort(d + 0x20, (size_t)n, 16, cmp);
    put32(d + 8, data + 4 * (uint32_t)n);
    return data + 4 * (uint32_t)n;
}
/* a 16-byte name table ("aaa...a\0") between SFNT and the data, for named entries; returns the new size */
static size_t add_names(uint8_t *d, size_t dn) {
    uint32_t data = get32(d + 12);
    memmove(d + data + 16, d + data, dn - data);
    memset(d + data, 'a', 15);
    d[data + 15] = 0;
    put32(d + 12, data + 16);
    put32(d + 8, (uint32_t)(dn + 16));
    return dn + 16;
}
static uint8_t *entry(uint8_t *d, const char *name) {
    for (int i = 0; i < d[0x1A]; i++) if (get32(d + 0x20 + 16 * i) == hash(name)) return d + 0x20 + 16 * i;
    return NULL;
}
static uint8_t *make(const char *const *names, int n, uint32_t seed, size_t *size) {
    uint8_t d[1024];
    return yaz0_encode(d, (uint32_t)raw(names, n, seed, d), size);
}
static uint32_t find(const uint8_t *d, const char *name) {
    for (int i = 0; i < d[0x1A]; i++) {
        const uint8_t *e = d + 0x20 + 16 * i;
        if (i) assert(get32(e) > get32(e - 16));
        if (get32(e) == hash(name)) return get32(d + get32(d + 12) + get32(e + 8));
    }
    return 0;
}
/* a SARC of count files, nameless and empty (hashes 0, 1, ...); malloc'd, *dn its size */
static uint8_t *many(uint32_t count, size_t *dn) {
    size_t sfnt = 0x20 + 16 * (size_t)count;
    uint8_t *d = calloc(1, sfnt + 8);
    assert(d);
    memcpy(d, "SARC\x14\0\xFF\xFE", 8);
    put32(d + 8, (uint32_t)(sfnt + 8));
    put32(d + 12, (uint32_t)(sfnt + 8));
    d[0x11] = 1;
    memcpy(d + 0x14, "SFAT\x0C", 5);
    d[0x1A] = (uint8_t)count;
    d[0x1B] = (uint8_t)(count >> 8);
    put32(d + 0x1C, 101);
    for (uint32_t i = 0; i < count; i++) put32(d + 0x20 + 16 * i, i);
    memcpy(d + sfnt, "SFNT\x08", 5);
    *dn = sfnt + 8;
    return d;
}
/* a Yaz0 stream for dn bytes of output: lits literal bytes of d, then one back-reference ref (2 or 3 bytes) */
static uint8_t *yaz0_tail(const uint8_t *d, size_t dn, size_t lits, const uint8_t *ref, size_t ref_n, size_t *size) {
    uint8_t *s = calloc(1, 16 + lits + lits / 8 + 8), *p = s + 16, *group = NULL;
    assert(s);
    memcpy(s, "Yaz0", 4);
    for (int i = 0; i < 4; i++) s[4 + i] = (uint8_t)(dn >> (24 - 8 * i));
    for (size_t i = 0; i <= lits; i++) {
        if (i % 8 == 0) *(group = p++) = 0;
        if (i < lits) { *group |= (uint8_t)(0x80 >> i % 8); *p++ = d[i]; }
        else for (size_t k = 0; k < ref_n; k++) *p++ = ref[k];
    }
    *size = (size_t)(p - s);
    return s;
}
static uint8_t *slurp(const char *p, size_t *n) {
    FILE *f = fopen(p, "rb");
    if (!f) exit(2);
    fseek(f, 0, SEEK_END); *n = (size_t)ftell(f); rewind(f);
    uint8_t *b = malloc(*n + 1);
    if (!b || fread(b, 1, *n, f) != *n) exit(2);
    fclose(f);
    return b;
}

int main(int argc, char **argv) {
    size_t a, b, n = 0, m;
    if (argc == 2) {   /* region_sarc_test FILE: is a real translated archive one the game can read */
        uint8_t *x = slurp(argv[1], &a);
        const char *why = region_archive_check(x, a);
        if (why) fprintf(stderr, "%s: %s\n", argv[1], why);
        return !!why;
    }
    if (argc == 3) {
        uint8_t *x = slurp(argv[1], &a), *y = slurp(argv[2], &b), *o = region_archive(x, a, y, b, &n);
        if (!o) return 1;
        uint8_t *d = yaz0_decompress_alloc(o, n, &m), *r = yaz0_decompress_alloc(y, b, &a);
        for (int i = 0; i < (d[0x1A] | d[0x1B] << 8); i++) if (get32(d + 0x20 + 16 * i) != get32(r + 0x20 + 16 * i)) return 1;
        return 0;
    }
    static const char *const eu[] = {"EU/Font/MessageFont.bffnt", "EU_English/Message/Npc.msbt", "EU_English/Layout/a.bflyt", "World/Common.byaml"};
    static const char *const us[] = {"US/Font/MessageFont.bffnt", "US_English/Message/Npc.msbt", "US_English/Layout/a.bflyt", "World/Common.byaml"};
    static const char *const other[] = {"US/Font/MessageFont.bffnt", "US_English/Message/Npc.msbt", "US_English/Layout/b.bflyt", "World/Common.byaml"};
    for (int dir = 0; dir < 2; dir++) {
        const char *const *from = dir ? us : eu, *const *to = dir ? eu : us;
        uint8_t *x = make(from, 4, 1000, &a), *y = make(to, 4, 5, &b);
        uint8_t *o = region_archive(x, a, y, b, &n);
        assert(o);
        uint8_t *d = yaz0_decompress_alloc(o, n, &m);
        assert(d);
        for (int i = 0; i < 4; i++) assert(find(d, to[i]) == 1000u + (uint32_t)i);   /* the translation's data, the ROM's names */
        free(d); free(o); free(x); free(y);
    }
    uint8_t *x = make(eu, 4, 1, &a), *y = make(other, 4, 1, &b), *z = make(us, 3, 1, &m);
    assert(!region_archive(x, a, y, b, &n));      /* a file the ROM does not have */
    assert(!region_archive(x, a, z, m, &n));      /* another number of files */
    assert(!region_archive(x, a / 2, y, b, &n));  /* cut off */
    assert(!region_archive((const uint8_t *)"nothing", 7, y, b, &n));
    free(x); free(y); free(z);

    /* damaged archives (a bad download, a broken tool): the game reads entry offsets without checking them, so they
     * are refused here, on both paths: converted (region_archive) and used as they are (region_archive_check) */
    uint8_t d[1024];
    size_t dn = raw(eu, 4, 1, d);
    assert(!sarc_check(d, dn));
    y = make(us, 4, 5, &b);
    x = make(eu, 4, 1, &a);
    assert(!region_archive_check(x, a));
    assert(region_archive_check(x, 0));                               /* an empty file */
    assert(region_archive_check(x, a - 1));                           /* the Yaz0 stream cut off */
    assert(region_archive_check(d, dn));                              /* not Yaz0-packed */
    free(x);
    /* a back-reference longer than the output left: the game's decoder (00115E38) copies all of it and stops only when
     * exactly nothing is left, so it writes past its buffer (and, past zero, keeps going). Refused, though clipped at
     * the end it would decode to a good archive. The last 7 bytes are 0 (the last two data words' high bytes). */
    static const uint8_t zero7[7];
    assert(dn > 8 && !memcmp(d + dn - 7, zero7, 3) && !memcmp(d + dn - 3, zero7, 3));
    static const uint8_t len3[] = {0x10, 3}, len18[] = {0x00, 3, 0};   /* 3 bytes from 4 back; 0x12 bytes from 4 back */
    x = yaz0_tail(d, dn, dn - 3, len3, 2, &a);                         /* exactly the 3 bytes left: fine */
    assert(!region_archive_check(x, a));
    free(x);
    for (int k = 0; k < 2; k++) {
        x = k ? yaz0_tail(d, dn, dn - 1, len18, 3, &a) : yaz0_tail(d, dn, dn - 1, len3, 2, &a);   /* 1 byte left */
        uint8_t *clip = yaz0_decompress_alloc(x, a, &m);              /* other users of yaz0.c clip it, as before */
        assert(clip && m == dn && !memcmp(clip, d, dn));
        free(clip);
        if (!region_archive_check(x, a)) { fprintf(stderr, "region_sarc_test: region_archive_check accepts a back-reference past the end (%d)\n", k); return 1; }
        if (region_archive(x, a, y, b, &n)) { fprintf(stderr, "region_sarc_test: region_archive converts a back-reference past the end (%d)\n", k); return 1; }
        free(x);
    }
    static const struct { const char *what; uint32_t at, value; int u16; } damage[] = {
        {"an entry ends past the data", 0x20 + 16 * 3 + 12, 0x1000, 0},
        {"an entry starts after its end", 0x20 + 8, 0x100, 0},
        {"the data offset past the end", 12, 0x1000, 0},
        {"the data offset inside SFAT", 12, 0x20, 0},
        {"no SFNT block", 0x20 + 16 * 4, 0, 0},
        {"the size field is not the size", 8, 0x200, 0},
        {"version 0", 0x10, 0, 1},
        {"header size", 4, 0x10, 1},
        {"SFAT header size", 0x18, 0x10, 1},
        {"more files than the archive holds", 0x1A, 200, 1},
        {"hashes out of order", 0x20, 0xFFFFFFFFu, 0},
        {"a name in an empty name table", 0x20 + 4, 0x01000000u, 0},
    };
    for (size_t i = 0; i < sizeof damage / sizeof *damage; i++) {
        uint8_t c[1024];
        memcpy(c, d, sizeof c);
        if (damage[i].u16) { c[damage[i].at] = (uint8_t)damage[i].value; c[damage[i].at + 1] = (uint8_t)(damage[i].value >> 8); }
        else put32(c + damage[i].at, damage[i].value);
        if (!sarc_check(c, dn)) { fprintf(stderr, "region_sarc_test: sarc_check accepts %s\n", damage[i].what); return 1; }
        x = yaz0_encode(c, (uint32_t)dn, &a);
        if (!region_archive_check(x, a)) { fprintf(stderr, "region_sarc_test: region_archive_check accepts %s\n", damage[i].what); return 1; }
        if (region_archive(x, a, y, b, &n)) { fprintf(stderr, "region_sarc_test: region_archive converts %s\n", damage[i].what); return 1; }
        free(x);
    }
    assert(sarc_check(d, dn - 1) && sarc_check(d, 0x27));            /* cut off */
    /* the game reads an archive only when 0 < count < 0x4000 (003FD9B4, 00493408): other counts are refused here */
    static const struct { uint32_t count; int ok; } counts[] = {{1, 1}, {0x3FFF, 1}, {0, 0}, {0x4000, 0}};
    int wrong = 0;
    for (size_t i = 0; i < sizeof counts / sizeof *counts; i++) {
        uint8_t *c = many(counts[i].count, &m);
        x = yaz0_encode(c, (uint32_t)m, &a);
        if ((sarc_check(c, m) == NULL) != counts[i].ok || (region_archive_check(x, a) == NULL) != counts[i].ok) {
            fprintf(stderr, "region_sarc_test: %s %u files\n", counts[i].ok ? "refuses" : "accepts", counts[i].count);
            wrong++;
        }
        free(x); free(c);
    }
    if (wrong) return 1;
    /* with a 16-byte name table: a name inside it is fine, one past it or a collision index that steps back before the
     * first entry is not */
    dn = add_names(d, dn);
    assert(!sarc_check(d, dn));
    put32(d + 0x20 + 4, 0x01000000u);
    assert(!sarc_check(d, dn));
    put32(d + 0x20 + 4, 0x01000004u);
    assert(sarc_check(d, dn));
    put32(d + 0x20 + 4, 0x02000000u);
    assert(sarc_check(d, dn));
    put32(d + 0x20 + 4, 0);
    put32(d + 0x30, get32(d + 0x20));                                  /* two files with one hash ... */
    assert(sarc_check(d, dn));
    put32(d + 0x20 + 4, 0x01000000u); put32(d + 0x30 + 4, 0x02000000u); /* ... are fine when named */
    assert(!sarc_check(d, dn));
    /* ... with their one-based places among the files of that hash: the game's lookup (003FDB08) steps back from the
     * file its search found by that index and compares names forward from there, so any other index skips a file or
     * starts in another hash's files. A name runs to its NUL, which must come before the data (003FDC34 copies it). */
    uint32_t names = get32(d + 12) - 16;
    static const struct { const char *what; uint32_t first, second, third; int nul; } named[] = {
        {"one-based collision indices", 0x01000000u, 0x02000000u, 0x01000003u, 1},
        {"two files of one hash, both index 1", 0x01000000u, 0x01000000u, 0, 0},
        {"two files of one hash, the second index 0", 0x01000000u, 0x00000001u, 0, 0},
        {"a file of its own hash, index 0", 0x01000000u, 0x02000000u, 0x00000001u, 0},
        {"a file of its own hash, index 2", 0x01000000u, 0x02000000u, 0x02000000u, 0},
        {"a name with no NUL before the data", 0x01000000u, 0x02000000u, 0x01000003u, -1},
    };
    wrong = 0;
    for (size_t i = 0; i < sizeof named / sizeof *named; i++) {
        put32(d + 0x20 + 4, named[i].first); put32(d + 0x30 + 4, named[i].second); put32(d + 0x40 + 4, named[i].third);
        d[names + 15] = named[i].nul < 0 ? 'a' : 0;
        x = yaz0_encode(d, (uint32_t)dn, &a);
        if ((sarc_check(d, dn) == NULL) != (named[i].nul > 0) || (region_archive_check(x, a) == NULL) != (named[i].nul > 0)) {
            fprintf(stderr, "region_sarc_test: %s %s\n", named[i].nul > 0 ? "refuses" : "accepts", named[i].what);
            wrong++;
        }
        free(x);
    }
    if (wrong) return 1;
    put32(d + 0x40 + 4, 0);
    d[names + 15] = 0;

    /* a named file whose path starts with the folder name: the game compares that name, which still says EU/ after
     * the hash says US/, so its lookup would fail. Refused (the translation falls back to English). A named file the
     * conversion leaves alone is fine. */
    for (int dir = 0; dir < 2; dir++) {
        const char *const *from = dir ? us : eu, *const *to = dir ? eu : us;
        uint8_t *z2 = make(to, 4, 5, &m);
        dn = add_names(d, raw(from, 4, 1, d));
        put32(entry(d, from[3]) + 4, 0x01000000u);   /* World/Common.byaml */
        x = yaz0_encode(d, (uint32_t)dn, &a);
        uint8_t *o = region_archive(x, a, z2, m, &n);
        assert(o);
        free(o); free(x);
        put32(entry(d, from[1]) + 4, 0x01000000u);   /* EU_English/Message/Npc.msbt */
        x = yaz0_encode(d, (uint32_t)dn, &a);
        assert(!sarc_check(d, dn));
        if (region_archive(x, a, z2, m, &n)) { fprintf(stderr, "region_sarc_test: region_archive converts a named %s file\n", dir ? "US/" : "EU/"); return 1; }
        free(x); free(z2);
    }
    free(y);
    puts("region_sarc_test: ok");
    return 0;
}
