/* Frame interpolation, Phase 0 (docs/specs/SPEC-frame-interpolation.md §5, §8.2): resolved capture of a
 * canonical submission, a complete replay sandbox and lock-free invalidation.
 *
 * Capture. Between interp_submission_begin() and interp_submission_seal() (GL thread) the renderer
 * (render.c, render/h3d.c) reports what it executes:
 *   - every leaf ROp it runs (render_exec_op, including the decoded / live-translated ops ext_call()
 *     of render/h3d.c emits), packed by op_len() into a grow-only byte arena (provenance for Phase 1);
 *   - the logical entry state of the submission (targets, viewport / scissor, fragment state, texture
 *     units, combiner, program / variant, vertex-shader registers, fog, fragment lighting);
 *   - every draw as a NORMALIZED RESOLVED PACKET (InterpDraw): after the 0x80 index-address repair and
 *     the vmin / vmax scan, with the resolved attribute layout and constants, the effective index type /
 *     count / base vertex, the compiled Program, the resolved texture objects and sampler state, and
 *     byte offsets into vertex / index staging that is uploaded ONCE, at seal, into a frame-owned GL
 *     VBO / IBO (replay draws through a replay-owned VAO and never re-enters the stream uploads of draw_setup);
 *   - every render-target write (draws, fills, render_transfer, render_block_copy) as a node of a
 *     VERSIONED pass dependency graph: (surface, version) reads and writes with load / clear semantics.
 *
 * The capture never changes what the canonical frame renders: a seed snapshot taken in the middle of it puts the
 * physical GL state (every unit's bindings, framebuffers, VAO, program, masks, scissor, fixed-function state) and the
 * renderer's shadows back exactly. Canonical always operates on the same GL objects with and without a capture: a
 * texture is uploaded / replaced in its own object (never copied or replaced by a capture-side one). A GL error while
 * a capture window is open (render_cap_entry .. render_cap_end) fails it (INTERP_FB_GL_ERROR) whoever drains it:
 * every glGetError of the port goes through gl_err_take / gl_err_drain (platform/gl.h, grep-enforced by
 * tools/run_host_tests.sh), which record any error into a sticky per-window flag, and the seal drains what is still
 * pending. Errors pending at begin are not discarded (taken inside the window: the capture fails, conservatively);
 * a non-error failure signal (glUnmapBuffer GL_FALSE) is recorded the same way (gl_fault_note).
 *
 * Seal computes the exact dependency closure of the selected top-screen output (the last transfer or
 * copy into the top display buffer): nodes outside it (bottom-screen passes, unused captures) are
 * pruned; a needed attachment version from BEFORE the capture must have been seeded (a GPU snapshot
 * taken at its first touch) or the frame is ineligible and the caller shows the canonical frame.
 *
 * Replay (interp_replay_frame, GL thread). Runs the kept nodes into REPLAY TWINS of every attachment
 * (explicit and inherited R.cur_c / R.cur_d alike: live game colour / depth-stencil surfaces are never
 * bound writable), with dedicated fog / fragment-lighting LUT textures (R.replay_fog_tex,
 * S.replay_tex), into R.replay_disp[0] and a dedicated replay_screen[0] presentation target: the
 * canonical display images, screens and shared LUT textures stay untouched. Strictly no upload or
 * validation of canonical resources while R.replaying; a missing or invalidated resource aborts the
 * WHOLE frame (never a single dropped draw). Replay never writes state of an object canonical also uses: sampler state
 * goes into replay-owned sampler objects (glBindSampler on units 0-3, unbound again at the end), texture-only state
 * (BASE / MAX_LEVEL) is only read. render_replay_end() restores the exact logical state and the physical GL state
 * render_replay_begin() saved (what canonical commands inherit without re-applying it: a cube draw's 2D binding, an
 * enabled cube unit without a texture, sampler bindings, masks), and invalidates every GL shadow cache; R.vbo_off /
 * R.ibo_off, R.st, deferred fills and trace accumulators are never touched by replay.
 *
 * Invalidation is lock-free: loaders and background hooks only bump atomic generations
 * (interp_notify_inval / interp_notify_cfg_change). They never take the render lock, never enter replay
 * and never delete GL objects. A texture a retained (or building) frame samples that canonical re-uploads / replaces
 * (tex_upload / tp_drain, always in its own object) makes that frame ineligible first (interp_texture_mutated,
 * INTERP_FB_TEX_MUTATED). The retirement queue only ever holds replay-owned objects (twins, replay FBOs / buffers),
 * deleted on the GL thread when unreferenced and past the fence of the last replay that could have used them; canonical
 * deletions (display images) go through render.c's own queue at render_frame_end. Only mutations a retained frame
 * cannot be insulated from bump the invalidation generation: ordinary in-submission DMAs / texture
 * writes do not (texture writes mark the frames sampling them, vertex / index / LUT bytes are captured immutably), an H3D forget /
 * blob change only when it really overlapped / changed an entry, a fog key only when its bytes changed.
 * A producer bumps INSIDE its own mutex, before publishing the mutation (release before unlock), and
 * replay re-checks both generations after the scan-out: a reader can never observe new data under an
 * old generation and still publish.
 *
 * Phase 0 replays the current frame exactly (the sandbox-leak gate): alpha 1, or an alpha in (0, 1) admitted with the
 * previous frame or snapped (InterpAdmit). The real game's producer is wired through sdk/gfx.c (see "producer wiring"
 * below), where only debug probes replay (and, with ALBW_INTERP_ALPHA, the debug present). Phase 1 adds the
 * submission-scoped interpolation (the model scope below is its first scope; every other value still replays verbatim),
 * Phase 2 the display scheduling (plat_end_frame integration: frame_rate 120, interp_subframes_enable below).
 *
 * Phase 1 scopes (SPEC 6.1, 6.2). A paired replay (never an alpha 1 or snapped one) builds, for its two frames, what
 * each scope knows about them - lazily, once per frame, at the first paired replay that needs it - pairs them once per
 * pair and evaluates them at the replay's alpha; each kept draw then gets one InterpPatch (register spans, later also
 * fragment-light overrides) applied by render_replay_draw before the uniform upload. Tag-claimed scopes read the
 * ownership walk over the frame's captured ops in stream order: a pre-write tag claims the registers the very next op, a
 * ROP_VS_FLOAT, writes; a post-write tag (H3D_TAG_POST) the ones the ROP_VS_FLOAT ops right before it wrote - the latest
 * writer of each, among the last 8 float writes with no other op or record in between (a top-level command range's
 * boundary ends that run too; nested CALLs and decoded blobs record no boundary, so the walk cannot tell a callee's
 * writes from its caller's: the producer must record a post-write tag in the same command list as its writes) - else the
 * tag is an orphan; any other float write ends the claim of each register it writes. Per draw a scope takes its latest
 * claim when the claim is intact, the draw runs the scope's program, and the draw's captured registers there equal the
 * claimed writes bit for bit (else "stale": a writer the op stream does not show). No pose data is copied: values are
 * read from the frame's own captured ops and blocks.
 *
 * Model scope (Wave 2D; SPEC 6.1.2, 6.2.3), the first scope. sdk/h3d.c records an H3D_INTERP_TAG op (render/h3d.h: a
 * static identity, matrix owner + resource + register, 2 command words) right before each world-matrix write of an
 * unskinned model (00170558, 00387E58, 002C3870; not 00171510's wall strip, which writes through h3d_rec_matrix34
 * untagged and so replays the current frame, SPEC 6.2.7), only while interp_tags_wanted(). The claim covers the draws
 * after it, also across 00170558's skip of a repeated model, and only RPROG_H3D_DEFAULT draws (an effects particle block
 * overlaps UnivReg). Per frame each (model, register) key keeps the distinct matrices its draws had. A paired replay
 * matches the current frame's key with the previous frame's (model, register) and pairs their matrices: bit-identical
 * ones with each other, then the one matrix left on each side, if exactly one is (a single matrix per frame, the usual
 * case, always pairs so). Several left on each side cannot be told apart (the order of first appearance can change between
 * frames) and snap. A paired matrix gives the model's draws interp_rigid(previous, current, alpha) in its registers;
 * everything else of the draw is the current frame's. A mismatch never blends: the draw shows the current matrix and the
 * reason is counted (InterpModelResult: no such key before, a different matrix count, an identity naming another
 * resource, interp_rigid's guards, several unpaired matrices). Known limits: the identity has no lifetime generation (an
 * address reused between two frames by an object of the same resource pairs with the old one; interp_rigid's teleport
 * guard catches only a jump), and with the op pool full (render.c POOL_MAX live ops, where the renderer already drops
 * ops with a warning) a tag (model or palette) can take the slot the canonical op after it would have had.
 *
 * Camera, NormMtx, effects and light scopes (Wave 2E; SPEC 6.1.1, 6.1.4, 6.2.2, 6.2.5). No tag and no game-side change:
 * they read what every kept draw already captured, its registers (VSF block) and fragment-lighting snapshot (FL block).
 *   Camera instances. An RPROG_H3D_DEFAULT draw's camera is c86..c92 (ProjMtx, ViewMtx). Per colour target (its surface
 *   identity without the renderer's object), each distinct camera value bit for bit is an instance; its ordinal is the
 *   order of first appearance on the target. The main instance is ordinal 0 on the target with the most kept H3D draws.
 *   A paired replay pairs the targets of the two frames, and on a target with as many instances in both the instances
 *   by ordinal (another count snaps the whole target: INTERP_CAM_COUNT_CHANGED; a target new in the current frame:
 *   INTERP_CAM_NO_PREV). A pair is cut by interp_view_cut (with both projections; held for the pair; a still view's
 *   projection change is judged on its own, so a view the cut rejects first cannot hide it). A paired, uncut,
 *   changed instance's draws take interp_view(previous, current, alpha) in c90..c92. Its projection (c86..c89; the
 *   game eases tan_half_fovy and the lens shift offset_y over many ticks: the wall-merge camera) takes
 *   interp_proj(previous, current, alpha) when it changed and the pair is uncut, a still view's (SAME) too; with
 *   ALBW_INTERP_PROJ=0 it stays the current one (counted when it differs either way). An effects draw matched to the
 *   instance takes the same projection. A cut of the main instance is a shot change: the whole replay is the current frame
 *   (no patch at all, model scope included); any other instance's cut only keeps its own draws' camera.
 *   NormMtx (c3..c5): the rotation rows of a camera's view (within 1e-4; a NaN never matches): the draw's own camera,
 *   else another instance (own target, main target, then the rest, in ordinal order; several that interpolate
 *   differently, or more than 8, are ambiguous). The matched camera's interpolated rotation replaces them (the whole
 *   rows when they were its view bit for bit, else the rotation with the translation column kept); otherwise the current
 *   NormMtx (counted) - also when the draw's own camera is cut or unpaired (its pass is drawn as the current frame).
 *   Effects draws (RPROG_EFT, passes 0 / 1 copy the preceding layer's camera, 003EF0F8): a draw whose c86..c92 equal an
 *   instance of its target bit for bit takes that instance's interpolated view; its eye c85 (camera 0's eye, also in
 *   pass 1) moves by the eye delta of the instance whose current eye it is (within 1e-4), unless the instance it copied
 *   is cut or unpaired. Others stay verbatim (the fixed UI camera of passes 2 / 3).
 *   Fragment lights (D6, render-side). A lit H3D draw's pass is its camera instance; a light value is the tuple
 *   (directional, position, spot direction) of an active slot's light id, and its ordinal the order of first appearance
 *   of that value in the (pass, id) group. Values pair by (paired pass, id, ordinal) when both groups have as many values.
 *   A paired, changed value is taken to world space by its pass's view in each frame and back by the replay's view
 *   (interp_light_pos / _dir; the spot direction always); a bit-identical one stays (it is fixed in view space: camera
 *   attached or stale). An unpaired value (another count, a pass not paired, point vs directional) that appears in the
 *   previous pass's group unchanged stays too; any other, and a pair the light math cuts (a world-space jump), holds its
 *   current world position under the replay's view (world-hold: never a view-space value riding the interpolated
 *   camera; so does a vector zero at either end, the other one interpolating). The producing view is approximated by
 *   the pass's view (exact for layer 0, counted otherwise).
 *   Two scopes that would patch the same registers of a draw refuse the replay (INTERP_FB_PATCH): never a partial patch.
 * Snapped reasons are counted in InterpPerf (cam, nrm, eft, light; ALBW_INTERP_PERF "camera scope" lines).
 * Host side: /native/render/ is outside save states (tools/gen_ssmap.py). */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "render.h"

/* ------------------------------------------------------------------ status */

typedef enum {
    INTERP_FB_NONE = 0,         /* replayed */
    INTERP_FB_DISABLED,         /* interpolation off (ALBW_INTERP=1 / interp_set_enabled) */
    INTERP_FB_NO_FRAME,         /* no sealed frame */
    INTERP_FB_ALPHA,            /* alpha refused: not finite, or outside (0, 1] */
    INTERP_FB_CFG_GEN,          /* render configuration changed since the capture (scale, widescreen, display, state load) */
    INTERP_FB_INVAL_GEN,        /* loader / memory invalidation since the capture began */
    INTERP_FB_NO_OUTPUT,        /* no transfer / copy into the top display buffer */
    INTERP_FB_UNCAPTURED_DEP,   /* the top output needs an attachment version from before the capture (not seeded) */
    INTERP_FB_UNCAPTURED_DRAW,  /* a draw the capture could not resolve (debug probes, extension draw without layout) */
    INTERP_FB_OVERFLOW,         /* capture arena / staging limit */
    INTERP_FB_MISSING_RESOURCE, /* a retained program / texture / twin is gone, or replay tried to upload / validate */
    INTERP_FB_REENTRANT,        /* replay requested while capturing or replaying */
    INTERP_FB_NO_GL,            /* renderer not ready */
    INTERP_FB_GL_ERROR,         /* a GL error (or other GL failure signal) inside the captured submission */
    INTERP_FB_TEX_MUTATED,      /* the canonical renderer changed (in place) a texture object the frame samples */
    INTERP_FB_PATCH,            /* render_replay_draw refused a Phase 1 patch (a malformed span or fragment-light
                                   override: an interp.c bug, never a partial patch) */
    INTERP_FB_COUNT
} InterpFallback;

typedef enum { INTERP_CANONICAL = 0, INTERP_REPLAYED = 1 } InterpStatus;

const char *interp_fallback_name(InterpFallback why);

/* Alpha admission of a replay (interp_replay_frame). alpha == 1 replays the current frame alone (IDENTITY). An alpha in
   (0, 1) blends the previous sealed frame towards the current one, so it needs both: the previous frame sealed and
   eligible (or eligible at its seal and demoted since only by an in-place texture write, INTERP_FB_TEX_MUTATED with
   its capture not failed: pairing takes no texture from it, InterpPerf.paired_prev_tex), the current one's submission id exactly the previous id + 1, the same render_cfg_gen at both captures, and
   both frames passing the generation check now. Otherwise the replay SNAPS: it shows the current frame exactly as at
   alpha 1 and counts the reason (never a silent fallback). A PAIRED replay interpolates the Phase 1 scopes (model,
   camera, NormMtx, effects camera, fragment lights: see the top of this file); every other value of it is the current
   frame's, so where no scope interpolates anything its output equals the alpha 1 output. */
typedef enum {
    INTERP_ADMIT_IDENTITY = 0,           /* alpha == 1: the current frame alone */
    INTERP_ADMIT_PAIRED,                 /* alpha < 1: previous + current admitted */
    INTERP_ADMIT_SNAP_NO_PREV,           /* snapped: no sealed previous frame */
    INTERP_ADMIT_SNAP_PREV_INELIGIBLE,   /* snapped: the previous frame is not eligible for replay */
    INTERP_ADMIT_SNAP_ID_GAP,            /* snapped: submission id is not the previous id + 1 (a canonical display kick
                                            in between that was not sealed; aborted utility kicks take no id) */
    INTERP_ADMIT_SNAP_CFG_GEN,           /* snapped: the two frames were captured under different render_cfg_gen */
    INTERP_ADMIT_SNAP_PREV_GENS,         /* snapped: the previous frame fails the generation check (invalidated since) */
    INTERP_ADMIT_COUNT
} InterpAdmit;
const char *interp_admit_name(InterpAdmit a);
/* the admission of the last interp_replay_frame that returned INTERP_REPLAYED */
InterpAdmit interp_last_admit(void);

/* Model scope (Phase 1, see the top of this file): what a paired replay did with one model-scope draw */
typedef enum {
    INTERP_MODEL_LERPED = 0,       /* interpolated: interp_rigid(previous, current, alpha) */
    INTERP_MODEL_SAME,             /* the two matrices are bit-identical: the current one (nothing to patch) */
    INTERP_MODEL_SNAP_UNMATCHED,   /* snapped: the previous frame has no such (model, register) */
    INTERP_MODEL_SNAP_COUNT,       /* snapped: the model has a different number of distinct matrices in the two frames */
    INTERP_MODEL_SNAP_COLLISION,   /* snapped: the identity names another resource (an address reused between the frames
                                      by an object of another resource,
                                      or two resources under one (model, register) in one frame) */
    INTERP_MODEL_SNAP_CUT,         /* snapped: interp_rigid's guards (teleport, scale jump, handedness, shear, degenerate,
                                      non-finite) */
    INTERP_MODEL_SNAP_AMBIGUOUS,   /* snapped: one of several matrices of the model in both frames that pair neither
                                      bit for bit nor as the only one left (which is which is unknown) */
    INTERP_MODEL_COUNT
} InterpModelResult;
const char *interp_model_result_name(InterpModelResult r);
/* any thread: 1 when sdk/h3d.c records model tags (ALBW_INTERP=1, or interp_set_enabled). Off, the command stream is
   exactly what it is without frame interpolation */
int interp_tags_wanted(void);

/* Skinned-palette scope (Wave 2F.2; SPEC 6.1 item 3, 6.2.4), capture side. sdk/h3d.c records a post-write palette tag
 * (render/h3d.h H3D_TAG_PALETTE) right after each bone-palette write of 005683D0 / 00568224, only while
 * interp_skin_tags_wanted(). When the kick executes the tag inside a capture (and interp_skin_wanted()), render/h3d.c
 * range-checks the skeleton, model, mesh, sub-mesh and inverse binds against the COMMITTED heap / device memory and hands
 * them to interp_skin_capture: the skeleton is snapshotted by value once per submission (parents, bone records, world
 * matrices, the model's world matrix) and the tag gets a palette record (bones, kind, the inverse binds it multiplied,
 * the arena offset of its tag op). Both live in a per-frame skin store beside the frame arena, with its own budget
 * (INTERP_SKIN_MAX_*: a capture past it keeps a fixed-size refused record, the skeleton snaps later, never the frame).
 * A skeleton named by two models (or two ResModels) in one submission is flagged INTERP_SKEL_MODEL_MULTI (no virtual root
 * at either end of a pair) / INTERP_SKEL_RES_MULTI, whichever tag came first. ALBW_INTERP_SKIN=0 is the kill switch:
 * no palette tag is recorded (the command stream is exactly 2E's), nothing is captured and nothing is patched. The walk,
 * the pairing and the patch are below (InterpSkinResult). */
/* any thread: interp_tags_wanted() and not ALBW_INTERP_SKIN=0 (sdk/h3d.c's palette tags) */
int interp_skin_tags_wanted(void);
/* GL thread: interpolation on and not ALBW_INTERP_SKIN=0 (palette tags captured) */
int interp_skin_wanted(void);
typedef enum {
    INTERP_PALCAP_OK = 0,
    INTERP_PALCAP_BOUNDS,      /* a pointer / size / mode outside readable game memory or its limits, a sub-mesh index past
                                  the mesh's count, a non-finite inverse bind (or a malformed tag) */
    INTERP_PALCAP_BONE_RANGE,  /* a palette bone >= the skeleton's bone count (the game reads past the array) */
    INTERP_PALCAP_KIND,        /* the tag's kind / matrix count disagrees with the sub-mesh */
    INTERP_PALCAP_BUDGET,      /* the skin store's budget (skeletons / bytes): no snapshot or no payload */
    INTERP_PALCAP_COUNT
} InterpPalCap;
const char *interp_palcap_name(InterpPalCap s);
#define INTERP_SKIN_MAX_SKELS 512u          /* skeletons snapshotted per submission */
#define INTERP_SKIN_MAX_BYTES (4u << 20)    /* skin payload per submission (and at most ALBW_INTERP_ARENA_MB / 8) */
#define INTERP_SKIN_MAX_RECS 4096u          /* palette records per submission (past it: pal_budget_dropped, no record) */
#define INTERP_SKIN_MAX_BONES 1024          /* a skeleton's bone count (more: INTERP_PALCAP_BOUNDS) */
#define INTERP_SKEL_MODEL_MULTI 1u          /* snapshot flags */
#define INTERP_SKEL_RES_MULTI 2u
/* Skinned-palette scope, walk and pairing (2F.2 S3). The ownership walk gives each palette tag the registers its palette
 * ops just wrote (a post-write claim of 3 nb registers, linked to its palette record by the tag's arena offset) and
 * checks that rebuilding the palette from the record and its skeleton's snapshot (interp_skin_palette) gives exactly the
 * claimed floats. An RPROG_H3D_DEFAULT draw takes the active palette claim when every register of it is still the
 * claim's and its captured registers there equal the claimed writes (else "stale"). A skeleton is invalid for the frame
 * (all its draws then show the current palette) on any of its records' capture refusals (bounds, budget, kind; a bone
 * range refusal of a single-entry record only keeps that record's draws current), a validation mismatch, a draw that
 * reads registers of the active claim without taking it (stale, or the claim partly overwritten before or after another
 * draw took it; a skinned draw reads c25..c84, an unskinned one c25..c27 only, so an unskinned draw whose c25..c27
 * another write replaced - an unskinned model's matrix, the wall strip - is not the skeleton's), or a draw
 * that reads its palette registers as vertex lights too (b12, a variant that runs vertex_lights: c[85 - 6 n .. 84] with
 * n = min(i0.x, 7) + 1 lights; render.c never uploads i0, so i0.x is 0 and the range is c79..c84). A paired replay
 * pairs each skeleton with a claimed draw with the previous frame's skeleton at the same address that the previous
 * picture drew (equal bone count, mode, parents, ResModel or both several sharing one, model when both are known and
 * single) and prepares the pair once
 * (interp_skel_prepare_ex): the result per skeleton is InterpSkinResult.
 * Per paired replay (2F.2 S4) each LERPED skeleton is evaluated at alpha (interp_skel_eval_ex) and every palette record of
 * it is rebuilt from the in-between skeleton (interp_skin_palette, finite and in range) BEFORE any draw is patched: one
 * failure snaps the whole skeleton for that replay (INTERP_SKIN_SNAP_EVAL_NONFINITE). A draw of a record of a lerped
 * skeleton gets its palette as one more InterpPatch span over c[start .. start + 3 nb - 1] (patch key entry: the record),
 * every other palette draw is the current frame's (verbatim). A main-camera cut (E13) patches nothing. With
 * ALBW_INTERP_VERIFY=1 each paired replay also rebuilds, from the alpha 0 evaluation, every drawn current record that has
 * a drawn twin (same mesh, sub-mesh / bone, path, start register) in the previous frame's skeleton and compares it bit
 * for bit with the floats the previous frame really drew there (a twin of another kind or matrix count fails). At alpha 0
 * interp_skel_eval_ex is a copy of the previous skeleton and the twin is looked up in that same skeleton, so this checks
 * the snapshots against what was drawn and the static bones / inverse binds / kind across frames - an alpha 0 record
 * consistency check. It does not check which previous skeleton the pairing chose (an address reused by another instance
 * of the same mesh passes) nor the interpolation (interp_sandbox_test and the screenshots check that).
 * Counted InterpProducerStats.skin_checked / skin_failed: any failure makes the verify verdict FAIL. */
typedef enum {
    INTERP_SKIN_LERPED = 0,          /* paired and prepared: interpolates */
    INTERP_SKIN_SAME,                /* paired, bit-identical: the current palette (nothing to patch) */
    INTERP_SKIN_SNAP_NO_PREV,        /* no skeleton at that address in the previous frame, or none of it drawn there */
    INTERP_SKIN_SNAP_PREV_INVALID,   /* the previous frame's skeleton failed its own walk (what it showed is not its
                                        snapshot) */
    INTERP_SKIN_SNAP_IDENTITY,       /* the address names another skeleton (bone count, mode, parents, ResModel(s),
                                        model) */
    INTERP_SKIN_SNAP_BOUNDS,         /* a record refused at capture: bounds (or a canonical palette out of range) */
    INTERP_SKIN_SNAP_BUDGET,         /* ... the skin store's budget (or a tag with no record) */
    INTERP_SKIN_SNAP_KIND,           /* ... the tag disagrees with the sub-mesh */
    INTERP_SKIN_SNAP_MISMATCH,       /* the claimed floats differ from the snapshot's palette, the tag found no write, or
                                        a draw reads the palette's registers changed by a writer the stream does not show */
    INTERP_SKIN_SNAP_OVERWRITTEN,    /* a draw reads what is left of a partly overwritten palette */
    INTERP_SKIN_SNAP_VERTL,          /* a draw reads palette registers as vertex lights too */
    INTERP_SKIN_SNAP_BONE_RANGE,     /* a bone >= the bone count in a record of more than one entry */
    INTERP_SKIN_SNAP_CUT,            /* interp_skel_prepare_ex's guards (InterpPerf.skin_cut_bits) */
    INTERP_SKIN_SNAP_EVAL_NONFINITE, /* an in-between skeleton or palette left the range (per replay, 2F.2 S4) */
    INTERP_SKIN_COUNT
} InterpSkinResult;
const char *interp_skin_result_name(InterpSkinResult r);
#define INTERP_SKIN_CUT_BITS 18      /* InterpResult bit positions 0 .. 17 (INTERP_SAME .. INTERP_CUT_DEGENERATE_SSC) */

/* Camera scope (Phase 1, Wave 2E; see the top of this file): what a paired replay did with one camera instance */
typedef enum {
    INTERP_CAM_LERPED = 0,      /* paired and interpolated: interp_view(previous, current, alpha) */
    INTERP_CAM_SAME,            /* paired, the two views bit-identical: the current one (nothing to patch; a projection
                                   that cut under the still view is INTERP_CAM_CUT_PROJ) */
    INTERP_CAM_NO_PREV,         /* its target has no camera in the previous frame: the current view */
    INTERP_CAM_COUNT_CHANGED,   /* its target has a different number of cameras in the two frames: the current view */
    INTERP_CAM_CUT_TELEPORT,    /* paired, cut by interp_view_cut (the eye moved more than INTERP_CAM_MAX_EYE_DIST) */
    INTERP_CAM_CUT_TURN,        /* ... the forward axes turned below INTERP_CAM_MIN_FWD_DOT */
    INTERP_CAM_CUT_PROJ,        /* ... the projection flipped type or its focal length jumped */
    INTERP_CAM_CUT_SHEAR,       /* ... a view that is not a proper rotation */
    INTERP_CAM_CUT_NONFINITE,   /* ... out-of-range values (also a mid-alpha result that left the range) */
    INTERP_CAM_RESULTS
} InterpCamResult;
const char *interp_cam_result_name(InterpCamResult r);
/* NormMtx (c3..c5) of an H3D draw, classified against the frame's camera views (rotation rows within 1e-4) */
typedef enum {
    INTERP_NRM_OWN = 0,         /* its own camera's view (bit for bit, or near: the rotation rows only) */
    INTERP_NRM_NEAR,            /* ... of them, not bit for bit (the rotation is patched, the translation column kept) */
    INTERP_NRM_OTHER,           /* another camera's view (002FF5D0: the main camera under a render-texture view) */
    INTERP_NRM_OTHER_CUT,       /* ... whose camera, or the draw's own one, is not interpolated (cut, unpaired): the
                                   current NormMtx */
    INTERP_NRM_AMBIGUOUS,       /* several cameras match and interpolate differently, or more than 8 match: the current
                                   NormMtx */
    INTERP_NRM_UNMATCHED,       /* no camera: the current NormMtx */
    INTERP_NRM_UNMATCHED_AFTER_NONH3D,   /* ... a value another program's draw left there (effects / font c3..c5) */
    INTERP_NRM_COUNT
} InterpNrmResult;
const char *interp_nrm_result_name(InterpNrmResult r);
/* an effects (RPROG_EFT) draw's camera, c85..c92 (eye, projection, view) */
typedef enum {
    INTERP_EFT_MATCHED = 0,     /* its projection + view equal a camera's of its target bit for bit: that camera */
    INTERP_EFT_UNMATCHED,       /* none: verbatim */
    INTERP_EFT_STATIC,          /* ... none, the same camera value as an effects draw of its target had before (UI) */
    INTERP_EFT_EYE_UNMATCHED,   /* matched, but no camera of its target has its eye c85 (within 1e-4): c85 verbatim */
    INTERP_EFT_COUNT
} InterpEftResult;
const char *interp_eft_result_name(InterpEftResult r);
/* a fragment light value (light id of a camera pass, D6) in a paired replay */
typedef enum {
    INTERP_LIGHT_PAIRED = 0,          /* paired by (pass, light id, ordinal), changed: interpolated in world space */
    INTERP_LIGHT_VERBATIM_SAME,       /* paired, bit-identical: the current value (camera-attached / stale in view space) */
    INTERP_LIGHT_UNPAIRED_SAMEVAL,    /* not paired, the same value in the previous pass's list: the current value */
    INTERP_LIGHT_HOLD_NOPASS,         /* world-hold (the current world position under the replay's view): its camera
                                         is not paired, or cut (the current value then) */
    INTERP_LIGHT_HOLD_COUNT,          /* ... the (pass, light id) group has another number of values in the two frames */
    INTERP_LIGHT_HOLD_DIRFLAG,        /* ... point vs directional differs */
    INTERP_LIGHT_HOLD_TELEPORT,       /* ... the interpolation cut: a world-space jump (interp_light_pos) */
    INTERP_LIGHT_HOLD_ANTIPODAL,      /* ... opposite directions */
    INTERP_LIGHT_HOLD_SHEAR,          /* ... a producing view that is not a rotation */
    INTERP_LIGHT_HOLD_NONFINITE,      /* ... out-of-range values */
    INTERP_LIGHT_KEEP_DEGENERATE,     /* a direction / spot vector zero at either end: its current value, held in world
                                         space (a zero current one stays as it is); the other vector interpolates */
    INTERP_LIGHT_COUNT
} InterpLightResult;
const char *interp_light_result_name(InterpLightResult r);
#define INTERP_CAM_HIST 200   /* camera motion histograms (InterpPerf.cam_de / cam_dth): bins of INTERP_CAM_DE_BIN
                                 units / INTERP_CAM_DTH_BIN degrees, the last one open-ended */
#define INTERP_CAM_DE_BIN 0.02f
#define INTERP_CAM_DTH_BIN 0.25f

/* ------------------------------------------------------------------ lifecycle (GL thread) */

/* ALBW_INTERP=1 at first use; off by default (then every hook is one predictable branch) */
void interp_set_enabled(int on);
int interp_enabled(void);

/* open a canonical submission (a complete frame of the proven frame producer; keepalive presents and
 * utility kicks are not submissions). An unsealed previous one is aborted. */
void interp_submission_begin(uint32_t submission_id);
/* close it: `top_display` = the top screen's display buffer (nngx DisplaybufferStorage address) it was
 * transferred into. Computes the closure, uploads the staging (a failed upload makes the frame
 * ineligible: INTERP_FB_MISSING_RESOURCE), rotates prev / curr. Returns 1 if the sealed frame is
 * eligible for replay. */
int interp_submission_seal(uintptr_t top_display);
void interp_submission_abort(void);

/* Replay the current frame at `alpha` into the sandbox and scan its top screen out into
 * replay_screen[0] (out_w x out_h; 0: no scan-out). INTERP_CANONICAL: show the canonical frame
 * (`why`). alpha must be finite and in (0, 1] (else INTERP_FB_ALPHA); below 1 it is admitted or
 * snapped (InterpAdmit, interp_last_admit). Both generations are checked again after the scan-out (a
 * bump while the replay ran discards its output); a fence after the replay's commands covers every
 * object it sampled - the previous frame's too when the replay paired it (deferred retirement). */
InterpStatus interp_replay_frame(float alpha, int out_w, int out_h, InterpFallback *why);
/* replay_screen[0]'s texture after INTERP_REPLAYED (0 after a fallback) */
unsigned interp_replay_output_tex(void);

/* GL thread, once per host frame (render_frame_end): fence polling, deferred retirement,
 * ALBW_INTERP_PERF report */
void interp_frame_maintenance(void);
/* GL thread: drop every captured frame (their retained resources go to the retirement queue) */
void interp_reset(void);

/* ------------------------------------------------------------------ invalidation (any thread, lock-free) */

/* loader / memory invalidation: h3d_forget_range, h3d_register_file_body (through h3d_forget_range and
 * h3d_blob_set), h3d_blob_set / _drop / _set_texaddr, render_mem_written, render_display_unregister,
 * fog / fragment-lighting LUT registration. One sequentially consistent atomic add, made inside the producer's own
 * critical section (before the mutation is released to readers); never locks, never touches GL. */
void interp_notify_inval(void);
/* render configuration: resize / scale / widescreen / zoom / state load / pause / display change */
void interp_notify_cfg_change(void);
uint32_t interp_inval_gen(void);   /* acquire loads */
uint32_t interp_cfg_gen(void);     /* "render_cfg_gen" of the spec */

/* ------------------------------------------------------------------ retained GL resources (GL thread) */

/* 1 when a building or retained frame references GL texture `tex` */
int interp_active_texture_referenced(unsigned tex);
/* the renderer is about to change canonical texture `tex`'s storage in place (tex_upload, tp_drain): every frame that
 * samples it becomes ineligible (INTERP_FB_TEX_MUTATED). Canonical texture objects are never replaced or retired on
 * behalf of a frame: the canonical renderer runs on exactly the same GL objects with and without capture. */
void interp_texture_mutated(unsigned tex);
/* Deferred deletion (any thread: a short mutex-protected append, no GL call, never blocks on the GPU).
 * Each entry waits for a point on a fence timeline: the first fence created after its retirement
 * (covering every command issued before it), raised to the fence after each replay while a retained
 * frame still names it (the last replay that could have sampled it). The GL thread deletes it once
 * it is unreferenced and that fence signalled. Without glFenceSync on a live context a fence point
 * completes after INTERP_NULL_FENCE_GRACE maintenance calls (never instantly); with no current GL
 * context (shutdown) at once. */
#define INTERP_NULL_FENCE_GRACE 3
void interp_retire_texture(unsigned tex);
void interp_retire_buffer(unsigned buf);
void interp_retire_vao(unsigned vao);
void interp_retire_fbo(unsigned fbo);
size_t interp_retire_pending(void);

/* ------------------------------------------------------------------ telemetry (ALBW_INTERP_PERF=1) */

/* percentile series (a bounded ring of the last INTERP_PERF_RING samples each) */
enum {
    INTERP_PCT_SUBMIT = 0,     /* CPU begin .. seal */
    INTERP_PCT_SEAL,           /* CPU closure + staging upload */
    INTERP_PCT_REPLAY,         /* CPU interp_replay_frame */
    INTERP_PCT_GPU,            /* GL_TIME_ELAPSED of a replay */
    INTERP_PCT_PRESENT,        /* Phase 2: presentation delta (interp_perf_note_present) */
    INTERP_PCT_GUEST_DELAY,    /* Phase 2: guest-tick delay of a presented frame */
    INTERP_PCT_WALK,           /* Phase 1: a frame's scope build (the ownership walk), at its first paired replay */
    INTERP_PCT_SCOPE,          /* Phase 1: a paired replay's scope pairing + evaluation */
    INTERP_PCT_SKIN,           /* Phase 1: ... of which the palette scope's (pairing, evaluation, palettes; 2F.2) */
    INTERP_PCT_COUNT
};
#define INTERP_PERF_RING 512

typedef struct {
    uint64_t submissions, sealed, eligible, aborted;
    uint64_t replays, replayed, fallbacks;
    uint64_t fallback[INTERP_FB_COUNT];   /* by reason (ineligible seals count under their reason too) */
    uint64_t paired, snapped;             /* replayed at alpha < 1: admitted with the previous frame / snapped */
    uint64_t paired_prev_tex;             /* ... paired with a previous frame demoted after its seal by an in-place texture
                                             write (INTERP_FB_TEX_MUTATED): admitted, it lends no texture */
    uint64_t admit[INTERP_ADMIT_COUNT];   /* replayed frames by admission (IDENTITY: alpha 1; SNAP_*: the reason) */
    uint64_t submit_ns, submit_ns_max;    /* CPU: begin .. seal (canonical execution + capture) */
    uint64_t seal_ns, seal_ns_max;        /* CPU: closure + staging upload */
    uint64_t replay_ns, replay_ns_max;    /* CPU: interp_replay_frame */
    uint64_t gpu_ns, gpu_samples;         /* GL_TIME_ELAPSED of replays (where available) */
    uint64_t draws_captured, draws_replayed, nodes_kept, nodes_pruned;
    uint64_t arena_bytes_max, vtx_bytes_max, idx_bytes_max;
    uint64_t seeds_taken, tex_retired, tex_deleted, retire_deferred;
    uint64_t fences, null_fence_grace;    /* fence points made / completed by the no-sync grace counter */
    /* percentiles (ns) of the INTERP_PCT_* series, filled by interp_perf_get */
    uint64_t pct_samples[INTERP_PCT_COUNT];
    uint64_t p50[INTERP_PCT_COUNT], p95[INTERP_PCT_COUNT], p99[INTERP_PCT_COUNT];
    /* Phase 2 presentation slots (interp_perf_note_present; zero until Phase 2 reports) */
    uint64_t presents, missed_slots;
    uint64_t queue_depth, queue_depth_max;
    /* Phase 1 scopes: CPU time of the scope builds (walks) and of the paired replays' scope pairing + evaluation */
    uint64_t walk_ns, scope_ns;
    /* model scope. Frames walked (lazily, at their first paired replay): tagged matrix writes, tags without their write
       (orphans), draws that belong to a model, and draws under a model whose captured registers differ from its write
       (stale: not the model's) */
    uint64_t model_tags, model_orphans, model_owned, model_stale;
    uint64_t model[INTERP_MODEL_COUNT];   /* paired replays: the model-scope draws replayed, by result */
    uint64_t model_multi;                 /* ... of them, the draws of a model with more than one matrix in its frame (any
                                             result: paired bit for bit or as the only one left, else ambiguous) */
    /* camera / NormMtx / effects / light scopes (Wave 2E), paired replays */
    uint64_t cam[INTERP_CAM_RESULTS];     /* camera instances, by result (once per replay each) */
    uint64_t cam_main[INTERP_CAM_RESULTS];   /* ... the main instance (camera 0 of the target with the most H3D draws) */
    uint64_t cam_frame_cut;               /* replays whose main camera cut: no patch at all (canonical current frame) */
    uint64_t cam_proj_diff;               /* paired instances whose projection changed (E3) */
    uint64_t cam_proj_lerped;             /* ... of them, given the interpolated projection (interp_proj; ALBW_INTERP_PROJ,
                                             default on: uncut LERPED and SAME instances); the rest keep the current one */
    uint64_t cam_draws, cam_draws_patched;   /* H3D draws replayed / given an interpolated view */
    uint64_t cam_draws_proj_patched;      /* H3D and matched effects draws given the interpolated projection (c86..c89) */
    uint64_t nrm[INTERP_NRM_COUNT];       /* H3D draws by NormMtx class (OWN includes NEAR) */
    uint64_t nrm_patched;                 /* ... given an interpolated NormMtx */
    uint64_t nrm_unmatched_main;          /* ... UNMATCHED (not after another program) on the main camera */
    float nrm_dev_max;                    /* the largest NormMtx-vs-view rotation deviation accepted (<= 1e-4) */
    uint64_t eft[INTERP_EFT_COUNT];       /* effects draws by result */
    uint64_t eft_patched, eft_eye_patched;   /* ... given the interpolated view / an eye delta */
    uint64_t eft_eye_dev[4];              /* matched eyes: |c85 - E| 0, < 1e-6, < 1e-5, <= 1e-4 */
    uint64_t light[INTERP_LIGHT_COUNT];   /* light values (pass, id, ordinal) by result (none in a main-camera cut) */
    uint64_t light_swap;                  /* ... paired by ordinal while bit-identical to ANOTHER ordinal's previous value:
                                             the order of first appearance moved (D6's ordinal key; E7 telemetry) */
    uint64_t lit_draws, fl_patched;       /* lit H3D draws replayed / given fragment-light overrides */
    uint64_t fl_not_main;                 /* lit draws whose pass is not the main camera (V_prod approximate) */
    uint64_t texgen_cam, vertl;           /* H3D draws with generated texture coordinates (camera-derived TexMtx kept
                                             current, E10) / vertex lights (b12) */
    /* main camera motion of each pair evaluated once (paired, not bit-identical, not cut): eye distance and rotation
       angle, histograms (INTERP_CAM_HIST bins), for the cut thresholds (E11) */
    uint64_t cam_pairs;
    uint64_t cam_de[INTERP_CAM_HIST], cam_dth[INTERP_CAM_HIST];
    float cam_de_max, cam_dth_max;
    /* skinned-palette scope (Wave 2F.2), capture side: skeletons snapshotted and palette records stored in captured
       submissions, records refused by reason (INTERP_PALCAP_*; OK unused), tags dropped past INTERP_SKIN_MAX_RECS, the
       per-submission maxima (skeletons, bones of one skeleton, skin payload bytes), skeletons flagged MODEL_MULTI /
       RES_MULTI (once each per submission) */
    uint64_t skel_caps, pal_caps;
    uint64_t pal_refused[INTERP_PALCAP_COUNT];
    uint64_t pal_budget_dropped;
    uint64_t skel_per_frame_max, nbones_max, skin_bytes_max;
    uint64_t skin_model_multi, skin_res_multi;
    /* ... walk (frames walked): palette tags claimed, tags without a record or without their write (orphans), draws
       that took a palette claim (owned) or found its registers changed by a writer the op stream does not show (stale),
       palettes partly overwritten by an unskinned model's tagged matrix before any draw (no snap), single-entry bone
       range records left current; skeletons invalidated, by reason (once per skeleton per walked frame) */
    uint64_t pal_tags, pal_orphans, pal_owned, pal_stale, pal_overwrite_model, pal_bone_range;
    uint64_t skin_inval[INTERP_SKIN_COUNT];
    /* ... pairing (once per frame pair): skeletons with a claimed draw by result, the cut bits of the SNAP_CUT ones (bit
       position), cuts of mode 2 (Softimage) skeletons, interp_skel_prepare_ex's InterpSkelInfo counters summed */
    uint64_t skin_pair[INTERP_SKIN_COUNT];
    uint64_t skin_cut_bits[INTERP_SKIN_CUT_BITS];
    uint64_t skin_mode2;
    uint64_t skin_ssc, skin_ssc_uframe, skin_collapsed, skin_vroot_fallback, skin_cb_root, skin_cb_world, skin_cb_cut;
    /* ... paired replays (counted when the replay succeeds; none in a main-camera cut): skeletons with a claimed draw by
       their result in that replay (the pair's, or SNAP_EVAL_NONFINITE), palette draws replayed / patched / left current,
       and the CPU time of the scope (pairing + evaluation + palettes; INTERP_PCT_SKIN) */
    uint64_t skin[INTERP_SKIN_COUNT];
    uint64_t skin_draws, skin_draws_patched, skin_draws_verbatim;
    uint64_t skin_ns;
} InterpPerf;
int interp_perf_enabled(void);
void interp_perf_get(InterpPerf *out);
void interp_perf_reset(void);
void interp_perf_report(FILE *f);
/* Phase 2 (display scheduling): one presented host frame - its delta to the previous presentation,
 * the queue depth after it, display slots it missed and the delay of its guest tick */
void interp_perf_note_present(uint64_t present_delta_ns, uint32_t queue_depth, uint32_t missed_slots,
                              uint64_t guest_tick_delay_ns);

/* ------------------------------------------------------------------ producer wiring (sdk/gfx.c, GL thread)
 *
 * SDL frontend only for now: the Qt frontend's QOpenGLContext path has no SDL GL context, so sdk/gfx.c never opens
 * a bracket there (ALBW_INTERP=1 under Qt logs one line saying so).
 *
 * The proven frame producer is the render-then-present wrapper of func_0032259C (sdk/render_early.c, spec §4.2):
 * one call of the original 00601390 there runs the frame's whole command list, then the wrapper swaps display slot
 * i. sdk/gfx.c brackets exactly that call: interp_producer_begin() right before it, interp_producer_end() after the
 * swap. Nothing else is a submission: keepalive presents, the post-wait 00601390 (it finds nothing left), the HOME /
 * sleep / keyboard paths (00322BF0), loader lists (006013F0) and ALBW_RENDER_EARLY=0 never open one. A bracketed kick
 * is sealed only when it really wrote the top display image (render_display_write_seq moved: a GL copy into it
 * succeeded); anything else (a utility kick, a zero-size transfer, a skipped copy) is aborted, and its id goes back
 * (interp_producer_end): submission ids number the canonical display kicks only, consecutively.
 *
 * The debug probes do not run in the bracket: a sealed submission waits for its present. present_now (gfx.c, GL
 * thread, after the game released its display critical section) scans the screens out as always, reads back the
 * screen targets VERIFY / HASH need (interp_producer_screen) and then calls interp_producer_present(), which runs them:
 *   ALBW_INTERP_PERF=1    after each eligible seal, one forced alpha = 1.0 replay (with the scan-out into
 *                         replay_screen[0] at the top screen's size): real-game capture / seal / replay CPU time
 *                         and fallback counts, reported every 600 host frames on stderr ("interp-perf:" and
 *                         "interp-producer:" lines).
 *   ALBW_INTERP_VERIFY=1  the A -> B gate on the presented output: the same forced replay, then replay_screen[0] (B)
 *                         is read back and compared pixel for pixel with the top screen target canonical
 *                         render_scanout just drew (A), same size and rotation. Every failed frame is one
 *                         "interp-verify-fail: submission N: ..." line (MISMATCH, a failed readback, a sealed frame
 *                         never presented); summaries ("interp-producer: verify-summary verified=N ... status=PASS|
 *                         FAIL|INCOMPLETE") every 600 host frames and at exit. PASS needs verified > 0 and no failure.
 *                         ALBW_INTERP_VERIFY_DUMP=<dir>: the first 4 mismatching pairs as PPM files there (created
 *                         exclusively, never over an existing name).
 *   ALBW_INTERP_HASH=<file>  (also without ALBW_INTERP) one line per sealed producer frame: "<submission id> <top
 *                         screen hash> <bottom screen hash>" of the screen targets after the canonical scan-out. A
 *                         failed readback or a frame never presented writes "<id> HASH-INCOMPLETE <why>"; failed
 *                         writes stop the file; each is an "interp-hash-fail:" line, and the "hash-summary" line says
 *                         status=INCOMPLETE. B at frame N can only reach the canonical output of frame N + 1 onward,
 *                         which the next lines hash: two runs with the same ALBW_REPLAY input, ALBW_INTERP=0 and
 *                         ALBW_INTERP=1 ALBW_INTERP_VERIFY=1, must write identical, complete files (C unaffected).
 *   ALBW_INTERP_ALPHA=<a> the debug present (needs ALBW_INTERP=1; a number in (0, 1]; off on Android, where the second
 *                         display's size can change under a present - PR #104 F3). After each eligible seal the frame
 *                         is replayed at alpha a (admitted or snapped, InterpAdmit) into replay_screen[0], and
 *                         plat_end_frame's composite shows that texture in place of the top screen target
 *                         (interp_present_take: the top screen only - with two windows, the top window). Canonical
 *                         screens[0..1] are never written, so ALBW_SHOT, save thumbnails and ALBW_INTERP_HASH stay
 *                         canonical by construction. A failed replay, a present of another top buffer or a cleared
 *                         canonical top screen shows the canonical target (the "debug present:" counts, "interp-present:"
 *                         lines); a frame without an eligible seal is not replayed and shows it too (counted under the
 *                         producer's ineligible-seal fallback reasons, no "interp-present:" line).
 *                         With ALBW_INTERP_VERIFY=1 too, the alpha 1 compare runs first and the present after it.
 *   ALBW_INTERP_PERF_ALPHA=<a>  the non-presenting probe (needs ALBW_INTERP=1; a number in (0, 1]; Android too): after
 *                         each eligible seal the frame is replayed at alpha a into replay_screen[0] as the debug present
 *                         would, and nothing is composited (the debug present's hazard is the composite). It measures
 *                         the Phase 1 scopes' real cost (ALBW_INTERP_PERF=1 reports it) where the debug present cannot
 *                         run. Ignored while ALBW_INTERP_ALPHA is set (the debug present replays at its alpha). With
 *                         ALBW_INTERP_VERIFY=1 too, the alpha 1 compare runs first: a later frame's compare follows this
 *                         replay, so a patched register leaking out of it shows as a mismatch. */

typedef enum { INTERP_PROD_SKIP = 0, INTERP_PROD_SEAL, INTERP_PROD_ABORT } InterpProdAction;
/* pure policy: what to do with a bracketed kick. `id` 0: nothing was opened. `top_fresh`: the kick wrote the top
   display image (GFX transfer serial changed AND the renderer's successful-write sequence moved); `top_mem`: that
   buffer's storage. */
InterpProdAction interp_producer_classify(uint32_t id, int top_fresh, uintptr_t top_mem);
/* 1 when the producer brackets anything (ALBW_INTERP or ALBW_INTERP_HASH); 0: the hooks do nothing at all */
int interp_producer_wanted(void);
/* before the early 00601390: a new monotonic submission id (0: nothing wanted), and the capture opened under it
   when ALBW_INTERP is on. top_mem: the top display buffer the kick is expected to write. An aborted kick's id is
   handed out again by the next call (interp_producer_end): ids number canonical display kicks only. */
uint32_t interp_producer_begin(uintptr_t top_mem);
typedef struct {
    uintptr_t top_mem, bot_mem;   /* display buffer storage (0: unknown) */
    uint8_t top_fresh, bot_fresh; /* the GFX transfer serial says this kick wrote it */
    int out_w, out_h;             /* top screen target size: the probe replay's scan-out (0: none) */
} InterpProducerKick;
/* after the swap: seal or abort (an aborted kick returns its id); a sealed frame with a probe / hash wanted waits for
   its present */
void interp_producer_end(uint32_t id, const InterpProducerKick *k);
/* present_now: 1 while a sealed frame waits for its probes (no environment read, no GL) */
int interp_producer_probe_due(void);
/* present_now, right after screen `screen`'s scan-out (or clear) with its target still bound: read it back when a
   probe of the waiting frame uses its pixels (HASH: both screens; VERIFY: the top screen; PERF alone: neither) */
void interp_producer_screen(int screen, const void *shown_mem);
/* present_now, after both screens: the probes of the waiting frame (VERIFY / PERF replay, HASH line, debug present) */
void interp_producer_present(void);
/* platform.c plat_end_frame, once per present before its composites: the texture to show in place of the top screen
   target (the debug present's replay_screen[0]), or 0 for the canonical target. Consumes it (a second call returns 0);
   never valid past this present (also cleared by interp_frame_maintenance, the next probe, any replay, interp_reset).
   It does not re-check generations: a state load or geometry change between the publish and the take leaves the
   canonical screens[] it replaces scanned out from the same earlier state in the same present */
unsigned interp_present_take(void);
/* ALBW_INTERP_CAMTRACE=<file> (diagnostic): platform.c calls this right after each primary swap - INTERP_CT_SUB the
   in-between picture (plat_sub_present), INTERP_CT_CANON the canonical one, INTERP_CT_REPLAY a canonical swap whose top
   screen is the replay (ALBW_INTERP_ALPHA's debug present at frame_rate 60) - with the swap's call and return times (SDL
   ns). One line per presented picture: the time, which picture (sub / canon / replay), the submission id, the alpha,
   the main camera's result, its eye and forward (-z axis, world), the projection's focal lengths and lens shifts (the
   xy lengths and column 2 of ProjMtx rows 0 / 1, 3DS-rotated) as that picture drew them, and how long the swap waited
   (-1: t_call 0, not stamped: the canonical swap of a tick without an in-between picture). The record travels with the
   picture: an in-between / replay picture's from the replay interp_present_take handed out, a canonical one's from the
   top screen interp_producer_screen saw scanned out at this present ("other-top": another frame's top buffer shown,
   "cleared": the top screen cleared, "nocapture": the frame was not captured, "unavailable": no sealed frame behind the
   present; zeros). The in-between picture's line is held and written after the canonical swap (no file I/O between
   the swaps), into a block-buffered file (the exits flush it; a write error stops the trace, logged);
   ALBW_INTERP_CAMTRACE_MAX=<n> stops after n lines. No-op without the variable */
enum { INTERP_CT_CANON = 0, INTERP_CT_SUB = 1, INTERP_CT_REPLAY = 2 };
void interp_camtrace_present(int pic, uint64_t t_call_ns, uint64_t t_ret_ns);
/* frame_rate 120 (Phase 2: platform.c, pacing.h "locked 120 Hz"): the in-between pictures of the 2:1 schedule, presented
   by plat_end_frame before each tick's canonical picture.
   interp_subframes_enable(1) (any thread before the game starts, else the GL thread between presents) turns frame
   interpolation on - capture, model tags (interp_set_enabled) - unless ALBW_INTERP already did, and hands the present's
   replay to the schedule; (0) turns it off again in that case, dropping every retained frame (interp_reset: GL thread),
   and gives the present back to ALBW_INTERP_ALPHA. Returns 1 where in-between pictures can be shown (0 on Android: the
   second display's size can change under a present, PR #104 F3).
   interp_subframe_alpha(a), once per tick (for the next one): while enabled, the schedule alone decides whether the next
   sealed frame is replayed for presentation - a in (0, 1) replays it at a (VERIFY's alpha 1 compare still first), 0 not
   at all (a dropped tick, a lost schedule, Debug > Speed). Only a PAIRED replay reaches interp_present_take then: a
   snapped one is the canonical picture, so that tick shows the canonical picture alone. Counted under the producer's
   "120 Hz present:" report. */
int interp_subframes_enable(int on);
void interp_subframe_alpha(float a);
/* pure: `s`, the whole string, parses (strtod, as a double) to a number in (0, 1] (ALBW_INTERP_ALPHA); 0 for anything
   else (NaN, infinities, <= 0, a double > 1 even where it rounds to 1.0f, an underflow to 0, leading white space,
   trailing junk). A decimal above 1 that is 1.0 as a double ("1.0000000000000001") is accepted as 1 */
int interp_parse_alpha(const char *s, float *out);
/* debug / tests: the debug present's alpha (< 0 keeps ALBW_INTERP_ALPHA's, 0 off) */
void interp_debug_set_present_alpha(float alpha);
/* debug / tests: the non-presenting probe's alpha (< 0 keeps ALBW_INTERP_PERF_ALPHA's, 0 off) */
void interp_debug_set_perf_alpha(float alpha);

/* render_cfg_gen bumps by cause (one interp_notify_cfg_change each, counted for ALBW_INTERP_PERF / tests) */
typedef enum {
    INTERP_CFG_RESIZE = 0,    /* window pixel size / layout / presentation geometry (platform.c) */
    INTERP_CFG_SCALE,         /* render_set_scale */
    INTERP_CFG_WIDESCREEN,    /* render_set_widescreen */
    INTERP_CFG_ZOOM,          /* zoom-out setting taking effect (platform.c plat_frame_end_hook) */
    INTERP_CFG_STATE_LOAD,    /* render_ss_loaded (same-build save-state load) */
    INTERP_CFG_PAUSE,         /* Esc menu / background pause, entered and left */
    INTERP_CFG_DISPLAY,       /* display buffer (un)registered, or the window's display / mode changed */
    INTERP_CFG_EVENT_COUNT
} InterpCfgEvent;
void interp_note_cfg_event(InterpCfgEvent ev);   /* any thread, lock-free */
/* platform.c, once per presented frame: `sig` describes the presentation geometry (every window's drawable pixel
   size, the screen targets' sizes, separate / single-screen / shown-screen flip / swap / preset ...). Any change from
   the previous call bumps INTERP_CFG_RESIZE (returns 1). */
#define INTERP_GEOM_MAX 32
int interp_note_present_geom(const int *sig, int n);

/* pure: compare two RGBA8 images of w x h; returns the number of differing pixels (first: its index, maxd: the
   largest channel difference) */
uint64_t interp_verify_compare(const uint8_t *a, const uint8_t *b, int w, int h, int64_t *first, int *maxd);
/* <dir>/<name> created exclusively (O_CREAT | O_EXCL: never an existing file or symlink); NULL when the path does not
   fit `cap` (never truncated) or the file exists. path: the full path (for messages). */
FILE *interp_debug_create_file(const char *dir, const char *name, char *path, size_t cap);

typedef struct {
    uint64_t opened, sealed, eligible, not_display;   /* producer kicks */
    uint64_t probes, probe_replayed;                  /* forced alpha = 1.0 replays */
    uint64_t identical, mismatched, read_errors;      /* ALBW_INTERP_VERIFY */
    uint64_t unpresented;                             /* ALBW_INTERP_VERIFY: sealed frames never presented */
    uint64_t hashed;                                  /* ALBW_INTERP_HASH complete lines */
    uint64_t hash_read_failed, hash_write_failed, hash_unpresented;
    uint64_t present_replays, presented;              /* ALBW_INTERP_ALPHA: debug present replays / published for the
                                                         composite (on screen only where the layout shows the top screen) */
    uint64_t present_fallbacks, present_other_top;    /* ... canonical shown: a failed replay / another top buffer */
    uint64_t present_admit[INTERP_ADMIT_COUNT];       /* ... shown, by admission (paired, snapped by reason) */
    uint64_t present_snap_held;                       /* frame_rate 120: snapped replays not handed to the composite (the
                                                         tick shows its canonical picture alone) */
    uint64_t perf_replays, perf_replayed;             /* ALBW_INTERP_PERF_ALPHA: non-presenting replays / replayed */
    uint64_t perf_admit[INTERP_ADMIT_COUNT];          /* ... replayed, by admission */
    uint64_t fallback[INTERP_FB_COUNT];               /* ineligible seals and probe fallbacks, by reason (once a frame) */
    uint64_t cfg_events[INTERP_CFG_EVENT_COUNT];
    uint64_t skin_checked, skin_failed;               /* ALBW_INTERP_VERIFY: palette records the alpha 0 record
                                                         consistency check compared (see the skin scope above), failed */
    uint32_t last_id;
} InterpProducerStats;
void interp_producer_stats(InterpProducerStats *out);
void interp_producer_report(FILE *f);
/* "PASS" (verified > 0, nothing failed) / "FAIL" (a mismatch, or a failed skin check) / "INCOMPLETE"; "COMPLETE" /
   "INCOMPLETE" */
const char *interp_producer_verify_status(const InterpProducerStats *s);
const char *interp_producer_hash_status(const InterpProducerStats *s);
/* at exit (gfx.c quit_now): the verify / hash summaries, when those probes were on. A sealed submission still waiting
   for its present is counted unpresented (and gets a HASH-INCOMPLETE line) first */
void interp_producer_final_report(FILE *f);
/* debug / tests: force the modes (-1 keeps the environment's); hash_path NULL keeps ALBW_INTERP_HASH, "" turns it off */
void interp_debug_set_producer_modes(int verify, int perf_probe, const char *hash_path);

/* render.c: the successful-write sequence of display `mem` (0: none / unknown); moves on every GL copy into it */
uint64_t render_display_write_seq(uintptr_t mem);
/* render.c (render.h): 1 when render_scanout would draw display `mem` (a copy into its current image succeeded) */
int render_display_shown(const void *mem);
/* render.c: the RPROG_H3D_DEFAULT variant (render_set_program_variant) a draw's captured state block (INTERP_BLK_STATE,
   at least render_cap_state_size() bytes) names: the one its program was built from (0 for one out of range) */
int render_cap_state_variant(const void *state_blk);
size_t render_cap_state_size(void);
/* render.c (debug readback, GL thread): RGBA8 rows, bottom row first. which 0: the currently bound draw framebuffer
   (a screen target; never framebuffer 0) at plat_screen_size(screen); 1: the replay's replay_screen[screen]. Waits for
   the render lock; restores the read framebuffer binding; refuses with a pixel-pack buffer bound or non-default pack
   state; GL errors bracketed. Returns 1 and a malloc'd *px (caller frees), 0 when not readable. */
int render_debug_read_screen(int which, int screen, uint8_t **px, int *w, int *h);
unsigned render_debug_screen_fbo(void);   /* the framebuffer the last successful read above read */

/* ------------------------------------------------------------------ test hooks (interp_sandbox_test) */

typedef struct {
    int valid, sealed, eligible;
    InterpFallback why;
    uint32_t submission_id, cfg_gen, inval_gen;
    uint32_t nodes, kept, draws, kept_draws, surfaces, seeds_needed, texrefs, ops;
    uint32_t ext_draws, kept_ext_draws;   /* extension (render/h3d.c) draws captured / in the closure */
    uint32_t replayed_ext_draws;          /* extension draws the last replay of this frame drew (0 after a fallback) */
    int scoped;                           /* the Phase 1 scopes were built (at its first paired replay; 0 until then) */
    uint32_t model_keys, model_values;    /* model scope (0 until scoped): (model, register) keys, the distinct matrices
                                             their draws had */
    uint32_t model_draws;                 /* ... draws that belong to a model (all, kept or pruned) */
    /* camera / NormMtx / effects / light scopes (0 until scoped; kept draws only) */
    uint32_t cam_targets, cam_instances;  /* colour targets with H3D draws, distinct camera values on them */
    int32_t cam_main;                     /* the main instance (-1: no H3D draw) */
    uint32_t cam_h3d_draws, cam_eft_draws, lit_draws;
    uint32_t light_groups, light_values;  /* (pass, light id) groups, the distinct light values in them */
    uint32_t nrm_cands;                   /* NormMtx OTHER candidate cameras stored for the frame's draws */
    uint32_t skels, pal_records;          /* skinned-palette scope: skeletons snapshotted, palette records (any status) */
    size_t skin_bytes;                    /* ... their payload in the skin store (not in the arena) */
    uint32_t skels_valid, pal_claims, pal_draws;   /* ... (0 until scoped) snapshots the walk left valid, palette claims,
                                                      draws that took one (all, kept or pruned) */
    size_t arena_bytes, vtx_bytes, idx_bytes;
    uint64_t last_replay_fence;           /* fence point after the last replay that used this frame (0 none) */
} InterpFrameInfo;
/* which: 0 current, 1 previous, 2 building */
int interp_debug_frame_info(int which, InterpFrameInfo *out);
/* the skin store of frame `which` (as above): snapshot / palette record i, pointers into the store (valid until the
   frame captures more or is cleared). 0: no such entry */
typedef struct {
    uint32_t skel, model, res;            /* identity: the first non-zero model, the first ResModel */
    int nbones, mode;
    unsigned flags;                       /* INTERP_SKEL_* */
    const uint16_t *parent;
    const void *rec;                      /* nbones InterpBoneRec (render/interp_math.h) */
    const float *w;                       /* nbones world mtx34 */
    const float *model_mtx;               /* the model's world matrix (model + 0x104), NULL when the model is unknown */
    /* the walk (0 / INTERP_SKIN_LERPED until scoped): */
    InterpSkinResult why;                 /* INTERP_SKIN_LERPED: valid; else the first reason it was invalidated */
    uint32_t draws;                       /* draws that took a claim of one of its records */
    /* the pairing with the previous frame (after a paired replay of this frame as the current one): */
    int pair;                             /* InterpSkinResult, -1: not paired (no claimed draw, or no paired replay yet) */
    int32_t prev_ix;                      /* the previous frame's snapshot it pairs with, -1 */
    uint32_t cut_bits;                    /* SNAP_CUT: interp_skel_prepare_ex's result */
    int32_t cut_bone;                     /* ... InterpSkelInfo.cut_bone */
} InterpSkinSkelInfo;
typedef struct {
    int32_t skel_ix;                      /* its snapshot (-1: none: refused before it, or the budget) */
    uint32_t skel, mesh, res, model;
    uint32_t tag_off;                     /* arena offset of its tag's REC_OP */
    int idx, path, kind, start, nb;
    InterpPalCap status;
    const uint16_t *bones;                /* nb palette bones (NULL unless OK) */
    const float *inv_bind;                /* nb inverse-bind mtx34 in palette order (NULL unless OK and smooth) */
    /* the walk (0 until scoped): */
    int claimed;                          /* its tag claimed its palette's registers */
    uint32_t draws;                       /* draws that took the claim */
    int verbatim;                         /* a single-entry bone-range record: its draws stay current, the skeleton not */
} InterpSkinPalInfo;
int interp_debug_skin_skel(int which, uint32_t i, InterpSkinSkelInfo *out);
int interp_debug_skin_pal(int which, uint32_t i, InterpSkinPalInfo *out);
#ifdef ALBW_TEST_HOOKS
/* overwrite float k of snapshot i's world matrices in frame `which` (a corrupted snapshot); 0: no such float */
int interp_debug_skin_poke_w(int which, uint32_t i, uint32_t k, float v);
#endif
/* seed version-0 attachments at their first touch (default on) */
void interp_debug_set_seeding(int on);
#ifdef ALBW_TEST_HOOKS   /* host tests only (native/render/test/build.sh, tools/run_host_tests.sh): never in the game */
/* called before each kept node during replay (index in capture order) */
void interp_debug_set_node_hook(void (*fn)(int node));
/* called after the scan-out and the replay's fence, right before the final generation check */
void interp_debug_set_post_hook(void (*fn)(void));
/* called right after every interp_notify_cfg_change bump, on the bumping thread */
void interp_debug_set_cfg_hook(void (*fn)(void));
/* 0: behave as if glFenceSync were unavailable (the INTERP_NULL_FENCE_GRACE path) */
void interp_debug_set_fences(int on);
/* the ALBW_INTERP* environment read again on the next call, as at process start (a forked child's own environment) */
void interp_debug_cfg_reload(void);
/* ALBW_INTERP_CAMTRACE: the last replay handed to this present as if interp_present_take had taken its output (a
   replay run outside the producer's present) */
void interp_debug_camtrace_take_last(void);
/* table slots the paired replays' patch-key lookups have examined so far (the patch-key hash's spread) */
uint64_t interp_debug_patch_key_probes(void);
/* called with each kept draw's patch (node index; NULL: verbatim) right before render_replay_draw: tests corrupt it
   to exercise render_replay_draw's refusal. The hook may change *patch (not replace it) */
struct InterpPatch;
void interp_debug_set_patch_hook(void (*fn)(int node, struct InterpPatch *patch));
/* 1: the render lock was free (taken and released), 0: another thread holds it (render.c) */
int render_debug_trylock(void);
/* ALBW_RENDER_DUMP's frame range (-1: off), set after init (render.c) */
void render_debug_set_dump(long first, long last);
#endif

/* ================================================================== renderer <-> interp contract
 * Everything below runs on the GL thread under the render lock. */

/* identity of a canonical render target as the capture saw it */
typedef struct {
    uintptr_t key;           /* canonical Surface * (identity only, never dereferenced by interp.c) */
    uintptr_t addr;
    int32_t w, h, ph, fmt, scale;
    uint8_t depth, display;  /* display: a Display image (transfer / copy destination) */
    uint8_t pad[2];
} InterpSurfDesc;

enum { INTERP_TOUCH_READ = 1, INTERP_TOUCH_LOAD, INTERP_TOUCH_FULL };
/* dependency-graph node kinds (a transfer's post-transfer clear of its source is its own CLEAR node,
 * separate from the BLIT, so needing the cleared source never pulls in the blit and its target) */
enum { INTERP_NODE_DRAW = 1, INTERP_NODE_FILL, INTERP_NODE_BLIT, INTERP_NODE_CLEAR };
/* INTERP_BLK_VSF: the float registers c0..c95 (4 floats each, RENDER_VS_FLOATS * 4) first, then the bool mask */
enum { INTERP_BLK_STATE = 0, INTERP_BLK_VSF, INTERP_BLK_FL, INTERP_BLK_COUNT };
enum { INTERP_UNIT_NONE = 0, INTERP_UNIT_TEX2D, INTERP_UNIT_CUBE, INTERP_UNIT_RTT };
enum { INTERP_DRAW_ARRAYS = 1, INTERP_DRAW_INDEXED, INTERP_DRAW_EXT };
enum { INTERP_BLIT_TRANSFER = 1, INTERP_BLIT_COPY };

/* CUBE: unit i's 2D binding, which bind_unit leaves as it was (the cube map goes to unit 3). KEEP (unknown) is
   never captured: a binding that cannot be identified makes the frame ineligible (render.c rcap_cube_pair) */
enum { INTERP_PAIR_KEEP = 0, INTERP_PAIR_ZERO, INTERP_PAIR_TEX, INTERP_PAIR_RTT };

typedef struct {
    uint8_t mode;            /* INTERP_UNIT_*; CUBE binds unit 3 and keeps unit i's 2D binding */
    uint8_t pair;            /* CUBE: INTERP_PAIR_* - unit i's 2D binding as the canonical draw had it (also one
                                inherited from before the submission, identified explicitly) */
    uint8_t pad[2];
    int32_t surf;            /* RTT: graph surface (exact-base bind_unit match) */
    uint32_t tex;            /* TEX2D / CUBE: the GL texture object (retained version) */
    int32_t eff, minl;       /* TEX2D / CUBE: levels sampled (MAX_LEVEL = eff - 1), MIN_LOD */
    uint32_t pair_tex;       /* CUBE, PAIR_TEX: unit i's 2D texture object (retained) */
    int32_t pair_surf;       /* CUBE, PAIR_RTT: graph surface bound on unit i (a node read: its twin at that version) */
    RTexUnit u;              /* the unit as the draw saw it (wrap / filter / border / LOD bias) */
} InterpUnit;

typedef struct {
    uint8_t enabled, count, type, buf;   /* buf: input only (render_cap_ext_draw: source buffer) */
    uint32_t stride;
    uint32_t offset;                     /* byte offset in the frame VBO (input: in its buffer) */
    float k[4];                          /* constant value when !enabled */
} InterpAttr;

/* the aspects a draw really writes / reads (colour mask, depth / stencil writes and tests as the GL state
 * applies them): an attachment it only tests against is a READ of its version, never a new one */
enum { INTERP_RW_C_WRITE = 1, INTERP_RW_D_WRITE = 2, INTERP_RW_D_READ = 4 };

typedef struct {
    uint32_t kind;                       /* INTERP_DRAW_* */
    int32_t surf_c, surf_d;              /* graph surfaces of the bound attachments (-1 none) */
    uint32_t blk[INTERP_BLK_COUNT];      /* arena offsets of the deduplicated state blocks (0 none) */
    uintptr_t prog;                      /* render.c Program * (resolved / specialised) */
    uint32_t prog_name;                  /* its GL program at capture (validated, never rebuilt) */
    int32_t prog_id;                     /* RPROG_* at the draw (the model scope takes RPROG_H3D_DEFAULT draws only) */
    uint8_t prim, index_type, behind, rw;    /* index_type 0 none, 1 u8, 2 u16; rw: INTERP_RW_* */
    float behind_units;                  /* render_draw_behind */
    uint32_t count;
    int32_t basevertex;
    uint32_t ioff;                       /* byte offset in the frame IBO */
    InterpAttr attr[RENDER_MAX_ATTRIBS];
    InterpUnit unit[3];
} InterpDraw;

typedef struct {
    int32_t src, dst;
    uint8_t kind, linear, post_clear, full_dst;
    int32_t s[4], d[4];                  /* physical blit rectangles x0 y0 x1 y1 (as passed to GL) */
    int32_t pc[4];                       /* post-transfer scissor clear of the source: x y w h */
} InterpBlit;

typedef struct {
    int32_t surf;
    uint32_t value;
    int32_t bits;
} InterpFill;

/* render_transfer's post-transfer scissor clear of its source (colour 0, depth far, stencil 0) */
typedef struct {
    int32_t surf;
    int32_t r[4];                        /* x y w h (physical) */
} InterpClear;

typedef struct { const void *src; uint32_t bytes; } InterpVSrc;

/* -- capture hooks (interp.c; render.c / render/h3d.c call them) */
int interp_capturing(void);
void interp_cap_fail(InterpFallback why);
void interp_cap_chunk(uintptr_t addr, uint32_t size);           /* render_exec_cmds range */
void interp_cap_op(const ROp *op, size_t len);                  /* leaf op, len = op_len(op) */
void interp_cap_entry(const void *state, size_t n, int32_t surf_c, int32_t surf_d);
uint32_t interp_cap_block(int kind, const void *p, size_t n);   /* deduplicated vs the previous block */
/* immutable bytes deduplicated per frame by a content key (key != 0: e.g. a LUT row version); returns
 * the arena offset (0: not capturing / overflow) */
uint32_t interp_cap_keyed(uint64_t key, const void *p, size_t n);
const uint8_t *interp_cap_arena(void);                          /* the building frame's arena (tests) */
int interp_cap_surface(const InterpSurfDesc *d);                /* graph surface index (-1: failed) */
int interp_cap_first_touch(int surf, int how);                  /* 1: take a seed snapshot now */
void interp_cap_seed(int surf, uintptr_t seed);
int64_t interp_cap_vtx(const void *src, size_t n);              /* staging offset (-1: overflow) */
int64_t interp_cap_idx(const void *src, size_t n);
void interp_cap_fill(const InterpFill *f);
void interp_cap_blit(const InterpBlit *b);   /* post_clear: a separate INTERP_NODE_CLEAR of the source */
void interp_cap_draw(const InterpDraw *d);   /* sampling a texture attached to the draw FBO: UNCAPTURED_DRAW */
/* skinned-palette scope (render/h3d.c's palette-tag handler, right after the tag op was captured): a skeleton as read
   from game memory (every span range-checked by the caller) and the tag's palette record */
typedef struct {
    uint32_t skel, model;                /* model 0: unknown */
    int nbones, mode;
    const uint16_t *parent;              /* nbones */
    const void *rec;                     /* nbones 0x40-byte bone records */
    const float *w;                      /* nbones world mtx34 */
    const float *model_mtx;              /* model + 0x104 (NULL when model is 0) */
} InterpSkinSkelSrc;
typedef struct {
    uint32_t skel, mesh, res, model;     /* res: the mesh's ResModel (0: unread) */
    uint16_t idx;
    uint8_t path, kind, start, nb;
    InterpPalCap status;
} InterpSkinPalSrc;
/* s: NULL when the skeleton itself was refused (p->status says why). bones: nb palette bones, inv_bind: nb inverse binds
   in palette order (smooth kinds), both only for an OK record. Returns the record index, -1: not capturing / dropped */
int interp_skin_capture(const InterpSkinSkelSrc *s, const InterpSkinPalSrc *p, const uint16_t *bones,
                        const float *inv_bind);

/* -- renderer backend (render.c) */
void render_cap_entry(void);                                     /* interp_submission_begin */
/* interp_submission_seal, before the capture closes: a GL error still pending from the submission fails it */
void render_cap_end(void);
/* render/h3d.c, between render_draw_bind and its draw: the mesh layout (attr[].offset relative to
 * bufs[attr[].buf], disabled attributes carry their constant) and the index buffer */
void render_cap_ext_draw(int prim, uint32_t count, int u16, const void *indices,
                         const InterpVSrc *bufs, int nbufs, const InterpAttr attr[RENDER_MAX_ATTRIBS]);
int render_replay_begin(void);                                   /* 0: no GL */
int render_replay_end(void);                                     /* 0: a no-upload / no-validate violation */
uintptr_t render_replay_twin(const InterpSurfDesc *d, uintptr_t seed);
int render_replay_fill(uintptr_t twin, const InterpFill *f);
int render_replay_blit(const InterpBlit *b, const uintptr_t *twins);   /* the blit only */
int render_replay_clear(uintptr_t twin, const InterpClear *c);
/* What a Phase 1 replay changes in one draw (InterpPatch; NULL = the draw exactly as captured). Built by interp.c per
 * kept draw from every scope that claims it (model scope: one span over the model's world matrix; camera scope: the
 * view c90..c92, NormMtx c3..c5, an effects draw's view and eye c85; palette spans later) and applied by
 * render_replay_draw before the uniform upload:
 *   span[i]   registers c[reg .. reg + count - 1] take v[0 .. 4 * count - 1], over the draw's captured float registers
 *             (spans never overlap - two scopes claiming one register refuse the replay; v is read during the
 *             render_replay_draw call only);
 *   fl[i]     fragment-light overrides of light[id] (INTERP_FL_* fields, view space as ROP_FL FL_POS carries them),
 *             applied by fraglight_replay_apply over the draw's captured fragment-lighting snapshot (a draw with
 *             overrides must have one);
 *   vsf_key / fl_key   0 when nspan / nfl is 0, else nonzero and unique per distinct span / override set within one replay:
 *             with the block's arena offset, the key of the replay's applied-block caches. Blocks are deduplicated only
 *             against the previous block, so patched and unpatched draws can share an offset - the cache must tell them
 *             apart (a patched register set never leaks into another draw).
 * render_replay_draw returns 1 (drawn), 0 (a resource is missing: INTERP_FB_MISSING_RESOURCE) or
 * INTERP_REPLAY_PATCH_REFUSED: a malformed patch (counts, keys, span range or overlap, light id / fields, overrides
 * without a snapshot), validated whole before anything of the draw is applied (INTERP_FB_PATCH; never a partial patch). */
#define INTERP_REPLAY_PATCH_REFUSED (-1)
#define INTERP_PATCH_SPANS 8
#define INTERP_PATCH_LIGHTS 8
typedef struct {
    const float *v;
    uint8_t reg, count;
    uint8_t pad[2];
} InterpRegSpan;
enum { INTERP_FL_POS = 1, INTERP_FL_SPOT = 2 };
typedef struct InterpFlLight {
    uint8_t id, fields;      /* light[id]; fields: INTERP_FL_* */
    uint8_t pad[2];
    float pos[3], spot[3];
} InterpFlLight;
typedef struct InterpPatch {
    uint32_t vsf_key, fl_key;
    uint8_t nspan, nfl;
    uint8_t pad[2];
    InterpRegSpan span[INTERP_PATCH_SPANS];
    InterpFlLight fl[INTERP_PATCH_LIGHTS];
} InterpPatch;
int render_replay_draw(const InterpDraw *d, const uint8_t *arena, const uintptr_t *twins, unsigned vbo, unsigned ibo,
                       const InterpPatch *patch);
void render_replay_set_output(int screen, uintptr_t twin);       /* R.replay_disp[screen] */
int render_replay_scanout(int screen, int w, int h);            /* R.replay_disp[screen] -> replay_screen[screen] */
unsigned render_replay_screen_tex(int screen);
unsigned render_replay_disp_tex(int screen);
int render_replaying(void);
void render_replay_seed_free(uintptr_t seed);
/* frame-owned VBO / IBO: (re)specified once per seal through GL_COPY_WRITE_BUFFER (valid with VAO 0 on
 * desktop GL 3.3 core and GLES 3: never GL_ELEMENT_ARRAY_BUFFER without a VAO). 0: allocation / GL error */
int render_replay_upload(int index_buffer, const void *data, size_t n, unsigned *buf, size_t *cap);

/* render.c debug / test accessors (interp_sandbox_test): canonical state the replay must leave alone */
void render_debug_stream_offsets(size_t *vbo_off, size_t *ibo_off);
uint64_t render_debug_pending_fills_hash(void);
void render_debug_spec_gens(uint64_t *state_gen, uint64_t *cache_gen);
RStats render_debug_stats(void);
unsigned render_debug_surface_fbo(uintptr_t addr, int depth, unsigned *tex);
unsigned render_debug_display_tex(uintptr_t mem, unsigned *fbo);
unsigned render_debug_fog_tex(int replay);
unsigned render_debug_tex_gl(size_t i);
unsigned render_debug_twin_tex(uintptr_t addr, int depth);   /* the replay twin of a (non-display) surface */
unsigned render_debug_twin_display_tex(uintptr_t addr);      /* the replay twin of a display image */
