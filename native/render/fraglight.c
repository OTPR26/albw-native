/* 3DS fragment lighting: state, LUT texture, hand-written GLSL (see fraglight.h).
 *
 * ---------------------------------------------------------------- RENDER_FS_FRAGLIGHT
 * Hand-written GLSL 330 of the PICA fragment-lighting unit, written from its documented
 * behaviour (inputs, LUT indexing, light loop) - no shader or command word is translated.
 * Interface with the fragment program of render.c (compiled only into programs built with
 * FL = 1, i.e. the nw::h3d DefaultShader variants whose vertex program provides v_tangent):
 *   in  v_normal (view-space normal), v_tangent (view-space tangent, may be 0), v_view (vector
 *       from the fragment to the eye, view space, not normalised), textures t0..t2 (bump map)
 *   out fl_compute(out vec4 primary, out vec4 secondary)
 * Uniforms: fl_cfg   x light count (0 = lighting off), y enabled LUT mask (bit FLI_*: D0 D1 SP FR
 *                    RB RG RR), z Fresnel selector | clamp highlights << 2 | bump mode << 4 |
 *                    bump unit << 6 | renormalise << 8, w absolute-input mask (bit FLI_*)
 *           fl_in    selectors of D0 D1 SP FR / RB RG RR
 *           fl_scale scales of D0 D1 SP FR / RB RG RR
 *           fl_amb   global ambient
 *           fl_l     7 vec4 per light slot: diffuse, ambient, specular 0, specular 1,
 *                    (position | direction, directional), (spot direction, flags: 1 two-sided
 *                    diffuse, 2 geometric factor 0, 4 geometric factor 1, 8 spot, 16 distance
 *                    attenuation), (distance scale, distance bias, light id)
 *           fl_lut   256 x 24 RG32F: row = LUT id, (value, delta to the next entry)
 * Per light (slot k, light id i): L = normalize(directional ? P : P + V), H = normalize(V) + L,
 *   dot = two-sided ? |L.N| : max(L.N, 0); distance attenuation DA_i(clamp(scale |P + V| + bias));
 *   spot SP_i(input); geometric factor min(dot / H.H, 1); D0, D1, RR/RG/RB (RG/RB default to RR),
 *   specular = (D0 spec0 [geo0] + D1 refl spec1 [geo1]) [clamped where L.N <= 0];
 *   diffuse += (diffuse dot + ambient) DA SP; specular += specular DA SP;
 *   the LAST light's Fresnel factor replaces primary / secondary alpha (selector).
 * primary = clamp(diffuse + global ambient), secondary = clamp(specular).
 * LUT indexing: absolute inputs |x| in [0, 1] -> 256 entries; signed inputs x in [-1, 1] ->
 * 8-bit two's complement index (0..127 positive, 128..255 negative); linear interpolation with
 * the stored delta; result times the LUT scale. Shadows (no shadow maps on this path) are not
 * applied.
 */
#define _GNU_SOURCE
#include "fraglight.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "../platform/platform.h"
#include "interp.h"

const char RENDER_FS_FRAGLIGHT[] =
    "in vec3 v_tangent;\n"
    "#ifndef SPEC_FL\n"   /* a specialised program (render.c spec_program) has these as constants */
    "uniform ivec4 fl_cfg; uniform ivec4 fl_in[2];\n"
    "#endif\n"
    "uniform vec4 fl_scale[2]; uniform vec4 fl_amb;\n"
    "uniform vec4 fl_l[56]; uniform sampler2D fl_lut;\n"
    "int fl_sel(int i){ return i < 4 ? fl_in[0][i] : fl_in[1][i - 4]; }\n"
    "float fl_sc(int i){ return i < 4 ? fl_scale[0][i] : fl_scale[1][i - 4]; }\n"
    "bool fl_on(int i){ return ((fl_cfg.y >> i) & 1) != 0; }\n"
    "float fl_lut_u(int id, float x){\n"
    "  x = clamp(x, 0.0, 1.0) * 256.0; int i = min(int(x), 255);\n"
    "  vec2 e = texelFetch(fl_lut, ivec2(i, id), 0).rg; return e.r + e.g * (x - float(i));\n"
    "}\n"
    "float fl_lut_s(int id, float x){\n"
    "  x = clamp(x, -1.0, 1.0) * 128.0; int i = clamp(int(floor(x)), -128, 127); float d = x - float(i);\n"
    "  if (i < 0) i += 256;\n"
    "  vec2 e = texelFetch(fl_lut, ivec2(i, id), 0).rg; return e.r + e.g * d;\n"
    "}\n"
    /* LUT `i` (FLI_*) of PICA id `id` for the input it selects */
    "float fl_lookup(int i, int id, vec3 N, vec3 V, vec3 L, vec3 H, vec3 T, vec3 S){\n"
    "  int s = fl_sel(i); float x;\n"
    "  vec3 h = normalize(H);\n"
    "  if (s == 0) x = dot(N, h); else if (s == 1) x = dot(V, h); else if (s == 2) x = dot(N, V);\n"
    "  else if (s == 3) x = dot(L, N); else if (s == 4) x = dot(L, S);\n"
    "  else x = dot(h - N * dot(N, h), T);\n"
    "  float r = ((fl_cfg.w >> i) & 1) != 0 ? fl_lut_u(id, abs(x)) : fl_lut_s(id, x);\n"
    "  return r * fl_sc(i);\n"
    "}\n"
    "void fl_compute(vec4 t0, vec4 t1, vec4 t2, out vec4 prim, out vec4 sec){\n"
    "  prim = vec4(0.0); sec = vec4(0.0);\n"
    "  int n = fl_cfg.x; if (n == 0) return;\n"
    "  vec3 N = normalize(v_normal), V = normalize(v_view);\n"
    "  vec3 T = v_tangent - N * dot(N, v_tangent), B;\n"
    /* no tangent: the DefaultShader's quaternion from the normal alone (DVLE code 186-202:
       q = (n.xy / 2s, s, 0), s = sqrt((1 + n.z) / 2); q = (1, 0, 0, 0) when 1 + n.z <= 0), i.e. the
       frame q rotates x / y onto - for a flat normal (0, 0, 1): T = -x, B = -y */
    "  if (dot(T, T) < 1e-8) {\n"
    "    float k = 1.0 + N.z;\n"
    "    if (k > 1e-4) {\n"
    "      T = vec3(-N.z - N.y * N.y / k, N.x * N.y / k, N.x);\n"
    "      B = vec3(N.x * N.y / k, -N.z - N.x * N.x / k, N.y);\n"
    "    } else { T = vec3(1.0, 0.0, 0.0); B = vec3(0.0, -1.0, 0.0); }\n"
    "  } else {\n"
    "    T = normalize(T); B = cross(N, T);\n"
    "  }\n"
    "  int bm = (fl_cfg.z >> 4) & 3;\n"
    "  if (bm != 0) {\n"
    "    int bs = (fl_cfg.z >> 6) & 3; vec4 bt = bs == 0 ? t0 : bs == 1 ? t1 : t2;\n"
    "    vec3 p = bt.rgb * 2.0 - 1.0;\n"
    "    if (((fl_cfg.z >> 8) & 1) != 0) p.z = sqrt(max(1.0 - p.x * p.x - p.y * p.y, 0.0));\n"
    "    vec3 q = normalize(T * p.x + B * p.y + N * p.z);\n"
    "    if (bm == 1) N = q; else T = q;\n"
    "  }\n"
    "  int fsel = fl_cfg.z & 3; bool clamp_hl = ((fl_cfg.z >> 2) & 1) != 0;\n"
    "  vec3 dsum = vec3(0.0), ssum = vec3(0.0); float pa = 1.0, sa = 1.0;\n"
    "  for (int k = 0; k < 8; k++) {\n"
    "    if (k >= n) break;\n"
    "    vec4 P = fl_l[k * 7 + 4], S = fl_l[k * 7 + 5], D = fl_l[k * 7 + 6];\n"
    "    int f = int(S.w + 0.5), id = int(D.z + 0.5);\n"
    "    vec3 L = normalize(P.w != 0.0 ? P.xyz : P.xyz + v_view);\n"
    "    vec3 H = V + L;\n"
    "    float ln = dot(L, N);\n"
    "    float dp = (f & 1) != 0 ? abs(ln) : max(ln, 0.0);\n"
    "    float chl = clamp_hl ? sign(dp) : 1.0;\n"
    "    float da = (f & 16) != 0 ? fl_lut_u(16 + id, D.x * length(P.xyz + v_view) + D.y) : 1.0;\n"
    "    float sp = (f & 8) != 0 ? fl_lookup(2, 8 + id, N, V, L, H, T, S.xyz) : 1.0;\n"
    "    float geo = 1.0;\n"
    "    if ((f & 6) != 0) { float hh = dot(H, H); geo = hh == 0.0 ? 0.0 : min(dp / hh, 1.0); }\n"
    "    float d0 = fl_on(0) ? fl_lookup(0, 0, N, V, L, H, T, S.xyz) : 1.0;\n"
    "    vec3 s0 = d0 * fl_l[k * 7 + 2].rgb * ((f & 2) != 0 ? geo : 1.0);\n"
    "    vec3 refl = vec3(1.0);\n"
    "    if (fl_on(6)) refl.r = fl_lookup(6, 6, N, V, L, H, T, S.xyz);\n"
    "    refl.g = fl_on(5) ? fl_lookup(5, 5, N, V, L, H, T, S.xyz) : refl.r;\n"
    "    refl.b = fl_on(4) ? fl_lookup(4, 4, N, V, L, H, T, S.xyz) : refl.r;\n"
    "    float d1 = fl_on(1) ? fl_lookup(1, 1, N, V, L, H, T, S.xyz) : 1.0;\n"
    "    vec3 s1 = d1 * refl * fl_l[k * 7 + 3].rgb * ((f & 4) != 0 ? geo : 1.0);\n"
    "    if (fl_on(3) && k == n - 1 && fsel != 0) {\n"
    "      float fr = fl_lookup(3, 3, N, V, L, H, T, S.xyz);\n"
    "      if ((fsel & 1) != 0) pa = fr;\n"
    "      if ((fsel & 2) != 0) sa = fr;\n"
    "    }\n"
    "    dsum += (fl_l[k * 7].rgb * dp + fl_l[k * 7 + 1].rgb) * da * sp;\n"
    "    ssum += (s0 + s1) * chl * da * sp;\n"
    "  }\n"
    "  dsum += fl_amb.rgb;\n"
    "  prim = clamp(vec4(dsum, pa), 0.0, 1.0); sec = clamp(vec4(ssum, sa), 0.0, 1.0);\n"
    "}\n";

/* ================================================================== GL functions */

#define GL_RG32F_ 0x8230
#define GL_RG_ 0x8227
static void (GLPCS *pUniform4iv)(GLint, GLsizei, const GLint *);

/* ================================================================== LUT registry (load time) */

typedef struct { uintptr_t blob; float e[256][2]; } Lut;

#if !defined(PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP) && defined(PTHREAD_RECURSIVE_MUTEX_INITIALIZER)
#define PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP PTHREAD_RECURSIVE_MUTEX_INITIALIZER   /* macOS host tests */
#endif
static pthread_mutex_t g_mx = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
static Lut *g_lut; static uint32_t g_nlut, g_caplut;
typedef struct { uintptr_t key; FLLutCfg cfg; } MatCfg;
static MatCfg *g_mat; static size_t g_nmat, g_capmat;

static void *xrealloc(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
    if (!q) { fprintf(stderr, "fraglight: out of memory\n"); abort(); }
    return q;
}

/* LUT tables changed (a re-registered address): rows of bound ids are re-uploaded. Written under g_mx (atomic
   increments); the GL thread's unlocked read in fraglight_upload is only a hint - upload_rows reads it again
   under g_mx, with the rows */
static uint32_t g_lut_gen;
static __attribute__((noinline)) uint32_t fl_lut_gen_hint(void) { return __atomic_load_n(&g_lut_gen, __ATOMIC_ACQUIRE); }
#ifdef ALBW_TEST_HOOKS   /* host tests only: never in the game */
static void (*g_upload_hook)(void);   /* tests: runs in upload_rows right before it takes g_mx */
void fraglight_debug_set_upload_hook(void (*fn)(void)) { g_upload_hook = fn; }
#endif
/* frame interpolation: a version per handle's CONTENT (new on every change), parallel to g_lut (whose layout
   save states export). A captured draw copies each bound row once per version into its frame's arena
   (fraglight_snapshot -> interp_cap_keyed): the replay reads only those immutable copies, never g_lut. */
static uint64_t *g_lut_ver; static uint32_t g_capver;
static uint64_t g_lut_ver_next = 1;
#define FL_ROW_KEY(ver) (0xF1ull << 56 | (ver))   /* interp_cap_keyed namespace of LUT row versions */
static void lut_ver_ensure(uint32_t n) {
    if (n <= g_capver) return;
    uint32_t c = g_capver ? g_capver : 64;
    while (c < n) c *= 2;
    g_lut_ver = xrealloc(g_lut_ver, c * sizeof *g_lut_ver);
    memset(g_lut_ver + g_capver, 0, (c - g_capver) * sizeof *g_lut_ver);
    g_capver = c;
}

/* Re-registering the same bytes changes nothing. A handle whose bytes change gets a new version, and the
 * interpolation invalidation is bumped INSIDE g_mx, before the new bytes are visible to any reader. A new
 * handle changes nothing a retained frame read (its rows were copied by version). */
void fraglight_lut_set(uintptr_t blob, const float e[256][2]) {
    pthread_mutex_lock(&g_mx);
    uint32_t i = 0;
    for (; i < g_nlut; i++)
        if (g_lut[i].blob == blob) break;
    bool existed = i < g_nlut;
    if (existed && !memcmp(g_lut[i].e, e, sizeof g_lut[i].e)) { pthread_mutex_unlock(&g_mx); return; }
    if (!existed) {
        if (g_nlut == g_caplut) { g_caplut = g_caplut ? g_caplut * 2 : 64; g_lut = xrealloc(g_lut, g_caplut * sizeof *g_lut); }
        g_nlut++;
    }
    lut_ver_ensure(g_nlut);
    g_lut[i].blob = blob;
    memcpy(g_lut[i].e, e, sizeof g_lut[i].e);
    g_lut_ver[i] = g_lut_ver_next++;
    __atomic_fetch_add(&g_lut_gen, 1, __ATOMIC_RELEASE);
    if (existed) interp_notify_inval();   /* a handle's content changed under retained frames */
    pthread_mutex_unlock(&g_mx);
}

uint32_t fraglight_lut_find(uintptr_t blob) {
    if (!blob) return 0;
    pthread_mutex_lock(&g_mx);
    uint32_t r = 0;
    for (uint32_t i = g_nlut; i-- > 0;)
        if (g_lut[i].blob == blob) { r = i + 1; break; }
    pthread_mutex_unlock(&g_mx);
    return r;
}

void fraglight_material_set(uintptr_t key, const FLLutCfg *cfg) {
    pthread_mutex_lock(&g_mx);
    size_t i = 0;
    for (; i < g_nmat; i++)
        if (g_mat[i].key == key) break;
    if (i == g_nmat) {
        if (g_nmat == g_capmat) { g_capmat = g_capmat ? g_capmat * 2 : 256; g_mat = xrealloc(g_mat, g_capmat * sizeof *g_mat); }
        g_nmat++;
    }
    g_mat[i].key = key;
    g_mat[i].cfg = *cfg;
    pthread_mutex_unlock(&g_mx);
}

int fraglight_material_get(uintptr_t key, FLLutCfg *cfg) {
    pthread_mutex_lock(&g_mx);
    int ok = 0;
    for (size_t i = g_nmat; i-- > 0;)
        if (g_mat[i].key == key) { *cfg = g_mat[i].cfg; ok = 1; break; }
    pthread_mutex_unlock(&g_mx);
    return ok;
}

/* save states (native/runtime/savestate.c): the LUT and material registries by value (recorded
 * FL ops refer to LUTs by index + 1). Tag FLR2; FLR1 sections (before the sign-magnitude LUT delta fix)
 * load with their LUT entries repaired */
size_t fraglight_export(void **out) {
    pthread_mutex_lock(&g_mx);
    size_t n = 12 + (size_t)g_nlut * sizeof *g_lut + g_nmat * sizeof *g_mat;
    uint8_t *b = malloc(n);
    if (b) {
        uint32_t nl = g_nlut, nm = (uint32_t)g_nmat;
        memcpy(b, "FLR2", 4); memcpy(b + 4, &nl, 4); memcpy(b + 8, &nm, 4);
        memcpy(b + 12, g_lut, (size_t)nl * sizeof *g_lut);
        memcpy(b + 12 + (size_t)nl * sizeof *g_lut, g_mat, nm * sizeof *g_mat);
    }
    pthread_mutex_unlock(&g_mx);
    *out = b;
    return b ? n : 0;
}
/* is `in` a well-formed FLR1 / FLR2 section? Reads only (savestate.c checks every renderer section before
 * the game state is replaced, GitHub #119) */
int fraglight_check(const void *in, size_t n) {
    const uint8_t *b = in;
    uint32_t nl, nm;
    if (!b || n < 12 || (memcmp(b, "FLR1", 4) && memcmp(b, "FLR2", 4))) return -1;
    memcpy(&nl, b + 4, 4); memcpy(&nm, b + 8, 4);
    /* each count bounded by the bytes left before multiplying: a product wrapping size_t (32-bit) must not pass */
    size_t rest = n - 12;
    if (nl > rest / sizeof *g_lut) return -1;
    rest -= (size_t)nl * sizeof *g_lut;
    if (nm > rest / sizeof *g_mat || rest != (size_t)nm * sizeof *g_mat) return -1;
    return 0;
}
int fraglight_import(const void *in, size_t n) {
    const uint8_t *b = in;
    uint32_t nl, nm;
    /* FLR2: LUT deltas decoded sign-magnitude (fraglight_lut.h); FLR1 (older builds): the same layout with
       two's-complement deltas, repaired entry by entry */
    if (fraglight_check(in, n)) return -1;
    int v1 = !memcmp(b, "FLR1", 4);
    memcpy(&nl, b + 4, 4); memcpy(&nm, b + 8, 4);
    pthread_mutex_lock(&g_mx);
    if (nl > g_caplut) { g_caplut = nl; g_lut = xrealloc(g_lut, g_caplut * sizeof *g_lut); }
    if (nm > g_capmat) { g_capmat = nm; g_mat = xrealloc(g_mat, g_capmat * sizeof *g_mat); }
    g_nlut = nl; g_nmat = nm;
    memcpy(g_lut, b + 12, (size_t)nl * sizeof *g_lut);
    if (v1)
        for (uint32_t i = 0; i < nl; i++)
            for (int k = 0; k < 256; k++) fraglight_lut_repair_v1(g_lut[i].e[k]);
    memcpy(g_mat, b + 12 + (size_t)nl * sizeof *g_lut, (size_t)nm * sizeof *g_mat);
    lut_ver_ensure(nl);
    for (uint32_t i = 0; i < nl; i++) g_lut_ver[i] = g_lut_ver_next++;
    __atomic_fetch_add(&g_lut_gen, 1, __ATOMIC_RELEASE);
    interp_notify_inval();   /* every handle replaced: inside g_mx, before the rows are readable */
    pthread_mutex_unlock(&g_mx);
    return 0;
}

ROp fraglight_op(int kind, const void *payload, size_t n) {
    ROp op;
    memset(&op, 0, sizeof op);
    op.type = ROP_FL;
    op.u.fl.kind = (uint8_t)kind;
    if (n > sizeof op.u.fl.data) n = sizeof op.u.fl.data;
    memcpy(op.u.fl.data, payload, n);
    return op;
}

/* ================================================================== execution state */

typedef struct {
    uint8_t diffuse[3], ambient[3], spec0[3], spec1[3];
    uint8_t directional, two_sided, geo0, geo1;
    float pos[3], spot[3], da_scale, da_bias;
} LightState;

static struct {
    FLEnv env;
    LightState light[8];
    FLLutCfg in;
    uint32_t bound[24];      /* LUT id -> registry handle */
    uint32_t gen;            /* state generation (uniform upload) */
    uint32_t lut_gen_up;     /* g_lut_gen at the last texture upload */
    uint32_t tex_bound[24];  /* handles in the texture rows */
    bool rows_dirty;
    GLuint tex;
    /* replay sandbox (interp.h): never S.tex / S.tex_bound / g_lut while replaying */
    bool replaying;
    bool replay_failed;      /* the replay LUT texture could not be made: this replay's output is not exact */
    GLuint replay_tex;
    const void *replay_rows[24];     /* the applied snapshot's rows (frame arena; NULL: a zero row) */
    const void *replay_tex_src[24];  /* what each replay texture row holds (NULL: unknown) */
} S;

/* the logical state a draw sees (fraglight_snapshot), with its LUT rows as immutable keyed copies */
typedef struct {
    FLEnv env;
    LightState light[8];
    FLLutCfg in;
    uint32_t bound[24];
    uint32_t row_off[24];    /* arena offsets (interp_cap_keyed) of the bound rows; 0: a zero row */
} FLSnap;
static FLSnap g_fl_saved;     /* canonical state while replaying */
static bool g_fl_saved_rows_dirty;

void fraglight_reset(void) {
    uint32_t g = S.gen;
    GLuint tex = S.tex, rtex = S.replay_tex;
    uint32_t tb[24];
    const void *rrows[24], *rsrc[24];
    bool rp = S.replaying;
    memcpy(tb, S.tex_bound, sizeof tb);
    memcpy(rrows, S.replay_rows, sizeof rrows);
    memcpy(rsrc, S.replay_tex_src, sizeof rsrc);
    memset(&S, 0, sizeof S);
    S.gen = g + 1;
    S.tex = tex;
    memcpy(S.tex_bound, tb, sizeof tb);
    S.replaying = rp;
    S.replay_tex = rtex;
    memcpy(S.replay_rows, rrows, sizeof rrows);
    memcpy(S.replay_tex_src, rsrc, sizeof rsrc);
    for (int i = 0; i < FLI_COUNT; i++) S.in.abs |= (uint8_t)(1u << i);
}

const FLEnv *fraglight_env(void) { return &S.env; }
/* debug (ALBW_LIGHT_TRACE): hash of the lighting state a draw sees (env, lights, LUT inputs and
 * bindings, LUT content generation) */
uint64_t fraglight_state_hash(void) {
    uint64_t h = 1469598103934665603ull;
    const unsigned char *parts[4] = {(const void *)&S.env, (const void *)S.light, (const void *)&S.in, (const void *)S.bound};
    const size_t sizes[4] = {sizeof S.env, sizeof S.light, sizeof S.in, sizeof S.bound};
    for (int k = 0; k < 4; k++)
        for (size_t i = 0; i < sizes[k]; i++) h = (h ^ parts[k][i]) * 1099511628211ull;
    return (h ^ fl_lut_gen_hint()) * 1099511628211ull;
}
void fraglight_debug_print(FILE *f) {
    fprintf(f, "h3d-dump:   env enable %u n %u amb %u %u %u config %u lut_off %#x spot %#x da %#x\n", S.env.enable,
            S.env.nlights, S.env.ambient[0], S.env.ambient[1], S.env.ambient[2], S.env.config, S.env.lut_off,
            S.env.spot_mask, S.env.da_mask);
    for (int k = 0; k < S.env.nlights && k < 8; k++) {
        const LightState *l = &S.light[S.env.perm[k] & 7];
        fprintf(f, "h3d-dump:   light %u: dif %u %u %u amb %u %u %u s0 %u %u %u s1 %u %u %u dir %u pos %g %g %g\n",
                S.env.perm[k], l->diffuse[0], l->diffuse[1], l->diffuse[2], l->ambient[0], l->ambient[1], l->ambient[2],
                l->spec0[0], l->spec0[1], l->spec0[2], l->spec1[0], l->spec1[1], l->spec1[2], l->directional, l->pos[0],
                l->pos[1], l->pos[2]);
    }
    fprintf(f, "h3d-dump:   luts bound:");
    for (int i = 0; i < 24; i++) if (S.bound[i]) fprintf(f, " %d->%u", i, S.bound[i]);
    fprintf(f, " | in abs %#x sel %u %u %u %u %u %u %u\n", S.in.abs, S.in.sel[0], S.in.sel[1], S.in.sel[2], S.in.sel[3],
            S.in.sel[4], S.in.sel[5], S.in.sel[6]);
    fprintf(f, "h3d-dump:   fresnel sel %u bump mode %u unit %u renorm %u clamp %u scales %u %u %u %u\n", S.env.fresnel_sel,
            S.env.bump_mode, S.env.bump_sel, S.env.bump_renorm, S.env.clamp_highlights, S.in.scale[0], S.in.scale[1],
            S.in.scale[2], S.in.scale[3]);
    for (int i = 0; i < 24; i++) {
        uint32_t h = S.bound[i];
        if (!h || h > g_nlut) continue;
        fprintf(f, "h3d-dump:   lut %d (blob %#lx):", i, (unsigned long)g_lut[h - 1].blob);
        for (int k = 0; k < 256; k += 16) fprintf(f, " %.3f", g_lut[h - 1].e[k][0]);
        fprintf(f, " | 255 %.3f\n", g_lut[h - 1].e[255][0]);
    }
}

void fraglight_exec(const ROp *op) {
    const void *d = op->u.fl.data;
    switch (op->u.fl.kind) {
    case FL_ENV: memcpy(&S.env, d, sizeof S.env); break;
    case FL_LIGHT: {
        FLLight l;
        memcpy(&l, d, sizeof l);
        LightState *s = &S.light[l.id & 7];
        if (l.parts & FLL_COLOR) {
            memcpy(s->diffuse, l.diffuse, 3); memcpy(s->ambient, l.ambient, 3);
            memcpy(s->spec0, l.spec0, 3); memcpy(s->spec1, l.spec1, 3);
        }
        if (l.parts & FLL_CONFIG) {
            s->directional = l.directional; s->two_sided = l.two_sided; s->geo0 = l.geo0; s->geo1 = l.geo1;
        }
        if (l.parts & FLL_DIST) { s->da_scale = l.da_scale; s->da_bias = l.da_bias; }
        break;
    }
    case FL_POS: {
        FLPos p;
        memcpy(&p, d, sizeof p);
        for (int i = 0; i < p.n && i < 8; i++) {
            LightState *s = &S.light[p.l[i].id & 7];
            memcpy(s->pos, p.l[i].pos, sizeof s->pos);
            memcpy(s->spot, p.l[i].spot, sizeof s->spot);
            s->directional = p.l[i].directional;
        }
        break;
    }
    case FL_LUTCFG: {
        FLLutCfg c;
        memcpy(&c, d, sizeof c);
        S.in.abs = c.abs;
        for (int i = 0; i < FLI_COUNT; i++)
            if (c.set >> i & 1) { S.in.sel[i] = c.sel[i]; S.in.scale[i] = c.scale[i]; }
        break;
    }
    case FL_LUT: {
        FLLutBind b;
        memcpy(&b, d, sizeof b);
        if (b.id < 24 && S.bound[b.id] != b.lut) { S.bound[b.id] = b.lut; S.rows_dirty = true; }
        break;
    }
    case FL_POLYOFFSET: {
        FLPoly p;
        memcpy(&p, d, sizeof p);
        RFragState *f = render_frag_state();
        f->poly_offset_enable = p.enable;
        f->poly_offset_units = p.units;
        render_frag_dirty();
        break;
    }
    default: return;
    }
    S.gen++;
}

/* ================================================================== uniforms */

void fraglight_locations(unsigned prog, FLLoc *loc) {
    if (!pUniform4iv) pUniform4iv = (void (GLPCS *)(GLint, GLsizei, const GLint *))SDL_GL_GetProcAddress("glUniform4iv");
    loc->cfg = glGetUniformLocation(prog, "fl_cfg");
    loc->in0 = glGetUniformLocation(prog, "fl_in");
    loc->scale = glGetUniformLocation(prog, "fl_scale");
    loc->amb = glGetUniformLocation(prog, "fl_amb");
    loc->light = glGetUniformLocation(prog, "fl_l");
    loc->lut = glGetUniformLocation(prog, "fl_lut");
    loc->gen = 0;
}

static float scale_of(int code) {
    static const float k[8] = {1, 2, 4, 8, 1, 1, 0.25f, 0.5f};
    return k[code & 7];
}

/* LUTs a config provides (bit FLI_*) */
static int config_luts(int c) {
    enum { D0 = 1 << FLI_D0, D1 = 1 << FLI_D1, SP = 1 << FLI_SP, FR = 1 << FLI_FR, RB = 1 << FLI_RB,
           RG = 1 << FLI_RG, RR = 1 << FLI_RR };
    switch (c) {
    case 0: return D0 | RR | SP;
    case 1: return RR | FR | SP;
    case 2: return RR | D0 | D1;
    case 3: return D0 | D1 | FR;
    case 4: return RR | RG | RB | D0 | D1 | SP;
    case 5: return RR | RG | RB | D0 | FR | SP;
    case 6: return RR | D0 | D1 | FR | SP;
    default: return 0x7F;
    }
}

size_t fraglight_snapshot_size(void) { return sizeof(FLSnap); }
static void fl_snap_logical(FLSnap *s) {
    memset(s, 0, sizeof *s);
    s->env = S.env;
    memcpy(s->light, S.light, sizeof s->light);
    s->in = S.in;
    memcpy(s->bound, S.bound, sizeof s->bound);
}
/* capture: the logical state + each bound row's bytes, copied under g_mx by content version (once per frame and
   version) into the building frame's arena - exactly the bytes upload_rows gives the canonical texture */
__attribute__((noinline)) void fraglight_snapshot(void *out) {
    FLSnap s;
    fl_snap_logical(&s);
    pthread_mutex_lock(&g_mx);
    for (int i = 0; i < 24; i++) {
        uint32_t h = S.bound[i];
        if (!h || h > g_nlut || h > g_capver) continue;   /* a zero row */
        s.row_off[i] = interp_cap_keyed(FL_ROW_KEY(g_lut_ver[h - 1]), g_lut[h - 1].e, sizeof g_lut[h - 1].e);
        if (!s.row_off[i]) interp_cap_fail(INTERP_FB_OVERFLOW);   /* never a silently zeroed row */
    }
    pthread_mutex_unlock(&g_mx);
    memcpy(out, &s, sizeof s);
}
static __attribute__((noinline)) void fl_state_set(const FLSnap *s) {
    S.env = s->env;
    memcpy(S.light, s->light, sizeof S.light);
    S.in = s->in;
    memcpy(S.bound, s->bound, sizeof S.bound);
    S.gen++;   /* monotonic: every program re-uploads */
}
__attribute__((noinline)) void fraglight_replay_begin(void) {
    fl_snap_logical(&g_fl_saved);
    g_fl_saved_rows_dirty = S.rows_dirty;
    S.replaying = true;
    S.replay_failed = false;
    /* arena addresses are only meaningful within one replay: every row is uploaded again */
    memset(S.replay_rows, 0, sizeof S.replay_rows);
    memset(S.replay_tex_src, 0, sizeof S.replay_tex_src);
}
__attribute__((noinline)) int fraglight_replay_apply(const void *snap, const uint8_t *arena, const InterpFlLight *ov, int nov) {
    FLSnap s;
    if (snap) {
        memcpy(&s, snap, sizeof s);
    } else {
        memset(&s, 0, sizeof s);
        for (int i = 0; i < FLI_COUNT; i++) s.in.abs |= (uint8_t)(1u << i);
    }
    for (int i = 0; i < 24; i++) {
        if (s.row_off[i] && !arena) return 0;
        S.replay_rows[i] = s.row_off[i] ? arena + s.row_off[i] : NULL;
    }
    /* frame interpolation's light overrides (interp.c light scope): on the local copy, before it becomes the state */
    for (int k = 0; ov && k < nov; k++) {
        LightState *l = &s.light[ov[k].id & 7];
        if (ov[k].fields & INTERP_FL_POS) memcpy(l->pos, ov[k].pos, sizeof l->pos);
        if (ov[k].fields & INTERP_FL_SPOT) memcpy(l->spot, ov[k].spot, sizeof l->spot);
    }
    fl_state_set(&s);
    return 1;
}
int fraglight_snap_lights(const void *snap, FLSnapLights *out) {
    FLSnap s;
    memset(out, 0, sizeof *out);
    if (!snap) return 0;
    memcpy(&s, snap, sizeof s);
    int n = s.env.enable ? (s.env.nlights ? s.env.nlights : 1) : 0;   /* as fraglight_config */
    if (n > 8) n = 8;
    out->n = (uint8_t)n;
    for (int k = 0; k < n; k++) out->id[k] = s.env.perm[k] & 7;
    for (int i = 0; i < 8; i++) {
        out->directional[i] = s.light[i].directional;
        memcpy(out->pos[i], s.light[i].pos, sizeof out->pos[i]);
        memcpy(out->spot[i], s.light[i].spot, sizeof out->spot[i]);
    }
    return n;
}
__attribute__((noinline)) int fraglight_replay_end(void) {
    if (!S.replaying) return 1;
    int ok = !S.replay_failed;
    S.replay_failed = false;
    fl_state_set(&g_fl_saved);
    S.rows_dirty = g_fl_saved_rows_dirty;   /* the canonical rows were never written by the replay */
    S.replaying = false;
    memset(S.replay_rows, 0, sizeof S.replay_rows);
    return ok;
}
unsigned fraglight_debug_tex(int replay) { return replay ? S.replay_tex : S.tex; }

static float g_zero_row[256][2];
/* 0: no texture (no name, or its first bind was rejected): nothing is written - GL keeps the unit's previous binding
   (the canonical LUT, for the replay's) when it rejects a bind, and texture 0 is shared default state. The check is
   a binding query (no pending GL error is consumed); the bind's own error stays pending for its owner's check */
static int rows_tex_make(GLuint *tex) {
    glGenTextures(1, tex);
    if (!*tex) return 0;
    glBindTexture(GL_TEXTURE_2D, *tex);
    GLint cur = 0;
    glGetIntegerv(0x8069 /* GL_TEXTURE_BINDING_2D */, &cur);
    if ((GLuint)cur != *tex) {
        glDeleteTextures(1, tex);
        *tex = 0;
        return 0;
    }
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RG32F_, 256, 24, 0, GL_RG_, GL_FLOAT, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return 1;
}

/* the LUT rows of the bound ids into the canonical texture (from the registry, under g_mx). The generation is read
   under the same lock as the rows: a replacement between an unlocked read and the lock would otherwise skip its
   (changed) rows and still record the new generation - stale rows marked current */
static void upload_rows(void) {
    if (!S.tex) {
        if (!rows_tex_make(&S.tex)) return;   /* rows_dirty stays: made and uploaded at the next use */
        for (int i = 0; i < 24; i++) S.tex_bound[i] = 0xFFFFFFFFu;
    } else {
        glBindTexture(GL_TEXTURE_2D, S.tex);
    }
#ifdef ALBW_TEST_HOOKS
    if (g_upload_hook) g_upload_hook();
#endif
    pthread_mutex_lock(&g_mx);
    uint32_t gen = g_lut_gen;
    bool all = S.lut_gen_up != gen;
    for (int i = 0; i < 24; i++) {
        uint32_t h = S.bound[i];
        if (!all && S.tex_bound[i] == h) continue;
        const float(*src)[2] = h && h <= g_nlut ? (const float(*)[2])g_lut[h - 1].e : (const float(*)[2])g_zero_row;
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, i, 256, 1, GL_RG_, GL_FLOAT, src);
        S.tex_bound[i] = h;
    }
    S.lut_gen_up = gen;
    pthread_mutex_unlock(&g_mx);
    S.rows_dirty = false;
}

/* replaying: the applied snapshot's immutable rows into the replay-owned texture (no registry, no g_mx) */
static void upload_replay_rows(void) {
    if (!S.replay_tex) {
        memset(S.replay_tex_src, 0, sizeof S.replay_tex_src);
        if (!rows_tex_make(&S.replay_tex)) {   /* the replay fails (its own GL error, or this note) */
            S.replay_failed = true;
            return;
        }
    } else {
        glBindTexture(GL_TEXTURE_2D, S.replay_tex);
    }
    for (int i = 0; i < 24; i++) {
        const void *src = S.replay_rows[i] ? S.replay_rows[i] : (const void *)g_zero_row;
        if (S.replay_tex_src[i] == src) continue;
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, i, 256, 1, GL_RG_, GL_FLOAT, src);
        S.replay_tex_src[i] = src;
    }
}

/* the light count, the LUTs in use and the mode bits (fl_cfg), and each LUT's input (fl_in) */
int fraglight_config(int cfg[4], int in[8]) {
    const FLEnv *e = &S.env;
    int n = e->enable ? (e->nlights ? e->nlights : 1) : 0;
    if (n > 8) n = 8;
    int luts = config_luts(e->config);
    /* environment disables (D0 D1 FR RR/RG/RB); SP is per light */
    static const int off_bit[6] = {FLI_D0, FLI_D1, FLI_FR, FLI_RR, FLI_RG, FLI_RB};
    for (int i = 0; i < 6; i++)
        if (e->lut_off >> i & 1) luts &= ~(1 << off_bit[i]);
    cfg[0] = n;
    cfg[1] = luts;
    cfg[2] = (e->fresnel_sel & 3) | (e->clamp_highlights ? 4 : 0) | (e->bump_mode & 3) << 4 | (e->bump_sel & 3) << 6 |
             (e->bump_renorm ? 1 << 8 : 0);
    cfg[3] = S.in.abs;
    for (int i = 0; i < 8; i++) in[i] = i < FLI_COUNT ? S.in.sel[i] & 7 : 0;
    return n;
}

void fraglight_upload(FLLoc *loc, int unit) {
    if (loc->light < 0) return;   /* (fl_cfg is a constant in a specialised program) */
    glActiveTexture(GL_TEXTURE0 + (GLenum)unit);
    if (S.replaying) {   /* rows compared per source: the replay texture follows whatever snapshot is applied */
        upload_replay_rows();
    } else if (S.rows_dirty || !S.tex || S.lut_gen_up != fl_lut_gen_hint()) {
        upload_rows();
    } else {
        glBindTexture(GL_TEXTURE_2D, S.tex);
    }
    glActiveTexture(GL_TEXTURE0);
    if (loc->gen == S.gen && loc->gen) return;
    loc->gen = S.gen;
    const FLEnv *e = &S.env;
    GLint cfg[4], in[8];
    int n = fraglight_config(cfg, in);
    if (loc->cfg >= 0) pUniform4iv(loc->cfg, 1, cfg);
    float sc[8] = {0};
    for (int i = 0; i < FLI_COUNT; i++) sc[i] = scale_of(S.in.scale[i]);
    if (loc->in0 >= 0) pUniform4iv(loc->in0, 2, in);
    if (loc->scale >= 0) glUniform4fv(loc->scale, 2, sc);
    float amb[4] = {e->ambient[0] / 255.f, e->ambient[1] / 255.f, e->ambient[2] / 255.f, 0};
    if (loc->amb >= 0) glUniform4fv(loc->amb, 1, amb);
    if (n <= 0 || loc->light < 0) return;
    float l[56 * 4];
    memset(l, 0, (size_t)n * 28 * sizeof(float));
    for (int k = 0; k < n; k++) {
        int id = e->perm[k] & 7;
        const LightState *s = &S.light[id];
        float *v = l + k * 28;
        for (int c = 0; c < 3; c++) {
            v[0 + c] = s->diffuse[c] / 255.f;
            v[4 + c] = s->ambient[c] / 255.f;
            v[8 + c] = s->spec0[c] / 255.f;
            v[12 + c] = s->spec1[c] / 255.f;
            v[16 + c] = s->pos[c];
            v[20 + c] = s->spot[c];
        }
        v[19] = s->directional ? 1.0f : 0.0f;
        int f = (s->two_sided ? 1 : 0) | (s->geo0 ? 2 : 0) | (s->geo1 ? 4 : 0) |
                ((e->spot_mask >> id & 1) && (cfg[1] >> FLI_SP & 1) ? 8 : 0) | (e->da_mask >> id & 1 ? 16 : 0);
        v[23] = (float)f;
        v[24] = s->da_scale;
        v[25] = s->da_bias;
        v[26] = (float)id;
    }
    glUniform4fv(loc->light, n * 7, l);
}
