/* Apply translation recipes to the player's EU SARC in memory. Offsets refer
 * to decompressed data. Keep the original container type for the game loader. */
#include "archive.h"
#include "../assets/yaz0.h"
#include "../sdk/region_sarc.h"   /* yaz0_encode */
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

__asm__(".pushsection .rodata\n.hidden arabic_blob\narabic_blob:\n"
        ".incbin \"native/arabic/recipes.bin\"\n.popsection");
extern const unsigned char arabic_blob[];

typedef struct {
    const char *path;
    uint32_t offset, compressed, instructions, input, raw, output, crc;
} Recipe;
static const Recipe recipes[] = {
#include "index.inc"
};

size_t arabic_archive_count(void) { return sizeof recipes / sizeof *recipes; }

static const Recipe *lookup(const char *path) {
    for (size_t i = 0; i < arabic_archive_count(); i++)
        if (!strcmp(path, recipes[i].path)) return recipes + i;
    return NULL;
}

size_t arabic_archive_size(const char *path) {
    const Recipe *r = lookup(path);
    return r ? r->input : 0;
}

/* CRC-32 (zlib's), by table: about 12 MB is checked per Arabic launch. Windows'
 * zlib bridge exposes uncompress only for decoding, so no zlib crc32. */
static uint32_t checksum(const uint8_t *p, size_t n) {
    static uint32_t table[256];
    if (!table[1])   /* the mount runs once, under the fs lock */
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & -(c & 1));
            table[i] = c;
        }
    uint32_t c = ~0u;
    while (n--) c = table[(c ^ *p++) & 255] ^ (c >> 8);
    return ~c;
}

/* Yaz0 permits distances 1..4096 and lengths 3..273. Keep a short
 * hash chain in a sliding window so even large boot archives stay cheap. */
uint8_t *yaz0_encode(const uint8_t *p, uint32_t n, size_t *size) {
    uint32_t *head = calloc(65536 + 4096, sizeof *head);
    uint8_t *out = malloc(16 + n + (n + 7) / 8);
    if (!head || !out) { free(head); free(out); return NULL; }
    uint32_t *prev = head + 65536;
    memcpy(out, "Yaz0", 4);
    for (int j = 0; j < 4; j++) out[4+j] = n >> (24-8*j);
    memset(out + 8, 0, 8);
    size_t at = 16;
    for (uint32_t i = 0; i < n;) {
        size_t flags = at++;
        out[flags] = 0;
        for (int bit = 7; bit >= 0 && i < n; bit--) {
            uint32_t best = 1, dist = 0;
            for (uint32_t k = 0; k < best && i+k+2 < n; k++) {
                uint32_t j = i+k;
                unsigned h = ((p[j]*257u + p[j+1])*257u + p[j+2]) & 65535;
                uint32_t link = head[h];
                if (!k) {
                    for (int tries = 0; link && tries < 64; tries++) {
                        uint32_t a = link-1;
                        if (i-a > 4096) break;
                        uint32_t len = 0;
                        while (len < 273 && i+len < n && p[a+len] == p[i+len]) len++;
                        if (len >= 3 && len > best) { best = len; dist = i-a-1; }
                        if (best == 273) break;
                        link = prev[a & 4095];
                    }
                }
                prev[j & 4095] = head[h];
                head[h] = j+1;
            }
            if (best == 1) {
                out[flags] |= 1u << bit;
                out[at++] = p[i];
            } else {
                out[at++] = (best < 18 ? (best-2) << 4 : 0) | (dist >> 8);
                out[at++] = dist;
                if (best >= 18) out[at++] = best-18;
            }
            i += best;
        }
    }
    free(head);
    *size = at;
    /* the buffer was sized for no compression; the archive stays resident */
    uint8_t *fit = realloc(out, at);
    return fit ? fit : out;
}

uint8_t *arabic_archive(const char *path, const uint8_t *src, size_t *size) {
    const Recipe *r = lookup(path);
    if (!r) return NULL;
    int packed = yaz0_is(src, r->input);
    uint8_t *raw = packed ? malloc(r->raw) : NULL;
    uint8_t *ops = malloc(r->instructions), *dst = malloc(r->output), *result = NULL;
    uLongf bytes = r->instructions;
    if (!ops || !dst) goto done;
    if (packed) {
        if (!raw || yaz0_size(src, r->input) != r->raw ||
            yaz0_decompress(src, r->input, raw, r->raw)) goto done;
        src = raw;
    } else if (r->input != r->raw) goto done;
    if (checksum(src, r->raw) != r->crc ||
        uncompress(ops, &bytes, arabic_blob + r->offset, r->compressed) != Z_OK ||
        bytes != r->instructions) goto done;
    uint32_t used = 0;
    for (size_t i = 0; i < bytes;) {
        /* LE length, LE source offset or UINT32_MAX followed by literal bytes. */
        uint32_t len, off;
        if (bytes-i < 8) goto done;
        memcpy(&len, ops+i, 4);
        memcpy(&off, ops+i+4, 4);
        i += 8;
        if (len > r->output-used) goto done;
        if (off == UINT32_MAX) {
            if (len > bytes-i) goto done;
            memcpy(dst+used, ops+i, len);
            i += len;
        } else {
            if (off > r->raw || len > r->raw-off) goto done;
            memcpy(dst+used, src+off, len);
        }
        used += len;
    }
    if (used != r->output) goto done;
    if (packed) result = yaz0_encode(dst, used, size);
    else { result = dst; dst = NULL; *size = used; }
done:
    free(raw);
    free(ops);
    free(dst);
    return result;
}
