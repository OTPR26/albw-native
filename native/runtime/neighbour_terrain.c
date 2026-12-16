/* Zoom-out: the terrain of the overworld areas around the current one (native/NEIGHBOUR_TERRAIN.md).
 *
 * The problem. The game keeps ONE overworld area loaded (two while the screen scrolls from one
 * to the next). On the 3DS screen nothing else is ever visible. With the port's zoom-out
 * (Esc > Display > Camera zoom out, up to 200 %) the camera sees past the area's edge, where nothing is
 * loaded: the clear colour (blue) shows. Culling is not the cause (ALBW_CULL_MARGIN=100 +
 * ALBW_NO_CULL_LISTS=1 give the same picture).
 *
 * What this does. While zoomed out on the overworld, it creates the terrain model of each
 * area within view distance of Link, exactly as the game creates its own (actor MapField,
 * USA 004D1E9C), but standalone: no actor, no collision, no objects, no resource-manager entry.
 * The models are ordinary game models, so the game's renderer draws them with the same
 * lighting, fog and culling as the current area. Only the terrain model (its big trees, cliffs,
 * fences, paths and water are part of it): the neighbours' people, enemies, grass tufts, rocks
 * and pots are not there, and its animated materials (MapField 0016A2FC..) stand still.
 *
 * Per neighbour ("slot"):
 *   1. bytes: Archive/<area>.szs from the ROM (native/assets romfs + yaz0 + sarc), entry
 *      World/MapActor/<model>.bch (the name from field_areas.h, tools/gen_field_areas.py),
 *      cut down to the area's square (clip_to_square: the strip past it is dropped);
 *   2. memory: one block of the pmem arena (saved with save states) holding a sead ExpHeap
 *      (0010CC7C ExpHeap::create(addr, size, name, lock), on no heap list); the BCH bytes and
 *      every object below are allocated in it, with it as the current heap (0010983C), so
 *      allocations made without an explicit heap land there too;
 *   3. resource: the "bch" resource factory's newResource (006893EC: a 0x120-byte BCH resource,
 *      constructor 00234700), filled like sead's DirectResourceFactoryBase (0049A690): +0x14
 *      data, +0x18 size, +0x1C buffer size, +0x20 bit 0 = "owns the buffer" (0: the heap owns
 *      it); then doCreate_ (vtable +0x18, 00233F4C) and the set-up the area loader runs on
 *      every BCH (0023387C: relocation, GPU registration -> sdk/h3d.c h3d_register_file);
 *   4. model: 00533400(res, name) finds the model resource; ModelFactory::create (002C2D00)
 *      with MapField's argument (EU 004D1E74 ... sp+0x58: flags 1, kind 0, +0x38 = 1, +0x39 =
 *      0xC4); +0x164 |= 0x90000 as MapField does. ModelFactory registers it with the scene
 *      (001329C4) and the render list, which draws it from then on;
 *   5. place: model+0x80 (3x4 local matrix) = translation to the area's centre, +0x164 |=
 *      0x40000000 (matrix changed), 004CEAF0 (world matrix). A terrain model's matrix is a
 *      plain translation (measured on FieldLight24/25 terrain) to the course position + the
 *      stage file's offset of the model (field_areas.h x / z, the centre of its square).
 *
 * Removal: model destructor (vtable slot 0, 004D0A60: unlinks it from the scene list, the
 * render list and the list-draw registry), resource deleting destructor (vtable +0xC,
 * 002347C8), both with the slot's heap current so their frees find it (sead findContainHeap
 * 0010E2A4 tries the current heap first); then the block goes back to the arena.
 *
 * The game's own models always win: every neighbour draw is pushed back in depth (render/h3d.c
 * recognises it by its vertex data lying in a slot's BCH bytes, albw_neighbour_draw; polygon
 * offset ALBW_NEIGHBOUR_DEPTH units, default 20000), so wherever the game draws (the current
 * area, the strips its model draws past its square, the low-detail copies of neighbours some
 * areas carry, the area being scrolled to), its pixels stay and the neighbours only fill what
 * would be the clear colour. Without that, the desert's plateau (y 5.5) covered FieldLight24's
 * southern trees (y 3.8), and skipping areas the game "had" left the graveyard's (FieldLight12)
 * neighbours blue: its fld_o_15_low etc. reach only a few units into them (user, slots 1 / 2).
 * With ALBW_NEIGHBOUR_DEPTH=0 (debug) an area where the game has a terrain model at its centre
 * is not loaded, and a loaded one is hidden (+0x164 bit 0x1000: submit_models,
 * compilefix/func_001312BC.c, skips the list draw), so two copies never z-fight.
 *
 * When: once per frame, at the frame end (plat_frame_end_hook, platform.c), between two game
 * frames - the point where save states are taken, nothing of the game runs. Active only with
 * zoom > 100 %, on course 0 (FieldLight) or 1 (FieldDark), the scene manager present and no
 * scene change pending (scene manager +0x48 = -1, set by 004EF418); otherwise every slot is
 * removed at once, before the game starts tearing the area down. At most one area is loaded per
 * frame (nearest first), so entering an area while zoomed out spreads the work.
 *
 * Save states: the slot table (statics of this file) and the arena are saved and restored
 * together, so the models of a loaded state are those its slots name. Nothing host-side is kept
 * between frames (the ROM bytes are freed in the same call), and no host state may be kept in a
 * static here: a state loaded in a new process brings the saved value back (a "romfs opened"
 * flag did, and every later load failed).
 *
 * Switches: ALBW_NEIGHBOURS=0 off; ALBW_NEIGHBOUR_REACH (view reach in world units at 100 %,
 * default 16, times the zoom); ALBW_NEIGHBOUR_MAX (slots, default 8, at most NT_SLOTS);
 * ALBW_NEIGHBOUR_LOG=1 one line per frame with the wanted / loaded / hidden areas, =2 also every
 * second each terrain model of the scene with its world matrix;
 * ALBW_NEIGHBOUR_ONLY=FieldLight25[,FieldLight32...] (debug) only those areas;
 * ALBW_NEIGHBOUR_CUT=0 (debug) draw the models uncut;
 * ALBW_NEIGHBOUR_DEPTH=N polygon offset units of the depth push (render/h3d.c, default 20000; at
 * 200000 neighbours were pushed past the far plane and vanished; 0 = off, see above). */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include "runtime.h"
#include "../route/route.h"
#include "../assets/romfs.h"
#include "../assets/yaz0.h"
#include "../assets/sarc.h"
#include "../assets/bch.h"
#include "field_scroll.h"

/* ------------------------------------------------------------------ game symbols */
extern char data_00709DF8[];   /* scene manager (004EECD4): +0x18 s8 course, +0x1C scene, +0x48 s8 pending */
extern uint32_t data_00715210[]; /* sead::HeapMgr::sInstancePtr ("this" of setCurrentHeap) */
extern long g_plat_frames;
float albw_view_zoom(void);              /* platform.c: 1 = 100 % */
const float *albw_debug_player_pos(void); /* debug_spawn.c: Link's position */
const char *albw_rom_path(void);          /* sdk/fs.c: the ROM the game runs from */

void *func_0010CC7C(void *addr, uint32_t size, route_safestr *name, int lock); /* ExpHeap::create */
void *func_0010983C(void *heap_mgr, void *heap);  /* HeapMgr::setCurrentHeap_ -> previous */
void *func_0010CF28(uint32_t size, void *heap, int32_t align); /* operator new(size, heap, align) */
void *func_006893EC(void *factory, void *heap, int32_t align); /* "bch" factory newResource */
int func_0023387C(void *res, void *heap);         /* BCH resource set-up */
uint32_t func_00533400(void *res, route_safestr *name); /* model resource by name */
uint32_t func_002C2D00(void *arg);                /* ModelFactory::create */
void func_004CEAF0(int model);                    /* model: world matrix from +0x80 */

typedef void (*vfn_do_create)(void *self, void *data, uint32_t size, void *heap);
typedef void (*vfn_self)(void *self);

/* ------------------------------------------------------------------ constants */
enum {
    NT_SLOTS = 12,
    COURSE_FIELD_LIGHT = 0, COURSE_FIELD_DARK = 1,
    SM_COURSE = 0x18, SM_SCENE = 0x1C, SM_PENDING = 0x48,      /* scene manager */
    SCENE_MODELS = 0x50,                                       /* *data_0070B960: model list */
    M_LOCAL = 0x80, M_WORLD = 0x104, M_FLAGS = 0x164,          /* model */
    M_FLAG_HIDDEN = 0x1000, M_FLAG_LISTDRAW = 0x2000000, M_FLAG_DIRTY = 0x40000000,
    M_FLAG_MAPFIELD = 0x90000,
    R_DATA = 0x14, R_SIZE = 0x18, R_BUFSIZE = 0x1C, R_FLAGS = 0x20, /* sead::DirectResource */
};
#define SAME_CENTRE 0.5f  /* a game terrain model "is" at an area centre within this */

/* ------------------------------------------------------------------ saved state (statics) */
typedef struct {
    int area;          /* index into field_areas[], -1 = free */
    uint32_t block;    /* arena block (game address) holding the heap */
    uint32_t heap, res, model;
    int hidden;
    int cut;           /* loaded with clip_to_square (slot_cut()): reloaded when that changes */
} NtSlot;
static NtSlot g_slot[NT_SLOTS] = {[0 ... NT_SLOTS - 1] = {.area = -1}};
/* per area: the frame before which a failed load is not tried again */
static long g_retry_at[sizeof field_areas / sizeof *field_areas];

/* ------------------------------------------------------------------ render side */
/* render/h3d.c, every draw (GL thread): 1 when the draw's vertex data lies in a loaded
 * neighbour's BCH bytes (resource +0x14 data, +0x1C buffer size); it is then drawn behind. Pushing
 * the neighbours back in depth makes the game's own area win wherever both draw: its model
 * reaches a few units past its square, and a higher neighbour (the desert's plateau, y 5.5,
 * next to FieldLight24's trees, y 3.8) covered that strip. ALBW_NEIGHBOUR_DEPTH sets the units
 * (read in render/h3d.c: a cached setting must not live in a saved static here). Slots change
 * only at the frame end, between frames; a slot freed there reads as a stale range for at most
 * that moment (no access beyond the arena). */
int albw_neighbour_draw(uint32_t a) {
    for (int i = 0; i < NT_SLOTS; i++) {
        uint32_t res = g_slot[i].res;
        if (g_slot[i].area < 0 || !res) continue;
        uint32_t data = *(uint32_t *)(uintptr_t)(res + R_DATA), n = *(uint32_t *)(uintptr_t)(res + R_BUFSIZE);
        if (a - data < n) {
            /* The color match was measured in daylight, not in Lorule. */
            return albw_view_zoom() <= 1.f && field_areas[g_slot[i].area].course == COURSE_FIELD_LIGHT ? 2 : 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ helpers */
static int env_int(const char *name, int dflt) {
    const char *v = getenv(name);
    return v && *v ? atoi(v) : dflt;
}

static double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

/* the BCH bytes of an area's terrain (malloc'd), NULL on failure */
static uint8_t *read_terrain(const FieldArea *a, size_t *size) {
    /* no "opened" flag here: statics of this file are saved with states, the romfs table is not
     * (native/assets is host side); romfs_open returns at once when the ROM is open */
    if (romfs_open(albw_rom_path()) != 0) return NULL;
    char path[96];
    snprintf(path, sizeof path, "Archive/%s.szs", a->archive);
    size_t zn = 0;
    uint8_t *z = romfs_read(path, &zn);
    if (!z) return NULL;
    size_t n = 0;
    uint8_t *arc = yaz0_decompress_alloc(z, zn, &n);
    free(z);
    if (!arc) return NULL;
    uint8_t *out = NULL;
    Sarc s;
    if (sarc_open(&s, arc, n) == 0) {
        snprintf(path, sizeof path, "World/MapActor/%s.bch", a->model);
        const SarcFile *f = sarc_find(&s, path);
        if (f && (out = malloc(f->size))) {
            memcpy(out, f->data, f->size);
            *size = f->size;
        }
        sarc_close(&s);
    }
    free(arc);
    return out;
}

/* Cut a terrain model down to its area's square, in the private copy of its BCH bytes.
 * A terrain model reaches a few units past its square: the strip the game shows while it scrolls
 * to the neighbour (FieldLight25 +1.7, the desert FieldLight31 +6: its raised sand floor and
 * cliffs, which would cover the south of FieldLight24, an area it never scrolls to). Areas tile
 * the world exactly (field_areas.h), so with every neighbour cut to its square each place is
 * drawn by one neighbour only; the current area (the game's own model) keeps its strips.
 *
 * Decided per connected piece (triangles of one mesh joined by shared vertices):
 *  - small pieces (at most NT_PIECE_MAX units across: a tree, rock, fence, house) are kept or
 *    dropped WHOLE, by the centre of their box, so nothing standing on the edge is sliced;
 *  - large pieces (the ground sheets, the desert's plateau) are cut per triangle: a triangle stays
 *    when it overlaps the square at all (tri_overlaps_square), then every vertex of the piece
 *    past the square is moved onto its edge. The ground so ends exactly on the edge, a cliff
 *    wall that straddles it stands at the edge, and the neighbour on the other side does the
 *    same from its side: no gap, no overlap. (A first version kept a triangle by its centroid:
 *    where four areas meet, large triangles had their centroid outside the square of every
 *    model holding them and nobody drew that patch: the clear colour showed, and the desert's
 *    fan triangles ended in a slanted edge.) The texture of a moved triangle is squeezed by
 *    the few units it lost. Positions are written back in their own encoding, rounded inwards;
 *    skinned meshes are not moved.
 * A dropped triangle becomes degenerate (its three indices the same vertex: nothing is
 * rasterised), so the index lists, the culling boxes and every pointer of the file stay as they
 * are. The model is placed at the square's centre with no rotation (slot_load), so local x / z
 * are offsets from the centre. Triangle lists only (strips and fans would be kept whole).
 * native/assets/bch.c reads the file (a relocated copy; vertex and index data are not
 * relocated, so their offsets are those of `raw`). Returns the dropped triangles, -1 if the
 * file is not readable. */
#define NT_PIECE_MAX 8.0f
/* Does the triangle (x[i], z[i]) overlap the square |x| <= hx, |z| <= hz? Separating axes: the
 * square's two (the boxes), then each triangle edge's normal: the square is wholly on the far
 * side of the edge's line from the third vertex when its extent on the normal (+-r around 0)
 * stays past the line (d). */
static int tri_overlaps_square(const float *x, const float *z, float hx, float hz) {
    if (fmaxf(x[0], fmaxf(x[1], x[2])) < -hx || fminf(x[0], fminf(x[1], x[2])) > hx ||
        fmaxf(z[0], fmaxf(z[1], z[2])) < -hz || fminf(z[0], fminf(z[1], z[2])) > hz)
        return 0;
    for (int i = 0; i < 3; i++) {
        int j = (i + 1) % 3, k = (i + 2) % 3;
        float nx = z[j] - z[i], nz = x[i] - x[j];               /* normal of edge i-j */
        float d = nx * x[i] + nz * z[i], dk = nx * x[k] + nz * z[k];
        float r = fabsf(nx) * hx + fabsf(nz) * hz;
        if (dk >= d ? r < d : -r > d) return 0;                 /* third vertex on the > / < side */
    }
    return 1;
}
static uint32_t uf_find(uint32_t *p, uint32_t x) {
    while (p[x] != x) x = p[x] = p[p[x]];
    return x;
}
static int clip_to_square(uint8_t *raw, size_t n, const FieldArea *a, int *kept_out, int *other_out) {
    BchFile bf;
    memset(&bf, 0, sizeof bf);
    if (bch_load(&bf, raw, n) != 0) {
        fprintf(stderr, "neighbours: %s: %s\n", a->model, bf.error);
        bch_free(&bf);
        return -1;
    }
    int dropped = 0, kept = 0, other = 0;
    for (int mi = 0; mi < bf.model_count; mi++) {
        const BchModel *md = &bf.models[mi];
        float (*bone)[12] = calloc((size_t)md->bone_count + 1, sizeof *bone);
        if (!bone) break;
        bch_bone_world(md, bone);
        for (int k = 0; k < md->mesh_count; k++) {
            const BchMesh *m = &md->meshes[k];
            const BchAttrib *pa = bch_mesh_attr(m, BCH_ATTR_POSITION);
            uint32_t nv = m->vertex_count;
            if (!pa || !nv) continue;
            /* model-space x / z of every vertex (rigid sub-meshes: through their bone) */
            float *vx = malloc(nv * sizeof *vx), *vz = malloc(nv * sizeof *vz);
            uint32_t *par = malloc(nv * sizeof *par);
            float *bx0 = malloc(nv * 4 * sizeof *bx0);
            if (!vx || !vz || !par || !bx0) { free(vx); free(vz); free(par); free(bx0); continue; }
            int skinned = 0;
            for (uint32_t i = 0; i < nv; i++) {
                float p[4];
                bch_vertex_attr(m, pa, i, p);
                vx[i] = p[0] + m->position_offset[0];
                vz[i] = p[2] + m->position_offset[2];
                par[i] = i;
            }
            for (int si = 0; si < m->submesh_count; si++) {
                const BchSubMesh *sm = &m->submeshes[si];
                skinned |= sm->skinning != 0;
                if (sm->skinning == 2 && sm->bone_count && sm->bones[0] < md->bone_count) {
                    /* rigid: these vertices are in the bone's space (a vertex is used by one
                     * sub-mesh's bone in practice) */
                    const uint8_t *ix = raw + (sm->indices - bf.data);
                    const float *w = bone[sm->bones[0]];
                    for (uint32_t e = 0; e < sm->index_count; e++) {
                        uint32_t v = sm->index_16bit ? (uint32_t)(ix[2 * e] | ix[2 * e + 1] << 8) : ix[e];
                        if (v >= nv) continue;
                        float p[4];
                        bch_vertex_attr(m, pa, v, p);
                        for (int q = 0; q < 3; q++) p[q] += m->position_offset[q];
                        vx[v] = w[0] * p[0] + w[1] * p[1] + w[2] * p[2] + w[3];
                        vz[v] = w[8] * p[0] + w[9] * p[1] + w[10] * p[2] + w[11];
                    }
                }
            }
            /* connected pieces: union the three vertices of every triangle */
            for (int si = 0; si < m->submesh_count; si++) {
                const BchSubMesh *sm = &m->submeshes[si];
                if (sm->primitive != 0) continue;
                const uint8_t *ix = raw + (sm->indices - bf.data);
                for (uint32_t t = 0; t + 2 < sm->index_count; t += 3) {
                    uint32_t v[3];
                    for (int c = 0; c < 3; c++) {
                        uint32_t e = t + (uint32_t)c;
                        v[c] = sm->index_16bit ? (uint32_t)(ix[2 * e] | ix[2 * e + 1] << 8) : ix[e];
                        if (v[c] >= nv) v[c] = 0;
                    }
                    uint32_t r0 = uf_find(par, v[0]), r1 = uf_find(par, v[1]), r2 = uf_find(par, v[2]);
                    par[r1] = r0;
                    par[uf_find(par, r2)] = r0;
                }
            }
            /* each piece's x / z box, at its root: min x, max x, min z, max z */
            for (uint32_t i = 0; i < nv; i++) {
                bx0[4 * i] = bx0[4 * i + 2] = 1e30f;
                bx0[4 * i + 1] = bx0[4 * i + 3] = -1e30f;
            }
            for (uint32_t i = 0; i < nv; i++) {
                float *b = bx0 + 4 * uf_find(par, i);
                if (vx[i] < b[0]) b[0] = vx[i];
                if (vx[i] > b[1]) b[1] = vx[i];
                if (vz[i] < b[2]) b[2] = vz[i];
                if (vz[i] > b[3]) b[3] = vz[i];
            }
            uint8_t *big = calloc(nv, 1);   /* vertex of a large piece (cut per triangle) */
            for (int si = 0; big && si < m->submesh_count; si++) {
                const BchSubMesh *sm = &m->submeshes[si];
                if (sm->primitive != 0) { other++; continue; }   /* not a triangle list */
                uint8_t *ix = raw + (sm->indices - bf.data);
                for (uint32_t t = 0; t + 2 < sm->index_count; t += 3) {
                    uint32_t v[3];
                    for (int c = 0; c < 3; c++) {
                        uint32_t e = t + (uint32_t)c;
                        v[c] = sm->index_16bit ? (uint32_t)(ix[2 * e] | ix[2 * e + 1] << 8) : ix[e];
                        if (v[c] >= nv) v[c] = 0;
                    }
                    const float *b = bx0 + 4 * uf_find(par, v[0]);
                    float cx, cz;
                    if (b[1] - b[0] <= NT_PIECE_MAX && b[3] - b[2] <= NT_PIECE_MAX) {
                        cx = (b[0] + b[1]) / 2;                    /* small piece: as a whole */
                        cz = (b[2] + b[3]) / 2;
                    } else {                                       /* ground sheet: per triangle */
                        const float tx[3] = {vx[v[0]], vx[v[1]], vx[v[2]]}, tz[3] = {vz[v[0]], vz[v[1]], vz[v[2]]};
                        big[v[0]] = big[v[1]] = big[v[2]] = 1;
                        cx = cz = tri_overlaps_square(tx, tz, a->half_x, a->half_z) ? 0 : 1e30f;
                    }
                    if (cx >= -a->half_x && cx <= a->half_x && cz >= -a->half_z && cz <= a->half_z) {
                        kept++;
                        continue;
                    }
                    for (int c = 1; c < 3; c++) {   /* degenerate: all three = the first vertex */
                        uint32_t e = t + (uint32_t)c;
                        if (sm->index_16bit) { ix[2 * e] = (uint8_t)v[0]; ix[2 * e + 1] = (uint8_t)(v[0] >> 8); }
                        else ix[e] = (uint8_t)v[0];
                    }
                    dropped++;
                }
            }
            /* ground sheets: vertices past the square onto its edge */
            if (big && !pa->fixed && !skinned && m->vertices && pa->scale != 0) {
                uint8_t *vb = raw + (m->vertices - bf.data);
                for (uint32_t i = 0; i < nv; i++) {
                    if (!big[i]) continue;
                    float p[4];
                    bch_vertex_attr(m, pa, i, p);
                    const float lim[3] = {a->half_x, 0, a->half_z};
                    for (int c = 0; c < 3 && c < pa->components; c += 2) {
                        float w = p[c] + m->position_offset[c];
                        if (w >= -lim[c] && w <= lim[c]) continue;
                        float edge = (w > 0 ? lim[c] : -lim[c]) - m->position_offset[c];
                        float r = edge / pa->scale;
                        r = w > 0 ? floorf(r) : ceilf(r);          /* integer encodings: inside */
                        uint8_t *q = vb + (size_t)i * m->stride + pa->offset;
                        switch (pa->type) {
                        case BCH_TYPE_S8: ((int8_t *)q)[c] = (int8_t)r; break;
                        case BCH_TYPE_U8: q[c] = (uint8_t)r; break;
                        case BCH_TYPE_S16: { int16_t v16 = (int16_t)r; memcpy(q + 2 * c, &v16, 2); break; }
                        default: { float f = edge / pa->scale; memcpy(q + 4 * c, &f, 4); break; }
                        }
                    }
                }
            }
            free(big); free(vx); free(vz); free(par); free(bx0);
        }
        free(bone);
    }
    bch_free(&bf);
    *kept_out = kept;
    *other_out = other;
    return dropped;
}

static void *heap_mgr(void) { return GPTR_TO(void, data_00715210[0]); }

/* the game's own terrain model at an area's centre? (its scene model list) */
static int game_has_terrain_at(const FieldArea *a) {
    extern uint32_t data_0070B960[];
    char *scene = GPTR_TO(char, data_0070B960[0]);
    if (!scene) return 0;
    char *head = scene + SCENE_MODELS;               /* sead list: node {prev, next} */
    int guard = 0;
    for (char *n = RP(head, 4); n && n != head && guard < 100000; n = RP(n, 4), guard++) {
        char *m = n - 0x10;                          /* the model's node is at +0x10 */
        int ours = 0;
        for (int i = 0; i < NT_SLOTS; i++)
            if (g_slot[i].area >= 0 && GPTR_TO(char, g_slot[i].model) == m) ours = 1;
        if (ours || !(RF(m, M_FLAGS, uint32_t) & M_FLAG_LISTDRAW)) continue;
        float tx = RF(m, M_WORLD + 0x0C, float), tz = RF(m, M_WORLD + 0x2C, float);
        if (tx - a->x < SAME_CENTRE && a->x - tx < SAME_CENTRE &&
            tz - a->z < SAME_CENTRE && a->z - tz < SAME_CENTRE)
            return 1;
    }
    return 0;
}

static void slot_free(NtSlot *s, const char *why) {
    void *heap = GPTR_TO(void, s->heap);
    void *prev = func_0010983C(heap_mgr(), heap);
    if (s->model) {
        char *m = GPTR_TO(char, s->model);
        RVFN(vfn_self, m, 0)(m);                     /* ~Model (004D0A60) */
    }
    if (s->res) {
        char *r = GPTR_TO(char, s->res);
        RVFN(vfn_self, r, 0x0C)(r);                  /* BCH resource deleting destructor */
    }
    func_0010983C(heap_mgr(), prev);
    pmem_free(GPTR_TO(void, s->block));
    fprintf(stderr, "neighbours: f=%ld unload %s (%s)\n", g_plat_frames, field_areas[s->area].archive, why);
    memset(s, 0, sizeof *s);
    s->area = -1;
}

/* create area `ai`'s terrain model in slot s; 0 = ok */
/* At normal zoom preserve the overlap strip, including shoreline and
 * water triangles which span the seam. Zoomed-out tiles still need clipping. */
static int slot_cut(void) { return env_int("ALBW_NEIGHBOUR_CUT", albw_view_zoom() > 1.f) != 0; }

static int slot_load(NtSlot *s, int ai) {
    const FieldArea *a = &field_areas[ai];
    double t0 = now_ms();
    size_t n = 0;
    uint8_t *bch = read_terrain(a, &n);
    if (!bch) {
        fprintf(stderr, "neighbours: %s: cannot read World/MapActor/%s.bch from the ROM\n", a->archive, a->model);
        return -1;
    }
    int cut = slot_cut();
    int kept = 0, other = 0, dropped = cut ? clip_to_square(bch, n, a, &kept, &other) : 0;
    /* the heap: BCH bytes + their relocated tables, the resource and the model objects
     * (measured need about 1.3x the file; 2x + 1 MiB leaves room) */
    uint32_t size = (uint32_t)((n * 2 + 0x100000 + 0xFFFF) & ~0xFFFFu);
    void *block = pmem_alloc(size);
    route_safestr hn = route_safestr_make("NeighbourTerrain");
    void *heap = block ? func_0010CC7C(block, size, &hn, 0) : NULL;
    if (!heap) {
        fprintf(stderr, "neighbours: %s: no memory for a %u-byte heap\n", a->archive, size);
        if (block) pmem_free(block);
        free(bch);
        return -1;
    }
    s->area = ai;
    s->cut = cut;
    s->block = GPTR_OF(block);
    s->heap = GPTR_OF(heap);
    void *prev = func_0010983C(heap_mgr(), heap);

    uint8_t *data = func_0010CF28((uint32_t)n, heap, 0x80);
    char *res = data ? func_006893EC(NULL, heap, 4) : NULL;
    uint32_t model = 0;
    if (res) {
        memcpy(data, bch, n);
        s->res = GPTR_OF(res);
        RF(res, R_DATA, uint32_t) = GPTR_OF(data);
        RF(res, R_SIZE, uint32_t) = (uint32_t)n;
        RF(res, R_BUFSIZE, uint32_t) = (uint32_t)n;
        RF(res, R_FLAGS, uint32_t) &= ~1u;           /* the heap owns the buffer */
        RVFN(vfn_do_create, res, 0x18)(res, data, (uint32_t)n, heap);
        func_0023387C(res, heap);
        route_safestr mn = route_safestr_make(a->model);
        uint32_t mres = func_00533400(res, &mn);
        if (mres) {
            /* ModelCreateArg as MapField builds it (EU 004D1E74: sp+0x58 .. sp+0x94) */
            static const char empty[] = "";
            uint32_t arg[16];
            memset(arg, 0, sizeof arg);
            route_safestr e = route_safestr_make(empty);
            memcpy(&arg[0], &e, 8);                   /* +0x00 / +0x08 name strings (unused: */
            memcpy(&arg[2], &e, 8);                   /*   the resource is given)             */
            arg[4] = mres;                            /* +0x10 model resource */
            arg[6] = 1;                               /* +0x18 flags */
            arg[8] = arg[9] = arg[10] = arg[11] = GPTR_OF(heap); /* +0x20..+0x2C heaps */
            RF(arg, 0x38, uint8_t) = 1;
            RF(arg, 0x39, uint8_t) = 0xC4;
            model = func_002C2D00(arg);
        }
    }
    if (model) {
        char *m = GPTR_TO(char, model);
        s->model = model;
        RF(m, M_FLAGS, uint32_t) |= M_FLAG_MAPFIELD;
        float *l = (float *)(m + M_LOCAL);
        static const float id[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        memcpy(l, id, sizeof id);
        l[3] = a->x;
        l[11] = a->z;
        RF(m, M_FLAGS, uint32_t) |= M_FLAG_DIRTY;
        func_004CEAF0((int)model);
    }
    func_0010983C(heap_mgr(), prev);
    free(bch);
    if (!model) {
        fprintf(stderr, "neighbours: %s: %s failed\n", a->archive, res ? "model" : "resource");
        slot_free(s, "failed");
        return -1;
    }
    fprintf(stderr, "neighbours: f=%ld load %s (%s, %zu bytes, heap %u KiB) at %.0f %.0f, %d of %d triangles outside "
            "its %.0fx%.0f square cut%s in %.1f ms\n", g_plat_frames, a->archive, a->model, n, size >> 10, a->x, a->z,
            dropped, dropped + kept, 2 * a->half_x, 2 * a->half_z, other ? " (+ strips / fans kept whole)" : "", now_ms() - t0);
    return 0;
}

static void free_all(const char *why) {
    for (int i = 0; i < NT_SLOTS; i++)
        if (g_slot[i].area >= 0) slot_free(&g_slot[i], why);
}

/* ------------------------------------------------------------------ the frame hook */
typedef struct { int area; float d; } NtCand;
static int cand_cmp(const void *x, const void *y) {
    float a = ((const NtCand *)x)->d, b = ((const NtCand *)y)->d;
    return a < b ? -1 : a > b;
}

static FieldScroll g_scroll = {-1, -1, 0, 0};
#ifdef ALBW_ARM64_LAYOUT
#define FIELD_SCROLL_DEFAULT 1
#else
#define FIELD_SCROLL_DEFAULT 0
#endif

void albw_neighbour_terrain_frame(void) {
    char *sm = GPTR_TO(char, *(uint32_t *)data_00709DF8);
    float zoom = albw_view_zoom();
    const float *pp = albw_debug_player_pos();
    int course = sm ? RF(sm, SM_COURSE, int8_t) : -1;
    if (env_int("ALBW_NEIGHBOURS", 1) == 0 || !sm || !pp ||
        (course != COURSE_FIELD_LIGHT && course != COURSE_FIELD_DARK) || RF(sm, SM_PENDING, int8_t) != -1) {
        field_scroll_reset(&g_scroll);
        free_all(!sm || RF(sm, SM_PENDING, int8_t) != -1 ? "scene change" : "off");
        return;
    }
    int scene = RF(sm, SM_SCENE, int32_t);
    int prime = -1;
    if (zoom <= 1.0f && env_int("ALBW_FIELD_SCROLL", FIELD_SCROLL_DEFAULT))
        prime = field_scroll_update(&g_scroll, course, scene, pp[0], pp[2]);
    else
        field_scroll_reset(&g_scroll);
    if (zoom <= 1.0f && prime < 0 && g_scroll.outgoing < 0) {
        free_all("away from field edge");
        return;
    }
    int max = env_int("ALBW_NEIGHBOUR_MAX", 8);
    if (max > NT_SLOTS) max = NT_SLOTS;
    float reach = (float)env_int("ALBW_NEIGHBOUR_REACH", 16) * zoom;
    const char *only = getenv("ALBW_NEIGHBOUR_ONLY");   /* debug: this archive's area only */

    /* wanted: the other areas of this course whose square reaches into the view square around
     * Link (half size `reach`), nearest first, at most `max` */
    enum { N_AREAS = sizeof field_areas / sizeof *field_areas };
    NtCand c[N_AREAS];
    int nc = 0;
    for (int i = 0; i < N_AREAS; i++) {
        const FieldArea *a = &field_areas[i];
        if (zoom <= 1.0f) {
            if (i != prime && i != g_scroll.outgoing) continue;
        } else if (a->course != course || a->scene == scene) continue;
        if (only && *only) {   /* a list: "FieldLight25,FieldLight32" */
            const char *h = strstr(only, a->archive);
            size_t l = strlen(a->archive);
            if (!h || (h[l] && h[l] != ',')) continue;
        }
        float dx = a->x - pp[0], dz = a->z - pp[2];
        if (dx >= reach + a->half_x || -dx >= reach + a->half_x || dz >= reach + a->half_z || -dz >= reach + a->half_z)
            continue;
        c[nc].area = i;
        c[nc++].d = i == g_scroll.outgoing ? -1.f : dx * dx + dz * dz;
    }
    qsort(c, nc, sizeof *c, cand_cmp);
    int want[NT_SLOTS], nw = nc < max ? nc : max;
    for (int k = 0; k < nw; k++) want[k] = c[k].area;

    /* drop what is no longer wanted (another course, or out of reach), and what was clipped for
     * the other zoom (an unclipped strip kept into zoom-out overlaps the next area; a clipped one
     * kept into normal zoom loses its shoreline): the load below brings it back clipped right */
    int cut = slot_cut();
    for (int i = 0; i < NT_SLOTS; i++) {
        if (g_slot[i].area < 0) continue;
        int keep = 0;
        for (int k = 0; k < nw; k++) keep |= want[k] == g_slot[i].area;
        if (!keep) slot_free(&g_slot[i], "out of view");
        else if (g_slot[i].cut != cut) slot_free(&g_slot[i], "zoom changed the clipping");
    }

    /* Where the game draws an area itself. With the depth push (default, render/h3d.c), every
     * game model wins over the neighbours where both draw, so a neighbour is loaded and drawn
     * even where the game has a model at its centre: those are mostly the low-detail copies an
     * area carries of its neighbours (FieldLight12, the graveyard, has fld_o_13/15/1D_low at
     * FieldLight11 / 13 / 19), which reach only a few units into them - skipping those areas
     * left them blue past that (user, slot 2). Only with ALBW_NEIGHBOUR_DEPTH=0 (debug) is an
     * area the game draws skipped, and a loaded one hidden, to avoid two copies z-fighting. */
    const char *dv = getenv("ALBW_NEIGHBOUR_DEPTH");
    int depth_push = !dv || !*dv || atof(dv) > 0;
    for (int i = 0; i < NT_SLOTS; i++) {
        if (g_slot[i].area < 0) continue;
        int covered = !depth_push && game_has_terrain_at(&field_areas[g_slot[i].area]);
        char *m = GPTR_TO(char, g_slot[i].model);
        if (covered) RF(m, M_FLAGS, uint32_t) |= M_FLAG_HIDDEN;
        else RF(m, M_FLAGS, uint32_t) &= ~(uint32_t)M_FLAG_HIDDEN;
        g_slot[i].hidden = covered;
    }

    /* load the nearest wanted area that is neither loaded nor drawn by the game (one per frame) */
    for (int k = 0; k < nw; k++) {
        int loaded = 0, free_i = -1;
        for (int i = 0; i < NT_SLOTS; i++) {
            if (g_slot[i].area == want[k]) loaded = 1;
            if (g_slot[i].area < 0 && free_i < 0) free_i = i;
        }
        long wait = g_retry_at[want[k]] - g_plat_frames;   /* restored from a state, the frame */
        if (wait > 600) g_retry_at[want[k]] = 0, wait = 0;  /* counter is not: never > 10 s */
        if (loaded || free_i < 0 || wait > 0 || (!depth_push && game_has_terrain_at(&field_areas[want[k]])))
            continue;
        if (slot_load(&g_slot[free_i], want[k]) != 0)
            g_retry_at[want[k]] = g_plat_frames + 600;   /* failed: not again for 10 s */
        break;
    }

    if (env_int("ALBW_NEIGHBOUR_LOG", 0) >= 2 && g_plat_frames % 60 == 0) {
        /* every list-drawn (terrain) model of the scene with its world matrix (3x4 rows) */
        extern uint32_t data_0070B960[];
        char *scn = GPTR_TO(char, data_0070B960[0]);
        char *head = scn ? scn + SCENE_MODELS : NULL;
        for (char *nd = head ? RP(head, 4) : NULL; nd && nd != head; nd = RP(nd, 4)) {
            char *m = nd - 0x10;
            if (!(RF(m, M_FLAGS, uint32_t) & M_FLAG_LISTDRAW)) continue;
            const float *w = (const float *)(m + M_WORLD);
            int ours = -1;
            for (int i = 0; i < NT_SLOTS; i++)
                if (g_slot[i].area >= 0 && GPTR_TO(char, g_slot[i].model) == m) ours = g_slot[i].area;
            fprintf(stderr, "neighbours: f=%ld model %p flags %#x %s | %.2f %.2f %.2f %.2f | %.2f %.2f %.2f %.2f | %.2f %.2f %.2f %.2f\n",
                    g_plat_frames, (void *)m, RF(m, M_FLAGS, uint32_t), ours >= 0 ? field_areas[ours].archive : "game",
                    w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11]);
        }
    }
    if (env_int("ALBW_NEIGHBOUR_LOG", 0)) {
        char line[512];
        int o = snprintf(line, sizeof line, "neighbours: f=%ld zoom %.2f at %.1f %.1f scene %d want", g_plat_frames,
                         zoom, pp[0], pp[2], scene);
        for (int k = 0; k < nw && o < (int)sizeof line - 24; k++) o += snprintf(line + o, sizeof line - o, " %s", field_areas[want[k]].archive);
        o += snprintf(line + o, sizeof line - o, " | loaded");
        for (int i = 0; i < NT_SLOTS && o < (int)sizeof line - 24; i++)
            if (g_slot[i].area >= 0)
                o += snprintf(line + o, sizeof line - o, " %s%s", field_areas[g_slot[i].area].archive, g_slot[i].hidden ? "(hidden)" : "");
        fprintf(stderr, "%s\n", line);
    }
}
