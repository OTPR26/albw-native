/* Save states across builds (native/SAVESTATES.md "Other builds").
 *
 * A state holds memory at fixed addresses (game heap, device memory, arena, thread stacks) plus the
 * static data ranges of the binary. After a relink, words that point INTO the binary (function
 * pointers, return addresses, pointers to native statics and string literals) and the static data
 * ranges themselves are at other addresses. The game's generated data (vtables, tables, strings,
 * globals: tools/gen_data.py) sits at fixed addresses (tools/link.sh --section-start), so the bulk of
 * the pointers do not move at all.
 *
 * Saving appends a trailer (older loaders ignore it):
 *   XLAY  layout of the state's own records (MainHdr / OsThrHdr sizes, offsets)
 *   RNGA  the saved ranges: name, address, size
 *   SYMS  the binary's allocated sections and its symbol table (.symtab + .strtab)
 *   RODA  the binary's .rodata (string literals have no symbols: matched by content)
 *   CODE  the code of every function with a return address on a saved stack
 * Loading a state of another build converts it in memory before the normal load:
 *   - every word that points into the old binary is mapped to the same symbol + offset in this one
 *     (locals keyed by source file + name). In heap-like memory only exact function starts count as
 *     code pointers (a random word hits one of ~65,000 addresses, not a 9 MB range); on stacks and in
 *     register contexts return addresses map by offset when the function is unchanged (same size,
 *     same bytes except relocated operands); a CHANGED function that was mid-call refuses the load;
 *   - static data moves symbol by symbol into this build's ranges (ranges at the same fixed
 *     address, and the named ranges, whole);
 *   - pointers to string literals are matched by the string's bytes.
 * Limits: a state cannot be converted when a function on a saved stack changed (the message names
 * it), when the state records changed layout (os / gfx / fs / renderer structs: their own checks),
 * or across 32 / 64 bit. */
#define _GNU_SOURCE
#include <elf.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "runtime.h"
#include "ss_convert.h"

#define TAG(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)

/* ------------------------------------------------------------------ images
 * The symbol tables are read the same way for ELF32 and ELF64 (image_syms / image_syms64, and
 * native/runtime/test/ss_convert_test.c checks both on -m32 and -m64); the conversion itself and
 * the trailer are 32-bit only (the #else at the end). */
#define SS_MAX_SECS  96
#define SS_UNUSED __attribute__((unused))   /* the shared helpers are unused by the 64-bit stub */
#define SS_CONVERT_HAVE_SYMS64 1            /* image_syms64 (the unit test's ELF64 cases) */
typedef struct { uint32_t addr, size, flags; char name[24]; } Sec;   /* the SYMS trailer stores these: fixed layout */
/* dup: key not unique; sized: st_size != 0, or the size of a co-located sized symbol (an alias);
 * typed: STT_FUNC / STT_OBJECT; shndx: the symbol's section; idx: its symbol-table index */
typedef struct { uint32_t addr, size; const char *name, *file; uint8_t exec, sized, dup, local, typed; uint16_t shndx; uint32_t idx; } Sym;
typedef struct {
    Sec sec[SS_MAX_SECS];
    int nsec;
    Sym *sym;          /* sorted by address */
    int nsym;
    uint32_t *hash;    /* key -> index + 1, open addressing */
    uint32_t hcap;
    const uint8_t *ro; /* .rodata bytes and address */
    uint32_t ro_addr, ro_size;
    /* old image only: code of the functions on the saved stacks */
    const uint8_t *code;
    size_t code_n;
} Image;

SS_UNUSED static uint32_t fnv(const char *a, const char *b) {
    uint32_t h = 2166136261u;
    if (a) for (; *a; a++) h = (h ^ (uint8_t)*a) * 16777619u;
    h = (h ^ 1u) * 16777619u;
    for (; *b; b++) h = (h ^ (uint8_t)*b) * 16777619u;
    return h;
}
/* key = name + file + binding: a global and a local of the same name are different symbols
 * (merged objects whose locals lack STT_FILE entries would otherwise collide and mark both
 * ambiguous, leaving global pointers unmapped) */
SS_UNUSED static int same_key(const Sym *x, const Sym *y) {
    if (x->local != y->local) return 0;
    if (strcmp(x->name, y->name)) return 0;
    if (!x->file != !y->file) return 0;
    return !x->file || !strcmp(x->file, y->file);
}
/* by address; at one address (aliases) the symbol that carries the real extent first: sized
 * STT_FUNC / STT_OBJECT, then other sized symbols, then unsized ones (--defsym aliases from
 * tools/gen_names.py have st_size 0; asm and data labels); then symbol-table order
 * (qsort is not stable: without it which alias came first could change between builds) */
SS_UNUSED static int sym_rank(const Sym *s) { return s->sized ? (s->typed ? 0 : 1) : 2; }
SS_UNUSED static int cmp_sym(const void *a, const void *b) {
    const Sym *x = a, *y = b;
    if (x->addr != y->addr) return x->addr < y->addr ? -1 : 1;
    int rx = sym_rank(x), ry = sym_rank(y);
    if (rx != ry) return rx < ry ? -1 : 1;
    return x->idx < y->idx ? -1 : x->idx > y->idx ? 1 : 0;
}

SS_UNUSED static const Sec *sec_of(const Image *im, uint32_t a) {
    for (int i = 0; i < im->nsec; i++)
        if (a >= im->sec[i].addr && a - im->sec[i].addr < im->sec[i].size) return &im->sec[i];
    return NULL;
}

/* one symbol-table entry of either ELF class */
typedef struct { uint32_t name; uint8_t info; uint16_t shndx; uint64_t value, size; } SymIn;
SS_UNUSED static SymIn sym_in(const void *st, uint32_t i, int elf64) {
    SymIn r;
    if (elf64) {
        Elf64_Sym s;
        memcpy(&s, (const uint8_t *)st + (size_t)i * sizeof s, sizeof s);
        r = (SymIn){s.st_name, s.st_info, s.st_shndx, s.st_value, s.st_size};
    } else {
        Elf32_Sym s;
        memcpy(&s, (const uint8_t *)st + (size_t)i * sizeof s, sizeof s);
        r = (SymIn){s.st_name, s.st_info, s.st_shndx, s.st_value, s.st_size};
    }
    return r;
}

/* the span of im->sym[i]: up to the next symbol at a higher address, or the end of its section */
SS_UNUSED static uint32_t sym_span(const Image *im, int i) {
    const Sym *s = &im->sym[i];
    const Sec *sc = sec_of(im, s->addr);
    uint32_t end = sc ? sc->addr + sc->size : s->addr;
    for (int j = i + 1; j < im->nsym; j++)
        if (im->sym[j].addr > s->addr) { if (im->sym[j].addr < end) end = im->sym[j].addr; break; }
    return end - s->addr;
}

/* build sym[] / hash from a symbol table (elf64: Elf64_Sym entries, else Elf32_Sym; read with
 * memcpy: st need not be aligned) */
SS_UNUSED static int image_syms_any(Image *im, const void *st, uint32_t n, int elf64, const char *str, uint32_t strn) {
    im->sym = calloc(n ? n : 1, sizeof *im->sym);
    if (!im->sym) return -1;
    const char *file = NULL;
    for (uint32_t i = 0; i < n; i++) {
        SymIn s = sym_in(st, i, elf64);
        if (s.name >= strn) continue;
        const char *nm = str + s.name;
        int type = ELF32_ST_TYPE(s.info), bind = ELF32_ST_BIND(s.info);   /* the same for ELF64 */
        if (type == STT_FILE) { file = nm; continue; }
        if (type != STT_FUNC && type != STT_OBJECT && type != STT_NOTYPE) continue;
        if (!*nm || nm[0] == '.' || nm[0] == '$' || s.shndx == SHN_UNDEF || s.shndx >= SHN_LORESERVE) continue;
        if (s.value > 0xFFFFFFFFu || s.size > 0xFFFFFFFFu) continue;   /* addresses are 32-bit (low-4GB layout) */
        const Sec *sc = sec_of(im, (uint32_t)s.value);
        if (!sc) continue;
        Sym *d = &im->sym[im->nsym++];
        d->addr = (uint32_t)s.value;
        d->size = (uint32_t)s.size;
        d->name = nm;
        d->file = bind == STB_LOCAL ? file : NULL;
        d->local = bind == STB_LOCAL;
        d->exec = (sc->flags & SHF_EXECINSTR) != 0;
        d->sized = s.size != 0;
        d->typed = type == STT_FUNC || type == STT_OBJECT;
        d->shndx = s.shndx;
        d->idx = i;
    }
    qsort(im->sym, im->nsym, sizeof *im->sym, cmp_sym);
    /* an unsized alias of a sized symbol (--defsym NAME=func_X: st_size 0, STT_NOTYPE from GNU ld,
     * STT_FUNC from lld, at the same address in the same section) is that symbol: its size, not
     * the span up to the next symbol, which takes in the alignment padding after the function.
     * The padding moves with unrelated code: the 0x124 bytes of sead_Framework_Run read as 0x128
     * in one build and 0x12c in the next refused cross-build loads ("was running and changed",
     * GitHub #79). The first sized STT_FUNC / STT_OBJECT of the address (cmp_sym) in the alias's
     * section gives the size. */
    for (int i = 0, j; i < im->nsym; i = j) {
        for (j = i + 1; j < im->nsym && im->sym[j].addr == im->sym[i].addr; j++) {}
        for (int k = i; k < j; k++) {
            Sym *s = &im->sym[k];
            if (s->sized) continue;
            for (int m = i; m < j; m++) {
                const Sym *t = &im->sym[m];
                if (t->sized && t->typed && t->size && t->shndx == s->shndx) { s->size = t->size; break; }
            }
        }
        for (int k = i; k < j; k++) if (im->sym[k].size) im->sym[k].sized = 1;
    }
    /* truly unsized symbols (asm labels, game-data labels): up to the next symbol or the section end */
    for (int i = 0; i < im->nsym; i++)
        if (!im->sym[i].size) im->sym[i].size = sym_span(im, i);
    im->hcap = 1;
    while (im->hcap < (uint32_t)im->nsym * 2 + 16) im->hcap <<= 1;
    im->hash = calloc(im->hcap, sizeof *im->hash);
    if (!im->hash) return -1;
    for (int i = 0; i < im->nsym; i++) {
        uint32_t h = fnv(im->sym[i].file, im->sym[i].name) & (im->hcap - 1);
        while (im->hash[h]) {
            if (same_key(&im->sym[im->hash[h] - 1], &im->sym[i])) {
                /* multiple copies sharing a key (e.g. duplicated local helpers) are ambiguous:
                 * mark both so find_key returns NULL and lets sym_at fall back or leave unmapped */
                im->sym[im->hash[h] - 1].dup = 1;
                im->sym[i].dup = 1;
                break;
            }
            h = (h + 1) & (im->hcap - 1);
        }
        if (!im->hash[h]) im->hash[h] = (uint32_t)i + 1;
    }
    return 0;
}
SS_UNUSED static int image_syms(Image *im, const Elf32_Sym *st, uint32_t n, const char *str, uint32_t strn) {
    return image_syms_any(im, st, n, 0, str, strn);
}
SS_UNUSED static int image_syms64(Image *im, const Elf64_Sym *st, uint32_t n, const char *str, uint32_t strn) {
    return image_syms_any(im, st, n, 1, str, strn);
}

SS_UNUSED static const Sym *find_key(const Image *im, const Sym *k) {
    uint32_t h = fnv(k->file, k->name) & (im->hcap - 1);
    while (im->hash[h]) {
        const Sym *s = &im->sym[im->hash[h] - 1];
        if (same_key(s, k)) return s->dup || k->dup ? NULL : s;
        h = (h + 1) & (im->hcap - 1);
    }
    return NULL;
}

/* the symbols containing a (several can share an address: aliases, in cmp_sym order: the sized
 * symbol before its unsized aliases) */
SS_UNUSED static int sym_at(const Image *im, uint32_t a, int *first) {
    int lo = 0, hi = im->nsym - 1, r = -1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (im->sym[m].addr <= a) { r = m; lo = m + 1; } else hi = m - 1;
    }
    if (r < 0) return 0;
    int f = r;
    while (f > 0 && im->sym[f - 1].addr == im->sym[r].addr) f--;
    *first = f;
    return r - f + 1;
}

#if UINTPTR_MAX == 0xFFFFFFFFu
#define SS_MAX_BLOBS 512   /* >= 16 fixed + SS_MAX_RANGES (256) + 2*64 threads */
extern char albw_data[] __attribute__((weak));   /* the game's .data (tools/gen_data.py, .albw_rw) */
/* ------------------------------------------------------------------ this binary */
static Image g_self;
static int g_self_ok = -1;
static int g_self_sec_overflow;
static uint8_t *g_self_file;   /* .symtab / .strtab / section names of this binary */

static int self_image(void) {
    if (g_self_ok >= 0) return g_self_ok;
    g_self_ok = 0;
    FILE *f = fopen(albw_exe_path(), "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    g_self_file = malloc((size_t)n);
    if (!g_self_file || fread(g_self_file, 1, (size_t)n, f) != (size_t)n) { fclose(f); return 0; }
    fclose(f);
    const Elf32_Ehdr *eh = (const Elf32_Ehdr *)g_self_file;
    if (memcmp(eh->e_ident, ELFMAG, SELFMAG) || eh->e_ident[EI_CLASS] != ELFCLASS32) return 0;
    const Elf32_Shdr *sh = (const Elf32_Shdr *)(g_self_file + eh->e_shoff);
    const char *shs = (const char *)g_self_file + sh[eh->e_shstrndx].sh_offset;
    const Elf32_Shdr *sym = NULL, *str = NULL;
    for (int i = 0; i < eh->e_shnum; i++) {
        const char *nm = shs + sh[i].sh_name;
        if (sh[i].sh_type == SHT_SYMTAB) { sym = &sh[i]; str = &sh[sh[i].sh_link]; }
        if ((sh[i].sh_flags & SHF_ALLOC) && sh[i].sh_addr && sh[i].sh_size) {
            if (g_self.nsec >= SS_MAX_SECS) {
                g_self_sec_overflow = 1;
                fprintf(stderr, "ss_convert: ERROR: binary has more than %d allocated ELF sections (dropped '%s')\n",
                        SS_MAX_SECS, nm);
                return 0;
            }
            Sec *s = &g_self.sec[g_self.nsec++];
            s->addr = sh[i].sh_addr;
            s->size = sh[i].sh_size;
            s->flags = sh[i].sh_flags;
            snprintf(s->name, sizeof s->name, "%s", nm);
        }
        if (!strcmp(nm, ".rodata")) { g_self.ro = (const uint8_t *)(uintptr_t)sh[i].sh_addr; g_self.ro_addr = sh[i].sh_addr; g_self.ro_size = sh[i].sh_size; }
    }
    if (!sym || !str) return 0;
    if (image_syms_any(&g_self, g_self_file + sym->sh_offset, sym->sh_size / sizeof(Elf32_Sym), 0,
                       (const char *)g_self_file + str->sh_offset, str->sh_size))
        return 0;
    g_self_ok = 1;
    return 1;
}

/* ------------------------------------------------------------------ state layout */
typedef struct { uint32_t version, mh_size, mh_len_off, mh_sp_off, th_size, th_len_off, th_sp_off, word; } Lay;
enum { P_SKIP, P_HEAP, P_STACK, P_RANGE };
typedef struct { size_t off, len; int pol; uint32_t addr; uint32_t tag; } Blob;
typedef struct {
    Blob b[SS_MAX_BLOBS];
    int n;
    size_t rngs_off, rngs_end;        /* the RNGS part */
    int nr;                           /* ranges in it */
    size_t body_end;                  /* where the trailer starts */
    const uint8_t *xlay, *rnga, *syms, *roda, *code;
    size_t xlay_n, rnga_n, syms_n, roda_n, code_n;
} Parse;

static uint16_t rd16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
int albw_mem_ss_region(int i, uint8_t **base, uint32_t *committed);

static int add_blob(Parse *ps, size_t off, size_t len, int pol, uint32_t addr, uint32_t tag) {
    if (ps->n >= SS_MAX_BLOBS) {
        fprintf(stderr, "ss_convert: ERROR: save-state blob table overflow (limit %d)\n", SS_MAX_BLOBS);
        return -1;
    }
    ps->b[ps->n++] = (Blob){off, len, pol, addr, tag};
    return 0;
}

/* walk a state body (see savestate.c write_body / os.c albw_os_ss_write) */
static int parse_body(const uint8_t *p, size_t n, const Lay *L, Parse *ps, char *why, size_t wl) {
    memset(ps, 0, sizeof *ps);
    size_t o = 0;
    /* o <= n holds at every NEED (each advance is checked first): n - o cannot wrap, o + k could */
#define NEED(k) do { size_t need_ = (size_t)(k); if (need_ > n - o) { snprintf(why, wl, "damaged state (at %zu)", o); return -1; } } while (0)
#define ADD_BLOB(off_, len_, pol_, addr_, tag_) \
    do { \
        if (add_blob(ps, (off_), (len_), (pol_), (addr_), (tag_)) != 0) { \
            snprintf(why, wl, "too many save-state blobs (limit %d)", SS_MAX_BLOBS); \
            return -1; \
        } \
    } while (0)
    NEED(4);
    if (rd32(p) != TAG('M', 'A', 'I', 'N')) { snprintf(why, wl, "damaged state"); return -1; }
    o = 4;
    NEED(L->mh_size);
    uint32_t mlen = rd32(p + o + L->mh_len_off), msp = rd32(p + o + L->mh_sp_off);
    ADD_BLOB(o, L->mh_size, P_STACK, 0, TAG('M', 'H', 'D', 'R'));
    o += L->mh_size;
    NEED(mlen);
    ADD_BLOB(o, mlen, P_STACK, msp, TAG('M', 'S', 'T', 'K'));
    o += mlen;
    for (;;) {
        if (o == n) break;
        NEED(4);
        uint32_t tag = rd32(p + o);
        if (tag == TAG('R', 'N', 'G', 'S')) {
            ps->rngs_off = o;
            NEED(8);
            uint32_t nr = rd32(p + o + 4);
            if (nr > SS_MAX_RANGES) {
                snprintf(why, wl, "too many save-state ranges (%u, limit %d)", nr, SS_MAX_RANGES);
                fprintf(stderr, "ss_convert: ERROR: %s\n", why);
                return -1;
            }
            ps->nr = (int)nr;
            o += 8;
            for (int i = 0; i < ps->nr; i++) {
                NEED(4);
                uint32_t len = rd32(p + o);
                o += 4;
                NEED(len);
                ADD_BLOB(o, len, P_RANGE, 0, (uint32_t)i);
                o += len;
            }
            ps->rngs_end = o;
            continue;
        }
        if (tag == TAG('O', 'S', 'T', 'H')) {
            o += 4;
            NEED(L->th_size);
            uint32_t len = rd32(p + o + L->th_len_off), sp = rd32(p + o + L->th_sp_off);
            ADD_BLOB(o, L->th_size, P_STACK, 0, tag);
            o += L->th_size;
            NEED(len);
            ADD_BLOB(o, len, P_STACK, sp, TAG('T', 'S', 'T', 'K'));
            o += len;
            continue;
        }
        NEED(8);
        uint32_t len = rd32(p + o + 4);
        size_t at = o + 8;
        o = at;
        NEED(len);
        o += len;
        const uint8_t *d = p + at;
        if (tag == TAG('X', 'L', 'A', 'Y')) { if (!ps->body_end) ps->body_end = at - 8; ps->xlay = d; ps->xlay_n = len; continue; }
        if (tag == TAG('R', 'N', 'G', 'A')) { ps->rnga = d; ps->rnga_n = len; continue; }
        if (tag == TAG('S', 'Y', 'M', 'S')) { ps->syms = d; ps->syms_n = len; continue; }
        if (tag == TAG('R', 'O', 'D', 'A')) { ps->roda = d; ps->roda_n = len; continue; }
        if (tag == TAG('C', 'O', 'D', 'E')) { ps->code = d; ps->code_n = len; continue; }
        /* VRAM holds pixels; the small structured records may hold return addresses (contexts) */
        int pol = tag == TAG('V', 'R', 'A', 'M') ? P_SKIP
                : (tag == TAG('M', 'T', 'L', 'S') || tag == TAG('O', 'S', 'K', '1')) ? P_STACK : P_HEAP;
        ADD_BLOB(at, len, pol, 0, tag);
    }
    if (!ps->body_end) ps->body_end = n;
#undef ADD_BLOB
#undef NEED
    return 0;
}

/* ------------------------------------------------------------------ save: the trailer */
static void put_sec(SsBuf *b, uint32_t tag, const void *p, size_t n) { ss_section(b, tag, p, n); }

static uint32_t self_func_of(uint32_t a, uint32_t *start) {
    int f, k = sym_at(&g_self, a, &f);
    for (int i = 0; i < k; i++) {
        const Sym *s = &g_self.sym[f + i];
        if (s->exec && a - s->addr < s->size) { *start = s->addr; return s->size; }
    }
    return 0;
}

void ss_convert_write_trailer(SsBuf *b, const SsLayout *lay, const SsRangeInfo *r, int nr) {
    if (b->err) return;
    if (nr < 0 || nr > SS_MAX_RANGES) {
        fprintf(stderr, "ss_convert: ERROR: too many save-state ranges (%d, limit %d)\n", nr, SS_MAX_RANGES);
        b->err = 1;
        return;
    }
    if (!self_image()) {
        if (g_self_sec_overflow) b->err = 1;
        return;   /* no symbols: the state loads in this build only */
    }
    Lay L = {1, lay->mh_size, lay->mh_len_off, lay->mh_sp_off, lay->th_size, lay->th_len_off, lay->th_sp_off, 4};
    /* the functions on the saved stacks (from the body written so far) */
    Parse *ps = calloc(1, sizeof *ps);
    if (!ps) { b->err = 1; return; }
    char why[160];
    uint32_t *fn = NULL;
    size_t nfn = 0, cap = 0, code_bytes = 0;
    if (parse_body(b->p, b->n, &L, ps, why, sizeof why) != 0) {
        fprintf(stderr, "ss_convert: ERROR: cannot build conversion trailer: %s\n", why);
        free(ps);
        b->err = 1;
        return;
    }
    for (int i = 0; i < ps->n; i++) {
        const Blob *bl = &ps->b[i];
        if (bl->pol != P_STACK) continue;
        size_t s0 = bl->addr ? (4 - bl->addr % 4) % 4 : 0;
        for (size_t o = s0; o + 4 <= bl->len; o += 4) {
            uint32_t v = rd32(b->p + bl->off + o), st, sz = self_func_of(v, &st);
            if (!sz || v == st) continue;
            size_t k;
            for (k = 0; k < nfn && fn[k] != st; k++) {}
            if (k < nfn) continue;
            if (nfn == cap) {
                cap = cap ? cap * 2 : 64;
                uint32_t *t = realloc(fn, cap * sizeof *fn);
                if (!t) { free(fn); free(ps); b->err = 1; return; }
                fn = t;
            }
            fn[nfn++] = st;
            if (sz > SIZE_MAX - 8 || code_bytes > SIZE_MAX - 8 - sz) {   /* the CODE section's size would wrap */
                fprintf(stderr, "ss_convert: ERROR: conversion trailer code size overflows\n");
                free(fn); free(ps); b->err = 1;
                return;
            }
            code_bytes += 8 + (size_t)sz;
        }
    }
    free(ps);
    /* every section's buffer first: a failed allocation fails the save (b->err) instead of leaving a
       trailer without some of its sections */
    const Elf32_Ehdr *eh = (const Elf32_Ehdr *)g_self_file;
    const Elf32_Shdr *sh = (const Elf32_Shdr *)(g_self_file + eh->e_shoff);
    const Elf32_Shdr *sym = NULL, *str = NULL;
    for (int i = 0; i < eh->e_shnum; i++)
        if (sh[i].sh_type == SHT_SYMTAB) { sym = &sh[i]; str = &sh[sh[i].sh_link]; }
    if (!sym || !str) { free(fn); return; }   /* no symbols: the state loads in this build only (as above) */
    size_t ra_n = (size_t)nr * 32;
    size_t sn = 4 + g_self.nsec * sizeof(Sec) + 4 + sym->sh_size + 4 + str->sh_size;
    uint8_t *ra = calloc(1, ra_n ? ra_n : 1), *sp = malloc(sn), *ro = malloc(4 + g_self.ro_size);
    uint8_t *cd = malloc(code_bytes ? code_bytes : 1);
    if (!ra || !sp || !ro || !cd) {
        fprintf(stderr, "ss_convert: ERROR: out of memory for the conversion trailer\n");
        free(ra); free(sp); free(ro); free(cd); free(fn);
        b->err = 1;
        return;
    }
    put_sec(b, TAG('X', 'L', 'A', 'Y'), &L, sizeof L);
    /* RNGA: per range u32 addr, u32 size, char name[24] */
    for (int i = 0; i < nr; i++) {
        memcpy(ra + i * 32, &r[i].addr, 4);
        memcpy(ra + i * 32 + 4, &r[i].size, 4);
        snprintf((char *)ra + i * 32 + 8, 24, "%s", r[i].name);
    }
    put_sec(b, TAG('R', 'N', 'G', 'A'), ra, ra_n);
    free(ra);
    /* SYMS: u32 nsec, Sec[nsec], u32 nsym, Elf32_Sym[nsym], u32 strn, str */
    {
        uint8_t *q = sp;
        uint32_t v = (uint32_t)g_self.nsec;
        memcpy(q, &v, 4); q += 4;
        memcpy(q, g_self.sec, g_self.nsec * sizeof(Sec)); q += g_self.nsec * sizeof(Sec);
        v = sym->sh_size / sizeof(Elf32_Sym);
        memcpy(q, &v, 4); q += 4;
        memcpy(q, g_self_file + sym->sh_offset, sym->sh_size); q += sym->sh_size;
        v = str->sh_size;
        memcpy(q, &v, 4); q += 4;
        memcpy(q, g_self_file + str->sh_offset, str->sh_size);
        put_sec(b, TAG('S', 'Y', 'M', 'S'), sp, sn);
        free(sp);
    }
    /* RODA: u32 addr, bytes */
    memcpy(ro, &g_self.ro_addr, 4);
    memcpy(ro + 4, g_self.ro, g_self.ro_size);
    put_sec(b, TAG('R', 'O', 'D', 'A'), ro, 4 + g_self.ro_size);
    free(ro);
    /* CODE: per function u32 addr, u32 size, bytes */
    uint8_t *q = cd;
    for (size_t k = 0; k < nfn; k++) {
        uint32_t st, sz = self_func_of(fn[k], &st);
        memcpy(q, &st, 4); memcpy(q + 4, &sz, 4);
        memcpy(q + 8, (const void *)(uintptr_t)st, sz);
        q += 8 + (size_t)sz;
    }
    put_sec(b, TAG('C', 'O', 'D', 'E'), cd, (size_t)(q - cd));
    free(cd);
    free(fn);
}

/* ------------------------------------------------------------------ load: conversion */
typedef struct {
    Image old;
    Image *cur;
    uint32_t old_lo, old_hi;
    long mapped, strings, code, unmapped;
    char why[200];
    int err;
    const uint8_t *rnga;  /* the state's ranges (u32 addr, u32 size, char name[24]) */
    int nrng;
    SsSpan romfs[SS_ROMFS_NTABLES];   /* the game's cached RomFS tables (never pointers) */
    int nromfs;
    FILE *log;            /* ALBW_SS_CONVERT_LOG=<file>: every rewritten word */
    uint32_t log_tag;
    const uint8_t *log_base;
    uint32_t log_addr;
} Conv;

static void logw(Conv *c, const uint8_t *at, uint32_t v, uint32_t w, const char *kind, const char *name, uint32_t off) {
    if (!c->log) return;
    char t[5] = {0};
    memcpy(t, &c->log_tag, 4);
    for (int i = 0; i < 4; i++) if (t[i] < 0x20 || t[i] > 0x7E) t[i] = '.';
    fprintf(c->log, "%s +%06lx addr %08x %08x -> %08x %s %s+%#x\n", t, (long)(at - c->log_base),
            c->log_addr ? c->log_addr + (uint32_t)(at - c->log_base) : 0u, v, w, kind, name ? name : "?", off);
}

static const uint8_t *old_code(const Conv *c, uint32_t start, uint32_t *size) {
    const uint8_t *p = c->old.code;
    if (!p) return NULL;   /* no CODE section: checked before p + n (NULL + 0 is undefined) */
    const uint8_t *e = p + c->old.code_n;
    while ((size_t)(e - p) >= 8) {   /* sizes against what is left: no pointer past the section */
        uint32_t a = rd32(p), n = rd32(p + 4);
        if ((size_t)n > (size_t)(e - p) - 8) return NULL;
        if (a == start) { *size = n; return p + 8; }
        p += 8 + (size_t)n;
    }
    return NULL;
}

/* same code except relocated operands: every differing byte lies in a 4-byte operand whose value
 * moved by an address-sized amount (call / jump targets, absolute addresses, the GOT base offset
 * `add $imm, %ebx` and GOT-relative data offsets: they all shift with the layout). A same-size
 * change of an instruction or a small constant can pass; it keeps the frame layout, which is
 * what resuming needs. The size of the stack frame and the places in it are no addresses: a
 * difference there is never explained away (frame_operand). */
static uint32_t g_same_code_fail;   /* ALBW_SS_CONVERT_LOG: where the last failed same_code stopped */
/* does byte i lie in the immediate of `sub / add $imm32, %esp` (81 EC / 81 C4), or in a disp32(%esp)
 * (modrm mod 2 rm 4, SIB 24)? plat_end_frame's `sub $0x82c, %esp` became $0x83c in a build where its
 * size had not changed: the state was resumed in the wrong frame (stack smashing detected) */
static int frame_operand(const uint8_t *o, uint32_t i) {
    for (uint32_t j = i >= 3 ? i - 3 : 0; j <= i; j++) {
        if (j < 2) continue;
        if (o[j - 2] == 0x81 && (o[j - 1] == 0xEC || o[j - 1] == 0xC4)) return 1;
        if (o[j - 1] == 0x24 && (o[j - 2] & 0xC7) == 0x84) return 1;
    }
    return 0;
}

static int same_code(const Conv *c, const uint8_t *o, const uint8_t *n, uint32_t len) {
    (void)c;
    for (uint32_t i = 0; i < len; i++) {
        if (o[i] == n[i]) continue;
        if (frame_operand(o, i)) { g_same_code_fail = i; return 0; }
        /* a 32-bit field (call rel32, a GOT offset, an address) that moved: of the 4-byte windows
         * holding byte i, take the one with the smallest difference - the window on the field itself.
         * The first plausible window could start a byte or two early (a shifted delta can look small
         * too) and leave the field's top byte unexplained: user slot 10 was refused for a
         * `call rel32` at the very end of albw_os_ss_park_all after an unrelated rebuild */
        uint32_t best_j = 0, best_d = 0;
        int ok = 0;
        for (uint32_t j = i >= 3 ? i - 3 : 0; j <= i && j + 4 <= len; j++) {
            int32_t d = (int32_t)(rd32(n + j) - rd32(o + j));
            if (d != 0 && d > -0x1000000 && d < 0x1000000) {
                int clean = 1;   /* the bytes before j in this window's reach are equal */
                for (uint32_t k = j; k < i; k++) if (o[k] != n[k]) { clean = 0; break; }
                uint32_t ad = d < 0 ? (uint32_t)-d : (uint32_t)d;
                if (clean && (!ok || ad < best_d)) { ok = 1; best_j = j; best_d = ad; }
            }
        }
        if (!ok) { g_same_code_fail = i; return 0; }
        i = best_j + 3;
    }
    return 1;
}

/* does the old code have a call instruction ending right before a? */
static int after_call(const uint8_t *code, uint32_t start, uint32_t size, uint32_t a) {
    uint32_t off = a - start;
    if (off > size) return 0;   /* past the recorded bytes (a short CODE record): nothing to read */
    if (off >= 5 && code[off - 5] == 0xE8) return 1;
    for (int k = 2; k <= 7; k++)   /* ff /2 with modrm / sib / disp */
        if (off >= (uint32_t)k && code[off - k] == 0xFF && ((code[off - k + 1] >> 3) & 7) == 2) return 1;
    return 0;
}

/* the prologues of an old and a new function the same, but for the immediate of `add $imm32, %reg`
 * (81 C0+r id, r != esp): the -fPIC GOT offset after `call 0; pop %ebx`, which changes whenever code
 * placed after the function grows (a later compilefix) without the frame changing. Everything that
 * shapes the frame (pushes, `sub $n, %esp`) must still match byte for byte. */
static int same_prologue(const uint8_t *o, const uint8_t *n, uint32_t len) {
    for (uint32_t i = 0; i < len; i++) {
        if (i + 6 <= len && o[i] == 0x81 && n[i] == 0x81 && o[i + 1] == n[i + 1] &&
            (o[i + 1] & 0xF8) == 0xC0 && (o[i + 1] & 7) != 4) { i += 5; continue; }
        if (o[i] != n[i]) return 0;
    }
    return 1;
}

/* A return address into a function that changed: if it follows a direct call (E8 rel32), return
 * after the same call in the new code - the k-th call to the same callee (by symbol), k counted
 * from the start of the function in both versions - provided the prologue (pushes + stack frame
 * size, the bytes up to and including the first `sub $imm, %esp`) is byte-identical, so the saved
 * frame still fits. 0 = no safe mapping. (Edits elsewhere in a function that is on a saved stack,
 * e.g. plat_end_frame where states are taken, no longer refuse every older state.) */
static uint32_t callsite_map(Conv *c, const Sym *s, const Sym *n, const uint8_t *oc, uint32_t osz, uint32_t v) {
    uint32_t off = v - s->addr;
    if (off < 5 || off > osz || oc[off - 5] != 0xE8) return 0;
    const uint8_t *nc = (const uint8_t *)(uintptr_t)n->addr;
    /* prologue: up to the first sub $imm8/$imm32, %esp (83 EC ib / 81 EC id) within 32 bytes */
    uint32_t pl = 0;
    for (uint32_t i = 0; i + 2 < 32 && i + 2 < osz; i++) {
        if (oc[i] == 0x83 && oc[i + 1] == 0xEC) { pl = i + 3; break; }
        if (oc[i] == 0x81 && oc[i + 1] == 0xEC) { pl = i + 6; break; }
    }
    if (!pl || pl > n->size || !same_prologue(oc, nc, pl)) return 0;
    uint32_t otgt = v + (uint32_t)rd32(oc + off - 4);
    int f, k = sym_at(&c->old, otgt, &f);
    const Sym *ot = NULL;
    for (int i = 0; i < k; i++) if (c->old.sym[f + i].addr == otgt) { ot = &c->old.sym[f + i]; break; }
    if (!ot) return 0;
    const Sym *nt = find_key(c->cur, ot);
    if (!nt) return 0;
    int ord = 0;   /* which call to that callee, counted in the old code */
    for (uint32_t i = 0; i + 5 <= off - 5; i++)
        if (oc[i] == 0xE8 && s->addr + i + 5 + rd32(oc + i + 1) == otgt) ord++;
    for (uint32_t i = 0, seen = 0; i + 5 <= n->size; i++)
        if (nc[i] == 0xE8 && n->addr + i + 5 + rd32(nc + i + 1) == nt->addr) {
            if ((int)seen++ == ord) return n->addr + i + 5;
        }
    return 0;
}

/* The save-state entry albw_ss_frame_point itself changed (its frame size too, so callsite_map
 * cannot reuse the frame): a return address right after its call to do_save / do_load goes to
 * albw_ss_fp_tail (savestate.c), which finishes the old call's work and unwinds the old frame.
 * Only for the prologue `push ebp; push ebx; push edi; push esi; sub $F, %esp`. 0 = no mapping. */
extern uint32_t g_ss_fp_tail_frame;
extern char albw_ss_fp_tail[];
static uint32_t frame_point_tail(Conv *c, const Sym *s, const uint8_t *oc, uint32_t osz, uint32_t v) {
#if !defined(__i386__)
    (void)c, (void)s, (void)oc, (void)osz, (void)v;
    return 0;
#else
    uint32_t off = v - s->addr, frame;
    if (strcmp(s->name, "albw_ss_frame_point") || osz < 10 || off < 5 || off > osz || oc[off - 5] != 0xE8) return 0;
    if (memcmp(oc, "\x55\x53\x57\x56", 4)) return 0;
    if (oc[4] == 0x81 && oc[5] == 0xEC) frame = rd32(oc + 6);
    else if (oc[4] == 0x83 && oc[5] == 0xEC) frame = oc[6];
    else return 0;
    uint32_t otgt = v + (uint32_t)rd32(oc + off - 4);
    int f, k = sym_at(&c->old, otgt, &f);
    for (int i = 0; i < k; i++) {
        const Sym *t = &c->old.sym[f + i];
        if (t->addr == otgt && (!strcmp(t->name, "do_save") || !strcmp(t->name, "do_load"))) {
            g_ss_fp_tail_frame = frame;
            return (uint32_t)(uintptr_t)albw_ss_fp_tail;
        }
    }
    return 0;
#endif
}

/* Heap-like memory (game heap, arena, renderer pools, static data) also holds asset bytes, floats
 * and indices that fall into the binary's range by chance. Game state points into the binary's
 * data only at saved statics (the ranges: decompiled objects' data, sdk modules) and at constants
 * in .rodata (string literals, s_* strings, tables) - not into host modules (window, renderer,
 * audio, input), .eh_frame, the dynamic symbol tables. In .rodata the target must be an object or
 * a string start. Measured on a title -> vane state: the loose rule rewrote ~1,500 random heap
 * words into host statics (menu_vtx, draw.before, the audio ring ...); this one rewrites none. */
static int heap_target_ok(const Conv *c, const Sec *os, uint32_t v, uint32_t off, int statics) {
    for (int r = 0; r < c->nrng; r++) {
        uint32_t a = rd32(c->rnga + r * 32), n = rd32(c->rnga + r * 32 + 4);
        if (v >= a && v - a < n) return 1;
    }
    if (strcmp(os->name, ".rodata")) return 0;
    if (off == 0) return 1;
    if (!c->old.ro || v < c->old.ro_addr || v - c->old.ro_addr >= c->old.ro_size) return 0;
    const uint8_t *q = c->old.ro + (v - c->old.ro_addr);
    if (statics) return q[0] >= 0x20 && q[0] < 0x7F;   /* static data may point at a merged string tail */
    return v > c->old.ro_addr && q[-1] == 0 && q[0] >= 0x20 && q[0] < 0x7F;
}

/* debug: ALBW_SS_CONVERT_OFF=kind[:heap|:range|:stack],... leaves those rewrites out (kinds: func, ret,
 * data, str) - for bisecting a bad conversion */
static int conv_off(const char *kind, int pol) {
    static const char *e;
    static int init;
    if (!init) { init = 1; e = getenv("ALBW_SS_CONVERT_OFF"); }
    if (!e) return 0;
    const char *pn = pol == P_HEAP ? "heap" : pol == P_RANGE ? "range" : "stack";
    char want1[32], want2[32];
    snprintf(want1, sizeof want1, "%s:%s", kind, pn);
    snprintf(want2, sizeof want2, "%s", kind);
    for (const char *q = e; *q;) {
        size_t n = strcspn(q, ",");
        if ((strlen(want1) == n && !strncmp(q, want1, n)) || (strlen(want2) == n && !strncmp(q, want2, n))) return 1;
        q += n + (q[n] == ',');
    }
    return 0;
}

static uint32_t map_word(Conv *c, const uint8_t *at, uint32_t v, int pol) {
    if (v < c->old_lo || v >= c->old_hi) return v;
    const Sec *os = sec_of(&c->old, v);
    if (!os) return v;
    const Sec *ns = NULL;   /* a fixed section (game data) at the same address: unchanged */
    for (int i = 0; i < c->cur->nsec; i++)
        if (!strcmp(c->cur->sec[i].name, os->name)) { ns = &c->cur->sec[i]; break; }
    if (ns && ns->addr == os->addr && !strncmp(os->name, ".albw_", 6)) return v;
    int f, k = sym_at(&c->old, v, &f);
    const Sym *s = NULL, *n = NULL;
    for (int i = 0; i < k; i++) {
        const Sym *x = &c->old.sym[f + i];
        if (v - x->addr >= x->size) continue;
        const Sym *y = find_key(c->cur, x);
        if (!s) s = x;
        if (y) { s = x; n = y; break; }
    }
    uint32_t off = s ? v - s->addr : 0;
    if (os->flags & SHF_EXECINSTR) {
        if (!s) return v;
        if (off == 0) {
            if (n && !conv_off("func", pol)) { c->mapped++; logw(c, at, v, n->addr, "func", s->name, 0); return n->addr; }
            return v;
        }
        if (pol != P_STACK) return v;
        uint32_t osz;
        const uint8_t *oc = old_code(c, s->addr, &osz);
        /* a state saved before the alias fix (GitHub #79) recorded an alias's span: the function
         * plus the padding up to the next symbol. Only s->size bytes (its own size now) are the
         * function. A record longer than s->size by anything else is not this function's code:
         * refused below when the word is a live return address */
        int bad_rec = 0;
        if (oc && osz > s->size) {
            if (osz == sym_span(&c->old, (int)(s - c->old.sym))) osz = s->size;
            else bad_rec = 1;
        }
        int is_ret = oc && after_call(oc, s->addr, bad_rec ? s->size : osz, v);
        if (!is_ret) return v;
        /* functions that never block: a save is taken while every game thread waits in the kernel,
         * so a return address into one of these is a stale word left in a reused stack slot (the
         * thread trampoline calls 00106314 before the thread body), not a live frame: keep it */
        /* (also the wall walker's geometry queries - pure maths, no locks or waits: user slot 1 was
         * refused for func_00650A24 after the on-edge fix, 160bi; render_scanout, render_frame_end,
         * render_ready and shader build / prewarm / binary-cache helpers never block or park a game
         * thread either and can appear only as stale stack return words (so do the model element draw
         * 001708A0, a native wrapper since BOOT_LOG 225, and 00518694); check before !n so
         * renamed/removed non-blocking helpers are preserved. Names checked collision-free across native/.) */
        static const char *const never_blocks[] = { "func_00106314", "albw_fp_set_3ds_mode", "func_003CC230",
                                                    "func_00650A24", "func_0064CB28", "func_0064E9F4",
                                                    "func_001EA738", "func_00649E18", "func_0064B4A0",
                                                    "render_scanout", "render_frame_end", "render_ready",
                                                    "h3d_translate_live", "dec_finish",
                                                    "func_001708A0", "func_00518694", "h3d_translate_fog",
                                                    "fraglight_upload", "ext_op",
                                                    "gl_program", "shader", "fs_source", "spec_cache_open",
                                                    "spec_get", "spec_program", "spec_prewarm", "spec_record",
                                                    "spec_state", "program_init", "program_build", "base_vs",
                                                    "build_variant", "tex_prewarm", "spec_poll_pending",
                                                    "variant_prewarm_step",
                                                    "startup_prewarm", "spec_finalize_pending",
                                                    "variant_finalize_pending", "program_init_locs",
                                                    "prog_cache_try_load", "prog_cache_save_program",
                                                    "prog_cache_maybe_reset", "base_vs_obj",
                                                    "spec_record_key", "compute_prog_env_hash",
                                                    "spec_fs_defines", "variant_vs_src", "base_vs_by_id",
                                                    "gl_ext_init", "gl_shader_start", "gl_shader_finish",
                                                    "gl_program_start", "gl_program_finish",
                                                    "gl_delete_program", "gl_has_parallel_compile",
                                                    "gl_program_poll_ready", "gl_program_binary_supported",
                                                    "gl_get_program_binary", "gl_load_program_binary",
                                                    "plat_prewarm_progress",
                                                    "prog_cache_open", "prog_cache_find", "prog_cache_add",
                                                    "prog_cache_invalidate", "prog_cache_free_blobs",
                                                    "prog_cache_close",
                                                    "spec_key_canonicalize", "spec_cache_load",
                                                    "spec_cache_compact",
                                                    "plat_composite_to", "items_composite", "skip_composite",
                                                    "plat_apply_vsync", "plat_check_display_vsync",
                                                    "menu_run", "ne_run",
                                                    "frame_pace", "pace_to", "pace_restart",
                                                    "target_filter", "pic_uniform", "icon_disc",
                                                    "sampler_params", "apply_frag", "apply_frag_ex",
                                                    "upload_uniforms", "bind_unit", "draw_setup",
                                                    "render_draw", "render_draw_indexed",
                                                    "render_draw_bind", "render_draw_done",
                                                    "render_exec_op", "render_exec_cmds",
                                                    "render_draw_behind",
                                                    "surface_alloc", "surface_free", "surface_rescale",
                                                    "fbo_forget", "fbo_for", "fill_color", "clear_surface",
                                                    "render_fill", "render_transfer", "render_block_copy",
                                                    "render_read_surface", "tex_upload", "reset_state",
                                                    "render_set_scale", "render_set_widescreen",
                                                    "render_set_target", "render_set_scissor",
                                                    "render_set_tev", "render_set_tev_stages",
                                                    "render_set_texconfig", "fog_bind",
                                                    "dump_read", "dump_draw_after", "render_ss_loaded",
                                                    "layout_defaults", "layout_load", "layout_save",
                                                    "menu_label", "menu_activate", "menu_event", "ne_event",
                                                    "target_init", "plat_place_bottom", "title_composite",
                                                    "plat_layout_event", "plat_composite", "plat_window_layout",
                                                    /* Wave 2 non-blocking helpers (all verified count==1 in build/albw) */
                                                    "plat_rumble_frame", "plat_rumble_pause_set", "plat_rumble_focus_sync",
                                                    "plat_ss_loaded", "plat_poll", "prof_init", "prof_frame",
                                                    "menu_gl_init", "plat_init", "update_ui_last_error",
                                                    "tex_bytes_hash", "tex_aux", "texhash_backoff_unchanged",
                                                    "rng_add_span", "tex_write_overlaps", "tex_put_replacement", "tp_drain",
                                                    "render_debug_tex_count", "render_debug_tex_info",
                                                    "render_debug_tex_set_dirty", "render_mem_written", "texpack_active",
                                                    "texpack_load", "lookup_hashed", "texpack_async_enabled",
                                                    "texpack_request", "texpack_poll", "texpack_pending",
                                                    "texpack_async_pause", "rb_mode_init", "rb_drop", "rb_free_gl",
                                                    "rb_cpu_reserve", "rb_fail_async", "rb_retire", "rb_invalidate_all",
                                                    "rb_begin", "rb_px", "rb_end",
                                                    "rb_poll", "rb_cancel", "rb_shutdown_all", "skip_px", "sel_composite",
                                                    "plat_shutdown", "update_ui_init", "update_ui_set_enabled",
                                                    "update_ui_enabled", "update_ui_poll", "update_ui_available",
                                                    "update_ui_status_text", "update_ui_banner_text",
                                                    "update_ui_open_releases", "update_ui_set_url_opener",
                                                    "update_ui_sdl_open", "menu_update_sync", "menu_update_banner",
                                                    "rumble_preset", "rmb_motor", "rumble_motor_curve", "rumble_level_gain",
                                                    "rumble_parse_level", "rumble_set_level", "rumble_set_master",
                                                    "rumble_get_master", "rumble_master_locked", "rumble_set_sustain",
                                                    "rumble_get_sustain", "rumble_set_floors", "rmb_atexit", "rumble_init",
                                                    "rumble_hard_stop", "rumble_set_gamepad", "rumble_set_paused",
                                                    "rumble_is_active_target",
                                                    "rumble_play", "rumble_play_cue", "rumble_stop", "rumble_is_playing",
                                                    "rumble_tick", "rumble_debug", "rumble_hooks_action_hit_kind",
                                                    "rumble_hooks_action_is_death", "rumble_hooks_reset",
                                                    "rumble_hooks_set_quake_probe", "rumble_hooks_stats",
                                                    "rumble_hooks_camera_quake", "rumble_hooks_observe",
                                                    "rumble_hooks_read_game", "rumble_hooks_tick", "in_rumble_follow",
                                                    "rumble_hooks_damage_gain", "rumble_hooks_action_event_cue",
                                                    "rumble_hooks_sfx_match", "rumble_hooks_sfx_name", "rmh_drain_sfx",
                                                    "rmh_guest_ptr", "rmh_starts_with",
                                                    "plat_single_screen_flip", "plat_single_screen_set",
                                                    "in_pad_open", "in_pad_close", "input_handle_event",
                                                    "albw_rumble_player_hp", "albw_camera_quake_level",
                                                    "func_0040A7EC", "func_0040A7EC__decomp",
                                                    "layout_window_geom_tracked",
                                                    "plat_window_geom_event", "plat_fullscreen_set",
                                                    "func_003308E0", "func_00330B40",
                                                    "gr_rec_depth", "gr_rec_alphatest", "gr_rec_blend_fade",
                                                    "plat_shader_startup", "menu_shader_loading_toggle",
                                                    "menu_draw_scrollbar", "menu_scroll_point",
                                                    "menu_wheel_scroll", "menu_draw_tip",
                                                    "func_00220C70", "func_002F61E4",
                                                    "clk_read", "clk_write_begin", "clk_write_end",
                                                    "pace_cfg_load", "pace_clock_snap", "pace_frame_after",
                                                    "pace_legacy_grid", "pace_lock_commit", "pace_mark_work_end",
                                                    "pace_sleep_until", "pace_soft", "pace_trace",
                                                    "plat_vblank_count", "plat_vblank_until",
                                                    "vbl_count", "vbl_until",
                                                    "menu_about_sync", "menu_upd_install_armed",
                                                    "menu_upd_install_label", "menu_upd_install_exit",
                                                    "menu_upd_install_press", "update_ui_can_install",
                                                    "update_ui_confirm_boot", "update_ui_write_install_request",
                                                    "update_ui_startup_status", "update_ui_write_token_file",
                                                    "albw_upd_sha256_ok", "set_load_backup",
                                                    "log_copy", "write_main_tls",
                                                    "menu_rumble_sustain_step", "menu_rumble_low_hp_toggle",
                                                    "albw_rumble_player_max_hp", "rumble_hooks_is_low_hp",
                                                    "rumble_hooks_set_low_hp", "rumble_hooks_get_low_hp",
                                                    "bind_set", "log_enable", "log_folder", "menu_adjust",
                                                    "menu_bind_conflict", "menu_collect_items", "menu_describe_row",
                                                    "menu_draw", "menu_enter_zoom_preview", "menu_exec_confirm",
                                                    "menu_help", "menu_item_modified", "menu_move",
                                                    "menu_reset_item", "menu_set_note", "menu_slider_set",
                                                    "menu_switch", "menu_sync_scroll", "ne_cycle", "ne_draw",
                                                    "plat_fullscreen_toggle", "set_cmp", "set_dirs",
                                                    "set_load", "set_scan", "slider_ptr", "spawn_choice",
                                                    "ui_apply_top_scissor", "ui_begin", "ui_blit_preview_target",
                                                    "ui_compute_metrics", "ui_draw_live_preview",
                                                    "ui_draw_prewarm_card", "ui_draw_wrapped_text", "ui_end",
                                                    "ui_flush", "ui_font_cap_height_em",
                                                    "ui_font_decompress_rgba", "ui_font_glyph", "ui_font_kern",
                                                    "ui_font_line_height_em", "ui_font_tab_adv_em",
                                                    "ui_get_window_metrics", "ui_gl_init", "ui_gl_reset",
                                                    "ui_osd_draw", "ui_osd_toast", "ui_pop_scissor",
                                                    "ui_push_quad", "ui_push_scissor", "ui_round_rect",
                                                    "ui_round_rect_outline", "ui_text_centered_y",
                                                    "ui_text_clipped_left", "ui_text_mode_n", "ui_text_width",
                                                    "ui_text_width_n", "ui_text_wrap", "ui_utf8_next",
                                                    "ui_workspace_compute", "ui_workspace_ensure_visible",
                                                    "ui_workspace_hit", "warp_init",
                                                    "input_suppress_scancode_until_release",
                                                    "input_suppress_pad_button_until_release",
                                                    "input_key_is_bound",
                                                    "input_update", "plat_zoom_key", "plat_screenshot_now",
                                                    "albw_ss_note_seq", "menu_disarm_confirm",
                                                    "ui_lz4_decode_block", "ui_utf8_next_n",
                                                    "ui_ne_layout_compute", "ne_hit_tap",
                                                    "bind_parse_alts", "ui_strcasestr",
                                                    "set_armed", "menu_touch_click_norm",
                                                    "menu_touch_hit_norm", "menu_touch_scroll_px",
                                                    "menu_touch_slider_norm", "vpad_menu_reset",
                                                    /* Legacy v0.3.0 / fca88606 non-blocking helpers removed in PR #71 */
                                                    "menu_do", "menu_flush", "menu_geom", "menu_hit",
                                                    "menu_quad", "menu_size", "menu_zoom_point",
                                                    "menu_zoom_set", "slider_set",
                                                    /* quality-of-life pack (qol.c, qol_plat.c, menu / input /
                                                     * layout / audio / save-state additions); only the ones
                                                     * defined (nm count 1) in build/albw and build/win/albw:
                                                     * the static helpers clang inlines are not listed */
                                                    "plat_qol_init", "plat_qol_event", "plat_qol_replaying",
                                                    "plat_qol_input",
                                                    "plat_qol_menu_opened", "plat_qol_frame", "plat_qol_shutdown",
                                                    "plat_qol_bg_sync", "plat_qol_report", "plat_qol_prewarm_done",
                                                    "plat_qol_ss_loaded",
                                                    "plat_startup_mark_rom", "qol_app_focused", "qol_led_to_rest",
                                                    "qol_led_frame", "qol_bg_pause_wait",
                                                    "qol_rec_write", "qol_replay_stop", "qol_record_replay_init",
                                                    "qol_png_crc", "qol_png_chunk", "qol_write_png",
                                                    "qol_redact_set", "qol_write_redacted", "qol_copy_log",
                                                    "qol_report_shots", "qol_report_text", "qol_clean_tmp",
                                                    "qol_win_tmp_cb", "qol_tmp_is_aged",
                                                    "qol_startup_frame",
                                                    "qol_cvd_apply", "qol_cvd_name", "qol_cvd_simulate",
                                                    "qol_format_buttons", "qol_format_mark", "qol_format_startup",
                                                    "qol_fsync_file", "qol_led_reset",
                                                    "qol_led_step", "qol_mark_diverged",
                                                    "qol_opt_count", "qol_parse_buttons",
                                                    "qol_parse_float", "qol_parse_long", "qol_parse_word",
                                                    "qol_rec_flush",
                                                    "qol_rec_init", "qol_rec_line", "qol_rec_push", "qol_redact",
                                                    "qol_remove_stale_tmp", "qol_replay_init", "qol_replay_next",
                                                    "qol_report_name", "qol_rotate_log", "qol_search_match",
                                                    "qol_toggle_apply", "qol_toggle_reset",
                                                    "qol_volume_gain", "qol_walk_scale",
                                                    /* cursor auto-hide (qol.c, qol_plat.c; GitHub #84) */
                                                    "qol_cursor_init", "qol_cursor_force_show",
                                                    "qol_cursor_on_pad_button", "qol_cursor_on_pad_axis",
                                                    "qol_cursor_on_mouse_motion", "qol_cursor_on_mouse_button",
                                                    "qol_cursor_apply", "plat_qol_cursor_show",
                                                    "qol_cursor_event",
                                                    /* L3 pause menu: input.cfg MENU migration, modal re-arm (input.c, menu.c) */
                                                    "in_migrate_pad_menu", "in_profile_uses_l3",
                                                    "input_require_fresh_press", "menu_run_begin", "menu_run_end",
                                                    /* save-state pictures (qol.c, qol_plat.c, savestate.c) */
                                                    "plat_qol_gl_reset", "plat_qol_slot_preview",
                                                    "plat_qol_script", "plat_qol_menu_drawn", "albw_ss_committed",
                                                    "albw_ss_slot_path", "qol_ss_paths", "qol_file_id",
                                                    "qol_ssp_textures_free", "qol_ssp_invalidate", "qol_ss_read_screen",
                                                    "qol_ss_picture", "qol_write_durable", "qol_ssp_load_picture",
                                                    "qol_ssp_finish", "qol_ssp_refresh", "qol_ssp_blit",
                                                    "qol_script_shot", "qol_script_row", "qol_zdeflate", "qol_zinflate",
                                                    "qol_fnv1a64", "qol_thumb_width", "qol_downscale_rgba",
                                                    "qol_thumb_meta_format", "qol_thumb_meta_parse", "qol_png_encode",
                                                    "qol_png_decode", "qol_inflate_stored", "qol_file_id_eq",
                                                    "albw_gfx_screens_shown", "render_display_shown",
                                                    "menu_search_items", "menu_collect_section",
                                                    "menu_search_open", "menu_search_jump", "menu_search_pad",
                                                    "menu_toggle_hold", "menu_search_event",
                                                    "input_toggle_reset", "input_walk_speed",
                                                    "input_set_walk_speed", "input_toggle_actions",
                                                    "input_set_toggle_actions", "input_set_led",
                                                    "input_set_led_checked", "input_set_bg_blocked",
                                                    "input_set_key_source",
                                                    "layout_onoff", "layout_cvd_key",
                                                    "out_format_device_key", "out_find_device",
                                                    "aud_out_set_volume", "aud_out_set_mute",
                                                    "aud_out_list_devices", "aud_out_set_device",
                                                    "ss_file_sync", "ss_open_tmp", "ss_commit_tmp",
                                                    /* frame interpolation capture / replay (render/interp.c,
                                                       render.c rrp_* / render_replay_*): lock-free generation
                                                       bumps and GL-thread bookkeeping, no waits. Every name is
                                                       __attribute__((noinline)) (always emitted, one definition) */
                                                    "interp_capturing", "interp_cap_fail", "interp_cap_chunk",
                                                    "interp_cap_op", "interp_cap_entry", "interp_cap_block",
                                                    "interp_cap_keyed",
                                                    "interp_cap_surface", "interp_cap_first_touch",
                                                    "interp_cap_seed", "interp_cap_vtx", "interp_cap_idx",
                                                    "interp_cap_fill", "interp_cap_blit", "interp_cap_draw",
                                                    "interp_submission_begin", "interp_submission_seal",
                                                    "interp_submission_abort", "interp_replay_frame",
                                                    "interp_frame_maintenance", "interp_notify_inval",
                                                    "interp_notify_cfg_change", "interp_active_texture_referenced",
                                                    "interp_retire_texture", "interp_retire_fbo",
                                                    "ip_arena_put", "ip_stage_put", "ip_closure",
                                                    "ip_retire", "ip_retire_process", "ip_fence_mark", "ip_fence_poll",
                                                    "ip_gpu_timer_poll",
                                                    "rrp_surface_new", "rrp_surface_free", "rrp_blit_whole",
                                                    "rrp_fbo_for", "rrp_bind_unit",
                                                    "render_cap_entry", "render_cap_ext_draw",
                                                    "render_replay_begin", "render_replay_end", "render_replay_twin",
                                                    "render_replay_fill", "render_replay_blit", "render_replay_clear",
                                                    "render_replay_draw", "render_replay_scanout", "render_replay_upload",
                                                    "render_replay_seed_free",
                                                    "fraglight_snapshot", "fraglight_replay_begin",
                                                    "fraglight_replay_apply", "fraglight_replay_end", "fl_state_set",
                                                    "h3d_interp_capture",
                                                    /* review fixes: GL error checks of replay / seed copies /
                                                       texture-pack uploads, explicit cube pairing, H3D forget
                                                       overlap, LUT generation hint (noinline, one definition) */
                                                    "rcap_cube_pair",
                                                    "h3d_span_hits", "h3d_vtx_hits", "fl_lut_gen_hint",
                                                    /* review fixes (2): GL errors of captured canonical commands,
                                                       failure-safe retained-texture forks, physical GL state
                                                       save / restore around seeds and replays (noinline) */
                                                    "render_cap_end", "rgl_phys_save", "rgl_phys_restore",
                                                    /* review fixes (4): in-place canonical textures (frames naming a
                                                       mutated one become ineligible), replay sampler objects. None of
                                                       these waits on the render lock: the render.c entry points only
                                                       TRY it (lock_try) and fall back */
                                                    "interp_texture_mutated", "rrp_samp",
                                                    NULL };
        for (int i = 0; never_blocks[i]; i++)
            if (!strcmp(s->name, never_blocks[i])) return v;
        /* right after `call <next instruction>` (E8 00 00 00 00, the PIC "get my address" trick at the
         * start of a function: the callee is the next line, it returns at once): never a live frame,
         * a leftover word in a reused stack slot - keep it (user slot 4 was refused for
         * func_0064E9F4+0xF after a rebuild changed that function). Before the record's size is
         * judged: a stale word is never refused */
        if (off >= 5 && off <= osz && oc[off - 5] == 0xE8 && rd32(oc + off - 4) == 0) return v;
        if (bad_rec) {
            if (!c->err)
                snprintf(c->why, sizeof c->why, "%s was running and the state's code record of it is %#x bytes, "
                         "the function %#x", s->name, osz, s->size);
            logw(c, at, v, v, "REFUSED", s->name, off);
            c->err = 1;
            return v;
        }
        if (!n) {
            if (!c->err) snprintf(c->why, sizeof c->why, "%s was running and is gone in this build", s->name);
            c->err = 1;
            return v;
        }
        /* Returning from do_save / do_load into albw_ss_frame_point across builds: always route
         * through albw_ss_fp_tail rather than callsite_map / same_code. Even with an identical
         * prologue and frame size (e.g. v0.2.28 -> later builds, both 0x221c), the compiler can
         * swap callee-saved registers (%ebp vs %edi for g_host_m vs g_host_cv) across do_save,
         * passing &g_host_cv to pthread_mutex_lock() on resume. */
        {
            uint32_t na = frame_point_tail(c, s, oc, osz, v);
            if (na) {
                c->code++;
                logw(c, at, v, na, "ret-fp-tail", s->name, off);
                return na;
            }
        }
        if (n->size != osz || !same_code(c, oc, (const uint8_t *)(uintptr_t)n->addr, osz)) {
            uint32_t na = callsite_map(c, s, n, oc, osz, v);
            if (na) {
                c->code++;
                logw(c, at, v, na, "ret-callsite", s->name, off);
                return na;
            }
            if (!c->err) snprintf(c->why, sizeof c->why, "%s was running and changed in this build", s->name);
            logw(c, at, v, v, "REFUSED", s->name, off);   /* which stack word stopped the load */
            if (c->log && n->size == osz) {                 /* and the first byte same_code could not explain */
                uint32_t f = g_same_code_fail, b = f >= 8 ? f - 8 : 0;
                fprintf(c->log, "  same_code stops at +%#x; old", f);
                for (uint32_t k = b; k < f + 8 && k < osz; k++) fprintf(c->log, " %02x", oc[k]);
                fprintf(c->log, "; new");
                for (uint32_t k = b; k < f + 8 && k < osz; k++) fprintf(c->log, " %02x", ((const uint8_t *)(uintptr_t)n->addr)[k]);
                fprintf(c->log, "\n");
            } else if (c->log) fprintf(c->log, "  size old %#x new %#x\n", osz, n->size);
            c->err = 1;
            return v;
        }
        c->code++;
        logw(c, at, v, n->addr + off, "ret", s->name, off);
        return n->addr + off;
    }
    static int loose = -1;
    if (loose < 0) loose = getenv("ALBW_SS_CONVERT_LOOSE") != NULL;   /* debug: no heap target rules */
    if (!loose && (pol == P_HEAP || pol == P_RANGE) && !heap_target_ok(c, os, v, off, pol == P_RANGE)) {
        c->unmapped++;
        logw(c, at, v, v, "skip", s ? s->name : os->name, off);
        return v;
    }
    /* a string literal has no symbol; an unsized label before it (asm / pool label, size taken up to
     * the next symbol) would map it by offset into whatever follows that label in this build: string
     * starts in .rodata that are not inside a sized object are matched by their bytes below */
    /* (a pointer to a label's own start - a literal-pool word DAT_*, PTR_* - maps by the label) */
    int lit = !strcmp(os->name, ".rodata") && (!s || (!s->sized && off != 0)) && v > c->old.ro_addr && c->old.ro &&
              v - c->old.ro_addr < c->old.ro_size && c->old.ro[v - c->old.ro_addr - 1] == 0;
    if (n && !lit && (off < n->size || !n->size) && !conv_off("data", pol)) { c->mapped++; logw(c, at, v, n->addr + off, "data", s->name, off); return n->addr + off; }
    /* a string literal (no symbol): the same bytes in this build's .rodata */
    if (c->old.ro && v >= c->old.ro_addr && v - c->old.ro_addr < c->old.ro_size && c->cur->ro) {
        const char *str = (const char *)c->old.ro + (v - c->old.ro_addr);
        size_t room = c->old.ro_size - (v - c->old.ro_addr);
        size_t len = strnlen(str, room < 512 ? room : 512);
        if (len >= 2 && len < 512 && (v == c->old.ro_addr || str[-1] == 0 || pol == P_RANGE)) {
            const char *hay = (const char *)c->cur->ro;
            size_t hn = c->cur->ro_size;
            const char *hit = NULL, *tail = NULL;   /* a string start, else a merged tail ("In" in "...In") */
            for (const char *q = memmem(hay, hn, str, len + 1); q; q = memmem(q + 1, hn - (size_t)(q + 1 - hay), str, len + 1)) {
                if (q == hay || q[-1] == 0) { hit = q; break; }
                if (!tail) tail = q;
            }
            if (!hit) hit = tail;
            if (hit && !conv_off("str", pol)) {
                uint32_t w = c->cur->ro_addr + (uint32_t)(hit - hay);
                c->strings++;
                logw(c, at, v, w, "str", str, 0);
                return w;
            }
        }
    }
    /* constant data without a symbol (anonymous tables of native code: their pointers sit in game
     * objects): the same bytes around the target, found once in this build's .rodata. Without this
     * a relink moved them and the user's Eastern Palace state crashed after loading (BOOT_LOG 160ac) */
    if (c->old.ro && c->cur->ro && v >= c->old.ro_addr + 16 && v - c->old.ro_addr + 32 <= c->old.ro_size) {
        const uint8_t *pat = c->old.ro + (v - c->old.ro_addr) - 16;
        const uint8_t *hay = c->cur->ro;
        size_t hn = c->cur->ro_size, pn = 48;
        const uint8_t *hit = NULL;
        int hits = 0;
        for (const uint8_t *q = memmem(hay, hn, pat, pn); q && hits < 2;
             q = memmem(q + 1, hn - (size_t)(q + 1 - hay), pat, pn)) {
            hit = q;
            hits++;
        }
        if (hits == 1 && !conv_off("rodata", pol)) {
            uint32_t w = c->cur->ro_addr + (uint32_t)(hit - hay) + 16;
            c->strings++;
            logw(c, at, v, w, "rodata", os->name, v - os->addr);
            return w;
        }
    }
    c->unmapped++;
    logw(c, at, v, v, "none", s ? s->name : os->name, s ? off : v - os->addr);
    return v;
}

/* Walk a Nintendo KCL spatial octree conservatively within [oct_o, oct_lim) to find the payload
 * end without ever stepping past the KCL or trusting malformed/unterminated leaves. */
static void kcl_octree_walk_end(const uint8_t *kcl, size_t oct_lim, size_t node_off, uint32_t n_prm,
                                size_t *max_end, int depth, int *budget) {
    if (depth > 24 || *budget <= 0 || node_off > oct_lim || oct_lim - node_off < 32u) return;
    (*budget)--;
    if (node_off + 32u > *max_end) *max_end = node_off + 32u;
    for (int k = 0; k < 8; k++) {
        uint32_t w = rd32(kcl + node_off + (size_t)k * 4u);
        if (w & 0x80000000u) {
            uint32_t loff = w & 0x7FFFFFFFu;
            if (loff > oct_lim - node_off || oct_lim - node_off - loff < 4u) continue;
            size_t p = node_off + loff + 2u;
            int npr = 0, ok = 0;
            while (p + 2u <= oct_lim && npr < 4096) {
                uint16_t pi = rd16(kcl + p);
                p += 2u;
                npr++;
                if (pi == 0) { ok = 1; break; }
                if (pi > n_prm) break;
            }
            if (ok && p > *max_end) *max_end = p;
        } else if (w >= 32u && (w & 3u) == 0 && w <= oct_lim - node_off && oct_lim - node_off - w >= 32u) {
            kcl_octree_walk_end(kcl, oct_lim, node_off + w, n_prm, max_end, depth + 1, budget);
        }
    }
}

/* Structural check for a Nintendo KCL collision mesh in heap memory (either relocated in place
 * with pos_ptr == va + 0x3C, or unrelocated inside an archive buffer with pos_off == 0x3C).
 * KCL prism records end with {u16 edge_normal_3, u16 attribute}, which packs to 0x08E1xxxx /
 * 0x08E4xxxx and collides with .rodata/.text symbol addresses; returns the byte span to skip. */
static size_t kcl_skip_span(const uint8_t *hdr, size_t avail, uint32_t va) {
    if (avail < 0x60u) return 0;
    uint32_t pos_p = rd32(hdr + 0x00);
    int relocated = (va != 0 && va <= 0xFFFFFFFFu - 0x3Cu && pos_p == va + 0x3Cu);
    if (!relocated && pos_p != 0x3Cu) return 0;
    KclHdr kh;
    if (!ss_kcl_parse_hdr(hdr, avail, relocated ? va : 0u, &kh)) return 0;

    size_t root_bytes = (size_t)kh.nroot * 4u;
    size_t oct_lim = (avail - (size_t)kh.oct_o > 0x400000u) ? (size_t)kh.oct_o + 0x400000u : avail;
    size_t max_end = (size_t)kh.oct_o + root_bytes;
    int budget = 65536;
    for (uint32_t slot = 0; slot < kh.nroot; slot++) {
        uint32_t w = rd32(hdr + kh.oct_o + (size_t)slot * 4u);
        if (w & 0x80000000u) {
            uint32_t loff = w & 0x7FFFFFFFu;
            if (loff > oct_lim - (size_t)kh.oct_o || oct_lim - (size_t)kh.oct_o - loff < 4u) continue;
            size_t p = (size_t)kh.oct_o + loff + 2u;
            int npr = 0, ok = 0;
            while (p + 2u <= oct_lim && npr < 4096) {
                uint16_t pi = rd16(hdr + p);
                p += 2u;
                npr++;
                if (pi == 0) { ok = 1; break; }
                if (pi > kh.n_prm) break;
            }
            if (ok && p > max_end) max_end = p;
        } else if (w >= root_bytes && (w & 3u) == 0 && w <= oct_lim - (size_t)kh.oct_o &&
                   oct_lim - (size_t)kh.oct_o - w >= 32u) {
            kcl_octree_walk_end(hdr, oct_lim, (size_t)kh.oct_o + w, kh.n_prm, &max_end, 1, &budget);
        }
    }
    return max_end;
}

static void reloc(Conv *c, uint8_t *p, size_t len, uint32_t addr, int pol) {
    static int loose = -1;
    if (loose < 0) loose = getenv("ALBW_SS_CONVERT_LOOSE") != NULL;
    size_t s0 = addr ? (4 - addr % 4) % 4 : 0;
    c->log_base = p;
    c->log_addr = addr;
    /* Note: scans at 4-byte alignment (matching heap/SARC alignment and word relocation);
     * a raw KCL at a non-4-aligned offset inside an archive buffer would not be matched. */
    for (size_t o = s0; o + 4 <= len; o += 4) {
        if (pol == P_HEAP && addr && c->nromfs) {
            uint32_t skip = ss_span_skip(c->romfs, c->nromfs, addr + (uint32_t)o);
            if (skip) {
                size_t max_step = (len - o) & ~(size_t)3u, step = ((size_t)skip + 3u) & ~(size_t)3u;
                o += (step < max_step ? step : max_step) - 4u;
                continue;
            }
        }
        if (!loose && pol == P_HEAP) {
            size_t skip = kcl_skip_span(p + o, len - o, addr ? addr + (uint32_t)o : 0u);
            if (skip >= 0x3Cu) {
                size_t rem = len - o;
                size_t max_step = rem & ~(size_t)3u;
                size_t step = (skip <= SIZE_MAX - 3u) ? ((skip + 3u) & ~(size_t)3u) : max_step;
                if (step > max_step) step = max_step;
                if (step >= 4u) {
                    o += step - 4u;
                    continue;
                }
            }
        }
        uint32_t v = rd32(p + o), w = map_word(c, p + o, v, pol);
        if (w != v) memcpy(p + o, &w, 4);
    }
}

static int old_image(Conv *c, const Parse *ps) {
    /* every count is checked against the bytes left, (size_t)(e - p), by subtraction / division:
       p + count * size could wrap on a 32-bit build */
    const uint8_t *p = ps->syms;
    if (!p) return -1;   /* checked before p + n (NULL + 0 is undefined) */
    const uint8_t *e = p + ps->syms_n;
    if ((size_t)(e - p) < 4) return -1;
    uint32_t nsec = rd32(p); p += 4;
    if (nsec > SS_MAX_SECS) {
        fprintf(stderr, "ss_convert: ERROR: state has %u ELF sections (limit %d)\n", nsec, SS_MAX_SECS);
        return -1;
    }
    if ((size_t)nsec > (size_t)(e - p) / sizeof(Sec)) return -1;
    memcpy(c->old.sec, p, (size_t)nsec * sizeof(Sec));
    c->old.nsec = (int)nsec;
    p += (size_t)nsec * sizeof(Sec);
    if ((size_t)(e - p) < 4) return -1;
    uint32_t nsym = rd32(p); p += 4;
    if ((size_t)nsym > (size_t)(e - p) / sizeof(Elf32_Sym)) return -1;
    const void *st = p;   /* the trailer is unaligned: image_syms_any reads entries with memcpy */
    p += (size_t)nsym * sizeof(Elf32_Sym);
    if ((size_t)(e - p) < 4) return -1;
    uint32_t strn = rd32(p); p += 4;
    if ((size_t)strn > (size_t)(e - p)) return -1;
    if (image_syms_any(&c->old, st, nsym, 0, (const char *)p, strn)) return -1;
    c->old_lo = 0xFFFFFFFFu;
    c->old_hi = 0;
    for (int i = 0; i < c->old.nsec; i++) {
        const Sec *s = &c->old.sec[i];
        if (!strncmp(s->name, ".albw_", 6)) continue;   /* fixed game data: never moves */
        if (s->addr < c->old_lo) c->old_lo = s->addr;
        if (s->addr + s->size > c->old_hi) c->old_hi = s->addr + s->size;
    }
    if (ps->roda && ps->roda_n >= 4) {
        c->old.ro_addr = rd32(ps->roda);
        c->old.ro = ps->roda + 4;
        c->old.ro_size = (uint32_t)(ps->roda_n - 4);
    }
    c->old.code = ps->code;
    c->old.code_n = ps->code_n;
    return 0;
}

/* the executable's initial bytes for [addr, addr+size): PROGBITS sections from this binary,
 * NOBITS (.bss) zero; bytes outside any section are left as they are */
static void initial_image(uint8_t *dst, uint32_t addr, uint32_t size) {
    static uint8_t *img;
    static size_t imglen;
    if (!img) {
        FILE *f = fopen(albw_exe_path(), "rb");
        if (!f) return;
        long len = -1;
        if (fseek(f, 0, SEEK_END) == 0) len = ftell(f);
        if (len <= 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return; }
        imglen = (size_t)len;
        img = malloc(imglen);
        if (!img || fread(img, 1, imglen, f) != imglen) { fclose(f); free(img); img = NULL; imglen = 0; return; }
        fclose(f);
    }
    const Elf32_Ehdr *eh = (const Elf32_Ehdr *)img;
    if (imglen < sizeof *eh || memcmp(eh->e_ident, ELFMAG, SELFMAG) || eh->e_ident[EI_CLASS] != ELFCLASS32) return;
    /* the section table inside the file (subtraction / division: offset + count * size could wrap) */
    if (eh->e_shoff > imglen || eh->e_shnum > (imglen - eh->e_shoff) / sizeof(Elf32_Shdr)) return;
    const Elf32_Shdr *sh = (const Elf32_Shdr *)(img + eh->e_shoff);
    /* [lo, hi) in 64 bits: addr + size or sh_addr + sh_size can pass 4 GiB */
    uint64_t want_lo = addr, want_hi = (uint64_t)addr + size;
    for (int i = 0; i < eh->e_shnum; i++) {
        if (!(sh[i].sh_flags & SHF_ALLOC) || (sh[i].sh_flags & SHF_EXECINSTR)) continue;
        uint64_t s_lo = sh[i].sh_addr, s_hi = (uint64_t)sh[i].sh_addr + sh[i].sh_size;
        uint64_t lo = s_lo > want_lo ? s_lo : want_lo;
        uint64_t hi = s_hi < want_hi ? s_hi : want_hi;
        if (lo >= hi) continue;
        size_t at = (size_t)(lo - want_lo), cnt = (size_t)(hi - lo), in = (size_t)(lo - s_lo);
        if (sh[i].sh_type == SHT_NOBITS) memset(dst + at, 0, cnt);
        else if (sh[i].sh_offset <= imglen && in <= imglen - sh[i].sh_offset && cnt <= imglen - sh[i].sh_offset - in)
            memcpy(dst + at, img + sh[i].sh_offset + in, cnt);
    }
}

int ss_convert(SsBuf *st, const SsLayout *lay, const SsRangeInfo *cur, int ncur, char *why, size_t wl) {
    Lay L = {1, lay->mh_size, lay->mh_len_off, lay->mh_sp_off, lay->th_size, lay->th_len_off, lay->th_sp_off, 4};
    Parse *ps = calloc(1, sizeof *ps);
    if (!ps) { snprintf(why, wl, "out of memory"); return -1; }
    if (parse_body(st->p, st->n, &L, ps, why, wl)) { free(ps); return -1; }
    if (!ps->xlay || !ps->rnga || !ps->syms) {
        snprintf(why, wl, "made by another build that did not record its symbols");
        free(ps);
        return -1;
    }
    if (ps->xlay_n != sizeof L || memcmp(ps->xlay, &L, sizeof L)) {
        snprintf(why, wl, "made by another build with a different save-state layout");
        free(ps);
        return -1;
    }
    if (!self_image()) {
        snprintf(why, wl, "%s",
                 g_self_sec_overflow ? "this binary has too many ELF sections" : "this binary has no symbol table");
        free(ps);
        return -1;
    }
    Conv *c = calloc(1, sizeof *c);
    if (!c) { snprintf(why, wl, "out of memory"); free(ps); return -1; }
    c->cur = &g_self;
    const char *lp = getenv("ALBW_SS_CONVERT_LOG");
    if (lp && *lp) c->log = fopen(lp, "w");
    int rc = -1;
    if (old_image(c, ps)) { snprintf(why, wl, "damaged state (symbols)"); goto out; }
    int nold = (int)(ps->rnga_n / 32);
    c->rnga = ps->rnga;
    c->nrng = nold;
    if (nold != ps->nr) { snprintf(why, wl, "damaged state (ranges)"); goto out; }
    if (nold < 0 || nold > SS_MAX_RANGES) {
        snprintf(why, wl, "too many save-state ranges (%d, limit %d)", nold, SS_MAX_RANGES);
        fprintf(stderr, "ss_convert: ERROR: %s\n", why);
        goto out;
    }
    if (ncur < 0 || ncur > SS_MAX_RANGES) {
        snprintf(why, wl, "too many current save-state ranges (%d, limit %d)", ncur, SS_MAX_RANGES);
        fprintf(stderr, "ss_convert: ERROR: %s\n", why);
        goto out;
    }

    for (int i = 0; i < 2; i++) {
        uint8_t *base = NULL;
        uint32_t committed = 0;
        if (albw_mem_ss_region(i, &base, &committed) == 0 && base) {
            uint32_t tag = TAG('M', 'E', 'M', '0' + i);
            for (int j = 0; j < ps->n; j++)
                if (ps->b[j].tag == tag && !ps->b[j].addr) ps->b[j].addr = (uint32_t)(uintptr_t)base;
        }
    }

    /* the game's RomFS tables, from the state's copy of the archive object (albw_data + 0x5940):
     * look up albw_data / .albw_rw in the saving image first so relocatable builds (Android /
     * ASan) still match the old archive's address and owner pointer. */
    uint32_t old_data = 0;
    const Sym key = {.name = "albw_data"};
    const Sym *ods = find_key(&c->old, &key);
    if (ods) old_data = ods->addr;
    else for (int i = 0; i < c->old.nsec; i++)
        if (!strcmp(c->old.sec[i].name, ".albw_rw")) { old_data = c->old.sec[i].addr; break; }
    if (!old_data && albw_data) old_data = (uint32_t)(uintptr_t)albw_data;
    if (old_data && old_data <= 0xFFFFFFFFu - SS_ROMFS_ARCH_OFF) {
        uint32_t arch_va = old_data + SS_ROMFS_ARCH_OFF;
        for (int i = 0, r = 0; i < ps->n && !c->nromfs; i++) {
            if (ps->b[i].pol != P_RANGE) continue;
            if (r < nold) {
                uint32_t oa = rd32(ps->rnga + (size_t)r * 32), on = rd32(ps->rnga + (size_t)r * 32 + 4);
                if (arch_va >= oa && arch_va - oa <= on && on - (arch_va - oa) >= SS_ROMFS_ARCH_BYTES &&
                    ps->b[i].len >= on && ss_romfs_tables(st->p + ps->b[i].off + (arch_va - oa), arch_va, c->romfs))
                    c->nromfs = SS_ROMFS_NTABLES;
            }
            r++;
        }
        if (c->log && c->nromfs)
            for (int t = 0; t < c->nromfs; t++)
                fprintf(c->log, "romfs table %d %08x+%#x: not relocated\n", t, c->romfs[t].va, c->romfs[t].size);
    }

    /* 1. words in the memory parts */
    for (int i = 0; i < ps->n; i++) {
        const Blob *b = &ps->b[i];
        c->log_tag = b->tag;
        if (b->pol == P_HEAP || b->pol == P_STACK) reloc(c, st->p + b->off, b->len, b->addr, b->pol);
    }
    if (c->err) { snprintf(why, wl, "%s", c->why); goto out; }

    /* 2. the static ranges, in this build's layout: start from this run's values, move the
     *    state's data in (whole ranges or symbol by symbol), relocate what came from the state.
     *    Native statics ("static" ranges) start from the executable's INITIAL image instead
     *    (.data bytes from the file, .bss zero): a variable that did not exist when the state was
     *    made must not keep this run's pre-load value - e.g. a pointer into the pmem arena, which
     *    the load replaces (crash after loading an older state, BOOT_LOG 155). */
    uint8_t **nb = calloc(ncur ? ncur : 1, sizeof *nb);
    if (!nb) { snprintf(why, wl, "out of memory"); goto out; }
    size_t total = 8;
    for (int i = 0; i < ncur; i++) {
        /* the new RNGS section's size (a 32-bit size_t can wrap) */
        if ((size_t)cur[i].size > SIZE_MAX - 4 || total > SIZE_MAX - 4 - (size_t)cur[i].size) {
            snprintf(why, wl, "save-state ranges too large");
            goto out2;
        }
        nb[i] = malloc(cur[i].size ? cur[i].size : 1);
        if (!nb[i]) { snprintf(why, wl, "out of memory"); goto out2; }   /* out2 frees nb[0..ncur): the rest are NULL */
        memcpy(nb[i], (const void *)(uintptr_t)cur[i].addr, cur[i].size);
        if (!strcmp(cur[i].name, "static")) initial_image(nb[i], cur[i].addr, cur[i].size);
        total += 4 + (size_t)cur[i].size;
    }
    const uint8_t *od[SS_MAX_RANGES];
    {
        int j = 0;
        for (int i = 0; i < ps->n; i++) {
            if (ps->b[i].pol != P_RANGE) continue;
            if (j >= SS_MAX_RANGES) {
                snprintf(why, wl, "too many save-state ranges (limit %d)", SS_MAX_RANGES);
                fprintf(stderr, "ss_convert: ERROR: %s\n", why);
                goto out2;
            }
            /* the range's bytes are read up to the size RNGA records for it (whole-range or symbol copies) */
            if (j < nold && ps->b[i].len < rd32(ps->rnga + (size_t)j * 32 + 4)) {
                snprintf(why, wl, "damaged state (range %d shorter than recorded)", j);
                goto out2;
            }
            od[j++] = st->p + ps->b[i].off;
        }
        if (j != nold) {
            snprintf(why, wl, "save-state range count mismatch (%d vs %d)", j, nold);
            fprintf(stderr, "ss_convert: ERROR: %s\n", why);
            goto out2;
        }
    }
    long moved = 0, lost = 0;
    for (int r = 0; r < nold; r++) {
        uint32_t oa = rd32(ps->rnga + r * 32), on = rd32(ps->rnga + r * 32 + 4);
        const char *oname = (const char *)ps->rnga + r * 32 + 8;
        int whole = -1;
        for (int i = 0; i < ncur && whole < 0; i++) {
            if (cur[i].size != on) continue;
            if (strcmp(oname, "static") ? !strcmp(cur[i].name, oname) : cur[i].addr == oa && !strcmp(cur[i].name, "static")) {
                const Sec *os = sec_of(&c->old, oa), *ns = sec_of(&g_self, cur[i].addr);
                if (strcmp(oname, "static") || (os && ns && !strncmp(os->name, ".albw_", 6) && !strcmp(os->name, ns->name)))
                    whole = i;
            }
        }
        if (whole >= 0) {
            memcpy(nb[whole], od[r], on);
            c->log_tag = TAG('R', 'N', 'G', 'S');
            reloc(c, nb[whole], on, cur[whole].addr, P_RANGE);
            moved += on;
            continue;
        }
        if (strcmp(oname, "static")) { lost += on; continue; }
        if (conv_off("statics", P_RANGE)) continue;   /* debug: keep this run's values */
        for (int s = 0; s < c->old.nsym; s++) {
            const Sym *x = &c->old.sym[s];
            if (x->exec || x->addr < oa || x->addr >= oa + on) continue;
            const Sym *y = find_key(&g_self, x);
            if (!y) { lost += x->size; continue; }
            uint32_t len = x->size < y->size ? x->size : y->size;
            if (x->addr + len > oa + on) len = oa + on - x->addr;
            int done = 0;
            for (int i = 0; i < ncur && !done; i++)
                if (!strcmp(cur[i].name, "static") && y->addr >= cur[i].addr && y->addr + len <= cur[i].addr + cur[i].size) {
                    uint8_t *dst = nb[i] + (y->addr - cur[i].addr);
                    memcpy(dst, od[r] + (x->addr - oa), len);
                    c->log_tag = TAG('R', 'N', 'G', 'S');
                    reloc(c, dst, len, y->addr, P_RANGE);
                    moved += len;
                    done = 1;
                }
            if (!done) lost += len;
        }
    }
    /* 3. the new body: [..RNGS) + new RNGS + [RNGS end..trailer) */
    if (ps->rngs_off > ps->rngs_end || ps->rngs_end > ps->body_end) {   /* RNGS after the trailer: tail would wrap */
        snprintf(why, wl, "damaged state (ranges)");
        goto out2;
    }
    size_t head = ps->rngs_off, tail = ps->body_end - ps->rngs_end;
    if (total > SIZE_MAX - head || tail > SIZE_MAX - head - total) { snprintf(why, wl, "save state too large"); goto out2; }
    uint8_t *nbody = malloc(head + total + tail);
    if (!nbody) { snprintf(why, wl, "out of memory"); goto out2; }
    memcpy(nbody, st->p, head);
    uint8_t *q = nbody + head;
    uint32_t v = TAG('R', 'N', 'G', 'S');
    memcpy(q, &v, 4); q += 4;
    v = (uint32_t)ncur;
    memcpy(q, &v, 4); q += 4;
    for (int i = 0; i < ncur; i++) {
        memcpy(q, &cur[i].size, 4); q += 4;
        memcpy(q, nb[i], cur[i].size); q += cur[i].size;
    }
    memcpy(q, st->p + ps->rngs_end, tail);
    free(st->p);
    st->p = nbody;
    st->n = st->cap = head + total + tail;
    st->rd = 0;
    fprintf(stderr, "savestate: converted from another build: %ld pointers, %ld return addresses, %ld strings "
                    "remapped, %ld unmapped words; static data %ld bytes moved, %ld not found\n",
            c->mapped, c->code, c->strings, c->unmapped, moved, lost);
    rc = 0;
out2:
    for (int i = 0; i < ncur; i++) free(nb[i]);
    free(nb);
out:
    if (c->log) fclose(c->log);
    free(c->old.sym);
    free(c->old.hash);
    free(c);
    free(ps);
    return rc;
}

#else   /* 64-bit: states stay tied to their build */
void ss_convert_write_trailer(SsBuf *b, const SsLayout *lay, const SsRangeInfo *r, int nr) { (void)b; (void)lay; (void)r; (void)nr; }
int ss_convert(SsBuf *st, const SsLayout *lay, const SsRangeInfo *cur, int ncur, char *why, size_t wl) {
    (void)st; (void)lay; (void)cur; (void)ncur;
    snprintf(why, wl, "made by another build of the game");
    return -1;
}
#endif
