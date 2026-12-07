/* Test for the v0.14 debris / force-field log in the proxy PhysXLoader.dll.
 * Run as ShippingPC-BmGame.exe (the proxy only hooks the game) from a folder that holds the proxy
 * PhysXLoader.dll and an ArkhamPhysXFix.ini with [Diagnostics] DebrisLog=1 - debristest.cmd sets
 * that up. Builds a CPU scene like the game's (Z up, gravity -30): a ground box, 10 APEX-style
 * debris boxes with the no-gravity body flag (0x901) thrown sideways and up, 10 with 0x900 that
 * fall, one ordinary dynamic box; steps 2 s, releases an actor and then the scene, and prints
 * the counts the test script checks in ArkhamPhysXFix.log. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdarg.h>
#define main grb_main
#include "..\grb-harness\grbtest.c"
#undef main

#define TC __fastcall
typedef void *(__cdecl *PFN_NxCreate)(DWORD ver, void *alloc, void *out, const DWORD *desc, DWORD *err);
static void TC D_report(void *t, void *e, int code, const char *msg, const char *file, int line) { printf("  [2.8.1 report %d] %s\n", code, msg); }
static int TC D_assert(void *t, void *e, const char *msg, const char *file, int line) { printf("  [2.8.1 ASSERT] %s\n", msg); return 1; }
static void TC D_print(void *t, void *e, const char *msg) { }
static void *g_dOutVt[3] = { D_report, D_assert, D_print };
static struct { void **vt; } g_dOut = { g_dOutVt };
static void *g_cpu;
static const DWORD g_maskDebris[4] = { 0x02000000, 0, 0x02482065, 0 };
static const DWORD g_maskWorld[4] = { 1, 0, 0, 0 };

static void *Box(float x, float y, float z, float h, float hz, const DWORD *mask, DWORD bodyFlags, const float *vel)
{
    ShapeDesc s; ShapeDesc *l[1] = { &s }; ActorDesc a; BodyDesc b;
    ShapeBase(&s, 2); F(&s, 0x6C) = h; F(&s, 0x70) = h; F(&s, 0x74) = hz;
    memcpy(s.b + 0x58, mask, 16);
    if (bodyFlags) {
        BodyDefault(&b, 1, h, h, hz);
        U(&b, 0x6C) = bodyFlags;
        F(&b, 0x5C) = 0;   /* no linear damping: coasting stays coasting */
        if (vel) { F(&b, 0x40) = vel[0]; F(&b, 0x44) = vel[1]; F(&b, 0x48) = vel[2]; }
    }
    ActorDefault(&a, l, 1, bodyFlags ? &b : NULL, x, y, z);
    P(&a, 0x58) = l; P(&a, 0x5C) = l + 1; P(&a, 0x60) = l + 1; P(&a, 0x64) = NULL;
    return ((void *(TC *)(void *, void *, void *))VT(g_cpu, 7))(g_cpu, 0, &a);
}

int main(int argc, char **argv)
{
    DWORD desc281[16] = { 0x10000, 0x100, 0x800, 0, 0x80000000, 0x80, 0xFFFFFFFF }, err = 0xFFFFFFFF;
    BYTE cd[0x100];
    HMODULE proxy;
    PFN_NxCreate nxCreate;
    void *sdk, *noGrav[10], *grav[10], *other;
    int i, nScenes0, nScenes1;
    float up[3] = { 2.0f, 1.0f, 4.0f };
    setvbuf(stdout, NULL, _IONBF, 0);
    proxy = LoadLibraryA("PhysXLoader.dll");   /* the proxy next to this exe */
    nxCreate = proxy ? (PFN_NxCreate)GetProcAddress(proxy, "NxCreatePhysicsSDK") : NULL;
    if (!nxCreate) { printf("FAIL no proxy PhysXLoader.dll next to the exe\n"); return 99; }
    sdk = nxCreate(0x02080100, NULL, &g_dOut, desc281, &err);
    if (!sdk) { printf("FAIL SDK (%lu)\n", err); return 99; }
    memset(cd, 0, sizeof cd);
    F(cd, 0x08) = -30.0f; F(cd, 0x2C) = 1.0f / 60.0f; U(cd, 0x30) = 2; U(cd, 0x4C) = 0x44;
    U(cd, 0x80) = 5; U(cd, 0x84) = 4; U(cd, 0x8C) = 100;
    g_cpu = ((void *(TC *)(void *, void *, void *))VT(sdk, 4))(sdk, 0, cd);
    nScenes0 = ((int (TC *)(void *, void *))VT(sdk, 6))(sdk, 0);
    printf("SDK %p, scene %p, scenes %d\n", sdk, g_cpu, nScenes0);
    if (!g_cpu) return 99;
    Box(0, 0, -0.5f, 100, 0.5f, g_maskWorld, 0, NULL);
    for (i = 0; i < 10; i++) noGrav[i] = Box(-20.0f + 3 * i, 0, 10, 0.2f, 0.2f, g_maskDebris, 0x901, up);
    for (i = 0; i < 10; i++) grav[i] = Box(-20.0f + 3 * i, 10, 30, 0.2f, 0.2f, g_maskDebris, 0x900, NULL);
    other = Box(0, -10, 5, 0.5f, 0.5f, g_maskWorld, 0x900, NULL);
    for (i = 0; i < 150; i++) {
        ((void (TC *)(void *, void *, float))VT(g_cpu, 140))(g_cpu, 0, 1.0f / 60.0f);
        ((int (TC *)(void *, void *, int, int, void *))VT(g_cpu, 142))(g_cpu, 0, 0xFFFFFFFF, 1, NULL);
        {   /* v0.15: an addForce and addTorque per frame on debris box 1 (counted by caller in the log) */
            float fz[3] = { 0, 0, 2.0f };
            ((void (TC *)(void *, void *, const float *, int, int))VT(noGrav[1], 72))(noGrav[1], 0, fz, 0, 1);
            ((void (TC *)(void *, void *, const float *, int, int))VT(noGrav[1], 74))(noGrav[1], 0, fz, 0, 1);
        }
        if (i == 60) ((void (TC *)(void *, void *, void *))VT(g_cpu, 8))(g_cpu, 0, noGrav[0]);   /* releaseActor */
        Sleep(10);   /* 150 frames take > 1 s of wall time, so the 1 s window lines appear */
    }
    {
        float m[12];
        ((void *(TC *)(void *, void *, float *))VT(noGrav[5], 9))(noGrav[5], 0, m);
        printf("no-gravity box 5 at z = %.2f (started 10, coasting up at 4/s)\n", m[11]);
        ((void *(TC *)(void *, void *, float *))VT(grav[5], 9))(grav[5], 0, m);
        printf("gravity box 5 at z = %.2f (started 30, falls)\n", m[11]);
    }
    ((void (TC *)(void *, void *, void *))VT(sdk, 5))(sdk, 0, g_cpu);   /* releaseScene */
    nScenes1 = ((int (TC *)(void *, void *))VT(sdk, 6))(sdk, 0);
    printf("scenes after releaseScene: %d (was %d)\n", nScenes1, nScenes0);
    (void)other;
    printf("done\n");
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), nScenes1 == nScenes0 - 1 ? 0 : 1);
    return 0;
}
