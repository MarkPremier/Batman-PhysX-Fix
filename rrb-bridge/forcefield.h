/* PhysX 2.8.1 force fields, evaluated outside PhysX (for debris that lives in GRB, where the
 * 2.8.1 core can't push it). Included by rrb_bridge.c and tests\fftest.c.
 *
 * The fields are read straight from the game's 2.8.1 objects each step, so it doesn't matter
 * whether the game built them with one desc (GPU path) or desc + setters + include-shape records
 * (CPU path), or moved them since. Offsets are PhysXCore.dll 2.8.1 (the NVIDIA system copy,
 * image base 0x10000000); FfBind refuses any other build.
 *   NpScene    vt 0x10306C3C; slot 16 getNbForceFields, 17 getForceFields (NxForceField**)
 *   NpForceField vt 0x1030165C: +18 pose (NxMat34, rows then t), +48 actor, +5C rigid-body
 *              type, +60 coordinates, +88 group, +8C groupsMask, +9C flags, +A4/+A8 shape-group
 *              array (index 0 = include group), +D4 kernel (the user object)
 *   NpForceFieldShapeGroup: +14 flags (bit 0 exclude), +18/+1C shapes (internal objects)
 *   shape (internal object, public interface at +48): +0C local pose, +3C owning field (include
 *              group shapes: pose is relative to that field), sphere vt 0x10301CE8 radius +64,
 *              box vt 0x10301D7C half extents +90, capsule vt 0x10301E18 radius +70 height +74,
 *              convex vt 0x10301EF0 (not supported: logged, never contains anything)
 * Per field and actor, like NpForceField::update (1013BCC0) for rigid bodies:
 *   - rigid-body type 4: skipped. Point = the actor's centre of mass in world space.
 *   - accepted if inside a non-exclude group (box strict, sphere/capsule inclusive) and in no
 *     exclude group; handled once per field.
 *   - coordinates: 0 cartesian, 1 spherical, 2 cylindrical (axis local Y), 3 toroidal (custom
 *     kernels get cartesian). Kernel evaluate is vt[2] (thiscall, ret 10h, returns bool).
 *   - force-field scale table: the game creates no varieties/materials, so the scale is 1.
 *   - rigid type 3 without flag 0x100: NX_FORCE; otherwise NX_ACCELERATION, and with type 3 +
 *     0x100 (volumetric scaling) the force is divided by the actor's desc density.
 *   - a field only acts on a shape that passes the scene's groups-mask filter (FfMaskPasses,
 *     field mask first, shape mask second; checked against real 2.8.1 in tests\fftest.c). With the
 *     game's filter (OR, OR, SWAP_AND, true, 0, 0) only the dream-sequence swirl fields #11/#12
 *     (mask 2,0,02000000,0) reach the debris (02000000,0,02482065,0); the big radial fields
 *     (2,0,0,0 / 2,0,113FD,0) don't. The caller does the check (bridge 0.3.1); 0.3.0 skipped it
 *     and pulled every piece into a ball.
 * Not reproduced: setGroupCollisionFlag between the field's group and the shape's group (all 0 in
 * the game). */
#ifndef FORCEFIELD_H
#define FORCEFIELD_H

#define FF_CORE_RVA(x) ((DWORD)(x) - 0x10000000u)
#define FF_MAX_GROUPS 4
#define FF_MAX_SHAPES 8
#define FF_SPHERE 1
#define FF_BOX 2
#define FF_CAPSULE 3
#define FF_CONVEX 5

typedef struct FfShape {
    int type;
    float m[12];        /* world pose: rows of R, then t */
    float dims[3];      /* sphere r / box half extents / capsule r, half height */
} FfShape;
typedef struct FfGroup {
    int exclude, n;
    FfShape s[FF_MAX_SHAPES];
    float lo[3], hi[3]; /* world AABB of the shapes (quick reject) */
} FfGroup;
typedef struct FfField {
    void *ff, *kernel;
    int coords, rigidType, kernelType, nGroups, unsupported;
    DWORD flags; WORD group; DWORD mask[4];
    float W[12];        /* world pose of the field */
    FfGroup g[FF_MAX_GROUPS];
} FfField;
typedef struct FfStats {
    long evals, accepted, falseReturns, maskRejects, convexShapes, otherKernels;
} FfStats;

typedef int (__fastcall *PFN_FfCount)(void *s, void *e);
typedef void **(__fastcall *PFN_FfList)(void *s, void *e);
typedef float *(__fastcall *PFN_FfPose)(void *a, void *e, float *ret);
typedef char (__fastcall *PFN_FfEvaluate)(void *k, void *e, float *f, float *t, const float *p, const float *v);
typedef int (__fastcall *PFN_FfGetType)(void *k, void *e);

static BYTE *g_ffCore;   /* PhysXCore 2.8.1 base, from the game scene's vtable */

/* Returns 1 if the scene is a PhysX 2.8.1 NpScene of the expected build. */
static int FfBind(void *scene)
{
    HMODULE h = NULL;
    DWORD vt;
    if (!scene) return 0;
    vt = *(DWORD *)scene;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (const char *)(size_t)vt, &h) || !h)
        return 0;
    if (vt != (DWORD)(size_t)h + FF_CORE_RVA(0x10306C3C)) return 0;
    g_ffCore = (BYTE *)h;
    return 1;
}

static void FfMul(float *o, const float *a, const float *b)   /* o = a * b (rigid NxMat34) */
{
    float r[12]; int i, j;
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++) r[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j];
        r[9 + i] = a[i * 3] * b[9] + a[i * 3 + 1] * b[10] + a[i * 3 + 2] * b[11] + a[9 + i];
    }
    memcpy(o, r, sizeof r);
}

static void FfFieldPose(void *ff, float *W)
{
    void *actor = *(void **)((BYTE *)ff + 0x48);
    memcpy(W, (BYTE *)ff + 0x18, 48);
    if (actor) {
        float ap[12];
        ((PFN_FfPose)(*(void ***)actor)[9])(actor, 0, ap);   /* NxActor::getGlobalPose */
        FfMul(W, ap, W);
    }
}

/* Reads one field. Returns 0 if it isn't an NpForceField. */
static int FfRead(void *ff, FfField *f, FfStats *st)
{
    BYTE *b = (BYTE *)ff;
    void **gb, **ge;
    int i;
    if (!g_ffCore || *(DWORD *)b != (DWORD)(size_t)g_ffCore + FF_CORE_RVA(0x1030165C)) return 0;
    memset(f, 0, sizeof *f);
    f->ff = ff;
    f->rigidType = *(int *)(b + 0x5C);
    f->coords = *(int *)(b + 0x60);
    f->group = *(WORD *)(b + 0x88);
    memcpy(f->mask, b + 0x8C, 16);
    f->flags = *(DWORD *)(b + 0x9C);
    f->kernel = *(void **)(b + 0xD4);
    f->kernelType = f->kernel ? ((PFN_FfGetType)(*(void ***)f->kernel)[3])(f->kernel, 0) : -1;
    if (f->kernelType != 1 && st) st->otherKernels++;
    FfFieldPose(ff, f->W);
    gb = *(void ***)(b + 0xA4); ge = *(void ***)(b + 0xA8);
    for (i = 0; gb && gb + i < ge && f->nGroups < FF_MAX_GROUPS; i++) {
        BYTE *g = (BYTE *)gb[i];
        FfGroup *G = &f->g[f->nGroups];
        BYTE **sb, **se;
        int k;
        if (!g) continue;
        G->exclude = *(DWORD *)(g + 0x14) & 1;
        G->lo[0] = G->lo[1] = G->lo[2] = 3e38f;
        G->hi[0] = G->hi[1] = G->hi[2] = -3e38f;
        sb = *(BYTE ***)(g + 0x18); se = *(BYTE ***)(g + 0x1C);
        for (k = 0; sb && sb + k < se && G->n < FF_MAX_SHAPES; k++) {
            BYTE *s = sb[k];
            DWORD vt = *(DWORD *)s, base = (DWORD)(size_t)g_ffCore;
            FfShape *S = &G->s[G->n];
            void *owner = *(void **)(s + 0x3C);
            float ext[3]; int j;
            if (vt == base + FF_CORE_RVA(0x10301CE8)) { S->type = FF_SPHERE; S->dims[0] = *(float *)(s + 0x64); }
            else if (vt == base + FF_CORE_RVA(0x10301D7C)) { S->type = FF_BOX; memcpy(S->dims, s + 0x90, 12); }
            else if (vt == base + FF_CORE_RVA(0x10301E18)) { S->type = FF_CAPSULE; S->dims[0] = *(float *)(s + 0x70); S->dims[1] = 0.5f * *(float *)(s + 0x74); }
            else { f->unsupported++; if (st) st->convexShapes++; continue; }
            memcpy(S->m, s + 0x0C, 48);
            if (owner) {
                float ow[12];
                if (owner == ff) memcpy(ow, f->W, 48); else FfFieldPose(owner, ow);
                FfMul(S->m, ow, S->m);
            }
            /* AABB */
            if (S->type == FF_SPHERE) ext[0] = ext[1] = ext[2] = S->dims[0];
            else if (S->type == FF_CAPSULE) for (j = 0; j < 3; j++) ext[j] = fabsf(S->m[j * 3 + 1]) * S->dims[1] + S->dims[0];
            else for (j = 0; j < 3; j++) ext[j] = fabsf(S->m[j * 3]) * S->dims[0] + fabsf(S->m[j * 3 + 1]) * S->dims[1] + fabsf(S->m[j * 3 + 2]) * S->dims[2];
            for (j = 0; j < 3; j++) {
                if (S->m[9 + j] - ext[j] < G->lo[j]) G->lo[j] = S->m[9 + j] - ext[j];
                if (S->m[9 + j] + ext[j] > G->hi[j]) G->hi[j] = S->m[9 + j] + ext[j];
            }
            G->n++;
        }
        f->nGroups++;
    }
    return 1;
}

static int FfShapeContains(const FfShape *S, const float *p)
{
    float d[3] = { p[0] - S->m[9], p[1] - S->m[10], p[2] - S->m[11] };
    if (S->type == FF_SPHERE) return d[0] * d[0] + d[1] * d[1] + d[2] * d[2] <= S->dims[0] * S->dims[0];
    if (S->type == FF_BOX) {
        int i;
        for (i = 0; i < 3; i++) {   /* R^T d, column i of R */
            float l = S->m[i] * d[0] + S->m[3 + i] * d[1] + S->m[6 + i] * d[2];
            if (!(l < S->dims[i] && l > -S->dims[i])) return 0;
        }
        return 1;
    }
    if (S->type == FF_CAPSULE) {   /* segment along local Y, +-half height */
        float ax[3] = { S->m[1], S->m[4], S->m[7] }, t = ax[0] * d[0] + ax[1] * d[1] + ax[2] * d[2], q[3]; int i;
        if (t > S->dims[1]) t = S->dims[1];
        if (t < -S->dims[1]) t = -S->dims[1];
        for (i = 0; i < 3; i++) q[i] = d[i] - t * ax[i];
        return q[0] * q[0] + q[1] * q[1] + q[2] * q[2] <= S->dims[0] * S->dims[0];
    }
    return 0;
}

static int FfGroupContains(const FfGroup *G, const float *p)
{
    int i;
    if (p[0] < G->lo[0] || p[0] > G->hi[0] || p[1] < G->lo[1] || p[1] > G->hi[1] || p[2] < G->lo[2] || p[2] > G->hi[2]) return 0;
    for (i = 0; i < G->n; i++) if (FfShapeContains(&G->s[i], p)) return 1;
    return 0;
}

/* Quick test: could this field act on anything at p (AABB of its include groups)? */
static int FfNear(const FfField *f, const float *p)
{
    int i;
    for (i = 0; i < f->nGroups; i++)
        if (!f->g[i].exclude && p[0] >= f->g[i].lo[0] && p[0] <= f->g[i].hi[0] && p[1] >= f->g[i].lo[1] && p[1] <= f->g[i].hi[1]
            && p[2] >= f->g[i].lo[2] && p[2] <= f->g[i].hi[2]) return 1;
    return 0;
}

static void FfRot(const float *W, const float *l, float *o)   /* o = R * l */
{
    int i;
    for (i = 0; i < 3; i++) o[i] = W[i * 3] * l[0] + W[i * 3 + 1] * l[1] + W[i * 3 + 2] * l[2];
}
static void FfRotT(const float *W, const float *w, float *o)  /* o = R^T * w */
{
    int i;
    for (i = 0; i < 3; i++) o[i] = W[i] * w[0] + W[3 + i] * w[1] + W[6 + i] * w[2];
}

/* The scene's groups-mask filter between a field and a shape (see the header comment): 1 = the
 * field may act on the shape. */
static int FfMaskPasses(const DWORD *fieldMask, const DWORD *shapeMask, const DWORD *ops, int filterBool,
                        const DWORD *k0, const DWORD *k1)
{
    DWORD a[4], b[4], r[4]; int i;
    const DWORD *in[2] = { fieldMask, shapeMask }, *kk[2] = { k0, k1 };
    DWORD *out[2] = { a, b };
    int j;
    for (j = 0; j < 2; j++) for (i = 0; i < 4; i++) {
        DWORD x = in[j][i], y = kk[j][i];
        switch (ops[j]) {
        case 0: out[j][i] = x & y; break;
        case 1: out[j][i] = x | y; break;
        case 2: out[j][i] = x ^ y; break;
        case 3: out[j][i] = ~(x & y); break;
        case 4: out[j][i] = ~(x | y); break;
        case 5: out[j][i] = ~(x ^ y); break;
        default: out[j][i] = x & kk[j][i ^ 2]; break;
        }
    }
    for (i = 0; i < 4; i++) {
        switch (ops[2]) {
        case 0: r[i] = a[i] & b[i]; break;
        case 1: r[i] = a[i] | b[i]; break;
        case 2: r[i] = a[i] ^ b[i]; break;
        case 3: r[i] = ~(a[i] & b[i]); break;
        case 4: r[i] = ~(a[i] | b[i]); break;
        case 5: r[i] = ~(a[i] ^ b[i]); break;
        default: r[i] = a[i] & b[i ^ 2]; break;   /* SWAP_AND */
        }
    }
    return ((r[0] | r[1] | r[2] | r[3]) != 0) == (filterBool != 0);
}

/* Force (and torque) field f puts on a body with centre of mass p, velocity v and desc density.
 * Returns 0 if it doesn't act, else 1 with *mode = 0 (NX_FORCE) or 5 (NX_ACCELERATION). */
static int FfEval(const FfField *f, const float *p, const float *v, float density, float *F, float *T, int *mode, FfStats *st)
{
    int i, inc = -1, ok;
    float lp[3], lv[3], kp[3] = { 0, 0, 0 }, kv[3] = { 0, 0, 0 }, kf[3] = { 0, 0, 0 }, kt[3] = { 0, 0, 0 }, d[3];
    float e[3] = { 0, 0, 0 }, g[3] = { 0, 0, 0 }, lf[3], lt[3];
    F[0] = F[1] = F[2] = T[0] = T[1] = T[2] = 0;
    if (f->rigidType == 4 || f->kernelType != 1) return 0;
    for (i = 0; i < f->nGroups; i++) if (!f->g[i].exclude && FfGroupContains(&f->g[i], p)) inc = i;
    if (inc < 0) return 0;
    for (i = 0; i < f->nGroups; i++) if (f->g[i].exclude && FfGroupContains(&f->g[i], p)) return 0;
    for (i = 0; i < 3; i++) d[i] = p[i] - f->W[9 + i];
    FfRotT(f->W, d, lp);
    FfRotT(f->W, v, lv);
    switch (f->coords) {
    case 1: {   /* spherical */
        float r2 = lp[0] * lp[0] + lp[1] * lp[1] + lp[2] * lp[2];
        if (r2 > 1e-8f) { float r = sqrtf(r2); kp[0] = r; for (i = 0; i < 3; i++) e[i] = lp[i] / r; }
        kv[0] = lv[0] * e[0] + lv[1] * e[1] + lv[2] * e[2];
        break;
    }
    case 2: {   /* cylindrical, axis local Y */
        float rho = sqrtf(lp[0] * lp[0] + lp[2] * lp[2]);
        if (rho > 1e-4f) { e[0] = lp[0] / rho; e[2] = lp[2] / rho; } else rho = 0;
        g[0] = -e[2]; g[2] = e[0];
        kp[0] = rho; kp[1] = lp[1];
        kv[0] = lv[0] * e[0] + lv[2] * e[2]; kv[1] = lv[1]; kv[2] = lv[0] * g[0] + lv[2] * g[2];
        break;
    }
    default:    /* cartesian; toroidal is cartesian for custom kernels */
        memcpy(kp, lp, 12); memcpy(kv, lv, 12);
        break;
    }
    if (st) st->evals++;
    ok = ((PFN_FfEvaluate)(*(void ***)f->kernel)[2])(f->kernel, 0, kf, kt, kp, kv) & 0xFF;
    *mode = (f->rigidType == 3 && !(f->flags & 0x100)) ? 0 : 5;
    if (!ok) {   /* PhysX still adds the (zero) force, which wakes the body */
        if (st) st->falseReturns++;
        return 1;
    }
    switch (f->coords) {
    case 1:
        for (i = 0; i < 3; i++) { lf[i] = kf[0] * e[i]; lt[i] = kt[0] * e[i]; }
        break;
    case 2:
        for (i = 0; i < 3; i++) {
            lf[i] = kf[0] * e[i] + kf[2] * g[i];
            lt[i] = kt[0] * e[i] + kt[2] * g[i];
        }
        lf[1] += kf[1]; lt[1] += kt[1];
        break;
    default:
        memcpy(lf, kf, 12); memcpy(lt, kt, 12);
        break;
    }
    FfRot(f->W, lf, F);
    FfRot(f->W, lt, T);
    if (f->rigidType == 3 && (f->flags & 0x100) && density != 0) {
        float inv = 1.0f / density;
        for (i = 0; i < 3; i++) F[i] *= inv;   /* torque is not divided */
    }
    if (st) st->accepted++;
    return 1;
}

#endif
