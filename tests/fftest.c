/* Test for rrb-bridge\forcefield.h against the real PhysX 2.8.1 force-field code.
 * Builds a CPU 2.8.1 scene (no gravity) with force fields that use a custom kernel shaped like
 * the game's (vt 0 dtor, 2 evaluate, 3 getType = 1, 4 clone, 5 update) and include shapes of
 * every supported kind, created both ways the game can (shapes in the desc, and
 * getIncludeShapeGroup()->createShape), then 400 small no-gravity spheres with random density
 * and velocity. Each checked step: read every actor's centre of mass and velocity, predict the
 * forces with FfRead/FfEval, step, and compare with the addForce / addTorque event records
 * (0x66 / 0x68) PhysX itself pushed for those actors. Exit 0 = every actor matched.
 * The scene uses the game's groups-mask filter (OR, OR, SWAP_AND; true; 0, 0), the fields get the
 * game's masks through NxForceField::setGroupsMask (slot 17) and the bodies the dream-sequence debris
 * masks, so the test also proves which fields PhysX lets act on the debris (bridge 0.3.1), including
 * a field switched on mid-run by changing its mask the way the game does. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#define main grb_main
#include "..\grb-harness\grbtest.c"
#undef main
#include "..\rrb-bridge\forcefield.h"

#define TC __fastcall
typedef void *(__cdecl *PFN_NxCreate)(DWORD ver, void *alloc, void *out, const DWORD *desc, DWORD *err);
static void TC D_report(void *t, void *e, int code, const char *msg, const char *file, int line) { printf("  [2.8.1 report %d] %s\n", code, msg); }
static int TC D_assert(void *t, void *e, const char *msg, const char *file, int line) { printf("  [2.8.1 ASSERT] %s\n", msg); return 1; }
static void TC D_print(void *t, void *e, const char *msg) { }
static void *g_dOutVt[3] = { D_report, D_assert, D_print };
static struct { void **vt; } g_dOut = { g_dOutVt };

/* ---- a custom kernel with the game's interface ---- */
typedef struct TKernel { void **vt; DWORD pad, counter; float a[6]; } TKernel;
static void *TC TK_dtor(TKernel *k, void *e, unsigned flags) { return k; }
static void TC TK_parse(TKernel *k, void *e) { }
static char TC TK_eval(TKernel *k, void *e, float *f, float *t, const float *p, const float *v)
{
    f[0] = k->a[0] - k->a[1] * p[0] + 0.3f * v[0];
    f[1] = k->a[2] * p[1] + 0.1f * v[1] + 1.0f;
    f[2] = k->a[3] + 0.5f * p[2] - 0.2f * v[2];
    t[0] = 0.01f * p[0]; t[1] = 0.02f; t[2] = -0.03f * p[2];
    return p[0] <= k->a[4];   /* false outside a radius: PhysX then adds a zero force */
}
static int TC TK_type(TKernel *k, void *e) { return 1; }
static void **g_tkVt;
static TKernel *TC TK_clone(TKernel *k, void *e) { TKernel *c = (TKernel *)malloc(sizeof *c); *c = *k; return c; }
static void TC TK_update(TKernel *k, void *e, TKernel *other) { if (other) memcpy(other->a, k->a, sizeof k->a); }
static void TC TK_arg(TKernel *k, void *e, int x) { }
static void *g_tkVtab[8] = { TK_dtor, TK_parse, TK_eval, TK_type, TK_clone, TK_update, TK_arg, TK_arg };

/* ---- force-field shape descs: +0 vt (slot 2 isValid), +4 type, +8 pose, +38 userData, +3C name, +40 dims */
static int TC FsdTrue(void *t, void *e) { return 1; }
static void *g_fsdVt[8] = { FsdTrue, FsdTrue, FsdTrue, FsdTrue, FsdTrue, FsdTrue, FsdTrue, FsdTrue };
typedef struct { BYTE b[0x60]; } FsDesc;
static void Rot(float *m, float ax, float ay, float az)   /* rows of Rz*Ry*Rx */
{
    float cx = cosf(ax), sx = sinf(ax), cy = cosf(ay), sy = sinf(ay), cz = cosf(az), sz = sinf(az);
    m[0] = cz * cy; m[1] = cz * sy * sx - sz * cx; m[2] = cz * sy * cx + sz * sx;
    m[3] = sz * cy; m[4] = sz * sy * sx + cz * cx; m[5] = sz * sy * cx - cz * sx;
    m[6] = -sy;     m[7] = cy * sx;                m[8] = cy * cx;
}
static void ShapeDescFF(FsDesc *d, int type, float ax, float ay, float az, float x, float y, float z, float d0, float d1, float d2)
{
    float *m = (float *)(d->b + 8);
    memset(d, 0, sizeof *d);
    P(d, 0) = g_fsdVt; U(d, 4) = type;
    Rot(m, ax, ay, az); m[9] = x; m[10] = y; m[11] = z;
    F(d, 0x40) = d0; F(d, 0x44) = d1; F(d, 0x48) = d2;
}

static void *g_cpu;
static void *MakeField(int coords, int rigidType, DWORD flags, float ax, float ay, float az, float x, float y, float z,
                       TKernel *k, FsDesc **inc, int nInc)
{
    BYTE d[0xA0]; float *m = (float *)d;
    memset(d, 0, sizeof d);
    Rot(m, ax, ay, az); m[9] = x; m[10] = y; m[11] = z;
    U(d, 0x34) = coords;
    if (nInc) { P(d, 0x38) = inc; P(d, 0x3C) = inc + nInc; P(d, 0x40) = inc + nInc; }
    P(d, 0x6C) = k;
    U(d, 0x74) = 3; U(d, 0x78) = 3; U(d, 0x7C) = 3; U(d, 0x80) = rigidType;
    U(d, 0x84) = flags;
    return ((void *(TC *)(void *, void *, void *))VT(g_cpu, 14))(g_cpu, 0, d);
}

#define NACT 400
/* the game's masks: fields (word 0 = 2; word 2 = 0, 0x113FD or 0x02000000) and APEX debris shapes */
static const DWORD g_mDebrisA[4] = { 0x02000000, 0, 0x02482065, 0 }, g_mDebrisB[4] = { 0x02000000, 0, 0x02482865, 0 },
                   g_mOther[4] = { 1, 0, 2, 0 };
static const DWORD g_fSwirl[4] = { 2, 0, 0x02000000, 0 }, g_fPlain[4] = { 2, 0, 0, 0 }, g_fWide[4] = { 2, 0, 0x113FD, 0 };
static const DWORD g_filterOps[3] = { 1, 1, 6 }, g_k0[4] = { 0 }, g_k1[4] = { 0 };
static void SetFieldMask(void *f, const DWORD *m)
{
    ((void (TC *)(void *, void *, DWORD, DWORD, DWORD, DWORD))VT(f, 17))(f, 0, m[0], m[1], m[2], m[3]);
}
typedef struct { float F[3], T[3]; int n, modes; } Tally;   /* modes: bit per mode seen */

static float Frand(float lo, float hi) { return lo + (hi - lo) * (float)rand() / (float)RAND_MAX; }

int main(int argc, char **argv)
{
    DWORD desc281[16] = { 0x10000, 0x100, 0x800, 0, 0x80000000, 0x80, 0xFFFFFFFF }, err = 0xFFFFFFFF;
    BYTE cd[0x100];
    HMODULE loader;
    PFN_NxCreate nxCreate;
    void *sdk, *act[NACT], **queue, *fields[8];
    float dens[NACT];
    const DWORD *amask[NACT];
    int rejected = 0, switchedOn = 0;
    TKernel *k1, *k2;
    FsDesc capsule, box, sph, sph4, *inc1[1], *inc3[1], *inc4[1];
    int i, j, step, nf, fail = 0, checked = 0, withForce = 0, withZero = 0, multi = 0;
    double worst = 0;
    FfStats st;
    setvbuf(stdout, NULL, _IONBF, 0);
    srand(12345);
    for (i = 0; i < 8; i++) g_shapeDescVt[i] = FsdTrue;   /* grbtest's version prints on every call */
    loader = LoadLibraryA("PhysXLoader.dll");
    nxCreate = loader ? (PFN_NxCreate)GetProcAddress(loader, "NxCreatePhysicsSDK") : NULL;
    if (!nxCreate) { printf("FAIL no PhysXLoader.dll\n"); return 99; }
    sdk = nxCreate(0x02080100, NULL, &g_dOut, desc281, &err);
    if (!sdk) { printf("FAIL SDK (%lu)\n", err); return 99; }
    memset(cd, 0, sizeof cd);
    F(cd, 0x2C) = 1.0f / 60.0f; U(cd, 0x30) = 2; U(cd, 0x4C) = 0x44;
    U(cd, 0x80) = 5; U(cd, 0x84) = 4; U(cd, 0x8C) = 100;
    g_cpu = ((void *(TC *)(void *, void *, void *))VT(sdk, 4))(sdk, 0, cd);
    if (!g_cpu) { printf("FAIL scene\n"); return 99; }
    if (!FfBind(g_cpu)) { printf("FAIL FfBind: scene vtable %p is not the expected PhysXCore 2.8.1 build\n", *(void **)g_cpu); return 99; }
    printf("PhysXCore 2.8.1 at %p\n", g_ffCore);
    queue = ((void **(TC *)(void *, void *))VT(g_cpu, 165))(g_cpu, 0);

    k1 = (TKernel *)calloc(1, sizeof *k1); k1->vt = g_tkVtab; k1->counter = 1;
    k1->a[0] = 40; k1->a[1] = 3; k1->a[2] = -2; k1->a[3] = 5; k1->a[4] = 5.5f;
    k2 = (TKernel *)calloc(1, sizeof *k2); k2->vt = g_tkVtab; k2->counter = 1;
    k2->a[0] = -25; k2->a[1] = -1; k2->a[2] = 4; k2->a[3] = -7; k2->a[4] = 100;

    /* 1: cylindrical, tilted, capsule (desc), volumetric -> accel / density */
    ShapeDescFF(&capsule, FF_CAPSULE, 0.2f, 0, 0.1f, 0, 1.0f, 0, 6.0f, 10.0f, 0); inc1[0] = &capsule;
    fields[0] = MakeField(2, 3, 0x1E0, 0.3f, 0.2f, -0.4f, 0, 0, 0, k1, inc1, 1);
    /* 2: spherical, sphere added through the include group (the CPU-run path), NX_FORCE */
    fields[1] = MakeField(1, 3, 0x0E0, 0, 0, 0.7f, 20, 0, 0, k2, NULL, 0);
    if (fields[1]) {
        void *g = ((void *(TC *)(void *, void *))VT(fields[1], 8))(fields[1], 0);
        ShapeDescFF(&sph, FF_SPHERE, 0, 0, 0, 1.0f, -0.5f, 0.5f, 7.0f, 0, 0);
        printf("include group %p, createShape -> %p\n", g, g ? ((void *(TC *)(void *, void *, void *))VT(g, 1))(g, 0, &sph) : NULL);
    }
    /* 3: cartesian, rotated, rotated box (desc), gravitational -> accel, no density */
    ShapeDescFF(&box, FF_BOX, 0.5f, -0.3f, 0.2f, 1, 0, -1, 5.0f, 3.0f, 4.0f); inc3[0] = &box;
    fields[2] = MakeField(0, 2, 0x1E0, -0.6f, 0.4f, 0.9f, 0, 20, 0, k2, inc3, 1);
    /* 4: toroidal (cartesian for custom kernels), sphere overlapping field 3, volumetric */
    ShapeDescFF(&sph4, FF_SPHERE, 0, 0, 0, 0, 0, 0, 6.0f, 0, 0); inc4[0] = &sph4;
    fields[3] = MakeField(3, 3, 0x100, 0.1f, 0.2f, 0.3f, 4, 22, 0, k1, inc4, 1);
    /* 5: no interaction with rigid bodies, over field 1 */
    fields[4] = MakeField(2, 4, 0x1E0, 0, 0, 0, 0, 0, 0, k1, inc1, 1);
    for (i = 0; i < 5; i++) if (!fields[i]) { printf("FAIL createForceField %d returned NULL\n", i + 1); return 1; }
    nf = ((PFN_FfCount)VT(g_cpu, 16))(g_cpu, 0);
    printf("fields created: scene reports %d\n", nf);
    if (nf != 5) { printf("FAIL getNbForceFields %d\n", nf); return 1; }
    if ((BYTE *)*(void **)fields[0] - (BYTE *)g_ffCore != 0x30165C) {
        printf("FAIL force field vtable %p is not PhysXCore+30165C (setGroupsMask slot 17 unverified)\n", *(void **)fields[0]);
        return 1;
    }
    /* the game's filter on the scene (slots 55-58) and the game's field masks */
    ((void (TC *)(void *, void *, DWORD, DWORD, DWORD))VT(g_cpu, 55))(g_cpu, 0, g_filterOps[0], g_filterOps[1], g_filterOps[2]);
    ((void (TC *)(void *, void *, int))VT(g_cpu, 56))(g_cpu, 0, 1);
    ((void (TC *)(void *, void *, const void *))VT(g_cpu, 57))(g_cpu, 0, g_k0);
    ((void (TC *)(void *, void *, const void *))VT(g_cpu, 58))(g_cpu, 0, g_k1);
    SetFieldMask(fields[0], g_fSwirl);   /* acts on the debris */
    SetFieldMask(fields[1], g_fPlain);   /* blocked for the debris until step 5 */
    SetFieldMask(fields[2], g_fWide);    /* blocked for the debris */
    SetFieldMask(fields[3], g_fSwirl);
    SetFieldMask(fields[4], g_fSwirl);
    if (memcmp((BYTE *)fields[1] + 0x8C, g_fPlain, 16)) { printf("FAIL setGroupsMask did not store the mask at NpForceField+8C\n"); return 1; }

    for (i = 0; i < NACT; i++) {
        ShapeDesc s; ShapeDesc *l[1] = { &s }; ActorDesc a; BodyDesc b;
        float x = Frand(-9, 29), y = Frand(-9, 29), z = Frand(-8, 8);
        if (i < 120) { x = Frand(-7, 7); y = Frand(-7, 8); z = Frand(-7, 7); }           /* field 1 */
        else if (i < 200) { x = Frand(13, 28); y = Frand(-8, 8); z = Frand(-8, 8); }     /* field 2 */
        else if (i < 300) { x = Frand(-6, 10); y = Frand(14, 28); z = Frand(-6, 6); }    /* fields 3/4 */
        ShapeBase(&s, 1); F(&s, 0x6C) = 0.05f;
        amask[i] = i % 3 == 0 ? g_mDebrisA : i % 3 == 1 ? g_mDebrisB : g_mOther;
        memcpy(s.b + 0x58, amask[i], 16);
        BodyDefault(&b, 0, 0, 0, 0);
        U(&b, 0x6C) = 0x01;   /* no gravity */
        F(&b, 0x5C) = 0; F(&b, 0x60) = 0;
        F(&b, 0x40) = Frand(-4, 4); F(&b, 0x44) = Frand(-4, 4); F(&b, 0x48) = Frand(-4, 4);
        ActorDefault(&a, l, 1, &b, x, y, z);
        P(&a, 0x58) = l; P(&a, 0x5C) = l + 1; P(&a, 0x60) = l + 1; P(&a, 0x64) = NULL;
        dens[i] = Frand(20, 200);
        F(&a, 0x34) = dens[i];
        act[i] = ((void *(TC *)(void *, void *, void *))VT(g_cpu, 7))(g_cpu, 0, &a);
        if (!act[i]) { printf("FAIL createActor %d\n", i); return 1; }
        if (fabsf(F(act[i], 0x34) - dens[i]) > 1e-3f) { printf("FAIL actor %d density at NpActor+34 is %g, desc %g\n", i, F(act[i], 0x34), dens[i]); return 1; }
    }

    memset(&st, 0, sizeof st);
    for (step = 0; step < 8; step++) {
        static Tally pred[NACT], got[NACT];
        static float pos[NACT][3], vel[NACT][3];
        FfField ff[8]; int nff = 0;
        BYTE **q, *r;
        int check = step >= 2;
        if (step == 5) { SetFieldMask(fields[1], g_fSwirl); switchedOn = 1; }   /* like the game at the end of the sequence */
        if (check) {
            void **list = ((PFN_FfList)VT(g_cpu, 17))(g_cpu, 0);
            nf = ((PFN_FfCount)VT(g_cpu, 16))(g_cpu, 0);
            for (j = 0; j < nf && nff < 8; j++) if (FfRead(list[j], &ff[nff], &st)) nff++;
            if (step == 2)
                for (j = 0; j < nff; j++)
                    printf("field %d: coords %d rigid type %d flags %lX kernel type %d, %d groups, first group %d shapes (type %d, dims %.2f %.2f %.2f), at (%.2f, %.2f, %.2f)\n",
                           j + 1, ff[j].coords, ff[j].rigidType, ff[j].flags, ff[j].kernelType, ff[j].nGroups, ff[j].g[0].n,
                           ff[j].g[0].n ? ff[j].g[0].s[0].type : 0, ff[j].g[0].s[0].dims[0], ff[j].g[0].s[0].dims[1], ff[j].g[0].s[0].dims[2],
                           ff[j].W[9], ff[j].W[10], ff[j].W[11]);
            memset(pred, 0, sizeof pred); memset(got, 0, sizeof got);
            for (i = 0; i < NACT; i++) {
                ((PFN_FfPose)VT(act[i], 43))(act[i], 0, pos[i]);   /* getCMassGlobalPosition */
                ((PFN_FfPose)VT(act[i], 58))(act[i], 0, vel[i]);   /* getLinearVelocity */
                for (j = 0; j < nff; j++) {
                    float Fo[3], To[3]; int mode, k;
                    if (!FfNear(&ff[j], pos[i])) continue;
                    if (!FfMaskPasses(ff[j].mask, amask[i], g_filterOps, 1, g_k0, g_k1)) {
                        if (FfEval(&ff[j], pos[i], vel[i], dens[i], Fo, To, &mode, &st)) rejected++;   /* inside, but filtered out */
                        continue;
                    }
                    if (!FfEval(&ff[j], pos[i], vel[i], dens[i], Fo, To, &mode, &st)) continue;
                    for (k = 0; k < 3; k++) { pred[i].F[k] += Fo[k]; pred[i].T[k] += To[k]; }
                    pred[i].n++; pred[i].modes |= 1 << mode;
                }
            }
        }
        ((void (TC *)(void *, void *, float))VT(g_cpu, 140))(g_cpu, 0, 1.0f / 60.0f);
        ((int (TC *)(void *, void *, int, int, void *))VT(g_cpu, 142))(g_cpu, 0, 0xFFFFFFFF, 1, NULL);
        q = (BYTE **)queue[0];
        for (r = q[0]; check && r && r < q[1]; r += 64) {
            DWORD type = U(r, 0); int k;
            if (type != 0x66 && type != 0x68) continue;
            for (i = 0; i < NACT && act[i] != P(r, 4); i++) ;
            if (i == NACT) { printf("record %02lX for unknown actor %p\n", type, P(r, 4)); fail++; continue; }
            for (k = 0; k < 3; k++) {
                if (type == 0x66) got[i].F[k] += F(r, 8 + 4 * k); else got[i].T[k] += F(r, 8 + 4 * k);
            }
            if (type == 0x66) { got[i].n++; got[i].modes |= 1 << U(r, 0x20); }
        }
        ((void (TC *)(void *, void *, void *))VT(g_cpu, 166))(g_cpu, 0, queue[0]);
        if (!check) continue;
        for (i = 0; i < NACT; i++) {
            double e = 0, mag = 1; int k;
            for (k = 0; k < 3; k++) {
                double dF = fabs(pred[i].F[k] - got[i].F[k]), dT = fabs(pred[i].T[k] - got[i].T[k]);
                if (dF > e) e = dF;
                if (dT > e) e = dT;
                if (fabs(got[i].F[k]) > mag) mag = fabs(got[i].F[k]);
            }
            e /= mag;
            checked++;
            if (got[i].n) { if (got[i].F[0] != 0 || got[i].F[1] != 0 || got[i].F[2] != 0) withForce++; else withZero++; }
            if (got[i].n > 1) multi++;
            if (e > worst) worst = e;
            if (pred[i].n != got[i].n || pred[i].modes != got[i].modes || e > 1e-4) {
                if (++fail <= 15)
                    printf("MISMATCH step %d actor %d at (%.3f, %.3f, %.3f) v (%.2f, %.2f, %.2f) density %.1f: predicted %d forces modes %X F (%.5g, %.5g, %.5g) T (%.4g, %.4g, %.4g); PhysX %d modes %X F (%.5g, %.5g, %.5g) T (%.4g, %.4g, %.4g)\n",
                           step, i, pos[i][0], pos[i][1], pos[i][2], vel[i][0], vel[i][1], vel[i][2], dens[i],
                           pred[i].n, pred[i].modes, pred[i].F[0], pred[i].F[1], pred[i].F[2], pred[i].T[0], pred[i].T[1], pred[i].T[2],
                           got[i].n, got[i].modes, got[i].F[0], got[i].F[1], got[i].F[2], got[i].T[0], got[i].T[1], got[i].T[2]);
            }
        }
    }
    printf("checked %d actor-steps: %d got a nonzero field force, %d only zero forces (kernel returned false), %d from more than one field, "
           "%d field/actor pairs inside a field but rejected by the groups-mask filter; field 2 switched on mid-run: %s; "
           "evaluator: %ld kernel calls, %ld false returns, worst relative error %.2g, %d mismatches\n",
           checked, withForce, withZero, multi, rejected, switchedOn ? "yes" : "no", st.evals, st.falseReturns, worst, fail);
    if (withForce < 100 || withZero < 5 || multi < 5 || rejected < 100) { printf("FAIL coverage too thin\n"); fail++; }
    printf(fail ? "FAIL\n" : "PASS\n");
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), fail ? 1 : 0);
    return 0;
}
