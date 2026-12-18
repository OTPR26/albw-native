/* A translated archive made for the other release gets this release's file hashes (sdk/region_sarc.c). Made-up archives,
 * no ROM needed. With arguments: region_sarc_test FILE ROM_FILE converts real ones (exit 1 = no fit). */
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

/* every file's data is one word: seed + its index in names */
static uint8_t *make(const char *const *names, int n, uint32_t seed, size_t *size) {
    uint8_t d[1024] = {0};
    memcpy(d, "SARC\x14\0\xFF\xFE", 8);
    memcpy(d + 0x14, "SFAT\x0C", 5);
    d[0x1A] = (uint8_t)n;
    put32(d + 0x1C, 101);
    uint32_t data = 0x20 + 16 * (uint32_t)n;
    put32(d + 12, data);
    for (int i = 0; i < n; i++) {
        uint8_t *e = d + 0x20 + 16 * i;
        put32(e, hash(names[i]));
        put32(e + 8, 4 * (uint32_t)i);
        put32(e + 12, 4 * (uint32_t)i + 4);
        put32(d + data + 4 * i, seed + (uint32_t)i);
    }
    qsort(d + 0x20, (size_t)n, 16, cmp);
    return yaz0_encode(d, data + 4 * (uint32_t)n, size);
}
static uint32_t find(const uint8_t *d, const char *name) {
    for (int i = 0; i < d[0x1A]; i++) {
        const uint8_t *e = d + 0x20 + 16 * i;
        if (i) assert(get32(e) > get32(e - 16));
        if (get32(e) == hash(name)) return get32(d + get32(d + 12) + get32(e + 8));
    }
    return 0;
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
    puts("region_sarc_test: ok");
    return 0;
}
