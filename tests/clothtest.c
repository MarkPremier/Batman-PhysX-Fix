/* Test for the v0.17 cloth damping fix in the proxy PhysXLoader.dll.
 * Run as ShippingPC-BmGame.exe next to the proxy (clothtest.cmd sets that up). Cooks a small
 * cloth with PhysX 2.8.1, creates it with the game's own cloth settings, and calls
 * NxCloth::setDampingCoefficient (vtable slot 7) with good and bad values. getDampingCoefficient
 * (slot 8) shows what PhysX kept.  argument: fix | nofix = what the ini is set to. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <float.h>
#include <stdarg.h>
#define main grb_main
#include "..\grb-harness\grbtest.c"
#undef main

#define TC __fastcall
#define COOKING_281 "C:\\Program Files (x86)\\NVIDIA Corporation\\PhysX\\Engine\\v2.8.1\\PhysXCooking.dll"
typedef void *(__cdecl *PFN_NxCreate)(DWORD ver, void *alloc, void *out, const DWORD *desc, DWORD *err);
static int g_errors, g_fail;
static void TC D_report(void *t, void *e, int code, const char *msg, const char *file, int line)
{ if (strstr(msg, "setDampingCoefficient")) g_errors++; printf("  [2.8.1 report %d] %s\n", code, msg); }
static int TC D_assert(void *t, void *e, const char *msg, const char *file, int line) { printf("  [2.8.1 ASSERT] %s\n", msg); return 1; }
static void TC D_print(void *t, void *e, const char *msg) { }
static void *g_dOutVt[3] = { D_report, D_assert, D_print };
static struct { void **vt; } g_dOut = { g_dOutVt };
#define N 9

int main(int argc, char **argv)
{
    DWORD desc281[16] = { 0x10000, 0x100, 0x800, 0, 0x80000000, 0x80, 0xFFFFFFFF }, err = 0xFFFFFFFF;
    BYTE cd[0x100], d[0x140];
    static float pts[N * N][3]; static DWORD tri[(N - 1) * (N - 1) * 2][3];
    DWORD md[16]; MemStream ms = { g_msVt, 0, 0, 0, 0 };
    HMODULE proxy, ck; PFN_NxCreate nxCreate; int (__cdecl *cook)(const void *, void *);
    void *sdk, *scene, *mesh, *cloth; int i, j, k = 0, fix = argc < 2 || strcmp(argv[1], "nofix");
    static const struct { float in, out; } t[] = { { 0.25f, 0.25f }, { 0, 0 }, { 1, 1 }, { 0.4f, 0.4f }, { 3.5f, 1 }, { 0.6f, 0.6f }, { -0.5f, 0 }, { 0.7f, 0.7f }, { 1.0001f, 1 } };
    float kept = 0.5f;
    setvbuf(stdout, NULL, _IONBF, 0);
    proxy = LoadLibraryA("PhysXLoader.dll");
    nxCreate = proxy ? (PFN_NxCreate)GetProcAddress(proxy, "NxCreatePhysicsSDK") : NULL;
    if (!nxCreate) { printf("FAIL no proxy PhysXLoader.dll next to the exe\n"); return 99; }
    sdk = nxCreate(0x02080100, NULL, &g_dOut, desc281, &err);
    if (!sdk) { printf("FAIL SDK (%lu)\n", err); return 99; }
    memset(cd, 0, sizeof cd);
    F(cd, 0x08) = -30.0f; F(cd, 0x2C) = 1.0f / 60.0f; U(cd, 0x30) = 2; U(cd, 0x4C) = 0x44;
    U(cd, 0x80) = 5; U(cd, 0x84) = 4; U(cd, 0x8C) = 100;
    scene = ((void *(TC *)(void *, void *, void *))VT(sdk, 4))(sdk, 0, cd);
    ck = LoadLibraryExA(COOKING_281, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    cook = ck ? (int (__cdecl *)(const void *, void *))GetProcAddress(ck, "NxCookClothMesh") : NULL;
    if (!scene || !cook) { printf("FAIL scene %p, NxCookClothMesh %p\n", scene, (void *)cook); return 99; }
    ((int (__cdecl *)(void *, void *))GetProcAddress(ck, "NxInitCooking"))(&g_alloc, &g_dOut);
    for (j = 0; j < N; j++) for (i = 0; i < N; i++) { pts[j * N + i][0] = 0.25f * i; pts[j * N + i][1] = 0.25f * j; }
    for (j = 0; j + 1 < N; j++) for (i = 0; i + 1 < N; i++) {
        DWORD a = j * N + i; tri[k][0] = a; tri[k][1] = a + 1; tri[k++][2] = a + N;
        tri[k][0] = a + 1; tri[k][1] = a + N + 1; tri[k++][2] = a + N;
    }
    memset(md, 0, sizeof md);   /* NxClothMeshDesc = NxSimpleTriangleMesh + optional masses and flags */
    md[0] = N * N; md[1] = k; md[2] = 12; md[3] = 12; md[4] = (DWORD)(size_t)pts; md[5] = (DWORD)(size_t)tri;
    md[7] = 4; md[8] = 4;
    if (!cook(md, &ms)) { printf("FAIL cloth cooking\n"); return 99; }
    mesh = ((void *(TC *)(void *, void *, void *))VT(sdk, 21))(sdk, 0, &ms);
    printf("cloth mesh %p (%lu cooked bytes)\n", mesh, ms.size);
    if (!mesh) return 99;
    /* the game's cloth descriptor (from ArkhamPhysXFix.log), without its render buffers and GPU flags */
    memset(d, 0, sizeof d);
    P(d, 0) = mesh; F(d, 0x04) = F(d, 0x14) = F(d, 0x24) = 1; F(d, 0x30) = 5;
    F(d, 0x34) = 0.01f; F(d, 0x38) = F(d, 0x3C) = F(d, 0x40) = 1; F(d, 0x44) = F(d, 0x48) = 0.5f; F(d, 0x4C) = 1; F(d, 0x50) = 1.5f;
    F(d, 0x54) = F(d, 0x58) = 0.2f; F(d, 0x5C) = 1.5f; F(d, 0x60) = F(d, 0x64) = F(d, 0x68) = 1; U(d, 0x6C) = 5;
    F(d, 0x88) = 0.4f; F(d, 0x8C) = -1;
    F(d, 0xEC) = F(d, 0xF0) = F(d, 0xF4) = FLT_MAX; F(d, 0xF8) = F(d, 0xFC) = F(d, 0x100) = -FLT_MAX; F(d, 0x104) = 1;
    U(d, 0x108) = 0x20;
    cloth = ((void *(TC *)(void *, void *, void *))VT(scene, 131))(scene, 0, d);
    printf("cloth %p\n", cloth);
    if (!cloth) return 99;
    for (i = 0; i < (int)_countof(t); i++) {
        float got; int before = g_errors, bad = t[i].in < 0 || t[i].in > 1, wantErr = bad && !fix, ok;
        ((void (TC *)(void *, void *, float))VT(cloth, 7))(cloth, 0, t[i].in);
        got = ((float (TC *)(void *, void *))VT(cloth, 8))(cloth, 0);
        if (!bad || fix) kept = t[i].out;
        ok = fabsf(got - kept) < 1e-6f && (g_errors - before) == wantErr;
        if (!ok) g_fail++;
        printf("  %s  setDampingCoefficient(%.4f) -> PhysX keeps %.4f (expected %.4f), %d error\n", ok ? "PASS" : "FAIL", t[i].in, got, kept, g_errors - before);
    }
    {   /* NaN goes through unchanged and PhysX deals with it */
        union { DWORD u; float f; } nan = { 0x7FC00000 };
        ((void (TC *)(void *, void *, float))VT(cloth, 7))(cloth, 0, nan.f);
        printf("  info  NaN -> PhysX keeps %.4f\n", ((float (TC *)(void *, void *))VT(cloth, 8))(cloth, 0));
        ((void (TC *)(void *, void *, float))VT(cloth, 7))(cloth, 0, 1.0f);
    }
    for (i = 0; i < 60; i++) {   /* the cloth still simulates at full damping */
        ((void (TC *)(void *, void *, float))VT(scene, 140))(scene, 0, 1.0f / 60.0f);
        ((int (TC *)(void *, void *, int, int, void *))VT(scene, 142))(scene, 0, 0xFFFFFFFF, 1, NULL);
    }
    printf("stepped 60 frames at damping %.2f\n%s, fix %s\n", ((float (TC *)(void *, void *))VT(cloth, 8))(cloth, 0), g_fail ? "FAILED" : "PASSED", fix ? "on" : "off");
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), g_fail);
    return g_fail;
}
