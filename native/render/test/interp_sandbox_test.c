/* Headless sandbox-leak gate for the frame-interpolation replay (render/interp.c, render.c render_replay_*):
 * frame A is captured, B replays it (identity, alpha 1), C is the next canonical frame. The whole suite runs
 * three times (fork): against a strict desktop GL 3.3 core mock, against a GLES 3.2 mock (g_gl_es = 1: the vertex
 * / index streams mapped per upload) and against that GLES mock with GL_EXT_buffer_storage (g_mock_buffer_storage:
 * the streams mapped once, persistently - render.c ALBW_STREAM=persist, the default on Android). The persistent
 * stream's own cases (run_persist_suite) run in a fourth child.
 *
 * The mock GL is a small symbolic rasteriser: every texture / renderbuffer-like attachment has a content value
 * (real bytes for uploads, a hash of what was written for render targets), every draw has a digest of what it
 * would read (program + its uniform values, fixed-function state, bound textures' contents + parameters, the
 * vertices / indices it fetches through the bound VAO), and a blit / clear / draw updates its destination
 * content from those. GL object names never enter a content value, so runs that allocate different names
 * (B makes twins) still compare equal when they rendered the same thing.
 *
 *   1. B never writes (draw / clear / blit / upload) an object that exists outside the replay: live
 *      attachments are never writable in B; B draws only into twins, and its twin of the top display ends with
 *      exactly the canonical frame A's display content.
 *   2. B's fog / fragment-lighting LUTs and its presentation target are dedicated objects; every canonical
 *      texture (screens, surfaces, LUTs) has the same content after B as before.
 *   3. R.vbo_off / R.ibo_off, R.st, the deferred fills and the spec generations are unperturbed by B, and frame
 *      C after B is identical (every draw digest, every surface / display content) to C without B (fork).
 *   4. the exact closure prunes the bottom-screen-only pass; without seeding, a frame reading attachments from
 *      before the capture is rejected (UNCAPTURED_DEP); with seeding it replays exactly.
 *   5. invalidation / configuration generation bumps from another thread - during the capture, after the seal,
 *      in the middle of the replay - make the whole frame fall back (nothing partial is presented).
 *   6. canonical re-uploads / replaces a texture in its own object (never a new one); a retained frame sampling it
 *      becomes ineligible (TEX_MUTATED); replay-owned objects retire behind independent fences / the no-sync grace.
 *   7. ALBW_INTERP_PERF=1 telemetry counters and percentiles.
 *   8. the strict mock: GL_ELEMENT_ARRAY_BUFFER bound / specified with VAO 0 (desktop core), an FBO left with a
 *      read / draw buffer naming a missing attachment (incomplete), GL_COLOR_LOGIC_OP on GLES - all counted
 *      as violations that must stay 0; staging upload / FBO completeness failures fall back cleanly.
 *   9. C right after B with no render_frame_end and no state re-emitted; shared-depth row-offset transfers with
 *      their separate post-transfer clear node; read-only depth pruning; RTT self-feedback rejection.
 *  10. invalidation only when needed: in-submission DMAs / unchanged fog keys / identical LUT and blob
 *      registrations never reject a capture; a changed fog key / LUT / blob, an overlapping H3D forget do.
 *  11. texture pack: an oversized replacement keeps the entry's GL object; a same-content re-upload keeps
 *      the shown replacement (and the retained frame eligible); the post-scan-out race.
 *  12. a cube unit keeps its paired 2D binding; H3D draws replay the uploaded bytes (not mutated guest RAM);
 *      fragment-lighting rows replay from immutable copies.
 *  13. H3D model draws go through the real render/h3d.c extension (a decoded blob CALL in every game_frame, A, B
 *      and C alike): captured, in the closure and replayed (counted) - a rejected H3D capture fails the suite.
 *      Needs guest addresses below 4 GiB: always on Linux (64 / 32-bit), skipped on arm64 macOS.
 *  14. GL errors never produce INTERP_REPLAYED: a failed seed copy (capture or replay) or replayed blit falls
 *      back; a failed texture-pack upload keeps the entry's object and rejects a capture in progress.
 *  15. the graph: no depth dependency for a draw with depth and stencil tests off; sampling the attached depth
 *      texture is rejected even with depth writes masked; a frame's first cube draw captures the inherited 2D
 *      binding explicitly (or is rejected); H3D forgets overlap entries that start before the range; a LUT
 *      replacement racing the row upload; render_display_register bumps inside the render lock.
 *  16. a GL error of a captured CANONICAL command (the top transfer, a draw) fails the capture whoever drains it
 *      (another component through gl_err_drain, a seed copy's drain, the seal's): the window's sticky flag.
 *  17. a rejected texture bind (tp_drain, a new entry's first bind in tex_upload) or no texture name at all: the
 *      upload never lands in the unit's previous binding; inside a capture the error fails it.
 *  18. an enabled zero-size cube unit (samples an inherited cube map) is never captured.
 *  19. the physical GL state canonical commands inherit (every unit's bindings, framebuffers, masks, scissor...) is
 *      exactly restored after a seed snapshot and after a replay: the next canonical frame is identical (fork).
 *  20. a cube draw's paired render-target binding is a graph read (its twin is made) and never its own attachment.
 *  21. each replay-side GL error check on its own (seed copy, replayed blit, the end-of-replay check).
 *  22. every replay (run_b): no parameter of a non-replay texture written, no sampler left bound, the current generic
 *      vertex attribute values and every VAO the replay did not create (VAO 0 included) exactly as found.
 *  23. reviewer probes, each as a differential run (fork) where canonical output matters - draw trace, display /
 *      surface content, every texture entry's content + raw parameters and the name-normalised GL context state
 *      must be identical with and without the capture / replay: a program-binary save draining a rejected draw's
 *      error; glUnmapBuffer GL_FALSE (GLES: re-specified, capture failed); an index upload larger than the
 *      index stream (dropped without a GL error: capture failed); a rejected tp_drain bind after the seal;
 *      one texture on two units with different mip / filter requests; replay sampler state vs a canonical cube draw;
 *      no framebuffer name for the seeds (default framebuffer never touched); an inherited binding whose texture
 *      is re-uploaded (nothing bound is deleted); the cube-pair query's active-unit restore; a rejected block copy.
 *      The mock samples with the bound sampler object's state when there is one, else the texture's (effective
 *      level range, border colour only with CLAMP_TO_BORDER), cube maps included.
 *  24. closure re-check: a rejected first bind of every fresh name the interpolation paths bind (scan-out texture /
 *      framebuffer, staging buffer, replay VAO or no VAO name, H3D index buffer, combined framebuffer) writes
 *      nothing through what stays bound; a surface without a framebuffer never touches framebuffer 0 and is never
 *      captured; a foreign sampler bound at capture open or inside the capture: not captured; generic attribute
 *      values put back. No FBO attachment is ever re-pointed (g_reattach).
 *  25. closure re-check #2: an H3D draw dropped by a rejected first bind (index buffer, model VAO, vertex buffer) leaves
 *      the bound VAO as found (regular -> dropped H3D -> regular draw); a foreign sampler on the LUT units (4, 6);
 *      another GL user's timer query across a replay; every generic attribute value snapshotted before the replay's
 *      first draw (desktop: an enabled array's value is undefined after a draw); the canonical fog LUT's first bind;
 *      an incomplete combined framebuffer is never cached; a transfer to a display image without a framebuffer clears
 *      nothing, marks nothing shown and is made again; no write through texture 0 for an RTT surface without its
 *      texture; the ALBW_RENDER_DUMP readers never read framebuffer 0.
 *  26. issue #102, on the scan-out path: a shown display whose resized image gets no framebuffer is not shown any more;
 *      an incomplete display-image framebuffer keeps no name (the transfer into it is no copy and clears nothing).
 *  27. alpha admission: refused alphas (NaN, infinities, <= 0, > 1); paired vs snapped (no previous frame, ineligible
 *      previous, submission id gap, render_cfg_gen change, invalidation since the previous capture) with the reason
 *      counted; an invalidation between seal and replay falls back whole; alpha 0.5 output == alpha 1 output == A; C after
 *      a paired alpha 0.5 B is identical to C without B (fork, with test 3).
 *  28. retirement stamps: a frame keeps its stamp through the rotation to previous; a paired replay stamps the previous
 *      frame with its own fence, a snapped one does not.
 *  29. ALBW_INTERP_ALPHA's debug present (interp_present_take): handed to the composite once per present, 0 after a failed
 *      replay or another top buffer; screens[0..1] and canonical textures untouched; VERIFY compares first.
 *  30. model scope (Phase 1): a paired replay renders exactly a canonical frame drawn with interp_rigid's matrices for the
 *      tagged models' draws (regular, H3D extension, inherited across a repeated model) and exactly the current frame for
 *      everything else; mismatches snap with their reason (unmatched, count, collision, guard cut); orphan / stale tags,
 *      overlapping writes and other programs own nothing; the replay's uniform cache is keyed by the patch; C after a
 *      patched B is unchanged; tag ops are inert canonically, recorded only while interpolation is on, and pooled once.
 *  31. camera / NormMtx / effects / light scopes (Phase 1, Wave 2E): a paired replay renders exactly the current frame
 *      with interp_view's view for every paired camera instance (per target, by ordinal; the projection interpolated
 *      when it changed without a cut, the current one under ALBW_INTERP_PROJ=0), the
 *      matched camera's rotation in NormMtx (own / another / near / ambiguous / none), an effects draw's matched view
 *      and camera 0's eye delta, and world-recovered fragment lights (paired by pass, id, ordinal; world-hold for an
 *      unpaired or cut value; verbatim for a bit-identical one); count changes, cuts (a main-camera cut: the current
 *      frame exactly, E13) and snaps keep the current values with their reason counted; the replay's register and
 *      fragment-lighting caches are keyed by the patch; render_replay_draw refuses a malformed patch
 *      (INTERP_FB_PATCH); C after a patched B is unchanged; ALBW_INTERP_PERF_ALPHA replays without compositing.
 *  32. frame_rate 120's in-between pictures (Phase 2, interp_subframes_enable / interp_subframe_alpha): enabling turns
 *      interpolation (and its model tags) on when ALBW_INTERP did not; the schedule alone decides the present's replay
 *      (0: none, ALBW_INTERP_ALPHA ignored meanwhile, alpha 1 counts as none); only a paired replay is handed to the
 *      composite (a snapped one: the canonical picture alone, counted); VERIFY compares first; disabling turns it off
 *      again and drops the retained frames - not when ALBW_INTERP had turned it on.
 */
#define _GNU_SOURCE
#include "../render.h"
#include "../texpack.h"
#include "../fraglight.h"
#include "../h3d.h"
#include "../interp.h"
#include "../interp_math.h"
#include "../prog_cache.h"
#include "../../platform/gl.h"

#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_failures;
#define CHECK(cond)                                                                           \
    do {                                                                                      \
        if (!(cond)) {                                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                   \
            g_failures++;                                                                     \
        }                                                                                     \
    } while (0)

/* ================================================================== hashing */

static uint64_t h_mix(uint64_t h, uint64_t v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    h *= 0xFF51AFD7ED558CCDull;
    return h ^ (h >> 29);
}
static uint64_t h_bytes(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = p;
    uint64_t f = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) f = (f ^ b[i]) * 0x100000001b3ull;
    return h_mix(h_mix(h, f), n);
}
static uint64_t h_f(uint64_t h, float f) { uint32_t u; memcpy(&u, &f, 4); return h_mix(h, u); }

/* ================================================================== mock GL objects */

#define MAXN 65536
/* sampler state, raw (texture objects and sampler objects alike), GL defaults from mpar_init */
typedef struct { GLint min, mag, ws, wt; float minlod, maxlod, lb, bc[4]; } MPar;
static void mpar_init(MPar *p) {
    memset(p, 0, sizeof *p);
    p->min = 0x2702; p->mag = 0x2601; p->ws = p->wt = 0x2901; p->minlod = -1000; p->maxlod = 1000;
}
typedef struct {
    int alive, replay;       /* created while render_replaying() */
    int w, h;
    uint8_t *px; size_t pxn; /* real level-0 bytes (uploads), else NULL */
    uint64_t sym;            /* symbolic content when px == NULL */
    uint64_t mip;            /* other levels / faces */
    MPar p;                  /* sampler parameters */
    GLint base, maxlev, swz; /* texture-only state: BASE_LEVEL, MAX_LEVEL, SWIZZLE_A */
    int deleted;
    int bound_once;          /* bound at least once (a fresh name's first bind is the rejectable one) */
} MTex;
typedef struct { int alive, replay; GLuint color, depth; int draw_none, read_none; int bound_once; int incomplete; } MFbo;
typedef struct {
    int alive, replay; uint8_t *b; size_t n; int bound_once;
    int immutable;   /* glBufferStorageEXT: the store cannot be re-specified (glBufferData: GL_INVALID_OPERATION) */
    int pmap;        /* mapped persistently: the pointer handed out is b itself */
} MBuf;
typedef struct {
    int en[16]; GLuint buf[16]; size_t off[16]; GLsizei stride[16]; GLint cnt[16]; GLenum type[16];
    GLuint ebo;
    int alive, replay, bound_once;   /* (not part of what a draw fetches: vao_hash covers en..ebo) */
} MVao;
typedef struct { uint64_t u[32]; int set[32]; GLint fog0; GLint tc[4]; int noattr, unit0_only; } MProg;   /* tc: texcfg as
   uploaded; noattr: its vertex shader declares no inputs (render.c's SCAN_VS: gl_VertexID) - a draw fetches no array;
   unit0_only: its fragment shader's one sampler is unit 0's 2D texture (SCAN_FS: `img`) - nothing else bound is read */

static MTex *g_tex;
static MFbo *g_fbo;
static MBuf *g_buf;
static MVao *g_vao;
static MProg *g_prog;    /* by program id - 50000 */
static GLuint g_next_id = 10, g_next_prog = 50000;
static int g_fence_signaled = 1;
static uintptr_t g_fence_upto;     /* fences with id <= this have signalled (independent signalling) */
static unsigned g_fences;
/* strict-profile accounting: every one of these must stay 0 */
static unsigned g_core_violations; /* GL_ELEMENT_ARRAY_BUFFER bound / specified with VAO 0 (desktop core) */
static unsigned g_es_violations;   /* GL_COLOR_LOGIC_OP on OpenGL ES */
static unsigned g_incomplete;      /* glCheckFramebufferStatus that is not COMPLETE */
/* fault injection */
static int g_inject_upload_oom;    /* next glBuffer(Sub)Data on GL_COPY_WRITE_BUFFER: GL_OUT_OF_MEMORY */
static int g_inject_fbo_incomplete;   /* FBOs created while replaying report incomplete */
static int g_inject_teximage_oom;  /* next level-0 glTexImage2D with data: GL_OUT_OF_MEMORY, nothing specified */
static int g_inject_blit_err;      /* next glBlitFramebuffer: GL_INVALID_OPERATION, nothing copied */
static int g_inject_draw_err;      /* n: the n-th glDraw* from now: GL_INVALID_OPERATION, nothing drawn */
static int g_inject_gentex_zero;   /* n: the next n glGenTextures: no names (0) and GL_OUT_OF_MEMORY */
static GLuint g_inject_bind_reject;   /* next glBindTexture of this name: GL_INVALID_OPERATION, binding unchanged */
static int g_inject_genfbo_zero;   /* while set: glGenFramebuffers gives no names (0) and GL_OUT_OF_MEMORY */
static unsigned g_genfbo_zero_hits;
static unsigned g_default_fb_touch;   /* read / draw buffer / clear state of the default framebuffer touched */
static uint64_t g_last_eff0;   /* the last draw: what unit 0 sampled with (texture parameters or sampler) */
static unsigned g_canon_bound_deletes;   /* a non-replay texture deleted while still bound on some unit */
static GLenum g_gl_error;
/* review #4 injections */
static int g_inject_bind_reject_next;   /* the next generated texture name: its first bind is rejected */
static int g_inject_fresh_bind_unit;    /* u + 1: the next first bind of a fresh texture name on unit u is rejected */
static int g_inject_fresh_fbo_bind = -1;   /* k >= 0: skip k first binds of fresh FBO names, reject the next one */
static int g_inject_genbuf_zero;        /* next glGenBuffers: no name (0) and GL_OUT_OF_MEMORY */
static int g_inject_fence_err;          /* next glFenceSync: no sync object and GL_OUT_OF_MEMORY */
static int g_inject_gensamp_err;        /* next glGenSamplers: names given, GL_OUT_OF_MEMORY raised */
static unsigned g_copy_write_specs;   /* glBuffer(Sub)Data through GL_COPY_WRITE_BUFFER (not VAO state) */
/* closure re-check injections */
static int g_inject_fresh_cw_bind;      /* the next first bind of a fresh buffer name to GL_COPY_WRITE_BUFFER: rejected */
static int g_inject_genvao_zero;        /* next glGenVertexArrays: no name (0) and GL_OUT_OF_MEMORY */
static int g_inject_fresh_vao_bind;     /* the next first bind of a fresh VAO name: GL_INVALID_OPERATION, unchanged */
/* closure re-check #2 injections */
static int g_inject_fresh_ab_bind;      /* the next first bind of a fresh buffer name to GL_ARRAY_BUFFER: rejected */
static int g_inject_canon_incomplete = -1;   /* k >= 0: skip k status checks of non-replay FBOs, report the next incomplete */
static int g_inject_incomplete_color_w;   /* w > 0: report the next non-replay FBO whose colour texture is w wide incomplete */
static GLuint g_injected_incomplete;   /* ... the FBO it was reported for */
static unsigned g_tex0_writes;   /* parameter / image writes through texture 0 (the default texture) */
static unsigned g_reattach;   /* an FBO attachment re-pointed at another texture (the renderer attaches once per FBO) */
static GLint g_max_tex = 64;       /* GL_MAX_TEXTURE_SIZE */

static struct {
    GLuint draw_fbo, read_fbo, prog, vao, array_buf, copy_write_buf;
    int unit;
    GLuint t2d[8], tcube[8], samp[8];
    float ga[16][4];
    int cap_blend, cap_logic, cap_depth, cap_stencil, cap_cull, cap_po, cap_scissor;
    GLint vp[4], sc[4];
    GLenum depth_func; int depth_mask; int cmask;
    GLenum bf[4], beq[2]; float bcol[4]; GLenum logic;
    GLenum sfunc; GLint sref; GLuint smask, swrite; GLenum sop[3];
    GLenum cull, front; float po_factor, po_units; double dr[2];
} G;

/* the mock's GL context state, the current generic attribute values (ga) included: the replay puts back the ones it
   set (render_replay_end), as it does every binding */
typedef __typeof__(G) GState;
static void gstate_get(GState *out) { memcpy(out, &G, sizeof G); }
static int gstate_eq(const GState *a, const GState *b) { return !memcmp(a, b, sizeof *a); }

/* B accounting */
static unsigned g_live_writes, g_replay_writes, g_b_draws, g_draws;
static uint64_t g_draw_trace;    /* sequence hash of every draw (digest + destination) */
static uint64_t g_canon_trace;   /* the same, canonical draws only (not render_replaying) */
static unsigned g_canon_draws;
static unsigned g_canon_zs_draws, g_replay_zs_draws;   /* draws into a framebuffer with a depth / stencil attachment */
static GLuint g_replay_zs_tex;       /* the depth / stencil attachment of the last replay draw that had one (0 none) */
static unsigned g_replay_live_atts;  /* replay draws into a framebuffer with a canonical (not replay-made) attachment */

static int in_replay(void) { return render_replaying(); }

static GLuint new_name(void) {
    GLuint n = g_next_id++;
    if (n >= MAXN) { fprintf(stderr, "mock: out of names\n"); abort(); }
    return n;
}
static uint64_t tex_content(GLuint t) {
    if (!t || t >= MAXN || !g_tex[t].alive) return 0x5EED;
    const MTex *m = &g_tex[t];
    uint64_t base = m->px ? h_bytes(1, m->px, m->pxn) : m->sym;
    return h_mix(h_mix(base, m->mip), (uint64_t)m->w << 32 | (uint32_t)m->h);
}
typedef struct { int alive, replay; MPar p; } MSamp;
static MSamp g_samp[256];
static unsigned g_nsamp = 1;
static uint64_t par_hash(uint64_t h, const MPar *p) { return h_bytes(h, p, sizeof *p); }
static uint64_t tex_obj_params(GLuint t) {   /* raw object state: what a later canonical draw inherits */
    if (!t || t >= MAXN || !g_tex[t].alive) return 0;
    const MTex *m = &g_tex[t];
    return h_mix(h_mix(h_mix(par_hash(7, &m->p), (uint64_t)m->base), (uint64_t)m->maxlev), (uint64_t)m->swz);
}
/* what a draw sampling texture t on `unit` really samples with (GL 3.3 / ES 3.0 §8.14-8.17): the unit's sampler
   object's state when one is bound, else the texture's; base / max level and swizzle always the texture's. The sampled
   level range is [base, min(MAX_LEVEL, base + ceil(MAX_LOD))] for a mipmapped min filter (a linear blend at an integral
   LOD gives the level above weight 0), the base level alone otherwise; border colour only with CLAMP_TO_BORDER */
static uint64_t tex_eff_params(GLuint t, int unit) {
    if (!t || t >= MAXN || !g_tex[t].alive) return 0;
    const MTex *m = &g_tex[t];
    GLuint sm = unit >= 0 && unit < 8 ? G.samp[unit] : 0;
    const MPar *p = sm && sm < 256 && g_samp[sm].alive ? &g_samp[sm].p : &m->p;
    uint64_t h = h_mix(h_mix(h_mix(h_mix(11, (uint64_t)p->min), (uint64_t)p->mag), (uint64_t)p->ws), (uint64_t)p->wt);
    if (p->ws == 0x812D || p->wt == 0x812D) h = h_bytes(h, p->bc, sizeof p->bc);
    h = h_mix(h_f(h, g_gl_es ? 0.0f : p->lb), (uint64_t)m->swz);
    int mip = p->min != 0x2600 && p->min != 0x2601;
    if (mip) {
        int ml = (int)(p->maxlod >= 1000 ? 1000 : (p->maxlod < 0 ? 0 : p->maxlod + 0.999f));
        int top = m->base + ml < m->maxlev ? m->base + ml : m->maxlev;
        h = h_f(h_mix(h_mix(h, (uint64_t)m->base), (uint64_t)top), p->minlod);
    } else {
        h = h_mix(h, (uint64_t)m->base);
    }
    return h;
}
static void note_write_tex(GLuint t) {
    if (!t || t >= MAXN) return;
    if (in_replay()) {
        if (g_tex[t].replay) g_replay_writes++;
        else g_live_writes++;
    }
}
static void tex_set_sym(GLuint t, uint64_t v) {
    if (!t || t >= MAXN || !g_tex[t].alive) return;
    note_write_tex(t);
    free(g_tex[t].px);
    g_tex[t].px = NULL;
    g_tex[t].pxn = 0;
    g_tex[t].sym = v;
    g_tex[t].mip = 0;
}
static void tex_copy(GLuint dst, GLuint src) {
    if (!dst || dst >= MAXN || !g_tex[dst].alive) return;
    note_write_tex(dst);
    MTex *d = &g_tex[dst];
    const MTex *s = &g_tex[src];
    free(d->px);
    d->px = NULL; d->pxn = 0;
    if (s->px) { d->px = malloc(s->pxn); memcpy(d->px, s->px, s->pxn); d->pxn = s->pxn; }
    d->sym = s->sym;
    d->mip = s->mip;
}
static GLuint bound_tex(GLenum target) {
    if (target == 0x8513 || (target >= 0x8515 && target <= 0x851A)) return G.tcube[G.unit & 7];
    return G.t2d[G.unit & 7];
}

/* ================================================================== mock GL entry points */

int g_gl_es = 0;
int g_gl_err_window;
unsigned g_gl_err_seen;
#define U(x) (void)(x)

static void mk_glClear(GLbitfield m) { U(m); }
static void mk_glFlush(void) {}
static uint64_t tex_content(GLuint t);
static int g_inject_read_err;   /* the next glReadPixels is rejected (GL_INVALID_OPERATION) */
static int g_inject_read_skip;  /* ... after this many more reads succeed (0: the very next one) */
static unsigned g_read_pixels;  /* glReadPixels calls (a synchronous readback: the producer probes' only ones) */
static void mk_glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum t, void *p) {
    U(x); U(y);
    g_read_pixels++;
    if (g_inject_read_err && g_inject_read_skip > 0) g_inject_read_skip--;
    else if (g_inject_read_err) { g_inject_read_err = 0; g_gl_error = 0x0502; return; }
    if (!G.read_fbo) g_default_fb_touch++;   /* the window's framebuffer read */
    /* RGBA8 reads of an FBO: every pixel carries the colour attachment's content digest (the producer's verify
       readback compares a replayed image with the canonical one through this) */
    if (p && G.read_fbo && G.read_fbo < MAXN && f == 0x1908 && t == 0x1401 && w > 0 && h > 0) {
        uint64_t c = tex_content(g_fbo[G.read_fbo].color);
        for (size_t i = 0, n = (size_t)w * (size_t)h * 4; i < n; i++) ((uint8_t *)p)[i] = (uint8_t)(c >> (8 * (i % 8)));
    }
}
static void mk_glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a) { U(r); U(g); U(b); U(a); }
static void mk_glViewport(GLint x, GLint y, GLsizei w, GLsizei h) { G.vp[0] = x; G.vp[1] = y; G.vp[2] = w; G.vp[3] = h; }
static void mk_glScissor(GLint x, GLint y, GLsizei w, GLsizei h) { G.sc[0] = x; G.sc[1] = y; G.sc[2] = w; G.sc[3] = h; }
static void set_cap(GLenum cap, int on) {
    switch (cap) {
    case 0x0BE2: G.cap_blend = on; break;
    case 0x0BF2: G.cap_logic = on; break;
    case 0x0B71: G.cap_depth = on; break;
    case 0x0B90: G.cap_stencil = on; break;
    case 0x0B44: G.cap_cull = on; break;
    case 0x8037: G.cap_po = on; break;
    case 0x0C11: G.cap_scissor = on; break;
    default: break;
    }
}
static void es_cap_check(GLenum c) { if (g_gl_es && c == 0x0BF2) g_es_violations++; }   /* no logic op in ES */
static void mk_glEnable(GLenum c) { es_cap_check(c); set_cap(c, 1); }
static void mk_glDisable(GLenum c) { es_cap_check(c); set_cap(c, 0); }
static void mk_glBlendFunc(GLenum s, GLenum d) { G.bf[0] = G.bf[2] = s; G.bf[1] = G.bf[3] = d; }
static void mk_glDepthFunc(GLenum f) { G.depth_func = f; }
static void mk_glDepthMask(GLboolean m) { G.depth_mask = m; }
static const GLubyte *mk_glGetString(GLenum n) { U(n); return (const GLubyte *)"3.3.0 Mock"; }
static GLenum mk_glGetError(void) { GLenum e = g_gl_error; g_gl_error = 0; return e; }
static int g_mock_buffer_storage;   /* the mock exports GL_EXT_buffer_storage (glBufferStorageEXT, persistent maps) */
static const GLubyte *mk_GetStringi(GLenum n, GLuint i) {
    return g_mock_buffer_storage && n == 0x1F03 && i == 0 ? (const GLubyte *)"GL_EXT_buffer_storage" : NULL;
}
static int g_force_tex2d_query_zero;   /* revert probe: GL_TEXTURE_BINDING_2D always answers 0 */
static void mk_glGetIntegerv(GLenum p, GLint *v) {
    if (!v) return;
    switch (p) {
    case 0x0D33: *v = g_max_tex; break;
    case 0x821D: *v = g_mock_buffer_storage ? 1 : 0; break;   /* GL_NUM_EXTENSIONS */
    case 0x84E0: *v = (GLint)(0x84C0 + G.unit); break;
    case 0x8069: *v = g_force_tex2d_query_zero ? 0 : (GLint)G.t2d[G.unit & 7]; break;
    case 0x8514: *v = (GLint)G.tcube[G.unit & 7]; break;
    case 0x8919: *v = (GLint)G.samp[G.unit & 7]; break;
    case 0x8CA6: *v = (GLint)G.draw_fbo; break;
    case 0x8CAA: *v = (GLint)G.read_fbo; break;
    case 0x85B5: *v = (GLint)G.vao; break;
    case 0x8894: *v = (GLint)G.array_buf; break;
    case 0x8F37: *v = (GLint)G.copy_write_buf; break;
    case 0x8B8D: *v = (GLint)G.prog; break;
    case 0x0BA2: memcpy(v, G.vp, sizeof G.vp); break;
    case 0x0C10: memcpy(v, G.sc, sizeof G.sc); break;
    case 0x0B98: *v = (GLint)G.swrite; break;
    case 0x0B92: *v = (GLint)G.sfunc; break;
    case 0x0B97: *v = G.sref; break;
    case 0x0B93: *v = (GLint)G.smask; break;
    case 0x0B94: case 0x0B95: case 0x0B96: *v = (GLint)G.sop[p - 0x0B94]; break;
    case 0x80C9: *v = (GLint)G.bf[0]; break;
    case 0x80C8: *v = (GLint)G.bf[1]; break;
    case 0x80CB: *v = (GLint)G.bf[2]; break;
    case 0x80CA: *v = (GLint)G.bf[3]; break;
    case 0x8009: *v = (GLint)G.beq[0]; break;
    case 0x883D: *v = (GLint)G.beq[1]; break;
    case 0x0B74: *v = (GLint)G.depth_func; break;
    case 0x0B45: *v = (GLint)G.cull; break;
    case 0x0B46: *v = (GLint)G.front; break;
    case 0x0BF0: *v = (GLint)G.logic; break;
    default: *v = 0; break;
    }
}
static void mk_glPixelStorei(GLenum p, GLint v) { U(p); U(v); }
static void mk_glGenTextures(GLsizei n, GLuint *ids) {
    if (g_inject_gentex_zero) {
        g_inject_gentex_zero--;
        for (GLsizei i = 0; i < n; i++) ids[i] = 0;
        g_gl_error = 0x0505;
        return;
    }
    for (GLsizei i = 0; i < n; i++) {
        GLuint t = new_name();
        memset(&g_tex[t], 0, sizeof g_tex[t]);
        g_tex[t].alive = 1;
        g_tex[t].replay = in_replay();
        g_tex[t].sym = 0xDEAD0000;   /* undefined storage: the same in every run */
        mpar_init(&g_tex[t].p);
        g_tex[t].maxlev = 1000;
        g_tex[t].swz = 0x1906;
        ids[i] = t;
        if (g_inject_bind_reject_next) { g_inject_bind_reject_next = 0; g_inject_bind_reject = t; }
    }
}
static void mk_glDeleteTextures(GLsizei n, const GLuint *ids) {
    for (GLsizei i = 0; i < n; i++) {
        GLuint t = ids[i];
        if (!t || t >= MAXN) continue;
        for (int u = 0; u < 8; u++)
            if (g_tex[t].alive && !g_tex[t].replay && (G.t2d[u] == t || G.tcube[u] == t)) g_canon_bound_deletes++;
        free(g_tex[t].px);
        g_tex[t].px = NULL;
        g_tex[t].alive = 0;
        g_tex[t].deleted = 1;
        for (int u = 0; u < 8; u++) { if (G.t2d[u] == t) G.t2d[u] = 0; if (G.tcube[u] == t) G.tcube[u] = 0; }
    }
}
static void mk_glBindTexture(GLenum target, GLuint t) {
    if (g_inject_bind_reject && t == g_inject_bind_reject) { g_inject_bind_reject = 0; g_gl_error = 0x0502; return; }
    if (g_inject_fresh_bind_unit && t && t < MAXN && !g_tex[t].bound_once && G.unit == g_inject_fresh_bind_unit - 1) {
        g_inject_fresh_bind_unit = 0;
        g_gl_error = 0x0502;
        return;
    }
    if (t && t < MAXN) g_tex[t].bound_once = 1;
    if (target == 0x0DE1) G.t2d[G.unit & 7] = t;
    else if (target == 0x8513) G.tcube[G.unit & 7] = t;
}
static void mk_glActiveTexture(GLenum u) { G.unit = (int)(u - 0x84C0); }
static int fmt_bpp(GLenum fmt, GLenum ty) {
    if (ty == GL_UNSIGNED_BYTE && fmt == 0x1908) return 4;
    if (ty == GL_FLOAT && fmt == 0x8227) return 8;    /* RG */
    if (ty == GL_FLOAT && fmt == 0x1908) return 16;
    return 0;
}
static void mk_glTexImage2D(GLenum t, GLint l, GLint ifmt, GLsizei w, GLsizei h, GLint b, GLenum fmt, GLenum ty, const void *p) {
    U(b);
    GLuint tex = bound_tex(t);
    if (!tex) g_tex0_writes++;
    if (!tex || tex >= MAXN || !g_tex[tex].alive) return;
    if (g_inject_teximage_oom && l == 0 && p) { g_inject_teximage_oom = 0; g_gl_error = 0x0505; return; }
    note_write_tex(tex);
    MTex *m = &g_tex[tex];
    int bpp = fmt_bpp(fmt, ty);
    if (l == 0 && (t == 0x0DE1 || t == 0x8515)) {
        m->w = w; m->h = h;
        free(m->px); m->px = NULL; m->pxn = 0;
        m->mip = 0;
        if (p && bpp) {
            m->pxn = (size_t)w * (size_t)h * (size_t)bpp;
            m->px = malloc(m->pxn);
            memcpy(m->px, p, m->pxn);
        } else {
            m->sym = h_mix(h_mix(0xA110C, (uint64_t)ifmt), p ? 1 : 0);
        }
    } else {
        uint64_t d = p && bpp ? h_bytes(0, p, (size_t)w * (size_t)h * (size_t)bpp) : 0;
        m->mip = h_mix(h_mix(h_mix(m->mip, (uint64_t)t), (uint64_t)l), d);
    }
}
static void mk_glTexSubImage2D(GLenum t, GLint l, GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLenum ty, const void *p) {
    GLuint tex = bound_tex(t);
    if (!tex || tex >= MAXN || !g_tex[tex].alive || !p) return;
    note_write_tex(tex);
    MTex *m = &g_tex[tex];
    int bpp = fmt_bpp(fmt, ty);
    if (l == 0 && m->px && bpp && x >= 0 && y >= 0 && x + w <= m->w && y + h <= m->h &&
        m->pxn == (size_t)m->w * (size_t)m->h * (size_t)bpp) {
        for (int r = 0; r < h; r++)
            memcpy(m->px + ((size_t)(y + r) * (size_t)m->w + (size_t)x) * (size_t)bpp,
                   (const uint8_t *)p + (size_t)r * (size_t)w * (size_t)bpp, (size_t)w * (size_t)bpp);
    } else if (l == 0 && !m->px && bpp && x == 0 && y >= 0 && w == m->w && y + h <= m->h) {
        /* rows into undefined storage (LUT textures): become real bytes, zero elsewhere */
        m->pxn = (size_t)m->w * (size_t)m->h * (size_t)bpp;
        m->px = calloc(1, m->pxn);
        memcpy(m->px + (size_t)y * (size_t)m->w * (size_t)bpp, p, (size_t)w * (size_t)h * (size_t)bpp);
    } else {
        m->sym = h_mix(h_mix(m->sym, (uint64_t)x << 32 | (uint32_t)y), h_bytes(0, p, bpp ? (size_t)w * (size_t)h * (size_t)bpp : 4));
    }
}
static void par_set(MPar *p, GLint *base, GLint *maxlev, GLint *swz, GLenum pn, const GLfloat *f, GLint iv) {
    float v = f ? f[0] : (float)iv;
    switch (pn) {
    case 0x2801: p->min = (GLint)v; break;
    case 0x2800: p->mag = (GLint)v; break;
    case 0x2802: p->ws = (GLint)v; break;
    case 0x2803: p->wt = (GLint)v; break;
    case 0x813A: p->minlod = v; break;
    case 0x813B: p->maxlod = v; break;
    case 0x8501: p->lb = v; break;
    case 0x1004: if (f) memcpy(p->bc, f, sizeof p->bc); break;
    case 0x813C: if (base) *base = (GLint)v; break;
    case 0x813D: if (maxlev) *maxlev = (GLint)v; break;
    case 0x8E45: if (swz) *swz = (GLint)v; break;
    default: break;
    }
}
static unsigned g_live_param_writes;   /* texture parameters written while replaying (render_replaying) */
static void tex_param(GLenum t, GLenum pn, const GLfloat *f, GLint iv) {
    GLuint tex = bound_tex(t);
    if (!tex) g_tex0_writes++;
    if (!tex || tex >= MAXN || !g_tex[tex].alive) return;
    if (in_replay() && !g_tex[tex].replay) g_live_param_writes++;
    MTex *m = &g_tex[tex];
    par_set(&m->p, &m->base, &m->maxlev, &m->swz, pn, f, iv);
}
static void mk_glTexParameteri(GLenum t, GLenum p, GLint v) { tex_param(t, p, NULL, v); }
static void mk_glTexParameterf(GLenum t, GLenum p, GLfloat v) { tex_param(t, p, &v, 0); }
static void mk_glTexParameterfv(GLenum t, GLenum p, const GLfloat *v) { tex_param(t, p, v, 0); }
static void mk_GetTexParameteriv(GLenum t, GLenum pn, GLint *v) {
    GLuint tex = bound_tex(t);
    if (!v || !tex || tex >= MAXN || !g_tex[tex].alive) return;
    if (pn == 0x813C) *v = g_tex[tex].base;
    else if (pn == 0x813D) *v = g_tex[tex].maxlev;
}
/* sampler objects (GL 3.3 / ES 3.0) */
static void mk_GenSamplers(GLsizei n, GLuint *ids) {
    if (g_inject_gensamp_err) { g_inject_gensamp_err = 0; g_gl_error = 0x0505; }
    for (GLsizei i = 0; i < n; i++) {
        GLuint sm = g_nsamp < 256 ? g_nsamp++ : 0;
        if (sm) { g_samp[sm].alive = 1; g_samp[sm].replay = in_replay(); mpar_init(&g_samp[sm].p); }
        ids[i] = sm;
    }
}
static void mk_BindSampler(GLuint unit, GLuint sm) { if (unit < 8) G.samp[unit] = sm; }
static void mk_SamplerParameteri(GLuint sm, GLenum pn, GLint v) { if (sm && sm < 256) par_set(&g_samp[sm].p, NULL, NULL, NULL, pn, NULL, v); }
static void mk_SamplerParameterf(GLuint sm, GLenum pn, GLfloat v) { if (sm && sm < 256) par_set(&g_samp[sm].p, NULL, NULL, NULL, pn, &v, 0); }
static void mk_SamplerParameterfv(GLuint sm, GLenum pn, const GLfloat *v) { if (sm && sm < 256) par_set(&g_samp[sm].p, NULL, NULL, NULL, pn, v, 0); }
static void mk_glGenBuffers(GLsizei n, GLuint *ids) {
    if (g_inject_genbuf_zero) {
        g_inject_genbuf_zero = 0;
        for (GLsizei i = 0; i < n; i++) ids[i] = 0;
        g_gl_error = 0x0505;
        return;
    }
    for (GLsizei i = 0; i < n; i++) {
        GLuint b = new_name();
        memset(&g_buf[b], 0, sizeof g_buf[b]);
        g_buf[b].alive = 1;
        g_buf[b].replay = in_replay();
        ids[i] = b;
    }
}
static void ps_forget_buf(GLuint b);
static void mk_glDeleteBuffers(GLsizei n, const GLuint *ids) {
    for (GLsizei i = 0; i < n; i++)
        if (ids[i] && ids[i] < MAXN) {
            ps_forget_buf(ids[i]);   /* GL keeps a deleted buffer's store until the draws reading it are done */
            free(g_buf[ids[i]].b); g_buf[ids[i]].b = NULL; g_buf[ids[i]].alive = 0; g_buf[ids[i]].immutable = g_buf[ids[i]].pmap = 0;
        }
}
/* GL_ELEMENT_ARRAY_BUFFER is VAO state: desktop GL 3.3 core has no default VAO (an error with VAO 0); GLES has
   one (VAO 0 is a real object there) */
static GLuint *buf_binding(GLenum t) {
    if (t == 0x8892) return &G.array_buf;
    if (t == 0x8F37) return &G.copy_write_buf;
    if (t == GL_ELEMENT_ARRAY_BUFFER) {
        if (!G.vao && !g_gl_es) { g_core_violations++; return NULL; }
        return &g_vao[G.vao].ebo;
    }
    return NULL;
}
static void mk_glBindBuffer(GLenum t, GLuint b) {
    if (g_inject_fresh_cw_bind && t == 0x8F37 && b && b < MAXN && !g_buf[b].bound_once) { g_inject_fresh_cw_bind = 0; g_gl_error = 0x0502; return; }
    if (g_inject_fresh_ab_bind && t == 0x8892 && b && b < MAXN && !g_buf[b].bound_once) { g_inject_fresh_ab_bind = 0; g_gl_error = 0x0502; return; }
    if (b && b < MAXN) g_buf[b].bound_once = 1;
    GLuint *p = buf_binding(t);
    if (p) *p = b;
}
static void note_write_buf(GLuint b) {
    if (in_replay()) { if (g_buf[b].replay) g_replay_writes++; else g_live_writes++; }
}
static unsigned g_immutable_respecs;   /* glBufferData on an immutable store (must stay 0) */
/* GitHub #131: the stream stores (GL_ARRAY_BUFFER / GL_ELEMENT_ARRAY_BUFFER) */
static int g_inject_stream_oom;   /* n: the n-th glBufferData on a stream target from now: GL_OUT_OF_MEMORY, no store */
static int g_inject_map_null;     /* the next glMapBufferRange that is not persistent: NULL and GL_OUT_OF_MEMORY */
static int g_inject_map_null_wrap;   /* ... the next one that invalidates the whole store (a stream wrap) */
static unsigned g_stream_specs;   /* glBufferData calls on the stream targets */
static void mk_glBufferData(GLenum t, GLsizeiptr s, const void *d, GLenum u) {
    U(u);
    GLuint *p = buf_binding(t);
    if (!p || !*p || *p >= MAXN) return;
    if (t == 0x8F37 && g_inject_upload_oom) { g_inject_upload_oom = 0; g_gl_error = 0x0505; return; }
    if (t == 0x8F37) g_copy_write_specs++;
    MBuf *m = &g_buf[*p];
    if (t == 0x8892 || t == 0x8893) {
        g_stream_specs++;
        if (g_inject_stream_oom && !--g_inject_stream_oom) {   /* the old store is gone, no new one */
            free(m->b);
            m->b = calloc(1, 1);
            m->n = 0;
            g_gl_error = 0x0505;
            return;
        }
    }
    if (m->immutable) { g_immutable_respecs++; g_gl_error = 0x0502; return; }
    note_write_buf(*p);
    free(m->b);
    m->n = (size_t)s;
    m->b = calloc(1, m->n ? m->n : 1);
    if (d) memcpy(m->b, d, m->n);
}
/* GL_EXT_buffer_storage: an immutable store */
static void mk_BufferStorageEXT(GLenum t, GLsizeiptr s, const void *d, GLbitfield fl) {
    U(fl);
    GLuint *p = buf_binding(t);
    if (!p || !*p || *p >= MAXN || g_buf[*p].immutable) { g_gl_error = 0x0502; return; }
    MBuf *m = &g_buf[*p];
    free(m->b);
    m->n = (size_t)s;
    m->b = calloc(1, m->n ? m->n : 1);
    if (d) memcpy(m->b, d, m->n);
    m->immutable = 1;
}
static void mk_glBufferSubData(GLenum t, GLintptr o, GLsizeiptr s, const void *d) {
    GLuint *p = buf_binding(t);
    if (!p || !*p || *p >= MAXN || !d) return;
    if (t == 0x8F37 && g_inject_upload_oom) { g_inject_upload_oom = 0; g_gl_error = 0x0505; return; }
    if (t == 0x8F37) g_copy_write_specs++;
    MBuf *m = &g_buf[*p];
    note_write_buf(*p);
    if ((size_t)o + (size_t)s <= m->n) memcpy(m->b + o, d, (size_t)s);
    else g_gl_error = 0x0501;   /* GL_INVALID_VALUE: past the store (a store that could not be allocated has none) */
}
/* buffer mapping (the GLES stream path). Fault injection: the next glUnmapBuffer reports GL_FALSE (the data store
   became undefined while mapped: OpenGL ES 3.2 §6.3.1) - the store's whole content is garbage afterwards */
static int g_inject_unmap_false;   /* n: the n-th glUnmapBuffer from now (1 = the next) */
static struct { GLenum target; GLuint buf; size_t off, n; uint8_t *p; } g_map;
static unsigned g_unmaps;
static void *mk_MapBufferRange(GLenum t, GLintptr o, GLsizeiptr n, GLbitfield a) {
    GLuint *b = buf_binding(t);
    if (!b || !*b || *b >= MAXN || g_map.p || (size_t)o + (size_t)n > g_buf[*b].n) { g_gl_error = 0x0502; return NULL; }
    if (!(a & 0x0040) && g_inject_map_null) { g_inject_map_null = 0; g_gl_error = 0x0505; return NULL; }
    if ((a & 0x0008) && g_inject_map_null_wrap) { g_inject_map_null_wrap = 0; g_gl_error = 0x0505; return NULL; }
    if (a & 0x0040) {   /* MAP_PERSISTENT: immutable stores only; the client writes the store itself until it unmaps */
        if (!g_buf[*b].immutable || g_buf[*b].pmap) { g_gl_error = 0x0502; return NULL; }
        g_buf[*b].pmap = 1;
        return g_buf[*b].b + o;
    }
    if (a & 0x0008) memset(g_buf[*b].b, 0xCD, g_buf[*b].n);   /* INVALIDATE_BUFFER: undefined */
    g_map.target = t; g_map.buf = *b; g_map.off = (size_t)o; g_map.n = (size_t)n;
    g_map.p = malloc((size_t)n ? (size_t)n : 1);
    return g_map.p;
}
static GLboolean mk_UnmapBuffer(GLenum t) {
    GLuint *pb = buf_binding(t);
    if (pb && *pb && *pb < MAXN && g_buf[*pb].pmap) {
        g_buf[*pb].pmap = 0;
        if (g_inject_unmap_false && !--g_inject_unmap_false) return 0;   /* the store was lost while mapped */
        return 1;
    }
    if (!g_map.p) { g_gl_error = 0x0502; return 0; }
    MBuf *m = &g_buf[g_map.buf];
    note_write_buf(g_map.buf);
    g_unmaps++;
    GLboolean ok = 1;
    if (g_inject_unmap_false && !--g_inject_unmap_false) { memset(m->b, 0xEE, m->n); ok = 0; }
    else memcpy(m->b + g_map.off, g_map.p, g_map.n);
    free(g_map.p);
    g_map.p = NULL;
    return ok;
}
static void mk_glGenVertexArrays(GLsizei n, GLuint *ids) {
    if (g_inject_genvao_zero) {
        g_inject_genvao_zero = 0;
        for (GLsizei i = 0; i < n; i++) ids[i] = 0;
        g_gl_error = 0x0505;
        return;
    }
    for (GLsizei i = 0; i < n; i++) {
        GLuint v = new_name();
        memset(&g_vao[v], 0, sizeof g_vao[v]);
        g_vao[v].alive = 1;
        g_vao[v].replay = in_replay();
        ids[i] = v;
    }
}
static void mk_glBindVertexArray(GLuint v) {
    if (g_inject_fresh_vao_bind && v && v < MAXN && !g_vao[v].bound_once) { g_inject_fresh_vao_bind = 0; g_gl_error = 0x0502; return; }
    if (v && v < MAXN) g_vao[v].bound_once = 1;
    G.vao = v < MAXN ? v : 0;
}
/* every VAO the replay did not create (VAO 0 - a real object on GLES - included): what it holds */
static uint64_t vao_hash(void) {
    uint64_t h = 23;
    for (GLuint v = 0; v < g_next_id && v < MAXN; v++)
        if (!v || (g_vao[v].alive && !g_vao[v].replay)) h = h_mix(h_bytes(h, &g_vao[v], offsetof(MVao, alive)), v);
    return h;
}
static void mk_glVertexAttribPointer(GLuint i, GLint s, GLenum t, GLboolean n, GLsizei st, const void *p) {
    U(n);
    if (i >= 16) return;
    MVao *v = &g_vao[G.vao];
    v->buf[i] = G.array_buf; v->off[i] = (size_t)(uintptr_t)p; v->stride[i] = st; v->cnt[i] = s; v->type[i] = t;
}
static void mk_glEnableVertexAttribArray(GLuint i) { if (i < 16) g_vao[G.vao].en[i] = 1; }
static void mk_glDisableVertexAttribArray(GLuint i) { if (i < 16) g_vao[G.vao].en[i] = 0; }
static void mk_glVertexAttrib4f(GLuint i, GLfloat a, GLfloat b, GLfloat c, GLfloat d) {
    if (i < 16) { G.ga[i][0] = a; G.ga[i][1] = b; G.ga[i][2] = c; G.ga[i][3] = d; }
}
static void mk_GetVertexAttribfv(GLuint i, GLenum pn, GLfloat *v) {
    if (i < 16 && pn == 0x8626 /* GL_CURRENT_VERTEX_ATTRIB */) memcpy(v, G.ga[i], sizeof G.ga[i]);
}
static GLuint mk_glCreateShader(GLenum t) { U(t); return new_name(); }
static void mk_glShaderSource(GLuint s, GLsizei c, const GLchar *const *str, const GLint *l) { U(s); U(c); U(str); U(l); }
static void mk_glCompileShader(GLuint s) { U(s); }
static void mk_glGetShaderiv(GLuint s, GLenum p, GLint *v) { U(s); U(p); if (v) *v = 1; }
static void mk_glGetShaderInfoLog(GLuint s, GLsizei m, GLsizei *l, GLchar *b) { U(s); if (l) *l = 0; if (b && m > 0) b[0] = 0; }
static void mk_glDeleteShader(GLuint s) { U(s); }
static GLuint new_prog(void) {
    GLuint p = g_next_prog++;
    if (p - 50000 >= 4096) abort();
    memset(&g_prog[p - 50000], 0, sizeof g_prog[0]);
    return p;
}
static GLuint mk_glCreateProgram(void) { return new_prog(); }
static void mk_glAttachShader(GLuint p, GLuint s) { U(p); U(s); }
static void mk_glLinkProgram(GLuint p) { U(p); }
static void mk_glGetProgramiv(GLuint p, GLenum pn, GLint *v) { U(p); U(pn); if (v) *v = 1; }
static void mk_glGetProgramInfoLog(GLuint p, GLsizei m, GLsizei *l, GLchar *b) { U(p); if (l) *l = 0; if (b && m > 0) b[0] = 0; }
static void mk_glUseProgram(GLuint p) { G.prog = p; }
static GLint mk_glGetUniformLocation(GLuint p, const GLchar *name) {
    U(p);
    static const char *names[] = {"c", "b", "tev_src", "tev_cmb", "tev_const", "tev_buf", "tev_bufcol", "alpha_test",
                                  "texcfg", "tex0", "tex1", "tex2", "texcube0", "res_scale", "u_ws", "fog", "fog_color",
                                  "fog_lut", "fl_cfg", "fl_in", "fl_scale", "fl_amb", "fl_l", "fl_lut", "scan_rot", "rot"};
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++)
        if (!strcmp(name, names[i])) return (GLint)i + 1;
    return -1;
}
#define LOC_FOG 16
#define LOC_FL_L 23
static void uni_set(GLint l, uint64_t v) {
    if (G.prog < 50000 || G.prog - 50000 >= 4096 || l < 0 || l >= 32) return;
    MProg *p = &g_prog[G.prog - 50000];
    p->u[l] = v;
    p->set[l] = 1;
}
static void mk_glUniform2f(GLint l, GLfloat a, GLfloat b) { uni_set(l, h_f(h_f(2, a), b)); }
static void mk_glUniform3f(GLint l, GLfloat a, GLfloat b, GLfloat c) { uni_set(l, h_f(h_f(h_f(3, a), b), c)); }
static void mk_glUniform1i(GLint l, GLint a) { uni_set(l, h_mix(1, (uint32_t)a)); }
static void mk_glUniform1f(GLint l, GLfloat a) { uni_set(l, h_f(11, a)); }
static void mk_glUniform4fv(GLint l, GLsizei c, const GLfloat *v) { uni_set(l, h_bytes(4, v, (size_t)c * 16)); }
static void mk_glUniformMatrix4fv(GLint l, GLsizei c, GLboolean t, const GLfloat *v) { uni_set(l, h_bytes(t, v, (size_t)c * 64)); }
static void mk_glUniform1iv(GLint l, GLsizei c, const GLint *v) { uni_set(l, h_bytes(5, v, (size_t)c * 4)); }
#define LOC_TEXCFG 9
static void mk_glUniform4iv(GLint l, GLsizei c, const GLint *v) {
    uni_set(l, h_bytes(6, v, (size_t)c * 16));
    if (l == LOC_TEXCFG && c >= 1 && G.prog >= 50000 && G.prog - 50000 < 4096) memcpy(g_prog[G.prog - 50000].tc, v, sizeof g_prog[0].tc);
}
static void mk_glUniform2i(GLint l, GLint a, GLint b) {
    uni_set(l, h_mix(h_mix(7, (uint32_t)a), (uint32_t)b));
    if (l == LOC_FOG && G.prog >= 50000) g_prog[G.prog - 50000].fog0 = a;
}
static void mk_glUniform4f(GLint l, GLfloat a, GLfloat b, GLfloat c, GLfloat d) { uni_set(l, h_f(h_f(h_f(h_f(8, a), b), c), d)); }
static void mk_glGenFramebuffers(GLsizei n, GLuint *ids) {
    if (g_inject_genfbo_zero) {
        for (GLsizei i = 0; i < n; i++) ids[i] = 0;
        g_genfbo_zero_hits++;
        g_gl_error = 0x0505;
        return;
    }
    for (GLsizei i = 0; i < n; i++) {
        GLuint f = new_name();
        memset(&g_fbo[f], 0, sizeof g_fbo[f]);
        g_fbo[f].alive = 1;
        g_fbo[f].replay = in_replay();
        ids[i] = f;
    }
}
static void mk_ReadBuffer(GLenum b) {
    GLuint f = G.read_fbo;
    if (!f) g_default_fb_touch++;
    if (f && f < MAXN) g_fbo[f].read_none = b == 0;
}
static void mk_DepthRangef(GLfloat n, GLfloat f) { G.dr[0] = n; G.dr[1] = f; }
static GLuint g_inject_bind_color;   /* #102: the next bind of a framebuffer whose colour is this texture: rejected */
static void mk_glBindFramebuffer(GLenum t, GLuint f) {
    if (g_inject_bind_color && f && f < MAXN && g_fbo[f].color == g_inject_bind_color) {
        g_inject_bind_color = 0;
        g_gl_error = 0x0502;
        return;
    }
    if (g_inject_fresh_fbo_bind >= 0 && f && f < MAXN && !g_fbo[f].bound_once) {
        if (g_inject_fresh_fbo_bind-- == 0) { g_gl_error = 0x0502; return; }
    }
    if (f && f < MAXN) g_fbo[f].bound_once = 1;
    if (t == 0x8D40) G.draw_fbo = G.read_fbo = f;
    else if (t == 0x8CA8) G.read_fbo = f;
    else if (t == 0x8CA9) G.draw_fbo = f;
}
static void mk_glFramebufferTexture2D(GLenum t, GLenum a, GLenum tt, GLuint tex, GLint l) {
    U(tt); U(l);
    GLuint f = t == 0x8CA8 ? G.read_fbo : G.draw_fbo;
    if (!f || f >= MAXN) return;
    GLuint *att = a == 0x8CE0 ? &g_fbo[f].color : &g_fbo[f].depth;   /* else DEPTH_STENCIL / DEPTH */
    if (*att && *att != tex) g_reattach++;
    *att = tex;
}
/* desktop GL 3.3 core rules the renderer meets: no attachment at all -> INCOMPLETE_MISSING_ATTACHMENT; no colour
   attachment while the draw / read buffer still names COLOR_ATTACHMENT0 -> INCOMPLETE_DRAW / READ_BUFFER (GLES 3
   has neither rule). Fault injection: FBOs made while replaying */
static GLenum mk_glCheckFramebufferStatus(GLenum t) {
    GLuint f = t == 0x8CA8 ? G.read_fbo : G.draw_fbo;
    GLenum st = 0x8CD5;
    if (f && f < MAXN) {
        const MFbo *m = &g_fbo[f];
        if (g_inject_fbo_incomplete && m->replay) st = 0x8CD6;
        else if (!m->color && !m->depth) st = 0x8CD7;
        else if (!m->color && !g_gl_es && !m->draw_none) st = 0x8CDB;
        else if (!m->color && !g_gl_es && !m->read_none) st = 0x8CDC;
    }
    if (g_inject_incomplete_color_w > 0 && f && f < MAXN && !g_fbo[f].replay && g_fbo[f].color && g_fbo[f].color < MAXN &&
        g_tex[g_fbo[f].color].w == g_inject_incomplete_color_w) {
        g_inject_incomplete_color_w = 0;
        g_injected_incomplete = f;
        g_fbo[f].incomplete = 1;
        return 0x8CD6;
    }
    if (g_inject_canon_incomplete >= 0 && f && f < MAXN && !g_fbo[f].replay && g_inject_canon_incomplete-- == 0) {
        g_injected_incomplete = f;
        g_fbo[f].incomplete = 1;   /* a blit through it is rejected (GL_INVALID_FRAMEBUFFER_OPERATION) */
        return 0x8CD6;   /* GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT (injected: not a violation) */
    }
    if (st != 0x8CD5 && !(g_inject_fbo_incomplete && f && f < MAXN && g_fbo[f].replay)) g_incomplete++;
    return st;
}
static void mk_glGenRenderbuffers(GLsizei n, GLuint *ids) { for (GLsizei i = 0; i < n; i++) ids[i] = new_name(); }
static void mk_glBindRenderbuffer(GLenum t, GLuint r) { U(t); U(r); }
static void mk_glRenderbufferStorage(GLenum t, GLenum f, GLsizei w, GLsizei h) { U(t); U(f); U(w); U(h); }
static void mk_glFramebufferRenderbuffer(GLenum t, GLenum a, GLenum rt, GLuint r) { U(t); U(a); U(rt); U(r); }
static void mk_glDeleteFramebuffers(GLsizei n, const GLuint *ids) {
    for (GLsizei i = 0; i < n; i++) if (ids[i] && ids[i] < MAXN) g_fbo[ids[i]].alive = 0;
}
static void mk_glDeleteRenderbuffers(GLsizei n, const GLuint *ids) { U(n); U(ids); }

/* ---- writes: clears, blits, draws */

static uint64_t ff_state(void) {
    uint64_t h = 0xF00D;
    int caps = G.cap_blend | G.cap_logic << 1 | G.cap_depth << 2 | G.cap_stencil << 3 | G.cap_cull << 4 | G.cap_po << 5 |
               G.cap_scissor << 6;
    h = h_mix(h, (uint64_t)caps);
    h = h_bytes(h, G.vp, sizeof G.vp);
    if (G.cap_scissor) h = h_bytes(h, G.sc, sizeof G.sc);
    h = h_mix(h_mix(h_mix(h, G.depth_func), (uint64_t)G.depth_mask), (uint64_t)G.cmask);
    if (G.cap_blend) { h = h_bytes(h, G.bf, sizeof G.bf); h = h_bytes(h, G.beq, sizeof G.beq); h = h_bytes(h, G.bcol, sizeof G.bcol); }
    if (G.cap_logic) h = h_mix(h, G.logic);
    if (G.cap_stencil) {
        h = h_mix(h_mix(h_mix(h_mix(h, G.sfunc), (uint64_t)G.sref), G.smask), G.swrite);
        h = h_bytes(h, G.sop, sizeof G.sop);
    }
    if (G.cap_cull) h = h_mix(h_mix(h, G.cull), G.front);
    if (G.cap_po) h = h_f(h, G.po_units);
    h = h_bytes(h, G.dr, sizeof G.dr);
    return h;
}
static unsigned g_clears;   /* glClearBufferfv / fi calls */
static void mk_ClearBufferfv(GLenum b, GLint i, const GLfloat *v) {
    U(i);
    g_clears++;
    GLuint f = G.draw_fbo;
    if (!f) g_default_fb_touch++;
    if (!f || f >= MAXN || b != 0x1800) return;
    GLuint t = g_fbo[f].color;
    if (!t) return;
    uint64_t c = h_bytes(0xC1EA, v, 16);
    if (G.cmask != 15) c = h_mix(c, (uint64_t)G.cmask);
    if (G.cap_scissor) tex_set_sym(t, h_mix(h_bytes(tex_content(t), G.sc, sizeof G.sc), c));
    else if (G.cmask != 15) tex_set_sym(t, h_mix(tex_content(t), c));
    else tex_set_sym(t, c);
}
static void mk_ClearBufferfi(GLenum b, GLint i, GLfloat d, GLint s) {
    U(b); U(i);
    g_clears++;
    GLuint f = G.draw_fbo;
    if (!f) g_default_fb_touch++;
    if (!f || f >= MAXN) return;
    GLuint t = g_fbo[f].depth;
    if (!t) return;
    uint64_t c = h_mix(h_f(0xDE77, d), (uint64_t)(uint32_t)s);
    if (G.cap_scissor) tex_set_sym(t, h_mix(h_bytes(tex_content(t), G.sc, sizeof G.sc), c));
    else tex_set_sym(t, c);
}
static void blit_one(GLuint src, GLuint dst, const GLint r[8], GLenum filter) {
    if (!src || !dst || !g_tex[src].alive || !g_tex[dst].alive) return;
    const MTex *s = &g_tex[src], *d = &g_tex[dst];
    int full = r[4] == 0 && r[5] == 0 && r[6] == d->w && r[7] == d->h && !G.cap_scissor;
    if (full && r[0] == 0 && r[1] == 0 && r[2] == s->w && r[3] == s->h && s->w == d->w && s->h == d->h && filter == 0x2600) {
        tex_copy(dst, src);   /* an exact copy */
        return;
    }
    uint64_t v = h_bytes(h_mix(tex_content(src), filter), r, 8 * sizeof(GLint));
    if (G.cap_scissor) v = h_bytes(v, G.sc, sizeof G.sc);
    tex_set_sym(dst, full ? v : h_mix(tex_content(dst), v));
}
static void mk_BlitFramebuffer(GLint a, GLint b, GLint c, GLint d, GLint e, GLint f, GLint g, GLint h, GLbitfield m, GLenum fl) {
    GLint r[8] = {a, b, c, d, e, f, g, h};
    if (g_inject_blit_err) { g_inject_blit_err = 0; g_gl_error = 0x0502; return; }
    GLuint rf = G.read_fbo, df = G.draw_fbo;
    if (!rf || !df) g_default_fb_touch++;   /* the window's framebuffer read or written */
    if (!rf || !df || rf >= MAXN || df >= MAXN) return;
    if (g_fbo[rf].incomplete || g_fbo[df].incomplete) { g_gl_error = 0x0506; return; }   /* incomplete: nothing copied */
    if (m & 0x4000) blit_one(g_fbo[rf].color, g_fbo[df].color, r, fl);
    if (m & 0x0100) blit_one(g_fbo[rf].depth, g_fbo[df].depth, r, fl);
}
static uint64_t fetch_attr(uint64_t h, const MVao *v, int i, int64_t vtx) {
    static const int tsz[] = {1, 1, 2, 2, 4, 4, 4};   /* BYTE UBYTE SHORT USHORT INT UINT FLOAT */
    GLenum t = v->type[i];
    int es = (t >= 0x1400 && t <= 0x1406 ? tsz[t - 0x1400] : 4) * v->cnt[i];
    size_t st = v->stride[i] ? (size_t)v->stride[i] : (size_t)es;
    const MBuf *b = &g_buf[v->buf[i]];
    size_t o = v->off[i] + (size_t)vtx * st;
    if (vtx < 0 || !b->b || o + (size_t)es > b->n) return h_mix(h, 0xBAD);
    return h_bytes(h_mix(h, t), b->b + o, (size_t)es);
}
static uint64_t draw_digest(GLenum mode, GLsizei count, int indexed, GLenum itype, size_t ioff, GLint base, GLint first) {
    uint64_t h = h_mix(h_mix(0xD7A3, mode), (uint64_t)count);
    h = h_mix(h, G.prog);
    if (G.prog >= 50000) {
        const MProg *p = &g_prog[G.prog - 50000];
        for (int l = 0; l < 32; l++) if (p->set[l]) h = h_mix(h_mix(h, (uint64_t)l), p->u[l]);
    }
    h = h_mix(h, ff_state());
    const MProg *p = G.prog >= 50000 ? &g_prog[G.prog - 50000] : NULL;
    /* only what the program samples: the scan-out program reads unit 0 alone, so a texture left bound on units 1-2
       (e.g. the screen target being drawn, bound when it was created) is not part of its result */
    int nu = p && p->unit0_only ? 1 : 3;
    for (int u = 0; u < nu; u++) h = h_mix(h_mix(h, tex_content(G.t2d[u])), tex_eff_params(G.t2d[u], u));
    if (nu == 3)
        for (int u = 0; u < 3; u++) if (G.tcube[u]) h = h_mix(h_mix(h, 0xC0BE), tex_content(G.tcube[u]));
    /* the shader's texcube0 (unit 3): sampled when texture 0 is on with a cube type (texcfg.x & 1, texcfg.z == 1) */
    if (p && (p->tc[0] & 1) && p->tc[2] == 1)
        h = h_mix(h_mix(h_mix(h, 0xC0B3), tex_content(G.tcube[3])), tex_eff_params(G.tcube[3], 3));
    /* the LUTs, sampled with the bound sampler's state when there is one (a mipmapped one: incomplete) */
    if (p && p->fog0 == 5) h = h_mix(h_mix(h, tex_content(G.t2d[6])), tex_eff_params(G.t2d[6], 6));
    if (p && p->set[LOC_FL_L]) h = h_mix(h_mix(h, tex_content(G.t2d[4])), tex_eff_params(G.t2d[4], 4));
    const MVao *v = &g_vao[G.vao];
    /* no vertex input: nothing fetched, whatever arrays the VAO has on. gl_VertexID still starts at `first` (#102:
       SCAN_VS reads it, so a draw from another first vertex reads other corners) */
    if (p && p->noattr) return h_mix(h_mix(h, 0xF125), (uint64_t)(int64_t)first);
    for (GLsizei k = 0; k < count; k++) {
        int64_t vtx = first + k;
        if (indexed) {
            const MBuf *eb = &g_buf[v->ebo];
            size_t isz = itype == GL_UNSIGNED_SHORT ? 2 : 1, o = ioff + (size_t)k * isz;
            if (!eb->b || o + isz > eb->n) { h = h_mix(h, 0xBADE); break; }
            uint32_t ix = isz == 2 ? (uint32_t)(eb->b[o] | eb->b[o + 1] << 8) : eb->b[o];
            vtx = (int64_t)ix + base;
        }
        for (int i = 0; i < 12; i++) {
            if (v->en[i]) h = fetch_attr(h, v, i, vtx);
            else if (k == 0) h = h_bytes(h, G.ga[i], 16);
        }
    }
    return h;
}
static uint64_t g_last_dg;   /* the last draw's digest (what it read: state, textures, vertices, indices) */
static void do_draw(uint64_t dg) {
    GLuint f = G.draw_fbo;
    g_last_dg = dg;
    /* desktop core: an enabled array's current generic value is undefined after the draw. Modelled for replay draws
       only (what the replay saves must not depend on it); canonical's attribute-value shadow is outside this gate */
    if (in_replay() && !g_gl_es)
        for (int i = 0; i < 16; i++)
            if (g_vao[G.vao].en[i]) { G.ga[i][0] = G.ga[i][1] = G.ga[i][2] = G.ga[i][3] = -7.0f; }
    g_draws++;
    if (in_replay()) g_b_draws++;
    if (f && f < MAXN && g_fbo[f].depth) { if (in_replay()) g_replay_zs_draws++; else g_canon_zs_draws++; }
    /* the replay never binds a canonical colour or depth / stencil attachment (SPEC 5.2: every attachment a twin),
       written or not */
    if (f && f < MAXN && in_replay()) {
        GLuint c = g_fbo[f].color, z = g_fbo[f].depth;
        if ((c && (c >= MAXN || !g_tex[c].replay)) || (z && (z >= MAXN || !g_tex[z].replay))) g_replay_live_atts++;
        if (z) g_replay_zs_tex = z;   /* not the scan-out's (colour-only) draw after it */
    }
    g_last_eff0 = tex_eff_params(G.t2d[0], 0);
    if (!f || f >= MAXN) return;
    if (g_fbo[f].color && G.cmask) tex_set_sym(g_fbo[f].color, h_mix(tex_content(g_fbo[f].color), dg));
    if (g_fbo[f].depth && G.cap_depth && G.depth_mask) tex_set_sym(g_fbo[f].depth, h_mix(tex_content(g_fbo[f].depth), dg));
    g_draw_trace = h_mix(h_mix(g_draw_trace, dg), g_fbo[f].color ? tex_content(g_fbo[f].color) : 0);
    if (!in_replay()) { g_canon_trace = h_mix(h_mix(g_canon_trace, dg), g_fbo[f].color ? tex_content(g_fbo[f].color) : 0); g_canon_draws++; }
}
/* ---- persistent stream ring oracle (GL_EXT_buffer_storage; render.c PStream). The GPU reads a draw's vertex and
   index bytes some time after the draw is issued, so a persistently mapped range must stay as it was at the draw
   until a fence created AFTER that draw has been waited for successfully. Every draw from an immutable buffer
   records the ranges it fetches (with a hash); a successful glClientWaitSync completes the draws issued before its
   fence; a recorded range found changed while its draw is still pending is a race (g_ps_races). */
static int g_ps_lag;                /* a slow GPU: fences signal on a blocking wait that flushes, never on a poll */
static int g_ps_stuck;              /* fences never signal: every wait is TIMEOUT_EXPIRED */
static int g_inject_wait_failed;    /* the next glClientWaitSync: GL_WAIT_FAILED (and GL_INVALID_VALUE) */
static unsigned g_ps_races, g_ps_seq, g_ps_timeouts, g_ps_runaway, g_ps_blocking_waits;
typedef struct { GLuint buf; size_t off, n; uint64_t h; unsigned seq; } PsRead;
static PsRead *g_ps_rd;
static size_t g_ps_nrd, g_ps_caprd;
static unsigned *g_fence_seq;       /* by fence id: the draws issued when it was created */
static size_t g_fence_seq_cap;
static void ps_check(void) {
    for (size_t i = 0; i < g_ps_nrd;) {
        const PsRead *r = &g_ps_rd[i];
        const MBuf *b = &g_buf[r->buf];
        if (b->alive && b->b && r->off + r->n <= b->n && h_bytes(1, b->b + r->off, r->n) == r->h) { i++; continue; }
        g_ps_races++;
        g_ps_rd[i] = g_ps_rd[--g_ps_nrd];
    }
}
static void ps_forget_buf(GLuint b) {
    ps_check();
    for (size_t i = 0; i < g_ps_nrd;)
        if (g_ps_rd[i].buf == b) g_ps_rd[i] = g_ps_rd[--g_ps_nrd];
        else i++;
}
static void ps_complete(uintptr_t fence) {   /* the fence signalled: every draw issued before it is done */
    if (!fence || fence >= g_fence_seq_cap) return;
    ps_check();
    unsigned upto = g_fence_seq[fence];
    for (size_t i = 0; i < g_ps_nrd;)
        if (g_ps_rd[i].seq <= upto) g_ps_rd[i] = g_ps_rd[--g_ps_nrd];
        else i++;
}
static void ps_note(GLuint buf, size_t off, size_t n) {
    if (!buf || buf >= MAXN || !g_buf[buf].immutable || !g_buf[buf].b || !n || off + n > g_buf[buf].n) return;
    if (g_ps_nrd == g_ps_caprd) {
        g_ps_caprd = g_ps_caprd ? 2 * g_ps_caprd : 64;
        g_ps_rd = realloc(g_ps_rd, g_ps_caprd * sizeof *g_ps_rd);
        if (!g_ps_rd) abort();
    }
    g_ps_rd[g_ps_nrd++] = (PsRead){buf, off, n, h_bytes(1, g_buf[buf].b + off, n), g_ps_seq};
}
static void ps_note_draw(GLsizei count, int indexed, GLenum itype, size_t ioff, GLint base, GLint first) {
    static const int tsz[] = {1, 1, 2, 2, 4, 4, 4};
    if (!g_mock_buffer_storage || count <= 0) return;
    ps_check();
    g_ps_seq++;
    const MVao *v = &g_vao[G.vao];
    int64_t lo = first, hi = (int64_t)first + count - 1;
    if (indexed) {
        const MBuf *eb = &g_buf[v->ebo];
        size_t isz = itype == GL_UNSIGNED_SHORT ? 2 : 1;
        if (!eb->b || ioff + (size_t)count * isz > eb->n) return;
        ps_note(v->ebo, ioff, (size_t)count * isz);
        lo = INT64_MAX; hi = INT64_MIN;
        for (GLsizei k = 0; k < count; k++) {
            size_t o = ioff + (size_t)k * isz;
            int64_t ix = (int64_t)(isz == 2 ? (uint32_t)(eb->b[o] | eb->b[o + 1] << 8) : eb->b[o]) + base;
            if (ix < lo) lo = ix;
            if (ix > hi) hi = ix;
        }
    }
    if (lo < 0) return;
    for (int i = 0; i < 12; i++) {
        if (!v->en[i]) continue;
        GLenum t = v->type[i];
        size_t es = (size_t)((t >= 0x1400 && t <= 0x1406 ? tsz[t - 0x1400] : 4) * v->cnt[i]);
        size_t st = v->stride[i] ? (size_t)v->stride[i] : es;
        ps_note(v->buf[i], v->off[i] + (size_t)lo * st, (size_t)(hi - lo) * st + es);
    }
}
static int draw_rejected(void) {   /* g_inject_draw_err = n: the n-th draw from now is rejected */
    if (!g_inject_draw_err || --g_inject_draw_err) return 0;
    g_gl_error = 0x0502;
    return 1;
}
static void mk_glDrawArrays(GLenum m, GLint first, GLsizei c) {
    if (draw_rejected()) return;
    if (c > (1 << 26)) { g_draws++; return; }   /* an absurd count: issued (counted), not worth digesting */
    ps_note_draw(c, 0, 0, 0, 0, first);
    do_draw(draw_digest(m, c, 0, 0, 0, 0, first));
}
static void mk_glDrawElements(GLenum m, GLsizei c, GLenum t, const void *i) {
    if (draw_rejected()) return;
    ps_note_draw(c, 1, t, (size_t)(uintptr_t)i, 0, 0);
    do_draw(draw_digest(m, c, 1, t, (size_t)(uintptr_t)i, 0, 0));
}
static void mk_DrawElementsBaseVertex(GLenum m, GLsizei c, GLenum t, const void *i, GLint b) {
    if (draw_rejected()) return;
    ps_note_draw(c, 1, t, (size_t)(uintptr_t)i, b, 0);
    do_draw(draw_digest(m, c, 1, t, (size_t)(uintptr_t)i, b, 0));
}

/* ---- the rest of the fixed-function state */
static void mk_ColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) { G.cmask = (r ? 1 : 0) | (g ? 2 : 0) | (b ? 4 : 0) | (a ? 8 : 0); }
static void mk_ColorMaski(GLuint i, GLboolean r, GLboolean g, GLboolean b, GLboolean a) { if (!i) mk_ColorMask(r, g, b, a); }
static void mk_StencilFunc(GLenum f, GLint r, GLuint m) { G.sfunc = f; G.sref = r; G.smask = m; }
static void mk_StencilOp(GLenum a, GLenum b, GLenum c) { G.sop[0] = a; G.sop[1] = b; G.sop[2] = c; }
static void mk_StencilMask(GLuint m) { G.swrite = m; }
static void mk_BlendFuncSeparate(GLenum a, GLenum b, GLenum c, GLenum d) { G.bf[0] = a; G.bf[1] = b; G.bf[2] = c; G.bf[3] = d; }
static void mk_BlendEquationSeparate(GLenum a, GLenum b) { G.beq[0] = a; G.beq[1] = b; }
static void mk_BlendColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) { G.bcol[0] = r; G.bcol[1] = g; G.bcol[2] = b; G.bcol[3] = a; }
static void mk_CullFace(GLenum m) { G.cull = m; }
static void mk_FrontFace(GLenum m) { G.front = m; }
static void mk_PolygonOffset(GLfloat f, GLfloat u) { G.po_factor = f; G.po_units = u; }
static void mk_DepthRange(double n, double f) { G.dr[0] = n; G.dr[1] = f; }
static void mk_LogicOp(GLenum o) { G.logic = o; }
static void mk_BindAttribLocation(GLuint p, GLuint i, const GLchar *n) { U(p); U(i); U(n); }
static void mk_BindFragDataLocation(GLuint p, GLuint i, const GLchar *n) { U(p); U(i); U(n); }
static void mk_DrawBuffers(GLsizei n, const GLenum *b) {
    GLuint f = G.draw_fbo;
    if (!f) g_default_fb_touch++;
    if (f && f < MAXN && n == 1 && b) g_fbo[f].draw_none = b[0] == 0;
}
static void mk_GetBooleanv(GLenum p, GLboolean *v) {
    if (!v) return;
    if (p == 0x0C23) for (int i = 0; i < 4; i++) v[i] = (GLboolean)(G.cmask >> i & 1);
    else if (p == 0x0B72) *v = (GLboolean)(G.depth_mask != 0);
    else *v = 0;
}
static void mk_GetFloatv(GLenum p, GLfloat *v) {
    if (!v) return;
    if (p == 0x8005) memcpy(v, G.bcol, sizeof G.bcol);
    else if (p == 0x8038) *v = G.po_factor;
    else if (p == 0x2A00) *v = G.po_units;
    else if (p == 0x0B70) { v[0] = (GLfloat)G.dr[0]; v[1] = (GLfloat)G.dr[1]; }
    else *v = 0;
}
static GLboolean mk_IsEnabled(GLenum c) {
    switch (c) {
    case 0x0BE2: return (GLboolean)G.cap_blend;
    case 0x0BF2: es_cap_check(c); return (GLboolean)G.cap_logic;
    case 0x0B71: return (GLboolean)G.cap_depth;
    case 0x0B90: return (GLboolean)G.cap_stencil;
    case 0x0B44: return (GLboolean)G.cap_cull;
    case 0x8037: return (GLboolean)G.cap_po;
    case 0x0C11: return (GLboolean)G.cap_scissor;
    default: return 0;
    }
}
static void mk_ReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum t, void *p) { mk_glReadPixels(x, y, w, h, f, t, p); }
static void mk_DeleteFramebuffers(GLsizei n, const GLuint *ids) { mk_glDeleteFramebuffers(n, ids); }
static void mk_DeleteVertexArrays(GLsizei n, const GLuint *ids) { U(n); U(ids); }
static void mk_GenerateMipmap(GLenum t) { U(t); }
/* fences / timer queries (interp.c) */
static void *mk_FenceSync(GLenum c, GLbitfield f) {
    U(c); U(f);
    if (g_inject_fence_err) { g_inject_fence_err = 0; g_gl_error = 0x0505; return NULL; }
    g_fences++;
    if (g_fences >= g_fence_seq_cap) {
        g_fence_seq_cap = g_fence_seq_cap ? 2 * g_fence_seq_cap : 256;
        g_fence_seq = realloc(g_fence_seq, g_fence_seq_cap * sizeof *g_fence_seq);
        if (!g_fence_seq) abort();
    }
    g_fence_seq[g_fences] = g_ps_seq;
    return (void *)(uintptr_t)g_fences;
}
static GLenum mk_ClientWaitSync(void *s, GLbitfield f, uint64_t t) {
    if (g_inject_wait_failed) { g_inject_wait_failed = 0; g_gl_error = 0x0501; return 0x911D; }
    if (t) g_ps_blocking_waits++;
    if (g_ps_stuck) {
        /* a caller that waits for ever is stopped here (reported: g_ps_runaway) so the test ends */
        if (++g_ps_timeouts > 64) { g_ps_runaway = 1; return 0x911C; }
        return 0x911B;
    }
    if (g_ps_lag) {
        /* the fence is still in the client's command queue: only a wait that flushes (GL_SYNC_FLUSH_COMMANDS_BIT)
           gets it to the GPU - a blocking wait without the bit times out (Codex round 2, finding 6) */
        if (!t || !(f & 0x00000001)) return 0x911B;
        ps_complete((uintptr_t)s);
        return 0x911C;
    }
    if (!g_fence_signaled && (uintptr_t)s > g_fence_upto) return 0x911B;
    ps_complete((uintptr_t)s);
    return 0x911A;
}
static void mk_DeleteSync(void *s) { U(s); }
static void mk_GenQueries(GLsizei n, GLuint *ids) { for (GLsizei i = 0; i < n; i++) ids[i] = new_name(); }
static GLuint g_active_tq;   /* the GL_TIME_ELAPSED query in progress (one per target) */
static void mk_BeginQuery(GLenum t, GLuint q) {
    if (t != 0x88BF) return;
    if (g_active_tq || !q) { g_gl_error = 0x0502; return; }   /* GL_INVALID_OPERATION: one already active */
    g_active_tq = q;
}
static void mk_EndQuery(GLenum t) {
    if (t != 0x88BF) return;
    if (!g_active_tq) { g_gl_error = 0x0502; return; }
    g_active_tq = 0;
}
static void mk_GetQueryiv(GLenum t, GLenum p, GLint *v) {
    if (v) *v = t == 0x88BF && p == 0x8865 /* GL_CURRENT_QUERY */ ? (GLint)g_active_tq : 0;
}
static void mk_GetQueryObjectuiv(GLuint q, GLenum p, GLuint *v) { U(q); U(p); if (v) *v = 1; }
static void mk_GetQueryObjectui64v(GLuint q, GLenum p, uint64_t *v) { U(q); U(p); if (v) *v = 250000; }

#define GL_DEF(ret, name, args) ret (GLPCS *name) args = NULL;
GL_FUNCS(GL_DEF)
#undef GL_DEF

typedef void (*VoidFn)(void);
VoidFn SDL_GL_GetProcAddress(const char *name);
VoidFn SDL_GL_GetProcAddress(const char *name) {
#define PROC(n) if (!strcmp(name, "gl" #n)) return (VoidFn)mk_##n;
    PROC(BlitFramebuffer) PROC(ColorMask) PROC(ColorMaski) PROC(StencilFunc) PROC(StencilOp)
    PROC(StencilMask) PROC(BlendFuncSeparate) PROC(BlendEquationSeparate) PROC(BlendColor)
    PROC(CullFace) PROC(FrontFace) PROC(PolygonOffset) PROC(DepthRange) PROC(LogicOp)
    PROC(ClearBufferfv) PROC(ClearBufferfi) PROC(DeleteFramebuffers) PROC(ReadPixels)
    PROC(DrawElementsBaseVertex) PROC(BindAttribLocation) PROC(BindFragDataLocation)
    PROC(DrawBuffers) PROC(GetBooleanv) PROC(GetFloatv) PROC(IsEnabled) PROC(DeleteVertexArrays)
    PROC(GenerateMipmap) PROC(FenceSync) PROC(ClientWaitSync) PROC(DeleteSync) PROC(GenQueries)
    PROC(BeginQuery) PROC(EndQuery) PROC(GetQueryiv) PROC(GetQueryObjectuiv) PROC(GetQueryObjectui64v) PROC(ReadBuffer)
    PROC(DepthRangef) PROC(GenSamplers) PROC(BindSampler) PROC(SamplerParameteri) PROC(SamplerParameterf)
    PROC(SamplerParameterfv) PROC(GetTexParameteriv) PROC(MapBufferRange) PROC(UnmapBuffer)
    PROC(GetVertexAttribfv) PROC(GetStringi) PROC(BufferStorageEXT)
#undef PROC
#define PROC2(n) if (!strcmp(name, #n)) return (VoidFn)mk_##n;
    PROC2(glUniform1iv) PROC2(glUniform4iv) PROC2(glUniform2i) PROC2(glUniform3f) PROC2(glUniform4f)
    PROC2(glVertexAttrib4f) PROC2(glDisableVertexAttribArray) PROC2(glTexParameterfv) PROC2(glTexParameterf)
#undef PROC2
    return NULL;
}
static void init_mock_gl(void) {
    g_tex = calloc(MAXN, sizeof *g_tex);
    g_fbo = calloc(MAXN, sizeof *g_fbo);
    g_buf = calloc(MAXN, sizeof *g_buf);
    g_vao = calloc(MAXN, sizeof *g_vao);
    g_prog = calloc(4096, sizeof *g_prog);
    if (!g_tex || !g_fbo || !g_buf || !g_vao || !g_prog) abort();
    G.cmask = 15;
    G.depth_mask = 1;
#define ASSIGN(ret, name, args) name = mk_##name;
    GL_FUNCS(ASSIGN)
#undef ASSIGN
}

/* ================================================================== SDL / platform / texpack / weak-symbol stubs */

void *SDL_GL_GetCurrentContext(void);
void *SDL_GL_GetCurrentContext(void) { return (void *)(uintptr_t)1; }
uint64_t SDL_GetTicksNS(void) { static uint64_t t = 1000000; t += 1000; return t; }
uint64_t plat_ticks_ns(void);
uint64_t plat_ticks_ns(void) { return SDL_GetTicksNS(); }
int plat_prewarm_progress(int done, int total);
int plat_prewarm_progress(int done, int total) { U(done); U(total); return 0; }
void plat_screen_size(int screen, int *w, int *h);
void plat_screen_size(int screen, int *w, int *h) { *w = screen == 0 ? 400 : 320; *h = 240; }
const char *layout_default_path(void);
const char *layout_default_path(void) { return "/tmp/interp_sandbox_mock_layout.cfg"; }
/* weak references of render.c (strong here: Mach-O cannot leave them undefined) */
int g_dbg_fog_off = 0;
long g_plat_frames = 0;
void albw_view_refresh(void);
void albw_view_refresh(void) {}
void plat_frame_end_hook(void);
void plat_frame_end_hook(void) {}
/* render/h3d.c is linked: its (weak) platform hooks */
uint32_t albw_vram_base(void);
uint32_t albw_vram_base(void) { return 0x1F000000u; }
void h3d_mem_written(uintptr_t addr, size_t size);
void h3d_mem_written(uintptr_t addr, size_t size) { U(addr); U(size); }
int h3d_translate_call(uint32_t addr, uint32_t bytes, ROp **out);
int h3d_translate_call(uint32_t addr, uint32_t bytes, ROp **out) { U(addr); U(bytes); U(out); return 0; }
void *pmem_calloc(size_t a, size_t b);
void *pmem_calloc(size_t a, size_t b) { return calloc(a, b); }
void *pmem_realloc(void *p, size_t n);
void *pmem_realloc(void *p, size_t n) { return realloc(p, n); }
void pmem_free(void *p);
void pmem_free(void *p) { free(p); }

static struct {
    int active, async;
    int nreq;
    struct { uint64_t tag; uint32_t seq; } req[64];
    int nready;
    TexpackResult ready[8];
    int load_w, load_h;   /* texpack_load (the synchronous path): a load_w x load_h replacement when set */
} g_tp;
int texpack_active(void) { return g_tp.active; }
uint8_t *texpack_load(int fmt, int w, int h, const void *src, size_t bytes, int *out_w, int *out_h) {
    U(fmt); U(w); U(h); U(src); U(bytes);
    if (!g_tp.load_w || !g_tp.load_h) return NULL;
    *out_w = g_tp.load_w;
    *out_h = g_tp.load_h;
    uint8_t *p = malloc((size_t)g_tp.load_w * (size_t)g_tp.load_h * 4);
    if (p) memset(p, 0x6B, (size_t)g_tp.load_w * (size_t)g_tp.load_h * 4);
    return p;
}
int texpack_async_enabled(void) { return g_tp.active && g_tp.async; }
int texpack_request(int fmt, int w, int h, const void *raw, size_t rawsize, uint64_t tag, uint32_t seq) {
    U(fmt); U(w); U(h); U(raw); U(rawsize);
    if (g_tp.nreq >= 64) return TEXPACK_SYNC;
    g_tp.req[g_tp.nreq].tag = tag;
    g_tp.req[g_tp.nreq].seq = seq;
    g_tp.nreq++;
    return TEXPACK_QUEUED;
}
int texpack_poll(TexpackResult *out) {
    if (!g_tp.nready) return 0;
    *out = g_tp.ready[0];
    memmove(g_tp.ready, g_tp.ready + 1, (size_t)(--g_tp.nready) * sizeof g_tp.ready[0]);
    return 1;
}

GLuint gl_program(const char *vs, const char *fs);
GLuint gl_program(const char *vs, const char *fs) {
    GLuint p = new_prog();
    /* a vertex shader with no input (render.c's SCAN_VS: gl_VertexID only) fetches no vertex array */
    g_prog[p - 50000].noattr = vs && !strstr(vs, " in ") && !strstr(vs, "\nin ") && strstr(vs, "gl_VertexID") != NULL;
    /* a fragment shader whose one sampler is `img` (render.c's SCAN_FS) samples unit 0's 2D texture alone */
    g_prog[p - 50000].unit0_only = fs && strstr(fs, "uniform sampler2D img;") && !strstr(fs, "tex1") && !strstr(fs, "samplerCube");
    return p;
}
int gl_program_binary_supported(void);
int gl_program_binary_supported(void) { return 1; }
int gl_load_program_binary(GLuint p, GLenum f, const void *d, GLsizei l);
int gl_load_program_binary(GLuint p, GLenum f, const void *d, GLsizei l) { U(p); U(f); U(d); U(l); return 0; }
int gl_get_program_binary(GLuint p, GLsizei cap, GLsizei *len, GLenum *fmt, void *out);
static unsigned g_binary_gets;
/* the PRODUCTION gl_get_program_binary (platform.c ALBW_PROGBIN_BLOCK, extracted by build.sh / run_host_tests.sh into
   progbin_block.inc): its error bracket is what the shader-cache drain probe exercises. The driver entry point gives
   nothing retrievable (got 0: not saved) */
static int g_gl_program_binary = 1;
static void gl_ext_init(void) {}
static void GLPCS mk_GetProgramBinary(GLuint p, GLsizei cap, GLsizei *len, GLenum *fmt, void *out) {
    U(p); U(cap); U(out);
    g_binary_gets++;
    if (len) *len = 0;
    if (fmt) *fmt = 0;
}
static void (GLPCS *p_glGetProgramBinary)(GLuint, GLsizei, GLsizei *, GLenum *, void *) = mk_GetProgramBinary;
#include "progbin_block.inc"
void gl_delete_program(GLuint p);
void gl_delete_program(GLuint p) { U(p); }
int gl_has_parallel_compile(void);
int gl_has_parallel_compile(void) { return 0; }
GLuint gl_shader_start(GLenum type, const char *src);
GLuint gl_shader_start(GLenum type, const char *src) { U(type); U(src); return new_name(); }
int gl_shader_finish(GLuint s, const char *src, int fatal);
int gl_shader_finish(GLuint s, const char *src, int fatal) { U(s); U(src); U(fatal); return 1; }
GLuint gl_program_start(GLuint vs, GLuint fs, int retrievable);
GLuint gl_program_start(GLuint vs, GLuint fs, int retrievable) { U(vs); U(fs); U(retrievable); return new_prog(); }
int gl_program_poll_ready(GLuint p);
int gl_program_poll_ready(GLuint p) { U(p); return 1; }
int gl_program_finish(GLuint p, GLuint vs, GLuint fs, int fatal);
int gl_program_finish(GLuint p, GLuint vs, GLuint fs, int fatal) { U(p); U(vs); U(fs); U(fatal); return 1; }

size_t render_debug_tex_count(void);
int render_debug_tex_info(size_t i, uintptr_t *addr, int *w, int *h, int *fmt, int *cube, int *dirty);

/* ================================================================== the game's frame */

#define TOP_W 240
#define TOP_H 400
static uint8_t g_main[TOP_W * TOP_H * 4], g_depth[TOP_W * TOP_H * 4];
static uint8_t g_bot[TOP_W * 320 * 4], g_rtt[64 * 64 * 4];
static uint8_t g_disp_top[TOP_W * TOP_H * 4], g_disp_bot[TOP_W * 320 * 4];
static uint8_t g_tex1[16 * 16 * 4], g_tex2[32 * 32 * 4], g_tex3[64 * 64 * 4];
static uint8_t g_aux[TOP_W * TOP_H * 4], g_aux2[TOP_W * TOP_H * 4], g_cube[6][16 * 16 * 4];
static float g_fog_lut[128][2], g_fl_lut[256][2];
static float g_pos[4 * 3] = {0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0};
static float g_col[4 * 4] = {1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1, 1, 1, 1, 1};
static float g_uv[4 * 2] = {0, 0, 1, 0, 0, 1, 1, 1};
static uint16_t g_idx[6] = {0, 1, 2, 2, 1, 3};

/* H3D through the real extension (render/h3d.c): a model mesh drawn by a decoded blob CALL, as the game's model
   files are. Its vertex / index buffers and the blob live in a guest-addressed arena below 4 GiB (H3dVtx and the
   draw op hold 32-bit addresses). Linux (64- and 32-bit) always has one; arm64 macOS cannot map one (4 GiB
   __PAGEZERO): the H3D cases are skipped there, never on Linux */
#define LOW_SIZE 0x10000u
static uint8_t *g_low;
static H3dVtx *g_h3d_vtx;
static uint32_t g_h3d_blob;
static float *g_h3d_pos;   /* 4 vertices: x y z, r g b a */
static int g_h3d_on;
static void h3d_fixture_init(void) {
    /* below 4 GiB and clear of the addresses test_invalidation / test_h3d_forget_overlap use (0x2000xxxx,
       0x30000000..): a few hints, then (x86-64 Linux) MAP_32BIT */
    static const uintptr_t hints[] = {0x3C000000u, 0x50000000u, 0x68000000u, 0x7C000000u};
    void *p = MAP_FAILED;
    for (int k = 0; k < (int)(sizeof hints / sizeof hints[0]) + 1 && p == MAP_FAILED; k++) {
        int fl = MAP_PRIVATE | MAP_ANONYMOUS;
        void *want = k < (int)(sizeof hints / sizeof hints[0]) ? (void *)hints[k] : NULL;
#ifdef MAP_32BIT
        if (!want) fl |= MAP_32BIT;
#else
        if (!want) break;
#endif
        p = mmap(want, LOW_SIZE, PROT_READ | PROT_WRITE, fl, -1, 0);
        uint64_t a = p == MAP_FAILED ? 0 : (uint64_t)(uintptr_t)p;
        if (p != MAP_FAILED && (a + LOW_SIZE > 0x100000000ull || (a < 0x31000000u && a + LOW_SIZE > 0x20000000u))) {
            munmap(p, LOW_SIZE);
            p = MAP_FAILED;
        }
    }
#ifdef __linux__
    CHECK(p != MAP_FAILED);   /* never skipped on Linux */
#endif
    if (p == MAP_FAILED) {
        printf("interp_sandbox_test: no guest address below 4 GiB on this host: H3D cases skipped\n");
        return;
    }
    g_low = p;
    g_h3d_pos = (float *)(void *)(g_low + 0x100);
    static const float v[4][7] = {{0, 0, 0, 1, 1, 0, 1}, {1, 0, 0, 0, 1, 1, 1}, {0, 1, 0, 1, 0, 1, 1}, {1, 1, 0.5f, 1, 1, 1, 1}};
    memcpy(g_h3d_pos, v, sizeof v);
    uint16_t *ix = (uint16_t *)(void *)(g_low + 0x400);
    static const uint16_t idx[6] = {0, 1, 2, 2, 1, 3};
    memcpy(ix, idx, sizeof idx);
    g_h3d_vtx = h3d_vtx_new();
    g_h3d_vtx->addr = (uint32_t)(uintptr_t)g_h3d_pos;
    g_h3d_vtx->stride = 28;
    g_h3d_vtx->nattr = 2;
    g_h3d_vtx->attr[0].reg = 0; g_h3d_vtx->attr[0].type = RATTR_FLOAT; g_h3d_vtx->attr[0].comps = 3; g_h3d_vtx->attr[0].offset = 0;
    g_h3d_vtx->attr[1].reg = 3; g_h3d_vtx->attr[1].type = RATTR_FLOAT; g_h3d_vtx->attr[1].comps = 4; g_h3d_vtx->attr[1].offset = 12;
    ROp ops[2];
    memset(ops, 0, sizeof ops);
    ops[0].type = ROP_EXT; ops[0].u.ext.kind = H3D_VTX; ops[0].u.ext.ptr = (uintptr_t)g_h3d_vtx;
    ops[1].type = ROP_EXT; ops[1].u.ext.kind = H3D_DRAW; ops[1].flags = 1; ops[1].unit = 1;   /* absolute u16 index buffer */
    ops[1].u.ext.a = (uint32_t)(uintptr_t)ix; ops[1].u.ext.b = 6; ops[1].u.ext.c = RPRIM_TRIANGLES;
    g_h3d_blob = (uint32_t)(uintptr_t)(g_low + 0x800);
    h3d_blob_set(g_h3d_blob, 64, ops, 2);
    g_h3d_on = 1;
}
static void h3d_call(void) {
    if (!g_h3d_on) return;
    ROp call;
    memset(&call, 0, sizeof call);
    call.type = ROP_CALL;
    call.u.call.addr = g_h3d_blob;
    call.u.call.size = 64;
    render_exec_op(&call);
}

static RTexUnit tex_unit(const void *addr, int w, int h) {
    RTexUnit u;
    memset(&u, 0, sizeof u);
    u.addr = (uintptr_t)addr;
    u.w = (uint16_t)w;
    u.h = (uint16_t)h;
    u.min = 3;
    u.mag = 1;
    return u;
}
static void geometry(void) {
    render_disable_attribs();
    render_set_attrib(0, g_pos, RATTR_FLOAT, 3, 12);
    render_set_attrib(1, g_col, RATTR_FLOAT, 4, 16);
    render_set_attrib(2, g_uv, RATTR_FLOAT, 2, 8);
}

/* one game frame. flags: 1 = the main pass starts without clearing (reads the previous frame's attachments) */
static void game_frame(int flags) {
    /* bottom screen (pruned from the top output's closure) */
    render_fill(g_bot, sizeof g_bot, 0x203040FFu, 32);
    render_set_target((uintptr_t)g_bot, RFMT_RGBA8, 0, 0, TOP_W, 320);
    render_set_viewport(0, 0, TOP_W, 320);
    render_set_program(RPROG_GR_DEFAULT);
    render_set_texconfig(0, 0);
    geometry();
    render_draw(RPRIM_STRIP, 0, 4);
    render_transfer(g_bot, TOP_W, 320, RFMT_RGBA8, g_disp_bot, TOP_W, 320, RFMT_RGBA8, 0, 0);

    /* render-to-texture pass sampling a CPU texture */
    render_fill(g_rtt, sizeof g_rtt, 0x000000FFu, 32);
    render_set_target((uintptr_t)g_rtt, RFMT_RGBA8, 0, 0, 64, 64);
    render_set_viewport(0, 0, 64, 64);
    render_set_program(RPROG_GR_DEFAULT);
    RTexUnit u1 = tex_unit(g_tex1, 16, 16);
    render_set_texunit(0, &u1);
    render_set_texconfig(1, 0);
    geometry();
    render_draw_indexed(RPRIM_TRIANGLES, g_idx, 1, 6);

    /* main pass: fog, fragment lighting, the render-to-texture result and a second CPU texture */
    if (!(flags & 1)) {
        render_fill(g_main, sizeof g_main, 0x101010FFu, 32);
        render_fill(g_depth, sizeof g_depth, 0x00FFFFFFu, 32);
    }
    render_set_target((uintptr_t)g_main, RFMT_RGBA8, (uintptr_t)g_depth, RDEPTH_D24S8, TOP_W, TOP_H);
    render_set_viewport(0, 0, TOP_W, TOP_H);
    RFragState *f = render_frag_state();
    f->depth_test = 1; f->depth_func = 4; f->depth_write = 1; f->blend_enable = 1;
    render_frag_dirty();
    ROp fog;
    memset(&fog, 0, sizeof fog);
    fog.type = ROP_FOG;
    fog.u.fog.mode = 5;
    fog.u.fog.rgb[0] = 200; fog.u.fog.rgb[1] = 40;
    fog.u.fog.key = 0x51515151u;
    render_exec_op(&fog);
    render_set_program_variant(RPROG_H3D_DEFAULT, 0);   /* the real render/h3d.c extension (h3d_init) */
    FLEnv env;
    memset(&env, 0, sizeof env);
    env.enable = 1; env.nlights = 1; env.ambient[0] = 30;
    ROp fl = fraglight_op(FL_ENV, &env, sizeof env);
    render_exec_op(&fl);
    FLLutBind lb = {0, {0}, fraglight_lut_find(0x7777)};
    ROp flb = fraglight_op(FL_LUT, &lb, sizeof lb);
    render_exec_op(&flb);
    RTev tev;
    memset(&tev, 0, sizeof tev);
    for (int i = 0; i < 6; i++) { tev.stage[i].src_rgb[0] = i ? 15 : 1; tev.stage[i].src_a[0] = i ? 15 : 0; tev.stage[i].scale_rgb = 1; tev.stage[i].scale_a = 1; }
    render_set_tev(&tev);
    RTexUnit ur = tex_unit(g_rtt, 64, 64);
    render_set_texunit(0, &ur);
    RTexUnit u2 = tex_unit(g_tex2, 32, 32);
    render_set_texunit(1, &u2);
    render_set_texconfig(3, 0);
    float c[4] = {0.5f, 0.25f, 0.125f, 1.0f};
    render_set_vs_float(10, c, 1);
    geometry();
    render_draw(RPRIM_STRIP, 0, 4);
    float c2[4] = {0.75f, 0.5f, 0.25f, 1.0f};   /* uniforms differ between the draws */
    render_set_vs_float(10, c2, 1);
    render_draw_indexed(RPRIM_TRIANGLES, g_idx, 1, 6);
    render_set_program(RPROG_GR_DEFAULT);
    render_set_texconfig(0, 0);
    render_draw(RPRIM_TRIANGLES, 1, 3);
    h3d_call();   /* a model mesh: decoded blob CALL -> H3D_VTX + H3D_DRAW through render/h3d.c */
    fog.u.fog.mode = 0;
    render_exec_op(&fog);
    f = render_frag_state();
    f->blend_enable = 0;
    render_frag_dirty();

    /* the top screen's transfer (post-clear of the copied rows included) */
    render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_disp_top, TOP_W, TOP_H, RFMT_RGBA8, 0, 0);
}

static int captured_frame(uint32_t id, int flags) {
    interp_submission_begin(id);
    game_frame(flags);
    return interp_submission_seal((uintptr_t)g_disp_top);
}

/* ================================================================== snapshots */

static uint64_t canonical_textures_hash(void) {   /* every texture B did not create */
    uint64_t h = 1;
    for (GLuint t = 1; t < g_next_id; t++)
        if (g_tex[t].alive && !g_tex[t].replay) h = h_mix(h_mix(h, t), tex_content(t));
    return h;
}
typedef struct {
    size_t vbo_off, ibo_off;
    RStats st;
    uint64_t pend, sgen, cgen;
} Canon;
static void canon_get(Canon *c) {
    memset(c, 0, sizeof *c);
    render_debug_stream_offsets(&c->vbo_off, &c->ibo_off);
    c->st = render_debug_stats();
    c->pend = render_debug_pending_fills_hash();
    render_debug_spec_gens(&c->sgen, &c->cgen);
}
static uint64_t frame_result_hash(void) {
    uint64_t h = 3;
    h = h_mix(h, tex_content(render_debug_display_tex((uintptr_t)g_disp_top, NULL)));
    h = h_mix(h, tex_content(render_debug_display_tex((uintptr_t)g_disp_bot, NULL)));
    unsigned t = 0;
    render_debug_surface_fbo((uintptr_t)g_main, 0, &t); h = h_mix(h, tex_content(t));
    render_debug_surface_fbo((uintptr_t)g_depth, 1, &t); h = h_mix(h, tex_content(t));
    render_debug_surface_fbo((uintptr_t)g_rtt, 0, &t); h = h_mix(h, tex_content(t));
    render_debug_surface_fbo((uintptr_t)g_bot, 0, &t); h = h_mix(h, tex_content(t));
    return h;
}

/* ================================================================== B */

static int g_hook_calls, g_hook_bump_at = -1, g_hook_cfg;
static void *bump_thread(void *arg) {
    if (arg) interp_notify_cfg_change(); else interp_notify_inval();
    return NULL;
}
static void bump_from_thread(int cfg) {
    pthread_t th;
    pthread_create(&th, NULL, bump_thread, cfg ? (void *)1 : NULL);
    pthread_join(th, NULL);
}
static void node_hook(int node) {
    U(node);
    if (g_hook_calls++ == g_hook_bump_at) bump_from_thread(g_hook_cfg);
}
/* no replay-made object is bound anywhere in the GL context */
static int no_replay_bound(void) {
    for (int u = 0; u < 8; u++)
        if ((G.t2d[u] && g_tex[G.t2d[u]].replay) || (G.tcube[u] && g_tex[G.tcube[u]].replay)) return 0;
    if ((G.draw_fbo && g_fbo[G.draw_fbo].replay) || (G.read_fbo && g_fbo[G.read_fbo].replay)) return 0;
    return 1;
}
static int g_b_out_w = 400, g_b_out_h = 240;   /* the replay's scan-out size */
static InterpStatus run_b_at(float alpha, InterpFallback *why) {
    g_live_writes = g_replay_writes = g_b_draws = 0;
    g_hook_calls = 0;
    g_live_param_writes = 0;
    g_replay_live_atts = 0;
    g_replay_zs_tex = 0;
    GLuint samp0[8];
    memcpy(samp0, G.samp, sizeof samp0);
    float ga0[16][4];
    memcpy(ga0, G.ga, sizeof ga0);
    uint64_t vao0 = vao_hash();
    InterpStatus s = interp_replay_frame(alpha, g_b_out_w, g_b_out_h, why);
    /* the generic attribute values (context state) and every VAO the replay did not create: exactly as found */
    CHECK(!memcmp(ga0, G.ga, sizeof ga0));
    CHECK(vao_hash() == vao0);
    CHECK(g_live_param_writes == 0);   /* the replay never writes a parameter of an object canonical uses */
    CHECK(g_replay_live_atts == 0);    /* nor draws into a framebuffer with a canonical attachment */
    /* nor changes a unit's sampler binding: each is put back exactly (canonical binds none; a foreign one stays) */
    for (int u = 0; u < 8; u++) CHECK(G.samp[u] == samp0[u]);
    return s;
}
static InterpStatus run_b(InterpFallback *why) { return run_b_at(1.0f, why); }

/* the replay falls back, or reproduces exactly what canonical scanned out (invariant 1) */
static uint64_t top_now(void) { return tex_content(render_debug_display_tex((uintptr_t)g_disp_top, NULL)); }
static InterpStatus replay_exact_at(uint64_t top, InterpFallback *why, int line) {
    InterpStatus s = run_b(why);
    if (s == INTERP_REPLAYED && tex_content(render_replay_disp_tex(0)) != top) {
        fprintf(stderr, "FAIL %s:%d: replayed output differs from canonical\n", __FILE__, line);
        g_failures++;
    }
    return s;
}
#define replay_exact(top, why) replay_exact_at((top), (why), __LINE__)

/* ================================================================== tests */

static void test_sandbox_and_exactness(void) {
    /* warm-up frame: creates every surface and program (not captured) */
    game_frame(0);
    render_frame_end();

    unsigned cw0 = g_copy_write_specs;
    CHECK(captured_frame(1, 0) == 1);
    /* the seal's staging vertex / index upload goes through GL_COPY_WRITE_BUFFER: binding
       GL_ELEMENT_ARRAY_BUFFER would modify whichever VAO is bound (or fail with VAO 0 on core) */
    CHECK(g_copy_write_specs >= cw0 + 2);
    InterpFrameInfo fi;
    CHECK(interp_debug_frame_info(0, &fi) && fi.sealed && fi.eligible);
    /* the frame's H3D model draw was captured and is in the top output's closure (a rejected H3D capture makes
       the whole frame ineligible: the eligibility above already depends on it) */
    if (g_h3d_on) CHECK(fi.ext_draws > 0 && fi.kept_ext_draws == fi.ext_draws);
    uint64_t top_canon = tex_content(render_debug_display_tex((uintptr_t)g_disp_top, NULL));
    uint64_t canon_before = canonical_textures_hash();
    unsigned fog_canon = render_debug_fog_tex(0), fl_canon = fraglight_debug_tex(0);
    uint64_t fog_c0 = tex_content(fog_canon), fl_c0 = tex_content(fl_canon);
    Canon c0, c1;
    canon_get(&c0);
    GLuint prog_before = G.prog;

    InterpFallback why = INTERP_FB_COUNT;
    interp_debug_set_node_hook(node_hook);
    GState gs0, gs1;
    gstate_get(&gs0);
    CHECK(run_b(&why) == INTERP_REPLAYED);
    CHECK(why == INTERP_FB_NONE);
    /* the physical GL state is exactly the canonical one again (bindings of every unit, framebuffers, VAO, program,
       fixed-function state): nothing B bound stays bound */
    gstate_get(&gs1);
    CHECK(gstate_eq(&gs0, &gs1));
    CHECK(no_replay_bound());

    /* every kept H3D draw was replayed (from the frame's own staging) */
    if (g_h3d_on) CHECK(interp_debug_frame_info(0, &fi) && fi.replayed_ext_draws == fi.kept_ext_draws && fi.replayed_ext_draws > 0);
    /* 1. live attachments never writable in B; twins used, and exact */
    CHECK(g_live_writes == 0);
    CHECK(g_replay_writes > 0);
    CHECK(g_b_draws > 0);
    unsigned twin_top = render_replay_disp_tex(0);
    CHECK(twin_top != 0 && twin_top != render_debug_display_tex((uintptr_t)g_disp_top, NULL));
    CHECK(g_tex[twin_top].replay);
    CHECK(tex_content(twin_top) == top_canon);
    /* every replayed attachment ends as its canonical surface did, except the main colour buffer: the top
       transfer's post-clear is its own CLEAR node, and nothing in the frame reads g_main after it, so the
       closure prunes it - the twin holds what was scanned out */
    {
        unsigned ct = 0;
        CHECK(render_debug_twin_tex((uintptr_t)g_main, 0) != 0 && tex_content(render_debug_twin_tex((uintptr_t)g_main, 0)) == top_canon);
        render_debug_surface_fbo((uintptr_t)g_main, 0, &ct);
        CHECK(tex_content(ct) != top_canon);   /* canonical g_main was cleared */
        render_debug_surface_fbo((uintptr_t)g_depth, 1, &ct);
        CHECK(render_debug_twin_tex((uintptr_t)g_depth, 1) != 0 && tex_content(render_debug_twin_tex((uintptr_t)g_depth, 1)) == tex_content(ct));
        render_debug_surface_fbo((uintptr_t)g_rtt, 0, &ct);
        CHECK(render_debug_twin_tex((uintptr_t)g_rtt, 0) != 0 && tex_content(render_debug_twin_tex((uintptr_t)g_rtt, 0)) == tex_content(ct));
        CHECK(render_debug_twin_tex((uintptr_t)g_bot, 0) == 0);   /* pruned: never made */
    }

    /* 2. dedicated LUTs + presentation target; canonical textures untouched */
    CHECK(render_debug_fog_tex(1) != 0 && render_debug_fog_tex(1) != fog_canon && g_tex[render_debug_fog_tex(1)].replay);
    CHECK(fraglight_debug_tex(1) != 0 && fraglight_debug_tex(1) != fl_canon && g_tex[fraglight_debug_tex(1)].replay);
    CHECK(tex_content(fog_canon) == fog_c0 && tex_content(fl_canon) == fl_c0);
    CHECK(tex_content(render_debug_fog_tex(1)) == fog_c0);   /* the same LUT, in its own object */
    CHECK(interp_replay_output_tex() == render_replay_screen_tex(0) && interp_replay_output_tex() != 0);
    CHECK(g_tex[interp_replay_output_tex()].replay);
    CHECK(canonical_textures_hash() == canon_before);

    /* 3. canonical bookkeeping unperturbed */
    canon_get(&c1);
    CHECK(c1.vbo_off == c0.vbo_off && c1.ibo_off == c0.ibo_off);
    CHECK(!memcmp(&c1.st, &c0.st, sizeof c1.st));
    CHECK(c1.pend == c0.pend);
    CHECK(c1.sgen == c0.sgen && c1.cgen == c0.cgen);
    U(prog_before);

    /* 4. closure: the bottom pass is pruned, every kept node replayed */
    CHECK(fi.kept < fi.nodes);
    CHECK(fi.kept_draws < fi.draws);
    CHECK(g_hook_calls == (int)fi.kept);
    interp_debug_set_node_hook(NULL);
}

/* 3 (second half): C after B == C without B */
typedef struct { uint64_t result, trace; Canon canon; unsigned draws; int ok; } CResult;
/* end: render_frame_end between B (or its absence) and C; without it C's first command follows the replay
   directly and must not inherit any of B's GL state (programs, bindings, FBOs, VAOs, uniforms) */
/* half: B at alpha 0.5, paired with the previous frame (9) */
static void run_c_child(int with_b, int end, int half, CResult *out) {
    g_failures = 0;
    CHECK(captured_frame(9, 0) == 1);
    render_frame_end();
    CHECK(captured_frame(10, 0) == 1);
    if (with_b) {
        InterpFallback why;
        CHECK(run_b_at(half ? 0.5f : 1.0f, &why) == INTERP_REPLAYED);
        CHECK(interp_last_admit() == (half ? INTERP_ADMIT_PAIRED : INTERP_ADMIT_IDENTITY));
        CHECK(g_live_writes == 0);
    }
    if (end) render_frame_end();
    g_draw_trace = 0;
    unsigned d0 = g_draws;
    /* C: a changed vertex colour and texture bytes (the retained frame's texture is forked) */
    g_col[0] = 0.25f;
    g_tex1[5] ^= 0x5A;
    render_mem_written(g_tex1, sizeof g_tex1);
    CHECK(captured_frame(11, 0) == 1);
    render_frame_end();
    out->result = frame_result_hash();
    out->trace = g_draw_trace;
    out->draws = g_draws - d0;
    canon_get(&out->canon);
    out->ok = g_failures == 0;
}
static void test_c_identical_without_b(void) {
    CResult *res = mmap(NULL, 8 * sizeof(CResult), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    CHECK(res != MAP_FAILED);
    if (res == MAP_FAILED) return;
    memset(res, 0, 8 * sizeof *res);
    /* bit 0: with B; bit 1: no render_frame_end before C; bit 2: B at alpha 0.5 (paired) instead of 1 */
    for (int k = 0; k < 8; k++) {
        if ((k & 4) && !(k & 1)) continue;   /* no B: no alpha */
        fflush(stdout); fflush(stderr);
        pid_t pid = fork();
        if (pid == 0) { run_c_child(k & 1, !(k & 2), (k & 4) != 0, &res[k]); fflush(stdout); fflush(stderr); _exit(0); }
        int st = 0;
        waitpid(pid, &st, 0);
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    }
    for (int j = 0; j < 4; j++) {   /* without B (k) against B at alpha 1 (k + 1) and at alpha 0.5 (k + 5) */
        int k = j & 2;
        const CResult *a = &res[k], *b = &res[k + ((j & 1) ? 5 : 1)];
        CHECK(a->ok && b->ok);
        CHECK(a->draws > 0 && a->draws == b->draws);
        CHECK(a->trace == b->trace);
        CHECK(a->result == b->result);
        CHECK(a->canon.vbo_off == b->canon.vbo_off && a->canon.ibo_off == b->canon.ibo_off);
        CHECK(!memcmp(&a->canon.st, &b->canon.st, sizeof a->canon.st));
        CHECK(a->canon.pend == b->canon.pend);
        CHECK(a->canon.sgen == b->canon.sgen && a->canon.cgen == b->canon.cgen);
    }
    munmap(res, 8 * sizeof(CResult));
}

/* 27. alpha admission: alpha in (0, 1] or refused (canonical); below 1 the previous frame is paired with the current
   one only when it is sealed and eligible, the ids are consecutive, both were captured under the same render_cfg_gen and
   both pass the generation check - otherwise the replay snaps (the current frame exactly as at alpha 1) and counts why.
   Phase 0 has no interpolation scopes: a paired replay's output is the alpha 1 output, which is canonical A */
static void test_alpha_admission(void) {
    InterpFallback why;
    InterpPerf p0, p1;
    interp_reset();
    render_frame_end();
    interp_perf_get(&p0);
    /* no previous frame */
    CHECK(captured_frame(600, 0) == 1);
    uint64_t a = top_now();
    CHECK(run_b_at(0.5f, &why) == INTERP_REPLAYED && why == INTERP_FB_NONE);
    CHECK(interp_last_admit() == INTERP_ADMIT_SNAP_NO_PREV);
    CHECK(tex_content(render_replay_disp_tex(0)) == a);
    render_frame_end();
    /* consecutive, same configuration: paired; output identical to alpha 1 and to A */
    CHECK(captured_frame(601, 0) == 1);
    a = top_now();
    CHECK(run_b_at(1.0f, &why) == INTERP_REPLAYED);
    CHECK(interp_last_admit() == INTERP_ADMIT_IDENTITY);
    uint64_t disp1 = tex_content(render_replay_disp_tex(0)), out1 = tex_content(interp_replay_output_tex());
    CHECK(disp1 == a && interp_replay_output_tex() != 0);
    CHECK(run_b_at(0.5f, &why) == INTERP_REPLAYED && why == INTERP_FB_NONE);
    CHECK(interp_last_admit() == INTERP_ADMIT_PAIRED);
    CHECK(tex_content(render_replay_disp_tex(0)) == a);
    CHECK(interp_replay_output_tex() != 0 && tex_content(interp_replay_output_tex()) == out1);
    CHECK(run_b_at(1e-6f, &why) == INTERP_REPLAYED && interp_last_admit() == INTERP_ADMIT_PAIRED);
    CHECK(run_b_at(0.999f, &why) == INTERP_REPLAYED && interp_last_admit() == INTERP_ADMIT_PAIRED);
    /* refused: not finite, or outside (0, 1] - the canonical frame, nothing published */
    const float bad[] = {0.0f, -0.0f, -0.5f, 1.5f, 1.0000001f, NAN, INFINITY, -INFINITY};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        InterpPerf q0, q1;
        interp_perf_get(&q0);
        why = INTERP_FB_NONE;
        CHECK(run_b_at(bad[i], &why) == INTERP_CANONICAL && why == INTERP_FB_ALPHA);
        CHECK(interp_replay_output_tex() == 0);
        interp_perf_get(&q1);
        CHECK(q1.fallback[INTERP_FB_ALPHA] == q0.fallback[INTERP_FB_ALPHA] + 1 && q1.replayed == q0.replayed);
    }
    render_frame_end();
    /* a frame in between (submission id gap) */
    CHECK(captured_frame(603, 0) == 1);
    a = top_now();
    CHECK(run_b_at(0.5f, &why) == INTERP_REPLAYED && interp_last_admit() == INTERP_ADMIT_SNAP_ID_GAP);
    CHECK(tex_content(render_replay_disp_tex(0)) == a);
    render_frame_end();
    /* render_cfg_gen changed between the two captures */
    interp_notify_cfg_change();
    CHECK(captured_frame(604, 0) == 1);
    CHECK(run_b_at(0.5f, &why) == INTERP_REPLAYED && interp_last_admit() == INTERP_ADMIT_SNAP_CFG_GEN);
    render_frame_end();
    CHECK(captured_frame(605, 0) == 1);   /* both under the new generation */
    CHECK(run_b_at(0.5f, &why) == INTERP_REPLAYED && interp_last_admit() == INTERP_ADMIT_PAIRED);
    render_frame_end();
    /* an invalidation between the previous frame's capture and the current one: the previous fails its check */
    interp_notify_inval();
    CHECK(captured_frame(606, 0) == 1);
    a = top_now();
    CHECK(run_b_at(0.5f, &why) == INTERP_REPLAYED && interp_last_admit() == INTERP_ADMIT_SNAP_PREV_GENS);
    CHECK(tex_content(render_replay_disp_tex(0)) == a);
    render_frame_end();
    /* an invalidation between the seal and the replay: the current frame itself is stale - the whole replay falls back */
    CHECK(captured_frame(607, 0) == 1);
    CHECK(run_b_at(0.5f, &why) == INTERP_REPLAYED && interp_last_admit() == INTERP_ADMIT_PAIRED);
    bump_from_thread(0);
    CHECK(run_b_at(0.5f, &why) == INTERP_CANONICAL && why == INTERP_FB_INVAL_GEN);
    CHECK(interp_replay_output_tex() == 0);
    render_frame_end();
    /* an ineligible previous frame (no top output) */
    interp_submission_begin(608);
    game_frame(0);
    CHECK(interp_submission_seal(0) == 0);
    CHECK(captured_frame(609, 0) == 1);
    CHECK(run_b_at(0.5f, &why) == INTERP_REPLAYED && interp_last_admit() == INTERP_ADMIT_SNAP_PREV_INELIGIBLE);
    render_frame_end();
    /* counted: paired vs snapped, by reason */
    interp_perf_get(&p1);
    CHECK(p1.paired == p0.paired + 5);
    CHECK(p1.snapped == p0.snapped + 5);
    CHECK(p1.admit[INTERP_ADMIT_PAIRED] == p0.admit[INTERP_ADMIT_PAIRED] + 5);
    CHECK(p1.admit[INTERP_ADMIT_IDENTITY] == p0.admit[INTERP_ADMIT_IDENTITY] + 1);
    for (int r = INTERP_ADMIT_SNAP_NO_PREV; r < INTERP_ADMIT_COUNT; r++) CHECK(p1.admit[r] == p0.admit[r] + 1);
    FILE *f = tmpfile();
    if (f) {   /* the perf report names them */
        interp_perf_report(f);
        long n = ftell(f);
        char *buf = n > 0 ? calloc(1, (size_t)n + 1) : NULL;
        if (buf) {
            rewind(f);
            CHECK(fread(buf, 1, (size_t)n, f) == (size_t)n);
            CHECK(strstr(buf, "paired 5") != NULL || p0.paired != 0);
            CHECK(strstr(buf, "prev-ineligible 1") != NULL || p0.admit[INTERP_ADMIT_SNAP_PREV_INELIGIBLE] != 0);
            free(buf);
        }
        fclose(f);
    }
}

/* 28. a frame's retirement stamp (the fence after the last replay that used it) survives its rotation to previous, and a
   paired replay - which uses the previous frame as well - moves the previous frame's stamp to its own fence */
static void test_alpha_prev_stamp(void) {
    InterpFallback why;
    InterpFrameInfo c, pv;
    CHECK(captured_frame(620, 0) == 1);
    CHECK(run_b(&why) == INTERP_REPLAYED);
    CHECK(interp_debug_frame_info(0, &c) && c.last_replay_fence != 0);
    uint64_t f620 = c.last_replay_fence;
    render_frame_end();
    CHECK(captured_frame(621, 0) == 1);
    CHECK(interp_debug_frame_info(1, &pv) && pv.submission_id == 620 && pv.last_replay_fence == f620);
    CHECK(run_b_at(0.5f, &why) == INTERP_REPLAYED && interp_last_admit() == INTERP_ADMIT_PAIRED);
    CHECK(interp_debug_frame_info(0, &c) && interp_debug_frame_info(1, &pv));
    CHECK(c.last_replay_fence > f620 && pv.last_replay_fence == c.last_replay_fence);
    uint64_t f621 = c.last_replay_fence;
    render_frame_end();
    /* a snapped replay does not use the previous frame: its stamp stays */
    CHECK(captured_frame(623, 0) == 1);
    CHECK(run_b_at(0.5f, &why) == INTERP_REPLAYED && interp_last_admit() == INTERP_ADMIT_SNAP_ID_GAP);
    CHECK(interp_debug_frame_info(1, &pv) && pv.submission_id == 621 && pv.last_replay_fence == f621);
    CHECK(interp_debug_frame_info(0, &c) && c.last_replay_fence > f621);
    render_frame_end();
}

/* 4 (second half): reads of attachments from before the capture */
static void test_uncaptured_dependencies(void) {
    InterpFrameInfo fi;
    interp_debug_set_seeding(0);
    CHECK(captured_frame(20, 1) == 0);
    CHECK(interp_debug_frame_info(0, &fi) && !fi.eligible && fi.why == INTERP_FB_UNCAPTURED_DEP);
    InterpFallback why;
    CHECK(run_b(&why) == INTERP_CANONICAL && why == INTERP_FB_UNCAPTURED_DEP);
    CHECK(interp_replay_output_tex() == 0);
    render_frame_end();

    interp_debug_set_seeding(1);
    CHECK(captured_frame(21, 1) == 1);
    CHECK(interp_debug_frame_info(0, &fi) && fi.eligible && fi.seeds_needed > 0);
    uint64_t top = tex_content(render_debug_display_tex((uintptr_t)g_disp_top, NULL));
    CHECK(run_b(&why) == INTERP_REPLAYED);
    CHECK(g_live_writes == 0);
    CHECK(tex_content(render_replay_disp_tex(0)) == top);   /* seeded: still exact */
    render_frame_end();
}

/* 5. concurrent generation bumps */
static void *capture_bump_thread(void *arg) { U(arg); interp_notify_inval(); return NULL; }
static void test_concurrent_generations(void) {
    InterpFallback why;
    InterpFrameInfo fi;
    Canon c0, c1;

    /* during the capture (another thread: a loader) */
    interp_submission_begin(30);
    game_frame(0);
    pthread_t th;
    pthread_create(&th, NULL, capture_bump_thread, NULL);
    pthread_join(th, NULL);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 0);
    CHECK(interp_debug_frame_info(0, &fi) && fi.why == INTERP_FB_INVAL_GEN);
    CHECK(run_b(&why) == INTERP_CANONICAL && why == INTERP_FB_INVAL_GEN);
    render_frame_end();

    /* after the seal: configuration */
    CHECK(captured_frame(31, 0) == 1);
    bump_from_thread(1);
    CHECK(run_b(&why) == INTERP_CANONICAL && why == INTERP_FB_CFG_GEN);
    CHECK(interp_replay_output_tex() == 0);
    render_frame_end();

    /* in the middle of the replay: the whole frame falls back, the canonical state is untouched */
    for (int cfg = 0; cfg < 2; cfg++) {
        CHECK(captured_frame(32 + (uint32_t)cfg, 0) == 1);
        canon_get(&c0);
        uint64_t canon_before = canonical_textures_hash();
        interp_debug_set_node_hook(node_hook);
        g_hook_bump_at = 2;
        g_hook_cfg = cfg;
        CHECK(run_b(&why) == INTERP_CANONICAL);
        CHECK(why == (cfg ? INTERP_FB_CFG_GEN : INTERP_FB_INVAL_GEN));
        CHECK(g_hook_calls == 3);   /* stopped right at the next node */
        CHECK(interp_replay_output_tex() == 0);
        CHECK(g_live_writes == 0);
        canon_get(&c1);
        CHECK(!memcmp(&c0, &c1, sizeof c0));
        CHECK(canonical_textures_hash() == canon_before);
        g_hook_bump_at = -1;
        interp_debug_set_node_hook(NULL);
        render_frame_end();
    }

    /* render_mem_written never bumps: a DMA into a texture is ordered with the submission (the capture keeps
       its own copies); configuration changes do */
    uint32_t g0 = interp_inval_gen(), k0 = interp_cfg_gen();
    render_mem_written(g_tex2, 16);
    CHECK(interp_inval_gen() == g0);
    render_set_widescreen(427);
    CHECK(interp_cfg_gen() != k0);
    render_set_widescreen(400);
    render_frame_end();
    game_frame(0);   /* widescreen surfaces re-made */
    render_frame_end();
}

/* 6. a texture object a retained frame samples is mutated IN PLACE by canonical (the same object canonical always
   uses): the retained frame becomes ineligible (TEX_MUTATED) - never replayed against content other than its own;
   replay-owned objects retire behind their fences */
static size_t tex_index_of(const void *addr) {
    size_t n = render_debug_tex_count();
    for (size_t i = 0; i < n; i++) {
        uintptr_t a = 0;
        render_debug_tex_info(i, &a, NULL, NULL, NULL, NULL, NULL);
        if (a == (uintptr_t)addr) return i;
    }
    return (size_t)-1;
}
static uint32_t tp_seq_of(size_t idx) {
    uint32_t seq = 0;
    for (int i = 0; i < g_tp.nreq; i++) if (g_tp.req[i].tag == idx) seq = g_tp.req[i].seq;
    return seq;
}
static void test_texture_retirement(void) {
    g_tp.active = 1;
    g_tp.async = 1;
    g_tp.nreq = 0;
    g_tex2[0] ^= 0x33;
    render_mem_written(g_tex2, sizeof g_tex2);   /* re-upload: queues a texture-pack request */
    CHECK(captured_frame(40, 0) == 1);
    InterpFrameInfo fi;
    CHECK(interp_debug_frame_info(0, &fi) && fi.texrefs > 0);
    CHECK(g_tp.nreq > 0);
    size_t idx = tex_index_of(g_tex2);
    CHECK(idx != (size_t)-1);
    if (idx == (size_t)-1) return;
    GLuint old = render_debug_tex_gl(idx);
    CHECK(interp_active_texture_referenced(old));
    uint32_t seq = tp_seq_of(idx);
    CHECK(seq != 0);
    TexpackResult r = {idx, seq, 64, 64, calloc(64 * 64, 4)};
    g_tp.ready[g_tp.nready++] = r;
    render_frame_end();   /* tp_drain: the replacement goes into the entry's OWN object */
    GLuint now = render_debug_tex_gl(idx);
    CHECK(now == old && g_tex[now].alive && !g_tex[now].deleted && g_tex[now].w == 64);
    CHECK(interp_debug_frame_info(0, &fi) && !fi.eligible && fi.why == INTERP_FB_TEX_MUTATED);
    InterpFallback why;
    CHECK(run_b(&why) == INTERP_CANONICAL && why == INTERP_FB_TEX_MUTATED);
    CHECK(interp_replay_output_tex() == 0);
    render_frame_end();
    g_tp.active = 0;
    CHECK(captured_frame(41, 0) == 1);   /* a fresh capture names the mutated object and replays it */
    uint64_t top = tex_content(render_debug_display_tex((uintptr_t)g_disp_top, NULL));
    /* GPT 6.3 Astra review of #136, F4: the previous frame (40) sealed eligible and lost eligibility only to an in-place
       texture write after its seal. Pairing takes no texture from it (Phase 1: host metadata and its retained vertex
       buffers only): paired, counted apart */
    InterpPerf q0, q1;
    interp_perf_get(&q0);
    CHECK(run_b_at(0.5f, &why) == INTERP_REPLAYED && interp_last_admit() == INTERP_ADMIT_PAIRED);
    interp_perf_get(&q1);
    CHECK(q1.paired_prev_tex == q0.paired_prev_tex + 1);
    CHECK(tex_content(render_replay_disp_tex(0)) == top);
    CHECK(run_b(&why) == INTERP_REPLAYED);
    CHECK(tex_content(render_replay_disp_tex(0)) == top);
    render_frame_end();
    /* ... but a texture sampled and then written in place within the same submission fails that capture (truncated: no
       closure, no uploaded vertices) even though its reason is TEX_MUTATED too: never paired with */
    {
        GLuint tx = render_debug_tex_gl(idx);
        interp_submission_begin(42);
        game_frame(0);
        interp_texture_mutated(tx);
        CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 0);
        CHECK(interp_debug_frame_info(0, &fi) && !fi.eligible && fi.why == INTERP_FB_TEX_MUTATED);
        render_frame_end();
        CHECK(captured_frame(43, 0) == 1);
        interp_perf_get(&q0);
        CHECK(run_b_at(0.5f, &why) == INTERP_REPLAYED && interp_last_admit() == INTERP_ADMIT_SNAP_PREV_INELIGIBLE);
        interp_perf_get(&q1);
        CHECK(q1.paired_prev_tex == q0.paired_prev_tex);
        render_frame_end();
    }
    g_fence_signaled = 0;
    g_fence_upto = g_fences;

    /* independent fence points: two objects retired one maintenance apart, signalled one at a time */
    {
        GLuint a = 0, b = 0;
        mk_glGenTextures(1, &a);
        mk_glGenTextures(1, &b);
        interp_retire_texture(a);
        render_frame_end();
        uintptr_t fa = g_fences;
        interp_retire_texture(b);
        render_frame_end();
        uintptr_t fb = g_fences;
        CHECK(fb > fa);
        CHECK(!g_tex[a].deleted && !g_tex[b].deleted);
        g_fence_upto = fa;
        render_frame_end();
        CHECK(g_tex[a].deleted && !g_tex[b].deleted);
        g_fence_upto = fb;
        render_frame_end();
        CHECK(g_tex[b].deleted);
    }
    g_fence_signaled = 1;
    g_fence_upto = 0;
    render_frame_end();
    CHECK(interp_retire_pending() == 0);

    /* no glFenceSync: a bounded grace of maintenance calls, never an instant delete */
    {
        GLuint c = 0;
        mk_glGenTextures(1, &c);
        interp_debug_set_fences(0);
        interp_retire_texture(c);
        render_frame_end();
        CHECK(!g_tex[c].deleted);
        int n = 1;
        while (!g_tex[c].deleted && n < 10) { render_frame_end(); n++; }
        CHECK(g_tex[c].deleted && n >= INTERP_NULL_FENCE_GRACE);
        interp_debug_set_fences(1);
    }

    /* a same-content re-upload (a DMA rewriting identical bytes) keeps the object and the shown
       replacement: no fork, no new texture-pack request */
    {
        g_tp.active = 1;
        GLuint gl0 = render_debug_tex_gl(idx);
        CHECK(captured_frame(43, 0) == 1);   /* names gl0 */
        render_frame_end();
        g_tp.nreq = 0;
        /* past g_tex1's mip-chain bound (it ends inside g_tex2: that entry is dirtied too) */
        render_mem_written(g_tex2 + 1024, sizeof g_tex2 - 1024);
        CHECK(captured_frame(44, 0) == 1);
        CHECK(render_debug_tex_gl(idx) == gl0 && g_tex[gl0].w == 64 && !g_tex[gl0].deleted);
        CHECK(interp_debug_frame_info(1, &fi) && fi.submission_id == 43 && fi.eligible);   /* nothing mutated */
        CHECK(g_tp.nreq == 0);
        render_frame_end();
    }

    /* an oversized replacement (beyond GL_MAX_TEXTURE_SIZE) is rejected before anything is touched: the entry keeps
       its object and content, the retained frame naming it stays eligible */
    {
        g_tex2[1] ^= 0x11;
        render_mem_written(g_tex2, sizeof g_tex2);
        g_tp.nreq = 0;
        CHECK(captured_frame(45, 0) == 1);
        uint32_t sq = tp_seq_of(idx);
        CHECK(sq != 0);
        GLuint gl0 = render_debug_tex_gl(idx);
        uint64_t c0 = tex_content(gl0);
        CHECK(interp_active_texture_referenced(gl0));
        TexpackResult big = {idx, sq, 128, 64, calloc(128 * 64, 4)};
        g_tp.ready[g_tp.nready++] = big;
        render_frame_end();
        CHECK(render_debug_tex_gl(idx) == gl0 && g_tex[gl0].alive && !g_tex[gl0].deleted && tex_content(gl0) == c0);
        InterpFallback why;
        CHECK(run_b(&why) == INTERP_REPLAYED);
        render_frame_end();
        g_tp.active = 0;
    }
}

/* ================================================================== review regressions */

static uint32_t g_inval0;
static int inval_bumped(void) { uint32_t g = interp_inval_gen(); int b = g != g_inval0; g_inval0 = g; return b; }

static void draw_quad(uintptr_t color, uintptr_t depth, int dtest, int dwrite) {
    render_set_target(color, RFMT_RGBA8, depth, RDEPTH_D24S8, TOP_W, TOP_H);
    render_set_viewport(0, 0, TOP_W, TOP_H);
    RFragState *f = render_frag_state();
    f->depth_test = (uint8_t)dtest; f->depth_func = 4; f->depth_write = (uint8_t)dwrite; f->blend_enable = 0;
    render_frag_dirty();
    render_set_program(RPROG_GR_DEFAULT);
    render_set_texconfig(0, 0);
    geometry();
    render_draw(RPRIM_STRIP, 0, 4);
}

/* 8. strict-profile faults: a staging upload failure and an incomplete replay FBO fall back cleanly */
static void test_resource_failures(void) {
    InterpFrameInfo fi;
    InterpFallback why;
    g_inject_upload_oom = 1;
    CHECK(captured_frame(50, 0) == 0);
    CHECK(g_inject_upload_oom == 0);   /* the staging upload was reached */
    CHECK(interp_debug_frame_info(0, &fi) && fi.sealed && !fi.eligible && fi.why == INTERP_FB_MISSING_RESOURCE);
    CHECK(run_b(&why) == INTERP_CANONICAL && why == INTERP_FB_MISSING_RESOURCE);
    CHECK(interp_replay_output_tex() == 0);
    render_frame_end();
    /* recovers on the next frame (the staging buffers are re-specified) */
    CHECK(captured_frame(51, 0) == 1);
    uint64_t top = tex_content(render_debug_display_tex((uintptr_t)g_disp_top, NULL));
    CHECK(run_b(&why) == INTERP_REPLAYED);
    CHECK(tex_content(render_replay_disp_tex(0)) == top);
    render_frame_end();

    /* replay FBOs that come back incomplete: no draw lands anywhere, the frame falls back. g_aux has never
       been replayed: its twin (and FBO) is made by this replay */
    interp_submission_begin(52);
    render_fill(g_aux, sizeof g_aux, 0x000000FFu, 32);
    draw_quad((uintptr_t)g_aux, 0, 0, 0);
    render_transfer(g_aux, TOP_W, TOP_H, RFMT_RGBA8, g_disp_top, TOP_W, TOP_H, RFMT_RGBA8, 0, 0);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    Canon c0, c1;
    canon_get(&c0);
    uint64_t canon_before = canonical_textures_hash();
    g_inject_fbo_incomplete = 1;
    CHECK(run_b(&why) == INTERP_CANONICAL);
    g_inject_fbo_incomplete = 0;
    CHECK(why != INTERP_FB_NONE);
    CHECK(g_live_writes == 0);
    CHECK(interp_replay_output_tex() == 0);
    canon_get(&c1);
    CHECK(!memcmp(&c0, &c1, sizeof c0));
    CHECK(canonical_textures_hash() == canon_before);
    render_frame_end();
    interp_submission_begin(53);
    render_fill(g_aux, sizeof g_aux, 0x000000FFu, 32);
    draw_quad((uintptr_t)g_aux, 0, 0, 0);
    render_transfer(g_aux, TOP_W, TOP_H, RFMT_RGBA8, g_disp_top, TOP_W, TOP_H, RFMT_RGBA8, 0, 0);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    top = tex_content(render_debug_display_tex((uintptr_t)g_disp_top, NULL));
    CHECK(run_b(&why) == INTERP_REPLAYED);
    CHECK(tex_content(render_replay_disp_tex(0)) == top);
    render_frame_end();
}

/* 9. the shared render buffer: the bottom screen from +80 rows of g_main, its post-transfer clear (a CLEAR
   node) read back by the top pass that follows; the bottom display itself is pruned */
static void test_shared_buffer_clear(void) {
    InterpFrameInfo fi;
    InterpFallback why;
    interp_submission_begin(60);
    render_fill(g_main, sizeof g_main, 0x101010FFu, 32);
    render_fill(g_depth, sizeof g_depth, 0x00FFFFFFu, 32);
    draw_quad((uintptr_t)g_main, (uintptr_t)g_depth, 1, 1);
    render_transfer(g_main + 80 * TOP_W * 4, TOP_W, 320, RFMT_RGBA8, g_disp_bot, TOP_W, 320, RFMT_RGBA8, 0, 0);
    g_col[1] = 0.5f;
    draw_quad((uintptr_t)g_main, (uintptr_t)g_depth, 1, 1);   /* loads g_main: after the clear */
    g_col[1] = 0.0f;
    render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_disp_top, TOP_W, TOP_H, RFMT_RGBA8, 0, 0);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    CHECK(interp_debug_frame_info(0, &fi) && fi.eligible && fi.kept < fi.nodes);
    uint64_t top = tex_content(render_debug_display_tex((uintptr_t)g_disp_top, NULL));
    CHECK(run_b(&why) == INTERP_REPLAYED);
    CHECK(g_live_writes == 0);
    CHECK(tex_content(render_replay_disp_tex(0)) == top);
    CHECK(render_debug_twin_display_tex((uintptr_t)g_disp_bot) == 0);   /* pruned */
    render_frame_end();
}

/* 9. a draw that tests depth but writes neither depth nor the shared depth's stencil only reads it: its
   colour target (g_aux2, never read by the output) is pruned, the shared depth is not versioned by it */
static void test_readonly_depth(void) {
    InterpFallback why;
    interp_submission_begin(61);
    render_fill(g_main, sizeof g_main, 0x101010FFu, 32);
    render_fill(g_depth, sizeof g_depth, 0x00FFFFFFu, 32);
    render_fill(g_aux2, sizeof g_aux2, 0x000000FFu, 32);
    draw_quad((uintptr_t)g_main, (uintptr_t)g_depth, 1, 1);
    draw_quad((uintptr_t)g_aux2, (uintptr_t)g_depth, 1, 0);    /* depth read only */
    g_col[2] = 0.5f;
    draw_quad((uintptr_t)g_main, (uintptr_t)g_depth, 1, 1);
    g_col[2] = 0.0f;
    render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_disp_top, TOP_W, TOP_H, RFMT_RGBA8, 0, 0);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    uint64_t top = tex_content(render_debug_display_tex((uintptr_t)g_disp_top, NULL));
    unsigned cd = 0;
    render_debug_surface_fbo((uintptr_t)g_depth, 1, &cd);
    CHECK(run_b(&why) == INTERP_REPLAYED);
    CHECK(tex_content(render_replay_disp_tex(0)) == top);
    CHECK(render_debug_twin_tex((uintptr_t)g_aux2, 0) == 0);
    CHECK(render_debug_twin_tex((uintptr_t)g_depth, 1) != 0 && tex_content(render_debug_twin_tex((uintptr_t)g_depth, 1)) == tex_content(cd));
    render_frame_end();
}

/* 9. a draw sampling its own colour attachment (RTT self-feedback) is never captured */
static void test_self_feedback(void) {
    InterpFrameInfo fi;
    interp_submission_begin(62);
    render_fill(g_rtt, sizeof g_rtt, 0x000000FFu, 32);
    render_set_target((uintptr_t)g_rtt, RFMT_RGBA8, 0, 0, 64, 64);
    render_set_viewport(0, 0, 64, 64);
    render_set_program(RPROG_GR_DEFAULT);
    RFragState *f = render_frag_state();
    f->depth_test = 0; f->depth_write = 0;
    render_frag_dirty();
    RTexUnit u = tex_unit(g_rtt, 64, 64);
    render_set_texunit(0, &u);
    render_set_texconfig(1, 0);
    geometry();
    render_draw(RPRIM_STRIP, 0, 4);
    render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_disp_top, TOP_W, TOP_H, RFMT_RGBA8, 0, 0);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 0);
    CHECK(interp_debug_frame_info(0, &fi) && !fi.eligible && fi.why == INTERP_FB_UNCAPTURED_DRAW);
    render_frame_end();
}

/* 12. a cube unit after a 2D draw on the same unit: the unit's GL_TEXTURE_2D binding replays as captured */
static void test_cube_pair(void) {
    InterpFallback why;
    for (int i = 0; i < 6; i++) for (size_t k = 0; k < sizeof g_cube[i]; k++) g_cube[i][k] = (uint8_t)(k * 3 + (size_t)i * 41);
    interp_submission_begin(63);
    render_fill(g_main, sizeof g_main, 0x101010FFu, 32);
    render_set_target((uintptr_t)g_main, RFMT_RGBA8, 0, 0, TOP_W, TOP_H);
    render_set_viewport(0, 0, TOP_W, TOP_H);
    RFragState *f = render_frag_state();
    f->depth_test = 0; f->depth_write = 0;
    render_frag_dirty();
    render_set_program(RPROG_GR_DEFAULT);
    RTexUnit u1 = tex_unit(g_tex1, 16, 16);
    render_set_texunit(0, &u1);
    render_set_texconfig(1, 0);
    geometry();
    render_draw(RPRIM_STRIP, 0, 4);
    RTexUnit uc = tex_unit(g_cube[0], 16, 16);
    uc.type = 1;
    for (int i = 0; i < 6; i++) uc.cube[i] = (uintptr_t)g_cube[i];
    render_set_texunit(0, &uc);
    render_draw(RPRIM_TRIANGLES, 1, 3);
    render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_disp_top, TOP_W, TOP_H, RFMT_RGBA8, 0, 0);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    uint64_t top = tex_content(render_debug_display_tex((uintptr_t)g_disp_top, NULL));
    CHECK(run_b(&why) == INTERP_REPLAYED);
    CHECK(tex_content(render_replay_disp_tex(0)) == top);
    render_set_texunit(0, &u1);
    render_frame_end();
}

/* 10. invalidation only when retained content really changes */
static void post_hook_inval(void) { bump_from_thread(0); }
static void post_hook_cfg(void) { bump_from_thread(1); }
static void test_invalidation(void) {
    InterpFallback why;
    InterpFrameInfo fi;
    ROp op;
    memset(&op, 0, sizeof op);
    op.type = ROP_FOG;
    g_inval0 = interp_inval_gen();

    /* a NEW fog key bumps (review #4 C3: a frame captured before it resolved the key as unknown - fog off) */
    render_fog_lut_set(0x0BADF00Du, g_fog_lut);
    CHECK(inval_bumped());
    /* inside a submission: a texture DMA, an unchanged fog key (re-registered), a new LUT handle, an
       identical LUT, a new H3D decode, a non-overlapping forget: the capture stays eligible */
    interp_submission_begin(70);
    game_frame(0);
    render_mem_written(g_tex2, 16);
    render_fog_lut_set(0x51515151u, g_fog_lut);
    render_fog_lut_set(0x0BADF00Du, g_fog_lut);
    fraglight_lut_set(0x7777, (const float(*)[2])g_fl_lut);
    fraglight_lut_set(0x8888, (const float(*)[2])g_fl_lut);
    h3d_blob_set(0x20005000u, 64, &op, 1);
    h3d_blob_set(0x20005000u, 64, &op, 1);
    h3d_forget_range(0x30000000u, 0x30001000u);
    h3d_blob_drop(0x20009000u);
    CHECK(!inval_bumped());
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    CHECK(interp_debug_frame_info(0, &fi) && fi.eligible);
    CHECK(run_b(&why) == INTERP_REPLAYED);
    /* fragment-lighting rows replayed from the capture's immutable copies */
    CHECK(fraglight_debug_tex(1) != 0 && tex_content(fraglight_debug_tex(1)) == tex_content(fraglight_debug_tex(0)));
    render_frame_end();

    /* each real change bumps exactly when it happens */
    float lut2[128][2];
    memcpy(lut2, g_fog_lut, sizeof lut2);
    lut2[3][0] += 0.5f;
    render_fog_lut_set(0x0BADF00Du, lut2);
    CHECK(inval_bumped());
    float fl2[256][2];
    memcpy(fl2, g_fl_lut, sizeof fl2);
    fl2[9][0] += 0.25f;
    fraglight_lut_set(0x8888, (const float(*)[2])fl2);
    CHECK(inval_bumped());
    op.u.fog.mode = 3;
    h3d_blob_set(0x20005000u, 64, &op, 1);
    CHECK(inval_bumped());
    h3d_forget_range(0x20005000u, 0x20005001u);
    CHECK(inval_bumped());
    h3d_forget_range(0x20005000u, 0x20005001u);   /* already gone */
    CHECK(!inval_bumped());
    h3d_blob_set(0x20006000u, 64, &op, 1);
    CHECK(!inval_bumped());
    h3d_blob_drop(0x20006000u);
    CHECK(inval_bumped());

    /* a retained frame whose fragment-lighting LUT changes after the seal falls back */
    CHECK(captured_frame(71, 0) == 1);
    fraglight_lut_set(0x7777, (const float(*)[2])fl2);
    CHECK(run_b(&why) == INTERP_CANONICAL && why == INTERP_FB_INVAL_GEN);
    render_frame_end();
    fraglight_lut_set(0x7777, (const float(*)[2])g_fl_lut);
    inval_bumped();

    /* a bump that lands after the scan-out but before the result is published (post hook) */
    for (int cfg = 0; cfg < 2; cfg++) {
        CHECK(captured_frame(72 + (uint32_t)cfg, 0) == 1);
        interp_debug_set_post_hook(cfg ? post_hook_cfg : post_hook_inval);
        CHECK(run_b(&why) == INTERP_CANONICAL);
        CHECK(why == (cfg ? INTERP_FB_CFG_GEN : INTERP_FB_INVAL_GEN));
        CHECK(interp_replay_output_tex() == 0);
        CHECK(g_live_writes == 0);
        interp_debug_set_post_hook(NULL);
        render_frame_end();
    }
    inval_bumped();
}


/* ================================================================== review regressions (2) */

/* 5. H3D model draws through the real extension: captured into the frame, replayed from the bytes the canonical GL
   buffers were specified with - not from guest memory the CPU rewrote afterwards without announcing it */
static void test_h3d_replay(void) {
    if (!g_h3d_on) return;
    InterpFrameInfo fi;
    InterpFallback why;
    CHECK(captured_frame(80, 0) == 1);
    CHECK(interp_debug_frame_info(0, &fi) && fi.eligible && fi.ext_draws > 0 && fi.kept_ext_draws == fi.ext_draws);
    uint64_t top = tex_content(render_debug_display_tex((uintptr_t)g_disp_top, NULL));
    float saved = g_h3d_pos[2];
    g_h3d_pos[2] = 0.75f;   /* guest RAM changes after the capture (no render_mem_written) */
    CHECK(run_b(&why) == INTERP_REPLAYED);
    CHECK(g_live_writes == 0);
    CHECK(tex_content(render_replay_disp_tex(0)) == top);
    CHECK(interp_debug_frame_info(0, &fi) && fi.replayed_ext_draws == fi.kept_ext_draws && fi.replayed_ext_draws > 0);
    g_h3d_pos[2] = saved;
    render_frame_end();
    /* sensitivity: the H3D draw matters to the output (a different mesh gives a different top screen) */
    g_h3d_pos[1] = 0.5f;
    h3d_forget_range((uintptr_t)g_h3d_pos, (uintptr_t)g_h3d_pos + 4);   /* re-upload */
    CHECK(captured_frame(81, 0) == 1);
    CHECK(tex_content(render_debug_display_tex((uintptr_t)g_disp_top, NULL)) != top);
    g_h3d_pos[1] = 0.0f;
    h3d_forget_range((uintptr_t)g_h3d_pos, (uintptr_t)g_h3d_pos + 4);
    render_frame_end();
}

/* 1. an H3D forget whose range starts INSIDE an existing blob / index buffer / vertex buffer overlaps it */
static void test_h3d_forget_overlap(void) {
    ROp op;
    memset(&op, 0, sizeof op);
    op.type = ROP_FOG;
    g_inval0 = interp_inval_gen();
    h3d_blob_set(0x20007000u, 0x100, &op, 1);
    CHECK(!inval_bumped());
    h3d_forget_range(0x20007080u, 0x20007090u);   /* inside the blob, past its base */
    CHECK(inval_bumped());
    CHECK(!h3d_blob_known(0x20007000u));
    h3d_forget_range(0x20007100u, 0x20007200u);   /* adjacent, not overlapping */
    CHECK(!inval_bumped());
    if (!g_h3d_on) return;
    /* the model's index / vertex buffers (uploaded by the captured frames above): a range starting inside them */
    h3d_forget_range((uintptr_t)(g_low + 0x400 + 4), (uintptr_t)(g_low + 0x400 + 6));
    CHECK(inval_bumped());
    h3d_forget_range((uintptr_t)g_h3d_pos + 30, (uintptr_t)g_h3d_pos + 31);
    CHECK(inval_bumped());
    render_frame_end();
}

/* 3a. a draw with depth AND stencil tests off does not depend on its depth attachment's version: with seeding off
   (an unseeded depth from before the capture) it is still eligible and exact. The replayed draw still has a depth /
   stencil attachment, as the canonical one had (a content-free twin: no seed): a rasteriser may take another path
   for a colour-only framebuffer (llvmpipe: no zsbuf permits its linear rasteriser and guard-band clipping, a few
   pixels off by one - ALBW_INTERP_VERIFY mismatches) */
static void test_depth_untested(void) {
    InterpFrameInfo fi;
    InterpFallback why;
    interp_debug_set_seeding(0);
    interp_submission_begin(82);
    render_fill(g_aux, sizeof g_aux, 0x000000FFu, 32);
    g_canon_zs_draws = g_replay_zs_draws = 0;
    draw_quad((uintptr_t)g_aux, (uintptr_t)g_depth, 0, 0);   /* g_depth bound, never tested / written / filled */
    CHECK(g_canon_zs_draws == 1);   /* the canonical framebuffer has the depth attachment */
    render_transfer(g_aux, TOP_W, TOP_H, RFMT_RGBA8, g_disp_top, TOP_W, TOP_H, RFMT_RGBA8, 0, 0);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    CHECK(interp_debug_frame_info(0, &fi) && fi.eligible && fi.seeds_needed == 0);
    interp_debug_set_seeding(1);
    uint64_t top = tex_content(render_debug_display_tex((uintptr_t)g_disp_top, NULL));
    CHECK(run_b(&why) == INTERP_REPLAYED);
    CHECK(g_live_writes == 0);
    CHECK(tex_content(render_replay_disp_tex(0)) == top);
    CHECK(g_replay_zs_draws == 1);   /* the same framebuffer configuration as the canonical draw's */
    /* and that attachment is g_depth's replay-owned twin, never the canonical depth texture (a twin of it may already
       exist from an earlier test: the draw's own attachment is compared) */
    unsigned zc = 0;
    render_debug_surface_fbo((uintptr_t)g_depth, 1, &zc);
    CHECK(g_replay_zs_tex != 0 && g_replay_zs_tex < MAXN && g_tex[g_replay_zs_tex].replay);
    CHECK(g_replay_zs_tex == render_debug_twin_tex((uintptr_t)g_depth, 1) && g_replay_zs_tex != zc);
    render_frame_end();
}

/* 3b. sampling the depth texture attached to the bound draw framebuffer is a feedback loop even with depth writes
   masked (depth test on, write off): never captured */
static void test_depth_feedback(void) {
    InterpFrameInfo fi;
    interp_submission_begin(83);
    render_fill(g_main, sizeof g_main, 0x101010FFu, 32);
    render_fill(g_depth, sizeof g_depth, 0x00FFFFFFu, 32);
    render_set_target((uintptr_t)g_main, RFMT_RGBA8, (uintptr_t)g_depth, RDEPTH_D24S8, TOP_W, TOP_H);
    render_set_viewport(0, 0, TOP_W, TOP_H);
    RFragState *f = render_frag_state();
    f->depth_test = 1; f->depth_func = 4; f->depth_write = 0; f->blend_enable = 0;
    render_frag_dirty();
    render_set_program(RPROG_GR_DEFAULT);
    RTexUnit u = tex_unit(g_depth, TOP_W, TOP_H);
    render_set_texunit(0, &u);
    render_set_texconfig(1, 0);
    geometry();
    render_draw(RPRIM_STRIP, 0, 4);
    render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_disp_top, TOP_W, TOP_H, RFMT_RGBA8, 0, 0);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 0);
    CHECK(interp_debug_frame_info(0, &fi) && !fi.eligible && fi.why == INTERP_FB_UNCAPTURED_DRAW);
    render_set_texconfig(0, 0);
    render_frame_end();
}

/* 4. GL errors in blits / seed copies: never INTERP_REPLAYED */
static void test_blit_errors(void) {
    InterpFrameInfo fi;
    InterpFallback why;
    /* the replay's seed -> twin copy fails */
    CHECK(captured_frame(84, 1) == 1);
    CHECK(interp_debug_frame_info(0, &fi) && fi.eligible && fi.seeds_needed > 0);
    g_inject_blit_err = 1;
    interp_debug_set_node_hook(node_hook);
    CHECK(run_b(&why) == INTERP_CANONICAL);
    interp_debug_set_node_hook(NULL);
    CHECK(g_inject_blit_err == 0);   /* reached */
    CHECK(g_hook_calls == 0);        /* the seed copy's own check: the twin is rejected before any node runs */
    CHECK(why == INTERP_FB_MISSING_RESOURCE);
    CHECK(interp_replay_output_tex() == 0);
    CHECK(g_live_writes == 0);
    render_frame_end();
    /* a replayed transfer (blit node) fails */
    CHECK(captured_frame(85, 0) == 1);
    CHECK(interp_debug_frame_info(0, &fi) && fi.eligible && fi.seeds_needed == 0);
    g_inject_blit_err = 1;
    CHECK(run_b(&why) == INTERP_CANONICAL);
    CHECK(g_inject_blit_err == 0);
    CHECK(why == INTERP_FB_MISSING_RESOURCE);
    CHECK(interp_replay_output_tex() == 0);
    render_frame_end();
    /* the capture's seed snapshot fails: no seed (its error, inside the capture window, fails the capture) */
    g_inject_blit_err = 1;
    interp_submission_begin(86);
    draw_quad((uintptr_t)g_aux, 0, 0, 0);   /* loads g_aux as it was before the capture: seed at first touch */
    render_transfer(g_aux, TOP_W, TOP_H, RFMT_RGBA8, g_disp_top, TOP_W, TOP_H, RFMT_RGBA8, 0, 0);
    CHECK(g_inject_blit_err == 0);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 0);
    CHECK(interp_debug_frame_info(0, &fi) && !fi.eligible && fi.why == INTERP_FB_GL_ERROR);
    render_frame_end();
    /* and recovers */
    CHECK(captured_frame(87, 0) == 1);
    uint64_t top = tex_content(render_debug_display_tex((uintptr_t)g_disp_top, NULL));
    CHECK(run_b(&why) == INTERP_REPLAYED);
    CHECK(tex_content(render_replay_disp_tex(0)) == top);
    render_frame_end();
}

/* 2. a texture-pack replacement whose upload fails (GL_OUT_OF_MEMORY): the entry keeps its object (canonical never
   changes objects), the retained frame sampling it is ineligible (the object was written) and the entry re-uploads the
   game's own bytes; inside a capture the GL error fails the capture */
static void test_texpack_upload_error(void) {
    InterpFallback why;
    InterpFrameInfo fi;
    /* asynchronous: tp_drain */
    g_tp.active = 1;
    g_tp.async = 1;
    g_tp.nreq = 0;
    g_tex2[2] ^= 0x44;
    render_mem_written(g_tex2, sizeof g_tex2);
    CHECK(captured_frame(88, 0) == 1);
    size_t idx = tex_index_of(g_tex2);
    CHECK(idx != (size_t)-1);
    if (idx == (size_t)-1) return;
    uint32_t seq = tp_seq_of(idx);
    CHECK(seq != 0);
    GLuint old = render_debug_tex_gl(idx);
    CHECK(interp_active_texture_referenced(old));
    TexpackResult r = {idx, seq, 64, 64, calloc(64 * 64, 4)};
    g_tp.ready[g_tp.nready++] = r;
    g_inject_teximage_oom = 1;
    render_frame_end();   /* tp_drain */
    CHECK(g_inject_teximage_oom == 0);   /* the replacement's upload was reached */
    CHECK(render_debug_tex_gl(idx) == old && g_tex[old].alive && !g_tex[old].deleted);
    int dirty = 0;
    render_debug_tex_info(idx, NULL, NULL, NULL, NULL, NULL, &dirty);
    CHECK(dirty);   /* the game's own bytes again at the next use */
    CHECK(interp_debug_frame_info(0, &fi) && !fi.eligible && fi.why == INTERP_FB_TEX_MUTATED);
    CHECK(run_b(&why) == INTERP_CANONICAL && why == INTERP_FB_TEX_MUTATED);
    render_frame_end();
    /* synchronous (texpack_load) inside a capture: the error fails the capture, the game's own texture is uploaded */
    g_tp.async = 0;
    g_tp.load_w = g_tp.load_h = 32;
    g_tex2[3] ^= 0x22;
    render_mem_written(g_tex2, sizeof g_tex2);
    g_inject_teximage_oom = 1;
    CHECK(captured_frame(89, 0) == 0);
    CHECK(g_inject_teximage_oom == 0);
    CHECK(interp_debug_frame_info(0, &fi) && !fi.eligible && fi.why == INTERP_FB_GL_ERROR);
    GLuint now = render_debug_tex_gl(idx);
    CHECK(now == old && g_tex[now].alive && g_tex[now].w == 32 && g_tex[now].px);   /* the game's 32x32 level 0 */
    render_frame_end();
    g_tp.load_w = g_tp.load_h = 0;
    g_tp.active = 0;
    g_tex2[3] ^= 0x22;
    render_mem_written(g_tex2, sizeof g_tex2);
    game_frame(0);
    render_frame_end();
}

/* 6. a frame's FIRST cube draw on a unit inherits that unit's 2D binding from before the capture: it is captured
   explicitly (a texture entry's object), never left to what the replay's own setup bound there; an inherited
   binding that cannot be identified (a render target) makes the frame ineligible */
static void cube_unit(RTexUnit *uc) {
    *uc = tex_unit(g_cube[0], 16, 16);
    uc->type = 1;
    for (int i = 0; i < 6; i++) uc->cube[i] = (uintptr_t)g_cube[i];
}
static void plain_draw_unit0(const void *tex, int w, int h) {   /* outside any capture: binds `tex` on unit 0 */
    render_set_target((uintptr_t)g_aux2, RFMT_RGBA8, 0, 0, TOP_W, TOP_H);
    render_set_viewport(0, 0, TOP_W, TOP_H);
    render_set_program(RPROG_GR_DEFAULT);
    RTexUnit u = tex_unit(tex, w, h);
    render_set_texunit(0, &u);
    render_set_texconfig(1, 0);
    geometry();
    render_draw(RPRIM_STRIP, 0, 4);
}
static void cube_first_body(void) {
    render_fill(g_main, sizeof g_main, 0x101010FFu, 32);
    render_set_target((uintptr_t)g_main, RFMT_RGBA8, 0, 0, TOP_W, TOP_H);
    render_set_viewport(0, 0, TOP_W, TOP_H);
    RFragState *f = render_frag_state();
    f->depth_test = 0; f->depth_write = 0;
    render_frag_dirty();
    render_set_program(RPROG_GR_DEFAULT);
    RTexUnit uc;
    cube_unit(&uc);
    render_set_texunit(0, &uc);
    render_set_texconfig(1, 0);
    geometry();
    render_draw(RPRIM_TRIANGLES, 1, 3);
    render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_disp_top, TOP_W, TOP_H, RFMT_RGBA8, 0, 0);
}
static void cube_first_frame(uint32_t id) {
    interp_submission_begin(id);
    cube_first_body();
}
static void test_cube_first_draw(void) {
    InterpFallback why;
    InterpFrameInfo fi;
    for (int pass = 0; pass < 2; pass++) {   /* the inherited 2D binding known to the shadow, or queried */
        plain_draw_unit0(g_tex1, 16, 16);
        if (pass) render_frame_end();   /* GL shadows invalidated */
        cube_first_frame(90 + (uint32_t)pass);
        CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
        uint64_t top = tex_content(render_debug_display_tex((uintptr_t)g_disp_top, NULL));
        plain_draw_unit0(g_tex2, 32, 32);   /* canonical work after the seal binds something else on unit 0 */
        CHECK(run_b(&why) == INTERP_REPLAYED);
        CHECK(tex_content(render_replay_disp_tex(0)) == top);
        render_frame_end();
    }
    /* inherited: a render target's texture - not identifiable as a retained object */
    render_fill(g_rtt, sizeof g_rtt, 0x000000FFu, 32);
    plain_draw_unit0(g_rtt, 64, 64);
    cube_first_frame(92);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 0);
    CHECK(interp_debug_frame_info(0, &fi) && !fi.eligible && fi.why == INTERP_FB_UNCAPTURED_DRAW);
    render_set_texconfig(0, 0);
    render_frame_end();
}

/* 7. a LUT replacement racing the canonical row upload (between its unlocked prologue and the registry lock): the
   changed rows are uploaded, never marked current while stale */
static float g_race_rows[256][2];
static int g_race_fire;
static void *race_set_thread(void *arg) { U(arg); fraglight_lut_set(0x7777, (const float(*)[2])g_race_rows); return NULL; }
static void race_hook(void) {
    if (!g_race_fire) return;
    g_race_fire = 0;
    pthread_t th;
    pthread_create(&th, NULL, race_set_thread, NULL);
    pthread_join(th, NULL);
}
static void test_fraglight_upload_race(void) {
    fraglight_lut_set(0x8888, (const float(*)[2])g_fl_lut);
    FLLutBind b1 = {1, {0}, fraglight_lut_find(0x8888)};
    ROp op = fraglight_op(FL_LUT, &b1, sizeof b1);
    render_exec_op(&op);
    game_frame(0);   /* rows 0 (0x7777) and 1 (0x8888) uploaded */
    render_frame_end();
    FLLutBind b0 = {1, {0}, 0};
    op = fraglight_op(FL_LUT, &b0, sizeof b0);
    render_exec_op(&op);   /* row 1 changes binding: the next upload is a partial one */
    for (int i = 0; i < 256; i++) { g_race_rows[i][0] = 1.0f - (float)i / 512.0f; g_race_rows[i][1] = 0.5f; }
    fraglight_debug_set_upload_hook(race_hook);
    g_race_fire = 1;
    game_frame(0);
    fraglight_debug_set_upload_hook(NULL);
    CHECK(g_race_fire == 0);   /* the race window was reached */
    GLuint t = fraglight_debug_tex(0);
    CHECK(t && g_tex[t].px && g_tex[t].pxn >= sizeof g_race_rows);
    if (t && g_tex[t].px && g_tex[t].pxn >= sizeof g_race_rows) CHECK(!memcmp(g_tex[t].px, g_race_rows, sizeof g_race_rows));   /* row 0 */
    render_frame_end();
    fraglight_lut_set(0x7777, (const float(*)[2])g_fl_lut);
    game_frame(0);
    render_frame_end();
}


/* 16. GL errors of a capture's CANONICAL commands: a rejected command left the canonical output different from what
   the capture recorded - the capture is ineligible, whoever drains the error */
static void aux_frame_begin(uint32_t id) {
    interp_submission_begin(id);
    render_fill(g_aux, sizeof g_aux, 0x000000FFu, 32);
    draw_quad((uintptr_t)g_aux, 0, 0, 0);
}
static void top_transfer_of(void *src) { render_transfer(src, TOP_W, TOP_H, RFMT_RGBA8, g_disp_top, TOP_W, TOP_H, RFMT_RGBA8, 0, 0); }
static void test_canonical_gl_errors(void) {
    InterpFrameInfo fi;
    InterpFallback why;
    /* a) the canonical top-screen transfer is rejected; another GL-thread component (a platform readback...) drains
       the error before the seal (gl_err_drain): the window's sticky flag already failed the capture */
    aux_frame_begin(94);
    uint64_t disp0 = tex_content(render_debug_display_tex((uintptr_t)g_disp_top, NULL));
    g_inject_blit_err = 1;
    top_transfer_of(g_aux);
    CHECK(g_inject_blit_err == 0);
    CHECK(tex_content(render_debug_display_tex((uintptr_t)g_disp_top, NULL)) == disp0);   /* the display kept its old image */
    (void)gl_err_drain();   /* every glGetError of the port goes through gl_err_drain / gl_err_take (grep-enforced) */
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 0);
    CHECK(interp_debug_frame_info(0, &fi) && !fi.eligible && fi.why == INTERP_FB_GL_ERROR);
    CHECK(run_b(&why) == INTERP_CANONICAL && why == INTERP_FB_GL_ERROR);
    CHECK(interp_replay_output_tex() == 0);
    render_frame_end();
    /* b) a rejected canonical draw, its error drained by a later seed copy (gl_err_drain inside the capture) */
    interp_submission_begin(95);
    render_fill(g_aux, sizeof g_aux, 0x000000FFu, 32);
    g_inject_draw_err = 1;
    draw_quad((uintptr_t)g_aux, 0, 0, 0);
    CHECK(g_inject_draw_err == 0);
    draw_quad((uintptr_t)g_aux2, 0, 0, 0);   /* g_aux2 not cleared in this frame: a seed snapshot (drains first) */
    top_transfer_of(g_aux);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 0);
    CHECK(interp_debug_frame_info(0, &fi) && !fi.eligible && fi.why == INTERP_FB_GL_ERROR);
    render_frame_end();
    /* c) an error still pending at the seal (a draw after the top transfer; nothing drained it) */
    aux_frame_begin(96);
    top_transfer_of(g_aux);
    g_inject_draw_err = 1;
    draw_quad((uintptr_t)g_aux2, 0, 0, 0);
    CHECK(g_inject_draw_err == 0);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 0);
    CHECK(interp_debug_frame_info(0, &fi) && !fi.eligible && fi.why == INTERP_FB_GL_ERROR);
    render_frame_end();
    /* and recovers */
    aux_frame_begin(97);
    top_transfer_of(g_aux);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    uint64_t top = tex_content(render_debug_display_tex((uintptr_t)g_disp_top, NULL));
    CHECK(run_b(&why) == INTERP_REPLAYED);
    CHECK(tex_content(render_replay_disp_tex(0)) == top);
    render_frame_end();
}

/* 17. texture object names that cannot be bound / generated: an upload never falls through to the unit's previous
   binding (GL leaves it in place when it rejects a bind) and nothing is uploaded without an object of its own */
static void test_bind_failures(void) {
    InterpFallback why;
    InterpFrameInfo fi;
    g_tp.active = 1;
    g_tp.async = 1;
    g_tp.nreq = 0;
    g_tex1[6] ^= 0x11;
    render_mem_written(g_tex1, sizeof g_tex1);
    g_tex2[6] ^= 0x11;
    render_mem_written(g_tex2, sizeof g_tex2);
    CHECK(captured_frame(98, 0) == 1);
    size_t i1 = tex_index_of(g_tex1), i2 = tex_index_of(g_tex2);
    CHECK(i1 != (size_t)-1 && i2 != (size_t)-1);
    if (i1 == (size_t)-1 || i2 == (size_t)-1) return;
    uint32_t s1 = tp_seq_of(i1), s2 = tp_seq_of(i2);
    CHECK(s1 && s2);
    GLuint o1 = render_debug_tex_gl(i1), o2 = render_debug_tex_gl(i2);
    uint64_t c2 = tex_content(o2), p2 = tex_obj_params(o2);
    /* a) after the seal: g_tex1's replacement (32x32) binds o1 on unit 7, g_tex2's (64x64) bind is rejected - its
       upload must not re-specify o1, still bound there */
    TexpackResult r1 = {i1, s1, 32, 32, calloc(32 * 32, 4)}, r2 = {i2, s2, 64, 64, calloc(64 * 64, 4)};
    memset(r2.rgba, 0x22, 64 * 64 * 4);
    g_tp.ready[g_tp.nready++] = r1;
    g_tp.ready[g_tp.nready++] = r2;
    g_inject_bind_reject = o2;
    render_frame_end();   /* tp_drain */
    CHECK(g_inject_bind_reject == 0);   /* reached */
    CHECK(g_tex[o1].alive && g_tex[o1].w == 32);   /* o1 holds ITS replacement */
    CHECK(g_tex[o2].alive && tex_content(o2) == c2 && tex_obj_params(o2) == p2);   /* o2 untouched */
    int dirty = 0;
    render_debug_tex_info(i2, NULL, NULL, NULL, NULL, NULL, &dirty);
    CHECK(dirty);
    CHECK(render_debug_tex_gl(i1) == o1 && render_debug_tex_gl(i2) == o2);
    render_frame_end();
    /* b) the same rejected bind while a submission is captured: the capture fails (its error) */
    g_tp.nreq = 0;
    interp_submission_begin(99);
    game_frame(0);   /* g_tex2 re-uploaded (dirty) and requested again */
    s2 = tp_seq_of(i2);
    CHECK(s2 != 0);
    c2 = tex_content(o2);
    TexpackResult r3 = {i2, s2, 64, 64, calloc(64 * 64, 4)};
    g_tp.ready[g_tp.nready++] = r3;
    g_inject_bind_reject = o2;
    render_frame_end();   /* tp_drain inside the capture */
    CHECK(g_inject_bind_reject == 0);
    CHECK(tex_content(o2) == c2);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 0);
    CHECK(interp_debug_frame_info(0, &fi) && !fi.eligible && fi.why == INTERP_FB_GL_ERROR);
    render_frame_end();
    g_tp.active = 0;
    g_tp.nready = 0;
    game_frame(0);   /* settled: every texture uploaded without the pack */
    render_frame_end();
    /* c) tex_upload: the first bind of a new entry's object is rejected - the upload does not land in the object
       unit 0 still holds (g_tex1's) */
    for (size_t k = 0; k < sizeof g_tex3; k++) g_tex3[k] = (uint8_t)(k * 3 + 5);
    plain_draw_unit0(g_tex1, 16, 16);
    o1 = render_debug_tex_gl(i1);
    uint64_t c1 = tex_content(o1), p1 = tex_obj_params(o1);
    g_inject_bind_reject = g_next_id;   /* the name tex_lookup is about to generate */
    plain_draw_unit0(g_tex3, 32, 32);
    CHECK(g_inject_bind_reject == 0);
    CHECK(g_tex[o1].alive && tex_content(o1) == c1 && tex_obj_params(o1) == p1);
    size_t i3 = tex_index_of(g_tex3);
    CHECK(i3 != (size_t)-1);
    if (i3 == (size_t)-1) return;
    render_debug_tex_info(i3, NULL, NULL, NULL, NULL, NULL, &dirty);
    CHECK(dirty);   /* uploaded at its next use */
    render_frame_end();
    plain_draw_unit0(g_tex3, 32, 32);
    GLuint o3 = render_debug_tex_gl(i3);
    CHECK(o3 && g_tex[o3].alive && g_tex[o3].w == 32 && g_tex[o3].px);
    render_frame_end();
    /* d) no name at all (glGenTextures gives 0, twice: tex_lookup and tex_upload's retry): nothing uploaded, unit 0's
       previous binding untouched; inside a capture the error fails it */
    static uint8_t g_tex4[16 * 16 * 4];
    for (size_t k = 0; k < sizeof g_tex4; k++) g_tex4[k] = (uint8_t)(k * 11 + 1);
    plain_draw_unit0(g_tex1, 16, 16);
    c1 = tex_content(o1);
    interp_submission_begin(100);
    g_inject_gentex_zero = 2;
    plain_draw_unit0(g_tex4, 16, 16);
    CHECK(g_inject_gentex_zero == 0);
    CHECK(tex_content(o1) == c1);
    top_transfer_of(g_aux2);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 0);
    CHECK(interp_debug_frame_info(0, &fi) && !fi.eligible && fi.why == INTERP_FB_GL_ERROR);
    CHECK(run_b(&why) == INTERP_CANONICAL);
    render_set_texconfig(0, 0);
    render_frame_end();
    plain_draw_unit0(g_tex4, 16, 16);   /* recovers: a name and its upload */
    size_t i4 = tex_index_of(g_tex4);
    CHECK(i4 != (size_t)-1 && render_debug_tex_gl(i4) && g_tex[render_debug_tex_gl(i4)].px);
    render_set_texconfig(0, 0);
    render_frame_end();
    g_tex1[6] ^= 0x11;
    render_mem_written(g_tex1, sizeof g_tex1);
    g_tex2[6] ^= 0x11;
    render_mem_written(g_tex2, sizeof g_tex2);
    game_frame(0);
    render_frame_end();
}

/* 18. texture 0 enabled with a cube type but nothing to bind (zero size): the shader samples whatever cube map unit 3
   holds from before - never captured */
static void test_cube_zero_width(void) {
    InterpFrameInfo fi;
    interp_submission_begin(101);
    render_fill(g_main, sizeof g_main, 0x101010FFu, 32);
    render_set_target((uintptr_t)g_main, RFMT_RGBA8, 0, 0, TOP_W, TOP_H);
    render_set_viewport(0, 0, TOP_W, TOP_H);
    RFragState *f = render_frag_state();
    f->depth_test = 0; f->depth_write = 0;
    render_frag_dirty();
    render_set_program(RPROG_GR_DEFAULT);
    RTexUnit uc;
    cube_unit(&uc);
    uc.w = 0;
    render_set_texunit(0, &uc);
    render_set_texconfig(1, 0);
    geometry();
    render_draw(RPRIM_TRIANGLES, 1, 3);
    top_transfer_of(g_main);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 0);
    CHECK(interp_debug_frame_info(0, &fi) && !fi.eligible && fi.why == INTERP_FB_UNCAPTURED_DRAW);
    render_set_texconfig(0, 0);
    render_frame_end();
}

/* 19. the GL state canonical commands inherit: a capture's seed snapshots and a replay leave it exactly as it was.
   Three runs (fork): no capture; captured A; captured A + B. Each: a non-default stencil write mask, then A (seeds of
   g_main / g_depth, a cube draw on unit 0), a canonical cube draw binding another cube map on unit 3, (B), then C
   with an enabled zero-size cube unit - it samples the cube map unit 3 inherited. Everything must be identical. */
static uint8_t g_cube2[6][16 * 16 * 4];
typedef struct { uint64_t trace, result; GState g_seed, g_seal; unsigned draws; int ok; } SResult;
static void cube2_unit(RTexUnit *uc) {
    *uc = tex_unit(g_cube2[0], 16, 16);
    uc->type = 1;
    for (int i = 0; i < 6; i++) uc->cube[i] = (uintptr_t)g_cube2[i];
}
static void cube_draw_into(const void *color, const RTexUnit *uc) {
    render_set_target((uintptr_t)color, RFMT_RGBA8, 0, 0, TOP_W, TOP_H);
    render_set_viewport(0, 0, TOP_W, TOP_H);
    RFragState *f = render_frag_state();
    f->depth_test = 0; f->depth_write = 0; f->stencil_test = 0;
    render_frag_dirty();
    render_set_program(RPROG_GR_DEFAULT);
    render_set_texunit(0, uc);
    render_set_texconfig(1, 0);
    geometry();
    render_draw(RPRIM_TRIANGLES, 1, 3);
}
static void run_state_child(int capture, int with_b, SResult *out) {
    g_failures = 0;
    InterpFallback why;
    render_frame_end();
    /* inherited: stencil write mask 0x0F */
    render_set_target((uintptr_t)g_main, RFMT_RGBA8, (uintptr_t)g_depth, RDEPTH_D24S8, TOP_W, TOP_H);
    render_set_viewport(0, 0, TOP_W, TOP_H);
    RFragState *f = render_frag_state();
    f->depth_test = 1; f->depth_func = 4; f->depth_write = 1; f->blend_enable = 0;
    f->stencil_test = 1; f->stencil_func = 1; f->stencil_ref = 1; f->stencil_mask = 0xFF; f->stencil_write = 0x0F;
    f->stencil_fail = 0; f->stencil_zfail = 0; f->stencil_zpass = 3;
    render_frag_dirty();
    render_set_program(RPROG_GR_DEFAULT);
    render_set_texconfig(0, 0);
    geometry();
    render_draw(RPRIM_STRIP, 0, 4);
    f = render_frag_state();
    f->stencil_test = 0;
    render_frag_dirty();
    g_draw_trace = 0;
    unsigned d0 = g_draws;
    GLuint cwb = 0;   /* some other component's GL_COPY_WRITE_BUFFER binding: the seal's staging upload keeps it */
    glGenBuffers(1, &cwb);
    glBindBuffer(0x8F37, cwb);
    /* A */
    if (capture) interp_submission_begin(110);
    draw_quad((uintptr_t)g_main, (uintptr_t)g_depth, 1, 1);   /* g_main / g_depth loaded: seed snapshots (captured) */
    gstate_get(&out->g_seed);
    RTexUnit uc;
    cube_unit(&uc);
    cube_draw_into(g_main, &uc);
    top_transfer_of(g_main);
    if (capture) CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    gstate_get(&out->g_seal);
    /* canonical work after the seal: another cube map on unit 3 */
    RTexUnit uc2;
    cube2_unit(&uc2);
    cube_draw_into(g_aux2, &uc2);
    if (with_b) {
        GState b0, b1;
        uint64_t tr = g_draw_trace;   /* B's own draws are not canonical ones */
        unsigned dn = g_draws;
        gstate_get(&b0);
        CHECK(run_b(&why) == INTERP_REPLAYED);
        gstate_get(&b1);
        CHECK(gstate_eq(&b0, &b1));
        CHECK(no_replay_bound());
        g_draw_trace = tr;
        d0 += g_draws - dn;
    }
    /* C: an enabled cube unit with nothing to bind samples the inherited unit 3 */
    uc2.w = 0;
    cube_draw_into(g_aux2, &uc2);
    draw_quad((uintptr_t)g_main, (uintptr_t)g_depth, 1, 1);
    top_transfer_of(g_main);
    render_frame_end();
    unsigned t = 0;
    render_debug_surface_fbo((uintptr_t)g_aux2, 0, &t);
    out->result = h_mix(frame_result_hash(), tex_content(t));
    out->trace = g_draw_trace;
    out->draws = g_draws - d0;
    out->ok = g_failures == 0;
}
static void test_state_restore(void) {
    for (int i = 0; i < 6; i++) for (size_t k = 0; k < sizeof g_cube2[i]; k++) g_cube2[i][k] = (uint8_t)(k * 5 + (size_t)i * 77 + 3);
    SResult *res = mmap(NULL, 3 * sizeof(SResult), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    CHECK(res != MAP_FAILED);
    if (res == MAP_FAILED) return;
    memset(res, 0, 3 * sizeof *res);
    for (int k = 0; k < 3; k++) {
        fflush(stdout); fflush(stderr);
        pid_t pid = fork();
        if (pid == 0) { run_state_child(k > 0, k == 2, &res[k]); fflush(stdout); fflush(stderr); _exit(0); }
        int st = 0;
        waitpid(pid, &st, 0);
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    }
    for (int k = 0; k < 3; k++) CHECK(res[k].ok && res[k].draws > 0);
    for (int k = 1; k < 3; k++) {
        CHECK(gstate_eq(&res[0].g_seed, &res[k].g_seed));   /* the seed snapshots left the GL state as it was */
        CHECK(gstate_eq(&res[0].g_seal, &res[k].g_seal));   /* so did the seal (staging upload) */
        CHECK(res[k].trace == res[0].trace);
        CHECK(res[k].result == res[0].result);
        CHECK(res[k].draws == res[0].draws);
    }
    munmap(res, 3 * sizeof(SResult));
}

/* 20. the graph of a cube draw's paired 2D binding (a render target left bound on its unit): it is read at its
   version (its twin is made and holds it) and it is never the draw's own colour attachment (feedback) */
static void test_cube_rtt_pair(void) {
    InterpFrameInfo fi;
    InterpFallback why;
    RTexUnit uc;
    cube_unit(&uc);
    /* the pair is read: g_rtt is only sampled by a pruned draw (into g_aux2), then left bound on unit 0 */
    interp_submission_begin(102);
    render_fill(g_rtt, sizeof g_rtt, 0x00FF00FFu, 32);
    render_fill(g_aux2, sizeof g_aux2, 0x000000FFu, 32);
    render_fill(g_main, sizeof g_main, 0x101010FFu, 32);
    render_set_target((uintptr_t)g_aux2, RFMT_RGBA8, 0, 0, TOP_W, TOP_H);
    render_set_viewport(0, 0, TOP_W, TOP_H);
    RFragState *f = render_frag_state();
    f->depth_test = 0; f->depth_write = 0; f->stencil_test = 0;
    render_frag_dirty();
    render_set_program(RPROG_GR_DEFAULT);
    RTexUnit ur = tex_unit(g_rtt, 64, 64);
    render_set_texunit(0, &ur);
    render_set_texconfig(1, 0);
    geometry();
    render_draw(RPRIM_STRIP, 0, 4);
    cube_draw_into(g_main, &uc);
    top_transfer_of(g_main);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    CHECK(interp_debug_frame_info(0, &fi) && fi.eligible && fi.kept < fi.nodes);
    uint64_t top = tex_content(render_debug_display_tex((uintptr_t)g_disp_top, NULL));
    CHECK(run_b(&why) == INTERP_REPLAYED);
    CHECK(tex_content(render_replay_disp_tex(0)) == top);
    CHECK(render_debug_twin_tex((uintptr_t)g_rtt, 0) != 0);
    render_frame_end();
    /* feedback: the pair is the cube draw's own colour attachment */
    interp_submission_begin(103);
    render_fill(g_aux, sizeof g_aux, 0x00FF00FFu, 32);
    render_fill(g_aux2, sizeof g_aux2, 0x000000FFu, 32);
    render_set_target((uintptr_t)g_aux2, RFMT_RGBA8, 0, 0, TOP_W, TOP_H);
    render_set_viewport(0, 0, TOP_W, TOP_H);
    render_set_program(RPROG_GR_DEFAULT);
    RTexUnit ua = tex_unit(g_aux, TOP_W, TOP_H);
    render_set_texunit(0, &ua);
    render_set_texconfig(1, 0);
    geometry();
    render_draw(RPRIM_STRIP, 0, 4);
    cube_draw_into(g_aux, &uc);   /* g_aux's texture still bound in 2D on unit 0 while g_aux is the target */
    top_transfer_of(g_aux);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 0);
    CHECK(interp_debug_frame_info(0, &fi) && !fi.eligible && fi.why == INTERP_FB_UNCAPTURED_DRAW);
    render_set_texconfig(0, 0);
    render_frame_end();
}

/* 21. each replay-side GL error check on its own: a rejected replayed blit stops the replay at that node; an error of
   a command with no check of its own (a draw) is caught at the end of the replay */
static void test_replay_errors(void) {
    InterpFrameInfo fi;
    InterpFallback why;
    /* g_aux -> g_aux2 (a transfer into a surface), sampled by the main pass: nodes run after that blit */
    interp_submission_begin(104);
    render_fill(g_aux, sizeof g_aux, 0x000000FFu, 32);
    draw_quad((uintptr_t)g_aux, 0, 0, 0);
    render_transfer(g_aux, TOP_W, TOP_H, RFMT_RGBA8, g_aux2, TOP_W, TOP_H, RFMT_RGBA8, 0, 0);
    render_fill(g_main, sizeof g_main, 0x101010FFu, 32);
    render_set_target((uintptr_t)g_main, RFMT_RGBA8, 0, 0, TOP_W, TOP_H);
    render_set_viewport(0, 0, TOP_W, TOP_H);
    RFragState *f = render_frag_state();
    f->depth_test = 0; f->depth_write = 0; f->stencil_test = 0;
    render_frag_dirty();
    render_set_program(RPROG_GR_DEFAULT);
    RTexUnit u = tex_unit(g_aux2, TOP_W, TOP_H);
    render_set_texunit(0, &u);
    render_set_texconfig(1, 0);
    geometry();
    render_draw(RPRIM_STRIP, 0, 4);
    top_transfer_of(g_main);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    CHECK(interp_debug_frame_info(0, &fi) && fi.eligible && fi.seeds_needed == 0 && fi.kept >= 5);
    uint64_t top = tex_content(render_debug_display_tex((uintptr_t)g_disp_top, NULL));
    g_inject_blit_err = 1;   /* the first replayed blit: g_aux -> g_aux2 */
    interp_debug_set_node_hook(node_hook);
    CHECK(run_b(&why) == INTERP_CANONICAL && why == INTERP_FB_MISSING_RESOURCE);
    CHECK(g_inject_blit_err == 0);
    CHECK(g_hook_calls > 0 && g_hook_calls < (int)fi.kept);   /* stopped at the blit node */
    CHECK(interp_replay_output_tex() == 0);
    /* the scan-out's draw (after every node) GL rejects: only the end-of-replay check sees it */
    g_inject_draw_err = (int)fi.kept_draws + 1;
    CHECK(run_b(&why) == INTERP_CANONICAL && why == INTERP_FB_MISSING_RESOURCE);
    CHECK(g_inject_draw_err == 0);
    CHECK(g_hook_calls == (int)fi.kept);
    CHECK(interp_replay_output_tex() == 0);
    interp_debug_set_node_hook(NULL);
    /* and the frame still replays exactly */
    CHECK(run_b(&why) == INTERP_REPLAYED);
    CHECK(tex_content(render_replay_disp_tex(0)) == top);
    render_set_texconfig(0, 0);
    render_frame_end();
}

/* 8. render_display_register bumps the configuration generation INSIDE the render lock, before the display is
   invalidated (a replay holds that lock from begin to end: its final generation check can never accept output for a
   display already invalidated). Probed at the bump: another thread asking for the render lock must still wait */
/* The probe: another thread TRIES the render lock (never blocks) and is joined before the hook returns - no timing
   window, and its result is read only after the join (no data race) */
static int g_probe_result = -1;
static void *lock_probe_thread(void *arg) {
    *(int *)arg = render_debug_trylock();   /* 1: the lock was free */
    return NULL;
}
static void cfg_probe_hook(void) {
    if (g_probe_result != -1) return;
    int free_ = -1;
    pthread_t th;
    if (pthread_create(&th, NULL, lock_probe_thread, &free_) != 0) { g_probe_result = -2; return; }
    pthread_join(th, NULL);
    g_probe_result = free_ == 0 ? 1 : 0;   /* 1: the bump happened while the render lock was held */
}
static void test_display_register_order(void) {
    InterpFallback why;
    CHECK(captured_frame(93, 0) == 1);
    g_probe_result = -1;
    interp_debug_set_cfg_hook(cfg_probe_hook);
    render_display_register(g_disp_top, sizeof g_disp_top, TOP_W, TOP_H, RFMT_RGBA8);
    interp_debug_set_cfg_hook(NULL);
    CHECK(g_probe_result == 1);
    CHECK(run_b(&why) == INTERP_CANONICAL && why == INTERP_FB_CFG_GEN);
    render_frame_end();
    game_frame(0);   /* the display image is made again */
    render_frame_end();
}

/* ================================================================== reviewer probes (round 4) */

/* differential runs: `scen(v)` for v = 0 .. n-1, each in a forked child from the same state; what each rendered and
   the canonical GL objects / context state it left, all name-free */
typedef struct { uint64_t trace, result, objs, gs; unsigned draws, dfb, bound_del; int fails, ok; } DResult;
static uint64_t objs_hash(void) {   /* every texture entry's object: content + raw (object) parameters */
    uint64_t h = 5;
    size_t n = render_debug_tex_count();
    for (size_t i = 0; i < n; i++) {
        GLuint t = render_debug_tex_gl(i);
        h = h_mix(h_mix(h, tex_content(t)), tex_obj_params(t));
    }
    return h;
}
static uint64_t gstate_hash(void) {   /* the GL context state, names replaced by what they name */
    GState x;
    gstate_get(&x);
    uint64_t h = 17;
    for (int u = 0; u < 8; u++) {
        h = h_mix(h_mix(h, tex_content(x.t2d[u])), tex_obj_params(x.t2d[u]));
        h = h_mix(h_mix(h, tex_content(x.tcube[u])), tex_obj_params(x.tcube[u]));
        h = h_mix(h, x.samp[u] ? 1 : 0);
        x.t2d[u] = x.tcube[u] = x.samp[u] = 0;
    }
    h = h_mix(h, x.draw_fbo && x.draw_fbo < MAXN ? tex_content(g_fbo[x.draw_fbo].color) : 0);
    h = h_mix(h, x.read_fbo && x.read_fbo < MAXN ? tex_content(g_fbo[x.read_fbo].color) : 0);
    x.draw_fbo = x.read_fbo = x.prog = x.vao = x.array_buf = x.copy_write_buf = 0;
    return h_bytes(h, &x, sizeof x);   /* ga (generic attribute values) included */   /* the active unit and every other piece of state as is */
}
static void diff_run(void (*scen)(int), int n, DResult *out) {
    DResult *m = mmap(NULL, (size_t)n * sizeof *m, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    CHECK(m != MAP_FAILED);
    if (m == MAP_FAILED) return;
    memset(m, 0, (size_t)n * sizeof *m);
    for (int v = 0; v < n; v++) {
        fflush(stdout); fflush(stderr);
        pid_t pid = fork();
        if (pid == 0) {
            g_failures = 0;
            g_canon_trace = 0;
            g_canon_draws = 0;
            g_default_fb_touch = 0;
            g_canon_bound_deletes = 0;
            scen(v);
            m[v].trace = g_canon_trace;
            m[v].result = frame_result_hash();
            m[v].objs = objs_hash();
            m[v].gs = gstate_hash();
            m[v].draws = g_canon_draws;
            m[v].dfb = g_default_fb_touch;
            m[v].bound_del = g_canon_bound_deletes;
            m[v].fails = g_failures;
            m[v].ok = 1;
            fflush(stdout); fflush(stderr);
            _exit(0);
        }
        int st = 0;
        waitpid(pid, &st, 0);
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    }
    memcpy(out, m, (size_t)n * sizeof *m);
    munmap(m, (size_t)n * sizeof *m);
    for (int v = 0; v < n; v++) CHECK(out[v].ok && out[v].fails == 0 && out[v].draws > 0);
}
static void diff_same(const DResult *r, int n, const char *what) {
    for (int v = 0; v < n; v++)
        if (r[v].trace != r[0].trace || r[v].result != r[0].result || r[v].objs != r[0].objs || r[v].gs != r[0].gs ||
            r[v].draws != r[0].draws)
            fprintf(stderr, "  %s: diff run %d: trace %016llx result %016llx objs %016llx gs %016llx draws %u (run 0: draws %u)\n", what, v,
                    (unsigned long long)r[v].trace, (unsigned long long)r[v].result, (unsigned long long)r[v].objs,
                    (unsigned long long)r[v].gs, r[v].draws, r[0].draws);
    for (int v = 1; v < n; v++) {
        CHECK(r[v].trace == r[0].trace);
        CHECK(r[v].result == r[0].result);
        CHECK(r[v].objs == r[0].objs);
        CHECK(r[v].gs == r[0].gs);
        CHECK(r[v].draws == r[0].draws);
    }
}
static void draw_units_into(const void *color, const RTexUnit *u0, const RTexUnit *u1) {
    render_set_target((uintptr_t)color, RFMT_RGBA8, 0, 0, TOP_W, TOP_H);
    render_set_viewport(0, 0, TOP_W, TOP_H);
    RFragState *f = render_frag_state();
    f->depth_test = 0; f->depth_write = 0; f->stencil_test = 0; f->blend_enable = 0;
    render_frag_dirty();
    render_set_program(RPROG_GR_DEFAULT);
    render_set_texunit(0, u0);
    if (u1) render_set_texunit(1, u1);
    render_set_texconfig(u1 ? 3 : 1, 0);
    geometry();
    render_draw(RPRIM_STRIP, 0, 4);
}

/* probe 1: a rejected canonical draw whose error a program-binary save drains (platform.c's drain / get / drain
   around glGetProgramBinary) before anything of the renderer checks: the capture still fails (sticky window flag) */
static void test_probe_shader_cache_drain(void) {
    InterpFrameInfo fi;
    unsigned g0 = g_binary_gets;
    interp_submission_begin(200);
    render_fill(g_aux, sizeof g_aux, 0x000000FFu, 32);
    g_inject_draw_err = 1;
    draw_quad((uintptr_t)g_aux, 0, 0, 0);   /* rejected: GL_INVALID_OPERATION pending */
    CHECK(g_inject_draw_err == 0);
    render_set_program_variant(RPROG_H3D_DEFAULT, 77);   /* never built: built (and its binary saved) right here */
    render_set_texconfig(0, 0);
    geometry();
    render_draw(RPRIM_STRIP, 0, 4);
    CHECK(g_binary_gets > g0);   /* the save's drain ran inside the capture */
    top_transfer_of(g_aux);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 0);
    CHECK(interp_debug_frame_info(0, &fi) && !fi.eligible && fi.why == INTERP_FB_GL_ERROR);
    InterpFallback why;
    CHECK(run_b(&why) == INTERP_CANONICAL && why == INTERP_FB_GL_ERROR);
    render_set_program(RPROG_GR_DEFAULT);
    render_frame_end();
}

/* probe 2 (GLES): glUnmapBuffer reports GL_FALSE for the stream buffer: the data is re-specified and uploaded again
   (the canonical draws fetch exactly the bytes they would have), and the capture fails */
static void scen_unmap(int inject) {
    InterpFrameInfo fi;
    interp_submission_begin(210);
    render_fill(g_aux, sizeof g_aux, 0x000000FFu, 32);
    draw_quad((uintptr_t)g_aux, 0, 0, 0);
    unsigned u0 = g_unmaps;
    g_inject_unmap_false = inject;
    draw_quad((uintptr_t)g_aux, 0, 0, 0);   /* its vertex stream: the unmap fails */
    CHECK(g_inject_unmap_false == 0);
    CHECK(g_unmaps > u0);
    draw_quad((uintptr_t)g_aux, 0, 0, 0);   /* streams after the re-specified one */
    top_transfer_of(g_aux);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == !inject);
    CHECK(interp_debug_frame_info(0, &fi) && fi.eligible == !inject);
    if (inject) CHECK(fi.why == INTERP_FB_GL_ERROR);
    render_frame_end();
    game_frame(0);   /* the next frame streams normally */
    render_frame_end();
}
/* probe 2b: an indexed draw whose indices are larger than the whole index stream. render_draw_indexed drops it
   before any GL command (#130), so no GL error says so: a dropped draw inside a capture window fails the capture
   (gl_fault_note), as the map path's rejected upload did through its GL error before #130. Every profile */
static void test_probe_persist_oversize(void) {
    InterpFrameInfo fi;
    size_t n = (2u << 20) / 2 + 8;   /* u16 indices: 16 bytes more than render.c's index stream (STREAM_BYTES / 4) */
    uint16_t *big = calloc(n, sizeof *big);
    if (!big) { CHECK(0); return; }
    interp_submission_begin(215);
    render_fill(g_aux, sizeof g_aux, 0x000000FFu, 32);
    draw_quad((uintptr_t)g_aux, 0, 0, 0);
    render_draw_indexed(RPRIM_TRIANGLES, big, 1, (uint32_t)n);   /* dropped */
    draw_quad((uintptr_t)g_aux, 0, 0, 0);
    top_transfer_of(g_aux);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 0);
    CHECK(interp_debug_frame_info(0, &fi) && !fi.eligible && fi.why == INTERP_FB_GL_ERROR);
    render_frame_end();
    CHECK(captured_frame(216, 0) == 1);   /* the next frame streams and captures normally */
    render_frame_end();
    free(big);
}
static void test_probe_unmap_false(void) {
    if (!g_gl_es || g_mock_buffer_storage) return;   /* the map-per-upload stream path: GLES without persistent maps */
    DResult r[2];
    diff_run(scen_unmap, 2, r);
    diff_same(r, 2, "scen_unmap");
}

/* probe 4: one texture on units 0 and 1, unit 1 asking for mipmaps and another filter (the entry is re-uploaded with
   its mip chain while unit 0 holds it): canonical renders exactly the same with and without the captures */
static void alias_units(RTexUnit *u0, RTexUnit *u1) {
    *u0 = tex_unit(g_tex3, 32, 32);   /* LINEAR: the base level only */
    *u1 = *u0;
    u1->min = 5; u1->mag = 0; u1->max_level = 2;   /* LINEAR_MIPMAP_LINEAR over 3 levels, NEAREST */
}
static void scen_alias(int cap) {
    RTexUnit u0, u1;
    alias_units(&u0, &u1);
    if (cap) interp_submission_begin(220);
    render_fill(g_aux2, sizeof g_aux2, 0x000000FFu, 32);
    draw_units_into(g_aux2, &u0, NULL);
    top_transfer_of(g_aux2);
    if (cap) interp_submission_seal((uintptr_t)g_disp_top);   /* retained: names g_tex3's object */
    render_frame_end();
    if (cap) interp_submission_begin(221);
    render_fill(g_aux2, sizeof g_aux2, 0x000000FFu, 32);
    draw_units_into(g_aux2, &u0, NULL);
    draw_units_into(g_aux2, &u0, &u1);
    draw_units_into(g_aux2, &u0, &u1);
    top_transfer_of(g_aux2);
    if (cap) {
        interp_submission_seal((uintptr_t)g_disp_top);
        InterpFallback why;
        replay_exact(top_now(), &why);   /* aliased units replay exactly as canonical sampled them, or fall back */
    }
    render_frame_end();
    draw_units_into(g_aux2, &u0, &u1);
    draw_units_into(g_aux2, &u0, NULL);
    render_set_texconfig(0, 0);
    render_frame_end();
}
static void test_probe_two_unit_alias(void) {
    for (size_t k = 0; k < sizeof g_tex3; k++) g_tex3[k] = (uint8_t)(k * 3 + 5);
    render_mem_written(g_tex3, sizeof g_tex3);
    DResult r[2];
    diff_run(scen_alias, 2, r);
    diff_same(r, 2, "scen_alias");
}

/* probe 5: the replay's sampler state never stays on a unit / object canonical uses: a canonical cube draw right after
   a replay (different wrap / filter on the cube) samples with its own parameters */
static void scen_cube_leak(int replay) {
    InterpFallback why;
    plain_draw_unit0(g_tex1, 16, 16);
    render_frame_end();
    cube_first_frame(230);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    if (replay) {
        /* sampler bindings another GL user left (the canonical path binds none): put back exactly, not to zero */
        GLuint fs[2];
        mk_GenSamplers(2, fs);
        mk_BindSampler(1, fs[0]);
        mk_BindSampler(3, fs[1]);
        CHECK(run_b(&why) == INTERP_REPLAYED);
        CHECK(g_live_param_writes == 0);
        CHECK(G.samp[1] == fs[0] && G.samp[3] == fs[1]);
        mk_BindSampler(1, 0);
        mk_BindSampler(3, 0);
    }
    RTexUnit uc;
    cube_unit(&uc);
    uc.wrap_s = 2; uc.wrap_t = 3; uc.min = 0; uc.mag = 0;
    cube_draw_into(g_main, &uc);
    cube_unit(&uc);
    cube_draw_into(g_main, &uc);
    render_set_texconfig(0, 0);
    render_frame_end();
}
static void test_probe_cube_sampler_leak(void) {
    DResult r[2];
    diff_run(scen_cube_leak, 2, r);
    diff_same(r, 2, "scen_cube_leak");
}

/* probe 6: no framebuffer name for the capture's seed snapshots (depth and colour): the default framebuffer's read /
   draw buffers are never touched, canonical renders the same, the capture is rejected */
static void scen_zero_fbo(int inject) {
    InterpFrameInfo fi;
    game_frame(0);
    render_frame_end();
    g_genfbo_zero_hits = 0;
    interp_debug_set_seeding(1);
    interp_submission_begin(240);
    g_inject_genfbo_zero = inject;
    game_frame(1);   /* g_main / g_depth from before the capture: seeds at their first touch */
    g_inject_genfbo_zero = 0;
    CHECK(!inject || g_genfbo_zero_hits > 0);   /* the seeds' framebuffers were asked for */
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == !inject);
    CHECK(interp_debug_frame_info(0, &fi) && fi.eligible == !inject);
    CHECK(g_default_fb_touch == 0);
    render_frame_end();
    game_frame(0);
    render_frame_end();
}
static void test_probe_zero_fbo(void) {
    DResult r[2];
    diff_run(scen_zero_fbo, 2, r);
    diff_same(r, 2, "scen_zero_fbo");
    CHECK(r[0].dfb == 0 && r[1].dfb == 0);
}

/* probe 7: an inherited binding (unit 0's 2D binding under a cube draw, from before the capture) whose texture is then
   re-uploaded: no object canonical has bound is ever deleted (no capture-side copy / retirement of canonical
   objects), and the later cube draws see the same binding with and without the captures */
static void scen_inherited(int cap) {
    plain_draw_unit0(g_tex2, 32, 32);   /* unit 0: g_tex2's object, inherited by the cube draws below */
    if (cap) {
        cube_first_frame(250);
        CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
        InterpFallback why;
        CHECK(replay_exact(top_now(), &why) == INTERP_REPLAYED);   /* the inherited pair, replayed */
    } else {
        cube_first_body();
    }
    g_tex2[9] ^= 0x7E;
    render_mem_written(g_tex2, sizeof g_tex2);
    RTexUnit uc, u2 = tex_unit(g_tex2, 32, 32);
    cube_unit(&uc);
    draw_units_into(g_main, &uc, &u2);   /* unit 0 cube (keeps the 2D binding), unit 1 re-uploads g_tex2 in place */
    render_frame_end();
    if (cap) {   /* the retained frame samples the re-uploaded object: never replayed from its new storage */
        InterpFallback why;
        CHECK(run_b(&why) != INTERP_REPLAYED);
    }
    for (uint32_t k = 0; k < 2; k++) {   /* frames binding no texture: the retained frame naming the object leaves */
        if (cap) interp_submission_begin(251 + k);
        render_fill(g_aux, sizeof g_aux, 0x000000FFu, 32);
        top_transfer_of(g_aux);
        if (cap) interp_submission_seal((uintptr_t)g_disp_top);
        render_frame_end();
    }
    for (int k = 0; k < 3; k++) render_frame_end();   /* maintenance: every fence signalled */
    cube_draw_into(g_main, &uc);   /* samples unit 0's inherited 2D binding */
    render_set_texconfig(0, 0);
    render_frame_end();
    g_tex2[9] ^= 0x7E;
    render_mem_written(g_tex2, sizeof g_tex2);
    CHECK(g_canon_bound_deletes == 0);
    size_t i2 = tex_index_of(g_tex2);
    CHECK(i2 != (size_t)-1 && g_tex[render_debug_tex_gl(i2)].alive);
}
static void test_probe_inherited_binding(void) {
    DResult r[2];
    diff_run(scen_inherited, 2, r);
    diff_same(r, 2, "scen_inherited");
    CHECK(r[0].bound_del == 0 && r[1].bound_del == 0);
}

/* the cube pair's binding query (unit 0's 2D binding not known to the shadows: right after render_frame_end) puts the
   physical active unit back: the next cube draw's parameter changes reach the cube map (as without a capture) */
static void scen_cube_pair_unit(int cap) {
    plain_draw_unit0(g_tex1, 16, 16);
    render_frame_end();   /* GL shadows invalidated: rcap_cube_pair queries */
    if (cap) cube_first_frame(260);
    else cube_first_body();
    RTexUnit uc;
    cube_unit(&uc);
    uc.wrap_s = 3; uc.min = 0; uc.mag = 0;   /* parameters set on unit 3 through the active-unit shadow */
    cube_draw_into(g_main, &uc);
    if (cap) interp_submission_seal((uintptr_t)g_disp_top);
    render_set_texconfig(0, 0);
    render_frame_end();
}
static void test_cube_pair_active_unit(void) {
    DResult r[2];
    diff_run(scen_cube_pair_unit, 2, r);
    diff_same(r, 2, "scen_cube_pair_unit");
}

/* the block copy's rejected blit (render_block_copy into the top display inside a capture): the capture fails */
static void test_block_copy_error(void) {
    InterpFrameInfo fi;
    aux_frame_begin(270);
    g_inject_blit_err = 1;
    render_block_copy(g_aux, g_disp_top, sizeof g_aux);
    CHECK(g_inject_blit_err == 0);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 0);
    CHECK(interp_debug_frame_info(0, &fi) && !fi.eligible && fi.why == INTERP_FB_GL_ERROR);
    render_frame_end();
    aux_frame_begin(271);   /* and recovers */
    render_block_copy(g_aux, g_disp_top, sizeof g_aux);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    uint64_t top = tex_content(render_debug_display_tex((uintptr_t)g_disp_top, NULL));
    InterpFallback why;
    CHECK(run_b(&why) == INTERP_REPLAYED);
    CHECK(tex_content(render_replay_disp_tex(0)) == top);
    render_frame_end();
}

/* ================================================================== review regressions (4) */

/* C1: one object on units 0 and 1 with different sampler requests. bind_unit writes the parameters into the object
   per unit, so canonically BOTH units sample with the last unit's; the replay (a sampler object per unit) must
   sample exactly that too - a 2D texture entry and a render target alike */
static void alias_frame(uint32_t id, const RTexUnit *u0, const RTexUnit *u1) {
    interp_submission_begin(id);
    render_fill(g_aux2, sizeof g_aux2, 0x000000FFu, 32);
    draw_units_into(g_aux2, u0, u1);
    top_transfer_of(g_aux2);
}
static void test_r4_alias_replay(void) {
    InterpFallback why;
    RTexUnit a0 = tex_unit(g_tex2, 32, 32), a1 = a0;
    a0.wrap_s = a0.wrap_t = 2; a0.min = 3; a0.mag = 1;   /* REPEAT, LINEAR */
    a1.wrap_s = a1.wrap_t = 0; a1.min = 0; a1.mag = 0;   /* CLAMP_TO_EDGE, NEAREST */
    alias_frame(300, &a0, &a1);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    CHECK(replay_exact(top_now(), &why) == INTERP_REPLAYED);
    render_set_texconfig(0, 0);
    render_frame_end();
    /* the render target g_rtt on both units */
    render_fill(g_rtt, sizeof g_rtt, 0x336699FFu, 32);
    RTexUnit r0 = tex_unit(g_rtt, 64, 64), r1 = r0;
    r0.wrap_s = r0.wrap_t = 2; r0.min = 3; r0.mag = 1;
    r1.wrap_s = r1.wrap_t = 3; r1.min = 0; r1.mag = 0;   /* MIRRORED_REPEAT, NEAREST */
    interp_submission_begin(301);
    render_fill(g_rtt, sizeof g_rtt, 0x336699FFu, 32);
    render_fill(g_aux2, sizeof g_aux2, 0x000000FFu, 32);
    draw_units_into(g_aux2, &r0, &r1);
    top_transfer_of(g_aux2);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    CHECK(replay_exact(top_now(), &why) == INTERP_REPLAYED);
    render_set_texconfig(0, 0);
    render_frame_end();
}

/* C4: a cube on unit 1 keeps unit 1's 2D binding, which the shader still samples (tex1); its object's parameters can
   change after the seal. Unit 0's cube is sampled from texcube0 only (unit 0's 2D binding is never read): unaffected */
static void test_r4_cube_pair_unit1(void) {
    InterpFallback why;
    InterpFrameInfo fi;
    RTexUnit p0 = tex_unit(g_tex1, 16, 16), pa = tex_unit(g_tex2, 32, 32);
    pa.wrap_s = pa.wrap_t = 2;
    draw_units_into(g_aux2, &p0, &pa);   /* unit 1: g_tex2's object, REPEAT */
    interp_submission_begin(310);
    render_fill(g_aux2, sizeof g_aux2, 0x000000FFu, 32);
    RTexUnit uc;
    cube_unit(&uc);
    draw_units_into(g_aux2, &p0, &uc);   /* unit 1 cube: unit 1's 2D binding (g_tex2) stays and is sampled */
    top_transfer_of(g_aux2);
    int sealed = interp_submission_seal((uintptr_t)g_disp_top);
    uint64_t top = top_now();
    RTexUnit pb = pa;
    pb.wrap_s = pb.wrap_t = 0; pb.min = 0; pb.mag = 0;
    draw_units_into(g_main, &p0, &pb);   /* canonical after the seal: g_tex2's object gets other parameters */
    CHECK(replay_exact(top, &why) == INTERP_CANONICAL);
    CHECK(!sealed && interp_debug_frame_info(0, &fi) && fi.why == INTERP_FB_UNCAPTURED_DRAW);
    render_set_texconfig(0, 0);
    render_frame_end();
}

/* C2: the first bind of a fresh texture / framebuffer name is rejected (GL keeps the unit's / target's previous
   binding): nothing is written through the previous binding - canonical renders exactly as without the fault */
static void scen_seed_bind(int v) {
    game_frame(0);
    render_frame_end();
    interp_debug_set_seeding(1);
    interp_submission_begin(320);
    if (v == 1) g_inject_bind_reject_next = 1;   /* the first seed's texture */
    if (v == 2) g_inject_fresh_fbo_bind = 0;     /* the first seed's framebuffer */
    game_frame(1);   /* g_main / g_depth from before the capture: seeded at their first touch */
    CHECK(g_inject_bind_reject_next == 0 && g_inject_bind_reject == 0 && g_inject_fresh_fbo_bind == -1);
    g_inject_fresh_fbo_bind = -1;
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == !v);
    render_frame_end();
    game_frame(0);
    render_frame_end();
}
static void test_r4_seed_bind(void) {
    DResult r[3];
    diff_run(scen_seed_bind, 3, r);
    diff_same(r, 3, "scen_seed_bind");
}

/* C2 (replay side), C5: a process's FIRST replay allocates the replay-owned LUT textures, samplers and combined
   framebuffers. A rejected first bind writes nothing into the canonical object still bound there; an allocation
   error is the replay's own (never drained away before it is judged); a framebuffer that was never bound is never
   cached - the next replay renders exactly */
static void scen_first_replay(int v) {
    InterpFallback why;
    game_frame(0);
    render_frame_end();
    CHECK(captured_frame(1, 0) == 1);
    uint64_t top = top_now();
    unsigned fl0 = fraglight_debug_tex(0), fog0 = render_debug_fog_tex(0);
    uint64_t flc = tex_content(fl0), fogc = tex_content(fog0);
    if (v == 1) g_inject_fresh_bind_unit = 4 + 1;   /* FL_LUT_UNIT: the replay LUT texture's first bind */
    if (v == 2) g_inject_fresh_bind_unit = 6 + 1;   /* FOG_LUT_UNIT */
    if (v == 3) g_inject_gensamp_err = 1;           /* the replay samplers: names, and GL_OUT_OF_MEMORY */
    if (v >= 4 && v < 12) g_inject_fresh_fbo_bind = v - 4;   /* each fresh framebuffer the replay binds, in turn */
    if (v == 12) g_inject_genvao_zero = 1;          /* the replay VAO: no name (GLES: VAO 0 is a real object) */
    if (v == 13) g_inject_fresh_vao_bind = 1;       /* the replay VAO's first bind (the previous VAO stays bound) */
    InterpStatus s = replay_exact(top, &why);   /* run_b: VAO 0 and every canonical VAO untouched */
    int hit = v && !g_inject_fresh_bind_unit && !g_inject_gensamp_err && g_inject_fresh_fbo_bind == -1 &&
              !g_inject_genvao_zero && !g_inject_fresh_vao_bind;
    g_inject_fresh_bind_unit = 0;
    g_inject_gensamp_err = 0;
    g_inject_fresh_fbo_bind = -1;
    g_inject_genvao_zero = g_inject_fresh_vao_bind = 0;
    if (v && (v < 4 || v >= 12)) CHECK(hit);
    if (hit) CHECK(s == INTERP_CANONICAL);
    if (!v) CHECK(s == INTERP_REPLAYED);
    CHECK(tex_content(fl0) == flc && tex_content(fog0) == fogc);   /* the canonical LUTs untouched */
    render_frame_end();
    CHECK(captured_frame(2, 0) == 1);   /* recovers: the next replay renders exactly */
    CHECK(replay_exact(top_now(), &why) == INTERP_REPLAYED);
    render_frame_end();
    game_frame(0);
    render_frame_end();
}
static void test_r4_first_replay(void) {
    enum { N = 14 };
    DResult r[N];
    diff_run(scen_first_replay, N, r);
    diff_same(r, N, "scen_first_replay");
}

/* C3: the replay's fog LUT. (a) a rejected upload is never taken as current by a later replay; (b) a key first
   registered after the seal cannot turn on fog the canonical frame did not have */
static void fog_frame(uint32_t id, uint32_t key) {
    interp_submission_begin(id);
    render_fill(g_aux, sizeof g_aux, 0x000000FFu, 32);
    ROp fog;
    memset(&fog, 0, sizeof fog);
    fog.type = ROP_FOG;
    fog.u.fog.mode = 5;
    fog.u.fog.rgb[0] = 10; fog.u.fog.rgb[2] = 220;
    fog.u.fog.key = key;
    render_exec_op(&fog);
    draw_quad((uintptr_t)g_aux, 0, 0, 0);
    fog.u.fog.mode = 0;
    render_exec_op(&fog);
    top_transfer_of(g_aux);
}
static void test_r4_fog(void) {
    InterpFallback why;
    static float lut2[128][2], lut3[128][2];
    for (int i = 0; i < 128; i++) { lut2[i][0] = 1.0f - (float)i / 128.0f; lut2[i][1] = 0.5f; lut3[i][0] = 0.25f; lut3[i][1] = 0.0f; }
    render_fog_lut_set(0x52525252u, lut2);
    fog_frame(330, 0x52525252u);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    uint64_t top = top_now();
    g_inject_teximage_oom = 1;   /* the replay LUT upload of the new key */
    CHECK(replay_exact(top, &why) == INTERP_CANONICAL);
    CHECK(g_inject_teximage_oom == 0);
    CHECK(replay_exact(top, &why) == INTERP_REPLAYED);   /* uploaded again, exact */
    render_frame_end();
    fog_frame(331, 0x53535353u);   /* not registered: canonical draws without fog */
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    top = top_now();
    render_fog_lut_set(0x53535353u, lut3);
    CHECK(replay_exact(top, &why) == INTERP_CANONICAL);
    render_frame_end();
}

/* C5: GL errors of interpolation-only work (a failed staging buffer name, a failed replay fence) are taken where
   they happen: none is left pending for the next capture window to (wrongly) blame its submission for */
static void test_r4_error_leaks(void) {
    InterpFallback why;
    InterpFrameInfo fi;
    interp_reset();   /* frame-owned buffers retired: the next seal names new ones */
    aux_frame_begin(340);
    top_transfer_of(g_aux);
    g_inject_genbuf_zero = 1;
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 0);
    CHECK(g_inject_genbuf_zero == 0);
    CHECK(interp_debug_frame_info(0, &fi) && fi.why == INTERP_FB_MISSING_RESOURCE);
    render_frame_end();
    aux_frame_begin(341);
    top_transfer_of(g_aux);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    g_inject_fence_err = 1;
    CHECK(replay_exact(top_now(), &why) == INTERP_REPLAYED);   /* the fence follows the output: it is unaffected */
    CHECK(g_inject_fence_err == 0);
    render_frame_end();
    aux_frame_begin(342);
    top_transfer_of(g_aux);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    render_frame_end();
}

/* I1: the H3D index upload goes through GL_COPY_WRITE_BUFFER and puts the binding it found back */
static void test_r4_h3d_copy_write(void) {
    if (!g_h3d_on) return;
    GLuint b = 0;
    mk_glGenBuffers(1, &b);
    mk_glBindBuffer(0x8F37, b);
    uint16_t *ix = (uint16_t *)(void *)(g_low + 0x400);
    render_mem_written(ix, 12);   /* the index buffer is uploaded again at its next draw */
    unsigned cw0 = g_copy_write_specs;
    game_frame(0);
    CHECK(g_copy_write_specs > cw0);
    CHECK(G.copy_write_buf == b);
    mk_glBindBuffer(0x8F37, 0);
    render_frame_end();
}


/* ================================================================== closure re-check regressions (review 4) */

/* CRITICAL: the replay's scan-out texture / framebuffer re-made at a new output size. A rejected first bind of either
   specifies / attaches nothing through what stays bound - unit 0: the canonical texture entry (g_tex1) the replay's
   last draw sampled (run_b: no parameter write; the object's content and later canonical samples the same); the
   previous framebuffer: a replay twin's (no re-attachment). The replay falls back */
static void scen_scanout_bind(int v) {
    InterpFallback why;
    RTexUnit u0 = tex_unit(g_tex1, 16, 16);
    aux_frame_begin(400);
    draw_units_into(g_aux2, &u0, NULL);   /* the replay's last draw: g_tex1's object on unit 0 */
    top_transfer_of(g_aux2);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    uint64_t top = top_now();
    CHECK(replay_exact(top, &why) == INTERP_REPLAYED);   /* twins, combined framebuffers and scan-out made */
    unsigned ra = g_reattach;
    g_b_out_w = 200; g_b_out_h = 120;   /* a new scan-out size: its texture and framebuffer are made again */
    if (v == 1) g_inject_fresh_bind_unit = 0 + 1;
    if (v == 2) g_inject_fresh_fbo_bind = 0;
    InterpStatus s = replay_exact(top, &why);
    CHECK(g_inject_fresh_bind_unit == 0 && g_inject_fresh_fbo_bind == -1);   /* the scan-out's binds were the ones hit */
    g_inject_fresh_bind_unit = 0;
    g_inject_fresh_fbo_bind = -1;
    CHECK(v ? s == INTERP_CANONICAL : s == INTERP_REPLAYED);
    CHECK(g_reattach == ra);
    CHECK(replay_exact(top, &why) == INTERP_REPLAYED);   /* recovers at the new size */
    g_b_out_w = 400; g_b_out_h = 240;
    render_frame_end();
    draw_units_into(g_main, &u0, NULL);   /* canonical samples g_tex1's object afterwards */
    render_set_texconfig(0, 0);
    render_frame_end();
}
static void test_rc_scanout_bind(void) {
    DResult r[3];
    diff_run(scen_scanout_bind, 3, r);
    diff_same(r, 3, "scen_scanout_bind");
}

/* CRITICAL: a rejected first bind of a fresh staging buffer while another GL user's buffer is bound to
   GL_COPY_WRITE_BUFFER: that buffer is never re-specified (it keeps its 7 bytes), its binding stays, the bind's error
   is taken by the upload (the next capture is eligible) */
static void test_rc_staging_bind(void) {
    InterpFrameInfo fi;
    InterpFallback why;
    static const uint8_t foreign[7] = {1, 2, 3, 4, 5, 6, 7};
    GLuint fb = 0;
    mk_glGenBuffers(1, &fb);
    mk_glBindBuffer(0x8F37, fb);
    mk_glBufferData(0x8F37, 7, foreign, 0x88E4);
    interp_reset();   /* frame-owned buffers retired: the next seal names new ones */
    aux_frame_begin(410);
    top_transfer_of(g_aux);
    g_inject_fresh_cw_bind = 1;
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 0);
    CHECK(g_inject_fresh_cw_bind == 0);
    CHECK(interp_debug_frame_info(0, &fi) && !fi.eligible);
    CHECK(G.copy_write_buf == fb && g_buf[fb].n == 7 && !memcmp(g_buf[fb].b, foreign, 7));
    CHECK(g_gl_error == 0);
    render_frame_end();
    aux_frame_begin(411);   /* recovers */
    top_transfer_of(g_aux);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    CHECK(replay_exact(top_now(), &why) == INTERP_REPLAYED);
    CHECK(G.copy_write_buf == fb && g_buf[fb].n == 7 && !memcmp(g_buf[fb].b, foreign, 7));
    mk_glBindBuffer(0x8F37, 0);
    render_frame_end();
}

/* (same class, H3D) the process's first model index buffer, specified through GL_COPY_WRITE_BUFFER while another GL
   user's buffer is bound there: a rejected first bind re-specifies nothing (the foreign buffer keeps its 7 bytes and
   its binding), the draw is dropped, and the next frame uploads and draws it */
static void scen_h3d_ibo_bind(int v) {
    static const uint8_t foreign[7] = {7, 6, 5, 4, 3, 2, 1};
    GLuint fb = 0;
    mk_glGenBuffers(1, &fb);
    mk_glBindBuffer(0x8F37, fb);
    mk_glBufferData(0x8F37, 7, foreign, 0x88E4);
    H3dStats st0 = h3d_stats();
    g_inject_fresh_cw_bind = v;
    game_frame(0);   /* not captured: the only GL_COPY_WRITE_BUFFER bind is the H3D index upload */
    CHECK(g_inject_fresh_cw_bind == 0);
    CHECK(G.copy_write_buf == fb && g_buf[fb].n == 7 && !memcmp(g_buf[fb].b, foreign, 7));
    H3dStats st1 = h3d_stats();
    CHECK(st1.dropped - st0.dropped == (unsigned)v);
    (void)mk_glGetError();
    render_frame_end();
    game_frame(0);
    CHECK(G.copy_write_buf == fb && g_buf[fb].n == 7 && !memcmp(g_buf[fb].b, foreign, 7));
    CHECK(h3d_stats().dropped == st1.dropped);   /* uploaded and drawn */
    render_frame_end();
}
static void test_rc_h3d_ibo_bind(void) {
    if (!g_h3d_on) return;
    DResult r[2];
    diff_run(scen_h3d_ibo_bind, 2, r);   /* forked: each child's first index upload is a fresh name's */
}

/* closure re-check #2 (CRITICAL 1, IMPORTANT 6): a regular draw, then an H3D draw dropped because a fresh name's first
   bind was rejected (0: the index buffer's, 1: the model VAO's, 2: its vertex buffer's), then a regular draw. The
   dropped draw never reaches render_draw_bind (which invalidates render.c's VAO shadow), so it must leave the bound VAO
   as found: the third draw runs in render.c's VAO. Nothing is written through the binding that stayed (render.c's VAO
   keeps its attribute pointers, its stream VBO its size and bytes); the next frame uploads and draws the model */
static void scen_h3d_fresh_binds(int v) {
    draw_quad((uintptr_t)g_main, 0, 0, 0);
    GLuint rv = G.vao, ab = G.array_buf;
    CHECK(rv != 0 && ab != 0);
    MVao vao0 = g_vao[rv];
    size_t abn = g_buf[ab].n;
    uint64_t abh = abn ? h_bytes(1, g_buf[ab].b, abn) : 0;
    H3dStats st0 = h3d_stats();
    if (v == 0) g_inject_fresh_cw_bind = 1;
    if (v == 1) g_inject_fresh_vao_bind = 1;
    if (v == 2 || v == 3) g_inject_fresh_ab_bind = 1;
    h3d_call();
    CHECK(!g_inject_fresh_cw_bind && !g_inject_fresh_vao_bind && !g_inject_fresh_ab_bind);   /* the H3D binds were hit */
    g_inject_fresh_cw_bind = g_inject_fresh_vao_bind = g_inject_fresh_ab_bind = 0;
    CHECK(h3d_stats().dropped - st0.dropped == 1);
    CHECK(G.vao == rv);
    CHECK(!memcmp(&g_vao[rv], &vao0, offsetof(MVao, alive)));
    CHECK(g_buf[ab].n == abn && (abn ? h_bytes(1, g_buf[ab].b, abn) : 0) == abh);
    CHECK(G.array_buf == ab);   /* #102: the dropped draw left GL_ARRAY_BUFFER as found (not the model's VBO) */
    (void)mk_glGetError();   /* the rejected bind's error (no capture open) */
    if (v == 3) {
        /* #102: the VBO's rejected first bind dropped the draw after the VAO name was made. That name never had a
           first bind, so the retry must check it like a fresh one: its first bind rejected now writes nothing into
           render.c's VAO (still bound) */
        render_frame_end();
        draw_quad((uintptr_t)g_main, 0, 0, 0);
        rv = G.vao;
        vao0 = g_vao[rv];
        st0 = h3d_stats();
        g_inject_fresh_vao_bind = 1;
        h3d_call();
        CHECK(!g_inject_fresh_vao_bind);
        g_inject_fresh_vao_bind = 0;
        CHECK(h3d_stats().dropped - st0.dropped == 1);
        CHECK(G.vao == rv);
        CHECK(!memcmp(&g_vao[rv], &vao0, offsetof(MVao, alive)));
        (void)mk_glGetError();
    }
    draw_quad((uintptr_t)g_main, 0, 0, 0);
    CHECK(G.vao == rv);   /* not left in VAO 0 / the model's VAO by a stale shadow */
    render_frame_end();
    st0 = h3d_stats();
    game_frame(0);
    CHECK(h3d_stats().dropped == st0.dropped);   /* uploaded and drawn */
    render_frame_end();
}
static void test_rc2_h3d_fresh_binds(void) {
    if (!g_h3d_on) return;
    DResult r[4];
    diff_run(scen_h3d_fresh_binds, 4, r);   /* forked: each child's first H3D upload uses fresh names */
}

/* closure re-check #2 (IMPORTANT 6): the canonical fog LUT texture's first bind rejected (the process's first fog
   draw): nothing is written through unit 6's previous binding (texture 0 here), that draw has no fog, a later draw
   makes the texture */
static void scen_fog_tex_bind(int v) {
    unsigned w0 = g_tex0_writes;
    if (v) g_inject_fresh_bind_unit = 6 + 1;   /* FOG_LUT_UNIT */
    game_frame(0);
    CHECK(g_inject_fresh_bind_unit == 0);
    g_inject_fresh_bind_unit = 0;
    CHECK(g_tex0_writes == w0);   /* (the frame's next fog draw made the texture) */
    (void)mk_glGetError();
    render_frame_end();
    game_frame(0);
    CHECK(render_debug_fog_tex(0) != 0 && g_tex0_writes == w0);
    render_frame_end();
}
static void test_rc2_fog_tex_bind(void) {
    DResult r[2];
    diff_run(scen_fog_tex_bind, 2, r);   /* forked: each child's first fog draw makes the canonical LUT texture */
}

/* closure re-check #2 (IMPORTANT 6): a fresh combined colour + depth framebuffer that is incomplete is never cached:
   deleted, the draw dropped, made again by the next draw */
static uint8_t g_rc2_c[TOP_W * TOP_H * 4], g_rc2_d[TOP_W * TOP_H * 4];
static void test_rc2_incomplete_fbo(void) {
    g_inject_canon_incomplete = 2;   /* g_rc2_c's, g_rc2_d's (surface_alloc), then the combined one */
    g_injected_incomplete = 0;
    draw_quad((uintptr_t)g_rc2_c, (uintptr_t)g_rc2_d, 1, 1);
    CHECK(g_inject_canon_incomplete == -1 && g_injected_incomplete != 0);
    g_inject_canon_incomplete = -1;
    GLuint bad = g_injected_incomplete;
    CHECK(!g_fbo[bad].alive);
    draw_quad((uintptr_t)g_rc2_c, (uintptr_t)g_rc2_d, 1, 1);
    CHECK(G.draw_fbo && G.draw_fbo != bad && g_fbo[G.draw_fbo].alive && g_fbo[G.draw_fbo].color && g_fbo[G.draw_fbo].depth);
    render_frame_end();
}

/* closure re-check #2 (IMPORTANT 5): a display image whose framebuffer could not be made. The transfer copies nothing,
   so it neither clears the source nor marks the display shown; the next transfer makes the image again */
static uint8_t g_rc2_disp[TOP_W * TOP_H * 4], g_rc2_rtt[TOP_W * TOP_H * 4];
static void test_rc2_display_no_fbo(void) {
    render_display_register(g_rc2_disp, sizeof g_rc2_disp, TOP_W, TOP_H, RFMT_RGBA8);
    draw_quad((uintptr_t)g_main, 0, 0, 0);
    unsigned mt = 0, fb = 0;
    render_debug_surface_fbo((uintptr_t)g_main, 0, &mt);
    uint64_t c0 = tex_content(mt);
    g_inject_fresh_fbo_bind = 0;   /* the display image's framebuffer */
    render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_rc2_disp, TOP_W, TOP_H, RFMT_RGBA8, 0, 0);
    CHECK(g_inject_fresh_fbo_bind == -1);
    g_inject_fresh_fbo_bind = -1;
    (void)mk_glGetError();
    CHECK(tex_content(mt) == c0);   /* the source is not cleared: nothing was copied out of it */
    CHECK(!render_display_shown(g_rc2_disp));
    render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_rc2_disp, TOP_W, TOP_H, RFMT_RGBA8, 0, 0);
    CHECK(render_debug_display_tex((uintptr_t)g_rc2_disp, &fb) != 0 && fb != 0);   /* made again */
    CHECK(render_display_shown(g_rc2_disp));
    /* #102: a display shown before, resized (a new image) whose framebuffer cannot be made: not shown any more */
    draw_quad((uintptr_t)g_main, 0, 0, 0);
    g_inject_fresh_fbo_bind = 0;
    render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_rc2_disp, TOP_W, TOP_H - 8, RFMT_RGBA8, 0, 0);
    CHECK(g_inject_fresh_fbo_bind == -1);
    g_inject_fresh_fbo_bind = -1;
    (void)mk_glGetError();
    CHECK(!render_display_shown(g_rc2_disp));
    render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_rc2_disp, TOP_W, TOP_H, RFMT_RGBA8, 0, 0);
    CHECK(render_display_shown(g_rc2_disp));
    /* #102: ... and one whose framebuffer is made but incomplete: not kept, so the transfer copies nothing, does not
       clear its source and does not show the display */
    draw_quad((uintptr_t)g_main, 0, 0, 0);
    c0 = tex_content(mt);
    g_inject_canon_incomplete = 0;   /* the new image's framebuffer (the source's exists) */
    g_injected_incomplete = 0;
    render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_rc2_disp, TOP_W, TOP_H - 8, RFMT_RGBA8, 0, 0);
    CHECK(g_inject_canon_incomplete == -1 && g_injected_incomplete != 0);
    g_inject_canon_incomplete = -1;
    CHECK(!g_fbo[g_injected_incomplete].alive);
    CHECK(tex_content(mt) == c0);
    CHECK(!render_display_shown(g_rc2_disp));
    (void)mk_glGetError();
    render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_rc2_disp, TOP_W, TOP_H - 8, RFMT_RGBA8, 0, 0);
    CHECK(render_display_shown(g_rc2_disp));   /* made again */
    render_frame_end();
    render_display_unregister(g_rc2_disp);
}

/* #102: with the producer on (run_suite sets ALBW_INTERP=1), a display copy GL rejects does not move the display's
   write sequence (a frame that wrote nothing would seal, and HASH report the old image COMPLETE), reports nothing
   copied and keeps its source */
/* #120: a heap address reused for a render target of another size: the fill that cleared the old-shape surface
   carries into the recreated one (its texture's content is undefined). A new surface inside an already-applied
   fill's range still starts from the defined black / far (unchanged) */
static uint8_t g_reuse_c[128 * 128 * 4], g_reuse_d[128 * 128 * 4], g_ref_c[64 * 64 * 4], g_ref_d[64 * 64 * 4];
static uint8_t g_ref_c2[64 * 64 * 4], g_ref_d2[64 * 64 * 4], g_late_c[64 * 64 * 4];
static void test_fill_reused_address(void) {
    unsigned t = 0;
    /* references: a 64x64 pair created after its fill (the pending path), and a pair with no fill at all */
    render_fill(g_ref_c, sizeof g_ref_c, 0x336699FFu, 32);
    render_fill(g_ref_d, sizeof g_ref_d, 0x00123456u, 32);
    render_set_target((uintptr_t)g_ref_c, RFMT_RGBA8, (uintptr_t)g_ref_d, RDEPTH_D24S8, 64, 64);
    render_debug_surface_fbo((uintptr_t)g_ref_c, 0, &t);
    uint64_t want_c = tex_content(t);
    render_debug_surface_fbo((uintptr_t)g_ref_d, 1, &t);
    uint64_t want_d = tex_content(t);
    render_set_target((uintptr_t)g_ref_c2, RFMT_RGBA8, (uintptr_t)g_ref_d2, RDEPTH_D24S8, 64, 64);
    render_debug_surface_fbo((uintptr_t)g_ref_c2, 0, &t);
    uint64_t black = tex_content(t);
    render_debug_surface_fbo((uintptr_t)g_ref_d2, 1, &t);
    uint64_t far = tex_content(t);
    CHECK(want_c != black && want_d != far);

    /* 128x128 at the address, filled while it exists (the fill clears it: applied), then 64x64 at the same address */
    render_set_target((uintptr_t)g_reuse_c, RFMT_RGBA8, (uintptr_t)g_reuse_d, RDEPTH_D24S8, 128, 128);
    CHECK(render_fill(g_reuse_c, sizeof g_reuse_c, 0x336699FFu, 32) == 1);
    CHECK(render_fill(g_reuse_d, sizeof g_reuse_d, 0x00123456u, 32) == 1);
    render_set_target((uintptr_t)g_reuse_c, RFMT_RGBA8, (uintptr_t)g_reuse_d, RDEPTH_D24S8, 64, 64);
    render_debug_surface_fbo((uintptr_t)g_reuse_c, 0, &t);
    CHECK(t && tex_content(t) == want_c);
    render_debug_surface_fbo((uintptr_t)g_reuse_d, 1, &t);
    CHECK(t && tex_content(t) == want_d);

    /* a new surface inside the applied fills' ranges: the defined start, as before */
    render_set_target((uintptr_t)(g_reuse_c + 64 * 64 * 4), RFMT_RGBA8, (uintptr_t)(g_reuse_d + 64 * 64 * 4), RDEPTH_D24S8, 64, 64);
    render_debug_surface_fbo((uintptr_t)(g_reuse_c + 64 * 64 * 4), 0, &t);
    CHECK(t && tex_content(t) == black);
    render_debug_surface_fbo((uintptr_t)(g_reuse_d + 64 * 64 * 4), 1, &t);
    CHECK(t && tex_content(t) == far);

    /* the pending ring is as it always was: fills that cleared a cached surface (a game clearing its buffers every
       frame) never push out a fill still waiting for its surface */
    CHECK(render_fill(g_late_c, sizeof g_late_c, 0x336699FFu, 32) == 0);
    for (int i = 0; i < 70; i++) CHECK(render_fill(g_reuse_c, 64 * 64 * 4, 0x11111111u * (unsigned)(i & 7), 32) == 1);
    render_set_target((uintptr_t)g_late_c, RFMT_RGBA8, 0, RDEPTH_D24S8, 64, 64);
    render_debug_surface_fbo((uintptr_t)g_late_c, 0, &t);
    CHECK(t && tex_content(t) == want_c);

    /* a reshaped surface with no fill covering it is left as it always was: no clear is added */
    unsigned clears0 = g_clears;
    render_set_target((uintptr_t)g_ref_c2, RFMT_RGBA8, 0, RDEPTH_D24S8, 32, 32);
    CHECK(g_clears == clears0);
    CHECK(g_gl_error == 0);
    render_set_target((uintptr_t)g_main, RFMT_RGBA8, (uintptr_t)g_depth, RDEPTH_D24S8, TOP_W, TOP_H);
    render_frame_end();
}
/* #102: the mock's digest of a draw without vertex inputs depends on `first` (gl_VertexID starts there) */
static void test_mock_first_vertex(void) {
    GLuint save = G.prog;
    for (GLuint i = 50000; i < g_next_prog; i++)
        if (g_prog[i - 50000].noattr) { G.prog = i; break; }
    CHECK(G.prog >= 50000 && g_prog[G.prog - 50000].noattr);
    if (G.prog >= 50000) CHECK(draw_digest(GL_TRIANGLE_STRIP, 4, 0, 0, 0, 0, 0) != draw_digest(GL_TRIANGLE_STRIP, 4, 0, 0, 0, 0, 1));
    G.prog = save;
}
static void test_rejected_transfer_seq(void) {
    CHECK(interp_producer_wanted());
    render_display_register(g_rc2_disp, sizeof g_rc2_disp, TOP_W, TOP_H, RFMT_RGBA8);
    draw_quad((uintptr_t)g_main, 0, 0, 0);
    CHECK(render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_rc2_disp, TOP_W, TOP_H, RFMT_RGBA8, 0, 0) == 1);
    uint64_t seq = render_display_write_seq((uintptr_t)g_rc2_disp);
    CHECK(seq != 0);
    draw_quad((uintptr_t)g_main, 0, 0, 0);
    unsigned mt = 0;
    render_debug_surface_fbo((uintptr_t)g_main, 0, &mt);
    uint64_t c0 = tex_content(mt);
    g_inject_blit_err = 1;
    CHECK(render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_rc2_disp, TOP_W, TOP_H, RFMT_RGBA8, 0, 0) == 0);
    CHECK(g_inject_blit_err == 0);
    CHECK(render_display_write_seq((uintptr_t)g_rc2_disp) == seq);
    CHECK(tex_content(mt) == c0);   /* not cleared: nothing was copied out of it */
    CHECK(render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_rc2_disp, TOP_W, TOP_H, RFMT_RGBA8, 0, 0) == 1);
    CHECK(render_display_write_seq((uintptr_t)g_rc2_disp) > seq);
    CHECK(g_gl_error == 0);
    render_frame_end();
    render_display_unregister(g_rc2_disp);
}

/* issue #102 (1): a display that was shown, resized, whose replacement image gets no framebuffer. The old image (and
   what it showed) is gone: the display is not shown until a copy into the new image succeeds (present_now clears the
   screen instead of scanning out an image nothing was copied into) */
static uint8_t g_i102_disp[TOP_W * TOP_H * 4], g_i102_disp2[TOP_W * TOP_H * 4];
static void test_i102_resize_no_fbo(void) {
    render_display_register(g_i102_disp, sizeof g_i102_disp, TOP_W, TOP_H, RFMT_RGBA8);
    draw_quad((uintptr_t)g_main, 0, 0, 0);
    CHECK(render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_i102_disp, TOP_W, TOP_H, RFMT_RGBA8, 0, 0) == 1);
    CHECK(render_display_shown(g_i102_disp));
    draw_quad((uintptr_t)g_main, 0, 0, 0);
    g_inject_fresh_fbo_bind = 0;   /* the resized image's framebuffer */
    CHECK(render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_i102_disp, TOP_W / 2, TOP_H / 2, RFMT_RGBA8, 0, 0) == 0);
    CHECK(g_inject_fresh_fbo_bind == -1);
    g_inject_fresh_fbo_bind = -1;
    (void)mk_glGetError();
    CHECK(!render_display_shown(g_i102_disp));
    /* the next copy makes the image again and shows it */
    CHECK(render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_i102_disp, TOP_W / 2, TOP_H / 2, RFMT_RGBA8, 0, 0) == 1);
    CHECK(render_display_shown(g_i102_disp));
    render_frame_end();
    render_display_unregister(g_i102_disp);
}

/* issue #102 (2): a display image whose framebuffer is incomplete keeps no framebuffer name. The transfer into it is
   not a copy: it reports failure, does not clear the source, does not mark the display shown, and the next transfer
   makes the image again */
static void test_i102_incomplete_display_fbo(void) {
    render_display_register(g_i102_disp2, sizeof g_i102_disp2, TOP_W, TOP_H, RFMT_RGBA8);
    draw_quad((uintptr_t)g_main, 0, 0, 0);
    unsigned mt = 0, fb = 0;
    render_debug_surface_fbo((uintptr_t)g_main, 0, &mt);
    uint64_t c0 = tex_content(mt);
    g_inject_canon_incomplete = 0;   /* the display image's framebuffer (surface_alloc's completeness check) */
    g_injected_incomplete = 0;
    CHECK(render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_i102_disp2, TOP_W, TOP_H, RFMT_RGBA8, 0, 0) == 0);
    CHECK(g_inject_canon_incomplete == -1 && g_injected_incomplete != 0);
    g_inject_canon_incomplete = -1;
    GLuint bad = g_injected_incomplete;
    (void)mk_glGetError();
    CHECK(bad && !g_fbo[bad].alive);   /* the incomplete framebuffer was deleted, its name not kept */
    CHECK(tex_content(mt) == c0);      /* nothing was copied out of the source: not cleared */
    CHECK(!render_display_shown(g_i102_disp2));
    CHECK(render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_i102_disp2, TOP_W, TOP_H, RFMT_RGBA8, 0, 0) == 1);
    CHECK(render_debug_display_tex((uintptr_t)g_i102_disp2, &fb) != 0 && fb != 0 && fb != bad);   /* made again */
    CHECK(render_display_shown(g_i102_disp2));
    render_frame_end();
    render_display_unregister(g_i102_disp2);
}

/* closure re-check #2 (IMPORTANT 5): a render-to-texture surface whose texture could not be made, sampled: no sampler
   parameter is written through texture 0 */
static void test_rc2_rtt_no_tex(void) {
    g_inject_fresh_bind_unit = 0 + 1;   /* g_rc2_rtt's texture (surface_alloc binds it on unit 0) */
    draw_quad((uintptr_t)g_rc2_rtt, 0, 0, 0);
    CHECK(g_inject_fresh_bind_unit == 0);
    g_inject_fresh_bind_unit = 0;
    (void)mk_glGetError();
    unsigned w0 = g_tex0_writes;
    RTexUnit u0 = tex_unit(g_rc2_rtt, TOP_W, TOP_H);
    u0.wrap_s = u0.wrap_t = 2; u0.min = 1; u0.mag = 1;
    draw_units_into(g_aux2, &u0, NULL);
    CHECK(g_tex0_writes == w0);
    render_frame_end();
}

/* closure re-check #2 (IMPORTANT 5): the ALBW_RENDER_DUMP debug readers around a draw whose colour surface has no
   framebuffer of its own (its first bind rejected; the draw goes through the combined colour + depth one): they
   never read framebuffer 0 (the window's) */
static uint8_t g_rc2_dc[TOP_W * TOP_H * 4], g_rc2_dd[TOP_W * TOP_H * 4];
static void test_rc2_dump_no_fbo(void) {
    unsigned dfb = g_default_fb_touch;
    g_inject_fresh_fbo_bind = 0;   /* g_rc2_dc's framebuffer (its texture is made) */
    draw_quad((uintptr_t)g_rc2_dc, (uintptr_t)g_rc2_dd, 1, 1);
    CHECK(g_inject_fresh_fbo_bind == -1);
    g_inject_fresh_fbo_bind = -1;
    (void)mk_glGetError();
    unsigned d0 = g_draws;
    render_debug_set_dump(0, LONG_MAX);
    draw_quad((uintptr_t)g_rc2_dc, (uintptr_t)g_rc2_dd, 1, 1);
    render_debug_set_dump(-1, -1);
    CHECK(g_draws > d0);   /* drawn (through the combined framebuffer), with the dump's probe */
    CHECK(g_default_fb_touch == dfb);
    render_frame_end();
}

/* (same class, canonical) a fresh combined colour + depth framebuffer whose first bind is rejected: nothing is attached
   through the framebuffer still bound (the previous target's), and it is never cached */
static uint8_t g_rc_c[TOP_W * TOP_H * 4], g_rc_d[TOP_W * TOP_H * 4];
static void test_rc_combined_fbo_bind(void) {
    draw_quad((uintptr_t)g_main, 0, 0, 0);   /* the bound framebuffer: g_main's */
    unsigned ra = g_reattach;
    GLuint mf = G.draw_fbo, mc = g_fbo[mf].color, md = g_fbo[mf].depth;
    g_inject_fresh_fbo_bind = 2;   /* g_rc_c's, g_rc_d's (surface_alloc), then the combined one */
    draw_quad((uintptr_t)g_rc_c, (uintptr_t)g_rc_d, 1, 1);
    CHECK(g_inject_fresh_fbo_bind == -1);
    g_inject_fresh_fbo_bind = -1;
    CHECK(g_reattach == ra && g_fbo[mf].color == mc && g_fbo[mf].depth == md);
    (void)mk_glGetError();   /* the rejected bind's error (no capture open) */
    draw_quad((uintptr_t)g_rc_c, (uintptr_t)g_rc_d, 1, 1);   /* made again: complete */
    CHECK(G.draw_fbo && G.draw_fbo != mf && g_fbo[G.draw_fbo].color && g_fbo[G.draw_fbo].depth);
    render_frame_end();
}

/* IMPORTANT: a surface whose framebuffer could not be made (first bind rejected: s->fbo == 0). Its creation clear,
   later fills and transfers never touch framebuffer 0 (the window's); a capture touching it is not replayed (canonical
   cleared / copied nothing, a replay twin would) */
static uint8_t g_rc_nofbo[TOP_W * TOP_H * 4];
static void test_rc_surface_no_fbo(void) {
    InterpFrameInfo fi;
    InterpFallback why;
    unsigned dfb = g_default_fb_touch;
    g_inject_fresh_fbo_bind = 0;
    render_fill(g_rc_nofbo, sizeof g_rc_nofbo, 0x000000FFu, 32);
    draw_quad((uintptr_t)g_rc_nofbo, 0, 0, 0);   /* surface_get: the rejected FBO, then its creation clear */
    CHECK(g_inject_fresh_fbo_bind == -1);
    g_inject_fresh_fbo_bind = -1;
    (void)mk_glGetError();   /* the rejected bind's error (no capture open) */
    CHECK(g_default_fb_touch == dfb);
    render_frame_end();
    interp_submission_begin(420);
    render_fill(g_rc_nofbo, sizeof g_rc_nofbo, 0x336699FFu, 32);
    draw_quad((uintptr_t)g_rc_nofbo, 0, 0, 0);
    top_transfer_of(g_rc_nofbo);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 0);
    CHECK(interp_debug_frame_info(0, &fi) && fi.why == INTERP_FB_MISSING_RESOURCE);
    CHECK(replay_exact(top_now(), &why) != INTERP_REPLAYED);
    CHECK(g_default_fb_touch == dfb);
    render_frame_end();
}

/* IMPORTANT: a sampler object another GL user left bound on a unit the canonical draws sample overrides the parameters
   canonical wrote; the replay would bind its own: never captured. Bound when the capture opens (and gone again before
   the seal: render_cap_entry's check), or bound inside it (render_cap_end's) */
static void rc_sampler_frame(uint32_t id, int bind_inside, GLuint fs) {
    RTexUnit p0 = tex_unit(g_tex1, 16, 16), p1 = tex_unit(g_tex2, 32, 32);
    p1.wrap_s = p1.wrap_t = 2; p1.min = 1; p1.mag = 1;   /* REPEAT, LINEAR */
    interp_submission_begin(id);
    render_fill(g_aux2, sizeof g_aux2, 0x000000FFu, 32);
    if (bind_inside) mk_BindSampler(1, fs);
    draw_units_into(g_aux2, &p0, &p1);
    top_transfer_of(g_aux2);
}
static void test_rc_foreign_sampler(void) {
    InterpFrameInfo fi;
    InterpFallback why;
    GLuint fs = 0;
    mk_GenSamplers(1, &fs);
    mk_SamplerParameteri(fs, 0x2801 /* MIN */, 0x2600);
    mk_SamplerParameteri(fs, 0x2800 /* MAG */, 0x2600);
    mk_SamplerParameteri(fs, 0x2802 /* WRAP_S */, 0x812F);
    mk_SamplerParameteri(fs, 0x2803 /* WRAP_T */, 0x812F);
    for (int inside = 0; inside < 2; inside++) {
        if (!inside) mk_BindSampler(1, fs);   /* before the capture */
        rc_sampler_frame(430 + (uint32_t)inside, inside, fs);
        CHECK(G.samp[1] == fs);   /* another GL user's binding: never changed */
        if (!inside) mk_BindSampler(1, 0);   /* unbound again before the seal: only the entry check sees it */
        CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 0);
        CHECK(interp_debug_frame_info(0, &fi) && fi.why == INTERP_FB_UNCAPTURED_DRAW);
        CHECK(replay_exact(top_now(), &why) != INTERP_REPLAYED);
        mk_BindSampler(1, 0);
        render_set_texconfig(0, 0);
        render_frame_end();
    }
    rc_sampler_frame(432, 0, fs);   /* nothing bound: captured and replayed exactly */
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    CHECK(replay_exact(top_now(), &why) == INTERP_REPLAYED);
    render_set_texconfig(0, 0);
    render_frame_end();
}

/* IMPORTANT: the current generic vertex attribute values (context state) the replay sets for constant inputs are put
   back: a canonical constant set after the seal is what GL holds after the replay (run_b compares them all) */
/* closure re-check #2 (CRITICAL 2): the replay also samples the fragment-lighting LUT (unit 4) and the fog LUT (unit 6).
   A foreign sampler there - a mipmapped one makes the single-level LUT incomplete - bound after the seal: the replay
   samples without it (as the capture did) and binds it again; bound when the capture opens (gone again before the
   seal) or inside the capture: not captured */
static void test_rc2_lut_samplers(void) {
    static const int lu[2] = {4, 6};
    InterpFrameInfo fi;
    InterpFallback why;
    GLuint fs = 0;
    mk_GenSamplers(1, &fs);
    mk_SamplerParameteri(fs, 0x2801 /* MIN */, 0x2700 /* NEAREST_MIPMAP_NEAREST */);
    mk_SamplerParameteri(fs, 0x2800 /* MAG */, 0x2600);
    /* warm-up (not captured): the mock digests every uniform a program has set, read or not - test_r4_fog left a
       fog colour in the GR program that game_frame's fog-off draws do not read (nor re-upload) */
    game_frame(0);
    render_frame_end();
    for (int k = 0; k < 2; k++) {
        GLuint u = (GLuint)lu[k];
        CHECK(captured_frame(450 + (uint32_t)k, 0) == 1);
        mk_BindSampler(u, fs);
        CHECK(replay_exact(top_now(), &why) == INTERP_REPLAYED);
        CHECK(G.samp[u] == fs);
        mk_BindSampler(u, 0);
        render_frame_end();
        for (int inside = 0; inside < 2; inside++) {
            if (!inside) mk_BindSampler(u, fs);   /* before the capture */
            interp_submission_begin(452 + (uint32_t)(2 * k + inside));
            if (inside) mk_BindSampler(u, fs);
            game_frame(0);
            CHECK(G.samp[u] == fs);   /* another GL user's binding: never changed */
            if (!inside) mk_BindSampler(u, 0);   /* unbound again before the seal: only the entry check sees it */
            CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 0);
            CHECK(interp_debug_frame_info(0, &fi) && fi.why == INTERP_FB_UNCAPTURED_DRAW);
            CHECK(replay_exact(top_now(), &why) != INTERP_REPLAYED);
            mk_BindSampler(u, 0);
            render_frame_end();
        }
    }
}

/* closure re-check #3: canonical scan-out samples the display image with its own parameters, as replay's
   scan-out does, whatever sampler another GL user left on unit 0 - and that binding is put back */
static void test_rc3_scanout_sampler(void) {
    GLuint fs = 0;
    mk_GenSamplers(1, &fs);
    mk_SamplerParameteri(fs, 0x2801 /* MIN */, 0x2703 /* LINEAR_MIPMAP_LINEAR */);
    mk_SamplerParameteri(fs, 0x2800 /* MAG */, 0x2601 /* LINEAR */);
    mk_SamplerParameteri(fs, 0x2802 /* WRAP_S */, 0x8370 /* MIRRORED_REPEAT */);
    game_frame(0);
    CHECK(render_scanout(0, g_disp_top) == 1);
    uint64_t own = g_last_eff0;
    mk_BindSampler(0, fs);
    CHECK(render_scanout(0, g_disp_top) == 1);
    CHECK(own && g_last_eff0 == own);   /* not the foreign sampler's filter / wrap */
    CHECK(G.samp[0] == fs);    /* another GL user's binding: put back */
    mk_BindSampler(0, 0);
    render_frame_end();
}

static void test_rc_generic_attribs(void) {
    InterpFallback why;
    static const float k1[4] = {0.25f, 0.5f, 0.75f, 1.0f}, k2[4] = {0.9f, 0.8f, 0.7f, 0.6f};
    interp_submission_begin(440);
    render_fill(g_aux, sizeof g_aux, 0x000000FFu, 32);
    render_set_target((uintptr_t)g_aux, RFMT_RGBA8, 0, 0, TOP_W, TOP_H);
    render_set_viewport(0, 0, TOP_W, TOP_H);
    render_set_program(RPROG_GR_DEFAULT);
    render_set_texconfig(0, 0);
    geometry();
    render_set_attrib_const(1, k1);   /* the colour input as a constant */
    render_draw(RPRIM_STRIP, 0, 4);
    top_transfer_of(g_aux);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    uint64_t top = top_now();
    geometry();
    render_set_attrib_const(1, k2);
    draw_quad((uintptr_t)g_aux2, 0, 0, 0);   /* canonical after the seal: attribute 1 = k2 */
    render_set_attrib_const(1, k2);
    render_draw(RPRIM_STRIP, 0, 4);
    CHECK(!memcmp(G.ga[1], k2, sizeof k2));
    CHECK(replay_exact(top, &why) == INTERP_REPLAYED);
    CHECK(!memcmp(G.ga[1], k2, sizeof k2));
    render_frame_end();
}

/* closure re-check #2 (IMPORTANT 4): another GL user's current generic values on an attribute the replay draws only as
   an array (0) and on one it draws as an array, then as a constant (1): both put back exactly - snapshotted before
   the replay's first draw, not after an array draw has left the value undefined */
static void test_rc2_attrib_snapshot(void) {
    InterpFallback why;
    static const float k1[4] = {0.25f, 0.5f, 0.75f, 1.0f}, f0[4] = {3, 4, 5, 6}, f1[4] = {7, 8, 9, 10};
    interp_submission_begin(462);
    render_fill(g_aux, sizeof g_aux, 0x000000FFu, 32);
    render_set_target((uintptr_t)g_aux, RFMT_RGBA8, 0, 0, TOP_W, TOP_H);
    render_set_viewport(0, 0, TOP_W, TOP_H);
    render_set_program(RPROG_GR_DEFAULT);
    render_set_texconfig(0, 0);
    geometry();
    render_draw(RPRIM_STRIP, 0, 4);   /* attribute 1: an array */
    geometry();
    render_set_attrib_const(1, k1);   /* ... then a constant */
    render_draw(RPRIM_STRIP, 0, 4);
    top_transfer_of(g_aux);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    uint64_t top = top_now();
    mk_glVertexAttrib4f(0, f0[0], f0[1], f0[2], f0[3]);   /* another GL user's values */
    mk_glVertexAttrib4f(1, f1[0], f1[1], f1[2], f1[3]);
    CHECK(replay_exact(top, &why) == INTERP_REPLAYED);
    CHECK(!memcmp(G.ga[0], f0, sizeof f0) && !memcmp(G.ga[1], f1, sizeof f1));
    render_frame_end();
}

/* closure re-check #2 (CRITICAL 3): another GL user's GL_TIME_ELAPSED query in progress across a replay. The replay
   is not timed (its Begin would fail and its End would end theirs): replayed exactly, their query still active */
static void test_rc2_foreign_timer(void) {
    if (g_gl_es) return;   /* no GL_TIME_ELAPSED timing on GLES */
    InterpFallback why;
    GLuint fq = 0;
    mk_GenQueries(1, &fq);
    game_frame(0);   /* warm-up (not captured), as test_rc2_lut_samplers */
    render_frame_end();
    CHECK(captured_frame(460, 0) == 1);
    mk_BeginQuery(0x88BF, fq);
    CHECK(replay_exact(top_now(), &why) == INTERP_REPLAYED);
    CHECK(g_active_tq == fq);
    mk_EndQuery(0x88BF);
    CHECK(g_gl_error == 0);
    render_frame_end();
}

/* 7. telemetry */
static void test_perf(void) {
    InterpPerf p;
    interp_perf_get(&p);
    CHECK(interp_perf_enabled());
    CHECK(p.submissions >= 8 && p.sealed >= 8 && p.eligible >= 5);
    CHECK(p.replays >= 6 && p.replayed >= 3 && p.fallbacks >= 4);
    CHECK(p.fallback[INTERP_FB_INVAL_GEN] >= 2 && p.fallback[INTERP_FB_CFG_GEN] >= 2 && p.fallback[INTERP_FB_UNCAPTURED_DEP] >= 1);
    CHECK(p.draws_captured > 0 && p.draws_replayed > 0 && p.nodes_kept > 0 && p.nodes_pruned > 0);
    CHECK(p.seeds_taken > 0 && p.tex_retired > 0 && p.tex_deleted > 0 && p.retire_deferred > 0);
    CHECK(p.replay_ns > 0 && p.submit_ns > 0 && p.seal_ns > 0);
    if (!g_gl_es) CHECK(p.gpu_samples > 0 && p.gpu_ns >= 250000);   /* GLES: no GL_TIME_ELAPSED */
    CHECK(p.arena_bytes_max > 0 && p.vtx_bytes_max > 0 && p.idx_bytes_max > 0);
    CHECK(p.fences > 0 && p.null_fence_grace > 0);
    for (int k = INTERP_PCT_SUBMIT; k <= INTERP_PCT_REPLAY; k++)
        CHECK(p.pct_samples[k] > 0 && p.p50[k] > 0 && p.p50[k] <= p.p95[k] && p.p95[k] <= p.p99[k]);
    if (!g_gl_es) CHECK(p.pct_samples[INTERP_PCT_GPU] > 0 && p.p99[INTERP_PCT_GPU] >= 250000);
    CHECK(p.presents == 0 && p.pct_samples[INTERP_PCT_PRESENT] == 0);   /* Phase 2 slots: unused here */
    interp_perf_note_present(8000000, 2, 1, 500000);
    interp_perf_note_present(9000000, 3, 0, 700000);
    interp_perf_get(&p);
    CHECK(p.presents == 2 && p.missed_slots == 1 && p.queue_depth_max == 3);
    CHECK(p.pct_samples[INTERP_PCT_PRESENT] == 2 && p.p50[INTERP_PCT_PRESENT] >= 8000000);
    FILE *f = tmpfile();
    CHECK(f != NULL);
    if (f) {
        interp_perf_report(f);
        CHECK(ftell(f) > 0);
        fclose(f);
    }
    interp_perf_reset();
    interp_perf_get(&p);
    CHECK(p.replays == 0);
}

/* ================================================================== producer wiring (sdk/gfx.c -> interp_producer_*)
 * Which kicks count as a producer frame (only a real GL write into the top display image seals), the submission
 * ids / generations they carry, the render_cfg_gen events, and the debug probes, run at the present as sdk/gfx.c's
 * present_now does: ALBW_INTERP_VERIFY's compare of the replay's scan-out (replay_screen[0]) with the screen target
 * canonical render_scanout drew (and that it catches a wrong B), strict failure accounting (failed reads, frames never
 * presented, write errors), ALBW_INTERP_PERF's probe replay, and ALBW_INTERP_HASH's hashes of the scanned-out screens
 * (C unaffected by B: identical with and without the probe). */
static GLuint g_scr_fbo[2], g_scr_tex[2];
static int g_scr_perturb = -1;   /* debug: this screen target changes after its scan-out (a scan-out-stage difference) */
static int g_scr_unbound = -1;   /* debug: this screen is scanned out with no screen target bound (framebuffer 0) */
static void (*g_prod_pre_probe)(void);   /* debug: runs after the scan-out / readback, before interp_producer_present */
static void *g_prod_shown_top;           /* debug: the top buffer present_now reports shown (NULL: g_disp_top) */
static int g_scr_may_clear;              /* debug: a failed scan-out is cleared as present_now does, not a CHECK failure */
static int g_scr_scanned[2];             /* the last prod_present's render_scanout results */
static int g_scr_keep_prev = -1;   /* #102: this screen's target bind is rejected (the previous screen's stays bound) */
static void prod_corrupt_replay_screen(void) {   /* a wrong B in the presented replay target only */
    GLuint t = render_replay_screen_tex(0);
    if (t && t < MAXN) g_tex[t].sym ^= 0xBADull;
}
static void prod_present(void) {   /* sdk/gfx.c present_now: scan-out, the screen readback, the probes */
    int probe = interp_producer_probe_due();
    for (int s = 0; s < 2; s++) {
        if (!g_scr_fbo[s]) {
            int w, h;
            plat_screen_size(s, &w, &h);
            mk_glGenTextures(1, &g_scr_tex[s]);
            mk_glBindTexture(GL_TEXTURE_2D, g_scr_tex[s]);
            mk_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
            mk_glGenFramebuffers(1, &g_scr_fbo[s]);
            mk_glBindFramebuffer(GL_FRAMEBUFFER, g_scr_fbo[s]);
            mk_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_scr_tex[s], 0);
        }
        static const float opaque[4] = {0, 0, 0, 1};
        if (g_scr_keep_prev != s) mk_glBindFramebuffer(GL_FRAMEBUFFER, g_scr_unbound == s ? 0 : g_scr_fbo[s]);
        if (g_scr_unbound != s && g_scr_keep_prev != s) {   /* the mock's draws mix into the old content: start each present from one value */
            GLuint cm = G.cmask;
            int sc = G.cap_scissor;
            G.cmask = 15;
            G.cap_scissor = 0;
            mk_ClearBufferfv(0x1800 /* GL_COLOR */, 0, opaque);
            G.cmask = cm;
            G.cap_scissor = sc;
        }
        if (g_scr_unbound != s) {
            g_scr_scanned[s] = render_scanout(s, s ? (void *)g_disp_bot : (void *)g_disp_top);
            if (!g_scr_may_clear) CHECK(g_scr_scanned[s] == 1);
            else if (!g_scr_scanned[s]) {   /* present_now: the screen is cleared instead */
                static const float clr[4] = {0, 0, 0, 1};
                GLuint cm = G.cmask;
                G.cmask = 15;
                mk_ClearBufferfv(0x1800 /* GL_COLOR */, 0, clr);
                G.cmask = cm;
            }
        }
        if (g_scr_perturb == s) g_tex[g_scr_tex[s]].sym ^= 0x5CA7ull;
        if (probe) interp_producer_screen(s, s ? (void *)g_disp_bot : g_prod_shown_top ? g_prod_shown_top : (void *)g_disp_top);
    }
    if (g_prod_pre_probe) g_prod_pre_probe();
    if (probe) interp_producer_present();
    mk_glBindFramebuffer(GL_FRAMEBUFFER, 0);
}
static InterpProducerKick prod_kick(int top_fresh) {
    InterpProducerKick k;
    memset(&k, 0, sizeof k);
    k.top_mem = (uintptr_t)g_disp_top;
    k.bot_mem = (uintptr_t)g_disp_bot;
    k.top_fresh = (uint8_t)top_fresh;
    k.bot_fresh = 1;
    k.out_w = 400;
    k.out_h = 240;
    return k;
}
enum { PK_UTIL = 0, PK_DISPLAY, PK_ZERO_B2L, PK_SKIPPED_COPY };
static uint32_t prod_kind(int flags, int kind) {   /* one bracketed early kick, then its present */
    uint32_t id = interp_producer_begin((uintptr_t)g_disp_top);
    switch (kind) {
    case PK_DISPLAY: game_frame(flags); break;
    case PK_UTIL: render_fill(g_rtt, sizeof g_rtt, 0x000000FFu, 32); break;   /* no top transfer */
    case PK_ZERO_B2L:   /* a zero-width transfer into the top display: the GFX serial moves, nothing is drawn */
        render_fill(g_rtt, sizeof g_rtt, 0x000000FFu, 32);
        CHECK(render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_disp_top, 0, TOP_H, RFMT_RGBA8, 0, 0) == 0);
        break;
    case PK_SKIPPED_COPY:   /* a TextureCopy into the top display too small to be a whole-surface GL copy */
        render_fill(g_rtt, sizeof g_rtt, 0x000000FFu, 32);
        render_block_copy(g_main, g_disp_top, 64);
        break;
    }
    InterpProducerKick k = prod_kick(kind != PK_UTIL);   /* the B2L / COPY requests did advance the GFX serial */
    interp_producer_end(id, &k);
    prod_present();
    return id;
}
static uint32_t prod_frame(int flags, int top_fresh) { return prod_kind(flags, top_fresh ? PK_DISPLAY : PK_UTIL); }
static int prod_read_hashes(const char *path, char lines[][64], int max) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    int n = 0;
    char buf[128];
    while (n < max && fgets(buf, sizeof buf, f)) {
        unsigned id;
        char top[32], bot[32];
        if (sscanf(buf, "%u %31s %31s", &id, top, bot) != 3) continue;
        snprintf(lines[n++], 64, "%s %s", top, bot);   /* ids differ between runs only by where they start */
    }
    fclose(f);
    return n;
}
static int report_has(const char *needle) {   /* interp_producer_report's text contains `needle` */
    FILE *rf = tmpfile();
    if (!rf) return 0;
    interp_producer_report(rf);
    long n = ftell(rf);
    char *buf = n > 0 ? calloc(1, (size_t)n + 1) : NULL;
    int hit = 0;
    if (buf) {
        rewind(rf);
        hit = fread(buf, 1, (size_t)n, rf) == (size_t)n && strstr(buf, needle) != NULL;
        free(buf);
    }
    fclose(rf);
    return hit;
}
static void producer_wiring_child(void) {
    InterpProducerStats s0, s1;
    InterpFrameInfo fi;
    /* pure policy */
    CHECK(interp_producer_classify(0, 1, 0x1000) == INTERP_PROD_SKIP);   /* nothing bracketed */
    CHECK(interp_producer_classify(0, 0, 0) == INTERP_PROD_SKIP);
    CHECK(interp_producer_classify(7, 0, 0x1000) == INTERP_PROD_ABORT);  /* utility kick: no top transfer */
    CHECK(interp_producer_classify(7, 1, 0) == INTERP_PROD_ABORT);       /* unknown top display buffer */
    CHECK(interp_producer_classify(7, 1, 0x1000) == INTERP_PROD_SEAL);

    /* off (default): nothing bracketed, nothing captured, no GL work */
    interp_debug_set_producer_modes(0, 0, "");
    interp_set_enabled(0);
    CHECK(!interp_producer_wanted());
    interp_producer_stats(&s0);
    GState g0, g1;
    gstate_get(&g0);
    uint32_t off_id = interp_producer_begin((uintptr_t)g_disp_top);
    CHECK(off_id == 0 && !interp_capturing());
    InterpProducerKick ko = prod_kick(1);
    interp_producer_end(off_id, &ko);
    CHECK(!interp_producer_probe_due());
    gstate_get(&g1);
    CHECK(gstate_eq(&g0, &g1));
    interp_producer_stats(&s1);
    CHECK(s1.last_id == s0.last_id && s1.opened == s0.opened && s1.hashed == s0.hashed);

    /* on: a display kick is sealed under a new monotonic id and the current render_cfg_gen */
    interp_set_enabled(1);
    CHECK(interp_producer_wanted());
    interp_producer_stats(&s0);
    uint32_t id1 = prod_frame(0, 1);
    CHECK(id1 != 0 && !interp_capturing());
    CHECK(interp_debug_frame_info(0, &fi) && fi.sealed && fi.eligible && fi.submission_id == id1);
    CHECK(fi.cfg_gen == interp_cfg_gen());
    /* a utility kick is aborted: the sealed frame stays current, nothing is left building, and its id goes back (ids
       number canonical display kicks only) */
    uint32_t id2 = prod_frame(0, 0);
    CHECK(id2 == id1 + 1 && !interp_capturing());
    CHECK(interp_debug_frame_info(0, &fi) && fi.submission_id == id1);
    CHECK(!interp_debug_frame_info(2, &fi));
    interp_producer_stats(&s1);
    CHECK(s1.opened == s0.opened + 2 && s1.sealed == s0.sealed + 1 && s1.eligible == s0.eligible + 1);
    CHECK(s1.not_display == s0.not_display + 1 && s1.probes == s0.probes);   /* no probe without VERIFY / PERF */
    CHECK(s1.last_id == id1);
    /* review fix 1: the GFX serial moved but nothing was drawn into the top display (a zero-width transfer, a COPY
       the renderer skipped): aborted, never sealed */
    interp_producer_stats(&s0);
    uint32_t idz = prod_kind(0, PK_ZERO_B2L);
    uint32_t idc = prod_kind(0, PK_SKIPPED_COPY);
    interp_producer_stats(&s1);
    CHECK(idz == id1 + 1 && idc == id1 + 1 && s1.last_id == id1 && !interp_capturing());
    CHECK(s1.sealed == s0.sealed && s1.not_display == s0.not_display + 2);
    CHECK(interp_debug_frame_info(0, &fi) && fi.submission_id == id1);
    /* render_display_write_seq moves on a real copy into the display only */
    uint64_t w0 = render_display_write_seq((uintptr_t)g_disp_top);
    CHECK(render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_disp_top, 0, TOP_H, RFMT_RGBA8, 0, 0) == 0);
    render_block_copy(g_main, g_disp_top, 64);
    CHECK(render_display_write_seq((uintptr_t)g_disp_top) == w0);
    /* Codex (gpt-6.2-sol) F2: a transfer whose physical destination rounds down to zero pixels draws nothing either -
       a 1-pixel-wide source with 2x horizontal AA (ow = 1 / 2), a 1-row source with 2x2 AA (oh = 1 / 2) */
    render_transfer(g_main, 1, TOP_H, RFMT_RGBA8, g_disp_top, TOP_W, TOP_H, RFMT_RGBA8, 0, 1);
    CHECK(render_display_write_seq((uintptr_t)g_disp_top) == w0);
    render_transfer(g_main, TOP_W, 1, RFMT_RGBA8, g_disp_top, TOP_W, TOP_H, RFMT_RGBA8, 0, 2);
    CHECK(render_display_write_seq((uintptr_t)g_disp_top) == w0);
    game_frame(0);
    CHECK(render_display_write_seq((uintptr_t)g_disp_top) > w0);

    /* render_cfg_gen: every cause bumps it once, counted by cause */
    for (int ev = 0; ev < INTERP_CFG_EVENT_COUNT; ev++) {
        interp_producer_stats(&s0);
        uint32_t g = interp_cfg_gen();
        interp_note_cfg_event((InterpCfgEvent)ev);
        interp_producer_stats(&s1);
        CHECK(interp_cfg_gen() == g + 1);
        CHECK(s1.cfg_events[ev] == s0.cfg_events[ev] + 1);
    }
    /* review fix 4: platform.c's per-frame presentation geometry - any field (a window's drawable pixel size at the
       same logical size, a single-screen flip at the same sizes) bumps once; an unchanged frame does not */
    {
        int sig[8] = {400, 240, 320, 240, 1, 1, 0, 0};
        interp_note_present_geom(sig, 8);
        uint32_t g = interp_cfg_gen();
        interp_producer_stats(&s0);
        CHECK(interp_note_present_geom(sig, 8) == 0 && interp_cfg_gen() == g);
        sig[2] = 640;   /* the bottom window's drawable pixels (e.g. a HiDPI move), logical geometry unchanged */
        CHECK(interp_note_present_geom(sig, 8) == 1 && interp_cfg_gen() == g + 1);
        CHECK(interp_note_present_geom(sig, 8) == 0 && interp_cfg_gen() == g + 1);
        sig[6] = 1;     /* single-screen flip: the bottom screen comes up, every size the same */
        CHECK(interp_note_present_geom(sig, 8) == 1 && interp_cfg_gen() == g + 2);
        interp_producer_stats(&s1);
        CHECK(s1.cfg_events[INTERP_CFG_RESIZE] == s0.cfg_events[INTERP_CFG_RESIZE] + 2);
    }
    /* ... and the renderer's own producers report theirs */
    interp_producer_stats(&s0);
    render_set_widescreen(427);
    render_set_widescreen(427);   /* unchanged: no bump */
    render_set_widescreen(400);
    render_display_register(g_disp_top, sizeof g_disp_top, TOP_W, TOP_H, RFMT_RGBA8);
    render_ss_loaded();
    interp_producer_stats(&s1);
    CHECK(s1.cfg_events[INTERP_CFG_WIDESCREEN] == s0.cfg_events[INTERP_CFG_WIDESCREEN] + 2);
    CHECK(s1.cfg_events[INTERP_CFG_DISPLAY] == s0.cfg_events[INTERP_CFG_DISPLAY] + 1);
    CHECK(s1.cfg_events[INTERP_CFG_STATE_LOAD] == s0.cfg_events[INTERP_CFG_STATE_LOAD] + 1);
    /* a frame captured across a bump is sealed ineligible (counted by reason) and never probed */
    interp_debug_set_producer_modes(1, -1, NULL);
    interp_producer_stats(&s0);
    uint32_t id3 = interp_producer_begin((uintptr_t)g_disp_top);
    game_frame(0);
    interp_note_cfg_event(INTERP_CFG_PAUSE);
    InterpProducerKick k = prod_kick(1);
    interp_producer_end(id3, &k);
    prod_present();
    interp_producer_stats(&s1);
    CHECK(interp_debug_frame_info(0, &fi) && fi.submission_id == id3 && !fi.eligible && fi.why == INTERP_FB_CFG_GEN);
    CHECK(s1.fallback[INTERP_FB_CFG_GEN] == s0.fallback[INTERP_FB_CFG_GEN] + 1 && s1.probes == s0.probes);

    /* ALBW_INTERP_VERIFY: B == A on the presented output, read back and compared at the present */
    char hp[4][256];
    const char *tmp = getenv("TMPDIR");
    for (int r = 0; r < 4; r++) {
        snprintf(hp[r], sizeof hp[r], "%s/interp_hash_%d_%d.txt", tmp && *tmp ? tmp : "/tmp", (int)getpid(), r);
        remove(hp[r]);
    }
    interp_debug_set_producer_modes(1, -1, hp[1]);
    interp_producer_stats(&s0);
    CHECK(!strcmp(interp_producer_verify_status(&s0), "INCOMPLETE"));   /* nothing verified yet: never a pass */
    prod_frame(0, 1);   /* A, B */
    prod_frame(1, 1);   /* C: inherits the previous frame's attachments, then its own B */
    interp_producer_stats(&s1);
    CHECK(s1.probes == s0.probes + 2 && s1.probe_replayed == s0.probe_replayed + 2);
    CHECK(s1.identical == s0.identical + 2 && s1.mismatched == s0.mismatched && s1.read_errors == s0.read_errors);
    CHECK(s1.hashed == s0.hashed + 2);
    CHECK(!strcmp(interp_producer_verify_status(&s1), "PASS") && report_has("verify-summary verified=2 mismatched=0"));
    CHECK(report_has("status=PASS") && !report_has("interp-verify-fail"));
    /* review fix 2: a wrong B only in the presented replay target (replay_screen[0], after the scan-out) is caught */
    interp_debug_set_post_hook(prod_corrupt_replay_screen);
    prod_frame(0, 1);
    interp_debug_set_post_hook(NULL);
    interp_producer_stats(&s0);
    CHECK(s0.mismatched == s1.mismatched + 1 && s0.identical == s1.identical);
    CHECK(!strcmp(interp_producer_verify_status(&s0), "FAIL") && report_has("status=FAIL"));
    /* ALBW_INTERP_PERF alone: the probe replay, no readback (nothing compares or hashes the pixels, and a
       synchronous glReadPixels of both screens per present would stall the loop the probe is timing) */
    interp_debug_set_producer_modes(0, 1, "");
    unsigned rp0 = g_read_pixels;
    prod_frame(0, 1);
    CHECK(g_read_pixels == rp0);
    interp_producer_stats(&s1);
    CHECK(s1.probes == s0.probes + 1 && s1.probe_replayed == s0.probe_replayed + 1);
    CHECK(s1.identical == s0.identical && s1.mismatched == s0.mismatched && s1.hashed == s0.hashed);
    CHECK(report_has("interp-producer: kicks opened"));

    /* ALBW_INTERP_HASH without ALBW_INTERP: the same canonical frames hash the same as with A -> B (C unaffected) */
    interp_set_enabled(0);
    interp_debug_set_producer_modes(0, 0, hp[0]);
    CHECK(interp_producer_wanted());
    rp0 = g_read_pixels;
    uint32_t h1 = prod_frame(0, 1);
    CHECK(h1 != 0 && !interp_capturing());
    CHECK(g_read_pixels == rp0 + 2);   /* the hash reads both screen targets, once each */
    prod_frame(1, 1);
    prod_frame(0, 0);   /* a utility kick: no line */
    prod_kind(0, PK_ZERO_B2L);   /* review fix 1: no line either (the previous image is still in the slot) */
    char la[4][64], lb[4][64];
    int na = prod_read_hashes(hp[0], la, 4), nb = prod_read_hashes(hp[1], lb, 4);
    CHECK(na == 2 && nb == 3);   /* the verify run also hashed the corrupted-B frame (a frame-0 image again) */
    if (nb == 3) CHECK(!strcmp(lb[2], la[0]));   /* a wrong B never reaches the canonical screens */
    for (int i = 0; i < na && i < 2; i++) CHECK(!strcmp(la[i], lb[i]));
    CHECK(na == 2 && strcmp(la[0], la[1]) != 0);   /* A and C are different images */
    interp_producer_stats(&s0);
    CHECK(!strcmp(interp_producer_hash_status(&s0), "COMPLETE"));
    /* review fix 2: the hash is taken downstream of the scan-out - a difference only there changes it */
    interp_debug_set_producer_modes(0, 0, hp[2]);
    prod_frame(0, 1);
    g_scr_perturb = 0;
    prod_frame(1, 1);
    g_scr_perturb = -1;
    char lc[4][64];
    int nc = prod_read_hashes(hp[2], lc, 4);
    CHECK(nc == 2 && !strcmp(lc[0], la[0]) && strcmp(lc[1], la[1]) != 0);

    /* review fix 3: a failed read is a hard failure, never a hashed / verified frame */
    interp_debug_set_producer_modes(0, 0, hp[3]);
    interp_producer_stats(&s0);
    g_inject_read_err = 1;
    uint32_t hf = prod_frame(0, 1);   /* screen 0's readback rejected by GL */
    g_scr_unbound = 1;
    prod_frame(1, 1);                 /* screen 1 with no screen target bound (framebuffer 0 is never read) */
    g_scr_unbound = -1;
    interp_producer_stats(&s1);
    CHECK(s1.hash_read_failed == s0.hash_read_failed + 2 && s1.hashed == s0.hashed);
    CHECK(!strcmp(interp_producer_hash_status(&s1), "INCOMPLETE") && report_has("hash-summary") && report_has("status=INCOMPLETE"));
    {
        FILE *f = fopen(hp[3], "r");
        char buf[256] = "";
        int incomplete = 0;
        while (f && fgets(buf, sizeof buf, f)) incomplete += strstr(buf, "HASH-INCOMPLETE") != NULL;
        if (f) fclose(f);
        CHECK(incomplete == 2);
        (void)hf;
    }
    /* #102: the bottom screen's bind rejected: GL keeps the top target bound, the scan-out draws over it and the
       readback reads it again - a failed read, never the top target hashed as the bottom screen */
    interp_producer_stats(&s0);
    g_scr_keep_prev = 1;
    prod_frame(1, 1);
    g_scr_keep_prev = -1;
    interp_producer_stats(&s1);
    CHECK(s1.hash_read_failed == s0.hash_read_failed + 1 && s1.hashed == s0.hashed);
    /* a sealed frame never presented (the next bracket opens first): counted, not silently skipped */
    interp_producer_stats(&s0);
    uint32_t un = interp_producer_begin((uintptr_t)g_disp_top);
    game_frame(0);
    InterpProducerKick ku = prod_kick(1);
    interp_producer_end(un, &ku);
    CHECK(interp_producer_probe_due());
    prod_frame(1, 1);
    interp_producer_stats(&s1);
    CHECK(s1.hash_unpresented == s0.hash_unpresented + 1);
    /* write failures: an unwritable hash file */
    char bad[300];
    snprintf(bad, sizeof bad, "%s/no-such-dir-%d/h.txt", tmp && *tmp ? tmp : "/tmp", (int)getpid());
    interp_debug_set_producer_modes(0, 0, bad);
    interp_producer_stats(&s0);
    prod_frame(0, 1);
    interp_producer_stats(&s1);
    CHECK(s1.hash_write_failed == s0.hash_write_failed + 1 && s1.hashed == s0.hashed);
    /* Codex (gpt-6.2-sol) F8: a write error after the file opened (/dev/full: fopen succeeds, the flush fails) is a
       failure too, and the file takes no more lines */
    if (access("/dev/full", W_OK) == 0) {
        interp_debug_set_producer_modes(0, 0, "/dev/full");
        interp_producer_stats(&s0);
        prod_frame(0, 1);
        prod_frame(0, 1);
        interp_producer_stats(&s1);
        CHECK(s1.hash_write_failed >= s0.hash_write_failed + 1 && s1.hashed == s0.hashed);
    }
    /* the verify side: a failed readback of either image is a read error, never a verified frame */
    interp_set_enabled(1);
    interp_debug_set_producer_modes(1, -1, "");
    rp0 = g_read_pixels;
    prod_frame(0, 1);   /* a clean frame first: what follows must still make the summary INCOMPLETE */
    CHECK(g_read_pixels == rp0 + 2);   /* VERIFY without HASH: the canonical top screen and the replay's, not the bottom */
    interp_producer_stats(&s0);
    CHECK(!strcmp(interp_producer_verify_status(&s0), "FAIL"));   /* the corrupted-B frame above is still counted */
    g_inject_read_err = 1;
    prod_frame(1, 1);
    interp_producer_stats(&s1);
    CHECK(s1.read_errors == s0.read_errors + 1 && s1.identical == s0.identical);
    /* Codex (gpt-6.2-sol) F8: the canonical read succeeds and the replay's read fails: a read error as well */
    interp_producer_stats(&s0);
    g_inject_read_err = 1;
    g_inject_read_skip = 1;
    prod_frame(1, 1);
    CHECK(g_inject_read_err == 0);   /* the second read of the frame (the replay's) was the one rejected */
    interp_producer_stats(&s1);
    CHECK(s1.read_errors == s0.read_errors + 1 && s1.identical == s0.identical && s1.probe_replayed == s0.probe_replayed + 1);
    for (int r = 0; r < 4; r++) remove(hp[r]);

    /* review fix 5: debug dump files are created exclusively and never at a truncated path */
    {
        char dir[256], big[400], tgt[300], lnk[300];
        snprintf(dir, sizeof dir, "%s", tmp && *tmp ? tmp : "/tmp");
        size_t dl = strlen(dir);
        if (dl && dir[dl - 1] == '/') dir[dl - 1] = 0;
        char nm[64];
        snprintf(nm, sizeof nm, "interp_dump_%d.ppm", (int)getpid());
        char full[300];
        snprintf(full, sizeof full, "%s/%s", dir, nm);
        remove(full);
        FILE *f = interp_debug_create_file(dir, nm, big, sizeof big);
        CHECK(f != NULL);
        if (f) fclose(f);
        CHECK(interp_debug_create_file(dir, nm, big, sizeof big) == NULL);   /* exists: never reused / truncated */
        remove(full);
        /* one byte short: a truncated path would be a creatable sibling name ("....pp") - refused, nothing created */
        char trunc[300];
        snprintf(trunc, sizeof trunc, "%s", full);
        trunc[strlen(trunc) - 1] = 0;
        remove(trunc);
        CHECK(interp_debug_create_file(dir, nm, big, strlen(full)) == NULL);
        FILE *chk = fopen(trunc, "r");
        CHECK(chk == NULL);
        if (chk) fclose(chk);
        remove(trunc);
        chk = fopen(full, "r");
        CHECK(chk == NULL);
        if (chk) fclose(chk);
        /* a symlink planted at the predictable name: not followed, its target untouched */
        snprintf(tgt, sizeof tgt, "%s/interp_dump_target_%d", dir, (int)getpid());
        snprintf(lnk, sizeof lnk, "%s/%s", dir, nm);
        remove(tgt);
        remove(lnk);
        FILE *t = fopen(tgt, "w");
        if (t) { fputs("keep", t); fclose(t); }
        CHECK(symlink(tgt, lnk) == 0);
        CHECK(interp_debug_create_file(dir, nm, big, sizeof big) == NULL);
        t = fopen(tgt, "r");
        char kb[8] = "";
        if (t) { if (!fgets(kb, sizeof kb, t)) kb[0] = 0; fclose(t); }
        CHECK(!strcmp(kb, "keep"));
        remove(lnk);
        remove(tgt);
    }
    /* #102: the probe replay's own screen target bind rejected. Its clear and scan-out must not land in what is bound
       then; the replay falls back and the canonical bottom screen target keeps the canonical frame's content. (In
       this harness the bind error alone already made the old code fall back, and what was bound was a replay
       twin: a regression check, it does not fail on the old code) */
    interp_debug_set_producer_modes(1, -1, "");
    prod_frame(0, 1);   /* the replay screen target exists after this probe */
    CHECK(render_replay_screen_tex(0) != 0);
    uint64_t bot0 = g_scr_tex[1] ? tex_content(g_scr_tex[1]) : 0;
    InterpProducerStats r0, r1;
    interp_producer_stats(&r0);
    g_inject_bind_color = render_replay_screen_tex(0);
    prod_frame(0, 1);
    CHECK(g_inject_bind_color == 0);   /* the replay's bind was hit */
    g_inject_bind_color = 0;
    (void)mk_glGetError();
    interp_producer_stats(&r1);
    CHECK(r1.identical == r0.identical);   /* not verified from a frame that was never drawn */
    CHECK(g_scr_tex[1] && tex_content(g_scr_tex[1]) == bot0);
    interp_debug_set_producer_modes(-1, -1, "");
}
/* final verification fixes: each in a fresh child (the producer's verdict counters start clean) */
static int final_has(const char *needle) {   /* interp_producer_final_report's text contains `needle` */
    FILE *rf = tmpfile();
    if (!rf) return 0;
    interp_producer_final_report(rf);
    long n = ftell(rf);
    char *buf = n > 0 ? calloc(1, (size_t)n + 1) : NULL;
    int hit = 0;
    if (buf) {
        rewind(rf);
        hit = fread(buf, 1, (size_t)n, rf) == (size_t)n && strstr(buf, needle) != NULL;
        free(buf);
    }
    fclose(rf);
    return hit;
}
static int file_has(const char *path, const char *needle) {
    FILE *f = fopen(path, "r");
    char buf[256];
    int hit = 0;
    while (f && !hit && fgets(buf, sizeof buf, f)) hit = strstr(buf, needle) != NULL;
    if (f) fclose(f);
    return hit;
}
static void final_hash_path(char *p, size_t cap, int r) {
    const char *tmp = getenv("TMPDIR");
    snprintf(p, cap, "%s/interp_final_%d_%d.txt", tmp && *tmp ? tmp : "/tmp", (int)getpid(), r);
    remove(p);
}
static void final_warmup(void) {   /* no producer frame first: the game's VERIFY is on from its very first frame */
    interp_set_enabled(1);
    interp_debug_set_producer_modes(0, 0, "");
}
static uint32_t prod_seal_unpresented(void) {   /* a display kick sealed, its present not (yet) run */
    uint32_t id = interp_producer_begin((uintptr_t)g_disp_top);
    game_frame(0);
    InterpProducerKick k = prod_kick(1);
    interp_producer_end(id, &k);
    CHECK(interp_producer_probe_due());
    return id;
}
/* fix 1: after a verified frame, a failed canonical top-screen read on a sealed frame the replay then rejects
   (cfg-gen moved between the seal and the present) is still a read failure: never PASS, never read-failed=0 */
static void final_canon_read_child(void) {
    final_warmup();
    interp_set_enabled(1);
    interp_debug_set_producer_modes(1, -1, "");
    InterpProducerStats s0, s1;
    prod_frame(0, 1);
    interp_producer_stats(&s0);
    CHECK(s0.identical == 1 && !strcmp(interp_producer_verify_status(&s0), "PASS") && final_has("status=PASS"));
    prod_seal_unpresented();
    interp_note_cfg_event(INTERP_CFG_PAUSE);   /* the replay now falls back on cfg-gen */
    g_inject_read_err = 1;                     /* the next glReadPixels: the canonical top screen's */
    prod_present();
    interp_producer_stats(&s1);
    CHECK(s1.fallback[INTERP_FB_CFG_GEN] == s0.fallback[INTERP_FB_CFG_GEN] + 1 && s1.probe_replayed == s0.probe_replayed);
    CHECK(s1.read_errors == s0.read_errors + 1 && s1.identical == s0.identical);
    CHECK(!strcmp(interp_producer_verify_status(&s1), "INCOMPLETE"));
    CHECK(final_has("read-failed=1") && !final_has("status=PASS"));
    interp_debug_set_producer_modes(-1, -1, "");
}
/* the very first producer frame, VERIFY on from the start (as the game runs it): no screen target exists before this
   present, so it is created here (the mock leaves it bound on whatever unit was active - unit 1 after the game frame).
   The scan-out samples unit 0 only, so the canonical and replay scan-outs must agree: PASS on submission 1 */
static void final_first_frame_child(void) {
    CHECK(!g_scr_fbo[0] && !g_scr_fbo[1]);
    interp_set_enabled(1);
    interp_debug_set_producer_modes(1, -1, "");
    InterpProducerStats s;
    prod_frame(0, 1);
    interp_producer_stats(&s);
    CHECK(s.probes == 1 && s.probe_replayed == 1 && s.identical == 1 && s.mismatched == 0 && s.read_errors == 0);
    CHECK(!strcmp(interp_producer_verify_status(&s), "PASS") && final_has("verified=1 mismatched=0") && final_has("status=PASS"));
    interp_debug_set_producer_modes(-1, -1, "");
}
/* fix 2a: the final reporter with a sealed submission still waiting for its present: unpresented, never PASS /
   COMPLETE, and its id gets a HASH-INCOMPLETE line */
static void final_pending_child(void) {
    final_warmup();
    char hp[256], want[64];
    final_hash_path(hp, sizeof hp, 0);
    interp_set_enabled(1);
    interp_debug_set_producer_modes(1, -1, hp);
    InterpProducerStats s0, s1;
    prod_frame(0, 1);
    interp_producer_stats(&s0);
    CHECK(!strcmp(interp_producer_verify_status(&s0), "PASS") && !strcmp(interp_producer_hash_status(&s0), "COMPLETE"));
    uint32_t id = prod_seal_unpresented();
    CHECK(final_has("verify-summary verified=1 mismatched=0 read-failed=0 unpresented=1"));
    CHECK(final_has("hash-summary lines=1 read-failed=0 write-failed=0 unpresented=1"));
    CHECK(!final_has("status=PASS") && !final_has("status=COMPLETE"));
    interp_producer_stats(&s1);
    CHECK(s1.unpresented == s0.unpresented + 1 && s1.hash_unpresented == s0.hash_unpresented + 1);
    CHECK(!strcmp(interp_producer_verify_status(&s1), "INCOMPLETE") && !strcmp(interp_producer_hash_status(&s1), "INCOMPLETE"));
    snprintf(want, sizeof want, "%u HASH-INCOMPLETE unpresented", (unsigned)id);
    CHECK(file_has(hp, want));
    interp_debug_set_producer_modes(-1, -1, "");
    remove(hp);
}
/* fix 2b: a submission abandoned when the next bracket opens writes `<id> HASH-INCOMPLETE unpresented` */
static void final_abandon_child(void) {
    final_warmup();
    char hp[256], want[64];
    final_hash_path(hp, sizeof hp, 1);
    interp_set_enabled(0);
    interp_debug_set_producer_modes(0, 0, hp);
    InterpProducerStats s0, s1;
    interp_producer_stats(&s0);
    uint32_t un = prod_seal_unpresented();
    uint32_t next = prod_frame(1, 1);
    interp_producer_stats(&s1);
    CHECK(s1.hash_unpresented == s0.hash_unpresented + 1 && s1.hashed == s0.hashed + 1);
    snprintf(want, sizeof want, "%u HASH-INCOMPLETE unpresented", (unsigned)un);
    CHECK(file_has(hp, want));
    snprintf(want, sizeof want, "%u ", (unsigned)next);
    CHECK(file_has(hp, want) && !file_has(hp, "HASH-INCOMPLETE screen"));
    interp_debug_set_producer_modes(-1, -1, "");
    remove(hp);
}
/* fix 3 (interp side): platform.c's signature now carries the Android second surface's presence and drawable pixels
   (sampled after s2_apply). Attaching it, resizing it at the same presence and every other field the same, and
   detaching it each bump once; an unchanged frame does not */
static void final_geom_child(void) {
    InterpProducerStats s0, s1;
    /* 2 windows x (pixel w, h, target w, h), separate, single, show_bottom, swap, preset, vis x2, s2 present, w, h */
    int sig[18] = {800, 480, 400, 240, 0, 0, 320, 240, 0, 0, 0, 0, 0, 1, 1, 0, 0, 0};
    interp_note_present_geom(sig, 18);
    uint32_t g = interp_cfg_gen();
    interp_producer_stats(&s0);
    CHECK(interp_note_present_geom(sig, 18) == 0 && interp_cfg_gen() == g);
    sig[15] = 1, sig[16] = 1080, sig[17] = 1240;   /* the bottom EGL surface attached */
    CHECK(interp_note_present_geom(sig, 18) == 1 && interp_cfg_gen() == g + 1);
    CHECK(interp_note_present_geom(sig, 18) == 0 && interp_cfg_gen() == g + 1);
    sig[16] = 1240, sig[17] = 1080;                /* resized (rotated panel): only its drawable changes */
    CHECK(interp_note_present_geom(sig, 18) == 1 && interp_cfg_gen() == g + 2);
    sig[15] = 0, sig[16] = 0, sig[17] = 0;         /* detached */
    CHECK(interp_note_present_geom(sig, 18) == 1 && interp_cfg_gen() == g + 3);
    interp_producer_stats(&s1);
    CHECK(s1.cfg_events[INTERP_CFG_RESIZE] == s0.cfg_events[INTERP_CFG_RESIZE] + 3);
}
static void run_child(void (*fn)(void)) {
    fflush(stdout); fflush(stderr);
    pid_t pid = fork();
    if (pid == 0) {
        g_failures = 0;
        fn();
        fflush(stdout); fflush(stderr);
        _exit(g_failures ? 1 : 0);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    CHECK(pid > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0);
}
/* 29. ALBW_INTERP_ALPHA, the debug present: after an eligible seal the present replays the frame at that alpha and hands
   replay_screen[0] to plat_end_frame's composite (interp_present_take) - consumed once, cleared at the frame's end, 0
   after a failed replay or a present of another top buffer (the canonical target is composited). The canonical screen
   targets and every canonical texture are exactly as the canonical scan-out left them. With VERIFY too: the alpha 1
   compare first, the present after it. */
static uint64_t g_pp_scr[2], g_pp_canon;
static void pp_snapshot(void) {
    for (int s = 0; s < 2; s++) g_pp_scr[s] = tex_content(g_scr_tex[s]);
    g_pp_canon = canonical_textures_hash();
}
static void pp_bump_inval(void) { bump_from_thread(0); }
static void present_alpha_child(void) {
    InterpProducerStats s0, s1;
    InterpPerf q0, q1;
    float a = 0.0f;
    /* ALBW_INTERP_ALPHA's parser */
    CHECK(interp_parse_alpha("0.5", &a) && a == 0.5f);
    CHECK(interp_parse_alpha("1", &a) && a == 1.0f);
    CHECK(interp_parse_alpha("1e-3", &a) && a > 0.0f && a < 0.01f);
    CHECK(interp_parse_alpha("1.0000000000000001", &a) && a == 1.0f);   /* 1.0 as a double: accepted as 1 (review F6) */
    static const char *const bad[] = {"0", "-0", "-0.5", "1.5", "1.0001", "nan", "NaN", "inf", "-inf", "", "abc", "0.5x",
                                      "0.5 ", "1e-60",
                                      " 0.5", "\t1", "1.00000001"};   /* review: leading space; > 1 rounding to 1.0f */
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        a = 0.25f;
        CHECK(!interp_parse_alpha(bad[i], &a) && a == 0.25f);
    }
    CHECK(!interp_parse_alpha(NULL, &a));

    interp_set_enabled(1);
    interp_debug_set_producer_modes(0, 0, "");
    interp_debug_set_present_alpha(0.5f);
    CHECK(interp_producer_wanted());
    (void)interp_present_take();
    /* the first frame (an id gap from the suite's frames: snapped) is presented */
    interp_producer_stats(&s0);
    uint32_t id1 = prod_frame(0, 1);
    interp_producer_stats(&s1);
    CHECK(s1.present_replays == s0.present_replays + 1 && s1.presented == s0.presented + 1);
    unsigned t1 = interp_present_take();
    CHECK(t1 != 0 && t1 < MAXN && t1 == interp_replay_output_tex() && g_tex[t1].replay);
    CHECK(t1 && t1 < MAXN && tex_content(t1) == tex_content(g_scr_tex[0]));   /* B's scan-out == the canonical target */
    CHECK(interp_present_take() == 0);   /* consumed */
    render_frame_end();
    /* the next one is paired; the canonical screen targets and textures stay as the canonical scan-out left them */
    g_prod_pre_probe = pp_snapshot;
    uint32_t id2 = prod_frame(0, 1);
    g_prod_pre_probe = NULL;
    CHECK(id2 == id1 + 1 && interp_last_admit() == INTERP_ADMIT_PAIRED);
    CHECK(tex_content(g_scr_tex[0]) == g_pp_scr[0] && tex_content(g_scr_tex[1]) == g_pp_scr[1]);
    CHECK(canonical_textures_hash() == g_pp_canon);
    unsigned t2 = interp_present_take();
    CHECK(t2 != 0 && t2 < MAXN && tex_content(t2) == tex_content(g_scr_tex[0]));
    interp_producer_stats(&s1);
    CHECK(s1.present_admit[INTERP_ADMIT_PAIRED] >= 1);
    render_frame_end();
    /* not taken by a composite: gone at the frame's end, never shown by a later present */
    prod_frame(0, 1);
    render_frame_end();
    CHECK(interp_present_take() == 0);
    /* a failed replay (invalidated between the seal and the present): output 0, the canonical target is composited */
    interp_producer_stats(&s0);
    g_prod_pre_probe = pp_bump_inval;
    prod_frame(0, 1);
    g_prod_pre_probe = NULL;
    interp_producer_stats(&s1);
    CHECK(interp_replay_output_tex() == 0);
    CHECK(interp_present_take() == 0);
    CHECK(s1.present_replays == s0.present_replays + 1 && s1.presented == s0.presented);
    CHECK(s1.present_fallbacks == s0.present_fallbacks + 1);
    CHECK(s1.fallback[INTERP_FB_INVAL_GEN] == s0.fallback[INTERP_FB_INVAL_GEN] + 1);
    render_frame_end();
    /* the next frame: the previous one fails its generation check - snapped, still presented */
    interp_producer_stats(&s0);
    prod_frame(0, 1);
    interp_producer_stats(&s1);
    CHECK(interp_last_admit() == INTERP_ADMIT_SNAP_PREV_GENS);
    CHECK(s1.present_admit[INTERP_ADMIT_SNAP_PREV_GENS] == s0.present_admit[INTERP_ADMIT_SNAP_PREV_GENS] + 1);
    CHECK(interp_present_take() != 0);
    render_frame_end();
    /* this present shows another top buffer than the sealed frame's: the canonical target */
    interp_producer_stats(&s0);
    g_prod_shown_top = g_disp_bot;
    prod_frame(0, 1);
    g_prod_shown_top = NULL;
    interp_producer_stats(&s1);
    CHECK(interp_present_take() == 0);
    CHECK(s1.present_other_top == s0.present_other_top + 1 && s1.presented == s0.presented);
    render_frame_end();
    /* VERIFY and the debug present: the alpha 1 compare first, then the present */
    interp_debug_set_producer_modes(1, 0, NULL);
    prod_frame(0, 1);   /* a frame for the next one to pair with */
    render_frame_end();
    (void)interp_present_take();
    interp_producer_stats(&s0);
    interp_perf_get(&q0);
    prod_frame(0, 1);
    interp_producer_stats(&s1);
    interp_perf_get(&q1);
    CHECK(s1.identical == s0.identical + 1 && s1.mismatched == s0.mismatched);
    CHECK(q1.admit[INTERP_ADMIT_IDENTITY] == q0.admit[INTERP_ADMIT_IDENTITY] + 1);
    CHECK(q1.admit[INTERP_ADMIT_PAIRED] == q0.admit[INTERP_ADMIT_PAIRED] + 1);
    CHECK(interp_last_admit() == INTERP_ADMIT_PAIRED);   /* the present ran after the compare */
    CHECK(interp_present_take() != 0);
    CHECK(report_has("debug present: replays") && report_has(" published "));   /* handed to the composite (review F5) */
    render_frame_end();
    /* review: VERIFY and the debug present, the replay falls back - the identity probe and the present replay the same
       frame, and the fallback reason is counted once for it (the present's in present_fallbacks) */
    interp_producer_stats(&s0);
    g_prod_pre_probe = pp_bump_inval;
    prod_frame(0, 1);
    g_prod_pre_probe = NULL;
    interp_producer_stats(&s1);
    CHECK(interp_present_take() == 0);
    CHECK(s1.present_fallbacks == s0.present_fallbacks + 1);
    CHECK(s1.fallback[INTERP_FB_INVAL_GEN] == s0.fallback[INTERP_FB_INVAL_GEN] + 1);
    render_frame_end();
    interp_debug_set_producer_modes(0, 0, NULL);
    /* review: a utility kick (aborted, no frame) between two sealed frames is no frame in between - consecutive ids,
       paired, not an id gap */
    prod_frame(0, 1);
    render_frame_end();
    (void)interp_present_take();
    InterpFrameInfo fa;
    CHECK(interp_debug_frame_info(0, &fa) && fa.sealed);
    interp_producer_stats(&s0);
    prod_frame(0, 0);   /* a utility kick */
    uint32_t idu = prod_frame(0, 1);
    interp_producer_stats(&s1);
    CHECK(s1.not_display == s0.not_display + 1);
    CHECK(idu == fa.submission_id + 1 && interp_last_admit() == INTERP_ADMIT_PAIRED);
    CHECK(s1.present_admit[INTERP_ADMIT_PAIRED] == s0.present_admit[INTERP_ADMIT_PAIRED] + 1);
    CHECK(s1.present_admit[INTERP_ADMIT_SNAP_ID_GAP] == s0.present_admit[INTERP_ADMIT_SNAP_ID_GAP]);
    CHECK(interp_present_take() != 0);
    render_frame_end();
    /* a display kick in between that was not captured (here: hash-only, the producer numbers it but captures nothing)
       is a canonical frame in between: it keeps its id, and the next frame snaps as an id gap */
    prod_frame(0, 1);
    render_frame_end();
    (void)interp_present_take();
    char hp[512];
    final_hash_path(hp, sizeof hp, 9);
    interp_set_enabled(0);
    interp_debug_set_producer_modes(0, 0, hp);   /* hash-only: ids handed out, nothing captured */
    CHECK(interp_producer_wanted());
    prod_frame(0, 1);
    interp_debug_set_producer_modes(0, 0, "");
    remove(hp);
    interp_set_enabled(1);
    prod_frame(0, 1);
    CHECK(interp_last_admit() == INTERP_ADMIT_SNAP_ID_GAP);
    CHECK(interp_present_take() != 0);
    render_frame_end();
    /* review (coverage): a present texture not yet taken is gone after a replay, a present without a waiting frame, or
       interp_reset - never a stale replay_screen[0] */
    prod_frame(0, 1);
    CHECK(interp_replay_frame(1.0f, 400, 240, NULL) == INTERP_REPLAYED && interp_present_take() == 0);
    render_frame_end();
    prod_frame(0, 1);
    CHECK(!interp_producer_probe_due());
    interp_producer_present();
    CHECK(interp_present_take() == 0);
    render_frame_end();
    prod_frame(0, 1);
    interp_reset();
    CHECK(interp_present_take() == 0);
    render_frame_end();
    /* off: nothing presented */
    interp_debug_set_producer_modes(0, 0, NULL);
    interp_debug_set_present_alpha(0.0f);
    interp_producer_stats(&s0);
    prod_frame(0, 1);
    interp_producer_stats(&s1);
    CHECK(s1.present_replays == s0.present_replays && interp_present_take() == 0);
    render_frame_end();
    /* ALBW_INTERP off: the alpha alone brackets nothing */
    interp_set_enabled(0);
    interp_debug_set_present_alpha(0.5f);
    CHECK(!interp_producer_wanted());
    CHECK(interp_producer_begin((uintptr_t)g_disp_top) == 0 && interp_present_take() == 0);
    interp_debug_set_present_alpha(-1.0f);
    interp_set_enabled(1);
}
static void test_present_alpha(void) { run_child(present_alpha_child); }

/* 29 (GPT 6.3 Astra review of #136, F3): the kick's top transfer succeeds, then a whole-surface block copy of another
   size into the top display re-creates its image, whose framebuffer cannot be made. Canonical skips that copy, the
   display is not shown and present_now clears the top screen: the capture must not stand for it (ineligible), and the
   debug present shows the canonical clear, never the earlier transfer's replay */
static void present_failed_copy_child(void) {
    InterpProducerStats s0, s1;
    InterpFrameInfo fi;
    interp_set_enabled(1);
    interp_debug_set_producer_modes(0, 0, "");
    interp_debug_set_present_alpha(0.5f);
    prod_frame(0, 1);   /* a frame before: the next one is paired */
    render_frame_end();
    (void)interp_present_take();
    interp_producer_stats(&s0);
    uint32_t id = interp_producer_begin((uintptr_t)g_disp_top);
    CHECK(id != 0);
    game_frame(0);
    CHECK(render_display_shown(g_disp_top));   /* the top transfer was copied */
    g_inject_canon_incomplete = 0;   /* the re-created display image's framebuffer */
    g_injected_incomplete = 0;
    render_block_copy(g_rtt, g_disp_top, sizeof g_rtt);
    CHECK(g_inject_canon_incomplete == -1 && g_injected_incomplete != 0);
    g_inject_canon_incomplete = -1;
    (void)mk_glGetError();
    CHECK(!render_display_shown(g_disp_top));
    InterpProducerKick k = prod_kick(1);
    interp_producer_end(id, &k);
    CHECK(interp_debug_frame_info(0, &fi) && fi.submission_id == id && fi.sealed);
    CHECK(!fi.eligible && fi.why == INTERP_FB_MISSING_RESOURCE);
    g_scr_may_clear = 1;
    prod_present();
    g_scr_may_clear = 0;
    interp_producer_stats(&s1);
    CHECK(g_scr_scanned[0] == 0);              /* canonical cleared the top screen */
    CHECK(interp_present_take() == 0);         /* and the debug present shows that clear */
    CHECK(s1.presented == s0.presented);
    render_frame_end();
    interp_debug_set_present_alpha(-1.0f);
}
static void test_present_failed_copy(void) { run_child(present_failed_copy_child); }

/* 29 (GPT 6.3 Astra review of #136, F7): ALBW_INTERP_ALPHA itself, read from the environment as at process start (the
   rest of test 29 uses the debug setter): with ALBW_INTERP=1 the present replays at that alpha (paired: below 1);
   without ALBW_INTERP, or with an alpha outside (0, 1], nothing is presented */
static void present_alpha_env_run(const char *interp, const char *alpha, int expect) {
    InterpProducerStats s0, s1;
    if (interp) setenv("ALBW_INTERP", interp, 1); else unsetenv("ALBW_INTERP");
    setenv("ALBW_INTERP_ALPHA", alpha, 1);
    interp_debug_cfg_reload();
    interp_debug_set_present_alpha(-1.0f);   /* ALBW_INTERP_ALPHA's */
    interp_debug_set_producer_modes(0, 0, NULL);
    CHECK(interp_enabled() == (interp != NULL));
    if (!interp) {
        CHECK(!interp_producer_wanted());
        return;
    }
    prod_frame(0, 1);   /* a frame for the next one to pair with */
    render_frame_end();
    (void)interp_present_take();
    interp_producer_stats(&s0);
    prod_frame(0, 1);
    interp_producer_stats(&s1);
    unsigned t = interp_present_take();
    if (expect) {
        CHECK(s1.present_replays == s0.present_replays + 1 && s1.presented == s0.presented + 1);
        CHECK(s1.present_admit[INTERP_ADMIT_PAIRED] == s0.present_admit[INTERP_ADMIT_PAIRED] + 1);   /* alpha < 1 */
        CHECK(t != 0);
    } else {
        CHECK(s1.present_replays == s0.present_replays && t == 0);
    }
    render_frame_end();
}
static void present_alpha_env_child(void) {
    unsetenv("ALBW_INTERP_HASH");
    unsetenv("ALBW_INTERP_VERIFY");
    present_alpha_env_run("1", "0.5", 1);
    present_alpha_env_run(NULL, "0.5", 0);   /* needs ALBW_INTERP=1 */
    present_alpha_env_run("1", "1.5", 0);    /* not in (0, 1] */
    present_alpha_env_run("1", "0.5", 1);
}
static void test_present_alpha_env(void) { run_child(present_alpha_env_child); }

/* 32. frame_rate 120 (Phase 2): the schedule's in-between pictures */
static void subframes_child(void) {
    InterpProducerStats s0, s1;
    InterpFrameInfo fi;
    unsetenv("ALBW_INTERP");
    unsetenv("ALBW_INTERP_ALPHA");
    unsetenv("ALBW_INTERP_HASH");
    unsetenv("ALBW_INTERP_VERIFY");
    interp_debug_cfg_reload();
    interp_debug_set_present_alpha(-1.0f);
    interp_debug_set_producer_modes(0, 0, NULL);
    CHECK(!interp_enabled() && !interp_tags_wanted() && !interp_producer_wanted());
    /* on: interpolation and its tags, the producer brackets */
    CHECK(interp_subframes_enable(1) == 1);
    CHECK(interp_enabled() && interp_tags_wanted() && interp_producer_wanted());
    CHECK(interp_subframes_enable(1) == 1 && interp_enabled());   /* idempotent */
    /* the schedule's alpha alone: none yet, so no replay for presentation */
    interp_producer_stats(&s0);
    prod_frame(0, 1);
    interp_producer_stats(&s1);
    CHECK(s1.present_replays == s0.present_replays && interp_present_take() == 0);
    render_frame_end();
    /* ALBW_INTERP_ALPHA (here its debug setter) is ignored while the schedule owns the present */
    interp_debug_set_present_alpha(0.75f);
    interp_producer_stats(&s0);
    prod_frame(0, 1);
    interp_producer_stats(&s1);
    CHECK(s1.present_replays == s0.present_replays && interp_present_take() == 0);
    render_frame_end();
    interp_debug_set_present_alpha(-1.0f);
    /* ... and so is ALBW_INTERP_PERF_ALPHA's non-presenting probe */
    interp_debug_set_perf_alpha(0.5f);
    interp_producer_stats(&s0);
    prod_frame(0, 1);
    interp_producer_stats(&s1);
    CHECK(s1.perf_replays == s0.perf_replays && s1.probes == s0.probes && interp_present_take() == 0);
    render_frame_end();
    interp_debug_set_perf_alpha(-1.0f);
    /* alpha 1 is the canonical picture: no replay */
    interp_subframe_alpha(1.0f);
    interp_producer_stats(&s0);
    prod_frame(0, 1);
    interp_producer_stats(&s1);
    CHECK(s1.present_replays == s0.present_replays && interp_present_take() == 0);
    render_frame_end();
    /* 0.5 with no previous frame (interp_reset): a snapped replay, the canonical picture itself - not handed to the
       composite, counted */
    interp_reset();
    interp_subframe_alpha(0.5f);
    interp_producer_stats(&s0);
    prod_frame(0, 1);
    interp_producer_stats(&s1);
    CHECK(interp_last_admit() == INTERP_ADMIT_SNAP_NO_PREV);
    CHECK(s1.present_replays == s0.present_replays + 1 && s1.presented == s0.presented);
    CHECK(s1.present_snap_held == s0.present_snap_held + 1);
    CHECK(s1.present_admit[INTERP_ADMIT_SNAP_NO_PREV] == s0.present_admit[INTERP_ADMIT_SNAP_NO_PREV]);
    CHECK(interp_present_take() == 0);
    render_frame_end();
    /* paired: handed to the composite, once */
    interp_producer_stats(&s0);
    prod_frame(0, 1);
    interp_producer_stats(&s1);
    CHECK(interp_last_admit() == INTERP_ADMIT_PAIRED);
    CHECK(s1.presented == s0.presented + 1 && s1.present_admit[INTERP_ADMIT_PAIRED] == s0.present_admit[INTERP_ADMIT_PAIRED] + 1);
    unsigned t = interp_present_take();
    CHECK(t != 0 && t < MAXN && tex_content(t) == tex_content(g_scr_tex[0]));
    CHECK(interp_present_take() == 0);
    CHECK(report_has("120 Hz present: replays") && report_has("snapped-held 1"));
    render_frame_end();
    /* a dropped tick (alpha 0 again): no replay */
    interp_subframe_alpha(0.0f);
    interp_producer_stats(&s0);
    prod_frame(0, 1);
    interp_producer_stats(&s1);
    CHECK(s1.present_replays == s0.present_replays && interp_present_take() == 0);
    render_frame_end();
    /* VERIFY: the alpha 1 compare first, then the schedule's paired present */
    interp_subframe_alpha(0.5f);
    interp_debug_set_producer_modes(1, 0, NULL);
    interp_producer_stats(&s0);
    prod_frame(0, 1);
    interp_producer_stats(&s1);
    CHECK(s1.identical == s0.identical + 1 && s1.mismatched == s0.mismatched);
    CHECK(interp_last_admit() == INTERP_ADMIT_PAIRED && interp_present_take() != 0);
    render_frame_end();
    interp_debug_set_producer_modes(0, 0, NULL);
    /* off: interpolation off again (it was the schedule's), the retained frames dropped, the debug present back */
    CHECK(interp_subframes_enable(0) == 1);
    CHECK(!interp_enabled() && !interp_tags_wanted() && !interp_producer_wanted());
    CHECK(!interp_debug_frame_info(0, &fi) || !fi.valid);
    CHECK(interp_present_take() == 0);
    interp_set_enabled(1);
    interp_debug_set_present_alpha(0.5f);
    prod_frame(0, 1);
    render_frame_end();
    (void)interp_present_take();
    interp_producer_stats(&s0);
    prod_frame(0, 1);
    interp_producer_stats(&s1);
    CHECK(s1.present_replays == s0.present_replays + 1 && interp_present_take() != 0);   /* ALBW_INTERP_ALPHA's again */
    render_frame_end();
    interp_debug_set_present_alpha(-1.0f);
    /* interpolation already on (ALBW_INTERP): the schedule's off leaves it on */
    CHECK(interp_subframes_enable(1) == 1 && interp_subframes_enable(0) == 1);
    CHECK(interp_enabled() && interp_tags_wanted());
}
static void test_subframes(void) { run_child(subframes_child); }
/* ALBW_INTERP_CAMTRACE through the producer and the presentation (review F3, F4): each presented picture's line is the
   record that travelled with it - the debug present's replay at frame_rate 60 (alpha 0.5, not the canonical frame's
   alpha 1), another top buffer shown or a cleared top screen (not the sealed frame's camera), a present with no
   sealed frame behind it, and frame_rate 120's in-between picture then its canonical one. Nothing is written between
   the swaps (the in-between line waits for the canonical swap's call); ALBW_INTERP_CAMTRACE_MAX bounds the file; a
   write error stops the trace with a message */
typedef struct { char kind[16], res[24]; unsigned sid; double alpha, swap; } CtLine;
static void ct_dump(const char *path) {   /* a failed check's trace file, for the log */
    FILE *fp = fopen(path, "r");
    char line[512];
    fprintf(stderr, "camera trace %s:\n", path);
    while (fp && fgets(line, sizeof line, fp)) fprintf(stderr, "  %s", line);
    if (fp) fclose(fp);
}
static int ct_read(const char *path, CtLine *l, int max, int *comments) {
    FILE *fp = fopen(path, "r");
    int n = 0;
    *comments = 0;
    if (!fp) return -1;
    char line[512];
    while (fgets(line, sizeof line, fp)) {
        if (line[0] == '#') { (*comments)++; continue; }
        double t, e[3], f[3], q[4];
        if (n < max && sscanf(line, "%lf %15s %u %lf %23s %lf %lf %lf %lf %lf %lf %lf %lf %lf %lf %lf", &t, l[n].kind, &l[n].sid,
                              &l[n].alpha, l[n].res, &e[0], &e[1], &e[2], &f[0], &f[1], &f[2], &q[0], &q[1], &q[2], &q[3],
                              &l[n].swap) == 16)
            n++;
        else
            n = max + 1;
    }
    fclose(fp);
    return n;
}
static void ct_env(const char *path, const char *max) {
    if (path) setenv("ALBW_INTERP_CAMTRACE", path, 1); else unsetenv("ALBW_INTERP_CAMTRACE");
    if (max) setenv("ALBW_INTERP_CAMTRACE_MAX", max, 1); else unsetenv("ALBW_INTERP_CAMTRACE_MAX");
    interp_debug_cfg_reload();   /* (closes and flushes the file of the last setting) */
    interp_set_enabled(1);
}
static void camtrace_child(void) {
    char path[256];
    const char *tmp = getenv("TMPDIR");
    snprintf(path, sizeof path, "%s/albw_camtrace_%d.txt", tmp && *tmp ? tmp : "/tmp", (int)getpid());
    remove(path);
    CtLine l[16];
    int nc = 0, n;
    ct_env(path, NULL);
    interp_debug_set_producer_modes(0, 0, "");
    /* frame_rate 60, ALBW_INTERP_ALPHA's debug present (0.5): the canonical swap shows the replay */
    interp_debug_set_present_alpha(0.5f);
    prod_frame(0, 1);
    render_frame_end();
    (void)interp_present_take();
    interp_camtrace_present(INTERP_CT_CANON, 0, 1000);
    uint32_t id2 = prod_frame(0, 1);
    CHECK(interp_last_admit() == INTERP_ADMIT_PAIRED);
    CHECK(interp_present_take() != 0);
    interp_camtrace_present(INTERP_CT_REPLAY, 0, 2000);
    render_frame_end();
    interp_debug_set_present_alpha(-1.0f);
    /* another top buffer shown: not the sealed frame */
    g_prod_shown_top = g_disp_bot;
    uint32_t id3 = prod_frame(0, 1);
    g_prod_shown_top = NULL;
    CHECK(interp_present_take() == 0);
    interp_camtrace_present(INTERP_CT_CANON, 0, 3000);
    render_frame_end();
    /* the top screen cleared (its display image holds no copy) */
    uint32_t id4 = interp_producer_begin((uintptr_t)g_disp_top);
    game_frame(0);
    g_inject_canon_incomplete = 0;
    g_injected_incomplete = 0;
    render_block_copy(g_rtt, g_disp_top, sizeof g_rtt);
    g_inject_canon_incomplete = -1;
    (void)mk_glGetError();
    InterpProducerKick k = prod_kick(1);
    interp_producer_end(id4, &k);
    g_scr_may_clear = 1;
    prod_present();
    g_scr_may_clear = 0;
    CHECK(g_scr_scanned[0] == 0);
    interp_camtrace_present(INTERP_CT_CANON, 0, 4000);
    render_frame_end();
    /* a present with no sealed frame behind it */
    interp_camtrace_present(INTERP_CT_CANON, 0, 5000);
    /* frame_rate 120: the in-between picture, then the canonical one, both of the sealed frame */
    CHECK(interp_subframes_enable(1) == 1);
    interp_subframe_alpha(0.5f);
    prod_frame(0, 1);
    render_frame_end();
    (void)interp_present_take();
    interp_camtrace_present(INTERP_CT_CANON, 0, 6000);
    uint32_t id7 = prod_frame(0, 1);
    CHECK(interp_last_admit() == INTERP_ADMIT_PAIRED && interp_present_take() != 0);
    interp_camtrace_present(INTERP_CT_SUB, 7000000, 7004000);
    interp_camtrace_present(INTERP_CT_CANON, 7005000, 7010000);
    render_frame_end();
    CHECK(interp_subframes_enable(0) == 1);
    interp_set_enabled(1);
    ct_env(NULL, NULL);
    n = ct_read(path, l, 16, &nc);
    CHECK(n == 8 && nc == 1);
    if (n != 8 || nc != 1) ct_dump(path);
    if (n == 8) {
        CHECK(!strcmp(l[1].kind, "replay") && l[1].sid == id2 && fabs(l[1].alpha - 0.5) < 1e-6);   /* not "canon" 1.000 */
        CHECK(!strcmp(l[2].kind, "canon") && l[2].sid == id3 && !strcmp(l[2].res, "other-top"));
        CHECK(!strcmp(l[3].kind, "canon") && l[3].sid == id4 && !strcmp(l[3].res, "cleared"));
        CHECK(!strcmp(l[4].kind, "canon") && l[4].sid == 0 && !strcmp(l[4].res, "unavailable"));
        CHECK(!strcmp(l[6].kind, "sub") && l[6].sid == id7 && fabs(l[6].alpha - 0.5) < 1e-6 && fabs(l[6].swap - 0.004) < 1e-6);
        CHECK(!strcmp(l[7].kind, "canon") && l[7].sid == id7 && l[7].alpha == 1.0 && fabs(l[7].swap - 0.005) < 1e-6);
        CHECK(strcmp(l[7].res, "unavailable") && strcmp(l[7].res, "other-top") && strcmp(l[7].res, "cleared"));
    }
    remove(path);
    /* nothing is written between the swaps: an in-between picture's line waits for the canonical swap's call */
    ct_env(path, NULL);
    interp_camtrace_present(INTERP_CT_SUB, 1, 2);
    CHECK(access(path, F_OK) != 0);
    interp_camtrace_present(INTERP_CT_CANON, 3, 4);
    ct_env(NULL, NULL);
    n = ct_read(path, l, 16, &nc);
    CHECK(n == 2 && !strcmp(l[0].kind, "sub") && !strcmp(l[0].res, "unavailable") && !strcmp(l[1].kind, "canon"));
    remove(path);
    /* ALBW_INTERP_CAMTRACE_MAX: n lines, then a closing comment */
    ct_env(path, "3");
    for (int i = 0; i < 6; i++) interp_camtrace_present(INTERP_CT_CANON, 0, 1000 + (uint64_t)i);
    ct_env(NULL, NULL);
    n = ct_read(path, l, 16, &nc);
    CHECK(n == 3 && nc == 2);
    remove(path);
    /* a write error stops the trace, said once */
    char err[256];
    snprintf(err, sizeof err, "%s.err", path);
    FILE *ef = fopen(err, "w+");
    CHECK(ef != NULL);
    if (ef) {
        fflush(stderr);
        int save = dup(2);
        dup2(fileno(ef), 2);
        ct_env("/dev/full", NULL);
        for (int i = 0; i < 3000; i++) interp_camtrace_present(INTERP_CT_CANON, 0, 1000 + (uint64_t)i);
        ct_env(NULL, NULL);
        fflush(stderr);
        dup2(save, 2);
        close(save);
        rewind(ef);
        char line[512];
        int stops = 0;
        while (fgets(line, sizeof line, ef))
            if (strstr(line, "ALBW_INTERP_CAMTRACE=/dev/full") && strstr(line, "no more lines")) stops++;
        CHECK(stops == 1);
        fclose(ef);
        remove(err);
    }
}
static void test_camtrace(void) { run_child(camtrace_child); }
/* 32 (review): ALBW_INTERP_VERIFY without ALBW_INTERP is reported ignored at the first read - and stays off when
   frame_rate 120 turns interpolation on later (the Esc menu), as the ignored ALPHA switches do */
static void subframes_verify_ignored_child(void) {
    InterpProducerStats s0, s1;
    unsetenv("ALBW_INTERP");
    unsetenv("ALBW_INTERP_ALPHA");
    unsetenv("ALBW_INTERP_HASH");
    setenv("ALBW_INTERP_VERIFY", "1", 1);
    interp_debug_cfg_reload();
    interp_debug_set_present_alpha(-1.0f);
    interp_debug_set_producer_modes(-1, 0, NULL);   /* the environment's VERIFY (read now: "ignored") */
    CHECK(!interp_producer_wanted());
    CHECK(interp_subframes_enable(1) == 1 && interp_enabled());
    interp_producer_stats(&s0);
    prod_frame(0, 1);
    interp_producer_stats(&s1);
    CHECK(s1.probes == s0.probes && s1.identical == s0.identical && s1.mismatched == s0.mismatched);
    render_frame_end();
    unsetenv("ALBW_INTERP_VERIFY");
}
static void test_subframes_verify_ignored(void) { run_child(subframes_verify_ignored_child); }

/* issue #102 (1) on the internal-scale and widescreen paths (GPT 6.3 Astra review of #136, F2): a shown display whose
   image is re-created by render_set_scale / render_set_widescreen and gets no framebuffer. Its picture was not carried
   across: not shown, not scanned out, until a copy into a working image succeeds. A later rescale that succeeds does
   not show it again (nothing was copied into it). In a child: the scale and widescreen stay there */
#define I102_RS_W 132   /* a display shape no other surface has (3:5, wide-shaped: widescreen re-creates it too) */
#define I102_RS_H 220
static uint8_t g_i102_rs_disp[I102_RS_W * I102_RS_H * 4];
static int g_i102_rs_rows = 400;
static void i102_rescale_toggle(int ws) {
    if (ws) render_set_widescreen(g_i102_rs_rows = g_i102_rs_rows == 400 ? 427 : 400);
    else render_set_scale(render_get_scale() == 1 ? 2 : 1);
}
static int i102_rs_xfer(void) {
    draw_quad((uintptr_t)g_main, 0, 0, 0);
    return render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_i102_rs_disp, I102_RS_W, I102_RS_H, RFMT_RGBA8, 0, 0);
}
static void i102_rescale_case(int ws) {
    render_display_register(g_i102_rs_disp, sizeof g_i102_rs_disp, I102_RS_W, I102_RS_H, RFMT_RGBA8);
    CHECK(i102_rs_xfer() == 1);
    CHECK(render_display_shown(g_i102_rs_disp));
    i102_rescale_toggle(ws);
    CHECK(render_display_shown(g_i102_rs_disp));   /* a rescale that succeeds carries the picture across */
    /* the display image's new framebuffer is incomplete (the next rescale's: width I102_RS_W x the scale after it) */
    int scale_after = ws ? render_get_scale() : render_get_scale() == 1 ? 2 : 1;
    g_inject_incomplete_color_w = I102_RS_W * scale_after;
    g_injected_incomplete = 0;
    i102_rescale_toggle(ws);
    CHECK(g_inject_incomplete_color_w == 0 && g_injected_incomplete != 0);
    g_inject_incomplete_color_w = 0;
    (void)mk_glGetError();
    unsigned fb = 1;
    CHECK(render_debug_display_tex((uintptr_t)g_i102_rs_disp, &fb) != 0 && fb == 0);   /* the injected one */
    CHECK(!render_display_shown(g_i102_rs_disp));
    CHECK(render_scanout(0, g_i102_rs_disp) == 0);
    /* a rescale that succeeds now has nothing to carry across: still not shown */
    i102_rescale_toggle(ws);
    (void)mk_glGetError();
    CHECK(render_debug_display_tex((uintptr_t)g_i102_rs_disp, &fb) != 0 && fb != 0);
    CHECK(!render_display_shown(g_i102_rs_disp));
    CHECK(render_scanout(0, g_i102_rs_disp) == 0);
    /* the next copy shows it again */
    CHECK(i102_rs_xfer() == 1);
    CHECK(render_display_shown(g_i102_rs_disp));
    CHECK(render_scanout(0, g_i102_rs_disp) == 1);
    render_frame_end();
    render_display_unregister(g_i102_rs_disp);
}
static void i102_rescale_child(void) {
    i102_rescale_case(0);
    i102_rescale_case(1);
}
static void test_i102_rescale_no_fbo(void) { run_child(i102_rescale_child); }

static void test_final_canon_read_fallback(void) { run_child(final_canon_read_child); }
static void test_final_pending_unpresented(void) { run_child(final_pending_child); }
static void test_final_abandon_hash_line(void) { run_child(final_abandon_child); }
static void test_final_s2_geom(void) { run_child(final_geom_child); }
static void test_final_first_frame_verify(void) { run_child(final_first_frame_child); }
static void test_producer_wiring(void) {
    fflush(stdout); fflush(stderr);
    pid_t pid = fork();   /* the renderer state it changes (widescreen, state load) stays in the child */
    if (pid == 0) {
        g_failures = 0;
        producer_wiring_child();
        fflush(stdout); fflush(stderr);
        _exit(g_failures ? 1 : 0);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    CHECK(pid > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

/* ================================================================== 30. model scope (Phase 1, Wave 2D)
 * sdk/h3d.c records an H3D_INTERP_TAG (render/h3d.h) right before an unskinned model's world-matrix write. The seal
 * gives the model the float write that follows its tag, and the model's draws until another write overlaps those
 * registers; a paired replay draws them with interp_rigid(previous, current, alpha) in the registers. The mock's draw
 * digests hash every uniform value, so a paired replay must render exactly what a canonical frame drawing the
 * interpolated matrices renders, and every mismatch exactly what the current frame rendered (its reason counted). */
#define TM_REG 25   /* UnivReg[0]: an unskinned model's world matrix (render/h3d.c's DefaultShader layout) */
enum { TS_END = 0, TS_TAG, TS_TAG_POST, TS_TAG_OTHER, TS_VSF, TS_VSF_DIRECT, TS_DRAW, TS_DRAW_GR, TS_DRAW_EFT, TS_H3D,
       TS_FLENV, TS_FLPOS, TS_RTT_BEGIN, TS_RTT_END, TS_PAL, TS_VSB, TS_DRAW_VAR };
typedef struct { int k; uint32_t model, res; int reg; const float *m; } TStep;
static void tp_step(const TStep *s);   /* TS_PAL (section 32): model = the palette descriptor, reg = its start register */
#define S_DRAW {TS_DRAW, 0, 0, 0, NULL}   /* a draw of the model program (RPROG_H3D_DEFAULT) */
#define S_GR {TS_DRAW_GR, 0, 0, 0, NULL}   /* a draw of another program */
#define S_H3D {TS_H3D, 0, 0, 0, NULL}      /* a model mesh through the render/h3d.c extension */
#define S_END {TS_END, 0, 0, 0, NULL}
#define S_EFT {TS_DRAW_EFT, 0, 0, 0, NULL}   /* a draw of the effects program (its particle block c1..c80 overlaps UnivReg) */
#define S_OTHER {TS_TAG_OTHER, 0, 0, 0, NULL} /* a tag of a scope this build does not know: an op that is no float write */
static void tm_tag_op(ROp *op, uint32_t model, uint32_t res, int reg) {
    memset(op, 0, sizeof *op);
    op->type = ROP_EXT;
    op->flags = H3D_TAG_MODEL;
    op->unit = (uint8_t)reg;
    op->u.ext.kind = H3D_INTERP_TAG;
    op->u.ext.a = model;
    op->u.ext.b = res;
}
static void tm_vsf(int reg, const float *v, int count) {   /* a recorded float write (an op, as sdk/h3d.c records one) */
    ROp op;
    memset(&op, 0, sizeof op);
    op.type = ROP_VS_FLOAT;
    op.unit = (uint8_t)count;
    op.u.vsf.reg = (uint8_t)reg;
    memcpy(op.u.vsf.v, v, (size_t)count * 16);
    render_exec_op(&op);
}
static void tm_steps(const TStep *s) {
    for (; s->k != TS_END; s++) {
        switch (s->k) {
        case TS_TAG: { ROp op; tm_tag_op(&op, s->model, s->res, s->reg); render_exec_op(&op); break; }
        case TS_VSF: tm_vsf(s->reg, s->m, s->res ? (int)s->res : 3); break;   /* res: the register count (0: 3) */
        case TS_TAG_POST: { ROp op; tm_tag_op(&op, s->model, s->res, s->reg); op.flags |= H3D_TAG_POST; render_exec_op(&op); break; }
        case TS_TAG_OTHER: { ROp op; tm_tag_op(&op, 0x1234, 0, 0); op.flags = 0x05; render_exec_op(&op); break; }
        case TS_VSF_DIRECT: render_set_vs_float(s->reg, s->m, 3); break;   /* the immediate API: no op recorded */
        case TS_DRAW: render_set_program_variant(RPROG_H3D_DEFAULT, 0); render_draw(RPRIM_STRIP, 0, 4); break;
        case TS_DRAW_GR: render_set_program(RPROG_GR_DEFAULT); render_draw(RPRIM_STRIP, 0, 4); break;
        case TS_DRAW_EFT: render_set_program(RPROG_EFT); render_draw(RPRIM_STRIP, 0, 4); break;
        case TS_H3D: render_set_program_variant(RPROG_H3D_DEFAULT, 0); h3d_call(); geometry(); break;
        case TS_FLENV: {   /* model: the light count (0: lighting off); res: perm[k] in nibble k */
            FLEnv env;
            memset(&env, 0, sizeof env);
            env.enable = s->model != 0;
            env.nlights = (uint8_t)s->model;
            for (int k = 0; k < 8; k++) env.perm[k] = (uint8_t)(s->res >> (4 * k) & 7);
            ROp op = fraglight_op(FL_ENV, &env, sizeof env);
            render_exec_op(&op);
            break;
        }
        case TS_FLPOS: {   /* reg: the light id; res: directional; m: position, spot direction (view space) */
            FLPos fp;
            memset(&fp, 0, sizeof fp);
            fp.n = 1;
            fp.l[0].id = (uint8_t)s->reg;
            fp.l[0].directional = (uint8_t)s->res;
            memcpy(fp.l[0].pos, s->m, sizeof fp.l[0].pos);
            memcpy(fp.l[0].spot, s->m + 3, sizeof fp.l[0].spot);
            ROp op = fraglight_op(FL_POS, &fp, sizeof fp);
            render_exec_op(&op);
            break;
        }
        case TS_RTT_BEGIN:   /* a render-to-texture pass (its own target) */
            render_fill(g_rtt, sizeof g_rtt, 0x000000FFu, 32);
            render_set_target((uintptr_t)g_rtt, RFMT_RGBA8, 0, 0, 64, 64);
            render_set_viewport(0, 0, 64, 64);
            break;
        case TS_PAL: tp_step(s); break;
        case TS_VSB: render_set_vs_bool((uint16_t)s->res); break;   /* res: the bool mask (the immediate API) */
        case TS_DRAW_VAR: render_set_program_variant(RPROG_H3D_DEFAULT, s->reg); render_draw(RPRIM_STRIP, 0, 4); break;
        case TS_RTT_END: {   /* back on the main target, sampling the pass (so it is in the top output's closure) */
            render_set_target((uintptr_t)g_main, RFMT_RGBA8, (uintptr_t)g_depth, RDEPTH_D24S8, TOP_W, TOP_H);
            render_set_viewport(0, 0, TOP_W, TOP_H);
            RTexUnit u = tex_unit(g_rtt, 64, 64);
            render_set_texunit(0, &u);
            render_set_texconfig(1, 0);
            break;
        }
        default: break;
        }
    }
}
static void tm_body(const TStep *s) {   /* one frame: clear, the steps, the top transfer */
    render_fill(g_main, sizeof g_main, 0x101010FFu, 32);
    render_fill(g_depth, sizeof g_depth, 0x00FFFFFFu, 32);
    render_set_target((uintptr_t)g_main, RFMT_RGBA8, (uintptr_t)g_depth, RDEPTH_D24S8, TOP_W, TOP_H);
    render_set_viewport(0, 0, TOP_W, TOP_H);
    RFragState *f = render_frag_state();
    f->depth_test = 1; f->depth_func = 1; f->depth_write = 1; f->blend_enable = 0;
    render_frag_dirty();
    render_set_texconfig(0, 0);
    geometry();
    static const float zero[24 * 4];
    render_set_vs_float(8, zero, 24);   /* every frame starts from the same registers (c8 .. c31: all the cases write) */
    tm_steps(s);
    render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_disp_top, TOP_W, TOP_H, RFMT_RGBA8, 0, 0);
}
static int tm_frame(uint32_t id, const TStep *s) {   /* a captured frame */
    interp_submission_begin(id);
    tm_body(s);
    int ok = interp_submission_seal((uintptr_t)g_disp_top);
    render_frame_end();
    return ok;
}
static uint64_t tm_canonical(const TStep *s) {   /* what canonical renders for these steps (not captured) */
    tm_body(s);
    uint64_t t = top_now();
    render_frame_end();
    return t;
}
static void tm_mtx(float m[12], float yaw, float tx, float ty, float tz) {
    float c = cosf(yaw), s = sinf(yaw);
    const float r[12] = {c, 0, s, tx, 0, 1, 0, ty, -s, 0, c, tz};
    memcpy(m, r, sizeof r);
}
static uint32_t g_tm_id = 3000;
static uint64_t g_tm_multi;   /* the last tm_pair: its model draws of a key with more than one matrix in the frame */
/* prev, curr: the two captured frames; want: the steps canonical renders for the expected alpha 0.5 output (NULL: curr's).
   Checks the paired replay's output and returns the model-scope results it counted */
static void tm_pair(const TStep *prev, const TStep *curr, const TStep *want, InterpAdmit admit, uint64_t out[INTERP_MODEL_COUNT],
                    int line) {
    uint64_t want_top = tm_canonical(want ? want : curr);
    uint64_t curr_top = tm_canonical(curr);
    CHECK(tm_frame(g_tm_id++, prev) == 1);
    if (admit != INTERP_ADMIT_PAIRED) g_tm_id++;   /* the id gap case */
    CHECK(tm_frame(g_tm_id++, curr) == 1);
    CHECK(top_now() == curr_top);   /* tags change nothing canonical renders */
    InterpPerf p0, p1;
    interp_perf_get(&p0);
    InterpFallback why = INTERP_FB_NONE;
    CHECK(run_b_at(0.5f, &why) == INTERP_REPLAYED && why == INTERP_FB_NONE);
    CHECK(interp_last_admit() == admit);
    if (tex_content(render_replay_disp_tex(0)) != want_top) {
        fprintf(stderr, "FAIL %s:%d: the alpha 0.5 replay is not the expected frame\n", __FILE__, line);
        g_failures++;
    }
    interp_perf_get(&p1);
    for (int r = 0; r < INTERP_MODEL_COUNT; r++) out[r] = p1.model[r] - p0.model[r];
    g_tm_multi = p1.model_multi - p0.model_multi;
    /* alpha 1: the current frame exactly, nothing interpolated or counted */
    CHECK(run_b_at(1.0f, &why) == INTERP_REPLAYED && interp_last_admit() == INTERP_ADMIT_IDENTITY);
    CHECK(tex_content(render_replay_disp_tex(0)) == curr_top);
    InterpPerf p2;
    interp_perf_get(&p2);
    CHECK(!memcmp(p2.model, p1.model, sizeof p1.model));
    render_frame_end();
}
#define TM_PAIR(p, c, w, ad, out) tm_pair((p), (c), (w), (ad), (out), __LINE__)
static int tm_only(const uint64_t r[INTERP_MODEL_COUNT], int which, uint64_t n) {   /* n draws of `which`, nothing else */
    for (int k = 0; k < INTERP_MODEL_COUNT; k++)
        if (r[k] != (k == which ? n : 0)) return 0;
    return 1;
}

#define TA 0x00A0A000u   /* model instances / resources (game addresses: identity only) */
#define TB 0x00B0B000u
#define TRA 0x00C0C000u
#define TRB 0x00D0D000u
static void test_model_scope(void) {
    float a0[12], a1[12], ah[12], b1[12], a0b[12], a1b[12], ahb[12], tele[12], y[12];
    tm_mtx(a0, 0.0f, 0.0f, 0.0f, 0.0f);
    tm_mtx(a1, 0.3f, 1.0f, 0.25f, 0.5f);
    CHECK(interp_rigid(a0, a1, 0.5f, ah) == 0);
    CHECK(memcmp(ah, a0, sizeof ah) && memcmp(ah, a1, sizeof ah));
    tm_mtx(b1, -0.2f, -1.0f, 0.0f, 2.0f);
    tm_mtx(a0b, 0.1f, 0.0f, 1.0f, 0.0f);
    tm_mtx(a1b, 0.2f, 0.5f, 1.0f, 0.0f);
    CHECK(interp_rigid(a0b, a1b, 0.5f, ahb) == 0);
    tm_mtx(tele, 0.0f, 10.0f, 0.0f, 0.0f);   /* 10 units away: interp_rigid's teleport guard */
    float th[12];
    CHECK(INTERP_IS_CUT(interp_rigid(a0, tele, 0.5f, th)));
    tm_mtx(y, 1.0f, 3.0f, 3.0f, 3.0f);
    uint64_t r[INTERP_MODEL_COUNT];
    interp_reset();
    render_frame_end();

    /* paired: the model's draws (a regular one, an H3D extension draw, and one after 00170558's skip of the repeated
       model - no tag, no write: the inherited identity) take the interpolated matrix */
    {
        const TStep p[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0}, S_DRAW, S_H3D, S_DRAW, S_END};
        const TStep c[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1}, S_DRAW, S_H3D, S_DRAW, S_END};
        const TStep w[] = {{TS_VSF, 0, 0, TM_REG, ah}, S_DRAW, S_H3D, S_DRAW, S_END};
        TM_PAIR(p, c, w, INTERP_ADMIT_PAIRED, r);
        CHECK(tm_only(r, INTERP_MODEL_LERPED, g_h3d_on ? 3 : 2));
        CHECK(g_tm_multi == 0);   /* one matrix per frame: no ordinal pairing */
        InterpFrameInfo fi;
        CHECK(interp_debug_frame_info(0, &fi) && fi.model_keys == 1 && fi.model_values == 1);
        CHECK(fi.model_draws == (g_h3d_on ? 3u : 2u));
    }
    /* bit-identical matrices: nothing to patch */
    {
        const TStep p[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0}, S_DRAW, S_END};
        TM_PAIR(p, p, NULL, INTERP_ADMIT_PAIRED, r);
        CHECK(tm_only(r, INTERP_MODEL_SAME, 1));
    }
    /* a model the previous frame did not draw: its draws show the current matrix; the matched one still interpolates */
    {
        const TStep p[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0}, S_DRAW, S_END};
        const TStep c[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1}, S_DRAW,
                           {TS_TAG, TB, TRB, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, b1}, S_DRAW, S_DRAW, S_END};
        const TStep w[] = {{TS_VSF, 0, 0, TM_REG, ah}, S_DRAW, {TS_VSF, 0, 0, TM_REG, b1}, S_DRAW, S_DRAW, S_END};
        TM_PAIR(p, c, w, INTERP_ADMIT_PAIRED, r);
        CHECK(r[INTERP_MODEL_LERPED] == 1 && r[INTERP_MODEL_SNAP_UNMATCHED] == 2);
        CHECK(r[INTERP_MODEL_SAME] == 0 && r[INTERP_MODEL_SNAP_COUNT] == 0 && r[INTERP_MODEL_SNAP_COLLISION] == 0);
    }
    /* identity collision: the same model address names another resource (an object freed and another made there) */
    {
        const TStep p[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0}, S_DRAW, S_END};
        const TStep c[] = {{TS_TAG, TA, TRB, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1}, S_DRAW, S_END};
        TM_PAIR(p, c, NULL, INTERP_ADMIT_PAIRED, r);
        CHECK(tm_only(r, INTERP_MODEL_SNAP_COLLISION, 1));
        /* ... or two resources under one (model, register) inside one frame: ambiguous, never paired */
        const TStep c2[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1}, S_DRAW,
                            {TS_TAG, TA, TRB, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1b}, S_DRAW, S_END};
        TM_PAIR(p, c2, NULL, INTERP_ADMIT_PAIRED, r);
        CHECK(tm_only(r, INTERP_MODEL_SNAP_COLLISION, 2));
    }
    /* count change: the model drawn with one matrix, then with two distinct ones - which pairs with which is unknown */
    {
        const TStep p[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0}, S_DRAW, S_END};
        const TStep c[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1}, S_DRAW,
                           {TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1b}, S_DRAW, S_END};
        TM_PAIR(p, c, NULL, INTERP_ADMIT_PAIRED, r);
        CHECK(tm_only(r, INTERP_MODEL_SNAP_COUNT, 2));
        CHECK(g_tm_multi == 2);
    }
    /* the same number of distinct matrices, all of them moved: which pairs with which is unknown (the order of first
       appearance can change between frames), so none blends; a repeat of a known matrix (the model drawn again after
       another one) is the same value, not a new one */
    {
        const TStep p[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0}, S_DRAW,
                           {TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0b}, S_DRAW, S_END};
        const TStep c[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1}, S_DRAW,
                           {TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1b}, S_DRAW,
                           {TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1}, S_DRAW, S_END};
        TM_PAIR(p, c, NULL, INTERP_ADMIT_PAIRED, r);
        CHECK(tm_only(r, INTERP_MODEL_SNAP_AMBIGUOUS, 3));
        CHECK(g_tm_multi == 3);
        InterpFrameInfo fi;
        CHECK(interp_debug_frame_info(0, &fi) && fi.model_keys == 1 && fi.model_values == 2 && fi.model_draws == 3);
    }
    /* several matrices whose order of first appearance flips between the frames (Codex F3, PR #147): two stationary
       instances keep their matrices - never blended into each other */
    {
        const TStep p[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0}, S_DRAW,
                           {TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0b}, S_DRAW, S_END};
        const TStep c[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0b}, S_DRAW,
                           {TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0}, S_DRAW, S_END};
        TM_PAIR(p, c, NULL, INTERP_ADMIT_PAIRED, r);
        CHECK(tm_only(r, INTERP_MODEL_SAME, 2));
        CHECK(g_tm_multi == 2);
        /* ... one stationary, one moving, flipped: the stationary one is its own match, the moving one the only value
           left on both sides */
        const TStep c2[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1b}, S_DRAW,
                            {TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0}, S_DRAW, S_END};
        const TStep w2[] = {{TS_VSF, 0, 0, TM_REG, ahb}, S_DRAW, {TS_VSF, 0, 0, TM_REG, a0}, S_DRAW, S_END};
        TM_PAIR(p, c2, w2, INTERP_ADMIT_PAIRED, r);
        CHECK(r[INTERP_MODEL_SAME] == 1 && r[INTERP_MODEL_LERPED] == 1);
    }
    /* interp_rigid's guards (a teleport): the current matrix */
    {
        const TStep p[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0}, S_DRAW, S_END};
        const TStep c[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, tele}, S_DRAW, S_END};
        TM_PAIR(p, c, NULL, INTERP_ADMIT_PAIRED, r);
        CHECK(tm_only(r, INTERP_MODEL_SNAP_CUT, 1));
    }
    /* any other float write overlapping the model's registers ends its ownership: the later draws are not the model's
       and keep exactly their captured registers */
    {
        const TStep p[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0}, S_DRAW,
                           {TS_VSF, 0, 0, TM_REG + 2, y}, S_DRAW, S_END};
        const TStep c[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1}, S_DRAW,
                           {TS_VSF, 0, 0, TM_REG + 2, y}, S_DRAW, S_END};
        const TStep w[] = {{TS_VSF, 0, 0, TM_REG, ah}, S_DRAW, {TS_VSF, 0, 0, TM_REG, a1}, {TS_VSF, 0, 0, TM_REG + 2, y},
                           S_DRAW, S_END};
        TM_PAIR(p, c, w, INTERP_ADMIT_PAIRED, r);
        CHECK(tm_only(r, INTERP_MODEL_LERPED, 1));
        /* a write that does not overlap them keeps it */
        const TStep p2[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0}, S_DRAW,
                            {TS_VSF, 0, 0, TM_REG + 3, y}, S_DRAW, S_END};
        const TStep c2[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1}, S_DRAW,
                            {TS_VSF, 0, 0, TM_REG + 3, y}, S_DRAW, S_END};
        const TStep w2[] = {{TS_VSF, 0, 0, TM_REG, ah}, S_DRAW, {TS_VSF, 0, 0, TM_REG + 3, y}, S_DRAW, S_END};
        TM_PAIR(p2, c2, w2, INTERP_ADMIT_PAIRED, r);
        CHECK(tm_only(r, INTERP_MODEL_LERPED, 2));
    }
    /* a tag whose write does not follow it (orphan), and a model write a writer the op stream does not show changed
       before the draw (stale): neither is the model's */
    {
        InterpPerf q0, q1;
        interp_perf_get(&q0);
        const TStep p[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0}, S_DRAW, S_END};
        const TStep c[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, 10, y}, {TS_VSF, 0, 0, TM_REG, a1}, S_DRAW,
                           {TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1}, {TS_VSF_DIRECT, 0, 0, TM_REG, y},
                           S_DRAW, S_END};
        TM_PAIR(p, c, NULL, INTERP_ADMIT_PAIRED, r);
        CHECK(tm_only(r, INTERP_MODEL_LERPED, 0));
        interp_perf_get(&q1);
        CHECK(q1.model_orphans >= q0.model_orphans + 1);
        CHECK(q1.model_stale >= q0.model_stale + 1);
        InterpFrameInfo fi;
        CHECK(interp_debug_frame_info(0, &fi) && fi.model_draws == 0);
    }
    /* only the model's own program: a draw of another program under the model's registers is not the model's */
    {
        const TStep p[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0}, S_DRAW, S_GR, S_END};
        const TStep c[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1}, S_DRAW, S_GR, S_END};
        const TStep w[] = {{TS_VSF, 0, 0, TM_REG, ah}, S_DRAW, {TS_VSF, 0, 0, TM_REG, a1}, S_GR, S_END};
        TM_PAIR(p, c, w, INTERP_ADMIT_PAIRED, r);
        CHECK(tm_only(r, INTERP_MODEL_LERPED, 1));
    }
    /* the replay's applied-uniforms cache is keyed by the patch too: two draws with the same captured registers (one
       VSF block), one the model's and one not - in both orders */
    {
        const TStep p[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0}, S_DRAW,
                           {TS_VSF, 0, 0, TM_REG, a0}, S_DRAW, S_END};
        const TStep c[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1}, S_DRAW,
                           {TS_VSF, 0, 0, TM_REG, a1}, S_DRAW, S_END};
        const TStep w[] = {{TS_VSF, 0, 0, TM_REG, ah}, S_DRAW, {TS_VSF, 0, 0, TM_REG, a1}, S_DRAW, S_END};
        TM_PAIR(p, c, w, INTERP_ADMIT_PAIRED, r);
        CHECK(tm_only(r, INTERP_MODEL_LERPED, 1));
        const TStep p2[] = {{TS_VSF, 0, 0, TM_REG, a0}, S_DRAW, {TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0},
                            S_DRAW, S_END};
        const TStep c2[] = {{TS_VSF, 0, 0, TM_REG, a1}, S_DRAW, {TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1},
                            S_DRAW, S_END};
        const TStep w2[] = {{TS_VSF, 0, 0, TM_REG, a1}, S_DRAW, {TS_VSF, 0, 0, TM_REG, ah}, S_DRAW, S_END};
        TM_PAIR(p2, c2, w2, INTERP_ADMIT_PAIRED, r);
        CHECK(tm_only(r, INTERP_MODEL_LERPED, 1));
    }
    /* a snapped replay (a submission id gap) patches nothing and counts no model-scope draw */
    {
        const TStep p[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0}, S_DRAW, S_END};
        const TStep c[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1}, S_DRAW, S_END};
        TM_PAIR(p, c, NULL, INTERP_ADMIT_SNAP_ID_GAP, r);
        InterpFrameInfo fs;   /* a snapped (and an alpha 1) replay builds no scope */
        CHECK(interp_debug_frame_info(0, &fs) && !fs.scoped && interp_debug_frame_info(1, &fs) && !fs.scoped);
        CHECK(tm_only(r, INTERP_MODEL_LERPED, 0));
    }
    /* reported */
    FILE *f = tmpfile();
    if (f) {
        interp_perf_report(f);
        long n = ftell(f);
        char *buf = n > 0 ? calloc(1, (size_t)n + 1) : NULL;
        if (buf) {
            rewind(f);
            CHECK(fread(buf, 1, (size_t)n, f) == (size_t)n);
            CHECK(strstr(buf, "interp-perf: model scope:") != NULL);
            CHECK(strstr(buf, " lerped ") != NULL && strstr(buf, " collision ") != NULL && strstr(buf, " match ") != NULL);
            CHECK(strstr(buf, " ambiguous ") != NULL);
            free(buf);
        }
        fclose(f);
    }
    interp_reset();
    render_frame_end();
}

/* the scopes' shared seam (2E / 2F plug in here): post-write tags, per-register ownership, the program guard against the
   effects program, unknown scopes ignored, and the lazy build - nothing is walked until a paired replay needs the frame */
static void test_model_scope_seam(void) {
    float a0[12], a1[12], ah[12], y[12];
    tm_mtx(a0, 0.0f, 0.0f, 0.0f, 0.0f);
    tm_mtx(a1, 0.3f, 1.0f, 0.25f, 0.5f);
    CHECK(interp_rigid(a0, a1, 0.5f, ah) == 0);
    tm_mtx(y, 1.0f, 3.0f, 3.0f, 3.0f);
    uint64_t r[INTERP_MODEL_COUNT];
    InterpFrameInfo fc, fp;
    interp_reset();
    render_frame_end();
    /* a post-write tag: the write right before it (one op), or the latest writers of its registers across the run of
       float writes right before it (two ops) */
    {
        const TStep p[] = {{TS_VSF, 0, 0, TM_REG, a0}, {TS_TAG_POST, TA, TRA, TM_REG, NULL}, S_DRAW, S_END};
        const TStep c[] = {{TS_VSF, 0, 0, TM_REG, a1}, {TS_TAG_POST, TA, TRA, TM_REG, NULL}, S_DRAW, S_END};
        const TStep w[] = {{TS_VSF, 0, 0, TM_REG, ah}, S_DRAW, S_END};
        TM_PAIR(p, c, w, INTERP_ADMIT_PAIRED, r);
        CHECK(tm_only(r, INTERP_MODEL_LERPED, 1));
        const TStep p2[] = {{TS_VSF, 0, 2, TM_REG, a0}, {TS_VSF, 0, 1, TM_REG + 2, a0 + 8}, {TS_VSF, 0, 0, 10, y},
                            {TS_TAG_POST, TA, TRA, TM_REG, NULL}, S_DRAW, S_END};
        const TStep c2[] = {{TS_VSF, 0, 2, TM_REG, a1}, {TS_VSF, 0, 1, TM_REG + 2, a1 + 8}, {TS_VSF, 0, 0, 10, y},
                            {TS_TAG_POST, TA, TRA, TM_REG, NULL}, S_DRAW, S_END};
        const TStep w2[] = {{TS_VSF, 0, 0, TM_REG, ah}, {TS_VSF, 0, 0, 10, y}, S_DRAW, S_END};
        TM_PAIR(p2, c2, w2, INTERP_ADMIT_PAIRED, r);
        CHECK(tm_only(r, INTERP_MODEL_LERPED, 1));
        /* ... the latest writer of each register: an earlier write of them in the run is not the claimed value */
        const TStep p3[] = {{TS_VSF, 0, 0, TM_REG, y}, {TS_VSF, 0, 0, TM_REG, a0}, {TS_TAG_POST, TA, TRA, TM_REG, NULL}, S_DRAW, S_END};
        const TStep c3[] = {{TS_VSF, 0, 0, TM_REG, y}, {TS_VSF, 0, 0, TM_REG, a1}, {TS_TAG_POST, TA, TRA, TM_REG, NULL}, S_DRAW, S_END};
        const TStep w3[] = {{TS_VSF, 0, 0, TM_REG, ah}, S_DRAW, S_END};
        TM_PAIR(p3, c3, w3, INTERP_ADMIT_PAIRED, r);
        CHECK(tm_only(r, INTERP_MODEL_LERPED, 1));
    }
    /* ... not right after its write (another op in between, here a tag of a scope this build does not know: ignored
       itself): an orphan, nothing claimed */
    {
        InterpPerf q0, q1;
        interp_perf_get(&q0);
        const TStep p[] = {{TS_VSF, 0, 0, TM_REG, a0}, S_OTHER, {TS_TAG_POST, TA, TRA, TM_REG, NULL}, S_DRAW, S_END};
        const TStep c[] = {{TS_VSF, 0, 0, TM_REG, a1}, S_OTHER, {TS_TAG_POST, TA, TRA, TM_REG, NULL}, S_DRAW, S_END};
        TM_PAIR(p, c, NULL, INTERP_ADMIT_PAIRED, r);
        CHECK(tm_only(r, INTERP_MODEL_LERPED, 0));
        interp_perf_get(&q1);
        CHECK(q1.model_orphans == q0.model_orphans + 2);   /* the previous and the current frame's tag */
        CHECK(interp_debug_frame_info(0, &fc) && fc.model_keys == 0);
    }
    /* ownership is per register: an untagged write of one register of the model's ends the claim, even of the value it
       already held (the draws after it keep their captured registers) */
    {
        const TStep p[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0}, S_DRAW, {TS_VSF, 0, 1, TM_REG + 1, a0 + 4},
                           S_DRAW, S_END};
        const TStep c[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1}, S_DRAW, {TS_VSF, 0, 1, TM_REG + 1, a1 + 4},
                           S_DRAW, S_END};
        const TStep w[] = {{TS_VSF, 0, 0, TM_REG, ah}, S_DRAW, {TS_VSF, 0, 0, TM_REG, a1}, S_DRAW, S_END};
        TM_PAIR(p, c, w, INTERP_ADMIT_PAIRED, r);
        CHECK(tm_only(r, INTERP_MODEL_LERPED, 1));
    }
    /* two models drawn with the same current matrix (one VSF block) but different previous ones: two patches, two keys -
       the replay's (block, key) cache never reuses the first model's patch for the second */
    {
        float b0[12], bh[12];
        tm_mtx(b0, -0.2f, 2.0f, 0.0f, 1.0f);
        CHECK(interp_rigid(b0, a1, 0.5f, bh) == 0);
        const TStep p[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0}, S_DRAW,
                           {TS_TAG, TB, TRB, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, b0}, S_DRAW, S_END};
        const TStep c[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1}, S_DRAW,
                           {TS_TAG, TB, TRB, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1}, S_DRAW, S_END};
        const TStep w[] = {{TS_VSF, 0, 0, TM_REG, ah}, S_DRAW, {TS_VSF, 0, 0, TM_REG, bh}, S_DRAW, S_END};
        TM_PAIR(p, c, w, INTERP_ADMIT_PAIRED, r);
        CHECK(tm_only(r, INTERP_MODEL_LERPED, 2));
    }
    /* the program guard: an effects draw under the model's registers keeps them (EFT particle blocks overlap UnivReg) */
    {
        const TStep p[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0}, S_EFT, S_DRAW, S_END};
        const TStep c[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1}, S_EFT, S_DRAW, S_END};
        const TStep w[] = {{TS_VSF, 0, 0, TM_REG, a1}, S_EFT, {TS_VSF, 0, 0, TM_REG, ah}, S_DRAW, S_END};
        TM_PAIR(p, c, w, INTERP_ADMIT_PAIRED, r);
        CHECK(tm_only(r, INTERP_MODEL_LERPED, 1));
    }
    /* a post-write claim ends like any other: an untagged write of one of its registers, of the value it held */
    {
        const TStep p[] = {{TS_VSF, 0, 0, TM_REG, a0}, {TS_TAG_POST, TA, TRA, TM_REG, NULL}, S_DRAW,
                           {TS_VSF, 0, 1, TM_REG + 2, a0 + 8}, S_DRAW, S_END};
        const TStep c[] = {{TS_VSF, 0, 0, TM_REG, a1}, {TS_TAG_POST, TA, TRA, TM_REG, NULL}, S_DRAW,
                           {TS_VSF, 0, 1, TM_REG + 2, a1 + 8}, S_DRAW, S_END};
        const TStep w[] = {{TS_VSF, 0, 0, TM_REG, ah}, S_DRAW, {TS_VSF, 0, 0, TM_REG, a1}, S_DRAW, S_END};
        TM_PAIR(p, c, w, INTERP_ADMIT_PAIRED, r);
        CHECK(tm_only(r, INTERP_MODEL_LERPED, 1));
    }
    /* the run a post-write tag reads is bounded (the last 8 float writes): a write pushed out of it is not found */
    {
        InterpPerf q0, q1;
        interp_perf_get(&q0);
        TStep p[16], c[16];
        int n = 0;
        p[n] = (TStep){TS_VSF, 0, 0, TM_REG, a0}; c[n++] = (TStep){TS_VSF, 0, 0, TM_REG, a1};
        for (int k = 0; k < 8; k++) { p[n] = c[n] = (TStep){TS_VSF, 0, 1, 10, y}; n++; }
        p[n] = c[n] = (TStep){TS_TAG_POST, TA, TRA, TM_REG, NULL}; n++;
        p[n] = c[n] = (TStep)S_DRAW; n++;
        p[n] = c[n] = (TStep)S_END;
        TM_PAIR(p, c, NULL, INTERP_ADMIT_PAIRED, r);
        CHECK(tm_only(r, INTERP_MODEL_LERPED, 0));
        interp_perf_get(&q1);
        CHECK(q1.model_orphans == q0.model_orphans + 2);
    }
    /* many patches in one replay (the patch-key table grows past its first size) and, after them, two models with the
       same current matrix (one VSF block) and different previous ones: still two keys */
    {
        enum { NM = 140 };
        float (*m)[3][12] = calloc(NM + 2, sizeof *m);   /* previous, current, expected */
        TStep *p = calloc(3 * (NM + 2) + 1, sizeof *p), *c = calloc(3 * (NM + 2) + 1, sizeof *c), *w = calloc(2 * (NM + 2) + 1, sizeof *w);
        CHECK(m && p && c && w);
        if (m && p && c && w) {
            int np = 0, nw = 0;
            for (int k = 0; k < NM + 2; k++) {
                tm_mtx(m[k][0], 0.01f * (float)k, 0.02f * (float)k, 0.0f, 0.0f);
                if (k < NM) tm_mtx(m[k][1], 0.01f * (float)k + 0.2f, 0.02f * (float)k + 0.5f, 0.25f, 0.0f);
                else memcpy(m[k][1], a1, sizeof a1);   /* the last two: one current matrix */
                CHECK(interp_rigid(m[k][0], m[k][1], 0.5f, m[k][2]) == 0);
                uint32_t id = 0x00E00000u + (uint32_t)k * 0x100u;
                p[np] = (TStep){TS_TAG, id, TRA, TM_REG, NULL};
                c[np++] = (TStep){TS_TAG, id, TRA, TM_REG, NULL};
                p[np] = (TStep){TS_VSF, 0, 0, TM_REG, m[k][0]};
                c[np++] = (TStep){TS_VSF, 0, 0, TM_REG, m[k][1]};
                p[np] = c[np] = (TStep)S_DRAW; np++;
                w[nw++] = (TStep){TS_VSF, 0, 0, TM_REG, m[k][2]};
                w[nw++] = (TStep)S_DRAW;
            }
            p[np] = c[np] = (TStep)S_END;
            w[nw] = (TStep)S_END;
            uint64_t k0 = interp_debug_patch_key_probes();
            TM_PAIR(p, c, w, INTERP_ADMIT_PAIRED, r);
            CHECK(tm_only(r, INTERP_MODEL_LERPED, NM + 2));
            /* the patch-key hash spreads consecutive value indices (Codex F6, PR #147): with the table at most half full
               a lookup examines a few slots, not one probe run from the same slot for every key */
            uint64_t probes = interp_debug_patch_key_probes() - k0;
            if (probes > 4u * (NM + 2)) fprintf(stderr, "FAIL patch-key lookups: %llu probes for %d keys\n",
                                                 (unsigned long long)probes, NM + 2);
            CHECK(probes <= 4u * (NM + 2));
        }
        free(m); free(p); free(c); free(w);
    }
    /* lazy: alpha 1 and snapped replays build nothing; the first paired replay builds both frames, once */
    {
        const TStep p[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0}, S_DRAW, S_END};
        const TStep c[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1}, S_DRAW, S_END};
        InterpFallback why;
        InterpPerf q0, q1, q2;
        CHECK(tm_frame(g_tm_id++, p) == 1);
        CHECK(tm_frame(g_tm_id++, c) == 1);
        interp_perf_get(&q0);
        CHECK(run_b_at(1.0f, &why) == INTERP_REPLAYED && interp_last_admit() == INTERP_ADMIT_IDENTITY);
        CHECK(interp_debug_frame_info(0, &fc) && !fc.scoped && fc.model_keys == 0);
        CHECK(interp_debug_frame_info(1, &fp) && !fp.scoped);
        interp_perf_get(&q1);
        CHECK(q1.walk_ns == q0.walk_ns && q1.scope_ns == q0.scope_ns && q1.model_tags == q0.model_tags);
        CHECK(run_b_at(0.5f, &why) == INTERP_REPLAYED && interp_last_admit() == INTERP_ADMIT_PAIRED);
        CHECK(interp_debug_frame_info(0, &fc) && fc.scoped && fc.model_keys == 1 && fc.model_draws == 1);
        CHECK(interp_debug_frame_info(1, &fp) && fp.scoped && fp.model_keys == 1);
        interp_perf_get(&q2);
        CHECK(q2.model_tags == q1.model_tags + 2);   /* two frames walked */
        CHECK(run_b_at(0.25f, &why) == INTERP_REPLAYED && interp_last_admit() == INTERP_ADMIT_PAIRED);
        InterpPerf q3;
        interp_perf_get(&q3);
        CHECK(q3.model_tags == q2.model_tags);   /* not walked again */
        CHECK(q3.model[INTERP_MODEL_LERPED] == q2.model[INTERP_MODEL_LERPED] + 1);
        render_frame_end();
        /* the next pair: the previous frame (walked as the current one) is not walked again either */
        CHECK(tm_frame(g_tm_id++, p) == 1);
        CHECK(run_b_at(0.5f, &why) == INTERP_REPLAYED && interp_last_admit() == INTERP_ADMIT_PAIRED);
        InterpPerf q4;
        interp_perf_get(&q4);
        CHECK(q4.model_tags == q3.model_tags + 1);
        render_frame_end();
    }
    interp_reset();
    render_frame_end();
}

/* C after a paired, patched B is identical to C without B (the replay's patched registers stay in the replay) */
static const float g_tm_c0[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
static const float g_tm_c1[12] = {0.9800666f, 0, 0.19866933f, 0.5f, 0, 1, 0, 0.25f, -0.19866933f, 0, 0.9800666f, 0};
static void scen_model_c(int with_b) {
    const TStep p[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, g_tm_c0}, S_DRAW, S_H3D, S_END};
    const TStep c[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, g_tm_c1}, S_DRAW, S_H3D, S_END};
    CHECK(tm_frame(3900, p) == 1);
    interp_submission_begin(3901);
    tm_body(c);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    if (with_b) {
        InterpFallback why;
        InterpPerf q0, q1;
        GState b0, b1;
        interp_perf_get(&q0);
        gstate_get(&b0);
        CHECK(run_b_at(0.5f, &why) == INTERP_REPLAYED && interp_last_admit() == INTERP_ADMIT_PAIRED);
        gstate_get(&b1);
        CHECK(gstate_eq(&b0, &b1));   /* the GL state exactly as found (test 19) */
        CHECK(no_replay_bound());
        interp_perf_get(&q1);
        CHECK(q1.model[INTERP_MODEL_LERPED] > q0.model[INTERP_MODEL_LERPED]);
        CHECK(g_live_writes == 0);
    }
    /* C: no render_frame_end, no register re-emitted - the next draw inherits what canonical left */
    g_canon_trace = 0;
    g_canon_draws = 0;
    render_set_program_variant(RPROG_H3D_DEFAULT, 0);
    render_draw(RPRIM_STRIP, 0, 4);
    render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_disp_top, TOP_W, TOP_H, RFMT_RGBA8, 0, 0);
    render_frame_end();
}
static void test_model_scope_c(void) {
    DResult r[2];
    diff_run(scen_model_c, 2, r);
    /* what C rendered and every canonical texture. The GL state is compared around B itself: after any replay the
       renderer re-applies its invalidated shadows, and C then ends on another active texture unit (the one difference,
       with or without the model scope) */
    CHECK(r[1].trace == r[0].trace && r[1].result == r[0].result && r[1].objs == r[0].objs && r[1].draws == r[0].draws);
}

/* tags are recorded only while interpolation is on (sdk/h3d.c asks interp_tags_wanted), and a tag op changes nothing
   canonical renders or leaves in GL / the renderer; equal tags share one op-pool entry (no pool growth per frame) */
static void tags_wanted_child(void) {
    unsetenv("ALBW_INTERP");
    interp_debug_cfg_reload();
    CHECK(interp_tags_wanted() == 0);
    setenv("ALBW_INTERP", "1", 1);
    interp_debug_cfg_reload();
    CHECK(interp_tags_wanted() == 1);
    interp_set_enabled(0);
    CHECK(interp_tags_wanted() == 0);
    interp_set_enabled(1);
    CHECK(interp_tags_wanted() == 1);
    setenv("ALBW_INTERP", "0", 1);
    interp_debug_cfg_reload();
    CHECK(interp_tags_wanted() == 0);
    setenv("ALBW_INTERP", "1", 1);
    interp_debug_cfg_reload();
}
static void scen_tag_inert(int tags) {
    float m[12];
    tm_mtx(m, 0.4f, 1.0f, 2.0f, 3.0f);
    const TStep with[] = {{TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, m}, S_DRAW, {TS_TAG, TB, TRB, 40, NULL},
                          S_H3D, S_GR, S_END};
    const TStep without[] = {{TS_VSF, 0, 0, TM_REG, m}, S_DRAW, S_H3D, S_GR, S_END};
    interp_set_enabled(tags >= 2);   /* 2: inside a capture too */
    if (tags >= 2) interp_submission_begin(3950);
    tm_body(tags ? with : without);
    if (tags >= 2) CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    render_frame_end();
}
static void test_model_tags(void) {
    run_child(tags_wanted_child);
    DResult r[3];
    diff_run(scen_tag_inert, 3, r);
    diff_same(r, 3, "model scope: tag ops are inert");
    RStats s0 = render_stats();
    uint32_t words[8];
    ROp op;
    tm_tag_op(&op, TA, TRA, TM_REG);
    for (int i = 0; i < 4; i++) CHECK(render_rec(words + 2 * i, &op) == words + 2 * i + 2);
    RStats s1 = render_stats();
    CHECK(s1.ops_pooled <= s0.ops_pooled + 1);
}

/* ================================================================== 31. camera / NormMtx / effects / light scopes (Wave 2E)
 * No tag: the scopes read every kept draw's captured registers (c86..c92 the camera, c3..c5 NormMtx, an effects draw's
 * c85 eye) and fragment-lighting snapshot. Each case captures two frames and checks that the paired alpha 0.5 replay
 * renders exactly what canonical renders for the steps `w` - the current frame with the interpolated values written
 * where the scopes patch them (the mock digests every uniform: registers and fl_l) - and that the alpha 1 replay right
 * after it is the current frame (no patched state leaks out of a replay). */
#define TC_CAM 86
static const float g_tc_zero[12];
static void tc_view(float v[12], float ex, float ey, float ez, float tx, float ty, float tz) {
    /* a camera at e looking at t, y up: rows x, y, z (z from t to e), translation -R e (a game view matrix) */
    float z[3] = {ex - tx, ey - ty, ez - tz}, n = sqrtf(z[0] * z[0] + z[1] * z[1] + z[2] * z[2]);
    for (int i = 0; i < 3; i++) z[i] /= n;
    float x[3] = {z[2], 0.0f, -z[0]}, nx = sqrtf(x[0] * x[0] + x[2] * x[2]);
    x[0] /= nx;
    x[2] /= nx;
    float y[3] = {z[1] * x[2] - z[2] * x[1], z[2] * x[0] - z[0] * x[2], z[0] * x[1] - z[1] * x[0]};
    const float *rows[3] = {x, y, z}, e[3] = {ex, ey, ez};
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) v[r * 4 + c] = rows[r][c];
        v[r * 4 + 3] = -(rows[r][0] * e[0] + rows[r][1] * e[1] + rows[r][2] * e[2]);
    }
}
static void tc_cam(float c[28], const float v[12], float focal) {   /* c86..c92: a perspective ProjMtx + the view */
    memset(c, 0, 28 * sizeof(float));
    c[0] = focal;
    c[5] = focal;
    c[10] = -1.0f;
    c[11] = -0.2f;
    c[14] = -1.0f;
    memcpy(c + 16, v, 12 * sizeof(float));
}
/* the camera registers a paired replay draws: the current projection, interp_view's view */
static void tc_cam_want(float w[28], const float c1[28], const float v0[12], const float v1[12]) {
    memcpy(w, c1, 16 * sizeof(float));
    CHECK(interp_view(v0, v1, 0.5f, w + 16) == 0);
}
/* ... with ALBW_INTERP_PROJ (default on) a changed, uncut projection's clip xy rows are the midpoint of the two, entry by
   entry; its depth and w rows the current ones (written out here, independently of interp_proj) */
static void tc_cam_want_proj(float w[28], const float c0[28], const float c1[28], const float v0[12], const float v1[12]) {
    if (memcmp(v0, v1, 12 * sizeof(float))) tc_cam_want(w, c1, v0, v1);
    else memcpy(w, c1, 28 * sizeof(float));   /* a still view: the current one */
    for (int k = 0; k < 8; k++) w[k] = c0[k] + (c1[k] - c0[k]) * 0.5f;
}
static void tc_xform(const float v[12], const float p[3], float o[3]) {   /* a world point into view space */
    for (int i = 0; i < 3; i++) o[i] = v[i * 4] * p[0] + v[i * 4 + 1] * p[1] + v[i * 4 + 2] * p[2] + v[i * 4 + 3];
}
static void tc_dir(const float v[12], const float d[3], float o[3]) {   /* a world direction as FL_POS carries it: -R d */
    for (int i = 0; i < 3; i++) o[i] = -(v[i * 4] * d[0] + v[i * 4 + 1] * d[1] + v[i * 4 + 2] * d[2]);
}
#define S_CAM(c) {TS_VSF, 0, 7, TC_CAM, (c)}
#define S_NRM(m) {TS_VSF, 0, 3, 3, (m)}
#define S_NONRM {TS_VSF, 0, 3, 3, g_tc_zero}   /* a NormMtx that is no camera's (cases not about NormMtx) */
#define S_EYE0 {TS_VSF, 0, 1, 85, g_tc_zero}   /* c85 reset (an H3D draw before a frame's effects eye write reads it) */
#define S_EFTCAM(e) {TS_VSF, 0, 8, 85, (e)}   /* an effects draw's c85..c92 */
#define S_NOLIGHT {TS_FLENV, 0, 0, 0, NULL}
#define S_LIGHTS(n) {TS_FLENV, (n), 0x76543210u, 0, NULL}
#define S_FLPOS(id, dir, v6) {TS_FLPOS, 0, (dir), (id), (v6)}
#define S_RTT {TS_RTT_BEGIN, 0, 0, 0, NULL}
#define S_MAIN {TS_RTT_END, 0, 0, 0, NULL}

static InterpPerf g_tc;   /* the last tc_pair's paired replay: its 2E counts (deltas) */
static void tc_delta(const InterpPerf *a, const InterpPerf *b) {
    memset(&g_tc, 0, sizeof g_tc);
#define TCD(f) g_tc.f = b->f - a->f
#define TCDA(f, n) for (int k_ = 0; k_ < (n); k_++) g_tc.f[k_] = b->f[k_] - a->f[k_]
    TCDA(cam, INTERP_CAM_RESULTS); TCDA(cam_main, INTERP_CAM_RESULTS); TCD(cam_frame_cut); TCD(cam_proj_diff);
    TCD(cam_draws); TCD(cam_draws_patched); TCDA(nrm, INTERP_NRM_COUNT); TCD(nrm_patched); TCD(nrm_unmatched_main);
    TCDA(eft, INTERP_EFT_COUNT); TCD(eft_patched); TCD(eft_eye_patched); TCDA(eft_eye_dev, 4); TCDA(light, INTERP_LIGHT_COUNT);
    TCD(lit_draws); TCD(fl_patched); TCD(fl_not_main); TCD(texgen_cam); TCD(vertl); TCD(cam_pairs); TCDA(model, INTERP_MODEL_COUNT);
    TCD(light_swap);
    TCD(cam_proj_lerped); TCD(cam_draws_proj_patched);
    TCD(paired);
#undef TCD
#undef TCDA
}
static void tc_pair(const TStep *prev, const TStep *curr, const TStep *want, int line) {
    InterpPerf a, b;
    uint64_t r[INTERP_MODEL_COUNT];
    interp_perf_get(&a);
    tm_pair(prev, curr, want, INTERP_ADMIT_PAIRED, r, line);
    interp_perf_get(&b);
    tc_delta(&a, &b);
}
#define TC_PAIR(p, c, w) tc_pair((p), (c), (w), __LINE__)
static int tc_cam_only(const uint64_t *r, int which, uint64_t n) {   /* n instances of `which`, nothing else */
    for (int k = 0; k < INTERP_CAM_RESULTS; k++)
        if (r[k] != (k == which ? n : 0)) return 0;
    return 1;
}

/* camera fixtures: A the main camera (layer 0), B a second camera on the main target (layer 1), R a render-texture
   pass's camera; 0 the previous frame, 1 the current one; cuts of R (a 4-unit eye jump, a 40 degree turn, a mirror) */
static float g_va0[12], g_va1[12], g_vb0[12], g_vb1[12], g_vr0[12], g_vr1[12], g_vrt[12], g_vrturn[12], g_vrm[12], g_vat[12];
static float g_ca0[28], g_ca1[28], g_cb0[28], g_cb1[28], g_cr0[28], g_cr1[28], g_crt[28], g_crturn[28], g_crm[28], g_cat[28];
static float g_wa[28], g_wb[28], g_wr[28];   /* the paired replay's cameras (alpha 0.5) */
static void tc_fixtures(void) {
    tc_view(g_va0, 0.0f, 3.0f, 8.0f, 0.0f, 1.0f, 0.0f);
    tc_view(g_va1, 0.6f, 3.0f, 7.8f, 0.0f, 1.0f, 0.0f);
    tc_view(g_vb0, 2.0f, 1.0f, 5.0f, 0.0f, 0.0f, 0.0f);
    tc_view(g_vb1, 2.3f, 1.1f, 4.9f, 0.0f, 0.0f, 0.0f);
    tc_view(g_vr0, -3.2f, 2.0f, 4.1f, 0.0f, 1.0f, 0.0f);
    tc_view(g_vr1, -3.0f, 2.0f, 4.0f, 0.0f, 1.0f, 0.0f);
    tc_view(g_vrt, -3.2f + 4.0f, 2.0f, 4.1f, 4.0f, 1.0f, 0.0f);   /* R0 moved 4 units (a teleport, same rotation) */
    float c = cosf(40.0f * 3.14159265f / 180.0f), s = sinf(40.0f * 3.14159265f / 180.0f);
    tc_view(g_vrturn, -3.2f, 2.0f, 4.1f, -3.2f + 3.2f * c - 4.1f * s, 1.0f, 4.1f - 3.2f * s - 4.1f * c);   /* ~40 deg turn */
    memcpy(g_vrm, g_vr1, sizeof g_vrm);
    for (int k = 0; k < 4; k++) g_vrm[k] = -g_vrm[k];   /* mirrored: det < 0 (not a rotation) */
    tc_view(g_vat, 4.0f, 3.0f, 8.0f, 4.0f, 1.0f, 0.0f);   /* A0 moved 4 units */
    tc_cam(g_ca0, g_va0, 1.5f); tc_cam(g_ca1, g_va1, 1.5f);
    tc_cam(g_cb0, g_vb0, 1.5f); tc_cam(g_cb1, g_vb1, 1.5f);
    tc_cam(g_cr0, g_vr0, 1.2f); tc_cam(g_cr1, g_vr1, 1.2f);
    tc_cam(g_crt, g_vrt, 1.2f); tc_cam(g_crturn, g_vrturn, 1.2f); tc_cam(g_crm, g_vrm, 1.2f);
    tc_cam(g_cat, g_vat, 1.5f);
    tc_cam_want(g_wa, g_ca1, g_va0, g_va1);
    tc_cam_want(g_wb, g_cb1, g_vb0, g_vb1);
    tc_cam_want(g_wr, g_cr1, g_vr0, g_vr1);
    CHECK(interp_view_cut(g_vr0, g_vrt, NULL, NULL, 0) == INTERP_CUT_TELEPORT);
    CHECK(interp_view_cut(g_vr0, g_vrturn, NULL, NULL, 0) == INTERP_CUT_TURN);
    CHECK(interp_view_cut(g_vr0, g_vrm, NULL, NULL, 0) & INTERP_CUT_SHEAR);
    CHECK(interp_view_cut(g_va0, g_vat, NULL, NULL, 0) == INTERP_CUT_TELEPORT);
    CHECK(memcmp(g_wa + 16, g_va1, 48) && memcmp(g_wa + 16, g_va0, 48));
}

static void test_cam_scope(void) {
    tc_fixtures();
    interp_reset();
    render_frame_end();
    InterpFrameInfo fi;
    /* a paired main camera: its draws (also an H3D extension draw) take interp_view's view, the projection the current
       frame's; nothing else changes */
    {
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_CAM(g_ca0), S_DRAW, S_H3D, S_DRAW, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_CAM(g_ca1), S_DRAW, S_H3D, S_DRAW, S_END};
        const TStep w[] = {S_NOLIGHT, S_NONRM, S_CAM(g_wa), S_DRAW, S_H3D, S_DRAW, S_END};
        TC_PAIR(p, c, w);
        CHECK(tc_cam_only(g_tc.cam, INTERP_CAM_LERPED, 1) && tc_cam_only(g_tc.cam_main, INTERP_CAM_LERPED, 1));
        CHECK(g_tc.cam_draws == (g_h3d_on ? 3u : 2u) && g_tc.cam_draws_patched == g_tc.cam_draws);
        CHECK(g_tc.cam_frame_cut == 0 && g_tc.cam_proj_diff == 0 && g_tc.cam_pairs == 1);
        CHECK(g_tc.cam_proj_lerped == 0 && g_tc.cam_draws_proj_patched == 0);
        CHECK(interp_debug_frame_info(0, &fi) && fi.cam_instances == 1 && fi.cam_targets == 1 && fi.cam_main == 0);
    }
    /* ... a projection change (a zoom easing, E3): the in-between picture takes the midpoint projection with the
       interpolated view (ALBW_INTERP_PROJ, default on), so the zoom moves in two steps a tick, not one */
    {
        float cz[28], wz[28];
        tc_cam(cz, g_va1, 1.6f);
        tc_cam_want_proj(wz, g_ca0, cz, g_va0, g_va1);
        CHECK(wz[0] != cz[0] && wz[0] != g_ca0[0]);
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_CAM(g_ca0), S_DRAW, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_CAM(cz), S_DRAW, S_END};
        const TStep w[] = {S_NOLIGHT, S_NONRM, S_CAM(wz), S_DRAW, S_END};
        TC_PAIR(p, c, w);
        CHECK(tc_cam_only(g_tc.cam, INTERP_CAM_LERPED, 1) && g_tc.cam_proj_diff == 1);
        CHECK(g_tc.cam_proj_lerped == 1 && g_tc.cam_draws_proj_patched == 1 && g_tc.cam_draws_patched == 1);
    }
    /* ... a still view under an easing projection (the wall-merge camera lowering its lens shift while Link stands):
       the view stays, the projection is the midpoint */
    {
        float c0[28], c1[28], w1[28];
        tc_cam(c0, g_va1, 1.5f);
        tc_cam(c1, g_va1, 1.55f);
        c0[6] = 0.00f;   /* the lens shift (offset_y) term */
        c1[6] = -0.08f;
        memcpy(w1, c1, sizeof w1);
        for (int k = 0; k < 8; k++) w1[k] = c0[k] + (c1[k] - c0[k]) * 0.5f;
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_CAM(c0), S_DRAW, S_DRAW, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_CAM(c1), S_DRAW, S_DRAW, S_END};
        const TStep w[] = {S_NOLIGHT, S_NONRM, S_CAM(w1), S_DRAW, S_DRAW, S_END};
        TC_PAIR(p, c, w);
        CHECK(tc_cam_only(g_tc.cam, INTERP_CAM_SAME, 1) && g_tc.cam_proj_diff == 1 && g_tc.cam_proj_lerped == 1);
        CHECK(g_tc.cam_draws_proj_patched == 2 && g_tc.cam_draws_patched == 0 && g_tc.cam_frame_cut == 0);
    }
    /* ... a depth-only change (near 1 -> 2: the depth row alone): the current projection, the replay's fog LUT and
       polygon offset were made for its depth row (review F1) */
    {
        float c0[28], c1[28];
        tc_cam(c0, g_va1, 1.5f);
        tc_cam(c1, g_va1, 1.5f);
        c1[11] = -0.4f;
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_CAM(c0), S_DRAW, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_CAM(c1), S_DRAW, S_END};
        TC_PAIR(p, c, c);
        CHECK(tc_cam_only(g_tc.cam, INTERP_CAM_SAME, 1) && g_tc.cam_proj_diff == 1);
        CHECK(g_tc.cam_proj_lerped == 0 && g_tc.cam_draws_proj_patched == 0);
    }
    /* ... a mirrored projection (row 0 negated: equal focal lengths) is no ease: cut, the current frame (review F2) */
    {
        float c0[28], c1[28];
        tc_cam(c0, g_va1, 1.5f);
        tc_cam(c1, g_va1, 1.5f);
        c1[0] = -c1[0];
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_CAM(c0), S_DRAW, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_CAM(c1), S_DRAW, S_END};
        TC_PAIR(p, c, NULL);
        CHECK(g_tc.cam_frame_cut == 1 && tc_cam_only(g_tc.cam_main, INTERP_CAM_CUT_PROJ, 1));
        CHECK(g_tc.cam_proj_lerped == 0 && g_tc.cam_draws_proj_patched == 0);
    }
    /* ... ALBW_INTERP_PROJ=0 (the A/B switch): the current projection, as before */
    {
        setenv("ALBW_INTERP_PROJ", "0", 1);
        interp_debug_cfg_reload();
        interp_set_enabled(1);
        float cz[28], wz[28];
        tc_cam(cz, g_va1, 1.6f);
        tc_cam_want(wz, cz, g_va0, g_va1);
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_CAM(g_ca0), S_DRAW, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_CAM(cz), S_DRAW, S_END};
        const TStep w[] = {S_NOLIGHT, S_NONRM, S_CAM(wz), S_DRAW, S_END};
        TC_PAIR(p, c, w);
        CHECK(tc_cam_only(g_tc.cam, INTERP_CAM_LERPED, 1) && g_tc.cam_proj_diff == 1);
        CHECK(g_tc.cam_proj_lerped == 0 && g_tc.cam_draws_proj_patched == 0);
        unsetenv("ALBW_INTERP_PROJ");
        interp_debug_cfg_reload();
        interp_set_enabled(1);
    }
    /* ALBW_INTERP_CAMTRACE: one line per presented picture - the in-between one with the main camera it drew (the
       interpolated eye and the midpoint projection), then the canonical one (no producer present here: unavailable;
       the producer's records: camtrace_child) */
    {
        char path[] = "/tmp/albw_camtrace_XXXXXX";
        int fd = mkstemp(path);
        CHECK(fd >= 0);
        if (fd >= 0) close(fd);
        setenv("ALBW_INTERP_CAMTRACE", path, 1);
        interp_debug_cfg_reload();
        interp_set_enabled(1);
        float cz[28], wz[28];
        tc_cam(cz, g_va1, 1.6f);
        tc_cam_want_proj(wz, g_ca0, cz, g_va0, g_va1);
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_CAM(g_ca0), S_DRAW, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_CAM(cz), S_DRAW, S_END};
        const TStep w[] = {S_NOLIGHT, S_NONRM, S_CAM(wz), S_DRAW, S_END};
        TC_PAIR(p, c, w);
        InterpFallback cwhy = INTERP_FB_NONE;   /* the pair's alpha 0.5 replay again (TC_PAIR's last one is alpha 1) */
        CHECK(run_b_at(0.5f, &cwhy) == INTERP_REPLAYED);
        render_frame_end();
        interp_debug_camtrace_take_last();   /* (as the producer's present would hand it out) */
        interp_camtrace_present(INTERP_CT_SUB, 1000000000ull, 1004000000ull);
        interp_camtrace_present(INTERP_CT_CANON, 1008000000ull, 1012000000ull);
        unsetenv("ALBW_INTERP_CAMTRACE");   /* (the file is block-buffered: closed, so flushed, before it is read) */
        interp_debug_cfg_reload();
        interp_set_enabled(1);
        float e0[3], e1[3];
        interp_view_eye(g_va0, e0);
        interp_view_eye(g_va1, e1);
        FILE *fp = fopen(path, "r");
        CHECK(fp != NULL);
        char line[512], kind[2][16] = {{0}}, res[2][24] = {{0}};
        unsigned sid[2] = {0, 0};
        double t[2], al[2], ex[2], ey[2], ez[2], fx[2], fy[2], fz[2], f0[2], f1[2], s0[2], s1[2], sw[2];
        int n = 0, hdr = 0;
        while (fp && fgets(line, sizeof line, fp)) {
            if (line[0] == '#') { hdr++; continue; }
            if (n < 2 && sscanf(line, "%lf %15s %u %lf %23s %lf %lf %lf %lf %lf %lf %lf %lf %lf %lf %lf", &t[n], kind[n],
                                &sid[n], &al[n], res[n], &ex[n], &ey[n], &ez[n], &fx[n], &fy[n], &fz[n], &f0[n], &f1[n],
                                &s0[n], &s1[n], &sw[n]) == 16)
                n++;
            else n = 99;
        }
        if (fp) fclose(fp);
        if (!(hdr == 1 && n == 2)) ct_dump(path);
        unlink(path);
        CHECK(hdr == 1 && n == 2);
        if (n == 2) {
            CHECK(!strcmp(kind[0], "sub") && !strcmp(res[0], "lerped") && fabs(al[0] - 0.5) < 1e-6);
            CHECK(fabs(t[0] - 1.004) < 1e-6 && fabs(sw[0] - 4.0) < 1e-3);
            CHECK(fabs(ex[0] - 0.5 * (e0[0] + e1[0])) < 1e-4 && fabs(ez[0] - 0.5 * (e0[2] + e1[2])) < 1e-4);
            CHECK(fabs(f0[0] - 0.5 * (1.5 + 1.6)) < 1e-5 && fabs(f1[0] - 0.5 * (1.5 + 1.6)) < 1e-5);
            CHECK(!strcmp(kind[1], "canon") && !strcmp(res[1], "unavailable") && sid[1] == 0 && ex[1] == 0.0);
            CHECK(fabs(t[1] - 1.012) < 1e-6 && fabs(sw[1] - 4.0) < 1e-3);
        }
    }
    /* a still camera: nothing to patch */
    {
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_CAM(g_ca1), S_DRAW, S_END};
        TC_PAIR(p, p, NULL);
        CHECK(tc_cam_only(g_tc.cam, INTERP_CAM_SAME, 1) && g_tc.cam_draws_patched == 0 && g_tc.cam_pairs == 0);
    }
    /* instances: per target, by value in order of first appearance - two layers on the main target (B's draw between
       two of A's), a render-texture pass; a draw of another program with its own c86..c92 is no camera */
    {
        float x0[28], x1[28];
        for (int k = 0; k < 28; k++) { x0[k] = 0.25f * (float)k; x1[k] = 0.5f * (float)k; }
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_RTT, S_CAM(g_cr0), S_DRAW, S_MAIN, S_CAM(g_ca0), S_DRAW, S_CAM(g_cb0), S_DRAW,
                           S_CAM(g_ca0), S_DRAW, S_CAM(x0), S_GR, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_RTT, S_CAM(g_cr1), S_DRAW, S_MAIN, S_CAM(g_ca1), S_DRAW, S_CAM(g_cb1), S_DRAW,
                           S_CAM(g_ca1), S_DRAW, S_CAM(x1), S_GR, S_END};
        const TStep w[] = {S_NOLIGHT, S_NONRM, S_RTT, S_CAM(g_wr), S_DRAW, S_MAIN, S_CAM(g_wa), S_DRAW, S_CAM(g_wb), S_DRAW,
                           S_CAM(g_wa), S_DRAW, S_CAM(x1), S_GR, S_END};
        TC_PAIR(p, c, w);
        CHECK(tc_cam_only(g_tc.cam, INTERP_CAM_LERPED, 3) && tc_cam_only(g_tc.cam_main, INTERP_CAM_LERPED, 1));
        CHECK(g_tc.cam_draws == 4 && g_tc.cam_draws_patched == 4);
        CHECK(interp_debug_frame_info(0, &fi) && fi.cam_instances == 3 && fi.cam_targets == 2 && fi.cam_h3d_draws == 4);
        CHECK(fi.cam_main == 1);   /* A: ordinal 0 of the target with the most H3D draws (R was made first) */
    }
    /* another number of cameras on a target snaps that target (E2): a layer-1 camera only in the current frame */
    {
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_CAM(g_ca0), S_DRAW, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_CAM(g_ca1), S_DRAW, S_CAM(g_cb1), S_DRAW, S_END};
        TC_PAIR(p, c, NULL);
        CHECK(tc_cam_only(g_tc.cam, INTERP_CAM_COUNT_CHANGED, 2) && tc_cam_only(g_tc.cam_main, INTERP_CAM_COUNT_CHANGED, 1));
        CHECK(g_tc.cam_draws_patched == 0 && g_tc.cam_frame_cut == 0);
    }
    /* ... a target only in the current frame: no previous camera; the main camera still interpolates */
    {
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_CAM(g_ca0), S_DRAW, S_DRAW, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_RTT, S_CAM(g_cr1), S_DRAW, S_MAIN, S_CAM(g_ca1), S_DRAW, S_DRAW, S_END};
        const TStep w[] = {S_NOLIGHT, S_NONRM, S_RTT, S_CAM(g_cr1), S_DRAW, S_MAIN, S_CAM(g_wa), S_DRAW, S_DRAW, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.cam[INTERP_CAM_NO_PREV] == 1 && g_tc.cam[INTERP_CAM_LERPED] == 1);
        CHECK(tc_cam_only(g_tc.cam_main, INTERP_CAM_LERPED, 1));
    }
    /* a cut of another camera (interp_view_cut: teleport, turn, mirror) keeps only its own draws' camera */
    {
        const float *cuts[3] = {g_crt, g_crturn, g_crm};
        static const int why[3] = {INTERP_CAM_CUT_TELEPORT, INTERP_CAM_CUT_TURN, INTERP_CAM_CUT_SHEAR};
        for (int k = 0; k < 3; k++) {
            const TStep p[] = {S_NOLIGHT, S_NONRM, S_RTT, S_CAM(g_cr0), S_DRAW, S_MAIN, S_CAM(g_ca0), S_DRAW, S_DRAW, S_END};
            const TStep c[] = {S_NOLIGHT, S_NONRM, S_RTT, S_CAM(cuts[k]), S_DRAW, S_MAIN, S_CAM(g_ca1), S_DRAW, S_DRAW, S_END};
            const TStep w[] = {S_NOLIGHT, S_NONRM, S_RTT, S_CAM(cuts[k]), S_DRAW, S_MAIN, S_CAM(g_wa), S_DRAW, S_DRAW, S_END};
            TC_PAIR(p, c, w);
            CHECK(g_tc.cam[why[k]] == 1 && g_tc.cam[INTERP_CAM_LERPED] == 1 && g_tc.cam_frame_cut == 0);
            CHECK(g_tc.cam_draws_patched == 2);
        }
    }
    /* a cut of the MAIN camera is a shot change (E13): the replay is the current frame exactly - a tagged model that
       would interpolate too */
    {
        float a0[12], a1[12];
        tm_mtx(a0, 0.0f, 0.0f, 0.0f, 0.0f);
        tm_mtx(a1, 0.3f, 1.0f, 0.25f, 0.5f);
        const float wl[3] = {1.0f, 2.0f, 0.5f};
        float l0[6] = {0}, l1[6] = {0};
        tc_xform(g_va0, wl, l0);
        tc_xform(g_vat, wl, l1);
        const TStep p[] = {S_LIGHTS(1), S_FLPOS(0, 0, l0), S_NONRM, {TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0},
                           S_CAM(g_ca0), S_DRAW, S_END};
        const TStep c[] = {S_LIGHTS(1), S_FLPOS(0, 0, l1), S_NONRM, {TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1},
                           S_CAM(g_cat), S_DRAW, S_END};
        TC_PAIR(p, c, NULL);
        CHECK(g_tc.cam_frame_cut == 1 && tc_cam_only(g_tc.cam_main, INTERP_CAM_CUT_TELEPORT, 1));
        uint64_t mt = 0, lt = 0;
        for (int k = 0; k < INTERP_MODEL_COUNT; k++) mt += g_tc.model[k];
        for (int k = 0; k < INTERP_LIGHT_COUNT; k++) lt += g_tc.light[k];
        CHECK(mt == 0 && g_tc.cam_draws == 0 && lt == 0 && g_tc.lit_draws == 0);   /* no patch built, none counted */
        /* ... also a projection-only cut: the same view, the projection turned orthographic (interp_view_cut's PROJ) */
        float co0[28], co1[28];
        tc_cam(co0, g_va1, 1.5f);
        memcpy(co1, co0, sizeof co1);
        co1[14] = 0.0f;   /* row 3 = (0, 0, 0, 1): orthographic */
        co1[15] = 1.0f;
        const TStep pp[] = {S_NOLIGHT, S_NONRM, {TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0}, S_CAM(co0), S_DRAW,
                            S_END};
        const TStep cp[] = {S_NOLIGHT, S_NONRM, {TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1}, S_CAM(co1), S_DRAW,
                            S_END};
        TC_PAIR(pp, cp, NULL);
        CHECK(g_tc.cam_frame_cut == 1 && tc_cam_only(g_tc.cam_main, INTERP_CAM_CUT_PROJ, 1));
        /* ... a projection change under the cut ratio with the same view is no cut (a zoom, E3: the model interpolates
           and the projection is the midpoint) */
        float cz[28], wzp[28];
        tc_cam(cz, g_va1, 1.6f);
        tc_cam_want_proj(wzp, co0, cz, g_va1, g_va1);
        float ah0[12];
        CHECK(interp_rigid(a0, a1, 0.5f, ah0) == 0);
        const TStep cz2[] = {S_NOLIGHT, S_NONRM, {TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1}, S_CAM(cz), S_DRAW,
                             S_END};
        const TStep wz2[] = {S_NOLIGHT, S_NONRM, {TS_VSF, 0, 0, TM_REG, ah0}, S_CAM(wzp), S_DRAW, S_END};
        TC_PAIR(pp, cz2, wz2);
        CHECK(g_tc.cam_frame_cut == 0 && tc_cam_only(g_tc.cam_main, INTERP_CAM_SAME, 1) && g_tc.cam_proj_diff == 1);
        CHECK(g_tc.cam_proj_lerped == 1 && g_tc.cam_draws_proj_patched == 1);
        /* the same pair without the cut: the model interpolates */
        const TStep c2[] = {S_NOLIGHT, S_NONRM, {TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1}, S_CAM(g_ca1), S_DRAW,
                            S_END};
        float ah[12];
        CHECK(interp_rigid(a0, a1, 0.5f, ah) == 0);
        const TStep w2[] = {S_NOLIGHT, S_NONRM, {TS_VSF, 0, 0, TM_REG, ah}, S_CAM(g_wa), S_DRAW, S_END};
        TC_PAIR(p, c2, w2);
        CHECK(g_tc.model[INTERP_MODEL_LERPED] == 1 && g_tc.cam_draws_patched == 1);
    }
    /* a snapped replay (an id gap) patches nothing */
    {
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_CAM(g_ca0), S_DRAW, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_CAM(g_ca1), S_DRAW, S_END};
        uint64_t r[INTERP_MODEL_COUNT];
        InterpPerf a, b;
        interp_perf_get(&a);
        TM_PAIR(p, c, NULL, INTERP_ADMIT_SNAP_ID_GAP, r);
        interp_perf_get(&b);
        tc_delta(&a, &b);
        CHECK(g_tc.cam_draws == 0 && g_tc.paired == 0);
    }
    /* the replay's applied-uniforms cache is keyed by the patch: an H3D draw (patched) and a draw of another program
       (verbatim) with the same captured registers (one VSF block), in both orders */
    {
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_CAM(g_ca0), S_DRAW, S_GR, S_DRAW, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_CAM(g_ca1), S_DRAW, S_GR, S_DRAW, S_END};
        const TStep w[] = {S_NOLIGHT, S_NONRM, S_CAM(g_wa), S_DRAW, S_CAM(g_ca1), S_GR, S_CAM(g_wa), S_DRAW, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.cam_draws_patched == 2);
    }
    interp_reset();
    render_frame_end();
}

/* NormMtx (c3..c5): the rotation of a camera's view, its own or another instance's (E4) */
static void test_nrm_scope(void) {
    tc_fixtures();
    interp_reset();
    render_frame_end();
    /* its own camera's view bit for bit: the interpolated view's rows */
    {
        const TStep p[] = {S_NOLIGHT, S_CAM(g_ca0), S_NRM(g_va0), S_DRAW, S_END};
        const TStep c[] = {S_NOLIGHT, S_CAM(g_ca1), S_NRM(g_va1), S_DRAW, S_END};
        const TStep w[] = {S_NOLIGHT, S_CAM(g_wa), S_NRM(g_wa + 16), S_DRAW, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.nrm[INTERP_NRM_OWN] == 1 && g_tc.nrm[INTERP_NRM_NEAR] == 0 && g_tc.nrm_patched == 1);
    }
    /* near (a rotation within 1e-4, another translation column): the interpolated rotation, the captured column; just
       past the tolerance: no camera - the current NormMtx */
    {
        static const float off[2] = {0.9e-4f, 1.1e-4f};
        for (int k = 0; k < 2; k++) {
            float n0[12], n1[12], nw[12];
            memcpy(n0, g_va0, sizeof n0);
            memcpy(n1, g_va1, sizeof n1);
            n0[5] += off[k];
            n1[5] += off[k];
            for (int r = 0; r < 3; r++) { n0[r * 4 + 3] = 7.0f + (float)r; n1[r * 4 + 3] = 9.0f + (float)r; }
            memcpy(nw, n1, sizeof nw);
            for (int r = 0; r < 3; r++) memcpy(nw + r * 4, g_wa + 16 + r * 4, 3 * sizeof(float));
            const TStep p[] = {S_NOLIGHT, S_CAM(g_ca0), S_NRM(n0), S_DRAW, S_END};
            const TStep c[] = {S_NOLIGHT, S_CAM(g_ca1), S_NRM(n1), S_DRAW, S_END};
            const TStep w[] = {S_NOLIGHT, S_CAM(g_wa), S_NRM(k ? n1 : nw), S_DRAW, S_END};
            TC_PAIR(p, c, w);
            if (!k) CHECK(g_tc.nrm[INTERP_NRM_OWN] == 1 && g_tc.nrm[INTERP_NRM_NEAR] == 1 && g_tc.nrm_patched == 1);
            else CHECK(g_tc.nrm[INTERP_NRM_UNMATCHED] == 1 && g_tc.nrm_patched == 0 && g_tc.nrm_unmatched_main == 1);
        }
    }
    /* another camera's (002FF5D0: the main camera's base view under a render-texture view) */
    {
        const TStep p[] = {S_NOLIGHT, S_RTT, S_CAM(g_cr0), S_NRM(g_va0), S_DRAW, S_MAIN, S_CAM(g_ca0), S_NRM(g_va0), S_DRAW, S_END};
        const TStep c[] = {S_NOLIGHT, S_RTT, S_CAM(g_cr1), S_NRM(g_va1), S_DRAW, S_MAIN, S_CAM(g_ca1), S_NRM(g_va1), S_DRAW, S_END};
        const TStep w[] = {S_NOLIGHT, S_RTT, S_CAM(g_wr), S_NRM(g_wa + 16), S_DRAW, S_MAIN, S_CAM(g_wa), S_NRM(g_wa + 16), S_DRAW,
                           S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.nrm[INTERP_NRM_OTHER] == 1 && g_tc.nrm[INTERP_NRM_OWN] == 1 && g_tc.nrm_patched == 2);
    }
    /* ... near (its rotation, another translation column): that camera's interpolated rotation, the captured column */
    {
        float n0[12], n1[12], nw[12];
        memcpy(n0, g_va0, sizeof n0);
        memcpy(n1, g_va1, sizeof n1);
        for (int r = 0; r < 3; r++) { n0[r * 4 + 3] = 3.0f; n1[r * 4 + 3] = 4.0f + (float)r; }
        memcpy(nw, n1, sizeof nw);
        for (int r = 0; r < 3; r++) memcpy(nw + r * 4, g_wa + 16 + r * 4, 3 * sizeof(float));
        const TStep p[] = {S_NOLIGHT, S_RTT, S_CAM(g_cr0), S_NRM(n0), S_DRAW, S_MAIN, S_CAM(g_ca0), S_NONRM, S_DRAW, S_DRAW, S_END};
        const TStep c[] = {S_NOLIGHT, S_RTT, S_CAM(g_cr1), S_NRM(n1), S_DRAW, S_MAIN, S_CAM(g_ca1), S_NONRM, S_DRAW, S_DRAW, S_END};
        const TStep w[] = {S_NOLIGHT, S_RTT, S_CAM(g_wr), S_NRM(nw), S_DRAW, S_MAIN, S_CAM(g_wa), S_NONRM, S_DRAW, S_DRAW, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.nrm[INTERP_NRM_OTHER] == 1 && g_tc.nrm_patched == 1 && g_tc.nrm[INTERP_NRM_NEAR] == 0);
    }
    /* ... a camera that is cut: the current NormMtx */
    {
        const TStep p[] = {S_NOLIGHT, S_RTT, S_CAM(g_cr0), S_NONRM, S_DRAW, S_MAIN, S_CAM(g_ca0), S_NRM(g_vr0), S_DRAW, S_DRAW, S_END};
        const TStep c[] = {S_NOLIGHT, S_RTT, S_CAM(g_crt), S_NONRM, S_DRAW, S_MAIN, S_CAM(g_ca1), S_NRM(g_vrt), S_DRAW, S_DRAW, S_END};
        const TStep w[] = {S_NOLIGHT, S_RTT, S_CAM(g_crt), S_NONRM, S_DRAW, S_MAIN, S_CAM(g_wa), S_NRM(g_vrt), S_DRAW, S_DRAW, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.nrm[INTERP_NRM_OTHER_CUT] == 2 && g_tc.nrm_patched == 0);
    }
    /* ... several cameras with that rotation that interpolate differently: ambiguous, the current NormMtx */
    {
        float vs0[12], vs1[12], cs0[28], cs1[28], ws[28], n1[12];
        tc_view(vs0, -3.0f, 2.3f, 4.0f, 0.0f, 1.0f, 0.0f);   /* another rotation than R0 */
        memcpy(vs1, g_vr1, sizeof vs1);
        vs1[3] += 0.5f;                                          /* R1's rotation, another eye */
        tc_cam(cs0, vs0, 1.2f);
        tc_cam(cs1, vs1, 1.2f);
        tc_cam_want(ws, cs1, vs0, vs1);
        memcpy(n1, g_vr1, sizeof n1);
        n1[3] = 5.0f;   /* not bit for bit: the rotation decides */
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_RTT, S_CAM(g_cr0), S_DRAW, S_CAM(cs0), S_DRAW, S_MAIN, S_CAM(g_ca0), S_NRM(g_vr0),
                           S_DRAW, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_RTT, S_CAM(g_cr1), S_DRAW, S_CAM(cs1), S_DRAW, S_MAIN, S_CAM(g_ca1), S_NRM(n1),
                           S_DRAW, S_END};
        const TStep w[] = {S_NOLIGHT, S_NONRM, S_RTT, S_CAM(g_wr), S_DRAW, S_CAM(ws), S_DRAW, S_MAIN, S_CAM(g_wa), S_NRM(n1),
                           S_DRAW, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.nrm[INTERP_NRM_AMBIGUOUS] == 1 && g_tc.nrm_patched == 0);
    }
    /* no camera's: a value another program's draw left there, or not */
    {
        float g[12];
        for (int k = 0; k < 12; k++) g[k] = 0.1f * (float)(k + 1);
        const TStep p[] = {S_NOLIGHT, S_CAM(g_ca0), S_NRM(g), S_GR, S_DRAW, S_NRM(g_tc_zero), S_DRAW, S_END};
        const TStep c[] = {S_NOLIGHT, S_CAM(g_ca1), S_NRM(g), S_GR, S_DRAW, S_NRM(g_tc_zero), S_DRAW, S_END};
        const TStep w[] = {S_NOLIGHT, S_CAM(g_ca1), S_NRM(g), S_GR, S_CAM(g_wa), S_DRAW, S_NRM(g_tc_zero), S_DRAW, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.nrm[INTERP_NRM_UNMATCHED_AFTER_NONH3D] == 1 && g_tc.nrm[INTERP_NRM_UNMATCHED] == 1);
        CHECK(g_tc.nrm_unmatched_main == 1);
        uint64_t n = 0;   /* every H3D draw has one class (NEAR is a sub-count of OWN); the other program's none */
        for (int k = 0; k < INTERP_NRM_COUNT; k++) n += k == INTERP_NRM_NEAR ? 0 : g_tc.nrm[k];
        CHECK(n == g_tc.cam_draws && n == 2);
    }
    interp_reset();
    render_frame_end();
}

/* effects draws (passes 0 / 1): the view of the camera whose c86..c92 they copied, the eye delta of the camera whose eye
   their c85 is (camera 0's, E9) */
static void tc_eft_cam(float e[32], const float cam[28], const float eye[3]) {
    memcpy(e, eye, 3 * sizeof(float));
    e[3] = 1.0f;
    memcpy(e + 4, cam, 28 * sizeof(float));
}
static void test_eft_scope(void) {
    tc_fixtures();
    interp_reset();
    render_frame_end();
    float ea0[3], ea1[3], eb0[3], eb1[3];
    interp_view_eye(g_va0, ea0);
    interp_view_eye(g_va1, ea1);
    interp_view_eye(g_vb0, eb0);
    interp_view_eye(g_vb1, eb1);
    float da[3];   /* A's eye delta at alpha 0.5, as the scope computes it */
    for (int k = 0; k < 3; k++) da[k] = ea0[k] + (ea1[k] - ea0[k]) * 0.5f - ea1[k];
    /* matched: the view and the eye */
    {
        float e0[32], e1[32], we[32], wc85[3];
        tc_eft_cam(e0, g_ca0, ea0);
        tc_eft_cam(e1, g_ca1, ea1);
        for (int k = 0; k < 3; k++) wc85[k] = ea1[k] + da[k];
        tc_eft_cam(we, g_ca1, wc85);
        memcpy(we + 20, g_wa + 16, 48);
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_ca0), S_DRAW, S_EFTCAM(e0), S_EFT, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_ca1), S_DRAW, S_EFTCAM(e1), S_EFT, S_END};
        const TStep w[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_wa), S_DRAW, S_EFTCAM(we), S_EFT, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.eft[INTERP_EFT_MATCHED] == 1 && g_tc.eft_patched == 1 && g_tc.eft_eye_patched == 1);
        CHECK(g_tc.eft_eye_dev[0] == 1);
        InterpFrameInfo fi;
        CHECK(interp_debug_frame_info(0, &fi) && fi.cam_eft_draws == 1 && fi.cam_instances == 1);   /* no instance of its own */
    }
    /* ... under a zooming camera: the effects draw takes the camera's midpoint projection too (the particles stay on the
       scene they belong to) */
    {
        float cz[28], wz[28], e0[32], e1[32], we[32], wc85[3];
        tc_cam(cz, g_va1, 1.6f);
        tc_cam_want_proj(wz, g_ca0, cz, g_va0, g_va1);
        tc_eft_cam(e0, g_ca0, ea0);
        tc_eft_cam(e1, cz, ea1);
        for (int k = 0; k < 3; k++) wc85[k] = ea1[k] + da[k];
        tc_eft_cam(we, wz, wc85);
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_ca0), S_DRAW, S_EFTCAM(e0), S_EFT, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(cz), S_DRAW, S_EFTCAM(e1), S_EFT, S_END};
        const TStep w[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(wz), S_DRAW, S_EFTCAM(we), S_EFT, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.eft[INTERP_EFT_MATCHED] == 1 && g_tc.eft_patched == 1 && g_tc.eft_eye_patched == 1);
        CHECK(g_tc.cam_proj_lerped == 1 && g_tc.cam_draws_proj_patched == 2);
    }
    /* one ulp, or -0.0 for +0.0, anywhere in c86..c92: not that camera - verbatim */
    {
        for (int k = 0; k < 2; k++) {
            float e0[32], e1[32];
            tc_eft_cam(e0, g_ca0, ea0);
            tc_eft_cam(e1, g_ca1, ea1);
            if (k) { e0[4 + 1] = -0.0f; e1[4 + 1] = -0.0f; }   /* ProjMtx [0][1] */
            else { e0[4 + 21] = nextafterf(e0[4 + 21], 10.0f); e1[4 + 21] = nextafterf(e1[4 + 21], 10.0f); }
            const TStep p[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_ca0), S_DRAW, S_EFTCAM(e0), S_EFT, S_END};
            const TStep c[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_ca1), S_DRAW, S_EFTCAM(e1), S_EFT, S_END};
            const TStep w[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_wa), S_DRAW, S_EFTCAM(e1), S_EFT, S_END};
            TC_PAIR(p, c, w);
            CHECK(g_tc.eft[INTERP_EFT_UNMATCHED] == 1 && g_tc.eft_patched == 0 && g_tc.eft_eye_patched == 0);
        }
    }
    /* pass 1: the layer-1 camera's view, camera 0's eye (the eye source is not the view source) */
    {
        float e0[32], e1[32], we[32], wc85[3];
        tc_eft_cam(e0, g_cb0, ea0);
        tc_eft_cam(e1, g_cb1, ea1);
        for (int k = 0; k < 3; k++) wc85[k] = ea1[k] + da[k];
        tc_eft_cam(we, g_cb1, wc85);
        memcpy(we + 20, g_wb + 16, 48);
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_ca0), S_DRAW, S_DRAW, S_CAM(g_cb0), S_DRAW, S_EFTCAM(e0), S_EFT, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_ca1), S_DRAW, S_DRAW, S_CAM(g_cb1), S_DRAW, S_EFTCAM(e1), S_EFT, S_END};
        const TStep w[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_wa), S_DRAW, S_DRAW, S_CAM(g_wb), S_DRAW, S_EFTCAM(we), S_EFT, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.eft[INTERP_EFT_MATCHED] == 1 && g_tc.eft_patched == 1 && g_tc.eft_eye_patched == 1);
    }
    /* ... camera 0 still: the eye keeps its bits (-0.0 included), the view still interpolates */
    {
        float vi[12] = {1, 0, 0, 0, 0, 1, 0, -1, 0, 0, 1, -2}, ci[28], ei[3], e0[32], e1[32], we[32];
        tc_cam(ci, vi, 1.5f);
        interp_view_eye(vi, ei);
        CHECK(ei[0] == 0.0f && signbit(ei[0]) && ei[1] == 1.0f && ei[2] == 2.0f);
        tc_eft_cam(e0, g_cb0, ei);
        tc_eft_cam(e1, g_cb1, ei);
        tc_eft_cam(we, g_cb1, ei);
        memcpy(we + 20, g_wb + 16, 48);
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(ci), S_DRAW, S_DRAW, S_CAM(g_cb0), S_DRAW, S_EFTCAM(e0), S_EFT, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(ci), S_DRAW, S_DRAW, S_CAM(g_cb1), S_DRAW, S_EFTCAM(e1), S_EFT, S_END};
        const TStep w[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(ci), S_DRAW, S_DRAW, S_CAM(g_wb), S_DRAW, S_EFTCAM(we), S_EFT, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.eft[INTERP_EFT_MATCHED] == 1 && g_tc.eft_patched == 1 && g_tc.eft_eye_patched == 0);
    }
    /* its view matched, its eye no camera's: the view only */
    {
        float e0[32], e1[32], we[32];
        const float far[3] = {100.0f, 100.0f, 100.0f};
        tc_eft_cam(e0, g_ca0, far);
        tc_eft_cam(e1, g_ca1, far);
        tc_eft_cam(we, g_ca1, far);
        memcpy(we + 20, g_wa + 16, 48);
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_ca0), S_DRAW, S_EFTCAM(e0), S_EFT, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_ca1), S_DRAW, S_EFTCAM(e1), S_EFT, S_END};
        const TStep w[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_wa), S_DRAW, S_EFTCAM(we), S_EFT, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.eft[INTERP_EFT_EYE_UNMATCHED] == 1 && g_tc.eft_patched == 1 && g_tc.eft_eye_patched == 0);
    }
    /* the camera it copied cut (a render-texture pass): verbatim, view and eye */
    {
        float er0[32], ert[32], eyr0[3], eyrt[3];
        interp_view_eye(g_vr0, eyr0);
        interp_view_eye(g_vrt, eyrt);
        tc_eft_cam(er0, g_cr0, eyr0);
        tc_eft_cam(ert, g_crt, eyrt);
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_RTT, S_CAM(g_cr0), S_DRAW, S_EFTCAM(er0), S_EFT, S_MAIN, S_CAM(g_ca0),
                           S_DRAW, S_DRAW, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_RTT, S_CAM(g_crt), S_DRAW, S_EFTCAM(ert), S_EFT, S_MAIN, S_CAM(g_ca1),
                           S_DRAW, S_DRAW, S_END};
        const TStep w[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_RTT, S_CAM(g_crt), S_DRAW, S_EFTCAM(ert), S_EFT, S_MAIN, S_CAM(g_wa),
                           S_DRAW, S_DRAW, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.eft[INTERP_EFT_MATCHED] == 1 && g_tc.eft_patched == 0 && g_tc.eft_eye_patched == 0);
        CHECK(g_tc.cam[INTERP_CAM_CUT_TELEPORT] == 1 && g_tc.cam_frame_cut == 0);
    }
    /* a camera of no H3D draw (passes 2 / 3: the UI camera): verbatim, STATIC when the previous frame drew it too */
    {
        float ui[32];
        for (int k = 0; k < 32; k++) ui[k] = 0.125f * (float)(k + 3);
        float ui2[32];
        memcpy(ui2, ui, sizeof ui2);
        ui2[0] += 1.0f;
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_ca0), S_DRAW, S_EFTCAM(ui), S_EFT, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_ca1), S_DRAW, S_EFTCAM(ui), S_EFT, S_END};
        const TStep w[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_wa), S_DRAW, S_EFTCAM(ui), S_EFT, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.eft[INTERP_EFT_STATIC] == 1 && g_tc.eft_patched == 0);
        const TStep c2[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_ca1), S_DRAW, S_EFTCAM(ui2), S_EFT, S_END};
        const TStep w2[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_wa), S_DRAW, S_EFTCAM(ui2), S_EFT, S_END};
        TC_PAIR(p, c2, w2);
        CHECK(g_tc.eft[INTERP_EFT_UNMATCHED] == 1);
    }
    interp_reset();
    render_frame_end();
}

/* fragment lights (D6, E5, E6, E8, E14): world-recovered under the pass's camera; unpaired / cut values held at their
   world position; bit-identical ones verbatim */
static void tc_lv(float o[6], const float p[3], const float s[3]) {
    memcpy(o, p, 3 * sizeof(float));
    memcpy(o + 3, s, 3 * sizeof(float));
}
static void test_light_scope(void) {
    tc_fixtures();
    interp_reset();
    render_frame_end();
    const float *va = g_wa + 16;
    InterpFrameInfo fi;
    /* a point light with a spot direction (spot bit clear: E8) and a directional light, fixed in the world, under the
       moving main camera */
    {
        const float wp[3] = {1.0f, 2.0f, 0.5f}, ws[3] = {0.0f, -1.0f, 0.0f}, wd[3] = {0.3f, -1.0f, 0.2f}, z[3] = {0, 0, 0};
        float p0[3], p1[3], s0[3], s1[3], d0[3], d1[3], l00[6], l01[6], l10[6], l11[6], pw[3], sw[3], dw[3], lw0[6], lw1[6];
        tc_xform(g_va0, wp, p0); tc_xform(g_va1, wp, p1);
        tc_dir(g_va0, ws, s0); tc_dir(g_va1, ws, s1);
        tc_dir(g_va0, wd, d0); tc_dir(g_va1, wd, d1);
        CHECK(interp_light_pos(g_va0, p0, g_va1, p1, va, 0.5f, pw) == 0);
        CHECK(interp_light_dir(g_va0, s0, g_va1, s1, va, 0.5f, sw) == 0);
        CHECK(interp_light_dir(g_va0, d0, g_va1, d1, va, 0.5f, dw) == 0);
        tc_lv(l00, p0, s0); tc_lv(l01, p1, s1); tc_lv(l10, d0, z); tc_lv(l11, d1, z);
        tc_lv(lw0, pw, sw); tc_lv(lw1, dw, z);
        const TStep p[] = {S_LIGHTS(2), S_FLPOS(0, 0, l00), S_FLPOS(1, 1, l10), S_NONRM, S_CAM(g_ca0), S_DRAW, S_END};
        const TStep c[] = {S_LIGHTS(2), S_FLPOS(0, 0, l01), S_FLPOS(1, 1, l11), S_NONRM, S_CAM(g_ca1), S_DRAW, S_END};
        const TStep w[] = {S_LIGHTS(2), S_FLPOS(0, 0, lw0), S_FLPOS(1, 1, lw1), S_NONRM, S_CAM(g_wa), S_DRAW, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.light[INTERP_LIGHT_PAIRED] == 2 && g_tc.lit_draws == 1 && g_tc.fl_patched == 1 && g_tc.fl_not_main == 0);
        CHECK(interp_debug_frame_info(0, &fi) && fi.light_groups == 2 && fi.light_values == 2 && fi.lit_draws == 1);
    }
    /* a still camera, a light moving in the world: interpolated (the light scope runs for still passes too) */
    {
        const float w0[3] = {1.0f, 2.0f, 0.5f}, w1[3] = {1.5f, 2.0f, 0.5f}, z[3] = {0, 0, 0};
        float p0[3], p1[3], pw[3], l0[6], l1[6], lw[6];
        tc_xform(g_va1, w0, p0);
        tc_xform(g_va1, w1, p1);
        CHECK(interp_light_pos(g_va1, p0, g_va1, p1, g_va1, 0.5f, pw) == 0);
        tc_lv(l0, p0, z); tc_lv(l1, p1, z); tc_lv(lw, pw, z);
        const TStep p[] = {S_LIGHTS(1), S_FLPOS(0, 0, l0), S_NONRM, S_CAM(g_ca1), S_DRAW, S_END};
        const TStep c[] = {S_LIGHTS(1), S_FLPOS(0, 0, l1), S_NONRM, S_CAM(g_ca1), S_DRAW, S_END};
        const TStep w[] = {S_LIGHTS(1), S_FLPOS(0, 0, lw), S_NONRM, S_CAM(g_ca1), S_DRAW, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.light[INTERP_LIGHT_PAIRED] == 1 && tc_cam_only(g_tc.cam, INTERP_CAM_SAME, 1) && g_tc.fl_patched == 1);
    }
    /* light 0 has two values in the previous pass, one now (count, E14): world-held under the interpolated camera
       while light 1 interpolates; a bit-identical value stays (camera attached, E5); a world-space jump holds (E6) */
    {
        const float wa[3] = {1.0f, 2.0f, 0.5f}, wb[3] = {-1.0f, 1.0f, 2.0f}, wq[3] = {0.5f, 3.0f, -1.0f}, z[3] = {0, 0, 0};
        float x0[3], y0[3], x1[3], xh[3], q0[3], q1[3], qw[3];
        float lx0[6], ly0[6], lx1[6], lxh[6], lq0[6], lq1[6], lqw[6];
        tc_xform(g_va0, wa, x0); tc_xform(g_va0, wb, y0); tc_xform(g_va1, wa, x1);
        tc_xform(g_va0, wq, q0); tc_xform(g_va1, wq, q1);
        CHECK(interp_light_pos(g_va1, x1, g_va1, x1, va, 0.5f, xh) == 0);   /* world-hold */
        CHECK(interp_light_pos(g_va0, q0, g_va1, q1, va, 0.5f, qw) == 0);
        CHECK(memcmp(xh, x1, sizeof xh));   /* never the view-space value riding the interpolated camera */
        tc_lv(lx0, x0, z); tc_lv(ly0, y0, z); tc_lv(lx1, x1, z); tc_lv(lxh, xh, z);
        tc_lv(lq0, q0, z); tc_lv(lq1, q1, z); tc_lv(lqw, qw, z);
        const TStep p[] = {S_LIGHTS(2), S_FLPOS(1, 0, lq0), S_NONRM, S_CAM(g_ca0), S_FLPOS(0, 0, lx0), S_DRAW, S_FLPOS(0, 0, ly0),
                           S_DRAW, S_END};
        const TStep c[] = {S_LIGHTS(2), S_FLPOS(1, 0, lq1), S_NONRM, S_CAM(g_ca1), S_FLPOS(0, 0, lx1), S_DRAW, S_DRAW, S_END};
        const TStep w[] = {S_LIGHTS(2), S_FLPOS(1, 0, lqw), S_NONRM, S_CAM(g_wa), S_FLPOS(0, 0, lxh), S_DRAW, S_DRAW, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.light[INTERP_LIGHT_HOLD_COUNT] == 1 && g_tc.light[INTERP_LIGHT_PAIRED] == 1 && g_tc.fl_patched == 2);
        /* camera attached: the same view-space value in both frames, the camera moving - verbatim */
        const TStep pa[] = {S_LIGHTS(1), S_FLPOS(0, 0, lx0), S_NONRM, S_CAM(g_ca0), S_DRAW, S_END};
        const TStep ca[] = {S_LIGHTS(1), S_FLPOS(0, 0, lx0), S_NONRM, S_CAM(g_ca1), S_DRAW, S_END};
        const TStep wa2[] = {S_LIGHTS(1), S_FLPOS(0, 0, lx0), S_NONRM, S_CAM(g_wa), S_DRAW, S_END};
        TC_PAIR(pa, ca, wa2);
        CHECK(g_tc.light[INTERP_LIGHT_VERBATIM_SAME] == 1 && g_tc.fl_patched == 0);
        /* a 10-unit jump in the world (a respawn): world-hold, not the view-space value */
        const float wj[3] = {11.0f, 2.0f, 0.5f};
        float j1[3], jh[3], lj1[6], ljh[6];
        tc_xform(g_va1, wj, j1);
        CHECK(interp_light_pos(g_va1, j1, g_va1, j1, va, 0.5f, jh) == 0 && memcmp(jh, j1, sizeof jh));
        tc_lv(lj1, j1, z); tc_lv(ljh, jh, z);
        const TStep cj[] = {S_LIGHTS(1), S_FLPOS(0, 0, lj1), S_NONRM, S_CAM(g_ca1), S_DRAW, S_END};
        const TStep wj2[] = {S_LIGHTS(1), S_FLPOS(0, 0, ljh), S_NONRM, S_CAM(g_wa), S_DRAW, S_END};
        const TStep pj[] = {S_LIGHTS(1), S_FLPOS(0, 0, lx0), S_NONRM, S_CAM(g_ca0), S_DRAW, S_END};
        TC_PAIR(pj, cj, wj2);
        CHECK(g_tc.light[INTERP_LIGHT_HOLD_TELEPORT] == 1);
        /* not paired (another count), its value in the previous group bit for bit: verbatim */
        const TStep pu[] = {S_LIGHTS(1), S_NONRM, S_CAM(g_ca0), S_FLPOS(0, 0, ly0), S_DRAW, S_FLPOS(0, 0, lx0), S_DRAW, S_END};
        const TStep cu[] = {S_LIGHTS(1), S_NONRM, S_CAM(g_ca1), S_FLPOS(0, 0, lx0), S_DRAW, S_END};
        const TStep wu[] = {S_LIGHTS(1), S_NONRM, S_CAM(g_wa), S_FLPOS(0, 0, lx0), S_DRAW, S_END};
        TC_PAIR(pu, cu, wu);
        CHECK(g_tc.light[INTERP_LIGHT_UNPAIRED_SAMEVAL] == 1 && g_tc.fl_patched == 0);
        /* two still lights whose order of first appearance flips: paired by ordinal as D6 says (each blends towards the
           other - E7's known risk), and counted as an ordinal swap (its value is another ordinal's previous value) */
        float xy[3], yx[3], lxy[6], lyx[6];
        CHECK(interp_light_pos(g_va1, x0, g_va1, y0, g_va1, 0.5f, xy) == 0);
        CHECK(interp_light_pos(g_va1, y0, g_va1, x0, g_va1, 0.5f, yx) == 0);
        tc_lv(lxy, xy, z); tc_lv(lyx, yx, z);
        const TStep po[] = {S_LIGHTS(1), S_NONRM, S_CAM(g_ca1), S_FLPOS(0, 0, lx0), S_DRAW, S_FLPOS(0, 0, ly0), S_DRAW, S_END};
        const TStep co[] = {S_LIGHTS(1), S_NONRM, S_CAM(g_ca1), S_FLPOS(0, 0, ly0), S_DRAW, S_FLPOS(0, 0, lx0), S_DRAW, S_END};
        const TStep wo[] = {S_LIGHTS(1), S_NONRM, S_CAM(g_ca1), S_FLPOS(0, 0, lxy), S_DRAW, S_FLPOS(0, 0, lyx), S_DRAW, S_END};
        TC_PAIR(po, co, wo);
        CHECK(g_tc.light[INTERP_LIGHT_PAIRED] == 2 && g_tc.light_swap == 2 && g_tc.fl_patched == 2);
        /* a pass whose camera cut (a shot change of a render-texture pass): its lights keep their current values, never
           blended across the cut */
        const float w0r[3] = {-1.0f, 1.5f, 0.5f}, w1r[3] = {-0.5f, 1.5f, 0.5f};
        float r0[3], r1[3], lr0[6], lr1[6];
        tc_xform(g_vr0, w0r, r0);
        tc_xform(g_vrt, w1r, r1);
        tc_lv(lr0, r0, z);
        tc_lv(lr1, r1, z);
        const TStep pc[] = {S_LIGHTS(1), S_FLPOS(0, 0, lr0), S_NONRM, S_RTT, S_CAM(g_cr0), S_DRAW, S_MAIN, S_NOLIGHT, S_CAM(g_ca0),
                            S_DRAW, S_DRAW, S_END};
        const TStep cc[] = {S_LIGHTS(1), S_FLPOS(0, 0, lr1), S_NONRM, S_RTT, S_CAM(g_crt), S_DRAW, S_MAIN, S_NOLIGHT, S_CAM(g_ca1),
                            S_DRAW, S_DRAW, S_END};
        const TStep wc[] = {S_LIGHTS(1), S_FLPOS(0, 0, lr1), S_NONRM, S_RTT, S_CAM(g_crt), S_DRAW, S_MAIN, S_NOLIGHT, S_CAM(g_wa),
                            S_DRAW, S_DRAW, S_END};
        TC_PAIR(pc, cc, wc);
        CHECK(g_tc.light[INTERP_LIGHT_HOLD_NOPASS] == 1 && g_tc.fl_patched == 0 && g_tc.cam[INTERP_CAM_CUT_TELEPORT] == 1);
    }
    /* the light key: per (pass, id) the distinct values; an inactive slot's stale light makes none; one fragment-lighting
       snapshot across a camera write belongs to two passes (two groups, two overrides of one block) */
    {
        const float wa[3] = {1.0f, 2.0f, 0.5f}, wb[3] = {-1.0f, 1.0f, 2.0f}, z[3] = {0, 0, 0};
        float a0[3], a1[3], b0[3], b1[3], aw[3], bw[3], la0[6], la1[6], lb0[6], lb1[6], law[6], lbw[6], s1[6];
        tc_xform(g_va0, wa, a0); tc_xform(g_va1, wa, a1);
        tc_xform(g_vb0, wa, b0); tc_xform(g_vb1, wa, b1);
        CHECK(interp_light_pos(g_va0, a0, g_va1, a1, va, 0.5f, aw) == 0);
        CHECK(interp_light_pos(g_vb0, b0, g_vb1, b1, g_wb + 16, 0.5f, bw) == 0);
        tc_lv(la0, a0, z); tc_lv(la1, a1, z); tc_lv(lb0, b0, z); tc_lv(lb1, b1, z); tc_lv(law, aw, z); tc_lv(lbw, bw, z);
        tc_xform(g_va1, wb, s1);
        memset(s1 + 3, 0, 3 * sizeof(float));
        /* the light is "produced" per pass here (its value under each pass's view), as 0016AAAC does for layer 0 */
        const TStep p[] = {S_LIGHTS(1), S_FLPOS(1, 0, s1), S_NONRM, S_CAM(g_ca0), S_FLPOS(0, 0, la0), S_DRAW, S_CAM(g_cb0),
                           S_FLPOS(0, 0, lb0), S_DRAW, S_END};
        const TStep c[] = {S_LIGHTS(1), S_FLPOS(1, 0, s1), S_NONRM, S_CAM(g_ca1), S_FLPOS(0, 0, la1), S_DRAW, S_CAM(g_cb1),
                           S_FLPOS(0, 0, lb1), S_DRAW, S_END};
        const TStep w[] = {S_LIGHTS(1), S_FLPOS(1, 0, s1), S_NONRM, S_CAM(g_wa), S_FLPOS(0, 0, law), S_DRAW, S_CAM(g_wb),
                           S_FLPOS(0, 0, lbw), S_DRAW, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.light[INTERP_LIGHT_PAIRED] == 2 && g_tc.fl_patched == 2 && g_tc.fl_not_main == 1);
        CHECK(interp_debug_frame_info(0, &fi) && fi.light_groups == 2 && fi.light_values == 2);   /* no group for id 1 */
        /* one snapshot (no light op between the draws), two passes: two groups; each draw its own pass's override */
        const TStep p2[] = {S_LIGHTS(1), S_FLPOS(0, 0, la0), S_NONRM, S_CAM(g_ca0), S_DRAW, S_CAM(g_cb0), S_DRAW, S_END};
        const TStep c2[] = {S_LIGHTS(1), S_FLPOS(0, 0, la1), S_NONRM, S_CAM(g_ca1), S_DRAW, S_CAM(g_cb1), S_DRAW, S_END};
        float bw2[3], lbw2[6];
        CHECK(interp_light_pos(g_vb0, a0, g_vb1, a1, g_wb + 16, 0.5f, bw2) == 0);
        tc_lv(lbw2, bw2, z);
        const TStep w2[] = {S_LIGHTS(1), S_FLPOS(0, 0, law), S_NONRM, S_CAM(g_wa), S_DRAW, S_CAM(g_wb), S_FLPOS(0, 0, lbw2), S_DRAW,
                            S_END};
        TC_PAIR(p2, c2, w2);
        CHECK(g_tc.fl_patched == 2);
        CHECK(interp_debug_frame_info(0, &fi) && fi.light_groups == 2 && fi.light_values == 2);
    }
    /* the other reasons (each world-holds under the moving camera, so a hold "fixed" to the captured value fails):
       point -> directional at the same ordinal, a direction turned around, a producing view that is no rotation (a
       still non-rotation camera), a non-finite value, a near-zero spot direction (kept, the position interpolated) */
    {
        const float wp[3] = {1.0f, 2.0f, 0.5f}, wd[3] = {0.3f, -1.0f, 0.2f}, wdn[3] = {-0.3f, 1.0f, -0.2f}, z[3] = {0, 0, 0};
        float p0[3], d1[3], dh[3], n0[3], n1[3], nh[3], lp0[6], ld1[6], ldh[6], ln0[6], ln1[6], lnh[6];
        tc_xform(g_va0, wp, p0);
        tc_dir(g_va1, wd, d1);
        CHECK(interp_light_dir(g_va1, d1, g_va1, d1, va, 0.5f, dh) == 0 && memcmp(dh, d1, sizeof dh));
        tc_lv(lp0, p0, z); tc_lv(ld1, d1, z); tc_lv(ldh, dh, z);
        const TStep pd[] = {S_LIGHTS(1), S_FLPOS(0, 0, lp0), S_NONRM, S_CAM(g_ca0), S_DRAW, S_END};
        const TStep cd[] = {S_LIGHTS(1), S_FLPOS(0, 1, ld1), S_NONRM, S_CAM(g_ca1), S_DRAW, S_END};
        const TStep wd2[] = {S_LIGHTS(1), S_FLPOS(0, 1, ldh), S_NONRM, S_CAM(g_wa), S_DRAW, S_END};
        TC_PAIR(pd, cd, wd2);
        CHECK(g_tc.light[INTERP_LIGHT_HOLD_DIRFLAG] == 1 && g_tc.fl_patched == 1);
        /* a direction turned around (antipodal: no shortest arc) */
        tc_dir(g_va0, wd, n0);
        tc_dir(g_va1, wdn, n1);
        CHECK(interp_light_dir(g_va0, n0, g_va1, n1, va, 0.5f, nh) == INTERP_CUT_ANTIPODAL);
        CHECK(interp_light_dir(g_va1, n1, g_va1, n1, va, 0.5f, nh) == 0 && memcmp(nh, n1, sizeof nh));
        tc_lv(ln0, n0, z); tc_lv(ln1, n1, z); tc_lv(lnh, nh, z);
        const TStep pn[] = {S_LIGHTS(1), S_FLPOS(0, 1, ln0), S_NONRM, S_CAM(g_ca0), S_DRAW, S_END};
        const TStep cn[] = {S_LIGHTS(1), S_FLPOS(0, 1, ln1), S_NONRM, S_CAM(g_ca1), S_DRAW, S_END};
        const TStep wn[] = {S_LIGHTS(1), S_FLPOS(0, 1, lnh), S_NONRM, S_CAM(g_wa), S_DRAW, S_END};
        TC_PAIR(pn, cn, wn);
        CHECK(g_tc.light[INTERP_LIGHT_HOLD_ANTIPODAL] == 1 && g_tc.fl_patched == 1);
        /* a still camera whose view is no rotation (row 0 scaled): the light math cannot invert it - the current value */
        float vs[12], cs[28], s0[6] = {1, 2, -3, 0, 0, 0}, s1[6] = {1.5f, 2, -3, 0, 0, 0};
        memcpy(vs, g_va1, sizeof vs);
        for (int k = 0; k < 4; k++) vs[k] *= 2.0f;
        tc_cam(cs, vs, 1.5f);
        const TStep ps[] = {S_LIGHTS(1), S_FLPOS(0, 0, s0), S_NONRM, S_CAM(cs), S_DRAW, S_END};
        const TStep cs2[] = {S_LIGHTS(1), S_FLPOS(0, 0, s1), S_NONRM, S_CAM(cs), S_DRAW, S_END};
        TC_PAIR(ps, cs2, NULL);
        CHECK(g_tc.light[INTERP_LIGHT_HOLD_SHEAR] == 1 && g_tc.fl_patched == 0 && tc_cam_only(g_tc.cam, INTERP_CAM_SAME, 1));
        /* a non-finite value: the current one */
        float q0[6] = {1, 2, -3, 0, 0, 0}, q1[6] = {NAN, 2, -3, 0, 0, 0};
        const TStep pq[] = {S_LIGHTS(1), S_FLPOS(0, 0, q0), S_NONRM, S_CAM(g_ca0), S_DRAW, S_END};
        const TStep cq[] = {S_LIGHTS(1), S_FLPOS(0, 0, q1), S_NONRM, S_CAM(g_ca1), S_DRAW, S_END};
        const TStep wq[] = {S_LIGHTS(1), S_FLPOS(0, 0, q1), S_NONRM, S_CAM(g_wa), S_DRAW, S_END};
        TC_PAIR(pq, cq, wq);
        CHECK(g_tc.light[INTERP_LIGHT_HOLD_NONFINITE] == 1 && g_tc.fl_patched == 0);
        /* a near-zero spot direction (no usable direction): kept, while the position interpolates */
        float pp0[3], pp1[3], pw[3], t0[6], t1[6], tw[6];
        tc_xform(g_va0, wp, pp0);
        tc_xform(g_va1, wp, pp1);
        CHECK(interp_light_pos(g_va0, pp0, g_va1, pp1, va, 0.5f, pw) == 0);
        const float sp0[3] = {1e-7f, 0, 0}, sp1[3] = {0, 1e-7f, 0};
        tc_lv(t0, pp0, sp0); tc_lv(t1, pp1, sp1); tc_lv(tw, pw, sp1);
        const TStep pt[] = {S_LIGHTS(1), S_FLPOS(0, 0, t0), S_NONRM, S_CAM(g_ca0), S_DRAW, S_END};
        const TStep ct[] = {S_LIGHTS(1), S_FLPOS(0, 0, t1), S_NONRM, S_CAM(g_ca1), S_DRAW, S_END};
        const TStep wt[] = {S_LIGHTS(1), S_FLPOS(0, 0, tw), S_NONRM, S_CAM(g_wa), S_DRAW, S_END};
        TC_PAIR(pt, ct, wt);
        CHECK(g_tc.light[INTERP_LIGHT_KEEP_DEGENERATE] == 1 && g_tc.fl_patched == 1);
    }
    /* the replay's applied-snapshot cache is keyed by the overrides: one snapshot drawn patched, verbatim (a pass with no
       previous camera: world-hold under its current view is the captured value), patched again */
    {
        const float wa[3] = {1.0f, 2.0f, 0.5f}, z[3] = {0, 0, 0};
        float a0[3], a1[3], aw[3], la0[6], la1[6], law[6];
        tc_xform(g_va0, wa, a0); tc_xform(g_va1, wa, a1);
        CHECK(interp_light_pos(g_va0, a0, g_va1, a1, va, 0.5f, aw) == 0);
        tc_lv(la0, a0, z); tc_lv(la1, a1, z); tc_lv(law, aw, z);
        const TStep p[] = {S_LIGHTS(1), S_FLPOS(0, 0, la0), S_NONRM, S_CAM(g_ca0), S_DRAW, S_DRAW, S_END};
        const TStep c[] = {S_LIGHTS(1), S_FLPOS(0, 0, la1), S_NONRM, S_CAM(g_ca1), S_DRAW, S_RTT, S_CAM(g_cr1), S_DRAW, S_MAIN,
                           S_CAM(g_ca1), S_DRAW, S_END};
        const TStep w[] = {S_LIGHTS(1), S_FLPOS(0, 0, law), S_NONRM, S_CAM(g_wa), S_DRAW, S_RTT, S_FLPOS(0, 0, la1), S_CAM(g_cr1),
                           S_DRAW, S_MAIN, S_FLPOS(0, 0, law), S_CAM(g_wa), S_DRAW, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.fl_patched == 2 && g_tc.light[INTERP_LIGHT_HOLD_NOPASS] == 1 && g_tc.light[INTERP_LIGHT_PAIRED] == 1);
    }
    interp_reset();
    render_frame_end();
}

/* render_replay_draw refuses a malformed patch with its own reason (never a partial patch, never MISSING_RESOURCE) */
static int g_tc_corrupt;
static void tc_patch_hook(int node, InterpPatch *pt) {
    (void)node;
    static const float v[12];
    switch (g_tc_corrupt) {
    case 1: if (pt->nfl) pt->fl[0].id = 9; break;                                      /* a light id past 7 */
    case 2: if (pt->nfl) pt->fl[0].fields = 4; break;                                  /* an unknown field */
    case 3: if (pt->nspan) pt->vsf_key = 0; break;                                     /* spans without a key */
    case 4: pt->nfl = 1; pt->fl_key = 77; pt->fl[0].id = 0; pt->fl[0].fields = INTERP_FL_POS; break;   /* any draw */
    case 5: if (pt->nspan) { pt->span[0].reg = 94; pt->span[0].v = v; } break;         /* past c95 */
    case 6:                                                                            /* two spans over one register */
        if (pt->nspan && pt->nspan < INTERP_PATCH_SPANS) { pt->span[pt->nspan] = pt->span[0]; pt->span[pt->nspan].v = v; pt->nspan++; }
        break;
    default: break;
    }
}
static void test_patch_refused(void) {
    tc_fixtures();
    interp_reset();
    render_frame_end();
    const float wp[3] = {1.0f, 2.0f, 0.5f}, z[3] = {0, 0, 0};
    float p0[3], p1[3], l0[6], l1[6];
    tc_xform(g_va0, wp, p0);
    tc_xform(g_va1, wp, p1);
    tc_lv(l0, p0, z);
    tc_lv(l1, p1, z);
    const TStep p[] = {S_LIGHTS(1), S_FLPOS(0, 0, l0), S_NONRM, S_CAM(g_ca0), S_DRAW, S_GR, S_END};
    const TStep c[] = {S_LIGHTS(1), S_FLPOS(0, 0, l1), S_NONRM, S_CAM(g_ca1), S_DRAW, S_GR, S_END};
    CHECK(tm_frame(g_tm_id++, p) == 1);
    CHECK(tm_frame(g_tm_id++, c) == 1);
    for (int k = 1; k <= 6; k++) {
        InterpPerf a, b;
        InterpFallback why = INTERP_FB_NONE;
        interp_perf_get(&a);
        g_tc_corrupt = k;
        interp_debug_set_patch_hook(tc_patch_hook);
        InterpStatus st = run_b_at(0.5f, &why);
        interp_debug_set_patch_hook(NULL);
        g_tc_corrupt = 0;
        interp_perf_get(&b);
        if (st != INTERP_CANONICAL || why != INTERP_FB_PATCH) fprintf(stderr, "FAIL patch refusal case %d: status %d why %s\n", k, st, interp_fallback_name(why));
        CHECK(st == INTERP_CANONICAL && why == INTERP_FB_PATCH);
        CHECK(b.fallback[INTERP_FB_PATCH] == a.fallback[INTERP_FB_PATCH] + 1);
        CHECK(b.fallback[INTERP_FB_MISSING_RESOURCE] == a.fallback[INTERP_FB_MISSING_RESOURCE]);
        CHECK(no_replay_bound());
        render_frame_end();
    }
    /* untouched: replays */
    InterpFallback why = INTERP_FB_NONE;
    CHECK(run_b_at(0.5f, &why) == INTERP_REPLAYED && why == INTERP_FB_NONE);
    CHECK(strcmp(interp_fallback_name(INTERP_FB_PATCH), "patch-refused") == 0);
    render_frame_end();
    interp_reset();
    render_frame_end();
}

/* C after a paired, patched B (camera, NormMtx, effects eye, lights) is identical to C without B */
static void scen_cam_c(int with_b) {
    static float e0[32], e1[32], l0[6], l1[6];
    float ea0[3], ea1[3], p0[3], p1[3];
    const float wp[3] = {1.0f, 2.0f, 0.5f}, ws[3] = {0.0f, -1.0f, 0.0f};
    tc_fixtures();
    interp_view_eye(g_va0, ea0);
    interp_view_eye(g_va1, ea1);
    tc_eft_cam(e0, g_ca0, ea0);
    tc_eft_cam(e1, g_ca1, ea1);
    tc_xform(g_va0, wp, p0);
    tc_xform(g_va1, wp, p1);
    tc_lv(l0, p0, ws);
    tc_lv(l1, p1, ws);
    const TStep p[] = {S_LIGHTS(1), S_FLPOS(0, 0, l0), S_CAM(g_ca0), S_NRM(g_va0), S_DRAW, S_H3D, S_EFTCAM(e0), S_EFT, S_END};
    const TStep c[] = {S_LIGHTS(1), S_FLPOS(0, 0, l1), S_CAM(g_ca1), S_NRM(g_va1), S_DRAW, S_H3D, S_EFTCAM(e1), S_EFT, S_END};
    CHECK(tm_frame(3910, p) == 1);
    interp_submission_begin(3911);
    tm_body(c);
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    if (with_b) {
        InterpFallback why;
        InterpPerf q0, q1;
        GState b0, b1;
        interp_perf_get(&q0);
        gstate_get(&b0);
        CHECK(run_b_at(0.5f, &why) == INTERP_REPLAYED && interp_last_admit() == INTERP_ADMIT_PAIRED);
        gstate_get(&b1);
        CHECK(gstate_eq(&b0, &b1));
        CHECK(no_replay_bound());
        interp_perf_get(&q1);
        CHECK(q1.cam_draws_patched > q0.cam_draws_patched && q1.fl_patched > q0.fl_patched && q1.nrm_patched > q0.nrm_patched);
        CHECK(q1.eft_eye_patched > q0.eft_eye_patched);
        CHECK(g_live_writes == 0);
    }
    /* C: no render_frame_end, nothing re-emitted - the next draws inherit what canonical left (registers, lights) */
    g_canon_trace = 0;
    g_canon_draws = 0;
    render_set_program_variant(RPROG_H3D_DEFAULT, 0);
    render_draw(RPRIM_STRIP, 0, 4);
    render_set_program(RPROG_EFT);
    render_draw(RPRIM_STRIP, 0, 4);
    render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_disp_top, TOP_W, TOP_H, RFMT_RGBA8, 0, 0);
    render_frame_end();
}
static void test_cam_scope_c(void) {
    DResult r[2];
    diff_run(scen_cam_c, 2, r);
    CHECK(r[1].trace == r[0].trace && r[1].result == r[0].result && r[1].objs == r[0].objs && r[1].draws == r[0].draws);
}

/* the cross-family review of Wave 2E (GPT 6.3 Astra, 2026-12-15): one block per finding */
static void test_scope_review(void) {
    tc_fixtures();
    interp_reset();
    render_frame_end();
    const float *va = g_wa + 16, z[3] = {0, 0, 0};
    InterpFrameInfo fi;
    float a0[12], a1[12];
    tm_mtx(a0, 0.0f, 0.0f, 0.0f, 0.0f);
    tm_mtx(a1, 0.3f, 1.0f, 0.25f, 0.5f);
    /* F1: more cameras with a NormMtx's rotation than a draw keeps candidates for (8): ambiguous, none stored - the
       candidate list grows with the draws, never with draws x cameras */
    {
        static float vk[9][12], ck[9][28];
        TStep p[2 + 2 * 9 + 4], c[2 + 2 * 9 + 4], w[2 + 2 * 9 + 4];
        int n = 0;
        float nm[12];
        for (int k = 0; k < 9; k++) {   /* one rotation (eye - target the same), nine eyes */
            tc_view(vk[k], -3.0f + (float)k, 2.0f, 4.0f, (float)k, 1.0f, 0.0f);
            tc_cam(ck[k], vk[k], 1.2f);
        }
        for (int k = 1; k < 9; k++) CHECK(!memcmp(vk[k], vk[0], 3 * sizeof(float)) && memcmp(vk[k], vk[0], 12 * sizeof(float)));
        memcpy(nm, vk[0], sizeof nm);
        for (int r = 0; r < 3; r++) nm[r * 4 + 3] = 5.0f;
        p[n] = c[n] = w[n] = (TStep)S_NOLIGHT; n++;
        p[n] = c[n] = w[n] = (TStep)S_NONRM; n++;
        for (int k = 0; k < 9; k++) {
            p[n] = c[n] = w[n] = (TStep)S_CAM(ck[k]); n++;
            p[n] = c[n] = w[n] = (TStep)S_DRAW; n++;
        }
        p[n] = (TStep)S_CAM(g_ca0); c[n] = (TStep)S_CAM(g_ca1); w[n] = (TStep)S_CAM(g_wa); n++;
        p[n] = c[n] = w[n] = (TStep)S_NRM(nm); n++;
        p[n] = c[n] = w[n] = (TStep)S_DRAW; n++;
        p[n] = c[n] = w[n] = (TStep)S_END;
        TC_PAIR(p, c, w);
        CHECK(g_tc.nrm[INTERP_NRM_AMBIGUOUS] == 1 && g_tc.nrm[INTERP_NRM_OTHER] == 0 && g_tc.nrm_patched == 0);
        CHECK(interp_debug_frame_info(0, &fi) && fi.cam_instances == 10 && fi.nrm_cands == 0);
    }
    /* F2: a still main view's projection is judged on its own - a mirrored view (no rotation) whose projection turned
       orthographic, and one whose projection became non-finite, are cuts (E13: a model that would interpolate does not) */
    {
        float cm0[28], cm1[28], cn1[28];
        tc_cam(cm0, g_vrm, 1.5f);
        memcpy(cm1, cm0, sizeof cm1);
        cm1[14] = 0.0f;
        cm1[15] = 1.0f;
        const TStep p[] = {S_NOLIGHT, S_NONRM, {TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0}, S_CAM(cm0), S_DRAW, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, {TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1}, S_CAM(cm1), S_DRAW, S_END};
        TC_PAIR(p, c, NULL);
        CHECK(g_tc.cam_frame_cut == 1 && tc_cam_only(g_tc.cam_main, INTERP_CAM_CUT_PROJ, 1));
        memcpy(cn1, g_ca1, sizeof cn1);
        cn1[0] = NAN;
        const TStep p2[] = {S_NOLIGHT, S_NONRM, {TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a0}, S_CAM(g_ca1), S_DRAW, S_END};
        const TStep c2[] = {S_NOLIGHT, S_NONRM, {TS_TAG, TA, TRA, TM_REG, NULL}, {TS_VSF, 0, 0, TM_REG, a1}, S_CAM(cn1), S_DRAW, S_END};
        TC_PAIR(p2, c2, NULL);
        CHECK(g_tc.cam_frame_cut == 1 && tc_cam_only(g_tc.cam_main, INTERP_CAM_CUT_NONFINITE, 1));
    }
    /* F3: a light vector that was zero and is not now (a spot direction, a directional light's direction) has nothing
       to interpolate from: held in world space, never the view-space value riding the interpolated camera */
    {
        const float wp[3] = {1.0f, 2.0f, 0.5f}, ws[3] = {0.0f, -1.0f, 0.0f}, wd[3] = {0.3f, -1.0f, 0.2f};
        float p0[3], p1[3], pw[3], s1[3], sh[3], d1[3], dh[3], l0[6], l1[6], lw[6];
        tc_xform(g_va0, wp, p0);
        tc_xform(g_va1, wp, p1);
        CHECK(interp_light_pos(g_va0, p0, g_va1, p1, va, 0.5f, pw) == 0);
        tc_dir(g_va1, ws, s1);
        CHECK(interp_light_dir(g_va1, s1, g_va1, s1, va, 0.5f, sh) == 0 && memcmp(sh, s1, sizeof sh));
        tc_lv(l0, p0, z); tc_lv(l1, p1, s1); tc_lv(lw, pw, sh);
        const TStep p[] = {S_LIGHTS(1), S_FLPOS(0, 0, l0), S_NONRM, S_CAM(g_ca0), S_DRAW, S_END};
        const TStep c[] = {S_LIGHTS(1), S_FLPOS(0, 0, l1), S_NONRM, S_CAM(g_ca1), S_DRAW, S_END};
        const TStep w[] = {S_LIGHTS(1), S_FLPOS(0, 0, lw), S_NONRM, S_CAM(g_wa), S_DRAW, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.light[INTERP_LIGHT_KEEP_DEGENERATE] == 1 && g_tc.fl_patched == 1);
        tc_dir(g_va1, wd, d1);
        CHECK(interp_light_dir(g_va1, d1, g_va1, d1, va, 0.5f, dh) == 0 && memcmp(dh, d1, sizeof dh));
        float m0[6] = {0, 0, 0, 0, 0, 0}, m1[6], mw[6];
        tc_lv(m1, d1, z); tc_lv(mw, dh, z);
        const TStep pd[] = {S_LIGHTS(1), S_FLPOS(0, 1, m0), S_NONRM, S_CAM(g_ca0), S_DRAW, S_END};
        const TStep cd[] = {S_LIGHTS(1), S_FLPOS(0, 1, m1), S_NONRM, S_CAM(g_ca1), S_DRAW, S_END};
        const TStep wd2[] = {S_LIGHTS(1), S_FLPOS(0, 1, mw), S_NONRM, S_CAM(g_wa), S_DRAW, S_END};
        TC_PAIR(pd, cd, wd2);
        CHECK(g_tc.light[INTERP_LIGHT_KEEP_DEGENERATE] == 1 && g_tc.fl_patched == 1);
    }
    /* F4: a NaN never matches - in a NormMtx (first, and after a component already past the tolerance) and in an effects
       draw's eye: the current values */
    {
        for (int k = 0; k < 2; k++) {
            float n0[12], n1[12];
            memcpy(n0, g_va0, sizeof n0);
            memcpy(n1, g_va1, sizeof n1);
            if (!k) { n0[0] = NAN; n1[0] = NAN; }
            else { n0[0] += 0.5f; n1[0] += 0.5f; n0[1] = NAN; n1[1] = NAN; }
            const TStep p[] = {S_NOLIGHT, S_CAM(g_ca0), S_NRM(n0), S_DRAW, S_END};
            const TStep c[] = {S_NOLIGHT, S_CAM(g_ca1), S_NRM(n1), S_DRAW, S_END};
            const TStep w[] = {S_NOLIGHT, S_CAM(g_wa), S_NRM(n1), S_DRAW, S_END};
            TC_PAIR(p, c, w);
            CHECK(g_tc.nrm[INTERP_NRM_UNMATCHED] == 1 && g_tc.nrm_patched == 0);
        }
        float ea0[3], ea1[3], e0[32], e1[32], we[32];
        interp_view_eye(g_va0, ea0);
        interp_view_eye(g_va1, ea1);
        ea0[0] = NAN;
        ea1[0] = NAN;
        tc_eft_cam(e0, g_ca0, ea0);
        tc_eft_cam(e1, g_ca1, ea1);
        tc_eft_cam(we, g_ca1, ea1);
        memcpy(we + 20, g_wa + 16, 48);
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_ca0), S_DRAW, S_EFTCAM(e0), S_EFT, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_ca1), S_DRAW, S_EFTCAM(e1), S_EFT, S_END};
        const TStep w[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_wa), S_DRAW, S_EFTCAM(we), S_EFT, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.eft[INTERP_EFT_EYE_UNMATCHED] == 1 && g_tc.eft_patched == 1 && g_tc.eft_eye_patched == 0);
    }
    /* F5: a pass whose own camera cut is drawn as the current frame - also the registers that follow another camera: a
       render-texture draw's NormMtx of the moving main camera, and an effects draw's eye of the moving camera 0 */
    {
        const TStep p[] = {S_NOLIGHT, S_RTT, S_CAM(g_cr0), S_NRM(g_va0), S_DRAW, S_MAIN, S_CAM(g_ca0), S_NRM(g_va0), S_DRAW, S_DRAW,
                           S_END};
        const TStep c[] = {S_NOLIGHT, S_RTT, S_CAM(g_crt), S_NRM(g_va1), S_DRAW, S_MAIN, S_CAM(g_ca1), S_NRM(g_va1), S_DRAW, S_DRAW,
                           S_END};
        const TStep w[] = {S_NOLIGHT, S_RTT, S_CAM(g_crt), S_NRM(g_va1), S_DRAW, S_MAIN, S_CAM(g_wa), S_NRM(g_wa + 16), S_DRAW,
                           S_DRAW, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.nrm[INTERP_NRM_OTHER_CUT] == 1 && g_tc.nrm[INTERP_NRM_OWN] == 2 && g_tc.nrm_patched == 2);
        CHECK(g_tc.cam[INTERP_CAM_CUT_TELEPORT] == 1 && g_tc.cam_frame_cut == 0);
        float vbt[12], cbt[28], ea0[3], ea1[3], e0[32], e1[32];
        tc_view(vbt, 2.0f + 4.0f, 1.0f, 5.0f, 4.0f, 0.0f, 0.0f);   /* B0 moved 4 units: a teleport */
        CHECK(interp_view_cut(g_vb0, vbt, NULL, NULL, 0) == INTERP_CUT_TELEPORT);
        tc_cam(cbt, vbt, 1.5f);
        interp_view_eye(g_va0, ea0);
        interp_view_eye(g_va1, ea1);
        tc_eft_cam(e0, g_cb0, ea0);
        tc_eft_cam(e1, cbt, ea1);
        const TStep pe[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_ca0), S_DRAW, S_DRAW, S_CAM(g_cb0), S_DRAW, S_EFTCAM(e0), S_EFT, S_END};
        const TStep ce[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_ca1), S_DRAW, S_DRAW, S_CAM(cbt), S_DRAW, S_EFTCAM(e1), S_EFT, S_END};
        const TStep we[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(g_wa), S_DRAW, S_DRAW, S_CAM(cbt), S_DRAW, S_EFTCAM(e1), S_EFT, S_END};
        TC_PAIR(pe, ce, we);
        CHECK(g_tc.eft[INTERP_EFT_MATCHED] == 1 && g_tc.eft_patched == 0 && g_tc.eft_eye_patched == 0);
        CHECK(g_tc.cam[INTERP_CAM_CUT_TELEPORT] == 1 && g_tc.cam_frame_cut == 0);
    }
    /* F6: scopes that would write the same registers refuse the replay (INTERP_FB_PATCH), never a partial patch: a model
       claim on c90..c92, the registers the camera scope patches */
    {
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_CAM(g_ca0), {TS_TAG, TA, TRA, 90, NULL}, {TS_VSF, 0, 0, 90, a0}, S_DRAW, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_CAM(g_ca1), {TS_TAG, TA, TRA, 90, NULL}, {TS_VSF, 0, 0, 90, a1}, S_DRAW, S_END};
        CHECK(tm_frame(g_tm_id++, p) == 1);
        CHECK(tm_frame(g_tm_id++, c) == 1);
        InterpPerf q0, q1;
        interp_perf_get(&q0);
        InterpFallback why = INTERP_FB_NONE;
        InterpStatus st = run_b_at(0.5f, &why);
        interp_perf_get(&q1);
        if (st != INTERP_CANONICAL || why != INTERP_FB_PATCH)
            fprintf(stderr, "FAIL scope conflict: status %d why %s\n", st, interp_fallback_name(why));
        CHECK(st == INTERP_CANONICAL && why == INTERP_FB_PATCH);
        CHECK(q1.fallback[INTERP_FB_PATCH] == q0.fallback[INTERP_FB_PATCH] + 1);
        CHECK(no_replay_bound());
        render_frame_end();
    }
    /* F7: a NormMtx is "after another program" only while c3..c5 still hold that program's value: rewritten by an H3D
       draw in between, the same value again is a real unmatched one (counted on the main camera) */
    {
        float g[12];
        for (int k = 0; k < 12; k++) g[k] = 0.1f * (float)(k + 1);
        const TStep p[] = {S_NOLIGHT, S_CAM(g_ca0), S_NRM(g), S_GR, S_NRM(g_va0), S_DRAW, S_NRM(g), S_DRAW, S_END};
        const TStep c[] = {S_NOLIGHT, S_CAM(g_ca1), S_NRM(g), S_GR, S_NRM(g_va1), S_DRAW, S_NRM(g), S_DRAW, S_END};
        const TStep w[] = {S_NOLIGHT, S_CAM(g_ca1), S_NRM(g), S_GR, S_CAM(g_wa), S_NRM(g_wa + 16), S_DRAW, S_NRM(g), S_DRAW, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.nrm[INTERP_NRM_UNMATCHED] == 1 && g_tc.nrm[INTERP_NRM_UNMATCHED_AFTER_NONH3D] == 0);
        CHECK(g_tc.nrm[INTERP_NRM_OWN] == 1 && g_tc.nrm_unmatched_main == 1);
    }
    /* F8: one VSF block drawn on two targets (the same current camera, two previous ones): each draw its own target's
       interpolated view - the applied-uniforms cache key names the camera instance. Equal H3D draw counts: the first
       target in draw order is the main one */
    {
        float vq0[12], cq0[28], wq[28];
        tc_view(vq0, 0.3f, 3.1f, 8.1f, 0.0f, 1.0f, 0.0f);
        tc_cam(cq0, vq0, 1.5f);
        tc_cam_want(wq, g_ca1, vq0, g_va1);
        CHECK(memcmp(wq + 16, g_wa + 16, 48));
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_RTT, S_CAM(cq0), S_DRAW, S_MAIN, S_CAM(g_ca0), S_DRAW, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_RTT, S_CAM(g_ca1), S_DRAW, S_MAIN, S_DRAW, S_END};
        const TStep w[] = {S_NOLIGHT, S_NONRM, S_RTT, S_CAM(wq), S_DRAW, S_MAIN, S_CAM(g_wa), S_DRAW, S_END};
        TC_PAIR(p, c, w);
        CHECK(tc_cam_only(g_tc.cam, INTERP_CAM_LERPED, 2) && g_tc.cam_draws_patched == 2);
        CHECK(interp_debug_frame_info(0, &fi) && fi.cam_instances == 2 && fi.cam_targets == 2 && fi.cam_main == 0);
    }
    /* F9: a light id is perm[k] & 7, not the slot k: lights 2 and 5 on slots 0 / 1, then light 5 alone on slot 0 - it
       keeps its pairing; light 2, inactive now, takes no override */
    {
        const float w5[3] = {1.0f, 2.0f, 0.5f}, w2[3] = {-1.0f, 1.0f, 2.0f};
        float q0[3], q1[3], qw[3], r2[3], l50[6], l51[6], l5w[6], l2[6];
        tc_xform(g_va0, w5, q0);
        tc_xform(g_va1, w5, q1);
        CHECK(interp_light_pos(g_va0, q0, g_va1, q1, va, 0.5f, qw) == 0);
        tc_xform(g_va1, w2, r2);
        tc_lv(l50, q0, z); tc_lv(l51, q1, z); tc_lv(l5w, qw, z); tc_lv(l2, r2, z);
        const TStep p[] = {{TS_FLENV, 2, 0x52u, 0, NULL}, S_FLPOS(2, 0, l2), S_FLPOS(5, 0, l50), S_NONRM, S_CAM(g_ca0), S_DRAW, S_END};
        const TStep c[] = {{TS_FLENV, 1, 0x5u, 0, NULL}, S_FLPOS(2, 0, l2), S_FLPOS(5, 0, l51), S_NONRM, S_CAM(g_ca1), S_DRAW, S_END};
        const TStep w[] = {{TS_FLENV, 1, 0x5u, 0, NULL}, S_FLPOS(2, 0, l2), S_FLPOS(5, 0, l5w), S_NONRM, S_CAM(g_wa), S_DRAW, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.light[INTERP_LIGHT_PAIRED] == 1 && g_tc.fl_patched == 1);
        CHECK(interp_debug_frame_info(0, &fi) && fi.light_groups == 1 && fi.light_values == 1);
    }
    /* F10: the eye moves by the eye source's delta from its CAPTURED value (a small offset from the camera's recovered eye
       kept, E9), and an axis the camera does not move keeps its bits (-0.0) */
    {
        const float vk0[12] = {1, 0, 0, -1, 0, 1, 0, -0.0f, 0, 0, 1, -3}, vk1[12] = {1, 0, 0, -2, 0, 1, 0, -0.0f, 0, 0, 1, -3};
        float ck0[28], ck1[28], wk[28], ek0[3], ek1[3], d[3], c85[3], e0[32], e1[32], we[32], wc85[3];
        tc_cam(ck0, vk0, 1.5f);
        tc_cam(ck1, vk1, 1.5f);
        tc_cam_want(wk, ck1, vk0, vk1);
        interp_view_eye(vk0, ek0);
        interp_view_eye(vk1, ek1);
        CHECK(ek1[0] == 2.0f && ek1[1] == 0.0f && !signbit(ek1[1]) && ek1[2] == 3.0f);
        for (int k = 0; k < 3; k++) d[k] = ek0[k] + (ek1[k] - ek0[k]) * 0.5f - ek1[k];
        CHECK(d[0] != 0.0f && d[1] == 0.0f && d[2] == 0.0f);
        c85[0] = 2.0f + 3e-5f;
        c85[1] = -0.0f;
        c85[2] = 3.0f;
        for (int k = 0; k < 3; k++) wc85[k] = d[k] != 0.0f ? c85[k] + d[k] : c85[k];
        CHECK(signbit(wc85[1]) && wc85[0] != ek0[0] + (ek1[0] - ek0[0]) * 0.5f);
        float c85p[3] = {1.0f + 3e-5f, -0.0f, 3.0f};
        tc_eft_cam(e0, ck0, c85p);
        tc_eft_cam(e1, ck1, c85);
        tc_eft_cam(we, ck1, wc85);
        memcpy(we + 20, wk + 16, 48);
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(ck0), S_DRAW, S_EFTCAM(e0), S_EFT, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(ck1), S_DRAW, S_EFTCAM(e1), S_EFT, S_END};
        const TStep w[] = {S_NOLIGHT, S_NONRM, S_EYE0, S_CAM(wk), S_DRAW, S_EFTCAM(we), S_EFT, S_END};
        TC_PAIR(p, c, w);
        CHECK(g_tc.eft[INTERP_EFT_MATCHED] == 1 && g_tc.eft_patched == 1 && g_tc.eft_eye_patched == 1);
        CHECK(g_tc.eft_eye_dev[3] == 1);
    }
    interp_reset();
    render_frame_end();
}

static void prod_steps(const TStep *s) {   /* a producer frame (a bracketed early kick, then its present) drawing the steps */
    uint32_t id = interp_producer_begin((uintptr_t)g_disp_top);
    tm_body(s);
    InterpProducerKick k = prod_kick(1);
    interp_producer_end(id, &k);
    prod_present();
}

/* ALBW_INTERP_PERF_ALPHA: the non-presenting probe replays at its alpha into replay_screen[0] and composites nothing;
   VERIFY's compare runs first; the debug present takes precedence; read from the environment */
static void perf_alpha_child(void) {
    InterpProducerStats s0, s1;
    InterpPerf q0, q1;
    interp_set_enabled(1);
    interp_debug_set_producer_modes(0, 0, "");
    interp_debug_set_present_alpha(0.0f);
    interp_debug_set_perf_alpha(0.5f);
    CHECK(interp_producer_wanted());
    prod_frame(0, 1);   /* (an id gap from the suite's frames: snapped) */
    render_frame_end();
    interp_producer_stats(&s0);
    interp_perf_get(&q0);
    prod_frame(0, 1);
    interp_producer_stats(&s1);
    interp_perf_get(&q1);
    CHECK(s1.perf_replays == s0.perf_replays + 1 && s1.perf_replayed == s0.perf_replayed + 1);
    CHECK(s1.perf_admit[INTERP_ADMIT_PAIRED] == s0.perf_admit[INTERP_ADMIT_PAIRED] + 1);
    CHECK(q1.admit[INTERP_ADMIT_PAIRED] == q0.admit[INTERP_ADMIT_PAIRED] + 1);
    CHECK(q1.admit[INTERP_ADMIT_IDENTITY] == q0.admit[INTERP_ADMIT_IDENTITY]);   /* no alpha 1 probe without VERIFY */
    CHECK(s1.present_replays == s0.present_replays);
    CHECK(interp_present_take() == 0);   /* nothing composited */
    unsigned t = interp_replay_output_tex();
    CHECK(t != 0 && t < MAXN && g_tex[t].replay && tex_content(t) == tex_content(g_scr_tex[0]));   /* replay_screen[0] */
    CHECK(report_has("perf-alpha probe: replays"));
    render_frame_end();
    /* with VERIFY: the alpha 1 compare first, then the probe */
    interp_debug_set_producer_modes(1, 0, NULL);
    interp_producer_stats(&s0);
    interp_perf_get(&q0);
    prod_frame(0, 1);
    interp_producer_stats(&s1);
    interp_perf_get(&q1);
    CHECK(s1.identical == s0.identical + 1 && s1.mismatched == s0.mismatched);
    CHECK(q1.admit[INTERP_ADMIT_IDENTITY] == q0.admit[INTERP_ADMIT_IDENTITY] + 1);
    CHECK(s1.perf_replays == s0.perf_replays + 1 && interp_last_admit() == INTERP_ADMIT_PAIRED);
    CHECK(interp_present_take() == 0);
    render_frame_end();
    interp_debug_set_producer_modes(0, 0, NULL);
    /* the debug present set too: it replays, the probe does not */
    interp_debug_set_present_alpha(0.5f);
    interp_producer_stats(&s0);
    prod_frame(0, 1);
    interp_producer_stats(&s1);
    CHECK(s1.present_replays == s0.present_replays + 1 && s1.perf_replays == s0.perf_replays);
    CHECK(interp_present_take() != 0);
    render_frame_end();
    interp_debug_set_present_alpha(0.0f);
    /* off */
    interp_debug_set_perf_alpha(0.0f);
    interp_producer_stats(&s0);
    prod_frame(0, 1);
    interp_producer_stats(&s1);
    CHECK(s1.perf_replays == s0.perf_replays);
    render_frame_end();
    /* from the environment (needs ALBW_INTERP=1; a number in (0, 1]) */
    static const struct { const char *interp, *alpha; int expect; } env[] = {
        {"1", "0.25", 1}, {NULL, "0.25", 0}, {"1", "2", 0}, {"1", "0.75", 1}};
    for (size_t k = 0; k < sizeof env / sizeof env[0]; k++) {
        if (env[k].interp) setenv("ALBW_INTERP", env[k].interp, 1); else unsetenv("ALBW_INTERP");
        setenv("ALBW_INTERP_PERF_ALPHA", env[k].alpha, 1);
        unsetenv("ALBW_INTERP_ALPHA");
        interp_debug_cfg_reload();
        interp_debug_set_perf_alpha(-1.0f);
        interp_debug_set_present_alpha(-1.0f);
        interp_debug_set_producer_modes(0, 0, NULL);
        if (!env[k].interp) { CHECK(!interp_producer_wanted()); continue; }
        prod_frame(0, 1);
        render_frame_end();
        interp_producer_stats(&s0);
        prod_frame(0, 1);
        interp_producer_stats(&s1);
        CHECK(s1.perf_replays == s0.perf_replays + (uint64_t)env[k].expect);
        render_frame_end();
    }
    /* the probe replays at ITS alpha (review F11): a moving camera at 0.25 and at 0.75, each against canonical frames
       drawn with that alpha's view */
    tc_fixtures();
    interp_debug_set_present_alpha(0.0f);
    interp_debug_set_producer_modes(0, 0, NULL);
    for (int k = 0; k < 2; k++) {
        const float a = k ? 0.75f : 0.25f;
        float wv[28];
        memcpy(wv, g_ca1, 16 * sizeof(float));
        CHECK(interp_view(g_va0, g_va1, a, wv + 16) == 0);
        const TStep p[] = {S_NOLIGHT, S_NONRM, S_CAM(g_ca0), S_DRAW, S_END};
        const TStep c[] = {S_NOLIGHT, S_NONRM, S_CAM(g_ca1), S_DRAW, S_END};
        const TStep w[] = {S_NOLIGHT, S_NONRM, S_CAM(wv), S_DRAW, S_END};
        interp_debug_set_perf_alpha(0.0f);
        prod_steps(w);
        uint64_t want = tex_content(g_scr_tex[0]);
        render_frame_end();
        interp_debug_set_perf_alpha(a);
        prod_steps(p);
        render_frame_end();
        interp_producer_stats(&s0);
        prod_steps(c);
        interp_producer_stats(&s1);
        unsigned t = interp_replay_output_tex();
        CHECK(s1.perf_replayed == s0.perf_replayed + 1 && interp_last_admit() == INTERP_ADMIT_PAIRED);
        if (!(t != 0 && t < MAXN && tex_content(t) == want))
            fprintf(stderr, "FAIL perf-alpha probe at %.2f: not the frame drawn at that alpha\n", (double)a);
        CHECK(t != 0 && t < MAXN && tex_content(t) == want);
        render_frame_end();
    }
    interp_debug_set_perf_alpha(0.0f);
    unsetenv("ALBW_INTERP_PERF_ALPHA");
}
static void test_perf_alpha(void) { run_child(perf_alpha_child); }

/* ================================================================== 32. skinned-palette scope (Phase 1, Wave 2F.2)
 * sdk/h3d.c records a post-write palette tag (render/h3d.h H3D_TAG_PALETTE) right after each bone-palette write of
 * 005683D0 / 00568224. When the kick executes it inside a capture, render/h3d.c reads the skeleton, model, mesh, sub-mesh
 * and inverse binds from game memory - each read range-checked first against the readable game memory - and the frame's
 * skin store (beside the arena) keeps one snapshot per skeleton and one palette record per tag. Synthetic game memory:
 * a block mapped at a low fixed address (game addresses are 32-bit) holding skeletons (header, parents, bone records,
 * world matrices), models, ResModels with their inverse-bind tables and meshes with sub-meshes, laid out as
 * func_00676BF4 / 005683D0 read them. A TS_PAL step writes a palette as 005683D0 computes it (recorded float ops in
 * rec_floats' 16-register chunks), then its packed tag (S2: capture only; the walk ignores palette tags). */
#define TP_MAP 0x00400000u           /* the synthetic game memory block */
#define TP_TAIL 0x00010000u          /* its last 64 KiB: PROT_NONE in the committed-range case (any page size up to 64K) */
static uint8_t *g_tpm;                /* NULL: not mapped (the section is skipped) */
static uint32_t g_tp_top;            /* bump allocator (offset) */
/* sdk/memory.c's committed heap range as the test sets it (render/h3d.c's weak default reports none) */
static uint8_t *g_tp_heap;
static uint32_t g_tp_heap_committed;
int albw_mem_ss_region(int i, uint8_t **base, uint32_t *committed) {
    if (i != 0 || !g_tp_heap) return -1;
    *base = g_tp_heap;
    *committed = g_tp_heap_committed;
    return 0;
}
static void tp_map(void) {
    if (g_tpm) return;
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
    /* below 4 GiB, clear of the other fixtures (0x2000xxxx, 0x30000000.., 0x3C000000, 0x50000000..) */
    static const uintptr_t hints[] = {0x40000000u, 0x58000000u, 0x70000000u, 0x0C000000u};
    for (unsigned k = 0; k < sizeof hints / sizeof hints[0] && !g_tpm; k++) {
        void *p = mmap((void *)hints[k], TP_MAP, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (p == MAP_FAILED) continue;
        if ((uintptr_t)p != hints[k]) { munmap(p, TP_MAP); continue; }   /* an old kernel ignored the flag */
        g_tpm = p;
    }
#ifdef __linux__
    CHECK(g_tpm != NULL);   /* never skipped on Linux (adjudication 2F.2 Codex 8), as h3d_fixture_init */
#endif
    if (!g_tpm) printf("interp_sandbox_test: no fixed low block for the palette-scope game memory: section 32 skipped\n");
}
static uint32_t tp_addr(uint32_t off) { return (uint32_t)(uintptr_t)g_tpm + off; }
static void *tp_ptr(uint32_t a) { return (void *)(uintptr_t)a; }
static void tp_reset(void) {
    memset(g_tpm, 0, g_tp_top);
    g_tp_top = 0x100;   /* game address 0 of the block is never handed out */
    h3d_debug_set_game_range((uintptr_t)g_tpm, (uintptr_t)g_tpm + TP_MAP - TP_TAIL);
    g_tp_heap = NULL;
}
static uint32_t tp_alloc(uint32_t n) {
    uint32_t at = (g_tp_top + 15u) & ~15u;
    if (at + n > TP_MAP - TP_TAIL) { fprintf(stderr, "FAIL: palette fixture out of memory\n"); g_failures++; abort(); }
    g_tp_top = at + n;
    return tp_addr(at);
}
static void tp_w32(uint32_t a, uint32_t v) { memcpy(tp_ptr(a), &v, 4); }
static void tp_w16(uint32_t a, uint16_t v) { memcpy(tp_ptr(a), &v, 2); }
static uint32_t tp_r32(uint32_t a) { uint32_t v; memcpy(&v, tp_ptr(a), 4); return v; }
static void tp_mat(float m[12], float yaw, float tx, float ty, float tz, float sx) {
    tm_mtx(m, yaw, tx, ty, tz);
    for (int r = 0; r < 3; r++) m[r * 4] *= sx;
}
/* a skeleton instance (func_00676BF4): bone b's parent b - 1 (bone 0 the root), world matrices from seed */
static uint32_t tp_skel_at(int nbones, int mode, float seed, uint32_t w_at) {
    uint32_t sk = tp_alloc(0x18), par = tp_alloc(2u * (uint32_t)nbones), rec = tp_alloc(0x40u * (uint32_t)nbones);
    uint32_t w = w_at ? w_at : tp_alloc(0x30u * (uint32_t)nbones);
    *(uint8_t *)tp_ptr(sk + 1) = (uint8_t)mode;
    tp_w32(sk + 4, par);
    tp_w32(sk + 8, (uint32_t)nbones);
    tp_w32(sk + 0xC, rec);
    tp_w32(sk + 0x14, w);
    for (int b = 0; b < nbones; b++) {
        tp_w16(par + 2u * (uint32_t)b, b ? (uint16_t)(b - 1) : 0xFFFFu);
        InterpBoneRec br;
        memset(&br, 0, sizeof br);
        br.flags = mode == 1 ? INTERP_BONEREC_SSC : 0;
        br.s[0] = br.s[1] = br.s[2] = 1.0f;
        tp_mat(br.local, 0.05f * (float)b, 0.0f, 0.5f, 0.0f, 1.0f);
        memcpy(tp_ptr(rec + 0x40u * (uint32_t)b), &br, sizeof br);
        float m[12];
        tp_mat(m, seed + 0.1f * (float)b, (float)b * 0.25f, seed, 0.5f * (float)b, 1.0f + 0.01f * (float)b);
        memcpy(tp_ptr(w + 0x30u * (uint32_t)b), m, sizeof m);
    }
    return sk;
}
static uint32_t tp_skel(int nbones, int mode, float seed) { return tp_skel_at(nbones, mode, seed, 0); }
static uint32_t tp_model(float seed) {   /* a model instance: its world matrix at +0x104 */
    uint32_t m = tp_alloc(0x104 + 48);
    float w[12];
    tp_mat(w, seed, 1.0f, 2.0f, 3.0f, 1.0f);
    memcpy(tp_ptr(m + 0x104), w, sizeof w);
    return m;
}
static uint32_t tp_res(int nbones) {   /* a ResModel: +0x70 its skeleton's bones, 0x64 each, inverse bind at +0x2C */
    uint32_t r = tp_alloc(0x80), tbl = tp_alloc(0x64u * (uint32_t)nbones);
    tp_w32(r + 0x70, tbl);
    for (int b = 0; b < nbones; b++) {
        float m[12];
        tp_mat(m, -0.2f * (float)b, -0.5f * (float)b, -1.0f, 0.25f, 1.0f / (1.0f + 0.01f * (float)b));
        memcpy(tp_ptr(tbl + 0x64u * (uint32_t)b + 0x2C), m, sizeof m);
    }
    return r;
}
typedef struct { uint8_t kind; uint16_t nb; uint16_t bones[20]; } TPSub;
static uint32_t tp_mesh(uint32_t res, int nsub, const TPSub *sub) {   /* a ResMesh: +0x10 sub-meshes (0x34), +0x14 count, +0x2C res */
    uint32_t me = tp_alloc(0x38), sm = tp_alloc(0x34u * (uint32_t)(nsub ? nsub : 1));
    tp_w32(me + 0x10, sm);
    tp_w32(me + 0x14, (uint32_t)nsub);
    tp_w32(me + 0x2C, res);
    for (int s = 0; s < nsub; s++) {
        uint32_t a = sm + 0x34u * (uint32_t)s;
        *(uint8_t *)tp_ptr(a) = sub[s].kind;
        tp_w16(a + 2, sub[s].nb);
        for (int i = 0; i < 20; i++) tp_w16(a + 4 + 2u * (uint32_t)i, sub[s].bones[i]);
    }
    return me;
}
static void tp_mtx34_mul(const float *a, const float *b, float *o) {   /* sdk/h3d.c mtx34_mul, verbatim */
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 4; j++) o[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j];
        o[i * 4 + 3] += a[i * 4 + 3];
    }
}
/* the palette 005683D0 (path 0, sub-mesh idx) / 00568224 (path 1, bone idx) writes, from game memory; returns nb.
   A bone past the skeleton reads zeros here (the game reads whatever lies there) */
static int tp_palette(uint32_t sk, uint32_t mesh, int idx, int path, float *pal, int *kind_out) {
    uint32_t w = tp_r32(sk + 0x14), nbones = tp_r32(sk + 8);
    float z[12] = {0};
#define TP_W(b) ((uint32_t)(b) < nbones ? (const float *)tp_ptr(w + 0x30u * (uint32_t)(b)) : z)
    *kind_out = 0;
    if (path) { memcpy(pal, TP_W(idx), 48); return 1; }
    uint32_t sm = tp_r32(mesh + 0x10) + 0x34u * (uint32_t)idx;
    uint8_t kind = *(const uint8_t *)tp_ptr(sm);
    uint16_t nb;
    memcpy(&nb, tp_ptr(sm + 2), 2);
    *kind_out = kind & 3;
    uint16_t b0;
    memcpy(&b0, tp_ptr(sm + 4), 2);
    if (!(kind & 3)) { memcpy(pal, TP_W(b0), 48); return 1; }
    if (nb > 20) nb = 20;
    uint32_t tbl = tp_r32(tp_r32(mesh + 0x2C) + 0x70);
    for (int i = 0; i < nb; i++) {
        uint16_t b;
        memcpy(&b, tp_ptr(sm + 4 + 2u * (uint32_t)i), 2);
        float wm[12];
        memcpy(wm, TP_W(b), 48);
        if (kind & 1) {
            float ib[12];
            if (b < nbones) memcpy(ib, tp_ptr(tbl + 0x64u * b + 0x2C), 48);
            else memset(ib, 0, sizeof ib);   /* (past the skeleton: the game reads whatever lies there) */
            tp_mtx34_mul(wm, ib, pal + 12 * i);
        } else {
            memcpy(pal + 12 * i, wm, 48);
        }
    }
#undef TP_W
    return nb;
}
/* a palette write and its tag. kind / nb -1: what 005683D0 writes; zero: write zeros (a skeleton the test made unreadable);
   skew: one float of the written palette off by 1 (the skeleton changed between the write and the tag: a stale write);
   nowrite: the tag alone; badver: a tag of another layout version */
typedef struct { uint32_t skel, mesh, model; int idx, path, kind, nb, zero, skew, nowrite, badver; } TPal;
static TPal g_tpal[64];
static float g_tp_last[20 * 12];   /* the floats the last tp_emit wrote */
static void tp_emit(const TPal *t, int start) {
    float pal[20 * 12];
    memset(pal, 0, sizeof pal);
    int kind = 0, nb = t->zero ? (t->nb > 0 ? t->nb : 1) : tp_palette(t->skel, t->mesh, t->idx, t->path, pal, &kind);
    if (t->skew) pal[5] += 1.0f;
    memcpy(g_tp_last, pal, sizeof pal);
    for (int count = t->nowrite ? 0 : 3 * (nb > 20 ? 20 : nb), reg = start, at = 0; count > 0;) {   /* rec_floats' split: <= 16 per op */
        int n = count > 16 ? 16 : count;
        tm_vsf(reg, pal + 4 * at, n);
        reg += n; at += n; count -= n;
    }
    ROp op;
    h3d_pal_tag_pack(&op, start, t->skel, t->mesh, t->model, (unsigned)t->idx, (unsigned)(t->nb >= 0 ? t->nb : nb),
                     (unsigned)(t->kind >= 0 ? t->kind : kind), (unsigned)t->path);
    if (t->badver) op.u.ext.c = (op.u.ext.c & 0x00FFFFFFu) | 2u << 24;
    render_exec_op(&op);
}
static void tp_step(const TStep *s) { tp_emit(&g_tpal[s->model], s->reg); }
#define S_PAL(i, start) {TS_PAL, (i), 0, (start), NULL}
static TPal tp_pal(uint32_t skel, uint32_t mesh, uint32_t model, int idx, int path) {
    TPal t = {skel, mesh, model, idx, path, -1, -1, 0, 0, 0, 0};
    return t;
}
/* a captured frame opened and closed by hand (tm_body's frame around the caller's writes) */
static void tp_begin(void) {
    interp_submission_begin(g_tm_id++);
    render_fill(g_main, sizeof g_main, 0x101010FFu, 32);
    render_fill(g_depth, sizeof g_depth, 0x00FFFFFFu, 32);
    render_set_target((uintptr_t)g_main, RFMT_RGBA8, (uintptr_t)g_depth, RDEPTH_D24S8, TOP_W, TOP_H);
    render_set_viewport(0, 0, TOP_W, TOP_H);
    RFragState *f = render_frag_state();
    f->depth_test = 1; f->depth_func = 1; f->depth_write = 1; f->blend_enable = 0;
    render_frag_dirty();
    render_set_texconfig(0, 0);
    geometry();
}
static int tp_end(void) {
    render_set_program_variant(RPROG_H3D_DEFAULT, 0);
    render_draw(RPRIM_STRIP, 0, 4);
    render_transfer(g_main, TOP_W, TOP_H, RFMT_RGBA8, g_disp_top, TOP_W, TOP_H, RFMT_RGBA8, 0, 0);
    int ok = interp_submission_seal((uintptr_t)g_disp_top);
    render_frame_end();
    return ok;
}
/* one captured frame of steps; 1: sealed eligible */
static int tp_frame(const TStep *s) { return tm_frame(g_tm_id++, s); }
static InterpSkinPalInfo tp_rec(int which, uint32_t i) {
    InterpSkinPalInfo r;
    if (!interp_debug_skin_pal(which, i, &r)) r.status = INTERP_PALCAP_COUNT;   /* (none) */
    return r;
}

static void test_pal_tag_layout(void) {
    ROp op;
    H3dPalTag t;
    h3d_pal_tag_pack(&op, 84, 0x40001230u, 0x40004560u, 0x40007890u, 0xFFFFu, 20, 3, 1);
    CHECK(op.type == ROP_EXT && op.u.ext.kind == H3D_INTERP_TAG && op.flags == (H3D_TAG_PALETTE | H3D_TAG_POST));
    CHECK(op.unit == 84 && op.u.ext.a == 0x40001230u && op.u.ext.b == 0x40004560u);
    CHECK(op.u.ext.c == (0xFFFFu | 20u << 16 | 3u << 21 | 1u << 23 | 1u << 24));
    uint32_t mb;
    memcpy(&mb, &op.u.ext.f[0], 4);
    CHECK(mb == 0x40007890u);
    CHECK(h3d_pal_tag_unpack(&op, &t) == 1);
    CHECK(t.skel == 0x40001230u && t.mesh == 0x40004560u && t.model == 0x40007890u && t.idx == 0xFFFF && t.nb == 20);
    CHECK(t.kind == 3 && t.path == 1 && t.ver == 1 && t.start == 84);
    h3d_pal_tag_pack(&op, 25, 1, 2, 0, 3, 1, 0, 0);
    CHECK(h3d_pal_tag_unpack(&op, &t) == 1 && t.idx == 3 && t.nb == 1 && t.kind == 0 && t.path == 0 && t.model == 0 && t.start == 25);
    /* not a palette tag of this layout: a model tag, a pre-write one, another version */
    ROp m;
    tm_tag_op(&m, TA, TRA, TM_REG);
    CHECK(h3d_pal_tag_unpack(&m, &t) == 0);
    ROp pre = op;
    pre.flags = H3D_TAG_PALETTE;
    CHECK(h3d_pal_tag_unpack(&pre, &t) == 0);
    ROp v2 = op;
    v2.u.ext.c = (v2.u.ext.c & 0x00FFFFFFu) | 2u << 24;
    CHECK(h3d_pal_tag_unpack(&v2, &t) == 0);
    /* equal tags share one op-pool entry */
    RStats s0 = render_stats();
    uint32_t words[8];
    h3d_pal_tag_pack(&op, 40, 0x40001230u, 0x40004560u, 0x40007890u, 5, 6, 1, 0);
    for (int i = 0; i < 4; i++) CHECK(render_rec(words + 2 * i, &op) == words + 2 * i + 2);
    RStats s1 = render_stats();
    CHECK(s1.ops_pooled <= s0.ops_pooled + 1);
}

/* a skeleton with a smooth palette written, tagged and drawn (or the same without the tags) */
static void scen_pal_inert(int tags) {
    tp_reset();
    uint32_t sk = tp_skel(8, 0, 0.3f), res = tp_res(8), md = tp_model(0.2f);
    TPSub sub[1] = {{1, 6, {0, 1, 2, 3, 4, 5}}};
    uint32_t me = tp_mesh(res, 1, sub);
    g_tpal[0] = tp_pal(sk, me, md, 0, 0);
    g_tpal[1] = tp_pal(sk, me, md, 3, 1);
    float pal[20 * 12];
    int kind = 0, nb = tp_palette(sk, me, 0, 0, pal, &kind);
    float b3[12];
    memcpy(b3, tp_ptr(tp_r32(sk + 0x14) + 3 * 0x30), 48);
    const TStep with[] = {S_PAL(0, 25), S_DRAW, S_H3D, S_PAL(1, 25), S_DRAW, S_END};
    const TStep without[] = {{TS_VSF, 0, 16, 25, pal}, {TS_VSF, 0, 2, 41, pal + 64}, S_DRAW, S_H3D, {TS_VSF, 0, 0, 25, b3},
                             S_DRAW, S_END};
    CHECK(nb == 6 && kind == 1);
    interp_set_enabled(tags >= 2);   /* 2: inside a capture too */
    if (tags >= 2) interp_submission_begin(3990);
    tm_body(tags ? with : without);
    if (tags >= 2) {
        InterpFrameInfo fi;
        CHECK(interp_debug_frame_info(2, &fi) && fi.pal_records == 2 && fi.skels == 1);
        CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    }
    render_frame_end();
}
static void test_pal_tags_inert(void) {
    DResult r[3];
    diff_run(scen_pal_inert, 3, r);
    diff_same(r, 3, "palette scope: tag ops are inert");
}

static void test_pal_capture_kinds(void) {
    tp_reset();
    uint32_t ska = tp_skel(24, 0, 0.1f), skb = tp_skel(6, 1, -0.4f), resa = tp_res(24), resb = tp_res(6);
    uint32_t ma = tp_model(0.5f), mb = tp_model(-0.5f);
    TPSub sa[6] = {{0, 5, {3, 9, 9, 9, 9}},
                   {1, 6, {0, 1, 2, 3, 4, 5}},
                   {2, 6, {6, 7, 8, 9, 10, 11}},
                   {3, 20, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19}},
                   {1, 1, {23}},
                   {5, 22, {4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23}}};   /* kind 1 (byte 5), 22 capped */
    TPSub sb[1] = {{1, 6, {5, 4, 3, 2, 1, 0}}};
    uint32_t mea = tp_mesh(resa, 6, sa), meb = tp_mesh(resb, 1, sb);
    for (int i = 0; i < 6; i++) g_tpal[i] = tp_pal(ska, mea, ma, i, 0);
    g_tpal[6] = tp_pal(ska, mea, ma, 7, 1);   /* 00568224: the cull bone 7 */
    g_tpal[7] = tp_pal(skb, meb, mb, 0, 0);
    static const int want_nb[8] = {1, 6, 6, 20, 1, 20, 1, 6}, want_kind[8] = {0, 1, 2, 3, 1, 1, 0, 1};
    const TStep st[] = {S_PAL(0, 25), S_DRAW, S_PAL(1, 25), S_DRAW, S_PAL(2, 25), S_DRAW, S_PAL(3, 25), S_DRAW,
                        S_PAL(4, 25), S_PAL(5, 25), S_DRAW, S_PAL(6, 25), S_DRAW, S_PAL(7, 40), S_DRAW, S_END};
    InterpPerf q0, q1;
    interp_perf_get(&q0);
    /* inside the capture: each record's tag_off names its tag op, the frame's last op when the handler ran */
    interp_submission_begin(g_tm_id++);
    tm_body(st);
    {
        InterpFrameInfo fb;
        CHECK(interp_debug_frame_info(2, &fb) && fb.pal_records == 8 && fb.skels == 2);
        uint32_t last = 0;
        for (uint32_t i = 0; i < 8; i++) {
            InterpSkinPalInfo r = tp_rec(2, i);
            CHECK(r.tag_off > last);
            last = r.tag_off;
            const uint8_t *ar = interp_cap_arena();
            ROp op;
            memset(&op, 0, sizeof op);
            if (ar && r.tag_off) memcpy(&op, ar + r.tag_off, offsetof(ROp, u) + sizeof op.u.ext);
            H3dPalTag t;
            CHECK(h3d_pal_tag_unpack(&op, &t) == 1 && t.skel == g_tpal[i].skel && t.idx == (uint16_t)g_tpal[i].idx);
        }
    }
    CHECK(interp_submission_seal((uintptr_t)g_disp_top) == 1);
    render_frame_end();
    interp_perf_get(&q1);
    CHECK(q1.skel_caps == q0.skel_caps + 2 && q1.pal_caps == q0.pal_caps + 8);
    InterpFrameInfo fi;
    CHECK(interp_debug_frame_info(0, &fi) && fi.pal_records == 8 && fi.skels == 2 && fi.skin_bytes > 0);
    /* the snapshots: by value, as game memory held them */
    InterpSkinSkelInfo a, b;
    CHECK(interp_debug_skin_skel(0, 0, &a) && interp_debug_skin_skel(0, 1, &b));
    CHECK(a.skel == ska && a.nbones == 24 && a.mode == 0 && a.model == ma && a.res == resa && a.flags == 0);
    CHECK(b.skel == skb && b.nbones == 6 && b.mode == 1 && b.model == mb && b.res == resb && b.flags == 0);
    CHECK(a.w && !memcmp(a.w, tp_ptr(tp_r32(ska + 0x14)), 24 * 48));
    CHECK(a.rec && !memcmp(a.rec, tp_ptr(tp_r32(ska + 0xC)), 24 * 0x40));
    CHECK(a.parent && !memcmp(a.parent, tp_ptr(tp_r32(ska + 4)), 24 * 2));
    CHECK(a.model_mtx && !memcmp(a.model_mtx, tp_ptr(ma + 0x104), 48));
    CHECK(b.w && !memcmp(b.w, tp_ptr(tp_r32(skb + 0x14)), 6 * 48) && b.model_mtx && !memcmp(b.model_mtx, tp_ptr(mb + 0x104), 48));
    /* the records: one per tag, the bones / inverse binds 005683D0 used; rebuilding the palette from the snapshot gives
       exactly the floats written (the walk's validation, S3) */
    for (uint32_t i = 0; i < 8; i++) {
        InterpSkinPalInfo r = tp_rec(0, i);
        const TPal *t = &g_tpal[i];
        CHECK(r.status == INTERP_PALCAP_OK && r.skel_ix == (i == 7 ? 1 : 0) && r.skel == t->skel && r.mesh == t->mesh);
        CHECK(r.model == t->model && r.res == (i == 7 ? resb : resa) && r.path == t->path && r.idx == t->idx);
        CHECK(r.nb == want_nb[i] && r.kind == want_kind[i] && r.start == (i == 7 ? 40 : 25));
        CHECK(r.bones != NULL);
        if (!r.bones) continue;
        uint32_t tbl = tp_r32((i == 7 ? resb : resa) + 0x70);
        const TPSub *ss = i == 7 ? &sb[0] : i == 6 ? NULL : &sa[i];
        for (int k = 0; k < r.nb; k++) {
            uint16_t want = ss ? ss->bones[k] : 7;
            CHECK(r.bones[k] == want);
            if (r.kind & 1) CHECK(r.inv_bind && !memcmp(r.inv_bind + 12 * k, tp_ptr(tbl + 0x64u * want + 0x2C), 48));
        }
        if (!(r.kind & 1)) CHECK(r.inv_bind == NULL);
        const InterpSkinSkelInfo *sn = r.skel_ix == 1 ? &b : &a;
        float re[20 * 12], ref[20 * 12];
        int kind = 0;
        CHECK(tp_palette(t->skel, t->mesh, t->idx, t->path, ref, &kind) == r.nb);
        CHECK(interp_skin_palette(r.kind, r.nb, r.bones, r.inv_bind, sn->w, sn->nbones, re) == r.nb);
        CHECK(!memcmp(re, ref, (size_t)r.nb * 48));
    }
    /* by value: game memory changing after the capture does not reach the snapshot */
    if (a.w) {
        float before[12];
        memcpy(before, a.w, 48);
        float *gw = tp_ptr(tp_r32(ska + 0x14));
        gw[3] += 1.0f;
        CHECK(!memcmp(a.w, before, 48));
        gw[3] -= 1.0f;
    }
    /* the next submission snapshots again, once per skeleton */
    CHECK(tp_frame(st) == 1);
    CHECK(interp_debug_frame_info(0, &fi) && fi.pal_records == 8 && fi.skels == 2);
    /* a tag outside any capture records nothing */
    tm_canonical(st);
    CHECK(interp_debug_frame_info(0, &fi) && fi.pal_records == 8);
}

static void test_pal_bounds(void) {
    tp_reset();
    uint32_t sk = tp_skel(4, 0, 0.0f), res = tp_res(8), md = tp_model(0.0f);
    TPSub sub[2] = {{1, 2, {0, 7}}, {1, 2, {0, 1}}};
    uint32_t me = tp_mesh(res, 2, sub);
    /* a skeleton header of garbage, one with garbage pointers, a bad address, bone counts 0 / 2000, mode 3 */
    uint32_t bad = tp_alloc(0x18);
    for (int k = 0; k < 6; k++) tp_w32(bad + 4u * (uint32_t)k, 0xDEADBEEFu);
    uint32_t badp = tp_alloc(0x18);
    for (int k = 0; k < 6; k++) tp_w32(badp + 4u * (uint32_t)k, 0xDEADBEEFu);
    *(uint8_t *)tp_ptr(badp + 1) = 0;
    tp_w32(badp + 8, 4);
    uint32_t nb0 = tp_skel(4, 0, 0.0f), nb2k = tp_skel(4, 0, 0.0f), m3 = tp_skel(4, 0, 0.0f);
    tp_w32(nb0 + 8, 0);
    tp_w32(nb2k + 8, 2000);
    *(uint8_t *)tp_ptr(m3 + 1) = 3;
    /* the mesh side: outside the range, a sub-mesh index past its count, a garbage sub-mesh table, a garbage
       inverse-bind table, a non-finite inverse bind */
    uint32_t me_badsub = tp_mesh(res, 1, sub);
    tp_w32(me_badsub + 0x10, 0xDEADBEE0u);
    uint32_t res_bad = tp_alloc(0x80);
    tp_w32(res_bad + 0x70, 0xDEADBEE0u);
    uint32_t me_badres = tp_mesh(res_bad, 2, sub);
    uint32_t res_nan = tp_res(8);
    float nanv = NAN;
    memcpy(tp_ptr(tp_r32(res_nan + 0x70) + 0x64u * 1 + 0x2C + 4 * 5), &nanv, 4);
    uint32_t me_nan = tp_mesh(res_nan, 2, sub);
    int n = 0;
    struct { TPal t; InterpPalCap want; int snap; } c[32];
#define TPC(skel_, mesh_, model_, idx_, path_, kind_, nb_, zero_, want_, snap_) \
    do { c[n].t = (TPal){(skel_), (mesh_), (model_), (idx_), (path_), (kind_), (nb_), (zero_), 0, 0, 0}; c[n].want = (want_); c[n].snap = (snap_); n++; } while (0)
    TPC(bad, me, md, 1, 0, 1, 2, 1, INTERP_PALCAP_BOUNDS, 0);
    TPC(badp, me, md, 1, 0, 1, 2, 1, INTERP_PALCAP_BOUNDS, 0);
    TPC(0xDEADBEE0u, me, md, 1, 0, 1, 2, 1, INTERP_PALCAP_BOUNDS, 0);
    TPC(nb0, me, md, 1, 0, 1, 2, 1, INTERP_PALCAP_BOUNDS, 0);
    TPC(nb2k, me, md, 1, 0, 1, 2, 1, INTERP_PALCAP_BOUNDS, 0);
    TPC(m3, me, md, 1, 0, 1, 2, 1, INTERP_PALCAP_BOUNDS, 0);
    TPC(sk, me, 0xDEADBEE0u, 1, 0, 1, 2, 1, INTERP_PALCAP_BOUNDS, 0);           /* the model outside */
    TPC(sk, 0x00001000u, md, 1, 0, 1, 2, 1, INTERP_PALCAP_BOUNDS, 1);           /* the mesh outside: skeleton fine */
    TPC(sk, me, md, 2, 0, 1, 2, 1, INTERP_PALCAP_BOUNDS, 1);                    /* sub-mesh 2 of 2 */
    TPC(sk, me_badsub, md, 0, 0, 1, 2, 1, INTERP_PALCAP_BOUNDS, 1);
    TPC(sk, me_badres, md, 1, 0, 1, 2, 1, INTERP_PALCAP_BOUNDS, 1);             /* the inverse-bind table */
    TPC(sk, me_nan, md, 1, 0, -1, -1, 0, INTERP_PALCAP_BOUNDS, 1);              /* a NaN inverse bind */
    TPC(sk, me, md, 1, 0, 2, -1, 0, INTERP_PALCAP_KIND, 1);                     /* the tag says rigid, the sub-mesh smooth */
    TPC(sk, me, md, 1, 0, -1, 3, 0, INTERP_PALCAP_KIND, 1);                     /* ... 3 matrices, the sub-mesh 2 */
    TPC(sk, me, md, 0, 0, -1, -1, 0, INTERP_PALCAP_BONE_RANGE, 1);              /* bones [0, 7] of 4 */
    TPC(sk, me, md, 0xFFFF, 1, -1, -1, 0, INTERP_PALCAP_BONE_RANGE, 1);         /* 00568224's cull bone 0xFFFF */
    TPC(sk, me, md, 1, 0, -1, -1, 0, INTERP_PALCAP_OK, 1);                      /* and a good one */
    TPC(sk, me, md, 1, 0, -1, 21, 1, INTERP_PALCAP_BOUNDS, 0);                  /* a malformed tag: 21 matrices */
    TStep st[40];
    int k = 0;
    for (int i = 0; i < n; i++) {
        g_tpal[i] = c[i].t;
        st[k++] = (TStep)S_PAL(i, 25);
    }
    st[k++] = (TStep)S_DRAW;
    st[k] = (TStep)S_END;
    CHECK(tp_frame(st) == 1);   /* no fault; the frame stays eligible */
    InterpFrameInfo fi;
    CHECK(interp_debug_frame_info(0, &fi) && fi.pal_records == (uint32_t)n && fi.skels == 1);
    for (int i = 0; i < n; i++) {
        InterpSkinPalInfo r = tp_rec(0, (uint32_t)i);
        if (r.status != c[i].want || (r.skel_ix >= 0) != c[i].snap)
            fprintf(stderr, "  pal_bounds case %d: status %s skel %d (want %s, snapshot %d)\n", i, interp_palcap_name(r.status),
                    r.skel_ix, interp_palcap_name(c[i].want), c[i].snap);
        CHECK(r.status == c[i].want && (r.skel_ix >= 0) == c[i].snap);
        if (r.status != INTERP_PALCAP_OK) CHECK(r.bones == NULL && r.inv_bind == NULL);
    }
    /* [A1] the readable range is the COMMITTED heap (albw_mem_ss_region), not a reservation: a skeleton whose world
       matrices end exactly at the committed end is read; one bone more would cross into the PROT_NONE tail: refused,
       no fault */
    tp_reset();
    h3d_debug_set_game_range(0, 0);
    g_tp_heap = g_tpm;
    g_tp_heap_committed = TP_MAP - TP_TAIL;
    CHECK(mprotect(g_tpm + TP_MAP - TP_TAIL, TP_TAIL, PROT_NONE) == 0);
    const int N = 5;
    uint32_t wend = tp_addr(TP_MAP - TP_TAIL - 0x30u * (uint32_t)N);
    uint32_t ske = tp_skel_at(N, 0, 0.2f, wend), res2 = tp_res(N);
    TPSub s1[1] = {{2, 2, {0, 4}}};
    uint32_t me2 = tp_mesh(res2, 1, s1);
    g_tpal[0] = tp_pal(ske, me2, 0, 0, 0);
    g_tpal[1] = tp_pal(ske, me2, 0, 0, 0);
    g_tpal[1].zero = 1;
    g_tpal[1].kind = 2;
    g_tpal[1].nb = 2;
    const TStep sa[] = {S_PAL(0, 25), S_DRAW, S_END};
    CHECK(tp_frame(sa) == 1);
    CHECK(tp_rec(0, 0).status == INTERP_PALCAP_OK);
    tp_w32(ske + 8, (uint32_t)N + 1);   /* W would cross into the tail */
    const TStep sb2[] = {S_PAL(1, 25), S_DRAW, S_END};
    CHECK(tp_frame(sb2) == 1);
    CHECK(tp_rec(0, 0).status == INTERP_PALCAP_BOUNDS && tp_rec(0, 0).skel_ix < 0);
    CHECK(interp_debug_frame_info(0, &fi) && fi.skels == 0);
    /* ... and without any range (the render tests' weak default, a game without its memory): nothing is read */
    g_tp_heap = NULL;
    tp_w32(ske + 8, (uint32_t)N);
    CHECK(tp_frame(sa) == 1);
    CHECK(tp_rec(0, 0).status == INTERP_PALCAP_BOUNDS && tp_rec(0, 0).skel_ix < 0);
    CHECK(mprotect(g_tpm + TP_MAP - TP_TAIL, TP_TAIL, PROT_READ | PROT_WRITE) == 0);
    tp_reset();
#undef TPC
}

/* fill the building frame's arena with ordinary float writes until it holds about `target` bytes */
static void tp_fill_arena(size_t target) {
    static float v[64];
    InterpFrameInfo fb;
    for (int i = 0; interp_debug_frame_info(2, &fb) && fb.arena_bytes < target; i++) {
        v[0] = (float)i;
        tm_vsf(8, v, 16);
    }
}
static void pal_budget_child(void) {
    /* a 4 MiB arena (ALBW_INTERP_ARENA_MB=4): the skin store gets 512 KiB of its own; skin data before or after a large
       ordinary capture never makes the frame overflow */
    setenv("ALBW_INTERP", "1", 1);
    setenv("ALBW_INTERP_ARENA_MB", "4", 1);
    interp_debug_cfg_reload();
    interp_set_enabled(1);
    tp_reset();
    uint32_t big[5];
    TPSub sub[1] = {{2, 1, {1023}}};
    uint32_t res = tp_res(1);
    uint32_t me = tp_mesh(res, 1, sub);
    for (int i = 0; i < 5; i++) {
        big[i] = tp_skel(1024, 0, (float)i);
        g_tpal[i] = tp_pal(big[i], me, 0, 0, 0);
    }
    const TStep skin[] = {S_PAL(0, 25), S_PAL(1, 25), S_PAL(2, 25), S_PAL(3, 25), S_PAL(4, 25), S_DRAW, S_END};
    for (int order = 0; order < 2; order++) {
        tp_begin();
        if (order) tp_fill_arena((size_t)3800 << 10);
        tm_steps(skin);
        if (!order) tp_fill_arena((size_t)3800 << 10);
        int ok = tp_end();
        InterpFrameInfo fi;
        CHECK(interp_debug_frame_info(0, &fi));
        if (!ok) fprintf(stderr, "  pal_budget order %d: not eligible (%s), arena %zu\n", order, interp_fallback_name(fi.why), fi.arena_bytes);
        CHECK(ok == 1 && fi.why != INTERP_FB_OVERFLOW);
        CHECK(fi.arena_bytes >= ((size_t)3800 << 10) && fi.arena_bytes <= ((size_t)4 << 20));
        CHECK(fi.skels == 4 && fi.pal_records == 5 && fi.skin_bytes <= ((size_t)512 << 10));
        for (uint32_t i = 0; i < 5; i++) {
            InterpSkinPalInfo r = tp_rec(0, i);
            CHECK(r.status == (i < 4 ? INTERP_PALCAP_OK : INTERP_PALCAP_BUDGET) && (r.skel_ix >= 0) == (i < 4));
        }
    }
}
static void test_pal_budget(void) {
    tp_reset();
    /* 513 skeletons: the 513th refused (BUDGET, no snapshot), the frame still eligible */
    TPSub sub[1] = {{0, 1, {0}}};
    uint32_t res = tp_res(1), me = tp_mesh(res, 1, sub);
    static TPal many[513];
    for (int i = 0; i < 513; i++) many[i] = tp_pal(tp_skel(1, 0, (float)i * 0.01f), me, 0, 0, 0);
    InterpPerf q0, q1;
    interp_perf_get(&q0);
    tp_begin();
    for (int i = 0; i < 513; i++) tp_emit(&many[i], 25);
    CHECK(tp_end() == 1);
    interp_perf_get(&q1);
    InterpFrameInfo fi;
    CHECK(interp_debug_frame_info(0, &fi) && fi.skels == INTERP_SKIN_MAX_SKELS && fi.pal_records == 513);
    CHECK(tp_rec(0, 511).status == INTERP_PALCAP_OK && tp_rec(0, 512).status == INTERP_PALCAP_BUDGET && tp_rec(0, 512).skel_ix < 0);
    CHECK(q1.skel_caps == q0.skel_caps + 512 && q1.pal_refused[INTERP_PALCAP_BUDGET] == q0.pal_refused[INTERP_PALCAP_BUDGET] + 1);
    /* the record array's cap: tags past it are only counted (no record, no claim later) */
    tp_reset();
    uint32_t sk = tp_skel(2, 0, 0.0f);
    res = tp_res(2);
    me = tp_mesh(res, 1, sub);
    TPal one = tp_pal(sk, me, 0, 0, 0);
    interp_perf_get(&q0);
    tp_begin();
    for (unsigned i = 0; i < INTERP_SKIN_MAX_RECS + 1; i++) tp_emit(&one, 25);
    CHECK(tp_end() == 1);
    interp_perf_get(&q1);
    CHECK(interp_debug_frame_info(0, &fi) && fi.pal_records == INTERP_SKIN_MAX_RECS && fi.skels == 1);
    CHECK(q1.pal_budget_dropped == q0.pal_budget_dropped + 1);
    run_child(pal_budget_child);
}

static void test_pal_identity_multi(void) {
    tp_reset();
    uint32_t sk = tp_skel(4, 0, 0.0f), r1 = tp_res(4), r2 = tp_res(4), ma = tp_model(0.3f), mb = tp_model(-0.3f);
    TPSub sub[1] = {{1, 2, {0, 1}}};
    uint32_t m1 = tp_mesh(r1, 1, sub), m2 = tp_mesh(r2, 1, sub);
    g_tpal[0] = tp_pal(sk, m1, ma, 0, 0);
    g_tpal[1] = tp_pal(sk, m1, mb, 0, 0);
    g_tpal[2] = tp_pal(sk, m2, ma, 0, 0);
    g_tpal[3] = tp_pal(sk, m1, 0, 0, 0);
    struct { int a, b; unsigned flags; uint32_t model; } cs[] = {
        {0, 1, INTERP_SKEL_MODEL_MULTI, 0}, {1, 0, INTERP_SKEL_MODEL_MULTI, 0},   /* two models: either order */
        {0, 2, INTERP_SKEL_RES_MULTI, 0}, {2, 0, INTERP_SKEL_RES_MULTI, 0},       /* two ResModels: either order */
        {3, 0, 0, 1}, {0, 3, 0, 1},   /* an unknown model and a known one: the known one, no flag */
    };
    for (unsigned i = 0; i < sizeof cs / sizeof cs[0]; i++) {
        InterpPerf q0, q1;
        interp_perf_get(&q0);
        const TStep st[] = {S_PAL(cs[i].a, 25), S_DRAW, S_PAL(cs[i].b, 25), S_DRAW, S_PAL(cs[i].a, 25), S_DRAW, S_END};
        CHECK(tp_frame(st) == 1);
        interp_perf_get(&q1);
        InterpSkinSkelInfo s;
        InterpFrameInfo fi;
        CHECK(interp_debug_frame_info(0, &fi) && fi.skels == 1 && fi.pal_records == 3);
        CHECK(interp_debug_skin_skel(0, 0, &s));
        if (s.flags != cs[i].flags) fprintf(stderr, "  pal_identity case %u: flags %u (want %u)\n", i, s.flags, cs[i].flags);
        CHECK(s.flags == cs[i].flags);
        CHECK(q1.skin_model_multi - q0.skin_model_multi == (uint64_t)((cs[i].flags & INTERP_SKEL_MODEL_MULTI) != 0));
        CHECK(q1.skin_res_multi - q0.skin_res_multi == (uint64_t)((cs[i].flags & INTERP_SKEL_RES_MULTI) != 0));
        if (cs[i].model) CHECK(s.model == ma && s.model_mtx && !memcmp(s.model_mtx, tp_ptr(ma + 0x104), 48));
        for (uint32_t k = 0; k < 3; k++) CHECK(tp_rec(0, k).status == INTERP_PALCAP_OK && tp_rec(0, k).skel_ix == 0);
    }
}

static void pal_kill_switch_child(void) {
    setenv("ALBW_INTERP", "1", 1);
    setenv("ALBW_INTERP_SKIN", "0", 1);
    interp_debug_cfg_reload();
    CHECK(interp_tags_wanted() == 1 && interp_skin_tags_wanted() == 0 && interp_skin_wanted() == 0);
    tp_reset();
    uint32_t sk = tp_skel(4, 0, 0.0f), res = tp_res(4);
    TPSub sub[1] = {{1, 2, {0, 1}}};
    g_tpal[0] = tp_pal(sk, tp_mesh(res, 1, sub), 0, 0, 0);
    const TStep st[] = {S_PAL(0, 25), S_DRAW, S_END};
    InterpFrameInfo fi;
    CHECK(tp_frame(st) == 1);   /* (a tag in the stream anyway: the handler records nothing) */
    CHECK(interp_debug_frame_info(0, &fi) && fi.pal_records == 0 && fi.skels == 0 && fi.skin_bytes == 0);
    setenv("ALBW_INTERP_SKIN", "1", 1);
    interp_debug_cfg_reload();
    CHECK(interp_skin_tags_wanted() == 1 && interp_skin_wanted() == 1);
    CHECK(tp_frame(st) == 1);
    CHECK(interp_debug_frame_info(0, &fi) && fi.pal_records == 1 && fi.skels == 1);
    unsetenv("ALBW_INTERP_SKIN");
    unsetenv("ALBW_INTERP");
    interp_debug_cfg_reload();
    CHECK(interp_skin_tags_wanted() == 0 && interp_skin_wanted() == 0);
    interp_set_enabled(1);   /* frame_rate 120 / interp_set_enabled turn the tags on, palette tags included */
    CHECK(interp_skin_tags_wanted() == 1 && interp_skin_wanted() == 1);
}
static void test_pal_kill_switch(void) { run_child(pal_kill_switch_child); }

/* ---------------------------------------------------------------- S3: the walk (claims, validation, overwrite / vertex-light
 * / bone-range rules) and the pairing with the previous frame. Each case captures two frames and runs one paired replay
 * (alpha 0.5): both frames are walked, and the current frame's skeletons are paired with the previous frame's. */
#define S_VSB(mask) {TS_VSB, 0, (mask), 0, NULL}
#define S_DRAWV(var) {TS_DRAW_VAR, 0, 0, (var), NULL}
static void tp_pose(uint32_t sk, float seed) {   /* rewrite a skeleton's world matrices: a rigid pose (scale 1) from seed */
    uint32_t w = tp_r32(sk + 0x14), nb = tp_r32(sk + 8);
    for (uint32_t b = 0; b < nb; b++) {
        float m[12];
        tp_mat(m, seed + 0.1f * (float)b, 0.25f * (float)b, seed, 0.5f * (float)b, 1.0f);
        memcpy(tp_ptr(w + 0x30u * b), m, sizeof m);
    }
}
static void tp_replay_at(float alpha, int line) {   /* a paired replay of the last two captured frames */
    InterpFallback why = INTERP_FB_NONE;
    InterpStatus s = run_b_at(alpha, &why);
    if (s != INTERP_REPLAYED || why != INTERP_FB_NONE || interp_last_admit() != INTERP_ADMIT_PAIRED) {
        fprintf(stderr, "FAIL %s:%d: no paired replay (%s, %s)\n", __FILE__, line, interp_fallback_name(why),
                interp_admit_name(interp_last_admit()));
        g_failures++;
    }
    render_frame_end();
}
#define tp_replay() tp_replay_at(0.5f, __LINE__)
/* prev / curr frames of the same steps, the skeletons posed from seeds s0 / s1 before each, then the paired replay */
static void tp_two(const TStep *prev, const TStep *curr, const uint32_t *sk, int nsk, float s0, float s1, int line) {
    for (int i = 0; i < nsk; i++) tp_pose(sk[i], s0 + 0.2f * (float)i);
    if (tm_frame(g_tm_id++, prev) != 1) { fprintf(stderr, "FAIL %s:%d: previous frame not eligible\n", __FILE__, line); g_failures++; }
    for (int i = 0; i < nsk; i++) tp_pose(sk[i], s1 + 0.2f * (float)i);
    if (tm_frame(g_tm_id++, curr) != 1) { fprintf(stderr, "FAIL %s:%d: current frame not eligible\n", __FILE__, line); g_failures++; }
    tp_replay_at(0.5f, line);
}
#define TP_TWO(p, c, sk, nsk, s0, s1) tp_two((p), (c), (sk), (nsk), (s0), (s1), __LINE__)
static InterpSkinSkelInfo tp_sk(int which, uint32_t i) {
    InterpSkinSkelInfo s;
    if (!interp_debug_skin_skel(which, i, &s)) { s.why = INTERP_SKIN_COUNT; s.pair = -2; }
    return s;
}
static void tp_pdelta(const InterpPerf *a, const InterpPerf *b, uint64_t inval[INTERP_SKIN_COUNT], uint64_t pair[INTERP_SKIN_COUNT]) {
    for (int k = 0; k < INTERP_SKIN_COUNT; k++) {
        inval[k] = b->skin_inval[k] - a->skin_inval[k];
        pair[k] = b->skin_pair[k] - a->skin_pair[k];
    }
}
static int tp_only(const uint64_t *r, int which, uint64_t n) {   /* n of `which`, nothing else */
    for (int k = 0; k < INTERP_SKIN_COUNT; k++)
        if (r[k] != (k == which ? n : 0)) return 0;
    return 1;
}
static void tp_why(InterpSkinSkelInfo s, InterpSkinResult why, int pair, int line) {
    if (s.why != why || s.pair != pair) {
        fprintf(stderr, "FAIL %s:%d: skeleton walk %s pair %s (want %s / %s)\n", __FILE__, line,
                interp_skin_result_name(s.why), s.pair >= 0 ? interp_skin_result_name((InterpSkinResult)s.pair) : "-",
                interp_skin_result_name(why), pair >= 0 ? interp_skin_result_name((InterpSkinResult)pair) : "-");
        g_failures++;
    }
}
#define TP_WHY(s, why, pair) tp_why((s), (why), (pair), __LINE__)

static void test_pal_validate(void) {
    tp_reset();
    uint32_t sk = tp_skel(24, 0, 0.1f), res = tp_res(24), md = tp_model(0.5f);
    TPSub sa[5] = {{0, 5, {3, 9, 9, 9, 9}},
                   {1, 6, {0, 1, 2, 3, 4, 5}},
                   {2, 6, {6, 7, 8, 9, 10, 11}},
                   {3, 20, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19}},
                   {1, 20, {4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23}}};
    uint32_t me = tp_mesh(res, 5, sa);
    for (int i = 0; i < 5; i++) g_tpal[i] = tp_pal(sk, me, md, i, 0);
    g_tpal[5] = tp_pal(sk, me, md, 7, 1);   /* 00568224's cull bone */
    /* every kind; nb 20 over 16/16/16/12-register ops (4 segments); a palette drawn twice; another start register */
    const TStep st[] = {S_PAL(0, 25), S_DRAW, S_PAL(1, 25), S_DRAW, S_PAL(2, 40), S_DRAW, S_PAL(3, 25), S_DRAW,
                        S_PAL(4, 25), S_DRAW, S_DRAW, S_PAL(5, 25), S_DRAW, S_END};
    static const uint32_t want_draws[6] = {1, 1, 1, 1, 2, 1};
    InterpPerf q0, q1, q2;
    interp_perf_get(&q0);
    TP_TWO(st, st, &sk, 1, 0.1f, 0.15f);
    interp_perf_get(&q1);
    uint64_t inval[INTERP_SKIN_COUNT], pair[INTERP_SKIN_COUNT];
    tp_pdelta(&q0, &q1, inval, pair);
    CHECK(q1.pal_tags - q0.pal_tags == 12 && q1.pal_owned - q0.pal_owned == 14);   /* two frames walked */
    CHECK(q1.pal_orphans == q0.pal_orphans && q1.pal_stale == q0.pal_stale && q1.pal_overwrite_model == q0.pal_overwrite_model);
    CHECK(tp_only(inval, 0, 0) && tp_only(pair, INTERP_SKIN_LERPED, 1));
    for (int w = 0; w < 2; w++) {
        InterpFrameInfo fi;
        CHECK(interp_debug_frame_info(w, &fi) && fi.scoped && fi.pal_claims == 6 && fi.pal_draws == 7 && fi.skels_valid == 1);
        for (uint32_t i = 0; i < 6; i++) {
            InterpSkinPalInfo r = tp_rec(w, i);
            CHECK(r.status == INTERP_PALCAP_OK && r.claimed == 1 && r.draws == want_draws[i] && r.verbatim == 0);
        }
    }
    InterpSkinSkelInfo s = tp_sk(0, 0);
    TP_WHY(s, INTERP_SKIN_LERPED, INTERP_SKIN_LERPED);
    CHECK(s.draws == 7 && s.prev_ix == 0 && s.cut_bits == 0);
    CHECK(tp_sk(1, 0).why == INTERP_SKIN_LERPED && tp_sk(1, 0).pair == -1);   /* the previous frame is not paired as current */
    /* another replay of the same pair: paired and prepared once */
    tp_replay_at(0.75f, __LINE__);
    interp_perf_get(&q2);
    CHECK(!memcmp(q2.skin_pair, q1.skin_pair, sizeof q1.skin_pair) && q2.pal_tags == q1.pal_tags);
    /* the next frame, the same pose: bit-identical */
    CHECK(tm_frame(g_tm_id++, st) == 1);
    tp_replay();
    TP_WHY(tp_sk(0, 0), INTERP_SKIN_LERPED, INTERP_SKIN_SAME);
}

static void test_pal_mismatch_stale(void) {
    tp_reset();
    uint32_t sk[2] = {tp_skel(8, 0, 0.2f), tp_skel(8, 0, 0.4f)}, res = tp_res(8);
    TPSub sub[1] = {{1, 6, {0, 1, 2, 3, 4, 5}}};
    uint32_t me = tp_mesh(res, 1, sub);
    g_tpal[0] = tp_pal(sk[0], me, 0, 0, 0);
    g_tpal[0].skew = 1;   /* the skeleton moved between the palette write and its tag */
    g_tpal[1] = tp_pal(sk[1], me, 0, 0, 0);
    const TStep st[] = {S_PAL(0, 25), S_DRAW, S_PAL(1, 25), S_DRAW, S_END};
    InterpPerf q0, q1;
    interp_perf_get(&q0);
    TP_TWO(st, st, sk, 2, 0.2f, 0.25f);
    interp_perf_get(&q1);
    uint64_t inval[INTERP_SKIN_COUNT], pair[INTERP_SKIN_COUNT];
    tp_pdelta(&q0, &q1, inval, pair);
    CHECK(tp_only(inval, INTERP_SKIN_SNAP_MISMATCH, 2));
    CHECK(pair[INTERP_SKIN_SNAP_MISMATCH] == 1 && pair[INTERP_SKIN_LERPED] == 1);
    TP_WHY(tp_sk(0, 0), INTERP_SKIN_SNAP_MISMATCH, INTERP_SKIN_SNAP_MISMATCH);
    TP_WHY(tp_sk(0, 1), INTERP_SKIN_LERPED, INTERP_SKIN_LERPED);
    CHECK(tp_rec(0, 0).claimed == 1 && tp_rec(0, 0).draws == 1);   /* the draw took the claim: it shows the stale write */
    InterpFrameInfo fi;
    CHECK(interp_debug_frame_info(0, &fi) && fi.skels_valid == 1);
    /* stale: a write the op stream does not show (the immediate API) between the palette and its draw - the draw is not
       the palette's (counted). It reads the palette's registers (an unskinned draw: c25..c27 of the palette at c25), so it
       shows them as the current frame wrote them: the skeleton snaps (adjudication 2F.2 Opus 1, never a partial skeleton) */
    static const float junk[12] = {9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9};
    g_tpal[0].skew = 0;
    const TStep sst[] = {S_PAL(0, 25), {TS_VSF_DIRECT, 0, 0, 30, junk}, S_DRAW, S_PAL(1, 25), S_DRAW, S_END};
    interp_perf_get(&q0);
    TP_TWO(sst, sst, sk, 2, 0.2f, 0.25f);
    interp_perf_get(&q1);
    tp_pdelta(&q0, &q1, inval, pair);
    CHECK(q1.pal_stale - q0.pal_stale == 2 && q1.pal_owned - q0.pal_owned == 2 && tp_only(inval, INTERP_SKIN_SNAP_MISMATCH, 2));
    CHECK(tp_rec(0, 0).claimed == 1 && tp_rec(0, 0).draws == 0 && tp_rec(0, 1).draws == 1);
    TP_WHY(tp_sk(0, 0), INTERP_SKIN_SNAP_MISMATCH, -1);   /* no claimed draw: not paired */
    TP_WHY(tp_sk(0, 1), INTERP_SKIN_LERPED, INTERP_SKIN_LERPED);
    /* the palette at c40: an unskinned stale draw reads none of it (c25..c27 only) - not the skeleton's, nothing snaps;
       a skinned one (-ss) reads it - the skeleton snaps */
    const TStep nst[] = {S_PAL(0, 40), {TS_VSF_DIRECT, 0, 0, 45, junk}, S_DRAW, S_PAL(1, 25), S_DRAW, S_END};
    const TStep kst[] = {S_PAL(0, 40), {TS_VSF_DIRECT, 0, 0, 45, junk}, S_DRAWV(H3D_VARIANT(H3D_SKIN_SS, 0, 0)), S_PAL(1, 25),
                         S_DRAW, S_END};
    for (int k = 0; k < 2; k++) {
        interp_perf_get(&q0);
        TP_TWO(k ? kst : nst, k ? kst : nst, sk, 2, 0.2f, 0.25f);
        interp_perf_get(&q1);
        tp_pdelta(&q0, &q1, inval, pair);
        CHECK(q1.pal_stale - q0.pal_stale == 2 && tp_only(inval, k ? INTERP_SKIN_SNAP_MISMATCH : 0, k ? 2 : 0));
        TP_WHY(tp_sk(0, 0), k ? INTERP_SKIN_SNAP_MISMATCH : INTERP_SKIN_LERPED, -1);
        TP_WHY(tp_sk(0, 1), INTERP_SKIN_LERPED, INTERP_SKIN_LERPED);
    }
}

static void test_pal_overwritten(void) {
    tp_reset();
    uint32_t sk = tp_skel(24, 0, 0.1f), res = tp_res(24);
    TPSub sub[1] = {{3, 20, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19}}};
    uint32_t me = tp_mesh(res, 1, sub);
    g_tpal[0] = tp_pal(sk, me, 0, 0, 0);
    static const float junk[12] = {7, 7, 7, 7};
    /* c79 written between the palette (c25..c84) and its draw: the draw mixes the palette with another write */
    const TStep before[] = {S_PAL(0, 25), {TS_VSF, 0, 1, 79, junk}, S_DRAW, S_END};
    InterpPerf q0, q1;
    interp_perf_get(&q0);
    TP_TWO(before, before, &sk, 1, 0.1f, 0.12f);
    interp_perf_get(&q1);
    uint64_t inval[INTERP_SKIN_COUNT], pair[INTERP_SKIN_COUNT];
    tp_pdelta(&q0, &q1, inval, pair);
    CHECK(tp_only(inval, INTERP_SKIN_SNAP_OVERWRITTEN, 2));
    CHECK(tp_rec(0, 0).claimed == 1 && tp_rec(0, 0).draws == 0);
    /* (no draw took a claim of it: not paired, and its draws show the current palette either way) */
    CHECK(tp_sk(0, 0).why == INTERP_SKIN_SNAP_OVERWRITTEN);
    /* the same write after the palette's draw, then a draw that still reads the palette's registers (an unskinned one:
       c25..c27; a skinned one: any): that draw shows the current palette while the first is patched - the skeleton snaps
       (adjudication 2F.2 Opus 1, never a partial skeleton) */
    const TStep after[] = {S_PAL(0, 25), S_DRAW, {TS_VSF, 0, 1, 79, junk}, S_DRAW, S_END};
    const TStep afterk[] = {S_PAL(0, 25), S_DRAW, {TS_VSF, 0, 1, 79, junk}, S_DRAWV(H3D_VARIANT(H3D_SKIN_SS, 0, 0)), S_END};
    for (int k = 0; k < 2; k++) {
        interp_perf_get(&q0);
        TP_TWO(k ? afterk : after, k ? afterk : after, &sk, 1, 0.1f, 0.12f);
        interp_perf_get(&q1);
        tp_pdelta(&q0, &q1, inval, pair);
        CHECK(tp_only(inval, INTERP_SKIN_SNAP_OVERWRITTEN, 2) && tp_only(pair, INTERP_SKIN_SNAP_OVERWRITTEN, 1));
        CHECK(tp_rec(0, 0).draws == 1);
        TP_WHY(tp_sk(0, 0), INTERP_SKIN_SNAP_OVERWRITTEN, INTERP_SKIN_SNAP_OVERWRITTEN);
    }
    /* an untagged matrix over c25..c27 after the palette's draw (the wall strip, func_00171510), then an unskinned draw:
       it reads only that matrix, none of the palette - nothing */
    float y[12];
    tm_mtx(y, 0.5f, 1.0f, 2.0f, 3.0f);
    const TStep wall[] = {S_PAL(0, 25), S_DRAW, {TS_VSF, 0, 0, 25, y}, S_DRAW, S_END};
    interp_perf_get(&q0);
    TP_TWO(wall, wall, &sk, 1, 0.1f, 0.12f);
    interp_perf_get(&q1);
    tp_pdelta(&q0, &q1, inval, pair);
    CHECK(tp_only(inval, 0, 0) && tp_only(pair, INTERP_SKIN_LERPED, 1));
    TP_WHY(tp_sk(0, 0), INTERP_SKIN_LERPED, INTERP_SKIN_LERPED);
}

static void test_pal_overwrite_model(void) {
    tp_reset();
    uint32_t sk = tp_skel(8, 0, 0.1f), res = tp_res(8);
    TPSub sub[1] = {{1, 6, {0, 1, 2, 3, 4, 5}}};
    uint32_t me = tp_mesh(res, 1, sub);
    g_tpal[0] = tp_pal(sk, me, 0, 0, 0);
    float y[12];
    tm_mtx(y, 0.5f, 1.0f, 2.0f, 3.0f);
    /* a sub-mesh that writes its palette and draws nothing (blob 0), then an unskinned model's tagged matrix at the same
       register and its draw: no snap (counted) */
    const TStep st[] = {S_PAL(0, 25), {TS_TAG, TA, TRA, 25, NULL}, {TS_VSF, 0, 0, 25, y}, S_DRAW, S_END};
    InterpPerf q0, q1;
    interp_perf_get(&q0);
    TP_TWO(st, st, &sk, 1, 0.1f, 0.12f);
    interp_perf_get(&q1);
    uint64_t inval[INTERP_SKIN_COUNT], pair[INTERP_SKIN_COUNT];
    tp_pdelta(&q0, &q1, inval, pair);
    CHECK(tp_only(inval, 0, 0) && q1.pal_overwrite_model - q0.pal_overwrite_model == 2);
    CHECK(q1.model_owned - q0.model_owned == 2 && tp_rec(0, 0).claimed == 1 && tp_rec(0, 0).draws == 0);
    CHECK(tp_sk(0, 0).why == INTERP_SKIN_LERPED);
    /* the same matrix written untagged (the wall strip's h3d_rec_matrix34: the draw takes no model claim) and an unskinned
       draw: it reads only that matrix, none of the palette left - not the skeleton's, nothing snaps (adjudication 2F.2
       Opus 3); a skinned draw reads the rest of the palette - overwritten before its draw, the skeleton snaps */
    const TStep un[] = {S_PAL(0, 25), {TS_VSF, 0, 0, 25, y}, S_DRAW, S_END};
    const TStep unk[] = {S_PAL(0, 25), {TS_VSF, 0, 0, 25, y}, S_DRAWV(H3D_VARIANT(H3D_SKIN_SS, 0, 0)), S_END};
    interp_perf_get(&q0);
    TP_TWO(un, un, &sk, 1, 0.1f, 0.12f);
    interp_perf_get(&q1);
    tp_pdelta(&q0, &q1, inval, pair);
    CHECK(tp_only(inval, 0, 0) && q1.pal_overwrite_model == q0.pal_overwrite_model);
    CHECK(tp_sk(0, 0).why == INTERP_SKIN_LERPED);
    interp_perf_get(&q0);
    TP_TWO(unk, unk, &sk, 1, 0.1f, 0.12f);
    interp_perf_get(&q1);
    tp_pdelta(&q0, &q1, inval, pair);
    CHECK(tp_only(inval, INTERP_SKIN_SNAP_OVERWRITTEN, 2) && q1.pal_overwrite_model == q0.pal_overwrite_model);
}

static void test_pal_vertl_overlap(void) {
    tp_reset();
    uint32_t sk = tp_skel(24, 0, 0.1f), res = tp_res(24);
    TPSub sub[4] = {{1, 20, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19}},
                    {1, 6, {0, 1, 2, 3, 4, 5}},
                    {1, 19, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18}},
                    {1, 18, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17}}};
    uint32_t me = tp_mesh(res, 4, sub);
    for (int i = 0; i < 4; i++) g_tpal[i] = tp_pal(sk, me, 0, i, 0);
    /* vertex lights (b12) with i0.x = 0 (render.c never uploads i0): one light, c79..c84 */
    struct { int pal, vsb, variant; InterpSkinResult why; } cs[] = {
        {0, 0x1000, 0, INTERP_SKIN_SNAP_VERTL},                                  /* c25..c84 */
        {1, 0x1000, 0, INTERP_SKIN_LERPED},                                      /* c25..c42 */
        {2, 0x1000, 0, INTERP_SKIN_SNAP_VERTL},                                  /* c25..c81 */
        {3, 0x1000, 0, INTERP_SKIN_LERPED},                                      /* c25..c78 */
        {0, 0, 0, INTERP_SKIN_LERPED},                                           /* no b12 */
        {0, 0x1000, H3D_VARIANT(H3D_SKIN_ANY, H3D_LIGHT_NL, 0), INTERP_SKIN_LERPED},   /* a variant without lights */
        {0, 0x1000, H3D_VARIANT(H3D_SKIN_ANY, H3D_LIGHT_HS, 0), INTERP_SKIN_LERPED},   /* ... hemisphere only */
        {0, 0x1022, H3D_VARIANT(H3D_SKIN_SS, H3D_LIGHT_ANY, 1), INTERP_SKIN_SNAP_VERTL},
    };
    for (unsigned i = 0; i < sizeof cs / sizeof cs[0]; i++) {
        const TStep st[] = {S_VSB((uint32_t)cs[i].vsb), S_PAL(cs[i].pal, 25), S_DRAWV(cs[i].variant), S_VSB(0), S_END};
        InterpPerf q0, q1;
        interp_perf_get(&q0);
        TP_TWO(st, st, &sk, 1, 0.1f, 0.12f);
        interp_perf_get(&q1);
        uint64_t inval[INTERP_SKIN_COUNT], pair[INTERP_SKIN_COUNT];
        tp_pdelta(&q0, &q1, inval, pair);
        InterpSkinSkelInfo s = tp_sk(0, 0);
        if (s.why != cs[i].why) fprintf(stderr, "  pal_vertl case %u: %s\n", i, interp_skin_result_name(s.why));
        CHECK(s.why == cs[i].why && tp_rec(0, 0).draws == 1);
        CHECK(tp_only(inval, cs[i].why == INTERP_SKIN_LERPED ? 0 : (int)cs[i].why, cs[i].why == INTERP_SKIN_LERPED ? 0 : 2));
        CHECK(tp_only(pair, (int)cs[i].why, 1));
    }
}

static void test_pal_list_null(void) {
    tp_reset();
    uint32_t sk[2] = {tp_skel(4, 0, 0.1f), tp_skel(4, 0, 0.3f)}, res = tp_res(4);
    TPSub sub[1] = {{1, 6, {0, 1, 2, 3, 3, 3}}};
    uint32_t me = tp_mesh(res, 1, sub);
    g_tpal[0] = tp_pal(sk[0], me, 0, 1, 1);   /* 00568224, list NULL: its matrix, no draw */
    g_tpal[1] = tp_pal(sk[1], me, 0, 2, 1);   /* the next list mesh's matrix (another skeleton) and its draw */
    g_tpal[2] = tp_pal(sk[1], me, 0, 0, 0);   /* ... or a palette of another skeleton over it */
    const TStep a[] = {S_PAL(0, 25), S_PAL(1, 25), S_DRAW, S_END};
    const TStep b[] = {S_PAL(0, 25), S_PAL(2, 25), S_DRAW, S_END};
    const TStep *cs[2] = {a, b};
    for (int i = 0; i < 2; i++) {
        InterpPerf q0, q1;
        interp_perf_get(&q0);
        TP_TWO(cs[i], cs[i], sk, 2, 0.1f, 0.12f);
        interp_perf_get(&q1);
        uint64_t inval[INTERP_SKIN_COUNT], pair[INTERP_SKIN_COUNT];
        tp_pdelta(&q0, &q1, inval, pair);
        CHECK(tp_only(inval, 0, 0) && tp_only(pair, INTERP_SKIN_LERPED, 1));
        CHECK(tp_rec(0, 0).claimed == 1 && tp_rec(0, 0).draws == 0 && tp_rec(0, 1).draws == 1);
        TP_WHY(tp_sk(0, 0), INTERP_SKIN_LERPED, -1);
        TP_WHY(tp_sk(0, 1), INTERP_SKIN_LERPED, INTERP_SKIN_LERPED);
    }
}

static void test_pal_bone_range_record(void) {
    tp_reset();
    uint32_t sk = tp_skel(4, 0, 0.1f), res = tp_res(4);
    TPSub sub[2] = {{1, 2, {0, 1}}, {0, 1, {9}}};
    uint32_t me = tp_mesh(res, 2, sub);
    g_tpal[0] = tp_pal(sk, me, 0, 0xFFFF, 1);   /* 00568224's cull bone 0xFFFF: one matrix, no blending */
    g_tpal[1] = tp_pal(sk, me, 0, 0, 0);
    g_tpal[2] = tp_pal(sk, me, 0, 1, 0);        /* a kind-0 single matrix past the skeleton */
    const TStep st[] = {S_PAL(0, 25), S_DRAW, S_PAL(1, 25), S_DRAW, S_PAL(2, 40), S_DRAW, S_END};
    InterpPerf q0, q1;
    interp_perf_get(&q0);
    TP_TWO(st, st, &sk, 1, 0.1f, 0.12f);
    interp_perf_get(&q1);
    uint64_t inval[INTERP_SKIN_COUNT], pair[INTERP_SKIN_COUNT];
    tp_pdelta(&q0, &q1, inval, pair);
    CHECK(tp_only(inval, 0, 0) && tp_only(pair, INTERP_SKIN_LERPED, 1) && q1.pal_bone_range - q0.pal_bone_range == 4);
    InterpSkinPalInfo r0 = tp_rec(0, 0), r1 = tp_rec(0, 1), r2 = tp_rec(0, 2);
    CHECK(r0.status == INTERP_PALCAP_BONE_RANGE && r0.verbatim == 1 && r0.claimed == 1 && r0.draws == 1);
    CHECK(r2.status == INTERP_PALCAP_BONE_RANGE && r2.verbatim == 1 && r2.draws == 1);
    CHECK(r1.status == INTERP_PALCAP_OK && r1.verbatim == 0 && r1.draws == 1);
    TP_WHY(tp_sk(0, 0), INTERP_SKIN_LERPED, INTERP_SKIN_LERPED);
}

static void test_pal_bone_range_mixed(void) {
    tp_reset();
    uint32_t sk = tp_skel(8, 0, 0.1f), res = tp_res(8);
    TPSub sub[2] = {{1, 3, {3, 7, 0xFFFF}}, {1, 2, {3, 7}}};
    uint32_t me = tp_mesh(res, 2, sub);
    g_tpal[0] = tp_pal(sk, me, 0, 0, 0);
    g_tpal[1] = tp_pal(sk, me, 0, 1, 0);
    const TStep st[] = {S_PAL(0, 25), S_DRAW, S_PAL(1, 25), S_DRAW, S_END};
    InterpPerf q0, q1;
    interp_perf_get(&q0);
    TP_TWO(st, st, &sk, 1, 0.1f, 0.12f);
    interp_perf_get(&q1);
    uint64_t inval[INTERP_SKIN_COUNT], pair[INTERP_SKIN_COUNT];
    tp_pdelta(&q0, &q1, inval, pair);
    /* a palette blending a bone past the skeleton with two others: the whole skeleton snaps, also its [3, 7] palette */
    CHECK(tp_only(inval, INTERP_SKIN_SNAP_BONE_RANGE, 2) && tp_only(pair, INTERP_SKIN_SNAP_BONE_RANGE, 1));
    CHECK(q1.pal_bone_range == q0.pal_bone_range);
    CHECK(tp_rec(0, 0).status == INTERP_PALCAP_BONE_RANGE && tp_rec(0, 0).verbatim == 0);
    CHECK(tp_rec(0, 1).status == INTERP_PALCAP_OK && tp_rec(0, 1).draws == 1);
    TP_WHY(tp_sk(0, 0), INTERP_SKIN_SNAP_BONE_RANGE, INTERP_SKIN_SNAP_BONE_RANGE);
}

static void test_pal_orphans(void) {
    tp_reset();
    uint32_t sk[3] = {tp_skel(8, 0, 0.1f), tp_skel(8, 0, 0.3f), tp_skel(8, 0, 0.5f)}, res = tp_res(8);
    TPSub sub[1] = {{1, 6, {0, 1, 2, 3, 4, 5}}};
    uint32_t me = tp_mesh(res, 1, sub);
    g_tpal[0] = tp_pal(sk[0], me, 0, 0, 0);   /* a palette with no draw */
    g_tpal[1] = tp_pal(sk[1], me, 0, 0, 0);   /* a tag of another layout version after an untagged write: no record, no claim */
    g_tpal[1].nowrite = g_tpal[1].badver = 1;
    g_tpal[2] = tp_pal(sk[2], me, 0, 0, 0);   /* a tag with no write right before it */
    g_tpal[2].nowrite = 1;
    static const float junk[12] = {3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3};
    /* the unknown tag ends the active claim (its write is not the first palette's): no OVERWRITTEN for sk[0] */
    const TStep a[] = {S_PAL(0, 25), {TS_VSF, 0, 0, 25, junk}, S_PAL(1, 25), S_DRAW, S_END};
    InterpPerf q0, q1;
    interp_perf_get(&q0);
    TP_TWO(a, a, sk, 3, 0.1f, 0.12f);
    interp_perf_get(&q1);
    uint64_t inval[INTERP_SKIN_COUNT], pair[INTERP_SKIN_COUNT];
    tp_pdelta(&q0, &q1, inval, pair);
    CHECK(tp_only(inval, 0, 0) && q1.pal_orphans - q0.pal_orphans == 2 && q1.pal_tags - q0.pal_tags == 2);
    CHECK(tp_sk(0, 0).why == INTERP_SKIN_LERPED);
    /* a tag that finds no write: its skeleton's draws cannot be told apart - the skeleton snaps */
    const TStep b[] = {S_PAL(0, 25), S_DRAW, S_PAL(2, 25), S_DRAW, S_END};
    interp_perf_get(&q0);
    TP_TWO(b, b, sk, 3, 0.1f, 0.12f);
    interp_perf_get(&q1);
    tp_pdelta(&q0, &q1, inval, pair);
    CHECK(tp_only(inval, INTERP_SKIN_SNAP_MISMATCH, 2) && q1.pal_orphans - q0.pal_orphans == 2);
    CHECK(tp_rec(0, 1).status == INTERP_PALCAP_OK && tp_rec(0, 1).claimed == 0 && tp_sk(0, 1).why == INTERP_SKIN_SNAP_MISMATCH);
    CHECK(tp_rec(0, 0).draws == 1 && tp_only(pair, INTERP_SKIN_LERPED, 1));   /* the second draw takes nothing */
}

static void test_skel_identity_reuse(void) {
    tp_reset();
    uint32_t sk = tp_skel(8, 0, 0.1f), r1 = tp_res(8), r2 = tp_res(8), ma = tp_model(0.3f), mb = tp_model(-0.3f);
    TPSub sub[1] = {{1, 2, {0, 1}}};
    uint32_t m1 = tp_mesh(r1, 1, sub), m2 = tp_mesh(r2, 1, sub);
    g_tpal[0] = tp_pal(sk, m1, ma, 0, 0);
    g_tpal[1] = tp_pal(sk, m2, ma, 0, 0);   /* another ResModel */
    g_tpal[2] = tp_pal(sk, m1, mb, 0, 0);   /* another model */
    g_tpal[3] = tp_pal(sk, m1, 0, 0, 0);    /* the model unknown */
    const TStep s0[] = {S_PAL(0, 25), S_DRAW, S_END}, s1[] = {S_PAL(1, 25), S_DRAW, S_END}, s2[] = {S_PAL(2, 25), S_DRAW, S_END};
    const TStep s3[] = {S_PAL(3, 25), S_DRAW, S_END};
    const TStep sm[] = {S_PAL(0, 25), S_DRAW, S_PAL(1, 25), S_DRAW, S_END};   /* two ResModels in one frame (RES_MULTI) */
    uint32_t r3 = tp_res(8), r4 = tp_res(8);
    g_tpal[4] = tp_pal(sk, tp_mesh(r3, 1, sub), ma, 0, 0);
    g_tpal[5] = tp_pal(sk, tp_mesh(r4, 1, sub), ma, 0, 0);
    g_tpal[6] = tp_pal(sk, m2, ma, 0, 0);
    const TStep sd[] = {S_PAL(4, 25), S_DRAW, S_PAL(5, 25), S_DRAW, S_END};   /* two other ResModels (adjudication 2F.2 Codex 3) */
    const TStep so[] = {S_PAL(6, 25), S_DRAW, S_PAL(4, 25), S_DRAW, S_END};   /* one shared with sm (r2), one not */
    uint32_t par = tp_r32(sk + 4);
    for (int c = 0; c < 11; c++) {
        const TStep *p = s0, *q = s0;
        InterpSkinResult want = INTERP_SKIN_SNAP_IDENTITY;
        tp_pose(sk, 0.1f);
        CHECK(tm_frame(g_tm_id++, c >= 7 ? sm : s0) == 1);
        tp_pose(sk, 0.12f);
        switch (c) {
        case 0: tp_w32(sk + 8, 7); break;                                    /* the bone count */
        case 1: tp_w16(par + 2 * 5, 2); break;                               /* a parent */
        case 2: *(uint8_t *)tp_ptr(sk + 1) = 1; break;                       /* the mode */
        case 3: q = s1; break;                                               /* the ResModel */
        case 4: q = s2; break;                                               /* the model */
        case 5: q = s3; want = INTERP_SKIN_LERPED; break;                    /* an unknown model: no model check */
        case 6: q = sm; break;                                               /* several ResModels now, one before */
        case 7: q = sm; want = INTERP_SKIN_LERPED; break;                    /* several at both ends */
        case 8: break;                                                       /* one now, several before */
        case 9: q = sd; break;                                               /* several at both ends, disjoint */
        case 10: q = so; want = INTERP_SKIN_LERPED; break;                   /* several at both ends, one shared */
        }
        (void)p;
        CHECK(tm_frame(g_tm_id++, q) == 1);
        tp_replay();
        InterpSkinSkelInfo s = tp_sk(0, 0);
        if (s.pair != (int)want) fprintf(stderr, "  skel_identity case %d: %s\n", c, s.pair >= 0 ? interp_skin_result_name((InterpSkinResult)s.pair) : "-");
        CHECK(s.why == INTERP_SKIN_LERPED && s.pair == (int)want);
        CHECK(s.prev_ix == (want == INTERP_SKIN_LERPED ? 0 : -1));
        tp_w32(sk + 8, 8);
        tp_w16(par + 2 * 5, 4);
        *(uint8_t *)tp_ptr(sk + 1) = 0;
    }
}

static void test_skel_prev_invalid(void) {
    tp_reset();
    uint32_t sk[2] = {tp_skel(8, 0, 0.1f), tp_skel(8, 0, 0.5f)}, res = tp_res(8), md = tp_model(0.2f);
    TPSub sub[1] = {{1, 2, {0, 1}}};
    uint32_t me = tp_mesh(res, 1, sub);
    g_tpal[0] = tp_pal(sk[0], me, md, 0, 0);
    g_tpal[1] = tp_pal(sk[0], me, md, 0, 0);
    g_tpal[1].skew = 1;
    g_tpal[2] = tp_pal(sk[1], me, 0, 0, 0);
    /* the previous frame's skeleton failed its walk: what it showed is not its snapshot */
    const TStep bad[] = {S_PAL(1, 25), S_DRAW, S_END}, good[] = {S_PAL(0, 25), S_DRAW, S_END};
    InterpPerf q0, q1;
    interp_perf_get(&q0);
    TP_TWO(bad, good, sk, 1, 0.1f, 0.12f);
    interp_perf_get(&q1);
    uint64_t inval[INTERP_SKIN_COUNT], pair[INTERP_SKIN_COUNT];
    tp_pdelta(&q0, &q1, inval, pair);
    CHECK(tp_only(inval, INTERP_SKIN_SNAP_MISMATCH, 1) && tp_only(pair, INTERP_SKIN_SNAP_PREV_INVALID, 1));
    TP_WHY(tp_sk(0, 0), INTERP_SKIN_LERPED, INTERP_SKIN_SNAP_PREV_INVALID);
    TP_WHY(tp_sk(1, 0), INTERP_SKIN_SNAP_MISMATCH, -1);
    /* a skeleton the previous frame did not draw */
    const TStep one[] = {S_PAL(0, 25), S_DRAW, S_END}, two[] = {S_PAL(0, 25), S_DRAW, S_PAL(2, 40), S_DRAW, S_END};
    interp_perf_get(&q0);
    TP_TWO(one, two, sk, 2, 0.1f, 0.12f);
    interp_perf_get(&q1);
    tp_pdelta(&q0, &q1, inval, pair);
    CHECK(pair[INTERP_SKIN_SNAP_NO_PREV] == 1 && pair[INTERP_SKIN_LERPED] == 1);
    TP_WHY(tp_sk(0, 1), INTERP_SKIN_LERPED, INTERP_SKIN_SNAP_NO_PREV);
    /* a skeleton the previous frame snapshotted and validated but drew nothing of (its palette written, no draw): the
       previous picture did not show that pose - no previous (adjudication 2F.2 Opus 2) */
    const TStep undrawn[] = {S_PAL(0, 25), S_DRAW, S_PAL(2, 40), S_END};
    interp_perf_get(&q0);
    TP_TWO(undrawn, two, sk, 2, 0.1f, 0.12f);
    interp_perf_get(&q1);
    tp_pdelta(&q0, &q1, inval, pair);
    CHECK(tp_only(inval, 0, 0) && pair[INTERP_SKIN_SNAP_NO_PREV] == 1 && pair[INTERP_SKIN_LERPED] == 1);
    CHECK(tp_rec(1, 1).claimed == 1 && tp_rec(1, 1).draws == 0);
    TP_WHY(tp_sk(1, 1), INTERP_SKIN_LERPED, -1);
    TP_WHY(tp_sk(0, 1), INTERP_SKIN_LERPED, INTERP_SKIN_SNAP_NO_PREV);
    /* the guards: a 10-unit jump of the whole skeleton under a still model cuts it (TELEPORT) */
    interp_perf_get(&q0);
    tp_pose(sk[0], 0.1f);
    CHECK(tm_frame(g_tm_id++, one) == 1);
    uint32_t w = tp_r32(sk[0] + 0x14);
    for (uint32_t b = 0; b < 8; b++) {
        float *m = tp_ptr(w + 0x30u * b);
        m[3] += 10.0f;
    }
    CHECK(tm_frame(g_tm_id++, one) == 1);
    tp_replay();
    interp_perf_get(&q1);
    tp_pdelta(&q0, &q1, inval, pair);
    CHECK(tp_only(pair, INTERP_SKIN_SNAP_CUT, 1) && q1.skin_cut_bits[5] - q0.skin_cut_bits[5] == 1);   /* 0x20 */
    InterpSkinSkelInfo s = tp_sk(0, 0);
    TP_WHY(s, INTERP_SKIN_LERPED, INTERP_SKIN_SNAP_CUT);
    CHECK((s.cut_bits & INTERP_CUT_TELEPORT) != 0);
}

/* ---------------------------------------------------------------- S4: the paired replay. Each LERPED skeleton is
 * evaluated at alpha and every palette record of it rebuilt from the in-between skeleton before any draw is patched; a
 * draw of a record of a lerped skeleton gets its palette as one more span (its own patch key), every other palette draw is
 * the current frame's. The expected output is what canonical renders for the current frame with the interpolated palettes
 * written: the palette rebuilt by the verbatim sdk/h3d.c product from interp_skel_eval_ex's in-between skeleton. */
typedef struct { int nspan; uint8_t reg[INTERP_PATCH_SPANS], count[INTERP_PATCH_SPANS]; uint32_t key; float v[60 * 4]; } TPHook;
static TPHook g_tph[16];
static int g_tph_n;
static void tp_patch_hook(int node, InterpPatch *pt) {   /* every replayed draw's patch, in draw order */
    (void)node;
    if (g_tph_n >= 16) return;
    TPHook *h = &g_tph[g_tph_n++];
    memset(h, 0, sizeof *h);
    h->nspan = pt->nspan;
    h->key = pt->vsf_key;
    for (int k = 0; k < pt->nspan; k++) {
        h->reg[k] = pt->span[k].reg;
        h->count[k] = pt->span[k].count;
        if (pt->span[k].reg == 25 && pt->span[k].count <= 60) memcpy(h->v, pt->span[k].v, (size_t)pt->span[k].count * 16);
    }
}
typedef struct { uint64_t skin[INTERP_SKIN_COUNT], draws, patched, verbatim; } TPRep;
static TPRep tp_rdelta(const InterpPerf *a, const InterpPerf *b) {
    TPRep r;
    for (int k = 0; k < INTERP_SKIN_COUNT; k++) r.skin[k] = b->skin[k] - a->skin[k];
    r.draws = b->skin_draws - a->skin_draws;
    r.patched = b->skin_draws_patched - a->skin_draws_patched;
    r.verbatim = b->skin_draws_verbatim - a->skin_draws_verbatim;
    return r;
}
/* the paired replay of the last two captured frames at alpha 0.5 (its output: want_top), then alpha 1 right after it (the
   current frame exactly, nothing counted: a patched upload never leaks into it). Returns the alpha 0.5 replay's counts */
static TPRep tp_replays(uint64_t want_top, uint64_t curr_top, int line) {
    InterpPerf a, b, c;
    interp_perf_get(&a);
    g_tph_n = 0;
    interp_debug_set_patch_hook(tp_patch_hook);
    InterpFallback why = INTERP_FB_NONE;
    InterpStatus s = run_b_at(0.5f, &why);
    interp_debug_set_patch_hook(NULL);
    if (s != INTERP_REPLAYED || why != INTERP_FB_NONE || interp_last_admit() != INTERP_ADMIT_PAIRED) {
        fprintf(stderr, "FAIL %s:%d: no paired replay (%s, %s)\n", __FILE__, line, interp_fallback_name(why),
                interp_admit_name(interp_last_admit()));
        g_failures++;
    }
    if (tex_content(render_replay_disp_tex(0)) != want_top) {
        fprintf(stderr, "FAIL %s:%d: the alpha 0.5 replay is not the expected frame\n", __FILE__, line);
        g_failures++;
    }
    interp_perf_get(&b);
    s = run_b_at(1.0f, &why);
    if (s != INTERP_REPLAYED || interp_last_admit() != INTERP_ADMIT_IDENTITY || tex_content(render_replay_disp_tex(0)) != curr_top) {
        fprintf(stderr, "FAIL %s:%d: the alpha 1 replay after it is not the current frame\n", __FILE__, line);
        g_failures++;
    }
    interp_perf_get(&c);
    TPRep r = tp_rdelta(&a, &b), z = tp_rdelta(&b, &c);
    static const TPRep zero;
    if (memcmp(&z, &zero, sizeof z)) {
        fprintf(stderr, "FAIL %s:%d: the alpha 1 replay counted palette results\n", __FILE__, line);
        g_failures++;
    }
    render_frame_end();
    return r;
}
#define TP_REPLAYS(w, c) tp_replays((w), (c), __LINE__)
static void tp_save_w(uint32_t sk, float *dst) { memcpy(dst, tp_ptr(tp_r32(sk + 0x14)), 0x30u * tp_r32(sk + 8)); }
/* the palette of sub-mesh idx (path 0) / bone idx (path 1) at alpha between the previous world matrices w0 and the
   skeleton's current ones (records, parents and the model as in game memory now): interp_skel_prepare_ex / eval_ex, then
   005683D0's own product (tp_palette) on the in-between skeleton. -1: the pair cuts or the evaluation fails */
static int tp_ipal(uint32_t sk, const float *w0, uint32_t model, uint32_t mesh, int idx, int path, float alpha, float *pal) {
    uint32_t nb = tp_r32(sk + 8), w1 = tp_r32(sk + 0x14);
    const float *m = model ? (const float *)tp_ptr(model + 0x104) : NULL;
    const InterpBoneRec *rec = tp_ptr(tp_r32(sk + 0xC));
    InterpSkel s = {(int)nb, *(const uint8_t *)tp_ptr(sk + 1), tp_ptr(tp_r32(sk + 4)), w0, tp_ptr(w1), rec, rec, m, m};
    static InterpBone bones[64];
    InterpSkelInfo info;
    if (nb > 64 || INTERP_IS_CUT(interp_skel_prepare_ex(&s, bones, &info))) return -1;
    uint32_t wa = tp_alloc(0x30u * nb);
    if (interp_skel_eval_ex(&s, bones, &info, alpha, tp_ptr(wa))) return -1;
    tp_w32(sk + 0x14, wa);
    int kind = 0, n = tp_palette(sk, mesh, idx, path, pal, &kind);
    tp_w32(sk + 0x14, w1);
    return n;
}
/* steps writing nb palette matrices at start (rec_floats' chunks; no tag) */
static void tp_want(TStep *st, int *n, int start, const float *pal, int nb) {
    for (int count = 3 * nb, reg = start, at = 0; count > 0;) {
        int k = count > 16 ? 16 : count;
        st[(*n)++] = (TStep){TS_VSF, 0, (uint32_t)k, reg, pal + 4 * at};
        reg += k; at += k; count -= k;
    }
}

static void test_pal_patch_paired(void) {
    tp_reset();
    uint32_t sk = tp_skel(8, 0, 0.1f), res = tp_res(8), md = tp_model(0.5f);
    TPSub sub[2] = {{1, 6, {0, 1, 2, 3, 4, 5}}, {2, 4, {4, 5, 6, 7}}};
    uint32_t me = tp_mesh(res, 2, sub);
    g_tpal[0] = tp_pal(sk, me, md, 0, 0);
    g_tpal[1] = tp_pal(sk, me, md, 1, 0);
    const TStep st[] = {S_PAL(0, 25), S_DRAW, S_PAL(1, 25), S_DRAW, S_END};
    float w0[8 * 12], p0[6 * 12], p1[4 * 12];
    tp_pose(sk, 0.1f);
    CHECK(tp_frame(st) == 1);
    tp_save_w(sk, w0);
    tp_pose(sk, 0.3f);
    CHECK(tp_ipal(sk, w0, md, me, 0, 0, 0.5f, p0) == 6 && tp_ipal(sk, w0, md, me, 1, 0, 0.5f, p1) == 4);
    /* only c[start .. start + 3 nb - 1] is patched: the second draw keeps the current first palette's tail (c37..c42) */
    float c0[6 * 12];
    int kind = 0;
    CHECK(tp_palette(sk, me, 0, 0, c0, &kind) == 6);
    TStep want[20];
    int n = 0;
    tp_want(want, &n, 25, p0, 6);
    want[n++] = (TStep)S_DRAW;
    tp_want(want, &n, 25, c0, 6);
    tp_want(want, &n, 25, p1, 4);
    want[n++] = (TStep)S_DRAW;
    want[n++] = (TStep)S_END;
    uint64_t want_top = tm_canonical(want), curr_top = tm_canonical(st);
    CHECK(want_top != curr_top);
    CHECK(tp_frame(st) == 1 && top_now() == curr_top);
    TPRep r = TP_REPLAYS(want_top, curr_top);
    CHECK(tp_only(r.skin, INTERP_SKIN_LERPED, 1) && r.draws == 2 && r.patched == 2 && r.verbatim == 0);
    /* each palette draw: one span, exactly the palette's registers and the interpolated palette */
    int seen = 0;
    for (int k = 0; k < g_tph_n; k++) {
        if (!g_tph[k].nspan) continue;
        const float *wv = seen ? p1 : p0;
        int nb = seen ? 4 : 6;
        CHECK(seen < 2 && g_tph[k].nspan == 1 && g_tph[k].reg[0] == 25 && g_tph[k].count[0] == 3 * nb);
        CHECK(!memcmp(g_tph[k].v, wv, (size_t)nb * 48));
        seen++;
    }
    CHECK(seen == 2);
    /* the same pose again: bit-identical, nothing patched */
    CHECK(tp_frame(st) == 1);
    r = TP_REPLAYS(curr_top, curr_top);
    CHECK(tp_only(r.skin, INTERP_SKIN_SAME, 1) && r.draws == 2 && r.patched == 0 && r.verbatim == 2);
}

static void test_pal_snap_whole(void) {
    tp_reset();
    uint32_t a = tp_skel(8, 0, 0.1f), b = tp_skel(8, 0, 0.4f), res = tp_res(8);
    TPSub sub[2] = {{1, 6, {0, 1, 2, 3, 4, 5}}, {1, 3, {5, 6, 7}}};
    uint32_t me = tp_mesh(res, 2, sub);
    g_tpal[0] = tp_pal(a, me, 0, 0, 0);
    g_tpal[1] = tp_pal(a, me, 0, 1, 0);
    g_tpal[2] = tp_pal(b, me, 0, 0, 0);
    g_tpal[3] = g_tpal[1];
    g_tpal[3].skew = 1;   /* the current frame's second palette of A is stale: A snaps, both of its draws */
    const TStep sp[] = {S_PAL(0, 25), S_DRAW, S_PAL(1, 25), S_DRAW, S_PAL(2, 25), S_DRAW, S_END};
    const TStep sc[] = {S_PAL(0, 25), S_DRAW, S_PAL(3, 25), S_DRAW, S_PAL(2, 25), S_DRAW, S_END};
    float wb[8 * 12], pb[6 * 12];
    tp_pose(a, 0.1f);
    tp_pose(b, 0.4f);
    CHECK(tp_frame(sp) == 1);
    tp_save_w(b, wb);
    tp_pose(a, 0.2f);
    tp_pose(b, 0.5f);
    CHECK(tp_ipal(b, wb, 0, me, 0, 0, 0.5f, pb) == 6);
    TStep want[16];
    int n = 0;
    want[n++] = (TStep)S_PAL(0, 25);
    want[n++] = (TStep)S_DRAW;
    want[n++] = (TStep)S_PAL(3, 25);
    want[n++] = (TStep)S_DRAW;
    tp_want(want, &n, 25, pb, 6);
    want[n++] = (TStep)S_DRAW;
    want[n++] = (TStep)S_END;
    uint64_t want_top = tm_canonical(want), curr_top = tm_canonical(sc);
    CHECK(want_top != curr_top);
    CHECK(tp_frame(sc) == 1);
    TPRep r = TP_REPLAYS(want_top, curr_top);
    CHECK(r.skin[INTERP_SKIN_SNAP_MISMATCH] == 1 && r.skin[INTERP_SKIN_LERPED] == 1);
    CHECK(r.draws == 3 && r.patched == 1 && r.verbatim == 2);
}

static void test_pal_key_split(void) {
    tp_reset();
    uint32_t a = tp_skel(8, 0, 0.1f), b = tp_skel(8, 0, 0.1f), res = tp_res(8);
    TPSub sub[1] = {{1, 6, {0, 1, 2, 3, 4, 5}}};
    uint32_t me = tp_mesh(res, 1, sub);
    g_tpal[0] = tp_pal(a, me, 0, 0, 0);
    g_tpal[1] = tp_pal(b, me, 0, 0, 0);
    const TStep st[] = {S_PAL(0, 25), S_DRAW, S_PAL(1, 25), S_DRAW, S_END};
    float wa[8 * 12], wb[8 * 12], pa[6 * 12], pb[6 * 12];
    tp_pose(a, 0.1f);
    tp_pose(b, -0.2f);
    CHECK(tp_frame(st) == 1);
    tp_save_w(a, wa);
    tp_save_w(b, wb);
    tp_pose(a, 0.3f);   /* one current pose: both draws have one VSF block (and one camera) */
    tp_pose(b, 0.3f);
    CHECK(tp_ipal(a, wa, 0, me, 0, 0, 0.5f, pa) == 6 && tp_ipal(b, wb, 0, me, 0, 0, 0.5f, pb) == 6);
    CHECK(memcmp(pa, pb, sizeof pa));
    TStep want[16];
    int n = 0;
    tp_want(want, &n, 25, pa, 6);
    want[n++] = (TStep)S_DRAW;
    tp_want(want, &n, 25, pb, 6);
    want[n++] = (TStep)S_DRAW;
    want[n++] = (TStep)S_END;
    uint64_t want_top = tm_canonical(want), curr_top = tm_canonical(st);
    CHECK(tp_frame(st) == 1);
    TPRep r = TP_REPLAYS(want_top, curr_top);
    CHECK(tp_only(r.skin, INTERP_SKIN_LERPED, 2) && r.patched == 2);
    uint32_t keys[2] = {0, 0};
    int seen = 0;
    for (int k = 0; k < g_tph_n; k++)
        if (g_tph[k].nspan && seen < 2) keys[seen++] = g_tph[k].key;
    CHECK(seen == 2 && keys[0] && keys[1] && keys[0] != keys[1]);
}

static void test_pal_main_cut(void) {
    tc_fixtures();
    tp_reset();
    uint32_t sk = tp_skel(8, 0, 0.1f), res = tp_res(8);
    TPSub sub[1] = {{1, 6, {0, 1, 2, 3, 4, 5}}};
    g_tpal[0] = tp_pal(sk, tp_mesh(res, 1, sub), 0, 0, 0);
    /* the main camera jumps 4 units (a shot change, E13): the replay is the current frame exactly, no palette patched */
    const TStep sp[] = {S_CAM(g_ca0), S_PAL(0, 25), S_DRAW, S_END}, sc[] = {S_CAM(g_cat), S_PAL(0, 25), S_DRAW, S_END};
    tp_pose(sk, 0.1f);
    CHECK(tp_frame(sp) == 1);
    tp_pose(sk, 0.3f);
    uint64_t curr_top = tm_canonical(sc);
    CHECK(tp_frame(sc) == 1);
    InterpPerf a, b;
    interp_perf_get(&a);
    TPRep r = TP_REPLAYS(curr_top, curr_top);
    interp_perf_get(&b);
    CHECK(b.cam_frame_cut - a.cam_frame_cut == 1);
    CHECK(tp_only(r.skin, INTERP_SKIN_LERPED, 0) && r.draws == 0 && r.patched == 0);
    for (int k = 0; k < g_tph_n; k++) CHECK(g_tph[k].nspan == 0);
}

static void test_pal_cut_reason(void) {
    tp_reset();
    uint32_t a = tp_skel(8, 0, 0.1f), b = tp_skel(8, 0, 0.4f), res = tp_res(8);
    TPSub sub[1] = {{1, 6, {0, 1, 2, 3, 4, 5}}};
    uint32_t me = tp_mesh(res, 1, sub);
    g_tpal[0] = tp_pal(a, me, 0, 0, 0);
    g_tpal[1] = tp_pal(b, me, 0, 0, 0);
    const TStep st[] = {S_PAL(0, 25), S_DRAW, S_PAL(1, 25), S_DRAW, S_END};
    float wb[8 * 12], pb[6 * 12];
    tp_pose(a, 0.1f);
    tp_pose(b, 0.4f);
    CHECK(tp_frame(st) == 1);
    tp_save_w(b, wb);
    tp_pose(b, 0.5f);
    uint32_t w = tp_r32(a + 0x14);
    for (uint32_t k = 0; k < 8; k++) ((float *)tp_ptr(w + 0x30u * k))[3] += 10.0f;   /* A jumps 10 units */
    CHECK(tp_ipal(b, wb, 0, me, 0, 0, 0.5f, pb) == 6);
    TStep want[16];
    int n = 0;
    want[n++] = (TStep)S_PAL(0, 25);
    want[n++] = (TStep)S_DRAW;
    tp_want(want, &n, 25, pb, 6);
    want[n++] = (TStep)S_DRAW;
    want[n++] = (TStep)S_END;
    uint64_t want_top = tm_canonical(want), curr_top = tm_canonical(st);
    CHECK(tp_frame(st) == 1);
    InterpPerf q0, q1;
    interp_perf_get(&q0);
    TPRep r = TP_REPLAYS(want_top, curr_top);
    interp_perf_get(&q1);
    CHECK(r.skin[INTERP_SKIN_SNAP_CUT] == 1 && r.skin[INTERP_SKIN_LERPED] == 1 && r.patched == 1 && r.verbatim == 1);
    CHECK(q1.skin_cut_bits[5] - q0.skin_cut_bits[5] == 1);   /* INTERP_CUT_TELEPORT (0x20) */
    CHECK((tp_sk(0, 0).cut_bits & INTERP_CUT_TELEPORT) != 0);
}

/* bone 0 of a two-bone skeleton: scale 2, turned `deg` about y; bone 1 one unit above it */
static void tp_ovf_pose(uint32_t sk, float deg) {
    float m[12], l[12], c[12];
    tm_mtx(m, deg * 3.14159265f / 180.0f, 0.0f, 0.0f, 1.0f);
    for (int r = 0; r < 3; r++)
        for (int k = 0; k < 3; k++) m[r * 4 + k] *= 2.0f;
    tm_mtx(l, 0.0f, 0.0f, 1.0f, 0.0f);
    tp_mtx34_mul(m, l, c);
    uint32_t w = tp_r32(sk + 0x14);
    memcpy(tp_ptr(w), m, 48);
    memcpy(tp_ptr(w + 0x30), c, 48);
}
static void test_pal_eval_overflow(void) {
    tp_reset();
    uint32_t sk = tp_skel(2, 0, 0.0f), res = tp_res(2);
    static const float ib[12] = {6e11f, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    memcpy(tp_ptr(tp_r32(res + 0x70) + 0x2C), ib, sizeof ib);   /* bone 0's inverse bind: x scale 6e11 */
    TPSub sub[2] = {{1, 1, {1}}, {1, 1, {0}}};   /* bone 1's palette first (in range at every alpha), then bone 0's */
    uint32_t me = tp_mesh(res, 2, sub);
    g_tpal[0] = tp_pal(sk, me, 0, 0, 0);
    g_tpal[1] = tp_pal(sk, me, 0, 1, 0);
    const TStep st[] = {S_PAL(0, 25), S_DRAW, S_PAL(1, 25), S_DRAW, S_END};
    float w0[2 * 12], pm[12];
    tp_ovf_pose(sk, -45.0f);   /* |W0 x ib| about 8.5e11 at both ends, 1.2e12 at alpha 0.5 */
    CHECK(tp_frame(st) == 1);
    tp_save_w(sk, w0);
    tp_ovf_pose(sk, 45.0f);
    CHECK(tp_ipal(sk, w0, 0, me, 1, 0, 0.5f, pm) == 1 && fabsf(pm[0]) > 1e12f);
    uint64_t curr_top = tm_canonical(st);
    CHECK(tp_frame(st) == 1);
    TPRep r = TP_REPLAYS(curr_top, curr_top);
    CHECK(tp_only(r.skin, INTERP_SKIN_SNAP_EVAL_NONFINITE, 1) && r.draws == 2 && r.patched == 0 && r.verbatim == 2);
    TP_WHY(tp_sk(0, 0), INTERP_SKIN_LERPED, INTERP_SKIN_LERPED);   /* valid and paired: the evaluation snapped it */
    for (int k = 0; k < g_tph_n; k++) CHECK(g_tph[k].nspan == 0);
}

/* ALBW_INTERP_SKIN=0: no palette patched at replay (the stream may hold tags anyway); back on, the same scene lerps */
static void pal_kill_switch_replay_child(void) {
    setenv("ALBW_INTERP", "1", 1);
    setenv("ALBW_INTERP_SKIN", "0", 1);
    interp_debug_cfg_reload();
    CHECK(interp_skin_wanted() == 0);
    tp_reset();
    uint32_t sk = tp_skel(8, 0, 0.1f), res = tp_res(8);
    TPSub sub[1] = {{1, 6, {0, 1, 2, 3, 4, 5}}};
    uint32_t me = tp_mesh(res, 1, sub);
    g_tpal[0] = tp_pal(sk, me, 0, 0, 0);
    const TStep st[] = {S_PAL(0, 25), S_DRAW, S_END};
    tp_pose(sk, 0.1f);
    CHECK(tp_frame(st) == 1);
    tp_pose(sk, 0.3f);
    uint64_t curr_top = tm_canonical(st);
    CHECK(tp_frame(st) == 1);
    TPRep r = TP_REPLAYS(curr_top, curr_top);
    CHECK(tp_only(r.skin, INTERP_SKIN_LERPED, 0) && r.draws == 0 && r.patched == 0);
    for (int k = 0; k < g_tph_n; k++) CHECK(g_tph[k].nspan == 0);
    setenv("ALBW_INTERP_SKIN", "1", 1);
    interp_debug_cfg_reload();
    CHECK(interp_skin_wanted() == 1);
    float w0[8 * 12], p0[6 * 12];
    tp_pose(sk, 0.1f);
    CHECK(tp_frame(st) == 1);
    tp_save_w(sk, w0);
    tp_pose(sk, 0.3f);
    CHECK(tp_ipal(sk, w0, 0, me, 0, 0, 0.5f, p0) == 6);
    TStep want[8];
    int n = 0;
    tp_want(want, &n, 25, p0, 6);
    want[n++] = (TStep)S_DRAW;
    want[n++] = (TStep)S_END;
    uint64_t want_top = tm_canonical(want);
    CHECK(tp_frame(st) == 1);
    r = TP_REPLAYS(want_top, curr_top);
    CHECK(tp_only(r.skin, INTERP_SKIN_LERPED, 1) && r.patched == 1);
}
static void test_pal_kill_switch_replay(void) { run_child(pal_kill_switch_replay_child); }

/* ALBW_INTERP_VERIFY: each paired replay rebuilds, from the alpha 0 evaluation, every current record with a validated twin
   in the previous frame and compares it with the floats the previous frame drew (an alpha 0 record / pairing consistency
   check). A corrupted previous snapshot fails it, and the verdict is FAIL */
static void pal_verify_endpoint_child(void) {
    interp_debug_set_producer_modes(1, -1, NULL);
    tp_reset();
    uint32_t sk = tp_skel(8, 0, 0.1f), res = tp_res(8), md = tp_model(0.5f);
    TPSub sub[2] = {{1, 6, {0, 1, 2, 3, 4, 5}}, {2, 3, {1, 2, 3}}};
    uint32_t me = tp_mesh(res, 2, sub);
    g_tpal[0] = tp_pal(sk, me, md, 0, 0);
    g_tpal[1] = tp_pal(sk, me, md, 1, 0);
    const TStep st[] = {S_PAL(0, 25), S_DRAW, S_PAL(1, 25), S_DRAW, S_END};
    InterpProducerStats s0, s1, s2, s3;
    tp_pose(sk, 0.1f);
    CHECK(tp_frame(st) == 1);
    tp_pose(sk, 0.2f);
    CHECK(tp_frame(st) == 1);
    interp_producer_stats(&s0);
    tp_replay();
    interp_producer_stats(&s1);
    CHECK(s1.skin_checked - s0.skin_checked == 2 && s1.skin_failed == s0.skin_failed);
    InterpFallback why = INTERP_FB_NONE;
    CHECK(run_b_at(1.0f, &why) == INTERP_REPLAYED);   /* alpha 1: not paired, nothing checked */
    render_frame_end();
    interp_producer_stats(&s2);
    CHECK(s2.skin_checked == s1.skin_checked && s2.skin_failed == s1.skin_failed);
    InterpProducerStats z;
    memset(&z, 0, sizeof z);
    z.identical = 1;
    z.skin_checked = 2;
    CHECK(!strcmp(interp_producer_verify_status(&z), "PASS"));
    z.skin_failed = 1;
    CHECK(!strcmp(interp_producer_verify_status(&z), "FAIL"));
    char *buf = NULL;
    size_t len = 0;
    FILE *m = open_memstream(&buf, &len);
    CHECK(m != NULL);
    if (m) {
        interp_producer_report(m);
        fclose(m);
        CHECK(buf && strstr(buf, " skin=") && strstr(buf, "verify-summary"));
        free(buf);
    }
    /* the current frame (walked, valid) gets one world-matrix float of bone 1 changed, then becomes the previous frame */
    InterpSkinSkelInfo si = tp_sk(0, 0);
    CHECK(si.why == INTERP_SKIN_LERPED && si.w);
    if (si.w) CHECK(interp_debug_skin_poke_w(0, 0, 12 + 3, si.w[12 + 3] + 0.001f));
    tp_pose(sk, 0.3f);
    CHECK(tp_frame(st) == 1);
    tp_replay();
    interp_producer_stats(&s3);
    CHECK(s3.skin_checked - s2.skin_checked == 2 && s3.skin_failed - s2.skin_failed == 2);   /* both use bone 1 */
    CHECK(!strcmp(interp_producer_verify_status(&s3), "FAIL"));
}
static void test_pal_verify_endpoint(void) { run_child(pal_verify_endpoint_child); }

/* adjudication 2F.2 (Codex 5, 6): VERIFY compares a current record only with a twin the previous frame DREW (a palette
   written and superseded before any draw is not what the previous picture showed), and a twin whose kind changed (the
   same mesh, sub-mesh and register) fails instead of dropping out of the comparison */
static void pal_verify_twin_child(void) {
    interp_debug_set_producer_modes(1, -1, NULL);
    tp_reset();
    uint32_t sk = tp_skel(8, 0, 0.1f), res = tp_res(8), md = tp_model(0.5f);
    TPSub sub[2] = {{1, 6, {0, 1, 2, 3, 4, 5}}, {1, 3, {1, 2, 3}}};
    uint32_t me = tp_mesh(res, 2, sub);
    g_tpal[0] = tp_pal(sk, me, md, 0, 0);
    g_tpal[1] = tp_pal(sk, me, md, 1, 0);
    const TStep pv[] = {S_PAL(0, 25), S_PAL(1, 25), S_DRAW, S_END};   /* sub-mesh 0's palette never drawn */
    const TStep st[] = {S_PAL(0, 25), S_DRAW, S_PAL(1, 25), S_DRAW, S_END};
    InterpProducerStats s0, s1;
    tp_pose(sk, 0.1f);
    CHECK(tp_frame(pv) == 1);
    tp_pose(sk, 0.2f);
    CHECK(tp_frame(st) == 1);
    interp_producer_stats(&s0);
    tp_replay();
    interp_producer_stats(&s1);
    CHECK(tp_rec(1, 0).claimed == 1 && tp_rec(1, 0).draws == 0 && tp_rec(0, 0).draws == 1);
    CHECK(s1.skin_checked - s0.skin_checked == 1 && s1.skin_failed == s0.skin_failed);
    /* sub-mesh 0 turns rigid (kind 2) between two frames: its twin fails */
    uint32_t sm0 = tp_r32(me + 0x10);
    tp_pose(sk, 0.3f);
    CHECK(tp_frame(st) == 1);
    *(uint8_t *)tp_ptr(sm0) = 2;
    tp_pose(sk, 0.4f);
    CHECK(tp_frame(st) == 1);
    interp_producer_stats(&s0);
    tp_replay();
    interp_producer_stats(&s1);
    CHECK(tp_rec(0, 0).status == INTERP_PALCAP_OK && tp_rec(0, 0).draws == 1 && tp_sk(0, 0).pair == INTERP_SKIN_LERPED);
    CHECK(s1.skin_checked - s0.skin_checked == 2 && s1.skin_failed - s0.skin_failed == 1);
    *(uint8_t *)tp_ptr(sm0) = 1;
}
static void test_pal_verify_twin(void) { run_child(pal_verify_twin_child); }

static void test_palette_scope_replay(void) {
    tp_map();
    if (!g_tpm) return;
    interp_reset();
    render_frame_end();
    test_pal_patch_paired();
    test_pal_snap_whole();
    test_pal_key_split();
    test_pal_main_cut();
    test_pal_cut_reason();
    test_pal_eval_overflow();
    test_pal_kill_switch_replay();   /* forks */
    test_pal_verify_endpoint();      /* forks */
    test_pal_verify_twin();          /* forks */
    h3d_debug_set_game_range(0, 0);
    g_tp_heap = NULL;
    interp_reset();
    render_frame_end();
}

static void test_palette_scope_walk(void) {
    tp_map();
    if (!g_tpm) return;
    interp_reset();
    render_frame_end();
    test_pal_validate();
    test_pal_mismatch_stale();
    test_pal_overwritten();
    test_pal_overwrite_model();
    test_pal_vertl_overlap();
    test_pal_list_null();
    test_pal_bone_range_record();
    test_pal_bone_range_mixed();
    test_pal_orphans();
    test_skel_identity_reuse();
    test_skel_prev_invalid();
    h3d_debug_set_game_range(0, 0);
    g_tp_heap = NULL;
    interp_reset();
    render_frame_end();
}

static void test_palette_scope_capture(void) {
    test_pal_tag_layout();
    tp_map();
    if (!g_tpm) return;
    interp_reset();
    render_frame_end();
    test_pal_tags_inert();   /* forks */
    test_pal_capture_kinds();
    test_pal_bounds();
    test_pal_budget();       /* forks (the 4 MiB arena) */
    test_pal_identity_multi();
    test_pal_kill_switch();  /* forks */
    h3d_debug_set_game_range(0, 0);
    g_tp_heap = NULL;
    interp_reset();
    render_frame_end();
}

static char g_cache_paths[2][128];
static void ps_case(void (*fn)(void), const char *name);
static void oversized_index_case(void);
static void midraw_wrap_case(void);
static void huge_count_case(void);
static void capture_vtx_plan_drop_case(void);
static void perf_only_no_producer_report_case(void);
static void interleaved_big_case(void);
static void unmap_false_midraw_case(void);
static void stream_wrap_oom_case(void);
static void stream_null_map_wrap_case(void);
static void stream_null_map_case(void);
static int run_suite(void) {
    /* the program binary cache open (a program built inside a capture saves its binary: the reviewer's shader-cache
       drain), in fresh per-process files */
    unsetenv("ALBW_NO_PROGRAM_CACHE");
    unsetenv("ALBW_NO_PROGRAM_BIN");
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    snprintf(g_cache_paths[0], sizeof g_cache_paths[0], "%s/interp_sandbox_%d.cache", tmp, (int)getpid());
    snprintf(g_cache_paths[1], sizeof g_cache_paths[1], "%s/interp_sandbox_%d.bin", tmp, (int)getpid());
    remove(g_cache_paths[0]);
    remove(g_cache_paths[1]);
    setenv("ALBW_PROGRAM_CACHE", g_cache_paths[0], 1);
    setenv("ALBW_PROGRAM_BIN", g_cache_paths[1], 1);
    setenv("ALBW_NO_PREWARM", "1", 1);
    setenv("ALBW_INTERP", "1", 1);
    setenv("ALBW_INTERP_PERF", "1", 1);
    unsetenv("ALBW_NO_SPEC");
    unsetenv("ALBW_NO_GLSHADOW");
    /* the projection A/B switch and the camera trace at their defaults (on / none), not the caller's: the camera-scope
       cases set them where they test them (review F5) */
    unsetenv("ALBW_INTERP_PROJ");
    unsetenv("ALBW_INTERP_CAMTRACE");
    init_mock_gl();
    CHECK(render_ready() == 1);
    CHECK(interp_enabled());
    h3d_init();   /* the real render/h3d.c extension: model blob CALLs, H3D_VTX / H3D_DRAW */
    h3d_fixture_init();

    /* load time (before any capture): LUTs, displays, texture bytes */
    for (int i = 0; i < 128; i++) { g_fog_lut[i][0] = (float)i / 128.0f; g_fog_lut[i][1] = 0.001f; }
    for (int i = 0; i < 256; i++) { g_fl_lut[i][0] = (float)i / 256.0f; g_fl_lut[i][1] = 0.0f; }
    render_fog_lut_set(0x51515151u, g_fog_lut);
    fraglight_lut_set(0x7777, (const float(*)[2])g_fl_lut);
    render_display_register(g_disp_top, sizeof g_disp_top, TOP_W, TOP_H, RFMT_RGBA8);
    render_display_register(g_disp_bot, sizeof g_disp_bot, TOP_W, 320, RFMT_RGBA8);
    for (size_t i = 0; i < sizeof g_tex1; i++) g_tex1[i] = (uint8_t)(i * 7);
    for (size_t i = 0; i < sizeof g_tex2; i++) g_tex2[i] = (uint8_t)(i * 13 + 1);

    test_r4_first_replay();   /* forks: each child's replay is its process's first */
    test_rc_h3d_ibo_bind();   /* forks: each child's first H3D index upload */
    test_rc2_h3d_fresh_binds();   /* forks: each child's first H3D index / vertex upload */
    test_rc2_fog_tex_bind();      /* forks: each child's first fog draw */
    test_sandbox_and_exactness();
    test_c_identical_without_b();
    test_alpha_admission();
    test_alpha_prev_stamp();
    test_uncaptured_dependencies();
    test_concurrent_generations();
    test_texture_retirement();
    test_resource_failures();
    test_shared_buffer_clear();
    test_readonly_depth();
    test_self_feedback();
    test_cube_pair();
    test_invalidation();
    test_h3d_replay();
    test_h3d_forget_overlap();
    test_depth_untested();
    test_depth_feedback();
    test_blit_errors();
    test_texpack_upload_error();
    test_cube_first_draw();
    test_fraglight_upload_race();
    test_canonical_gl_errors();
    test_bind_failures();
    test_cube_zero_width();
    test_state_restore();
    test_cube_rtt_pair();
    test_replay_errors();
    test_display_register_order();
    test_probe_shader_cache_drain();
    test_probe_unmap_false();
    test_probe_persist_oversize();
    test_probe_two_unit_alias();
    test_probe_cube_sampler_leak();
    test_probe_zero_fbo();
    test_probe_inherited_binding();
    test_cube_pair_active_unit();
    test_block_copy_error();
    test_r4_alias_replay();
    test_r4_cube_pair_unit1();
    test_r4_seed_bind();
    test_r4_fog();
    test_r4_error_leaks();
    test_r4_h3d_copy_write();
    test_rc_scanout_bind();
    test_rc_staging_bind();
    test_rc_combined_fbo_bind();
    test_rc_surface_no_fbo();
    test_rc_foreign_sampler();
    test_rc_generic_attribs();
    test_rc2_lut_samplers();
    test_rc3_scanout_sampler();
    test_rc2_foreign_timer();
    test_rc2_attrib_snapshot();
    test_rc2_incomplete_fbo();
    test_rc2_display_no_fbo();
    test_i102_resize_no_fbo();
    test_i102_incomplete_display_fbo();
    test_i102_rescale_no_fbo();   /* forks: the scale and widescreen changes stay in the child */
    test_rc2_rtt_no_tex();
    test_rejected_transfer_seq();
    test_fill_reused_address();
    test_mock_first_vertex();
    test_rc2_dump_no_fbo();
    test_producer_wiring();
    test_present_alpha();
    test_present_failed_copy();
    test_present_alpha_env();
    test_subframes();       /* forks */
    test_camtrace();        /* forks */
    test_subframes_verify_ignored();   /* forks */
    test_final_canon_read_fallback();
    test_final_pending_unpresented();
    test_final_abandon_hash_line();
    test_final_s2_geom();
    test_final_first_frame_verify();
    test_model_scope();
    test_model_scope_seam();
    test_model_scope_c();   /* forks */
    test_model_tags();      /* forks */
    test_cam_scope();
    test_nrm_scope();
    test_eft_scope();
    test_light_scope();
    test_patch_refused();
    test_cam_scope_c();     /* forks */
    test_scope_review();
    test_perf_alpha();      /* forks */
    test_palette_scope_capture();   /* section 32 (forks) */
    test_palette_scope_walk();      /* section 32, S3 */
    test_palette_scope_replay();    /* section 32, S4 (forks) */
    test_perf();
    ps_case(oversized_index_case, "oversized indexed draw");   /* forks */
    ps_case(midraw_wrap_case, "stream wrap inside a draw");
    ps_case(huge_count_case, "vertex count that overflows 32-bit sizes");
    ps_case(capture_vtx_plan_drop_case, "a vertex range dropped inside a capture window fails it");
    ps_case(perf_only_no_producer_report_case, "ALBW_INTERP_PERF alone prints no producer report");
    ps_case(interleaved_big_case, "a large interleaved draw is one upload");   /* the desktop default path too */
    ps_case(unmap_false_midraw_case, "stream store lost between two uploads of a draw");
    ps_case(stream_wrap_oom_case, "a stream store that cannot be allocated at a wrap");
    ps_case(stream_null_map_wrap_case, "a NULL map on a wrapping upload re-specifies the store");
    ps_case(stream_null_map_case, "a NULL map falls back to glBufferSubData");

    /* the strict profile held throughout */
    CHECK(g_core_violations == 0);
    CHECK(g_es_violations == 0);
    CHECK(g_incomplete == 0);
    CHECK(g_reattach == 0);

    remove(g_cache_paths[0]);
    remove(g_cache_paths[1]);
    const char *prof = g_mock_buffer_storage ? "GLES 3.2, persistent streams" : g_gl_es ? "GLES 3.2" : "GL 3.3 core";
    if (g_failures) {
        fprintf(stderr, "interp_sandbox_test (%zu-bit, %s): %d FAILED\n", sizeof(void *) * 8, prof, g_failures);
        return 1;
    }
    printf("interp_sandbox_test (%zu-bit, %s): ALL PASSED\n", sizeof(void *) * 8, prof);
    return 0;
}

/* ================================================================== persistent stream ring
 * GLES with GL_EXT_buffer_storage and ALBW_STREAM=persist (the Android default): render.c maps the vertex / index
 * stream buffers once and writes a ring of fenced segments. Checked by the mock's oracle (ps_note_draw / ps_check):
 * no mapped byte an issued draw still reads is ever rewritten before a fence created after that draw signalled. */

static void ps_target(void) {
    render_fill(g_bot, sizeof g_bot, 0x203040FFu, 32);
    render_set_target((uintptr_t)g_bot, RFMT_RGBA8, 0, 0, TOP_W, 320);
    render_set_viewport(0, 0, TOP_W, 320);
    render_set_program(RPROG_GR_DEFAULT);
    render_set_texconfig(0, 0);
    geometry();
}
static unsigned ps_mapped(void) {   /* buffers mapped persistently right now */
    unsigned n = 0;
    for (GLuint b = 1; b < g_next_id && b < MAXN; b++) n += g_buf[b].alive && g_buf[b].pmap;
    return n;
}
/* each case in its own process: the ring starts empty, a retired ring stays retired */
static void ps_case(void (*fn)(void), const char *name) {
    fflush(stdout); fflush(stderr);
    pid_t pid = fork();
    if (pid == 0) {
        g_failures = 0;
        fn();
        fflush(stdout); fflush(stderr);
        _exit(g_failures ? 1 : 0);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    if (pid < 0 || !WIFEXITED(st) || WEXITSTATUS(st)) {
        fprintf(stderr, "FAIL case (own process): %s%s\n", name, pid > 0 && WIFSIGNALED(st) ? " (crashed)" : "");
        g_failures++;
    }
}

/* the ring is in use: both stream buffers mapped once, uploads are plain writes (no map / unmap pair, no store
   re-specified), every draw is issued and nothing races on a GPU that keeps up */
static void pst_basic(void) {
    CHECK(ps_mapped() == 2);
    unsigned d0 = g_draws, u0 = g_unmaps;
    for (int f = 0; f < 3; f++) {
        ps_target();
        render_draw(RPRIM_STRIP, 0, 4);
        render_draw_indexed(RPRIM_TRIANGLES, g_idx, 1, 6);
        render_draw(RPRIM_TRIANGLES, 1, 3);
        render_frame_end();
    }
    CHECK(g_draws == d0 + 9);
    CHECK(g_unmaps == u0);
    CHECK(ps_mapped() == 2);
    CHECK(g_ps_races == 0);
    CHECK(g_ps_blocking_waits == 0 && !g_ps_runaway);
    CHECK(g_immutable_respecs == 0);
    CHECK(g_gl_error == 0);
}

/* #126 review, finding 4: an indexed draw whose indices cannot fit the index stream buffer is dropped before its
   indices are read - nothing is drawn from the stale indices at offset 0, the index memory is never scanned. Every
   profile (the map / glBufferSubData paths drew from stale data too) */
static void oversized_index_case(void) {
    size_t cap = (8u << 20) / 4;   /* render.c: STREAM_BYTES / 4, the index stream buffer */
    uint8_t *big = malloc(cap + 16);
    if (!big) abort();
    for (size_t i = 0; i < cap + 16; i++) big[i] = (uint8_t)(i & 3);
    ps_target();
    render_draw_indexed(RPRIM_TRIANGLES, g_idx, 1, 6);
    unsigned d0 = g_draws;
    render_draw_indexed(RPRIM_TRIANGLES, big, 0, (uint32_t)cap + 3);       /* u8: one triangle too many */
    CHECK(g_draws == d0);
    render_draw_indexed(RPRIM_TRIANGLES, big, 1, (uint32_t)(cap / 2) + 3); /* u16: the same */
    CHECK(g_draws == d0);
    /* a count from a corrupt command list: the indices are one readable page, then nothing */
    size_t pg = (size_t)sysconf(_SC_PAGESIZE);
    uint8_t *m = mmap(NULL, 2 * pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED || mprotect(m + pg, pg, PROT_NONE)) abort();
    render_draw_indexed(RPRIM_TRIANGLES, m, 1, 0x7FFFFFF0u);
    CHECK(g_draws == d0);
    munmap(m, 2 * pg);
    render_draw_indexed(RPRIM_TRIANGLES, g_idx, 1, 6);   /* the next draw is unaffected */
    CHECK(g_draws == d0 + 1);
    CHECK(g_ps_races == 0);
    CHECK(g_gl_error == 0);
    free(big);
}

/* big vertex arrays for laps of the 8 MiB vertex ring (4 segments of 2 MiB): three attributes far apart in one
   block - three upload groups a draw - whose bytes differ from vertex to vertex, so a rewrite with other vertices
   changes what an earlier draw's range hashes to */
#define PS_NV 262144u
static float *g_ps_big;
static void ps_big_geometry(void) {
    const size_t nv = PS_NV + 16;
    if (!g_ps_big) {
        g_ps_big = malloc(nv * 9 * sizeof(float));
        if (!g_ps_big) abort();
        for (size_t i = 0; i < nv * 9; i++) g_ps_big[i] = (float)(i % 9973) * 0.25f + 1.0f;
    }
    render_disable_attribs();
    render_set_attrib(0, g_ps_big, RATTR_FLOAT, 3, 12);
    render_set_attrib(1, g_ps_big + nv * 3, RATTR_FLOAT, 4, 16);
    render_set_attrib(2, g_ps_big + nv * 7, RATTR_FLOAT, 2, 8);
}
static void ps_small_draw(void) {
    geometry();
    render_draw(RPRIM_STRIP, 0, 4);
}

/* #126 review, finding 1: a draw with several upload groups whose first group straddles two segments. The segment
   it left must be fenced after that draw is issued, not at the draw's next upload: on the next lap the writer waits
   for that fence and then rewrites the segment, which the draw may still be reading if the fence predates it */
static void pst_multi_group_straddle(void) {
    g_ps_lag = 1;
    ps_target();
    unsigned d0 = g_draws;
    ps_big_geometry();
    render_draw(RPRIM_TRIANGLES, 0, 180000);   /* D1: 2.16 MB (segments 0-1), then 2.88 MB and 1.44 MB */
    ps_small_draw();                           /* D2 */
    ps_big_geometry();
    render_draw(RPRIM_TRIANGLES, 3, 180000);   /* D3: wraps, rewrites segments 0 and 1 with other vertices */
    ps_small_draw();                           /* D4 (the oracle looks at what D1..D3 still read) */
    CHECK(g_draws == d0 + 4);
    CHECK(g_ps_races == 0);
    CHECK(ps_mapped() == 2);
    CHECK(g_gl_error == 0);
}

/* ... and a draw whose own uploads lap the ring (3 + 4 + 2 MiB into 8) cannot be issued: its last group would
   overwrite its first, which no fence can wait for. It is dropped; the ring goes on */
static void pst_draw_larger_than_ring(void) {
    g_ps_lag = 1;
    ps_target();
    ps_small_draw();
    unsigned d0 = g_draws;
    ps_big_geometry();
    render_draw(RPRIM_TRIANGLES, 0, PS_NV);
    CHECK(g_draws == d0);
    ps_small_draw();
    ps_big_geometry();
    render_draw(RPRIM_TRIANGLES, 5, 180000);
    ps_small_draw();
    CHECK(g_draws == d0 + 3);
    CHECK(g_ps_races == 0);
    CHECK(ps_mapped() == 2);
    CHECK(g_gl_error == 0);
}

/* #126 review, finding 2: an upload exactly the size of the index ring (2 MiB) wraps to offset 0 while the writer
   is still in segment 0, where an issued draw's indices sit. The wrapped range covers the writer's own segment:
   it needs a fence after that draw and a wait like any other segment */
static void pst_full_ring_index_wrap(void) {
    const uint32_t n = (8u << 20) / 4;   /* render.c: STREAM_BYTES / 4 */
    uint8_t *idx = malloc(n);
    if (!idx) abort();
    uint8_t *idx2 = malloc(n);   /* other bytes: I3 rewriting I2's range changes what I2 reads */
    if (!idx2) abort();
    for (uint32_t i = 0; i < n; i++) { idx[i] = (uint8_t)(3 - (i & 3)); idx2[i] = (uint8_t)((i + 1) & 3); }
    g_ps_lag = 1;
    ps_target();
    unsigned d0 = g_draws;
    render_draw_indexed(RPRIM_TRIANGLES, g_idx, 1, 6);   /* I1: 12 bytes at offset 0 */
    render_draw_indexed(RPRIM_TRIANGLES, idx, 0, n - 1);   /* I2: the whole ring but one byte... */
    render_draw_indexed(RPRIM_TRIANGLES, idx2, 0, n);      /* I3: ... and the whole ring, over I2's indices */
    ps_small_draw();
    CHECK(g_draws == d0 + 4);
    CHECK(g_ps_races == 0);
    CHECK(ps_mapped() == 2);
    CHECK(g_gl_error == 0);
    free(idx);
    free(idx2);
}

/* #126 review, finding 3: only a fence that signalled (ALREADY_SIGNALED / CONDITION_SATISFIED) lets the writer
   back into a segment. No sync object, GL_WAIT_FAILED or a fence that never signals within a bounded wait give
   persistent streaming up: both rings are unmapped and replaced by map-per-upload buffers, nothing is written
   into the old segment, and drawing goes on. how: 0 null fence, 1 GL_WAIT_FAILED, 2 a fence that never signals */
static unsigned ps_dead_arrays(void) {   /* enabled attribute arrays whose buffer is deleted, over every live VAO */
    unsigned n = 0;
    for (GLuint v = 1; v < g_next_id && v < MAXN; v++)
        for (int i = 0; g_vao[v].alive && i < 16; i++)
            n += g_vao[v].en[i] && g_vao[v].buf[i] && !g_buf[g_vao[v].buf[i]].alive;
    return n;
}
static void ps_sync_failure(int how) {
    g_ps_lag = 1;
    ps_target();
    unsigned d0 = g_draws, u0 = g_unmaps;
    ps_big_geometry();
    render_draw(RPRIM_TRIANGLES, 0, 180000);   /* D1: segments 0..3 */
    if (how == 0) g_inject_fence_err = 1;      /* the fence of a segment D1 reads: no sync object */
    ps_small_draw();                           /* D2 */
    if (how == 1) g_inject_wait_failed = 1;
    /* how 2 with a capture window open and the old store lost while it was mapped (glUnmapBuffer GL_FALSE): the
       draws issued from it may have read anything, so the window must hear of it (Codex 7) */
    if (how == 2) { g_ps_stuck = 1; g_inject_unmap_false = 1; g_gl_err_window = 1; g_gl_err_seen = 0; }
    ps_big_geometry();
    /* D3 wraps: its first group (1.98 MB) fits segment 0, which D1 still reads, and is written before any other
       segment's fence is waited for */
    render_draw(RPRIM_TRIANGLES, 3, 165000);
    g_ps_stuck = 0;
    if (how == 2) { CHECK(g_gl_err_seen == 1); g_gl_err_window = 0; g_gl_err_seen = 0; }
    /* the draw being set up was dropped: the stream VAO, which scan-out draws with next, has no enabled array
       left on a deleted buffer (Codex 2) */
    CHECK(ps_dead_arrays() == 0);
    ps_small_draw();
    ps_big_geometry();
    for (int i = 0; i < 4; i++) render_draw(RPRIM_TRIANGLES, 5 + (uint32_t)i, 180000);   /* laps of the new buffer */
    render_draw_indexed(RPRIM_TRIANGLES, g_idx, 1, 6);
    ps_small_draw();
    CHECK(g_ps_races == 0);                    /* D1's bytes were never rewritten under it */
    CHECK(!g_ps_runaway);                      /* the wait is bounded */
    CHECK(g_ps_blocking_waits <= 8);
    CHECK(ps_mapped() == 0);                   /* persistent streaming retired ... */
    CHECK(g_unmaps > u0);                      /* ... for the map-per-upload path */
    CHECK(g_draws >= d0 + 9 && g_draws <= d0 + 10);   /* only the draw being set up at the failure may be dropped */
    CHECK(g_immutable_respecs == 0);
    CHECK(g_gl_error == 0);                    /* the failure's GL error is taken, not left for the next bracket */
}
/* #104 over #130: every path where #130 drops a draw or retires the persistent rings without a GL command saying
   so fails an open frame-interpolation capture window (gl_fault_note), as a GL error inside the window does. A
   window is opened by hand (render_cap_entry .. render_cap_end set and take these two in the real loop) */
static void cap_window_open(void) { g_gl_err_window = 1; g_gl_err_seen = 0; }
static unsigned cap_window_close(void) { unsigned seen = g_gl_err_seen; g_gl_err_window = 0; g_gl_err_seen = 0; return seen; }
/* a draw whose uploads together exceed the ring (3 + 4 + 2 MiB into 8) on the persistent path: vtx_plan refuses it
   before any upload (since #130 its byte budget is the ring, so ps_reserve's own overlap drop is a backstop no draw
   reaches: Codex gpt-6.2-sol F6). A draw that fits, in the same window, is not a fault */
static void pst_capture_drop_over_ring_budget(void) {
    g_ps_lag = 1;
    ps_target();
    ps_small_draw();
    cap_window_open();
    ps_small_draw();
    CHECK(cap_window_close() == 0);
    unsigned d0 = g_draws;
    cap_window_open();
    ps_big_geometry();
    render_draw(RPRIM_TRIANGLES, 0, PS_NV);   /* 3 + 4 + 2 MiB into the 8 MiB ring: dropped (vtx_plan) */
    CHECK(cap_window_close() == 1);
    CHECK(g_draws == d0);
    CHECK(g_gl_error == 0);
}
/* ps_retire on a fence that never signals, the old store unmapped fine (no GL error, no GL_FALSE): the rings are
   retired and the draw being set up is dropped - still a failure of an open capture */
static void pst_capture_stuck_fence_retire(void) {
    g_ps_lag = 1;
    ps_target();
    ps_big_geometry();
    render_draw(RPRIM_TRIANGLES, 0, 180000);   /* D1: segments 0..3 */
    ps_small_draw();                           /* D2 */
    g_ps_stuck = 1;
    cap_window_open();
    ps_big_geometry();
    render_draw(RPRIM_TRIANGLES, 3, 165000);   /* D3 wraps onto segment 0, whose fence never signals */
    g_ps_stuck = 0;
    CHECK(cap_window_close() == 1);
    CHECK(ps_mapped() == 0);                   /* retired */
    CHECK(g_gl_error == 0);
}
static void pst_null_fence(void) { ps_sync_failure(0); }
static void pst_wait_failed(void) { ps_sync_failure(1); }
static void pst_stuck_fence(void) { ps_sync_failure(2); }

/* #126 review, findings 5 and 6: render_env reads each switch once per process (host side: never part of a save
   state) - a later change of the environment is not seen, an unset switch is NULL */
static void test_render_env(void) {
    setenv("ALBW_H3D_MATSEL", "first", 1);
    unsetenv("ALBW_SKEL_TRAP");
    const char *v = render_env(RENV_H3D_MATSEL);
    CHECK(v && !strcmp(v, "first"));
    CHECK(render_env(RENV_SKEL_TRAP) == NULL);
    unsetenv("ALBW_H3D_MATSEL");
    setenv("ALBW_SKEL_TRAP", "1", 1);
    CHECK(render_env(RENV_H3D_MATSEL) == v);
    CHECK(render_env(RENV_SKEL_TRAP) == NULL);
    CHECK(render_env(RENV_COUNT) == NULL);
    unsetenv("ALBW_SKEL_TRAP");
}

/* Codex 5: uploads of one draw that fit the ring but would cross its end are not a reason to drop the draw - the
   writer starts over before the first group instead. Offset 2.0 MB, then 2.16 + 2.88 + 1.44 MB */
static void pst_fitting_draw_wraps_first(void) {
    g_ps_lag = 1;
    ps_target();
    unsigned d0 = g_draws;
    ps_big_geometry();
    render_draw(RPRIM_TRIANGLES, 0, 55555);    /* 2.0 MB */
    render_draw(RPRIM_TRIANGLES, 2, 180000);
    CHECK(g_draws == d0 + 2);
    uint64_t dg = g_last_dg;
    render_draw(RPRIM_TRIANGLES, 2, 180000);
    CHECK(g_last_dg == dg);
    CHECK(g_ps_races == 0);
    CHECK(g_gl_error == 0);
}

/* Codex 1 (every profile): the stream buffer wraps between two upload groups of one draw. On the map and
   glBufferSubData paths a wrap discards the whole store (MAP_INVALIDATE_BUFFER, glBufferData orphan), the draw's
   first group included, so the wrap has to come before the first group. The same draw issued again reads the
   same bytes: equal digests */
static void midraw_wrap_case(void) {
    ps_target();
    unsigned d0 = g_draws;
    ps_big_geometry();
    render_draw(RPRIM_TRIANGLES, 0, 180000);   /* 6.48 MB of the 8 MiB */
    render_draw(RPRIM_TRIANGLES, 7, 100000);   /* 1.2 MB fits the tail, the next 1.6 MB does not */
    uint64_t dg = g_last_dg;
    render_draw(RPRIM_TRIANGLES, 7, 100000);
    CHECK(g_draws == d0 + 3);
    CHECK(g_last_dg == dg);
    CHECK(g_ps_races == 0);
    CHECK(g_gl_error == 0);
}

/* Codex 4 (32-bit builds): a vertex count whose byte spans overflow size_t (2^30 + 1 vertices of 12, 16 and 8
   bytes: 12, 16 and 8 bytes mod 2^32) passed the size limit, one vertex went up and the draw was issued with the
   whole count */
/* Codex (gpt-6.2-sol) F5: ALBW_INTERP_PERF alone (interpolation off, no hash file) keeps master's interp-perf report
   and prints no producer report - nothing is producing (run_suite sets ALBW_INTERP_PERF=1) */
static void perf_only_no_producer_report_case(void) {
    interp_set_enabled(0);
    interp_debug_set_producer_modes(0, -1, "");
    fflush(stderr);
    FILE *tf = tmpfile();
    if (!tf) { CHECK(0); return; }
    int save = dup(2);
    dup2(fileno(tf), 2);
    for (int i = 0; i < 1200; i++) interp_frame_maintenance();
    fflush(stderr);
    dup2(save, 2);
    close(save);
    char buf[16384];
    rewind(tf);
    size_t n = fread(buf, 1, sizeof buf - 1, tf);
    buf[n] = 0;
    fclose(tf);
    CHECK(strstr(buf, "interp-perf:") != NULL);
    CHECK(strstr(buf, "interp-producer:") == NULL);
}
/* vtx_plan: a vertex range too large for the stream buffer is dropped before any GL command (every profile) */
static void capture_vtx_plan_drop_case(void) {
    ps_target();
    ps_small_draw();
    unsigned d0 = g_draws;
    g_gl_err_window = 1; g_gl_err_seen = 0;
    render_draw(RPRIM_TRIANGLES, 0, 0x40000001u);
    CHECK(g_gl_err_seen == 1);
    g_gl_err_window = 0; g_gl_err_seen = 0;
    CHECK(g_draws == d0);
    CHECK(g_gl_error == 0);
}
static void huge_count_case(void) {
    ps_target();
    ps_small_draw();
    unsigned d0 = g_draws;
    render_draw(RPRIM_TRIANGLES, 0, 0x40000001u);
    CHECK(g_draws == d0);
    ps_small_draw();
    CHECK(g_draws == d0 + 1);
    CHECK(g_gl_error == 0);
}

/* Codex round 2, finding 3: the draw's size is that of the uploads it makes. Three attributes interleaved in one
   36-byte record go up as ONE group: a draw of 80001 vertices uploads 2.88 MB once and must not be sized as three
   uploads (8.64 MB, over the 8 MiB buffer) and dropped. And two uploads of exactly 4 MiB fill the buffer exactly */
extern unsigned long render_vtx_uploads, render_vtx_uploads_saved;
static void interleaved_big_case(void) {
    ps_target();
    ps_big_geometry();
    render_disable_attribs();
    render_set_attrib(0, g_ps_big, RATTR_FLOAT, 3, 36);
    render_set_attrib(1, g_ps_big + 3, RATTR_FLOAT, 4, 36);
    render_set_attrib(2, g_ps_big + 7, RATTR_FLOAT, 2, 36);
    unsigned d0 = g_draws;
    unsigned long up0 = render_vtx_uploads, sv0 = render_vtx_uploads_saved;
    render_draw(RPRIM_TRIANGLES, 0, 80001);
    CHECK(g_draws == d0 + 1);
    /* ONE upload, really (Codex round 3, finding 5): two of 2.88 MB would fit and be issued as well */
    CHECK(render_vtx_uploads - up0 == 1 && render_vtx_uploads_saved - sv0 == 2);
    render_disable_attribs();
    render_set_attrib(0, g_ps_big, RATTR_FLOAT, 4, 16);                     /* 262144 vertices of 16 bytes: 4 MiB */
    render_set_attrib(1, g_ps_big + 4 * (PS_NV + 8), RATTR_FLOAT, 4, 16);   /* and 4 MiB elsewhere */
    render_draw(RPRIM_TRIANGLES, 0, PS_NV);
    CHECK(g_draws == d0 + 2);
    CHECK(render_vtx_uploads - up0 == 3 && render_vtx_uploads_saved - sv0 == 2);   /* two uploads, none saved */
    CHECK(g_ps_races == 0);
    CHECK(g_gl_error == 0);
}

/* Codex round 2, finding 5: the index upload of an indexed draw fails after its vertices are set up (the index
   ring's fence wait fails, which retires both rings: the vertices just uploaded sat in the deleted vertex ring).
   The draw must not be issued; the next one streams from the replacement buffers */
static void pst_index_sync_failure(void) {
    const uint32_t n = (8u << 20) / 4;   /* render.c: STREAM_BYTES / 4 */
    uint8_t *idx = malloc(n);
    if (!idx) abort();
    for (uint32_t i = 0; i < n; i++) idx[i] = (uint8_t)(i & 3);
    g_ps_lag = 1;
    ps_target();
    render_draw_indexed(RPRIM_TRIANGLES, g_idx, 1, 6);     /* I1: 12 bytes at offset 0 */
    render_draw_indexed(RPRIM_TRIANGLES, idx, 0, n - 1);   /* I2: wraps, every segment of the index ring */
    CHECK(ps_mapped() == 2);
    unsigned d0 = g_draws;
    g_inject_wait_failed = 1;
    render_draw_indexed(RPRIM_TRIANGLES, g_idx, 1, 6);     /* I3: wraps onto segment 0, whose fence wait fails */
    CHECK(g_inject_wait_failed == 0);
    CHECK(ps_mapped() == 0);
    CHECK(g_draws == d0);                                  /* not issued from the replacement buffers */
    CHECK(ps_dead_arrays() == 0);
    render_draw_indexed(RPRIM_TRIANGLES, g_idx, 1, 6);
    ps_small_draw();
    CHECK(g_draws == d0 + 2);
    CHECK(g_ps_races == 0);
    CHECK(g_gl_error == 0);
    free(idx);
}

/* Codex round 2, finding 1 (the GLES map path; elsewhere nothing is unmapped and the draw is simply issued):
   glUnmapBuffer reports GL_FALSE on the SECOND vertex upload of a draw. The recovery re-specifies the whole store,
   which takes the draw's first upload with it: the draw is dropped, not issued with its first attribute reading
   the new, empty store */
static void unmap_false_midraw_case(void) {
    ps_target();
    ps_small_draw();   /* three arrays with three strides: three uploads */
    uint64_t dg = g_last_dg;
    unsigned d0 = g_draws, u0 = g_unmaps;
    g_inject_unmap_false = 2;
    ps_small_draw();
    unsigned issued = g_unmaps > u0 ? 0 : 1;   /* this profile maps per upload: the draw lost its first upload */
    if (!issued) CHECK(g_inject_unmap_false == 0);
    g_inject_unmap_false = 0;
    CHECK(g_draws == d0 + issued);
    ps_small_draw();
    CHECK(g_draws == d0 + issued + 1);
    CHECK(g_last_dg == dg);
    CHECK(g_gl_error == 0);
}

/* GitHub #131: GL errors on the fallback stream paths (map per upload, glBufferSubData). Every profile; the persistent
   ring has its own case (pst_retire_oom). The forked case starts at whatever stream offset the suite left, so it
   draws 1.2 MB at a time until the buffer starts over (the injection is used up there): returns that draw's
   g_draws before it, or -1 */
static long stream_draw_until(const int *armed) {
    ps_big_geometry();
    for (int i = 0; i < 12; i++) {
        long d = (long)g_draws;
        render_draw(RPRIM_TRIANGLES, 7, 100000);
        if (!*armed) return d;
    }
    return -1;
}
/* a store that cannot be allocated at a wrap (GL_OUT_OF_MEMORY) drops the draw instead of drawing from nothing,
   and the next upload specifies it again */
static void stream_wrap_oom_case(void) {
    if (ps_mapped()) return;   /* the persistent ring never re-specifies at a wrap */
    ps_target();
    ps_small_draw();
    uint64_t dg = g_last_dg;
    if (g_gl_es) g_inject_map_null_wrap = 1;   /* map per upload: the wrapping map fails, the fallback re-specifies */
    g_inject_stream_oom = 1;
    unsigned s0 = g_stream_specs;
    cap_window_open();
    long d0 = stream_draw_until(&g_inject_stream_oom);
    CHECK(cap_window_close() == 1);       /* a capture window hears of it */
    CHECK(d0 >= 0 && g_inject_map_null_wrap == 0);
    CHECK((long)g_draws == d0);           /* the wrapping draw was dropped */
    CHECK(g_stream_specs == s0 + 1);
    ps_small_draw();                      /* the store is specified again first */
    CHECK(g_stream_specs == s0 + 2);
    CHECK((long)g_draws == d0 + 1);
    CHECK(g_last_dg == dg);
    ps_small_draw();
    CHECK(g_stream_specs == s0 + 2);      /* once */
    CHECK((long)g_draws == d0 + 2);
    CHECK(g_gl_error == 0);
}
/* map per upload: a NULL map on a wrapping upload had set the offset to 0 without invalidating the store, so the
   glBufferSubData fallback wrote into the old store and the following unsynchronized maps overwrote bytes earlier
   draws had not read. The fallback now re-specifies the store when the upload wrapped */
static void stream_null_map_wrap_case(void) {
    if (!g_gl_es || ps_mapped()) return;
    ps_target();
    unsigned s0 = g_stream_specs;
    g_inject_map_null_wrap = 1;
    long d0 = stream_draw_until(&g_inject_map_null_wrap);
    CHECK(d0 >= 0);
    CHECK(g_stream_specs == s0 + 1);      /* the store was re-specified (orphaned) before the fallback upload */
    CHECK((long)g_draws == d0 + 1);       /* and the draw issued from it */
    uint64_t dg = g_last_dg;
    render_draw(RPRIM_TRIANGLES, 7, 100000);
    CHECK((long)g_draws == d0 + 2 && g_last_dg == dg);
    CHECK(g_gl_error == 0);
}
/* a NULL map that does not wrap: the glBufferSubData fallback uploads, and an error there drops the draw */
static void stream_null_map_case(void) {
    if (!g_gl_es || ps_mapped()) return;
    ps_target();
    ps_small_draw();
    uint64_t dg = g_last_dg;
    unsigned d0 = g_draws, s0 = g_stream_specs;
    g_inject_map_null = 1;
    ps_small_draw();
    CHECK(g_draws == d0 + 1 && g_last_dg == dg && g_stream_specs == s0);
    CHECK(g_gl_error == 0);
}

/* GitHub #131: the replacement store made when the persistent ring is given up cannot be allocated. The draws are
   dropped (no stream to draw from) until the next upload specifies it again */
static void pst_retire_oom(void) {
    g_ps_lag = 1;
    ps_target();
    ps_big_geometry();
    render_draw(RPRIM_TRIANGLES, 0, 180000);
    g_inject_fence_err = 1;     /* the ring is given up at the next draw ... */
    g_inject_stream_oom = 1;    /* ... and its vertex buffer's replacement store fails */
    unsigned s0 = g_stream_specs;
    ps_small_draw();
    CHECK(ps_mapped() == 0);
    CHECK(g_inject_stream_oom == 0);
    unsigned d0 = g_draws;
    ps_small_draw();
    CHECK(g_stream_specs >= s0 + 3);   /* vertex (failed), index, vertex again */
    CHECK(g_draws == d0 + 1);
    ps_small_draw();
    CHECK(g_draws == d0 + 2);
    CHECK(g_immutable_respecs == 0);
    CHECK(g_gl_error == 0);
}

static int run_persist_suite(void) {
    setenv("ALBW_STREAM", "persist", 1);
    setenv("ALBW_NO_PROGRAM_CACHE", "1", 1);
    setenv("ALBW_NO_PREWARM", "1", 1);
    unsetenv("ALBW_INTERP");
    unsetenv("ALBW_NO_VTX_OPT");
    g_gl_es = 1;
    g_mock_buffer_storage = 1;
    init_mock_gl();
    CHECK(render_ready() == 1);
    test_render_env();
    ps_case(pst_basic, "basic");
    ps_case(oversized_index_case, "oversized indexed draw");
    ps_case(pst_multi_group_straddle, "multi-group straddle");
    ps_case(pst_draw_larger_than_ring, "draw larger than the ring");
    ps_case(pst_full_ring_index_wrap, "full-ring index wrap");
    ps_case(pst_null_fence, "sync failure: no sync object");
    ps_case(pst_wait_failed, "sync failure: GL_WAIT_FAILED");
    ps_case(pst_stuck_fence, "sync failure: a fence that never signals");
    ps_case(pst_capture_drop_over_ring_budget, "a draw over the ring's budget inside a capture window fails it");
    ps_case(pst_capture_stuck_fence_retire, "a retire inside a capture window fails it");
    ps_case(capture_vtx_plan_drop_case, "a vertex range dropped inside a capture window fails it");
    ps_case(pst_fitting_draw_wraps_first, "a draw that fits wraps before its first group");
    ps_case(midraw_wrap_case, "stream wrap inside a draw");
    ps_case(huge_count_case, "vertex count that overflows 32-bit sizes");
    ps_case(interleaved_big_case, "a large interleaved draw is one upload");
    ps_case(pst_index_sync_failure, "sync failure at the index upload of a draw");
    ps_case(unmap_false_midraw_case, "stream store lost between two uploads of a draw");
    ps_case(pst_retire_oom, "the replacement store of a given-up ring cannot be allocated");
    if (g_failures) {
        fprintf(stderr, "interp_sandbox_test (%zu-bit, GLES 3.2 persistent stream): %d FAILED\n", sizeof(void *) * 8, g_failures);
        return 1;
    }
    printf("interp_sandbox_test (%zu-bit, GLES 3.2 persistent stream): ALL PASSED\n", sizeof(void *) * 8);
    return 0;
}

int main(void) {
    /* the persistent-stream cases, the GLES profile and the persistent-stream A -> B -> C profile each in a child
       (renderer statics start clean), then desktop core here */
    fflush(stdout); fflush(stderr);
    pid_t ps_pid = fork();
    if (ps_pid == 0) {
        int r = run_persist_suite();
        fflush(stdout); fflush(stderr);
        _exit(r);
    }
    int ps_st = 0;
    waitpid(ps_pid, &ps_st, 0);
    int ps_ok = ps_pid > 0 && WIFEXITED(ps_st) && WEXITSTATUS(ps_st) == 0;
    pid_t pid = fork();
    if (pid == 0) {
        g_gl_es = 1;
        int r = run_suite();
        fflush(stdout); fflush(stderr);
        _exit(r);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    int es_ok = pid > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0;
    /* the whole A -> B -> C suite again on GLES with GL_EXT_buffer_storage: the vertex / index streams persistently
       mapped (render.c ALBW_STREAM=persist, the default on Android) */
    fflush(stdout); fflush(stderr);
    pid = fork();
    if (pid == 0) {
        g_gl_es = 1;
        g_mock_buffer_storage = 1;
        setenv("ALBW_STREAM", "persist", 1);
        int r = run_suite();
        fflush(stdout); fflush(stderr);
        _exit(r);
    }
    st = 0;
    waitpid(pid, &st, 0);
    int pss_ok = pid > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0;
    unsetenv("ALBW_STREAM");
    int r = run_suite();
    if (!es_ok) fprintf(stderr, "interp_sandbox_test: GLES profile FAILED\n");
    if (!ps_ok) fprintf(stderr, "interp_sandbox_test: GLES persistent stream profile FAILED\n");
    if (!pss_ok) fprintf(stderr, "interp_sandbox_test: GLES persistent-stream A/B/C profile FAILED\n");
    return r || !es_ok || !ps_ok || !pss_ok;
}
