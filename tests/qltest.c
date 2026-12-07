/* Unit test for quickload_fix.h against the game's real PhysXExtensions.dll. */
#include <windows.h>
#include <intrin.h>
#include <stdio.h>
#include <stdlib.h>
#include "quickload_fix.h"

static volatile LONG g_innerCalls;
static void *__fastcall I_MallocDbg5(void *s, void *e, size_t n, const char *f, int l, const char *c, int t) { InterlockedIncrement(&g_innerCalls); return malloc(n); }
static void *__fastcall I_MallocDbg3(void *s, void *e, size_t n, const char *f, int l) { InterlockedIncrement(&g_innerCalls); return malloc(n); }
static void *__fastcall I_MallocT(void *s, void *e, size_t n, int t) { InterlockedIncrement(&g_innerCalls); return malloc(n); }
static void *__fastcall I_Malloc(void *s, void *e, size_t n) { InterlockedIncrement(&g_innerCalls); return malloc(n); }
static void *__fastcall I_Realloc(void *s, void *e, void *p, size_t n) { InterlockedIncrement(&g_innerCalls); return realloc(p, n); }
static void __fastcall I_Free(void *s, void *e, void *p) { free(p); }
static void *g_innerVt[6] = {I_MallocDbg5, I_MallocDbg3, I_MallocT, I_Malloc, I_Realloc, I_Free};
static struct { void **vt; } g_inner = {g_innerVt};

typedef void *(__cdecl *PFN_CreateExt)(int);
typedef void *(__fastcall *PFN_Wrap)(void *self, void *edx, void *inner, unsigned align);

#define VT(x) ((void **)(x))
static void **g_alloc;
static unsigned char g_arena[256];

static void *A_Malloc(size_t n) { return ((PFN_QlMalloc)VT(g_alloc[0])[3])(g_alloc, 0, n); }
static void *A_MallocT(size_t n) { return ((PFN_QlMallocT)VT(g_alloc[0])[2])(g_alloc, 0, n, 0); }
static void *A_Realloc(void *p, size_t n) { return ((PFN_QlRealloc)VT(g_alloc[0])[4])(g_alloc, 0, p, n); }

static int InArena(void *p) { return (unsigned char *)p >= g_arena && (unsigned char *)p < g_arena + sizeof(g_arena); }

static void *g_wRes[3];
static DWORD WINAPI Worker(void *arg)
{
    void *blk = malloc(64);
    (void)arg;
    g_wRes[0] = A_Malloc(1000);
    g_wRes[1] = A_MallocT(1000);
    g_wRes[2] = A_Realloc(blk, 1000);
    return 0;
}
static void RunWorker(void)
{
    HANDLE h = CreateThread(NULL, 0, Worker, NULL, 0, NULL);
    WaitForSingleObject(h, INFINITE);
    CloseHandle(h);
}

/* stand-in for the PhysX SDK QuickLoad reports its warnings through:
 * sdk->vt[0x84/4]() = foundation, foundation->vt[2]() = error stream, stream->vt[0] = reportError */
static volatile LONG g_warnings;
static void __fastcall F_Report(void *s, void *e, int code, const char *msg, const char *file, int line)
{
    InterlockedIncrement(&g_warnings);
    printf("    [PhysX warning %x from thread %lu] %s\n", code, GetCurrentThreadId(), msg);
}
static void *g_streamVt[1] = {F_Report};
static struct { void **vt; } g_stream = {g_streamVt};
static void *__fastcall F_GetStream(void *s, void *e) { return &g_stream; }
static void *g_foundVt[3] = {0, 0, F_GetStream};
static struct { void **vt; } g_found = {g_foundVt};
static void *__fastcall F_GetFound(void *s, void *e) { return &g_found; }
static void *g_sdkVt[34];
static struct { void **vt; } g_sdk = {g_sdkVt};

static void StartAccel(DWORD owner)
{
    unsigned char *o = (unsigned char *)g_alloc - 4;
    g_sdkVt[0x84 / 4] = F_GetFound;
    *(void **)(o + 0x0C) = &g_sdk;
    QL_ARENA_BASE(o) = (DWORD)(ULONG_PTR)g_arena;
    QL_ARENA_POS(o) = (DWORD)(ULONG_PTR)g_arena;
    QL_ARENA_END(o) = (DWORD)(ULONG_PTR)(g_arena + sizeof(g_arena));
    *(DWORD *)(o + 0x4C) = (DWORD)(ULONG_PTR)GetCurrentProcess();
    QL_OWNER(o) = owner;
    QL_ACCEL(o) = 1;
}

int main(void)
{
    HMODULE ext = LoadLibraryExA("P:\\SteamLibrary\\steamapps\\common\\Batman Arkham Asylum GOTY\\Binaries\\PhysXExtensions.dll",
                                 NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    PFN_CreateExt create;
    void **ql;
    int fails = 0, r;
    unsigned char *o;
    void *p;
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("loaded %p\n", (void *)ext);
    if (!ext) { printf("load failed %lu\n", GetLastError()); return 1; }
    create = (PFN_CreateExt)GetProcAddress(ext, "NxCreateExtension");
    printf("create %p\n", (void *)create);
    ql = (void **)create(2);
    printf("ql %p vt %p\n", (void *)ql, ql ? ql[0] : 0);
    g_alloc = (void **)((PFN_Wrap)VT(ql[0])[3])(ql, 0, &g_inner, 4);
    printf("PhysXExtensions %p, QuickLoad %p, allocator %p (vtable +%lx)\n", (void *)ext, (void *)ql, (void *)g_alloc,
           (unsigned long)(*(DWORD *)g_alloc - (DWORD)(ULONG_PTR)ext));
    o = (unsigned char *)g_alloc - 4;

    /* A: original code, acceleration started on the main thread (owner = pseudo-handle) */
    StartAccel((DWORD)(ULONG_PTR)GetCurrentThread());
    g_innerCalls = 0;
    RunWorker();
    printf("A (original): other thread malloc %p, malloc(type) %p, realloc %p, normal-heap calls %ld\n", g_wRes[0],
           g_wRes[1], g_wRes[2], g_innerCalls);
    if (g_wRes[0] || g_wRes[1] || g_wRes[2]) { printf("  expected NULLs (bug not reproduced)\n"); fails++; }
    QL_ACCEL(o) = 0;

    r = QuickLoadFixApply(ext, g_alloc);
    printf("QuickLoadFixApply -> %d\n", r);
    if (r != 1) return 2;

    /* B: fixed, acceleration owned by the main thread */
    StartAccel(GetCurrentThreadId());
    g_innerCalls = 0;
    RunWorker();
    printf("B (fixed): other thread malloc %p, malloc(type) %p, realloc %p, normal-heap calls %ld, foreign %ld\n",
           g_wRes[0], g_wRes[1], g_wRes[2], g_innerCalls, g_qlForeign);
    if (!g_wRes[0] || !g_wRes[1] || !g_wRes[2] || InArena(g_wRes[0]) || InArena(g_wRes[1]) || InArena(g_wRes[2]) ||
        g_innerCalls != 3 || g_qlForeign != 3) { printf("  FAIL: other thread not kept off the arena\n"); fails++; }
    p = A_Malloc(16);
    printf("B: owner thread small malloc %p (in arena: %d)\n", p, InArena(p));
    if (!InArena(p)) { printf("  FAIL: owner thread should still use the arena\n"); fails++; }
    p = A_Realloc(p, 1000);
    printf("B: owner thread realloc past the arena %p (in arena %d), fallbacks %ld\n", p, InArena(p), g_qlFallback);
    if (!p || InArena(p) || g_qlFallback != 1) { printf("  FAIL: arena-full fallback\n"); fails++; }
    QL_ACCEL(o) = 0;

    /* C: normal mode: everything goes to the normal heap */
    g_innerCalls = 0;
    p = A_Malloc(32);
    RunWorker();
    printf("C (no load running): normal-heap calls %ld (expect 4)\n", g_innerCalls);
    if (g_innerCalls != 4) fails++;
    printf(fails ? "FAILED (%d)\n" : "all checks passed\n", fails);
    return fails ? 3 : 0;
}
