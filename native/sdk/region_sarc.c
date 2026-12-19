/* Translated archives between the European and American releases: see region_sarc.h.
 *
 * SARC: "SARC" header (0x14 bytes), "SFAT" { u16 header size 0xC, u16 count, u32 hash multiplier }, then count
 * entries { u32 hash, u32 name, u32 start, u32 end } in ascending hash order (the game searches by halves).
 * hash = fold of h * multiplier + character, so changing "EU" to "US" at the start of an n-character path adds
 * ('U'-'E') * m^(n-1) + ('S'-'U') * m^(n-2). The paths are not stored, only their hashes: the length is the one whose
 * result exists in the other release's archive. Named files (SFNT) are refused: the game compares a named file's stored
 * path too, and that would still begin with the other folder name. Neither supported translation names its files. */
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

static uint32_t get16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }

/* the layout of the game's own archives (every SARC in the ROM passes): SFNT { "SFNT", u16 8, u16 0 } follows SFAT, then
 * the names (each ending in a NUL), then the files' data from the header's data offset. An entry's name field is 0, or
 * (collision index << 24) | name offset / 4, the index being the entry's one-based place among the entries with its hash:
 * the game steps back by the index from the entry its search found and compares names. */
const char *sarc_check(const uint8_t *d, size_t n) {
    if (n < 0x28 || memcmp(d, "SARC", 4) || get16(d + 4) != 0x14 || d[6] != 0xFF || d[7] != 0xFE) return "not a SARC archive";
    if (get32(d + 8) != n) return "its size field is not its size";
    if (get16(d + 0x10) != 0x100) return "unknown SARC version";
    if (memcmp(d + 0x14, "SFAT", 4) || get16(d + 0x18) != 0xC) return "no SFAT block";
    uint32_t count = get16(d + 0x1A);
    if (!count || count >= 0x4000) return "it has no files or too many";   /* the game's readers: 0 < count < 0x4000 */
    size_t sfnt = 0x20 + 16 * (size_t)count, data = get32(d + 12);
    if (sfnt + 8 > n || memcmp(d + sfnt, "SFNT", 4) || get16(d + sfnt + 4) != 8) return "no SFNT block";
    if (data < sfnt + 8 || data > n) return "its data offset is outside the archive";
    for (uint32_t i = 0, group = 0; i < count; i++) {
        const uint8_t *e = d + 0x20 + 16 * i;
        uint32_t name = get32(e + 4), start = get32(e + 8), end = get32(e + 12);
        if (start > end || end > n - data) return "a file's data lies outside the archive";
        if (i && get32(e) != get32(e - 16)) group = i;   /* the first file with this hash */
        size_t at = sfnt + 8 + (size_t)(name & 0xFFFFFF) * 4;
        if (name && (at >= data || !memchr(d + at, 0, data - at))) return "a file's name lies outside the archive";
        /* the game steps back from the file its search found by this index, then compares names forward: it must be the
         * file's one-based place among the files with its hash */
        if (name && name >> 24 != i - group + 1) return "a file's name has the wrong collision index";
        /* equal hashes only for named files (the game tells them apart by name) */
        if (i && (get32(e) < get32(e - 16) || (get32(e) == get32(e - 16) && (!name || !get32(e - 12)))))
            return "its files are out of order";
    }
    return NULL;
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
    if (sarc_check(d, n)) return -1;
    uint32_t count = sarc_files(d, n), refs = sarc_files(ref, ref_n), mul = count ? get32(d + 0x1C) : 0;
    if (!count || count != refs || mul != get32(ref + 0x1C)) return -1;
    for (uint32_t i = 0; i < count; i++) {
        uint8_t *e = d + 0x20 + 16 * i;
        uint32_t h = get32(e), found = h, power = 1;
        if (has_hash(ref, refs, h)) continue;   /* a path without the folder name: the same in both */
        if (get32(e + 4)) return -1;   /* named: the game also compares the stored name, which keeps the old folder */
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

/* decoded as the game decodes it (00115E38), which trusts the stream: a back-reference past the end of the output is
 * refused, not clipped, as the game would write past its buffer */
static uint8_t *unpack(const uint8_t *p, size_t n, size_t *out) {
    size_t size = yaz0_is(p, n) ? yaz0_size(p, n) : 0;
    uint8_t *d = size && size <= 64u << 20 ? malloc(size) : NULL;
    if (d && yaz0_decompress_exact(p, n, d, size)) {
        free(d);
        d = NULL;
    }
    if (d) *out = size;
    return d;
}

const char *region_archive_check(const uint8_t *file, size_t n) {
    if (!n) return "the file is empty";
    if (!yaz0_is(file, n)) return "not a Yaz0-packed archive";
    size_t dn = 0;
    uint8_t *d = unpack(file, n, &dn);
    if (!d) return "the Yaz0 data is cut off or damaged";
    const char *why = sarc_check(d, dn);
    free(d);
    return why;
}

uint8_t *region_archive(const uint8_t *file, size_t n, const uint8_t *rom, size_t rom_n, size_t *out_n) {
    size_t dn = 0, rn = 0;
    uint8_t *d = unpack(file, n, &dn), *r = unpack(rom, rom_n, &rn), *out = NULL;
    if (d && r && !convert(d, dn, r, rn)) out = yaz0_encode(d, (uint32_t)dn, out_n);
    free(d);
    free(r);
    return out;
}
