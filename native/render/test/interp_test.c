/* Host test of native/render/interp_math.c, the frame interpolation Phase 1 math core
 * (docs/specs/SPEC-frame-interpolation.md §6.2, §8.3 gates): SLERP, mirrored TRS, the 60 degree
 * parent-local bone hierarchy (zero joint opening, zero length contraction), the V_prod^-1 30 degree
 * orbital point light (zero chord drift, no snap), the antipodal guards, repeat-only UV wrap, the cut
 * latches, and alpha 0 / 1 reproducing the endpoints bit-exactly. Wave 2F.1: H3D scale mode 1 (Maya SSC)
 * against the game's own composition (the spin attack's stretch), zero-scale subtrees and rebuilt
 * unscaled frames (an appearing parent carries its subtree), the model matrix as a virtual root (callback roots
 * stay in world space), and the light jump guard. Wave 2F.2: the skinned bone palette rebuilt as func_005683D0 builds
 * it (bit-exact against the game's mtx34_mul, bone range, out-of-range products, a skinned elbow swing and the spin
 * attack's SSC stretch keeping their joints closed). Built 32- and 64-bit,
 * -Werror, -ffp-contract=off (tools/run_host_tests.sh, native/render/test/build.sh). Reference values are
 * built independently of the code under test (Rodrigues rotations and the game's skeleton composition in
 * double precision). */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../interp_math.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define CHECK_NEAR(a, b, eps) do { double a_ = (a), b_ = (b); checks++; if (!(fabs(a_ - b_) <= (eps))) { \
    fprintf(stderr, "FAIL %s:%d: %s = %.9g, %s = %.9g (eps %g)\n", __FILE__, __LINE__, #a, a_, #b, b_, (double)(eps)); \
    fails++; } } while (0)

#define DEG (3.14159265358979323846 / 180.0)
#define EPS 2e-5 /* single-precision tolerance of a composed result at unit scale */

/* ---- reference builders (double precision, independent of interp_math) ---- */

/* m = [R(axis, deg) * diag(s) | t] */
static void mk(float m[12], double ax, double ay, double az, double deg, const double s[3], const double t[3])
{
    double n = sqrt(ax * ax + ay * ay + az * az), x = ax / n, y = ay / n, z = az / n;
    double c = cos(deg * DEG), sn = sin(deg * DEG), k = 1.0 - c;
    double r[3][3] = {{c + x * x * k, x * y * k - z * sn, x * z * k + y * sn},
                      {y * x * k + z * sn, c + y * y * k, y * z * k - x * sn},
                      {z * x * k - y * sn, z * y * k + x * sn, c + z * z * k}};
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++)
            m[i * 4 + j] = (float)(r[i][j] * s[j]);
        m[i * 4 + 3] = (float)t[i];
    }
}

static const double ONE[3] = {1, 1, 1}, ZERO[3] = {0, 0, 0};

/* camera at eye looking at the origin, y up: rows x, y, z (z = eye direction), t = -R E */
static void look_at(float v[12], double ex, double ey, double ez)
{
    double z[3] = {ex, ey, ez}, n = sqrt(ex * ex + ey * ey + ez * ez);
    for (int i = 0; i < 3; i++) z[i] /= n;
    double x[3] = {z[2], 0, -z[0]}; /* up (0,1,0) x z */
    double nx = sqrt(x[0] * x[0] + x[2] * x[2]);
    x[0] /= nx; x[2] /= nx;
    double y[3] = {z[1] * x[2] - z[2] * x[1], z[2] * x[0] - z[0] * x[2], z[0] * x[1] - z[1] * x[0]};
    const double *rows[3] = {x, y, z}, e[3] = {ex, ey, ez};
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) v[i * 4 + j] = (float)rows[i][j];
        v[i * 4 + 3] = (float)-(rows[i][0] * e[0] + rows[i][1] * e[1] + rows[i][2] * e[2]);
    }
}

static void xform(const float m[12], const float p[3], float o[3])
{
    for (int i = 0; i < 3; i++) o[i] = m[i * 4] * p[0] + m[i * 4 + 1] * p[1] + m[i * 4 + 2] * p[2] + m[i * 4 + 3];
}

static double dist3(const float a[3], const float b[3])
{
    double d0 = a[0] - b[0], d1 = a[1] - b[1], d2 = a[2] - b[2];
    return sqrt(d0 * d0 + d1 * d1 + d2 * d2);
}

/* largest element difference; a NaN anywhere (either side) is an infinite difference */
static double max_diff(const float *a, const float *b, int n)
{
    double m = 0;
    for (int i = 0; i < n; i++) {
        double d = fabs((double)a[i] - b[i]);
        if (d != d) return INFINITY;
        if (d > m) m = d;
    }
    return m;
}

static double col_len(const float m[12], int j)
{
    return sqrt((double)m[j] * m[j] + (double)m[4 + j] * m[4 + j] + (double)m[8 + j] * m[8 + j]);
}

static double det3d(const float m[12])
{
    return (double)m[0] * ((double)m[5] * m[10] - (double)m[6] * m[9]) - (double)m[1] * ((double)m[4] * m[10] - (double)m[6] * m[8]) +
           (double)m[2] * ((double)m[4] * m[9] - (double)m[5] * m[8]);
}

/* rotation angle (degrees) between the rotation parts of two pure-rotation matrices */
static double rot_angle(const float a[12], const float b[12])
{
    double tr = 0;
    for (int i = 0; i < 3; i++)
        for (int k = 0; k < 3; k++) tr += (double)a[k * 4 + i] * b[k * 4 + i]; /* trace(A^T B) */
    double c = (tr - 1.0) / 2.0;
    return acos(c > 1 ? 1 : c < -1 ? -1 : c) / DEG;
}

static double quat_angle(InterpQuat q) { double w = fabs((double)q.w); return 2.0 * acos(w > 1 ? 1 : w) / DEG; }

/* o = a * b (affine 3x4) in double precision, rounded once: the reference for interp_mtx34_mul */
static void mul_ref(const float a[12], const float b[12], float o[12])
{
    double r[12];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 4; j++)
            r[i * 4 + j] = (double)a[i * 4] * b[j] + (double)a[i * 4 + 1] * b[4 + j] + (double)a[i * 4 + 2] * b[8 + j] +
                           (j == 3 ? (double)a[i * 4 + 3] : 0.0);
    for (int i = 0; i < 12; i++) o[i] = (float)r[i];
}

/* ---- primitives: product and inverse against double-precision references (a general axis, so every
 * off-diagonal term matters) ---- */

static void test_mtx_primitives(void)
{
    float a[12], b[12], o[12], ref[12], inv[12];
    mk(a, 1, 2, 3, 37, (const double[]){1.5, 0.7, 2.2}, (const double[]){0.4, -1.3, 2.1});
    mk(b, -2, 0.5, 1, 71, (const double[]){0.8, 1.9, 1.1}, (const double[]){-0.6, 0.9, 1.7});
    interp_mtx34_mul(a, b, o);
    mul_ref(a, b, ref);
    CHECK(max_diff(o, ref, 12) < 4 * EPS);
    CHECK_NEAR(interp_mtx34_inverse(a, inv), det3d(a), 1e-5);
    mul_ref(a, inv, o); /* A * A^-1 = I, computed independently of interp_mtx34_mul */
    const float id[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    CHECK(max_diff(o, id, 12) < 4 * EPS);
    mul_ref(inv, a, o);
    CHECK(max_diff(o, id, 12) < 4 * EPS);
}

/* ---- SLERP ---- */

static void test_slerp(void)
{
    float m0[12], m1[12], m[12] = {0};
    mk(m0, 0, 0, 1, 0, ONE, ZERO);
    mk(m1, 0, 0, 1, 90, ONE, ZERO);
    InterpQuat q0 = interp_quat_from_rot(m0), q1 = interp_quat_from_rot(m1);
    /* constant angular velocity along the great arc, unit norm, the right axis */
    for (int k = 1; k < 8; k++) {
        float a = k / 8.0f;
        InterpQuat q = interp_quat_slerp(q0, q1, a);
        CHECK_NEAR(q.x * (double)q.x + q.y * (double)q.y + q.z * (double)q.z + q.w * (double)q.w, 1.0, 1e-6);
        CHECK_NEAR(quat_angle(q), 90.0 * a, 1e-3);
        CHECK_NEAR(q.x, 0.0, 1e-7);
        CHECK_NEAR(q.y, 0.0, 1e-7);
        float ref[12];
        mk(ref, 0, 0, 1, 90.0 * a, ONE, ZERO);
        interp_rot_from_quat(q, m);
        CHECK(max_diff((float[]){m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10]},
                       (float[]){ref[0], ref[1], ref[2], ref[4], ref[5], ref[6], ref[8], ref[9], ref[10]}, 9) < EPS);
    }
    /* endpoints bit-exact, clamped outside [0, 1] and on NaN */
    InterpQuat e0 = interp_quat_slerp(q0, q1, 0.0f), e1 = interp_quat_slerp(q0, q1, 1.0f);
    CHECK(memcmp(&e0, &q0, sizeof q0) == 0 && memcmp(&e1, &q1, sizeof q1) == 0);
    e0 = interp_quat_slerp(q0, q1, -0.5f); e1 = interp_quat_slerp(q0, q1, 1.5f);
    CHECK(memcmp(&e0, &q0, sizeof q0) == 0 && memcmp(&e1, &q1, sizeof q1) == 0);
    e0 = interp_quat_slerp(q0, q1, NAN);
    CHECK(memcmp(&e0, &q0, sizeof q0) == 0);
    /* tiny angle: the nlerp branch stays on the arc */
    mk(m1, 1, 2, 3, 0.5, ONE, ZERO);
    InterpQuat qs = interp_quat_slerp(q0, interp_quat_from_rot(m1), 0.5f);
    CHECK_NEAR(quat_angle(qs), 0.25, 1e-2);
    /* Shepperd round trip on all four branches (trace > 0, x / y / z dominant) */
    const double axes[4][4] = {{1, 1, 1, 30}, {1, 0.1, 0.1, 170}, {0.1, 1, 0.1, 170}, {0.1, 0.1, 1, 170}};
    for (int i = 0; i < 4; i++) {
        float r[12], back[12] = {0};
        mk(r, axes[i][0], axes[i][1], axes[i][2], axes[i][3], ONE, ZERO);
        interp_rot_from_quat(interp_quat_from_rot(r), back);
        back[3] = r[3]; back[7] = r[7]; back[11] = r[11];
        CHECK(max_diff(r, back, 12) < EPS);
    }
}

/* the shortest-arc (antipodal) guard of the quaternion slerp: q and -q are the same rotation */
static void test_slerp_shortest_arc(void)
{
    float m0[12], m1[12];
    mk(m0, 0, 1, 0, 10, ONE, ZERO);
    mk(m1, 0, 1, 0, 40, ONE, ZERO);
    InterpQuat q0 = interp_quat_from_rot(m0), q1 = interp_quat_from_rot(m1);
    InterpQuat n1 = {-q1.x, -q1.y, -q1.z, -q1.w};
    float a[12] = {0}, b[12] = {0};
    interp_rot_from_quat(interp_quat_slerp(q0, q1, 0.5f), a);
    interp_rot_from_quat(interp_quat_slerp(q0, n1, 0.5f), b);
    a[3] = b[3] = a[7] = b[7] = a[11] = b[11] = 0;
    CHECK(max_diff(a, b, 12) < EPS); /* 25 degrees, not the 205 degree long way */
    float ref[12];
    mk(ref, 0, 1, 0, 25, ONE, ZERO);
    b[3] = ref[3]; b[7] = ref[7]; b[11] = ref[11];
    CHECK(max_diff(b, ref, 12) < EPS);
    /* q to -q: no motion at all */
    InterpQuat nq0 = {-q0.x, -q0.y, -q0.z, -q0.w};
    interp_rot_from_quat(interp_quat_slerp(q0, nq0, 0.5f), a);
    a[3] = m0[3]; a[7] = m0[7]; a[11] = m0[11];
    CHECK(max_diff(a, m0, 12) < EPS);
}

/* ---- TRS ---- */

static void test_trs_roundtrip(void)
{
    const double sc[4][3] = {{1, 1, 1}, {2, 0.5, 3}, {-1.5, 1, 2}, {-1, -1, -1}};
    for (int i = 0; i < 4; i++) {
        float m[12], back[12];
        const double t[3] = {1.5, -2, 0.25};
        mk(m, 0.3, -1, 0.7, 73, sc[i], t);
        InterpTRS trs;
        CHECK(interp_trs_decompose(m, &trs) == 0);
        CHECK((trs.s[0] < 0) == (det3d(m) < 0)); /* a mirror is carried by s[0] */
        interp_trs_compose(&trs, back);
        CHECK(max_diff(m, back, 12) < 4 * EPS);
    }
    /* shear does not decompose cleanly; a zero axis is degenerate */
    float sh[12] = {1, 0.5f, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}, z[12] = {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0};
    InterpTRS trs;
    CHECK(interp_trs_decompose(sh, &trs) == INTERP_CUT_SHEAR);
    CHECK(interp_trs_decompose(z, &trs) == INTERP_CUT_DEGENERATE);
}

/* mirrored prop (det < 0 at both ends) interpolates as a mirrored rigid motion */
static void test_rigid_mirrored(void)
{
    const double s[3] = {-1.5, 1, 2}, t0[3] = {0, 0, 0}, t1[3] = {2, 1, 0};
    float m0[12], m1[12], o[12], ref[12];
    mk(m0, 0, 0, 1, 0, s, t0);
    mk(m1, 0, 0, 1, 60, s, t1);
    CHECK(det3d(m0) < 0 && det3d(m1) < 0);
    for (int k = 1; k < 4; k++) {
        float a = k / 4.0f;
        CHECK(interp_rigid(m0, m1, a, o) == 0);
        const double tm[3] = {2.0 * a, 1.0 * a, 0};
        mk(ref, 0, 0, 1, 60.0 * a, s, tm);
        CHECK(max_diff(o, ref, 12) < 4 * EPS);
        CHECK(det3d(o) < 0);
        CHECK_NEAR(col_len(o, 0), 1.5, EPS);
        CHECK_NEAR(col_len(o, 1), 1.0, EPS);
        CHECK_NEAR(col_len(o, 2), 2.0, EPS);
    }
    /* alpha 0 / 1 return the endpoints verbatim, not a recomposition (73 degrees with non-uniform scale does
     * not round-trip TRS bit-exactly) */
    mk(m0, 0.3, -1, 0.7, 73, (const double[]){1.7, 0.6, 2.3}, (const double[]){0.1, 0.2, 0.3});
    mk(m1, 0.3, -1, 0.7, 101, (const double[]){1.7, 0.6, 2.3}, (const double[]){1.1, 0.2, 0.3});
    InterpTRS ta, tb;
    float rc[12];
    CHECK(interp_trs_decompose(m0, &ta) == 0 && interp_trs_decompose(m1, &tb) == 0);
    interp_trs_compose(&ta, rc);
    CHECK(memcmp(rc, m0, sizeof rc) != 0); /* the control: recomposing is not bit-exact here */
    interp_trs_compose(&tb, rc);
    CHECK(memcmp(rc, m1, sizeof rc) != 0);
    CHECK(interp_rigid(m0, m1, 0.0f, o) == 0 && memcmp(o, m0, sizeof o) == 0);
    CHECK(interp_rigid(m0, m1, 1.0f, o) == 0 && memcmp(o, m1, sizeof o) == 0);
    CHECK(interp_rigid(m0, m1, -3.0f, o) == 0 && memcmp(o, m0, sizeof o) == 0);
    CHECK(interp_rigid(m0, m1, 7.0f, o) == 0 && memcmp(o, m1, sizeof o) == 0);
    /* scale lerps linearly while the rotation slerps */
    const double sa[3] = {1, 1, 1}, sb[3] = {2, 2, 2};
    mk(m0, 1, 0, 0, 0, sa, t0);
    mk(m1, 1, 0, 0, 90, sb, t0);
    CHECK(interp_rigid(m0, m1, 0.5f, o) == 0);
    mk(ref, 1, 0, 0, 45, (const double[]){1.5, 1.5, 1.5}, t0);
    CHECK(max_diff(o, ref, 12) < 4 * EPS);
}

/* WrldMtx guards: every cut returns curr verbatim */
static void test_rigid_guards(void)
{
    const double t0[3] = {0, 0, 0}, tfar[3] = {4.5, 0, 0}, tnear[3] = {3.9, 0, 0};
    float m0[12], m1[12], o[12];
    mk(m0, 0, 1, 0, 0, ONE, t0);
#define EXPECT_CUT(bit) do { memset(o, 0, sizeof o); InterpResult r_ = interp_rigid(m0, m1, 0.5f, o); \
    CHECK(r_ & (bit)); CHECK(INTERP_IS_CUT(r_)); CHECK(memcmp(o, m1, sizeof o) == 0); } while (0)
    mk(m1, 0, 1, 0, 10, ONE, tfar);
    EXPECT_CUT(INTERP_CUT_TELEPORT);
    mk(m1, 0, 1, 0, 10, ONE, tnear);
    CHECK(interp_rigid(m0, m1, 0.5f, o) == 0);
    mk(m1, 0, 1, 0, 0, (const double[]){-1, 1, 1}, t0);
    EXPECT_CUT(INTERP_CUT_HANDEDNESS);
    mk(m1, 0, 1, 0, 0, (const double[]){1, 2.6, 1}, t0);
    EXPECT_CUT(INTERP_CUT_SCALE_JUMP);
    mk(m1, 0, 1, 0, 0, (const double[]){1, 2.4, 1}, t0);
    CHECK(interp_rigid(m0, m1, 0.5f, o) == 0);
    mk(m1, 0, 1, 0, 0, (const double[]){1, 1e-6, 1}, t0);
    EXPECT_CUT(INTERP_CUT_DEGENERATE);
    memcpy(m1, m0, sizeof m1);
    m1[1] = 0.4f; /* shear */
    EXPECT_CUT(INTERP_CUT_SHEAR);
    memcpy(m1, m0, sizeof m1);
    m1[3] = NAN;
    EXPECT_CUT(INTERP_CUT_NONFINITE);
#undef EXPECT_CUT
    /* bit-identity fast path */
    CHECK(interp_rigid(m0, m0, 0.5f, o) == INTERP_SAME && memcmp(o, m0, sizeof o) == 0);
}

/* ---- hierarchy ---- */

#define NB 5
/* bone 0 root (moves, scale 1.5), 3 upper arm (child of 0), 1 forearm / sword (child of 3, listed BEFORE its parent),
 * 2 static prop (child of 0, unchanged locally), 4 a second root, bit-identical in both frames */
static const uint16_t PARENT[NB] = {0xFFFF, 3, 0, 0, 0xFFFF};

static void skel_pose(float *w, double arm_deg, double elbow_deg, double root_x)
{
    const double s[3] = {1.5, 1.5, 1.5}, troot[3] = {root_x, 0, 0}, tsh[3] = {0, 1, 0}, tel[3] = {2, 0, 0},
                 tprop[3] = {0, 0, 1}, t4[3] = {7, 7, 7};
    float l[12];
    /* the root is tilted about a general axis, so the parent inverse and the product use every term; the
     * reference composes with mul_ref, not the multiply under test */
    mk(w + 0 * 12, 1, 2, 0.5, 25, s, troot);
    mk(l, 0, 0, 1, arm_deg, ONE, tsh); /* shoulder: the 60 degree swing */
    mul_ref(w + 0 * 12, l, w + 3 * 12);
    mk(l, 0, 0, 1, elbow_deg, ONE, tel); /* elbow at 2 units along the upper arm */
    mul_ref(w + 3 * 12, l, w + 1 * 12);
    mk(l, 1, 0, 0, 20, ONE, tprop);
    mul_ref(w + 0 * 12, l, w + 2 * 12);
    mk(w + 4 * 12, 1, 1, 0, 33, ONE, t4);
}

static void test_hierarchy_60(void)
{
    float w0[NB * 12], w1[NB * 12], out[NB * 12];
    skel_pose(w0, 0, 0, 0);
    skel_pose(w1, 60, 20, 1);
    InterpBone bones[NB];
    CHECK(interp_skel_prepare(NB, PARENT, w0, w1, bones) == 0);
    /* topological order: every bone after its parent */
    for (int i = 0; i < NB; i++) {
        int b = bones[i].bone;
        CHECK(bones[b].slot == i);
        if (PARENT[b] < NB) CHECK(bones[PARENT[b]].slot < i);
    }
    double worst_open = 0, worst_len = 0, naive_shrink = 0;
    const float elbow_local[3] = {2, 0, 0}, origin[3] = {0, 0, 0};
    for (int k = 1; k < 16; k++) {
        float a = k / 16.0f;
        CHECK(interp_skel_eval(NB, bones, w0, w1, a, out) == 0);
        /* zero joint opening: the forearm's origin is exactly where the upper arm's frame puts the elbow */
        float elbow[3], fore[3], sh[3];
        xform(out + 3 * 12, elbow_local, elbow);
        xform(out + 1 * 12, origin, fore);
        xform(out + 3 * 12, origin, sh);
        double open = dist3(elbow, fore);
        if (open > worst_open) worst_open = open;
        /* zero length contraction: shoulder -> elbow stays 2 * 1.5 (root scale) */
        double len = fabs(dist3(sh, fore) - 3.0);
        if (len > worst_len) worst_len = len;
        /* the whole interpolated pose equals the analytic one (shoulder 60a, elbow 20a, root x a) */
        float ref[NB * 12];
        skel_pose(ref, 60.0 * a, 20.0 * a, 1.0 * a);
        CHECK(max_diff(out, ref, NB * 12) < 8 * EPS);
        /* what naive world-space TRS lerp of the forearm would do (the 13.4 % shrink at a = 0.5) */
        float naive[12], nf[3];
        interp_rigid(w0 + 12, w1 + 12, a, naive);
        xform(naive, origin, nf);
        double shrink = 1.0 - dist3(sh, nf) / 3.0;
        if (shrink > naive_shrink) naive_shrink = shrink;
        /* untouched branches: the static second root and the prop follow bit-exactly / rigidly */
        CHECK(memcmp(out + 4 * 12, w1 + 4 * 12, 48) == 0);
    }
    printf("  hierarchy 60 deg: worst joint opening %.3g, worst length error %.3g (naive world lerp shrinks %.1f %%)\n",
           worst_open, worst_len, naive_shrink * 100.0);
    CHECK(worst_open < 1e-5);  /* stated epsilon: 1e-5 units at bone length 3 */
    CHECK(worst_len < 1e-5);
    CHECK(naive_shrink > 0.10); /* the test does exercise the failure mode it guards */
    /* alpha 0 / 1 reproduce w0 / w1 bit-exactly */
    interp_skel_eval(NB, bones, w0, w1, 0.0f, out);
    CHECK(memcmp(out, w0, sizeof out) == 0);
    interp_skel_eval(NB, bones, w0, w1, 1.0f, out);
    CHECK(memcmp(out, w1, sizeof out) == 0);
    /* whole skeleton bit-identical: SAME */
    CHECK(interp_skel_prepare(NB, PARENT, w1, w1, bones) == INTERP_SAME);
}

static void test_hierarchy_guards(void)
{
    float w0[NB * 12], w1[NB * 12];
    InterpBone bones[NB];
    skel_pose(w0, 0, 0, 0);
    skel_pose(w1, 60, 20, 5); /* root teleports 5 units: the whole skeleton snaps */
    CHECK(interp_skel_prepare(NB, PARENT, w0, w1, bones) & INTERP_CUT_TELEPORT);
    /* a collapsed (scale 0) upper arm, static in both frames, under which the forearm moves: its parent-local
     * transform does not exist */
    skel_pose(w1, 0, 20, 0);
    memset(w0 + 3 * 12, 0, 9 * sizeof(float));
    memset(w1 + 3 * 12, 0, 9 * sizeof(float));
    CHECK(interp_skel_prepare(NB, PARENT, w0, w1, bones) == INTERP_CUT_SINGULAR);
    skel_pose(w0, 0, 0, 0);
    const uint16_t cyc[NB] = {0xFFFF, 3, 0, 1, 0xFFFF}; /* 1 <-> 3 */
    skel_pose(w1, 60, 20, 1);
    CHECK(interp_skel_prepare(NB, cyc, w0, w1, bones) == INTERP_CUT_HIERARCHY);
    const uint16_t self[NB] = {0xFFFF, 1, 0, 0, 0xFFFF};
    CHECK(interp_skel_prepare(NB, self, w0, w1, bones) == INTERP_CUT_HIERARCHY);
}

/* a child-local translation jump under an unchanged root is an animation discontinuity: cut, not 0 -> 5 */
static void test_hierarchy_child_jump(void)
{
    const uint16_t par[2] = {0xFFFF, 0};
    float w0[24], w1[24], out[24];
    InterpBone bones[2];
    mk(w0, 0, 1, 0, 0, ONE, ZERO);
    memcpy(w1, w0, 48);
    mk(w0 + 12, 0, 1, 0, 0, ONE, ZERO);
    mk(w1 + 12, 0, 1, 0, 0, ONE, (const double[]){10, 0, 0});
    InterpResult r = interp_skel_prepare(2, par, w0, w1, bones);
    CHECK(r == INTERP_CUT_TELEPORT);
    /* the guard is in world units: the same 3-unit local step is fine under a unit parent, a cut under a
     * parent scaled 1.5 (4.5 world units) */
    mk(w1 + 12, 0, 1, 0, 0, ONE, (const double[]){3, 0, 0});
    CHECK(interp_skel_prepare(2, par, w0, w1, bones) == 0);
    interp_skel_eval(2, bones, w0, w1, 0.5f, out);
    CHECK_NEAR(out[12 + 3], 1.5, EPS);
    const double s15[3] = {1.5, 1.5, 1.5};
    mk(w0, 0, 1, 0, 0, s15, ZERO);
    memcpy(w1, w0, 48);
    mk(w0 + 12, 0, 1, 0, 0, s15, ZERO);
    mk(w1 + 12, 0, 1, 0, 0, s15, (const double[]){4.5, 0, 0});
    CHECK(interp_skel_prepare(2, par, w0, w1, bones) == INTERP_CUT_TELEPORT);
}

/* ---- H3D scale modes: the game's own skeleton composition, independent of interp_math ----
 * func_00676BF4 (mode 0) / func_006772EC (mode 1), from the runtime bone records (flags, local scale S, local
 * [R | t]) and the model matrix, in double precision and rounded once:
 *   root           U = model * [R | t]   ([R | t] = I with both 0x0C000000 bits; no model: U = [R | t])
 *   plain child    U = W[p] * [R | t]
 *   SSC child      U = U[p] * [R | S[p] (.) t]   (mode 1, child 0x400000, parent not both 0x2800000 bits)
 *   every bone     W = U * diag(S), or W = U with both 0x2800000 bits */
#define MAXB 8
static InterpBoneRec brec(uint32_t flags, const double s[3], double ax, double ay, double az, double deg,
                          const double t[3])
{
    InterpBoneRec r;
    r.flags = flags;
    for (int j = 0; j < 3; j++) r.s[j] = (float)s[j];
    mk(r.local, ax, ay, az, deg, ONE, t);
    return r;
}

static void dmul(const double a[12], const double b[12], double o[12])
{
    double r[12];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 4; j++)
            r[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j] +
                           (j == 3 ? a[i * 4 + 3] : 0.0);
    memcpy(o, r, sizeof r);
}

static void game_pose(int n, const uint16_t *par, int mode, const InterpBoneRec *rec, const float *model, float *w)
{
    double U[MAXB][12], W[MAXB][12];
    for (int b = 0; b < n; b++) {
        int p = par[b], root = p >= n;
        double loc[12], one = 1;
        for (int i = 0; i < 12; i++) loc[i] = rec[b].local[i];
        if (root && (rec[b].flags & INTERP_BONEREC_LOCAL_ONE) == INTERP_BONEREC_LOCAL_ONE)
            for (int i = 0; i < 12; i++) loc[i] = i % 5 == 0 ? one : 0.0;
        if (!root && p >= b) { fprintf(stderr, "game_pose: parent after child\n"); fails++; return; }
        if (root) {
            if (model) {
                double m[12];
                for (int i = 0; i < 12; i++) m[i] = model[i];
                dmul(m, loc, U[b]);
            } else
                memcpy(U[b], loc, sizeof loc);
        } else if (mode == 1 && (rec[b].flags & INTERP_BONEREC_SSC) &&
                   (rec[p].flags & INTERP_BONEREC_SCALE_ONE) != INTERP_BONEREC_SCALE_ONE) {
            for (int k = 0; k < 3; k++) loc[k * 4 + 3] *= rec[p].s[k];
            dmul(U[p], loc, U[b]);
        } else
            dmul(W[p], loc, U[b]);
        int ident = (rec[b].flags & INTERP_BONEREC_SCALE_ONE) == INTERP_BONEREC_SCALE_ONE;
        for (int r = 0; r < 3; r++) {
            for (int j = 0; j < 3; j++) W[b][r * 4 + j] = U[b][r * 4 + j] * (ident ? 1.0 : rec[b].s[j]);
            W[b][r * 4 + 3] = U[b][r * 4 + 3];
        }
        for (int i = 0; i < 12; i++) w[b * 12 + i] = (float)W[b][i];
    }
}

static double lerpd(double a, double b, double t) { return a + (b - a) * t; }

/* the reference for a collapsed bone carried by its subtree's attachment frame: o = fa * f1^-1 * w1x (double) */
static void carry_ref(const float fa[12], const float f1[12], const float w1x[12], float o[12])
{
    double a[12], f[12], x[12], inv[12], t[12], r[12];
    for (int i = 0; i < 12; i++) { a[i] = fa[i]; f[i] = f1[i]; x[i] = w1x[i]; }
    double d = f[0] * (f[5] * f[10] - f[6] * f[9]) - f[1] * (f[4] * f[10] - f[6] * f[8]) + f[2] * (f[4] * f[9] - f[5] * f[8]);
    inv[0] = (f[5] * f[10] - f[6] * f[9]) / d; inv[1] = (f[2] * f[9] - f[1] * f[10]) / d; inv[2] = (f[1] * f[6] - f[2] * f[5]) / d;
    inv[4] = (f[6] * f[8] - f[4] * f[10]) / d; inv[5] = (f[0] * f[10] - f[2] * f[8]) / d; inv[6] = (f[2] * f[4] - f[0] * f[6]) / d;
    inv[8] = (f[4] * f[9] - f[5] * f[8]) / d; inv[9] = (f[1] * f[8] - f[0] * f[9]) / d; inv[10] = (f[0] * f[5] - f[1] * f[4]) / d;
    for (int i = 0; i < 3; i++) inv[i * 4 + 3] = -(inv[i * 4] * f[3] + inv[i * 4 + 1] * f[7] + inv[i * 4 + 2] * f[11]);
    dmul(a, inv, t);
    dmul(t, x, r);
    for (int i = 0; i < 12; i++) o[i] = (float)r[i];
}

/* the largest |cos| between two columns of the 3x3 part: 0 for a clean R * diag(s) (no shear) */
static double shear_of(const float m[12])
{
    double c[3][3], worst = 0;
    for (int j = 0; j < 3; j++) {
        double n = col_len(m, j);
        for (int r = 0; r < 3; r++) c[j][r] = m[r * 4 + j] / n;
    }
    for (int i = 0; i < 3; i++)
        for (int j = i + 1; j < 3; j++) {
            double d = fabs(c[i][0] * c[j][0] + c[i][1] * c[j][1] + c[i][2] * c[j][2]);
            if (d > worst) worst = d;
        }
    return worst;
}

static InterpSkel skel_in(int n, const uint16_t *par, int mode, const float *w0, const float *w1,
                          const InterpBoneRec *r0, const InterpBoneRec *r1, const float *m0, const float *m1)
{
    InterpSkel s = {n, mode, par, w0, w1, r0, r1, m0, m1};
    return s;
}

#define SSC INTERP_BONEREC_SSC
#define SONE INTERP_BONEREC_SCALE_ONE

/* the plain path (no bone records) cannot represent Maya segment-scale-compensation under a NON-uniformly
 * scaled parent: the parent-local transform is sheared, a cut (the skeleton snaps), not interpolated. The
 * game's mode-1 SSC child is W[c] = W[p] * diag(1 / S_p) * [R_c | S_p (.) t_c] (func_006772EC.c:115-167: the
 * child translation is scaled by the parent's record scale); with the records, interp_skel_prepare_ex
 * decomposes the same pose exactly */
static void test_hierarchy_ssc_limitation(void)
{
    const uint16_t par[2] = {0xFFFF, 0};
    float w0[24], w1[24], l[12];
    InterpBone bones[2];
    InterpSkelInfo info;
    const double sp[3] = {2, 1, 1}, inv[3] = {0.5, 1, 1}, tc[3] = {1, 0, 0}, tcs[3] = {2 * 1, 1 * 0, 1 * 0};
    mk(w0, 0, 1, 0, 0, sp, ZERO);
    memcpy(w1, w0, 48);
    /* SSC: W[child] = W[parent] * S_parent^-1 * [R_child | S_parent (.) t_child], R_child 30 -> 40 degrees about z */
    float comp[12];
    mk(comp, 0, 0, 1, 0, inv, ZERO);
    mk(l, 0, 0, 1, 30, ONE, tcs);
    interp_mtx34_mul(comp, l, l);
    interp_mtx34_mul(w0, l, w0 + 12);
    mk(l, 0, 0, 1, 40, ONE, tcs);
    interp_mtx34_mul(comp, l, l);
    interp_mtx34_mul(w1, l, w1 + 12);
    CHECK(interp_skel_prepare(2, par, w0, w1, bones) == INTERP_CUT_SHEAR);
    InterpBoneRec r0[2], r1[2];
    r0[0] = r1[0] = brec(0, sp, 0, 1, 0, 0, ZERO);
    r0[1] = brec(SSC, ONE, 0, 0, 1, 30, tc);
    r1[1] = brec(SSC, ONE, 0, 0, 1, 40, tc);
    InterpSkel s = skel_in(2, par, 1, w0, w1, NULL, NULL, NULL, NULL);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == INTERP_CUT_SHEAR); /* no records: the plain path */
    s.rec0 = r0; s.rec1 = r1;
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0 && info.ssc == 1);
}

/* 4.9 #1: the game's SSC formula under S_p = (1.6, 1, 1), the child turning 30 -> 40 degrees about z: no cut,
 * endpoints exact, every sub-frame equals the closed form U_p * [Rz(30 + 10 a) diag(S_c) | S_p (.) t_c] */
static void test_hierarchy_ssc_exact(void)
{
    const uint16_t par[2] = {0xFFFF, 0};
    const double sp[3] = {1.6, 1, 1}, sc[3] = {0.9, 1.1, 1.0}, tp[3] = {0.3, -0.2, 0.5}, tc[3] = {1, 0.5, 0};
    InterpBoneRec r0[2], r1[2], ra[2];
    float w0[24], w1[24], out[24], ref[24];
    InterpBone bones[2];
    InterpSkelInfo info;
    r0[0] = r1[0] = brec(0, sp, 1, 2, 0.5, 25, tp); /* an animated scale: the 0x2800000 bits are clear */
    r0[1] = brec(SSC, sc, 0, 0, 1, 30, tc);
    r1[1] = brec(SSC, sc, 0, 0, 1, 40, tc);
    game_pose(2, par, 1, r0, NULL, w0);
    game_pose(2, par, 1, r1, NULL, w1);
    CHECK(interp_skel_prepare(2, par, w0, w1, bones) == INTERP_CUT_SHEAR); /* the control: the plain path cuts */
    InterpSkel s = skel_in(2, par, 1, w0, w1, r0, r1, NULL, NULL);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0);
    CHECK(info.ssc == 1 && info.ssc_uframe == 0 && info.collapsed == 0 && info.cut_bone == -1);
    CHECK(bones[bones[1].slot].attach == INTERP_ATTACH_SSC);
    CHECK(interp_skel_eval_ex(&s, bones, &info, 0.0f, out) == 0 && memcmp(out, w0, sizeof out) == 0);
    CHECK(interp_skel_eval_ex(&s, bones, &info, 1.0f, out) == 0 && memcmp(out, w1, sizeof out) == 0);
    double worst = 0;
    for (int k = 1; k < 8; k++) {
        float a = k / 8.0f;
        CHECK(interp_skel_eval_ex(&s, bones, &info, a, out) == 0);
        ra[0] = r1[0];
        ra[1] = brec(SSC, sc, 0, 0, 1, 30 + 10.0 * a, tc);
        game_pose(2, par, 1, ra, NULL, ref);
        double d = max_diff(out, ref, 24);
        if (d > worst) worst = d;
        CHECK(memcmp(out, w1, 48) == 0);  /* the static parent is copied */
        CHECK(shear_of(out + 12) < 1e-5); /* the child is a clean TRS: the parent's scale does not shear it */
    }
    CHECK(worst < 2 * EPS);
}

/* 4.9 #2: Link_CutTurn (the spin attack, sheared on 100 % of its frames under the plain path): LarmA's record
 * scale (1, 1, 1) -> (1.615, 1, 1) while its SSC child LarmB turns -0.265 -> -0.654 rad about z, the body spins
 * 45 degrees about y, the hand (SSC under LarmB) follows. No cut, no joint opening (LarmB's origin is where
 * LarmA's interpolated frame puts it, W_A(a) t_B), no shear, finite, and the whole pose equals the game's own
 * composition of the interpolated records at every sub-frame */
static void test_hierarchy_ssc_animated_stretch(void)
{
    const uint16_t par[4] = {0xFFFF, 0, 1, 2};
    const double one[3] = {1, 1, 1}, sa1[3] = {1.615, 1, 1}, tb[3] = {0, 1, 0}, ta[3] = {0.3, 0.2, 0},
                 tl[3] = {0.25, 0, 0}, th[3] = {0.2, 0, 0};
    const double z0 = -0.265 / DEG, z1 = -0.654 / DEG;
    InterpBoneRec r0[4], r1[4], ra[4];
    float w0[48], w1[48], out[48], ref[48];
    InterpBone bones[4];
    InterpSkelInfo info;
    r0[0] = brec(SONE, one, 0, 1, 0, 0, tb); /* the body: bind scale (both identity bits) */
    r1[0] = brec(SONE, one, 0, 1, 0, 45, tb);
    r0[1] = brec(SSC, one, 0, 0, 1, -20, ta); /* LarmA: animated scale */
    r1[1] = brec(SSC, sa1, 0, 0, 1, -20, ta);
    r0[2] = brec(SSC, one, 0, 0, 1, z0, tl); /* LarmB */
    r1[2] = brec(SSC, one, 0, 0, 1, z1, tl);
    r0[3] = r1[3] = brec(SSC, one, 1, 0, 0, 10, th); /* hand */
    game_pose(4, par, 1, r0, NULL, w0);
    game_pose(4, par, 1, r1, NULL, w1);
    CHECK(interp_skel_prepare(4, par, w0, w1, bones) == INTERP_CUT_SHEAR); /* the merged math snaps the spin attack */
    InterpSkel s = skel_in(4, par, 1, w0, w1, r0, r1, NULL, NULL);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0);
    CHECK(info.ssc == 2); /* LarmB and the hand; LarmA hangs off a scale-identity body: the plain link */
    CHECK(bones[bones[1].slot].attach == INTERP_ATTACH_PARENT && bones[bones[2].slot].attach == INTERP_ATTACH_SSC);
    double worst = 0, worst_open = 0, worst_shear = 0;
    for (int k = 1; k < 16; k++) {
        float a = k / 16.0f;
        CHECK(interp_skel_eval_ex(&s, bones, &info, a, out) == 0);
        CHECK(max_diff(out, out, 48) == 0); /* finite (a NaN is an infinite difference) */
        double sa[3] = {lerpd(1, 1.615, a), 1, 1};
        ra[0] = brec(SONE, one, 0, 1, 0, 45.0 * a, tb);
        ra[1] = brec(SSC, sa, 0, 0, 1, -20, ta);
        ra[2] = brec(SSC, one, 0, 0, 1, lerpd(z0, z1, a), tl);
        ra[3] = r1[3];
        game_pose(4, par, 1, ra, NULL, ref);
        double d = max_diff(out, ref, 48);
        if (d > worst) worst = d;
        float joint[3], origin[3] = {0, 0, 0}, lb[3], tlf[3] = {0.25f, 0, 0};
        xform(out + 12, tlf, joint);
        xform(out + 24, origin, lb);
        if (dist3(joint, lb) > worst_open) worst_open = dist3(joint, lb);
        for (int b = 2; b < 4; b++)
            if (shear_of(out + b * 12) > worst_shear) worst_shear = shear_of(out + b * 12);
    }
    printf("  spin attack (SSC): worst pose error %.3g, worst joint opening %.3g, worst shear %.3g\n", worst,
           worst_open, worst_shear);
    CHECK(worst < 4 * EPS);
    CHECK(worst_open < 1e-5);
    CHECK(worst_shear < 1e-5);
    CHECK(interp_skel_eval_ex(&s, bones, &info, 0.0f, out) == 0 && memcmp(out, w0, sizeof out) == 0);
    CHECK(interp_skel_eval_ex(&s, bones, &info, 1.0f, out) == 0 && memcmp(out, w1, sizeof out) == 0);
}

/* 4.9 #3: an SSC child's local offset lives in the parent's UNSCALED frame, so its jump guard measures
 * through U_p1 = W_p1 diag(1 / S_p1): no false cut under S_p = (1.6, 1, 1) for a 3-unit move (4.8 through the
 * scaled W_p1), a cut for a real 5-unit jump under S_p = 0.034 (0.17 through W_p1) */
static void test_hierarchy_ssc_guard_scale(void)
{
    const uint16_t par[2] = {0xFFFF, 0};
    const double s16[3] = {1.6, 1, 1}, s034[3] = {0.034, 0.034, 0.034};
    InterpBoneRec r0[2], r1[2];
    float w0[24], w1[24];
    InterpBone bones[2];
    InterpSkelInfo info;
    InterpSkel s = skel_in(2, par, 1, w0, w1, r0, r1, NULL, NULL);
    r0[0] = r1[0] = brec(0, s16, 0, 0, 1, 0, ZERO);
    r0[1] = brec(SSC, ONE, 0, 0, 1, 10, ZERO);
    r1[1] = brec(SSC, ONE, 0, 0, 1, 10, (const double[]){3.0 / 1.6, 0, 0}); /* S_p (.) t: 3.0 world units */
    game_pose(2, par, 1, r0, NULL, w0);
    game_pose(2, par, 1, r1, NULL, w1);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0);
    r0[0] = r1[0] = brec(0, s034, 0, 0, 1, 0, ZERO); /* Zora damage squash */
    r1[1] = brec(SSC, ONE, 0, 0, 1, 10, (const double[]){5.0 / 0.034, 0, 0}); /* 5.0 world units */
    game_pose(2, par, 1, r0, NULL, w0);
    game_pose(2, par, 1, r1, NULL, w1);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == INTERP_CUT_TELEPORT && info.cut_bone == 1);
    r1[1] = brec(SSC, ONE, 0, 0, 1, 10, (const double[]){3.9 / 0.034, 0, 0}); /* 3.9: interpolates */
    game_pose(2, par, 1, r1, NULL, w1);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0);
}

/* 4.9 #4: an SSC child whose SSC classification, or the sign of a parent scale axis, differs between the ends
 * cuts INTERP_CUT_SSC_FLIP (the lerp of S_p would cross zero). A parent that is scale-identity (both
 * 0x2800000 bits) at one end only is no flip: the game reads S_p = (1, 1, 1) there, and the result is exact */
static void test_hierarchy_ssc_flip(void)
{
    const uint16_t par[2] = {0xFFFF, 0};
    const double s16[3] = {1.6, 1, 1}, s15[3] = {1.5, 1, 1}, sneg[3] = {-1.6, -1, 1}, s13[3] = {1.3, 1, 1},
                 tc[3] = {1, 0.5, 0};
    InterpBoneRec r0[2], r1[2], ra[2];
    float w0[24], w1[24], out[24], ref[24];
    InterpBone bones[2];
    InterpSkelInfo info;
    InterpSkel s = skel_in(2, par, 1, w0, w1, r0, r1, NULL, NULL);
    /* the control: S_p 1.6 -> 1.5 */
    r0[0] = brec(0, s16, 0, 0, 1, 0, ZERO);
    r1[0] = brec(0, s15, 0, 0, 1, 0, ZERO);
    r0[1] = brec(SSC, ONE, 0, 0, 1, 30, tc);
    r1[1] = brec(SSC, ONE, 0, 0, 1, 40, tc);
    game_pose(2, par, 1, r0, NULL, w0);
    game_pose(2, par, 1, r1, NULL, w1);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0 && info.ssc == 1);
    /* the child's SSC bit only in prev: the two ends compose differently */
    r1[1].flags = 0;
    game_pose(2, par, 1, r1, NULL, w1);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == INTERP_CUT_SSC_FLIP && info.cut_bone == 1);
    /* S_p (1.6, 1, 1) -> (-1.6, -1, 1): det(W_p) keeps its sign (no handedness cut), two axes flip */
    r1[0] = brec(0, sneg, 0, 0, 1, 0, ZERO);
    r1[1] = brec(SSC, ONE, 0, 0, 1, 40, tc);
    game_pose(2, par, 1, r1, NULL, w1);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == INTERP_CUT_SSC_FLIP && info.cut_bone == 1);
    /* the parent scale-identity in prev (bind pose), animated (1.3, 1, 1) in curr: exact, no flip */
    r0[0] = brec(SONE, ONE, 0, 0, 1, 0, ZERO);
    r1[0] = brec(0, s13, 0, 0, 1, 0, ZERO);
    game_pose(2, par, 1, r0, NULL, w0);
    game_pose(2, par, 1, r1, NULL, w1);
    CHECK(interp_skel_prepare(2, par, w0, w1, bones) == INTERP_CUT_SHEAR); /* the plain path cannot */
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0 && info.ssc == 1);
    double worst = 0;
    for (int k = 1; k < 8; k++) {
        float a = k / 8.0f;
        CHECK(interp_skel_eval_ex(&s, bones, &info, a, out) == 0);
        double sa[3] = {lerpd(1, 1.3, a), 1, 1};
        ra[0] = brec(0, sa, 0, 0, 1, 0, ZERO);
        ra[1] = brec(SSC, ONE, 0, 0, 1, 30 + 10.0 * a, tc);
        game_pose(2, par, 1, ra, NULL, ref);
        double d = max_diff(out, ref, 24);
        if (d > worst) worst = d;
    }
    CHECK(worst < 2 * EPS);
    /* scale-identity at both ends: the plain link (bit-identical to the plain path) */
    r1[0] = r0[0];
    game_pose(2, par, 1, r1, NULL, w1);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0 && info.ssc == 0);
    CHECK(bones[bones[1].slot].attach == INTERP_ATTACH_PARENT);
    /* the child's SSC bit only in prev, where the parent is scale-identity: both ends compose plainly */
    r0[0] = brec(SONE, ONE, 0, 0, 1, 0, ZERO);
    r1[0] = brec(0, s13, 0, 0, 1, 0, ZERO);
    r0[1] = brec(SSC, ONE, 0, 0, 1, 30, tc);
    r1[1] = brec(0, ONE, 0, 0, 1, 40, tc);
    game_pose(2, par, 1, r0, NULL, w0);
    game_pose(2, par, 1, r1, NULL, w1);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0 && info.ssc == 0);
    CHECK(bones[bones[1].slot].attach == INTERP_ATTACH_PARENT);
    /* the child's SSC bit only in prev, the parent scale-identity only in curr: prev composes SSC, curr plainly
     * under a unit scale, which is SSC with S~ = (1, 1, 1): exact */
    r0[0] = brec(0, s13, 0, 0, 1, 0, ZERO);
    r1[0] = brec(SONE, ONE, 0, 0, 1, 0, ZERO);
    game_pose(2, par, 1, r0, NULL, w0);
    game_pose(2, par, 1, r1, NULL, w1);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0 && info.ssc == 1);
    CHECK(interp_skel_eval_ex(&s, bones, &info, 0.5f, out) == 0);
    double s115[3] = {1.15, 1, 1};
    ra[0] = brec(0, s115, 0, 0, 1, 0, ZERO);
    ra[1] = brec(SSC, ONE, 0, 0, 1, 35, tc);
    game_pose(2, par, 1, ra, NULL, ref);
    CHECK(max_diff(out, ref, 24) < 2 * EPS);
}

/* a parent with only one of the 0x2800000 bits (bit 23 alone marks a uniform non-unit scale) is NOT scale-
 * identity: its SSC child takes the compensated frame (the game tests "not both bits", func_006772EC.c:80).
 * Under a uniformly animated parent scale the plain path decomposes too, but its sub-frames scale the child */
static void test_hierarchy_ssc_one_identity_bit(void)
{
    const uint16_t par[2] = {0xFFFF, 0};
    const double s12[3] = {1.2, 1.2, 1.2}, s16[3] = {1.6, 1.6, 1.6}, tc[3] = {1, 0.5, 0};
    InterpBoneRec r0[2], r1[2], ra[2];
    float w0[24], w1[24], out[24], ref[24];
    InterpBone bones[2];
    InterpSkelInfo info;
    r0[0] = brec(0x00800000u, s12, 0, 1, 0, 0, ZERO);
    r1[0] = brec(0x00800000u, s16, 0, 1, 0, 0, ZERO);
    r0[1] = brec(SSC, ONE, 0, 0, 1, 30, tc);
    r1[1] = brec(SSC, ONE, 0, 0, 1, 40, tc);
    game_pose(2, par, 1, r0, NULL, w0);
    game_pose(2, par, 1, r1, NULL, w1);
    InterpSkel s = skel_in(2, par, 1, w0, w1, r0, r1, NULL, NULL);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0 && info.ssc == 1);
    CHECK(interp_skel_eval_ex(&s, bones, &info, 0.5f, out) == 0);
    double sa[3] = {1.4, 1.4, 1.4};
    ra[0] = brec(0x00800000u, sa, 0, 1, 0, 0, ZERO);
    ra[1] = brec(SSC, ONE, 0, 0, 1, 35, tc);
    game_pose(2, par, 1, ra, NULL, ref);
    CHECK(max_diff(out, ref, 24) < 2 * EPS);
    CHECK_NEAR(col_len(out + 12, 0), 1.0, EPS); /* the child keeps its own unit scale */
}

/* 4.9 #5: a record one tick ahead of the world matrices (S_p 1.3 in the record, 1.6 in W) gives a sheared L':
 * INTERP_CUT_SSC_MISMATCH, the capture-timing self-check */
static void test_hierarchy_ssc_mismatch(void)
{
    const uint16_t par[2] = {0xFFFF, 0};
    const double s16[3] = {1.6, 1, 1}, s13[3] = {1.3, 1, 1}, tc[3] = {1, 0.5, 0};
    InterpBoneRec r0[2], r1[2];
    float w0[24], w1[24];
    InterpBone bones[2];
    InterpSkelInfo info;
    r0[0] = r1[0] = brec(0, s16, 0, 0, 1, 0, ZERO);
    r0[1] = brec(SSC, ONE, 0, 0, 1, 30, tc);
    r1[1] = brec(SSC, ONE, 0, 0, 1, 40, tc);
    game_pose(2, par, 1, r0, NULL, w0);
    game_pose(2, par, 1, r1, NULL, w1);
    InterpSkel s = skel_in(2, par, 1, w0, w1, r0, r1, NULL, NULL);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0); /* the control */
    r1[0] = brec(0, s13, 0, 0, 1, 0, ZERO);                /* the record ran ahead */
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == INTERP_CUT_SSC_MISMATCH && info.cut_bone == 1);
}

/* 4.9 #6: animations hide parts with a zero scale. A zero-scale bone and its non-SSC subtree are collapsed
 * (copied from w1) while siblings interpolate: no skeleton cut. An SSC child of the zero-scale bone is visible
 * in the game and interpolates exactly against the parent's unscaled frame rebuilt from its record local */
static void test_degenerate_subtree(void)
{
    /* 0 root, 1 hidden (S (0, 1, 0)), 2 plain child of 1 (collapsed with it), 3 sibling of 1, 4 SSC child of 1
     * (visible), 5 plain child of 4 (visible) */
    enum { N = 6 };
    const uint16_t par[N] = {0xFFFF, 0, 1, 0, 1, 4};
    const double one[3] = {1, 1, 1}, hid[3] = {0, 1, 0}, s8[3] = {0.8, 0.8, 0.8}, t1[3] = {0.5, 0, 0},
                 t2[3] = {0, 0.3, 0}, t3[3] = {0, 0.5, 0}, t4[3] = {0.2, 0.4, 0}, t5[3] = {0.1, 0, 0};
    InterpBoneRec r0[N], r1[N], ra[N];
    float w0[N * 12], w1[N * 12], out[N * 12], ref[N * 12];
    InterpBone bones[N];
    InterpSkelInfo info;
    for (int pass = 0; pass < 2; pass++) { /* pass 1: the part appears (S (0, 1, 0) -> (1, 1, 1)) */
        r0[0] = brec(SONE, one, 0, 1, 0, 0, ZERO);
        r1[0] = brec(SONE, one, 0, 1, 0, 30, ZERO);
        r0[1] = brec(0, hid, 0, 0, 1, 10, t1);
        r1[1] = brec(0, pass ? one : hid, 0, 0, 1, 30, t1);
        r0[2] = brec(0, one, 1, 0, 0, 0, t2);
        r1[2] = brec(0, one, 1, 0, 0, 20, t2);
        r0[3] = brec(0, one, 0, 0, 1, 0, t3);
        r1[3] = brec(0, one, 0, 0, 1, 40, t3);
        r0[4] = brec(SSC, one, 0, 0, 1, 5, t4);
        r1[4] = brec(SSC, one, 0, 0, 1, 25, t4);
        r0[5] = brec(0, s8, 1, 0, 0, 0, t5);
        r1[5] = brec(0, s8, 1, 0, 0, 30, t5);
        game_pose(N, par, 1, r0, NULL, w0);
        game_pose(N, par, 1, r1, NULL, w1);
        CHECK(INTERP_IS_CUT(interp_skel_prepare(N, par, w0, w1, bones))); /* the plain path snaps */
        InterpSkel s = skel_in(N, par, 1, w0, w1, r0, r1, NULL, NULL);
        CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0);
        CHECK(bones[bones[1].slot].collapse == INTERP_COLLAPSE_UFRAME);
        CHECK(bones[bones[2].slot].collapse == INTERP_COLLAPSE_CHAIN);
        if (!pass) { /* hidden at both ends: its SSC child 4 hangs off its rebuilt frame */
            CHECK(info.collapsed == 2 && info.ssc == 1 && info.ssc_uframe == 1);
            CHECK(bones[bones[4].slot].collapse == INTERP_COLLAPSE_NONE);
            CHECK(bones[bones[4].slot].attach == INTERP_ATTACH_SSC);
        } else { /* it appears (F2 (a)): 4 and its subtree are carried with it (test_degenerate_appear_ssc) */
            CHECK(info.collapsed == 4 && info.ssc == 0 && info.ssc_uframe == 0);
            CHECK(bones[bones[4].slot].collapse == INTERP_COLLAPSE_CHAIN);
            CHECK(bones[bones[5].slot].collapse == INTERP_COLLAPSE_CHAIN);
        }
        double worst = 0;
        for (int k = 1; k < 8; k++) {
            float a = k / 8.0f;
            CHECK(interp_skel_eval_ex(&s, bones, &info, a, out) == 0);
            /* collapsed: their curr pose, carried by the motion of the frame the hidden part hangs off (root 0); the
             * rest interpolates exactly against the game's composition of the interpolated records */
            float cr[12];
            double s1a[3] = {lerpd(hid[0], pass ? 1 : hid[0], a), 1, lerpd(hid[2], pass ? 1 : hid[2], a)};
            ra[0] = brec(SONE, one, 0, 1, 0, 30.0 * a, ZERO);
            ra[1] = brec(0, s1a, 0, 0, 1, 10 + 20.0 * a, t1);
            ra[2] = r1[2];
            ra[3] = brec(0, one, 0, 0, 1, 40.0 * a, t3);
            ra[4] = brec(SSC, one, 0, 0, 1, 5 + 20.0 * a, t4);
            ra[5] = brec(0, s8, 1, 0, 0, 30.0 * a, t5);
            game_pose(N, par, 1, ra, NULL, ref);
            const int col[2][4] = {{1, 2}, {1, 2, 4, 5}}, vis[2][4] = {{0, 3, 4, 5}, {0, 3}};
            for (int x = 0; x < 2 + 2 * pass; x++) {
                carry_ref(ref, w1, w1 + col[pass][x] * 12, cr);
                CHECK(max_diff(out + col[pass][x] * 12, cr, 12) < 4 * EPS);
            }
            for (int v = 0; v < 4 - 2 * pass; v++) {
                double d = max_diff(out + vis[pass][v] * 12, ref + vis[pass][v] * 12, 12);
                if (d > worst) worst = d;
            }
        }
        CHECK(worst < 4 * EPS);
    }
    /* a zero-scale ROOT with a visible SSC child: its unscaled frame is model * [R | t], so without the model it
     * cannot be rebuilt (INTERP_CUT_DEGENERATE_SSC); with the model it is exact */
    const uint16_t par2[2] = {0xFFFF, 0};
    const double zero3[3] = {0, 0, 0};
    float m[12], v0[24], v1[24], o2[24], rf2[24];
    InterpBone b2[2];
    InterpBoneRec q0[2], q1[2], qa[2];
    mk(m, 0, 1, 0, 15, ONE, (const double[]){1, 0, 2});
    q0[0] = brec(0, zero3, 0, 0, 1, 10, t1);
    q1[0] = brec(0, zero3, 0, 0, 1, 30, t1);
    q0[1] = brec(SSC, one, 0, 0, 1, 0, t4);
    q1[1] = brec(SSC, one, 0, 0, 1, 20, t4);
    game_pose(2, par2, 1, q0, m, v0);
    game_pose(2, par2, 1, q1, m, v1);
    InterpSkel s2 = skel_in(2, par2, 1, v0, v1, q0, q1, NULL, NULL);
    CHECK(interp_skel_prepare_ex(&s2, b2, &info) == INTERP_CUT_DEGENERATE_SSC && info.cut_bone == 1);
    s2.model0 = s2.model1 = m;
    CHECK(interp_skel_prepare_ex(&s2, b2, &info) == 0 && info.ssc_uframe == 1);
    CHECK(interp_skel_eval_ex(&s2, b2, &info, 0.5f, o2) == 0);
    qa[0] = brec(0, zero3, 0, 0, 1, 20, t1);
    qa[1] = brec(SSC, one, 0, 0, 1, 10, t4);
    game_pose(2, par2, 1, qa, m, rf2);
    CHECK(max_diff(o2 + 12, rf2 + 12, 12) < 2 * EPS);
    CHECK(memcmp(o2, v1, 48) == 0);
    /* a zero-scale root with only plain children needs no frame: collapsed, no cut, even without the model (the
     * root moves: a zero scale hides its rotation, not its translation) */
    q0[1].flags = q1[1].flags = 0;
    q1[0] = brec(0, zero3, 0, 0, 1, 30, (const double[]){0.7, 0, 0});
    game_pose(2, par2, 1, q0, m, v0);
    game_pose(2, par2, 1, q1, m, v1);
    s2.model0 = s2.model1 = NULL;
    CHECK(interp_skel_prepare_ex(&s2, b2, &info) == 0 && info.collapsed == 2);
    CHECK(interp_skel_eval_ex(&s2, b2, &info, 0.5f, o2) == 0 && memcmp(o2, v1, sizeof o2) == 0);
}

/* zero-scale SSC bones chained above a visible SSC child: the rebuilt frames compose recursively, U_A = U_root *
 * [R_A | S_root (.) t_A], U_B = U_A * [R_B | S_A (.) t_B]. A hidden bone that keeps its translation is bit-
 * identical (its W = [0 | T]) while its hidden rotation still turns its SSC child. A jump of a hidden bone's
 * local offset cuts like any child offset. (Link_MMabsorb, the wall merge, hides hatA_jnt under a visible
 * hatB_jnt on 48 % of its frames.) */
static void test_degenerate_ssc_chain(void)
{
    enum { N = 4 };
    const uint16_t par[N] = {0xFFFF, 0, 1, 2};
    const double sr[3] = {1.3, 1, 0.8}, zero3[3] = {0, 0, 0}, zb[3] = {0, 1, 1}, s9[3] = {0.9, 1, 1},
                 ta[3] = {0.4, 0.2, 0.1}, tb[3] = {0.3, 0.1, 0.2}, tc[3] = {0.2, 0.3, 0.1};
    InterpBoneRec r0[N], r1[N], ra[N];
    float w0[N * 12], w1[N * 12], out[N * 12], ref[N * 12];
    InterpBone bones[N];
    InterpSkelInfo info;
    InterpSkel s = skel_in(N, par, 1, w0, w1, r0, r1, NULL, NULL);
    r0[0] = brec(0, sr, 0, 1, 0, 0, ZERO);
    r1[0] = brec(0, sr, 0, 1, 0, 20, ZERO);
    r0[1] = brec(SSC, zero3, 0, 0, 1, 10, ta); /* A: hidden */
    r1[1] = brec(SSC, zero3, 0, 0, 1, 30, ta);
    r0[2] = brec(SSC, zb, 1, 0, 0, 0, tb); /* B: hidden (x collapsed) */
    r1[2] = brec(SSC, zb, 1, 0, 0, 25, tb);
    r0[3] = brec(SSC, s9, 0, 1, 0, 5, tc); /* C: visible */
    r1[3] = brec(SSC, s9, 0, 1, 0, 15, tc);
    game_pose(N, par, 1, r0, NULL, w0);
    game_pose(N, par, 1, r1, NULL, w1);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0);
    CHECK(info.ssc == 1 && info.ssc_uframe == 1 && info.collapsed == 2);
    CHECK(bones[bones[1].slot].collapse == INTERP_COLLAPSE_UFRAME);
    CHECK(bones[bones[2].slot].collapse == INTERP_COLLAPSE_UFRAME);
    double worst = 0;
    for (int k = 1; k < 8; k++) {
        float a = k / 8.0f;
        CHECK(interp_skel_eval_ex(&s, bones, &info, a, out) == 0);
        ra[0] = brec(0, sr, 0, 1, 0, 20.0 * a, ZERO);
        ra[1] = brec(SSC, zero3, 0, 0, 1, 10 + 20.0 * a, ta);
        ra[2] = brec(SSC, zb, 1, 0, 0, 25.0 * a, tb);
        ra[3] = brec(SSC, s9, 0, 1, 0, 5 + 10.0 * a, tc);
        game_pose(N, par, 1, ra, NULL, ref);
        double d = fmax(max_diff(out, ref, 12), max_diff(out + 36, ref + 36, 12));
        if (d > worst) worst = d;
        float cr[12]; /* the hidden A and B: curr, carried by U_root(a) U_root1^-1 */
        for (int x = 1; x <= 2; x++) {
            carry_ref(ref, w1, w1 + x * 12, cr);
            CHECK(max_diff(out + x * 12, cr, 12) < 4 * EPS);
        }
    }
    CHECK(worst < 4 * EPS);
    /* a static root and a hidden A that keeps its translation: W_A is bit-identical ([0 | T]), A still turns C */
    const uint16_t par3[3] = {0xFFFF, 0, 1};
    InterpSkel s3 = skel_in(3, par3, 1, w0, w1, r0, r1, NULL, NULL);
    r1[0] = r0[0];
    r0[2] = brec(SSC, s9, 0, 1, 0, 5, tc); /* C directly under A */
    r1[2] = brec(SSC, s9, 0, 1, 0, 15, tc);
    game_pose(3, par3, 1, r0, NULL, w0);
    game_pose(3, par3, 1, r1, NULL, w1);
    CHECK(memcmp(w0 + 12, w1 + 12, 48) == 0);
    CHECK(interp_skel_prepare_ex(&s3, bones, &info) == 0 && info.ssc_uframe == 1 && bones[bones[1].slot].same == 1);
    CHECK(interp_skel_eval_ex(&s3, bones, &info, 0.5f, out) == 0);
    ra[0] = r0[0];
    ra[1] = brec(SSC, zero3, 0, 0, 1, 20, ta);
    ra[2] = brec(SSC, s9, 0, 1, 0, 10, tc);
    game_pose(3, par3, 1, ra, NULL, ref);
    CHECK(max_diff(out + 24, ref + 24, 12) < 2 * EPS);
    CHECK(memcmp(out + 12, w1 + 12, 48) == 0);
    /* the hidden A's local offset jumps 5 units: C, which hangs off A's frame, cuts */
    r1[1] = brec(SSC, zero3, 0, 0, 1, 30, (const double[]){ta[0] + 5.0 / 1.3, ta[1], ta[2]});
    game_pose(3, par3, 1, r1, NULL, w1);
    CHECK(interp_skel_prepare_ex(&s3, bones, &info) == INTERP_CUT_TELEPORT && info.cut_bone == 2);
    CHECK(bones[bones[1].slot].collapse == INTERP_COLLAPSE_NOFRAME);
}

/* review F2: a part that appears (scale 0 -> 1) on a moving character must not detach from it mid-frame: a
 * collapsed subtree keeps its curr pose relative to the frame it hangs off, carried by that frame's motion
 * (plain link: W_p(a) W_p1^-1 W1; SSC link: U_p(a) U_p1^-1 W1). The joint stays closed */
static void test_degenerate_carry(void)
{
    enum { N = 3 };
    const uint16_t par[N] = {0xFFFF, 0, 1};
    const double one[3] = {1, 1, 1}, zero3[3] = {0, 0, 0}, sr[3] = {1.3, 1, 0.8}, t1[3] = {0.5, 0, 0},
                 t2[3] = {0, 0.3, 0};
    InterpBoneRec r0[N], r1[N], ra[N];
    float w0[N * 12], w1[N * 12], out[N * 12], ref[N * 12], cr[12];
    InterpBone bones[N];
    InterpSkelInfo info;
    for (int mode = 0; mode < 2; mode++) { /* mode 0: plain links; mode 1: the part is an SSC child of a scaled root */
        const uint32_t f = mode ? SSC : 0;
        const double *sroot = mode ? sr : one;
        r0[0] = brec(mode ? 0 : SONE, sroot, 0, 1, 0, 0, ZERO);
        r1[0] = brec(mode ? 0 : SONE, sroot, 0, 1, 0, 20, (const double[]){3, 0, 0}); /* the body moves 3 units */
        r0[1] = brec(f, zero3, 0, 0, 1, 10, t1); /* the part appears */
        r1[1] = brec(f, one, 0, 0, 1, 30, t1);
        r0[2] = brec(0, one, 1, 0, 0, 0, t2);
        r1[2] = brec(0, one, 1, 0, 0, 20, t2);
        game_pose(N, par, mode, r0, NULL, w0);
        game_pose(N, par, mode, r1, NULL, w1);
        InterpSkel s = skel_in(N, par, mode, w0, w1, r0, r1, NULL, NULL);
        CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0 && info.collapsed == 2);
        for (int k = 1; k < 8; k++) {
            float a = k / 8.0f;
            CHECK(interp_skel_eval_ex(&s, bones, &info, a, out) == 0);
            ra[0] = brec(mode ? 0 : SONE, sroot, 0, 1, 0, 20.0 * a, (const double[]){3.0 * a, 0, 0});
            ra[1] = r1[1];
            ra[2] = r1[2];
            game_pose(N, par, mode, ra, NULL, ref);
            CHECK(max_diff(out, ref, 12) < 4 * EPS);
            for (int x = 1; x <= 2; x++) {
                carry_ref(ref, w1, w1 + x * 12, cr);
                CHECK(max_diff(out + x * 12, cr, 12) < 4 * EPS);
            }
            /* the appearing part sits where the interpolated body puts its joint: W_root(a) t1 */
            float joint[3], org[3], o0[3] = {0, 0, 0}, tf[3] = {0.5f, 0, 0};
            xform(out, tf, joint);
            xform(out + 12, o0, org);
            CHECK(dist3(joint, org) < 4 * EPS);
        }
    }
    /* an SSC part under a parent whose scale animates (1.3 -> 1.6 on x) is carried by the parent's UNSCALED
     * frame: it does not inherit the stretch (no shear). Its origin sits where the parent's interpolated scale puts
     * the joint, W_p(a) t1 = U_p(a) (S_p(a) (.) t1), not U_p(a) (S_p1 (.) t1) (adjudication F1, GPT 6.3 Astra: that
     * opened the joint by 0.075 here): the carry is U_p(a) [I | d] U_p1^-1 W1, d = (S_p(a) - S_p1) (.) t1 */
    {
        const double sa0[3] = {1.3, 1, 0.8}, sa1[3] = {1.6, 1, 0.8};
        r0[0] = brec(0, sa0, 0, 1, 0, 0, ZERO);
        r1[0] = brec(0, sa1, 0, 1, 0, 40, ZERO);
        r0[1] = brec(SSC, zero3, 0, 0, 1, 10, t1);
        r1[1] = brec(SSC, one, 0, 0, 1, 30, t1);
        game_pose(N, par, 1, r0, NULL, w0);
        game_pose(N, par, 1, r1, NULL, w1);
        InterpSkel s1 = skel_in(N, par, 1, w0, w1, r0, r1, NULL, NULL);
        CHECK(interp_skel_prepare_ex(&s1, bones, &info) == 0);
        CHECK(interp_skel_eval_ex(&s1, bones, &info, 0.5f, out) == 0);
        const double sh[3] = {1.45, 1, 0.8};
        float u1[12], ua[12];
        ra[0] = brec(0, sh, 0, 1, 0, 20, ZERO);
        ra[1] = r1[1];
        ra[2] = r1[2];
        game_pose(N, par, 1, ra, NULL, ref);
        for (int i = 0; i < 12; i++) {
            u1[i] = i % 4 == 3 ? w1[i] : (float)(w1[i] / sa1[i % 4]);
            ua[i] = i % 4 == 3 ? ref[i] : (float)(ref[i] / sh[i % 4]);
        }
        for (int r = 0; r < 3; r++) /* ua [I | d] */
            for (int j = 0; j < 3; j++)
                ua[r * 4 + 3] += (float)((double)ua[r * 4 + j] * (sh[j] - sa1[j]) * t1[j]);
        for (int x = 1; x <= 2; x++) { /* the part and its plain child move as one */
            carry_ref(ua, u1, w1 + x * 12, cr);
            CHECK(max_diff(out + x * 12, cr, 12) < 4 * EPS);
        }
        CHECK(shear_of(out + 12) < 1e-5);
        float joint[3], org[3], o0[3] = {0, 0, 0}, tf[3] = {0.5f, 0, 0};
        xform(out, tf, joint); /* W_p(a) t1 */
        xform(out + 12, o0, org);
        CHECK(dist3(joint, org) < 4 * EPS);
    }
    /* a static attachment frame (plain and SSC links): the collapsed bones are curr verbatim */
    for (int mode = 0; mode < 2; mode++) {
        const uint32_t f = mode ? SSC : 0;
        r0[0] = r1[0] = brec(0, sr, 1, 2, 0.5, 25, (const double[]){0.3, -0.2, 0.5}); /* W W^-1 is not exact */
        r0[1] = brec(f, zero3, 0, 0, 1, 10, t1);
        r1[1] = brec(f, one, 0, 0, 1, 30, t1);
        game_pose(N, par, mode, r0, NULL, w0);
        game_pose(N, par, mode, r1, NULL, w1);
        InterpSkel s = skel_in(N, par, mode, w0, w1, r0, r1, NULL, NULL);
        CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0);
        CHECK(interp_skel_eval_ex(&s, bones, &info, 0.5f, out) == 0 && memcmp(out + 12, w1 + 12, 96) == 0);
    }
}

/* review F6: a zero-scale root with both 0x0C000000 bits ignores its (stale) record local: its unscaled
 * frame is the model itself, which carries its visible SSC child */
static void test_degenerate_root_local_one(void)
{
    const uint16_t par[2] = {0xFFFF, 0};
    const double zero3[3] = {0, 0, 0}, ms[3] = {1.2, 1.2, 1.2}, t4[3] = {0.2, 0.4, 0}, junk[3] = {7, -3, 9};
    InterpBoneRec r0[2], r1[2], ra[2];
    float m0[12], m1[12], ma[12], w0[24], w1[24], out[24], ref[24];
    InterpBone bones[2];
    InterpSkelInfo info;
    mk(m0, 0, 1, 0, 0, ms, ZERO);
    mk(m1, 0, 1, 0, 30, ms, (const double[]){1, 0, 0});
    r0[0] = brec(INTERP_BONEREC_LOCAL_ONE, zero3, 1, 1, 0, 70, junk); /* a stale local the game never reads */
    r1[0] = brec(INTERP_BONEREC_LOCAL_ONE, zero3, 0, 1, 1, 10, junk);
    r0[1] = brec(SSC, ONE, 0, 0, 1, 0, t4);
    r1[1] = brec(SSC, ONE, 0, 0, 1, 20, t4);
    game_pose(2, par, 1, r0, m0, w0);
    game_pose(2, par, 1, r1, m1, w1);
    InterpSkel s = skel_in(2, par, 1, w0, w1, r0, r1, m0, m1);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0 && info.ssc_uframe == 1);
    CHECK(interp_skel_eval_ex(&s, bones, &info, 0.5f, out) == 0);
    mk(ma, 0, 1, 0, 15, ms, (const double[]){0.5, 0, 0});
    ra[0] = r1[0];
    ra[1] = brec(SSC, ONE, 0, 0, 1, 10, t4);
    game_pose(2, par, 1, ra, ma, ref);
    CHECK(max_diff(out + 12, ref + 12, 12) < 2 * EPS);
}

/* adjudication F3 (GPT 6.3 Astra): a bit-identical collapsed root is static even under a moving model
 * (refinement 2: it need not hang off the model), so its collapsed subtree is not carried by the model's motion
 * either: a flattened root (S (1, 1, 0), visible as a plane) that compensates a 2-unit model move keeps its
 * turning plain child at curr, attached, instead of 1 unit away at alpha 0.5 */
static void test_degenerate_static_root(void)
{
    const uint16_t par[2] = {0xFFFF, 0};
    const double flat[3] = {1, 1, 0};
    InterpBoneRec r0[2], r1[2];
    float m0[12], m1[12], w0[24], w1[24], out[24];
    InterpBone bones[2];
    InterpSkelInfo info;
    mk(m0, 0, 0, 1, 0, ONE, ZERO);
    mk(m1, 0, 0, 1, 0, ONE, (const double[]){2, 0, 0}); /* the model moves 2 units */
    r0[0] = brec(0, flat, 0, 0, 1, 0, ZERO);
    r1[0] = brec(0, flat, 0, 0, 1, 0, (const double[]){-2, 0, 0}); /* the root stays put in world space */
    r0[1] = brec(0, ONE, 0, 0, 1, 0, ZERO);                         /* a plain child turning about z */
    r1[1] = brec(0, ONE, 0, 0, 1, 30, ZERO);
    game_pose(2, par, 1, r0, m0, w0);
    game_pose(2, par, 1, r1, m1, w1);
    CHECK(memcmp(w0, w1, 48) == 0); /* the root is bit-identical */
    InterpSkel s = skel_in(2, par, 1, w0, w1, r0, r1, m0, m1);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0 && bones[bones[0].slot].same == 1);
    CHECK(bones[bones[0].slot].collapse == INTERP_COLLAPSE_UFRAME && bones[bones[1].slot].collapse == INTERP_COLLAPSE_CHAIN);
    CHECK(interp_skel_eval_ex(&s, bones, &info, 0.5f, out) == 0);
    CHECK(memcmp(out, w1, sizeof out) == 0); /* the static root and its subtree: curr verbatim */
}

/* adjudication F4 (GPT 6.3 Astra): an SSC child whose own SSC bit differs between the ends is visible at both ends
 * under a parent that is zero-scale at one end. A flipped link takes its SSC end's reading. Under a parent that
 * VANISHES ((2, 1, 1) -> (0, 1, 1); the child plain at prev under its scale, SSC at curr through its unscaled frame)
 * that reading interpolates against the rebuilt frame, which the flip forbids: INTERP_CUT_SSC_FLIP, not a collapsed
 * chain held at curr. Under a parent that APPEARS (the mirror) the SSC reading is F2 (a)'s: the child is carried with
 * its parent at its curr pose (both shown at curr relative to the moving model), no cut. The control, the same SSC bit
 * at both ends: it interpolates against the rebuilt frame under the vanishing parent, it is carried under the
 * appearing one */
static void test_hierarchy_ssc_flip_collapsed_parent(void)
{
    const uint16_t par[2] = {0xFFFF, 0};
    const double pz[3] = {0, 1, 1}, pv[3] = {2, 1, 1}, tc[3] = {1, 0.5, 0};
    InterpBoneRec r0[2], r1[2];
    float m0[12], m1[12], ma[12], w0[24], w1[24], out[24], cr[12];
    InterpBone bones[2];
    InterpSkelInfo info;
    mk(m0, 0, 1, 0, 0, ONE, ZERO);
    mk(m1, 0, 1, 0, 10, ONE, (const double[]){0.5, 0, 0});
    mk(ma, 0, 1, 0, 5, ONE, (const double[]){0.25, 0, 0}); /* the model at alpha 0.5 */
    InterpSkel s = skel_in(2, par, 1, w0, w1, r0, r1, m0, m1);
    for (int appear = 0; appear < 2; appear++) {
        r0[0] = brec(0, appear ? pz : pv, 0, 0, 1, 0, ZERO);
        r1[0] = brec(0, appear ? pv : pz, 0, 0, 1, 0, ZERO);
        r0[1] = brec(appear ? SSC : 0, ONE, 0, 0, 1, 30, tc); /* SSC at the end where the parent is zero */
        r1[1] = brec(appear ? 0 : SSC, ONE, 0, 0, 1, 40, tc);
        game_pose(2, par, 1, r0, m0, w0);
        game_pose(2, par, 1, r1, m1, w1);
        CHECK(fabs(det3d(w0 + 12)) > 0.5 && fabs(det3d(w1 + 12)) > 0.5); /* the child is visible at both ends */
        for (int ctl = 0; ctl < 2; ctl++) {
            if (ctl) { /* the control: SSC at both ends */
                r0[1].flags = r1[1].flags = SSC;
                game_pose(2, par, 1, r0, m0, w0);
                game_pose(2, par, 1, r1, m1, w1);
            }
            InterpResult r = interp_skel_prepare_ex(&s, bones, &info);
            if (!appear && !ctl)
                CHECK(r == INTERP_CUT_SSC_FLIP && info.cut_bone == 1);
            else if (!appear)
                CHECK(r == 0 && info.ssc_uframe == 1 && bones[bones[1].slot].collapse == INTERP_COLLAPSE_NONE);
            else {
                CHECK(r == 0 && info.ssc_uframe == 0 && bones[bones[1].slot].collapse == INTERP_COLLAPSE_CHAIN);
                CHECK(interp_skel_eval_ex(&s, bones, &info, 0.5f, out) == 0);
                for (int x = 0; x < 2; x++) { /* both carried by the model's motion: curr relative to each other */
                    carry_ref(ma, m1, w1 + x * 12, cr);
                    CHECK(max_diff(out + x * 12, cr, 12) < 4 * EPS);
                }
            }
        }
    }
}

/* adjudication F5 (GPT 6.3 Astra): a part that appears on a moving parent whose frame cannot carry it is not left
 * at curr, detached: the parent's record scale (1, 1, 1) -> (-1, -1, 1) flips two signs (its own TRS keeps its
 * handedness and moves 3 units), so U_p(a) cannot be formed; the skeleton cuts INTERP_CUT_SSC_FLIP. Likewise a
 * singular moving parent (INTERP_CUT_SINGULAR) and a model that fails its guard (the model's bits). A part that
 * vanishes (zero at curr) has nothing visible to detach: no cut */
static void test_degenerate_carry_unusable(void)
{
    const uint16_t par[2] = {0xFFFF, 0};
    const double pneg[3] = {-1, -1, 1}, zero3[3] = {0, 0, 0};
    InterpBoneRec r0[2], r1[2];
    float w0[24], w1[24];
    InterpBone bones[2];
    InterpSkelInfo info;
    InterpSkel s = skel_in(2, par, 1, w0, w1, r0, r1, NULL, NULL);
    r0[0] = brec(0, ONE, 0, 0, 1, 0, ZERO);
    r1[0] = brec(0, pneg, 0, 0, 1, 0, (const double[]){3, 0, 0});
    for (int pass = 0; pass < 2; pass++) { /* pass 0: the part appears; pass 1: it vanishes */
        r0[1] = brec(SSC, pass ? ONE : zero3, 0, 0, 1, 0, ZERO);
        r1[1] = brec(SSC, pass ? zero3 : ONE, 0, 0, 1, 0, ZERO);
        game_pose(2, par, 1, r0, NULL, w0);
        game_pose(2, par, 1, r1, NULL, w1);
        InterpResult r = interp_skel_prepare_ex(&s, bones, &info);
        if (pass)
            CHECK(r == 0 && info.collapsed == 1);
        else
            CHECK(r == INTERP_CUT_SSC_FLIP && info.cut_bone == 1);
    }
    /* a plain link whose moving parent (uniform scale 0.005, |det| 1.25e-7) cannot be inverted: an appearing child
     * cuts INTERP_CUT_SINGULAR, as a child visible at both ends would; a vanishing one does not */
    const double sm[3] = {0.005, 0.005, 0.005};
    s.mode = 0;
    r0[0] = brec(0, sm, 0, 0, 1, 0, ZERO);
    r1[0] = brec(0, sm, 0, 0, 1, 20, (const double[]){1, 0, 0});
    for (int pass = 0; pass < 2; pass++) {
        r0[1] = brec(0, pass ? ONE : zero3, 0, 0, 1, 0, ZERO);
        r1[1] = brec(0, pass ? zero3 : ONE, 0, 0, 1, 0, ZERO);
        game_pose(2, par, 0, r0, NULL, w0);
        game_pose(2, par, 0, r1, NULL, w1);
        InterpResult r = interp_skel_prepare_ex(&s, bones, &info);
        if (pass)
            CHECK(r == 0 && info.collapsed == 1);
        else
            CHECK(r == INTERP_CUT_SINGULAR && info.cut_bone == 1);
    }
    /* a zero-scale root that appears under a model teleporting 5 units: the model pair's guard, as for a visible
     * model-local root (INTERP_SKEL_CUT_MODEL) */
    float m0[12], m1[12];
    mk(m0, 0, 0, 1, 0, ONE, ZERO);
    mk(m1, 0, 0, 1, 0, ONE, (const double[]){5, 0, 0});
    s.model0 = m0; s.model1 = m1;
    r0[0] = brec(0, zero3, 0, 0, 1, 0, ZERO);
    r1[0] = brec(0, ONE, 0, 0, 1, 10, ZERO);
    r0[1] = r1[1] = brec(0, ONE, 0, 0, 1, 0, (const double[]){0.5, 0, 0});
    game_pose(2, par, 0, r0, m0, w0);
    game_pose(2, par, 0, r1, m1, w1);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == INTERP_CUT_TELEPORT && info.cut_bone == INTERP_SKEL_CUT_MODEL);
}

/* adjudication F2, Sean's option (a): a zero-scale part that APPEARS (S 0 at prev, (1.2, 0.9, 1.1) at curr) on a body
 * moving 2 units is shown at its curr pose from alpha 0+, carried by the body's motion, like every collapsed bone. Its
 * visible SSC child 2 (and 2's plain child 3 and SSC child 4) join its collapsed subtree for that tick: carried with
 * it, so 2's origin stays on the shown joint W_1(a) t2 and the subtree pops in with the part, as the game's own
 * one-tick change does (no cut). Interpolated against the part's rebuilt frame, where S_1(a) (.) t2 still grows from 0,
 * 2's origin was 0.22 from that joint at alpha 0.5. The vanishing mirror shows the part at its zero-scale curr pose,
 * hidden, for the whole tick: nothing shown to hold, so 2, 3 and 4 keep interpolating, exact against the game's
 * composition of the interpolated records. A zero-scale ROOT without the model (its frame cannot be rebuilt) that
 * appears no longer cuts INTERP_CUT_DEGENERATE_SSC: it and its SSC child are curr */
static void test_degenerate_appear_ssc(void)
{
    enum { N = 5 };
    const uint16_t par[N] = {0xFFFF, 0, 1, 2, 2};
    const double sr[3] = {1.3, 1, 0.8}, sv[3] = {1.2, 0.9, 1.1}, s2[3] = {0.9, 1.1, 1}, zero3[3] = {0, 0, 0},
                 t1[3] = {0.5, 0, 0}, t2[3] = {0.2, 0.4, 0}, t3[3] = {0, 0.3, 0}, t4[3] = {0.1, 0, 0.2};
    InterpBoneRec r0[N], r1[N], ra[N];
    float w0[N * 12], w1[N * 12], out[N * 12], ref[N * 12], cr[12];
    InterpBone bones[N];
    InterpSkelInfo info;
    InterpSkel s = skel_in(N, par, 1, w0, w1, r0, r1, NULL, NULL);
    for (int appear = 1; appear >= 0; appear--) {
        r0[0] = brec(0, sr, 0, 1, 0, 0, ZERO);
        r1[0] = brec(0, sr, 0, 1, 0, 20, (const double[]){2, 0, 0});
        r0[1] = brec(0, appear ? zero3 : sv, 0, 0, 1, 10, t1); /* the part, a plain child of the body */
        r1[1] = brec(0, appear ? sv : zero3, 0, 0, 1, 30, t1);
        r0[2] = brec(SSC, s2, 0, 0, 1, 5, t2);
        r1[2] = brec(SSC, s2, 0, 0, 1, 25, t2);
        r0[3] = brec(0, ONE, 1, 0, 0, 0, t3);
        r1[3] = brec(0, ONE, 1, 0, 0, 20, t3);
        r0[4] = brec(SSC, ONE, 0, 1, 0, 0, t4);
        r1[4] = brec(SSC, ONE, 0, 1, 0, 15, t4);
        game_pose(N, par, 1, r0, NULL, w0);
        game_pose(N, par, 1, r1, NULL, w1);
        CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0);
        CHECK(bones[bones[1].slot].collapse == INTERP_COLLAPSE_UFRAME && bones[bones[1].slot].carry == 1);
        if (appear) {
            CHECK(info.collapsed == 4 && info.ssc == 0 && info.ssc_uframe == 0);
            for (int x = 2; x < N; x++)
                CHECK(bones[bones[x].slot].collapse == INTERP_COLLAPSE_CHAIN && bones[bones[x].slot].carry == 1);
        } else {
            CHECK(info.collapsed == 1 && info.ssc == 2 && info.ssc_uframe == 1);
            for (int x = 2; x < N; x++)
                CHECK(bones[bones[x].slot].collapse == INTERP_COLLAPSE_NONE);
        }
        double worst = 0;
        for (int k = 1; k < 8; k++) {
            float a = k / 8.0f;
            CHECK(interp_skel_eval_ex(&s, bones, &info, a, out) == 0);
            double s1a[3];
            for (int j = 0; j < 3; j++) s1a[j] = appear ? lerpd(0, sv[j], a) : lerpd(sv[j], 0, a);
            ra[0] = brec(0, sr, 0, 1, 0, 20.0 * a, (const double[]){2.0 * a, 0, 0});
            ra[1] = brec(0, s1a, 0, 0, 1, 10 + 20.0 * a, t1);
            ra[2] = brec(SSC, s2, 0, 0, 1, 5 + 20.0 * a, t2);
            ra[3] = brec(0, ONE, 1, 0, 0, 20.0 * a, t3);
            ra[4] = brec(SSC, ONE, 0, 1, 0, 15.0 * a, t4);
            game_pose(N, par, 1, ra, NULL, ref);
            worst = fmax(worst, max_diff(out, ref, 12)); /* the body */
            for (int x = 1; x < (appear ? N : 2); x++) { /* carried by the body's motion */
                carry_ref(ref, w1, w1 + x * 12, cr);
                CHECK(max_diff(out + x * 12, cr, 12) < 4 * EPS);
            }
            if (appear) { /* 2's origin on the shown part's joint W_1(a) t2 (the SSC origin U_1 (S_1 (.) t2) = W_1 t2) */
                float joint[3], org[3], o0[3] = {0, 0, 0}, tf[3] = {(float)t2[0], (float)t2[1], (float)t2[2]};
                xform(out + 12, tf, joint);
                xform(out + 24, o0, org);
                CHECK_NEAR(dist3(joint, org), 0, 4 * EPS);
            } else
                for (int x = 2; x < N; x++)
                    worst = fmax(worst, max_diff(out + x * 12, ref + x * 12, 12));
        }
        CHECK(worst < 4 * EPS);
    }
    /* a zero-scale root without the model appears under its visible SSC child: no frame to rebuild, none needed */
    const uint16_t par2[2] = {0xFFFF, 0};
    float v0[24], v1[24], o2[24];
    InterpBone b2[2];
    InterpBoneRec q0[2], q1[2];
    q0[0] = brec(0, zero3, 0, 0, 1, 10, t1);
    q1[0] = brec(0, sv, 0, 0, 1, 30, t1);
    q0[1] = brec(SSC, ONE, 0, 0, 1, 0, t2);
    q1[1] = brec(SSC, ONE, 0, 0, 1, 20, t2);
    game_pose(2, par2, 1, q0, NULL, v0);
    game_pose(2, par2, 1, q1, NULL, v1);
    InterpSkel s2r = skel_in(2, par2, 1, v0, v1, q0, q1, NULL, NULL);
    CHECK(interp_skel_prepare_ex(&s2r, b2, &info) == 0 && b2[b2[1].slot].collapse == INTERP_COLLAPSE_CHAIN);
    CHECK(interp_skel_eval_ex(&s2r, b2, &info, 0.5f, o2) == 0 && memcmp(o2, v1, sizeof o2) == 0);
}

/* re-check F1 (GPT 6.3 Astra, of c6e1a805): a collapsed subtree whose head A is hidden at curr and whose moving frame
 * cannot carry it (the root's record scale (1, 1, 1) -> (-1, -1, 1) flips two signs while it moves 3 units) is w1. A
 * zero-scale bone deeper in it that appears (B, an SSC child of the always-hidden A), and B's visible SSC child C
 * (carried with B, F2 (a)), would sit at curr, 1.5 units from the interpolated root at alpha 0.5. The skeleton cuts
 * with the head's reason, INTERP_CUT_SSC_FLIP, as when the head itself is visible at curr, with or without C. A B that
 * vanishes instead is hidden at curr, and so is a plain child of it (unit scale, but under B's zero): no cut. The
 * control without the flip ((1, 1, 1) -> (1.2, 1, 1)): B and C are carried with A, on the root's joint (all offsets
 * zero) */
static void test_degenerate_carry_failed_member(void)
{
    enum { N = 4 };
    const uint16_t par[N] = {0xFFFF, 0, 1, 2};
    const double pneg[3] = {-1, -1, 1}, pst[3] = {1.2, 1, 1}, zero3[3] = {0, 0, 0};
    InterpBoneRec r0[N], r1[N];
    float w0[N * 12], w1[N * 12], out[N * 12], o0[3] = {0, 0, 0}, org[3], orgr[3];
    InterpBone bones[N];
    InterpSkelInfo info;
    InterpSkel s = skel_in(N, par, 1, w0, w1, r0, r1, NULL, NULL);
    for (int pass = 0; pass < 4; pass++) { /* 0: B and C; 1: B alone; 2: B vanishes, C plain; 3: the control */
        s.nbones = pass == 1 ? 3 : N;
        r0[0] = brec(0, ONE, 0, 0, 1, 0, ZERO);
        r1[0] = brec(0, pass == 3 ? pst : pneg, 0, 0, 1, 0, (const double[]){3, 0, 0});
        r0[1] = r1[1] = brec(SSC, zero3, 0, 0, 1, 0, ZERO);           /* A: hidden at both ends */
        r0[2] = brec(SSC, pass == 2 ? ONE : zero3, 0, 0, 1, 0, ZERO); /* B appears (vanishes in pass 2) */
        r1[2] = brec(SSC, pass == 2 ? zero3 : ONE, 0, 0, 1, 10, ZERO);
        r0[3] = brec(pass == 2 ? 0 : SSC, ONE, 0, 0, 1, 0, ZERO); /* C: visible (plain under B in pass 2) */
        r1[3] = brec(pass == 2 ? 0 : SSC, ONE, 0, 0, 1, 20, ZERO);
        game_pose(s.nbones, par, 1, r0, NULL, w0);
        game_pose(s.nbones, par, 1, r1, NULL, w1);
        InterpResult r = interp_skel_prepare_ex(&s, bones, &info);
        if (pass < 2) {
            CHECK(r == INTERP_CUT_SSC_FLIP && info.cut_bone == 2);
            if (!r && interp_skel_eval_ex(&s, bones, &info, 0.5f, out) == 0) { /* the defect: B left at curr */
                xform(out, o0, orgr);
                xform(out + 24, o0, org);
                CHECK_NEAR(dist3(org, orgr), 0, 4 * EPS);
            }
        } else if (pass == 2)
            CHECK(r == 0 && bones[bones[3].slot].collapse == INTERP_COLLAPSE_CHAIN);
        else {
            CHECK(r == 0 && bones[bones[1].slot].carry == 1);
            CHECK(interp_skel_eval_ex(&s, bones, &info, 0.5f, out) == 0);
            xform(out, o0, orgr);
            for (int x = 2; x < N; x++) {
                xform(out + x * 12, o0, org);
                CHECK_NEAR(dist3(org, orgr), 0, 4 * EPS);
            }
        }
    }
}

/* re-check F2 (GPT 6.3 Astra, of c6e1a805): the head of a collapsed subtree whose own link flips (B appears, plain at
 * prev and SSC at curr, under a root stretching 1.5 -> 2 in x) has no one frame to be carried by. The scaled W_root
 * put B's stretch-free curr pose under the root's interpolated stretch (x basis 1.75 / 2 = 0.875 at alpha 0.5, not 1).
 * The skeleton cuts INTERP_CUT_SSC_FLIP when the subtree is visible at curr, with or without B's visible SSC child C
 * (carried with B, F2 (a)). The controls: B SSC at both ends is carried by the root's unscaled frame, x basis 1; under
 * a static root the flipped B has no motion to follow and is curr, no cut */
static void test_degenerate_carry_flipped_link(void)
{
    enum { N = 3 };
    const uint16_t par[N] = {0xFFFF, 0, 1};
    const double sa[3] = {1.5, 1, 1}, sb[3] = {2, 1, 1}, zero3[3] = {0, 0, 0};
    InterpBoneRec r0[N], r1[N];
    float w0[N * 12], w1[N * 12], out[N * 12];
    InterpBone bones[N];
    InterpSkelInfo info;
    InterpSkel s = skel_in(N, par, 1, w0, w1, r0, r1, NULL, NULL);
    for (int pass = 0; pass < 4; pass++) { /* 0: B and C; 1: B alone; 2: the control, B and C; 3: a static root */
        s.nbones = pass == 1 ? 2 : N;
        r0[0] = brec(0, sa, 0, 0, 1, 0, ZERO);
        r1[0] = brec(0, pass == 3 ? sa : sb, 0, 0, 1, 0, ZERO);
        r0[1] = brec(pass == 2 ? SSC : 0, zero3, 0, 0, 1, 0, ZERO);
        r1[1] = brec(SSC, ONE, 0, 0, 1, 0, ZERO);
        r0[2] = r1[2] = brec(SSC, ONE, 0, 0, 1, 0, ZERO);
        game_pose(s.nbones, par, 1, r0, NULL, w0);
        game_pose(s.nbones, par, 1, r1, NULL, w1);
        InterpResult r = interp_skel_prepare_ex(&s, bones, &info);
        if (pass < 2) {
            CHECK(r == INTERP_CUT_SSC_FLIP && info.cut_bone == 1);
            if (!r && interp_skel_eval_ex(&s, bones, &info, 0.5f, out) == 0) /* the defect: B under the stretch */
                CHECK_NEAR(col_len(out + 12, 0), 1.0, 4 * EPS);
        } else if (pass == 2) {
            CHECK(r == 0 && bones[bones[1].slot].attach == INTERP_ATTACH_SSC);
            CHECK(interp_skel_eval_ex(&s, bones, &info, 0.5f, out) == 0);
            CHECK_NEAR(col_len(out + 12, 0), 1.0, 4 * EPS);
            CHECK_NEAR(col_len(out + 24, 0), 1.0, 4 * EPS);
        } else {
            CHECK(r == 0 && bones[bones[0].slot].same == 1);
            CHECK(interp_skel_eval_ex(&s, bones, &info, 0.5f, out) == 0 && memcmp(out, w1, sizeof out) == 0);
        }
    }
}

/* adjudication F7, Sean's option (b): a root whose bone record has the callback flag 0x10 never takes the model. The
 * callback variant (model + 0x16c set) hands such a bone to the model's callback after composing it, and the callback
 * may overwrite its world matrix (func_00676F18.c:96-100, 188-190; func_006776F8.c:264-266), so it need not hang off
 * the model. Here the callback root moves 1 unit along x in world space while the model (uniform scale 1.2, so the
 * root's model-local L is a clean TRS and the shear fallback cannot tell) turns 40 degrees and moves: it
 * interpolates its world TRS bit-identically to interp_rigid (a straight line), not model(a) L(a) (an arc). A plain
 * child follows it; a second root without the flag still takes the model. Counted in info.cb_* */
static void test_virtual_root_callback(void)
{
    enum { N = 3 };
    const uint16_t par[N] = {0xFFFF, 0, 0xFFFF};
    const double mu[3] = {1.2, 1.2, 1.2}, tc[3] = {0, 0.5, 0}, t2[3] = {2, 0, 0};
    const uint32_t CB = INTERP_BONEREC_CALLBACK;
    float m0[12], m1[12], ma[12], w0[N * 12], w1[N * 12], out[N * 12], rig[12], ref[12], l[12];
    InterpBoneRec r0[N], r1[N];
    InterpBone bones[N];
    InterpSkelInfo info;
#define CB_POSE(w, mm, a)                                                                                \
    do {                                                                                                 \
        mk((w), 0, 0, 1, 10 + 10.0 * (a), ONE, (const double[]){2 + (a), 1, 0}); /* by the callback */    \
        mk(l, 1, 0, 0, 30.0 * (a), ONE, tc); mul_ref((w), l, (w) + 12);                                  \
        mk(l, 0, 1, 1, 20 + 15.0 * (a), ONE, t2); mul_ref((mm), l, (w) + 24);                            \
    } while (0)
    mk(m0, 0, 1, 0, 0, mu, ZERO);
    mk(m1, 0, 1, 0, 40, mu, (const double[]){1, 0, 0});
    CB_POSE(w0, m0, 0.0);
    CB_POSE(w1, m1, 1.0);
    for (int b = 0; b < N; b++)
        r0[b] = r1[b] = brec(b == 0 ? CB : 0, ONE, 0, 0, 1, 0, ZERO); /* only flags and scales are read here */
    InterpSkel s = skel_in(N, par, 0, w0, w1, r0, r1, m0, m1);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0);
    CHECK(bones[bones[0].slot].attach == INTERP_ATTACH_WORLD && bones[bones[2].slot].attach == INTERP_ATTACH_MODEL);
    CHECK(info.vroot == 1 && info.vroot_fallback == 0);
    CHECK(info.cb_root == 1 && info.cb_world == 1 && info.cb_cut == 0);
    double worst = 0;
    for (int k = 1; k < 8; k++) {
        float a = k / 8.0f, org[3], o0[3] = {0, 0, 0}, line[3] = {2 + a, 1, 0};
        CHECK(interp_skel_eval_ex(&s, bones, &info, a, out) == 0);
        CHECK(interp_rigid(w0, w1, a, rig) == 0 && memcmp(out, rig, 48) == 0);
        xform(out, o0, org);
        if (k == 4)
            CHECK_NEAR(dist3(org, line), 0, 4 * EPS); /* the straight world line, not the model's arc */
        mk(l, 1, 0, 0, 30.0 * a, ONE, tc);
        mul_ref(rig, l, ref);
        worst = fmax(worst, max_diff(out + 12, ref, 12)); /* the child follows the callback root */
        mk(ma, 0, 1, 0, 40.0 * a, mu, (const double[]){a, 0, 0});
        mk(l, 0, 1, 1, 20 + 15.0 * a, ONE, t2);
        mul_ref(ma, l, ref);
        worst = fmax(worst, max_diff(out + 24, ref, 12)); /* the plain root rides the model */
    }
    CHECK(worst < 4 * EPS);
    /* the flag at one end is enough; it is read in every mode the records are given in */
    r1[0].flags = 0;
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0 && bones[bones[0].slot].attach == INTERP_ATTACH_WORLD);
    s.mode = 2;
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0 && bones[bones[0].slot].attach == INTERP_ATTACH_WORLD);
    CHECK(info.cb_root == 1 && info.cb_world == 1);
    s.mode = 0;
    r1[0].flags = CB;
    /* a static callback root: seen, not interpolated */
    memcpy(w1, w0, 24 * sizeof(float));
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0 && bones[bones[0].slot].same == 1);
    CHECK(info.cb_root == 1 && info.cb_world == 0 && info.cb_cut == 0);
    CHECK(interp_skel_eval_ex(&s, bones, &info, 0.5f, out) == 0 && memcmp(out, w1, 24 * sizeof(float)) == 0);
    /* under a non-uniform model scale (1, 1.5, 1) a callback root that does hang off the model, rotated against the
     * scale axes, shears in world space: INTERP_CUT_SHEAR, as every root before the virtual root */
    const double ms[3] = {1, 1.5, 1};
    mk(m0, 0, 1, 0, 0, ms, ZERO);
    mk(m1, 0, 1, 0, 20, ms, (const double[]){1, 0, 0});
    for (int e = 0; e < 2; e++) {
        float *w = e ? w1 : w0;
        mk(l, 1, 0.3, 0.2, 10 + 30.0 * e, ONE, tc);
        mul_ref(e ? m1 : m0, l, w);
        mk(l, 1, 0, 0, 30.0 * e, ONE, tc);
        mul_ref(w, l, w + 12);
        mk(l, 0, 1, 1, 20 + 15.0 * e, ONE, t2);
        mul_ref(e ? m1 : m0, l, w + 24);
    }
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == INTERP_CUT_SHEAR && info.cut_bone == 0);
    CHECK(info.cb_root == 1 && info.cb_world == 0 && info.cb_cut == 1);
    /* a zero-scale callback root: its unscaled frame is not model * [R | t], so a visible SSC child of it, hidden at
     * both ends, cuts INTERP_CUT_DEGENERATE_SSC (as without the model). When the root appears, the child is carried
     * with it instead (F2 (a)), and the model does not carry them: both are curr */
    const uint16_t par2[2] = {0xFFFF, 0};
    const double zero3[3] = {0, 0, 0}, sv[3] = {1.2, 0.9, 1.1}, t1[3] = {0.5, 0, 0}, tq[3] = {0.2, 0.4, 0};
    float v0[24], v1[24], o2[24];
    InterpBone b2[2];
    InterpBoneRec q0[2], q1[2];
    mk(m0, 0, 1, 0, 0, mu, ZERO);
    mk(m1, 0, 1, 0, 20, mu, (const double[]){1, 0, 0});
    InterpSkel s2 = skel_in(2, par2, 1, v0, v1, q0, q1, m0, m1);
    for (int appear = 0; appear < 2; appear++) {
        q0[0] = brec(CB, zero3, 0, 0, 1, 10, t1);
        q1[0] = brec(CB, appear ? sv : zero3, 0, 0, 1, 30, t1);
        q0[1] = brec(SSC, ONE, 0, 0, 1, 0, tq);
        q1[1] = brec(SSC, ONE, 0, 0, 1, 20, tq);
        game_pose(2, par2, 1, q0, m0, v0);
        game_pose(2, par2, 1, q1, m1, v1);
        InterpResult r = interp_skel_prepare_ex(&s2, b2, &info);
        CHECK(info.cb_root == 1 && b2[b2[0].slot].attach == INTERP_ATTACH_WORLD);
        if (!appear)
            CHECK(r == INTERP_CUT_DEGENERATE_SSC && info.cut_bone == 1);
        else {
            CHECK(r == 0 && b2[b2[1].slot].collapse == INTERP_COLLAPSE_CHAIN);
            CHECK(interp_skel_eval_ex(&s2, b2, &info, 0.5f, o2) == 0 && memcmp(o2, v1, sizeof o2) == 0);
        }
    }
#undef CB_POSE
}

/* adjudication F8 (GPT 6.3 Astra): a visible parent's unscaled frame W_p diag(1 / S_p) leaves the 1e12 range
 * although W_p (1e10) and S_p (1e-4) are in range. Its determinant overflowed to inf, which passed the
 * |det| >= INTERP_MIN_PARENT_DET test with a zero inverse and erased the appearing SSC part it carries (a zero
 * basis that the final range check accepted). The frame is non-finite like a rebuilt one: the part, visible at
 * curr, cuts INTERP_CUT_NONFINITE */
static void test_unscaled_frame_range(void)
{
    const uint16_t par[2] = {0xFFFF, 0};
    const double big[3] = {1e10, 1e10, 1e10}, tiny[3] = {1e-4, 1e-4, 1e-4}, zero3[3] = {0, 0, 0};
    InterpBoneRec r0[2], r1[2];
    float w0[24], w1[24], out[24];
    InterpBone bones[2];
    InterpSkelInfo info;
    mk(w0, 0, 0, 1, 0, big, ZERO);
    mk(w1, 0, 0, 1, 10, big, (const double[]){1, 0, 0});
    mk(w0 + 12, 0, 0, 1, 0, zero3, ZERO);                          /* the part: zero at prev */
    mk(w1 + 12, 0, 0, 1, 10, big, (const double[]){1, 0, 0});      /* U_p1 (1e14) diag(1e-4) at curr */
    r0[0] = r1[0] = brec(0, tiny, 0, 0, 1, 0, ZERO);
    r0[1] = brec(SSC, zero3, 0, 0, 1, 0, ZERO);
    r1[1] = brec(SSC, tiny, 0, 0, 1, 0, ZERO);
    InterpSkel s = skel_in(2, par, 1, w0, w1, r0, r1, NULL, NULL);
    InterpResult r = interp_skel_prepare_ex(&s, bones, &info);
    CHECK(r == INTERP_CUT_NONFINITE && info.cut_bone == 1);
    if (!r) { /* the defect: the carried part has no basis left */
        CHECK(interp_skel_eval_ex(&s, bones, &info, 0.5f, out) == 0);
        CHECK(col_len(out + 12, 0) > 1.0);
    }
}

/* review F8: a non-finite record scale cuts only where the game reads it (not under both scale-identity bits) */
static void test_hierarchy_rec_nonfinite(void)
{
    const uint16_t par[2] = {0xFFFF, 0};
    InterpBoneRec r0[2], r1[2];
    float w0[24], w1[24];
    InterpBone bones[2];
    InterpSkelInfo info;
    r0[0] = r1[0] = brec(SONE, ONE, 0, 1, 0, 0, ZERO);
    r0[1] = brec(SSC, ONE, 0, 0, 1, 30, (const double[]){1, 0, 0});
    r1[1] = brec(SSC, ONE, 0, 0, 1, 40, (const double[]){1, 0, 0});
    game_pose(2, par, 1, r0, NULL, w0);
    game_pose(2, par, 1, r1, NULL, w1);
    InterpSkel s = skel_in(2, par, 1, w0, w1, r0, r1, NULL, NULL);
    r0[0].s[1] = NAN; /* ignored: both identity bits */
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0);
    r0[0].flags = 0;
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == INTERP_CUT_NONFINITE);
}

/* 4.9 #7: the model matrix as a virtual root. A root rotated under a non-uniform model scale (1, 1.5, 1) is
 * sheared in world space (a cut on the world TRS) but a clean TRS model-locally: exact with the model
 * prepended. A second root that does not hang off the model (the 00676F18 callback variant) falls back to its
 * world TRS on its own. The model pair takes the rigid guards */
static void test_virtual_root(void)
{
    enum { N = 3 };
    const uint16_t par[N] = {0xFFFF, 0, 0xFFFF};
    const double ms[3] = {1, 1.5, 1}, t0[3] = {0, 0.5, 0}, t1[3] = {0.4, 0, 0}, t2[3] = {2, 0, 0};
    float m0[12], m1[12], w0[N * 12], w1[N * 12], out[N * 12], ref[N * 12], l[12];
    InterpBone bones[N];
    InterpSkelInfo info;
#define VR_POSE(w, mm, a)                                                                               \
    do {                                                                                                \
        mk(l, 1, 0.3, 0.2, 10 + 30.0 * (a), ONE, t0); mul_ref(mm, l, (w));                               \
        mk(l, 0, 0, 1, 30.0 * (a), ONE, t1); mul_ref((w), l, (w) + 12);                                  \
        mk((w) + 24, 0, 1, 1, 20 + 15.0 * (a), ONE, t2);                                                 \
    } while (0)
    mk(m0, 0, 1, 0, 0, ms, ZERO);
    mk(m1, 0, 1, 0, 20, ms, (const double[]){1, 0, 0});
    VR_POSE(w0, m0, 0.0);
    VR_POSE(w1, m1, 1.0);
    InterpSkel s = skel_in(N, par, 0, w0, w1, NULL, NULL, NULL, NULL);
    CHECK(interp_skel_prepare(N, par, w0, w1, bones) == INTERP_CUT_SHEAR); /* the world TRS of root 0 shears */
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == INTERP_CUT_SHEAR && info.cut_bone == 0);
    s.model0 = m0; s.model1 = m1;
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0);
    CHECK(info.vroot == 1 && info.vroot_fallback == 1 && info.model_same == 0);
    CHECK(bones[bones[0].slot].attach == INTERP_ATTACH_MODEL && bones[bones[2].slot].attach == INTERP_ATTACH_WORLD);
    double worst = 0;
    for (int k = 1; k < 8; k++) {
        float a = k / 8.0f, ma[12];
        CHECK(interp_skel_eval_ex(&s, bones, &info, a, out) == 0);
        mk(ma, 0, 1, 0, 20.0 * a, ms, (const double[]){a, 0, 0});
        VR_POSE(ref, ma, a);
        double d = max_diff(out, ref, N * 12);
        if (d > worst) worst = d;
    }
    CHECK(worst < 4 * EPS);
    CHECK(interp_skel_eval_ex(&s, bones, &info, 0.0f, out) == 0 && memcmp(out, w0, sizeof out) == 0);
    CHECK(interp_skel_eval_ex(&s, bones, &info, 1.0f, out) == 0 && memcmp(out, w1, sizeof out) == 0);
    /* a static model: model(a) is model1 itself */
    VR_POSE(w0, m1, 0.0);
    s.model0 = m1;
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0 && info.model_same == 1 && info.vroot == 1);
    CHECK(interp_skel_eval_ex(&s, bones, &info, 0.5f, out) == 0);
    VR_POSE(ref, m1, 0.5);
    CHECK(max_diff(out, ref, N * 12) < 4 * EPS);
    /* a bit-identical root under a moving model is static: it need not hang off the model at all, and under a
     * uniformly scaled model its model-local L is a clean TRS, so the shear fallback could not tell */
    float mu0[12], mu1[12];
    const double mu[3] = {1.2, 1.2, 1.2};
    mk(mu0, 0, 1, 0, 0, mu, ZERO);
    mk(mu1, 0, 1, 0, 25, mu, (const double[]){1, 0, 0});
    VR_POSE(w0, mu0, 0.0);
    VR_POSE(w1, mu1, 1.0);
    memcpy(w1 + 24, w0 + 24, 48);
    s.model0 = mu0; s.model1 = mu1;
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0 && info.vroot_fallback == 0 && bones[bones[2].slot].same == 1);
    CHECK(interp_skel_eval_ex(&s, bones, &info, 0.5f, out) == 0 && memcmp(out + 24, w1 + 24, 48) == 0);
    /* the model teleports 5 units: the model pair's guard cuts the skeleton */
    float mt[12];
    mk(mt, 0, 1, 0, 20, ms, (const double[]){5, 0, 0});
    VR_POSE(w1, mt, 1.0);
    s.model0 = m0; s.model1 = mt;
    VR_POSE(w0, m0, 0.0);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == INTERP_CUT_TELEPORT && info.cut_bone == INTERP_SKEL_CUT_MODEL);
    /* the root's model-local offset jumps 5 units under a static model: the root's own guard */
    s.model0 = s.model1 = m1;
    VR_POSE(w0, m1, 0.0);
    VR_POSE(w1, m1, 1.0);
    mk(l, 1, 0.3, 0.2, 40, ONE, (const double[]){5, 0.5, 0});
    mul_ref(m1, l, w1);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == INTERP_CUT_TELEPORT && info.cut_bone == 0);
#undef VR_POSE
}

/* regression: mode 2 (Softimage) keeps the plain path with records too: it still cuts a non-uniform
 * accumulated parent scale (counted MODE2_CUT by the caller; no ALBW model uses mode 2), and mode 0's control
 * interpolates */
static void test_hierarchy_mode2_counted(void)
{
    const uint16_t par[2] = {0xFFFF, 0};
    const double sp[3] = {2, 1, 1}, tcs[3] = {2 * 1, 1 * 0.5, 0};
    float w0[24], w1[24];
    InterpBone bones[2];
    InterpSkelInfo info;
    InterpBoneRec r0[2], r1[2];
    mk(w0, 0, 0, 1, 0, sp, ZERO);
    memcpy(w1, w0, 48);
    mk(w0 + 12, 0, 0, 1, 40, sp, tcs);
    mk(w1 + 12, 0, 0, 1, 45, sp, tcs);
    r0[0] = r1[0] = brec(0, sp, 0, 0, 1, 0, ZERO);
    r0[1] = brec(SSC, ONE, 0, 0, 1, 40, (const double[]){1, 0.5, 0});
    r1[1] = brec(SSC, ONE, 0, 0, 1, 45, (const double[]){1, 0.5, 0});
    InterpSkel s = skel_in(2, par, 2, w0, w1, r0, r1, NULL, NULL);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == INTERP_CUT_SHEAR && info.ssc == 0);
    s.mode = 0; /* mode 0 never compensates: the same records give the standard pose, which interpolates */
    game_pose(2, par, 0, r0, NULL, w0);
    game_pose(2, par, 0, r1, NULL, w1);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0 && info.ssc == 0);
}

/* adjudication 2F.2 (Codex F7): mode 2 under a constant non-uniform parent scale (2, 1, 1) whose child turns 0 -> 90
 * degrees: both ends' W[p]^-1 W decompose cleanly (orthogonal columns, scale ratio 2), yet their midpoint is not the
 * game's (the plain hierarchy shears it). Mode 2 cuts on the parent's non-uniform accumulated scale itself; a uniform
 * one interpolates */
static void test_hierarchy_mode2_axis_aligned(void)
{
    const uint16_t par[2] = {0xFFFF, 0};
    const double sp[3] = {2, 1, 1}, su[3] = {1.5, 1.5, 1.5}, tc[3] = {1, 0, 0};
    float w0[24], w1[24];
    InterpBone bones[2];
    InterpSkelInfo info;
    InterpBoneRec r0[2], r1[2];
    for (int c = 0; c < 2; c++) {
        const double *s = c ? su : sp;
        /* Softimage: W = [R_p R_c | t] diag(S_p (.) S_c), S_c = 1 */
        mk(w0, 0, 0, 1, 0, s, ZERO);
        memcpy(w1, w0, 48);
        mk(w0 + 12, 0, 0, 1, 0, s, tc);
        mk(w1 + 12, 0, 0, 1, 90, s, tc);
        r0[0] = r1[0] = brec(0, s, 0, 0, 1, 0, ZERO);
        r0[1] = brec(0, ONE, 0, 0, 1, 0, tc);
        r1[1] = brec(0, ONE, 0, 0, 1, 90, tc);
        InterpSkel sk = skel_in(2, par, 2, w0, w1, r0, r1, NULL, NULL);
        InterpResult r = interp_skel_prepare_ex(&sk, bones, &info);
        if (!c) {
            CHECK(r == INTERP_CUT_SHEAR && info.cut_bone == 1);
        } else {
            CHECK(r == 0);
        }
    }
}

/* regression: the interp_skel_prepare / _eval wrappers equal _ex without records or model, and _ex with
 * consistent mode-0 records of a skeleton without degenerate scales equals both, bit for bit. (The wrappers
 * against the merged a48fdeb2 code: a differential fuzz of 100k random skeletons, 32- and 64-bit, gave 0
 * differences; see the PR.) */
static void test_hierarchy_ex_plain_equivalence(void)
{
    float w0[NB * 12], w1[NB * 12], o1[NB * 12], o2[NB * 12];
    InterpBone b1[NB], b2[NB];
    InterpSkelInfo info;
    InterpBoneRec r0[NB], r1[NB];
    skel_pose(w0, 0, 0, 0);
    skel_pose(w1, 60, 20, 1);
    InterpSkel s = skel_in(NB, PARENT, 0, w0, w1, NULL, NULL, NULL, NULL);
    CHECK(interp_skel_prepare(NB, PARENT, w0, w1, b1) == 0);
    CHECK(interp_skel_prepare_ex(&s, b2, &info) == 0);
    for (int b = 0; b < NB; b++) {
        r0[b].flags = r1[b].flags = 0;
        for (int j = 0; j < 3; j++) r0[b].s[j] = r1[b].s[j] = b == 0 ? 1.5f : 1.0f;
        memset(r0[b].local, 0, sizeof r0[b].local); /* unused by non-degenerate bones */
        memset(r1[b].local, 0, sizeof r1[b].local);
    }
    for (int pass = 0; pass < 2; pass++) {
        if (pass) {
            s.rec0 = r0; s.rec1 = r1;
            CHECK(interp_skel_prepare_ex(&s, b2, &info) == 0 && info.collapsed == 0 && info.ssc == 0);
        }
        for (int i = 0; i < NB; i++) {
            CHECK(b1[i].bone == b2[i].bone && b1[i].slot == b2[i].slot && b1[i].same == b2[i].same);
            if (!b1[i].same) /* a same bone's TRS is never written */
                CHECK(memcmp(&b1[i].a, &b2[i].a, sizeof b1[i].a) == 0 &&
                      memcmp(&b1[i].b, &b2[i].b, sizeof b1[i].b) == 0);
        }
        for (int k = 1; k < 8; k++) {
            CHECK(interp_skel_eval(NB, b1, w0, w1, k / 8.0f, o1) == 0);
            CHECK(interp_skel_eval_ex(&s, b2, &info, k / 8.0f, o2) == 0);
            CHECK(memcmp(o1, o2, sizeof o1) == 0);
        }
    }
}

/* known limitation: H3D scale mode 2 (Softimage, func_00677B90) under a NON-uniformly scaled parent is not
 * exact either. It composes the unscaled world Wu[c] = Wu[p] * [R_c | diag(S_p) T_c], accumulates
 * S[c] = S[p] * s_c componentwise and applies W = Wu * diag(S) last, so W[p]^-1 W[c] = diag(1 / S_p) R_c
 * diag(S_p) diag(s_c): sheared whenever S_p is non-uniform and R_c is not axis-aligned. Mode 0 (Standard,
 * W[c] = W[p] * L_c) of the same pose interpolates. */
static void test_hierarchy_softimage_limitation(void)
{
    const uint16_t par[2] = {0xFFFF, 0};
    const double sp[3] = {2, 1, 1}, tc[3] = {1, 0.5, 0}, tcs[3] = {2 * 1, 1 * 0.5, 0}; /* diag(S_p) T_c */
    float w0[24], w1[24], l[12];
    InterpBone bones[2];
    mk(w0, 0, 0, 1, 0, sp, ZERO); /* root: Wu = I, S = (2, 1, 1) */
    memcpy(w1, w0, 48);
    /* mode 2, child rotating 40 -> 45 degrees about z with s_c = 1: W[c] = [Rz * diag(S_p) | diag(S_p) T_c] */
    mk(w0 + 12, 0, 0, 1, 40, sp, tcs);
    mk(w1 + 12, 0, 0, 1, 45, sp, tcs);
    CHECK(interp_skel_prepare(2, par, w0, w1, bones) == INTERP_CUT_SHEAR);
    /* the control, mode 0: W[c] = W[p] * [Rz | T_c] */
    mk(l, 0, 0, 1, 40, ONE, tc);
    interp_mtx34_mul(w0, l, w0 + 12);
    mk(l, 0, 0, 1, 45, ONE, tc);
    interp_mtx34_mul(w1, l, w1 + 12);
    CHECK(interp_skel_prepare(2, par, w0, w1, bones) == 0);
}

/* non-finite bones: never SAME, never success */
static void test_hierarchy_nonfinite(void)
{
    float w0[NB * 12], w1[NB * 12];
    InterpBone bones[NB];
    skel_pose(w0, 0, 0, 0);
    memcpy(w1, w0, sizeof w1);
    w0[3 * 12 + 7] = w1[3 * 12 + 7] = NAN; /* identical NaN in both frames */
    CHECK(interp_skel_prepare(NB, PARENT, w0, w1, bones) == INTERP_CUT_NONFINITE);
}

/* ---- camera & cut latches ---- */

static void test_view_and_cuts(void)
{
    float v0[12], v1[12], o[12];
    /* a 30 degree orbit at radius 6 (eye chord 3.11 < 3.5) */
    look_at(v0, 0, 2, 6);
    look_at(v1, 6 * sin(30 * DEG), 2, 6 * cos(30 * DEG));
    CHECK(interp_view_cut(v0, v1, NULL, NULL, 0) == 0);
    CHECK(interp_view(v0, v1, 0.5f, o) == 0);
    /* rotation halfway, eye on the lerped chord (spec: LERP E), t = -R E */
    float ref[12];
    look_at(ref, 6 * sin(15 * DEG), 2, 6 * cos(15 * DEG));
    CHECK(rot_angle(o, v0) > 14.9 && rot_angle(o, v1) > 14.9 && rot_angle(o, v0) < 15.1);
    float e[3] = {0, 0, 0};
    for (int c = 0; c < 3; c++) e[c] = -(o[c] * o[3] + o[4 + c] * o[7] + o[8 + c] * o[11]);
    CHECK_NEAR(e[0], 0.5 * 6 * sin(30 * DEG), EPS);
    CHECK_NEAR(e[1], 2.0, EPS);
    CHECK_NEAR(e[2], 0.5 * (6 + 6 * cos(30 * DEG)), EPS);
    /* endpoints */
    CHECK(interp_view(v0, v1, 0.0f, o) == 0 && memcmp(o, v0, sizeof o) == 0);
    CHECK(interp_view(v0, v1, 1.0f, o) == 0 && memcmp(o, v1, sizeof o) == 0);
    CHECK(interp_view(v1, v1, 0.5f, o) == INTERP_SAME && memcmp(o, v1, sizeof o) == 0);

    /* geometric latches */
    look_at(v1, 6 * sin(36 * DEG), 2, 6 * cos(36 * DEG)); /* eye chord 3.71 > 3.5 */
    CHECK(interp_view_cut(v0, v1, NULL, NULL, 0) & INTERP_CUT_TELEPORT);
    CHECK(interp_view(v0, v1, 0.5f, o) & INTERP_CUT_TELEPORT);
    CHECK(memcmp(o, v1, sizeof o) == 0);
    float r1[12], r2[12]; /* turn in place: 30 degrees passes, 40 (dot 0.766 < 0.82) is a cut */
    mk(r1, 0, 1, 0, 30, ONE, ZERO);
    mk(r2, 0, 1, 0, 40, ONE, ZERO);
    float id[12];
    mk(id, 0, 1, 0, 0, ONE, ZERO);
    CHECK(interp_view_cut(id, r1, NULL, NULL, 0) == 0);
    CHECK(interp_view_cut(id, r2, NULL, NULL, 0) == INTERP_CUT_TURN);
    /* caller latches: pending cut and non-consecutive submissions */
    CHECK(interp_view_cut(id, r1, NULL, NULL, INTERP_CUT_PENDING) == INTERP_CUT_PENDING);
    CHECK(interp_view_cut(id, r1, NULL, NULL, INTERP_CUT_NONCONSEC) == INTERP_CUT_NONCONSEC);
    CHECK(interp_view_cut(id, id, NULL, NULL, INTERP_CUT_PENDING) == INTERP_CUT_PENDING);
    /* projection: 3DS-rotated perspective (focal on the xy off-diagonal), ortho, focal jumps */
    const float persp[16] = {0, 1.2f, 0, 0, -2.0f, 0, 0, 0, 0, 0, -1.0f, -0.2f, 0, 0, -1.0f, 0};
    float p2[16], ortho[16] = {0, 0.01f, 0, 0, -0.02f, 0, 0, 0, 0, 0, -0.01f, -1, 0, 0, 0, 1};
    CHECK(interp_view_cut(id, r1, persp, persp, 0) == 0);
    CHECK(interp_view_cut(id, r1, persp, ortho, 0) == INTERP_CUT_PROJ);
    /* the type flip alone: an ortho with the perspective's xy focal entries */
    memcpy(p2, persp, sizeof p2);
    p2[14] = 0; p2[15] = 1;
    CHECK(interp_view_cut(id, r1, persp, p2, 0) == INTERP_CUT_PROJ);
    CHECK(interp_view_cut(id, r1, p2, persp, 0) == INTERP_CUT_PROJ);
    CHECK(interp_view_cut(id, r1, p2, p2, 0) == 0);
    memcpy(p2, persp, sizeof p2);
    p2[1] *= 1.2f; p2[4] *= 1.2f; /* 20 % zoom: interpolate */
    CHECK(interp_view_cut(id, r1, persp, p2, 0) == 0);
    p2[1] = persp[1] * 1.3f; p2[4] = persp[4] * 1.3f; /* 30 %: cut */
    CHECK(interp_view_cut(id, r1, persp, p2, 0) == INTERP_CUT_PROJ);
    /* each focal axis on its own (row 0's xy, then row 1's xy) */
    memcpy(p2, persp, sizeof p2);
    p2[1] = persp[1] * 1.3f;
    CHECK(interp_view_cut(id, r1, persp, p2, 0) == INTERP_CUT_PROJ);
    memcpy(p2, persp, sizeof p2);
    p2[4] = persp[4] * 1.3f;
    CHECK(interp_view_cut(id, r1, persp, p2, 0) == INTERP_CUT_PROJ);
    /* non-finite projection, even in an element the focal / persp tests do not read */
    memcpy(p2, persp, sizeof p2);
    p2[10] = NAN;
    CHECK(interp_view_cut(id, r1, persp, p2, 0) == INTERP_CUT_NONFINITE);
    CHECK(interp_view_cut(id, r1, p2, persp, INTERP_CUT_PENDING) == (INTERP_CUT_NONFINITE | INTERP_CUT_PENDING));
    /* non-orthonormal view: no clean rotation, snap */
    float bad[12];
    memcpy(bad, r1, sizeof bad);
    bad[0] *= 1.1f;
    CHECK(interp_view(id, bad, 0.5f, o) == INTERP_CUT_SHEAR && memcmp(o, bad, sizeof o) == 0);
    /* the bit-identity fast path precedes the shape guards (spec 6.2.1): a bit-identical non-orthonormal pair
     * is SAME (output curr, as a cut would be); interp_view_cut has no SAME path and reports the shear */
    CHECK(interp_view(bad, bad, 0.5f, o) == INTERP_SAME && memcmp(o, bad, sizeof o) == 0);
    CHECK(interp_view_cut(bad, bad, NULL, NULL, 0) == INTERP_CUT_SHEAR);
    /* non-finite views: never SAME, never success, out = curr */
    memcpy(bad, id, sizeof bad);
    bad[7] = NAN;
    CHECK(interp_view(bad, bad, 0.5f, o) == INTERP_CUT_NONFINITE);
    CHECK(interp_view(id, bad, 0.0f, o) == INTERP_CUT_NONFINITE && memcmp(o, bad, sizeof o) == 0);
    CHECK(interp_view_cut(bad, id, NULL, NULL, 0) == INTERP_CUT_NONFINITE);
    /* a mirrored view is not a rotation either */
    memcpy(bad, id, sizeof bad);
    bad[0] = -1;
    CHECK(interp_view_cut(id, bad, NULL, NULL, 0) & INTERP_CUT_SHEAR);
}

/* ---- projection easing (the wall-merge camera) ---- */

/* the 3DS-rotated ProjMtx of a perspective camera as view_projection.c builds it (double precision, independent of
 * interp_math): the frustum from near / far, tan_half_fovy, aspect and the lens shift offset_y; then the 3DS screen
 * rotation (clip x = game y, clip y = -game x; the layout of test_view_and_cuts' persp) */
static void mk_proj(float p[16], double n, double f, double tan_half, double aspect, double offset_y)
{
    double h = n * tan_half * 2.0, w = h * aspect, cy = offset_y * h;
    double l = -w * 0.5, r = w * 0.5, b = cy - h * 0.5, t = cy + h * 0.5;
    double m[16] = {2 * n / (r - l), 0, (r + l) / (r - l), 0,
                    0, 2 * n / (t - b), (t + b) / (t - b), 0,
                    0, 0, -f / (f - n), -f * n / (f - n),
                    0, 0, -1, 0};
    for (int c = 0; c < 4; c++) {
        p[c] = (float)m[4 + c];
        p[4 + c] = (float)-m[c];
        p[8 + c] = (float)m[8 + c];
        p[12 + c] = (float)m[12 + c];
    }
}
/* where a view-space point lands on screen (clip xy / w, double precision) */
static void proj_screen(const float p[16], const double v[3], double s[2])
{
    double c[4];
    for (int r = 0; r < 4; r++) c[r] = p[r * 4] * v[0] + p[r * 4 + 1] * v[1] + p[r * 4 + 2] * v[2] + p[r * 4 + 3];
    s[0] = c[0] / c[3];
    s[1] = c[1] / c[3];
}

static void test_proj_ease(void)
{
    /* one tick of a wall-merge ease: the view angle narrows 5 % and the lens shifts down 4 % of the height */
    float p0[16], p1[16], o[16], q[16];
    mk_proj(p0, 1.0, 3000.0, 0.40, 400.0 / 240.0, 0.00);
    mk_proj(p1, 1.0, 3000.0, 0.42, 400.0 / 240.0, -0.04);
    static const float vid[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    CHECK(interp_view_cut(vid, vid, p0, p1, 0) == 0); /* the pair is not cut */
    /* the in-between picture's projection is the midpoint of the two, entry by entry ... */
    CHECK(interp_proj(p0, p1, 0.5f, o) == 0);
    for (int k = 0; k < 16; k++) CHECK_NEAR(o[k], 0.5 * ((double)p0[k] + (double)p1[k]), 1e-6);
    /* ... so every view-space point lands halfway between where the two ticks show it: the vertical shift (clip x of
       the rotated screen) and the zoom move in two equal steps, not one step per 60 Hz tick */
    static const double pts[4][3] = {{1, 2, -10}, {-3, 0.5, -25}, {0, -4, -7}, {6, 3, -60}};
    for (int i = 0; i < 4; i++) {
        double s0[2], s1[2], s[2];
        proj_screen(p0, pts[i], s0);
        proj_screen(p1, pts[i], s1);
        proj_screen(o, pts[i], s);
        CHECK(fabs(s1[0] - s0[0]) > 0.01); /* the ease moves the picture vertically */
        CHECK_NEAR(s[0], 0.5 * (s0[0] + s1[0]), 1e-5);
        CHECK_NEAR(s[1], 0.5 * (s0[1] + s1[1]), 1e-5);
    }
    /* a quarter of the way: a quarter of the step */
    CHECK(interp_proj(p0, p1, 0.25f, o) == 0);
    for (int k = 0; k < 16; k++) CHECK_NEAR(o[k], p0[k] + 0.25 * ((double)p1[k] - (double)p0[k]), 1e-6);
    /* endpoints bit-exact, NaN alpha as 0, out of [0, 1] clamped */
    CHECK(interp_proj(p0, p1, 0.0f, o) == 0 && memcmp(o, p0, sizeof o) == 0);
    CHECK(interp_proj(p0, p1, 1.0f, o) == 0 && memcmp(o, p1, sizeof o) == 0);
    CHECK(interp_proj(p0, p1, NAN, o) == 0 && memcmp(o, p0, sizeof o) == 0);
    CHECK(interp_proj(p0, p1, 1.5f, o) == 0 && memcmp(o, p1, sizeof o) == 0);
    /* bit-identical: SAME, curr */
    CHECK(interp_proj(p1, p1, 0.5f, o) == INTERP_SAME && memcmp(o, p1, sizeof o) == 0);
    /* the cuts interp_view_cut makes on the projection: never blended across, curr at every alpha */
    mk_proj(q, 1.0, 3000.0, 0.40 / 1.3, 400.0 / 240.0, 0.0); /* a 30 % zoom (focal jump) */
    for (int k = 0; k < 3; k++)
        CHECK(interp_proj(p0, q, 0.5f * (float)k, o) == INTERP_CUT_PROJ && memcmp(o, q, sizeof o) == 0);
    memcpy(q, p0, sizeof q);
    q[14] = 0; q[15] = 1; /* perspective -> orthographic */
    CHECK(interp_proj(p0, q, 0.5f, o) == INTERP_CUT_PROJ && memcmp(o, q, sizeof o) == 0);
    /* two orthographic projections (a UI / map camera panning) interpolate */
    float r0[16] = {0, 0.01f, 0, 0.1f, -0.02f, 0, 0, 0, 0, 0, -0.01f, -1, 0, 0, 0, 1}, r1[16];
    memcpy(r1, r0, sizeof r1);
    r1[3] = 0.2f;
    CHECK(interp_proj(r0, r1, 0.5f, o) == 0 && fabsf(o[3] - 0.15f) < 1e-6f);
    /* non-finite or out-of-range input (also an element the focal / type tests do not read): curr */
    memcpy(q, p1, sizeof q);
    q[10] = NAN;
    CHECK(interp_proj(p0, q, 0.5f, o) == INTERP_CUT_NONFINITE && memcmp(o, q, sizeof o) == 0);
    CHECK(interp_proj(q, p1, 0.5f, o) == INTERP_CUT_NONFINITE && memcmp(o, p1, sizeof o) == 0);
    memcpy(q, p1, sizeof q);
    q[11] = 2e12f;
    CHECK(interp_proj(p0, q, 0.5f, o) == INTERP_CUT_NONFINITE && memcmp(o, q, sizeof o) == 0);
    /* the guards do not depend on alpha */
    mk_proj(q, 1.0, 3000.0, 0.40 / 1.3, 400.0 / 240.0, 0.0);
    CHECK(interp_proj(p0, q, 0.0f, o) == INTERP_CUT_PROJ && memcmp(o, q, sizeof o) == 0);
}

/* review F1 (GPT-6.3 Astra): only the focal and lens-shift rows (0 and 1, the clip xy rows) are interpolated. The
 * depth and w rows stay the current ones: the replay keeps the current frame's fog LUT (func_003FBEE8, built from the
 * projection's depth coefficients) and polygon offset, both indexed by window depth, so a blended depth row would fog a
 * point as if it were at another distance */
static void test_proj_depth_kept(void)
{
    float p0[16], p1[16], o[16];
    /* near 1 -> 2, far 100, the same view angle: only the depth row changes (rows 0 / 1 are near-independent) */
    mk_proj(p0, 1.0, 100.0, 0.40, 400.0 / 240.0, 0.0);
    mk_proj(p1, 2.0, 100.0, 0.40, 400.0 / 240.0, 0.0);
    static const float vid[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    CHECK(interp_view_cut(vid, vid, p0, p1, 0) == 0);
    CHECK(!INTERP_IS_CUT(interp_proj(p0, p1, 0.5f, o)));
    CHECK(memcmp(o + 8, p1 + 8, 8 * sizeof(float)) == 0); /* the depth and w rows: the current ones, bit for bit */
    /* a point 10 units away gets the depth (so the fog) the current LUT was built for */
    static const double v[3] = {0.5, -0.25, -10.0};
    double z = 0, w = 0, z1 = 0, w1 = 0;
    for (int c = 0; c < 4; c++) {
        double vc = c < 3 ? v[c] : 1.0;
        z += o[8 + c] * vc;
        w += o[12 + c] * vc;
        z1 += p1[8 + c] * vc;
        w1 += p1[12 + c] * vc;
    }
    CHECK_NEAR(z / w, z1 / w1, 1e-7);
    /* a zoom with a lens shift and a depth change at once: xy halfway, depth current */
    mk_proj(p0, 1.0, 100.0, 0.40, 400.0 / 240.0, 0.00);
    mk_proj(p1, 2.0, 100.0, 0.42, 400.0 / 240.0, -0.04);
    CHECK(interp_proj(p0, p1, 0.5f, o) == 0);
    for (int k = 0; k < 8; k++) CHECK_NEAR(o[k], 0.5 * ((double)p0[k] + (double)p1[k]), 1e-6);
    CHECK(memcmp(o + 8, p1 + 8, 8 * sizeof(float)) == 0);
}

/* review F2 (GPT-6.3 Astra): pairs whose blend is singular or not one camera's are cut, in interp_proj and in
 * interp_view_cut alike: the clip xy rows negated together (equal focal lengths, a zero midpoint), one row reflected,
 * the screen axes rotated, and a w row of the opposite sign (p[14] -1 -> +1 with p[15] 0: w 0 at the midpoint) */
static void test_proj_singular_cut(void)
{
    float p0[16], q[16], o[16];
    mk_proj(p0, 1.0, 3000.0, 0.40, 400.0 / 240.0, -0.02);
    static const float vid[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    for (int kind = 0; kind < 5; kind++) {
        memcpy(q, p0, sizeof q);
        switch (kind) {
        case 0: /* both xy rows negated (a 180 degree screen rotation) */
            for (int k = 0; k < 8; k++) q[k] = -q[k];
            break;
        case 1: /* row 0 reflected */
            for (int k = 0; k < 4; k++) q[k] = -q[k];
            break;
        case 2: /* row 1 reflected */
            for (int k = 4; k < 8; k++) q[k] = -q[k];
            break;
        case 3: /* the screen axes rotated 90 degrees: (x, y) -> (-y, x) on both rows' xy */
            for (int r = 0; r < 2; r++) {
                float x = q[r * 4], y = q[r * 4 + 1];
                q[r * 4] = -y;
                q[r * 4 + 1] = x;
            }
            break;
        case 4: /* the opposite w row */
            q[14] = -q[14];
            break;
        }
        CHECK(interp_proj(p0, q, 0.5f, o) == INTERP_CUT_PROJ && memcmp(o, q, sizeof o) == 0);
        CHECK(interp_proj(q, p0, 0.5f, o) == INTERP_CUT_PROJ && memcmp(o, p0, sizeof o) == 0);
        CHECK(interp_view_cut(vid, vid, p0, q, 0) & INTERP_CUT_PROJ);
    }
    /* a small turn of the screen axes (a few degrees) is still one camera's: not cut */
    memcpy(q, p0, sizeof q);
    double c = cos(0.05), s = sin(0.05);
    for (int r = 0; r < 2; r++) {
        float x = q[r * 4], y = q[r * 4 + 1];
        q[r * 4] = (float)(c * x - s * y);
        q[r * 4 + 1] = (float)(s * x + c * y);
    }
    CHECK(interp_proj(p0, q, 0.5f, o) == 0);
    CHECK(!(interp_view_cut(vid, vid, p0, q, 0) & INTERP_CUT_PROJ));
}

/* ---- world-recovered lights ---- */

static void test_light_orbit(void)
{
    /* stationary world point light; camera orbits 30 degrees around the target */
    const float pw[3] = {1.0f, 2.0f, 0.5f};
    float v0[12], v1[12], va[12], pv0[3], pv1[3], o[3], want[3];
    look_at(v0, 0, 2, 6);
    look_at(v1, 6 * sin(30 * DEG), 2, 6 * cos(30 * DEG));
    xform(v0, pw, pv0);
    xform(v1, pw, pv1);
    double worst = 0, naive_worst = 0;
    for (int k = 1; k < 16; k++) {
        float a = k / 16.0f;
        CHECK(interp_view(v0, v1, a, va) == 0);
        CHECK(interp_light_pos(v0, pv0, v1, pv1, va, a, o) == 0); /* no snap */
        xform(va, pw, want); /* where the light is seen from the interpolated camera */
        double d = dist3(o, want);
        if (d > worst) worst = d;
        float naive[3] = {pv0[0] + (pv1[0] - pv0[0]) * a, pv0[1] + (pv1[1] - pv0[1]) * a, pv0[2] + (pv1[2] - pv0[2]) * a};
        d = dist3(naive, want);
        if (d > naive_worst) naive_worst = d;
    }
    printf("  orbit 30 deg point light: worst drift %.3g (naive view-space lerp %.3g)\n", worst, naive_worst);
    CHECK(worst < 1e-5);
    CHECK(naive_worst > 0.05);

    /* pure turn about the eye: the light's view-space position follows the ARC (|p_v| constant) */
    float r0[12], r1[12];
    mk(r0, 0, 1, 0, 0, ONE, ZERO);
    mk(r1, 0, 1, 0, 30, ONE, ZERO);
    const float pl[3] = {0, 0, -5};
    xform(r0, pl, pv0);
    xform(r1, pl, pv1);
    double chord = 0;
    for (int k = 1; k < 16; k++) {
        float a = k / 16.0f;
        interp_view(r0, r1, a, va);
        CHECK(interp_light_pos(r0, pv0, r1, pv1, va, a, o) == 0);
        double rad = sqrt((double)o[0] * o[0] + (double)o[1] * o[1] + (double)o[2] * o[2]);
        if (fabs(rad - 5.0) > chord) chord = fabs(rad - 5.0);
    }
    CHECK(chord < 1e-5);

    /* endpoints bit-exact */
    interp_view(v0, v1, 0.0f, va);
    CHECK(interp_light_pos(v0, pv0, v1, pv1, va, 0.0f, o) == 0 && memcmp(o, pv0, sizeof o) == 0);
    interp_view(v0, v1, 1.0f, va);
    CHECK(interp_light_pos(v0, pv0, v1, pv1, va, 1.0f, o) == 0 && memcmp(o, pv1, sizeof o) == 0);
    CHECK(interp_light_pos(v1, pv1, v1, pv1, v1, 0.5f, o) == INTERP_SAME && memcmp(o, pv1, sizeof o) == 0);
    /* a non-orthonormal producing view cannot be inverted as V^-1 = [R^T | -R^T t]: snap */
    float bad[12];
    memcpy(bad, v1, sizeof bad);
    bad[5] *= 2;
    CHECK(interp_light_pos(v0, pv0, bad, pv1, v1, 0.5f, o) == INTERP_CUT_SHEAR && memcmp(o, pv1, sizeof o) == 0);

    /* a MOVING world light under the orbit: world position lerps (not frozen at either end) */
    const float q0[3] = {1.0f, 2.0f, 0.5f}, q1[3] = {-1.0f, 1.0f, 2.5f};
    xform(v0, q0, pv0);
    xform(v1, q1, pv1);
    for (int k = 1; k < 8; k++) {
        float a = k / 8.0f, qa[3] = {q0[0] + (q1[0] - q0[0]) * a, q0[1] + (q1[1] - q0[1]) * a, q0[2] + (q1[2] - q0[2]) * a};
        interp_view(v0, v1, a, va);
        CHECK(interp_light_pos(v0, pv0, v1, pv1, va, a, o) == 0);
        xform(va, qa, want);
        CHECK(dist3(o, want) < 4 * EPS);
    }
}

/* the replay view differs from the (identical) producing views: still taken through world space */
static void test_light_replay_view(void)
{
    float id[12], va[12], o[3];
    mk(id, 0, 1, 0, 0, ONE, ZERO);
    mk(va, 0, 1, 0, 0, ONE, (const double[]){2, 0, 0}); /* replay view translated +2 on x */
    const float p[3] = {1, 0, 0};
    CHECK(interp_light_pos(id, p, id, p, va, 0.5f, o) == 0);
    CHECK_NEAR(o[0], 3.0, EPS);
    CHECK(interp_light_pos(id, p, id, p, va, 0.0f, o) == 0 && o[0] == 3.0f); /* endpoints too */
    CHECK(interp_light_pos(id, p, id, p, va, 1.0f, o) == 0 && o[0] == 3.0f);
    CHECK(interp_light_pos(id, p, id, p, id, 0.5f, o) == INTERP_SAME && memcmp(o, p, sizeof o) == 0);
    /* direction under a rotated replay view: d_v = -R_a d_w with d_w = -d */
    float rv[12], want[3];
    mk(rv, 0, 1, 0, 90, ONE, ZERO);
    const float d[3] = {1, 0, 0}, dw[3] = {-1, 0, 0};
    CHECK(interp_light_dir(id, d, id, d, rv, 0.5f, o) == 0);
    for (int i = 0; i < 3; i++) want[i] = -(rv[i * 4] * dw[0] + rv[i * 4 + 1] * dw[1] + rv[i * 4 + 2] * dw[2]);
    CHECK(dist3(o, want) < EPS);
    CHECK(interp_light_dir(id, d, id, d, rv, 1.0f, o) == 0 && dist3(o, want) < EPS);
    CHECK(interp_light_dir(id, d, id, d, id, 0.5f, o) == INTERP_SAME && memcmp(o, d, sizeof o) == 0);
    /* alpha 0 / 1 under a replay view that is not the producing one: the recovered endpoint itself, not a
     * magnitude lerp (1e8 + (1 - 1e8) * 1 is 0 in single precision) */
    float rz[12];
    mk(rz, 0, 0, 1, 90, ONE, ZERO);
    const float big[3] = {1e8f, 0, 0};
    CHECK(interp_light_dir(id, big, id, d, rz, 1.0f, o) == 0);
    CHECK_NEAR(o[0], 0.0, EPS);
    CHECK_NEAR(o[1], 1.0, EPS);
    CHECK_NEAR(o[2], 0.0, EPS);
    CHECK(interp_light_dir(id, d, id, big, rz, 0.0f, o) == 0);
    CHECK_NEAR(o[1], 1.0, EPS);
    CHECK(interp_light_dir(id, big, id, d, rz, 0.0f, o) == 0);
    CHECK_NEAR(o[1] / 1e8, 1.0, 1e-6);
}

/* the light jump guard (SPEC 6.2.5, Wave 2E decision E6): a point light whose WORLD position moved more than
 * INTERP_RIGID_MAX_DIST between the ticks is a cut (INTERP_CUT_TELEPORT, out = curr) at every alpha, whatever the views
 * do; a camera move alone (the light still in world space) is no jump. Directions are bounded: no distance guard */
static void test_light_pos_jump_guard(void)
{
    float v0[12], v1[12], va[12], pv0[3], pv1[3], o[3];
    look_at(v0, 0, 2, 6);
    look_at(v1, 1, 2, 6);
    const float w0[3] = {1, 0, 0}, w10[3] = {11, 0, 0}, w39[3] = {1, 3.9f, 0}, w41[3] = {1, 4.1f, 0};
    xform(v0, w0, pv0);
    xform(v1, w10, pv1);
    for (int k = 0; k < 3; k++) {
        float a = 0.5f * (float)k;
        interp_view(v0, v1, a, va);
        CHECK(interp_light_pos(v0, pv0, v1, pv1, va, a, o) == INTERP_CUT_TELEPORT && memcmp(o, pv1, sizeof o) == 0);
    }
    interp_view(v0, v1, 0.5f, va);
    xform(v1, w39, pv1); /* 3.9 units: interpolated */
    CHECK(interp_light_pos(v0, pv0, v1, pv1, va, 0.5f, o) == 0);
    xform(v1, w41, pv1); /* 4.1 units: cut */
    CHECK(interp_light_pos(v0, pv0, v1, pv1, va, 0.5f, o) == INTERP_CUT_TELEPORT && memcmp(o, pv1, sizeof o) == 0);
    /* a still camera too */
    float q0[3], q1[3];
    xform(v0, w0, q0);
    xform(v0, w10, q1);
    CHECK(interp_light_pos(v0, q0, v0, q1, v0, 0.5f, o) == INTERP_CUT_TELEPORT && memcmp(o, q1, sizeof o) == 0);
    /* the camera 10 units away, the light still in world space: the view-space values differ a lot, no jump */
    float vf[12];
    look_at(vf, 10, 2, 6);
    xform(v0, w0, q0);
    xform(vf, w0, q1);
    CHECK(interp_light_pos(v0, q0, vf, q1, vf, 0.5f, o) == 0);
    /* the world-hold fallback (curr at both ends) is never cut by it */
    xform(v1, w10, pv1);
    CHECK(interp_light_pos(v1, pv1, v1, pv1, va, 0.5f, o) == 0);
    /* directions: a long and a short vector interpolate */
    const float d0[3] = {10, 0, 0}, d1[3] = {0, 0.1f, 0};
    CHECK(interp_light_dir(v0, d0, v0, d1, v0, 0.5f, o) == 0);
}

/* E = -R^T t, the eye of a view (the EFT scope's eye source, Wave 2E) */
static void test_view_eye(void)
{
    float v[12], e[3];
    look_at(v, 3, 2, -6);
    interp_view_eye(v, e);
    const float want[3] = {3, 2, -6};
    CHECK(dist3(e, want) < 4 * EPS);
    float id[12];
    mk(id, 0, 1, 0, 0, ONE, (const double[]){-1, -2, -3});
    interp_view_eye(id, e);
    CHECK(e[0] == 1.0f && e[1] == 2.0f && e[2] == 3.0f);
    /* interp_view_motion: the quantities the TELEPORT / TURN guards threshold (telemetry, E11) */
    float a[12], b[12], de, dth;
    look_at(a, 0, 2, 6);
    look_at(b, 6 * sin(30 * DEG), 2, 6 * cos(30 * DEG));
    interp_view_motion(a, b, &de, &dth);
    double e0[3] = {0, 2, 6}, e1[3] = {6 * sin(30 * DEG), 2, 6 * cos(30 * DEG)}, n0 = 0, n1 = 0, dd = 0, dot = 0;
    for (int i = 0; i < 3; i++) { n0 += e0[i] * e0[i]; n1 += e1[i] * e1[i]; dd += (e1[i] - e0[i]) * (e1[i] - e0[i]); dot += e0[i] * e1[i]; }
    CHECK_NEAR(de, sqrt(dd), 1e-5);
    CHECK_NEAR(dth, acos(dot / sqrt(n0 * n1)) / DEG, 1e-3);
    interp_view_motion(a, a, &de, &dth);
    CHECK(de == 0.0f && dth == 0.0f);
    memcpy(b, a, sizeof b);
    b[3] = NAN;
    interp_view_motion(a, b, &de, &dth);
    CHECK(de != de && dth != dth);
}

/* non-finite light data: INTERP_CUT_NONFINITE with out = curr; overflow-safe norms */
static void test_light_nonfinite(void)
{
    float id[12], bad[12], o[3];
    mk(id, 0, 1, 0, 0, ONE, ZERO);
    const float p0[3] = {1, 0, 0}, p1[3] = {1, 1, 0}, pn[3] = {NAN, 0, 0};
    memcpy(bad, id, sizeof bad);
    bad[3] = NAN; /* NaN in the replay view's translation */
    CHECK(interp_light_pos(id, p0, id, p1, bad, 0.5f, o) == INTERP_CUT_NONFINITE && memcmp(o, p1, sizeof o) == 0);
    CHECK(interp_light_dir(id, p0, id, p1, bad, 0.5f, o) == INTERP_CUT_NONFINITE);
    CHECK(interp_light_pos(bad, p0, id, p1, id, 0.5f, o) == INTERP_CUT_NONFINITE);
    CHECK(interp_light_pos(id, pn, id, pn, id, 0.5f, o) == INTERP_CUT_NONFINITE); /* identical NaN: not SAME */
    CHECK(interp_light_pos(id, p0, id, pn, id, 0.0f, o) == INTERP_CUT_NONFINITE);
    /* huge positions whose world-space difference overflows */
    const float h0[3] = {3e38f, 0, 0}, h1[3] = {-3e38f, 0, 0};
    CHECK(interp_light_pos(id, h0, id, h1, id, 0.5f, o) == INTERP_CUT_NONFINITE);
    CHECK(interp_light_pos(id, h0, id, h1, id, 0.0f, o) == INTERP_CUT_NONFINITE);
    /* out of range (> 1e12): cut at every alpha, never an overflow-dependent result */
    const float d0[3] = {1e20f, 0, 0}, d1[3] = {0, 0, 1e20f};
    const float g0[3] = {3e38f, 3e38f, 0}, g1[3] = {1, 0, 0};
    for (int k = 0; k < 3; k++) {
        float a = 0.5f * (float)k;
        CHECK(interp_light_dir(id, d0, id, d1, id, a, o) == INTERP_CUT_NONFINITE);
        CHECK(interp_light_dir(id, g0, id, g1, id, a, o) == INTERP_CUT_NONFINITE);
    }
    /* a large in-range direction still interpolates with a finite result */
    const float e0[3] = {1e9f, 0, 0}, e1[3] = {0, 0, 1e9f};
    CHECK(interp_light_dir(id, e0, id, e1, id, 0.5f, o) == 0);
    CHECK(isfinite(o[0]) && isfinite(o[1]) && isfinite(o[2]));
    CHECK_NEAR(o[0] / 1e9, sqrt(0.5), 1e-5);
    CHECK_NEAR(o[2] / 1e9, sqrt(0.5), 1e-5);
}

/* plan 3.8 #1 (E6): a positional light whose world-space endpoints lie more than INTERP_RIGID_MAX_DIST apart
 * jumped (a respawn, a set switch); it is INTERP_CUT_TELEPORT with out = curr at every alpha, which the caller
 * world-holds. The guard is in world space: a large view-space change from the camera alone interpolates, a
 * world jump the camera follows (identical view-space values) still cuts. Directions keep their own guards */
static void test_light_pos_teleport_world(void)
{
    float id[12], v0[12], v1[12], va[12], o[3], want[3], pv0[3], pv1[3];
    mk(id, 0, 1, 0, 0, ONE, ZERO);
    const float p0[3] = {1, 0, -5}, far[3] = {11, 0, -5}, near[3] = {4.9f, 0, -5};
    const float al[3] = {0.0f, 0.5f, 1.0f};
    for (int k = 0; k < 3; k++) {
        memset(o, 0, sizeof o);
        CHECK(interp_light_pos(id, p0, id, far, id, al[k], o) == INTERP_CUT_TELEPORT);
        CHECK(memcmp(o, far, sizeof o) == 0);
    }
    CHECK(interp_light_pos(id, p0, id, near, id, 0.5f, o) == 0); /* 3.9 units: motion */
    CHECK_NEAR(o[0], 2.95, EPS);
    /* a light fixed in the world, 20 units ahead of a camera turning 30 degrees: 10.4 units of view-space change */
    mk(v0, 0, 1, 0, 0, ONE, ZERO);
    mk(v1, 0, 1, 0, 30, ONE, ZERO);
    const float pw[3] = {0, 0, -20};
    xform(v0, pw, pv0);
    xform(v1, pw, pv1);
    CHECK(dist3(pv0, pv1) > 2 * INTERP_RIGID_MAX_DIST);
    CHECK(interp_view(v0, v1, 0.5f, va) == 0);
    CHECK(interp_light_pos(v0, pv0, v1, pv1, va, 0.5f, o) == 0);
    xform(va, pw, want);
    CHECK(dist3(o, want) < 4 * EPS * 20);
    /* a 10-unit world jump that the camera follows: the view-space values are identical, the light still jumped */
    const float pv[3] = {0, 0, -5};
    mk(v1, 0, 1, 0, 0, ONE, (const double[]){-10, 0, 0});
    CHECK(interp_light_pos(id, pv, v1, pv, v1, 0.5f, o) == INTERP_CUT_TELEPORT && memcmp(o, pv, sizeof o) == 0);
    /* the caller's world-hold fallback (both endpoints = curr) never cuts on distance */
    CHECK(interp_light_pos(v1, pv, v1, pv, id, 0.5f, o) == 0);
    CHECK_NEAR(o[0], 10.0, EPS);
    /* directions have no distance guard: (10, 0, 0) -> (0, 0, 10) slerps */
    const float d0[3] = {10, 0, 0}, d1[3] = {0, 0, 10};
    CHECK(interp_light_dir(id, d0, id, d1, id, 0.5f, o) == 0);
}

/* final verification: overflow in an intermediate (decompose scale, focal norm, camera eye) is out of range */
static void test_out_of_range(void)
{
    float id[12], m[12], o[12];
    InterpTRS t;
    mk(id, 0, 1, 0, 0, ONE, ZERO);
    memcpy(m, id, sizeof m);
    m[0] = 3e38f; m[4] = 3e38f; /* a finite matrix whose column norm overflows */
    CHECK(interp_trs_decompose(m, &t) == INTERP_CUT_NONFINITE);
    float p0[16] = {0}, p1[16] = {0};
    p0[0] = p0[1] = 2.42e38f; p1[0] = p1[1] = 3.2e38f; p0[5] = p1[5] = 1; p0[10] = p1[10] = -1; p0[14] = p1[14] = -1;
    CHECK(interp_view_cut(id, id, p0, p1, 0) & INTERP_CUT_NONFINITE);
    float far[12];
    memcpy(far, id, sizeof far);
    far[3] = far[7] = 2.6e38f; /* a camera at an out-of-range eye */
    for (int k = 0; k < 3; k++)
        CHECK(interp_view(far, far, 0.5f * (float)k, o) == INTERP_CUT_NONFINITE);
}

static void test_light_dir(void)
{
    /* stationary world direction (and spot direction): d_v = -R d_w at every interpolated view */
    const float dw[3] = {0.48f, -0.6f, 0.64f};
    float v0[12], v1[12], va[12], dv0[3], dv1[3], o[3];
    look_at(v0, 0, 2, 6);
    look_at(v1, 6 * sin(30 * DEG), 2, 6 * cos(30 * DEG));
    for (int i = 0; i < 3; i++) {
        dv0[i] = -(v0[i * 4] * dw[0] + v0[i * 4 + 1] * dw[1] + v0[i * 4 + 2] * dw[2]);
        dv1[i] = -(v1[i * 4] * dw[0] + v1[i * 4 + 1] * dw[1] + v1[i * 4 + 2] * dw[2]);
    }
    for (int k = 1; k < 8; k++) {
        float a = k / 8.0f, want[3];
        interp_view(v0, v1, a, va);
        CHECK(interp_light_dir(v0, dv0, v1, dv1, va, a, o) == 0);
        for (int i = 0; i < 3; i++) want[i] = -(va[i * 4] * dw[0] + va[i * 4 + 1] * dw[1] + va[i * 4 + 2] * dw[2]);
        CHECK(dist3(o, want) < EPS);
    }
    /* a direction turning 90 degrees under a fixed camera slerps (unit length kept) */
    float id[12], d0[3] = {1, 0, 0}, d1[3] = {0, 0, 1};
    mk(id, 0, 1, 0, 0, ONE, ZERO);
    CHECK(interp_light_dir(id, d0, id, d1, id, 0.5f, o) == 0);
    CHECK_NEAR(o[0], sqrt(0.5), EPS);
    CHECK_NEAR(o[2], sqrt(0.5), EPS);
    /* off the midpoint (where nlerp and slerp agree by symmetry): constant angular velocity, the angle
     * from d0 is 90 a degrees (nlerp gives 18.4 at a = 0.25) */
    for (int k = 1; k < 4; k += 2) {
        float a = k / 4.0f;
        CHECK(interp_light_dir(id, d0, id, d1, id, a, o) == 0);
        CHECK_NEAR(o[0], cos(90.0 * a * DEG), EPS);
        CHECK_NEAR(o[1], 0.0, EPS);
        CHECK_NEAR(o[2], sin(90.0 * a * DEG), EPS);
    }
    /* the magnitude lerps while the direction slerps: |d| 1 -> 3 is 2 at a = 0.5 */
    const float d3[3] = {0, 0, 3};
    CHECK(interp_light_dir(id, d0, id, d3, id, 0.5f, o) == 0);
    CHECK_NEAR(o[0], 2.0 * sqrt(0.5), 2 * EPS);
    CHECK_NEAR(o[2], 2.0 * sqrt(0.5), 2 * EPS);
    CHECK(interp_light_dir(id, d0, id, d3, id, 0.25f, o) == 0);
    CHECK_NEAR(sqrt((double)o[0] * o[0] + (double)o[1] * o[1] + (double)o[2] * o[2]), 1.5, 2 * EPS);
    /* antipodal guard: a direction flipping (dot < -0.999) has no shortest arc -> snap to curr */
    float n0[3] = {-1, 0, 0}, n1[3] = {0.9999f, 0.01f, 0};
    CHECK(interp_light_dir(id, d0, id, n0, id, 0.5f, o) == INTERP_CUT_ANTIPODAL && memcmp(o, n0, sizeof o) == 0);
    float m0[3] = {-n1[0], -n1[1], -n1[2]};
    CHECK(interp_light_dir(id, m0, id, n1, id, 0.5f, o) == INTERP_CUT_ANTIPODAL);
    float side[3] = {-0.99f, 0.141f, 0}; /* dot -0.99 > -0.999: still interpolates */
    CHECK(interp_light_dir(id, d0, id, side, id, 0.5f, o) == 0);
    /* the classification does not depend on alpha: antipodal and zero-length pairs cut at 0 and 1 too */
    const float a[3] = {0.0f, 1.0f, 0.5f};
    float zero[3] = {0, 0, 0};
    for (int k = 0; k < 3; k++) {
        CHECK(interp_light_dir(id, d0, id, n0, id, a[k], o) == INTERP_CUT_ANTIPODAL && memcmp(o, n0, sizeof o) == 0);
        CHECK(interp_light_dir(id, zero, id, d1, id, a[k], o) == INTERP_CUT_DEGENERATE && memcmp(o, d1, sizeof o) == 0);
    }
    /* endpoints */
    CHECK(interp_light_dir(id, d0, id, d1, id, 0.0f, o) == 0 && memcmp(o, d0, sizeof o) == 0);
    CHECK(interp_light_dir(id, d0, id, d1, id, 1.0f, o) == 0 && memcmp(o, d1, sizeof o) == 0);
}

/* ---- UV wrap ---- */

static void test_uv_wrap(void)
{
    float a[12] = {1, 0, 0, 0.9f, 0, 1, 0, 0.25f, 0, 0, 1, 0}, b[12], o[12];
    memcpy(b, a, sizeof b);
    b[3] = 0.1f; /* scrolled +0.2 across the wrap (0.9 -> 1.1 == 0.1) */
    CHECK(interp_texmtx(a, b, INTERP_WRAP_REPEAT, INTERP_WRAP_REPEAT, 0.5f, o) == 0);
    CHECK_NEAR(o[3], 1.0, 1e-6); /* not 0.5: the short way round */
    CHECK_NEAR(o[7], 0.25, 0);
    CHECK(interp_texmtx(a, b, INTERP_WRAP_REPEAT, INTERP_WRAP_REPEAT, 0.25f, o) == 0);
    CHECK_NEAR(o[3], 0.95, 1e-6);
    /* alpha 1 is curr exactly (not prev + the wrapped delta) */
    CHECK(interp_texmtx(a, b, INTERP_WRAP_REPEAT, INTERP_WRAP_REPEAT, 1.0f, o) == 0 && memcmp(o, b, sizeof o) == 0);
    CHECK(interp_texmtx(a, b, INTERP_WRAP_REPEAT, INTERP_WRAP_REPEAT, 0.0f, o) == 0 && memcmp(o, a, sizeof o) == 0);
    /* backwards across the wrap too, and a large step (3.95 ~ -0.05) */
    b[3] = 4.85f;
    CHECK(interp_texmtx(a, b, INTERP_WRAP_REPEAT, 0, 0.5f, o) == 0);
    CHECK_NEAR(o[3], 0.875, 1e-5);
    /* clamp (0), border (1) or mirrored repeat (3) on the changed axis: snap */
    for (int w = 0; w < 4; w++) {
        if (w == INTERP_WRAP_REPEAT) continue;
        CHECK(interp_texmtx(a, b, w, INTERP_WRAP_REPEAT, 0.5f, o) == INTERP_CUT_UV_WRAP && memcmp(o, b, sizeof o) == 0);
    }
    /* non-repeat t is fine while t's translation does not move; a t change needs Repeat on t */
    memcpy(b, a, sizeof b);
    b[0] = 2; /* scale only: plain lerp on any wrap mode */
    CHECK(interp_texmtx(a, b, 0, 0, 0.5f, o) == 0);
    CHECK_NEAR(o[0], 1.5, 0);
    b[7] = 0.75f;
    CHECK(interp_texmtx(a, b, INTERP_WRAP_REPEAT, 0, 0.5f, o) == INTERP_CUT_UV_WRAP);
    CHECK(interp_texmtx(a, b, 0, INTERP_WRAP_REPEAT, 0.5f, o) == 0);
    CHECK_NEAR(o[7], 0.0, 0); /* a delta of exactly half a period is a tie: roundf(0.5) = 1 takes -0.5 */
    CHECK(interp_texmtx(a, a, 0, 0, 0.5f, o) == INTERP_SAME);
    /* the negative tie: a delta of -0.5 rounds away from zero to -1, so d = +0.5 (0.75 -> 1.0), unlike
     * floorf(d + 0.5f), which would keep -0.5 (0.75 -> 0.5) */
    memcpy(b, a, sizeof b);
    a[3] = 0.75f; b[3] = 0.25f;
    CHECK(interp_texmtx(a, b, INTERP_WRAP_REPEAT, 0, 0.5f, o) == 0);
    CHECK_NEAR(o[3], 1.0, 0);
    /* the wrap matches roundf on both signs, ties, just-below-ties and large deltas */
    const float pairs[][2] = {{0, 0.5f}, {0.5f, 0}, {0, 1.5f}, {1.5f, 0}, {0, 2.5f}, {2.5f, 0}, {0, 0.49999997f},
                              {0.49999997f, 0}, {0, 0.50000006f}, {0.50000006f, 0}, {0.3f, 0}, {0, 0.3f},
                              {0, 8388608.5f}, {0, -8388609.0f}, {1e7f, -0.5f}, {-3.25f, 1.75f}};
    for (unsigned k = 0; k < sizeof pairs / sizeof pairs[0]; k++) {
        a[3] = pairs[k][0]; b[3] = pairs[k][1];
        float d = b[3] - a[3];
        float want = a[3] + (d - roundf(d)) * 0.25f;
        CHECK(interp_texmtx(a, b, INTERP_WRAP_REPEAT, 0, 0.25f, o) == 0);
        CHECK(memcmp(&o[3], &want, sizeof want) == 0);
    }
    /* non-finite: never SAME, never success */
    memcpy(b, a, sizeof b);
    b[5] = INFINITY;
    CHECK(interp_texmtx(b, b, 0, 0, 0.5f, o) == INTERP_CUT_NONFINITE);
    CHECK(interp_texmtx(a, b, 0, 0, 0.0f, o) == INTERP_CUT_NONFINITE && memcmp(o, b, sizeof o) == 0);
    /* a finite pair whose (wrapped) delta overflows cuts at every alpha */
    memcpy(b, a, sizeof b);
    a[0] = 3e38f; b[0] = -3e38f;
    CHECK(interp_texmtx(a, b, 0, 0, 0.0f, o) == INTERP_CUT_NONFINITE);
    CHECK(interp_texmtx(a, b, 0, 0, 0.5f, o) == INTERP_CUT_NONFINITE);
    /* in-range endpoints (9e11) whose delta (1.8e12) leaves the range: the delta guard, not the input check,
     * cuts at every alpha */
    a[0] = -9e11f; b[0] = 9e11f;
    for (int k = 0; k < 3; k++)
        CHECK(interp_texmtx(a, b, 0, 0, 0.5f * (float)k, o) == INTERP_CUT_NONFINITE && memcmp(o, b, sizeof o) == 0);
}

/* rigid / TRS non-finite and alpha-independence */
static void test_nonfinite_rigid(void)
{
    float m[12], o[12];
    mk(m, 0, 1, 0, 0, ONE, ZERO);
    m[5] = NAN;
    InterpTRS t;
    CHECK(interp_trs_decompose(m, &t) == INTERP_CUT_NONFINITE);
    CHECK(interp_rigid(m, m, 0.5f, o) == INTERP_CUT_NONFINITE); /* identical NaN: not SAME */
    CHECK(memcmp(o, m, sizeof o) == 0);                          /* out is curr verbatim (invalid) */
    float g[12];
    mk(g, 0, 1, 0, 0, ONE, ZERO);
    CHECK(interp_rigid(g, m, 0.0f, o) == INTERP_CUT_NONFINITE);
    CHECK(interp_rigid(g, m, 1.0f, o) == INTERP_CUT_NONFINITE);
}

/* every cut is classified the same at alpha 0, 0.5 and 1 */
static void test_cut_alpha_independent(void)
{
    const float al[3] = {0.0f, 0.5f, 1.0f};
    float m0[12], m1[12], o[12];
    mk(m0, 0, 1, 0, 0, ONE, ZERO);
    mk(m1, 0, 1, 0, 10, ONE, (const double[]){4.5, 0, 0});
    for (int k = 0; k < 3; k++) CHECK(interp_rigid(m0, m1, al[k], o) == INTERP_CUT_TELEPORT);
    float v1[12];
    mk(v1, 0, 1, 0, 40, ONE, ZERO);
    for (int k = 0; k < 3; k++) CHECK(interp_view(m0, v1, al[k], o) == INTERP_CUT_TURN);
    float t0[12] = {1, 0, 0, 0.1f, 0, 1, 0, 0, 0, 0, 1, 0}, t1[12];
    memcpy(t1, t0, sizeof t1);
    t1[3] = 0.2f;
    for (int k = 0; k < 3; k++) CHECK(interp_texmtx(t0, t1, 0, 0, al[k], o) == INTERP_CUT_UV_WRAP);
}

/* in-range endpoints do not bound a mid-alpha result: the classification passes (it takes no alpha), the
 * endpoints come back exactly, and only the sub-frame whose result leaves the 1e12 range is
 * INTERP_CUT_NONFINITE with out = curr. Far outside game data (bone scales ~1, coordinates ~1e4). */
#define CHAIN 20
static void test_mid_alpha_overflow(void)
{
    /* 20 consecutive bones, locals Rz(+90) diag(4, 0.25, 1) in prev and Rz(-90) diag(4, 0.25, 1) in curr:
     * pairs of locals cancel to a half turn, so every world entry stays <= 4 at both ends, but at alpha 0.5
     * the rotations slerp to identity and the x scale compounds to 4^20 ~ 1.1e12 */
    static float w0[CHAIN * 12], w1[CHAIN * 12], out[CHAIN * 12];
    uint16_t par[CHAIN];
    InterpBone bones[CHAIN];
    const double s[3] = {4, 0.25, 1};
    float l0[12], l1[12];
    mk(l0, 0, 0, 1, 90, s, ZERO);
    mk(l1, 0, 0, 1, -90, s, ZERO);
    for (int b = 0; b < CHAIN; b++) {
        par[b] = b == 0 ? 0xFFFF : (uint16_t)(b - 1);
        if (b == 0) {
            memcpy(w0, l0, 48);
            memcpy(w1, l1, 48);
        } else {
            interp_mtx34_mul(w0 + (b - 1) * 12, l0, w0 + b * 12);
            interp_mtx34_mul(w1 + (b - 1) * 12, l1, w1 + b * 12);
        }
    }
    double big = 0;
    for (int i = 0; i < CHAIN * 12; i++) {
        if (fabs(w0[i]) > big) big = fabs(w0[i]);
        if (fabs(w1[i]) > big) big = fabs(w1[i]);
    }
    CHECK(big <= 4.0 + 1e-3);
    CHECK(interp_skel_prepare(CHAIN, par, w0, w1, bones) == 0);
    CHECK(interp_skel_eval(CHAIN, bones, w0, w1, 0.0f, out) == 0 && memcmp(out, w0, sizeof out) == 0);
    CHECK(interp_skel_eval(CHAIN, bones, w0, w1, 1.0f, out) == 0 && memcmp(out, w1, sizeof out) == 0);
    CHECK(interp_skel_eval(CHAIN, bones, w0, w1, 0.5f, out) == INTERP_CUT_NONFINITE);
    CHECK(memcmp(out, w1, sizeof out) == 0);
    /* a rigid matrix with entries 8.98e11 (in range) at both ends: Rz(+/-45) diag(1.27e12, 1, 1) */
    float m0[12], m1[12], o[12];
    const double sx[3] = {1.27e12, 1, 1};
    mk(m0, 0, 0, 1, 45, sx, ZERO);
    mk(m1, 0, 0, 1, -45, sx, ZERO);
    CHECK(interp_rigid(m0, m1, 0.0f, o) == 0 && memcmp(o, m0, sizeof o) == 0);
    CHECK(interp_rigid(m0, m1, 1.0f, o) == 0 && memcmp(o, m1, sizeof o) == 0);
    CHECK(interp_rigid(m0, m1, 0.5f, o) == INTERP_CUT_NONFINITE && memcmp(o, m1, sizeof o) == 0);
}
#undef CHAIN

/* interp_trs_lerp at alpha 0 / 1 returns the endpoint TRS exactly (1e8 -> 1 would give 0 at alpha 1) */
static void test_trs_lerp_endpoints(void)
{
    InterpTRS a = {{0, 0, 0, 1}, {1, 1, 1}, {1e8f, 0, 0}}, b = {{0, 0, 0, 1}, {2, 2, 2}, {1, 0, 0}}, o;
    interp_trs_lerp(&a, &b, 1.0f, &o);
    CHECK(memcmp(&o, &b, sizeof o) == 0);
    interp_trs_lerp(&a, &b, 0.0f, &o);
    CHECK(memcmp(&o, &a, sizeof o) == 0);
}

/* ---- skinned bone palette (Wave 2F.2): interp_skin_palette mirrors func_005683D0 ---- */

/* sdk/h3d.c mtx34_mul, copied verbatim: the game's palette product (the reference the validation compares with) */
static void sdk_mtx34_mul(const float *a, const float *b, float *o) {
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 4; j++) o[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j];
        o[i * 4 + 3] += a[i * 4 + 3];
    }
}

/* the inverse of an affine mtx34 in double precision, rounded once (a bind pose -> its inverse bind) */
static void inv_ref(const float m[12], float o[12])
{
    double f[12], inv[12];
    for (int i = 0; i < 12; i++) f[i] = m[i];
    double d = f[0] * (f[5] * f[10] - f[6] * f[9]) - f[1] * (f[4] * f[10] - f[6] * f[8]) + f[2] * (f[4] * f[9] - f[5] * f[8]);
    inv[0] = (f[5] * f[10] - f[6] * f[9]) / d; inv[1] = (f[2] * f[9] - f[1] * f[10]) / d; inv[2] = (f[1] * f[6] - f[2] * f[5]) / d;
    inv[4] = (f[6] * f[8] - f[4] * f[10]) / d; inv[5] = (f[0] * f[10] - f[2] * f[8]) / d; inv[6] = (f[2] * f[4] - f[0] * f[6]) / d;
    inv[8] = (f[4] * f[9] - f[5] * f[8]) / d; inv[9] = (f[1] * f[8] - f[0] * f[9]) / d; inv[10] = (f[0] * f[5] - f[1] * f[4]) / d;
    for (int i = 0; i < 3; i++) inv[i * 4 + 3] = -(inv[i * 4] * f[3] + inv[i * 4 + 1] * f[7] + inv[i * 4 + 2] * f[11]);
    for (int i = 0; i < 12; i++) o[i] = (float)inv[i];
}

#define PAL_SENTINEL (-12345.0f)
static void pal_fill(float *p, int n) { for (int i = 0; i < n; i++) p[i] = PAL_SENTINEL; }
static int pal_untouched(const float *p, int from, int to)
{
    for (int i = from; i < to; i++)
        if (memcmp(&p[i], &(float){PAL_SENTINEL}, sizeof(float)) != 0) return 0;
    return 1;
}

/* kinds 0 / 1 / 2 / 3 with nb 1, 6, 20: kind 0 writes ONE matrix W[bones[0]] whatever nb says; smooth (bit 0) writes
 * W[bone] * inv_bind[i], rigid W[bone]; nothing past the matrices written; nb 0 / > 20, NULLs and a smooth kind
 * without inverse binds are refused with out untouched */
#define PAL_NB 24
static void test_skin_palette_kinds(void)
{
    float w[PAL_NB * 12], ib[INTERP_PALETTE_MAX * 12], out[(INTERP_PALETTE_MAX + 1) * 12], ref[12];
    uint16_t bones[INTERP_PALETTE_MAX];
    for (int b = 0; b < PAL_NB; b++)
        mk(w + b * 12, 1 + b, 2 - 0.3 * b, 0.5, 7.0 * b, (const double[]){1 + 0.05 * b, 0.9, 1.2},
           (const double[]){0.1 * b, -1, 2 - 0.2 * b});
    for (int i = 0; i < INTERP_PALETTE_MAX; i++) {
        mk(ib + i * 12, -1, 0.5 * i, 1, -11.0 * i, (const double[]){0.8, 1.1 + 0.01 * i, 1},
           (const double[]){-0.4 * i, 0.3, 1});
        bones[i] = (uint16_t)((i * 7 + 3) % PAL_NB); /* palette order differs from bone order */
    }
    const int nbs[3] = {1, 6, 20};
    for (int kind = 0; kind < 4; kind++)
        for (int k = 0; k < 3; k++) {
            int nb = nbs[k], n = (kind & 3) ? nb : 1;
            pal_fill(out, (INTERP_PALETTE_MAX + 1) * 12);
            int r = interp_skin_palette(kind, nb, bones, ib, w, PAL_NB, out);
            CHECK(r == n);
            for (int i = 0; i < n && r == n; i++) {
                const float *wb = w + bones[i] * 12;
                if (kind & 1) {
                    interp_mtx34_mul(wb, ib + i * 12, ref);
                    CHECK(memcmp(out + i * 12, ref, 48) == 0);
                    mul_ref(wb, ib + i * 12, ref); /* and it is the product (double reference) */
                    CHECK(max_diff(out + i * 12, ref, 12) < 16 * EPS);
                } else
                    CHECK(memcmp(out + i * 12, wb, 48) == 0);
            }
            CHECK(pal_untouched(out, n * 12, (INTERP_PALETTE_MAX + 1) * 12));
        }
    /* kind 0 takes bones[0] (and needs no inverse binds), rigid needs none either */
    pal_fill(out, 24);
    CHECK(interp_skin_palette(0, 6, bones, NULL, w, PAL_NB, out) == 1 && memcmp(out, w + bones[0] * 12, 48) == 0);
    CHECK(pal_untouched(out, 12, 24));
    CHECK(interp_skin_palette(2, 6, bones, NULL, w, PAL_NB, out) == 6);
    /* refusals: out untouched */
    pal_fill(out, (INTERP_PALETTE_MAX + 1) * 12);
    for (int kind = 0; kind < 4; kind++) {
        CHECK(interp_skin_palette(kind, 0, bones, ib, w, PAL_NB, out) == INTERP_PAL_REFUSED);
        CHECK(interp_skin_palette(kind, -1, bones, ib, w, PAL_NB, out) == INTERP_PAL_REFUSED);
        CHECK(interp_skin_palette(kind, INTERP_PALETTE_MAX + 1, bones, ib, w, PAL_NB, out) == INTERP_PAL_REFUSED);
        CHECK(interp_skin_palette(kind, 1, NULL, ib, w, PAL_NB, out) == INTERP_PAL_REFUSED);
        CHECK(interp_skin_palette(kind, 1, bones, ib, NULL, PAL_NB, out) == INTERP_PAL_REFUSED);
        CHECK(interp_skin_palette(kind, 1, bones, ib, w, PAL_NB, NULL) == INTERP_PAL_REFUSED);
    }
    CHECK(interp_skin_palette(1, 3, bones, NULL, w, PAL_NB, out) == INTERP_PAL_REFUSED);
    CHECK(interp_skin_palette(3, 3, bones, NULL, w, PAL_NB, out) == INTERP_PAL_REFUSED);
    CHECK(pal_untouched(out, 0, (INTERP_PALETTE_MAX + 1) * 12));
}

/* the palette scope validates a captured palette by recomputing it and comparing bit for bit: 10,000 random finite
 * (W, inverse bind) pairs give exactly what the game's own mtx34_mul gives */
static uint32_t pal_rng = 0x2F2u;
static float pal_rand(void)
{
    pal_rng ^= pal_rng << 13; pal_rng ^= pal_rng >> 17; pal_rng ^= pal_rng << 5;
    double m = (pal_rng & 0xFFFFFF) / 16777216.0 * 2.0 - 1.0; /* [-1, 1) */
    int e = (int)((pal_rng >> 24) % 17) - 8;                   /* 2^-8 .. 2^8 */
    return (float)ldexp(m, e);
}
static void test_skin_palette_sdk_bitexact(void)
{
    enum { NBONES = 40 };
    static float w[NBONES * 12], ib[INTERP_PALETTE_MAX * 12], out[INTERP_PALETTE_MAX * 12], ref[INTERP_PALETTE_MAX * 12];
    uint16_t bones[INTERP_PALETTE_MAX];
    int products = 0, unequal = 0;
    for (int it = 0; it < 500; it++) {
        for (int i = 0; i < NBONES * 12; i++) w[i] = pal_rand();
        for (int i = 0; i < INTERP_PALETTE_MAX * 12; i++) ib[i] = pal_rand();
        for (int i = 0; i < INTERP_PALETTE_MAX; i++) {
            pal_rand();
            bones[i] = (uint16_t)(pal_rng % NBONES);
            sdk_mtx34_mul(w + bones[i] * 12, ib + i * 12, ref + i * 12);
        }
        int r = interp_skin_palette(it & 1 ? 3 : 1, INTERP_PALETTE_MAX, bones, ib, w, NBONES, out);
        CHECK(r == INTERP_PALETTE_MAX);
        products += INTERP_PALETTE_MAX;
        for (int i = 0; i < INTERP_PALETTE_MAX; i++)
            if (memcmp(out + i * 12, ref + i * 12, 48) != 0) unequal++;
    }
    printf("  palette vs sdk mtx34_mul: %d products, %d not bit-identical\n", products, unequal);
    CHECK(products == 10000);
    CHECK(unequal == 0);
}

/* a palette bone >= nbones (the game would read past the world array; 00568224's cull bone can be 0xFFFF) is
 * refused before anything is written, wherever it sits in the palette */
static void test_skin_palette_bone_range(void)
{
    float w[6 * 12], ib[INTERP_PALETTE_MAX * 12], out[(INTERP_PALETTE_MAX + 1) * 12];
    uint16_t bones[INTERP_PALETTE_MAX];
    for (int b = 0; b < 6; b++) mk(w + b * 12, 0, 0, 1, 10.0 * b, ONE, (const double[]){b, 0, 0});
    for (int i = 0; i < INTERP_PALETTE_MAX; i++) {
        mk(ib + i * 12, 0, 1, 0, 5.0 * i, ONE, ZERO);
        bones[i] = (uint16_t)(i % 6);
    }
    pal_fill(out, (INTERP_PALETTE_MAX + 1) * 12);
    CHECK(interp_skin_palette(1, INTERP_PALETTE_MAX, bones, ib, w, 6, out) == INTERP_PALETTE_MAX);
    for (int at = 0; at < INTERP_PALETTE_MAX; at += 19) { /* the first and the last entry */
        for (int kind = 1; kind < 4; kind++) {
            uint16_t bad[INTERP_PALETTE_MAX];
            memcpy(bad, bones, sizeof bad);
            bad[at] = 6;
            pal_fill(out, (INTERP_PALETTE_MAX + 1) * 12);
            CHECK(interp_skin_palette(kind, INTERP_PALETTE_MAX, bad, ib, w, 6, out) == INTERP_PAL_REFUSED);
            CHECK(pal_untouched(out, 0, (INTERP_PALETTE_MAX + 1) * 12));
        }
    }
    const uint16_t b5 = 5, b6 = 6, bff = 0xFFFF;
    pal_fill(out, 24);
    CHECK(interp_skin_palette(0, 1, &b5, NULL, w, 6, out) == 1 && memcmp(out, w + 5 * 12, 48) == 0);
    pal_fill(out, 24);
    CHECK(interp_skin_palette(0, 1, &b6, NULL, w, 6, out) == INTERP_PAL_REFUSED);
    CHECK(interp_skin_palette(0, 1, &bff, NULL, w, 6, out) == INTERP_PAL_REFUSED);
    CHECK(interp_skin_palette(2, 1, &bff, NULL, w, 6, out) == INTERP_PAL_REFUSED);
    CHECK(interp_skin_palette(0, 1, &b5, NULL, w, 0, out) == INTERP_PAL_REFUSED);
    CHECK(interp_skin_palette(0, 1, &b5, NULL, w, -3, out) == INTERP_PAL_REFUSED);
    /* kind 0 reads bones[0] only: a bad bone after it does not matter (the game never reads it) */
    const uint16_t b0bad[2] = {5, 6};
    CHECK(interp_skin_palette(0, 2, b0bad, NULL, w, 6, out) == 1);
    CHECK(pal_untouched(out, 12, 24));
}

/* [A8] interp_skel_eval_ex checks W only: a finite, in-range interpolated bone times a large inverse bind can still
 * leave the range (or overflow to inf) at mid-alpha. One root bone of scale 2 turning -45 -> +45 degrees about z:
 * at alpha 0.5 its x axis is (2, 0, 0), at the ends (1.41, -/+1.41, 0). Inverse-bind x scale 6e11: the endpoint
 * palettes (8.5e11) are valid, the midpoint (1.2e12) is not. X scale 2e38: the midpoint product is inf, the endpoint
 * products finite (2.8e38) but out of range. Every failure leaves out untouched */
static void test_skin_palette_overflow(void)
{
    const uint16_t par[1] = {0xFFFF}, bone0 = 0;
    const double s2[3] = {2, 2, 2};
    float w0[12], w1[12], wa[12], ib[12], out[24], prod[12];
    InterpBone bones[1];
    InterpSkelInfo info;
    mk(w0, 0, 0, 1, -45, s2, ZERO);
    mk(w1, 0, 0, 1, 45, s2, ZERO);
    InterpSkel s = skel_in(1, par, 0, w0, w1, NULL, NULL, NULL, NULL);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0);
    CHECK(interp_skel_eval_ex(&s, bones, &info, 0.5f, wa) == 0); /* W itself is fine */
    CHECK_NEAR(wa[0], 2.0, EPS);
    /* 6e11: in range at the ends, out of range at the midpoint */
    mk(ib, 0, 0, 1, 0, (const double[]){6e11, 1, 1}, ZERO);
    pal_fill(out, 24);
    CHECK(interp_skin_palette(1, 1, &bone0, ib, w0, 1, out) == 1);
    CHECK(fabs(out[0]) > 8e11 && fabs(out[0]) <= 1e12);
    CHECK(interp_skin_palette(1, 1, &bone0, ib, w1, 1, out) == 1);
    pal_fill(out, 24);
    CHECK(interp_skin_palette(1, 1, &bone0, ib, wa, 1, out) == INTERP_PAL_NONFINITE);
    CHECK(pal_untouched(out, 0, 24));
    CHECK(interp_skin_palette(2, 1, &bone0, NULL, wa, 1, out) == 1); /* rigid: the same W is valid */
    /* 2e38: inf at the midpoint, finite but out of range at the ends */
    mk(ib, 0, 0, 1, 0, (const double[]){2e38, 1, 1}, ZERO);
    interp_mtx34_mul(wa, ib, prod);
    CHECK(isinf(prod[0]));
    interp_mtx34_mul(w0, ib, prod);
    CHECK(isfinite(prod[0]) && fabs(prod[0]) > 1e38);
    pal_fill(out, 24);
    CHECK(interp_skin_palette(1, 1, &bone0, ib, wa, 1, out) == INTERP_PAL_NONFINITE);
    CHECK(interp_skin_palette(3, 1, &bone0, ib, w0, 1, out) == INTERP_PAL_NONFINITE);
    CHECK(pal_untouched(out, 0, 24));
    /* a NaN in a bone the palette uses fails; one in a bone it does not use does not */
    float w2[24];
    memcpy(w2, w0, 48);
    memcpy(w2 + 12, w0, 48);
    w2[12 + 5] = NAN;
    const uint16_t bone1 = 1;
    mk(ib, 0, 0, 1, 0, ONE, ZERO);
    CHECK(interp_skin_palette(1, 1, &bone0, ib, w2, 2, out) == 1);
    CHECK(interp_skin_palette(2, 1, &bone1, NULL, w2, 2, out) == INTERP_PAL_NONFINITE);
    CHECK(interp_skin_palette(1, 1, &bone1, ib, w2, 2, out) == INTERP_PAL_NONFINITE);
}

/* the point of the palette scope: a smooth-skinned 3-bone arm (upper arm / shoulder 0, forearm 1 = elbow joint,
 * hand 2) whose elbow swings 60 degrees in a tick (-10 -> +50 about the upper arm's z), the root tilted about a
 * general axis and placed so the wrist sits at the model origin. Palettes rebuilt from the interpolated skeleton
 * (interp_skel_eval_ex) keep the elbow vertex (shared by bones 0 and 1) and the wrist vertex (1 and 2) at one point
 * and the forearm length (elbow through bone 0 -> wrist through bone 2) at 2.5; per-entry interp_rigid of the two
 * palettes (lerping each skinning matrix on its own) sags the wrist along the chord: 13.4 % shorter at alpha 0.5 */
static void arm_pose(float w[36], const float g[12], double elbow_deg)
{
    float l[12];
    memcpy(w, g, 48);
    mk(l, 0, 0, 1, elbow_deg, ONE, (const double[]){3, 0, 0});
    mul_ref(w, l, w + 12);
    mk(l, 0, 0, 1, 0, ONE, (const double[]){2.5, 0, 0});
    mul_ref(w + 12, l, w + 24);
}
static void test_skin_palette_swing(void)
{
    const uint16_t par[3] = {0xFFFF, 0, 1}, pb[3] = {0, 1, 2};
    float g[12], bind[36], ib[36], w0[36], w1[36], wa[36], pal[36], p0[36], p1[36], naive[36], e[3], wr[3];
    InterpBone bones[3];
    InterpSkelInfo info;
    mk(g, 1, 2, 0.5, 25, ONE, ZERO);
    for (int i = 0; i < 3; i++) g[i * 4 + 3] = (float)(-5.5 * g[i * 4]); /* G (5.5, 0, 0) = 0: the wrist at the origin */
    arm_pose(bind, g, 0);
    for (int b = 0; b < 3; b++) inv_ref(bind + b * 12, ib + b * 12);
    for (int i = 0; i < 3; i++) { e[i] = bind[12 + i * 4 + 3]; wr[i] = bind[24 + i * 4 + 3]; }
    CHECK(fabs(wr[0]) + fabs(wr[1]) + fabs(wr[2]) < 1e-5);
    arm_pose(w0, g, -10);
    arm_pose(w1, g, 50);
    InterpSkel s = skel_in(3, par, 0, w0, w1, NULL, NULL, NULL, NULL);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0);
    CHECK(interp_skin_palette(1, 3, pb, ib, w0, 3, p0) == 3);
    CHECK(interp_skin_palette(1, 3, pb, ib, w1, 3, p1) == 3);
    double worst_joint = 0, worst_len = 0, naive_shrink = 0;
    for (int k = 1; k < 16; k++) {
        float a = k / 16.0f, x0[3], x1[3], y1[3], y2[3];
        CHECK(interp_skel_eval_ex(&s, bones, &info, a, wa) == 0);
        CHECK(interp_skin_palette(1, 3, pb, ib, wa, 3, pal) == 3);
        xform(pal, e, x0);
        xform(pal + 12, e, x1);
        xform(pal + 12, wr, y1);
        xform(pal + 24, wr, y2);
        if (dist3(x0, x1) > worst_joint) worst_joint = dist3(x0, x1);
        if (dist3(y1, y2) > worst_joint) worst_joint = dist3(y1, y2);
        if (fabs(dist3(x0, y2) - 2.5) > worst_len) worst_len = fabs(dist3(x0, y2) - 2.5);
        for (int b = 0; b < 3; b++) CHECK(interp_rigid(p0 + b * 12, p1 + b * 12, a, naive + b * 12) == (b ? 0 : INTERP_SAME));
        xform(naive, e, x0);
        xform(naive + 24, wr, y2);
        double shrink = 1.0 - dist3(x0, y2) / 2.5;
        if (shrink > naive_shrink) naive_shrink = shrink;
    }
    printf("  skinned arm 60 deg: worst joint opening %.3g, worst forearm length error %.3g (per-entry palette lerp "
           "shrinks %.1f %%)\n", worst_joint, worst_len, naive_shrink * 100.0);
    CHECK(worst_joint < 1e-5);
    CHECK(worst_len < 1e-5);
    CHECK(naive_shrink > 0.10);
    /* alpha 0 / 1: the palettes of w0 / w1, bit for bit */
    CHECK(interp_skel_eval_ex(&s, bones, &info, 0.0f, wa) == 0);
    CHECK(interp_skin_palette(1, 3, pb, ib, wa, 3, pal) == 3 && memcmp(pal, p0, sizeof pal) == 0);
    CHECK(interp_skel_eval_ex(&s, bones, &info, 1.0f, wa) == 0);
    CHECK(interp_skin_palette(1, 3, pb, ib, wa, 3, pal) == 3 && memcmp(pal, p1, sizeof pal) == 0);
}

/* mode 1 (Maya SSC) through the palette: Link_CutTurn's LarmA stretching (1, 1, 1) -> (1.615, 1, 1) with its SSC
 * child LarmB and the hand (2F.1's test_hierarchy_ssc_animated_stretch), skinned smooth against the prev pose as
 * the bind pose (kind 3: both skinning bits, smooth wins as in 005683D0). At alpha 0.25 / 0.5 / 0.75 every palette
 * is finite and the three joints (body / LarmA, LarmA / LarmB, LarmB / hand) stay closed */
static void test_skin_palette_ssc_mode1(void)
{
    const uint16_t par[4] = {0xFFFF, 0, 1, 2}, pb[4] = {0, 1, 2, 3};
    const double one[3] = {1, 1, 1}, sa1[3] = {1.615, 1, 1}, tb[3] = {0, 1, 0}, ta[3] = {0.3, 0.2, 0},
                 tl[3] = {0.25, 0, 0}, th[3] = {0.2, 0, 0};
    const double z0 = -0.265 / DEG, z1 = -0.654 / DEG;
    InterpBoneRec r0[4], r1[4];
    float w0[48], w1[48], wa[48], ib[48], pal[48];
    InterpBone bones[4];
    InterpSkelInfo info;
    r0[0] = brec(SONE, one, 0, 1, 0, 0, tb);
    r1[0] = brec(SONE, one, 0, 1, 0, 45, tb);
    r0[1] = brec(SSC, one, 0, 0, 1, -20, ta);
    r1[1] = brec(SSC, sa1, 0, 0, 1, -20, ta);
    r0[2] = brec(SSC, one, 0, 0, 1, z0, tl);
    r1[2] = brec(SSC, one, 0, 0, 1, z1, tl);
    r0[3] = r1[3] = brec(SSC, one, 1, 0, 0, 10, th);
    game_pose(4, par, 1, r0, NULL, w0);
    game_pose(4, par, 1, r1, NULL, w1);
    for (int b = 0; b < 4; b++) inv_ref(w0 + b * 12, ib + b * 12);
    InterpSkel s = skel_in(4, par, 1, w0, w1, r0, r1, NULL, NULL);
    CHECK(interp_skel_prepare_ex(&s, bones, &info) == 0 && info.ssc == 2);
    double worst = 0;
    const float al[3] = {0.25f, 0.5f, 0.75f};
    for (int k = 0; k < 3; k++) {
        CHECK(interp_skel_eval_ex(&s, bones, &info, al[k], wa) == 0);
        CHECK(interp_skin_palette(3, 4, pb, ib, wa, 4, pal) == 4);
        CHECK(max_diff(pal, pal, 48) == 0); /* finite */
        for (int c = 1; c < 4; c++) { /* the joint of bone c with its parent c - 1: c's origin in the bind pose */
            float j[3], xp[3], xc[3];
            for (int i = 0; i < 3; i++) j[i] = w0[c * 12 + i * 4 + 3];
            xform(pal + (c - 1) * 12, j, xp);
            xform(pal + c * 12, j, xc);
            if (dist3(xp, xc) > worst) worst = dist3(xp, xc);
        }
    }
    printf("  spin attack palettes (SSC): worst joint opening %.3g\n", worst);
    CHECK(worst < 1e-5);
}

int main(void)
{
    test_slerp();
    test_slerp_shortest_arc();
    test_mtx_primitives();
    test_trs_roundtrip();
    test_rigid_mirrored();
    test_rigid_guards();
    test_hierarchy_60();
    test_hierarchy_guards();
    test_hierarchy_child_jump();
    test_hierarchy_ssc_limitation();
    test_hierarchy_softimage_limitation();
    test_hierarchy_nonfinite();
    test_hierarchy_ssc_exact();
    test_hierarchy_ssc_animated_stretch();
    test_hierarchy_ssc_guard_scale();
    test_hierarchy_ssc_flip();
    test_hierarchy_ssc_one_identity_bit();
    test_hierarchy_ssc_mismatch();
    test_degenerate_subtree();
    test_degenerate_ssc_chain();
    test_degenerate_carry();
    test_degenerate_root_local_one();
    test_degenerate_static_root();
    test_hierarchy_ssc_flip_collapsed_parent();
    test_degenerate_carry_unusable();
    test_degenerate_appear_ssc();
    test_degenerate_carry_failed_member();
    test_degenerate_carry_flipped_link();
    test_unscaled_frame_range();
    test_hierarchy_rec_nonfinite();
    test_virtual_root();
    test_virtual_root_callback();
    test_hierarchy_mode2_counted();
    test_hierarchy_mode2_axis_aligned();
    test_hierarchy_ex_plain_equivalence();
    test_view_and_cuts();
    test_proj_ease();
    test_proj_depth_kept();
    test_proj_singular_cut();
    test_light_orbit();
    test_light_replay_view();
    test_light_pos_jump_guard();
    test_view_eye();
    test_light_nonfinite();
    test_light_pos_teleport_world();
    test_out_of_range();
    test_light_dir();
    test_uv_wrap();
    test_nonfinite_rigid();
    test_cut_alpha_independent();
    test_trs_lerp_endpoints();
    test_mid_alpha_overflow();
    test_skin_palette_kinds();
    test_skin_palette_sdk_bitexact();
    test_skin_palette_bone_range();
    test_skin_palette_overflow();
    test_skin_palette_swing();
    test_skin_palette_ssc_mode1();
    if (fails) { fprintf(stderr, "interp_test: %d of %d checks failed\n", fails, checks); return 1; }
    printf("interp_test: ok (%d checks)\n", checks);
    return 0;
}
