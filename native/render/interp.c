/* Frame interpolation, Phase 0: capture arena, versioned RTT dependency graph, retained-frame ring,
 * lock-free invalidation generations, deferred GL retirement and ALBW_INTERP_PERF telemetry.
 * See interp.h for the model; the GL side of capture and replay lives in render.c (it owns the
 * renderer state), this file never touches canonical renderer state.
 *
 * Threading: everything except interp_notify_* / interp_*_gen / interp_retire_* runs on the GL thread
 * under the render lock (render.c calls the capture hooks from its locked execution paths;
 * interp_submission_* and interp_replay_frame are GL-thread entry points). The generation counters are
 * touched by other threads through __atomic builtins; the retirement queue and the fence timeline's
 * serial through g_ret_mx (a short append, no GL call, no wait).
 *
 * Every function ss_convert.c's never_blocks[] names is noinline (one symbol at -O2). */
#define _GNU_SOURCE
#include "interp.h"

#include <SDL3/SDL.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "../platform/gl.h"
#include "fraglight.h"     /* fraglight_snap_lights (light scope) */
#include "h3d.h"           /* H3D_INTERP_TAG (model scope) */
#include "interp_math.h"  /* interp_rigid */

/* ================================================================== GL entry points beyond gl.h
 * static (internal linkage, never in .dynsym: GitHub #82) with the GLPCS convention of platform/gl.h */

typedef struct InterpGLsync *InterpSync;
#define IGL_SYNC_GPU_COMMANDS_COMPLETE 0x9117
#define IGL_ALREADY_SIGNALED 0x911A
#define IGL_CONDITION_SATISFIED 0x911C
#define IGL_TIME_ELAPSED 0x88BF
#define IGL_QUERY_RESULT 0x8866
#define IGL_QUERY_RESULT_AVAILABLE 0x8867

static InterpSync (GLPCS *igl_fence_sync)(GLenum, GLbitfield);
static GLenum (GLPCS *igl_client_wait_sync)(InterpSync, GLbitfield, uint64_t);
static void (GLPCS *igl_delete_sync)(InterpSync);
static void (GLPCS *igl_delete_vertex_arrays)(GLsizei, const GLuint *);
static void (GLPCS *igl_gen_queries)(GLsizei, GLuint *);
static void (GLPCS *igl_begin_query)(GLenum, GLuint);
static void (GLPCS *igl_end_query)(GLenum);
static void (GLPCS *igl_get_query_objectuiv)(GLuint, GLenum, GLuint *);
static void (GLPCS *igl_get_query_objectui64v)(GLuint, GLenum, uint64_t *);
static void (GLPCS *igl_get_queryiv)(GLenum, GLenum, GLint *);
static int g_igl_loaded;

static void ip_gl_load(void) {
    if (g_igl_loaded) return;
    g_igl_loaded = 1;
    igl_fence_sync = (InterpSync (GLPCS *)(GLenum, GLbitfield))SDL_GL_GetProcAddress("glFenceSync");
    igl_client_wait_sync = (GLenum (GLPCS *)(InterpSync, GLbitfield, uint64_t))SDL_GL_GetProcAddress("glClientWaitSync");
    igl_delete_sync = (void (GLPCS *)(InterpSync))SDL_GL_GetProcAddress("glDeleteSync");
    if (!igl_fence_sync || !igl_client_wait_sync || !igl_delete_sync) igl_fence_sync = NULL;
    igl_delete_vertex_arrays = (void (GLPCS *)(GLsizei, const GLuint *))SDL_GL_GetProcAddress("glDeleteVertexArrays");
    /* GL_TIME_ELAPSED: desktop GL 3.3 (ARB_timer_query in core); OpenGL ES has it only as an extension */
    if (!g_gl_es) {
        igl_gen_queries = (void (GLPCS *)(GLsizei, GLuint *))SDL_GL_GetProcAddress("glGenQueries");
        igl_begin_query = (void (GLPCS *)(GLenum, GLuint))SDL_GL_GetProcAddress("glBeginQuery");
        igl_end_query = (void (GLPCS *)(GLenum))SDL_GL_GetProcAddress("glEndQuery");
        igl_get_query_objectuiv = (void (GLPCS *)(GLuint, GLenum, GLuint *))SDL_GL_GetProcAddress("glGetQueryObjectuiv");
        igl_get_query_objectui64v = (void (GLPCS *)(GLuint, GLenum, uint64_t *))SDL_GL_GetProcAddress("glGetQueryObjectui64v");
        igl_get_queryiv = (void (GLPCS *)(GLenum, GLenum, GLint *))SDL_GL_GetProcAddress("glGetQueryiv");
        if (!igl_gen_queries || !igl_begin_query || !igl_end_query || !igl_get_query_objectuiv || !igl_get_query_objectui64v ||
            !igl_get_queryiv)
            igl_gen_queries = NULL;
    }
}


/* ================================================================== configuration */

static int g_enabled = -1;     /* -1: ALBW_INTERP not read yet */
static int g_tags = -1;        /* interp_tags_wanted (any thread, __atomic): -1 not decided yet */
static int g_skin = -1;        /* not ALBW_INTERP_SKIN=0 (any thread, __atomic): -1 not read yet */
static int g_perf_on = -1;
static int g_seed_on = 1;
static int g_proj_on = 1;      /* ALBW_INTERP_PROJ (default on; =0 off): paired cameras' projections interpolated */
static const char *g_ct_path;  /* ALBW_INTERP_CAMTRACE=<file>: one line per presented picture (interp_camtrace_present) */
static FILE *g_ct_fp;
static int g_ct_failed;
/* ALBW_INTERP_CAMTRACE (interp.h interp_camtrace_present): what each presented picture showed, carried with the picture
   from where it is decided to where it is presented (review F3), and written after the tick's last swap (review F4).
   A record: the submission, the alpha, the main camera's result (or why there is no camera) and the view / projection
   the picture drew its top screen with */
typedef struct {
    int valid;
    uint32_t sid;
    int has_cam;              /* view / proj hold a camera (else zeros) */
    float alpha;
    char res[24];
    float view[12], proj[16];
} IpCtRec;
static IpCtRec g_ct_last;     /* the last replay (interp_replay_frame) */
static IpCtRec g_ct_pub;      /* ... published with g_present_tex (ip_present_replay) */
static IpCtRec g_ct_taken;    /* ... taken by this present's composite (interp_present_take) */
static IpCtRec g_ct_canon;    /* this present's canonical top screen (interp_producer_present); invalid: unavailable */
static IpCtRec g_ct_held;     /* the in-between picture presented this tick, written after the canonical swap */
static int g_ct_held_on;
static uint64_t g_ct_held_call, g_ct_held_ret;
static long long g_ct_lines, g_ct_max;   /* data lines written; ALBW_INTERP_CAMTRACE_MAX (0: no limit) */
static size_t g_arena_max, g_stage_max;
static int g_verify_on;            /* ALBW_INTERP_VERIFY (producer probe + readback compare) */
static const char *g_hash_path;    /* ALBW_INTERP_HASH (canonical display hashes, also without ALBW_INTERP) */
static const char *g_verify_dump;  /* ALBW_INTERP_VERIFY_DUMP (mismatch PPMs) */
#ifndef ALBW_ANDROID   /* no debug present on Android (PR #104 F3) */
static float g_present_alpha;      /* ALBW_INTERP_ALPHA: the debug present's alpha (0: off) */
#endif
static float g_perf_alpha;         /* ALBW_INTERP_PERF_ALPHA: the non-presenting probe's alpha (0: off; Android too) */

int interp_parse_alpha(const char *s, float *out) {
    if (!s || (unsigned char)*s <= ' ') return 0;   /* empty, or leading white space (strtod would skip it) */
    char *end = NULL;
    double v = strtod(s, &end);   /* (strtod: in the Windows loader's import table; strtof is not) */
    if (end == s || *end) return 0;
    if (!(v > 0.0 && v <= 1.0)) return 0;   /* NaN, infinities, <= 0, > 1 - before narrowing: 1.00000001 is > 1 */
    float a = (float)v;
    if (!(a > 0.0f)) return 0;   /* an underflow to 0 */
    if (out) *out = a;
    return 1;
}

static int g_sub_req;   /* interp_subframes_enable(1) came first: frame_rate 120 turns interpolation on */
static void ip_cfg_load(void) {
    if (g_enabled >= 0) return;
    const char *e = getenv("ALBW_INTERP");
    g_enabled = e && *e && strcmp(e, "0") != 0;
    int on = g_enabled || g_sub_req;   /* the debug switches below need interpolation on, either way */
    e = getenv("ALBW_INTERP_PERF");
    g_perf_on = e && *e && strcmp(e, "0") != 0;
    e = getenv("ALBW_INTERP_VERIFY");
    g_verify_on = e && *e && strcmp(e, "0") != 0;
    e = getenv("ALBW_INTERP_HASH");
    g_hash_path = e && *e ? e : NULL;
    e = getenv("ALBW_INTERP_VERIFY_DUMP");
    g_verify_dump = e && *e ? e : NULL;
    if (g_verify_on && !on) {   /* ignored for good, as said (frame_rate 120 turning interpolation on later keeps it off) */
        fprintf(stderr, "interp: ALBW_INTERP_VERIFY needs ALBW_INTERP=1 (ignored)\n");
        g_verify_on = 0;
    }
    e = getenv("ALBW_INTERP_ALPHA");
    if (e && *e) {
        float a = 0.0f;
        if (!on) fprintf(stderr, "interp: ALBW_INTERP_ALPHA needs ALBW_INTERP=1 (ignored)\n");
        else if (!interp_parse_alpha(e, &a)) fprintf(stderr, "interp: ALBW_INTERP_ALPHA=%s is not a number in (0, 1] (ignored)\n", e);
#ifdef ALBW_ANDROID   /* the second display's size can change under a present (PR #104 F3): no debug present there */
        else fprintf(stderr, "interp: ALBW_INTERP_ALPHA: the debug present is off on Android (ignored)\n");
#else
        else g_present_alpha = a;
#endif
    }
    e = getenv("ALBW_INTERP_PERF_ALPHA");
    if (e && *e) {
        float a = 0.0f;
        if (!on) fprintf(stderr, "interp: ALBW_INTERP_PERF_ALPHA needs ALBW_INTERP=1 (ignored)\n");
        else if (!interp_parse_alpha(e, &a)) fprintf(stderr, "interp: ALBW_INTERP_PERF_ALPHA=%s is not a number in (0, 1] (ignored)\n", e);
        else g_perf_alpha = a;
#ifndef ALBW_ANDROID
        if (g_perf_alpha > 0.0f && g_present_alpha > 0.0f)
            fprintf(stderr, "interp: ALBW_INTERP_PERF_ALPHA is ignored while ALBW_INTERP_ALPHA's debug present replays\n");
#endif
    }
    e = getenv("ALBW_INTERP_SEED");
    if (e && !strcmp(e, "0")) g_seed_on = 0;
    e = getenv("ALBW_INTERP_PROJ");
    g_proj_on = !(e && !strcmp(e, "0"));
    if (!g_proj_on && on) fprintf(stderr, "interp: ALBW_INTERP_PROJ=0: in-between pictures keep the current projection\n");
    e = getenv("ALBW_INTERP_CAMTRACE");
    g_ct_path = e && *e ? e : NULL;
    e = getenv("ALBW_INTERP_CAMTRACE_MAX");
    g_ct_max = e ? atol(e) : 0;   /* (atol: the Windows loader has no __isoc23_strtoll) */
    if (g_ct_max < 0) g_ct_max = 0;
    e = getenv("ALBW_INTERP_ARENA_MB");
    long mb = e ? atol(e) : 0;
    if (mb < 4 || mb > 1024) mb = 64;
    g_arena_max = (size_t)mb << 20;
    g_stage_max = (size_t)mb << 20;
}

#ifdef ALBW_TEST_HOOKS
void interp_debug_cfg_reload(void) {   /* as at process start: the next ip_cfg_load reads the environment again */
    g_enabled = g_perf_on = -1;
    __atomic_store_n(&g_tags, -1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_skin, -1, __ATOMIC_RELEASE);
    g_seed_on = 1;
    g_proj_on = 1;
    if (g_ct_fp) fclose(g_ct_fp);
    g_ct_fp = NULL;
    g_ct_failed = 0;
    g_ct_path = NULL;
    g_ct_lines = g_ct_max = 0;
    g_ct_last.valid = g_ct_pub.valid = g_ct_taken.valid = g_ct_canon.valid = g_ct_held_on = 0;
#ifndef ALBW_ANDROID
    g_present_alpha = 0.0f;
#endif
    g_perf_alpha = 0.0f;
}
#endif
/* sdk/h3d.c's model tags (any thread: the game records commands where it runs; one getenv when not decided yet) */
int interp_tags_wanted(void) {
    int on = __atomic_load_n(&g_tags, __ATOMIC_ACQUIRE);
    if (on < 0) {
        const char *e = getenv("ALBW_INTERP");   /* as ip_cfg_load reads it */
        int env = e && *e && strcmp(e, "0") != 0;
        /* only over "not decided": an interp_set_enabled racing this first read wins (on: its value then) */
        on = env;
        int undecided = -1;
        if (!__atomic_compare_exchange_n(&g_tags, &undecided, env, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) on = undecided;
    }
    return on;
}
/* the skinned-palette scope's kill switch ALBW_INTERP_SKIN=0 (any thread; read once, as interp_tags_wanted) */
static int ip_skin_on(void) {
    int on = __atomic_load_n(&g_skin, __ATOMIC_ACQUIRE);
    if (on < 0) {
        const char *e = getenv("ALBW_INTERP_SKIN");
        int env = !(e && !strcmp(e, "0"));
        int undecided = -1;
        on = env;
        if (!__atomic_compare_exchange_n(&g_skin, &undecided, env, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) on = undecided;
    }
    return on;
}
int interp_skin_tags_wanted(void) { return interp_tags_wanted() && ip_skin_on(); }
int interp_skin_wanted(void) { ip_cfg_load(); return g_enabled > 0 && ip_skin_on(); }
void interp_set_enabled(int on) {
    ip_cfg_load();
    g_enabled = on != 0;
    __atomic_store_n(&g_tags, g_enabled, __ATOMIC_RELEASE);
}
int interp_enabled(void) { ip_cfg_load(); return g_enabled; }
int interp_perf_enabled(void) { ip_cfg_load(); return g_perf_on; }
void interp_debug_set_seeding(int on) { ip_cfg_load(); g_seed_on = on != 0; }

static void *xrealloc(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
    if (!q) { fprintf(stderr, "interp: out of memory\n"); abort(); }
    return q;
}

static const char *const FB_NAME[INTERP_FB_COUNT] = {
    "none", "disabled", "no-frame", "alpha", "cfg-gen", "inval-gen", "no-output", "uncaptured-dep",
    "uncaptured-draw", "overflow", "missing-resource", "reentrant", "no-gl", "gl-error", "tex-mutated", "patch-refused",
};
const char *interp_fallback_name(InterpFallback why) {
    return (unsigned)why < INTERP_FB_COUNT ? FB_NAME[why] : "?";
}
static const char *const ADMIT_NAME[INTERP_ADMIT_COUNT] = {
    "identity", "paired", "no-prev", "prev-ineligible", "id-gap", "cfg-gen", "prev-gens",
};
const char *interp_admit_name(InterpAdmit a) { return (unsigned)a < INTERP_ADMIT_COUNT ? ADMIT_NAME[a] : "?"; }
static const char *const MODEL_NAME[INTERP_MODEL_COUNT] = {"lerped", "same", "unmatched", "count", "collision", "cut",
                                                            "ambiguous"};
const char *interp_model_result_name(InterpModelResult r) { return (unsigned)r < INTERP_MODEL_COUNT ? MODEL_NAME[r] : "?"; }
static const char *const PALCAP_NAME[INTERP_PALCAP_COUNT] = {"ok", "bounds", "bone-range", "kind", "budget"};
const char *interp_palcap_name(InterpPalCap st) { return (unsigned)st < INTERP_PALCAP_COUNT ? PALCAP_NAME[st] : "?"; }
static const char *const SKIN_NAME[INTERP_SKIN_COUNT] = {"lerped", "same", "no-prev", "prev-invalid", "identity", "bounds",
                                                          "budget", "kind", "mismatch", "overwritten", "vertex-light",
                                                          "bone-range", "cut", "eval-nonfinite"};
const char *interp_skin_result_name(InterpSkinResult r) { return (unsigned)r < INTERP_SKIN_COUNT ? SKIN_NAME[r] : "?"; }
static const char *const CAM_NAME[INTERP_CAM_RESULTS] = {"lerped", "same", "no-prev", "count", "cut-teleport", "cut-turn",
                                                          "cut-proj", "cut-shear", "cut-nonfinite"};
const char *interp_cam_result_name(InterpCamResult r) { return (unsigned)r < INTERP_CAM_RESULTS ? CAM_NAME[r] : "?"; }
static const char *const NRM_NAME[INTERP_NRM_COUNT] = {"own", "near", "other", "other-cut", "ambiguous", "unmatched",
                                                        "unmatched-after-other-program"};
const char *interp_nrm_result_name(InterpNrmResult r) { return (unsigned)r < INTERP_NRM_COUNT ? NRM_NAME[r] : "?"; }
static const char *const EFT_NAME[INTERP_EFT_COUNT] = {"matched", "unmatched", "static", "eye-unmatched"};
const char *interp_eft_result_name(InterpEftResult r) { return (unsigned)r < INTERP_EFT_COUNT ? EFT_NAME[r] : "?"; }
static const char *const LIGHT_NAME[INTERP_LIGHT_COUNT] = {"paired", "verbatim-same", "unpaired-sameval", "hold-nopass",
                                                            "hold-count", "hold-dirflag", "hold-teleport", "hold-antipodal",
                                                            "hold-shear", "hold-nonfinite", "keep-degenerate"};
const char *interp_light_result_name(InterpLightResult r) { return (unsigned)r < INTERP_LIGHT_COUNT ? LIGHT_NAME[r] : "?"; }
static InterpAdmit g_last_admit;
InterpAdmit interp_last_admit(void) { return g_last_admit; }

/* ================================================================== generations (lock-free) */

static uint32_t g_interp_inval_gen = 1;
static uint32_t g_interp_cfg_gen = 1;

/* producers call these INSIDE the mutex that guards the mutated data, before unlocking it */
/* sequentially consistent: the bump is ordered before the producer's following mutation as well as after its
   preceding ones (a release-only add would let the mutation become visible first to a lock-free reader) */
__attribute__((noinline)) void interp_notify_inval(void) { __atomic_fetch_add(&g_interp_inval_gen, 1, __ATOMIC_SEQ_CST); }
#ifdef ALBW_TEST_HOOKS
static void (*volatile g_cfg_hook)(void);   /* tests: runs right after a configuration bump, on the bumping thread */
void interp_debug_set_cfg_hook(void (*fn)(void)) { g_cfg_hook = fn; }
#endif
__attribute__((noinline)) void interp_notify_cfg_change(void) {
    __atomic_fetch_add(&g_interp_cfg_gen, 1, __ATOMIC_SEQ_CST);
#ifdef ALBW_TEST_HOOKS
    void (*hook)(void) = g_cfg_hook;
    if (hook) hook();
#endif
}
uint32_t interp_inval_gen(void) { return __atomic_load_n(&g_interp_inval_gen, __ATOMIC_ACQUIRE); }
uint32_t interp_cfg_gen(void) { return __atomic_load_n(&g_interp_cfg_gen, __ATOMIC_ACQUIRE); }

/* ================================================================== frames */

enum { REC_ENTRY = 1, REC_CHUNK, REC_OP, REC_BLOCK, REC_KEYED, REC_DRAW, REC_FILL, REC_BLIT, REC_CLEAR };
typedef struct { uint16_t type, kind; uint32_t len; } RecHdr;   /* payload follows, 8-aligned */

typedef struct { int32_t surf; uint32_t ver; uint8_t load; } NodeW;
typedef struct { int32_t surf; uint32_t ver; } NodeR;
typedef struct {
    uint8_t type;           /* REC_DRAW / REC_FILL / REC_BLIT / REC_CLEAR (INTERP_NODE_*) */
    uint8_t nw, nr, keep;
    uint32_t rec;           /* payload offset in the arena */
    NodeW w[2];
    NodeR r[6];             /* 3 RTT units + read-only attachments */
} Node;

typedef struct {
    InterpSurfDesc d;
    uint32_t ver;           /* current version while capturing (0 = from before the capture) */
    uint8_t touched, need0, used, pad;
    uintptr_t seed;         /* render.c snapshot of version 0 (0 none) */
    uint32_t need_base;     /* closure scratch */
} Surf;

enum { FR_EMPTY = 0, FR_BUILDING, FR_SEALED };

/* ---------------------------------------------------------------- Phase 1 scopes (interp.h; SPEC 6.1, 6.2)
 * The generic seam the scopes share. Per frame, built lazily by ip_scope_build at the first paired replay that needs the
 * frame (nothing at all when interpolation never pairs): the ownership walk over the captured ops gives tag claims
 * (IpClaim: a scope's identity over registers its tag claimed, with the arena offsets of the floats written there) and,
 * per node and scope, the scope's entry for that node's draw (nsc). Per replay each scope evaluates its entries and the
 * replay assembles one InterpPatch per draw. Scopes: the model scope (2D); the camera / NormMtx / EFT eye / light scopes
 * (value-claimed, no tags) and the palette scope (post-write tags) join here. */
enum { IP_SCOPE_MODEL = 0, IP_SCOPE_PALETTE, IP_SCOPE_COUNT };
#define IP_RUN_MAX 8          /* the VS_FLOAT ops right before a post-write tag the walk remembers */
#define IP_CLAIM_SEGS 8       /* register segments (written by different ops) one claim may span */

typedef struct {
    uint8_t reg, count;       /* c[reg .. reg + count - 1] */
    uint8_t pad[2];
    uint32_t voff;            /* arena offset of their floats (inside the writing ROP_VS_FLOAT record) */
} IpSeg;
typedef struct {
    uint8_t scope, post;      /* IP_SCOPE_*; post: claimed by a post-write tag */
    uint8_t reg, count;       /* the registers it claims */
    uint32_t a, b;            /* the tag's identity (model scope: matrix owner, resource; palette scope: skeleton, mesh) */
    int32_t key;              /* the scope's key for it (model scope: MKey index; palette scope: its palette record in
                                 Frame.skp, -1 none) */
    uint32_t seg0, nseg;      /* its segments in Frame.seg */
    uint8_t drawn, judged;    /* palette scope: a draw took it; the overwrite rule judged it (once) */
    uint8_t pad[2];
} IpClaim;

/* model scope: a frame's (model, register) keys and their distinct matrices in order of first appearance (a per-key
   list). A matrix is one the model was drawn with: its 12 floats are read in the first such draw's captured VSF block
   (voff), which the walk checked equals the tagged write - no pose data is copied */
typedef struct {
    uint32_t model, res;
    uint8_t reg, collided;    /* collided: tagged under two resources in this frame */
    uint8_t pad[2];
    int32_t first;            /* its first value (index in mval), -1 none */
    uint32_t nval;
} MKey;
typedef struct {
    uint32_t key, voff;
    int32_t next;             /* the key's next value, -1 none */
} MVal;

/* camera / NormMtx / effects / light scopes (Wave 2E; interp.h). Value-claimed: built from each kept draw's own VSF and
   FL blocks, no tag. Registers of the H3D DefaultShader and the effects programs (render/h3d.c, render/effects.c) */
#define IP_REG_NRM 3          /* c3..c5 NormMtx */
#define IP_REG_EYE 85         /* c85 an effects draw's eye */
#define IP_REG_CAM 86         /* c86..c89 ProjMtx, c90..c92 ViewMtx */
#define IP_REG_VIEW 90
#define IP_CAM_FLOATS 28      /* c86..c92 */
#define IP_MATCH_TOL 1e-4f    /* a NormMtx rotation / an effects eye against a camera's */
#define IP_NRM_MAX_CAND 8u    /* NormMtx OTHER candidates kept per draw (more: ambiguous), so Frame.cand grows with the
                                 draws, never with draws x cameras */
#define IP_F(r) ((uint32_t)(r) * 4u * (uint32_t)sizeof(float))   /* byte offset of register r in a VSF block */
#define IP_VSB_OFF IP_F(RENDER_VS_FLOATS)                            /* ... of its bool mask (interp.h INTERP_BLK_VSF) */
typedef struct {              /* a colour target of kept H3D / effects draws (identity: its surface without the object) */
    InterpSurfDesc d;
    uint32_t h3d;             /* its kept H3D draws */
    int32_t first;            /* its camera instances in ordinal order (CInst list), -1 none */
    uint32_t ninst;
    int32_t efirst;           /* the effects camera values drawn on it (EVal list), -1 none */
} CTgt;
typedef struct {              /* a camera instance: a distinct c86..c92 value of a target's H3D draws */
    uint32_t tgt, voff;       /* voff: arena offset of its c86 (in its first draw's VSF block) */
    int32_t next;             /* the target's next instance (ordinal + 1), -1 */
    uint32_t ord;
    float eye[3];             /* E = -R^T t of its view */
    int32_t lgrp[8];          /* light groups (pass = this instance, light id), -1 none */
} CInst;
typedef struct { uint32_t voff; int32_t next; } EVal;   /* an effects draw's camera c85..c92 (at voff) */
typedef struct {              /* a (pass, light id) group: the distinct values of that light in that pass, in draw order */
    uint32_t inst;
    uint8_t id; uint8_t pad[3];
    int32_t first;
    uint32_t n;
} LGrp;
typedef struct {              /* a light value: the tuple (directional, position, spot direction), view space */
    uint32_t grp, ord;
    uint8_t dir; uint8_t pad[3];
    float pos[3], spot[3];
    int32_t next;
} LVal;
enum { CN_NONE = 0, CN_H3D, CN_EFT };
enum { CNF_NRM_BITS = 1, CNF_TEXGEN = 2, CNF_VERTL = 4 };
typedef struct {              /* a kept draw node's camera-scope entry */
    uint8_t kind, nrm, flags, nl;   /* CN_*; H3D: InterpNrmResult class (OWN / OTHER / AMBIGUOUS / UNMATCHED[_AFTER]); CNF_*; light slots */
    int32_t inst;             /* H3D: its camera instance; effects: the instance whose c86..c92 it has (-1 none) */
    int32_t aux;              /* H3D: the NormMtx source instance (-1 none); effects: its eye source (-1 none) */
    uint32_t cand0, ncand;    /* H3D NormMtx OTHER: the matching instances in Frame.cand (several: an ambiguity check);
                                 effects: cand0 = its target */
    int32_t lv[8];            /* per active light slot: its light value (LVal) */
} CNode;

/* skinned-palette scope (Wave 2F.2): a skeleton snapshot and a palette record of the skin store (interp.h) */
typedef struct {
    uint32_t skel, model, res;          /* identity: the first non-zero model, the first ResModel */
    uint32_t res2;                      /* RES_MULTI: the second distinct ResModel (pairing: the sets must share one) */
    uint16_t nbones;
    uint8_t mode, flags;                /* INTERP_SKEL_* */
    uint32_t parent, rec, w;            /* payload offsets (Frame.skb) */
    float model_mtx[12];                /* model + 0x104 (when model != 0) */
    /* the walk (ip_scope_build): */
    uint8_t why;                        /* InterpSkinResult: 0 (LERPED) valid, else the first invalidation */
    uint8_t pad[3];
    uint32_t ndraw;                     /* draws that took a claim of one of its records */
} SkSkel;
typedef struct {
    int32_t skel;                       /* snapshot index, -1 none */
    uint32_t skel_addr, mesh, res, model, tag_off;
    uint16_t idx;
    uint8_t path, kind, start, nb, status;
    uint8_t claimed;                    /* the walk: its tag claimed the palette's registers */
    uint32_t bones, ib;                 /* payload offsets (0: none) */
    uint8_t verb;                       /* the walk: a single-entry bone-range record (its draws current, not the skeleton) */
    uint8_t pad[3];
    uint32_t ndraw;                     /* the walk: draws that took its claim */
    int32_t claim;                      /* the walk: its claim (Frame.claim), -1 none */
} SkPal;
/* a current skeleton paired with the previous frame (ip_skin_pair) */
typedef struct {
    int32_t prev;                       /* the previous frame's snapshot it pairs with, -1 */
    uint32_t bits;                      /* interp_skel_prepare_ex's result */
    uint32_t bone0;                     /* its prepared bones (Frame.skbn) */
    uint8_t res;                        /* InterpSkinResult, 0xFF: not paired (no claimed draw) */
    uint8_t pad[3];
    InterpSkelInfo info;
} SkPair;

typedef struct {
    int state;
    uint32_t submission_id, cfg_gen, inval_gen;
    int eligible, failed;
    InterpFallback why;
    uint8_t *arena; size_t alen, acap;
    uint8_t *vst; size_t vlen, vcap;
    uint8_t *ist; size_t ilen, icap;
    unsigned vbo, ibo; size_t vbo_cap, ibo_cap;
    Node *node; uint32_t nnode, capnode;
    Surf *surf; uint32_t nsurf, capsurf;
    uint32_t *tref; uint32_t ntref, captref;   /* open-addressing set of GL texture names */
    uint64_t *kkey; uint32_t *koff; uint32_t nkey, capkey;   /* interp_cap_keyed: key -> arena offset */
    uint32_t last_blk[INTERP_BLK_COUNT];
    int32_t out_node, out_surf;
    uint32_t draws, kept, kept_draws, seeds_needed, ops;
    uint32_t ext_draws, kept_ext_draws, replayed_ext_draws;   /* extension (H3D) draws; replayed: by the last replay */
    uint64_t t_begin;
    uint64_t last_replay_fence;   /* fence point after the last replay of this frame (0 none) */
    /* Phase 1 scopes (ip_scope_build, lazily at the first paired replay that needs this frame) */
    int scoped;
    IpClaim *claim; uint32_t nclaim, capclaim;
    IpSeg *seg; uint32_t nseg, capseg;
    int32_t *nsc; uint32_t capnsc;     /* per node x IP_SCOPE_COUNT: the scope's entry for the node's draw (-1: none) */
    /* model scope */
    MKey *mkey; uint32_t nmkey, capmkey;
    uint32_t *mkh; uint32_t capmkh;    /* (model, register) -> key index + 1 (open addressing) */
    MVal *mval; uint32_t nmval, capmval;
    uint32_t mdraws;                   /* draws that belong to a model */
    /* ... paired with the previous frame (ip_model_pair, cached for that frame's submission id): per value, the
       previous frame's value of the same (model, register) it pairs with, or -1 - InterpModelResult (the snap reason) */
    int32_t *mpair; uint32_t capmpair;
    uint32_t mpair_sid;
    int mpair_ok;
    /* camera / NormMtx / effects / light scopes (ip_cam_build) */
    CTgt *ctgt; uint32_t nctgt, capctgt;
    CInst *cinst; uint32_t ncinst, capcinst;
    EVal *ev; uint32_t nev, capev;
    LGrp *lgrp; uint32_t nlgrp, caplgrp;
    LVal *lval; uint32_t nlval, caplval;
    int32_t *cand; uint32_t ncand, capcand;
    CNode *cnode; uint32_t capcnode;    /* per node (kind CN_NONE: not a kept H3D / effects draw) */
    int32_t cmain;                      /* the main instance, -1 */
    uint32_t ch3d, ceft, clit;          /* kept H3D / effects / lit H3D draws */
    /* ... paired with the previous frame (ip_cam_pair, cached for its submission id) */
    int32_t *tpair; uint32_t captpair;  /* per target: the previous frame's target, -1 */
    int32_t *cpair; uint32_t capcpair;  /* per instance: the previous instance it pairs with (also a cut one), -1 */
    uint8_t *cres; uint32_t capcres;    /* per instance: InterpCamResult of the pair (before any mid-alpha cut) */
    int32_t *lpair; uint32_t caplpair;  /* per light value: the previous value it interpolates from, or -1 - InterpLightResult */
    uint32_t lswap;                     /* ... paired values equal to another ordinal's previous value (InterpPerf.light_swap) */
    uint32_t cpair_sid;
    int cpair_ok;
    /* skinned-palette scope (Wave 2F.2): the skin store, beside the arena (never in it: skin data cannot overflow the
       frame, and the walk's record stream is unchanged). Filled by interp_skin_capture while the kick runs */
    uint32_t last_op;                   /* arena offset of the last REC_OP (a palette tag's, when its handler runs) */
    uint8_t *skb; uint32_t sklen, skcap;   /* payload: snapshots' parents / records / world matrices, records' bones /
                                              inverse binds (offset 0 is never a payload: "none") */
    SkSkel *sks; uint32_t nsks, capsks;    /* snapshots, in order of first tag */
    uint32_t *skh; uint32_t capskh;        /* skeleton address -> snapshot index + 1 (open addressing) */
    SkPal *skp; uint32_t nskp, capskp;     /* palette records, in tag order */
    uint32_t pclaims, pdraws;              /* the walk: palette claims, draws that took one with a record */
    /* ... paired with the previous frame (ip_skin_pair, cached for its submission id): per snapshot */
    SkPair *spr; uint32_t capspr;
    InterpBone *skbn; uint32_t capskbn;    /* prepared bones of the paired skeletons (grow-only) */
    uint32_t spair_sid;
    int spair_ok;
} Frame;

static Frame g_fr[3];
static int g_curr = -1, g_prev = -1, g_build = -1;
static int g_cap_on;        /* a submission is open (g_build) */
static int g_replaying;
static unsigned g_out_tex;  /* replay_screen[0] after the last successful replay */
static unsigned g_present_tex;   /* this present's debug-present output for the composite (interp_present_take) */
#ifdef ALBW_TEST_HOOKS
static void (*g_node_hook)(int node);
static void (*g_post_hook)(void);
static void (*g_patch_hook)(int node, InterpPatch *patch);
void interp_debug_set_node_hook(void (*fn)(int node)) { g_node_hook = fn; }
void interp_debug_set_post_hook(void (*fn)(void)) { g_post_hook = fn; }
void interp_debug_set_patch_hook(void (*fn)(int node, InterpPatch *patch)) { g_patch_hook = fn; }
#define IP_TEST_HOOK(h, ...) do { if (h) h(__VA_ARGS__); } while (0)
#else
#define IP_TEST_HOOK(h, ...) do { } while (0)   /* production: no hooks, no dispatch */
#endif

static InterpPerf g_perf;
static uint64_t ip_now_ns(void) { return SDL_GetTicksNS(); }

/* percentile rings (ALBW_INTERP_PERF) */
typedef struct { uint64_t v[INTERP_PERF_RING]; uint32_t n, at; } PerfRing;
static PerfRing g_ring[INTERP_PCT_COUNT];
static void ip_ring_put(int which, uint64_t ns) {
    PerfRing *r = &g_ring[which];
    r->v[r->at] = ns;
    r->at = (r->at + 1) % INTERP_PERF_RING;
    if (r->n < INTERP_PERF_RING) r->n++;
}

static void ip_tref_add(Frame *f, uint32_t tex) {
    if (!tex) return;
    if ((f->ntref + 1) * 2 > f->captref) {
        uint32_t ncap = f->captref ? f->captref * 2 : 256, *old = f->tref, ocap = f->captref;
        f->tref = calloc(ncap, sizeof *f->tref);
        if (!f->tref) abort();
        f->captref = ncap;
        f->ntref = 0;
        for (uint32_t i = 0; i < ocap; i++) if (old[i]) ip_tref_add(f, old[i]);
        free(old);
    }
    uint32_t m = f->captref - 1;
    for (uint32_t i = (tex * 2654435761u) & m;; i = (i + 1) & m) {
        if (f->tref[i] == tex) return;
        if (!f->tref[i]) { f->tref[i] = tex; f->ntref++; return; }
    }
}
static bool ip_tref_has(const Frame *f, uint32_t tex) {
    if (!f->captref || !tex) return false;
    uint32_t m = f->captref - 1;
    for (uint32_t i = (tex * 2654435761u) & m;; i = (i + 1) & m) {
        if (f->tref[i] == tex) return true;
        if (!f->tref[i]) return false;
    }
}

static Frame *ip_building(void) { return g_cap_on && g_build >= 0 ? &g_fr[g_build] : NULL; }

/* ================================================================== fence timeline + retirement queue
 *
 * Fence points have increasing serials; GL signals fences in submission order, so g_fence_done (every
 * point <= it has completed) only ever advances from the front of g_fq. A retired object records the
 * serial it waits for (`need`): the next point at retirement, raised to the point after every replay
 * while a retained frame still names it. g_ret_mx guards g_ret and g_fence_issued (other threads append
 * with the serial the GL thread will make next); fences themselves are made / polled on the GL thread. */

static pthread_mutex_t g_ret_mx = PTHREAD_MUTEX_INITIALIZER;
enum { RET_TEX = 1, RET_BUF, RET_VAO, RET_FBO };
typedef struct { uint8_t kind; unsigned name; uint64_t need; } Retired;
static Retired *g_ret; static size_t g_nret, g_capret;
typedef struct { uint64_t serial; InterpSync s; uint32_t tick; } FencePt;
static FencePt *g_fq; static size_t g_nfq, g_capfq;
static uint64_t g_fence_issued, g_fence_done;
static uint32_t g_maint_tick;          /* interp_frame_maintenance calls (no-sync grace) */
#ifdef ALBW_TEST_HOOKS
static int g_fences_on = 1;
void interp_debug_set_fences(int on) { g_fences_on = on != 0; }
#else
enum { g_fences_on = 1 };
#endif

/* GL thread: a fence point after every command issued so far */
static __attribute__((noinline)) uint64_t ip_fence_mark(void) {
    ip_gl_load();
    bool want = g_fences_on && igl_fence_sync && SDL_GL_GetCurrentContext();
    InterpSync s = want ? igl_fence_sync(IGL_SYNC_GPU_COMMANDS_COMPLETE, 0) : NULL;
    /* no sync object: its error is taken here (interpolation-only work), never left pending for the next capture
       window to blame its submission for. A null point is handled by ip_fence_poll (grace) */
    if (want && !s) (void)gl_err_drain();
    pthread_mutex_lock(&g_ret_mx);
    if (g_nfq == g_capfq) { g_capfq = g_capfq ? g_capfq * 2 : 16; g_fq = xrealloc(g_fq, g_capfq * sizeof *g_fq); }
    uint64_t serial = ++g_fence_issued;
    g_fq[g_nfq++] = (FencePt){serial, s, g_maint_tick};
    g_perf.fences++;
    pthread_mutex_unlock(&g_ret_mx);
    return serial;
}

/* GL thread: advance g_fence_done over the completed points (never waits) */
static __attribute__((noinline)) void ip_fence_poll(void) {
    bool no_ctx = SDL_GL_GetCurrentContext() == NULL;   /* shutdown: nothing left to wait for */
    size_t k = 0;
    for (; k < g_nfq; k++) {
        FencePt *p = &g_fq[k];
        bool done;
        if (no_ctx) done = true;
        else if (p->s) {
            GLenum r = igl_client_wait_sync(p->s, 0, 0);
            done = r == IGL_ALREADY_SIGNALED || r == IGL_CONDITION_SATISFIED;
        } else {
            /* no sync object on a live context: queued work may still read the object - a bounded grace
               of maintenance calls (host frames), never "already signalled" */
            done = (uint32_t)(g_maint_tick - p->tick) >= INTERP_NULL_FENCE_GRACE;
            if (done) g_perf.null_fence_grace++;
        }
        if (!done) break;
        if (p->s && !no_ctx && igl_delete_sync) igl_delete_sync(p->s);
        g_fence_done = p->serial;
    }
    if (k) {
        pthread_mutex_lock(&g_ret_mx);
        memmove(g_fq, g_fq + k, (g_nfq - k) * sizeof *g_fq);
        g_nfq -= k;
        pthread_mutex_unlock(&g_ret_mx);
    }
}

static __attribute__((noinline)) void ip_retire(int kind, unsigned name) {
    if (!name) return;
    pthread_mutex_lock(&g_ret_mx);
    if (g_nret == g_capret) { g_capret = g_capret ? g_capret * 2 : 64; g_ret = xrealloc(g_ret, g_capret * sizeof *g_ret); }
    /* the GPU may still read it from commands issued so far: the next fence point covers them */
    g_ret[g_nret++] = (Retired){(uint8_t)kind, name, g_fence_issued + 1};
    if (kind == RET_TEX) g_perf.tex_retired++;
    pthread_mutex_unlock(&g_ret_mx);
}
__attribute__((noinline)) void interp_retire_texture(unsigned tex) { ip_retire(RET_TEX, tex); }
void interp_retire_buffer(unsigned buf) { ip_retire(RET_BUF, buf); }
void interp_retire_vao(unsigned vao) { ip_retire(RET_VAO, vao); }
__attribute__((noinline)) void interp_retire_fbo(unsigned fbo) { ip_retire(RET_FBO, fbo); }
size_t interp_retire_pending(void) {
    pthread_mutex_lock(&g_ret_mx);
    size_t n = g_nret;
    pthread_mutex_unlock(&g_ret_mx);
    return n;
}

__attribute__((noinline)) int interp_active_texture_referenced(unsigned tex) {
    if (!tex) return 0;
    for (int i = 0; i < 3; i++)
        if (g_fr[i].state != FR_EMPTY && ip_tref_has(&g_fr[i], tex)) return 1;
    return 0;
}

/* GL thread (render lock): the renderer is about to change the storage of canonical texture `tex` IN PLACE (an upload,
   a texture-pack replacement, generated mip levels). Its object is never replaced: every frame naming it - retained or
   still being captured - is made ineligible instead, so a replay never samples content other than the canonical
   frame's. No replay can be running (replays hold the render lock and never upload: rrp_guard). */
__attribute__((noinline)) void interp_texture_mutated(unsigned tex) {
    if (!tex) return;
    for (int i = 0; i < 3; i++) {
        Frame *f = &g_fr[i];
        if (f->state == FR_EMPTY || !ip_tref_has(f, tex)) continue;
        if (f->state == FR_BUILDING) {
            if (g_cap_on && i == g_build) interp_cap_fail(INTERP_FB_TEX_MUTATED);
        } else if (f->eligible) {
            f->eligible = 0;
            f->why = INTERP_FB_TEX_MUTATED;
        }
    }
}

/* raise the wait point of every queued texture frame `only` (NULL: any retained frame) still names */
static void ip_retire_stamp(const Frame *only, uint64_t serial) {
    if (!serial) return;
    pthread_mutex_lock(&g_ret_mx);
    for (size_t i = 0; i < g_nret; i++) {
        Retired *r = &g_ret[i];
        if (r->kind != RET_TEX || r->need >= serial) continue;
        if (only ? ip_tref_has(only, r->name) : interp_active_texture_referenced(r->name)) r->need = serial;
    }
    pthread_mutex_unlock(&g_ret_mx);
}

/* GL thread: delete what is unreferenced and past its fence point */
static __attribute__((noinline)) void ip_retire_process(void) {
    ip_fence_poll();
    bool no_ctx = SDL_GL_GetCurrentContext() == NULL;
    bool need_mark = false;
    pthread_mutex_lock(&g_ret_mx);
    size_t k = 0;
    for (size_t i = 0; i < g_nret; i++) {
        Retired *r = &g_ret[i];
        if ((r->kind == RET_TEX && interp_active_texture_referenced(r->name)) || r->need > g_fence_done) {
            if (r->need > g_fence_issued) need_mark = true;   /* no point made yet that covers it */
            g_ret[k++] = *r;
            g_perf.retire_deferred++;
            continue;
        }
        GLuint n = r->name;
        if (no_ctx) continue;   /* the context (and its objects) are gone */
        switch (r->kind) {
        case RET_TEX: glDeleteTextures(1, &n); g_perf.tex_deleted++; break;
        case RET_BUF: glDeleteBuffers(1, &n); break;
        case RET_VAO: if (igl_delete_vertex_arrays) igl_delete_vertex_arrays(1, &n); break;
        case RET_FBO: glDeleteFramebuffers(1, &n); break;
        default: break;
        }
    }
    g_nret = k;
    pthread_mutex_unlock(&g_ret_mx);
    if (need_mark && !no_ctx) ip_fence_mark();
}

/* forget a frame's contents (keeps its allocations and GL buffers for reuse). Its texture references
   end here: the queued ones it names wait for the fence after its last replay. */
static void ip_frame_clear(Frame *f) {
    if (f->ntref && f->last_replay_fence) ip_retire_stamp(f, f->last_replay_fence);
    for (uint32_t i = 0; i < f->nsurf; i++)
        if (f->surf[i].seed) { render_replay_seed_free(f->surf[i].seed); f->surf[i].seed = 0; }
    f->state = FR_EMPTY;
    f->alen = 8;   /* offset 0 is never a record ("none") */
    f->vlen = f->ilen = 0;
    f->nnode = f->nsurf = 0;
    if (f->tref) memset(f->tref, 0, f->captref * sizeof *f->tref);
    f->ntref = 0;
    if (f->kkey) memset(f->kkey, 0, f->capkey * sizeof *f->kkey);
    f->nkey = 0;
    memset(f->last_blk, 0, sizeof f->last_blk);
    f->eligible = f->failed = 0;
    f->why = INTERP_FB_NONE;
    f->out_node = f->out_surf = -1;
    f->draws = f->kept = f->kept_draws = f->seeds_needed = f->ops = 0;
    f->ext_draws = f->kept_ext_draws = f->replayed_ext_draws = 0;
    f->last_replay_fence = 0;
    f->scoped = 0;
    f->nclaim = f->nseg = 0;
    f->nmkey = f->nmval = f->mdraws = 0;
    if (f->mkh) memset(f->mkh, 0, f->capmkh * sizeof *f->mkh);
    f->mpair_ok = 0;
    f->mpair_sid = 0;
    f->nctgt = f->ncinst = f->nev = f->nlgrp = f->nlval = f->ncand = 0;
    f->cmain = -1;
    f->ch3d = f->ceft = f->clit = 0;
    f->cpair_ok = 0;
    f->cpair_sid = 0;
    f->last_op = 0;
    f->sklen = 8;   /* offset 0 is never a payload ("none") */
    f->nsks = f->nskp = 0;
    if (f->skh) memset(f->skh, 0, f->capskh * sizeof *f->skh);
    f->pclaims = f->pdraws = 0;
    f->spair_ok = 0;
    f->spair_sid = 0;
}

/* ================================================================== capture */

__attribute__((noinline)) int interp_capturing(void) {
    Frame *f = ip_building();
    return f && !f->failed;
}

__attribute__((noinline)) void interp_cap_fail(InterpFallback why) {
    Frame *f = ip_building();
    if (!f || f->failed) return;
    f->failed = 1;
    f->why = why;
}

static size_t ip_align8(size_t n) { return (n + 7) & ~(size_t)7; }

/* append a record; returns its payload offset (0: overflow, the frame is failed) */
static __attribute__((noinline)) uint32_t ip_arena_put(Frame *f, uint16_t type, uint16_t kind, const void *p, size_t n) {
    size_t at = ip_align8(f->alen), need = at + sizeof(RecHdr) + ip_align8(n);
    if (need > g_arena_max || need > 0xFFFFFFF0u) { interp_cap_fail(INTERP_FB_OVERFLOW); return 0; }
    if (need > f->acap) {
        size_t c = f->acap ? f->acap : 65536;
        while (c < need) c *= 2;
        f->arena = xrealloc(f->arena, c);
        f->acap = c;
    }
    RecHdr h = {type, kind, (uint32_t)n};
    memcpy(f->arena + at, &h, sizeof h);
    if (n) memcpy(f->arena + at + sizeof h, p, n);
    if (ip_align8(n) > n) memset(f->arena + at + sizeof h + n, 0, ip_align8(n) - n);
    f->alen = need;
    return (uint32_t)(at + sizeof h);
}
static const RecHdr *ip_rec_hdr(const Frame *f, uint32_t off) { return (const RecHdr *)(const void *)(f->arena + off - sizeof(RecHdr)); }

__attribute__((noinline)) void interp_cap_chunk(uintptr_t addr, uint32_t size) {
    Frame *f = ip_building();
    if (!f || f->failed) return;
    struct { uint64_t addr; uint32_t size, pad; } c = {(uint64_t)addr, size, 0};
    ip_arena_put(f, REC_CHUNK, 0, &c, sizeof c);
}

__attribute__((noinline)) void interp_cap_op(const ROp *op, size_t len) {
    Frame *f = ip_building();
    if (!f || f->failed || !op) return;
    if (len > sizeof *op) len = sizeof *op;
    uint32_t off = ip_arena_put(f, REC_OP, op->type, op, len);
    if (off) {
        f->ops++;
        f->last_op = off;
    }
}

__attribute__((noinline)) void interp_cap_entry(const void *state, size_t n, int32_t surf_c, int32_t surf_d) {
    Frame *f = ip_building();
    if (!f || f->failed) return;
    uint8_t *tmp = xrealloc(NULL, n + 8);
    memcpy(tmp, &surf_c, 4);
    memcpy(tmp + 4, &surf_d, 4);
    memcpy(tmp + 8, state, n);
    ip_arena_put(f, REC_ENTRY, 0, tmp, n + 8);
    free(tmp);
}

__attribute__((noinline)) uint32_t interp_cap_block(int kind, const void *p, size_t n) {
    Frame *f = ip_building();
    if (!f || f->failed || kind < 0 || kind >= INTERP_BLK_COUNT) return 0;
    uint32_t last = f->last_blk[kind];
    if (last && ip_rec_hdr(f, last)->len == n && !memcmp(f->arena + last, p, n)) return last;
    uint32_t off = ip_arena_put(f, REC_BLOCK, (uint16_t)kind, p, n);
    if (off) f->last_blk[kind] = off;
    return off;
}

__attribute__((noinline)) uint32_t interp_cap_keyed(uint64_t key, const void *p, size_t n) {
    Frame *f = ip_building();
    if (!f || f->failed || !key) return 0;
    if ((f->nkey + 1) * 2 > f->capkey) {
        uint32_t ocap = f->capkey, ncap = ocap ? ocap * 2 : 64;
        uint64_t *ok = f->kkey;
        uint32_t *oo = f->koff;
        f->kkey = calloc(ncap, sizeof *f->kkey);
        f->koff = calloc(ncap, sizeof *f->koff);
        if (!f->kkey || !f->koff) abort();
        f->capkey = ncap;
        for (uint32_t i = 0; i < ocap; i++) {
            if (!ok[i]) continue;
            uint32_t j = (uint32_t)(ok[i] * 0x9E3779B97F4A7C15ull >> 32) & (ncap - 1);
            while (f->kkey[j]) j = (j + 1) & (ncap - 1);
            f->kkey[j] = ok[i];
            f->koff[j] = oo[i];
        }
        free(ok);
        free(oo);
    }
    uint32_t m = f->capkey - 1, j = (uint32_t)(key * 0x9E3779B97F4A7C15ull >> 32) & m;
    for (; f->kkey[j]; j = (j + 1) & m)
        if (f->kkey[j] == key) return f->koff[j];
    uint32_t off = ip_arena_put(f, REC_KEYED, 0, p, n);
    if (!off) return 0;
    f->kkey[j] = key;
    f->koff[j] = off;
    f->nkey++;
    return off;
}
const uint8_t *interp_cap_arena(void) {
    Frame *f = ip_building();
    return f ? f->arena : NULL;
}

/* ---------------------------------------------------------------- skin store (skinned-palette scope, Wave 2F.2)
 * Per frame, beside the arena, with its own budget: INTERP_SKIN_MAX_SKELS snapshots, INTERP_SKIN_MAX_RECS records and
 * INTERP_SKIN_MAX_BYTES of payload (at most ALBW_INTERP_ARENA_MB / 8, so a small test arena keeps a small store). Past
 * it a capture stores a fixed-size refused record (INTERP_PALCAP_BUDGET) and the store does not grow; past the record
 * cap the tag is only counted. Nothing here can fail the frame. */
static uint32_t ip_skin_limit(void) {
    size_t lim = g_arena_max / 8;
    return lim < INTERP_SKIN_MAX_BYTES ? (uint32_t)lim : INTERP_SKIN_MAX_BYTES;
}
/* room for n payload bytes (4-aligned); returns the offset, 0 past the budget */
static uint32_t ip_skin_alloc(Frame *f, size_t n) {
    uint32_t at = (f->sklen + 3u) & ~3u;
    if (n > ip_skin_limit() || at > ip_skin_limit() - n) return 0;
    if (at + n > f->skcap) {
        uint32_t c = f->skcap ? f->skcap : 65536;
        while (c < at + n) c *= 2;
        f->skb = xrealloc(f->skb, c);
        f->skcap = c;
    }
    f->sklen = at + (uint32_t)n;
    return at;
}
static uint32_t ip_skh_slot(uint32_t skel, uint32_t cap) { return (skel * 2654435761u >> 7) & (cap - 1); }
static int32_t ip_skel_find(const Frame *f, uint32_t skel) {
    if (!f->capskh) return -1;
    for (uint32_t m = f->capskh - 1, i = ip_skh_slot(skel, f->capskh);; i = (i + 1) & m) {
        if (!f->skh[i]) return -1;
        if (f->sks[f->skh[i] - 1].skel == skel) return (int32_t)f->skh[i] - 1;
    }
}
static void ip_skh_put(Frame *f, uint32_t skel, uint32_t ix) {
    if ((f->nsks + 1) * 2 > f->capskh) {   /* rebuild at twice the size (the snapshots keep their indices) */
        uint32_t ncap = f->capskh ? f->capskh * 2 : 64;
        free(f->skh);
        f->skh = calloc(ncap, sizeof *f->skh);
        if (!f->skh) abort();
        f->capskh = ncap;
        for (uint32_t k = 0; k < f->nsks; k++)
            if (k != ix) ip_skh_put(f, f->sks[k].skel, k);
    }
    uint32_t m = f->capskh - 1, i = ip_skh_slot(skel, f->capskh);
    while (f->skh[i]) i = (i + 1) & m;
    f->skh[i] = ix + 1;
}
/* a skeleton's snapshot: the existing one (identity on reuse: MODEL_MULTI / RES_MULTI, order-independent) or a new one;
   -1: past the budget */
static int32_t ip_skel_get(Frame *f, const InterpSkinSkelSrc *s, uint32_t res) {
    int32_t ix = ip_skel_find(f, s->skel);
    if (ix >= 0) {
        SkSkel *e = &f->sks[ix];
        if (s->model && s->model_mtx) {
            if (!e->model) {   /* the first known model (a tag of an unknown model came first) */
                e->model = s->model;
                memcpy(e->model_mtx, s->model_mtx, sizeof e->model_mtx);
            } else if (e->model != s->model && !(e->flags & INTERP_SKEL_MODEL_MULTI)) {
                e->flags |= INTERP_SKEL_MODEL_MULTI;
                g_perf.skin_model_multi++;
            }
        }
        if (res) {
            if (!e->res) e->res = res;
            else if (e->res != res && !(e->flags & INTERP_SKEL_RES_MULTI)) {
                e->flags |= INTERP_SKEL_RES_MULTI;
                e->res2 = res;
                g_perf.skin_res_multi++;
            }
        }
        return ix;
    }
    size_t nb = (size_t)s->nbones;
    if (f->nsks >= INTERP_SKIN_MAX_SKELS || s->nbones < 1 || s->nbones > INTERP_SKIN_MAX_BONES) return -1;
    uint32_t save = f->sklen;
    uint32_t op = ip_skin_alloc(f, nb * 2), orc = op ? ip_skin_alloc(f, nb * 0x40) : 0, ow = orc ? ip_skin_alloc(f, nb * 48) : 0;
    if (!ow) { f->sklen = save; return -1; }
    memcpy(f->skb + op, s->parent, nb * 2);
    memcpy(f->skb + orc, s->rec, nb * 0x40);
    memcpy(f->skb + ow, s->w, nb * 48);
    if (f->nsks == f->capsks) {
        f->capsks = f->capsks ? f->capsks * 2 : 32;
        f->sks = xrealloc(f->sks, f->capsks * sizeof *f->sks);
    }
    SkSkel *e = &f->sks[f->nsks];
    memset(e, 0, sizeof *e);
    e->skel = s->skel;
    e->res = res;
    e->nbones = (uint16_t)s->nbones;
    e->mode = (uint8_t)s->mode;
    e->parent = op;
    e->rec = orc;
    e->w = ow;
    if (s->model && s->model_mtx) {
        e->model = s->model;
        memcpy(e->model_mtx, s->model_mtx, sizeof e->model_mtx);
    }
    ix = (int32_t)f->nsks++;
    ip_skh_put(f, s->skel, (uint32_t)ix);
    g_perf.skel_caps++;
    if ((uint64_t)s->nbones > g_perf.nbones_max) g_perf.nbones_max = (uint64_t)s->nbones;
    return ix;
}
__attribute__((noinline)) int interp_skin_capture(const InterpSkinSkelSrc *s, const InterpSkinPalSrc *p,
                                                  const uint16_t *bones, const float *inv_bind) {
    Frame *f = ip_building();
    if (!f || f->failed || !p) return -1;
    if (f->nskp >= INTERP_SKIN_MAX_RECS) { g_perf.pal_budget_dropped++; return -1; }
    SkPal r;
    memset(&r, 0, sizeof r);
    r.skel = -1;
    r.skel_addr = p->skel;
    r.mesh = p->mesh;
    r.res = p->res;
    r.model = p->model;
    r.tag_off = f->last_op;
    r.idx = p->idx;
    r.path = p->path;
    r.kind = p->kind;
    r.start = p->start;
    r.nb = p->nb;
    r.status = (uint8_t)(p->status < INTERP_PALCAP_COUNT ? p->status : INTERP_PALCAP_BOUNDS);
    if (!s && r.status == INTERP_PALCAP_OK) r.status = INTERP_PALCAP_BOUNDS;
    if (s) {
        r.skel = ip_skel_get(f, s, p->res);
        if (r.skel < 0 && r.status == INTERP_PALCAP_OK) r.status = INTERP_PALCAP_BUDGET;
    }
    if (r.status == INTERP_PALCAP_OK) {
        int smooth = (r.kind & 3) != 0 && (r.kind & 1) != 0;
        if (!bones || r.nb < 1 || r.nb > INTERP_PALETTE_MAX || (smooth && !inv_bind)) {
            r.status = INTERP_PALCAP_BOUNDS;
        } else {
            uint32_t save = f->sklen;
            r.bones = ip_skin_alloc(f, (size_t)r.nb * 2);
            if (r.bones && smooth) r.ib = ip_skin_alloc(f, (size_t)r.nb * 48);
            if (!r.bones || (smooth && !r.ib)) {
                f->sklen = save;
                r.bones = r.ib = 0;
                r.status = INTERP_PALCAP_BUDGET;
            } else {
                memcpy(f->skb + r.bones, bones, (size_t)r.nb * 2);
                if (smooth) memcpy(f->skb + r.ib, inv_bind, (size_t)r.nb * 48);
            }
        }
    }
    if (f->nskp == f->capskp) {
        f->capskp = f->capskp ? f->capskp * 2 : 64;
        f->skp = xrealloc(f->skp, f->capskp * sizeof *f->skp);
    }
    f->skp[f->nskp] = r;
    g_perf.pal_caps++;
    if (r.status != INTERP_PALCAP_OK) g_perf.pal_refused[r.status]++;
    return (int)f->nskp++;
}

__attribute__((noinline)) int interp_cap_surface(const InterpSurfDesc *d) {
    Frame *f = ip_building();
    if (!f || f->failed) return -1;
    for (uint32_t i = f->nsurf; i-- > 0;) {
        const InterpSurfDesc *e = &f->surf[i].d;
        if (e->key == d->key && e->addr == d->addr && e->w == d->w && e->h == d->h && e->ph == d->ph &&
            e->fmt == d->fmt && e->depth == d->depth && e->display == d->display && e->scale == d->scale)
            return (int)i;
    }
    if (f->nsurf == f->capsurf) {
        f->capsurf = f->capsurf ? f->capsurf * 2 : 32;
        f->surf = xrealloc(f->surf, f->capsurf * sizeof *f->surf);
    }
    Surf *s = &f->surf[f->nsurf];
    memset(s, 0, sizeof *s);
    s->d = *d;
    return (int)f->nsurf++;
}

__attribute__((noinline)) int interp_cap_first_touch(int surf, int how) {
    Frame *f = ip_building();
    if (!f || f->failed || surf < 0 || (uint32_t)surf >= f->nsurf) return 0;
    Surf *s = &f->surf[surf];
    if (s->touched) return 0;
    s->touched = 1;
    return s->ver == 0 && how != INTERP_TOUCH_FULL && g_seed_on;
}

__attribute__((noinline)) void interp_cap_seed(int surf, uintptr_t seed) {
    Frame *f = ip_building();
    if (!f || surf < 0 || (uint32_t)surf >= f->nsurf) { if (seed) render_replay_seed_free(seed); return; }
    Surf *s = &f->surf[surf];
    if (s->seed) render_replay_seed_free(s->seed);
    s->seed = seed;
    g_perf.seeds_taken++;
}

static __attribute__((noinline)) int64_t ip_stage_put(Frame *f, uint8_t **buf, size_t *len, size_t *cap, const void *src, size_t n) {
    if (!f || f->failed) return -1;
    size_t at = (*len + 15) & ~(size_t)15;
    if (at + n > g_stage_max || at + n > 0x7FFFFFF0u) { interp_cap_fail(INTERP_FB_OVERFLOW); return -1; }
    if (at + n > *cap) {
        size_t c = *cap ? *cap : 1u << 20;
        while (c < at + n) c *= 2;
        *buf = xrealloc(*buf, c);
        *cap = c;
    }
    if (at > *len) memset(*buf + *len, 0, at - *len);
    if (n) memcpy(*buf + at, src, n);
    *len = at + n;
    return (int64_t)at;
}
__attribute__((noinline)) int64_t interp_cap_vtx(const void *src, size_t n) {
    Frame *f = ip_building();
    return f ? ip_stage_put(f, &f->vst, &f->vlen, &f->vcap, src, n) : -1;
}
__attribute__((noinline)) int64_t interp_cap_idx(const void *src, size_t n) {
    Frame *f = ip_building();
    return f ? ip_stage_put(f, &f->ist, &f->ilen, &f->icap, src, n) : -1;
}

static Node *ip_node_new(Frame *f, uint8_t type, uint32_t rec) {
    if (f->nnode == f->capnode) {
        f->capnode = f->capnode ? f->capnode * 2 : 1024;
        f->node = xrealloc(f->node, f->capnode * sizeof *f->node);
    }
    Node *n = &f->node[f->nnode++];
    memset(n, 0, sizeof *n);
    n->type = type;
    n->rec = rec;
    return n;
}
static bool ip_surf_ok(const Frame *f, int32_t s) { return s >= 0 && (uint32_t)s < f->nsurf; }
static void ip_node_read(Frame *f, Node *n, int32_t s) {
    if (!ip_surf_ok(f, s)) return;
    for (int k = 0; k < n->nr; k++)
        if (n->r[k].surf == s) return;   /* the same version read twice */
    if (n->nr >= 6) { interp_cap_fail(INTERP_FB_UNCAPTURED_DRAW); return; }
    n->r[n->nr++] = (NodeR){s, f->surf[s].ver};
}
static void ip_node_write(Frame *f, Node *n, int32_t s, int load) {
    if (!ip_surf_ok(f, s) || n->nw >= 2) return;
    f->surf[s].ver++;
    n->w[n->nw++] = (NodeW){s, f->surf[s].ver, (uint8_t)(load != 0)};
}

__attribute__((noinline)) void interp_cap_fill(const InterpFill *fl) {
    Frame *f = ip_building();
    if (!f || f->failed || !ip_surf_ok(f, fl->surf)) return;
    uint32_t off = ip_arena_put(f, REC_FILL, 0, fl, sizeof *fl);
    if (!off) return;
    Node *n = ip_node_new(f, REC_FILL, off);
    ip_node_write(f, n, fl->surf, 0);   /* whole-surface clear: no load */
}

__attribute__((noinline)) void interp_cap_blit(const InterpBlit *b) {
    Frame *f = ip_building();
    if (!f || f->failed || !ip_surf_ok(f, b->src) || !ip_surf_ok(f, b->dst)) return;
    InterpBlit bb = *b;
    bb.post_clear = 0;   /* replayed by its own CLEAR node */
    uint32_t off = ip_arena_put(f, REC_BLIT, b->kind, &bb, sizeof bb);
    if (!off) return;
    Node *n = ip_node_new(f, REC_BLIT, off);
    ip_node_read(f, n, b->src);
    ip_node_write(f, n, b->dst, !b->full_dst);
    if (!b->post_clear) return;
    /* the scissor clear of the copied rows: a new version of the source over the rest of it */
    InterpClear c = {b->src, {b->pc[0], b->pc[1], b->pc[2], b->pc[3]}};
    off = ip_arena_put(f, REC_CLEAR, 0, &c, sizeof c);
    if (!off) return;
    n = ip_node_new(f, REC_CLEAR, off);
    ip_node_write(f, n, b->src, 1);
}

__attribute__((noinline)) void interp_cap_draw(const InterpDraw *d) {
    Frame *f = ip_building();
    if (!f || f->failed) return;
    bool cw = (d->rw & INTERP_RW_C_WRITE) != 0, dw = (d->rw & INTERP_RW_D_WRITE) != 0;
    bool dr = (d->rw & INTERP_RW_D_READ) != 0;
    /* Sampling a texture attached to the bound draw framebuffer is an undefined feedback loop in core GL
       (GL 3.3 core §4.4.3, GLES 3.2 §9.3.1) whatever the write masks say: never replay it. That includes the
       2D texture a cube unit leaves bound on its own unit (PAIR_RTT) */
    for (int i = 0; i < 3; i++) {
        const InterpUnit *u = &d->unit[i];
        int32_t s = u->mode == INTERP_UNIT_RTT ? u->surf
                  : u->mode == INTERP_UNIT_CUBE && u->pair == INTERP_PAIR_RTT ? u->pair_surf : -1;
        if (s < 0) continue;
        if (s == d->surf_c || s == d->surf_d) { interp_cap_fail(INTERP_FB_UNCAPTURED_DRAW); return; }
    }
    uint32_t off = ip_arena_put(f, REC_DRAW, (uint16_t)d->kind, d, sizeof *d);
    if (!off) return;
    Node *n = ip_node_new(f, REC_DRAW, off);
    for (int i = 0; i < 3; i++) {
        const InterpUnit *u = &d->unit[i];
        if (u->mode == INTERP_UNIT_RTT) ip_node_read(f, n, u->surf);
        else if (u->mode == INTERP_UNIT_TEX2D || u->mode == INTERP_UNIT_CUBE) ip_tref_add(f, u->tex);
        if (u->mode == INTERP_UNIT_CUBE && u->pair == INTERP_PAIR_TEX) ip_tref_add(f, u->pair_tex);
        /* the surface a cube unit leaves bound in 2D: replayed bound to its twin at this version */
        if (u->mode == INTERP_UNIT_CUBE && u->pair == INTERP_PAIR_RTT) ip_node_read(f, n, u->pair_surf);
    }
    /* a written attachment: blends / tests against what it held (load). A colour attachment masked off is a read
       of its current version (conservative). The depth / stencil attachment is a dependency only when the draw
       tests or writes it: with both tests off (and so no depth / stencil writes) nothing of it reaches the
       output - no node read. The replay still attaches its twin (ip_closure, render_replay_draw): the framebuffer
       the draw rasterises into has the attachments the canonical one had */
    if (ip_surf_ok(f, d->surf_c)) { if (cw) ip_node_write(f, n, d->surf_c, 1); else ip_node_read(f, n, d->surf_c); }
    if (ip_surf_ok(f, d->surf_d)) { if (dw) ip_node_write(f, n, d->surf_d, 1); else if (dr) ip_node_read(f, n, d->surf_d); }
    f->draws++;
    if (d->kind == INTERP_DRAW_EXT) f->ext_draws++;
    g_perf.draws_captured++;
}

/* ================================================================== submissions */

static void ip_perf_fallback(InterpFallback why) {
    if ((unsigned)why < INTERP_FB_COUNT) g_perf.fallback[why]++;
}

__attribute__((noinline)) void interp_submission_abort(void) {
    if (!g_cap_on) return;
    render_cap_end();   /* closes the GL error window (the frame is dropped anyway) */
    g_cap_on = 0;
    if (g_build >= 0) ip_frame_clear(&g_fr[g_build]);
    g_build = -1;
    g_perf.aborted++;
}

__attribute__((noinline)) void interp_submission_begin(uint32_t submission_id) {
    ip_cfg_load();
    if (!g_enabled || g_replaying) return;
    if (g_cap_on) interp_submission_abort();
    int b = 0;
    while (b == g_curr || b == g_prev) b++;
    Frame *f = &g_fr[b];
    ip_frame_clear(f);
    f->state = FR_BUILDING;
    f->submission_id = submission_id;
    f->cfg_gen = interp_cfg_gen();
    f->inval_gen = interp_inval_gen();
    f->t_begin = ip_now_ns();
    g_build = b;
    g_cap_on = 1;
    g_perf.submissions++;
    render_cap_entry();   /* inherited targets and logical state */
}

/* exact dependency closure of the top output (see interp.h) */
static __attribute__((noinline)) void ip_closure(Frame *f, uintptr_t top_display) {
    f->out_node = -1;
    for (uint32_t i = f->nnode; i-- > 0;) {
        const Node *n = &f->node[i];
        if (n->type != REC_BLIT || !n->nw) continue;
        const Surf *s = &f->surf[n->w[0].surf];
        if (s->d.display && s->d.addr == top_display) { f->out_node = (int32_t)i; f->out_surf = n->w[0].surf; break; }
    }
    if (f->out_node < 0) { f->eligible = 0; f->why = INTERP_FB_NO_OUTPUT; return; }
    /* needed (surface, version) bitmap: versions 0 .. surf.ver of every surface */
    uint32_t total = 0;
    for (uint32_t i = 0; i < f->nsurf; i++) { f->surf[i].need_base = total; total += f->surf[i].ver + 1; f->surf[i].used = 0; }
    uint8_t *need = calloc(total ? total : 1, 1);
    if (!need) abort();
#define NEED(s, v) need[f->surf[s].need_base + (v)]
    for (uint32_t i = 0; i < f->nnode; i++) f->node[i].keep = 0;
    for (int32_t i = f->out_node; i >= 0; i--) {
        Node *n = &f->node[i];
        bool keep = i == f->out_node;
        for (int k = 0; k < n->nw && !keep; k++) keep = NEED(n->w[k].surf, n->w[k].ver) != 0;
        if (!keep) continue;
        n->keep = 1;
        for (int k = 0; k < n->nw; k++) {
            f->surf[n->w[k].surf].used = 1;
            if (n->w[k].load) NEED(n->w[k].surf, n->w[k].ver - 1) = 1;
        }
        for (int k = 0; k < n->nr; k++) {
            f->surf[n->r[k].surf].used = 1;
            NEED(n->r[k].surf, n->r[k].ver) = 1;
        }
    }
    /* a kept draw's depth / stencil attachment it neither tests nor writes is no node read (no version of it is
       needed, so no seed), but the replay binds the same attachments as the canonical draw (render_replay_draw): the
       surface gets a twin, whatever it holds */
    for (uint32_t i = 0; i < f->nnode; i++) {
        if (!f->node[i].keep || f->node[i].type != REC_DRAW) continue;
        InterpDraw d;
        memcpy(&d, f->arena + f->node[i].rec, sizeof d);
        if (ip_surf_ok(f, d.surf_d)) f->surf[d.surf_d].used = 1;
    }
    f->eligible = 1;
    for (uint32_t s = 0; s < f->nsurf; s++) {
        Surf *sf = &f->surf[s];
        sf->need0 = NEED(s, 0) && sf->used;
        if (!sf->need0) continue;
        if (sf->seed) { f->seeds_needed++; continue; }
        f->eligible = 0;
        f->why = INTERP_FB_UNCAPTURED_DEP;
    }
#undef NEED
    free(need);
    for (uint32_t i = 0; i < f->nnode; i++) {
        if (!f->node[i].keep) continue;
        f->kept++;
        if (f->node[i].type != REC_DRAW) continue;
        f->kept_draws++;
        if (ip_rec_hdr(f, f->node[i].rec)->kind == INTERP_DRAW_EXT) f->kept_ext_draws++;
    }
}

/* ================================================================== Phase 1 scopes (interp.h; SPEC 6.1, 6.2) */

static uint32_t ip_mkey_slot(uint32_t model, uint8_t reg, uint32_t mask) {
    return (uint32_t)((((uint64_t)model << 8) | reg) * 0x9E3779B97F4A7C15ull >> 32) & mask;
}
static int32_t ip_mkey_find(const Frame *f, uint32_t model, uint8_t reg) {
    if (!f->capmkh) return -1;
    uint32_t m = f->capmkh - 1;
    for (uint32_t j = ip_mkey_slot(model, reg, m);; j = (j + 1) & m) {
        uint32_t k = f->mkh[j];
        if (!k) return -1;
        if (f->mkey[k - 1].model == model && f->mkey[k - 1].reg == reg) return (int32_t)(k - 1);
    }
}
static int32_t ip_mkey_add(Frame *f, uint32_t model, uint32_t res, uint8_t reg) {
    if ((f->nmkey + 1) * 2 > f->capmkh) {   /* rebuilt at twice the size, at most half full */
        f->capmkh = f->capmkh ? f->capmkh * 2 : 64;
        f->mkh = xrealloc(f->mkh, f->capmkh * sizeof *f->mkh);
        memset(f->mkh, 0, f->capmkh * sizeof *f->mkh);
        for (uint32_t k = 0; k < f->nmkey; k++) {
            uint32_t j = ip_mkey_slot(f->mkey[k].model, f->mkey[k].reg, f->capmkh - 1);
            while (f->mkh[j]) j = (j + 1) & (f->capmkh - 1);
            f->mkh[j] = k + 1;
        }
    }
    if (f->nmkey == f->capmkey) {
        f->capmkey = f->capmkey ? f->capmkey * 2 : 64;
        f->mkey = xrealloc(f->mkey, f->capmkey * sizeof *f->mkey);
    }
    uint32_t k = f->nmkey++;
    f->mkey[k] = (MKey){model, res, reg, 0, {0, 0}, -1, 0};
    uint32_t j = ip_mkey_slot(model, reg, f->capmkh - 1);
    while (f->mkh[j]) j = (j + 1) & (f->capmkh - 1);
    f->mkh[j] = k + 1;
    return (int32_t)k;
}
/* the key's value equal (bit for bit) to the 12 floats at arena offset voff, appended to its list if new */
static int32_t ip_mval_get(Frame *f, int32_t key, uint32_t voff) {
    MKey *k = &f->mkey[key];
    int32_t last = -1;
    for (int32_t v = k->first; v >= 0; last = v, v = f->mval[v].next)
        if (!memcmp(f->arena + f->mval[v].voff, f->arena + voff, 12 * sizeof(float))) return v;
    if (f->nmval == f->capmval) {
        f->capmval = f->capmval ? f->capmval * 2 : 64;
        f->mval = xrealloc(f->mval, f->capmval * sizeof *f->mval);
    }
    int32_t v = (int32_t)f->nmval++;
    f->mval[v] = (MVal){(uint32_t)key, voff, -1};
    if (last >= 0) f->mval[last].next = v;
    else k->first = v;
    k->nval++;
    return v;
}

/* the registers a scope's tag claims (the palette scope: 3 per matrix, from the tag) */
static int ip_scope_span(int scope) { return scope == IP_SCOPE_MODEL ? 3 : 0; }

/* a claim of `scope` over c[reg .. reg + count - 1] written by the given segments (their floats in the arena) */
static __attribute__((noinline)) int32_t ip_claim_new(Frame *f, int scope, int post, uint8_t reg, uint8_t count, uint32_t a,
                                                      uint32_t b, const IpSeg *segs, uint32_t nseg) {
    if (f->nclaim == f->capclaim) {
        f->capclaim = f->capclaim ? f->capclaim * 2 : 64;
        f->claim = xrealloc(f->claim, f->capclaim * sizeof *f->claim);
    }
    if (f->nseg + nseg > f->capseg) {
        while (f->nseg + nseg > f->capseg) f->capseg = f->capseg ? f->capseg * 2 : 64;
        f->seg = xrealloc(f->seg, f->capseg * sizeof *f->seg);
    }
    memcpy(f->seg + f->nseg, segs, nseg * sizeof *segs);
    int32_t key = -1;
    if (scope == IP_SCOPE_MODEL) {
        key = ip_mkey_find(f, a, reg);
        if (key < 0) key = ip_mkey_add(f, a, b, reg);
        else if (f->mkey[key].res != b) f->mkey[key].collided = 1;
    }
    f->claim[f->nclaim] = (IpClaim){(uint8_t)scope, (uint8_t)(post != 0), reg, count, a, b, key, f->nseg, nseg, 0, 0, {0, 0}};
    f->nseg += nseg;
    return (int32_t)f->nclaim++;
}

/* ---------------------------------------------------------------- palette scope: the walk's rules (interp.h, 2F.2 S3) */
#define IP_VERTL_LIGHTS 1   /* vertex lights a draw runs: min(i0.x, 7) + 1 (render/h3d.c vertex_lights). render.c never
                               uploads i0 (no glUniform for it: GL's default 0 at link), so every draw has one light,
                               c79..c84; a draw with n lights would read c[85 - 6 n .. 84] */
/* skeleton ix (or, when -1, the snapshot of skeleton address addr) invalid for this frame: the first reason sticks */
static void ip_skel_inval(Frame *f, int32_t ix, uint32_t addr, InterpSkinResult why) {
    if (ix < 0) ix = ip_skel_find(f, addr);
    if (ix < 0 || (uint32_t)ix >= f->nsks || f->sks[ix].why) return;
    f->sks[ix].why = (uint8_t)why;
    g_perf.skin_inval[why]++;
}
/* the capture's refusals: bounds / budget / kind snap the whole skeleton; a bone range only that record when it has one
   entry (no vertex blends it with another bone), else the whole skeleton (plan A6) */
static void ip_pal_refusals(Frame *f) {
    for (uint32_t i = 0; i < f->nsks; i++) {
        f->sks[i].why = 0;
        f->sks[i].ndraw = 0;
    }
    for (uint32_t i = 0; i < f->nskp; i++) {
        SkPal *r = &f->skp[i];
        r->claimed = r->verb = 0;
        r->ndraw = 0;
        r->claim = -1;
        switch (r->status) {
        case INTERP_PALCAP_OK: break;
        case INTERP_PALCAP_BONE_RANGE:
            if (r->nb == 1) {
                r->verb = 1;
                g_perf.pal_bone_range++;
            } else {
                ip_skel_inval(f, r->skel, r->skel_addr, INTERP_SKIN_SNAP_BONE_RANGE);
            }
            break;
        case INTERP_PALCAP_KIND: ip_skel_inval(f, r->skel, r->skel_addr, INTERP_SKIN_SNAP_KIND); break;
        case INTERP_PALCAP_BUDGET: ip_skel_inval(f, r->skel, r->skel_addr, INTERP_SKIN_SNAP_BUDGET); break;
        default: ip_skel_inval(f, r->skel, r->skel_addr, INTERP_SKIN_SNAP_BOUNDS); break;
        }
    }
}
/* a palette claim's floats against the palette its record rebuilds from the skeleton's snapshot (interp_skin_palette,
   the game's own order of operations: bit for bit). Unequal: the skeleton snaps (MISMATCH); a rebuild that is refused
   or out of range: BOUNDS */
static void ip_pal_validate(Frame *f, const IpClaim *cl) {
    const SkPal *r = &f->skp[cl->key];
    if (r->status != INTERP_PALCAP_OK || r->skel < 0) return;
    const SkSkel *sk = &f->sks[r->skel];
    uint16_t bones[INTERP_PALETTE_MAX];
    float ib[INTERP_PALETTE_MAX * 12], pal[INTERP_PALETTE_MAX * 12];
    int nb = r->nb <= INTERP_PALETTE_MAX ? r->nb : INTERP_PALETTE_MAX;
    memcpy(bones, f->skb + r->bones, (size_t)nb * sizeof *bones);
    if (r->ib) memcpy(ib, f->skb + r->ib, (size_t)nb * 12 * sizeof(float));
    int n = interp_skin_palette(r->kind, nb, bones, r->ib ? ib : NULL, (const float *)(const void *)(f->skb + sk->w),
                                sk->nbones, pal);
    if (n < 1 || 3 * n != cl->count) { ip_skel_inval(f, r->skel, 0, INTERP_SKIN_SNAP_BOUNDS); return; }
    for (uint32_t k = 0; k < cl->nseg; k++) {
        const IpSeg *sg = &f->seg[cl->seg0 + k];
        if (memcmp(f->arena + sg->voff, pal + 4 * (sg->reg - cl->reg), (size_t)sg->count * 4 * sizeof(float))) {
            ip_skel_inval(f, r->skel, 0, INTERP_SKIN_SNAP_MISMATCH);
            return;
        }
    }
}
/* a palette tag whose write the walk did not find (or of an unknown layout): no claim, and no register is the active
   claim's any more. Its skeleton snaps - its draws cannot be told from the skeleton's (MISMATCH); a tag without a record
   (past the store's record cap) - BUDGET */
static void ip_pal_orphan(Frame *f, int32_t rec, uint32_t skel) {
    g_perf.pal_orphans++;
    if (rec >= 0) ip_skel_inval(f, f->skp[rec].skel, f->skp[rec].skel_addr, INTERP_SKIN_SNAP_MISMATCH);
    else ip_skel_inval(f, -1, skel, INTERP_SKIN_SNAP_BUDGET);
}
/* the draw's skinning: 1 when its program reads the palette (smooth or rigid skinning: c25 .. c84 by bone index), 0
   when it reads only UnivReg[0] (c25..c27, the model or a kind-0 matrix: render/h3d.c skin_rigid without b2). The
   variant's H3D_SKIN (-ss / -s2 always smooth, -rs rigid by b2, any / -u2 smooth by b1 or rigid by b2) and the draw's
   bools; no state block or VSF block: 1 (as if it read them all) */
static int ip_draw_skinned(const Frame *f, uint32_t vsf, const uint8_t *p) {
    uint32_t stb, vsb;
    memcpy(&stb, p + offsetof(InterpDraw, blk) + INTERP_BLK_STATE * sizeof(uint32_t), sizeof stb);
    if (!vsf || !stb || ip_rec_hdr(f, stb)->len < render_cap_state_size()) return 1;
    memcpy(&vsb, f->arena + vsf + IP_VSB_OFF, sizeof vsb);
    int skin = render_cap_state_variant(f->arena + stb) & 7;
    if (skin == H3D_SKIN_SS || skin == H3D_SKIN_S2) return 1;
    if (skin == H3D_SKIN_RS) return (int)(vsb >> 2 & 1);
    return (vsb & 6u) != 0;
}
/* the draw reads a register of the claim that is still the claim's own (c25..c27 unskinned, any of them skinned) */
static int ip_draw_reads_claim(const Frame *f, const IpClaim *cl, int32_t pc, const int32_t *own, int skinned) {
    (void)f;
    int hi = skinned ? RENDER_VS_FLOATS : 28;
    for (int r = cl->reg; r < cl->reg + cl->count && r < hi; r++)
        if (r >= 25 && own[r] == pc) return 1;
    return 0;
}
/* an RPROG_H3D_DEFAULT draw (node n, VSF block vsf, record payload p) against the active palette claim pc. took_model:
   the draw took an intact model-scope claim. A draw that reads registers of the claim but does not take it (stale, or the
   claim partly overwritten, before or after another draw took it) shows them as the current frame wrote them while the
   skeleton's other draws are patched: its skeleton snaps (never a partial skeleton). A draw that reads none of them (an
   unskinned draw whose c25..c27 another write replaced: the wall strip, an unskinned model's matrix) is not the
   skeleton's */
static void ip_pal_draw(Frame *f, uint32_t n, int32_t pc, uint32_t vsf, const uint8_t *p, int took_model, const int32_t *own) {
    IpClaim *cl = &f->claim[pc];
    unsigned nown = 0;
    for (int r = cl->reg; r < cl->reg + cl->count; r++) nown += own[r] == pc;
    if (!nown) return;   /* wholly superseded */
    int skinned = ip_draw_skinned(f, vsf, p);
    int reads = ip_draw_reads_claim(f, cl, pc, own, skinned);
    if (nown == cl->count) {   /* intact: the draw's if its registers are the claimed writes bit for bit */
        bool same = vsf != 0;
        for (uint32_t s = 0; s < cl->nseg && same; s++) {
            const IpSeg *sg = &f->seg[cl->seg0 + s];
            same = !memcmp(f->arena + vsf + IP_F(sg->reg), f->arena + sg->voff, (size_t)sg->count * 4 * sizeof(float));
        }
        if (!same) {   /* a writer the op stream does not show (the immediate API) */
            g_perf.pal_stale++;
            if (reads && cl->key >= 0) ip_skel_inval(f, f->skp[cl->key].skel, f->skp[cl->key].skel_addr, INTERP_SKIN_SNAP_MISMATCH);
            else if (reads) ip_skel_inval(f, -1, cl->a, INTERP_SKIN_SNAP_MISMATCH);
            return;
        }
        cl->drawn = 1;
        g_perf.pal_owned++;
        if (cl->key < 0) return;
        SkPal *r = &f->skp[cl->key];
        f->nsc[(size_t)n * IP_SCOPE_COUNT + IP_SCOPE_PALETTE] = cl->key;
        r->ndraw++;
        f->pdraws++;
        int32_t sx = r->skel >= 0 ? r->skel : ip_skel_find(f, r->skel_addr);
        if (sx >= 0) f->sks[sx].ndraw++;
        /* [A7] vertex lights (b12, a variant that runs vertex_lights) read c[85 - 6 n .. 84] in the same draw: palette
           registers there are bones and lights at once, and lights stay current - the skeleton snaps */
        uint32_t vsb;
        memcpy(&vsb, f->arena + vsf + IP_VSB_OFF, sizeof vsb);
        if (vsb >> 12 & 1) {
            uint32_t stb;
            memcpy(&stb, p + offsetof(InterpDraw, blk) + INTERP_BLK_STATE * sizeof(uint32_t), sizeof stb);
            int light = H3D_LIGHT_ANY;   /* no state block: as if it ran them */
            if (stb && ip_rec_hdr(f, stb)->len >= render_cap_state_size()) light = render_cap_state_variant(f->arena + stb) >> 3 & 3;
            if (light != H3D_LIGHT_NL && light != H3D_LIGHT_HS && cl->reg + cl->count > 85 - 6 * IP_VERTL_LIGHTS)
                ip_skel_inval(f, sx, r->skel_addr, INTERP_SKIN_SNAP_VERTL);
        }
        return;
    }
    /* partly owned: a draw that does not read what is left of it is not the skeleton's (counted once when an unskinned
       model's tagged matrix took the registers of a palette no draw took: a sub-mesh that writes its palette and draws
       nothing, then a model at the same register) */
    if (!reads) {
        if (took_model && !cl->drawn && !cl->judged) {
            cl->judged = 1;
            g_perf.pal_overwrite_model++;
        }
        return;
    }
    if (cl->key >= 0) ip_skel_inval(f, f->skp[cl->key].skel, f->skp[cl->key].skel_addr, INTERP_SKIN_SNAP_OVERWRITTEN);
    else ip_skel_inval(f, -1, cl->a, INTERP_SKIN_SNAP_OVERWRITTEN);
}

static void ip_cam_build(Frame *f);
/* The ownership walk over the captured ops in stream order (every leaf op is a REC_OP before it executes, then a draw's
 * blocks and its REC_DRAW). A tag claims registers for its scope:
 *   pre-write (2D's model tag): the very next op is the ROP_VS_FLOAT that writes them (from its first register);
 *   post-write (H3D_TAG_POST): the ROP_VS_FLOAT ops right before the tag wrote them (the latest writer of each).
 * Any other float write clears the ownership of each register it writes, so a claim is intact while every register of it
 * is still its own. A tag that does not find its write is an orphan. Per draw, each scope takes its latest claim when
 * intact, the draw runs the scope's program and the draw's captured registers equal the claimed write bit for bit - else
 * the draw is not the scope's (a mismatch: "stale", a writer the op stream does not show, e.g. the immediate API).
 * The palette scope's claims are post-write (3 nb registers, linked to the tag's palette record and validated against
 * the skeleton's snapshot); its rules (overwrite, vertex lights, refusals) invalidate whole skeletons (ip_pal_*) */
static __attribute__((noinline)) void ip_scope_build(Frame *f) {
    uint64_t t0 = ip_now_ns();
    f->scoped = 1;
    size_t need = (size_t)f->nnode * IP_SCOPE_COUNT;
    if (f->capnsc < need) {
        f->capnsc = (uint32_t)need;
        f->nsc = xrealloc(f->nsc, need * sizeof *f->nsc);
    }
    for (size_t i = 0; i < need; i++) f->nsc[i] = -1;
    int32_t own[RENDER_VS_FLOATS];
    for (int r = 0; r < RENDER_VS_FLOATS; r++) own[r] = -1;
    int32_t act[IP_SCOPE_COUNT];
    for (int s = 0; s < IP_SCOPE_COUNT; s++) act[s] = -1;
    f->pclaims = f->pdraws = 0;
    ip_pal_refusals(f);
    uint32_t cur = 0;                     /* the palette records (in tag order): the next one a tag may own */
    IpSeg run[IP_RUN_MAX];                /* the consecutive VS_FLOAT ops right before here, oldest first */
    int nrun = 0;
    int pend = 0;                         /* a pre-write tag waiting for its write */
    uint8_t pscope = 0, preg = 0, pcount = 0;
    uint32_t pa = 0, pb = 0;
    uint32_t ni = 0;                      /* the next node (nodes are made in arena order) */
    for (size_t at = 8; at + sizeof(RecHdr) <= f->alen;) {
        RecHdr h;
        memcpy(&h, f->arena + at, sizeof h);
        uint32_t off = (uint32_t)(at + sizeof h);
        at = off + ip_align8(h.len);
        const uint8_t *p = f->arena + off;
        if (h.type != REC_OP) {
            if (pend) { pend = 0; g_perf.model_orphans++; }
            nrun = 0;
            if (h.type != REC_DRAW) continue;
            while (ni < f->nnode && f->node[ni].rec < off) ni++;
            if (ni >= f->nnode || f->node[ni].rec != off) continue;
            uint32_t n = ni++;
            if (h.len < sizeof(InterpDraw)) continue;
            int32_t prog;
            uint32_t vsf;
            memcpy(&prog, p + offsetof(InterpDraw, prog_id), sizeof prog);
            memcpy(&vsf, p + offsetof(InterpDraw, blk) + INTERP_BLK_VSF * sizeof(uint32_t), sizeof vsf);
            /* the model and palette scopes: the model program only (an EFT particle block's c1..c80 overlap UnivReg
               c25..c84) */
            if (prog != RPROG_H3D_DEFAULT) continue;
            int took_model = 0;
            int32_t c = act[IP_SCOPE_MODEL];
            if (c >= 0) {
                const IpClaim *cl = &f->claim[c];
                bool intact = true;
                for (int r = cl->reg; r < cl->reg + cl->count && intact; r++) intact = own[r] == c;
                bool same = intact && vsf != 0;
                for (uint32_t s = 0; s < cl->nseg && same; s++) {
                    const IpSeg *sg = &f->seg[cl->seg0 + s];
                    same = !memcmp(f->arena + vsf + (size_t)sg->reg * 4 * sizeof(float), f->arena + sg->voff,
                                   (size_t)sg->count * 4 * sizeof(float));
                }
                if (intact && !same) {
                    g_perf.model_stale++;
                } else if (same) {
                    f->nsc[(size_t)n * IP_SCOPE_COUNT + IP_SCOPE_MODEL] =
                        ip_mval_get(f, cl->key, vsf + (uint32_t)cl->reg * 4 * (uint32_t)sizeof(float));
                    f->mdraws++;
                    g_perf.model_owned++;
                    took_model = 1;
                }
            }
            if (act[IP_SCOPE_PALETTE] >= 0) ip_pal_draw(f, n, act[IP_SCOPE_PALETTE], vsf, p, took_model, own);
            continue;
        }
        uint8_t unit, flags;
        memcpy(&unit, p + offsetof(ROp, unit), 1);
        memcpy(&flags, p + offsetof(ROp, flags), 1);
        if (h.kind == ROP_VS_FLOAT && h.len >= offsetof(ROp, u.vsf.v)) {
            uint8_t reg;
            memcpy(&reg, p + offsetof(ROp, u.vsf.reg), 1);
            unsigned cnt = unit > 16 ? 16 : unit;
            if (h.len < offsetof(ROp, u.vsf.v) + (size_t)cnt * 4 * sizeof(float)) cnt = 0;   /* (never: op_len) */
            uint32_t voff = off + (uint32_t)offsetof(ROp, u.vsf.v);
            int32_t c = -1;
            if (pend) {
                pend = 0;
                if (reg == preg && cnt >= pcount) {
                    IpSeg sg = {reg, pcount, {0, 0}, voff};
                    c = ip_claim_new(f, pscope, 0, preg, pcount, pa, pb, &sg, 1);
                    act[pscope] = c;
                    g_perf.model_tags++;
                } else {
                    g_perf.model_orphans++;   /* ... and this write is any other one */
                }
            }
            for (unsigned r = reg; r < reg + cnt && r < RENDER_VS_FLOATS; r++)
                own[r] = c >= 0 && r < (unsigned)preg + pcount ? c : -1;
            if (nrun == IP_RUN_MAX) { memmove(run, run + 1, sizeof run - sizeof run[0]); nrun--; }
            run[nrun++] = (IpSeg){reg, (uint8_t)cnt, {0, 0}, voff};
            continue;
        }
        if (pend) { pend = 0; g_perf.model_orphans++; }
        int was_run = nrun;
        nrun = 0;   /* any other op ends the run */
        if (h.kind != ROP_EXT || h.len < offsetof(ROp, u.ext.c)) continue;
        uint16_t kind;
        memcpy(&kind, p + offsetof(ROp, u.ext.kind), sizeof kind);
        if (kind != H3D_INTERP_TAG) continue;
        int scope = (flags & H3D_TAG_SCOPE) == H3D_TAG_MODEL ? IP_SCOPE_MODEL
                    : (flags & H3D_TAG_SCOPE) == H3D_TAG_PALETTE ? IP_SCOPE_PALETTE : -1;
        if (scope < 0) continue;   /* a scope this build does not know */
        uint8_t count = (uint8_t)ip_scope_span(scope);
        uint32_t a, b;
        memcpy(&a, p + offsetof(ROp, u.ext.a), sizeof a);
        memcpy(&b, p + offsetof(ROp, u.ext.b), sizeof b);
        int32_t rec = -1;   /* palette scope: the tag's record */
        if (scope == IP_SCOPE_PALETTE) {
            ROp op;
            memset(&op, 0, sizeof op);
            memcpy(&op, p, h.len < sizeof op ? h.len : sizeof op);
            H3dPalTag t;
            while (cur < f->nskp && f->skp[cur].tag_off < off) cur++;
            if (cur < f->nskp && f->skp[cur].tag_off == off) rec = (int32_t)cur++;
            if (!h3d_pal_tag_unpack(&op, &t) || t.nb < 1 || t.nb > INTERP_PALETTE_MAX || unit + 3 * t.nb > RENDER_VS_FLOATS) {
                act[IP_SCOPE_PALETTE] = -1;
                ip_pal_orphan(f, rec, a);
                continue;
            }
            count = (uint8_t)(3 * t.nb);
        }
        if (unit + count > RENDER_VS_FLOATS) { g_perf.model_orphans++; continue; }
        if (!(flags & H3D_TAG_POST)) {
            pend = 1;
            pscope = (uint8_t)scope;
            preg = unit;
            pcount = count;
            pa = a;
            pb = b;
            continue;
        }
        /* post-write: each claimed register from the latest op of the run that wrote it, merged into segments */
        IpSeg segs[IP_CLAIM_SEGS];
        uint32_t nseg = 0;
        bool ok = was_run > 0;
        for (unsigned r = unit; r < (unsigned)unit + count && ok; r++) {
            int k = was_run - 1;
            while (k >= 0 && !(r >= run[k].reg && r < (unsigned)run[k].reg + run[k].count)) k--;
            if (k < 0) { ok = false; break; }
            uint32_t v = run[k].voff + (r - run[k].reg) * 4 * (uint32_t)sizeof(float);
            if (nseg && segs[nseg - 1].reg + segs[nseg - 1].count == r &&
                segs[nseg - 1].voff + segs[nseg - 1].count * 4 * (uint32_t)sizeof(float) == v)
                segs[nseg - 1].count++;
            else if (nseg < IP_CLAIM_SEGS)
                segs[nseg++] = (IpSeg){(uint8_t)r, 1, {0, 0}, v};
            else
                ok = false;
        }
        if (!ok) {
            if (scope == IP_SCOPE_PALETTE) {
                act[scope] = -1;
                ip_pal_orphan(f, rec, a);
            } else {
                g_perf.model_orphans++;
            }
            continue;
        }
        int32_t c = ip_claim_new(f, scope, 1, unit, count, a, b, segs, nseg);
        for (unsigned r = unit; r < (unsigned)unit + count; r++) own[r] = c;
        act[scope] = c;
        if (scope != IP_SCOPE_PALETTE) { g_perf.model_tags++; continue; }
        /* a palette claim: its record (a tag past the store's record cap has none: its skeleton snaps), validated */
        f->claim[c].key = rec;
        f->pclaims++;
        g_perf.pal_tags++;
        if (rec < 0) {
            ip_pal_orphan(f, -1, a);
        } else {
            f->skp[rec].claimed = 1;
            f->skp[rec].claim = c;
            ip_pal_validate(f, &f->claim[c]);
        }
    }
    if (pend) g_perf.model_orphans++;
    ip_cam_build(f);   /* the value-claimed camera / NormMtx / effects / light scopes (Wave 2E) */
    uint64_t dt = ip_now_ns() - t0;
    g_perf.walk_ns += dt;
    ip_ring_put(INTERP_PCT_WALK, dt);
}

/* match the current frame's model keys with the previous frame's: (model, register), then the matrices of a matched key -
   bit-identical ones with each other (a key's matrices are distinct, so at most one each), then the one left on each side
   if exactly one is (a single matrix per frame always pairs so); several left are ambiguous (their order of first
   appearance can change between frames: never blended into each other) and snap. Cached for the previous frame's
   submission id (several sub-frames replay one pair) */
static __attribute__((noinline)) void ip_model_pair(Frame *c, const Frame *p) {
    if (c->mpair_ok && c->mpair_sid == p->submission_id) return;
    if (c->capmpair < c->nmval) {
        c->capmpair = c->nmval;
        c->mpair = xrealloc(c->mpair, c->capmpair * sizeof *c->mpair);
    }
    for (uint32_t k = 0; k < c->nmkey; k++) {
        const MKey *ck = &c->mkey[k];
        int32_t pk = ip_mkey_find(p, ck->model, ck->reg);
        InterpModelResult why = INTERP_MODEL_LERPED;   /* matched */
        if (pk < 0) why = INTERP_MODEL_SNAP_UNMATCHED;
        else if (ck->collided || p->mkey[pk].collided || p->mkey[pk].res != ck->res) why = INTERP_MODEL_SNAP_COLLISION;
        else if (p->mkey[pk].nval != ck->nval) why = INTERP_MODEL_SNAP_COUNT;
        if (why != INTERP_MODEL_LERPED) {
            for (int32_t v = ck->first; v >= 0; v = c->mval[v].next) c->mpair[v] = -1 - (int32_t)why;
            continue;
        }
        const MKey *pkey = &p->mkey[pk];
        int32_t left = -1;
        uint32_t nleft = 0;
        for (int32_t v = ck->first; v >= 0; v = c->mval[v].next) {
            int32_t m = -1;
            for (int32_t pv = pkey->first; pv >= 0 && m < 0; pv = p->mval[pv].next)
                if (!memcmp(p->arena + p->mval[pv].voff, c->arena + c->mval[v].voff, 12 * sizeof(float))) m = pv;
            c->mpair[v] = m;
            if (m < 0) { left = v; nleft++; }
        }
        if (nleft == 1) {   /* equal counts, one-to-one matches: exactly one previous matrix is left too */
            int32_t pleft = -1;
            for (int32_t pv = pkey->first; pv >= 0 && pleft < 0; pv = p->mval[pv].next) {
                bool taken = false;
                for (int32_t v = ck->first; v >= 0 && !taken; v = c->mval[v].next) taken = c->mpair[v] == pv;
                if (!taken) pleft = pv;
            }
            c->mpair[left] = pleft >= 0 ? pleft : -1 - (int32_t)INTERP_MODEL_SNAP_AMBIGUOUS;
        } else if (nleft > 1) {
            for (int32_t v = ck->first; v >= 0; v = c->mval[v].next)
                if (c->mpair[v] < 0) c->mpair[v] = -1 - (int32_t)INTERP_MODEL_SNAP_AMBIGUOUS;
        }
    }
    c->mpair_sid = p->submission_id;
    c->mpair_ok = 1;
}

/* one replay's model scope: per value of the current frame, its result and (LERPED) its interpolated matrix */
static float (*g_mout)[12];
static uint8_t *g_mres;
static uint32_t g_capmo;
static __attribute__((noinline)) void ip_model_eval(const Frame *c, const Frame *p, float alpha) {
    if (g_capmo < c->nmval) {
        g_capmo = c->nmval;
        g_mout = xrealloc(g_mout, g_capmo * sizeof *g_mout);
        g_mres = xrealloc(g_mres, g_capmo);
    }
    for (uint32_t v = 0; v < c->nmval; v++) {
        int32_t pv = c->mpair[v];
        if (pv < 0) { g_mres[v] = (uint8_t)(-1 - pv); continue; }
        float a[12], b[12];
        memcpy(a, p->arena + p->mval[pv].voff, sizeof a);
        memcpy(b, c->arena + c->mval[v].voff, sizeof b);
        InterpResult r = interp_rigid(a, b, alpha, g_mout[v]);
        g_mres[v] = r & INTERP_SAME ? INTERP_MODEL_SAME : INTERP_IS_CUT(r) ? INTERP_MODEL_SNAP_CUT : INTERP_MODEL_LERPED;
    }
}

/* ---------------------------------------------------------------- camera / NormMtx / effects / light scopes (Wave 2E) */

static int ip_log_due(uint64_t n);
static void *ip_grow(void *p, uint32_t *cap, uint32_t need, size_t elem) {
    if (need <= *cap) return p;
    uint32_t c = *cap ? *cap : 16;
    while (c < need) c *= 2;
    *cap = c;
    return xrealloc(p, (size_t)c * elem);
}
static const float *ip_regs(const Frame *f, uint32_t vsf, int reg) {   /* register `reg` of a VSF block */
    return (const float *)(const void *)(f->arena + vsf + IP_F(reg));
}
static const float *ip_inst_view(const Frame *f, int32_t i) {   /* c90..c92 of a camera instance */
    return (const float *)(const void *)(f->arena + f->cinst[i].voff + IP_F(IP_REG_VIEW - IP_REG_CAM));
}
static const float *ip_inst_proj(const Frame *f, int32_t i) {
    return (const float *)(const void *)(f->arena + f->cinst[i].voff);
}
static int ip_desc_eq(const InterpSurfDesc *a, const InterpSurfDesc *b) {   /* the target identity, not the object */
    return a->addr == b->addr && a->w == b->w && a->h == b->h && a->ph == b->ph && a->fmt == b->fmt && a->scale == b->scale &&
           a->depth == b->depth && a->display == b->display;
}
static int32_t ip_ctgt_find(const Frame *f, const InterpSurfDesc *d) {
    for (uint32_t t = 0; t < f->nctgt; t++)
        if (ip_desc_eq(&f->ctgt[t].d, d)) return (int32_t)t;
    return -1;
}
/* the draw's target (its colour attachment, else its depth attachment), made on first sight; -1 none */
static int32_t ip_ctgt_of(Frame *f, int32_t surf_c, int32_t surf_d) {
    int32_t s = ip_surf_ok(f, surf_c) ? surf_c : ip_surf_ok(f, surf_d) ? surf_d : -1;
    if (s < 0) return -1;
    int32_t t = ip_ctgt_find(f, &f->surf[s].d);
    if (t >= 0) return t;
    f->ctgt = ip_grow(f->ctgt, &f->capctgt, f->nctgt + 1, sizeof *f->ctgt);
    CTgt *c = &f->ctgt[f->nctgt];
    memset(c, 0, sizeof *c);
    c->d = f->surf[s].d;
    c->d.key = 0;
    c->first = c->efirst = -1;
    return (int32_t)f->nctgt++;
}
/* the instance of target t whose c86..c92 equal the floats at arena offset voff bit for bit; made when `add` */
static int32_t ip_cinst_get(Frame *f, int32_t t, uint32_t voff, int add) {
    int32_t last = -1;
    for (int32_t i = f->ctgt[t].first; i >= 0; last = i, i = f->cinst[i].next)
        if (!memcmp(f->arena + f->cinst[i].voff, f->arena + voff, IP_CAM_FLOATS * sizeof(float))) return i;
    if (!add) return -1;
    f->cinst = ip_grow(f->cinst, &f->capcinst, f->ncinst + 1, sizeof *f->cinst);
    int32_t i = (int32_t)f->ncinst++;
    CInst *c = &f->cinst[i];
    memset(c, 0, sizeof *c);
    c->tgt = (uint32_t)t;
    c->voff = voff;
    c->next = -1;
    c->ord = f->ctgt[t].ninst++;
    for (int k = 0; k < 8; k++) c->lgrp[k] = -1;
    interp_view_eye(ip_inst_view(f, i), c->eye);
    if (last >= 0) f->cinst[last].next = i;
    else f->ctgt[t].first = i;
    return i;
}
/* max |a.xyz - b.xyz| over three rows (the rotation part of two 3x4 matrices); NaN for non-finite values */
static float ip_rot_dev(const float *a, const float *b) {
    float m = 0.0f;
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) {
            float d = a[r * 4 + c] - b[r * 4 + c];
            if (d != d) return d;   /* NaN: never a match (a later finite component must not replace it) */
            if (d < 0.0f) d = -d;
            if (d > m) m = d;
        }
    return m;
}
/* the light value (dir, pos, spot) of group g, appended (next ordinal) if new */
static int32_t ip_lval_get(Frame *f, int32_t g, uint8_t dir, const float pos[3], const float spot[3]) {
    int32_t last = -1;
    for (int32_t v = f->lgrp[g].first; v >= 0; last = v, v = f->lval[v].next) {
        const LVal *l = &f->lval[v];
        if (l->dir == dir && !memcmp(l->pos, pos, sizeof l->pos) && !memcmp(l->spot, spot, sizeof l->spot)) return v;
    }
    f->lval = ip_grow(f->lval, &f->caplval, f->nlval + 1, sizeof *f->lval);
    int32_t v = (int32_t)f->nlval++;
    LVal *l = &f->lval[v];
    memset(l, 0, sizeof *l);
    l->grp = (uint32_t)g;
    l->ord = f->lgrp[g].n++;
    l->dir = dir;
    memcpy(l->pos, pos, sizeof l->pos);
    memcpy(l->spot, spot, sizeof l->spot);
    l->next = -1;
    if (last >= 0) f->lval[last].next = v;
    else f->lgrp[g].first = v;
    return v;
}

/* a kept draw's record fields the camera scopes read */
typedef struct { int32_t prog, surf_c, surf_d; uint32_t vsf, fl; } IpDrawRef;
static IpDrawRef ip_draw_ref(const Frame *f, uint32_t n) {
    IpDrawRef r;
    const uint8_t *p = f->arena + f->node[n].rec;
    memcpy(&r.prog, p + offsetof(InterpDraw, prog_id), sizeof r.prog);
    memcpy(&r.surf_c, p + offsetof(InterpDraw, surf_c), sizeof r.surf_c);
    memcpy(&r.surf_d, p + offsetof(InterpDraw, surf_d), sizeof r.surf_d);
    memcpy(&r.vsf, p + offsetof(InterpDraw, blk) + INTERP_BLK_VSF * sizeof(uint32_t), sizeof r.vsf);
    memcpy(&r.fl, p + offsetof(InterpDraw, blk) + INTERP_BLK_FL * sizeof(uint32_t), sizeof r.fl);
    return r;
}

/* the frame's camera instances, NormMtx classes, effects cameras and light groups (interp.h), over its kept draws in
   capture order: first the H3D draws' instances (an effects draw or a NormMtx may name a camera drawn later on), then
   each draw's classification */
static __attribute__((noinline)) void ip_cam_build(Frame *f) {
    f->nctgt = f->ncinst = f->nev = f->nlgrp = f->nlval = f->ncand = 0;
    f->cmain = -1;
    f->ch3d = f->ceft = f->clit = 0;
    f->cnode = ip_grow(f->cnode, &f->capcnode, f->nnode, sizeof *f->cnode);
    for (uint32_t i = 0; i < f->nnode; i++) f->cnode[i].kind = CN_NONE;
    for (uint32_t i = 0; i < f->nnode; i++) {
        if (f->node[i].type != REC_DRAW || !f->node[i].keep) continue;
        IpDrawRef d = ip_draw_ref(f, i);
        if (d.prog != RPROG_H3D_DEFAULT || !d.vsf) continue;
        int32_t t = ip_ctgt_of(f, d.surf_c, d.surf_d);
        if (t < 0) continue;
        CNode *cn = &f->cnode[i];
        memset(cn, 0, sizeof *cn);
        cn->kind = CN_H3D;
        cn->inst = ip_cinst_get(f, t, d.vsf + IP_F(IP_REG_CAM), 1);
        cn->aux = -1;
        f->ctgt[t].h3d++;
        f->ch3d++;
    }
    int32_t mt = -1;
    for (uint32_t t = 0; t < f->nctgt; t++)
        if (f->ctgt[t].h3d && (mt < 0 || f->ctgt[t].h3d > f->ctgt[mt].h3d)) mt = (int32_t)t;
    if (mt >= 0) f->cmain = f->ctgt[mt].first;
    uint32_t other_vsf = 0;   /* the VSF block of the last draw of another program (any draw: kept or pruned) */
    for (uint32_t i = 0; i < f->nnode; i++) {
        if (f->node[i].type != REC_DRAW) continue;
        IpDrawRef d = ip_draw_ref(f, i);
        if (d.prog != RPROG_H3D_DEFAULT) {
            if (d.vsf) other_vsf = d.vsf;
            if (d.prog != RPROG_EFT || !f->node[i].keep || !d.vsf) continue;
            /* an effects draw: its view source (c86..c92 bit for bit) and eye source (c85 within IP_MATCH_TOL) */
            int32_t t = ip_ctgt_of(f, d.surf_c, d.surf_d);
            if (t < 0) continue;
            CNode *cn = &f->cnode[i];
            memset(cn, 0, sizeof *cn);
            cn->kind = CN_EFT;
            cn->inst = ip_cinst_get(f, t, d.vsf + IP_F(IP_REG_CAM), 0);
            cn->aux = -1;
            cn->cand0 = (uint32_t)t;
            const float *eye = ip_regs(f, d.vsf, IP_REG_EYE);
            for (int32_t k = f->ctgt[t].first; k >= 0 && cn->aux < 0; k = f->cinst[k].next) {
                float m = 0.0f;
                for (int c = 0; c < 3 && m == m; c++) {   /* a NaN sticks: never a match */
                    float dd = eye[c] - f->cinst[k].eye[c];
                    if (dd < 0.0f) dd = -dd;
                    if (!(dd <= m)) m = dd;
                }
                if (m <= IP_MATCH_TOL) cn->aux = k;
            }
            /* its camera value, for the next frame's UI-camera test (InterpEftResult STATIC) */
            int32_t last = -1, e = f->ctgt[t].efirst;
            for (; e >= 0; last = e, e = f->ev[e].next)
                if (!memcmp(f->arena + f->ev[e].voff, f->arena + d.vsf + IP_F(IP_REG_EYE), 8 * 4 * sizeof(float))) break;
            if (e < 0) {
                f->ev = ip_grow(f->ev, &f->capev, f->nev + 1, sizeof *f->ev);
                f->ev[f->nev] = (EVal){d.vsf + IP_F(IP_REG_EYE), -1};
                if (last >= 0) f->ev[last].next = (int32_t)f->nev;
                else f->ctgt[t].efirst = (int32_t)f->nev;
                f->nev++;
            }
            f->ceft++;
            continue;
        }
        /* an H3D draw (kept or pruned) that rewrote c3..c5: they no longer hold the other program's value */
        if (other_vsf && d.vsf && memcmp(ip_regs(f, d.vsf, IP_REG_NRM), ip_regs(f, other_vsf, IP_REG_NRM), 12 * sizeof(float)))
            other_vsf = 0;
        if (!f->node[i].keep || f->cnode[i].kind != CN_H3D) continue;
        CNode *cn = &f->cnode[i];
        int32_t inst = cn->inst;
        uint32_t t = f->cinst[inst].tgt;
        uint32_t vsb;
        memcpy(&vsb, f->arena + d.vsf + IP_VSB_OFF, sizeof vsb);
        /* generated texture coordinates (render/h3d.c: texcoord 0 without b9, 1 / 2 with b13 / b14 and no b10 / b11):
           a TexMtx 003FA8AC may derive from the camera stays current (E10); vertex lights (b12) have no producer */
        if (!(vsb >> 9 & 1) || (!(vsb >> 10 & 1) && (vsb >> 13 & 1)) || (!(vsb >> 11 & 1) && (vsb >> 14 & 1))) cn->flags |= CNF_TEXGEN;
        if (vsb >> 12 & 1) cn->flags |= CNF_VERTL;
        /* NormMtx: its own camera's rotation, else another instance's (own target, main target, the rest; ordinals) */
        const float *nm = ip_regs(f, d.vsf, IP_REG_NRM), *own = ip_regs(f, d.vsf, IP_REG_VIEW);
        float dev = ip_rot_dev(nm, own);
        if (dev <= IP_MATCH_TOL) {
            cn->nrm = INTERP_NRM_OWN;
            cn->aux = inst;
            if (!memcmp(nm, own, 12 * sizeof(float))) cn->flags |= CNF_NRM_BITS;
            if (dev > g_perf.nrm_dev_max) g_perf.nrm_dev_max = dev;
        } else {
            cn->cand0 = f->ncand;
            int32_t main_t = f->cmain >= 0 ? (int32_t)f->cinst[f->cmain].tgt : -1;
            int over = 0;   /* more than IP_NRM_MAX_CAND match: ambiguous, none kept (bounded per draw) */
            for (int pass = 0; pass < 3 && !over; pass++) {
                for (uint32_t tt = 0; tt < f->nctgt && !over; tt++) {
                    if (pass == 0 ? tt != t : pass == 1 ? ((int32_t)tt != main_t || tt == t) : (tt == t || (int32_t)tt == main_t))
                        continue;
                    for (int32_t k = f->ctgt[tt].first; k >= 0; k = f->cinst[k].next) {
                        if (k == inst) continue;
                        float dk = ip_rot_dev(nm, ip_inst_view(f, k));
                        if (!(dk <= IP_MATCH_TOL)) continue;
                        if (f->ncand - cn->cand0 >= IP_NRM_MAX_CAND) { over = 1; break; }
                        f->cand = ip_grow(f->cand, &f->capcand, f->ncand + 1, sizeof *f->cand);
                        f->cand[f->ncand++] = k;
                        if (dk > g_perf.nrm_dev_max) g_perf.nrm_dev_max = dk;
                    }
                }
            }
            if (over) f->ncand = cn->cand0;
            cn->ncand = f->ncand - cn->cand0;
            if (over) {
                cn->nrm = INTERP_NRM_AMBIGUOUS;
            } else if (cn->ncand) {
                cn->nrm = INTERP_NRM_OTHER;
                cn->aux = f->cand[cn->cand0];
                if (!memcmp(nm, ip_inst_view(f, cn->aux), 12 * sizeof(float))) cn->flags |= CNF_NRM_BITS;
            } else {
                cn->nrm = other_vsf && !memcmp(nm, ip_regs(f, other_vsf, IP_REG_NRM), 12 * sizeof(float))
                              ? INTERP_NRM_UNMATCHED_AFTER_NONH3D : INTERP_NRM_UNMATCHED;
            }
        }
        /* fragment lights: pass = the draw's camera instance; each active slot's value in its (pass, id) group */
        FLSnapLights sl;
        if (d.fl && fraglight_snap_lights(f->arena + d.fl, &sl) > 0) {
            cn->nl = sl.n;
            for (int k = 0; k < sl.n; k++) {
                int id = sl.id[k];
                int32_t g = f->cinst[inst].lgrp[id];
                if (g < 0) {
                    f->lgrp = ip_grow(f->lgrp, &f->caplgrp, f->nlgrp + 1, sizeof *f->lgrp);
                    g = (int32_t)f->nlgrp++;
                    f->lgrp[g] = (LGrp){(uint32_t)inst, (uint8_t)id, {0, 0, 0}, -1, 0};
                    f->cinst[inst].lgrp[id] = g;
                }
                cn->lv[k] = ip_lval_get(f, g, sl.directional[id], sl.pos[id], sl.spot[id]);
            }
            f->clit++;
        }
    }
}

static InterpCamResult ip_cam_cut_reason(InterpResult r) {
    if (r & INTERP_CUT_NONFINITE) return INTERP_CAM_CUT_NONFINITE;
    if (r & INTERP_CUT_SHEAR) return INTERP_CAM_CUT_SHEAR;
    if (r & INTERP_CUT_PROJ) return INTERP_CAM_CUT_PROJ;
    if (r & INTERP_CUT_TELEPORT) return INTERP_CAM_CUT_TELEPORT;
    if (r & INTERP_CUT_TURN) return INTERP_CAM_CUT_TURN;
    return INTERP_CAM_CUT_NONFINITE;   /* (no other bit: the latch is 0) */
}
static int ip_cam_is_cut(int res) { return res >= INTERP_CAM_CUT_TELEPORT && res < INTERP_CAM_RESULTS; }
static void ip_hist_put(uint64_t *h, float v, float bin) {
    uint32_t b = v >= 0.0f && v < bin * (float)(INTERP_CAM_HIST - 1) ? (uint32_t)(v / bin) : INTERP_CAM_HIST - 1;
    h[b]++;
}

/* pair the current frame's camera instances and light values with the previous frame's (interp.h). Cached for the
   previous frame's submission id (several sub-frames replay one pair) */
static __attribute__((noinline)) void ip_cam_pair(Frame *c, const Frame *p) {
    if (c->cpair_ok && c->cpair_sid == p->submission_id) return;
    c->tpair = ip_grow(c->tpair, &c->captpair, c->nctgt, sizeof *c->tpair);
    c->cpair = ip_grow(c->cpair, &c->capcpair, c->ncinst, sizeof *c->cpair);
    c->cres = ip_grow(c->cres, &c->capcres, c->ncinst, sizeof *c->cres);
    c->lpair = ip_grow(c->lpair, &c->caplpair, c->nlval, sizeof *c->lpair);
    for (uint32_t t = 0; t < c->nctgt; t++) {
        int32_t pt = ip_ctgt_find(p, &c->ctgt[t].d);
        c->tpair[t] = pt;
        InterpCamResult why = pt < 0 || !p->ctgt[pt].ninst ? INTERP_CAM_NO_PREV
                            : p->ctgt[pt].ninst != c->ctgt[t].ninst ? INTERP_CAM_COUNT_CHANGED : INTERP_CAM_LERPED;
        int32_t pi = why == INTERP_CAM_LERPED ? p->ctgt[pt].first : -1;
        for (int32_t i = c->ctgt[t].first; i >= 0; i = c->cinst[i].next, pi = pi >= 0 ? p->cinst[pi].next : -1) {
            c->cpair[i] = -1;
            c->cres[i] = (uint8_t)why;
            if (why != INTERP_CAM_LERPED || pi < 0) continue;
            c->cpair[i] = pi;
            const float *v0 = ip_inst_view(p, pi), *v1 = ip_inst_view(c, i);
            const float *p0 = ip_inst_proj(p, pi), *p1 = ip_inst_proj(c, i);
            if (!memcmp(v0, v1, 12 * sizeof(float))) {
                /* a still view: nothing to interpolate - unless its projection alone cut (a shot change at the same
                   camera: an orthographic / perspective switch, a focal jump, a non-finite projection; E13 for the main
                   camera). The projection is judged on its own: under the identity view, so that a view interp_view_cut
                   rejects first (a mirror, NaN) cannot hide it */
                static const float vid[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
                InterpResult pr = memcmp(p0, p1, 16 * sizeof(float)) ? interp_view_cut(vid, vid, p0, p1, 0) : 0;
                c->cres[i] = (uint8_t)(pr ? ip_cam_cut_reason(pr) : INTERP_CAM_SAME);
                continue;
            }
            InterpResult r = interp_view_cut(v0, v1, p0, p1, 0);
            if (r) c->cres[i] = (uint8_t)ip_cam_cut_reason(r);
            if (i != c->cmain) continue;
            float de, dth;   /* the main camera's motion between the ticks (E11) */
            interp_view_motion(v0, v1, &de, &dth);
            if (!r) {
                g_perf.cam_pairs++;
                ip_hist_put(g_perf.cam_de, de, INTERP_CAM_DE_BIN);
                ip_hist_put(g_perf.cam_dth, dth, INTERP_CAM_DTH_BIN);
                if (de > g_perf.cam_de_max) g_perf.cam_de_max = de;
                if (dth > g_perf.cam_dth_max) g_perf.cam_dth_max = dth;
            } else if (g_perf_on > 0) {
                static uint64_t ncut;
                if (ip_log_due(++ncut))
                    fprintf(stderr, "interp-cam: submission %u: main camera cut (%s): eye %.3f, forward %.1f deg\n",
                            (unsigned)c->submission_id, CAM_NAME[c->cres[i]], (double)de, (double)dth);
            }
        }
    }
    /* light values: paired by (paired pass, id, ordinal) when both groups have as many values (D6, E14) */
    c->lswap = 0;
    for (uint32_t v = 0; v < c->nlval; v++) {
        const LVal *l = &c->lval[v];
        const LGrp *g = &c->lgrp[l->grp];
        int32_t pi = c->cpair[g->inst];
        if (pi < 0) { c->lpair[v] = -1 - (int32_t)INTERP_LIGHT_HOLD_NOPASS; continue; }
        int32_t pg = p->cinst[pi].lgrp[g->id];
        int32_t at = -1, same = -1;   /* the previous value at its ordinal; a bit-identical previous value */
        for (int32_t q = pg >= 0 ? p->lgrp[pg].first : -1; q >= 0; q = p->lval[q].next) {
            const LVal *o = &p->lval[q];
            if (o->ord == l->ord) at = q;
            if (same < 0 && o->dir == l->dir && !memcmp(o->pos, l->pos, sizeof o->pos) && !memcmp(o->spot, l->spot, sizeof o->spot))
                same = q;
        }
        InterpLightResult why = INTERP_LIGHT_PAIRED;
        if (pg < 0 || p->lgrp[pg].n != g->n || at < 0) why = INTERP_LIGHT_HOLD_COUNT;
        else if (!p->lval[at].dir != !l->dir) why = INTERP_LIGHT_HOLD_DIRFLAG;
        /* paired: bit-identical to its own ordinal's previous value - fixed in view space (camera attached, stale): the
           current value (E5 (a)); else interpolated from it, also when it equals ANOTHER ordinal's previous value (the
           order of first appearance moved: D6's ordinal key pairs it so all the same - counted, E7). Not paired: the
           current value when the previous group had it bit for bit (E5 (c)), else world-hold */
        if (why == INTERP_LIGHT_PAIRED) {
            if (same == at) why = INTERP_LIGHT_VERBATIM_SAME;
            else if (same >= 0) c->lswap++;
        } else if (same >= 0) {
            why = INTERP_LIGHT_UNPAIRED_SAMEVAL;
        }
        c->lpair[v] = why == INTERP_LIGHT_PAIRED ? at : -1 - (int32_t)why;
    }
    c->cpair_sid = p->submission_id;
    c->cpair_ok = 1;
}

/* one replay's camera scopes: per instance its view at alpha (and eye delta), per light value its override */
static float (*g_cv)[12];      /* per current instance: the view this replay draws it with (interpolated, else current) */
static float (*g_cde)[3];      /* ... E(alpha) - E(current) (LERPED), else 0 */
static float (*g_cp)[16];      /* ... the projection it draws with (interp_proj when g_cpl, else the current one) */
static uint8_t *g_cpl;         /* ... 1: g_cp is interpolated and differs from the current projection (patched) */
static uint8_t *g_cr;          /* ... InterpCamResult for this replay (a mid-alpha overflow cuts it here) */
static uint32_t g_capcv;
typedef struct { uint8_t fields, res; uint8_t pad[2]; float pos[3], spot[3]; } IpLo;
static IpLo *g_lo;             /* per current light value: its override (fields 0: the captured value) and result */
static uint32_t g_caplo;
static int g_cam_cut;          /* this replay's main camera cut (E13): no patch at all */
static int ip_zero3(const float v[3]) { return v[0] == 0.0f && v[1] == 0.0f && v[2] == 0.0f; }
/* a light vector (position or direction) at alpha: interpolated (pair: from the previous value) or world-held */
static InterpResult ip_light_vec(int dir, const float *v0, const float a0[3], const float *v1, const float a1[3],
                                 const float *va, float alpha, float out[3]) {
    if (dir && ip_zero3(a0) && ip_zero3(a1)) {   /* a zero vector (no spot direction): zero in every view */
        memcpy(out, a1, 3 * sizeof(float));
        return 0;
    }
    return dir ? interp_light_dir(v0, a0, v1, a1, va, alpha, out) : interp_light_pos(v0, a0, v1, a1, va, alpha, out);
}
static InterpLightResult ip_light_cut_reason(InterpResult r) {
    if (r & INTERP_CUT_NONFINITE) return INTERP_LIGHT_HOLD_NONFINITE;
    if (r & INTERP_CUT_SHEAR) return INTERP_LIGHT_HOLD_SHEAR;
    if (r & INTERP_CUT_TELEPORT) return INTERP_LIGHT_HOLD_TELEPORT;
    if (r & INTERP_CUT_ANTIPODAL) return INTERP_LIGHT_HOLD_ANTIPODAL;
    return INTERP_LIGHT_KEEP_DEGENERATE;
}
static __attribute__((noinline)) void ip_cam_eval(const Frame *c, const Frame *p, float alpha) {
    if (g_capcv < c->ncinst) {
        g_capcv = c->ncinst;
        g_cv = xrealloc(g_cv, g_capcv * sizeof *g_cv);
        g_cde = xrealloc(g_cde, g_capcv * sizeof *g_cde);
        g_cp = xrealloc(g_cp, g_capcv * sizeof *g_cp);
        g_cpl = xrealloc(g_cpl, g_capcv);
        g_cr = xrealloc(g_cr, g_capcv);
    }
    for (uint32_t i = 0; i < c->ncinst; i++) {
        const float *v1 = ip_inst_view(c, (int32_t)i);
        uint8_t res = c->cres[i];
        memset(g_cde[i], 0, sizeof g_cde[i]);
        if (res == INTERP_CAM_LERPED) {
            const float *v0 = ip_inst_view(p, c->cpair[i]);
            InterpResult r = interp_view(v0, v1, alpha, g_cv[i]);
            if (INTERP_IS_CUT(r)) {
                res = (uint8_t)ip_cam_cut_reason(r);   /* a mid-alpha result out of range: this sub-frame only */
            } else {
                float e0[3];
                interp_view_eye(v0, e0);
                for (int k = 0; k < 3; k++)
                    g_cde[i][k] = e0[k] + (c->cinst[i].eye[k] - e0[k]) * alpha - c->cinst[i].eye[k];
            }
        }
        if (res != INTERP_CAM_LERPED) memcpy(g_cv[i], v1, sizeof g_cv[i]);
        g_cr[i] = res;
        /* the projection (E3): a paired, uncut instance (its view LERPED, or SAME under a projection that changed without
           cutting) draws with interp_proj's at the same alpha. The pair's cut already judged both projections
           (ip_cam_pair); a result out of range keeps the current one for this replay */
        const float *p1 = ip_inst_proj(c, (int32_t)i);
        memcpy(g_cp[i], p1, sizeof g_cp[i]);
        g_cpl[i] = 0;
        if (g_proj_on && (res == INTERP_CAM_LERPED || res == INTERP_CAM_SAME) && c->cpair[i] >= 0) {
            const float *p0 = ip_inst_proj(p, c->cpair[i]);
            if (memcmp(p0, p1, sizeof g_cp[i]) && !INTERP_IS_CUT(interp_proj(p0, p1, alpha, g_cp[i])))
                g_cpl[i] = memcmp(g_cp[i], p1, sizeof g_cp[i]) != 0;
            if (!g_cpl[i]) memcpy(g_cp[i], p1, sizeof g_cp[i]);
        }
    }
    g_cam_cut = c->cmain >= 0 && ip_cam_is_cut(g_cr[c->cmain]);
    if (g_caplo < c->nlval) {
        g_caplo = c->nlval;
        g_lo = xrealloc(g_lo, g_caplo * sizeof *g_lo);
    }
    for (uint32_t v = 0; v < c->nlval; v++) {
        const LVal *l = &c->lval[v];
        uint32_t inst = c->lgrp[l->grp].inst;
        const float *v1 = ip_inst_view(c, (int32_t)inst), *va = g_cv[inst];
        IpLo *o = &g_lo[v];
        o->fields = 0;
        memcpy(o->pos, l->pos, sizeof o->pos);
        memcpy(o->spot, l->spot, sizeof o->spot);
        int32_t lp = c->lpair[v];
        InterpLightResult res = lp >= 0 ? INTERP_LIGHT_PAIRED : (InterpLightResult)(-1 - lp);
        if (res == INTERP_LIGHT_VERBATIM_SAME || res == INTERP_LIGHT_UNPAIRED_SAMEVAL) { o->res = (uint8_t)res; continue; }
        if (lp >= 0 && ip_cam_is_cut(g_cr[inst])) {   /* its pass cut (a shot change): never blended across it */
            lp = -1;
            res = INTERP_LIGHT_HOLD_NOPASS;
        }
        InterpResult rp = 0, rs = 0;
        if (lp >= 0) {   /* paired, changed: from the previous value under the previous pass's view */
            const LVal *q = &p->lval[lp];
            const float *v0 = ip_inst_view(p, c->cpair[inst]);
            rp = ip_light_vec(l->dir != 0, v0, q->pos, v1, l->pos, va, alpha, o->pos);
            rs = ip_light_vec(1, v0, q->spot, v1, l->spot, va, alpha, o->spot);   /* the spot direction always (E8) */
            int cut = (INTERP_IS_CUT(rp) && rp != INTERP_CUT_DEGENERATE) || (INTERP_IS_CUT(rs) && rs != INTERP_CUT_DEGENERATE);
            if (cut) res = ip_light_cut_reason(INTERP_IS_CUT(rp) && rp != INTERP_CUT_DEGENERATE ? rp : rs);
            else if (rp == INTERP_CUT_DEGENERATE || rs == INTERP_CUT_DEGENERATE) {
                /* a vector with nothing to interpolate (zero at either end): its current value held in world space, as
                   world-hold below (a zero current vector stays as it is), the other one interpolated */
                res = INTERP_LIGHT_KEEP_DEGENERATE;
                if (memcmp(va, v1, 12 * sizeof(float))) {
                    if (rp == INTERP_CUT_DEGENERATE) ip_light_vec(l->dir != 0, v1, l->pos, v1, l->pos, va, alpha, o->pos);
                    if (rs == INTERP_CUT_DEGENERATE) ip_light_vec(1, v1, l->spot, v1, l->spot, va, alpha, o->spot);
                }
            }
            if (!cut) goto done;
        }
        /* world-hold: the current value taken to world space by its pass's current view, back by the replay's (a value
           that is not interpolated never rides the interpolated camera; equal views give the captured value) */
        memcpy(o->pos, l->pos, sizeof o->pos);
        memcpy(o->spot, l->spot, sizeof o->spot);
        if (memcmp(va, v1, 12 * sizeof(float))) {
            rp = ip_light_vec(l->dir != 0, v1, l->pos, v1, l->pos, va, alpha, o->pos);
            rs = ip_light_vec(1, v1, l->spot, v1, l->spot, va, alpha, o->spot);
            (void)rp; (void)rs;   /* a cut leaves the captured value (out = curr) */
        }
    done:
        o->res = (uint8_t)res;
        if (memcmp(o->pos, l->pos, sizeof o->pos)) o->fields |= INTERP_FL_POS;
        if (memcmp(o->spot, l->spot, sizeof o->spot)) o->fields |= INTERP_FL_SPOT;
    }
}

/* per replay: the patch key of a draw's tuple of scope entries (S2: equal tuples share a key, unequal ones never do).
   Open addressing, emptied per replay by an epoch */
#define IP_PK_N 9   /* t[0]: the domain (1 VSF spans, 2 fragment-light overrides), then its entries */
static struct { uint32_t epoch, key; int32_t t[IP_PK_N]; } *g_pk;
static uint32_t g_capk, g_npk, g_pk_epoch;
#ifdef ALBW_TEST_HOOKS
static uint64_t g_pk_probes;   /* slots the lookups examined (interp_debug_patch_key_probes) */
uint64_t interp_debug_patch_key_probes(void) { return g_pk_probes; }
#define IP_PK_PROBE() (g_pk_probes++)
#else
#define IP_PK_PROBE() ((void)0)
#endif
/* a tuple's slot: FNV over its entries, then MurmurHash3's fmix64. Without the finalizer the multiply leaves small
   consecutive value indices (the usual entries) in one slot, and the lookups probed linearly from it (quadratic) */
static uint32_t ip_pk_slot(const int32_t t[IP_PK_N], uint32_t mask) {
    uint64_t h = 0;
    for (int s = 0; s < IP_PK_N; s++) h = (h ^ (uint32_t)t[s]) * 0x100000001b3ull;
    h ^= h >> 33; h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33; h *= 0xc4ceb9fe1a85ec53ull;
    h ^= h >> 33;
    return (uint32_t)h & mask;
}
static void ip_patch_keys_reset(void) {
    g_npk = 0;
    if (++g_pk_epoch == 0) {   /* wrapped: every slot is stale again */
        for (uint32_t i = 0; i < g_capk; i++) g_pk[i].epoch = 0;
        g_pk_epoch = 1;
    }
}
static uint32_t ip_patch_key(const int32_t t[IP_PK_N]) {
    if ((g_npk + 1) * 2 > g_capk) {   /* grown: the live entries move over */
        uint32_t ocap = g_capk, ncap = ocap ? ocap * 2 : 256;
        __typeof__(g_pk) old = g_pk;
        g_pk = calloc(ncap, sizeof *g_pk);
        if (!g_pk) abort();
        g_capk = ncap;
        for (uint32_t i = 0; i < ocap; i++) {
            if (old[i].epoch != g_pk_epoch) continue;
            uint32_t j = ip_pk_slot(old[i].t, ncap - 1);
            while (g_pk[j].epoch == g_pk_epoch) j = (j + 1) & (ncap - 1);
            g_pk[j] = old[i];
        }
        free(old);
    }
    uint32_t m = g_capk - 1;
    for (uint32_t j = ip_pk_slot(t, m);; j = (j + 1) & m) {
        IP_PK_PROBE();
        if (g_pk[j].epoch != g_pk_epoch) {
            g_pk[j].epoch = g_pk_epoch;
            memcpy(g_pk[j].t, t, sizeof g_pk[j].t);
            g_pk[j].key = ++g_npk;
            return g_pk[j].key;
        }
        if (!memcmp(g_pk[j].t, t, sizeof g_pk[j].t)) return g_pk[j].key;
    }
}

/* ---------------------------------------------------------------- palette scope: pairing (interp.h, 2F.2 S3) */
static int ip_verify(void);
static const char *const CUT_BIT_NAME[INTERP_SKIN_CUT_BITS] = {
    "same", "degenerate", "shear", "handedness", "scale-jump", "teleport", "turn", "pending", "nonconsec", "proj",
    "antipodal", "singular", "hierarchy", "uv-wrap", "nonfinite", "ssc-flip", "ssc-mismatch", "degenerate-ssc"};
/* the same skeleton at both ends: bone count, mode, parents, ResModel (or several at both ends, sharing one of the first
   two of each) and, when both are known and neither end names several, the model */
static int ip_skel_ident(const Frame *c, const SkSkel *a, const Frame *p, const SkSkel *b) {
    if (a->nbones != b->nbones || a->mode != b->mode) return 0;
    if (memcmp(c->skb + a->parent, p->skb + b->parent, (size_t)a->nbones * 2)) return 0;
    unsigned am = a->flags & INTERP_SKEL_RES_MULTI, bm = b->flags & INTERP_SKEL_RES_MULTI;
    if (am != bm || (!am && a->res != b->res)) return 0;
    if (am && a->res != b->res && a->res != b->res2 && a->res2 != b->res && a->res2 != b->res2) return 0;   /* disjoint */
    if (a->model && b->model && !((a->flags | b->flags) & INTERP_SKEL_MODEL_MULTI) && a->model != b->model) return 0;
    return 1;
}
/* the pair's InterpSkel (prepare and every evaluation alike): the snapshots' parents, world matrices and bone records,
   and the virtual root only when both ends know one single model */
static void ip_skin_sk(const Frame *c, const SkSkel *cs, const Frame *p, const SkSkel *ps, InterpSkel *sk) {
    int vroot = cs->model && ps->model && !((cs->flags | ps->flags) & INTERP_SKEL_MODEL_MULTI);
    *sk = (InterpSkel){cs->nbones, cs->mode, (const uint16_t *)(const void *)(c->skb + cs->parent),
                       (const float *)(const void *)(p->skb + ps->w), (const float *)(const void *)(c->skb + cs->w),
                       (const InterpBoneRec *)(const void *)(p->skb + ps->rec),
                       (const InterpBoneRec *)(const void *)(c->skb + cs->rec), vroot ? ps->model_mtx : NULL,
                       vroot ? cs->model_mtx : NULL};
}
/* every current skeleton a draw took a palette of: its previous-frame skeleton (same address, valid, same identity) and
   the prepared pair (interp_skel_prepare_ex, with the bone records and - when both ends know one single model - the
   virtual root). Once per pair, cached for the previous frame's submission id; counted once per pair */
static __attribute__((noinline)) void ip_skin_pair(Frame *c, const Frame *p) {
    if (c->spair_ok && c->spair_sid == p->submission_id) return;
    c->spr = ip_grow(c->spr, &c->capspr, c->nsks, sizeof *c->spr);
    uint32_t nbn = 0;
    for (uint32_t i = 0; i < c->nsks; i++) {
        SkPair *q = &c->spr[i];
        memset(q, 0, sizeof *q);
        q->prev = -1;
        q->res = 0xFF;
        q->info.cut_bone = -1;
        const SkSkel *cs = &c->sks[i];
        if (!cs->ndraw) continue;
        InterpSkinResult r = (InterpSkinResult)cs->why;
        int32_t px = -1;
        if (r == INTERP_SKIN_LERPED) {
            px = ip_skel_find(p, cs->skel);
            if (px < 0 || !p->sks[px].ndraw) r = INTERP_SKIN_SNAP_NO_PREV;   /* none, or the previous picture drew none of it */
            else if (p->sks[px].why) r = INTERP_SKIN_SNAP_PREV_INVALID;
            else if (!ip_skel_ident(c, cs, p, &p->sks[px])) r = INTERP_SKIN_SNAP_IDENTITY;
        }
        if (r == INTERP_SKIN_LERPED) {
            InterpSkel sk;
            ip_skin_sk(c, cs, p, &p->sks[px], &sk);
            q->prev = px;
            q->bone0 = nbn;
            nbn += cs->nbones;
            c->skbn = ip_grow(c->skbn, &c->capskbn, nbn, sizeof *c->skbn);
            InterpResult b = interp_skel_prepare_ex(&sk, c->skbn + q->bone0, &q->info);
            q->bits = b;
            r = INTERP_IS_CUT(b) ? INTERP_SKIN_SNAP_CUT : (b & INTERP_SAME) ? INTERP_SKIN_SAME : INTERP_SKIN_LERPED;
            g_perf.skin_ssc += q->info.ssc;
            g_perf.skin_ssc_uframe += q->info.ssc_uframe;
            g_perf.skin_collapsed += q->info.collapsed;
            g_perf.skin_vroot_fallback += q->info.vroot_fallback;
            g_perf.skin_cb_root += q->info.cb_root;
            g_perf.skin_cb_world += q->info.cb_world;
            g_perf.skin_cb_cut += q->info.cb_cut;
            if (r == INTERP_SKIN_SNAP_CUT) {
                for (int k = 0; k < INTERP_SKIN_CUT_BITS; k++)
                    if (b >> k & 1) g_perf.skin_cut_bits[k]++;
                if (cs->mode == 2) g_perf.skin_mode2++;
                if (g_perf_on > 0 && ip_log_due(g_perf.skin_pair[INTERP_SKIN_SNAP_CUT] + 1))
                    fprintf(stderr, "interp-skin: cut skeleton %#x res %#x mode %u bones %u cut bone %d bits %#x\n", cs->skel,
                            cs->res, cs->mode, cs->nbones, q->info.cut_bone, (unsigned)b);
            }
        }
        q->res = (uint8_t)r;
        g_perf.skin_pair[r]++;
    }
    c->spair_sid = p->submission_id;
    c->spair_ok = 1;
}

/* one paired replay's scope counts (InterpPerf), added when the replay succeeds */
typedef struct {
    uint32_t model[INTERP_MODEL_COUNT], model_multi;
    uint32_t cam[INTERP_CAM_RESULTS], cam_main[INTERP_CAM_RESULTS], cam_proj_diff, cam_draws, cam_draws_patched;
    uint32_t cam_proj_lerped, cam_draws_proj_patched;
    uint32_t nrm[INTERP_NRM_COUNT], nrm_patched, nrm_unmatched_main;
    uint32_t eft[INTERP_EFT_COUNT], eft_patched, eft_eye_patched, eft_eye_dev[4];
    uint32_t light[INTERP_LIGHT_COUNT], light_swap, lit_draws, fl_patched, fl_not_main, texgen_cam, vertl;
    uint32_t skin[INTERP_SKIN_COUNT], skin_draws, skin_draws_patched, skin_draws_verbatim;
    int span_conflict;   /* a scope's span did not fit (room, or registers another scope patches): the replay is refused */
} IpRc;

/* palette scope, per paired replay (2F.2 S4): each current skeleton's result in this replay (the pair's, or
   SNAP_EVAL_NONFINITE; 0xFF: no claimed draw), the lerped skeletons' in-between world matrices and the palettes of their
   records (12 nb floats each, the registers' layout). Host scratch, grow-only. g_skin_live: this replay evaluated it */
static uint8_t *g_sres; static uint32_t g_capsres;
static uint32_t *g_swo; static uint32_t g_capswo;     /* skeleton -> its in-between world matrices in g_skw */
static float *g_skw; static uint32_t g_capskw;
static uint32_t *g_pofs; static uint32_t g_cappofs;   /* record -> its palette in g_pout (UINT32_MAX: none) */
static float *g_pout; static uint32_t g_cappout;
static int g_skin_live;
/* one record's palette from the world matrices w (nbones): interp_skin_palette on the record's copied bones / inverse
   binds. The matrices written (nb when it succeeds), or INTERP_PAL_REFUSED / _NONFINITE */
static int ip_rec_palette(const Frame *f, const SkPal *r, const float *w, int nbones, float *out) {
    uint16_t bones[INTERP_PALETTE_MAX];
    float ib[INTERP_PALETTE_MAX * 12];
    int nb = r->nb <= INTERP_PALETTE_MAX ? r->nb : INTERP_PALETTE_MAX;
    memcpy(bones, f->skb + r->bones, (size_t)nb * sizeof *bones);
    if (r->ib) memcpy(ib, f->skb + r->ib, (size_t)nb * 12 * sizeof(float));
    return interp_skin_palette(r->kind, nb, bones, r->ib ? ib : NULL, w, nbones, out);
}
/* evaluate at alpha: every LERPED skeleton (interp_skel_eval_ex), then every palette record of one that a draw took
   (finite and in range). Any failure snaps the whole skeleton for this replay, and all of it is done before the first
   draw is patched [A8]. Counted per skeleton (once per replay) */
static __attribute__((noinline)) void ip_skin_eval(Frame *c, const Frame *p, float alpha, IpRc *rc) {
    g_sres = ip_grow(g_sres, &g_capsres, c->nsks, sizeof *g_sres);
    g_swo = ip_grow(g_swo, &g_capswo, c->nsks, sizeof *g_swo);
    uint32_t nw = 0;
    for (uint32_t i = 0; i < c->nsks; i++) {
        g_sres[i] = c->spr[i].res;
        g_swo[i] = nw;
        if (g_sres[i] == INTERP_SKIN_LERPED) nw += (uint32_t)c->sks[i].nbones * 12u;
    }
    g_skw = ip_grow(g_skw, &g_capskw, nw, sizeof *g_skw);
    for (uint32_t i = 0; i < c->nsks; i++) {
        if (g_sres[i] != INTERP_SKIN_LERPED) continue;
        const SkPair *q = &c->spr[i];
        InterpSkel sk;
        ip_skin_sk(c, &c->sks[i], p, &p->sks[q->prev], &sk);
        if (interp_skel_eval_ex(&sk, c->skbn + q->bone0, &q->info, alpha, g_skw + g_swo[i]) & INTERP_CUT_NONFINITE)
            g_sres[i] = INTERP_SKIN_SNAP_EVAL_NONFINITE;
    }
    g_pofs = ip_grow(g_pofs, &g_cappofs, c->nskp, sizeof *g_pofs);
    uint32_t np = 0;
    for (uint32_t k = 0; k < c->nskp; k++) {
        const SkPal *r = &c->skp[k];
        g_pofs[k] = UINT32_MAX;
        if (r->status != INTERP_PALCAP_OK || r->verb || !r->ndraw || r->skel < 0 || g_sres[r->skel] != INTERP_SKIN_LERPED) continue;
        g_pofs[k] = np;
        np += 12u * r->nb;
    }
    g_pout = ip_grow(g_pout, &g_cappout, np, sizeof *g_pout);
    for (uint32_t k = 0; k < c->nskp; k++) {
        const SkPal *r = &c->skp[k];
        if (g_pofs[k] == UINT32_MAX || g_sres[r->skel] != INTERP_SKIN_LERPED) continue;
        if (ip_rec_palette(c, r, g_skw + g_swo[r->skel], c->sks[r->skel].nbones, g_pout + g_pofs[k]) != r->nb)
            g_sres[r->skel] = INTERP_SKIN_SNAP_EVAL_NONFINITE;
    }
    for (uint32_t i = 0; i < c->nsks; i++)
        if (g_sres[i] != 0xFF) rc->skin[g_sres[i]]++;
    g_skin_live = 1;
}
/* ALBW_INTERP_VERIFY, per paired replay: an alpha 0 record consistency check. For each LERPED skeleton the alpha 0
   evaluation (interp_skel_eval_ex at alpha 0 is a copy of the previous snapshot's world matrices) rebuilds every current
   record a draw took that has a twin in the previous frame's skeleton (same mesh, sub-mesh or bone, path, start register;
   a twin a draw took there), and the result must equal, bit for bit, the floats the previous frame drew there; a twin
   whose kind or matrix count differs fails. Both sides come from the paired previous skeleton, so it checks the current
   records' static bones / inverse binds / kind against the previous frame's and the snapshots against what was drawn, not
   which previous skeleton the pairing chose (an address reused by another instance of the same mesh passes) and not the
   interpolation */
static uint64_t g_skv_checked, g_skv_failed;
static int32_t *g_vbh; static uint32_t g_capvbh;   /* previous skeleton -> its first record (bucket list) */
static int32_t *g_vbn; static uint32_t g_capvbn;
static __attribute__((noinline)) void ip_skin_verify(const Frame *c, const Frame *p) {
    g_vbh = ip_grow(g_vbh, &g_capvbh, p->nsks, sizeof *g_vbh);
    g_vbn = ip_grow(g_vbn, &g_capvbn, p->nskp, sizeof *g_vbn);
    for (uint32_t i = 0; i < p->nsks; i++) g_vbh[i] = -1;
    for (uint32_t k = p->nskp; k-- > 0;) {
        const SkPal *r = &p->skp[k];
        if (r->status != INTERP_PALCAP_OK || r->verb || r->claim < 0 || !r->ndraw || r->skel < 0) continue;
        g_vbn[k] = g_vbh[r->skel];
        g_vbh[r->skel] = (int32_t)k;
    }
    static float *w0;
    static uint32_t capw0, *wo, capwo;
    wo = ip_grow(wo, &capwo, c->nsks, sizeof *wo);
    uint32_t nw = 0;
    for (uint32_t i = 0; i < c->nsks; i++) {
        wo[i] = nw;
        if (c->spr[i].res == INTERP_SKIN_LERPED) nw += (uint32_t)c->sks[i].nbones * 12u;
    }
    w0 = ip_grow(w0, &capw0, nw, sizeof *w0);
    for (uint32_t i = 0; i < c->nsks; i++) {
        const SkPair *q = &c->spr[i];
        if (q->res != INTERP_SKIN_LERPED) continue;
        InterpSkel sk;
        ip_skin_sk(c, &c->sks[i], p, &p->sks[q->prev], &sk);
        interp_skel_eval_ex(&sk, c->skbn + q->bone0, &q->info, 0.0f, w0 + wo[i]);   /* alpha 0: the previous W */
    }
    float pal[INTERP_PALETTE_MAX * 12];
    for (uint32_t k = 0; k < c->nskp; k++) {
        const SkPal *r = &c->skp[k];
        if (r->status != INTERP_PALCAP_OK || r->verb || r->claim < 0 || !r->ndraw || r->skel < 0) continue;
        const SkPair *q = &c->spr[r->skel];
        if (q->res != INTERP_SKIN_LERPED) continue;
        int32_t t = g_vbh[q->prev];
        while (t >= 0) {
            const SkPal *o = &p->skp[t];
            if (o->mesh == r->mesh && o->idx == r->idx && o->path == r->path && o->start == r->start) break;
            t = g_vbn[t];
        }
        if (t < 0) continue;   /* no twin drawn in the previous frame: nothing to compare */
        const IpClaim *cl = &p->claim[p->skp[t].claim];
        int ok = p->skp[t].kind == r->kind && p->skp[t].nb == r->nb;   /* the same sub-mesh's static data changed: a failure */
        int n = ok ? ip_rec_palette(c, r, w0 + wo[r->skel], c->sks[r->skel].nbones, pal) : -1;
        ok = ok && n == r->nb && 3 * n == cl->count;
        for (uint32_t g = 0; ok && g < cl->nseg; g++) {
            const IpSeg *sg = &p->seg[cl->seg0 + g];
            ok = !memcmp(p->arena + sg->voff, pal + 4 * (sg->reg - cl->reg), (size_t)sg->count * 4 * sizeof(float));
        }
        g_skv_checked++;
        if (ok) continue;
        g_skv_failed++;
        if (ip_log_due(g_skv_failed))
            fprintf(stderr, "interp-verify-fail: submission %u: skin: skeleton %#x record %u (mesh %#x %s %u, c%u, %u "
                    "matrices) rebuilt at alpha 0 is not the previous frame's palette (alpha 0 record check)\n",
                    (unsigned)c->submission_id, c->sks[r->skel].skel, (unsigned)k, r->mesh, r->path ? "bone" : "sub-mesh",
                    (unsigned)r->idx, (unsigned)r->start, (unsigned)r->nb);
    }
}

/* a span over registers no other span of the patch writes. 0: refused (room or an overlap) - two scopes claim the same
   registers, so the draw has no consistent patch: rc->span_conflict, and the whole replay is refused (INTERP_FB_PATCH),
   never a partial patch */
static int ip_span_add(InterpPatch *pt, IpRc *rc, const float *v, int reg, int count) {
    int ok = pt->nspan < INTERP_PATCH_SPANS;
    for (int k = 0; ok && k < pt->nspan; k++)
        if (reg < pt->span[k].reg + pt->span[k].count && pt->span[k].reg < reg + count) ok = 0;
    if (!ok) {
        rc->span_conflict = 1;
        return 0;
    }
    pt->span[pt->nspan++] = (InterpRegSpan){v, (uint8_t)reg, (uint8_t)count, {0, 0}};
    return 1;
}

/* the patch of node i's draw in this paired replay (NULL: verbatim); counts its scopes' results */
static __attribute__((noinline)) const InterpPatch *ip_patch_for(const Frame *f, const Frame *p, uint32_t i, IpRc *rc) {
    static InterpPatch pt;
    static float nrm_rows[12], eye_reg[4];   /* derived register values (read during render_replay_draw only) */
    if (g_cam_cut) return NULL;   /* E13: the main camera cut (a shot change) - the current frame exactly */
    int32_t t[IP_PK_N], u[IP_PK_N];   /* the VSF / fragment-light patch-key tuples */
    for (int k = 0; k < IP_PK_N; k++) t[k] = u[k] = -1;
    t[0] = 1;
    u[0] = 2;
    pt.nspan = pt.nfl = 0;
    pt.vsf_key = pt.fl_key = 0;
    int32_t mv = f->nsc[(size_t)i * IP_SCOPE_COUNT + IP_SCOPE_MODEL];
    if (mv >= 0) {
        rc->model[g_mres[mv]]++;
        if (f->mkey[f->mval[mv].key].nval > 1) rc->model_multi++;
        if (g_mres[mv] == INTERP_MODEL_LERPED && ip_span_add(&pt, rc, g_mout[mv], f->mkey[f->mval[mv].key].reg, 3)) t[1] = mv;
    }
    /* palette scope: a record of a skeleton lerped in this replay - its rebuilt palette over c[start .. start + 3 nb - 1],
       the record in the key (draws sharing a VSF block and camera but not a palette never share an upload) */
    int32_t pr = g_skin_live ? f->nsc[(size_t)i * IP_SCOPE_COUNT + IP_SCOPE_PALETTE] : -1;
    if (pr >= 0) {
        const SkPal *r = &f->skp[pr];
        rc->skin_draws++;
        if (g_pofs[pr] != UINT32_MAX && g_sres[r->skel] == INTERP_SKIN_LERPED &&
            ip_span_add(&pt, rc, g_pout + g_pofs[pr], r->start, 3 * r->nb)) {
            t[7] = pr;
            rc->skin_draws_patched++;
        } else {
            rc->skin_draws_verbatim++;
        }
    }
    const CNode *cn = &f->cnode[i];
    if (cn->kind == CN_H3D) {
        int32_t I = cn->inst;
        rc->cam_draws++;
        if (cn->flags & CNF_TEXGEN) rc->texgen_cam++;
        if (cn->flags & CNF_VERTL) rc->vertl++;
        if (g_cr[I] == INTERP_CAM_LERPED && memcmp(g_cv[I], ip_inst_view(f, I), sizeof g_cv[I]) &&
            ip_span_add(&pt, rc, g_cv[I], IP_REG_VIEW, 3)) {
            t[2] = I;
            rc->cam_draws_patched++;
        }
        if (g_cpl[I] && ip_span_add(&pt, rc, g_cp[I], IP_REG_CAM, 4)) {   /* its interpolated projection (c86..c89) */
            t[8] = I;
            rc->cam_draws_proj_patched++;
        }
        /* NormMtx: the matched camera's interpolated rotation (whole rows when they were its view bit for bit). A draw
           whose own camera is cut or unpaired is drawn as the current frame (its view, its lights): so is its NormMtx,
           also another camera's */
        InterpNrmResult nc = (InterpNrmResult)cn->nrm;
        int32_t src = cn->aux;
        int own_cur = g_cr[I] != INTERP_CAM_LERPED && g_cr[I] != INTERP_CAM_SAME;
        for (uint32_t k = 1; nc == INTERP_NRM_OTHER && k < cn->ncand; k++) {
            const float *a = g_cv[src], *b = g_cv[f->cand[cn->cand0 + k]];
            for (int r = 0; r < 3; r++)
                if (memcmp(a + r * 4, b + r * 4, 3 * sizeof(float))) nc = INTERP_NRM_AMBIGUOUS;
        }
        if ((nc == INTERP_NRM_OWN || (nc == INTERP_NRM_OTHER && !own_cur)) && g_cr[src] == INTERP_CAM_LERPED) {
            const float *va = g_cv[src], *rows = va;
            int mode = 1;
            if (!(cn->flags & CNF_NRM_BITS)) {   /* near: the rotation rows, the captured translation column */
                IpDrawRef d = ip_draw_ref(f, i);
                memcpy(nrm_rows, ip_regs(f, d.vsf, IP_REG_NRM), sizeof nrm_rows);
                for (int r = 0; r < 3; r++) memcpy(nrm_rows + r * 4, va + r * 4, 3 * sizeof(float));
                rows = nrm_rows;
                mode = 2;
            }
            if (ip_span_add(&pt, rc, rows, IP_REG_NRM, 3)) {
                t[3] = src;
                t[4] = mode;
                rc->nrm_patched++;
            }
        } else if (nc == INTERP_NRM_OTHER && g_cr[src] != INTERP_CAM_SAME) {
            nc = INTERP_NRM_OTHER_CUT;
        }
        rc->nrm[nc]++;
        if (nc == INTERP_NRM_OWN && !(cn->flags & CNF_NRM_BITS)) rc->nrm[INTERP_NRM_NEAR]++;
        if (nc == INTERP_NRM_UNMATCHED && I == f->cmain) rc->nrm_unmatched_main++;
        /* fragment lights: each active slot's override (one per light id) */
        if (cn->nl) {
            rc->lit_draws++;
            if (I != f->cmain) rc->fl_not_main++;
            for (int k = 0; k < cn->nl; k++) {
                int32_t v = cn->lv[k];
                const IpLo *o = &g_lo[v];
                if (!o->fields) continue;
                uint8_t id = f->lgrp[f->lval[v].grp].id;
                int dup = 0;
                for (int q = 0; q < pt.nfl; q++) dup |= pt.fl[q].id == id;
                if (dup || pt.nfl >= INTERP_PATCH_LIGHTS) continue;   /* (one value per id: a repeated slot) */
                InterpFlLight *l = &pt.fl[pt.nfl++];
                memset(l, 0, sizeof *l);
                l->id = id;
                l->fields = o->fields;
                memcpy(l->pos, o->pos, sizeof l->pos);
                memcpy(l->spot, o->spot, sizeof l->spot);
                u[1 + k] = v;
            }
            if (pt.nfl) rc->fl_patched++;
        }
    } else if (cn->kind == CN_EFT) {
        int32_t I = cn->inst, K = cn->aux;
        IpDrawRef d = ip_draw_ref(f, i);
        const float *c85 = ip_regs(f, d.vsf, IP_REG_EYE);
        if (I < 0) {   /* no camera of its target: verbatim (a UI camera when the previous frame drew it too) */
            InterpEftResult er = INTERP_EFT_UNMATCHED;
            int32_t ptg = f->tpair[cn->cand0];
            for (int32_t e = ptg >= 0 ? p->ctgt[ptg].efirst : -1; e >= 0 && er == INTERP_EFT_UNMATCHED; e = p->ev[e].next)
                if (!memcmp(p->arena + p->ev[e].voff, c85, 8 * 4 * sizeof(float))) er = INTERP_EFT_STATIC;
            rc->eft[er]++;
        } else {
            rc->eft[K < 0 ? INTERP_EFT_EYE_UNMATCHED : INTERP_EFT_MATCHED]++;
            if (g_cr[I] == INTERP_CAM_LERPED && memcmp(g_cv[I], ip_inst_view(f, I), sizeof g_cv[I]) &&
                ip_span_add(&pt, rc, g_cv[I], IP_REG_VIEW, 3)) {
                t[5] = I;
                rc->eft_patched++;
            }
            /* its c86..c89 are camera I's projection bit for bit: camera I's interpolated one (an H3D draw's t[8] is the
               same patch: equal keys, equal spans) */
            if (g_cpl[I] && ip_span_add(&pt, rc, g_cp[I], IP_REG_CAM, 4)) {
                t[8] = I;
                rc->cam_draws_proj_patched++;
            }
            if (K >= 0) {
                float dev = 0.0f;
                for (int c = 0; c < 3; c++) {
                    float dd = c85[c] - f->cinst[K].eye[c];
                    if (dd < 0.0f) dd = -dd;
                    if (dd > dev) dev = dd;
                }
                rc->eft_eye_dev[dev == 0.0f ? 0 : dev < 1e-6f ? 1 : dev < 1e-5f ? 2 : 3]++;
                /* the eye moves with camera K's eye (camera 0's in pass 1 too: never the view source's -R^T t, E9); a zero
                   delta component keeps the captured bits (-0.0 included). Not when the camera it copied is cut or
                   unpaired: that pass is drawn as the current frame */
                if (g_cr[K] == INTERP_CAM_LERPED && (g_cr[I] == INTERP_CAM_LERPED || g_cr[I] == INTERP_CAM_SAME)) {
                    memcpy(eye_reg, c85, sizeof eye_reg);
                    for (int c = 0; c < 3; c++)
                        if (g_cde[K][c] != 0.0f) eye_reg[c] += g_cde[K][c];
                    if (memcmp(eye_reg, c85, sizeof eye_reg) && ip_span_add(&pt, rc, eye_reg, IP_REG_EYE, 1)) {
                        t[6] = K;
                        rc->eft_eye_patched++;
                    }
                }
            }
        }
    }
    if (pt.nspan) pt.vsf_key = ip_patch_key(t);
    if (pt.nfl) pt.fl_key = ip_patch_key(u);
    return pt.nspan || pt.nfl ? &pt : NULL;
}

__attribute__((noinline)) int interp_submission_seal(uintptr_t top_display) {
    Frame *f = ip_building();
    if (!f) return 0;
    uint64_t t0 = ip_now_ns();
    render_cap_end();   /* a GL error the submission left pending: the canonical output is not what was captured */
    g_cap_on = 0;
    g_perf.submit_ns += t0 - f->t_begin;
    if (t0 - f->t_begin > g_perf.submit_ns_max) g_perf.submit_ns_max = t0 - f->t_begin;
    ip_ring_put(INTERP_PCT_SUBMIT, t0 - f->t_begin);
    if (f->failed) {
        f->eligible = 0;
    } else if (interp_cfg_gen() != f->cfg_gen) {
        f->eligible = 0; f->why = INTERP_FB_CFG_GEN;
    } else if (interp_inval_gen() != f->inval_gen) {
        f->eligible = 0; f->why = INTERP_FB_INVAL_GEN;   /* invalidated while it was captured */
    } else {
        ip_closure(f, top_display);
    }
    /* the staged vertices / indices into the frame's own buffers: a failed upload (allocation, GL error)
       leaves nothing to replay from */
    if (f->eligible && (!render_replay_upload(0, f->vst, f->vlen, &f->vbo, &f->vbo_cap) ||
                        !render_replay_upload(1, f->ist, f->ilen, &f->ibo, &f->ibo_cap))) {
        f->eligible = 0;
        f->why = INTERP_FB_MISSING_RESOURCE;
    }
    if (f->eligible) {
        g_perf.eligible++;
        g_perf.nodes_kept += f->kept;
        g_perf.nodes_pruned += f->nnode - f->kept;
    } else {
        ip_perf_fallback(f->why);
    }
    f->state = FR_SEALED;
    if (f->alen > g_perf.arena_bytes_max) g_perf.arena_bytes_max = f->alen;
    if (f->vlen > g_perf.vtx_bytes_max) g_perf.vtx_bytes_max = f->vlen;
    if (f->ilen > g_perf.idx_bytes_max) g_perf.idx_bytes_max = f->ilen;
    if (f->nsks > g_perf.skel_per_frame_max) g_perf.skel_per_frame_max = f->nsks;
    if (f->sklen > 8 && f->sklen > g_perf.skin_bytes_max) g_perf.skin_bytes_max = f->sklen;
    /* rotate: the old previous frame is dropped (its texture references released) */
    if (g_prev >= 0) ip_frame_clear(&g_fr[g_prev]);
    g_prev = g_curr;
    g_curr = g_build;
    g_build = -1;
    g_perf.sealed++;
    ip_retire_process();
    uint64_t t1 = ip_now_ns();
    g_perf.seal_ns += t1 - t0;
    if (t1 - t0 > g_perf.seal_ns_max) g_perf.seal_ns_max = t1 - t0;
    ip_ring_put(INTERP_PCT_SEAL, t1 - t0);
    return f->eligible;
}

void interp_reset(void) {
    interp_submission_abort();
    for (int i = 0; i < 3; i++) {
        Frame *f = &g_fr[i];
        ip_frame_clear(f);   /* stamps what it names with its last replay's fence point */
        /* frame-owned buffers: a replay of this frame may still be reading them */
        ip_retire(RET_BUF, f->vbo);
        ip_retire(RET_BUF, f->ibo);
        f->vbo = f->ibo = 0;
        f->vbo_cap = f->ibo_cap = 0;
    }
    g_curr = g_prev = g_build = -1;
    g_out_tex = 0;
    g_present_tex = 0;
    ip_retire_process();
}

/* ================================================================== replay */

static uintptr_t *g_twins; static size_t g_captwins;
static GLuint g_tq[2]; static int g_tq_pending[2], g_tq_next;

static __attribute__((noinline)) void ip_gpu_timer_poll(void) {
    if (!igl_gen_queries) return;
    for (int i = 0; i < 2; i++) {
        if (!g_tq_pending[i]) continue;
        GLuint avail = 0;
        igl_get_query_objectuiv(g_tq[i], IGL_QUERY_RESULT_AVAILABLE, &avail);
        if (!avail) continue;
        uint64_t ns = 0;
        igl_get_query_objectui64v(g_tq[i], IGL_QUERY_RESULT, &ns);
        g_perf.gpu_ns += ns;
        g_perf.gpu_samples++;
        ip_ring_put(INTERP_PCT_GPU, ns);
        g_tq_pending[i] = 0;
    }
}

static InterpStatus ip_replay_fail(InterpFallback r, InterpFallback *why) {
    g_perf.fallbacks++;
    ip_perf_fallback(r);
    g_out_tex = 0;
    if (why) *why = r;
    return INTERP_CANONICAL;
}

static InterpFallback ip_gens_check(const Frame *f) {
    if (interp_cfg_gen() != f->cfg_gen) return INTERP_FB_CFG_GEN;
    if (interp_inval_gen() != f->inval_gen) return INTERP_FB_INVAL_GEN;
    return INTERP_FB_NONE;
}

/* alpha admission (interp.h InterpAdmit), for a replay of `c` (the current frame, sealed and eligible). The current
   frame's own generations are the replay's checks (a whole-frame fallback). A paired replay needs nothing re-checked for
   the previous frame after the scan-out: admitted, both frames carry the generations current at admission, so the
   replay's final check of the current frame fails exactly when the previous frame's would. */
static InterpAdmit ip_admit(const Frame *c, float alpha) {
    if (alpha == 1.0f) return INTERP_ADMIT_IDENTITY;
    const Frame *p = g_prev >= 0 ? &g_fr[g_prev] : NULL;
    if (!p || p->state != FR_SEALED) return INTERP_ADMIT_SNAP_NO_PREV;
    /* the one ineligible previous frame still paired: sealed eligible (complete capture, closure, uploaded vertices),
       then demoted by an in-place texture write (interp_texture_mutated). Pairing takes no texture from it (Phase 1:
       host metadata and its retained vertex buffers). A capture failed by a same-submission write (failed, also
       TEX_MUTATED) is truncated: snapped like every other reason */
    if (!p->eligible && (p->failed || p->why != INTERP_FB_TEX_MUTATED)) return INTERP_ADMIT_SNAP_PREV_INELIGIBLE;
    if (c->submission_id != p->submission_id + 1u) return INTERP_ADMIT_SNAP_ID_GAP;
    if (c->cfg_gen != p->cfg_gen) return INTERP_ADMIT_SNAP_CFG_GEN;
    if (ip_gens_check(p) != INTERP_FB_NONE) return INTERP_ADMIT_SNAP_PREV_GENS;
    return INTERP_ADMIT_PAIRED;
}

static void ip_ct_rec(IpCtRec *r, uint32_t sid, float alpha, const char *res, const float *v, const float *pj) {
    r->valid = 1;
    r->sid = sid;
    r->alpha = alpha;
    snprintf(r->res, sizeof r->res, "%s", res);
    r->has_cam = v && pj;
    if (v) memcpy(r->view, v, sizeof r->view); else memset(r->view, 0, sizeof r->view);
    if (pj) memcpy(r->proj, pj, sizeof r->proj); else memset(r->proj, 0, sizeof r->proj);
}
static void ip_ct_note_replay(const Frame *f, const Frame *pf, float alpha) {
    int32_t m = f->scoped ? f->cmain : -1;
    if (pf && m >= 0) {
        char rb[24];
        snprintf(rb, sizeof rb, "%s%s", CAM_NAME[g_cr[m]], g_cam_cut ? "/frame" : "");
        ip_ct_rec(&g_ct_last, f->submission_id, alpha, rb, g_cam_cut ? ip_inst_view(f, m) : g_cv[m],
                  g_cam_cut ? ip_inst_proj(f, m) : g_cp[m]);
    } else {
        ip_ct_rec(&g_ct_last, f->submission_id, alpha, pf ? "none" : "snap", m >= 0 ? ip_inst_view(f, m) : NULL,
                  m >= 0 ? ip_inst_proj(f, m) : NULL);
    }
}
static void ip_ct_stop(const char *why) {
    fprintf(stderr, "interp: ALBW_INTERP_CAMTRACE=%s: %s (no more lines)\n", g_ct_path, why);
    fclose(g_ct_fp);
    g_ct_fp = NULL;
    g_ct_failed = 1;
}
/* one line; 0 when the file failed or reached ALBW_INTERP_CAMTRACE_MAX (closed) */
static int ip_ct_line(uint64_t t_call, uint64_t t_ret, const char *kind, const IpCtRec *r) {
    static const IpCtRec none = {0, 0, 0, 0.0f, "unavailable", {0}, {0}};   /* the picture's record is not known */
    if (!r->valid) r = &none;
    const float *v = r->view, *pj = r->proj;
    float e[3] = {0, 0, 0};
    if (r->has_cam) interp_view_eye(v, e);
    int n = fprintf(g_ct_fp, "%.6f %s %u %.3f %s %.6f %.6f %.6f %.6f %.6f %.6f %.6f %.6f %.6f %.6f %.3f\n",
                    (double)t_ret * 1e-9, kind, (unsigned)r->sid, (double)r->alpha, r->res, (double)e[0], (double)e[1],
                    (double)e[2], (double)-v[8], (double)-v[9], (double)-v[10],
                    sqrt((double)pj[0] * pj[0] + (double)pj[1] * pj[1]), sqrt((double)pj[4] * pj[4] + (double)pj[5] * pj[5]),
                    (double)pj[2], (double)pj[6], t_call && t_ret >= t_call ? (double)(t_ret - t_call) * 1e-6 : -1.0);
    if (n < 0 || ferror(g_ct_fp)) {
        ip_ct_stop(strerror(errno));
        return 0;
    }
    if (g_ct_max > 0 && ++g_ct_lines >= g_ct_max) {
        if (fprintf(g_ct_fp, "# stopped after %lld lines (ALBW_INTERP_CAMTRACE_MAX)\n", g_ct_lines) < 0 || fflush(g_ct_fp))
            ip_ct_stop(strerror(errno));
        else
            ip_ct_stop("ALBW_INTERP_CAMTRACE_MAX reached");
        return 0;
    }
    return 1;
}
void interp_debug_camtrace_take_last(void) { g_ct_taken = g_ct_last; }
void interp_camtrace_present(int pic, uint64_t t_call_ns, uint64_t t_ret_ns) {
    ip_cfg_load();
    if (!g_ct_path || g_ct_failed) return;
    if (pic == INTERP_CT_SUB) {   /* between the swaps: no file I/O, held for the canonical swap's call */
        g_ct_held = g_ct_taken;   /* (invalid: an in-between picture with no record, "unavailable") */
        g_ct_held_on = 1;
        g_ct_held_call = t_call_ns;
        g_ct_held_ret = t_ret_ns;
        return;
    }
    if (!g_ct_fp) {
        g_ct_fp = fopen(g_ct_path, "w");
        if (!g_ct_fp) {
            fprintf(stderr, "interp: ALBW_INTERP_CAMTRACE=%s: cannot open it (no camera trace)\n", g_ct_path);
            g_ct_failed = 1;
            return;
        }
        setvbuf(g_ct_fp, NULL, _IOFBF, 1 << 16);   /* written in blocks; the exits flush (fflush(NULL) before _exit) */
        fprintf(g_ct_fp, "# t_s pic sid alpha cam eye_x eye_y eye_z fwd_x fwd_y fwd_z focal0 focal1 shift0 shift1 swap_ms"
                         " (ALBW_INTERP_PROJ %s)\n", g_proj_on ? "on" : "0");
        fprintf(stderr, "interp: camera trace (ALBW_INTERP_CAMTRACE) to %s\n", g_ct_path);
    }
    int ok = 1;
    if (g_ct_held_on) {   /* this tick's in-between picture, presented before the canonical one */
        ok = ip_ct_line(g_ct_held_call, g_ct_held_ret, "sub", &g_ct_held);
        g_ct_held_on = 0;
    }
    /* the canonical swap: the canonical picture, or (ALBW_INTERP_ALPHA's debug present) the replay composited in its
       place */
    if (ok) ip_ct_line(t_call_ns, t_ret_ns, pic == INTERP_CT_REPLAY ? "replay" : "canon",
                       pic == INTERP_CT_REPLAY ? &g_ct_taken : &g_ct_canon);
    g_ct_taken.valid = 0;
    g_ct_canon.valid = 0;
}

__attribute__((noinline)) InterpStatus interp_replay_frame(float alpha, int out_w, int out_h, InterpFallback *why) {
    ip_cfg_load();
    uint64_t t0 = ip_now_ns();
    g_perf.replays++;
    g_out_tex = 0;   /* nothing is published until the final check below */
    g_present_tex = 0;   /* a debug present names replay_screen[0], which this replay rewrites */
    if (why) *why = INTERP_FB_NONE;
    if (!g_enabled) return ip_replay_fail(INTERP_FB_DISABLED, why);
    if (g_replaying || g_cap_on) return ip_replay_fail(INTERP_FB_REENTRANT, why);
    /* finite and in (0, 1]: NaN, infinities, <= 0 and > 1 are refused (the comparisons are false for NaN) */
    if (!(alpha > 0.0f && alpha <= 1.0f)) return ip_replay_fail(INTERP_FB_ALPHA, why);
    Frame *f = g_curr >= 0 ? &g_fr[g_curr] : NULL;
    if (!f || f->state != FR_SEALED) return ip_replay_fail(INTERP_FB_NO_FRAME, why);
    if (!f->eligible) return ip_replay_fail(f->why ? f->why : INTERP_FB_NO_FRAME, why);
    InterpFallback g = ip_gens_check(f);
    if (g) return ip_replay_fail(g, why);
    /* below 1: paired with the previous frame, or snapped (the current frame as at alpha 1, the reason counted). A paired
       replay interpolates the Phase 1 scopes (model matrices, cameras, NormMtx, effects cameras, fragment lights,
       skinned palettes);
       everything else, and every snapped replay, is the current frame verbatim */
    InterpAdmit admit = ip_admit(f, alpha);
    Frame *pf = admit == INTERP_ADMIT_PAIRED ? &g_fr[g_prev] : NULL;
    IpRc rc;
    memset(&rc, 0, sizeof rc);
    if (pf) {   /* the scopes: built lazily for both frames (once each), paired once per pair, evaluated per replay */
        if (!f->scoped) ip_scope_build(f);
        if (!pf->scoped) ip_scope_build(pf);
        uint64_t ts = ip_now_ns();
        ip_model_pair(f, pf);
        ip_model_eval(f, pf, alpha);
        ip_cam_pair(f, pf);
        ip_cam_eval(f, pf, alpha);
        /* the palette scope (2F.2): paired and prepared once per pair, evaluated per replay (not in a main-camera cut,
           E13; not at all under the kill switch ALBW_INTERP_SKIN=0) */
        uint64_t tk = ip_now_ns();
        g_skin_live = 0;
        if (interp_skin_wanted()) {
            ip_skin_pair(f, pf);
            if (ip_verify()) ip_skin_verify(f, pf);
            if (!g_cam_cut) ip_skin_eval(f, pf, alpha, &rc);
            uint64_t dk = ip_now_ns() - tk;
            g_perf.skin_ns += dk;
            ip_ring_put(INTERP_PCT_SKIN, dk);
        }
        for (uint32_t i = 0; i < f->ncinst; i++) {
            rc.cam[g_cr[i]]++;
            if ((int32_t)i == f->cmain) rc.cam_main[g_cr[i]]++;
            if (f->cpair[i] >= 0 && memcmp(ip_inst_proj(pf, f->cpair[i]), ip_inst_proj(f, (int32_t)i), 16 * sizeof(float)))
                rc.cam_proj_diff++;
            if (!g_cam_cut) rc.cam_proj_lerped += g_cpl[i];
        }
        if (!g_cam_cut) {   /* a main-camera cut patches nothing (E13): no light result to count */
            for (uint32_t v = 0; v < f->nlval; v++) rc.light[g_lo[v].res]++;
            rc.light_swap = f->lswap;
        }
        ip_patch_keys_reset();
        uint64_t dt = ip_now_ns() - ts;
        g_perf.scope_ns += dt;
        ip_ring_put(INTERP_PCT_SCOPE, dt);
    }
    if (!render_replay_begin()) return ip_replay_fail(INTERP_FB_NO_GL, why);
    g_replaying = 1;
    ip_gl_load();
    ip_gpu_timer_poll();
    int tq = -1;
    GLint tq_active = 0;   /* another GL user's GL_TIME_ELAPSED query in progress: this replay is not timed (a Begin
                              would fail - an error the replay would be judged by - and the End would end theirs) */
    if (igl_gen_queries && !g_tq_pending[g_tq_next])
        igl_get_queryiv(IGL_TIME_ELAPSED, 0x8865 /* GL_CURRENT_QUERY */, &tq_active);
    if (igl_gen_queries && !g_tq_pending[g_tq_next] && !tq_active) {
        if (!g_tq[g_tq_next]) igl_gen_queries(1, &g_tq[g_tq_next]);
        tq = g_tq_next;
        igl_begin_query(IGL_TIME_ELAPSED, g_tq[tq]);
    }
    InterpFallback r = INTERP_FB_NONE;
    if (f->nsurf > g_captwins) { g_captwins = f->nsurf * 2; g_twins = xrealloc(g_twins, g_captwins * sizeof *g_twins); }
    for (uint32_t s = 0; s < f->nsurf && !r; s++) {
        g_twins[s] = 0;
        if (!f->surf[s].used) continue;
        /* allocation, completeness and the seed copy: any failure is a whole-frame fallback */
        g_twins[s] = render_replay_twin(&f->surf[s].d, f->surf[s].need0 ? f->surf[s].seed : 0);
        if (!g_twins[s]) r = INTERP_FB_MISSING_RESOURCE;
    }
    uint32_t draws = 0, ext_draws = 0;
    for (uint32_t i = 0; i < f->nnode && !r; i++) {
        const Node *n = &f->node[i];
        if (!n->keep) continue;
        /* validated before every node: an invalidation mid-frame drops the WHOLE replay */
        IP_TEST_HOOK(g_node_hook, (int)i);
        if ((r = ip_gens_check(f)) != INTERP_FB_NONE) break;
        int ok = 0;
        switch (n->type) {
        case REC_DRAW: {
            InterpDraw d;
            memcpy(&d, f->arena + n->rec, sizeof d);
            const InterpPatch *patch = pf ? ip_patch_for(f, pf, i, &rc) : NULL;
            if (rc.span_conflict) {   /* two scopes claim the draw's registers: refused whole (INTERP_FB_PATCH) */
                ok = INTERP_REPLAY_PATCH_REFUSED;
                break;
            }
#ifdef ALBW_TEST_HOOKS
            static InterpPatch hp;   /* the test's copy (it may corrupt it) */
            if (g_patch_hook) {
                if (patch) hp = *patch;
                else memset(&hp, 0, sizeof hp);
                g_patch_hook((int)i, &hp);
                patch = hp.nspan || hp.nfl || hp.vsf_key || hp.fl_key ? &hp : NULL;
            }
#endif
            ok = render_replay_draw(&d, f->arena, g_twins, f->vbo, f->ibo, patch);
            draws++;
            if (ok > 0 && d.kind == INTERP_DRAW_EXT) ext_draws++;
            break;
        }
        case REC_FILL: {
            InterpFill fl;
            memcpy(&fl, f->arena + n->rec, sizeof fl);
            ok = render_replay_fill(g_twins[fl.surf], &fl);
            break;
        }
        case REC_BLIT: {
            InterpBlit b;
            memcpy(&b, f->arena + n->rec, sizeof b);
            ok = render_replay_blit(&b, g_twins);
            break;
        }
        case REC_CLEAR: {
            InterpClear c;
            memcpy(&c, f->arena + n->rec, sizeof c);
            ok = render_replay_clear(g_twins[c.surf], &c);
            break;
        }
        default: break;
        }
        if (ok == INTERP_REPLAY_PATCH_REFUSED) r = INTERP_FB_PATCH;
        else if (ok <= 0) r = INTERP_FB_MISSING_RESOURCE;
    }
    if (!r) {
        render_replay_set_output(0, g_twins[f->out_surf]);
        if (out_w > 0 && out_h > 0 && !render_replay_scanout(0, out_w, out_h)) r = INTERP_FB_MISSING_RESOURCE;
    }
    if (tq >= 0) {
        igl_end_query(IGL_TIME_ELAPSED);
        g_tq_pending[tq] = 1;
        g_tq_next ^= 1;
    }
    /* still under the render lock (render_replay_begin .. _end): a producer that changes renderer state and bumps a
       generation inside that lock (render_display_register / _unregister, render_set_scale...) either finished
       before the replay took the lock - the per-node checks saw it - or starts after the replay released it, by
       which time everything this replay read is final. So the bump-vs-write order INSIDE such a producer's critical
       section is unobservable here; the order matters only for lock-free readers, which is why producers still
       bump before they write (sequentially consistent). The check after the fence below covers the lock-free
       producers (h3d / fragment-lighting / fog registries) that may bump at any time. */
    if (!r) r = ip_gens_check(f);
    if (!render_replay_end() && !r) r = INTERP_FB_MISSING_RESOURCE;
    g_replaying = 0;
    /* last use: a fence point after every command of this replay. Queued objects a retained frame still
       names (it may be replayed again) wait for it; so do this frame's own texture references when it
       is dropped (ip_frame_clear) */
    uint64_t fence = ip_fence_mark();
    f->last_replay_fence = fence;
    if (pf) pf->last_replay_fence = fence;   /* a paired replay uses the previous frame too (Phase 1: its vertex buffers) */
    ip_retire_stamp(NULL, fence);
    /* a loader / configuration change while the replay ran (after the per-node checks, during the scan-out
       or the fence): the output may mix old and new data - discard it */
    IP_TEST_HOOK(g_post_hook);
    if (!r) r = ip_gens_check(f);
    uint64_t dt = ip_now_ns() - t0;
    g_perf.replay_ns += dt;
    if (dt > g_perf.replay_ns_max) g_perf.replay_ns_max = dt;
    ip_ring_put(INTERP_PCT_REPLAY, dt);
    f->replayed_ext_draws = r ? 0 : ext_draws;
    if (r) return ip_replay_fail(r, why);
    g_out_tex = out_w > 0 && out_h > 0 ? render_replay_screen_tex(0) : 0;
    if (g_ct_path) ip_ct_note_replay(f, pf, alpha);   /* (published only by the present's own replay, its last) */
    g_perf.replayed++;
    g_perf.draws_replayed += draws;
    g_perf.admit[admit]++;
    if (admit == INTERP_ADMIT_PAIRED) {
        g_perf.paired++;
        if (!pf->eligible) g_perf.paired_prev_tex++;
        for (int k = 0; k < INTERP_MODEL_COUNT; k++) g_perf.model[k] += rc.model[k];
        g_perf.model_multi += rc.model_multi;
        for (int k = 0; k < INTERP_CAM_RESULTS; k++) {
            g_perf.cam[k] += rc.cam[k];
            g_perf.cam_main[k] += rc.cam_main[k];
        }
        g_perf.cam_frame_cut += g_cam_cut != 0;
        g_perf.cam_proj_diff += rc.cam_proj_diff;
        g_perf.cam_proj_lerped += rc.cam_proj_lerped;
        g_perf.cam_draws_proj_patched += rc.cam_draws_proj_patched;
        g_perf.cam_draws += rc.cam_draws;
        g_perf.cam_draws_patched += rc.cam_draws_patched;
        for (int k = 0; k < INTERP_NRM_COUNT; k++) g_perf.nrm[k] += rc.nrm[k];
        g_perf.nrm_patched += rc.nrm_patched;
        g_perf.nrm_unmatched_main += rc.nrm_unmatched_main;
        for (int k = 0; k < INTERP_EFT_COUNT; k++) g_perf.eft[k] += rc.eft[k];
        g_perf.eft_patched += rc.eft_patched;
        g_perf.eft_eye_patched += rc.eft_eye_patched;
        for (int k = 0; k < 4; k++) g_perf.eft_eye_dev[k] += rc.eft_eye_dev[k];
        for (int k = 0; k < INTERP_LIGHT_COUNT; k++) g_perf.light[k] += rc.light[k];
        g_perf.light_swap += rc.light_swap;
        g_perf.lit_draws += rc.lit_draws;
        g_perf.fl_patched += rc.fl_patched;
        g_perf.fl_not_main += rc.fl_not_main;
        g_perf.texgen_cam += rc.texgen_cam;
        g_perf.vertl += rc.vertl;
        for (int k = 0; k < INTERP_SKIN_COUNT; k++) g_perf.skin[k] += rc.skin[k];
        g_perf.skin_draws += rc.skin_draws;
        g_perf.skin_draws_patched += rc.skin_draws_patched;
        g_perf.skin_draws_verbatim += rc.skin_draws_verbatim;
    }
    else if (admit != INTERP_ADMIT_IDENTITY) g_perf.snapped++;
    g_last_admit = admit;
    return INTERP_REPLAYED;
}

unsigned interp_replay_output_tex(void) { return g_out_tex; }

/* ================================================================== maintenance / telemetry */

static int ip_verify(void);

__attribute__((noinline)) void interp_frame_maintenance(void) {
    g_maint_tick++;
    g_present_tex = 0;   /* the debug present is valid for its own present only */
    if (interp_retire_pending() || g_nfq) ip_retire_process();
    if (g_enabled > 0) ip_gpu_timer_poll();
    if (g_perf_on > 0 || (g_enabled > 0 && ip_verify()) || g_hash_path) {
        static uint32_t n;
        if (++n % 600 == 0) {
            if (g_perf_on > 0) interp_perf_report(stderr);
            if (g_enabled > 0 || g_hash_path) interp_producer_report(stderr);   /* only while a producer runs */
        }
    }
}

void interp_perf_note_present(uint64_t present_delta_ns, uint32_t queue_depth, uint32_t missed_slots,
                              uint64_t guest_tick_delay_ns) {
    g_perf.presents++;
    g_perf.missed_slots += missed_slots;
    g_perf.queue_depth = queue_depth;
    if (queue_depth > g_perf.queue_depth_max) g_perf.queue_depth_max = queue_depth;
    ip_ring_put(INTERP_PCT_PRESENT, present_delta_ns);
    ip_ring_put(INTERP_PCT_GUEST_DELAY, guest_tick_delay_ns);
}

static int ip_cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}
/* nearest-rank percentile of a sorted series */
static uint64_t ip_pct(const uint64_t *v, uint32_t n, unsigned pct) {
    if (!n) return 0;
    uint32_t k = (uint32_t)(((uint64_t)n * pct + 99) / 100);
    return v[(k ? k : 1) - 1];
}

void interp_perf_get(InterpPerf *out) {
    if (!out) return;
    *out = g_perf;
    static uint64_t tmp[INTERP_PERF_RING];
    for (int i = 0; i < INTERP_PCT_COUNT; i++) {
        const PerfRing *r = &g_ring[i];
        memcpy(tmp, r->v, r->n * sizeof *tmp);
        qsort(tmp, r->n, sizeof *tmp, ip_cmp_u64);
        out->pct_samples[i] = r->n;
        out->p50[i] = ip_pct(tmp, r->n, 50);
        out->p95[i] = ip_pct(tmp, r->n, 95);
        out->p99[i] = ip_pct(tmp, r->n, 99);
    }
}
void interp_perf_reset(void) {
    memset(&g_perf, 0, sizeof g_perf);
    memset(g_ring, 0, sizeof g_ring);
}

/* the palette scope's line (ALBW_INTERP_PERF and the final producer report): the walk (frames walked: palette claims,
   their draws, skeletons invalidated by reason), the pairing (once per frame pair: skeletons with a claimed draw by
   result, the cut bits, the prepared pairs' InterpSkelInfo counters), the paired replays (skeletons by their result in
   each replay, palette draws patched / left current, the scope's CPU percentiles) and the op pool's size (palette tags
   share it with the canonical ops) */
static void ip_skin_line(FILE *fp, const InterpPerf *p) {
    fprintf(fp, "interp-perf: skin scope: claims %llu orphans %llu | draws %llu stale %llu | overwrite-by-model %llu"
            " bone-range-verbatim %llu | invalid:", (unsigned long long)p->pal_tags, (unsigned long long)p->pal_orphans,
            (unsigned long long)p->pal_owned, (unsigned long long)p->pal_stale, (unsigned long long)p->pal_overwrite_model,
            (unsigned long long)p->pal_bone_range);
    for (int i = INTERP_SKIN_SNAP_BOUNDS; i <= INTERP_SKIN_SNAP_BONE_RANGE; i++)
        fprintf(fp, " %s %llu", SKIN_NAME[i], (unsigned long long)p->skin_inval[i]);
    fprintf(fp, " | pairs:");
    for (int i = 0; i < INTERP_SKIN_COUNT; i++)
        if (p->skin_pair[i] || i <= INTERP_SKIN_SNAP_IDENTITY || i == INTERP_SKIN_SNAP_CUT)
            fprintf(fp, " %s %llu", SKIN_NAME[i], (unsigned long long)p->skin_pair[i]);
    fprintf(fp, " | replays:");
    for (int i = 0; i < INTERP_SKIN_COUNT; i++)
        if (p->skin[i] || i <= INTERP_SKIN_SAME || i == INTERP_SKIN_SNAP_CUT || i == INTERP_SKIN_SNAP_EVAL_NONFINITE)
            fprintf(fp, " %s %llu", SKIN_NAME[i], (unsigned long long)p->skin[i]);
    fprintf(fp, " | palette draws %llu patched %llu verbatim %llu", (unsigned long long)p->skin_draws,
            (unsigned long long)p->skin_draws_patched, (unsigned long long)p->skin_draws_verbatim);
    fprintf(fp, " | cut bits:");
    for (int k = 0; k < INTERP_SKIN_CUT_BITS; k++)
        if (p->skin_cut_bits[k]) fprintf(fp, " %s %llu", CUT_BIT_NAME[k], (unsigned long long)p->skin_cut_bits[k]);
    fprintf(fp, " mode2 %llu | ssc %llu uframe %llu collapsed %llu vroot-fallback %llu callback roots %llu world %llu cut %llu",
            (unsigned long long)p->skin_mode2, (unsigned long long)p->skin_ssc, (unsigned long long)p->skin_ssc_uframe,
            (unsigned long long)p->skin_collapsed, (unsigned long long)p->skin_vroot_fallback,
            (unsigned long long)p->skin_cb_root, (unsigned long long)p->skin_cb_world, (unsigned long long)p->skin_cb_cut);
    const int k = INTERP_PCT_SKIN;
    fprintf(fp, " | skin %.3f / %.3f / %.3f ms (n %llu, total %.3f ms) | ops pooled %llu\n", (double)p->p50[k] / 1e6,
            (double)p->p95[k] / 1e6, (double)p->p99[k] / 1e6, (unsigned long long)p->pct_samples[k],
            (double)p->skin_ns / 1e6, (unsigned long long)render_stats().ops_pooled);
}

void interp_perf_report(FILE *fp) {
    if (!fp) return;
    InterpPerf pv;
    interp_perf_get(&pv);
    const InterpPerf *p = &pv;
    double sub = p->sealed ? (double)p->submit_ns / (double)p->sealed / 1e6 : 0.0;
    double seal = p->sealed ? (double)p->seal_ns / (double)p->sealed / 1e6 : 0.0;
    double rep = p->replays ? (double)p->replay_ns / (double)p->replays / 1e6 : 0.0;
    double gpu = p->gpu_samples ? (double)p->gpu_ns / (double)p->gpu_samples / 1e6 : -1.0;
    fprintf(fp, "interp-perf: submissions %llu sealed %llu eligible %llu aborted %llu | replays %llu ok %llu fallback %llu |"
            " submit %.3f ms (max %.3f) seal %.3f ms (max %.3f) replay %.3f ms (max %.3f) gpu %.3f ms |"
            " draws %llu/%llu nodes kept %llu pruned %llu | arena %llu KiB vtx %llu KiB idx %llu KiB | seeds %llu"
            " tex retired %llu deleted %llu deferred %llu | fences %llu grace %llu\n",
            (unsigned long long)p->submissions, (unsigned long long)p->sealed, (unsigned long long)p->eligible,
            (unsigned long long)p->aborted, (unsigned long long)p->replays, (unsigned long long)p->replayed,
            (unsigned long long)p->fallbacks, sub, (double)p->submit_ns_max / 1e6, seal, (double)p->seal_ns_max / 1e6,
            rep, (double)p->replay_ns_max / 1e6, gpu, (unsigned long long)p->draws_replayed,
            (unsigned long long)p->draws_captured, (unsigned long long)p->nodes_kept, (unsigned long long)p->nodes_pruned,
            (unsigned long long)(p->arena_bytes_max >> 10), (unsigned long long)(p->vtx_bytes_max >> 10),
            (unsigned long long)(p->idx_bytes_max >> 10), (unsigned long long)p->seeds_taken,
            (unsigned long long)p->tex_retired, (unsigned long long)p->tex_deleted, (unsigned long long)p->retire_deferred,
            (unsigned long long)p->fences, (unsigned long long)p->null_fence_grace);
    static const char *const PCT_NAME[INTERP_PCT_COUNT] = {"submit", "seal", "replay", "gpu", "present", "guest-delay",
                                                           "scope-walk", "scope-eval", "skin"};
    fprintf(fp, "interp-perf: p50 / p95 / p99 (ms):");
    for (int i = 0; i < INTERP_PCT_COUNT; i++)
        if (p->pct_samples[i])
            fprintf(fp, " %s %.3f / %.3f / %.3f (n %llu)", PCT_NAME[i], (double)p->p50[i] / 1e6, (double)p->p95[i] / 1e6,
                    (double)p->p99[i] / 1e6, (unsigned long long)p->pct_samples[i]);
    fprintf(fp, " | presents %llu missed slots %llu queue %llu (max %llu)\n", (unsigned long long)p->presents,
            (unsigned long long)p->missed_slots, (unsigned long long)p->queue_depth, (unsigned long long)p->queue_depth_max);
    fprintf(fp, "interp-perf: fallback reasons:");
    for (int i = 1; i < INTERP_FB_COUNT; i++)
        if (p->fallback[i]) fprintf(fp, " %s %llu", FB_NAME[i], (unsigned long long)p->fallback[i]);
    fprintf(fp, " | admission: identity %llu paired %llu snapped %llu", (unsigned long long)p->admit[INTERP_ADMIT_IDENTITY],
            (unsigned long long)p->paired, (unsigned long long)p->snapped);
    if (p->paired_prev_tex) fprintf(fp, " paired-prev-textures-changed %llu", (unsigned long long)p->paired_prev_tex);
    for (int i = INTERP_ADMIT_SNAP_NO_PREV; i < INTERP_ADMIT_COUNT; i++)
        if (p->admit[i]) fprintf(fp, " %s %llu", ADMIT_NAME[i], (unsigned long long)p->admit[i]);
    fputc('\n', fp);
    /* Phase 1 scopes: CPU totals of the walks (frames built at their first paired replay) and of the paired replays'
       pairing + evaluation (their percentiles are the scope-walk / scope-eval series above). Model scope: the walked frames'
       tags and model draws; the paired replays' model draws by result, and the share of them that took the previous frame
       into account (interpolated, or bit-identical endpoints) */
    fprintf(fp, "interp-perf: scopes: walk %.3f ms eval %.3f ms (totals)\n", (double)p->walk_ns / 1e6, (double)p->scope_ns / 1e6);
    uint64_t mt = 0;
    for (int i = 0; i < INTERP_MODEL_COUNT; i++) mt += p->model[i];
    fprintf(fp, "interp-perf: model scope: tags %llu orphans %llu | draws %llu stale %llu | paired replays' model draws %llu:",
            (unsigned long long)p->model_tags, (unsigned long long)p->model_orphans, (unsigned long long)p->model_owned,
            (unsigned long long)p->model_stale, (unsigned long long)mt);
    for (int i = 0; i < INTERP_MODEL_COUNT; i++) fprintf(fp, " %s %llu", MODEL_NAME[i], (unsigned long long)p->model[i]);
    fprintf(fp, " (several matrices %llu)", (unsigned long long)p->model_multi);
    if (mt) fprintf(fp, " | match %.2f%%\n", 100.0 * (double)(p->model[INTERP_MODEL_LERPED] + p->model[INTERP_MODEL_SAME]) / (double)mt);
    else fprintf(fp, " | match -\n");
    /* skinned-palette scope (Wave 2F.2), capture side: snapshots and palette records of the captured submissions */
    fprintf(fp, "interp-perf: skin capture: skeletons %llu records %llu refused", (unsigned long long)p->skel_caps,
            (unsigned long long)p->pal_caps);
    for (int i = 1; i < INTERP_PALCAP_COUNT; i++) fprintf(fp, " %s %llu", PALCAP_NAME[i], (unsigned long long)p->pal_refused[i]);
    fprintf(fp, " dropped %llu | per submission max: skeletons %llu bones %llu store %llu KiB | model-multi %llu res-multi %llu\n",
            (unsigned long long)p->pal_budget_dropped, (unsigned long long)p->skel_per_frame_max,
            (unsigned long long)p->nbones_max, (unsigned long long)(p->skin_bytes_max >> 10),
            (unsigned long long)p->skin_model_multi, (unsigned long long)p->skin_res_multi);
    ip_skin_line(fp, p);
    /* camera / NormMtx / effects / light scopes (Wave 2E): per paired replay, camera instances by result (the main one
       apart), replays a main-camera cut left canonical, and the draws each scope patched or left current, by reason */
    fprintf(fp, "interp-perf: camera scope: instances");
    for (int i = 0; i < INTERP_CAM_RESULTS; i++) fprintf(fp, " %s %llu", CAM_NAME[i], (unsigned long long)p->cam[i]);
    fprintf(fp, " | main");
    for (int i = 0; i < INTERP_CAM_RESULTS; i++) fprintf(fp, " %s %llu", CAM_NAME[i], (unsigned long long)p->cam_main[i]);
    fprintf(fp, " | frame cuts %llu | projection changed %llu | H3D draws %llu view patched %llu texgen %llu vertex-lit %llu"
            " | projection interpolated %llu (%s), draws %llu\n",
            (unsigned long long)p->cam_frame_cut, (unsigned long long)p->cam_proj_diff, (unsigned long long)p->cam_draws,
            (unsigned long long)p->cam_draws_patched, (unsigned long long)p->texgen_cam, (unsigned long long)p->vertl,
            (unsigned long long)p->cam_proj_lerped, g_proj_on ? "on" : "ALBW_INTERP_PROJ=0",
            (unsigned long long)p->cam_draws_proj_patched);
    fprintf(fp, "interp-perf: normmtx:");
    for (int i = 0; i < INTERP_NRM_COUNT; i++) fprintf(fp, " %s %llu", NRM_NAME[i], (unsigned long long)p->nrm[i]);
    fprintf(fp, " | patched %llu | unmatched on the main camera %llu | max deviation %.3g\n", (unsigned long long)p->nrm_patched,
            (unsigned long long)p->nrm_unmatched_main, (double)p->nrm_dev_max);
    uint64_t em = p->eft[INTERP_EFT_MATCHED] + p->eft[INTERP_EFT_EYE_UNMATCHED], eu = p->eft[INTERP_EFT_UNMATCHED];
    fprintf(fp, "interp-perf: effects camera:");
    for (int i = 0; i < INTERP_EFT_COUNT; i++) fprintf(fp, " %s %llu", EFT_NAME[i], (unsigned long long)p->eft[i]);
    fprintf(fp, " | view patched %llu eye patched %llu | eye deviation 0 %llu <1e-6 %llu <1e-5 %llu <=1e-4 %llu",
            (unsigned long long)p->eft_patched, (unsigned long long)p->eft_eye_patched, (unsigned long long)p->eft_eye_dev[0],
            (unsigned long long)p->eft_eye_dev[1], (unsigned long long)p->eft_eye_dev[2], (unsigned long long)p->eft_eye_dev[3]);
    if (em + eu) fprintf(fp, " | matched %.2f%%\n", 100.0 * (double)em / (double)(em + eu));
    else fprintf(fp, " | matched -\n");
    fprintf(fp, "interp-perf: lights: values");
    for (int i = 0; i < INTERP_LIGHT_COUNT; i++) fprintf(fp, " %s %llu", LIGHT_NAME[i], (unsigned long long)p->light[i]);
    fprintf(fp, " | ordinal swaps %llu | lit draws %llu patched %llu not on the main camera %llu\n",
            (unsigned long long)p->light_swap, (unsigned long long)p->lit_draws, (unsigned long long)p->fl_patched,
            (unsigned long long)p->fl_not_main);
    /* the main camera's motion between ticks (paired, uncut): the cut thresholds' data (E11) */
    fprintf(fp, "interp-perf: main camera motion: pairs %llu", (unsigned long long)p->cam_pairs);
    if (p->cam_pairs) {
        static const unsigned q[4] = {500, 990, 999, 1000};   /* per mille */
        const uint64_t *hs[2] = {p->cam_de, p->cam_dth};
        const float bins[2] = {INTERP_CAM_DE_BIN, INTERP_CAM_DTH_BIN}, maxv[2] = {p->cam_de_max, p->cam_dth_max};
        for (int h = 0; h < 2; h++) {
            fprintf(fp, h ? " | forward (deg) p50/p99/p99.9 <=" : " | eye distance p50/p99/p99.9 <=");
            for (int k = 0; k < 3; k++) {
                uint64_t need = (p->cam_pairs * q[k] + 999) / 1000, acc = 0;
                int b = 0;
                while (b < INTERP_CAM_HIST - 1 && (acc += hs[h][b]) < need) b++;
                fprintf(fp, "%s%.3g", k ? "/" : " ", (double)(bins[h] * (float)(b + 1)));
            }
            fprintf(fp, " max %.3g", (double)maxv[h]);
        }
    }
    fputc('\n', fp);
}

int interp_debug_frame_info(int which, InterpFrameInfo *out) {
    int idx = which == 0 ? g_curr : which == 1 ? g_prev : g_build;
    memset(out, 0, sizeof *out);
    if (idx < 0 || g_fr[idx].state == FR_EMPTY) return 0;
    const Frame *f = &g_fr[idx];
    out->valid = 1;
    out->sealed = f->state == FR_SEALED;
    out->eligible = f->eligible;
    out->why = f->why;
    out->submission_id = f->submission_id;
    out->cfg_gen = f->cfg_gen;
    out->inval_gen = f->inval_gen;
    out->nodes = f->nnode;
    out->kept = f->kept;
    out->draws = f->draws;
    out->kept_draws = f->kept_draws;
    out->ext_draws = f->ext_draws;
    out->kept_ext_draws = f->kept_ext_draws;
    out->replayed_ext_draws = f->replayed_ext_draws;
    out->surfaces = f->nsurf;
    out->seeds_needed = f->seeds_needed;
    out->texrefs = f->ntref;
    out->ops = f->ops;
    out->arena_bytes = f->alen;
    out->vtx_bytes = f->vlen;
    out->idx_bytes = f->ilen;
    out->last_replay_fence = f->last_replay_fence;
    out->scoped = f->scoped;
    out->model_keys = f->nmkey;
    out->model_values = f->nmval;
    out->model_draws = f->mdraws;
    out->skels = f->nsks;
    out->pal_records = f->nskp;
    out->skin_bytes = f->sklen > 8 ? f->sklen : 0;
    out->cam_main = -1;
    if (f->scoped) {
        for (uint32_t i = 0; i < f->nsks; i++) out->skels_valid += f->sks[i].why == 0;
        out->pal_claims = f->pclaims;
        out->pal_draws = f->pdraws;
        for (uint32_t t = 0; t < f->nctgt; t++) out->cam_targets += f->ctgt[t].ninst > 0;
        out->cam_instances = f->ncinst;
        out->cam_main = f->cmain;
        out->cam_h3d_draws = f->ch3d;
        out->cam_eft_draws = f->ceft;
        out->lit_draws = f->clit;
        out->light_groups = f->nlgrp;
        out->light_values = f->nlval;
        out->nrm_cands = f->ncand;
    }
    return 1;
}
static const Frame *ip_frame_which(int which) {
    int idx = which == 0 ? g_curr : which == 1 ? g_prev : g_build;
    return idx < 0 || g_fr[idx].state == FR_EMPTY ? NULL : &g_fr[idx];
}
int interp_debug_skin_skel(int which, uint32_t i, InterpSkinSkelInfo *out) {
    memset(out, 0, sizeof *out);
    const Frame *f = ip_frame_which(which);
    if (!f || i >= f->nsks) return 0;
    const SkSkel *e = &f->sks[i];
    out->skel = e->skel;
    out->model = e->model;
    out->res = e->res;
    out->nbones = e->nbones;
    out->mode = e->mode;
    out->flags = e->flags;
    out->parent = (const uint16_t *)(const void *)(f->skb + e->parent);
    out->rec = f->skb + e->rec;
    out->w = (const float *)(const void *)(f->skb + e->w);
    out->model_mtx = e->model ? e->model_mtx : NULL;
    out->pair = -1;
    out->prev_ix = -1;
    out->cut_bone = -1;
    if (f->scoped) {
        out->why = (InterpSkinResult)e->why;
        out->draws = e->ndraw;
    }
    if (f->spair_ok && i < f->capspr && f->spr[i].res != 0xFF) {
        const SkPair *q = &f->spr[i];
        out->pair = q->res;
        out->prev_ix = q->prev;
        out->cut_bits = q->bits;
        out->cut_bone = q->info.cut_bone;
    }
    return 1;
}
#ifdef ALBW_TEST_HOOKS
int interp_debug_skin_poke_w(int which, uint32_t i, uint32_t k, float v) {
    Frame *f = (Frame *)ip_frame_which(which);
    if (!f || i >= f->nsks || k >= (uint32_t)f->sks[i].nbones * 12u) return 0;
    memcpy(f->skb + f->sks[i].w + k * sizeof(float), &v, sizeof v);
    return 1;
}
#endif
int interp_debug_skin_pal(int which, uint32_t i, InterpSkinPalInfo *out) {
    memset(out, 0, sizeof *out);
    const Frame *f = ip_frame_which(which);
    if (!f || i >= f->nskp) return 0;
    const SkPal *r = &f->skp[i];
    out->skel_ix = r->skel;
    out->skel = r->skel_addr;
    out->mesh = r->mesh;
    out->res = r->res;
    out->model = r->model;
    out->tag_off = r->tag_off;
    out->idx = r->idx;
    out->path = r->path;
    out->kind = r->kind;
    out->start = r->start;
    out->nb = r->nb;
    out->status = (InterpPalCap)r->status;
    out->bones = r->bones ? (const uint16_t *)(const void *)(f->skb + r->bones) : NULL;
    out->inv_bind = r->ib ? (const float *)(const void *)(f->skb + r->ib) : NULL;
    if (f->scoped) {
        out->claimed = r->claimed;
        out->draws = r->ndraw;
        out->verbatim = r->verb;
    }
    return 1;
}

/* ================================================================== producer wiring (interp.h; sdk/gfx.c calls these
 * around the render-then-present wrapper's 00601390 and in present_now, on the GL thread) */

#include <fcntl.h>
#include <unistd.h>

static InterpProducerStats g_prod;
static uint32_t g_cfg_ev[INTERP_CFG_EVENT_COUNT];   /* any thread: __atomic (a debug count: may wrap) */
/* cross-thread counters are 32-bit (docs/specs/SPEC-perf-metrics.md 3.5: a 64-bit __atomic_* is a libatomic call the
   Windows loader does not provide wherever the compiler does not inline it) */
_Static_assert(sizeof g_cfg_ev[0] == 4, "g_cfg_ev: 32-bit atomics only");
static int g_force_verify = -1, g_force_probe = -1;
static float g_force_alpha = -1.0f;   /* interp_debug_set_present_alpha (< 0: ALBW_INTERP_ALPHA's) */
static FILE *g_hash_fp;
static int g_hash_failed;
static unsigned g_dumps;
static uint64_t g_top_w0;   /* render_display_write_seq of the top display when the bracket opened */
/* a sealed submission waiting for its present: the probes run there, after the canonical scan-out and outside the
   game's display critical section (interp_producer_present) */
static struct {
    int on, probe, hash;
    uint32_t id;
    uintptr_t top_mem;
    int out_w, out_h;
    uintptr_t shown[2];
    int top_scanned;   /* the canonical scan-out drew the top display (0: present_now cleared the top screen) */
    int rd[2], w[2], h[2];
    uint8_t *px[2];
    unsigned fb[2];   /* the framebuffer each screen's readback read (0: none) */
} g_pend;

static const char *const CFG_EV_NAME[INTERP_CFG_EVENT_COUNT] = {
    "resize", "scale", "widescreen", "zoom", "state-load", "pause", "display",
};

__attribute__((noinline)) void interp_note_cfg_event(InterpCfgEvent ev) {
    if ((unsigned)ev < INTERP_CFG_EVENT_COUNT) __atomic_fetch_add(&g_cfg_ev[ev], 1, __ATOMIC_RELAXED);
    interp_notify_cfg_change();
}

/* platform.c, once per presented frame (one thread): bump on any change of the presentation geometry it describes */
int interp_note_present_geom(const int *sig, int n) {
    static int prev[INTERP_GEOM_MAX], have, pn;
    if (!sig || n <= 0) return 0;
    if (n > INTERP_GEOM_MAX) n = INTERP_GEOM_MAX;
    int changed = have && (n != pn || memcmp(prev, sig, (size_t)n * sizeof *sig) != 0);
    memcpy(prev, sig, (size_t)n * sizeof *sig);
    pn = n;
    have = 1;
    if (changed) interp_note_cfg_event(INTERP_CFG_RESIZE);
    return changed;
}

InterpProdAction interp_producer_classify(uint32_t id, int top_fresh, uintptr_t top_mem) {
    if (!id) return INTERP_PROD_SKIP;   /* nothing bracketed */
    /* a kick that wrote no top display image (utility / non-display work) is not a canonical submission */
    return top_fresh && top_mem ? INTERP_PROD_SEAL : INTERP_PROD_ABORT;
}

static int ip_verify(void) { return g_force_verify >= 0 ? g_force_verify : g_verify_on; }
/* frame_rate 120 (interp_subframes_enable): the schedule owns the present's replay */
static int g_sub_on;           /* in-between pictures handed to plat_end_frame's schedule */
static int g_sub_enabled_here; /* ... and interp_subframes_enable turned frame interpolation on (ALBW_INTERP had not) */
static float g_sub_alpha;      /* the schedule's alpha for the next sealed frame (0: no replay for presentation) */
static float ip_present_alpha(void) {
#ifdef ALBW_ANDROID
    (void)g_force_alpha;   /* set by interp_debug_set_present_alpha, never used here */
    (void)g_sub_alpha;
    return 0.0f;   /* no debug present on Android (PR #104 F3) */
#else
    if (g_sub_on) return g_sub_alpha;
    return g_force_alpha >= 0.0f ? g_force_alpha : g_present_alpha;
#endif
}
int interp_subframes_enable(int on) {
#ifdef ALBW_ANDROID
    (void)on;
    (void)g_sub_on;
    (void)g_sub_enabled_here;
    return 0;
#else
    if (on) g_sub_req = 1;   /* (ip_cfg_load's first run: the debug switches are not "ignored") */
    ip_cfg_load();
    if (on && !g_sub_on) {
        g_sub_on = 1;
        g_sub_alpha = 0.0f;
        if (g_enabled <= 0) {
            g_sub_enabled_here = 1;
            interp_set_enabled(1);
        }
    } else if (!on && g_sub_on) {
        g_sub_on = 0;
        g_sub_alpha = 0.0f;
        g_present_tex = 0;
        if (g_sub_enabled_here) {
            g_sub_enabled_here = 0;
            interp_set_enabled(0);
            interp_reset();   /* the retained frames and their GL objects go (retirement queue) */
        }
    }
    return 1;
#endif
}
void interp_subframe_alpha(float a) { g_sub_alpha = a > 0.0f && a < 1.0f ? a : 0.0f; }
static float g_force_perf_alpha = -1.0f;   /* interp_debug_set_perf_alpha (< 0: ALBW_INTERP_PERF_ALPHA's) */
/* (not with frame_rate 120's schedule: it owns the present's replay) */
static float ip_perf_alpha(void) { return g_sub_on ? 0.0f : g_force_perf_alpha >= 0.0f ? g_force_perf_alpha : g_perf_alpha; }
static int ip_probe(void) {
    return ip_verify() || ip_present_alpha() > 0.0f || ip_perf_alpha() > 0.0f ||
           (g_force_probe >= 0 ? g_force_probe : g_perf_on > 0);
}
void interp_debug_set_present_alpha(float alpha) {
    ip_cfg_load();
    g_force_alpha = alpha < 0.0f ? -1.0f : alpha > 0.0f && alpha <= 1.0f ? alpha : 0.0f;
}
void interp_debug_set_perf_alpha(float alpha) {
    ip_cfg_load();
    g_force_perf_alpha = alpha < 0.0f ? -1.0f : alpha > 0.0f && alpha <= 1.0f ? alpha : 0.0f;
}
unsigned interp_present_take(void) {
    unsigned t = g_present_tex;
    g_present_tex = 0;
    g_ct_taken = g_ct_pub;   /* ALBW_INTERP_CAMTRACE: the record goes with the picture */
    g_ct_taken.valid = t && g_ct_pub.valid;
    g_ct_pub.valid = 0;
    return t;
}
static void ip_pend_drop(void) {
    free(g_pend.px[0]);
    free(g_pend.px[1]);
    memset(&g_pend, 0, sizeof g_pend);
}
void interp_debug_set_producer_modes(int verify, int perf_probe, const char *hash_path) {
    ip_cfg_load();
    g_force_verify = verify < 0 ? -1 : verify != 0;
    g_force_probe = perf_probe < 0 ? -1 : perf_probe != 0;
    if (hash_path) {
        if (g_hash_fp) fclose(g_hash_fp);
        g_hash_fp = NULL;
        g_hash_failed = 0;
        g_hash_path = *hash_path ? hash_path : NULL;
    }
    ip_pend_drop();
}

int interp_producer_wanted(void) {
    ip_cfg_load();
    return g_enabled > 0 || g_hash_path != NULL;
}

/* log the first 32 of a kind, then every 600th */
static int ip_log_due(uint64_t n) { return n <= 32 || n % 600 == 0; }

static int ip_hash_open(void);
static int ip_hash_flush(int r);
/* a sealed submission that was never presented (the next bracket opened first, or the game exits): its probes never
   ran. Counted, logged, and its id gets a HASH-INCOMPLETE line in the hash file */
static void ip_pend_abandon(void) {
    if (!g_pend.on) return;
    if (g_pend.probe && ip_verify()) {
        g_prod.unpresented++;
        if (ip_log_due(g_prod.unpresented))
            fprintf(stderr, "interp-verify-fail: submission %u: never presented (not verified)\n", (unsigned)g_pend.id);
    }
    if (g_pend.hash && g_hash_path) {
        g_prod.hash_unpresented++;
        if (ip_log_due(g_prod.hash_unpresented))
            fprintf(stderr, "interp-hash-fail: submission %u: never presented (not hashed)\n", (unsigned)g_pend.id);
        if (ip_hash_open()) ip_hash_flush(fprintf(g_hash_fp, "%u HASH-INCOMPLETE unpresented\n", (unsigned)g_pend.id));
    }
    ip_pend_drop();
}

__attribute__((noinline)) uint32_t interp_producer_begin(uintptr_t top_mem) {
    if (!interp_producer_wanted()) return 0;
    ip_pend_abandon();
    uint32_t id = ++g_prod.last_id;
    if (!id) id = ++g_prod.last_id;   /* 0 means "nothing bracketed" */
    g_top_w0 = render_display_write_seq(top_mem);
    if (g_enabled > 0) {
        g_prod.opened++;
        interp_submission_begin(id);
    }
    return id;
}

uint64_t interp_verify_compare(const uint8_t *a, const uint8_t *b, int w, int h, int64_t *first, int *maxd) {
    uint64_t n = 0;
    int md = 0;
    int64_t f = -1;
    size_t px = w > 0 && h > 0 ? (size_t)w * (size_t)h : 0;
    for (size_t i = 0; i < px; i++) {
        const uint8_t *p = a + i * 4, *q = b + i * 4;
        if (!memcmp(p, q, 4)) continue;
        if (f < 0) f = (int64_t)i;
        n++;
        for (int c = 0; c < 4; c++) {
            int d = p[c] > q[c] ? p[c] - q[c] : q[c] - p[c];
            if (d > md) md = d;
        }
    }
    if (first) *first = f;
    if (maxd) *maxd = md;
    return n;
}

/* a debug file that never follows or replaces anything already there (a symlink at the predictable name included):
   created exclusively; a path that does not fit is refused, never truncated */
FILE *interp_debug_create_file(const char *dir, const char *name, char *path, size_t cap) {
    if (!dir || !name || !path || !cap) return NULL;
    int n = snprintf(path, cap, "%s/%s", dir, name);
    if (n < 0 || (size_t)n >= cap) { errno = ENAMETOOLONG; return NULL; }
    int fl = O_WRONLY | O_CREAT | O_EXCL;
#ifdef O_CLOEXEC
    fl |= O_CLOEXEC;
#endif
#ifdef O_NOFOLLOW
    fl |= O_NOFOLLOW;
#endif
    int fd = open(path, fl, 0644);
    if (fd < 0) return NULL;
    FILE *f = fdopen(fd, "wb");
    if (!f) { int e = errno; close(fd); errno = e; }
    return f;
}

static void ip_dump_ppm(const char *dir, uint32_t id, const char *what, const uint8_t *px, int w, int h) {
    char path[1024], name[96];
    snprintf(name, sizeof name, "interp_verify_%u_%s.ppm", (unsigned)id, what);
    FILE *f = interp_debug_create_file(dir, name, path, sizeof path);
    if (!f) { fprintf(stderr, "interp-verify: cannot create %s/%s (%s)\n", dir, name, strerror(errno)); return; }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = h - 1; y >= 0; y--)   /* glReadPixels: bottom row first */
        for (int x = 0; x < w; x++) fwrite(px + ((size_t)y * (size_t)w + (size_t)x) * 4, 1, 3, f);
    if (fclose(f) != 0) fprintf(stderr, "interp-verify: write error on %s\n", path);
    else fprintf(stderr, "interp-verify: wrote %s\n", path);
}

static void ip_verify_fail(uint64_t *ctr, uint32_t id, const char *what) {
    (*ctr)++;
    if (ip_log_due(*ctr)) fprintf(stderr, "interp-verify-fail: submission %u: %s\n", (unsigned)id, what);
}

/* the A -> B gate on the presented output: B (the forced alpha = 1.0 replay's scan-out, replay_screen[0], at the top
   screen's size) against A (the top screen target as canonical render_scanout left it this present). Returns 1 when
   the replay fell back (its reason counted in g_prod.fallback) */
static __attribute__((noinline)) int ip_probe_identity(void) {
    uint32_t id = g_pend.id;
    InterpFallback why = INTERP_FB_NONE;
    g_prod.probes++;
    /* the canonical read counts whatever the replay does: a fallback below must not hide a failed read */
    int canon_ok = g_pend.rd[0] || !ip_verify();
    if (!canon_ok) ip_verify_fail(&g_prod.read_errors, id, "canonical screen readback failed");
    InterpStatus st = interp_replay_frame(1.0f, g_pend.out_w, g_pend.out_h, &why);
    if (st != INTERP_REPLAYED) {
        if ((unsigned)why < INTERP_FB_COUNT) g_prod.fallback[why]++;
        if (ip_verify() && ip_log_due(g_prod.probes - g_prod.probe_replayed))
            fprintf(stderr, "interp-verify: submission %u: replay fell back (%s)\n", (unsigned)id, interp_fallback_name(why));
        return 1;
    }
    g_prod.probe_replayed++;
    if (!ip_verify() || !canon_ok) return 0;
    if (g_pend.shown[0] != g_pend.top_mem) { ip_verify_fail(&g_prod.unpresented, id, "presented another top buffer"); return 0; }
    uint8_t *b = NULL;
    int bw = 0, bh = 0;
    if (!render_debug_read_screen(1, 0, &b, &bw, &bh)) { ip_verify_fail(&g_prod.read_errors, id, "replay screen readback failed"); return 0; }
    const uint8_t *a = g_pend.px[0];
    int aw = g_pend.w[0], ah = g_pend.h[0];
    if (aw != bw || ah != bh) {
        char m[128];
        snprintf(m, sizeof m, "MISMATCH size canonical %dx%d replay %dx%d", aw, ah, bw, bh);
        ip_verify_fail(&g_prod.mismatched, id, m);
    } else {
        int64_t first = -1;
        int maxd = 0;
        uint64_t diff = interp_verify_compare(a, b, aw, ah, &first, &maxd);
        if (!diff) {
            g_prod.identical++;
        } else {
            char m[192];
            snprintf(m, sizeof m, "MISMATCH %llu of %dx%d pixels differ, first at (%lld, %lld), max channel delta %d",
                     (unsigned long long)diff, aw, ah, (long long)(first % aw), (long long)(ah - 1 - first / aw), maxd);
            ip_verify_fail(&g_prod.mismatched, id, m);
            if (g_verify_dump && g_dumps < 4) {
                g_dumps++;
                ip_dump_ppm(g_verify_dump, id, "canonical", a, aw, ah);
                ip_dump_ppm(g_verify_dump, id, "replay", b, bw, bh);
            }
        }
    }
    free(b);
    return 0;
}

/* ALBW_INTERP_ALPHA, the debug present: the waiting frame replayed at `alpha` (admitted or snapped) into
   replay_screen[0], handed to plat_end_frame's composite in place of the top screen target. Only when this present
   shows the sealed frame's top buffer and the replay succeeded; anything else leaves the canonical target (counted).
   `counted`: this frame's identity probe already counted a fallback reason (VERIFY) - a frame's reason is counted once
   in g_prod.fallback, the present's own in present_fallbacks */
static __attribute__((noinline)) void ip_present_replay(float alpha, int counted) {
    uint32_t id = g_pend.id;
    g_prod.present_replays++;
    if (g_pend.shown[0] != g_pend.top_mem) {   /* the replay would show another frame than the one on screen */
        g_prod.present_other_top++;
        if (ip_log_due(g_prod.present_other_top))
            fprintf(stderr, "interp-present: submission %u: another top buffer is shown (canonical frame)\n", (unsigned)id);
        return;
    }
    InterpFallback why = INTERP_FB_NONE;
    if (!g_pend.top_scanned) {   /* canonical cleared the top screen (its display image holds no copy): shown as is */
        why = INTERP_FB_NO_OUTPUT;
        if (!counted) g_prod.fallback[why]++;
        g_prod.present_fallbacks++;
        if (ip_log_due(g_prod.present_fallbacks))
            fprintf(stderr, "interp-present: submission %u: canonical frame shown (top screen cleared)\n", (unsigned)id);
        return;
    }
    InterpStatus st = interp_replay_frame(alpha, g_pend.out_w, g_pend.out_h, &why);
    unsigned tex = st == INTERP_REPLAYED ? interp_replay_output_tex() : 0;
    if (!tex) {
        if (st == INTERP_REPLAYED) why = INTERP_FB_NO_OUTPUT;   /* replayed without a scan-out size */
        if (!counted && (unsigned)why < INTERP_FB_COUNT) g_prod.fallback[why]++;
        g_prod.present_fallbacks++;
        if (ip_log_due(g_prod.present_fallbacks))
            fprintf(stderr, "interp-present: submission %u: canonical frame shown (%s)\n", (unsigned)id, interp_fallback_name(why));
        return;
    }
    InterpAdmit ad = interp_last_admit();
    if (g_sub_on && ad != INTERP_ADMIT_PAIRED) {   /* frame_rate 120: a snapped replay is the canonical picture itself */
        g_prod.present_snap_held++;
        if (ip_log_due(g_prod.present_snap_held))
            fprintf(stderr, "interp-present: submission %u: snapped at alpha %.3f (%s): the canonical picture alone\n",
                    (unsigned)id, (double)alpha, interp_admit_name(ad));
        return;
    }
    g_prod.present_admit[ad]++;
    g_prod.presented++;
    if (ad >= INTERP_ADMIT_SNAP_NO_PREV && ip_log_due(g_prod.present_admit[ad]))
        fprintf(stderr, "interp-present: submission %u: snapped at alpha %.3f (%s)\n", (unsigned)id, (double)alpha,
                interp_admit_name(ad));
    g_present_tex = tex;
    g_ct_pub = g_ct_last;   /* ALBW_INTERP_CAMTRACE: this replay's camera, published with its output */
}

/* ALBW_INTERP_PERF_ALPHA, the non-presenting probe: the waiting frame replayed at `alpha` (admitted or snapped) into
   replay_screen[0] exactly as the debug present would, never composited (so also on Android). `counted` as above */
static __attribute__((noinline)) void ip_perf_replay(float alpha, int counted) {
    g_prod.perf_replays++;
    InterpFallback why = INTERP_FB_NONE;
    InterpStatus st = interp_replay_frame(alpha, g_pend.out_w, g_pend.out_h, &why);
    if (st != INTERP_REPLAYED) {
        if (!counted && (unsigned)why < INTERP_FB_COUNT) g_prod.fallback[why]++;
        return;
    }
    g_prod.perf_replayed++;
    g_prod.perf_admit[interp_last_admit()]++;
}

/* the probes' replays: VERIFY's (or PERF's) alpha 1 replay first, then the debug present's (which is PERF's probe when
   it runs without VERIFY) or, without one, the non-presenting alpha probe's */
static __attribute__((noinline)) void ip_probe_replay(void) {
    float pa = ip_present_alpha(), qa = pa > 0.0f ? 0.0f : ip_perf_alpha();
    int counted = 0;
    if (ip_verify() || !(pa > 0.0f || qa > 0.0f)) counted = ip_probe_identity();
    if (pa > 0.0f) ip_present_replay(pa, counted);
    else if (qa > 0.0f) ip_perf_replay(qa, counted);
}

static uint64_t ip_fnv(const uint8_t *px, int w, int h) {
    uint64_t x = 0xcbf29ce484222325ull;   /* FNV-1a 64 over the size and the pixels */
    uint32_t dims[2] = {(uint32_t)w, (uint32_t)h};
    for (size_t i = 0; i < sizeof dims; i++) { x ^= ((const uint8_t *)dims)[i]; x *= 0x100000001b3ull; }
    for (size_t i = 0, e = (size_t)w * (size_t)h * 4; i < e; i++) { x ^= px[i]; x *= 0x100000001b3ull; }
    return x;
}

/* ALBW_INTERP_HASH: both screen targets as the canonical scan-out left them this present (what the player sees,
   before the window composite). Any failed read / write is a hard failure: counted, logged, and a HASH-INCOMPLETE
   line in the file itself */
static int ip_hash_open(void) {
    if (!g_hash_fp && !g_hash_failed) {
        g_hash_fp = fopen(g_hash_path, "w");
        if (!g_hash_fp) {
            g_hash_failed = 1;
            fprintf(stderr, "interp-hash-fail: cannot write ALBW_INTERP_HASH file %s (%s)\n", g_hash_path, strerror(errno));
        }
    }
    if (!g_hash_fp) g_prod.hash_write_failed++;
    return g_hash_fp != NULL;
}
/* after a line's fprintf (r): flushed (the game exits through _exit); a write error stops the file */
static int ip_hash_flush(int r) {
    if (r >= 0 && fflush(g_hash_fp) == 0 && !ferror(g_hash_fp)) return 1;
    g_prod.hash_write_failed++;
    fprintf(stderr, "interp-hash-fail: write error on %s (%s): no more lines\n", g_hash_path, strerror(errno));
    fclose(g_hash_fp);
    g_hash_fp = NULL;
    g_hash_failed = 1;
    return 0;
}
static __attribute__((noinline)) void ip_hash_line(void) {
    uint32_t id = g_pend.id;
    if (!ip_hash_open()) return;
    int r;
    const char *bad = g_pend.shown[0] != g_pend.top_mem ? "presented-another-top-buffer"
                    : !g_pend.rd[0] || !g_pend.rd[1] ? "screen-readback-failed" : NULL;
    if (bad) {
        uint64_t *c = g_pend.shown[0] != g_pend.top_mem ? &g_prod.hash_unpresented : &g_prod.hash_read_failed;
        (*c)++;
        if (ip_log_due(*c)) fprintf(stderr, "interp-hash-fail: submission %u: %s\n", (unsigned)id, bad);
        r = fprintf(g_hash_fp, "%u HASH-INCOMPLETE %s\n", (unsigned)id, bad);
    } else {
        r = fprintf(g_hash_fp, "%u %016llx %016llx\n", (unsigned)id,
                    (unsigned long long)ip_fnv(g_pend.px[0], g_pend.w[0], g_pend.h[0]),
                    (unsigned long long)ip_fnv(g_pend.px[1], g_pend.w[1], g_pend.h[1]));
    }
    if (ip_hash_flush(r) && !bad) g_prod.hashed++;
}

__attribute__((noinline)) void interp_producer_end(uint32_t id, const InterpProducerKick *k) {
    if (!id || !k) return;
    /* sealed only when this kick really wrote the top display image: the renderer's own successful-write sequence
       moved (a zero-size transfer or a skipped copy advances the GFX serial but draws nothing) */
    int wrote = k->top_mem && render_display_write_seq(k->top_mem) != g_top_w0;
    InterpProdAction a = interp_producer_classify(id, k->top_fresh && wrote, k->top_mem);
    int probe = 0;
    if (g_enabled > 0) {
        if (a == INTERP_PROD_ABORT) {
            if (g_cap_on) interp_submission_abort();
            g_prod.not_display++;
        } else if (a == INTERP_PROD_SEAL && ip_building()) {
            int eligible = interp_submission_seal(k->top_mem);
            g_prod.sealed++;
            if (eligible) {
                g_prod.eligible++;
                probe = ip_probe();
            } else if (g_curr >= 0 && (unsigned)g_fr[g_curr].why < INTERP_FB_COUNT) {
                g_prod.fallback[g_fr[g_curr].why]++;
            }
        }
    } else if (a == INTERP_PROD_ABORT) {
        g_prod.not_display++;
    }
    /* an aborted kick is no canonical submission: its id goes back, so submission ids number canonical display kicks
       only (SPEC 5.1) and a utility kick between two sealed frames is no id gap for alpha admission. Off or on, so the
       ALBW_INTERP_HASH files of both number their lines alike. A display kick that was not captured keeps its id: a
       canonical frame in between */
    if (a == INTERP_PROD_ABORT && g_prod.last_id == id) g_prod.last_id = id - 1u;
    if (a == INTERP_PROD_SEAL && (probe || g_hash_path || g_ct_path)) {   /* (ALBW_INTERP_CAMTRACE: the shown top) */
        ip_pend_drop();
        g_pend.on = 1;
        g_pend.probe = probe;
        g_pend.hash = g_hash_path != NULL;
        g_pend.id = id;
        g_pend.top_mem = k->top_mem;
        g_pend.out_w = k->out_w;
        g_pend.out_h = k->out_h;
    }
}

int interp_producer_probe_due(void) { return g_pend.on; }

void interp_producer_screen(int screen, const void *shown_mem) {
    if (!g_pend.on) return;
    screen &= 1;
    free(g_pend.px[screen]);
    g_pend.px[screen] = NULL;
    g_pend.shown[screen] = (uintptr_t)shown_mem;
    if (screen == 0) g_pend.top_scanned = render_display_shown(shown_mem);   /* render_scanout's own test */
    /* only the pixels a probe uses: both screens for the hash line, the top screen for VERIFY's compare. A PERF-only
       probe reads nothing back (two synchronous glReadPixels per present would stall the loop it is timing) */
    int need = g_pend.hash || (screen == 0 && g_pend.probe && ip_verify());
    g_pend.fb[screen] = 0;
    g_pend.rd[screen] = need && render_debug_read_screen(0, screen, &g_pend.px[screen], &g_pend.w[screen], &g_pend.h[screen]);
    if (g_pend.rd[screen]) g_pend.fb[screen] = render_debug_screen_fbo();
    /* #102: the bottom screen read through the framebuffer the top screen was read from: its bind was rejected (GL
       keeps the previous binding), so the scan-out drew over the top target and this is not the bottom screen's
       image. A failed read, never a hash of the wrong image */
    if (screen == 1 && g_pend.rd[1] && g_pend.fb[0] && g_pend.fb[1] == g_pend.fb[0]) {
        free(g_pend.px[1]);
        g_pend.px[1] = NULL;
        g_pend.rd[1] = 0;
    }
}

/* interp_producer_present: the canonical top screen of this present, as interp_producer_screen saw it scanned out */
static void ip_ct_note_canon(void) {
    if (!g_ct_path) return;
    if (g_pend.shown[0] != g_pend.top_mem) {
        ip_ct_rec(&g_ct_canon, g_pend.id, 1.0f, "other-top", NULL, NULL);   /* another frame's top buffer is shown */
        return;
    }
    if (!g_pend.top_scanned) {
        ip_ct_rec(&g_ct_canon, g_pend.id, 1.0f, "cleared", NULL, NULL);   /* the top screen is cleared */
        return;
    }
    Frame *f = g_curr >= 0 ? &g_fr[g_curr] : NULL;
    if (!f || f->state != FR_SEALED || !f->eligible || f->submission_id != g_pend.id) {
        ip_ct_rec(&g_ct_canon, g_pend.id, 1.0f, "nocapture", NULL, NULL);
        return;
    }
    if (!f->scoped) ip_scope_build(f);
    int32_t m = f->cmain;
    ip_ct_rec(&g_ct_canon, f->submission_id, 1.0f, m >= 0 ? "current" : "none", m >= 0 ? ip_inst_view(f, m) : NULL,
              m >= 0 ? ip_inst_proj(f, m) : NULL);
}
__attribute__((noinline)) void interp_producer_present(void) {
    g_present_tex = 0;
    g_ct_pub.valid = 0;
    if (!g_pend.on) return;
    ip_ct_note_canon();
    if (g_pend.probe) ip_probe_replay();
    if (g_pend.hash) ip_hash_line();
    ip_pend_drop();
}

void interp_producer_stats(InterpProducerStats *out) {
    if (!out) return;
    *out = g_prod;
    out->skin_checked = g_skv_checked;
    out->skin_failed = g_skv_failed;
    for (int i = 0; i < INTERP_CFG_EVENT_COUNT; i++) out->cfg_events[i] = __atomic_load_n(&g_cfg_ev[i], __ATOMIC_RELAXED);
}

const char *interp_producer_verify_status(const InterpProducerStats *s) {
    if (s->mismatched || s->skin_failed) return "FAIL";   /* a failed skin check is a failure: never PASS (A9) */
    if (s->read_errors || s->unpresented || !s->identical) return "INCOMPLETE";
    return "PASS";
}
const char *interp_producer_hash_status(const InterpProducerStats *s) {
    return s->hash_read_failed || s->hash_write_failed || s->hash_unpresented || !s->hashed ? "INCOMPLETE" : "COMPLETE";
}

/* the verdict lines (also at exit: interp_producer_final_report). One record prefix per failed frame
   ("interp-verify-fail:", "interp-hash-fail:"); the summaries never use it */
static void ip_summary(FILE *fp, const InterpProducerStats *s, const char *tag) {
    if (g_enabled > 0 && ip_verify())
        fprintf(fp, "interp-producer: %sverify-summary verified=%llu mismatched=%llu read-failed=%llu unpresented=%llu "
                "probe-fallbacks=%llu skin=%llu/%llu status=%s\n", tag, (unsigned long long)s->identical,
                (unsigned long long)s->mismatched, (unsigned long long)s->read_errors, (unsigned long long)s->unpresented,
                (unsigned long long)(s->probes - s->probe_replayed), (unsigned long long)s->skin_checked,
                (unsigned long long)s->skin_failed, interp_producer_verify_status(s));
    if (g_hash_path)
        fprintf(fp, "interp-producer: %shash-summary lines=%llu read-failed=%llu write-failed=%llu unpresented=%llu status=%s\n",
                tag, (unsigned long long)s->hashed, (unsigned long long)s->hash_read_failed,
                (unsigned long long)s->hash_write_failed, (unsigned long long)s->hash_unpresented,
                interp_producer_hash_status(s));
}

void interp_producer_report(FILE *fp) {
    if (!fp) return;
    InterpProducerStats s;
    interp_producer_stats(&s);
    fprintf(fp, "interp-producer: kicks opened %llu sealed %llu eligible %llu not-display %llu | probe replays %llu ok %llu |"
            " hashed %llu | last submission %u\n",
            (unsigned long long)s.opened, (unsigned long long)s.sealed, (unsigned long long)s.eligible,
            (unsigned long long)s.not_display, (unsigned long long)s.probes, (unsigned long long)s.probe_replayed,
            (unsigned long long)s.hashed, (unsigned)s.last_id);
    fprintf(fp, "interp-producer: fallbacks (ineligible seals + probe fallbacks):");
    for (int i = 1; i < INTERP_FB_COUNT; i++)
        if (s.fallback[i]) fprintf(fp, " %s %llu", FB_NAME[i], (unsigned long long)s.fallback[i]);
    if (s.present_replays) {
        fprintf(fp, " | %s: replays %llu published %llu fallbacks %llu other-top %llu |", g_sub_on ? "120 Hz present" : "debug present",
                (unsigned long long)s.present_replays, (unsigned long long)s.presented, (unsigned long long)s.present_fallbacks,
                (unsigned long long)s.present_other_top);
        for (int i = 0; i < INTERP_ADMIT_COUNT; i++)
            if (s.present_admit[i]) fprintf(fp, " %s %llu", ADMIT_NAME[i], (unsigned long long)s.present_admit[i]);
        if (s.present_snap_held) fprintf(fp, " snapped-held %llu", (unsigned long long)s.present_snap_held);
    }
    if (s.perf_replays) {
        fprintf(fp, " | perf-alpha probe: replays %llu replayed %llu |", (unsigned long long)s.perf_replays,
                (unsigned long long)s.perf_replayed);
        for (int i = 0; i < INTERP_ADMIT_COUNT; i++)
            if (s.perf_admit[i]) fprintf(fp, " %s %llu", ADMIT_NAME[i], (unsigned long long)s.perf_admit[i]);
    }
    fprintf(fp, " | cfg events:");
    for (int i = 0; i < INTERP_CFG_EVENT_COUNT; i++) fprintf(fp, " %s %llu", CFG_EV_NAME[i], (unsigned long long)s.cfg_events[i]);
    fputc('\n', fp);
    ip_summary(fp, &s, "");
}

void interp_producer_final_report(FILE *fp) {
    if (!fp || g_enabled < 0) return;   /* the producer never ran: nothing to say (and no environment read here) */
    if (!(g_enabled > 0 && ip_verify()) && !g_hash_path) return;
    ip_pend_abandon();   /* a sealed submission still waiting for its present never got one */
    InterpProducerStats s;
    interp_producer_stats(&s);
    ip_summary(fp, &s, "final ");
    if (g_enabled > 0) {   /* the palette scope's line: every gate run's log shows it */
        InterpPerf pv;
        interp_perf_get(&pv);
        ip_skin_line(fp, &pv);
    }
    fflush(fp);
}
