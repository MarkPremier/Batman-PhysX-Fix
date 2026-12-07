/* GRB harness, stage D (next milestone step 1): can the game's PhysX 2.8.1 core and the
 * 2.8.4 core + GRB_1 live in one process?
 *
 * Order as it would be in the game with a bridge: first the 2.8.1 SDK is created through
 * NVIDIA's system PhysXLoader (exactly like the game: version 02080100, the game's own
 * NxPhysicsSDKDesc words from ArkhamPhysXFix.log), a 2.8.1 software scene with falling boxes
 * starts stepping at 60 Hz on its own thread (Batman steps PhysX off the game thread too),
 * then grbtest.c runs unchanged: it loads the 2.8.4 core by path, GRB_1, and steps its GPU
 * scene. At the end the 2.8.1 boxes must have landed and both sides must report no errors.
 *
 * grbtest.c is included as-is. Two module names exist twice in this process
 * (PhysXCore.dll 2.8.1 and 2.8.4), so its GetModuleHandleA("PhysXCore.dll") is redirected to
 * the 2.8.4 core it loaded itself.
 *
 * usage: dualtest <grbtest arguments>   e.g. dualtest debris 3000 600 0.5 0.005
 *   env DUAL281=0 skips the 2.8.1 side (baseline), DUAL281BOXES=n (default 200) */
#include <windows.h>
#include <psapi.h>
#include <stdio.h>
#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "winmm.lib")
#include <mmsystem.h>

static HMODULE DualGetModuleHandleA(const char *name);
static BOOL DualTerminate(HANDLE h, UINT code);
#define GetModuleHandleA DualGetModuleHandleA
#define TerminateProcess DualTerminate
#define main grb_main
#include "grbtest.c"
#undef main
#undef GetModuleHandleA
#undef TerminateProcess

/* ---- module lookup: PhysXCore.dll -> the 2.8.4 core (the one not in Engine\v2.8.1) ---- */
static HMODULE g_core281, g_core284;
static HMODULE FindCore284(void)
{
    HMODULE mods[512];
    DWORD need, i;
    char path[MAX_PATH];
    if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &need))
        return NULL;
    for (i = 0; i < need / sizeof(HMODULE) && i < 512; i++) {
        char *s;
        GetModuleFileNameA(mods[i], path, sizeof path);
        s = strrchr(path, '\\');
        if (s && !_stricmp(s + 1, "PhysXCore.dll") && !strstr(path, "\\v2.8.1\\"))
            return mods[i];
    }
    return NULL;
}
static HMODULE DualGetModuleHandleA(const char *name)
{
    if (name && !_stricmp(name, "PhysXCore.dll")) {
        if (!g_core284)
            g_core284 = FindCore284();
        return g_core284;
    }
    return GetModuleHandleA(name);
}

/* ---- the 2.8.1 side ---- */
#define LOADER_281 "C:\\Program Files (x86)\\NVIDIA Corporation\\PhysX\\Common\\PhysXLoader.dll"
typedef void *(__cdecl *PFN_NxCreate)(DWORD ver, void *alloc, void *out, const DWORD *desc, DWORD *err);
static void *g_sdk281, *g_scene281, *g_box281[1024];
static int g_nBox281;
static volatile LONG g_stop281, g_steps281, g_fail281;
static double g_max281, g_sum281, g_gapMax281, g_first281, g_last281;
static LONG g_gapsBig281;
static HANDLE g_thr281;
static void Stack281(void);

static LONG g_err281;
static void __fastcall O281_report(void *t, void *e, int code, const char *msg, const char *file, int line)
{
    InterlockedIncrement(&g_err281);
    if (g_err281 <= 20) printf("  [2.8.1 report %d] %s\n", code, msg);
}
static int __fastcall O281_assert(void *t, void *e, const char *msg, const char *file, int line)
{
    InterlockedIncrement(&g_err281);
    printf("  [2.8.1 ASSERT] %s (%s:%d)\n", msg, file, line);
    return 1; /* NX_AR_IGNORE */
}
static void __fastcall O281_print(void *t, void *e, const char *msg) { }
static void *g_out281Vt[3] = { O281_report, O281_assert, O281_print };
static struct { void **vt; } g_out281 = { g_out281Vt };

static DWORD WINAPI Step281(void *arg)
{
    (void)arg;
    while (!g_stop281) {
        double t0 = Now(), dt;
        if (g_last281 > 0) {
            double gap = t0 - g_last281;
            if (gap > g_gapMax281) g_gapMax281 = gap;
            if (gap > 50) { g_gapsBig281++; if (g_gapsBig281 <= 10) printf("  [2.8.1] %.0f ms gap before step %ld (at t=%.1f s)\n", gap, g_steps281, (t0 - g_first281) / 1000); }
        } else g_first281 = t0;
        g_last281 = t0;
        ((PFN_Simulate)VT(g_scene281, 140))(g_scene281, 0, 1.0f / 60.0f);
        if (!((PFN_Fetch)VT(g_scene281, 142))(g_scene281, 0, 0xFFFFFFFF, 1, NULL))
            InterlockedIncrement(&g_fail281);
        dt = Now() - t0;
        g_sum281 += dt;
        if (dt > g_max281) g_max281 = dt;
        InterlockedIncrement(&g_steps281);
        {
            double w = 16.0 - (Now() - t0);
            if (!(w > 0)) w = 0;
            if (w > 16) { printf("  [2.8.1] odd timing: dt %.3f, wait %.3f, t0 %.3f, now %.3f\n", dt, w, t0, Now()); w = 16; }
            Sleep((DWORD)w);
        }
    }
    return 0;
}

/* 2.8.1 NxActorDesc: same as 2.8.4 up to +54 (type), but the shapes NxArray starts 4 bytes
 * earlier: first +58, last +5C, end +60 (PhysXCore 2.8.1 createActor, core+161d1f) */
static void ActorDefault281(ActorDesc *a, ShapeDesc **shapes, int nShapes, BodyDesc *body, float x, float y, float z)
{
    ActorDefault(a, shapes, nShapes, body, x, y, z);
    P(a, 0x58) = shapes;
    P(a, 0x5C) = shapes + nShapes;
    P(a, 0x60) = shapes + nShapes;
    P(a, 0x64) = NULL;
}

static int Setup281(void)
{
    HMODULE loader = LoadLibraryExA(LOADER_281, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    PFN_NxCreate create = loader ? (PFN_NxCreate)GetProcAddress(loader, "NxCreatePhysicsSDK") : NULL;
    /* the game's NxPhysicsSDKDesc (first 7 words; the rest is uninitialised stack in the game) */
    DWORD desc[16] = { 0x10000, 0x100, 0x800, 0, 0x80000000, 0x80, 0xFFFFFFFF };
    DWORD err = 0xFFFFFFFF;
    BYTE cd[0x100];
    int i, n = getenv("DUAL281BOXES") ? atoi(getenv("DUAL281BOXES")) : 200;
    char path[MAX_PATH];
    if (!create) { printf("2.8.1: system PhysXLoader not loadable (%lu)\n", GetLastError()); return 0; }
    g_sdk281 = create(0x02080100, NULL, &g_out281, desc, &err);
    g_core281 = GetModuleHandleA("PhysXCore.dll");
    if (g_core281) GetModuleFileNameA(g_core281, path, sizeof path); else strcpy(path, "?");
    printf("2.8.1 SDK -> %p (error %lu), core %s\n", g_sdk281, err, path);
    if (!g_sdk281) return 0;
    /* NxSceneDesc as the game's (simType 0 SW, maxIter 2, fixed timestep), plus the defaults
     * PhysX's checkValid wants. createScene = SDK vtable slot 4 (proxy VT_SDK_CREATESCENE). */
    memset(cd, 0, sizeof cd);
    F(cd, 0x04) = -9.81f; F(cd, 0x2C) = 1.0f / 60.0f; U(cd, 0x30) = 2; U(cd, 0x34) = 0;
    U(cd, 0x4C) = 0x44;   /* the game's scene flags */
    U(cd, 0x80) = 5; U(cd, 0x84) = 4; U(cd, 0x8C) = 100;
    g_scene281 = ((PFN_CreateActor)VT(g_sdk281, 4))(g_sdk281, 0, cd);
    printf("2.8.1 createScene -> %p\n", g_scene281);
    if (!g_scene281) return 0;
    {
        ShapeDesc s; ShapeDesc *l[1] = { &s }; ActorDesc a;
        ShapeBase(&s, 2); F(&s, 0x6C) = 50; F(&s, 0x70) = 0.5f; F(&s, 0x74) = 50;
        ActorDefault281(&a, l, 1, NULL, 0, -0.5f, 0);
        if (!((PFN_CreateActor)VT(g_scene281, 7))(g_scene281, 0, &a)) { printf("2.8.1 ground -> NULL\n"); return 0; }
    }
    if (n > 1024) n = 1024;
    for (i = 0; i < n; i++) {
        ShapeDesc s; ShapeDesc *l[1] = { &s }; ActorDesc a; BodyDesc b;
        ShapeBase(&s, 2); F(&s, 0x6C) = F(&s, 0x70) = F(&s, 0x74) = 0.25f;
        BodyDefault(&b, 1.0f, 0.25f, 0.25f, 0.25f);
        ActorDefault281(&a, l, 1, &b, (float)(i % 20) - 10.0f, 2.0f + (float)(i / 20) * 0.6f, 20.0f);
        if (!(g_box281[g_nBox281] = ((PFN_CreateActor)VT(g_scene281, 7))(g_scene281, 0, &a))) {
            printf("2.8.1 box %d -> NULL\n", i);
            return 0;
        }
        g_nBox281++;
    }
    printf("2.8.1 scene: ground + %d boxes; stepping it at 60 Hz on its own thread\n", g_nBox281);
    g_thr281 = CreateThread(NULL, 0, Step281, NULL, 0, NULL);
    return 1;
}


/* where is the 2.8.1 stepping thread right now? EIP plus return addresses found on its stack */
static void Stack281(void)
{
    CONTEXT c;
    DWORD i, off, *sp;
    MEMORY_BASIC_INFORMATION mbi;
    int shown = 0;
    if (!g_thr281 || SuspendThread(g_thr281) == (DWORD)-1) return;
    c.ContextFlags = CONTEXT_FULL;
    if (GetThreadContext(g_thr281, &c)) {
        const char *m = ModOf((void *)(ULONG_PTR)c.Eip, &off);
        printf("2.8.1 thread now at %s+%lx (steps so far %ld); return addresses on its stack:\n", m ? m : "?", off, g_steps281);
        sp = (DWORD *)(ULONG_PTR)c.Esp;
        VirtualQuery(sp, &mbi, sizeof mbi);
        for (i = 0; i < 4096 && (BYTE *)(sp + i) < (BYTE *)mbi.BaseAddress + mbi.RegionSize && shown < 24; i++) {
            DWORD v = sp[i];
            MEMORY_BASIC_INFORMATION mi;
            if (v < 0x10000 || !VirtualQuery((void *)(ULONG_PTR)v, &mi, sizeof mi) || !(mi.Protect & (PAGE_EXECUTE_READ | PAGE_EXECUTE | PAGE_EXECUTE_READWRITE)))
                continue;
            if (((BYTE *)(ULONG_PTR)v)[-5] != 0xE8 && ((BYTE *)(ULONG_PTR)v)[-6] != 0xFF && ((BYTE *)(ULONG_PTR)v)[-2] != 0xFF && ((BYTE *)(ULONG_PTR)v)[-3] != 0xFF)
                continue;
            m = ModOf((void *)(ULONG_PTR)v, &off);
            printf("    %s+%lx\n", m ? m : "?", off);
            shown++;
        }
    }
    ResumeThread(g_thr281);
}


#include <tlhelp32.h>
static void DumpThread(HANDLE th, DWORD tid)
{
    CONTEXT c;
    DWORD i, off, *sp;
    MEMORY_BASIC_INFORMATION mbi;
    int shown = 0;
    char line[2048];
    c.ContextFlags = CONTEXT_FULL;
    if (SuspendThread(th) == (DWORD)-1) return;
    if (GetThreadContext(th, &c)) {
        const char *m = ModOf((void *)(ULONG_PTR)c.Eip, &off);
        HMODULE hm = 0;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(ULONG_PTR)c.Eip, &hm);
        sprintf(line, "  thread %5lu: %s+%lx", tid, m ? m : "?", off);
        sp = (DWORD *)(ULONG_PTR)c.Esp;
        VirtualQuery(sp, &mbi, sizeof mbi);
        for (i = 0; i < 8192 && (BYTE *)(sp + i) < (BYTE *)mbi.BaseAddress + mbi.RegionSize && shown < 10; i++) {
            DWORD v = sp[i];
            MEMORY_BASIC_INFORMATION mi;
            HMODULE vm = 0;
            if (v < 0x10000 || !VirtualQuery((void *)(ULONG_PTR)v, &mi, sizeof mi) || !(mi.Protect & (PAGE_EXECUTE_READ | PAGE_EXECUTE | PAGE_EXECUTE_READWRITE)))
                continue;
            if (((BYTE *)(ULONG_PTR)v)[-5] != 0xE8 && ((BYTE *)(ULONG_PTR)v)[-6] != 0xFF && ((BYTE *)(ULONG_PTR)v)[-2] != 0xFF && ((BYTE *)(ULONG_PTR)v)[-3] != 0xFF)
                continue;
            m = ModOf((void *)(ULONG_PTR)v, &off);
            GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(ULONG_PTR)v, &vm);
            if (m && !_strnicmp(m, "ntdll", 5)) continue;
            if (m && !_strnicmp(m, "KERNEL", 6)) continue;
            sprintf(line + strlen(line), " <- %s%s+%lx", vm == g_core281 ? "[2.8.1]" : vm == g_core284 ? "[2.8.4]" : "", m ? m : "?", off);
            shown++;
        }
        printf("%s\n", line);
    }
    ResumeThread(th);
}
static void DumpAllThreads(void)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te;
    te.dwSize = sizeof te;
    printf("all threads (cores: 2.8.1 %p, 2.8.4 %p):\n", (void *)g_core281, (void *)g_core284);
    if (Thread32First(snap, &te)) do {
        if (te.th32OwnerProcessID == GetCurrentProcessId() && te.th32ThreadID != GetCurrentThreadId()) {
            HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
            if (th) { DumpThread(th, te.th32ThreadID); CloseHandle(th); }
        }
        te.dwSize = sizeof te;
    } while (Thread32Next(snap, &te));
    CloseHandle(snap);
}

static void Report281(void)
{
    int i, landed = 0, below = 0, k;
    float lo = 1e9f, hi = -1e9f, p[12];
    Stack281();
    DumpAllThreads();
    InterlockedExchange(&g_stop281, 1);
    Sleep(100);
    /* getGlobalPose slot: same probe as grbtest - the slot whose matrix has rotation[0] ~ 1
     * and a plausible y; NxActor 2.8 order: 9 getGlobalPose */
    for (k = 9; k <= 9; k++) {
        for (i = 0; i < g_nBox281; i++) {
            ((PFN_GetPose)VT(g_box281[i], k))(g_box281[i], 0, p);
            if (p[10] < lo) lo = p[10];
            if (p[10] > hi) hi = p[10];
            if (p[10] > 0.1f && p[10] < 0.4f + 0.5f * 6) landed++;
            if (p[10] < 0.0f) { if (below < 5) printf("  [2.8.1] box %d at (%.2f, %.2f, %.2f)\n", i, p[9], p[10], p[11]); below++; }
        }
    }
    printf("2.8.1 timing: %.1f s of wall time, %.1f steps/s, longest gap between steps %.0f ms, gaps over 50 ms: %ld\n",
           (g_last281 - g_first281) / 1000, g_steps281 * 1000.0 / (g_last281 - g_first281 + 1e-9), g_gapMax281, g_gapsBig281);
    printf("2.8.1 side: %ld steps (%ld failed fetches), avg %.2f ms / max %.2f ms per step, %ld error reports;\n"
           "            box heights %.3f .. %.3f (resting cube centre = 0.25 + stacking)\n",
           g_steps281, g_fail281, g_steps281 ? g_sum281 / g_steps281 : 0.0, g_max281, g_err281, lo, hi);
    printf("            %d of %d boxes resting on the ground, %d below the floor\n", landed, g_nBox281, below);
    printf("modules: 2.8.1 core %p, 2.8.4 core %p (%s)\n", (void *)g_core281, (void *)g_core284,
           g_core281 && g_core284 && g_core281 != g_core284 ? "two separate cores in one process" : "NOT two cores");
}

static int g_dual;
static BOOL DualTerminate(HANDLE h, UINT code) /* grbtest ends with TerminateProcess: report the 2.8.1 side first */
{
    printf("=== grbtest finished ===\n");
    if (g_dual) Report281();
    fflush(stdout);
    return TerminateProcess(h, code);
}

int main(int argc, char **argv)
{
    int r;
    int dual = !getenv("DUAL281") || atoi(getenv("DUAL281"));
    LARGE_INTEGER f;
    setvbuf(stdout, NULL, _IONBF, 0);
    QueryPerformanceFrequency(&f); g_qpf = (double)f.QuadPart / 1000.0;
    printf("=== dualtest: 2.8.1 %s, then grbtest ===\n", dual ? "ON" : "off");
    g_dual = dual;
    timeBeginPeriod(1);
    if (dual && !Setup281()) { printf("2.8.1 setup FAILED\n"); return 2; }
    if (dual && getenv("DUAL281ONLY")) {   /* baseline: the 2.8.1 scene alone for n seconds */
        Sleep(atoi(getenv("DUAL281ONLY")) * 1000);
        Report281();
        return 0;
    }
    r = grb_main(argc, argv);
    printf("=== grbtest returned %d ===\n", r);
    if (dual) Report281();
    return r;
}
