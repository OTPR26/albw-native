/* Frame interpolation, Phase 1 math core (docs/specs/SPEC-frame-interpolation.md §6.2, §8.3).
 *
 * Pure, host-testable single-precision math: no GL, no renderer state, no allocation, no statics.
 * Later waves feed it the endpoints the Phase 0 capture (interp.{h,c}) retains and use its output in
 * replay. Everything here is IEEE-754 single precision and must be built with -ffp-contract=off (as the
 * game is, tools/link.sh FPFLAGS) so x86 SSE and ARM VFP agree.
 *
 * Matrix layout. A "mtx34" is the PICA / H3D 3x4 row-major matrix as the game stores it (12 floats,
 * 0x30 bytes): m[r * 4 + c], rows r = 0..2, the translation column at m[3], m[7], m[11]. A world /
 * bone matrix is [A | T] with A = R * diag(s) (the scale multiplies columns, as func_00676BF4 composes
 * it); a view matrix is [R | t] with R orthonormal.
 *
 * Results. Every interpolating function writes its output and returns an InterpResult bit set:
 *   0                   interpolated at alpha (alpha <= 0 / >= 1 reproduce prev / curr bit-exactly);
 *   INTERP_SAME         prev and curr are bit-identical (the ~80-90 % fast path): output == curr;
 *   any INTERP_CUT_*    do not interpolate: output == curr (a camera cut, a teleport, a degenerate or
 *                       non-TRS matrix, ...). The caller shows canonical curr at every sub-frame.
 * alpha is clamped to [0, 1] (no extrapolation, §9).
 * INTERP_SAME is tested right after the INTERP_CUT_NONFINITE check and before every shape guard (shear,
 * degenerate, handedness, ...; spec §6.2.1 puts the bit-identity fast path first): bit-identical endpoints
 * return INTERP_SAME even when they would fail a guard, and the output is curr either way.
 * interp_view_cut has no SAME path and reports the guard.
 * out must not overlap any input (prev / curr, w0 / w1, v0 / v1 / view_a, pv / dv): the endpoints are
 * reused for every sub-frame of the tick, and the INTERP_CUT_NONFINITE fallback copies curr into out.
 * Only interp_mtx34_mul allows out == a or b.
 *
 * The guards (interp_view_cut, interp_skel_prepare(_ex) and the guard phase of each evaluator) depend only on
 * the endpoints (and, for lights, the replay view), never on alpha: a pair the guards cut at alpha 0.5 is
 * cut at alpha 0 and 1 too. Only then do alpha 0 / 1 short-cut. Separately, each evaluator checks its
 * result: when the value at some alpha in (0, 1) leaves the 1e12 range it returns INTERP_CUT_NONFINITE
 * with output == curr for that sub-frame only (alpha 0 / 1 never do, they return an endpoint). In-range
 * endpoints do not bound a mid-alpha result: an anisotropically scaled bone chain whose rotations cancel
 * grows by the product of its local scales. Game data is far from this; the caller shows curr for that
 * sub-frame and may latch it for the rest of the tick.
 *
 * Non-finite data. A NaN / inf, or a magnitude above 1e12 (out of range for any game value; it keeps every
 * intermediate of the classification finite), anywhere in an input (either endpoint, a projection, a
 * producing or replay view), in an intermediate the classification computes (an eye, a world-space light,
 * a wrapped UV delta), or in the result is INTERP_CUT_NONFINITE, checked before INTERP_SAME (bit-identical
 * NaN endpoints are not "same"). The output is then still a verbatim copy of curr, so when curr itself is
 * non-finite the output is non-finite too: the caller must treat any INTERP_CUT_NONFINITE result as
 * "no valid interpolated value" and validate curr itself if it is to be shown.
 *
 * libm: the object may import only sqrtf, sinf, cosf and floorf (windows/loader.c's import table and the
 * glibc <= 2.34 ceiling; tools/run_host_tests.sh checks it). The slerp angle uses a local atan, the UV
 * wrap a local round-half-away-from-zero identical to roundf.
 *
 * Hierarchy and H3D scale modes (skel + 1). The plain path (interp_skel_prepare, or _ex without bone
 * records) decomposes children as parent-local TRS L = W[parent]^-1 W: exact for mode 0 (Standard). Mode 1
 * (Maya segment-scale-compensation, func_006772EC) is exact only with the runtime bone records
 * (interp_skel_prepare_ex): an SSC child is decomposed against its parent's UNSCALED frame, which is how the
 * game composes it. Without the records an SSC child under a non-uniformly scaled parent gives a sheared L:
 * INTERP_CUT_SHEAR, the whole skeleton snaps for that tick. Mode 2 (Softimage, func_00677B90: unscaled world
 * times the accumulated componentwise scale) always takes the plain path: exact under a uniform accumulated
 * parent scale, INTERP_CUT_SHEAR otherwise (no ALBW model uses mode 2: 0 of 1294 in the EU RomFS).
 * Shear is never interpolated.
 */
#ifndef ALBW_RENDER_INTERP_MATH_H
#define ALBW_RENDER_INTERP_MATH_H

#include <stdint.h>

/* ---- result bits ---- */
#define INTERP_SAME            0x0001u /* endpoints bit-identical: output = curr (not a cut) */
#define INTERP_CUT_DEGENERATE  0x0002u /* a scale axis / light direction shorter than INTERP_MIN_SCALE */
#define INTERP_CUT_SHEAR       0x0004u /* A is not R * diag(s) within INTERP_ORTHO_TOL (no clean TRS) */
#define INTERP_CUT_HANDEDNESS  0x0008u /* sign(det A) differs between prev and curr */
#define INTERP_CUT_SCALE_JUMP  0x0010u /* a scale axis changed by more than INTERP_MAX_SCALE_RATIO */
#define INTERP_CUT_TELEPORT    0x0020u /* translation / eye / child-local offset moved more than the jump threshold */
#define INTERP_CUT_TURN        0x0040u /* camera forward axes: dot < INTERP_CAM_MIN_FWD_DOT */
#define INTERP_CUT_PENDING     0x0080u /* caller latch: pending cut (func_00120FBC blend frames == 0) */
#define INTERP_CUT_NONCONSEC   0x0100u /* caller latch: prev / curr are not consecutive submissions */
#define INTERP_CUT_PROJ        0x0200u /* ProjMtx ortho <-> persp flip, w rows differ, focal jump > INTERP_MAX_FOCAL_RATIO
                                          or a clip axis turned (dot < INTERP_PROJ_MIN_AXIS_DOT) */
#define INTERP_CUT_ANTIPODAL   0x0400u /* direction vectors near opposite: dot < INTERP_ANTIPODAL_DOT */
#define INTERP_CUT_SINGULAR    0x0800u /* a parent bone with |det A| < INTERP_MIN_PARENT_DET */
#define INTERP_CUT_HIERARCHY   0x1000u /* parent index cycle (no topological order) */
#define INTERP_CUT_UV_WRAP     0x2000u /* a UV translation changed on a non-Repeat axis */
#define INTERP_CUT_NONFINITE   0x4000u /* a NaN / inf / out-of-range input, intermediate or result (see above) */
#define INTERP_CUT_SSC_FLIP    0x8000u /* an SSC child's SSC bit, or the sign of a parent scale axis, differs
                                          between prev and curr (interp_skel_prepare_ex) */
#define INTERP_CUT_SSC_MISMATCH 0x10000u /* an SSC child's local against the parent's unscaled frame is not a
                                            clean TRS: the bone records disagree with the world matrices */
#define INTERP_CUT_DEGENERATE_SSC 0x20000u /* an SSC child of a zero-scale parent whose unscaled frame cannot
                                              be rebuilt from the records (interp_skel_prepare_ex) */
#define INTERP_CUT_MASK        0x3fffeu
typedef uint32_t InterpResult;
#define INTERP_IS_CUT(r) (((r) & INTERP_CUT_MASK) != 0)

/* ---- thresholds (spec §6.2) ---- */
#define INTERP_CAM_MAX_EYE_DIST   3.5f    /* |E1 - E0| */
#define INTERP_CAM_MIN_FWD_DOT    0.82f   /* forward(prev) . forward(curr) */
#define INTERP_MAX_FOCAL_RATIO    1.25f   /* > 25 % focal change */
#define INTERP_PROJ_MIN_AXIS_DOT  0.9f    /* a ProjMtx clip axis's xy direction, prev . curr (about 25 degrees) */
#define INTERP_PROJ_W_TOL         1e-4f   /* ProjMtx w rows: the same within this share of their largest entry */
#define INTERP_RIGID_MAX_DIST     4.0f    /* |T1 - T0| of a WrldMtx / root bone / the virtual root (model
                                            matrix); a child bone's local offset change, measured in world
                                            units through W1[parent] (an SSC child: through the parent's
                                            unscaled frame; a model-local root: through model1); a
                                            positional light's world-space move (interp_light_pos) */
#define INTERP_MIN_SCALE          1e-5f   /* |s_j| */
#define INTERP_MAX_SCALE_RATIO    2.5f    /* max(|s1_j| / |s0_j|, |s0_j| / |s1_j|) */
#define INTERP_MIN_PARENT_DET     1e-6f   /* |det A| of a parent bone */
#define INTERP_ANTIPODAL_DOT      (-0.999f)
#define INTERP_NLERP_DOT          0.9995f /* above: normalized lerp instead of slerp */
#define INTERP_ORTHO_TOL          1e-3f   /* |R^T R - I| entries of a decomposed rotation */

typedef struct { float x, y, z, w; } InterpQuat;

/* M = [R(q) * diag(s) | t]; a mirrored matrix (det A < 0) is carried as s[0] < 0. */
typedef struct {
    InterpQuat q;
    float s[3];
    float t[3];
} InterpTRS;

/* ---- primitives ---- */
void interp_mtx34_mul(const float a[12], const float b[12], float out[12]); /* out = a * b (affine) */
/* out = a^-1 (affine); returns det(A) (out untouched when |det| < INTERP_MIN_PARENT_DET) */
float interp_mtx34_inverse(const float a[12], float out[12]);
/* Shepperd: orthonormal 3x3 (rows of a mtx34) -> unit quaternion, and back */
InterpQuat interp_quat_from_rot(const float m[12]);
void interp_rot_from_quat(InterpQuat q, float m[12]); /* writes the 3x3 part only */
/* shortest-arc slerp (q1 negated when dot < 0), nlerp when dot > INTERP_NLERP_DOT; alpha 0 / 1 exact */
InterpQuat interp_quat_slerp(InterpQuat q0, InterpQuat q1, float alpha);

/* TRS decomposition: 0 or INTERP_CUT_NONFINITE / _DEGENERATE / _SHEAR (then *out is unspecified). */
InterpResult interp_trs_decompose(const float m[12], InterpTRS *out);
void interp_trs_compose(const InterpTRS *trs, float m[12]);
/* slerp q, lerp s and t (no guards; endpoints from interp_trs_decompose); alpha <= 0 / >= 1 (and NaN, as 0)
 * return a / b exactly */
void interp_trs_lerp(const InterpTRS *a, const InterpTRS *b, float alpha, InterpTRS *out);

/* ---- rigid WrldMtx (§6.2.3) ----
 * Guards: teleport (|T1 - T0| > INTERP_RIGID_MAX_DIST), degenerate / shear, handedness flip, scale
 * ratio. Mirrored props (det < 0 at both ends) interpolate. */
InterpResult interp_rigid(const float prev[12], const float curr[12], float alpha, float out[12]);

/* ---- camera ViewMtx (§6.2.2) ----
 * interp_view_cut: the cut latch for one prev -> curr camera pair, evaluated once per tick and held
 * for all its sub-frames. latch = the caller's INTERP_CUT_PENDING / INTERP_CUT_NONCONSEC bits;
 * proj0 / proj1 are the 4x4 row-major ProjMtx (c86..c89 of an H3D or EFT draw; render/h3d.c, effects.c)
 * or NULL to skip that check.
 * interp_view: E = -R^T t, slerp R, lerp E, t(alpha) = -R(alpha) E(alpha). Calls interp_view_cut with
 * no latch / projection itself (a non-orthonormal, non-identical view is INTERP_CUT_SHEAR).
 * interp_view_eye: E = -R^T t, the eye interp_view lerps (no check: any 12 floats).
 * interp_view_motion: what interp_view_cut's TELEPORT / TURN guards measure, for telemetry: the eye distance
 * |E1 - E0| and the angle (degrees, [0, 180]) between the two forward axes (row 2). NaN for non-finite input. */
InterpResult interp_view_cut(const float prev[12], const float curr[12], const float *proj0, const float *proj1,
                             InterpResult latch);
InterpResult interp_view(const float prev[12], const float curr[12], float alpha, float out[12]);
/* interp_proj: the 4x4 row-major ProjMtx (c86..c89) at alpha: its clip xy rows (0 and 1) entry by entry, its depth
 * and w rows (2 and 3) the current ones. The game eases a projection's tan_half_fovy and vertical lens shift offset_y
 * over many ticks (the wall-merge camera, view_projection.c): the xy entries are linear in 1 / tan_half_fovy and
 * offset_y, and with the same w row (the pair is cut otherwise) the matrix puts every view-space point at the lerp of
 * its two screen positions, so the picture moves halfway. The depth row stays the current one: the replay keeps the
 * current frame's fog LUT (built from it) and polygon offset, both read by window depth. Cuts as interp_view_cut's
 * projection test (an orthographic / perspective flip, w rows that differ, a focal jump > INTERP_MAX_FOCAL_RATIO or
 * a clip axis turned past INTERP_PROJ_MIN_AXIS_DOT: a reflection or a rotated screen) and non-finite input or result
 * (out == curr); bit-identical: INTERP_SAME (out == curr); alpha >= 1: curr exactly; alpha <= 0 (NaN as 0): prev's xy
 * rows, curr's depth and w rows. */
InterpResult interp_proj(const float prev[16], const float curr[16], float alpha, float out[16]);
void interp_view_eye(const float v[12], float e[3]);
void interp_view_motion(const float prev[12], const float curr[12], float *eye_dist, float *fwd_deg);

/* ---- parent-local hierarchy skinning (§6.2.4, func_00676BF4 layout) ----
 * w0 / w1 = nbones world matrices (12 floats each) of prev / curr; parent[b] >= nbones marks a root.
 * interp_skel_prepare (once per changed skeleton per tick) decomposes roots as world TRS and children
 * as parent-local L[b] = W[parent]^-1 W[b], in a topological order it stores in bones[]. A cut anywhere
 * (non-finite w0 / w1, root teleport / guards, singular parent, local decomposition, a child-local
 * offset jump > INTERP_RIGID_MAX_DIST world units, cycle) snaps the WHOLE skeleton: the caller then uses
 * w1. interp_skel_eval (per sub-frame, only after a 0 / INTERP_SAME prepare) rebuilds W[b](alpha) =
 * W[parent](alpha) * L[b](alpha); a bone whose chain to its root is bit-identical between w0 and w1 is
 * copied from w1. It returns 0, or INTERP_CUT_NONFINITE with out = w1 when a result overflowed.
 * Palette entries are then interp_mtx34_mul(W[bone], inv_bind[bone]) (smooth) or W[bone] (rigid).
 * These two are the plain path: interp_skel_prepare_ex / _eval_ex with no bone records and no model, which
 * produce bit-identical results for the same input.
 *
 * interp_skel_prepare_ex / interp_skel_eval_ex add the scale-mode data the game composes with. The game
 * builds W = U * diag(S~) from the unscaled world U = (parent frame) * [R | t] (func_00676BF4 /
 * func_006772EC: pass 1, then the scale in pass 2); S~ is the bone record's local scale S, or (1, 1, 1)
 * when both INTERP_BONEREC_SCALE_ONE bits are set (the game skips S then). With rec0 and rec1 in mode 0 or 1:
 *  - SSC (mode 1 only, func_006772EC.c:80-167): a child with INTERP_BONEREC_SSC is
 *    W = U[p] * [R | S~[p] (.) t] * diag(S~), U[p] = W[p] * diag(1 / S~[p]). It decomposes against the
 *    parent's unscaled frame, L' = U[p]^-1 W = [R diag(S~) | S~[p] (.) t] (a clean TRS where L = W[p]^-1 W
 *    shears), and evaluates W(alpha) = W[p](alpha) * diag(1 / lerp(S~[p]0, S~[p]1, alpha)) * L'(alpha). Its
 *    local offset guard measures through U[p]1. The SSC bit differing between the ends, or a sign of S~[p]
 *    differing (the lerp would cross 0), is INTERP_CUT_SSC_FLIP; an L' that fails the shear test is
 *    INTERP_CUT_SSC_MISMATCH (the records disagree with the world matrices: the capture-timing self-check).
 *    A parent that is scale-identity at both ends gives the plain W[p]^-1 W; at one end only, S~[p] = (1, 1, 1)
 *    there, which is the game's own reading of that end (no flip). L' carries the translation S~[p] (.) t as one
 *    vector, so when S~[p] and t both change within a tick, W(alpha) differs from the game's composition of the
 *    interpolated records by alpha (1 - alpha) (S~[p]1 - S~[p]0) (.) (t1 - t0) (in U[p]): second order in the
 *    per-tick change, exact when either is constant.
 *  - Degenerate scale: a bone with |S~_j| < INTERP_MIN_SCALE at either end is collapsed (not a cut), and
 *    so is every bone it reaches through non-SSC links (their W are collapsed with it; a link whose SSC bit
 *    differs between the ends takes its SSC end's reading, so a child visible there cuts INTERP_CUT_SSC_FLIP
 *    unless its parent appears, below).
 *    A collapsed bone is not interpolated: it keeps its curr pose relative to the frame F its collapsed subtree
 *    hangs off, carried by that frame's motion, W(alpha) = F(alpha) * F1^-1 * W1 (F = W[p], the model for a
 *    root, or for an SSC link U[p] translated so that the subtree head's origin lands on the parent's joint
 *    W[p](alpha) t), so a part that appears or vanishes stays attached; it is w1 itself when the head is
 *    bit-identical (static even under a moving model) or F is static or the world. When F moves but cannot
 *    carry it (its link composes differently at the ends: an SSC bit or a sign of S~[p] flips; not invertible
 *    (|det| < INTERP_MIN_PARENT_DET), not finite, a model that failed its guard) w1 would detach from it: the
 *    skeleton cuts with that reason when a bone of the subtree is visible at curr through its own frame (the head,
 *    or a zero-scale SSC descendant that appears below a hidden head); a subtree hidden at curr is w1. An
 *    SSC child of a collapsed bone whose unscaled frame is intact is visible in the game: the collapsed
 *    parent's unscaled frame is rebuilt from its record local (U = W[pp] * [R | t], U[pp] * [R | S~[pp] (.) t]
 *    for an SSC parent, model * [R | t] for a root) and interpolated through its record locals; the child
 *    decomposes and evaluates against it. The rebuilt frame takes a child's guards: its record locals must
 *    decompose with one handedness and scale ratio, its offset jump is measured through its own frame at
 *    curr, its own SSC link must not flip; on a root, the model pair's guards. When it cannot be rebuilt (a
 *    root without a usable model, a chain deeper than INTERP_UFRAME_DEPTH) or fails a guard, the parent is
 *    INTERP_COLLAPSE_NOFRAME and a visible SSC child cuts with INTERP_CUT_DEGENERATE_SSC or that guard's
 *    bits. Appear and vanish (plan F2 (a)). A collapsed bone shows its curr pose for the whole tick, and a bone
 *    counts as visible at an end when every |S~_j| >= INTERP_MIN_SCALE there (a flattened bone is hidden).
 *    A zero-scale parent that APPEARS (visible at curr, so degenerate at prev only) is therefore shown from
 *    alpha 0+, and its whole subtree joins its collapsed subtree for the tick, SSC children and flipped links
 *    included: they are carried with it at their curr pose relative to it, so its joints stay closed and the
 *    subtree pops in with the parent, as the game's own one-tick change does. They need no rebuilt frame, so an
 *    appearing NOFRAME parent does not cut them. Against its rebuilt frame, where S~(alpha) (.) t still grows
 *    from 0, a child's origin would leave the shown joint (by about 0.5 |t| at alpha 0.5). A parent that VANISHES
 *    (degenerate at curr only) shows its zero-scale curr pose, hidden, for the whole tick: there is no shown
 *    joint to hold, so its visible SSC children keep interpolating through its rebuilt frame (it pops out at
 *    alpha 0+ as an appearing one pops in). So do the SSC children of a parent hidden at both ends. Beyond
 *    those cuts, a collapsed bone never cuts (a bone that is only tiny, every |S~_j| >=
 *    INTERP_MIN_SCALE, is not collapsed: under it a plain child can still cut SINGULAR or SCALE_JUMP like
 *    the plain path). (EU RomFS census, 3.72 M sampled animation frames: a zero record scale in 0.31 % of
 *    them, a visible SSC child of a zero-scale parent in 0.086 %, mostly Link_MMabsorb, the wall merge.)
 * Mode 2 (Softimage) and other modes ignore the records' scales and SSC bits: the plain path (only a root's
 * callback flag is read, below). With model0 and model1 (model +
 * 0x104, the virtual root, plan F3), roots decompose model-locally, L = model^-1 W (a clean TRS under a
 * non-uniform model scale, where the world TRS of a rotated root shears), and evaluate W(alpha) =
 * model(alpha) * L(alpha); the model pair takes the rigid guards (teleport, handedness, scale ratio; a cut
 * on it snaps the skeleton), a root's model-local offset guard measures through model1. A root whose L fails
 * the shear test at either end falls back to the world TRS, as do all roots when the model is not finite,
 * not invertible or (when it moves) not a clean TRS: counted in info->vroot_fallback.
 * Callback roots (plan F7 (b)): when the model has a callback object (model + 0x16c), the game composes each
 * bone, then hands every bone with INTERP_BONEREC_CALLBACK to the callback, which may overwrite its world matrix
 * (func_00676F18.c:96-100, 188-190; func_006776F8.c:264-266; func_00677FEC alike). Such a root need not hang off
 * the model, and the shear fallback cannot tell under a uniformly scaled model, so a root with the flag at
 * either end (whenever the records are given, any mode) never takes the model: it interpolates its world TRS
 * with interp_rigid's guards (teleport, shear, handedness, scale ratio). Under a non-uniform model scale such a
 * root, if rotated against the scale axes, shears in world space and cuts INTERP_CUT_SHEAR, as every root did
 * before the virtual root. Collapsed, its unscaled frame is not model * [R | t] and the model does not carry its
 * subtree: like a root without the model, it is NOFRAME (a visible SSC child cuts INTERP_CUT_DEGENERATE_SSC
 * unless the root appears) and its collapsed subtree is w1. Counted in info->cb_root / cb_world / cb_cut,
 * never in vroot_fallback.
 * The info counters stop at the bone that cut. eval_ex takes the same InterpSkel and the info prepare_ex filled. */
typedef struct {
    InterpTRS a, b;       /* prev / curr: world (INTERP_ATTACH_WORLD root), model-local (_MODEL root), parent-
                             local (_PARENT), local against the parent's unscaled frame (_SSC); for an
                             INTERP_COLLAPSE_UFRAME bone its unscaled record local [R | t'] */
    float ps0[3], ps1[3]; /* INTERP_ATTACH_SSC: the parent's effective record scale S~ at prev / curr */
    float cinv[12];       /* the head of a collapsed subtree (carry == bone): the inverse of the frame it
                             hangs off, at curr */
    InterpResult ucut;    /* INTERP_COLLAPSE_NOFRAME: why its unscaled frame is unusable (an SSC child that
                             needs it cuts with these bits) */
    InterpResult cfail;   /* a collapsed bone: why the frame its collapsed subtree hangs off moves but cannot carry
                             it (the subtree is then w1, carry 0xFFFF; a bone of it visible at curr cuts with these
                             bits) */
    uint16_t bone;        /* the bone this entry evaluates (entries are in topological order) */
    uint16_t parent;      /* its parent, >= nbones for a root */
    uint16_t slot;        /* indexed by BONE (bones[b].slot): the position of bone b in the order */
    uint16_t carry;       /* a collapsed bone: the head of its collapsed subtree, whose frame's motion carries
                             it; 0xFFFF: copied from w1 */
    uint8_t same;         /* bone and every ancestor bit-identical: copy w1 (a root even under a moving
                             model: a static root need not hang off the model) */
    uint8_t attach;       /* INTERP_ATTACH_*: how W(alpha) (or U(alpha)) hangs off its parent */
    uint8_t collapse;     /* INTERP_COLLAPSE_*: 0, or collapsed (carried, never interpolated itself) */
    uint8_t pad;
} InterpBone;
#define INTERP_ATTACH_WORLD   0 /* root: world TRS */
#define INTERP_ATTACH_PARENT  1 /* W[p](alpha) * L(alpha) */
#define INTERP_ATTACH_SSC     2 /* W[p](alpha) * diag(1 / lerp(ps0, ps1, alpha)) * L'(alpha); U[p](alpha) * L'(alpha)
                                   under an INTERP_COLLAPSE_UFRAME parent */
#define INTERP_ATTACH_MODEL   3 /* root: model(alpha) * L(alpha) */
#define INTERP_COLLAPSE_NONE    0
#define INTERP_COLLAPSE_CHAIN   1 /* its unscaled frame is collapsed too (a degenerate scale above it on a
                                     non-SSC link), or it hangs off a zero-scale parent that appears (F2 (a)) */
#define INTERP_COLLAPSE_UFRAME  2 /* a degenerate scale on it, its unscaled frame intact: its SSC children hang
                                     off its rebuilt U(alpha) */
#define INTERP_COLLAPSE_NOFRAME 3 /* like UFRAME, but the frame cannot be rebuilt or failed a guard (ucut) */
#define INTERP_UFRAME_DEPTH   32 /* zero-scale SSC parents chained above one visible SSC child */

/* The runtime bone record, captured by value: entry b of the array skel + 0x0C points to, *(u32 *)(skel + 0x0C) +
 * 0x40 * b (func_006772EC.c:59, 68; func_00676BF4 alike). The world matrices are the array at *(skel + 0x14), stride
 * 0x30, the parent indices the u16 array at *(skel + 4). */
#define INTERP_BONEREC_CALLBACK   0x00000010u /* handed to the model's callback after composition (a root with it
                                                 never takes the model, see above) */
#define INTERP_BONEREC_SSC        0x00400000u /* segment scale compensation (mode 1) */
#define INTERP_BONEREC_SCALE_ONE  0x02800000u /* both bits: scale identity, S is not applied */
#define INTERP_BONEREC_LOCAL_ONE  0x0C000000u /* both bits on a root: [R | t] is the identity */
typedef struct {
    uint32_t flags;  /* +0x00 */
    float s[3];      /* +0x04: local scale S */
    float local[12]; /* +0x10: local [R | t], a mtx34 */
} InterpBoneRec;     /* 0x40 bytes, the game's stride */
_Static_assert(sizeof(InterpBoneRec) == 0x40, "InterpBoneRec mirrors the game's 0x40-byte bone record");

typedef struct {
    int nbones;
    int mode;                         /* H3D scale mode (skel + 1): 0 Standard, 1 Maya SSC, 2 Softimage */
    const uint16_t *parent;           /* parent[b] >= nbones: a root */
    const float *w0, *w1;             /* nbones world matrices of prev / curr */
    const InterpBoneRec *rec0, *rec1; /* the bone records (*(skel + 0x0C)) of prev / curr, or NULL (both): the
                                         plain path */
    const float *model0, *model1;     /* the model world matrix (model + 0x104) of prev / curr, or NULL
                                         (both): no virtual root */
} InterpSkel;

typedef struct {
    InterpTRS ma, mb;        /* the virtual root's TRS at prev / curr (unused when model_same) */
    uint8_t vroot;           /* some root is INTERP_ATTACH_MODEL (or a UFRAME root hangs off the model) */
    uint8_t model_same;      /* model0 and model1 bit-identical: model(alpha) = model1 */
    uint8_t pad[2];
    int32_t cut_bone;        /* the bone whose classification or guard cut, INTERP_SKEL_CUT_MODEL for the
                                model pair, -1 for none or a whole-input cut (non-finite input, cycle) */
    uint32_t ssc;            /* SSC_CORRECTED: changed SSC children decomposed against the unscaled frame */
    uint32_t ssc_uframe;     /* ... of which the parent's frame was rebuilt from its record (zero scale) */
    uint32_t collapsed;      /* DEGENERATE_SUBTREE: changed collapsed bones (INTERP_COLLAPSE_*: carried or w1, never
                                interpolated), an appearing parent's SSC children included */
    uint32_t vroot_fallback; /* ROOT_VROOT_FALLBACK: changed roots without INTERP_BONEREC_CALLBACK kept in world
                                space although a model was given */
    uint32_t cb_root;        /* CALLBACK_ROOT: roots with INTERP_BONEREC_CALLBACK at either end, static and
                                collapsed ones included; none takes the model */
    uint32_t cb_world;       /* ... of which changed and interpolated as a world TRS */
    uint32_t cb_cut;         /* ... of which the world-TRS guards cut the skeleton (cut_bone names it), e.g.
                                INTERP_CUT_SHEAR under a non-uniform model scale */
} InterpSkelInfo;
#define INTERP_SKEL_CUT_MODEL (-2)

InterpResult interp_skel_prepare(int nbones, const uint16_t *parent, const float *w0, const float *w1,
                                 InterpBone *bones);
InterpResult interp_skel_eval(int nbones, const InterpBone *bones, const float *w0, const float *w1, float alpha,
                              float *out);
InterpResult interp_skel_prepare_ex(const InterpSkel *s, InterpBone *bones, InterpSkelInfo *info);
InterpResult interp_skel_eval_ex(const InterpSkel *s, const InterpBone *bones, const InterpSkelInfo *info,
                                 float alpha, float *out);

/* ---- skinned bone palette (§6.1 item 3, Wave 2F.2) ----
 * One sub-mesh's palette exactly as func_005683D0 (sdk/h3d.c) builds it from a skeleton's world matrices w (nbones
 * mtx34, bone b at w + 12 b), bones[] the sub-mesh's palette bone indices, kind its skinning byte:
 *   !(kind & 3)   one matrix, w[bones[0]] (nb must still be >= 1; the game writes 1 whatever its bone count)
 *   kind & 1      smooth: nb matrices w[bones[i]] * inv_bind[i] (interp_mtx34_mul, the game's mtx34_mul term order:
 *                 bit-exact under -ffp-contract=off, which the palette scope's validation relies on)
 *   otherwise     rigid: nb matrices w[bones[i]]
 * inv_bind holds nb inverse-bind mtx34 in palette order (entry i at inv_bind + 12 i, i.e. the ResModel's bone
 * bones[i] at +0x70 + bones[i] * 0x64 + 0x2C, copied), NULL when the kind is not smooth. 00568224's single rigid
 * matrix (the cull bone) is kind 0 with nb 1. Out receives 12 floats per matrix, the register layout (3 per bone).
 * Returns the number of matrices written (1 .. INTERP_PALETTE_MAX), or
 *   INTERP_PAL_REFUSED    nb < 1 or > INTERP_PALETTE_MAX (the game caps at 20; a capture never records more), a
 *                         palette bone >= nbones (the game reads past the array: nothing to rebuild), nbones < 1,
 *                         a NULL pointer, or a smooth kind without inv_bind;
 *   INTERP_PAL_NONFINITE  some output float is NaN / inf or above the 1e12 range (the INTERP_CUT_NONFINITE policy):
 *                         a finite, in-range interpolated skeleton can still give an overflowing product with a
 *                         large inverse bind, so the caller must not show this palette.
 * On either failure out is not written (the palette is built in a local buffer and copied only when valid). */
#define INTERP_PALETTE_MAX   20
#define INTERP_PAL_REFUSED   (-1)
#define INTERP_PAL_NONFINITE (-2)
int interp_skin_palette(int kind, int nb, const uint16_t *bones, const float *inv_bind, const float *w, int nbones,
                        float *out);

/* ---- world-recovered fragment lights (§6.2.5) ----
 * v0 / v1 = the orthonormal producing ViewMtx of prev / curr, pv0 / pv1 the captured view-space
 * values, view_a = the pass's interpolated view at alpha (interp_view). The value is taken to world
 * space by V_prod^-1 (position R^T (p - t), direction -R^T d), lerped (position) or slerped
 * (direction / spot direction, magnitude lerped, INTERP_CUT_ANTIPODAL below INTERP_ANTIPODAL_DOT) in
 * world space, and taken back by view_a. A non-orthonormal producing view is INTERP_CUT_SHEAR, a zero
 * direction INTERP_CUT_DEGENERATE. A position whose world-space endpoints lie more than INTERP_RIGID_MAX_DIST
 * apart is INTERP_CUT_TELEPORT (a jump, not motion: plan E6); directions have no distance guard (they are
 * bounded; INTERP_CUT_ANTIPODAL guards them). INTERP_SAME needs v0 == v1 == view_a and pv0 == pv1 (bit-identical);
 * alpha 0 / 1 return pv0 / pv1 exactly only when view_a is v0 / v1, otherwise the value still goes
 * through world space into view_a. */
InterpResult interp_light_pos(const float v0[12], const float pv0[3], const float v1[12], const float pv1[3],
                              const float view_a[12], float alpha, float out[3]);
InterpResult interp_light_dir(const float v0[12], const float dv0[3], const float v1[12], const float dv1[3],
                              const float view_a[12], float alpha, float out[3]);

/* ---- UV texture matrix (§6.2.6) ----
 * TexMtx rows 0 / 1 produce s / t; their translations m[3] / m[7] interpolate across the wrap
 * (d = b - a; d -= round-half-away(d), i.e. roundf) only when that axis wraps Repeat (PICA wrap mode 2). A translation
 * change on a non-Repeat axis (clamp, border, mirrored repeat) is INTERP_CUT_UV_WRAP. Every other
 * element lerps linearly. prev / curr / out are 3-row (12-float) buffers: TexMtx2 has only two rows
 * (c17..c18, and c19 is the independently owned TexTran), so the caller pads it into a 12-float temp and
 * never passes a contiguous register pointer. The Repeat wrap fits only the UV-attribute paths; projective
 * texgen (m[3] divided by q) and TexTran need their own handling in the runtime wiring. */
#define INTERP_WRAP_REPEAT 2
InterpResult interp_texmtx(const float prev[12], const float curr[12], int wrap_s, int wrap_t, float alpha,
                           float out[12]);

#endif
