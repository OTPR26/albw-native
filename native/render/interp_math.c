/* Frame interpolation, Phase 1 math core: see interp_math.h. Pure single-precision math, no state. */
#include "interp_math.h"

#include <math.h>
#include <string.h>

/* libm: only sqrtf, sinf, cosf and floorf (fabsf / isfinite / signbit are inline). Every libm function
 * the game imports must exist in windows/loader.c's import table and in glibc <= 2.34 (acosf, atan2f,
 * hypotf and roundf do not all qualify); tools/run_host_tests.sh checks this object's imports. */

#define M34_BYTES (12 * sizeof(float))
#define PI_F 3.14159265358979323846f

static float clamp01(float a) { return a > 0.0f ? (a < 1.0f ? a : 1.0f) : 0.0f; } /* NaN -> 0 */
static float lerpf(float a, float b, float t) { return a + (b - a) * t; }
/* A value counts as valid only when finite and |v| <= INTERP_MAX_ABS. Game coordinates, matrix entries and light
 * vectors are orders of magnitude smaller; the bound keeps every intermediate (products of up to three inputs,
 * sums of squares) finite, so overflow can never turn a classification alpha-dependent. A mid-alpha result can
 * still leave the range (interp_math.h): each evaluator checks it. */
#define INTERP_MAX_ABS 1e12f
static int finite_n(const float *v, int n)
{
    for (int i = 0; i < n; i++)
        if (!(fabsf(v[i]) <= INTERP_MAX_ABS)) /* NaN fails the comparison */
            return 0;
    return 1;
}
static int finite3(const float v[3]) { return finite_n(v, 3); }
static float dot3(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

/* Euclidean length of n <= 4 floats without overflow: the plain sum of squares when it is finite, else
 * rescaled by the largest magnitude (a non-finite input stays non-finite). */
static float len_n(const float *v, int n)
{
    float s = 0.0f;
    for (int i = 0; i < n; i++)
        s += v[i] * v[i];
    if (isfinite(s))
        return sqrtf(s);
    float m = 0.0f;
    for (int i = 0; i < n; i++)
        if (!(fabsf(v[i]) <= m))
            m = fabsf(v[i]); /* NaN / inf propagate into m */
    if (!isfinite(m))
        return m;
    float k = 1.0f / m;
    s = 0.0f;
    for (int i = 0; i < n; i++)
        s += (v[i] * k) * (v[i] * k);
    return m * sqrtf(s);
}
static float len3(const float v[3]) { return len_n(v, 3); }

/* atan(x) for x >= 0 (Cephes atanf: two-step range reduction + degree-9 odd polynomial, ~1 ulp) */
static float atan_pos(float x)
{
    float y = 0.0f;
    if (x > 2.414213562373095f) { /* tan(3 pi / 8) */
        y = PI_F * 0.5f;
        x = -1.0f / x;
    } else if (x > 0.4142135623730950f) { /* tan(pi / 8) */
        y = PI_F * 0.25f;
        x = (x - 1.0f) / (x + 1.0f);
    }
    float z = x * x;
    return y + ((((8.05374449538e-2f * z - 1.38776856032e-1f) * z + 1.99777106478e-1f) * z - 3.33329491539e-1f) *
                    z * x + x);
}

/* the angle in [0, pi] whose sine is proportional to s >= 0 and cosine to c (atan2(s, c) for s >= 0) */
static float angle_sc(float s, float c)
{
    float ac = fabsf(c), a;
    if (!(s > 0.0f))
        return c < 0.0f ? PI_F : 0.0f;
    a = ac >= s ? atan_pos(s / ac) : PI_F * 0.5f - atan_pos(ac / s);
    return c < 0.0f ? PI_F - a : a;
}

/* roundf: round half away from zero, keeping the sign of zero (roundf(-0.3) = -0) */
static float round_half_away(float x)
{
    float a = fabsf(x), f = floorf(a);
    if (a - f >= 0.5f) /* exact for a < 2^23; above, a is integral and a - f = 0 */
        f += 1.0f;
    return signbit(x) ? -f : f;
}

/* ---------------------------------------------------------------- primitives */

void interp_mtx34_mul(const float a[12], const float b[12], float out[12])
{
    float r[12];
    for (int i = 0; i < 3; i++) {
        const float *ar = a + i * 4;
        for (int j = 0; j < 4; j++)
            r[i * 4 + j] = ar[0] * b[j] + ar[1] * b[4 + j] + ar[2] * b[8 + j];
        r[i * 4 + 3] += ar[3];
    }
    memcpy(out, r, sizeof r);
}

static float det3(const float m[12])
{
    return m[0] * (m[5] * m[10] - m[6] * m[9]) - m[1] * (m[4] * m[10] - m[6] * m[8]) +
           m[2] * (m[4] * m[9] - m[5] * m[8]);
}

float interp_mtx34_inverse(const float a[12], float out[12])
{
    float d = det3(a);
    if (!(fabsf(d) >= INTERP_MIN_PARENT_DET))
        return d;
    float id = 1.0f / d, r[12];
    r[0] = (a[5] * a[10] - a[6] * a[9]) * id;
    r[1] = (a[2] * a[9] - a[1] * a[10]) * id;
    r[2] = (a[1] * a[6] - a[2] * a[5]) * id;
    r[4] = (a[6] * a[8] - a[4] * a[10]) * id;
    r[5] = (a[0] * a[10] - a[2] * a[8]) * id;
    r[6] = (a[2] * a[4] - a[0] * a[6]) * id;
    r[8] = (a[4] * a[9] - a[5] * a[8]) * id;
    r[9] = (a[1] * a[8] - a[0] * a[9]) * id;
    r[10] = (a[0] * a[5] - a[1] * a[4]) * id;
    for (int i = 0; i < 3; i++)
        r[i * 4 + 3] = -(r[i * 4] * a[3] + r[i * 4 + 1] * a[7] + r[i * 4 + 2] * a[11]);
    memcpy(out, r, sizeof r);
    return d;
}

static InterpQuat qnorm(InterpQuat q)
{
    float v[4] = {q.x, q.y, q.z, q.w}, n = len_n(v, 4);
    if (n > 0.0f && isfinite(n)) {
        float in = 1.0f / n;
        q.x *= in; q.y *= in; q.z *= in; q.w *= in;
    } else {
        q.x = q.y = q.z = 0.0f; q.w = 1.0f;
    }
    return q;
}

InterpQuat interp_quat_from_rot(const float m[12])
{
#define R(r, c) m[(r) * 4 + (c)]
    InterpQuat q;
    float tr = R(0, 0) + R(1, 1) + R(2, 2), s;
    if (tr > 0.0f) {
        s = sqrtf(tr + 1.0f) * 2.0f;
        q.w = 0.25f * s;
        q.x = (R(2, 1) - R(1, 2)) / s;
        q.y = (R(0, 2) - R(2, 0)) / s;
        q.z = (R(1, 0) - R(0, 1)) / s;
    } else if (R(0, 0) > R(1, 1) && R(0, 0) > R(2, 2)) {
        s = sqrtf(1.0f + R(0, 0) - R(1, 1) - R(2, 2)) * 2.0f;
        q.w = (R(2, 1) - R(1, 2)) / s;
        q.x = 0.25f * s;
        q.y = (R(0, 1) + R(1, 0)) / s;
        q.z = (R(0, 2) + R(2, 0)) / s;
    } else if (R(1, 1) > R(2, 2)) {
        s = sqrtf(1.0f + R(1, 1) - R(0, 0) - R(2, 2)) * 2.0f;
        q.w = (R(0, 2) - R(2, 0)) / s;
        q.x = (R(0, 1) + R(1, 0)) / s;
        q.y = 0.25f * s;
        q.z = (R(1, 2) + R(2, 1)) / s;
    } else {
        s = sqrtf(1.0f + R(2, 2) - R(0, 0) - R(1, 1)) * 2.0f;
        q.w = (R(1, 0) - R(0, 1)) / s;
        q.x = (R(0, 2) + R(2, 0)) / s;
        q.y = (R(1, 2) + R(2, 1)) / s;
        q.z = 0.25f * s;
    }
#undef R
    return qnorm(q);
}

void interp_rot_from_quat(InterpQuat q, float m[12])
{
    float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    m[0] = 1.0f - 2.0f * (yy + zz); m[1] = 2.0f * (xy - wz);        m[2] = 2.0f * (xz + wy);
    m[4] = 2.0f * (xy + wz);        m[5] = 1.0f - 2.0f * (xx + zz); m[6] = 2.0f * (yz - wx);
    m[8] = 2.0f * (xz - wy);        m[9] = 2.0f * (yz + wx);        m[10] = 1.0f - 2.0f * (xx + yy);
}

InterpQuat interp_quat_slerp(InterpQuat q0, InterpQuat q1, float alpha)
{
    if (!(alpha > 0.0f))
        return q0;
    if (alpha >= 1.0f)
        return q1;
    float d = q0.x * q1.x + q0.y * q1.y + q0.z * q1.z + q0.w * q1.w;
    if (d < 0.0f) { /* shortest arc: q and -q are the same rotation */
        d = -d;
        q1.x = -q1.x; q1.y = -q1.y; q1.z = -q1.z; q1.w = -q1.w;
    }
    float w0, w1;
    if (d > INTERP_NLERP_DOT) {
        w0 = 1.0f - alpha;
        w1 = alpha;
    } else { /* theta from its sine |q1 - d q0| and cosine d */
        float perp[4] = {q1.x - d * q0.x, q1.y - d * q0.y, q1.z - d * q0.z, q1.w - d * q0.w};
        float th = angle_sc(len_n(perp, 4), d), s = sinf(th);
        w0 = sinf((1.0f - alpha) * th) / s;
        w1 = sinf(alpha * th) / s;
    }
    InterpQuat r = {w0 * q0.x + w1 * q1.x, w0 * q0.y + w1 * q1.y, w0 * q0.z + w1 * q1.z, w0 * q0.w + w1 * q1.w};
    return qnorm(r);
}

/* ---------------------------------------------------------------- TRS */

InterpResult interp_trs_decompose(const float m[12], InterpTRS *out)
{
    if (!finite_n(m, 12))
        return INTERP_CUT_NONFINITE;
    float rot[12] = {0}, det = det3(m);
    if (!isfinite(det))
        return INTERP_CUT_NONFINITE;
    for (int j = 0; j < 3; j++) {
        float c[3] = {m[j], m[4 + j], m[8 + j]};
        float s = len3(c);
        if (!(s >= INTERP_MIN_SCALE))
            return INTERP_CUT_DEGENERATE;
        if (j == 0 && det < 0.0f)
            s = -s; /* mirrored: carried by the x axis, R stays a proper rotation */
        out->s[j] = s;
        for (int r = 0; r < 3; r++)
            rot[r * 4 + j] = c[r] / s;
    }
    out->t[0] = m[3]; out->t[1] = m[7]; out->t[2] = m[11];
    for (int i = 0; i < 3; i++)
        for (int j = i + 1; j < 3; j++) {
            float d = rot[i] * rot[j] + rot[4 + i] * rot[4 + j] + rot[8 + i] * rot[8 + j];
            if (!(fabsf(d) <= INTERP_ORTHO_TOL))
                return INTERP_CUT_SHEAR;
        }
    out->q = interp_quat_from_rot(rot);
    return 0;
}

void interp_trs_compose(const InterpTRS *trs, float m[12])
{
    interp_rot_from_quat(trs->q, m);
    for (int r = 0; r < 3; r++) {
        for (int j = 0; j < 3; j++)
            m[r * 4 + j] *= trs->s[j];
        m[r * 4 + 3] = trs->t[r];
    }
}

void interp_trs_lerp(const InterpTRS *a, const InterpTRS *b, float alpha, InterpTRS *out)
{
    if (!(alpha > 0.0f)) { /* endpoints exactly (a + (b - a) * 1 need not be b) */
        *out = *a;
        return;
    }
    if (alpha >= 1.0f) {
        *out = *b;
        return;
    }
    out->q = interp_quat_slerp(a->q, b->q, alpha);
    for (int i = 0; i < 3; i++) {
        out->s[i] = lerpf(a->s[i], b->s[i], alpha);
        out->t[i] = lerpf(a->t[i], b->t[i], alpha);
    }
}

/* decompose both ends and apply the rigid guards; max_dist <= 0 skips the teleport guard */
static InterpResult trs_pair(const float m0[12], const float m1[12], float max_dist, InterpTRS *a, InterpTRS *b)
{
    InterpResult r = interp_trs_decompose(m0, a) | interp_trs_decompose(m1, b);
    if (r)
        return r;
    if ((a->s[0] < 0.0f) != (b->s[0] < 0.0f))
        r |= INTERP_CUT_HANDEDNESS;
    for (int j = 0; j < 3; j++) {
        float s0 = fabsf(a->s[j]), s1 = fabsf(b->s[j]);
        if (s1 > s0 * INTERP_MAX_SCALE_RATIO || s0 > s1 * INTERP_MAX_SCALE_RATIO)
            r |= INTERP_CUT_SCALE_JUMP;
    }
    if (max_dist > 0.0f) {
        float d[3] = {b->t[0] - a->t[0], b->t[1] - a->t[1], b->t[2] - a->t[2]};
        if (!(len3(d) <= max_dist))
            r |= INTERP_CUT_TELEPORT;
    }
    return r;
}

InterpResult interp_rigid(const float prev[12], const float curr[12], float alpha, float out[12])
{
    if (!finite_n(prev, 12) || !finite_n(curr, 12)) {
        memcpy(out, curr, M34_BYTES);
        return INTERP_CUT_NONFINITE;
    }
    if (memcmp(prev, curr, M34_BYTES) == 0) {
        memcpy(out, curr, M34_BYTES);
        return INTERP_SAME;
    }
    InterpTRS a, b, m;
    InterpResult r = trs_pair(prev, curr, INTERP_RIGID_MAX_DIST, &a, &b);
    alpha = clamp01(alpha);
    if (r || alpha == 1.0f) {
        memcpy(out, curr, M34_BYTES);
        return r;
    }
    if (alpha == 0.0f) {
        memcpy(out, prev, M34_BYTES);
        return 0;
    }
    interp_trs_lerp(&a, &b, alpha, &m);
    interp_trs_compose(&m, out);
    if (!finite_n(out, 12)) {
        memcpy(out, curr, M34_BYTES);
        return INTERP_CUT_NONFINITE;
    }
    return 0;
}

/* ---------------------------------------------------------------- camera */

/* rows of R orthonormal and det > 0 (a proper rotation) */
static int view_ok(const float v[12])
{
    for (int i = 0; i < 3; i++) {
        if (!finite3(v + i * 4) || !isfinite(v[i * 4 + 3]))
            return 0;
        for (int j = i; j < 3; j++) {
            float d = dot3(v + i * 4, v + j * 4) - (i == j ? 1.0f : 0.0f);
            if (!(fabsf(d) <= INTERP_ORTHO_TOL))
                return 0;
        }
    }
    return det3(v) > 0.0f;
}

static void view_eye(const float v[12], float e[3]) /* E = -R^T t */
{
    for (int c = 0; c < 3; c++)
        e[c] = -(v[c] * v[3] + v[4 + c] * v[7] + v[8 + c] * v[11]);
}
void interp_view_eye(const float v[12], float e[3]) { view_eye(v, e); }

void interp_view_motion(const float prev[12], const float curr[12], float *eye_dist, float *fwd_deg)
{
    if (!finite_n(prev, 12) || !finite_n(curr, 12)) {
        *eye_dist = *fwd_deg = NAN;
        return;
    }
    float e0[3], e1[3];
    view_eye(prev, e0);
    view_eye(curr, e1);
    float d[3] = {e1[0] - e0[0], e1[1] - e0[1], e1[2] - e0[2]};
    *eye_dist = len3(d);
    const float *f0 = prev + 8, *f1 = curr + 8;
    float c[3] = {f0[1] * f1[2] - f0[2] * f1[1], f0[2] * f1[0] - f0[0] * f1[2], f0[0] * f1[1] - f0[1] * f1[0]};
    *fwd_deg = angle_sc(len3(c), dot3(f0, f1)) * (180.0f / PI_F);
}

static int proj_persp(const float *p) { return fabsf(p[14]) > fabsf(p[15]); }

static int focal_jump(float f0, float f1)
{
    return !(f0 > 0.0f && f1 > 0.0f) || f1 > f0 * INTERP_MAX_FOCAL_RATIO || f0 > f1 * INTERP_MAX_FOCAL_RATIO;
}

/* a clip axis turned (its xy direction, the screen axis it feeds; lengths > 0): beyond INTERP_PROJ_MIN_AXIS_DOT, a
   reflection (one row negated) or a rotated / flipped screen (both negated: equal focal lengths, a zero midpoint) */
static int axis_turn(const float *r0, const float *r1)
{
    return !(r0[0] * r1[0] + r0[1] * r1[1] >= INTERP_PROJ_MIN_AXIS_DOT * len_n(r0, 2) * len_n(r1, 2));
}

/* the w rows differ (beyond INTERP_PROJ_W_TOL of their largest entry), or one is zero: the same point would divide by
   another w (the opposite sign: w 0 at the midpoint) */
static int w_row_differs(const float *a, const float *b)
{
    float m = 0.0f;
    for (int k = 0; k < 4; k++)
        m = fmaxf(m, fmaxf(fabsf(a[k]), fabsf(b[k])));
    if (!(m > 0.0f))
        return 1;
    for (int k = 0; k < 4; k++)
        if (!(fabsf(a[k] - b[k]) <= m * INTERP_PROJ_W_TOL))
            return 1;
    return 0;
}

/* the projection pair is not one camera's (finite input): an orthographic / perspective flip, another w row, a focal
   jump or a turned clip axis. 3DS projections are rotated 90 degrees: the focal of each clip axis is the length of its
   xy */
static int proj_cut(const float *p0, const float *p1)
{
    return proj_persp(p0) != proj_persp(p1) || w_row_differs(p0 + 12, p1 + 12) ||
           focal_jump(len_n(p0, 2), len_n(p1, 2)) || focal_jump(len_n(p0 + 4, 2), len_n(p1 + 4, 2)) ||
           axis_turn(p0, p1) || axis_turn(p0 + 4, p1 + 4);
}

InterpResult interp_view_cut(const float prev[12], const float curr[12], const float *proj0, const float *proj1,
                             InterpResult latch)
{
    InterpResult r = latch & (INTERP_CUT_PENDING | INTERP_CUT_NONCONSEC);
    if (!finite_n(prev, 12) || !finite_n(curr, 12) || (proj0 && !finite_n(proj0, 16)) ||
        (proj1 && !finite_n(proj1, 16)))
        return r | INTERP_CUT_NONFINITE;
    if (!view_ok(prev) || !view_ok(curr))
        return r | INTERP_CUT_SHEAR;
    float e0[3], e1[3];
    view_eye(prev, e0);
    view_eye(curr, e1);
    float d[3] = {e1[0] - e0[0], e1[1] - e0[1], e1[2] - e0[2]};
    if (!finite3(d))
        return r | INTERP_CUT_NONFINITE;
    if (!(len3(d) <= INTERP_CAM_MAX_EYE_DIST))
        r |= INTERP_CUT_TELEPORT;
    if (!(dot3(prev + 8, curr + 8) >= INTERP_CAM_MIN_FWD_DOT)) /* row 2 = the view z axis in world */
        r |= INTERP_CUT_TURN;
    if (proj0 && proj1 && proj_cut(proj0, proj1))
        r |= INTERP_CUT_PROJ;
    return r;
}

InterpResult interp_view(const float prev[12], const float curr[12], float alpha, float out[12])
{
    InterpResult r = finite_n(prev, 12) && finite_n(curr, 12) ? 0 : INTERP_CUT_NONFINITE;
    if (!r && memcmp(prev, curr, M34_BYTES) == 0) {
        memcpy(out, curr, M34_BYTES);
        return INTERP_SAME;
    }
    if (!r)
        r = interp_view_cut(prev, curr, NULL, NULL, 0);
    alpha = clamp01(alpha);
    if (r || alpha == 1.0f) {
        memcpy(out, curr, M34_BYTES);
        return r;
    }
    if (alpha == 0.0f) {
        memcpy(out, prev, M34_BYTES);
        return 0;
    }
    float e0[3], e1[3], e[3];
    view_eye(prev, e0);
    view_eye(curr, e1);
    for (int i = 0; i < 3; i++)
        e[i] = lerpf(e0[i], e1[i], alpha);
    interp_rot_from_quat(interp_quat_slerp(interp_quat_from_rot(prev), interp_quat_from_rot(curr), alpha), out);
    for (int r_ = 0; r_ < 3; r_++)
        out[r_ * 4 + 3] = -dot3(out + r_ * 4, e);
    if (!finite_n(out, 12)) {
        memcpy(out, curr, M34_BYTES);
        return INTERP_CUT_NONFINITE;
    }
    return 0;
}

InterpResult interp_proj(const float prev[16], const float curr[16], float alpha, float out[16])
{
    if (!finite_n(prev, 16) || !finite_n(curr, 16)) {
        memcpy(out, curr, 16 * sizeof(float));
        return INTERP_CUT_NONFINITE;
    }
    if (memcmp(prev, curr, 16 * sizeof(float)) == 0) {
        memcpy(out, curr, 16 * sizeof(float));
        return INTERP_SAME;
    }
    if (proj_cut(prev, curr)) {
        memcpy(out, curr, 16 * sizeof(float));
        return INTERP_CUT_PROJ;
    }
    alpha = clamp01(alpha);
    if (alpha == 1.0f) {
        memcpy(out, curr, 16 * sizeof(float));
        return 0;
    }
    /* the clip xy rows (focal and lens shift) only: the depth and w rows stay the current ones, which the replay's fog
       LUT (func_003FBEE8, from the depth coefficients) and polygon offset were made for (review F1) */
    for (int i = 0; i < 8; i++)
        out[i] = alpha == 0.0f ? prev[i] : lerpf(prev[i], curr[i], alpha);
    memcpy(out + 8, curr + 8, 8 * sizeof(float));
    if (!finite_n(out, 8)) { /* (a convex mix of in-range values stays in range: kept as every evaluator checks) */
        memcpy(out, curr, 16 * sizeof(float));
        return INTERP_CUT_NONFINITE;
    }
    return 0;
}

/* ---------------------------------------------------------------- hierarchy */

/* The skeleton pair while interp_skel_prepare_ex classifies it. */
typedef struct {
    const InterpSkel *s;
    InterpBone *bones;
    int use_rec;     /* records at both ends, mode 0 or 1: scale identity and degenerate scales */
    int ssc_mode;    /* ... and mode 1: segment scale compensation */
    int vr;          /* the model is usable as the virtual root */
    float minv[2][12];
} SkelCtx;

static const float *skel_w(const InterpSkel *s, int k, int b) { return (k ? s->w1 : s->w0) + b * 12; }
static const InterpBoneRec *skel_rec(const InterpSkel *s, int k, int b) { return (k ? s->rec1 : s->rec0) + b; }

/* the effective record scale S~: S, or (1, 1, 1) when both scale-identity bits are set (the game skips S) */
static void eff_scale(const InterpBoneRec *r, float s[3])
{
    if ((r->flags & INTERP_BONEREC_SCALE_ONE) == INTERP_BONEREC_SCALE_ONE)
        s[0] = s[1] = s[2] = 1.0f;
    else
        memcpy(s, r->s, 3 * sizeof(float));
}

static int degenerate3(const float s[3])
{
    return !(fabsf(s[0]) >= INTERP_MIN_SCALE && fabsf(s[1]) >= INTERP_MIN_SCALE && fabsf(s[2]) >= INTERP_MIN_SCALE);
}

/* the 3x3 part's column lengths (the accumulated scale of a mode-2 world matrix) differ by more than 1e-3 relative */
static int nonuniform3(const float m[12])
{
    float l[3];
    for (int j = 0; j < 3; j++)
        l[j] = sqrtf(m[j] * m[j] + m[4 + j] * m[4 + j] + m[8 + j] * m[8 + j]);
    float lo = fminf(l[0], fminf(l[1], l[2])), hi = fmaxf(l[0], fmaxf(l[1], l[2]));
    return !(hi - lo <= 1e-3f * hi);
}

/* |M t| <= INTERP_RIGID_MAX_DIST for the 3x3 part of m: a local offset change measured in world units */
static int offset_ok(const float m[12], const InterpTRS *a, const InterpTRS *b)
{
    float dl[3] = {b->t[0] - a->t[0], b->t[1] - a->t[1], b->t[2] - a->t[2]}, dw[3];
    for (int k = 0; k < 3; k++)
        dw[k] = dot3(m + k * 4, dl);
    return len3(dw) <= INTERP_RIGID_MAX_DIST;
}

/* the record local [R | t'] of an INTERP_COLLAPSE_UFRAME bone at end k: t' = S~[p] (.) t under an SSC link,
 * the identity for a root with both INTERP_BONEREC_LOCAL_ONE bits (func_00676BF4.c:112) */
static void ufr_local(const SkelCtx *c, const InterpBone *e, int k, float loc[12])
{
    const InterpBoneRec *r = skel_rec(c->s, k, e->bone);
    if (e->parent >= c->s->nbones && (r->flags & INTERP_BONEREC_LOCAL_ONE) == INTERP_BONEREC_LOCAL_ONE) {
        static const float id[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        memcpy(loc, id, M34_BYTES);
    } else
        memcpy(loc, r->local, M34_BYTES);
    if (e->attach == INTERP_ATTACH_SSC) {
        const float *ps = k ? e->ps1 : e->ps0;
        for (int i = 0; i < 3; i++)
            loc[i * 4 + 3] *= ps[i];
    }
}

static InterpResult unscaled_frame(const SkelCtx *c, int b, int k, int depth, float u[12]);

/* the frame a bone hangs off at end k: the model, W[p], or (SSC) the parent's unscaled frame U[p] */
static InterpResult attach_frame(const SkelCtx *c, const InterpBone *e, int k, int depth, float f[12])
{
    switch (e->attach) {
    case INTERP_ATTACH_MODEL:
        memcpy(f, k ? c->s->model1 : c->s->model0, M34_BYTES);
        return 0;
    case INTERP_ATTACH_PARENT:
        memcpy(f, skel_w(c->s, k, e->parent), M34_BYTES);
        return 0;
    case INTERP_ATTACH_SSC:
        return unscaled_frame(c, e->parent, k, depth, f);
    default:
        return INTERP_CUT_DEGENERATE_SSC; /* a world root: its frame is model * [R | t], no model */
    }
}

/* U[b] at end k. A visible bone: W[b] diag(1 / S~[b]) (func_006772EC.c:146-163). A zero-scale
 * (INTERP_COLLAPSE_UFRAME) bone: its frame times its record local [R | t'] (func_006772EC.c:115-145 builds U
 * that way before the scale pass), recursively up a chain of zero-scale SSC parents. Either is range-checked:
 * the division can leave the INTERP_MAX_ABS range (1e10 / 1e-4), and an out-of-range frame's determinant
 * overflows to inf, which passes the |det| test with a zero inverse. */
static InterpResult unscaled_frame(const SkelCtx *c, int b, int k, int depth, float u[12])
{
    const InterpBone *e = &c->bones[c->bones[b].slot];
    if (e->collapse == INTERP_COLLAPSE_NOFRAME)
        return e->ucut;
    if (e->collapse != INTERP_COLLAPSE_UFRAME) {
        const float *w = skel_w(c->s, k, b);
        float sc[3];
        eff_scale(skel_rec(c->s, k, b), sc);
        for (int r = 0; r < 3; r++) {
            for (int j = 0; j < 3; j++)
                u[r * 4 + j] = w[r * 4 + j] / sc[j];
            u[r * 4 + 3] = w[r * 4 + 3];
        }
        return finite_n(u, 12) ? 0 : INTERP_CUT_NONFINITE;
    }
    if (depth >= INTERP_UFRAME_DEPTH)
        return INTERP_CUT_DEGENERATE_SSC;
    float f[12], loc[12];
    InterpResult r = attach_frame(c, e, k, depth + 1, f);
    if (r)
        return r;
    ufr_local(c, e, k, loc);
    interp_mtx34_mul(f, loc, u);
    return finite_n(u, 12) ? 0 : INTERP_CUT_NONFINITE;
}

/* an INTERP_COLLAPSE_UFRAME bone: decompose its record locals [R | t'] at both ends and guard them like a
 * child's local (the jump guard through its frame at curr); 0, or the bits that make it NOFRAME */
static InterpResult ufr_prepare(const SkelCtx *c, InterpBone *e, InterpResult flip)
{
    if (flip)
        return flip;
    if (e->attach == INTERP_ATTACH_WORLD)
        return INTERP_CUT_DEGENERATE_SSC;
    float l0[12], l1[12], f1[12];
    ufr_local(c, e, 0, l0);
    ufr_local(c, e, 1, l1);
    if (!finite_n(l0, 12) || !finite_n(l1, 12))
        return INTERP_CUT_NONFINITE;
    InterpResult r = trs_pair(l0, l1, 0.0f, &e->a, &e->b);
    if (r)
        return r;
    r = attach_frame(c, e, 1, 0, f1);
    if (r)
        return r;
    return offset_ok(f1, &e->a, &e->b) ? 0 : INTERP_CUT_TELEPORT;
}

/* the head of a collapsed subtree (its parent visible, or a root): invert the frame it hangs off at curr into
 * e->cinv and return 1. 0 with *fail = 0 when the subtree is simply w1: the head is bit-identical (static even
 * under a moving model, refinement 2, and so is its subtree), or the frame is static (no motion to carry) or the
 * world (a root without the model). 0 with *fail = the reason when the frame moves but cannot carry it: a link
 * that composes differently at the ends (its SSC bit, or a sign of S~[p] on an SSC link, flips), a model that failed
 * its guard, a non-finite or singular frame. w1 would then detach from the moving frame: the caller cuts when a bone
 * of the subtree is visible at curr. */
static int carry_prepare(const SkelCtx *c, InterpBone *e, InterpResult flip, InterpResult mguard, InterpResult *fail)
{
    const InterpSkel *s = c->s;
    float f1[12];
    *fail = 0;
    if (e->same)
        return 0;
    if (e->attach == INTERP_ATTACH_MODEL) {
        if (memcmp(s->model0, s->model1, M34_BYTES) == 0)
            return 0;
        if (mguard) {
            *fail = mguard;
            return 0;
        }
        memcpy(e->cinv, c->minv[1], M34_BYTES);
        return 1;
    }
    if (e->attach == INTERP_ATTACH_WORLD)
        return 0;
    const InterpBone *pe = &c->bones[c->bones[e->parent].slot];
    if (pe->same && (e->attach == INTERP_ATTACH_PARENT || memcmp(e->ps0, e->ps1, sizeof e->ps0) == 0))
        return 0; /* W[p] (and S~[p]) bit-identical: a static frame */
    if (flip) { /* the link composes differently at the ends (an SSC bit or a sign of S~[p] flips): no one frame */
        *fail = flip;
        return 0;
    }
    if (e->attach == INTERP_ATTACH_PARENT) {
        memcpy(f1, skel_w(s, 1, e->parent), M34_BYTES);
    } else { /* SSC: U[p]1 = W[p]1 diag(1 / S~[p]1) (the parent is visible) */
        if ((*fail = unscaled_frame(c, e->parent, 1, 0, f1)))
            return 0;
    }
    if (fabsf(interp_mtx34_inverse(f1, e->cinv)) >= INTERP_MIN_PARENT_DET)
        return 1;
    *fail = INTERP_CUT_SINGULAR;
    return 0;
}

InterpResult interp_skel_prepare_ex(const InterpSkel *s, InterpBone *bones, InterpSkelInfo *info)
{
    memset(info, 0, sizeof *info);
    info->cut_bone = -1;
    const int nbones = s->nbones;
    const uint16_t *parent = s->parent;
    if (nbones <= 0 || nbones > 0xFFFF)
        return nbones == 0 ? INTERP_SAME : INTERP_CUT_HIERARCHY;
    if (!finite_n(s->w0, nbones * 12) || !finite_n(s->w1, nbones * 12))
        return INTERP_CUT_NONFINITE;
    SkelCtx c = {s, bones, s->rec0 && s->rec1 && (s->mode == 0 || s->mode == 1), 0, 0, {{0}}};
    c.ssc_mode = c.use_rec && s->mode == 1;
    if (c.use_rec)
        for (int b = 0; b < nbones; b++) { /* the scale the game reads (none under both identity bits) */
            float s0[3], s1[3];
            eff_scale(&s->rec0[b], s0);
            eff_scale(&s->rec1[b], s1);
            if (!finite3(s0) || !finite3(s1))
                return INTERP_CUT_NONFINITE;
        }
    const uint16_t none = 0xFFFF;
    for (int b = 0; b < nbones; b++)
        bones[b].slot = none;
    /* topological order (one pass for the usual parent-before-child layout); no progress = a cycle */
    int placed = 0;
    while (placed < nbones) {
        int before = placed;
        for (int b = 0; b < nbones; b++) {
            if (bones[b].slot != none)
                continue;
            int p = parent[b];
            if (p < nbones && bones[p].slot == none)
                continue;
            bones[b].slot = (uint16_t)placed;
            bones[placed].bone = (uint16_t)b;
            placed++;
        }
        if (placed == before)
            return INTERP_CUT_HIERARCHY;
    }
    /* the virtual root: an invertible model (a clean TRS pair with its rigid guards, unless it is static) */
    InterpResult mguard = 0;
    const int have_model = s->model0 && s->model1;
    if (have_model && finite_n(s->model0, 12) && finite_n(s->model1, 12) &&
        fabsf(interp_mtx34_inverse(s->model0, c.minv[0])) >= INTERP_MIN_PARENT_DET &&
        fabsf(interp_mtx34_inverse(s->model1, c.minv[1])) >= INTERP_MIN_PARENT_DET) {
        info->model_same = memcmp(s->model0, s->model1, M34_BYTES) == 0;
        if (info->model_same)
            c.vr = 1;
        else {
            mguard = trs_pair(s->model0, s->model1, INTERP_RIGID_MAX_DIST, &info->ma, &info->mb);
            c.vr = !(mguard & (INTERP_CUT_NONFINITE | INTERP_CUT_DEGENERATE | INTERP_CUT_SHEAR));
        }
    }
    InterpResult r = 0;
    int all_same = 1;
    const int have_rec = s->rec0 && s->rec1;
    for (int i = 0; i < nbones && !r; i++) {
        InterpBone *e = &bones[i];
        const int b = e->bone, p = parent[b], root = p >= nbones;
        const float *m0 = s->w0 + b * 12, *m1 = s->w1 + b * 12;
        const InterpBone *pe = root ? NULL : &bones[bones[p].slot];
        int cut_model = 0;
        /* a callback root (plan F7 (b); func_00676F18.c:96-100, 188-190): the model's callback may overwrite its
         * world matrix, so it never takes the model */
        const int cbroot = root && have_rec &&
                           ((skel_rec(s, 0, b)->flags | skel_rec(s, 1, b)->flags) & INTERP_BONEREC_CALLBACK);
        if (cbroot)
            info->cb_root++;
        e->parent = (uint16_t)p;
        e->attach = root ? INTERP_ATTACH_WORLD : INTERP_ATTACH_PARENT;
        e->collapse = INTERP_COLLAPSE_NONE;
        e->ucut = 0;
        e->cfail = 0;
        e->carry = 0xFFFF;
        e->pad = 0;
        memset(e->ps0, 0, sizeof e->ps0);
        memset(e->ps1, 0, sizeof e->ps1);
        /* mode 1 (func_006772EC.c:80-84): an end composes SSC when the child has the SSC bit and the parent is
         * not scale-identity there, else plainly. A plain end under a scale-identity parent is SSC with
         * S~[p] = (1, 1, 1), so the link is SSC when one end is and the other is SSC or scale-identity; a
         * plain end under a scaled parent against an SSC end is a flip */
        InterpResult flip = 0;
        if (c.ssc_mode && !root) {
            const uint32_t one = INTERP_BONEREC_SCALE_ONE;
            int pid0 = (skel_rec(s, 0, p)->flags & one) == one, pid1 = (skel_rec(s, 1, p)->flags & one) == one;
            int s0 = (skel_rec(s, 0, b)->flags & INTERP_BONEREC_SSC) && !pid0;
            int s1 = (skel_rec(s, 1, b)->flags & INTERP_BONEREC_SSC) && !pid1;
            if ((s0 || s1) && (s0 || pid0) && (s1 || pid1)) {
                e->attach = INTERP_ATTACH_SSC;
                eff_scale(skel_rec(s, 0, p), e->ps0);
                eff_scale(skel_rec(s, 1, p), e->ps1);
            } else if (s0 || s1)
                flip = INTERP_CUT_SSC_FLIP;
        }
        /* the sign of the parent scale must hold between the ends (the lerp divides by it), unless the
         * child hangs off a zero-scale parent's rebuilt frame (no division) */
        if (e->attach == INTERP_ATTACH_SSC && pe->collapse == INTERP_COLLAPSE_NONE)
            for (int j = 0; j < 3; j++)
                if (signbit(e->ps0[j]) != signbit(e->ps1[j]))
                    flip = INTERP_CUT_SSC_FLIP;
        /* degenerate scales: the bone's W is collapsed when its own S~ or its unscaled frame is; its frame is
         * collapsed when its parent's W is (a plain link) or its parent's frame is (an SSC link). A flipped link
         * takes its SSC end's reading: a child visible there (under a zero-scale parent's intact frame) is not
         * collapsed, so it reaches the INTERP_CUT_SSC_FLIP below. Under a zero-scale parent that appears (visible
         * at curr), the SSC reading collapses too (plan F2 (a)): the parent shows its curr pose from alpha 0+, so
         * its whole subtree is carried with it, joints closed */
        if (c.use_rec) {
            float s0[3], s1[3];
            eff_scale(skel_rec(s, 0, b), s0);
            eff_scale(skel_rec(s, 1, b), s1);
            int ucol = 0;
            if (!root && pe->collapse != INTERP_COLLAPSE_NONE) {
                float ps1[3];
                eff_scale(skel_rec(s, 1, p), ps1);
                ucol = pe->collapse == INTERP_COLLAPSE_CHAIN || !(e->attach == INTERP_ATTACH_SSC || flip) ||
                       !degenerate3(ps1);
            }
            if (ucol)
                e->collapse = INTERP_COLLAPSE_CHAIN;
            else if (degenerate3(s0) || degenerate3(s1))
                e->collapse = INTERP_COLLAPSE_UFRAME;
        }
        if (root && c.vr && !cbroot && e->collapse == INTERP_COLLAPSE_UFRAME)
            e->attach = INTERP_ATTACH_MODEL; /* U[root] = model * [R | t] */
        /* a bit-identical root is static even under a moving model: it may not hang off the model at all
         * (the 00676F18 callback variant), and the model-relative path would move it mid-frame */
        e->same = memcmp(m0, m1, M34_BYTES) == 0 && (root || pe->same);
        if (!e->same && e->collapse != INTERP_COLLAPSE_NONE)
            info->collapsed++;
        if (e->collapse == INTERP_COLLAPSE_UFRAME) {
            /* invisible itself, but its SSC children hang off its unscaled frame */
            e->ucut = ufr_prepare(&c, e, flip);
            if (!e->ucut && e->attach == INTERP_ATTACH_MODEL)
                e->ucut = mguard;
            if (e->ucut)
                e->collapse = INTERP_COLLAPSE_NOFRAME;
            else if (e->attach == INTERP_ATTACH_MODEL)
                info->vroot = 1;
        }
        if (e->collapse != INTERP_COLLAPSE_NONE) {
            if (!root && pe->collapse != INTERP_COLLAPSE_NONE) {
                e->carry = pe->carry; /* inside a collapsed subtree: carried by its head, */
                e->cfail = pe->cfail; /* or w1 with it */
            } else if (carry_prepare(&c, e, flip, mguard, &e->cfail))
                e->carry = (uint16_t)b; /* the head */
            /* a moving frame that cannot carry the subtree: cut when a bone of it is visible at curr through its own
             * frame, the head or a zero-scale bone hanging off an intact unscaled frame below it (an SSC descendant
             * that appears); a CHAIN bone is visible at curr only through such a bone */
            if (e->cfail && e->collapse != INTERP_COLLAPSE_CHAIN) {
                float s1[3];
                eff_scale(skel_rec(s, 1, b), s1);
                if (!degenerate3(s1)) {
                    r = e->cfail;
                    info->cut_bone = e->attach == INTERP_ATTACH_MODEL ? INTERP_SKEL_CUT_MODEL : b;
                }
            }
            if (e->carry != 0xFFFF && bones[bones[e->carry].slot].attach == INTERP_ATTACH_MODEL)
                info->vroot = 1;
        }
        if (e->same || e->collapse != INTERP_COLLAPSE_NONE) {
            if (!e->same)
                all_same = 0;
            continue;
        }
        all_same = 0;
        if (flip) {
            r = flip;
        } else if (root) {
            InterpResult lr = INTERP_CUT_SHEAR;
            if (c.vr && !cbroot) {
                float l0[12], l1[12];
                interp_mtx34_mul(c.minv[0], m0, l0);
                interp_mtx34_mul(c.minv[1], m1, l1);
                lr = trs_pair(l0, l1, 0.0f, &e->a, &e->b);
            }
            if (!(lr & INTERP_CUT_SHEAR)) { /* model-local: L = model^-1 W */
                e->attach = INTERP_ATTACH_MODEL;
                info->vroot = 1;
                r = lr;
                if (!r && mguard) {
                    r = mguard;
                    cut_model = 1;
                } else if (!r && !offset_ok(s->model1, &e->a, &e->b))
                    r = INTERP_CUT_TELEPORT;
            } else { /* the world TRS (a callback root, or the per-root fallback): interp_rigid's guards */
                if (have_model && !cbroot)
                    info->vroot_fallback++;
                r = trs_pair(m0, m1, INTERP_RIGID_MAX_DIST, &e->a, &e->b);
                if (cbroot && r)
                    info->cb_cut++;
                else if (cbroot)
                    info->cb_world++;
            }
        } else if (e->attach == INTERP_ATTACH_PARENT) {
            float inv0[12], inv1[12], l0[12], l1[12];
            if (s->mode == 2 && (nonuniform3(s->w0 + p * 12) || nonuniform3(s->w1 + p * 12))) {
                /* mode 2 (Softimage) composes unscaled world x accumulated scale: under a non-uniform accumulated parent
                 * scale W[p]^-1 W is not the local the game interpolates, even when it decomposes cleanly at both ends */
                r = INTERP_CUT_SHEAR;
            } else if (!(fabsf(interp_mtx34_inverse(s->w0 + p * 12, inv0)) >= INTERP_MIN_PARENT_DET) ||
                       !(fabsf(interp_mtx34_inverse(s->w1 + p * 12, inv1)) >= INTERP_MIN_PARENT_DET)) {
                r = INTERP_CUT_SINGULAR;
            } else {
                interp_mtx34_mul(inv0, m0, l0);
                interp_mtx34_mul(inv1, m1, l1);
                r = trs_pair(l0, l1, 0.0f, &e->a, &e->b);
                /* the local translation's change in world units (through the curr parent): a large one is an
                 * animation discontinuity, not motion, and cuts like a root teleport */
                if (!r && !offset_ok(s->w1 + p * 12, &e->a, &e->b))
                    r = INTERP_CUT_TELEPORT;
            }
        } else { /* SSC: L' = U[p]^-1 W against the parent's unscaled frame */
            float u0[12], u1[12], inv0[12], inv1[12], l0[12], l1[12];
            r = unscaled_frame(&c, p, 0, 0, u0);
            if (!r)
                r = unscaled_frame(&c, p, 1, 0, u1);
            if (!r && (!(fabsf(interp_mtx34_inverse(u0, inv0)) >= INTERP_MIN_PARENT_DET) ||
                       !(fabsf(interp_mtx34_inverse(u1, inv1)) >= INTERP_MIN_PARENT_DET)))
                r = INTERP_CUT_SINGULAR;
            if (!r) {
                interp_mtx34_mul(inv0, m0, l0);
                interp_mtx34_mul(inv1, m1, l1);
                r = trs_pair(l0, l1, 0.0f, &e->a, &e->b);
                if (r & INTERP_CUT_SHEAR) /* the records disagree with W */
                    r = (r & ~INTERP_CUT_SHEAR) | INTERP_CUT_SSC_MISMATCH;
                if (!r && !offset_ok(u1, &e->a, &e->b))
                    r = INTERP_CUT_TELEPORT;
            }
            if (!r) {
                info->ssc++;
                if (pe->collapse == INTERP_COLLAPSE_UFRAME)
                    info->ssc_uframe++;
            }
        }
        if (r)
            info->cut_bone = cut_model ? INTERP_SKEL_CUT_MODEL : b;
    }
    return r ? r : all_same ? INTERP_SAME : 0;
}

/* a collapsed bone at alpha: its curr pose carried by the motion of its subtree head's frame,
 * F(alpha) F1^-1 W1 (the head's parent is visible, so out[parent] is final), or w1 itself. Under an SSC link F is
 * the parent's unscaled frame U[p](alpha) (the part does not inherit the parent's stretch) translated by
 * U[p](alpha) d, d = (S~[p](alpha) / S~[p]1 - 1) (.) tau1, tau1 = U[p]1^-1 o1 = S~[p]1 (.) t (o1 the head's curr
 * origin): the head's origin lands on W[p](alpha) t, where the parent's interpolated scale puts the joint */
static void carry_eval(const InterpSkel *s, const InterpBone *bones, const InterpBone *e, float alpha,
                       const float *mdl, const float *out, float *o)
{
    const float *w1 = s->w1 + e->bone * 12;
    if (e->same || e->carry == 0xFFFF) {
        memcpy(o, w1, M34_BYTES);
        return;
    }
    const InterpBone *h = &bones[bones[e->carry].slot];
    float f[12], d[12];
    if (h->attach == INTERP_ATTACH_MODEL)
        memcpy(f, mdl, M34_BYTES);
    else {
        const float *pf = out + h->parent * 12;
        memcpy(f, pf, M34_BYTES);
        if (h->attach == INTERP_ATTACH_SSC) {
            const float *o1 = s->w1 + h->bone * 12;
            float dl[3];
            for (int j = 0; j < 3; j++) {
                float sj = lerpf(h->ps0[j], h->ps1[j], alpha);
                float tau = h->cinv[j * 4] * o1[3] + h->cinv[j * 4 + 1] * o1[7] + h->cinv[j * 4 + 2] * o1[11] +
                            h->cinv[j * 4 + 3];
                dl[j] = (sj / h->ps1[j] - 1.0f) * tau;
                for (int r = 0; r < 3; r++)
                    f[r * 4 + j] = pf[r * 4 + j] / sj;
            }
            for (int r = 0; r < 3; r++)
                f[r * 4 + 3] += f[r * 4] * dl[0] + f[r * 4 + 1] * dl[1] + f[r * 4 + 2] * dl[2];
        }
    }
    interp_mtx34_mul(f, h->cinv, d);
    interp_mtx34_mul(d, w1, o);
}

InterpResult interp_skel_eval_ex(const InterpSkel *s, const InterpBone *bones, const InterpSkelInfo *info,
                                 float alpha, float *out)
{
    const int nbones = s->nbones;
    if (nbones <= 0)
        return 0;
    alpha = clamp01(alpha);
    if (alpha == 0.0f || alpha == 1.0f) {
        memcpy(out, alpha == 0.0f ? s->w0 : s->w1, (size_t)nbones * M34_BYTES);
        return 0;
    }
    float mdl[12];
    if (info->vroot) {
        if (info->model_same)
            memcpy(mdl, s->model1, M34_BYTES);
        else {
            InterpTRS mt;
            interp_trs_lerp(&info->ma, &info->mb, alpha, &mt);
            interp_trs_compose(&mt, mdl);
        }
    }
    int ufr = 0;
    for (int i = 0; i < nbones; i++) {
        const InterpBone *e = &bones[i];
        float *o = out + e->bone * 12;
        /* an UFRAME bone holds its unscaled frame U(alpha) here until every child has read it */
        if (e->collapse == INTERP_COLLAPSE_UFRAME)
            ufr = 1;
        else if (e->collapse != INTERP_COLLAPSE_NONE) {
            carry_eval(s, bones, e, alpha, mdl, out, o);
            continue;
        } else if (e->same) {
            memcpy(o, s->w1 + e->bone * 12, M34_BYTES);
            continue;
        }
        InterpTRS m;
        interp_trs_lerp(&e->a, &e->b, alpha, &m);
        interp_trs_compose(&m, o);
        if (e->attach == INTERP_ATTACH_MODEL)
            interp_mtx34_mul(mdl, o, o);
        else if (e->attach == INTERP_ATTACH_PARENT) /* the parent precedes in the order: out[parent] is final */
            interp_mtx34_mul(out + e->parent * 12, o, o);
        else if (e->attach == INTERP_ATTACH_SSC) {
            const float *pf = out + e->parent * 12;
            float f[12];
            if (bones[bones[e->parent].slot].collapse != INTERP_COLLAPSE_UFRAME) { /* U[p] = W[p] diag(1 / S~[p]) */
                for (int j = 0; j < 3; j++) {
                    float sj = lerpf(e->ps0[j], e->ps1[j], alpha);
                    for (int r = 0; r < 3; r++)
                        f[r * 4 + j] = pf[r * 4 + j] / sj;
                }
                f[3] = pf[3]; f[7] = pf[7]; f[11] = pf[11];
                pf = f;
            }
            interp_mtx34_mul(pf, o, o);
        }
    }
    if (ufr)
        for (int i = 0; i < nbones; i++)
            if (bones[i].collapse == INTERP_COLLAPSE_UFRAME)
                carry_eval(s, bones, &bones[i], alpha, mdl, out, out + bones[i].bone * 12);
    if (!finite_n(out, nbones * 12)) {
        memcpy(out, s->w1, (size_t)nbones * M34_BYTES);
        return INTERP_CUT_NONFINITE;
    }
    return 0;
}

/* the plain path: no records, no model */
InterpResult interp_skel_prepare(int nbones, const uint16_t *parent, const float *w0, const float *w1,
                                 InterpBone *bones)
{
    InterpSkel s = {nbones, 0, parent, w0, w1, NULL, NULL, NULL, NULL};
    InterpSkelInfo info;
    return interp_skel_prepare_ex(&s, bones, &info);
}

InterpResult interp_skel_eval(int nbones, const InterpBone *bones, const float *w0, const float *w1, float alpha,
                              float *out)
{
    InterpSkel s = {nbones, 0, NULL, w0, w1, NULL, NULL, NULL, NULL};
    InterpSkelInfo info;
    memset(&info, 0, sizeof info);
    return interp_skel_eval_ex(&s, bones, &info, alpha, out);
}

/* ---------------------------------------------------------------- skinned bone palette */

/* func_005683D0's per-sub-mesh palette (sdk/h3d.c): same branch on the skinning byte, same product, checked before it
 * reaches out (interp_math.h) */
int interp_skin_palette(int kind, int nb, const uint16_t *bones, const float *inv_bind, const float *w, int nbones,
                        float *out)
{
    if (!bones || !w || !out || nb < 1 || nb > INTERP_PALETTE_MAX || nbones < 1)
        return INTERP_PAL_REFUSED;
    const int n = (kind & 3) ? nb : 1, smooth = (kind & 3) && (kind & 1);
    if (smooth && !inv_bind)
        return INTERP_PAL_REFUSED;
    for (int i = 0; i < n; i++)
        if (bones[i] >= nbones)
            return INTERP_PAL_REFUSED;
    float pal[INTERP_PALETTE_MAX * 12];
    for (int i = 0; i < n; i++) {
        const float *wb = w + (size_t)bones[i] * 12;
        if (smooth)
            interp_mtx34_mul(wb, inv_bind + i * 12, pal + i * 12);
        else
            memcpy(pal + i * 12, wb, M34_BYTES);
    }
    if (!finite_n(pal, n * 12))
        return INTERP_PAL_NONFINITE;
    memcpy(out, pal, (size_t)n * M34_BYTES);
    return n;
}

/* ---------------------------------------------------------------- lights */

static void to_world_pos(const float v[12], const float p[3], float w[3]) /* R^T (p - t) */
{
    float d[3] = {p[0] - v[3], p[1] - v[7], p[2] - v[11]};
    for (int c = 0; c < 3; c++)
        w[c] = v[c] * d[0] + v[4 + c] * d[1] + v[8 + c] * d[2];
}

static void to_world_dir(const float v[12], const float d[3], float w[3]) /* -R^T d */
{
    for (int c = 0; c < 3; c++)
        w[c] = -(v[c] * d[0] + v[4 + c] * d[1] + v[8 + c] * d[2]);
}

/* the classification both lights share, independent of alpha: 0 = go on */
static InterpResult light_classify(const float v0[12], const float a0[3], const float v1[12], const float a1[3],
                                   const float view_a[12])
{
    if (!finite_n(v0, 12) || !finite_n(v1, 12) || !finite_n(view_a, 12) || !finite3(a0) || !finite3(a1))
        return INTERP_CUT_NONFINITE;
    /* SAME only when the replay view is the producing one too: otherwise the value still has to be
     * taken through world space into view_a */
    if (memcmp(v0, v1, M34_BYTES) == 0 && memcmp(view_a, v1, M34_BYTES) == 0 &&
        memcmp(a0, a1, 3 * sizeof(float)) == 0)
        return INTERP_SAME;
    return view_ok(v0) && view_ok(v1) ? 0 : INTERP_CUT_SHEAR;
}

/* alpha 0 / 1 under the producing view of that end: the captured value exactly. Returns 1 when out is final. */
static int light_endpoint(const float v0[12], const float a0[3], const float v1[12], const float a1[3],
                          const float view_a[12], float alpha, float out[3])
{
    if (alpha == 0.0f && memcmp(view_a, v0, M34_BYTES) == 0) {
        memcpy(out, a0, 3 * sizeof(float));
        return 1;
    }
    if (alpha == 1.0f && memcmp(view_a, v1, M34_BYTES) == 0) {
        memcpy(out, a1, 3 * sizeof(float));
        return 1;
    }
    return 0;
}

static InterpResult light_out(InterpResult r, const float a1[3], float out[3])
{
    if (r)
        memcpy(out, a1, 3 * sizeof(float));
    else if (!finite3(out)) {
        memcpy(out, a1, 3 * sizeof(float));
        r = INTERP_CUT_NONFINITE;
    }
    return r;
}

InterpResult interp_light_pos(const float v0[12], const float pv0[3], const float v1[12], const float pv1[3],
                              const float view_a[12], float alpha, float out[3])
{
    InterpResult r = light_classify(v0, pv0, v1, pv1, view_a);
    if (r)
        return light_out(r, pv1, out);
    float w0[3], w1[3], dw[3], w[3];
    to_world_pos(v0, pv0, w0);
    to_world_pos(v1, pv1, w1);
    for (int i = 0; i < 3; i++)
        dw[i] = w1[i] - w0[i];
    if (!finite3(w0) || !finite3(w1) || !finite3(dw))
        return light_out(INTERP_CUT_NONFINITE, pv1, out);
    if (!(len3(dw) <= INTERP_RIGID_MAX_DIST)) /* a world-space jump (a respawn, a set switch), not motion: E6 */
        return light_out(INTERP_CUT_TELEPORT, pv1, out);
    alpha = clamp01(alpha);
    if (light_endpoint(v0, pv0, v1, pv1, view_a, alpha, out))
        return 0;
    for (int i = 0; i < 3; i++)
        w[i] = alpha == 1.0f ? w1[i] : w0[i] + dw[i] * alpha;
    for (int i = 0; i < 3; i++)
        out[i] = dot3(view_a + i * 4, w) + view_a[i * 4 + 3];
    return light_out(0, pv1, out);
}

InterpResult interp_light_dir(const float v0[12], const float dv0[3], const float v1[12], const float dv1[3],
                              const float view_a[12], float alpha, float out[3])
{
    InterpResult r = light_classify(v0, dv0, v1, dv1, view_a);
    if (r)
        return light_out(r, dv1, out);
    float w0[3], w1[3], w[3];
    to_world_dir(v0, dv0, w0);
    to_world_dir(v1, dv1, w1);
    if (!finite3(w0) || !finite3(w1))
        return light_out(INTERP_CUT_NONFINITE, dv1, out);
    float l0 = len3(w0), l1 = len3(w1);
    if (!(l0 >= INTERP_MIN_SCALE && l1 >= INTERP_MIN_SCALE))
        return light_out(INTERP_CUT_DEGENERATE, dv1, out);
    for (int i = 0; i < 3; i++) {
        w0[i] /= l0;
        w1[i] /= l1;
    }
    float d = dot3(w0, w1), k0, k1;
    if (d < INTERP_ANTIPODAL_DOT) /* no meaningful shortest arc */
        return light_out(INTERP_CUT_ANTIPODAL, dv1, out);
    alpha = clamp01(alpha);
    if (light_endpoint(v0, dv0, v1, dv1, view_a, alpha, out))
        return 0;
    if (alpha == 0.0f || alpha == 1.0f) { /* the recovered endpoint (lerpf(l0, l1, 1) need not be l1) */
        const float *we = alpha == 0.0f ? w0 : w1;
        float le = alpha == 0.0f ? l0 : l1;
        for (int i = 0; i < 3; i++)
            w[i] = we[i] * le;
    } else {
        if (d > INTERP_NLERP_DOT) {
            k0 = 1.0f - alpha;
            k1 = alpha;
        } else { /* theta from its sine |w0 x w1| and cosine d */
            float c[3] = {w0[1] * w1[2] - w0[2] * w1[1], w0[2] * w1[0] - w0[0] * w1[2], w0[0] * w1[1] - w0[1] * w1[0]};
            float th = angle_sc(len3(c), d), s = sinf(th);
            k0 = sinf((1.0f - alpha) * th) / s;
            k1 = sinf(alpha * th) / s;
        }
        for (int i = 0; i < 3; i++)
            w[i] = k0 * w0[i] + k1 * w1[i];
        float lw = len3(w), mag = lerpf(l0, l1, alpha) / lw;
        for (int i = 0; i < 3; i++)
            w[i] *= mag;
    }
    for (int i = 0; i < 3; i++) /* back to view space: d = -R w */
        out[i] = -dot3(view_a + i * 4, w);
    return light_out(0, dv1, out);
}

/* ---------------------------------------------------------------- UV */

InterpResult interp_texmtx(const float prev[12], const float curr[12], int wrap_s, int wrap_t, float alpha,
                           float out[12])
{
    if (!finite_n(prev, 12) || !finite_n(curr, 12)) {
        memcpy(out, curr, M34_BYTES);
        return INTERP_CUT_NONFINITE;
    }
    if (memcmp(prev, curr, M34_BYTES) == 0) {
        memcpy(out, curr, M34_BYTES);
        return INTERP_SAME;
    }
    int rep[2] = {wrap_s == INTERP_WRAP_REPEAT, wrap_t == INTERP_WRAP_REPEAT};
    InterpResult r = 0;
    float d[12];
    for (int i = 0; i < 12; i++) {
        d[i] = curr[i] - prev[i];
        if ((i == 3 && rep[0]) || (i == 7 && rep[1]))
            d[i] -= round_half_away(d[i]); /* the shortest way round the repeat period */
    }
    if (!finite_n(d, 12))
        r |= INTERP_CUT_NONFINITE;
    for (int row = 0; row < 2; row++)
        if (!rep[row] && prev[row * 4 + 3] != curr[row * 4 + 3])
            r |= INTERP_CUT_UV_WRAP;
    alpha = clamp01(alpha);
    if (r || alpha == 1.0f) {
        memcpy(out, curr, M34_BYTES);
        return r;
    }
    if (alpha == 0.0f) {
        memcpy(out, prev, M34_BYTES);
        return 0;
    }
    for (int i = 0; i < 12; i++)
        out[i] = prev[i] + d[i] * alpha;
    if (!finite_n(out, 12)) {
        memcpy(out, curr, M34_BYTES);
        return INTERP_CUT_NONFINITE;
    }
    return 0;
}
