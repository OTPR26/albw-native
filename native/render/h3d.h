/* nw::h3d model draw backend (GL side of the BCH model path; producers in native/sdk/h3d.c).
 *
 * Model files keep their material / mesh / sub-mesh / texture state in prebuilt PICA command
 * blobs that the game CALLs as GPU subroutines. Those blobs are decoded ONCE, when the game sets
 * a file up (sdk/h3d.c, func_003FCCF8), into native ops (ROp: combiner, blend, depth, texture
 * units, uniforms, vertex layouts, indexed draws) registered here by blob address. At execution a
 * ROP_CALL whose target is a registered blob runs those ops (render_set_ext call hook); the
 * command words themselves are never looked at again.
 *
 * Vertex and index data stay in game memory (the game's relocated file / its VRAM copy); this file
 * turns them into GL buffers on first use (cached by game address, re-uploaded when the game
 * writes that memory again: render_mem_written).
 *
 * The vertex program is a hand-written GLSL 330 translation of nwh3d_DefaultShader (all 15
 * DVLB variants x 4 programs, selected by #defines; see RENDER_VS_H3D in h3d.c). */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "render.h"

/* ROP_EXT kinds (op.u.ext.kind) */
enum {
    H3D_VTX = 1,     /* ptr: H3dVtx * (vertex layout + buffer of a mesh), NULL = none */
    H3D_DRAW,        /* a: index word (offset from the vertex base, bit 31 = 16-bit indices),
                        b: index count, c: primitive (RPRIM_*); flags 1: a is the absolute index
                        buffer address (from the file's relocation table), unit = 16-bit indices;
                        flags 2: keep the bound program (live-translated nw::eft blocks) */
    H3D_TEXADDR,     /* unit; a: texture address, b: width | height << 16, c: format | max level << 8 */
    H3D_TEXPARAM,    /* unit; a: wrap_s | wrap_t << 4 | mag << 8 | min << 12 | type << 16 (RTexUnit
                        codes), b: border RGBA (R low byte), f[0]: LOD bias */
    H3D_TEXCFG,      /* a: unit enable mask, b: texture 2 uses texcoord 1 */
    H3D_PROGRAM,     /* a: DefaultShader variant (H3D_VARIANT) */
    H3D_FRAGLIGHT_UNUSED, /* (was the fragment-lighting stand-in; see render/fraglight.h) */
    H3D_BLENDCOLOR,  /* a: blend constant colour RGBA (R low byte), rest of the blend state kept */
    H3D_TEXBORDER,   /* unit; a: border colour RGBA (R low byte) */
    H3D_INTERP_TAG,  /* frame interpolation provenance (render/interp.c), ignored by ext_op: flags = H3D_TAG_* scope
                        | H3D_TAG_POST. A pre-write tag (no H3D_TAG_POST) claims the registers the very next op, a
                        ROP_VS_FLOAT, writes (from its first register); a post-write tag the ones the ROP_VS_FLOAT
                        ops right before it wrote. H3D_TAG_MODEL (registers unit .. unit + 2): the world matrix of
                        its owner a (game address: the model instance; 002C3870: its render object), which draws
                        resource b (the ResModel).
                        H3D_TAG_PALETTE (always post-write, registers unit .. unit + 3 nb - 1): the bone palette
                        005683D0 / 00568224 just wrote (h3d_pal_tag_pack below).
                        A static identity only (equal tags share one op-pool entry); recorded by sdk/h3d.c only while
                        interp_tags_wanted() (palette tags: interp_skin_tags_wanted()) */
};
enum { H3D_TAG_MODEL = 1, H3D_TAG_PALETTE = 2, H3D_TAG_SCOPE = 0x7F, H3D_TAG_POST = 0x80 };

/* Frame interpolation, skinned-palette scope (Wave 2F.2; render/interp.h). The tag sdk/h3d.c records right after a
 * palette write, one layout for sdk/h3d.c, render/h3d.c and the tests:
 *   flags      H3D_TAG_PALETTE | H3D_TAG_POST
 *   unit       the palette's start register (UnivReg location byte +2)
 *   u.ext.a    skeleton instance (game address)
 *   u.ext.b    ResMesh (game address)
 *   u.ext.c    idx & 0xFFFF | nb << 16 | (kind & 3) << 21 | path << 23 | ver << 24
 *              idx: the sub-mesh index (path 0, 005683D0) or the cull bone (path 1, 00568224: kind 0, nb 1);
 *              nb: the matrices written (1 .. 20); ver: H3D_PAL_TAG_VER
 *   u.ext.f[0] the model instance's address as u32 bits (0: unknown - no virtual root, no model identity check)
 * Static identity only: equal tags share one op-pool entry, one per (skeleton, mesh, sub-mesh, model, register). */
#define H3D_PAL_TAG_VER 1u
typedef struct {
    uint32_t skel, mesh, model;
    uint16_t idx;
    uint8_t start, nb, kind, path, ver;
} H3dPalTag;
static inline void h3d_pal_tag_pack(ROp *op, int start, uint32_t skel, uint32_t mesh, uint32_t model, unsigned idx,
                                    unsigned nb, unsigned kind, unsigned path) {
    memset(op, 0, sizeof *op);   /* zeroed padding: identical tags share one pool entry */
    op->type = (uint16_t)ROP_EXT;
    op->flags = H3D_TAG_PALETTE | H3D_TAG_POST;
    op->unit = (uint8_t)start;
    op->u.ext.kind = H3D_INTERP_TAG;
    op->u.ext.a = skel;
    op->u.ext.b = mesh;
    op->u.ext.c = (idx & 0xFFFFu) | (nb & 0x1Fu) << 16 | (kind & 3u) << 21 | (path & 1u) << 23 | H3D_PAL_TAG_VER << 24;
    memcpy(&op->u.ext.f[0], &model, sizeof model);
}
/* 1: op is a palette tag of this layout version (filled in), 0: anything else */
static inline int h3d_pal_tag_unpack(const ROp *op, H3dPalTag *t) {
    if (op->type != ROP_EXT || op->u.ext.kind != H3D_INTERP_TAG || (op->flags & H3D_TAG_SCOPE) != H3D_TAG_PALETTE ||
        !(op->flags & H3D_TAG_POST) || op->u.ext.c >> 24 != H3D_PAL_TAG_VER)
        return 0;
    uint32_t c = op->u.ext.c;
    t->skel = op->u.ext.a;
    t->mesh = op->u.ext.b;
    memcpy(&t->model, &op->u.ext.f[0], sizeof t->model);
    t->idx = (uint16_t)(c & 0xFFFFu);
    t->nb = (uint8_t)(c >> 16 & 0x1Fu);
    t->kind = (uint8_t)(c >> 21 & 3u);
    t->path = (uint8_t)(c >> 23 & 1u);
    t->ver = (uint8_t)(c >> 24);
    t->start = op->unit;
    return 1;
}
#ifdef ALBW_TEST_HOOKS
/* the palette capture's readable game memory [lo, hi) besides the committed heap / device ranges (0, 0: none) */
void h3d_debug_set_game_range(uintptr_t lo, uintptr_t hi);
#endif

/* DefaultShader variant number = skin | light << 3 | program << 5 */
enum { H3D_SKIN_ANY = 0, H3D_SKIN_RS = 1, H3D_SKIN_SS = 2, H3D_SKIN_S2 = 3, H3D_SKIN_U2 = 4 };
enum { H3D_LIGHT_ANY = 0, H3D_LIGHT_NL = 1, H3D_LIGHT_HS = 2 };
#define H3D_VARIANT(skin, light, prog) ((skin) | (light) << 3 | (prog) << 5)
/* "N@DefaultShader[-rs|-ss|-s2|-u2][-nl|-hs]" -> variant, -1 if not a DefaultShader name */
int h3d_variant_of_name(const char *name);

#define H3D_MAX_VBUF 4

typedef struct {
    uint8_t reg;          /* vertex shader input register v0..v11 */
    uint8_t type;         /* RATTR_* (PICA attribute type) */
    uint8_t comps;        /* 1..4 */
    uint8_t fixed;        /* constant attribute: value */
    uint16_t offset;      /* byte offset in the interleaved vertex (of its buffer) */
    uint8_t buf;          /* which vertex buffer holds it (0..H3D_MAX_VBUF-1) */
    float value[4];
} H3dAttr;

typedef struct H3dVtx {
    uint32_t base;        /* attribute / index base address (register 0x200 << 3) */
    uint32_t addr;        /* vertex buffer address */
    uint16_t stride;
    uint8_t nattr;
    uint8_t nbuffers;     /* vertex buffers declared */
    H3dAttr attr[12];
    /* GL side (execution thread) */
    unsigned vbo, vao;
    uint32_t verts;       /* vertices uploaded */
    int dirty;
    /* Added later, so at the end: layouts live in pmem, which save states restore byte for byte,
     * and states from older builds hold the shorter struct (no ext_magic). Read these only when
     * ext_magic == H3D_VTX_EXT_MAGIC (h3d_vtx_ext). */
    uint32_t ext_magic;
    uint8_t dynamic;      /* rebuilt by the CPU every frame (runtime CALL blocks): upload at every draw */
    /* every buffer (buffer 0 = addr / stride above). Meshes loaded from files interleave all
     * attributes in one buffer; runtime-built ones (the wall painting strip) use one per attribute */
    uint32_t baddr[H3D_MAX_VBUF];
    uint16_t bstride[H3D_MAX_VBUF];
} H3dVtx;
#define H3D_VTX_EXT_MAGIC 0x56425546u   /* "VBUF" */
static inline int h3d_vtx_ext(const H3dVtx *v) { return v->ext_magic == H3D_VTX_EXT_MAGIC; }

/* install the hooks in the renderer (idempotent, any thread) */
void h3d_init(void);

/* load-time registration (any thread): the native ops of the blob at [addr, addr + bytes) (copied).
 * Re-registering an address replaces its ops. */
void h3d_blob_set(uintptr_t addr, uint32_t bytes, const ROp *ops, int n);
int h3d_blob_known(uintptr_t addr);   /* a decode is registered at addr */
void h3d_blob_drop(uintptr_t addr);   /* remove the decode at addr */
/* forget every blob, vertex layout and buffer inside [lo, hi) (a file unloaded / reloaded) */
void h3d_forget_range(uintptr_t lo, uintptr_t hi);
H3dVtx *h3d_vtx_new(void);
/* the decoded blob containing game address a (0 = none) */
int h3d_blob_containing(uintptr_t a, uintptr_t *start, uint32_t *bytes);
/* replace the texture-unit op (H3D_TEXADDR, same unit) in the decoded blob at blob */
int h3d_blob_set_texaddr(uintptr_t blob, const ROp *texop);

/* counters for tests / traces */
typedef struct { uint32_t blobs, blob_calls, draws, dropped, vbo_uploads, ibo_uploads; } H3dStats;
H3dStats h3d_stats(void);
/* save states: size of the registry state (buf NULL), or save (restore 0) / restore it */
size_t h3d_ss_state(void *buf, size_t n, int restore);

/* the hand-written GLSL body of nwh3d_DefaultShader (no #version line) and its variant defines */
extern const char RENDER_VS_H3D[];
void h3d_variant_defines(int variant, char *buf, size_t n);
