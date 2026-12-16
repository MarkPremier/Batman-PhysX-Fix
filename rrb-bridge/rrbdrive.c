/* Test driver for the replacement RRB.dll: calls it the way APEX_RRB / Particles / Destructible
 * do (see grb-bridge\NOTES.md "RRB <-> APEX map"), next to a real PhysX 2.8.1 CPU scene whose
 * contents the bridge must mirror into GRB through the hidden event queue.
 *
 * Scene: CPU static pillar created BEFORE the RRB scene (tests whether pre-existing statics get
 * mirrored), CPU static ground created after, a CPU dynamic "pusher" box sliding at 2 m/s
 * (gravity off) through a row of GPU boxes. GPU side: Particles-style boxes (mass 0 -> from
 * density), Destructible-style convex chunks (registerConvexMesh), a kinematic RRB actor, a
 * type-2 actor, an actor created and one released while GRB is stepping.
 * usage: rrbdrive [path\to\RRB.dll] [seconds]          output: PASS/FAIL lines, exit code = fails */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdarg.h>
#include <psapi.h>
#pragma comment(lib, "psapi.lib")
#define main grb_main
#include "..\grb-harness\grbtest.c"
#undef main

#define LOADER_281 "C:\\Program Files (x86)\\NVIDIA Corporation\\PhysX\\Common\\PhysXLoader.dll"
#define TC __fastcall
typedef void *(__cdecl *PFN_NxCreate)(DWORD ver, void *alloc, void *out, const DWORD *desc, DWORD *err);
typedef void *(__cdecl *PFN_Prb)(DWORD ver, void *alloc, void *out, const DWORD *desc, int *err);
typedef void (__cdecl *PFN_PrbRelease)(void *sdk);
static void TC D_report(void *t, void *e, int code, const char *msg, const char *file, int line) { printf("  [2.8.1 report %d] %s\n", code, msg); }
static int TC D_assert(void *t, void *e, const char *msg, const char *file, int line) { printf("  [2.8.1 ASSERT] %s\n", msg); return 1; }
static void TC D_print(void *t, void *e, const char *msg) { }
static void *g_dOutVt[3] = { D_report, D_assert, D_print };
static struct { void **vt; } g_dOut = { g_dOutVt };

static int g_fails, g_checks;
static void DCheck(int ok, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    printf("  %s  ", ok ? "PASS" : "FAIL"); vprintf(fmt, ap); printf("\n");
    va_end(ap);
    g_checks++; if (!ok) g_fails++;
}

/* ---- 2.8.1 CPU scene ---- */
static void *g_cpu;
static void Actor281(ActorDesc *a, ShapeDesc **shapes, int n, BodyDesc *body, float x, float y, float z)
{
    ActorDefault(a, shapes, n, body, x, y, z);
    P(a, 0x58) = shapes; P(a, 0x5C) = shapes + n; P(a, 0x60) = shapes + n; P(a, 0x64) = NULL;
}
/* UE3-style groups masks (bits0 = own channel, bits2 = channels it collides with); the filter is
 * set up like APEX does (OR, OR, SWAP_AND; true; 0, 0): pairs collide iff A.bits0 & B.bits2 etc. */
#define CH_WORLD 1
#define CH_DEBRIS 2
#define CH_PAWN 4
#define CH_GHOST 8
static DWORD g_maskWorld[4] = { CH_WORLD, 0, CH_DEBRIS | CH_PAWN, 0 };
static DWORD g_maskPawn[4] = { CH_PAWN, 0, CH_WORLD | CH_DEBRIS | CH_GHOST, 0 };
static DWORD g_maskGhost[4] = { CH_GHOST, 0, CH_PAWN, 0 };          /* blocks the player only */
static DWORD g_maskDebris[4] = { CH_DEBRIS, 0, CH_WORLD | CH_DEBRIS | CH_PAWN, 0 };
static const DWORD *g_cpuMask = g_maskWorld;
static void *CpuBox(float x, float y, float z, float hx, float hy, float hz, BodyDesc *body)
{
    ShapeDesc s; ShapeDesc *l[1] = { &s }; ActorDesc a;
    ShapeBase(&s, 2); F(&s, 0x6C) = hx; F(&s, 0x70) = hy; F(&s, 0x74) = hz;
    memcpy(s.b + 0x58, g_cpuMask, 16);
    Actor281(&a, l, 1, body, x, y, z);
    return ((PFN_CreateActor)VT(g_cpu, 7))(g_cpu, 0, &a);
}

static void CompoundShape(ShapeDesc *shape, int index)
{
    ShapeBase(shape, 2);
    F(shape, 0x2C) = -34.0f + 2.0f * index;
    F(shape, 0x6C) = F(shape, 0x70) = F(shape, 0x74) = 0.5f;
    memcpy(shape->b + 0x58, g_maskWorld, 16);
}

static void *CpuCompound(void)
{
    ShapeDesc shapes[17], *list[17];
    ActorDesc desc;
    int i;
    for (i = 0; i < 17; i++) {
        CompoundShape(&shapes[i], i);
        list[i] = &shapes[i];
    }
    Actor281(&desc, list, 17, NULL, 0, 0.5f, 17);
    return ((PFN_CreateActor)VT(g_cpu, 7))(g_cpu, 0, &desc);
}

/* 2.8.1 meshes, cooked with the system's 2.8.1 PhysXCooking.dll as the game's are */
#define COOKING_281 "C:\\Program Files (x86)\\NVIDIA Corporation\\PhysX\\Engine\\v2.8.1\\PhysXCooking.dll"
typedef int (__cdecl *PFN_Cook281)(const void *desc, void *stream);
static void *g_sdk281, *g_floorMesh, *g_cubeMesh;
static HMODULE g_ck281;
static void *CpuMesh(int convex, float *pts, int nv, DWORD *tris, int nt)
{
    DWORD desc[13]; MemStream ms = { g_msVt, 0, 0, 0, 0 }; void *mesh = NULL;
    PFN_Cook281 cook = g_ck281 ? (PFN_Cook281)GetProcAddress(g_ck281, convex ? "NxCookConvexMesh" : "NxCookTriangleMesh") : NULL;
    memset(desc, 0, sizeof desc);
    desc[0] = nv; desc[2] = 12; desc[4] = (DWORD)(size_t)pts;
    if (convex) desc[6] = 1u << 2;   /* NX_CF_COMPUTE_CONVEX */
    else {
        desc[1] = nt; desc[3] = 12; desc[5] = (DWORD)(size_t)tris;
        desc[9] = 0xFF;              /* not a heightfield; no material indices, like most game meshes */
        *(float *)&desc[12] = 0.001f;
    }
    if (!cook || !cook(desc, &ms)) { printf("2.8.1 cooking (%s) failed\n", convex ? "convex" : "triangles"); return NULL; }
    mesh = ((void *(TC *)(void *, void *, void *))VT(g_sdk281, convex ? 18 : 8))(g_sdk281, 0, &ms);
    printf("2.8.1 %s mesh: %d verts, %lu cooked bytes -> %p\n", convex ? "convex" : "triangle", nv, ms.size, mesh);
    free(ms.buf);
    return mesh;
}
static void *CpuStaticMesh(int convex, void *mesh, float x, float y, float z)
{
    ShapeDesc s; ShapeDesc *l[1] = { &s }; ActorDesc a;
    ShapeBase(&s, convex ? 5 : 6); P(&s, 0x6C) = mesh;
    memcpy(s.b + 0x58, g_cpuMask, 16);
    Actor281(&a, l, 1, NULL, x, y, z);
    return ((PFN_CreateActor)VT(g_cpu, 7))(g_cpu, 0, &a);
}

/* ---- RRB side (layouts from NOTES.md) ---- */
static void *g_rs;   /* RrbScene */
typedef struct { BYTE b[0x48]; } RShape;   /* +00 local pose, +30 type, +34 userData, +38 box / +3C convex id */
typedef struct { BYTE b[0x44]; } RBody;    /* +00 massLocalPose, +30 mass, +34 linVel, +40 flags */
typedef struct { BYTE b[0x64]; } RActor;   /* +00 vector<shape*>, +10 pose, +40 body*, +44 density, +48 flags */
static void RShapeBox(RShape *s, float hx, float hy, float hz, void *user)
{
    memset(s, 0, sizeof *s); Mat34Identity((float *)s->b, 0, 0, 0);
    U(s, 0x30) = 2; P(s, 0x34) = user; F(s, 0x38) = hx; F(s, 0x3C) = hy; F(s, 0x40) = hz;
}
static void RShapeConvex(RShape *s, int id, void *user)
{
    memset(s, 0, sizeof *s); Mat34Identity((float *)s->b, 0, 0, 0);
    U(s, 0x30) = 5; P(s, 0x34) = user; U(s, 0x3C) = id;
}
static void *RCreate(RShape *s, float x, float y, float z, int dynamic, DWORD bodyFlags, DWORD actorFlags, float mass)
{
    RShape *list[1] = { s }; RActor a; RBody b;
    memset(&a, 0, sizeof a); memset(&b, 0, sizeof b);
    P(&a, 0x00) = list; P(&a, 0x04) = list + 1; P(&a, 0x08) = list + 1;
    Mat34Identity((float *)(a.b + 0x10), x, y, z);
    Mat34Identity((float *)b.b, 0, 0, 0);
    F(&b, 0x30) = mass; U(&b, 0x40) = bodyFlags;
    P(&a, 0x40) = dynamic ? &b : NULL;
    F(&a, 0x44) = 1.0f; U(&a, 0x48) = actorFlags; memcpy(a.b + 0x50, g_maskDebris, 16);
    return ((void *(TC *)(void *, void *, void *))VT(g_rs, 0))(g_rs, 0, &a);
}
/* ---- force fields (bridge 0.3): 2.8.1 fields in the CPU scene acting on GRB debris ----
 * Kernel with the game's custom-kernel interface (vt 2 evaluate, 3 getType = 1, 4 clone,
 * 5 update) returning a constant local force; shape descs: +0 vt (slot 2 isValid), +4 type,
 * +8 local pose, +40 dims. Field desc layout from NpScene::createForceField (2.8.1). */
typedef struct DKernel { void **vt; DWORD pad, counter; float f[3]; } DKernel;
static void *TC DK_dtor(DKernel *k, void *e, unsigned fl) { return k; }
static void TC DK_none(DKernel *k, void *e) { }
static char TC DK_eval(DKernel *k, void *e, float *f, float *t, const float *p, const float *v)
{ f[0] = k->f[0]; f[1] = k->f[1]; f[2] = k->f[2]; t[0] = t[1] = t[2] = 0; return k->counter != 0; }
static int TC DK_type(DKernel *k, void *e) { return 1; }
static DKernel *TC DK_clone(DKernel *k, void *e) { DKernel *c = (DKernel *)malloc(sizeof *c); *c = *k; return c; }
static void TC DK_arg(DKernel *k, void *e, void *x) { }
static void *g_dkVt[8] = { DK_dtor, DK_none, DK_eval, DK_type, DK_clone, DK_arg, DK_arg, DK_arg };
static int TC FsdOk(void *t, void *e) { return 1; }
static void *g_fsdOkVt[8] = { FsdOk, FsdOk, FsdOk, FsdOk, FsdOk, FsdOk, FsdOk, FsdOk };
typedef struct { BYTE b[0x60]; } DFsDesc;
static void DFsd(DFsDesc *d, int type, float d0, float d1, float d2)
{
    memset(d, 0, sizeof *d); P(d, 0) = g_fsdOkVt; U(d, 4) = type;
    Mat34Identity((float *)(d->b + 8), 0, 0, 0);
    F(d, 0x40) = d0; F(d, 0x44) = d1; F(d, 0x48) = d2;
}
static void *DField(const float *pose, int coords, int rigidType, DWORD flags, DKernel *k, DFsDesc **inc)
{
    BYTE d[0xA0];
    memset(d, 0, sizeof d);
    memcpy(d, pose, 48);
    U(d, 0x34) = coords;
    P(d, 0x38) = inc; P(d, 0x3C) = inc + 1; P(d, 0x40) = inc + 1;
    P(d, 0x6C) = k;
    U(d, 0x74) = 3; U(d, 0x78) = 3; U(d, 0x7C) = 3; U(d, 0x80) = rigidType; U(d, 0x84) = flags;
    return ((void *(TC *)(void *, void *, void *))VT(g_cpu, 14))(g_cpu, 0, d);
}
/* APEX-style debris: mass 0 (from density), the game's body flags 0x901 (no gravity) */
static void *RDensityActorFlags(RShape *s, float x, float y, float z, float density, DWORD flags);
static void *RDensityActor(RShape *s, float x, float y, float z, float density)
{
    return RDensityActorFlags(s, x, y, z, density, 0x901);
}
static void *RDensityActorFlags(RShape *s, float x, float y, float z, float density, DWORD flags)
{
    RShape *list[1] = { s }; RActor a; RBody b;
    memset(&a, 0, sizeof a); memset(&b, 0, sizeof b);
    P(&a, 0x00) = list; P(&a, 0x04) = list + 1; P(&a, 0x08) = list + 1;
    Mat34Identity((float *)(a.b + 0x10), x, y, z);
    Mat34Identity((float *)b.b, 0, 0, 0);
    U(&b, 0x40) = flags;
    P(&a, 0x40) = &b;
    F(&a, 0x44) = density; memcpy(a.b + 0x50, g_maskDebris, 16);
    return ((void *(TC *)(void *, void *, void *))VT(g_rs, 0))(g_rs, 0, &a);
}

static void *RDebris(RShape *s, float x, float y, float z, float density)
{
    RShapeBox(s, 0.1f, 0.1f, 0.1f, NULL);
    return RDensityActor(s, x, y, z, density);
}

/* One APEX frame on the bridge: APEX always passes 1/60. The bridge measures the frame time on this
 * virtual clock, so the driver's own speed doesn't matter. */
static void (__cdecl *g_setClock)(double);
static double g_clockMs = 1000.0;
static void RStep(double frameMs)
{
    g_clockMs += frameMs;
    if (g_setClock) g_setClock(g_clockMs);
    ((void (TC *)(void *, void *, float))VT(g_rs, 9))(g_rs, 0, 1.0f / 60.0f);
}

static void CheckConvexMass(void)
{
    float points[4][3] = {{2,1,-1}, {4,1,-1}, {2,2,-1}, {2,1,2}};
    DWORD meshDesc[10] = {4, 0, 12};
    const float impulse[3] = {100, 0, 0};
    float p[3], angularCpu[3], angularGpu[3], linearCpu[3], linearGpu[3], mass, invMass;
    ShapeDesc cpuShape, *shapes[] = { &cpuShape };
    BodyDesc body;
    ActorDesc desc;
    RShape gpuShape;
    void *cpuMesh = CpuMesh(1, points[0], 4, NULL, 0), *cpu, *gpu;
    int phase, k, id, step;
    typedef void (TC *AddImpulse)(void *, void *, const float *, const float *, int, int);
    typedef float (TC *GetMass)(void *, void *);
    meshDesc[4] = (DWORD)(size_t)points;
    id = ((int (TC *)(void *, void *, DWORD *, void *))VT(g_rs, 3))(g_rs, 0, meshDesc, NULL);
    if (!cpuMesh || id < 0) {
        DCheck(0, "asymmetric convex mesh cooks on both backends");
        return;
    }
    ShapeBase(&cpuShape, 5);
    P(&cpuShape, 0x6C) = cpuMesh;
    BodyDefault(&body, 0, 0, 0, 0);
    F(&body, 0x5C) = 0.01f;
    F(&body, 0x60) = 0.0f;
    U(&body, 0x6C) = 0x901;
    F(&body, 0x7C) = 0.5f;   /* APEX's CPU chunks: sleep energy 0.5 */
    Actor281(&desc, shapes, 1, &body, -35, 20, 20);
    F(&desc, 0x34) = 125.0f;
    cpu = ((PFN_CreateActor)VT(g_cpu, 7))(g_cpu, 0, &desc);
    RShapeConvex(&gpuShape, id, NULL);
    gpu = RDensityActor(&gpuShape, -35, 20, 20, 125.0f);
    if (!cpu || !gpu) {
        DCheck(0, "asymmetric density-derived convex actor created on both backends");
        return;
    }
    mass = ((GetMass)VT(cpu, 46))(cpu, 0);
    invMass = ((GetMass)VT(gpu, 14))(gpu, 0);
    DCheck(invMass > 0 && fabsf(1.0f / invMass - mass) < 0.01f,
           "asymmetric convex mass: CPU %.3f, GPU %.3f", mass, 1.0f / invMass);
    for (phase = 0; phase < 3; phase++) {
        const char *const stages[] = { "centre-of-mass impulse", "off-centre impulse", "one-second coast" };
        float error = 0;
        if (phase < 2) {
            ((float *(TC *)(void *, void *, float *))VT(cpu, 43))(cpu, 0, p);
            p[1] += (float)phase;
            ((AddImpulse)VT(cpu, 68))(cpu, 0, impulse, p, 1, 1);
            ((AddImpulse)VT(gpu, 8))(gpu, 0, impulse, p, 1, 1);
        }
        for (step = 0; step < (phase < 2 ? 1 : 60); step++) {
            ((PFN_Simulate)VT(g_cpu, 140))(g_cpu, 0, 1.0f / 60.0f);
            ((PFN_Fetch)VT(g_cpu, 142))(g_cpu, 0, 0xFFFFFFFF, 1, NULL);
            RStep(1000.0 / 60.0);
            ((void (TC *)(void *, void *))VT(g_rs, 10))(g_rs, 0);
        }
        ((float *(TC *)(void *, void *, float *))VT(cpu, 58))(cpu, 0, linearCpu);
        ((float *(TC *)(void *, void *, float *))VT(cpu, 59))(cpu, 0, angularCpu);
        ((float *(TC *)(void *, void *, float *))VT(gpu, 11))(gpu, 0, linearGpu);
        ((float *(TC *)(void *, void *, float *))VT(gpu, 12))(gpu, 0, angularGpu);
        for (k = 0; k < 3; k++) {
            error = fmaxf(error, fabsf(linearCpu[k] - linearGpu[k]));
            error = fmaxf(error, fabsf(angularCpu[k] - angularGpu[k]));
        }
        DCheck(error < 0.01f, "asymmetric convex %s matches PhysX 2.8.1 (velocity error %.5f)", stages[phase], error);
    }
    ((void (TC *)(void *, void *, void *))VT(g_cpu, 8))(g_cpu, 0, cpu);
    ((void (TC *)(void *, void *, void *))VT(g_rs, 4))(g_rs, 0, gpu);
}
/* Debris speed against the frame rate (bridge 0.4.8): a coasting box, a box in the test force field, a
 * falling box and a sleeping one, over one second of real time at each rate. Up to 62 fps the stock
 * 1/60 step per frame must be unchanged. With RRB_FIXED_STEP debris run at fps / 60 speed. */
static float PosY(void *ra);
static float PosX(void *ra);
static int (__cdecl *g_isSleeping)(void *);
static void FrameAt(double ms)
{
    ((PFN_Simulate)VT(g_cpu, 140))(g_cpu, 0, (float)(ms * 0.001));
    ((PFN_Fetch)VT(g_cpu, 142))(g_cpu, 0, 0xFFFFFFFF, 1, NULL);
    RStep(ms);
    ((void (TC *)(void *, void *))VT(g_rs, 10))(g_rs, 0);
    ((void (TC *)(void *, void *, int))VT(g_rs, 8))(g_rs, 0, 0);
}
static void CheckFrameRates(void)
{
    static const struct { const char *name; double a, b; int stock; } rate[] = {   /* frame times alternate a, b */
        { "30 fps", 1000.0 / 30, 1000.0 / 30, 1 }, { "60 fps", 1000.0 / 60, 1000.0 / 60, 1 },
        { "62 fps cap, uneven", 12.2, 20.0, 1 }, { "75 fps", 1000.0 / 75, 1000.0 / 75, 0 },
        { "120 fps", 1000.0 / 120, 1000.0 / 120, 0 }, { "144 fps, uneven", 5.0, 8.9, 0 }, { "240 fps", 1000.0 / 240, 1000.0 / 240, 0 } };
    const float v0[3] = { 3, 0, 0 };
    int r, i, k, fixed = getenv("RRB_FIXED_STEP") != NULL;
    if (getenv("RRB_CPU_TIME")) { printf("  info  frame-rate checks skipped: RRB_CPU_TIME follows the CPU scene\n"); return; }
    for (r = 0; r < (int)_countof(rate); r++) {
        RShape s[4]; void *coast, *field, *fall, *rest; float p0, p1, v[3], vf0, w0, c0, c1;
        double t = 0, simT, hitch; int frames = 0;
        for (i = 0; i < 40; i++) FrameAt(i & 1 ? rate[r].b : rate[r].a);   /* settle on this rate */
        RShapeBox(&s[2], 0.1f, 0.1f, 0.1f, NULL);
        RShapeBox(&s[3], 0.1f, 0.1f, 0.1f, NULL);
        coast = RDebris(&s[0], -30, 30, -30, 125);
        field = RDebris(&s[1], 40, 5, 1, 125);   /* field A: -2 m/s^2 along z */
        fall = RDensityActorFlags(&s[2], -25, 150, -30, 125, 0x900);
        rest = RDensityActorFlags(&s[3], -20, 0.15f, -30, 125, 0x900);
        if (!coast || !field || !fall || !rest) { DCheck(0, "frame-rate test boxes created"); return; }
        ((void (TC *)(void *, void *, const float *))VT(coast, 6))(coast, 0, v0);
        FrameAt(rate[r].a);
        p0 = PosX(coast);
        ((float *(TC *)(void *, void *, float *))VT(field, 11))(field, 0, v); vf0 = v[2];
        ((float *(TC *)(void *, void *, float *))VT(fall, 11))(fall, 0, v); w0 = v[1];
        while (t < 999.0) { double ms = frames & 1 ? rate[r].b : rate[r].a; FrameAt(ms); t += ms; frames++; }
        /* what the debris should have lived through, in seconds */
        simT = rate[r].stock || fixed ? frames / 60.0 : t * 0.001;
        p1 = PosX(coast);
        ((float *(TC *)(void *, void *, float *))VT(coast, 11))(coast, 0, v);
        {
            float d = (p1 - p0) / (float)simT, af, ag;
            ((float *(TC *)(void *, void *, float *))VT(field, 11))(field, 0, v); af = (v[2] - vf0) / (float)simT;
            ((float *(TC *)(void *, void *, float *))VT(fall, 11))(fall, 0, v); ag = (v[1] - w0) / (float)simT;
            DCheck(fabsf(d - 3) < 0.06f && (fixed || fabsf(af + 2) < 0.04f)   /* too-fast debris leave the field */ && fabsf(ag + 9.81f) < 0.3f,
                   "%s: debris live %.2f s in %.2f s: coasting %.3f (3), field %.3f (-2), falling %.2f (-9.81) per debris second",
                   rate[r].name, simT, t * 0.001, d, af, ag);
        }
        for (i = 0; i < (int)(3000.0 / (0.5 * (rate[r].a + rate[r].b))); i++) FrameAt(i & 1 ? rate[r].b : rate[r].a);
        DCheck(PosY(rest) > 0.07f && PosY(rest) < 0.11f && (!g_isSleeping || g_isSleeping(rest) == 1),
               "%s: box rests at y %.3f and sleeps", rate[r].name, PosY(rest));
        /* a 2 s hitch or pause must not throw the debris forward */
        c0 = PosX(coast); hitch = 0;
        FrameAt(2000);
        for (k = 0; k < 20; k++) { double ms = k & 1 ? rate[r].b : rate[r].a; FrameAt(ms); hitch += ms; }
        c1 = PosX(coast);
        DCheck(c1 - c0 < 3.0f * 21 / 60 + 0.05f && (rate[r].stock || fixed || c1 - c0 < 3.0f * (float)(hitch * 0.001 + 0.05)),
               "%s: a 2 s hitch moves coasting debris %.2f m over the next 21 frames", rate[r].name, c1 - c0);
        ((void (TC *)(void *, void *, void *))VT(g_rs, 4))(g_rs, 0, coast);
        ((void (TC *)(void *, void *, void *))VT(g_rs, 4))(g_rs, 0, field);
        ((void (TC *)(void *, void *, void *))VT(g_rs, 4))(g_rs, 0, fall);
        ((void (TC *)(void *, void *, void *))VT(g_rs, 4))(g_rs, 0, rest);
    }
    {   /* the same on the real clock, frames paced to 120 fps */
        RShape s; void *coast; float p0 = 0, d; double t0 = 0, next, t; int f;
        coast = RDebris(&s, -30, 30, -30, 125);
        if (!coast) { DCheck(0, "real-clock test box created"); return; }
        ((void (TC *)(void *, void *, const float *))VT(coast, 6))(coast, 0, v0);
        next = Now();
        for (f = 0; f < 280; f++) {
            while (Now() < next) ;
            next += 1000.0 / 120;
            g_setClock(-1);
            ((void (TC *)(void *, void *, float))VT(g_rs, 9))(g_rs, 0, 1.0f / 60.0f);
            if (f == 39) { t0 = Now(); p0 = PosX(coast); }
            ((void (TC *)(void *, void *))VT(g_rs, 10))(g_rs, 0);
            if (f == 39) p0 = PosX(coast);
        }
        t = (Now() - t0) * 0.001;
        d = (PosX(coast) - p0) / (float)t;
        DCheck(fabsf(d - (fixed ? 6.0f : 3.0f)) < 0.1f, "real clock, %.0f fps: debris moving at 3 m/s cover %.2f m per real second", 240 / t, d);
        ((void (TC *)(void *, void *, void *))VT(g_rs, 4))(g_rs, 0, coast);
    }
}
/* A density-derived convex chunk dropped on the CPU ground should come to rest and go to sleep
 * (zero velocity), like APEX's CPU chunks with sleep energy 0.5. Prints the frame it slept. */
static float PosY(void *ra);
static int (__cdecl *g_isSleeping)(void *);
static void CheckChunkSleep(void)
{
    float pts[8][3]; DWORD meshDesc[10] = {8, 0, 12};
    RShape shape; void *gpu; int id, step, slept = -1, k; float vmax = 0, wmax = 0;
    for (k = 0; k < 8; k++) { pts[k][0] = k & 1 ? 0.15f : -0.15f; pts[k][1] = k & 2 ? 0.1f : -0.1f; pts[k][2] = k & 4 ? 0.2f : -0.2f; }
    meshDesc[4] = (DWORD)(size_t)pts;
    id = ((int (TC *)(void *, void *, DWORD *, void *))VT(g_rs, 3))(g_rs, 0, meshDesc, NULL);
    if (id < 0) { DCheck(0, "sleep test hull registers"); return; }
    RShapeConvex(&shape, id, NULL);
    gpu = RDensityActorFlags(&shape, -30, 0.6f, -30, 125.0f, 0x900);
    if (!gpu) { DCheck(0, "sleep test chunk created"); return; }
    for (step = 0; step < 300; step++) {
        float v[3], w[3];
        ((PFN_Simulate)VT(g_cpu, 140))(g_cpu, 0, 1.0f / 60.0f);
        ((PFN_Fetch)VT(g_cpu, 142))(g_cpu, 0, 0xFFFFFFFF, 1, NULL);
        RStep(1000.0 / 60.0);
        ((void (TC *)(void *, void *))VT(g_rs, 10))(g_rs, 0);
        ((void (TC *)(void *, void *, int))VT(g_rs, 8))(g_rs, 0, 0);
        ((float *(TC *)(void *, void *, float *))VT(gpu, 11))(gpu, 0, v);
        ((float *(TC *)(void *, void *, float *))VT(gpu, 12))(gpu, 0, w);
        if (step >= 240) { vmax = fmaxf(vmax, sqrtf(v[0]*v[0]+v[1]*v[1]+v[2]*v[2])); wmax = fmaxf(wmax, sqrtf(w[0]*w[0]+w[1]*w[1]+w[2]*w[2])); }
        if (g_isSleeping && g_isSleeping(gpu) == 1) { if (slept < 0) slept = step; }
        else slept = -1;
    }
    printf("  resting chunk: y %.3f, asleep since frame %d of 300, last second max |v| %.6f |w| %.6f%s\n", PosY(gpu), slept, vmax, wmax, getenv("RRB_NOSLEEPFIX") ? " (RRB_NOSLEEPFIX)" : "");
    DCheck(PosY(gpu) > 0.05f && PosY(gpu) < 0.15f && (getenv("RRB_NOSLEEPFIX") || (slept >= 0 && slept < 200)),
           "dropped density chunk rests on the ground (y %.3f) and sleeps (frame %d)", PosY(gpu), slept);
    ((void (TC *)(void *, void *, void *))VT(g_rs, 4))(g_rs, 0, gpu);

    {   /* weightless chunks drifting just under and just over PhysX 2.8.1's cut-off with APEX's sleep
         * energy 0.5 (about 0.085/s): GPU and CPU must agree on which one sleeps */
        static float cpts[8][3]; ShapeDesc cs, *csl[] = { &cs }; BodyDesc cb; ActorDesc cd;
        static const float speeds[2] = { 0.07f, 0.10f };
        void *cmesh, *cpu; int si;
        for (k = 0; k < 8; k++) memcpy(cpts[k], pts[k], 12);
        cmesh = CpuMesh(1, cpts[0], 8, NULL, 0);
        for (si = 0; si < 2; si++) {
            float drift[3] = { 0, 0, 0 }; int cpuSlept = -1, gpuSlept = -1;
            drift[0] = getenv("DRIFT") ? (float)atof(getenv("DRIFT")) : speeds[si];
            gpu = RDensityActorFlags(&shape, -30, 10, -30, 125.0f, 0x901);
            ShapeBase(&cs, 5); P(&cs, 0x6C) = cmesh;
            BodyDefault(&cb, 0, 0, 0, 0);
            F(&cb, 0x5C) = 0.01f; F(&cb, 0x60) = 0.0f; U(&cb, 0x6C) = 0x901; F(&cb, 0x7C) = 0.5f;
            Actor281(&cd, csl, 1, &cb, -40, 10, -30);
            F(&cd, 0x34) = 125.0f;
            cpu = cmesh ? ((PFN_CreateActor)VT(g_cpu, 7))(g_cpu, 0, &cd) : NULL;
            if (!gpu || !cpu) { DCheck(0, "drifting chunks created on both backends"); return; }
            ((void (TC *)(void *, void *, const float *))VT(gpu, 6))(gpu, 0, drift);
            ((void (TC *)(void *, void *, const float *))VT(cpu, 56))(cpu, 0, drift);
            for (step = 0; step < 240; step++) {
                ((PFN_Simulate)VT(g_cpu, 140))(g_cpu, 0, 1.0f / 60.0f);
                ((PFN_Fetch)VT(g_cpu, 142))(g_cpu, 0, 0xFFFFFFFF, 1, NULL);
                RStep(1000.0 / 60.0);
                ((void (TC *)(void *, void *))VT(g_rs, 10))(g_rs, 0);
                ((void (TC *)(void *, void *, int))VT(g_rs, 8))(g_rs, 0, 0);
                if (cpuSlept < 0 && ((BYTE (TC *)(void *, void *))VT(cpu, 80))(cpu, 0)) cpuSlept = step;
                if (gpuSlept < 0 && g_isSleeping && g_isSleeping(gpu) == 1) gpuSlept = step;
            }
            printf("  drifting weightless chunk at %.3f/s: CPU 2.8.1 asleep at frame %d, GPU at frame %d of 240%s\n", drift[0],
                   cpuSlept, gpuSlept, getenv("RRB_NOSLEEPFIX") ? " (RRB_NOSLEEPFIX)" : "");
            if (!getenv("RRB_NOSLEEPFIX") && !getenv("DRIFT"))
                DCheck((cpuSlept < 0) == (gpuSlept < 0) && (cpuSlept < 0 || abs(gpuSlept - cpuSlept) <= 6) && (si == 0) == (cpuSlept >= 0),
                       "chunk drifting at %.2f/s %s like PhysX 2.8.1 with APEX's sleep energy 0.5 (CPU frame %d, GPU frame %d)",
                       drift[0], si == 0 ? "falls asleep" : "stays awake", cpuSlept, gpuSlept);
            ((void (TC *)(void *, void *, void *))VT(g_cpu, 8))(g_cpu, 0, cpu);
            ((void (TC *)(void *, void *, void *))VT(g_rs, 4))(g_rs, 0, gpu);
        }
    }
}
#define FF_NACT 8
static DKernel g_kAxis = { g_dkVt, 0, 1, { 250, 0, 0 } }, g_kRadial = { g_dkVt, 0, 1, { -500, 0, 0 } },
               g_kUp = { g_dkVt, 0, 1, { 0, 3, 0 } }, g_kNoForce = { g_dkVt, 0, 0, { 0, 0, 0 } };
static DFsDesc g_fsA, g_fsB, g_fsC, g_fsD, g_fsE, g_fsF, *g_incA[1] = { &g_fsA }, *g_incB[1] = { &g_fsB }, *g_incC[1] = { &g_fsC },
               *g_incD[1] = { &g_fsD }, *g_incE[1] = { &g_fsE }, *g_incF[1] = { &g_fsF };
/* field groups masks under the APEX filter (OR, OR, SWAP_AND; true): like the game's swirl fields
   (word 2 meets the debris' own channel) and like its other fields (nothing in common with the debris) */
static const DWORD g_fmPass[4] = { 0, 0, CH_DEBRIS, 0 }, g_fmBlock[4] = { CH_GHOST, 0, 0, 0 };
static void *g_fieldF;
static void DFieldMask(void *f, const DWORD *m)   /* NxForceField::setGroupsMask (2.8.1 slot 17) */
{
    if (f) ((void (TC *)(void *, void *, DWORD, DWORD, DWORD, DWORD))VT(f, 17))(f, 0, m[0], m[1], m[2], m[3]);
}
static RShape g_ffShape[FF_NACT];
static void *g_ffAct[FF_NACT];
static float g_ffV20[FF_NACT][3], g_ffV30[FF_NACT][3];
static const char *g_ffName[FF_NACT] = { "in the rotated cartesian box field", "in the spherical field, 2 m from its centre",
                                         "in the NX_FORCE capsule field", "in the no-interaction field", "outside every field",
                                         "in a field whose groups mask blocks debris", "in a field switched on by a groups-mask change at frame 10",
                                         "in overlapping cylindrical and cartesian fields, with a third kernel returning false" };
static int MakeFieldTest(void)
{
    float pA[12] = { 0, 0, 1,  0, 1, 0,  -1, 0, 0,  40, 5, 0 };   /* 90 deg about y: local x -> world -z */
    float pB[12], pC[12], pD[12], pE[12], pF[12], pOverlap[12];
    void *f;
    int ok = 1;
    Mat34Identity(pB, 60, 5, 0); Mat34Identity(pC, 80, 5, 0); Mat34Identity(pD, 100, 5, 0);
    Mat34Identity(pE, 120, 5, 0); Mat34Identity(pF, 140, 5, 0);
    DFsd(&g_fsA, 2, 3, 3, 3);       /* box, half extents 3 */
    DFsd(&g_fsB, 1, 4, 0, 0);       /* sphere r 4 */
    DFsd(&g_fsC, 3, 2, 4, 0);       /* capsule r 2, height 4 */
    DFsd(&g_fsD, 1, 3, 0, 0);
    DFsd(&g_fsE, 1, 3, 0, 0);
    DFsd(&g_fsF, 1, 3, 0, 0);
    ok &= (f = DField(pA, 0, 3, 0x100, &g_kAxis, g_incA)) != NULL;     /* volumetric: 250 / density 125 = 2 m/s^2 */
    DFieldMask(f, g_fmPass);
    ok &= (f = DField(pB, 1, 3, 0x1E0, &g_kRadial, g_incB)) != NULL;   /* -500 / 125 = 4 m/s^2 toward the centre */
    DFieldMask(f, g_fmPass);
    ok &= (f = DField(pC, 0, 3, 0, &g_kUp, g_incC)) != NULL;           /* NX_FORCE 3 N on a 1 kg box = 3 m/s^2 */
    DFieldMask(f, g_fmPass);
    ok &= (f = DField(pD, 0, 4, 0x1E0, &g_kAxis, g_incD)) != NULL;     /* rigid-body type 4: no interaction */
    DFieldMask(f, g_fmPass);
    ok &= (f = DField(pE, 0, 3, 0x100, &g_kAxis, g_incE)) != NULL;     /* masked off: no force */
    DFieldMask(f, g_fmBlock);
    ok &= (g_fieldF = DField(pF, 0, 3, 0x100, &g_kAxis, g_incF)) != NULL;   /* masked off, switched on at frame 10 */
    DFieldMask(g_fieldF, g_fmBlock);
    Mat34Identity(pOverlap, 160, 5, 0);
    ok &= (f = DField(pOverlap, 2, 3, 0x100, &g_kRadial, g_incC)) != NULL;
    DFieldMask(f, g_fmPass);
    ok &= (f = DField(pOverlap, 0, 3, 0, &g_kUp, g_incC)) != NULL;
    DFieldMask(f, g_fmPass);
    ok &= (f = DField(pOverlap, 2, 3, 0x100, &g_kNoForce, g_incC)) != NULL;
    DFieldMask(f, g_fmPass);
    g_ffAct[0] = RDebris(&g_ffShape[0], 40, 5, 0, 125);
    g_ffAct[1] = RDebris(&g_ffShape[1], 62, 5, 0, 125);
    g_ffAct[2] = RDebris(&g_ffShape[2], 80, 5, 0, 125);
    g_ffAct[3] = RDebris(&g_ffShape[3], 100, 5, 0, 125);
    g_ffAct[4] = RDebris(&g_ffShape[4], 50, 5, 0, 125);
    g_ffAct[5] = RDebris(&g_ffShape[5], 120, 5, 0, 125);
    g_ffAct[6] = RDebris(&g_ffShape[6], 140, 5, 0, 125);
    g_ffAct[7] = RDebris(&g_ffShape[7], 161, 5, 0, 125);
    return ok;
}
static float g_shortStepError, g_previousVz;
static const float g_shortSteps[] = { 0.0161f, 0.005f, 1.0f / 60.0f, 0.003f, 0.0016f, 1.0f / 60.0f };

static void FieldTestSample(int frame)
{
    int k;
    if (frame < (int)_countof(g_shortSteps)) {
        float v[3];
        ((float *(TC *)(void *, void *, float *))VT(g_ffAct[0], 11))(g_ffAct[0], 0, v);
        g_shortStepError = fmaxf(g_shortStepError, fabsf(v[2] - g_previousVz + 2.0f * (getenv("RRB_CPU_TIME") ? g_shortSteps[frame] : 1.0f / 60.0f)));
        g_previousVz = v[2];
    }
    if (frame == 10) DFieldMask(g_fieldF, g_fmPass);
    if (frame != 20 && frame != 30) return;
    for (k = 0; k < FF_NACT; k++)
        ((float *(TC *)(void *, void *, float *))VT(g_ffAct[k], 11))(g_ffAct[k], 0, frame == 20 ? g_ffV20[k] : g_ffV30[k]);
}
static void FieldTestCheck(void)
{
    /* velocity change over frames 20..30 (1/6 s) against the expected acceleration */
    static const float expect[FF_NACT][3] = { { 0, 0, -2 }, { -4, 0, 0 }, { 0, 3, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 2, 0, 0 }, { -4, 3, 0 } };
    int k, c;
    DCheck(g_shortStepError < 1e-4f, "field acceleration follows %s through CPU slow motion (worst velocity error %.5f)", getenv("RRB_CPU_TIME") ? "CPU timing (RRB_CPU_TIME)" : "the stock fixed 1/60 per APEX frame", g_shortStepError);
    for (k = 0; k < FF_NACT; k++) {
        float a[3], err = 0, mag = 0;
        for (c = 0; c < 3; c++) {
            a[c] = (g_ffV30[k][c] - g_ffV20[k][c]) * 6.0f;
            err = fmaxf(err, fabsf(a[c] - expect[k][c]));
            mag = fmaxf(mag, fabsf(expect[k][c]));
        }
        DCheck(err <= 0.05f * (mag > 1 ? mag : 1) && (mag > 0 || fabsf(g_ffV30[k][0]) + fabsf(g_ffV30[k][1]) + fabsf(g_ffV30[k][2]) < 1e-3f),
               "force field on GRB debris %s: acceleration (%.3f, %.3f, %.3f), expected (%.0f, %.0f, %.0f)",
               g_ffName[k], a[0], a[1], a[2], expect[k][0], expect[k][1], expect[k][2]);
    }
}

/* 40 degrees about the vertical (y) axis, written row-major: local x -> (c, 0, -s) */
#define PLANK_DEG 40.0f
static void PlankRot(float *m)
{
    float a = PLANK_DEG * 3.14159265f / 180.0f, c = cosf(a), s = sinf(a);
    m[0] = c; m[1] = 0; m[2] = s; m[3] = 0; m[4] = 1; m[5] = 0; m[6] = -s; m[7] = 0; m[8] = c;
}
/* point d along the plank's long axis from its centre (cx, 3, cz) */
static void PlankPoint(float d, float cx, float cz, float *out)
{
    float a = PLANK_DEG * 3.14159265f / 180.0f;
    out[0] = cx + d * cosf(a); out[1] = 3.0f; out[2] = cz - d * sinf(a);
}
static void *CpuPlank(float x, float z, BodyDesc *body)
{
    ShapeDesc s; ShapeDesc *l[1] = { &s }; ActorDesc a;
    ShapeBase(&s, 2); F(&s, 0x6C) = 3.0f; F(&s, 0x70) = 0.1f; F(&s, 0x74) = 0.3f;
    memcpy(s.b + 0x58, g_cpuMask, 16);
    Actor281(&a, l, 1, body, x, 2.0f, z);
    PlankRot((float *)a.b);
    return ((PFN_CreateActor)VT(g_cpu, 7))(g_cpu, 0, &a);
}
static void RPose(void *ra, float *m, int *type) { ((void *(TC *)(void *, void *, float *, int *))VT(ra, 10))(ra, 0, m, type); }
static float PosY(void *ra) { float m[12]; RPose(ra, m, NULL); return m[10]; }
static float PosX(void *ra) { float m[12]; RPose(ra, m, NULL); return m[9]; }

#define D_NBOX 25
#define D_NCHUNK 12
#define D_NROW 6
#define D_OTHER_ACTORS (18 + FF_NACT)
int main(int argc, char **argv)
{
    char dll[MAX_PATH];
    HMODULE loader, rrb;
    PFN_NxCreate nxCreate; PFN_Prb prb; PFN_PrbRelease prbRelease;
    DWORD desc281[16] = { 0x10000, 0x100, 0x800, 0, 0x80000000, 0x80, 0xFFFFFFFF }, err281 = 0xFFFFFFFF;
    DWORD prbDesc[2] = { 0x80, 0 };
    float sceneDesc[8];
    BYTE cd[0x100];
    void *sdk281, *prbSdk, *pillar, *ground, *pusher;
    void *boxes[D_NBOX], *chunks[D_NCHUNK], *row[D_NROW], *kin, *type2, *onPillar, *onPillar2, *onMesh[5], *onCube, *onGhost, *offChunk, *late = NULL, *doomed;
    float rowX0[D_NROW];
    RShape sb[D_NBOX], sc[D_NCHUNK], sr[D_NROW], sk, st, sp, sp2, sl, sd, sm[6], sg, so, spl[2], sfl;
    void *plankStatic, *plankDyn, *onPlank[2], *cpuOnPlank[2], *apexFlags;
    void *compound, *originalShape, *addedShape = NULL, *onCompound[2];
    RShape compoundBoxes[2];
    int i, frames, err = -1, convexId, offId;
    double t0, simMs = 0;
    float seconds = argc > 2 ? (float)atof(argv[2]) : 4.0f;
    setvbuf(stdout, NULL, _IONBF, 0);
    { LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_qpf = (double)f.QuadPart / 1000.0; }
    {
        char *sl;
        GetModuleFileNameA(NULL, dll, sizeof dll); sl = strrchr(dll, '\\'); if (sl) *sl = 0;
        strcat(dll, "\\RRB.dll");
        if (argc > 1 && strcmp(argv[1], "-")) strncpy(dll, argv[1], sizeof dll - 1);
    }
    if (!getenv("RRB_COOKING284")) SetEnvironmentVariableA("RRB_COOKING284", COOKING_DLL);
    if (!getenv("RRB_COOKING284")) _putenv("RRB_COOKING284=" COOKING_DLL);

    /* --- the game's CPU scene (PhysX 2.8.1 via the system loader) --- */
    loader = LoadLibraryExA(LOADER_281, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    nxCreate = loader ? (PFN_NxCreate)GetProcAddress(loader, "NxCreatePhysicsSDK") : NULL;
    if (!nxCreate) { printf("no system PhysXLoader\n"); return 99; }
    sdk281 = nxCreate(0x02080100, NULL, &g_dOut, desc281, &err281);
    if (!sdk281) { printf("2.8.1 SDK failed (%lu)\n", err281); return 99; }
    memset(cd, 0, sizeof cd);
    F(cd, 0x04) = -9.81f; F(cd, 0x2C) = 1.0f / 60.0f; U(cd, 0x30) = 2; U(cd, 0x4C) = 0x44;
    U(cd, 0x80) = 5; U(cd, 0x84) = 4; U(cd, 0x8C) = 100;
    g_cpu = ((PFN_CreateActor)VT(sdk281, 4))(sdk281, 0, cd);
    if (g_cpu && getenv("MATPROBE")) {   /* find NxScene::getMaterialFromIndex in the 2.8.1 core */
        float md[12] = { 0.37f, 0.41f, 0.23f, 0, 0, 1, 0, 0, 0, 0, 0, 0 };
        void *mat;
        ((DWORD *)md)[9] = 3; ((DWORD *)md)[10] = 1;   /* friction combine MAX, restitution combine MIN */
        mat = ((void *(TC *)(void *, void *, const float *))VT(g_cpu, 36))(g_cpu, 0, md);
        int slot; WORD idx;
        printf("createMaterial -> %p\n", mat);
        if (mat) {
            idx = ((WORD (TC *)(void *, void *))VT(mat, 1))(mat, 0);
            printf("material index %u, dynF %.3f, staticF %.3f, rest %.3f\n", idx,
                   ((float (TC *)(void *, void *))VT(mat, 6))(mat, 0), ((float (TC *)(void *, void *))VT(mat, 8))(mat, 0),
                   ((float (TC *)(void *, void *))VT(mat, 10))(mat, 0));
            for (slot = 17; slot <= 22; slot++) {
                DWORD r = 0xEEEE;
                if (slot & 1) continue;   /* getters only */
                __try { r = ((DWORD (TC *)(void *, void *))VT(mat, slot))(mat, 0); } __except (1) { r = 0xDEAD; }
                printf("material slot %d -> %lu\n", slot, r);
            }
            for (slot = 79; slot <= 80; slot++) {
                void *r = NULL;
                __try { r = ((void *(TC *)(void *, void *, DWORD))VT(g_cpu, slot))(g_cpu, 0, idx); } __except (1) { r = (void *)1; }
                printf("slot %d(idx) -> %p%s\n", slot, r, r == mat ? "  <== the material" : "");
            }
        }
    }
    printf("2.8.1 SDK %p, CPU scene %p\n", sdk281, g_cpu);
    pillar = CpuBox(3, 0.5f, 0, 0.5f, 0.5f, 0.5f, NULL);   /* exists before the RRB scene */
    g_sdk281 = sdk281;
    g_ck281 = LoadLibraryExA(COOKING_281, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);   /* the game's cooking, loaded first */
    if (g_ck281) ((int (__cdecl *)(void *, void *))GetProcAddress(g_ck281, "NxInitCooking"))(&g_alloc, &g_dOut);
    {   /* 10 x 10 m triangle-mesh floor at y = 0.5 over x 15..25 (+Y normals), and a 1 m convex cube */
        static float fp[25][3], cp[8][3]; static DWORD ft[32][3]; int R = 4, j, k = 0;
        for (j = 0; j <= R; j++) for (i = 0; i <= R; i++) { fp[j * 5 + i][0] = 15 + 10.0f * i / R; fp[j * 5 + i][1] = 0.5f; fp[j * 5 + i][2] = -5 + 10.0f * j / R; }
        for (j = 0; j < R; j++) for (i = 0; i < R; i++) {
            DWORD a = j * (R + 1) + i, b = a + 1, c = a + R + 1, d = c + 1;
            ft[k][0] = a; ft[k][1] = c; ft[k][2] = b; k++;
            ft[k][0] = b; ft[k][1] = c; ft[k][2] = d; k++;
        }
        for (i = 0; i < 8; i++) { cp[i][0] = (i & 1) ? 0.5f : -0.5f; cp[i][1] = (i & 2) ? 0.5f : -0.5f; cp[i][2] = (i & 4) ? 0.5f : -0.5f; }
        g_floorMesh = CpuMesh(0, &fp[0][0], 25, &ft[0][0], 32);
        g_cubeMesh = CpuMesh(1, &cp[0][0], 8, NULL, 0);
    }

    /* --- RRB.dll as APEX_RRB loads it --- */
    rrb = LoadLibraryExA(dll, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    prb = rrb ? (PFN_Prb)GetProcAddress(rrb, "PrbCreatePhysicsSDK") : NULL;
    g_isSleeping = rrb ? (int (__cdecl *)(void *))GetProcAddress(rrb, "RrbDebugIsSleeping") : NULL;
    g_setClock = rrb ? (void (__cdecl *)(double))GetProcAddress(rrb, "RrbDebugSetClock") : NULL;
    prbRelease = rrb ? (PFN_PrbRelease)GetProcAddress(rrb, "PrbReleasePhysicsSDK") : NULL;
    if (!prb || !prbRelease) { printf("cannot load %s (error %lu)\n", dll, GetLastError()); return 99; }
    t0 = Now();
    prbSdk = prb(0x02080100, NULL, NULL, prbDesc, &err);
    DCheck(prbSdk && err == 0, "PrbCreatePhysicsSDK -> %p, error %d (%.0f ms)", prbSdk, err, Now() - t0);
    if (!prbSdk) return 99;
    memset(sceneDesc, 0, sizeof sceneDesc);
    sceneDesc[1] = -9.81f; sceneDesc[3] = 0.25f;
    if (getenv("ZUP")) { sceneDesc[1] = 0; sceneDesc[2] = -30.0f; } sceneDesc[4] = 0.1f; sceneDesc[5] = 0.01f;
    *(DWORD *)&sceneDesc[6] = 4; sceneDesc[7] = 3.4e38f;
    g_rs = ((void *(TC *)(void *, void *, void *, void *))VT(prbSdk, 0))(prbSdk, 0, g_cpu, sceneDesc);
    DCheck(g_rs != NULL, "createScene(game scene) -> %p", g_rs);
    if (!g_rs) return 99;
    {   /* APEX_RRB setup calls */
        BYTE zero[16] = { 0 }; void *dr;
        ((void (TC *)(void *, void *, int))VT(g_rs, 18))(g_rs, 0, 0);
        ((void (TC *)(void *, void *, int, int, int))VT(g_rs, 20))(g_rs, 0, 1, 1, 6);
        ((void (TC *)(void *, void *, int))VT(g_rs, 21))(g_rs, 0, 1);
        ((void (TC *)(void *, void *, void *))VT(g_rs, 22))(g_rs, 0, zero);
        ((void (TC *)(void *, void *, void *))VT(g_rs, 23))(g_rs, 0, zero);
        dr = ((void *(TC *)(void *, void *))VT(g_rs, 16))(g_rs, 0);
        DCheck(dr != NULL, "getDebugRenderable returns a pointer (%p)", dr);
        DCheck(((void *(TC *)(void *, void *))VT(g_rs, 25))(g_rs, 0) == prbSdk, "getPhysicsSDK returns the SDK");
    }

    /* CPU actors created after registration: ground + pusher */
    ground = CpuBox(0, -0.5f, 0, 50, 0.5f, 50, NULL);
    CpuBox(3, 0.5f, -6, 0.5f, 0.5f, 0.5f, NULL);   /* pillar made after registration */
    g_cpuMask = g_maskGhost; CpuBox(-6, 1, -6, 1, 1, 1, NULL); g_cpuMask = g_maskWorld;   /* player-only blocking volume */
    DCheck(g_floorMesh && CpuStaticMesh(0, g_floorMesh, 0, 0, 0) != NULL, "CPU static triangle-mesh floor (2.8.1 cooked)");
    DCheck(g_cubeMesh && CpuStaticMesh(1, g_cubeMesh, -10, 0.5f, 0) != NULL, "CPU static convex cube (2.8.1 cooked)");
    compound = CpuCompound();
    if (!compound) return 99;
    originalShape = ((void **(TC *)(void *, void *))VT(compound, 20))(compound, 0)[16];
    for (i = 0; i < 2; i++) {
        RShapeBox(&compoundBoxes[i], 0.1f, 0.1f, 0.1f, NULL);
        onCompound[i] = RCreate(&compoundBoxes[i], -2.0f + 2.0f * i, 2.5f, 17, 1, 0, 0, 1);
    }
    {
        BodyDesc b; float v[3] = { 2.0f, 0, 0 };
        BodyDefault(&b, 50, 0.5f, 0.5f, 0.5f);
        U(&b, 0x6C) |= 1;      /* disable gravity */
        F(&b, 0x5C) = 0; F(&b, 0x60) = 0;
        g_cpuMask = g_maskPawn; pusher = CpuBox(-6, 0.6f, 5, 0.5f, 0.5f, 0.5f, &b); g_cpuMask = g_maskWorld;
        ((void (TC *)(void *, void *, const float *))VT(pusher, 56))(pusher, 0, v);
    }
    {   /* rotated planks (40 deg about y): a static one, and a CPU dynamic one (gravity off,
         * creeping at 1 cm/s so it stays awake) that GRB only sees as a kinematic proxy posed from
         * the 0x35 snapshot quaternions. A CPU box on each shows where 2.8.1 itself puts the plank. */
        BodyDesc b; float v[3] = { 0.01f, 0, 0 }, p[3];
        plankStatic = CpuPlank(0, -15, NULL);
        BodyDefault(&b, 100000, 3.0f, 0.1f, 0.3f);   /* heavy: the CPU box must not tip it */
        U(&b, 0x6C) |= 1; F(&b, 0x5C) = 0; F(&b, 0x60) = 0;
        plankDyn = CpuPlank(0, -25, &b);
        ((void (TC *)(void *, void *, const float *))VT(plankDyn, 56))(plankDyn, 0, v);
        g_cpuMask = g_maskDebris;
        BodyDefault(&b, 1, 0.1f, 0.1f, 0.1f); PlankPoint(-2.5f, 0, -15, p); cpuOnPlank[0] = CpuBox(p[0], p[1], p[2], 0.1f, 0.1f, 0.1f, &b);
        BodyDefault(&b, 1, 0.1f, 0.1f, 0.1f); PlankPoint(-2.5f, 0, -25, p); cpuOnPlank[1] = CpuBox(p[0], p[1], p[2], 0.1f, 0.1f, 0.1f, &b);
        g_cpuMask = g_maskWorld;
    }
    printf("CPU actors: pillar %p (before RRB scene), ground %p, pusher %p\n", pillar, ground, pusher);

    /* GPU actors */
    for (i = 0; i < D_NBOX; i++) {   /* Particles: mass 0 -> from density */
        RShapeBox(&sb[i], 0.1f, 0.1f, 0.1f, (void *)(size_t)(0x1000 + i));
        boxes[i] = RCreate(&sb[i], -1.0f + 0.4f * (i % 5), 1.0f + 0.3f * (i / 5), -1.0f + 0.4f * (i / 5), 1, 0, 0, 0);
    }
    {   /* Destructible: register a 0.5 m cube hull */
        float pts[8][3]; DWORD cdsc[10];
        for (i = 0; i < 8; i++) { pts[i][0] = (i & 1) ? 0.25f : -0.25f; pts[i][1] = (i & 2) ? 0.25f : -0.25f; pts[i][2] = (i & 4) ? 0.25f : -0.25f; }
        memset(cdsc, 0, sizeof cdsc);
        cdsc[0] = 8; cdsc[2] = 12; cdsc[4] = (DWORD)(size_t)pts;
        *(float *)&cdsc[7] = *(float *)&cdsc[8] = *(float *)&cdsc[9] = 1e10f;
        convexId = ((int (TC *)(void *, void *, void *, void *))VT(g_rs, 3))(g_rs, 0, cdsc, NULL);
        DCheck(convexId >= 0, "registerConvexMesh -> id %d", convexId);
        /* a Destructible-style chunk: its hull sits 2 m from the actor origin (chunks live in the
         * whole object's frame), body mass given, massLocalPose identity at the origin */
        for (i = 0; i < 8; i++) pts[i][0] += 2.0f;
        offId = ((int (TC *)(void *, void *, void *, void *))VT(g_rs, 3))(g_rs, 0, cdsc, NULL);
        RShapeConvex(&so, offId, NULL);
        offChunk = RCreate(&so, -14, 0.6f, 3, 1, 0, 0, 2.0f);
    }
    for (i = 0; i < D_NCHUNK; i++) {
        RShapeConvex(&sc[i], convexId, (void *)(size_t)(0x2000 + i));
        chunks[i] = RCreate(&sc[i], -4.0f + 0.7f * (i % 4), 0.5f + 0.2f * (i / 4), -3.0f + 0.8f * (i / 4), 1, 0, 0, 2.0f);
    }
    for (i = 0; i < D_NROW; i++) {   /* row in the pusher's path (z = 5) */
        RShapeBox(&sr[i], 0.2f, 0.2f, 0.2f, NULL);
        rowX0[i] = -2.0f + 0.5f * i;
        row[i] = RCreate(&sr[i], rowX0[i], 0.2f, 5, 1, 0, 0, 0.5f);
    }
    RShapeBox(&sk, 1, 0.1f, 1, NULL);
    kin = RCreate(&sk, 6, 1, 0, 1, 0x80, 0, 10);                 /* kinematic platform */
    RShapeBox(&st, 0.1f, 0.1f, 0.1f, NULL);
    type2 = RCreate(&st, 8, 0.5f, 0, 1, 0, 1, 1);                /* desc flags bit 0 -> getType 2 */
    RShapeBox(&sp, 0.1f, 0.1f, 0.1f, NULL);
    onPillar = RCreate(&sp, 3, 2, 0, 1, 0, 0, 1);                /* falls on the pre-existing CPU pillar */
    RShapeBox(&sp2, 0.1f, 0.1f, 0.1f, NULL);
    onPillar2 = RCreate(&sp2, 3, 2, -6, 1, 0, 0, 1);             /* falls on the CPU pillar made after */
    RShapeBox(&sg, 0.1f, 0.1f, 0.1f, NULL); onGhost = RCreate(&sg, -6, 4, -6, 1, 0, 0, 1);   /* must fall through the ghost volume */
    for (i = 0; i < 5; i++) { RShapeBox(&sm[i], 0.1f, 0.1f, 0.1f, NULL); onMesh[i] = RCreate(&sm[i], 16.5f + 1.7f * i, 1.5f, -2.0f + i, 1, 0, 0, 1); }
    RShapeBox(&sm[5], 0.1f, 0.1f, 0.1f, NULL); onCube = RCreate(&sm[5], -10, 2, 0, 1, 0, 0, 1);
    for (i = 0; i < 2; i++) {   /* GRB boxes on the far end of each rotated plank */
        float p[3]; PlankPoint(2.5f, 0, i ? -25.0f : -15.0f, p);
        RShapeBox(&spl[i], 0.1f, 0.1f, 0.1f, NULL); onPlank[i] = RCreate(&spl[i], p[0], p[1], p[2], 1, 0, 0, 1);
    }
    RShapeBox(&sfl, 0.1f, 0.1f, 0.1f, NULL);   /* the body flags APEX sends for all game debris */
    apexFlags = RCreate(&sfl, 12, 2, 8, 1, 0x901, 0, 0);
    DCheck(MakeFieldTest(), "2.8.1 force fields created in the CPU scene (cartesian box, spherical, NX_FORCE capsule, no-interaction, two masked off)");
    RShapeBox(&sd, 0.1f, 0.1f, 0.1f, NULL);
    doomed = RCreate(&sd, 9, 1, 0, 1, 0, 0, 1);
    DCheck(boxes[D_NBOX - 1] && chunks[D_NCHUNK - 1] && row[D_NROW - 1] && kin && type2 && onPillar && doomed, "all RRB actors created");
    DCheck(((int (TC *)(void *, void *))VT(g_rs, 11))(g_rs, 0) == D_NBOX + D_NCHUNK + D_NROW + D_OTHER_ACTORS, "getNbActors = %d",
          ((int (TC *)(void *, void *))VT(g_rs, 11))(g_rs, 0));

    /* --- frames, in APEX's order --- */
    frames = (int)(seconds * 60);
    for (i = 0; i < frames; i++) {
        float bounds[6] = { -100, -100, -100, 100, 100, 100 };
        int checkTiming = i < (int)_countof(g_shortSteps);
        double ts;
        ((void (TC *)(void *, void *, const float *))VT(g_rs, 24))(g_rs, 0, bounds);
        if (i == 1) {
            ShapeDesc added;
            CompoundShape(&added, 17);
            addedShape = ((void *(TC *)(void *, void *, const void *))VT(compound, 17))(compound, 0, &added);
        }
        if (i == 100) {
            typedef void (TC *ReleaseShape)(void *, void *, void *);
            ReleaseShape release = (ReleaseShape)VT(compound, 18);
            DCheck(addedShape && PosY(onCompound[0]) > 1.05f && PosY(onCompound[1]) > 1.05f,
                   "GPU boxes land on the 17th and 18th shapes of the CPU compound");
            release(compound, 0, originalShape);
            if (addedShape) release(compound, 0, addedShape);
        }
        if (i == 30) {   /* kinematic platform: move it up 0.5 m */
            float m[12]; Mat34Identity(m, 6, 1.5f, 0);
            ((void (TC *)(void *, void *, const float *))VT(kin, 5))(kin, 0, m);
        }
        ts = Now();
        if (checkTiming && i != 2) {
            ((PFN_Simulate)VT(g_cpu, 140))(g_cpu, 0, g_shortSteps[i]);
            ((PFN_Fetch)VT(g_cpu, 142))(g_cpu, 0, 0xFFFFFFFF, 1, NULL);
        }
        RStep(1000.0 / 60.0);
        {   /* APEX_Destructible's tick while GRB steps: read each chunk's velocity, write it back
             * (its speed clamp), and read the pose. Also the box debris. */
            int k; float v[3], m[12];
            for (k = 0; k < D_NCHUNK; k++) {
                ((float *(TC *)(void *, void *, float *))VT(chunks[k], 11))(chunks[k], 0, v);
                ((void (TC *)(void *, void *, const float *))VT(chunks[k], 6))(chunks[k], 0, v);
                RPose(chunks[k], m, NULL);
            }
            for (k = 0; k < D_NBOX; k++) RPose(boxes[k], m, NULL);
        }
        if (i == 10) {   /* while GRB is stepping: create one, release one */
            RShapeBox(&sl, 0.1f, 0.1f, 0.1f, NULL);
            late = RCreate(&sl, 10, 1, 0, 1, 0, 0, 1);
            ((void (TC *)(void *, void *, void *))VT(g_rs, 4))(g_rs, 0, doomed);
            doomed = NULL;
        }
        if (!checkTiming) {
            ((PFN_Simulate)VT(g_cpu, 140))(g_cpu, 0, 1.0f / 60.0f);
            ((PFN_Fetch)VT(g_cpu, 142))(g_cpu, 0, 0xFFFFFFFF, 1, NULL);
        }
        ((void (TC *)(void *, void *))VT(g_rs, 10))(g_rs, 0);
        simMs += Now() - ts;
        ((void (TC *)(void *, void *, int))VT(g_rs, 8))(g_rs, 0, 0);
        FieldTestSample(i);
    }
    printf("%d frames, %.2f ms per frame (GPU simulate + CPU step + fetch)\n", frames, simMs / frames);

    if (getenv("ZUP")) {
        float m[12]; RPose(boxes[0], m, NULL);
        printf("ZUP: box 0 now at (%.2f, %.2f, %.2f), started (-1, 1, -1); free fall would give z = %.1f\n",
               m[9], m[10], m[11], -1 - 0.5f * 30 * seconds * seconds);
    }
    /* --- checks --- */
    {
        int rest = 0, restC = 0, pushed = 0; float y;
        for (i = 0; i < D_NBOX; i++) { y = PosY(boxes[i]); if (y > 0.07f && y < 0.11f) rest++; }
        DCheck(rest == D_NBOX, "%d of %d Particles boxes resting on the mirrored CPU ground", rest, D_NBOX);
        printf("  (box y:"); for (i = 0; i < D_NBOX; i++) printf(" %.3f", PosY(boxes[i])); printf(")\n");
        printf("  (chunk y:"); for (i = 0; i < D_NCHUNK; i++) printf(" %.3f", PosY(chunks[i])); printf(")\n");
        for (i = 0; i < D_NCHUNK; i++) { y = PosY(chunks[i]); if (y > 0.22f && y < 0.26f) restC++; }
        DCheck(restC == D_NCHUNK, "%d of %d convex chunks resting on the ground (y of first: %.3f)", restC, D_NCHUNK, PosY(chunks[0]));
        {
            int onM = 0;
            for (i = 0; i < 5; i++) { y = PosY(onMesh[i]); if (y > 0.57f && y < 0.61f) onM++; }
            DCheck(onM == 5, "%d of 5 boxes resting on the CPU triangle-mesh floor at 0.5 m (y of first: %.3f)", onM, PosY(onMesh[0]));
            y = PosY(onCube);
            DCheck(y > 1.05f && y < 1.11f, "box resting on the CPU static convex cube: y = %.3f", y);
        }
        y = PosY(onGhost);
        DCheck(y > 0.07f && y < 0.11f, "box fell through a player-only CPU volume (groups-mask filtering) to the ground: y = %.3f", y);
        DCheck(PosY(onCompound[0]) < 0.11f && PosY(onCompound[1]) < 0.11f,
               "both GPU boxes fall after the CPU removes their compound shapes: y = %.3f, %.3f",
               PosY(onCompound[0]), PosY(onCompound[1]));
        {
            float m[12]; RPose(offChunk, m, NULL);
            DCheck(fabsf(m[10] - 0.23f) < 0.02f && m[0] > 0.99f && m[4] > 0.99f,
                   "off-centre hull chunk lands flat: y %.3f, x %.2f (start -14), rotation diag %.3f %.3f %.3f", m[10], m[9], m[0], m[4], m[8]);
        }
        y = PosY(onPillar2);
        DCheck(y > 1.05f && y < 1.11f, "box dropped on a CPU pillar created after the RRB scene rests on it: y = %.3f", y);
        y = PosY(onPillar);
        printf("  info  box dropped on the pillar created BEFORE the RRB scene: y = %.3f (%s; original RRB has the same limit)\n", y,
              y > 0.9f ? "pillar mirrored" : "not mirrored");
        for (i = 0; i < D_NROW; i++) if (PosX(row[i]) > rowX0[i] + 0.5f) pushed++;
        DCheck(pushed >= D_NROW / 2, "%d of %d row boxes pushed in +x by the CPU pusher (kinematic proxy)", pushed, D_NROW);
        {
            float m[12]; ((void *(TC *)(void *, void *, float *))VT(pusher, 9))(pusher, 0, m);
            printf("  (CPU pusher now at x = %.2f; row box x:", m[9]);
            for (i = 0; i < D_NROW; i++) printf(" %.2f", PosX(row[i]));
            printf(")\n");
        }
        y = PosY(apexFlags);
        DCheck(fabsf(y - 2.0f) < 0.01f, "box with the game's debris body flags 0x901 (no gravity) stays where it was created, like PhysX on the CPU: y = %.3f", y);
        FieldTestCheck();
        {   /* rotated planks */
            float cm[12];
            ((void *(TC *)(void *, void *, float *))VT(plankDyn, 9))(plankDyn, 0, cm);
            printf("  info  dynamic plank now: pos (%.2f, %.2f, %.2f), rows (%.2f %.2f %.2f) (%.2f %.2f %.2f) (%.2f %.2f %.2f)\n",
                   cm[9], cm[10], cm[11], cm[0], cm[1], cm[2], cm[3], cm[4], cm[5], cm[6], cm[7], cm[8]);
            RPose(onPlank[1], cm, NULL);
            printf("  info  GRB box over the dynamic plank: (%.2f, %.2f, %.2f)\n", cm[9], cm[10], cm[11]);
            for (i = 0; i < 2; i++) {
                ((void *(TC *)(void *, void *, float *))VT(cpuOnPlank[i], 9))(cpuOnPlank[i], 0, cm);
                printf("  info  CPU box on the %s plank (2.8.1's own answer): y = %.3f\n", i ? "dynamic" : "static", cm[10]);
                y = PosY(onPlank[i]);
                DCheck(y > 2.1f && y < 2.3f && cm[10] > 2.1f, "GRB box on the rotated %s CPU plank%s: y = %.3f",
                      i ? "dynamic" : "static", i ? " (kinematic proxy, 0x35 quaternions)" : "", y);
            }
        }
        y = PosY(kin);
        DCheck(fabsf(y - 1.5f) < 0.01f, "kinematic RRB platform moved by setGlobalPose: y = %.3f", y);
    }
    {
        int t; float m[12], g[12], v[3];
        RPose(type2, m, &t);   DCheck(t == 2, "getType of a desc-flag-1 actor = %d (2)", t);
        RPose(boxes[0], m, &t); DCheck(t == 1, "getType of a dynamic actor = %d (1)", t);
        DCheck(((float (TC *)(void *, void *))VT(kin, 14))(kin, 0) == 0.0f, "getInvMass of the kinematic = 0");
        DCheck(((float (TC *)(void *, void *))VT(chunks[0], 14))(chunks[0], 0) > 0.49f, "getInvMass of a 2 kg chunk = %.3f",
              ((float (TC *)(void *, void *))VT(chunks[0], 14))(chunks[0], 0));
        DCheck(late && PosY(late) < 0.3f, "actor created while GRB was stepping landed: y = %.3f", late ? PosY(late) : -1);
        DCheck(((int (TC *)(void *, void *))VT(g_rs, 11))(g_rs, 0) == D_NBOX + D_NCHUNK + D_NROW + D_OTHER_ACTORS, "getNbActors after create/release while stepping = %d",
              ((int (TC *)(void *, void *))VT(g_rs, 11))(g_rs, 0));
        {   /* Destructible's direct field reads on the shape */
            BYTE **sh = ((BYTE **(TC *)(void *, void *))VT(chunks[3], 2))(chunks[3], 0);
            int n = ((int (TC *)(void *, void *))VT(chunks[3], 1))(chunks[3], 0);
            DCheck(n == 1 && sh && *(void **)(sh[0] + 8) == chunks[3] && *(void **)(sh[0] + 0x44) == (void *)0x2003,
                  "shape +08 = owner actor, +44 = userData (%d shape)", n);
            ((void *(TC *)(void *, void *, float *, int))VT(sh[0], 1))(sh[0], 0, g, 0);
            RPose(chunks[3], m, NULL);
            DCheck(fabsf(g[9] - m[9]) < 1e-4f && fabsf(g[10] - m[10]) < 1e-4f, "shape getGlobalPose = actor pose (identity local)");
        }
        {   /* velocity / impulse on a resting box */
            float imp[3] = { 0, 3.0f, 0 }, at[12];
            RPose(boxes[12], at, NULL);
            if (getenv("IMPMODE")) { imp[1] = (float)atof(getenv("IMPSCALE") ? getenv("IMPSCALE") : "3"); }
            ((void (TC *)(void *, void *, const float *, const float *, int, int))VT(boxes[12], 8))(boxes[12], 0, imp, at + 9,
                getenv("IMPMODE") ? atoi(getenv("IMPMODE")) : 2, 1);
            RStep(1000.0 / 60.0);
            ((void (TC *)(void *, void *))VT(g_rs, 10))(g_rs, 0);
            ((float *(TC *)(void *, void *, float *))VT(boxes[12], 11))(boxes[12], 0, v);
            DCheck(v[1] > 2.0f, "addForceAtPos(velocity change 3 m/s up) -> vy = %.2f", v[1]);
        }
    }

    {   /* GRB idle while the CPU scene keeps stepping and APEX keeps calling interop (menus,
         * loading, "disable GRB"). Bridge 0.2.0 queued a GRB move per kinematic proxy per call;
         * GRB only drains that buffer when it steps, so it grew until a 1 GB allocation failed. */
        PROCESS_MEMORY_COUNTERS_EX pm0, pm1; int k, idle = getenv("IDLESTEPS") ? atoi(getenv("IDLESTEPS")) : 40000;
        double t1 = Now();
        GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pm0, sizeof pm0);
        for (k = 0; k < idle; k++) {
            ((PFN_Simulate)VT(g_cpu, 140))(g_cpu, 0, 1e-4f);
            ((PFN_Fetch)VT(g_cpu, 142))(g_cpu, 0, 0xFFFFFFFF, 1, NULL);
            ((void (TC *)(void *, void *, int))VT(g_rs, 8))(g_rs, 0, 0);
        }
        GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pm1, sizeof pm1);
        DCheck(pm1.PrivateUsage < pm0.PrivateUsage + 8 * 1048576, "%d CPU steps + interop with GRB idle: private memory %+.1f MB (%.0f ms)",
              idle, ((double)pm1.PrivateUsage - (double)pm0.PrivateUsage) / 1048576.0, Now() - t1);
        RStep(1000.0 / 60.0);
        ((void (TC *)(void *, void *))VT(g_rs, 10))(g_rs, 0);
        ((void (TC *)(void *, void *, int))VT(g_rs, 8))(g_rs, 0, 0);
        printf("  GRB stepped again after the idle stretch\n");
    }

    CheckConvexMass();
    CheckChunkSleep();
    if (g_setClock) CheckFrameRates();

    /* --- teardown --- */
    for (i = 0; i < D_NBOX; i++) ((void (TC *)(void *, void *, void *))VT(g_rs, 4))(g_rs, 0, boxes[i]);
    DCheck(((int (TC *)(void *, void *))VT(g_rs, 11))(g_rs, 0) == D_NCHUNK + D_NROW + D_OTHER_ACTORS, "releaseActor x %d -> %d left", D_NBOX,
          ((int (TC *)(void *, void *))VT(g_rs, 11))(g_rs, 0));
    ((void (TC *)(void *, void *, void *))VT(prbSdk, 7))(prbSdk, 0, g_rs);
    prbRelease(prbSdk);
    printf("\n%d checks, %d failed. Bridge log: RRB-bridge.log next to %s\n", g_checks, g_fails, dll);
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), g_fails);
    return g_fails;
}
