/* Translated archives between the European and American releases: see region_sarc.h.
 *
 * SARC: "SARC" header (0x14 bytes), "SFAT" { u16 header size 0xC, u16 count, u32 hash multiplier }, then count
 * entries { u32 hash, u32 name, u32 start, u32 end } in ascending hash order (the game searches by halves).
 * hash = fold of h * multiplier + character, so changing "EU" to "US" at the start of an n-character path adds
 * ('U'-'E') * m^(n-1) + ('S'-'U') * m^(n-2). The paths are not stored, only their hashes: the length is the one whose
 * result exists in the other release's archive. */
#include "region_sarc.h"
#include "../assets/yaz0.h"
#include <stdlib.h>
#include <string.h>

#define MAX_PATH_CHARS 128

static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }

/* the number of files, 0 = not a SARC this code knows */
static uint32_t sarc_files(const uint8_t *d, size_t n) {
    if (n < 0x20 || memcmp(d, "SARC", 4) || d[4] != 0x14 || d[5] || d[6] != 0xFF || d[7] != 0xFE ||
        memcmp(d + 0x14, "SFAT", 4)) return 0;
    uint32_t count = (uint32_t)d[0x1A] | (uint32_t)d[0x1B] << 8;
    return count <= (n - 0x20) / 16 ? count : 0;
}

static int has_hash(const uint8_t *d, uint32_t count, uint32_t h) {
    for (uint32_t i = 0; i < count; i++) if (get32(d + 0x20 + 16 * i) == h) return 1;
    return 0;
}

static int by_hash(const void *a, const void *b) {
    uint32_t x = get32(a), y = get32(b);
    return x < y ? -1 : x > y;
}

static int convert(uint8_t *d, size_t n, const uint8_t *ref, size_t ref_n) {
    uint32_t count = sarc_files(d, n), refs = sarc_files(ref, ref_n), mul = count ? get32(d + 0x1C) : 0;
    if (!count || count != refs || mul != get32(ref + 0x1C)) return -1;
    for (uint32_t i = 0; i < count; i++) {
        uint8_t *e = d + 0x20 + 16 * i;
        uint32_t h = get32(e), found = h, power = 1;
        if (has_hash(ref, refs, h)) continue;   /* a path without the folder name: the same in both */
        int hits = 0;
        for (int len = 2; len <= MAX_PATH_CHARS; len++, power *= mul) {   /* power = mul^(len-2) */
            uint32_t delta = power * mul * ('U' - 'E') - power * ('U' - 'S');
            if (has_hash(ref, refs, h + delta)) { found = h + delta; hits++; }
            if (has_hash(ref, refs, h - delta)) { found = h - delta; hits++; }
        }
        if (hits != 1) return -1;
        put32(e, found);
    }
    qsort(d + 0x20, count, 16, by_hash);
    for (uint32_t i = 1; i < count; i++)
        if (get32(d + 0x20 + 16 * i) == get32(d + 0x10 + 16 * i)) return -1;
    return 0;
}

static uint8_t *unpack(const uint8_t *p, size_t n, size_t *out) {
    size_t size = yaz0_is(p, n) ? yaz0_size(p, n) : 0;
    return size && size <= 64u << 20 ? yaz0_decompress_alloc(p, n, out) : NULL;
}

uint8_t *region_archive(const uint8_t *file, size_t n, const uint8_t *rom, size_t rom_n, size_t *out_n) {
    size_t dn = 0, rn = 0;
    uint8_t *d = unpack(file, n, &dn), *r = unpack(rom, rom_n, &rn), *out = NULL;
    if (d && r && !convert(d, dn, r, rn)) out = yaz0_encode(d, (uint32_t)dn, out_n);
    free(d);
    free(r);
    return out;
}
