/* GRB harness, stage B: does NVIDIA's GRB_1_x86.dll (GPU rigid bodies, PhysX 2.8.4 era,
 * shipped with the PhysX system software) simulate on this GPU, standalone?
 *
 * Creates the GRB SDK and a scene with no interop CPU scene, adds a ground plane and a
 * column of falling boxes, steps 3 s at 60 Hz and prints box heights. Every cudaLaunch
 * GRB_1 makes goes through a counting IAT hook, so "kernels ran" is measured, not assumed.
 *
 * Layouts below were reverse-engineered from GRB_1_x86.dll (see ..\grb-bridge\NOTES.md):
 *   GrbCreatePhysicsSDK(sdk284, ?, NxUserAllocator*, NxUserOutputStream*, desc*, err*) cdecl
 *   SDK vtable: 0 createScene(interopScene, sceneDesc[0x50]) thiscall, 1 releaseScene
 *   Scene vtable (NxScene 2.8 order, dtor at 0): 7 createActor(desc), 141 simulate(dt),
 *                143 fetchResults(status, block, err*)
 *   Actor vtable: 9 getGlobalPose(NxMat34* ret)
 *   NxActorDesc: pose +0 (t +24h), body* +30h, density +34h, group +3Ch, type +54h,
 *                shapes NxArray {alloc, first +5Ch, last +60h, end +64h}
 *   NxBodyDesc: inertia +30h, mass +3Ch, flags +6Ch ...; NxShapeDesc: vt, type +4,
 *                localPose +8, mass +48h, skinWidth +4Ch, box dims / plane normal +6Ch, plane d +78h
 * 32-bit only. */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <malloc.h>
#include <math.h>

#define GRB_DLL "C:\\Program Files (x86)\\NVIDIA Corporation\\PhysX\\Engine\\07022E82A068\\GRB_1_x86.dll"

/* ---------------- NxUserAllocator / NxUserOutputStream (thiscall via __fastcall) ------- */
static LONG g_allocs, g_allocBytes;
static void *__fastcall A_mallocDbg5(void *t, void *e, size_t n, const char *f, int l, const char *c, int ty)
{ InterlockedIncrement(&g_allocs); g_allocBytes += (LONG)n; return _aligned_malloc(n ? n : 1, 16); }
static void *__fastcall A_mallocDbg3(void *t, void *e, size_t n, const char *f, int l)
{ InterlockedIncrement(&g_allocs); g_allocBytes += (LONG)n; return _aligned_malloc(n ? n : 1, 16); }
static void *__fastcall A_malloc2(void *t, void *e, size_t n, int ty)
{ InterlockedIncrement(&g_allocs); g_allocBytes += (LONG)n; return _aligned_malloc(n ? n : 1, 16); }
static void *__fastcall A_malloc1(void *t, void *e, size_t n)
{ InterlockedIncrement(&g_allocs); g_allocBytes += (LONG)n; return _aligned_malloc(n ? n : 1, 16); }
static void *__fastcall A_realloc(void *t, void *e, void *p, size_t n) { return _aligned_realloc(p, n ? n : 1, 16); }
static void __fastcall A_free(void *t, void *e, void *p) { if (p) _aligned_free(p); }
static void *g_allocVt[6] = { A_mallocDbg5, A_mallocDbg3, A_malloc2, A_malloc1, A_realloc, A_free };
static struct { void **vt; } g_alloc = { g_allocVt };

static void Trim(const char *s, char *out, size_t n)
{
    size_t l;
    strncpy(out, s ? s : "(null)", n - 1); out[n - 1] = 0;
    l = strlen(out);
    while (l && (out[l - 1] == '\n' || out[l - 1] == '\r')) out[--l] = 0;
}
static void __fastcall O_reportError(void *t, void *e, int code, const char *msg, const char *file, int line)
{ char b[512]; Trim(msg, b, sizeof b); printf("  [GRB error %d] %s (%s:%d)\n", code, b, file ? file : "?", line); }
static int __fastcall O_assert(void *t, void *e, const char *msg, const char *file, int line)
{ char b[512]; Trim(msg, b, sizeof b); printf("  [GRB assert] %s (%s:%d) -> continue\n", b, file ? file : "?", line); return 0; }
static void __fastcall O_print(void *t, void *e, const char *msg)
{
    char b[512]; Trim(msg, b, sizeof b);
    if (b[0] && strncmp(b, "frame ", 6) && strncmp(b, "\nframe", 6)) printf("  [GRB] %s\n", b); /* skip per-frame banners */
}
static void *g_outVt[3] = { O_reportError, O_assert, O_print };
static struct { void **vt; } g_out = { g_outVt };

/* Fake NxShapeDesc vtable: the descs are built here, GRB should only read fields. Any
 * virtual call lands in a stub that reports it (no-arg thiscall: returns true). */
static int __fastcall ShapeDescVirtual(void *t, void *e) { printf("  (GRB called a shape-desc virtual)\n"); return 1; }
static void *g_shapeDescVt[8] = { ShapeDescVirtual, ShapeDescVirtual, ShapeDescVirtual, ShapeDescVirtual,
                                  ShapeDescVirtual, ShapeDescVirtual, ShapeDescVirtual, ShapeDescVirtual };

/* ---------------- cudaLaunch counter (IAT hook in GRB_1) ---------------- */
typedef int (__stdcall *PFN_cudaLaunch)(const void *);
static PFN_cudaLaunch g_realLaunch;
static volatile LONG g_launches, g_launchErrors;
static int g_firstLaunchErr;
#define MAX_FN 512
static const void *g_fnSeen[MAX_FN];
static volatile LONG g_fnCount;
static int __stdcall HookLaunch(const void *fn)
{
    int r = g_realLaunch(fn), i, n = g_fnCount;
    InterlockedIncrement(&g_launches);
    if (r) { if (!g_launchErrors) g_firstLaunchErr = r; InterlockedIncrement(&g_launchErrors); }
    for (i = 0; i < n; i++) if (g_fnSeen[i] == fn) break;
    if (i == n && n < MAX_FN) { g_fnSeen[n] = fn; InterlockedIncrement(&g_fnCount); }
    return r;
}

/* NxGetCookingLib(2.8.4) in PhysXLoader only resolves cooking for registered app GUIDs and
 * the PhysX system software ships no 2.8.4 PhysXCooking.dll (games bundled their own), so
 * GRB's import is pointed here: load a 2.8.4 PhysXCooking.dll by path (test only). */
/* A 2.8.4 PhysXCooking.dll (for example Alien Swarm's), renamed, next to the exe. */
#define COOKING_DLL "PhysXCooking284.dll"
static void *__cdecl HookGetCookingLib(DWORD ver)
{
    static HMODULE m;
    void *(__cdecl *get)(DWORD);
    void *lib;
    if (!m) m = LoadLibraryA(COOKING_DLL);
    *(void **)&get = m ? (void *)GetProcAddress(m, "NxGetCookingInterface") : NULL;
    lib = get ? get(ver) : NULL;
    printf("  NxGetCookingLib(%08lX) -> %p (%s)\n", ver, lib, m ? "PhysXCooking 2.8.4 by path" : "cooking DLL not loadable");
    return lib;
}

static int PatchIat(HMODULE mod, const char *dll, const char *fn, void *hook, void **orig)
{
    BYTE *b = (BYTE *)mod;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(b + ((IMAGE_DOS_HEADER *)b)->e_lfanew);
    IMAGE_IMPORT_DESCRIPTOR *d = (IMAGE_IMPORT_DESCRIPTOR *)(b + nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
    for (; d->Name; d++) {
        IMAGE_THUNK_DATA *nameT, *addrT;
        if (_stricmp((char *)(b + d->Name), dll)) continue;
        nameT = (IMAGE_THUNK_DATA *)(b + d->OriginalFirstThunk);
        addrT = (IMAGE_THUNK_DATA *)(b + d->FirstThunk);
        for (; nameT->u1.AddressOfData; nameT++, addrT++) {
            DWORD old;
            if (IMAGE_SNAP_BY_ORDINAL(nameT->u1.Ordinal)) continue;
            if (strcmp((char *)((IMAGE_IMPORT_BY_NAME *)(b + nameT->u1.AddressOfData))->Name, fn)) continue;
            VirtualProtect(&addrT->u1.Function, 4, PAGE_READWRITE, &old);
            *orig = (void *)addrT->u1.Function;
            addrT->u1.Function = (DWORD)(size_t)hook;
            VirtualProtect(&addrT->u1.Function, 4, old, &old);
            return 1;
        }
    }
    return 0;
}

/* ---------------- descriptors ---------------- */
static void Mat34Identity(float *m, float x, float y, float z)
{
    memset(m, 0, 48);
    m[0] = m[4] = m[8] = 1.0f;
    m[9] = x; m[10] = y; m[11] = z;
}

typedef struct { BYTE b[0x80]; } ShapeDesc;
typedef struct { BYTE b[0x88]; } BodyDesc;
typedef struct { BYTE b[0x68]; } ActorDesc;
#define F(p, off) (*(float *)((BYTE *)(p) + (off)))
#define U(p, off) (*(DWORD *)((BYTE *)(p) + (off)))
#define P(p, off) (*(void **)((BYTE *)(p) + (off)))

static void ShapeBase(ShapeDesc *s, int type)
{
    memset(s, 0, sizeof *s);
    P(s, 0x00) = g_shapeDescVt;
    U(s, 0x04) = type;
    Mat34Identity((float *)(s->b + 0x08), 0, 0, 0);
    U(s, 0x38) = 0x8;     /* NX_SF_VISUALIZATION */
    F(s, 0x44) = 1.0f;    /* density */
    F(s, 0x48) = -1.0f;   /* mass: from density */
    F(s, 0x4C) = -1.0f;   /* skinWidth: scene default */
}

static void BodyDefault(BodyDesc *bd, float mass, float hx, float hy, float hz)
{
    memset(bd, 0, sizeof *bd);
    Mat34Identity((float *)bd->b, 0, 0, 0);
    F(bd, 0x30) = mass / 3.0f * (hy * hy + hz * hz); /* box inertia from half extents */
    F(bd, 0x34) = mass / 3.0f * (hx * hx + hz * hz);
    F(bd, 0x38) = mass / 3.0f * (hx * hx + hy * hy);
    F(bd, 0x3C) = mass;
    F(bd, 0x58) = 0.4f;   /* wakeUpCounter */
    F(bd, 0x60) = 0.05f;  /* angularDamping */
    F(bd, 0x64) = -1.0f;  /* maxAngularVelocity: default */
    F(bd, 0x70) = -1.0f;  /* sleepLinearVelocity */
    F(bd, 0x74) = -1.0f;  /* sleepAngularVelocity */
    U(bd, 0x78) = 4;      /* solverIterationCount */
    F(bd, 0x7C) = -1.0f;  /* sleepEnergyThreshold */
    F(bd, 0x84) = 3.4e38f;/* contactReportThreshold */
}

static void ActorDefault(ActorDesc *a, ShapeDesc **shapes, int nShapes, BodyDesc *body, float x, float y, float z)
{
    memset(a, 0, sizeof *a);
    Mat34Identity((float *)a->b, x, y, z);
    P(a, 0x30) = body;
    U(a, 0x54) = 1;                     /* NX_ADT_DEFAULT */
    P(a, 0x5C) = shapes;
    P(a, 0x60) = shapes + nShapes;
    P(a, 0x64) = shapes + nShapes;
}

/* ---------------- GRB calls ---------------- */
typedef void *(__cdecl *PFN_GrbCreate)(DWORD ver, DWORD a2, void *alloc, void *out, const DWORD *desc, DWORD *err);
typedef void *(__fastcall *PFN_CreateScene)(void *sdk, void *e, void *interop, const void *desc);
typedef void *(__fastcall *PFN_CreateActor)(void *scene, void *e, const void *desc);
typedef void (__fastcall *PFN_Simulate)(void *scene, void *e, float dt);
typedef int (__fastcall *PFN_Fetch)(void *scene, void *e, DWORD status, int block, DWORD *err);
typedef void *(__fastcall *PFN_GetPose)(void *actor, void *e, float *ret);
#define VT(obj, slot) ((*(void ***)(obj))[slot])

static const char *ModOf(void *addr, DWORD *off)
{
    static char name[MAX_PATH];
    HMODULE m = 0;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)addr, &m)) {
        char *s;
        GetModuleFileNameA(m, name, sizeof name);
        s = strrchr(name, '\\');
        *off = (DWORD)((BYTE *)addr - (BYTE *)m);
        return s ? s + 1 : name;
    }
    *off = (DWORD)(size_t)addr;
    return "?";
}

static LONG WINAPI Crash(EXCEPTION_POINTERS *ep)
{
    DWORD off; const char *m = ModOf(ep->ExceptionRecord->ExceptionAddress, &off);
    printf("CRASH: exception %08lX at %s+%lX (thread %lu)", ep->ExceptionRecord->ExceptionCode, m, off, GetCurrentThreadId());
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION)
        printf(", %s address %p", ep->ExceptionRecord->ExceptionInformation[0] ? "writing" : "reading",
               (void *)ep->ExceptionRecord->ExceptionInformation[1]);
    printf("\nlaunches so far: %ld\n", g_launches);
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 3);
    return EXCEPTION_EXECUTE_HANDLER;
}

/* ---------------- data-breakpoint tracer (debug registers on every thread) ---------------- */
#include <tlhelp32.h>
#define MAX_HITS 32
static DWORD g_hitEip[MAX_HITS], g_hitCount[MAX_HITS];
static volatile LONG g_nHits;
static LONG CALLBACK DrHandler(EXCEPTION_POINTERS *ep)
{
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_SINGLE_STEP && (ep->ContextRecord->Dr6 & 0xF)) {
        DWORD eip = ep->ContextRecord->Eip; int i, n = g_nHits;
        for (i = 0; i < n; i++) if (g_hitEip[i] == eip) { g_hitCount[i]++; break; }
        if (i == n && n < MAX_HITS) { g_hitEip[n] = eip; g_hitCount[n] = 1; InterlockedIncrement(&g_nHits); }
        ep->ContextRecord->Dr6 = 0;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
static void SetDataBreakpoint(void *addr) /* Dr0, read/write, 4 bytes; addr must be 4-aligned */
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te; te.dwSize = sizeof te;
    if (Thread32First(snap, &te)) do {
        if (te.th32OwnerProcessID != GetCurrentProcessId()) continue;
        {
            HANDLE th = OpenThread(THREAD_ALL_ACCESS, FALSE, te.th32ThreadID);
            CONTEXT c; int self = te.th32ThreadID == GetCurrentThreadId();
            if (!th) continue;
            if (!self) SuspendThread(th);
            c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            GetThreadContext(th, &c);
            c.Dr0 = (DWORD)(size_t)addr;
            c.Dr7 = (c.Dr7 & ~0x000F0003) | 1 | (3 << 16) | (3 << 18); /* L0, RW=11, LEN=11 (4 bytes) */
            SetThreadContext(th, &c);
            if (!self) ResumeThread(th);
            CloseHandle(th);
        }
    } while (Thread32Next(snap, &te));
    CloseHandle(snap);
}
static void ReportHits(const char *what)
{
    int i;
    printf("data breakpoint on %s: %ld distinct instructions\n", what, g_nHits);
    for (i = 0; i < g_nHits; i++) {
        DWORD off; const char *m = ModOf((void *)(size_t)g_hitEip[i], &off);
        printf("  after %s+%lX  x%lu\n", m, off, g_hitCount[i]);
    }
}

/* ---------------- NxStream in memory (thiscall vtable, PhysX 2.8 order) ----------------
 * 0 dtor, 1 readByte, 2 readWord, 3 readDword, 4 readFloat, 5 readDouble, 6 readBuffer,
 * 7 storeByte, 8 storeWord, 9 storeDword, 10 storeFloat, 11 storeDouble, 12 storeBuffer */
typedef struct MemStream { void **vt; BYTE *buf; DWORD size, cap, pos; } MemStream;
static void MS_put(MemStream *s, const void *p, DWORD n)
{
    if (s->size + n > s->cap) { s->cap = (s->size + n) * 2 + 256; s->buf = (BYTE *)realloc(s->buf, s->cap); }
    memcpy(s->buf + s->size, p, n); s->size += n;
}
static void MS_get(MemStream *s, void *p, DWORD n)
{
    if (s->pos + n > s->size) { printf("  (stream read past end: %lu + %lu > %lu)\n", s->pos, n, s->size); memset(p, 0, n); return; }
    memcpy(p, s->buf + s->pos, n); s->pos += n;
}
static void *__fastcall MS_dtor(MemStream *s, void *e, unsigned f) { return s; }
static BYTE __fastcall MS_rB(MemStream *s, void *e) { BYTE v; MS_get(s, &v, 1); return v; }
static WORD __fastcall MS_rW(MemStream *s, void *e) { WORD v; MS_get(s, &v, 2); return v; }
static DWORD __fastcall MS_rD(MemStream *s, void *e) { DWORD v; MS_get(s, &v, 4); return v; }
static float __fastcall MS_rF(MemStream *s, void *e) { float v; MS_get(s, &v, 4); return v; }
static double __fastcall MS_rDb(MemStream *s, void *e) { double v; MS_get(s, &v, 8); return v; }
static MemStream *__fastcall MS_rBuf(MemStream *s, void *e, void *p, DWORD n) { MS_get(s, p, n); return s; }
static MemStream *__fastcall MS_sB(MemStream *s, void *e, BYTE v) { MS_put(s, &v, 1); return s; }
static MemStream *__fastcall MS_sW(MemStream *s, void *e, WORD v) { MS_put(s, &v, 2); return s; }
static MemStream *__fastcall MS_sD(MemStream *s, void *e, DWORD v) { MS_put(s, &v, 4); return s; }
static MemStream *__fastcall MS_sF(MemStream *s, void *e, float v) { MS_put(s, &v, 4); return s; }
static MemStream *__fastcall MS_sDb(MemStream *s, void *e, double v) { MS_put(s, &v, 8); return s; }
static MemStream *__fastcall MS_sBuf(MemStream *s, void *e, const void *p, DWORD n) { MS_put(s, p, n); return s; }
static void *g_msVt[13] = { MS_dtor, MS_rB, MS_rW, MS_rD, MS_rF, MS_rDb, MS_rBuf, MS_sB, MS_sW, MS_sD, MS_sF, MS_sDb, MS_sBuf };

/* ---------------- GRB scene helpers ---------------- */
#define MAX_ACT 8192
static void *g_nxSdk, *g_scene;
static void *g_act[MAX_ACT];
static int g_nAct;
static WORD g_matIndex;          /* 0 = GRB default material */
static int g_sb;                 /* scene vtable slot offset: 0 for GRB (NxScene order), measured for the CPU NpScene */
static int g_poseSlot = 9;       /* actor getGlobalPose slot */
static float g_skin = -1.0f;     /* shape skin width (-1 = scene/SDK default) */
static double g_qpf;

static double Now(void) { LARGE_INTEGER c; QueryPerformanceCounter(&c); return c.QuadPart / g_qpf; }

static void *StaticBox(float x, float y, float z, float hx, float hy, float hz)
{
    ShapeDesc s; ShapeDesc *l[1] = { &s }; ActorDesc a; void *r;
    ShapeBase(&s, 2); *(WORD *)(s.b + 0x3E) = g_matIndex;
    F(&s, 0x6C) = hx; F(&s, 0x70) = hy; F(&s, 0x74) = hz;
    ActorDefault(&a, l, 1, NULL, x, y, z);
    F(&s, 0x4C) = g_skin;
    r = ((PFN_CreateActor)VT(g_scene, 7 + g_sb))(g_scene, 0, &a);
    if (!r) printf("static box at (%g,%g,%g) -> NULL\n", x, y, z);
    return r;
}

static void Pose(void *actor, float *p) { ((PFN_GetPose)VT(actor, g_poseSlot))(actor, 0, p); }

/* ---------------- convex debris ---------------- */
#define NHULL 12
typedef struct { void *mesh; float hx, hy, hz; } Hull;
static Hull g_hull[NHULL];
static unsigned g_rng = 12345;
static int g_cubes;             /* "cubes" mode: hull 0 is a 1 m cube, for exact rest heights */
static float Rnd(void) { g_rng = g_rng * 1664525u + 1013904223u; return (g_rng >> 8) / 16777216.0f; } /* [0,1) */

typedef int (__cdecl *PFN_InitCooking)(void *alloc, void *out);
typedef int (__cdecl *PFN_CookConvex)(const void *desc, void *stream);
typedef void *(__fastcall *PFN_CreateConvex)(void *sdk, void *e, void *stream);

static int CookHulls(void)
{
    HMODULE ck = LoadLibraryA(COOKING_DLL);
    PFN_InitCooking init = ck ? (PFN_InitCooking)GetProcAddress(ck, "NxInitCooking") : NULL;
    PFN_CookConvex cook = ck ? (PFN_CookConvex)GetProcAddress(ck, "NxCookConvexMesh") : NULL;
    BYTE *core = (BYTE *)GetModuleHandleA("PhysXCore.dll");
    void *fnTri = VT(g_nxSdk, 8), *fnConvex = VT(g_nxSdk, 18);
    int i, j, ok = 0; DWORD bytes = 0;
    /* slots from the NpPhysicsSDK::create*Mesh error-string xrefs in 549B931E903E: 8 createTriangleMesh,
     * 18 createConvexMesh (the +48h call GRB makes for static boxes/planes) */
    if (!getenv("PHYSXCORE") && ((BYTE *)fnTri != core + 0x1243C0 || (BYTE *)fnConvex != core + 0x124BA0)) {
        printf("2.8.4 SDK vtable mismatch: slot 8 = core+%lX, slot 18 = core+%lX\n",
               (DWORD)((BYTE *)fnTri - core), (DWORD)((BYTE *)fnConvex - core));
        return 0;
    }
    if (!init || !cook || !init(&g_alloc, &g_out)) { printf("NxInitCooking failed\n"); return 0; }
    for (i = 0; i < NHULL; i++) {
        float pts[16][3], a = 0.08f + 0.12f * Rnd(), b = 0.06f + 0.10f * Rnd(), c = 0.08f + 0.12f * Rnd();
        DWORD desc[7];
        MemStream ms = { g_msVt, 0, 0, 0, 0 };
        float mx = 0, my = 0, mz = 0;
        for (j = 0; j < 16; j++) { /* random points on a squashed ellipsoid: chunky rubble */
            float u = Rnd() * 2 - 1, t = Rnd() * 6.2831853f, r = sqrtf(1 - u * u), k = 0.7f + 0.3f * Rnd();
            pts[j][0] = a * k * r * cosf(t); pts[j][1] = b * k * u; pts[j][2] = c * k * r * sinf(t);
            if (fabsf(pts[j][0]) > mx) mx = fabsf(pts[j][0]);
            if (fabsf(pts[j][1]) > my) my = fabsf(pts[j][1]);
            if (fabsf(pts[j][2]) > mz) mz = fabsf(pts[j][2]);
        }
        if (g_cubes && i == 0) {
            for (j = 0; j < 8; j++) { pts[j][0] = (j & 1) ? 0.5f : -0.5f; pts[j][1] = (j & 2) ? 0.5f : -0.5f; pts[j][2] = (j & 4) ? 0.5f : -0.5f; }
            mx = my = mz = 0.5f;
        }
        desc[0] = (g_cubes && i == 0) ? 8 : 16; desc[1] = 0; desc[2] = 12; desc[3] = 0;
        desc[4] = (DWORD)(size_t)pts; desc[5] = 0; desc[6] = 1u << 2; /* NX_CF_COMPUTE_CONVEX */
        if (!cook(desc, &ms)) { printf("NxCookConvexMesh hull %d failed\n", i); continue; }
        bytes += ms.size;
        g_hull[i].mesh = ((PFN_CreateConvex)fnConvex)(g_nxSdk, 0, &ms);
        g_hull[i].hx = mx; g_hull[i].hy = my; g_hull[i].hz = mz;
        if (ms.pos != ms.size) printf("  hull %d: createConvexMesh read %lu of %lu bytes\n", i, ms.pos, ms.size);
        free(ms.buf);
        if (g_hull[i].mesh) ok++;
    }
    printf("cooked %d/%d convex hulls (%lu bytes), created on the 2.8.4 SDK\n", ok, NHULL, bytes);
    return ok == NHULL;
}

/* ---------------- triangle-mesh level chunk ---------------- */
static int g_level, g_res = 128, g_sub = 1;   /* g_sub: substeps per 1/60 s step (env SUBSTEPS) */
static float FloorH(float x, float z)   /* bumpy floor: +-0.12 m, ~4 m wavelength */
{ return g_level ? 0.12f * sinf(1.7f * x) * cosf(1.3f * z) : 0.0f; }

typedef int (__cdecl *PFN_CookTri)(const void *desc, void *stream);
static void *LevelMesh(void)
{
    /* NxTriangleMeshDesc 2.8 (cooker's checkValid confirms +0 numVerts, +14 triangles,
     * +1C/+20 material index stride/array): numVerts, numTris, pointStride, triStride, points,
     * triangles, flags, materialIndexStride, materialIndices, heightFieldVerticalAxis,
     * heightFieldVerticalExtent, pmap, convexEdgeThreshold. 20 x 20 m grid, g_res cells a side. */
    HMODULE ck = GetModuleHandleA("PhysXCooking.dll");
    PFN_CookTri cook = ck ? (PFN_CookTri)GetProcAddress(ck, "NxCookTriangleMesh") : NULL;
    int R = g_res, i, j, nv = (R + 1) * (R + 1), nt = 2 * R * R;
    float *pts = (float *)malloc(nv * 12); DWORD *tri = (DWORD *)malloc(nt * 12), *t = tri;
    WORD *mats = (WORD *)calloc(nt, 2);
    if (getenv("MESHMAT")) { int q; for (q = 0; q < nt; q++) mats[q] = (WORD)atoi(getenv("MESHMAT")) + (q & 1); }   /* GRB requires per-triangle materials: it walks [internal mesh+24h] unchecked */
    DWORD desc[13]; MemStream ms = { g_msVt, 0, 0, 0, 0 }; void *mesh; double t0 = Now();
    for (j = 0; j <= R; j++) for (i = 0; i <= R; i++) {
        float x = -10 + 20.0f * i / R, z = -10 + 20.0f * j / R, *p = pts + 3 * (j * (R + 1) + i);
        p[0] = x; p[1] = FloorH(x, z); p[2] = z;
    }
    for (j = 0; j < R; j++) for (i = 0; i < R; i++) {   /* winding gives +Y normals */
        DWORD a = j * (R + 1) + i, b = a + 1, c = a + R + 1, d = c + 1;
        *t++ = a; *t++ = c; *t++ = b;  *t++ = b; *t++ = c; *t++ = d;
    }
    memset(desc, 0, sizeof desc);
    desc[0] = nv; desc[1] = nt; desc[2] = 12; desc[3] = 12; desc[4] = (DWORD)(size_t)pts; desc[5] = (DWORD)(size_t)tri;
    desc[6] = getenv("MESHFLAGS") ? strtoul(getenv("MESHFLAGS"), 0, 0) : 0;
    desc[7] = 2; desc[8] = (DWORD)(size_t)mats;   /* materialIndexStride, materialIndices (all 0) */
    desc[9] = 0xFF;   /* heightFieldVerticalAxis = NX_NOT_HEIGHTFIELD (0 = X axis!), as GRB's own cooking does */
    *(float *)&desc[12] = 0.001f;
    if (!cook || !cook(desc, &ms)) { printf("NxCookTriangleMesh failed%s\n", cook ? "" : " (no cooking DLL)"); return NULL; }
    printf("cooked level mesh: %d verts, %d tris, %lu bytes in %.0f ms\n", nv, nt, ms.size, Now() - t0);
    t0 = Now();
    mesh = ((PFN_CreateConvex)VT(g_nxSdk, 8))(g_nxSdk, 0, &ms);   /* createTriangleMesh */
    printf("2.8.4 createTriangleMesh -> %p in %.0f ms (read %lu of %lu)\n", mesh, Now() - t0, ms.pos, ms.size);
    if (mesh && getenv("DUMPMESH")) {   /* debug: the core's internal mesh object GRB reads ([mesh+8]) */
        BYTE *im = *(BYTE **)((BYTE *)mesh + 8); int k;
        BYTE *core = (BYTE *)GetModuleHandleA("PhysXCore.dll");
        printf("internal mesh %p vtable core+%lX: nv() %lu nt() %lu\n", im, (DWORD)(*(BYTE **)im - core),
               ((DWORD (__fastcall *)(void *, void *))VT(im, 22))(im, 0), ((DWORD (__fastcall *)(void *, void *))VT(im, 23))(im, 0));
        for (k = 0; k < 0x80; k += 16)
            printf("  +%02X: %08lX %08lX %08lX %08lX\n", k, *(DWORD *)(im + k), *(DWORD *)(im + k + 4), *(DWORD *)(im + k + 8), *(DWORD *)(im + k + 12));
        printf("  points %p tris %p mats %p\n", (void *)pts, (void *)tri, (void *)mats);
        for (k = 0; k < 0x200; k += 4) {   /* find the stored per-triangle material array */
            WORD *w = *(WORD **)(im + k); MEMORY_BASIC_INFORMATION mb;
            if (!w || !VirtualQuery(w, &mb, sizeof mb) || mb.State != MEM_COMMIT || (mb.Protect & (PAGE_NOACCESS | PAGE_GUARD))) continue;
            if ((BYTE *)w + 64 > (BYTE *)mb.BaseAddress + mb.RegionSize) continue;
            if (w[0] == mats[0] && w[1] == mats[1] && w[2] == mats[2] && w[7] == mats[7]) printf("  +%03X -> %p starts like the material array\n", k, (void *)w);
        }
    }
    free(ms.buf); free(pts); free(tri); free(mats);
    return mesh;
}

static void *MeshStatic(void *mesh, float x)
{
    ShapeDesc s; ShapeDesc *l[1] = { &s }; ActorDesc a;
    ShapeBase(&s, 6 /* NX_SHAPE_MESH */);
    F(&s, 0x4C) = g_skin;
    P(&s, 0x6C) = mesh;     /* meshData; +70 meshFlags 0, +74 meshPagingMode 0 (manual) */
    ActorDefault(&a, l, 1, NULL, x, 0, 0);
    return ((PFN_CreateActor)VT(g_scene, 7 + g_sb))(g_scene, 0, &a);
}

static void *Debris(int h, float x, float y, float z)
{
    ShapeDesc s; ShapeDesc *l[1] = { &s }; BodyDesc bd; ActorDesc a;
    Hull *H = &g_hull[h];
    ShapeBase(&s, 5 /* NX_SHAPE_CONVEX */);
    *(WORD *)(s.b + 0x3E) = g_matIndex;
    P(&s, 0x6C) = H->mesh;
    F(&s, 0x4C) = g_skin;
    BodyDefault(&bd, 2.0f, H->hx * 0.8f, H->hy * 0.8f, H->hz * 0.8f);
    U(&bd, 0x78) = 8;     /* per-body solver iterations (CPU uses this; GRB uses the scene desc's 8) */
    if (!g_cubes) { F(&bd, 0x4C) = Rnd() * 4 - 2; F(&bd, 0x50) = Rnd() * 4 - 2; F(&bd, 0x54) = Rnd() * 4 - 2; } /* tumble */
    ActorDefault(&a, l, 1, &bd, x, y, z);
    return ((PFN_CreateActor)VT(g_scene, 7 + g_sb))(g_scene, 0, &a);
}

/* ---------------- kinematics / velocity / force test ("kine" mode) ----------------
 * GRB_1 actor vtable = NxActor 2.8 order (live vtable GRB+14EA60, see NOTES.md):
 * 9 getGlobalPose, 13 moveGlobalPose, 29 isDynamic, 56 setLinearVelocity, 57 setAngularVelocity,
 * 58 getLinearVelocity, 59 getAngularVelocity, 68 addForceAtPos(force, pos, mode, wake),
 * 80 isSleeping, 87 wakeUp, 89 raiseBodyFlag, 90 clearBodyFlag, 91 readBodyFlag.
 * These are what a replacement RRB.dll needs: kinematic proxies of the game's moving CPU actors
 * (pose set every frame), APEX_Destructible's speed clamp (get/setLinearVelocity) and hit
 * impulses (addForceAtPos mode 1). */
typedef void (__fastcall *PFN_SetMat)(void *a, void *e, const float *m);
typedef void (__fastcall *PFN_SetVec)(void *a, void *e, const float *v);
typedef float *(__fastcall *PFN_GetVec)(void *a, void *e, float *ret);
typedef void (__fastcall *PFN_Flag)(void *a, void *e, DWORD f);
typedef int (__fastcall *PFN_ReadFlag)(void *a, void *e, DWORD f);
typedef void (__fastcall *PFN_ForceAtPos)(void *a, void *e, const float *f, const float *p, int mode, int wake);
#define NX_BF_KINEMATIC 0x80

static void *KBox(float x, float y, float z, float hx, float hy, float hz, float mass, int kinematic)
{
    ShapeDesc s; ShapeDesc *l[1] = { &s }; BodyDesc bd; ActorDesc a;
    ShapeBase(&s, 2); F(&s, 0x4C) = g_skin;
    F(&s, 0x6C) = hx; F(&s, 0x70) = hy; F(&s, 0x74) = hz;
    BodyDefault(&bd, mass, hx, hy, hz);
    if (kinematic) U(&bd, 0x6C) |= NX_BF_KINEMATIC;   /* NxBodyDesc 2.8 flags */
    ActorDefault(&a, l, 1, &bd, x, y, z);
    return ((PFN_CreateActor)VT(g_scene, 7))(g_scene, 0, &a);
}
static void Step(void) { ((PFN_Simulate)VT(g_scene, 141))(g_scene, 0, 1.0f / 60.0f); ((PFN_Fetch)VT(g_scene, 143))(g_scene, 0, 0xFFFFFFFF, 1, NULL); }
static void LinVel(void *a, float *v) { ((PFN_GetVec)VT(a, 58))(a, 0, v); }
static void AngVel(void *a, float *v) { ((PFN_GetVec)VT(a, 59))(a, 0, v); }
static int g_fail;
static void *g_float;
static void Check(int ok, const char *what) { printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what); if (!ok) g_fail++; }

static int RunKine(void)
{
    enum { NROW = 5 };
    void *sweeper, *row[NROW], *platform, *dropped, *flagged, *vcube, *fcube;
    float p[12], m[12], v[3], w[3], rowX0[NROW];
    double tk = 0; int i, step, kinFlag, sweepErr = 0;
    float maxErr = 0;

    /* A: kinematic from the desc flag, swept at 3 m/s through a row of resting cubes (z = 0) */
    sweeper = KBox(-6, 0.5f, 0, 0.5f, 0.5f, 0.5f, 10, 1);
    for (i = 0; i < NROW; i++) { rowX0[i] = -3.0f + 1.5f * i; row[i] = KBox(rowX0[i], 0.25f, 0, 0.25f, 0.25f, 0.25f, 1, 0); }
    /* B: kinematic platform at y = 2 (never moved) with a cube dropped on it (z = -5) */
    platform = KBox(0, 2, -5, 1, 0.1f, 1, 10, 1);
    dropped = KBox(0, 3.5f, -5, 0.25f, 0.25f, 0.25f, 1, 0);
    /* C: dynamic box switched to kinematic with raiseBodyFlag, then lifted 1 m over 1 s (z = 5) */
    flagged = KBox(0, 0.5f, 5, 0.5f, 0.5f, 0.5f, 1, 0);
    /* D: setLinearVelocity on a resting cube (z = 10); E: addForceAtPos impulse (z = -10) */
    vcube = KBox(0, 0.25f, 10, 0.25f, 0.25f, 0.25f, 1, 0);
    fcube = KBox(0, 0.25f, -10, 0.25f, 0.25f, 0.25f, 1, 0);
    /* E2: same impulse on a gravity-free 2 kg cube floating at y = 5 (no contacts): exact check.
     * Impulse (0, 0, 1.5) at +0.2 m: expect lin (0, 0, 0.75), ang (0.3 / I, 0, 0), I = m/3 (hy^2 + hz^2) = 0.0833 -> 3.6 rad/s (GRB clamps spin at a fixed 7 rad/s) */
    {
        ShapeDesc s; ShapeDesc *l[1] = { &s }; BodyDesc bd; ActorDesc a;
        ShapeBase(&s, 2); F(&s, 0x4C) = g_skin; F(&s, 0x6C) = F(&s, 0x70) = F(&s, 0x74) = 0.25f;
        BodyDefault(&bd, 2, 0.25f, 0.25f, 0.25f);
        F(&bd, 0x60) = 0;            /* no angular damping, so the spin is exact */
        F(&bd, 0x64) = 50;           /* maxAngularVelocity (PhysX default 7 rad/s would clamp the 7.2) */
        U(&bd, 0x6C) |= 1;           /* NX_BF_DISABLE_GRAVITY */
        ActorDefault(&a, l, 1, &bd, 0, 5, -15);
        g_float = ((PFN_CreateActor)VT(g_scene, 7))(g_scene, 0, &a);
    }
    if (!g_float) { printf("kine: floating cube NULL\n"); return 1; }
    if (!sweeper || !platform || !dropped || !flagged || !vcube || !fcube) { printf("kine: createActor returned NULL\n"); return 1; }
    for (i = 0; i < NROW; i++) if (!row[i]) { printf("kine: row cube NULL\n"); return 1; }

    kinFlag = ((PFN_ReadFlag)VT(sweeper, 91))(sweeper, 0, NX_BF_KINEMATIC);
    printf("sweeper readBodyFlag(KINEMATIC) = %d, isDynamic = %d\n", kinFlag, ((PFN_ReadFlag)VT(sweeper, 29))(sweeper, 0, 0) & 0xFF);
    Check(kinFlag != 0, "desc flag 0x80 makes a kinematic actor");

    for (step = 1; step <= 300; step++) {
        float t = step / 60.0f;
        double s0;
        if (step <= 240) {   /* sweep -6 -> +6 over 4 s */
            Mat34Identity(m, -6 + 3 * t, 0.5f, 0);
            ((PFN_SetMat)VT(sweeper, 13))(sweeper, 0, m);
        }
        if (step == 30) {
            ((PFN_Flag)VT(flagged, 89))(flagged, 0, NX_BF_KINEMATIC);
        }
        if (step > 30 && step <= 90) {
            Mat34Identity(m, 0, 0.5f + (step - 30) / 60.0f, 5);
            ((PFN_SetMat)VT(flagged, 13))(flagged, 0, m);
        }
        if (step == 60) {   /* D: push the settled cube along +x at 2 m/s and up at 3 m/s */
            float sv[3] = { 2, 3, 0 }, rv[3];
            Pose(vcube, p);
            printf("D: cube at (%.3f, %.3f, %.3f) before setLinearVelocity(2, 3, 0)\n", p[9], p[10], p[11]);
            ((PFN_SetVec)VT(vcube, 56))(vcube, 0, sv);
            LinVel(vcube, rv);
            printf("D: getLinearVelocity right after set (before simulate) = (%.2f, %.2f, %.2f)\n", rv[0], rv[1], rv[2]);
        }
        if (step == 60) {   /* E: impulse (0, 0, 3) N*s at 0.2 m above the centre of a 1 kg cube */
            float f[3] = { 0, 0, 3 }, at[3];
            Pose(fcube, p);
            at[0] = p[9]; at[1] = p[10] + 0.2f; at[2] = p[11];
            ((PFN_ForceAtPos)VT(fcube, 68))(fcube, 0, f, at, 1 /* NX_IMPULSE */, 1);
            Pose(g_float, p);
            printf("E2: floating cube at y %.3f after 1 s without gravity (placed at 5)\n", p[10]);
            Check(fabsf(p[10] - 5) < 0.001f, "NX_BF_DISABLE_GRAVITY honoured");
            at[0] = p[9]; at[1] = p[10] + 0.2f; at[2] = p[11];
            { float f2[3] = { 0, 0, 1.5f }; ((PFN_ForceAtPos)VT(g_float, 68))(g_float, 0, f2, at, 1 /* NX_IMPULSE */, 1); }
        }
        s0 = Now();
        Step();
        tk += Now() - s0;
        if (step == 61) {
            LinVel(vcube, v);
            printf("D: velocity after 1 step = (%.2f, %.2f, %.2f)\n", v[0], v[1], v[2]);
            Check(fabsf(v[0] - 2) < 0.4f && fabsf(v[1] - 3) < 0.4f, "setLinearVelocity takes effect (expect ~(2, 3-g/60, 0))");
            LinVel(fcube, v); AngVel(fcube, w);
            printf("E: after impulse: lin (%.2f, %.2f, %.2f) ang (%.2f, %.2f, %.2f)\n", v[0], v[1], v[2], w[0], w[1], w[2]);
            Check(v[2] > 1.5f && v[2] < 3.5f, "addForceAtPos impulse moves the cube (expect lin z ~3 - friction)");
            Check(fabsf(w[0]) > 0.5f, "off-centre impulse spins it about x");
            LinVel(g_float, v); AngVel(g_float, w);
            printf("E2: floating 2 kg cube after impulse: lin (%.3f, %.3f, %.3f) ang (%.3f, %.3f, %.3f), expect (0, 0, 0.75) / (3.6, 0, 0)\n",
                   v[0], v[1], v[2], w[0], w[1], w[2]);
            Check(fabsf(v[2] - 0.75f) < 0.02f && fabsf(v[1]) < 0.02f, "impulse / mass exact (NX_IMPULSE)");
            Check(fabsf(w[0] - 3.6f) < 0.05f, "angular impulse r x J / I exact");
        }
        if (step == 75) {
            Pose(vcube, p);
            printf("D: cube at (%.3f, %.3f, %.3f) 0.25 s after the kick\n", p[9], p[10], p[11]);
            Check(p[10] > 0.6f, "kicked cube flew up");
        }
        if (step <= 240 && step % 10 == 0) {   /* kinematic follows its target? */
            float err;
            Pose(sweeper, p);
            err = fabsf(p[9] - (-6 + 3 * t)) + fabsf(p[10] - 0.5f) + fabsf(p[11]);
            if (err > maxErr) maxErr = err;
            if (err > 0.05f) sweepErr++;
        }
        if (step == 90) {
            Pose(flagged, p);
            printf("C: raiseBodyFlag'd box at y %.3f after a 1 m lift (expect 1.5)\n", p[10]);
            Check(fabsf(p[10] - 1.5f) < 0.05f, "raiseBodyFlag(KINEMATIC) + moveGlobalPose lifts it");
            printf("C: readBodyFlag(KINEMATIC) after raiseBodyFlag = %d (GRB only reports the creation-time state; info only)\n",
                   ((PFN_ReadFlag)VT(flagged, 91))(flagged, 0, NX_BF_KINEMATIC));
        }
    }
    printf("A: sweeper pose error vs target: max %.4f, samples off by > 5 cm: %d\n", maxErr, sweepErr);
    Check(maxErr < 0.05f, "kinematic follows moveGlobalPose exactly");
    Pose(sweeper, p);
    printf("A: sweeper ends at x %.3f (target 6)\n", p[9]);
    for (i = 0; i < NROW; i++) {
        Pose(row[i], p);
        printf("A: row cube %d: x %.2f -> %.2f, y %.2f, z %.2f\n", i, rowX0[i], p[9], p[10], p[11]);
    }
    Pose(row[0], p);
    {
        int pushed = 0;
        for (i = 0; i < NROW; i++) { Pose(row[i], p); if (p[9] > rowX0[i] + 0.5f || fabsf(p[11]) > 0.5f) pushed++; }
        Check(pushed == NROW, "sweeping kinematic pushes every cube in its path");
    }
    Pose(platform, p);
    printf("B: platform at y %.3f (placed at 2.000)\n", p[10]);
    Check(fabsf(p[10] - 2) < 0.001f, "kinematic ignores gravity and the cube landing on it");
    Pose(dropped, p);
    printf("B: dropped cube rests at y %.3f (platform top 2.1 + 0.25 = 2.35)\n", p[10]);
    Check(fabsf(p[10] - 2.35f) < 0.06f, "dynamic cube rests on the kinematic platform");
    printf("kine: %d dynamic + 3 kinematic actors, avg %.2f ms/step, %d failed checks\n", NROW + 5, tk / 300, g_fail);
    return g_fail ? 1 : 0;
}

/* ---------------- main ---------------- */
int main(int argc, char **argv)
{
    HMODULE grb, cudart;
    PFN_GrbCreate create;
    DWORD sdkDesc[8] = { 128, 64, 0, 0, 0, 0, 0, 0 }; /* scene MB, temp MB (sum <= 1024; APEX keeps < 512) */
    DWORD err = 0xFFFFFFFF;
    BYTE sceneDesc[0x50];
    int level = g_level = argc > 1 && !strcmp(argv[1], "level");
    int debris = level || (argc > 1 && !strcmp(argv[1], "debris"));
    int cubes = g_cubes = argc > 1 && !strcmp(argv[1], "cubes");
    int nWant = argc > 2 ? atoi(argv[2]) : 3000;
    int steps = argc > 3 ? atoi(argv[3]) : 360;
    float friction = argc > 4 ? (float)atof(argv[4]) : 0.5f;
    float skin = argc > 5 ? (float)atof(argv[5]) : 0.025f;
    int cpu = argc > 6 && !strcmp(argv[6], "cpu");
    int stutterTest = level;
    void *levelMesh = NULL, *extra[64]; int nExtra = 0, nEvents = 0;
    double stepAvg = 0;
    int i, step, ok = 1;
    float pose[12];
    double t0, tStep, tMax = 0, win = 0;
    int (__stdcall *cudaGetLastError)(void) = 0;
    int (__stdcall *cudaDeviceSynchronize)(void) = 0;
    LARGE_INTEGER f;

    setvbuf(stdout, NULL, _IONBF, 0);
    SetUnhandledExceptionFilter(Crash);
    QueryPerformanceFrequency(&f); g_qpf = (double)f.QuadPart / 1000.0; /* Now() in ms */
    printf("usage: grbtest [boxes|cubes|debris] [actors=3000] [steps=360] [friction=0.5 (<0 = none)] [skin=0.025] [gpu|cpu] [level mesh cells/side=128]\n"
           "  level = debris on a cooked triangle-mesh floor, then a static actor added/removed every 30 steps from step 300\n");

    grb = LoadLibraryExA(GRB_DLL, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!grb) { printf("GRB_1_x86.dll failed to load: error %lu\n", GetLastError()); return 2; }
    cudart = GetModuleHandleA("cudart32_65.dll");
    if (cudart) {
        *(void **)&cudaGetLastError = (void *)GetProcAddress(cudart, "cudaGetLastError");
        *(void **)&cudaDeviceSynchronize = (void *)GetProcAddress(cudart, "cudaDeviceSynchronize");
    }
    if (!PatchIat(grb, "cudart32_65.dll", "cudaLaunch", (void *)HookLaunch, (void **)&g_realLaunch))
        printf("warning: cudaLaunch import not hooked\n");
    {
        void *dummy;
        if (!PatchIat(grb, "PhysXLoader.dll", "NxGetCookingLib", (void *)HookGetCookingLib, &dummy))
            printf("warning: NxGetCookingLib import not hooked\n");
    }

    /* GRB_1 needs a real PhysX 2.8.4 SDK (mesh creation, and it reads the core's internal
     * convex mesh object). PhysXLoader maps 2.8.4 only for registered GUIDs, so load the
     * 2.8.4.12 core by path: NpCreatePhysicsSDK(ver, alloc, out, desc, err*) cdecl. */
    {
        const char *core = getenv("PHYSXCORE") ? getenv("PHYSXCORE")   /* try other 2.8.4 core builds */
                         : "C:\\Program Files (x86)\\NVIDIA Corporation\\PhysX\\Engine\\549B931E903E\\PhysXCore.dll";
        HMODULE coreMod = LoadLibraryExA(core, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
        typedef void *(__cdecl *PFN_NpCreate)(DWORD ver, void *alloc, void *out, const DWORD *desc, DWORD *err);
        PFN_NpCreate npCreate = coreMod ? (PFN_NpCreate)GetProcAddress(coreMod, "NpCreatePhysicsSDK") : NULL;
        DWORD nxDesc[16] = { 65536, 256, 2048, 0, 1 /* NX_SDKF_NO_HARDWARE */, 32, 0xFFFFFFFF, 0 };
        DWORD nxErr = 0xFFFFFFFF;
        g_nxSdk = npCreate ? npCreate(0x02080400, NULL, &g_out, nxDesc, &nxErr) : NULL;
        printf("PhysX 2.8.4 SDK -> %p (error %lu)\n", g_nxSdk, nxErr);
        if (!g_nxSdk) return 2;
    }
    if ((debris || cubes) && !CookHulls()) return 2;
    if (argc > 7) g_res = atoi(argv[7]);
    if (getenv("SUBSTEPS")) g_sub = atoi(getenv("SUBSTEPS"));
    if (g_sub < 1) g_sub = 1;
    printf("substeps per 1/60 s: %d\n", g_sub);
    if (level && !(levelMesh = LevelMesh())) return 2;

    g_skin = skin;
    create = (PFN_GrbCreate)GetProcAddress(grb, "GrbCreatePhysicsSDK");
    if (cpu) {
        /* Same scene on the PhysX 2.8.4.12 CPU SDK for reference. NxSceneDesc 2.8: gravity +0,
         * maxTimestep +2Ch, maxIter +30h, timeStepMethod +34h; everything else zero (SW sim,
         * no threads). SDK vtable slot 4 = createScene (core+125740). Default material 0 is
         * PhysX's 0.5/0.5/0. Scene slots: find createActor (core+118B80) in the live vtable. */
        BYTE cd[0x100]; BYTE *core = (BYTE *)GetModuleHandleA("PhysXCore.dll"); int k;
        memset(cd, 0, sizeof cd);
        F(cd, 0x04) = -9.81f; F(cd, 0x2C) = 1.0f / (60.0f * g_sub); U(cd, 0x30) = 8; U(cd, 0x34) = 0;
        U(cd, 0x80) = 5;      /* subdivisionLevel */
        U(cd, 0x84) = 4;      /* staticStructure NX_PRUNING_STATIC_AABB_TREE (checkValid: must be 3/4, else 6) */
        U(cd, 0x8C) = 100;    /* dynamicTreeRebuildRateHint (>= 5, else 9) */
        if ((BYTE *)VT(g_nxSdk, 4) != core + 0x125740) { printf("2.8.4 SDK slot 4 is not createScene\n"); return 2; }
        g_scene = ((PFN_CreateActor)VT(g_nxSdk, 4))(g_nxSdk, 0, cd);
        printf("2.8.4 CPU createScene -> %p\n", g_scene);
        if (!g_scene) return 2;
        for (k = 0; k < 400 && (BYTE *)VT(g_scene, k) != core + 0x118B80; k++) ;
        if (k == 400) { printf("NpScene::createActor not found in the scene vtable\n"); return 2; }
        g_sb = k - 7;
        printf("NpScene createActor at slot %d (offset %+d vs NxScene/GRB order)\n", k, g_sb);
        friction = -1;
    } else {
        void *sdk = create((DWORD)(size_t)g_nxSdk, 0, &g_alloc, &g_out, sdkDesc, &err);
        printf("GrbCreatePhysicsSDK -> %p (error code %lu)\n", sdk, err);
        if (!sdk) return 2;
        memset(sceneDesc, 0, sizeof sceneDesc);
        F(sceneDesc, 0x04) = -9.81f;          /* gravity, Y up */
        F(sceneDesc, 0x0C) = getenv("GRBCELL") ? (float)atof(getenv("GRBCELL")) : 1.0f; /* triangle-mesh grid cell size ("cellSize=" in GRB's log) */
        U(sceneDesc, 0x14) = U(sceneDesc, 0x18) = U(sceneDesc, 0x1C) = 8; /* solver iterations (0 = no contacts) */
        F(sceneDesc, 0x20) = 100.0f;          /* max linear velocity (0 = nothing moves) */
        F(sceneDesc, 0x24) = skin;            /* default skin width (penetration allowed = 2 x skin) */
        F(sceneDesc, 0x34) = 1.0f / (60.0f * g_sub); /* maxTimestep (substeps = simulate dt / this) */
        U(sceneDesc, 0x38) = 8;               /* maxIter */
        U(sceneDesc, 0x3C) = 0;               /* NX_TIMESTEP_FIXED */
        g_scene = ((PFN_CreateScene)VT(sdk, 0))(sdk, 0, NULL, sceneDesc);
        printf("createScene(no interop scene) -> %p\n", g_scene);
        if (!g_scene) return 2;
    }

    /* Friction. Shape material indices are *PhysX* (interop scene) indices: GRB maps index != 0
     * through a physx->grb table that only the interop step fills ("physx material doesn't
     * exist. Maybe you need to step the interop?"); index 0 maps to GRB material 0. Standalone,
     * so leave shapes on index 0 and load the friction into GRB's default material 0:
     * material table at scene+F08 {+4 array, +C count}, material vtable slot 2 = loadFromDesc.
     * NxMaterialDesc 2.8: dynamicFriction +0, staticFriction +4, restitution +8, ... +2C spring */
    if (friction >= 0 && !cpu) {
        BYTE md[0x30]; void **tab = *(void ***)((BYTE *)g_scene + 0xF0C);
        DWORD cnt = *(DWORD *)((BYTE *)g_scene + 0xF14);
        void *mat0 = tab ? tab[0] : NULL;
        memset(md, 0, sizeof md);
        F(md, 0x00) = friction; F(md, 0x04) = friction * 1.2f; F(md, 0x08) = 0.1f;
        printf("GRB material table: %lu entries, material 0 = %p (index %u)\n", cnt, mat0, mat0 ? *(WORD *)((BYTE *)mat0 + 8) : 0xFFFF);
        if (mat0) {
            ((void (__fastcall *)(void *, void *, const void *))VT(mat0, 2))(mat0, 0, md);
            printf("material 0 loadFromDesc(dyn %.2f, static %.2f, rest 0.1)\n", friction, friction * 1.2f);
        }
    }

    t0 = Now();
    if (level) {
        void *floor = MeshStatic(levelMesh, 0);
        printf("triangle-mesh floor actor -> %p in %.1f ms\n", floor, Now() - t0);
        if (!floor) return 2;
    } else
        StaticBox(0, -0.5f, 0, 20, 0.5f, 20);       /* ground, top at y = 0 */
    if (debris) {                                   /* 6 x 6 m bin, 8 m walls */
        StaticBox(-3.25f, 4, 0, 0.25f, 4, 3.5f); StaticBox(3.25f, 4, 0, 0.25f, 4, 3.5f);
        StaticBox(0, 4, -3.25f, 3.5f, 4, 0.25f); StaticBox(0, 4, 3.25f, 3.5f, 4, 0.25f);
    }
    printf("statics created in %.1f ms\n", Now() - t0);
    if (argc > 1 && !strcmp(argv[1], "kine") && !cpu) {
        int r = RunKine();
        printf("kernel launches: %ld, failed launches: %ld\n", g_launches, g_launchErrors);
        fflush(stdout);
        TerminateProcess(GetCurrentProcess(), r);
    }

    t0 = Now();
    if (debris) {
        int perRow = 14, n;
        if (nWant > MAX_ACT) nWant = MAX_ACT;
        for (n = 0; n < nWant; n++) {
            int layer = n / (perRow * perRow), cell = n % (perRow * perRow);
            float x = -2.6f + 0.4f * (cell % perRow) + 0.05f * (Rnd() - 0.5f);
            float z = -2.6f + 0.4f * (cell / perRow) + 0.05f * (Rnd() - 0.5f);
            float y = 0.4f + 0.45f * layer + ((layer & 1) ? 0.2f : 0) + (level ? 0.15f : 0);
            void *a = Debris(n % NHULL, x + ((layer & 1) ? 0.2f : 0), y, z);
            if (!a) { printf("debris %d: createActor returned NULL\n", n); ok = 0; break; }
            g_act[g_nAct++] = a;
        }
    } else if (cubes) {   /* column of 4 convex 1 m cubes: should rest at y = 0.5, 1.5, 2.5, 3.5 */
        for (i = 0; i < 4; i++) if (!(g_act[g_nAct++] = Debris(0, 0.1f * (i & 1), 1.0f + 1.5f * i, 0))) ok = 0;
        g_act[g_nAct++] = Debris(1, 2, 1, 0);      /* plus one rubble hull alone on the ground */
    } else {
        for (i = 0; i < 8; i++) {
            ShapeDesc s; ShapeDesc *l[1] = { &s }; BodyDesc bd; ActorDesc a;
            ShapeBase(&s, 2); *(WORD *)(s.b + 0x3E) = g_matIndex;
            F(&s, 0x6C) = F(&s, 0x70) = F(&s, 0x74) = 0.5f;
            BodyDefault(&bd, 1.0f, 0.5f, 0.5f, 0.5f);
            if (i == 7) F(&bd, 0x40) = 3.0f;   /* top box slides off at 3 m/s: friction check */
            ActorDefault(&a, l, 1, &bd, (i % 2) * 0.3f, 2.0f + 1.5f * i, (i % 3) * 0.2f);
            if (!(g_act[g_nAct++] = ((PFN_CreateActor)VT(g_scene, 7))(g_scene, 0, &a))) ok = 0;
        }
    }
    printf("%d dynamic actors created in %.1f ms\n", g_nAct, Now() - t0);
    if (!ok) return 1;
    if (getenv("DUMPACTORVT")) {   /* actor vtable as RVAs into GRB_1 (no RTTI there) */
        void **vt = *(void ***)g_act[0]; int k;
        printf("actor vtable at GRB+%lX\n", (DWORD)((BYTE *)vt - (BYTE *)grb));
        for (k = 0; k < 120; k++) {
            DWORD rva = (DWORD)((BYTE *)vt[k] - (BYTE *)grb);
            if (rva > 0x200000) break;
            printf("  %3d %08lX\n", k, 0x10000000 + rva);
        }
    }
    if (cpu) {   /* which actor slot returns the pose (NxMat34 by hidden pointer, t at [9..11])? */
        int k; float spawnY = debris ? 0.4f : (cubes ? 1.0f : 2.0f);
        for (k = 9; k >= 8; k--) {   /* 9 = GRB layout; with no dtor slot, 9 is getGlobalPosition (harmless) and 8 getGlobalPose */
            float pp[12]; memset(pp, 0, sizeof pp);
            ((PFN_GetPose)VT(g_act[0], k))(g_act[0], 0, pp);
            printf("  actor slot %d -> t (%.2f, %.2f, %.2f) diag (%.2f %.2f %.2f)\n", k, pp[9], pp[10], pp[11], pp[0], pp[4], pp[8]);
            if (fabsf(pp[10] - spawnY) < 0.01f && fabsf(pp[0] - 1) < 0.01f) { g_poseSlot = k; break; }
        }
        printf("  using actor slot %d for getGlobalPose\n", g_poseSlot);
    }

    for (step = 1; step <= steps; step++) {
        int fetched;
        double s0 = Now();
        ((PFN_Simulate)VT(g_scene, 141 + g_sb))(g_scene, 0, 1.0f / 60.0f);
        fetched = ((PFN_Fetch)VT(g_scene, 143 + g_sb))(g_scene, 0, 0xFFFFFFFF, 1, NULL);
        tStep = Now() - s0;
        win += tStep; if (tStep > tMax) tMax = tStep;
        if (stutterTest && step >= 240 && step < 300) stepAvg += tStep / 60;
        if (stutterTest && step >= 300 && step % 30 == 29 && step + 1 <= steps) {
            /* next step follows a static add/remove: time the call and that step */
            /* cycle: add box static, remove it, add a second copy of the level mesh 30 m away, remove it */
            double c0 = Now(), call, next; int kind = nEvents & 3, add = !(kind & 1);
            static const char *what[4] = { "add box    ", "remove box ", "add mesh   ", "remove mesh" };
            if (kind == 0) extra[nExtra++] = StaticBox(8.0f, 0.5f, -8.0f + 0.6f * nEvents, 0.25f, 0.5f, 0.25f);
            else if (kind == 2) extra[nExtra++] = MeshStatic(levelMesh, 30.0f);
            else if (nExtra) ((void (__fastcall *)(void *, void *, void *))VT(g_scene, 8 + g_sb))(g_scene, 0, extra[--nExtra]);
            call = Now() - c0;
            c0 = Now();
            ((PFN_Simulate)VT(g_scene, 141 + g_sb))(g_scene, 0, 1.0f / 60.0f);
            ((PFN_Fetch)VT(g_scene, 143 + g_sb))(g_scene, 0, 0xFFFFFFFF, 1, NULL);
            next = Now() - c0;
            step++;
            printf("  static %s #%d: call %.2f ms, next step %.2f ms (settled avg %.2f)\n", what[kind], nEvents, call, next, stepAvg);
            nEvents++;
        }
        if (step % 60 == 0 || step == 1) {
            float lo = 1e9f, hi = -1e9f, sum = 0; int below = 0, outside = 0;
            for (i = 0; i < g_nAct; i++) {
                Pose(g_act[i], pose);
                if (pose[10] < lo) lo = pose[10];
                if (pose[10] > hi) hi = pose[10];
                sum += pose[10];
                if (pose[10] < FloorH(pose[9], pose[11]) - 0.05f) below++;
                if (debris && (fabsf(pose[9]) > 3.1f || fabsf(pose[11]) > 3.1f)) outside++;
            }
            printf("t=%5.2fs  %s %.2f ms/step (max %.2f)  launches %ld  y min %.2f avg %.2f max %.2f  below floor %d  out of bin %d\n",
                   step / 60.0f, step == 1 ? "first step" : "last 60:", step == 1 ? win : win / 60, tMax,
                   g_launches, lo, sum / g_nAct, hi, below, outside);
            if (!(fetched & 0xFF)) printf("  fetchResults returned false\n");
            if (getenv("WHOFELL") && step == 60) {
                int hist[NHULL] = { 0 }, lay[64] = { 0 }, k;
                for (i = 0; i < g_nAct; i++) {
                    Pose(g_act[i], pose);
                    if (pose[10] < FloorH(pose[9], pose[11]) - 0.05f) { hist[i % NHULL]++; lay[(i / 196) & 63]++; }
                }
                printf("  fallen by hull:"); for (k = 0; k < NHULL; k++) printf(" %d", hist[k]);
                printf("  by layer:"); for (k = 0; k < 4; k++) printf(" %d", lay[k]);
                printf("\n  hull half extents:"); for (k = 0; k < NHULL; k++) printf(" %.2f/%.2f/%.2f", g_hull[k].hx, g_hull[k].hy, g_hull[k].hz);
                printf("\n");
            }
            win = 0; tMax = 0;
        }
    }
    if (cudaDeviceSynchronize) printf("cudaDeviceSynchronize -> %d\n", cudaDeviceSynchronize());
    if (cudaGetLastError) printf("cudaGetLastError -> %d\n", cudaGetLastError());
    printf("kernel launches: %ld (%ld distinct kernels), failed launches: %ld (first error %d)\n",
           g_launches, g_fnCount, g_launchErrors, g_firstLaunchErr);
    printf("allocator: %ld allocations, %ld KB\n", g_allocs, g_allocBytes / 1024);
    if (debris) {   /* deep overlaps: centres closer than half the sum of the smaller half-extents */
        static float c[MAX_ACT][3]; static float r[MAX_ACT]; int a, b, deep = 0;
        for (a = 0; a < g_nAct; a++) {
            Hull *H = &g_hull[a % NHULL];
            Pose(g_act[a], pose); c[a][0] = pose[9]; c[a][1] = pose[10]; c[a][2] = pose[11];
            r[a] = min(H->hx, min(H->hy, H->hz));
        }
        for (a = 0; a < g_nAct; a++) for (b = a + 1; b < g_nAct; b++) {
            float dx = c[a][0] - c[b][0], dy = c[a][1] - c[b][1], dz = c[a][2] - c[b][2], lim = 0.5f * (r[a] + r[b]);
            if (dx * dx + dy * dy + dz * dz < lim * lim) deep++;
        }
        printf("deeply interpenetrating debris pairs: %d (of %d actors)\n", deep, g_nAct);
    }
    if (cubes) {
        for (i = 0; i < g_nAct; i++) { Pose(g_act[i], pose); printf("  actor %d at (%.3f, %.3f, %.3f)\n", i, pose[9], pose[10], pose[11]); }
        printf("  (cubes expect y 0.5/1.5/2.5/3.5 +skin; rubble hull 1 half-height %.3f)\n", g_hull[1].hy);
    } else if (!debris) {
        Pose(g_act[7], pose);
        printf("top box x = %.2f (3 m/s slide: ~stays put with friction, keeps going without)\n", pose[9]);
    }
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 0); /* skip teardown: not under test */
}
