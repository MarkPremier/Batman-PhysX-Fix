/* Replacement RRB.dll for Batman: Arkham Asylum, implemented on NVIDIA's GRB_1 GPU rigid-body
 * library (which runs on current GPUs; the original RRB.dll is CUDA 3.0 / sm_1x-2x only).
 *
 * The interface is the one APEX_RRB / APEX_Particles / APEX_Destructible use, mapped in
 * grb-bridge\NOTES.md ("RRB <-> APEX map" parts 1-3, "Bridge design"):
 *   exports  PrbCreatePhysicsSDK(version, NxUserAllocator*, NxUserOutputStream*,
 *            {heapMB, gpuOrdinal}*, int* err) / PrbReleasePhysicsSDK(sdk)       (cdecl)
 *   objects  PrbPhysicsSDK (8 slots), RrbScene (28), RrbActor (18), RrbShape (6), thiscall.
 *            APEX_Destructible reads RrbShape+08 (owner actor) and +44 (userData) directly.
 * Backend: a private PhysX 2.8.4 SDK (cooking, mesh objects GRB reads), GRB_1 scenes created
 * standalone (no 2.8.4 interop scene). The game's own 2.8.1 scene is mirrored into GRB the way
 * RRB did it: through the hidden 2.8.1 event queue (NpScene slots 165-167) - statics become GRB
 * statics, dynamic CPU actors become kinematic GRB proxies updated from record 0x35.
 *
 * thiscall is emulated with __fastcall (this in ecx, dummy edx), as in the harness.
 * Log: RRB-bridge.log next to this DLL. Paths: env RRB_GRB_DLL, RRB_PHYSXCORE284, RRB_COOKING284. */
#include <windows.h>
#include <wincrypt.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>
#include <float.h>
#include <malloc.h>
#include <stddef.h>
#include <intrin.h>

#define BRIDGE_VERSION "0.4.9"
#define APEX_DEBRIS_CHANNEL 0x02000000u
#define TC __fastcall
typedef unsigned char BYTE_;
#define F(p, off) (*(float *)((BYTE *)(p) + (off)))
#define U(p, off) (*(DWORD *)((BYTE *)(p) + (off)))
#define W(p, off) (*(WORD *)((BYTE *)(p) + (off)))
#define P(p, off) (*(void **)((BYTE *)(p) + (off)))
#define VT(obj, slot) ((*(void ***)(obj))[slot])
#include "forcefield.h"

/* ------------------------------------------------------------------ logging */
static CRITICAL_SECTION g_logCs;
static FILE *g_log;
static char g_dir[MAX_PATH];
static void Log(const char *fmt, ...)
{
    va_list ap;
    if (!g_log) return;
    EnterCriticalSection(&g_logCs);
    {
        SYSTEMTIME t; GetLocalTime(&t);
        fprintf(g_log, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    }
    va_start(ap, fmt); vfprintf(g_log, fmt, ap); va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
    LeaveCriticalSection(&g_logCs);
}
/* log the first few occurrences of something unexpected, then count silently */
#define LOG_LIMITED(counter, limit, ...) do { if (++(counter) <= (limit)) Log(__VA_ARGS__); } while (0)

/* ------------------------------------------------------------------ allocator / output for GRB + 2.8.4 */
static void *TC A_mallocDbg5(void *t, void *e, size_t n, const char *f, int l, const char *c, int ty) { return _aligned_malloc(n ? n : 1, 16); }
static void *TC A_mallocDbg3(void *t, void *e, size_t n, const char *f, int l) { return _aligned_malloc(n ? n : 1, 16); }
static void *TC A_malloc2(void *t, void *e, size_t n, int ty) { return _aligned_malloc(n ? n : 1, 16); }
static void *TC A_malloc1(void *t, void *e, size_t n) { return _aligned_malloc(n ? n : 1, 16); }
static void *TC A_realloc(void *t, void *e, void *p, size_t n) { return _aligned_realloc(p, n ? n : 1, 16); }
static void TC A_free(void *t, void *e, void *p) { if (p) _aligned_free(p); }
static void *g_allocVt[6] = { A_mallocDbg5, A_mallocDbg3, A_malloc2, A_malloc1, A_realloc, A_free };
static struct { void **vt; } g_alloc = { g_allocVt };

static LONG g_nErrors, g_nPrints;
static void TC O_reportError(void *t, void *e, int code, const char *msg, const char *file, int line)
{ LOG_LIMITED(g_nErrors, 200, "[GRB/PhysX error %d] %s", code, msg ? msg : "?"); }
static int TC O_assert(void *t, void *e, const char *msg, const char *file, int line)
{ LOG_LIMITED(g_nErrors, 200, "[GRB/PhysX assert] %s (%s:%d)", msg ? msg : "?", file ? file : "?", line); return 1; }
static void TC O_print(void *t, void *e, const char *msg)
{
    char buf[256]; size_t n;
    if (!msg) return;
    strncpy(buf, msg, sizeof buf - 1); buf[sizeof buf - 1] = 0;
    n = strlen(buf); while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;
    if (!n || (strstr(buf, "frame ") && strstr(buf, "-----"))) return;   /* GRB's per-frame banner */
    LOG_LIMITED(g_nPrints, 300, "[GRB] %s", buf);
}
static void *g_outVt[3] = { O_reportError, O_assert, O_print };
static struct { void **vt; } g_out = { g_outVt };

/* NxStream on a memory buffer (cooking output -> create*Mesh input) */
typedef struct MemStream { void **vt; BYTE *buf; DWORD size, cap, pos; } MemStream;
static void MS_put(MemStream *s, const void *p, DWORD n)
{
    if (s->size + n > s->cap) { s->cap = (s->size + n) * 2 + 256; s->buf = (BYTE *)realloc(s->buf, s->cap); }
    memcpy(s->buf + s->size, p, n); s->size += n;
}
static void MS_get(MemStream *s, void *p, DWORD n)
{
    DWORD k = s->pos + n <= s->size ? n : (s->pos < s->size ? s->size - s->pos : 0);
    memcpy(p, s->buf + s->pos, k); if (k < n) memset((BYTE *)p + k, 0, n - k); s->pos += n;
}
static void *TC MS_dtor(MemStream *s, void *e, unsigned f) { return s; }
static BYTE TC MS_rB(MemStream *s, void *e) { BYTE v; MS_get(s, &v, 1); return v; }
static WORD TC MS_rW(MemStream *s, void *e) { WORD v; MS_get(s, &v, 2); return v; }
static DWORD TC MS_rD(MemStream *s, void *e) { DWORD v; MS_get(s, &v, 4); return v; }
static float TC MS_rF(MemStream *s, void *e) { float v; MS_get(s, &v, 4); return v; }
static double TC MS_rDb(MemStream *s, void *e) { double v; MS_get(s, &v, 8); return v; }
static MemStream *TC MS_rBuf(MemStream *s, void *e, void *p, DWORD n) { MS_get(s, p, n); return s; }
static MemStream *TC MS_sB(MemStream *s, void *e, BYTE v) { MS_put(s, &v, 1); return s; }
static MemStream *TC MS_sW(MemStream *s, void *e, WORD v) { MS_put(s, &v, 2); return s; }
static MemStream *TC MS_sD(MemStream *s, void *e, DWORD v) { MS_put(s, &v, 4); return s; }
static MemStream *TC MS_sF(MemStream *s, void *e, float v) { MS_put(s, &v, 4); return s; }
static MemStream *TC MS_sDb(MemStream *s, void *e, double v) { MS_put(s, &v, 8); return s; }
static MemStream *TC MS_sBuf(MemStream *s, void *e, const void *p, DWORD n) { MS_put(s, p, n); return s; }
static void *g_msVt[13] = { MS_dtor, MS_rB, MS_rW, MS_rD, MS_rF, MS_rDb, MS_rBuf, MS_sB, MS_sW, MS_sD, MS_sF, MS_sDb, MS_sBuf };

/* GRB calls one virtual on each shape desc (a validity check); answer "valid" */
static int TC ShapeDescVirtual(void *t, void *e) { return 1; }
static void *g_shapeDescVt[8] = { ShapeDescVirtual, ShapeDescVirtual, ShapeDescVirtual, ShapeDescVirtual,
                                  ShapeDescVirtual, ShapeDescVirtual, ShapeDescVirtual, ShapeDescVirtual };

/* ------------------------------------------------------------------ PhysX 2.8.4 / GRB descriptors */
typedef struct { BYTE b[0x80]; } ShapeDesc;   /* NxShapeDesc 2.8 + subclass fields from +6C */
typedef struct { BYTE b[0x88]; } BodyDesc;    /* NxBodyDesc 2.8 */
typedef struct { BYTE b[0x68]; } ActorDesc;   /* NxActorDesc 2.8.4 */
enum { NX_SHAPE_PLANE = 0, NX_SHAPE_SPHERE = 1, NX_SHAPE_BOX = 2, NX_SHAPE_CAPSULE = 3, NX_SHAPE_CONVEX = 5, NX_SHAPE_MESH = 6 };
#define NX_BF_DISABLE_GRAVITY 0x01
#define NX_BF_KINEMATIC 0x80
#define NX_BF_ENERGY_SLEEP_TEST 0x800

static void Mat34Identity(float *m, float x, float y, float z)
{
    memset(m, 0, 48); m[0] = m[4] = m[8] = 1.0f; m[9] = x; m[10] = y; m[11] = z;
}
static void Mat34Mul(float *out, const float *a, const float *b)   /* out = a * b (NxMat34, row-major M, then t) */
{
    float r[12]; int i, j;
    for (i = 0; i < 3; i++) for (j = 0; j < 3; j++)
        r[i * 3 + j] = a[i * 3 + 0] * b[0 * 3 + j] + a[i * 3 + 1] * b[1 * 3 + j] + a[i * 3 + 2] * b[2 * 3 + j];
    for (i = 0; i < 3; i++) r[9 + i] = a[i * 3 + 0] * b[9] + a[i * 3 + 1] * b[10] + a[i * 3 + 2] * b[11] + a[9 + i];
    memcpy(out, r, 48);
}
static void Mat34InvRigid(float *out, const float *a)
{
    float r[12]; int i, j;
    for (i = 0; i < 3; i++) for (j = 0; j < 3; j++) r[i * 3 + j] = a[j * 3 + i];
    for (i = 0; i < 3; i++) r[9 + i] = -(r[i * 3 + 0] * a[9] + r[i * 3 + 1] * a[10] + r[i * 3 + 2] * a[11]);
    memcpy(out, r, 48);
}
static void QuatToMat34(float *m, const float *q, const float *p)   /* q = x, y, z, w */
{
    float x = q[0], y = q[1], z = q[2], w = q[3];
    m[0] = 1 - 2 * (y * y + z * z); m[1] = 2 * (x * y - w * z);     m[2] = 2 * (x * z + w * y);
    m[3] = 2 * (x * y + w * z);     m[4] = 1 - 2 * (x * x + z * z); m[5] = 2 * (y * z - w * x);
    m[6] = 2 * (x * z - w * y);     m[7] = 2 * (y * z + w * x);     m[8] = 1 - 2 * (x * x + y * y);
    m[9] = p[0]; m[10] = p[1]; m[11] = p[2];
}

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
static void BodyDefault(BodyDesc *bd, float mass, float ix, float iy, float iz)
{
    memset(bd, 0, sizeof *bd);
    Mat34Identity((float *)bd->b, 0, 0, 0);
    F(bd, 0x30) = ix; F(bd, 0x34) = iy; F(bd, 0x38) = iz;
    F(bd, 0x3C) = mass;
    F(bd, 0x58) = 0.4f;   /* wakeUpCounter */
    F(bd, 0x60) = 0.05f;  /* angularDamping */
    F(bd, 0x64) = -1.0f;  /* maxAngularVelocity: default */
    F(bd, 0x70) = -1.0f; F(bd, 0x74) = -1.0f;
    U(bd, 0x78) = 4;      /* solverIterationCount */
    F(bd, 0x7C) = -1.0f;
    F(bd, 0x84) = 3.4e38f;
}
static void ActorDefault(ActorDesc *a, ShapeDesc **shapes, int n, BodyDesc *body, const float *pose)
{
    memset(a, 0, sizeof *a);
    memcpy(a->b, pose, 48);
    P(a, 0x30) = body;
    U(a, 0x54) = 1;
    P(a, 0x5C) = shapes; P(a, 0x60) = shapes + n; P(a, 0x64) = shapes + n;
}

/* ------------------------------------------------------------------ backend globals */
typedef void *(__cdecl *PFN_GrbCreate)(DWORD ver, DWORD a2, void *alloc, void *out, const DWORD *desc, DWORD *err);
typedef void *(__cdecl *PFN_NpCreate)(DWORD ver, void *alloc, void *out, const DWORD *desc, DWORD *err);
typedef int (__cdecl *PFN_InitCooking)(void *alloc, void *out);
typedef int (__cdecl *PFN_Cook)(const void *desc, void *stream);
typedef void *(__cdecl *PFN_GetCookingIf)(DWORD ver);

static HMODULE g_grbDll, g_core284;
static void *g_nx284;          /* PhysX 2.8.4 SDK */
static void *g_grbSdk;         /* GRB SDK singleton */
static PFN_Cook g_cookConvex, g_cookTri;
static PFN_GetCookingIf g_getCookingIf;
static const BYTE *(__cdecl *g_getCookingParams)(void);   /* NxCookingParams: platform, skin width, speed hint */
static char g_cookPath[MAX_PATH];                         /* the cooking DLL in use */
static int g_useShapeCache = 1;                           /* ini [Bridge] ShapeCache, env RRB_NO_SHAPE_CACHE */
static int g_backendOk;

static void *__cdecl HookGetCookingLib(DWORD ver)
{
    void *lib = g_getCookingIf ? g_getCookingIf(ver) : NULL;
    if (!lib && g_getCookingIf && ver != 0x02080100) {
        /* a 2.8.1 cooking DLL (PhysX System Software) refuses 2.8.4: ask for its own version */
        lib = g_getCookingIf(0x02080100);
        Log("GRB asked for the cooking library (version %08lX): refused, 2.8.1 interface -> %p", ver, lib);
        return lib;
    }
    Log("GRB asked for the cooking library (version %08lX) -> %p", ver, lib);
    return lib;
}
static int PatchIat(HMODULE mod, const char *dll, const char *fn, void *hook)
{
    BYTE *base = (BYTE *)mod;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY *dd = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    IMAGE_IMPORT_DESCRIPTOR *imp = (IMAGE_IMPORT_DESCRIPTOR *)(base + dd->VirtualAddress);
    for (; imp->Name; imp++) {
        IMAGE_THUNK_DATA *names, *iat;
        if (_stricmp((char *)(base + imp->Name), dll)) continue;
        names = (IMAGE_THUNK_DATA *)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        iat = (IMAGE_THUNK_DATA *)(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; names++, iat++) {
            DWORD old;
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            if (strcmp((char *)((IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData))->Name, fn)) continue;
            if (!VirtualProtect(&iat->u1.Function, 4, PAGE_READWRITE, &old)) return 0;
            iat->u1.Function = (DWORD)(size_t)hook;
            VirtualProtect(&iat->u1.Function, 4, old, &old);
            return 1;
        }
    }
    return 0;
}
static int HashBytes(const void *data, DWORD size, BYTE digest[32])   /* SHA-256 */
{
    DWORD n = 32;
    return CryptHashCertificate2(L"SHA256", 0, NULL, (const BYTE *)data, size, digest, &n) && n == 32;
}
#include "shape_cache.h"
static const char *PathOr(const char *env, const char *def) { const char *v = getenv(env); return v && *v ? v : def; }

static int LoadCooking(const char *path, DWORD version)
{
    HMODULE module = LoadLibraryExA(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    PFN_InitCooking init;
    PFN_Cook convex, tri;
    PFN_GetCookingIf getInterface;
    if (!module) {
        Log("cooking DLL not loadable: %s (error %lu)", path, GetLastError());
        return 0;
    }
    init = (PFN_InitCooking)GetProcAddress(module, "NxInitCooking");
    convex = (PFN_Cook)GetProcAddress(module, "NxCookConvexMesh");
    tri = (PFN_Cook)GetProcAddress(module, "NxCookTriangleMesh");
    getInterface = (PFN_GetCookingIf)GetProcAddress(module, "NxGetCookingInterface");
    if (!init || !convex || !tri || !getInterface || !getInterface(version) || !init(&g_alloc, &g_out)) {
        Log("cooking DLL %s is unusable for interface %08lX", path, version);
        FreeLibrary(module);
        return 0;
    }
    g_cookConvex = convex;
    g_cookTri = tri;
    g_getCookingIf = getInterface;
    g_getCookingParams = (const BYTE *(__cdecl *)(void))GetProcAddress(module, "NxGetCookingParams");
    strncpy(g_cookPath, path, sizeof g_cookPath - 1);
    Log("cooking: %s", path);
    return 1;
}

static int CookingDigest(HANDLE file, BYTE digest[32])
{
    LARGE_INTEGER size;
    HANDLE mapping;
    const BYTE *bytes;
    DWORD digestSize = 32;
    int ok = 0;
    if (file == INVALID_HANDLE_VALUE || !GetFileSizeEx(file, &size) || size.QuadPart < 1 || size.QuadPart > MAXDWORD)
        return 0;
    mapping = CreateFileMappingA(file, NULL, PAGE_READONLY, 0, 0, NULL);
    if (!mapping) return 0;
    bytes = (const BYTE *)MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
    if (bytes) {
        ok = CryptHashCertificate2(L"SHA256", 0, NULL, bytes, (DWORD)size.QuadPart, digest, &digestSize) &&
             digestSize == 32;
        UnmapViewOfFile(bytes);
    }
    CloseHandle(mapping);
    return ok;
}

static int LoadPrivateCooking281(const char *source)
{
    char dir[MAX_PATH], staged[MAX_PATH], path[MAX_PATH], hex[65];
    BYTE digest[32], actual[32];
    DWORD n = GetTempPathA(sizeof dir, dir), error;
    HANDLE file;
    size_t i;
    int ok;
    if (!n || n >= sizeof dir ||
        n + sizeof "ArkhamPhysXFix\\PhysXCooking281-" + sizeof hex + sizeof ".dll" > sizeof dir) {
        Log("FAILED: no temp folder for the cooking DLL copy");
        return 0;
    }
    strcat(dir, "ArkhamPhysXFix");
    if ((!CreateDirectoryA(dir, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) ||
        !GetTempFileNameA(dir, "RRB", 0, staged)) {
        Log("FAILED: cannot stage a cooking DLL in %s (error %lu)", dir, GetLastError());
        return 0;
    }
    if (!CopyFileA(source, staged, FALSE)) {
        error = GetLastError();
        DeleteFileA(staged);
        Log("FAILED: cannot copy the 2.8.1 cooking DLL from %s (error %lu)", source, error);
        return 0;
    }
    file = CreateFileA(staged, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    ok = CookingDigest(file, digest);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    if (!ok) {
        DeleteFileA(staged);
        Log("FAILED: cannot read the staged cooking DLL from %s", source);
        return 0;
    }

    /* Publish a complete copy at a path specific to these bytes. Another process may
     * already have that copy mapped. Check its contents with writes and renames blocked. */
    for (i = 0; i < sizeof digest; i++) sprintf(hex + i * 2, "%02x", (unsigned)digest[i]);
    snprintf(path, sizeof path, "%s\\PhysXCooking281-%s.dll", dir, hex);
    if (!MoveFileExA(staged, path, MOVEFILE_REPLACE_EXISTING)) DeleteFileA(staged);
    file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    ok = CookingDigest(file, actual) && memcmp(digest, actual, sizeof digest) == 0;
    if (ok) ok = LoadCooking(path, 0x02080100);
    else Log("FAILED: private cooking DLL at %s does not match %s", path, source);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    return ok;
}

static void StartShapeCache(void)
{
    char dir[MAX_PATH], temp[MAX_PATH];
    const char *env = getenv("RRB_SHAPE_CACHE_DIR");
    BYTE digest[32];
    HANDLE file;
    DWORD n;
    int ok;
    if (!g_useShapeCache || getenv("RRB_NO_SHAPE_CACHE")) { Log("shape cache: off"); return; }
    file = CreateFileA(g_cookPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    ok = g_getCookingParams && CookingDigest(file, digest);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    if (!ok) { Log("shape cache: off (cannot identify the cooking DLL)"); return; }
    n = GetTempPathA(sizeof temp, temp);
    if (env && *env) ok = _snprintf(dir, sizeof dir, "%s", env) > 0;
    else ok = n && n < sizeof temp && _snprintf(dir, sizeof dir, "%sArkhamPhysXFix", temp) > 0;
    dir[sizeof dir - 1] = 0;
    ScOpen(digest, ok ? dir : NULL);
}

static int InitBackend(DWORD heapMB)
{
    char cook[MAX_PATH];
    const char *grbPath = PathOr("RRB_GRB_DLL", "C:\\Program Files (x86)\\NVIDIA Corporation\\PhysX\\Engine\\07022E82A068\\GRB_1_x86.dll");
    const char *corePath = PathOr("RRB_PHYSXCORE284", "C:\\Program Files (x86)\\NVIDIA Corporation\\PhysX\\Engine\\549B931E903E\\PhysXCore.dll");
    PFN_NpCreate npCreate; PFN_GrbCreate grbCreate;
    DWORD nxDesc[16] = { 65536, 256, 2048, 0, 1 /* NX_SDKF_NO_HARDWARE */, 32, 0xFFFFFFFF, 0 };
    DWORD sdkDesc[8] = { 0 }, err = 0xFFFFFFFF;

    snprintf(cook, sizeof cook, "%s\\PhysXCooking284.dll", g_dir);
    if (!LoadCooking(PathOr("RRB_COOKING284", cook), 0x02080400)) {
        /* The game has 2.8.1 loaded, so isolate GRB's cooking settings in a private copy. */
        const char *src = PathOr("RRB_COOKING281", "C:\\Program Files (x86)\\NVIDIA Corporation\\PhysX\\Engine\\v2.8.1\\PhysXCooking.dll");
        Log("trying a private copy of the 2.8.1 cooking DLL from %s", src);
        if (!LoadPrivateCooking281(src)) return 0;
    }
    StartShapeCache();

    g_core284 = LoadLibraryExA(corePath, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    npCreate = g_core284 ? (PFN_NpCreate)GetProcAddress(g_core284, "NpCreatePhysicsSDK") : NULL;
    if (!npCreate) { Log("FAILED: PhysX 2.8.4 core not loadable: %s (error %lu)", corePath, GetLastError()); return 0; }
    g_nx284 = npCreate(0x02080400, NULL, &g_out, nxDesc, &err);
    Log("PhysX 2.8.4 SDK (%s) -> %p (error %lu)", corePath, g_nx284, err);
    if (!g_nx284) return 0;

    g_grbDll = LoadLibraryExA(grbPath, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!g_grbDll) { Log("FAILED: GRB_1 not loadable: %s (error %lu)", grbPath, GetLastError()); return 0; }
    if (!PatchIat(g_grbDll, "PhysXLoader.dll", "NxGetCookingLib", (void *)HookGetCookingLib))
        Log("warning: GRB's NxGetCookingLib import not redirected");
    grbCreate = (PFN_GrbCreate)GetProcAddress(g_grbDll, "GrbCreatePhysicsSDK");
    if (!grbCreate) { Log("FAILED: GrbCreatePhysicsSDK missing"); return 0; }
    sdkDesc[0] = heapMB ? heapMB : 128;   /* scene heap MB (APEX keeps the two under 512) */
    sdkDesc[1] = 64;                      /* temp heap MB */
    err = 0xFFFFFFFF;
    g_grbSdk = grbCreate((DWORD)(size_t)g_nx284, 0, &g_alloc, &g_out, sdkDesc, &err);
    Log("GrbCreatePhysicsSDK(heap %lu+%lu MB) -> %p (error %lu)", sdkDesc[0], sdkDesc[1], g_grbSdk, err);
    return g_grbSdk != NULL;
}

/* ------------------------------------------------------------------ objects */
typedef struct Scene Scene;
typedef struct Actor Actor;

enum {
    CULL_UNEXPLAINED, CULL_ACTOR_STATE, CULL_X_MIN, CULL_X_MAX, CULL_Y_MIN, CULL_Y_MAX,
    CULL_Z_MIN, CULL_Z_MAX, CULL_NO_SHAPES, CULL_OWNER_SENTINEL, CULL_REASON_COUNT
};
static const char *const g_cullNames[CULL_REASON_COUNT] = {
    "unexplained", "actor state 2", "below x", "above x", "below y", "above y",
    "below z", "above z", "no shape at release", "owner sentinel at release"
};
static const BYTE *g_apexTypeReturn[2];
static const BYTE *g_apexBoundsPoseReturn[2];

/* RRB shape layout as APEX sees it: +08 owner actor, +44 userData (read/written directly). */
typedef struct Shape {
    void **vt;          /* +00 */
    DWORD type;         /* +04 RRB shape type (2 box, 5 convex) */
    Actor *owner;       /* +08 */
    float local[12];    /* +0C local pose */
    DWORD r3C, r40;     /* +3C, +40 */
    void *userData;     /* +44 */
    float dims[3];      /* +48 box half extents */
    void *grb;          /* GRB shape (NULL until the actor exists in GRB) */
} Shape;
typedef char Shape_owner_at_08[offsetof(Shape, owner) == 0x08 ? 1 : -1];
typedef char Shape_user_at_44[offsetof(Shape, userData) == 0x44 ? 1 : -1];

struct Actor {
    void **vt;
    Scene *scene;
    void *grb;              /* GRB actor; NULL while pending */
    DWORD rrbFlags;         /* bit1: desc flags bit0 (getType 2), bit0: no body */
    int hasBody, kinematic, noGravity;
    float pose[12];         /* last known / creation pose */
    float linVel[3], angVel[3];
    float invMass;
    Shape **shapes; int nShapes, capShapes;
    /* pending creation (built while the GRB scene was simulating) */
    ShapeDesc *pShapes; int nPShapes;
    BodyDesc *pBody;
    int releasePending;
    int index;              /* in scene->actors */
    WORD group; DWORD mask[4];   /* RrbActorDesc +4C / +50: collision group and groups mask */
    float density;          /* RrbActorDesc +44 (force fields with volumetric scaling divide by it) */
    LONG cullFrame;
    int cullReason;
    float cullLimit;
    float cullPosition[3];
    int originOnlyOutside, massOnlyOutside, retainedPastBounds;
};

typedef struct MirrorShape { void *nx, *grb; } MirrorShape;

typedef struct Mirror {     /* a 2.8.1 CPU actor mirrored into GRB */
    void *nx;               /* NxActor* (2.8.1) */
    void *grb;              /* GRB actor */
    int kinematic;
    MirrorShape *shapes;
    int nShapes, capShapes;
    float target[12]; int hasTarget;   /* kinematic: latest CPU pose, applied before the next GRB step */
} Mirror;

typedef struct MeshCache {
    void *src, *dst;
    int convex;
    ULONGLONG geometry;
} MeshCache;

#define STEP_HISTORY 16     /* frames averaged for the real-time debris step */
struct Scene {
    void **vt;
    void *grb;              /* GRB scene */
    void *massScene;        /* isolated 2.8.4 CPU scene for density-derived mass properties */
    int triedMassScene;
    void *game;             /* 2.8.1 NxScene* */
    void **queue;           /* event queue handle {queue*, NpScene*} */
    DWORD lastCpuStep;
    double stepClock;                           /* time of the previous GRB step, ms; 0 = none yet */
    double stepHist[STEP_HISTORY]; int nStepHist, iStepHist;
    int stepReal; LONG stepModeLogs;
    double waitMs, waitMax, stepMs;             /* blocked in GRB's fetch; simulated time (600-frame log) */
    int running;
    CRITICAL_SECTION cs;
    float bounds[6]; int hasBounds;
    float spacing;
    Actor **actors; int nActors, capActors;
    void **convex; int nConvex, capConvex;     /* registered convex meshes (index = id) */
    Mirror *mirror; int nMirror, capMirror;
    MeshCache *meshes; int nMeshes, capMeshes;
    Actor **pending; int nPending, capPending;
    BYTE debugRenderable[64];
    DWORD filterOps[3]; int filterBool; BYTE filter0[16], filter1[16];
    int debugVis, setInt;
    float (*hullExt)[3]; int capHullExt;       /* per convex id: half extents of the hull */
    /* stats */
    LONG frames, statics, kinematics, skippedShapes, records, created, released;
    double simMs, simMax; LARGE_INTEGER simT0;
    /* diagnostics */
    LONG recTypes[256], recErrors, early35, movesApplied, moveErrors, slowInterops;
    LONG apiSetVel, apiSetVelRunning, apiForce, apiForceRunning, apiSetPose, apiCreateShape, apiShapePose;
    LONG cullCounts[CULL_REASON_COUNT], cullLastReport;
    LONG originOnlyOutside, massOnlyOutside;
    LONG retainedPastBounds;
    LONG cpuMassFits, cpuMassFallbacks;
    int descLogged, statDirty;
    struct MaskStat { DWORD kind, shapeType, group, material; DWORD mask[4]; LONG count; float maxExt; } maskStat[128];
    LONG materialLogs; int materialsDirty; float matSeen[64][3]; DWORD matModesSeen[64]; int nMatSeen;
    int nMaskStat;
    /* force fields (forcefield.h): read from the game scene each GRB step */
    int ffBound;            /* 0 not tried, 1 ok, -1 not the expected PhysXCore build */
    FfStats ffStats;
    void *ffSeen[32]; int nFfSeen;
    LONG ffErrors, ffWinSteps, ffWinForces, ffWinActors, ffWinMaskRej, ffWinFalse, ffWinCpuSteps;
    double ffWinAccel, ffWinTime;
    int filterKnown;        /* APEX set the filter ops (the game's: OR, OR, SWAP_AND) */
    DWORD ffMaskSeen[32][4]; LONG ffMaskLogs;
    LONG ffWinPerField[32]; double ffWinAccelPerField[32];
};
enum { MS_STATIC = 0, MS_KINEMATIC = 1, MS_DEBRIS = 2 };

#define MAX_SCENES 8
static Scene *g_scenes[MAX_SCENES];
static LONG g_unimpl;

static void *Grow(void *arr, int *cap, int need, size_t elem)
{
    if (need <= *cap) return arr;
    *cap = need * 2 + 8;
    return realloc(arr, *cap * elem);
}

/* ---- GRB calls (NxScene / NxActor 2.8 order; see NOTES.md) ---- */
typedef void *(TC *PFN_CreateActor)(void *s, void *e, const void *desc);
typedef void (TC *PFN_ReleaseActor)(void *s, void *e, void *a);
typedef void (TC *PFN_Simulate)(void *s, void *e, float dt);
typedef int (TC *PFN_Fetch)(void *s, void *e, DWORD status, int block, DWORD *err);
typedef float *(TC *PFN_GetMat)(void *a, void *e, float *ret);
typedef float *(TC *PFN_GetVec)(void *a, void *e, float *ret);
typedef void (TC *PFN_SetMat)(void *a, void *e, const float *m);
typedef void (TC *PFN_SetVec)(void *a, void *e, const float *v);
typedef void (TC *PFN_ForceAtPos)(void *a, void *e, const float *f, const float *p, int mode, int wake);
typedef void *(TC *PFN_CreateShape)(void *a, void *e, const void *desc);
typedef void (TC *PFN_ReleaseShape)(void *a, void *e, void *shape);
typedef DWORD (TC *PFN_GetNb)(void *a, void *e);
typedef float (TC *PFN_GetMass)(void *a, void *e);
typedef void **(TC *PFN_GetArr)(void *a, void *e);
typedef void *(TC *PFN_CreateMesh)(void *sdk, void *e, void *stream);
#define GRB_ACTOR_GETPOSE 9
#define GRB_ACTOR_SETPOSE 5
#define GRB_ACTOR_MOVEPOSE 13
#define GRB_ACTOR_CREATESHAPE 17
#define GRB_ACTOR_RELEASESHAPE 18
#define GRB_ACTOR_NBSHAPES 19
#define GRB_ACTOR_SHAPES 20
#define GRB_ACTOR_SETLINVEL 56
#define GRB_ACTOR_SETANGVEL 57
#define GRB_ACTOR_GETLINVEL 58
#define GRB_ACTOR_GETANGVEL 59
#define GRB_ACTOR_FORCEATPOS 68
#define GRB_ACTOR_CMASSPOS 43       /* NxActor::getCMassGlobalPosition */
#define GRB_ACTOR_ADDFORCE 72       /* NxActor::addForce(const NxVec3&, NxForceMode, bool wake) */
#define GRB_ACTOR_ADDTORQUE 74
#define GRB_SCENE_SETGRAVITY 5
#define GRB_SCENE_CREATEACTOR 7
#define GRB_SCENE_RELEASEACTOR 8
#define GRB_SCENE_SIMULATE 141
#define GRB_SCENE_FETCH 143
#define NX284_CREATETRIMESH 8
#define NX284_CREATECONVEX 18
#define NX284_CREATE_SCENE 4
#define NX284_RELEASE_SCENE 5

/* Let the CPU SDK calculate mass, principal inertia and the mass-space pose
 * from the same cooked shapes GRB will use. The temporary actor never steps. */
static int FitCpuMass(Scene *sc, ShapeDesc **shapes, int n, float density, BodyDesc *out)
{
    BodyDesc body;
    ActorDesc desc;
    float pose[12], inertia[3], mass;
    void *actor;
    if (!sc->triedMassScene) {
        BYTE sd[0x100] = {0};
        sc->triedMassScene = 1;
        F(sd, 0x2C) = 1.0f / 60.0f;
        U(sd, 0x30) = 2;
        U(sd, 0x80) = 5;
        U(sd, 0x84) = 4;
        U(sd, 0x8C) = 100;
        sc->massScene = ((PFN_CreateActor)VT(g_nx284, NX284_CREATE_SCENE))(g_nx284, 0, sd);
        Log("CPU mass properties scene %s", sc->massScene ? "ready" : "unavailable");
    }
    if (!sc->massScene) return 0;
    BodyDefault(&body, 0, 0, 0, 0);
    Mat34Identity(pose, 0, 0, 0);
    ActorDefault(&desc, shapes, n, &body, pose);
    F(&desc, 0x34) = density;
    actor = ((PFN_CreateActor)VT(sc->massScene, 7))(sc->massScene, 0, &desc);
    if (!actor) return 0;
    ((PFN_GetMat)VT(actor, 39))(actor, 0, pose);       /* getCMassLocalPose */
    mass = ((PFN_GetMass)VT(actor, 46))(actor, 0);
    ((PFN_GetVec)VT(actor, 48))(actor, 0, inertia);     /* getMassSpaceInertiaTensor */
    ((PFN_ReleaseActor)VT(sc->massScene, 8))(sc->massScene, 0, actor);
    if (!(mass > 0 && inertia[0] > 0 && inertia[1] > 0 && inertia[2] > 0)) return 0;
    F(out, 0x3C) = mass;
    memcpy(out->b, pose, sizeof pose);
    memcpy(out->b + 0x30, inertia, sizeof inertia);
    return 1;
}

/* ------------------------------------------------------------------ mesh cooking (2.8.4) */
static struct { long cooked, cached; double cookMs; } g_cookStats;
static double RealMs(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return t.QuadPart * 1000.0 / f.QuadPart;
}

/* Everything the cooked bytes depend on, in front of the points and triangles (shape_cache.h). */
typedef struct {
    DWORD format, convex, nVerts, nTris, flags, matStride, verticalAxis;
    float edgeThreshold;
    DWORD platform; float skinWidth; DWORD speedHint;   /* NxCookingParams now */
    BYTE cookDigest[32];
} CookKeyHead;

/* Cook, or take the same bytes from the shape cache, and create the 2.8.4 mesh. desc is the 2.8
 * cooking descriptor; geo is a malloc'd block: sizeof(CookKeyHead) free bytes, then the packed
 * points and triangles (NULL = don't use the cache). */
static void *CookMesh(int convex, const DWORD *desc, BYTE *geo, DWORD geoSize)
{
    MemStream ms = { g_msVt, 0, 0, 0, 0 };
    PFN_CreateMesh create = (PFN_CreateMesh)VT(g_nx284, convex ? NX284_CREATECONVEX : NX284_CREATETRIMESH);
    BYTE key[32]; int keyed = 0;
    const BYTE *data; DWORD size = 0;
    void *mesh = NULL;
    double t0;
    if (geo && g_sc.on) {
        CookKeyHead *h = (CookKeyHead *)geo;
        const BYTE *params = g_getCookingParams();
        memset(h, 0, sizeof *h);
        h->format = SC_FORMAT; h->convex = convex; h->nVerts = desc[0];
        if (convex) h->flags = desc[6];
        else {
            h->nTris = desc[1]; h->flags = desc[6]; h->matStride = desc[7]; h->verticalAxis = desc[9];
            h->edgeThreshold = *(const float *)&desc[12];
        }
        memcpy(&h->platform, params, 8); h->speedHint = params[8];
        memcpy(h->cookDigest, g_sc.cookDigest, 32);
        keyed = HashBytes(geo, sizeof *h + geoSize, key);
    }
    if (keyed && (data = ScGet(key, &size)) != NULL) {
        ms.buf = (BYTE *)data; ms.size = ms.cap = size;   /* only read */
        mesh = create(g_nx284, 0, &ms);
        if (mesh) { g_cookStats.cached++; return mesh; }
        Log("shape cache: PhysX refused a saved shape; cooking it");
        memset(&ms, 0, sizeof ms); ms.vt = g_msVt;
    }
    t0 = RealMs();
    if ((convex ? g_cookConvex : g_cookTri)(desc, &ms)) {
        mesh = create(g_nx284, 0, &ms);
        if (mesh && keyed) ScPut(key, ms.buf, ms.size);
    }
    g_cookStats.cooked++; g_cookStats.cookMs += RealMs() - t0;
    free(ms.buf);
    return mesh;
}
static void *CookConvexPoints(const BYTE *pts, DWORD n, DWORD stride)
{
    DWORD desc[7]; void *mesh;
    BYTE *geo; float *tmp; DWORD i;
    if (!n || !pts) return NULL;
    if (!stride) stride = 12;
    geo = (BYTE *)malloc(sizeof(CookKeyHead) + n * 12);
    if (!geo) return NULL;
    tmp = (float *)(geo + sizeof(CookKeyHead));
    for (i = 0; i < n; i++) memcpy(tmp + 3 * i, pts + i * stride, 12);
    memset(desc, 0, sizeof desc);
    desc[0] = n; desc[2] = 12; desc[4] = (DWORD)(size_t)tmp;
    desc[6] = 1u << 2;   /* NX_CF_COMPUTE_CONVEX: hull from the points */
    mesh = CookMesh(1, desc, geo, n * 12);
    free(geo);
    return mesh;
}

/* NxTriangleMeshDesc 2.8: +0 numVerts, +4 numTris, +8 pointStride, +C triStride, +10 points,
 * +14 triangles, +18 flags (2 = 16-bit indices), +1C materialIndexStride, +20 materialIndices,
 * +24 heightFieldVerticalAxis, +28 extent, +2C pmap, +30 convexEdgeThreshold. GRB needs
 * per-triangle materials and heightFieldVerticalAxis 0xFF (NOTES.md "Triangle-mesh level"). */
static void *CookTriangles(const DWORD *src)
{
    DWORD desc[13]; void *mesh;
    DWORD nv = src[0], nt = src[1], i, tri = (src[6] & 2) ? 6 : 12, geoSize = nv * 12 + nt * tri;
    WORD *mats; BYTE *geo, *g;
    if (!nv || !nt || !src[4] || !src[5]) return NULL;
    mats = (WORD *)calloc(nt, 2);
    memset(desc, 0, sizeof desc);
    desc[0] = nv; desc[1] = nt; desc[2] = src[2] ? src[2] : 12; desc[3] = src[3] ? src[3] : 12;
    desc[4] = src[4]; desc[5] = src[5]; desc[6] = src[6] & 2;   /* keep only 16-bit-indices */
    desc[7] = 2; desc[8] = (DWORD)(size_t)mats;
    desc[9] = 0xFF;
    *(float *)&desc[12] = 0.001f;
    geo = (BYTE *)malloc(sizeof(CookKeyHead) + geoSize);
    if (geo) {
        g = geo + sizeof(CookKeyHead);
        for (i = 0; i < nv; i++, g += 12) memcpy(g, (const BYTE *)(size_t)desc[4] + i * desc[2], 12);
        for (i = 0; i < nt; i++, g += tri) memcpy(g, (const BYTE *)(size_t)desc[5] + i * desc[3], tri);
    }
    mesh = CookMesh(0, desc, geo, geoSize);
    free(geo); free(mats);
    return mesh;
}

static ULONGLONG HashMeshRows(ULONGLONG hash, const BYTE *data, DWORD count, DWORD stride, DWORD size)
{
    DWORD i, j;
    for (i = 0; i < count; i++, data += stride)
        for (j = 0; j < size; j++)
            hash = (hash ^ data[j]) * 1099511628211ULL;
    return hash;
}

/* PhysX recycles mesh object addresses while the scene is live. Check the
 * type and the geometry used by the cooker before reusing a converted mesh. */
static void *ConvertGameMesh(Scene *sc, void *src, int convex)
{
    int i;
    DWORD d[16], vertexStride, indexSize, triStride;
    ULONGLONG geometry;
    void *dst = NULL;
    long cached = g_cookStats.cached;
    double t0 = RealMs();
    static long hullLines;
    if (!src) return NULL;
    memset(d, 0, sizeof d);
    __try {
        ((int (TC *)(void *, void *, void *))VT(src, 0))(src, 0, d);   /* saveToDesc */
        vertexStride = d[2] ? d[2] : 12;
        indexSize = (d[6] & 2) ? 6 : 12;
        triStride = d[3] ? d[3] : 12;
        if (!d[0] || !d[4] || vertexStride < 12 ||
            (!convex && (!d[1] || !d[5] || triStride < indexSize))) return NULL;
        geometry = HashMeshRows(14695981039346656037ULL, (const BYTE *)d, 1, 0, sizeof(DWORD));
        geometry = HashMeshRows(geometry, (const BYTE *)(size_t)d[4], d[0], vertexStride, 12);
        if (!convex) {
            DWORD topology[2] = { d[1], indexSize };
            geometry = HashMeshRows(geometry, (const BYTE *)topology, 1, 0, sizeof topology);
            geometry = HashMeshRows(geometry, (const BYTE *)(size_t)d[5], d[1], triStride, indexSize);
        }
        for (i = 0; i < sc->nMeshes; i++) {
            const MeshCache *m = &sc->meshes[i];
            if (m->src == src && m->convex == convex && m->geometry == geometry) return m->dst;
        }
        dst = convex ? CookConvexPoints((const BYTE *)(size_t)d[4], d[0], vertexStride) : CookTriangles(d);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("mesh %p: exception while converting", src);
        return NULL;
    }
    /* hundreds of hulls can arrive in one frame, and every log line is written out at once */
    if (convex && (!dst || hullLines < 20)) { hullLines++; Log("game convex mesh %p (%lu verts) -> 2.8.4 %p", src, d[0], dst); }
    if (!convex) Log("game triangle mesh %p (%lu verts, %lu tris) -> 2.8.4 %p (%s, %.1f ms)", src, d[0], d[1], dst,
                     g_cookStats.cached > cached ? "from the shape cache" : "cooked", RealMs() - t0);
    if (dst) {
        MeshCache entry = { src, dst, convex, geometry };
        sc->meshes = (MeshCache *)Grow(sc->meshes, &sc->capMeshes, sc->nMeshes + 1, sizeof(MeshCache));
        sc->meshes[sc->nMeshes++] = entry;
    }
    return dst;
}

/* ------------------------------------------------------------------ vtables (filled below) */
static void *g_sdkVt[8], *g_sceneVt[28], *g_actorVt[18], *g_shapeVt[6];
static struct { void **vt; } g_sdk = { g_sdkVt };

static int SceneValid(Scene *s)
{
    int i;
    for (i = 0; i < MAX_SCENES; i++) if (g_scenes[i] == s && s) return 1;
    return 0;
}

/* ------------------------------------------------------------------ actors */
static void ActorRefreshPose(Actor *a)
{
    if (a->grb) ((PFN_GetMat)VT(a->grb, GRB_ACTOR_GETPOSE))(a->grb, 0, a->pose);
}

/* GRB shapes of a freshly created actor -> our Shape wrappers, in creation order */
static void BindShapes(Actor *a)
{
    DWORD n = ((PFN_GetNb)VT(a->grb, GRB_ACTOR_NBSHAPES))(a->grb, 0), i;
    void **arr = ((PFN_GetArr)VT(a->grb, GRB_ACTOR_SHAPES))(a->grb, 0);
    for (i = 0; i < n && (int)i < a->nShapes; i++) a->shapes[i]->grb = arr ? arr[i] : NULL;
}

static void Materialize(Actor *a)
{
    Scene *sc = a->scene;
    ShapeDesc **list; ActorDesc ad; int i;
    if (a->grb || !a->nPShapes) return;
    list = (ShapeDesc **)_alloca(sizeof(ShapeDesc *) * a->nPShapes);
    for (i = 0; i < a->nPShapes; i++) list[i] = &a->pShapes[i];
    if (a->pBody) {   /* velocities set while pending */
        memcpy(a->pBody->b + 0x40, a->linVel, 12);
        memcpy(a->pBody->b + 0x4C, a->angVel, 12);
    }
    ActorDefault(&ad, list, a->nPShapes, a->pBody, a->pose);
    a->grb = ((PFN_CreateActor)VT(sc->grb, GRB_SCENE_CREATEACTOR))(sc->grb, 0, &ad);
    if (!a->grb) Log("GRB createActor returned NULL (%d shapes, body %p)", a->nPShapes, (void *)a->pBody);
    else BindShapes(a);
    free(a->pShapes); a->pShapes = NULL; a->nPShapes = 0;
    free(a->pBody); a->pBody = NULL;
}

/* kinematic proxies: one moveGlobalPose each per GRB step, to the latest CPU pose */
static void ApplyMoves(Scene *sc)
{
    int i;
    if (sc->frames == 0) { sc->early35++; return; }   /* GRB has never stepped: keep the targets */
    for (i = 0; i < sc->nMirror; i++) {
        Mirror *m = &sc->mirror[i];
        if (!m->hasTarget) continue;
        m->hasTarget = 0;
        __try { ((PFN_SetMat)VT(m->grb, GRB_ACTOR_MOVEPOSE))(m->grb, 0, m->target); sc->movesApplied++; }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            if (++sc->moveErrors <= 5) Log("exception in GRB moveGlobalPose (mirror of %p)", m->nx);
        }
    }
}

static void FlushPending(Scene *sc)
{
    int i;
    for (i = 0; i < sc->nPending; i++) {
        Actor *a = sc->pending[i];
        if (a->releasePending) {   /* released before it ever existed in GRB */
            if (a->grb) ((PFN_ReleaseActor)VT(sc->grb, GRB_SCENE_RELEASEACTOR))(sc->grb, 0, a->grb);
            a->grb = NULL;
            free(a->pShapes); free(a->pBody);
            { int k; for (k = 0; k < a->nShapes; k++) free(a->shapes[k]); }
            free(a->shapes); free(a);
            continue;
        }
        Materialize(a);
    }
    sc->nPending = 0;
}

/* RRB shape desc (>= 0x48): +00 localPose, +30 type (2 box, 5 convex), +34 userData,
 * +38 box half extents, +3C convex mesh id. -> GRB shape desc. Returns 0 if unsupported. */
static int ConvertRrbShape(Scene *sc, const BYTE *rs, ShapeDesc *gs, Shape *wrap, float *vol, float *ext)
{
    DWORD type = U(rs, 0x30);
    memset(wrap, 0, sizeof *wrap);
    wrap->vt = g_shapeVt; wrap->type = type;
    memcpy(wrap->local, rs, 48);
    wrap->userData = P(rs, 0x34);
    if (type == NX_SHAPE_BOX) {
        ShapeBase(gs, NX_SHAPE_BOX);
        memcpy(gs->b + 0x08, rs, 48);
        F(gs, 0x6C) = F(rs, 0x38); F(gs, 0x70) = F(rs, 0x3C); F(gs, 0x74) = F(rs, 0x40);
        memcpy(wrap->dims, rs + 0x38, 12);
        *vol = 8 * F(rs, 0x38) * F(rs, 0x3C) * F(rs, 0x40);
        ext[0] = F(rs, 0x38); ext[1] = F(rs, 0x3C); ext[2] = F(rs, 0x40);
        return 1;
    }
    if (type == NX_SHAPE_CONVEX) {
        int id = (int)U(rs, 0x3C);
        void *mesh = id >= 0 && id < sc->nConvex ? sc->convex[id] : NULL;
        if (!mesh) { LOG_LIMITED(sc->skippedShapes, 20, "convex shape with unknown mesh id %d", id); return 0; }
        ShapeBase(gs, NX_SHAPE_CONVEX);
        memcpy(gs->b + 0x08, rs, 48);
        P(gs, 0x6C) = mesh;
        *vol = 0; ext[0] = ext[1] = ext[2] = 0;   /* filled by the caller from the hull bounds */
        return 1;
    }
    LOG_LIMITED(sc->skippedShapes, 20, "RRB shape type %lu not supported yet", type);
    return 0;
}

/* NxShapeDesc +58: NxGroupsMask (bits0..3). GRB_1 implements PhysX's groups-mask filtering (scene
 * slots 55-58 set ops / bool / constants, read again at GRB+1095D9); the game (UE3) depends on it:
 * ops (OR, OR, SWAP_AND), bool true, constants 0 -> shapes collide iff
 * (A.bits0 & B.bits2) | (A.bits1 & B.bits3) | (A.bits2 & B.bits0) | (A.bits3 & B.bits1) != 0. */
static int g_noFilter = -1, g_noComFix, g_bodyNoGravity = 1, g_noFields, g_ffNoMask;
/* v0.4.0 stock GPU rules: RRB_CPU_CULL (bounds test on the centre of mass, as APEX's CPU path),
 * RRB_CPU_TIME (step with the CPU scene's elapsed time), RRB_NOSLEEPFIX (GRB's default sleeping) */
static int g_cpuCull, g_cpuTime, g_noSleepFix, g_keepWeightlessDebris;
/* v0.4.8: APEX steps the GPU debris by a fixed 1/60 s once per rendered frame, which is right at the
 * game's 62 fps cap but makes debris run twice as fast at 120 fps. Above about 64 fps the bridge
 * steps by the measured frame time instead. At or below that the stock 1/60 is kept exactly.
 * ini [Bridge] RealTimeDebrisSpeed, env RRB_FIXED_STEP = always 1/60. */
static int g_realTimeStep = 1;
static double g_testClockMs = -1;   /* rrbdrive's virtual clock (RrbDebugSetClock); < 0 = real time */
#define STEP_STOCK_MS 15.5          /* mean frame time from which the stock 1/60 step is used */
/* APEX's CPU chunks use sleep energy 0.5. GRB measures it about 4x lower: 2.0 on GRB gives the same
 * cut-off drift speed as PhysX 2.8.1 at 0.5 (about 0.085/s; calibrated with rrbdrive). Env RRB_SLEEP_ENERGY. */
static float g_sleepEnergy = 2.0f;
/* Contact material for every GRB shape (GRB material 0). The original RRB.dll ignores the game's
 * materials; its solver's only contact parameters are fixed scene defaults (RrbSceneInternal +874..+880:
 * 0, 0.5, 0.5, -2, read as restitution 0, friction 0.5/0.5, bounce threshold -2; HANDOVER.md).
 * Env RRB_MATERIAL="dynamic,static,restitution" (v0.4.1 and earlier: "0.5,0.6,0.1"). */
static float g_matDynamic = 0.5f, g_matStatic = 0.5f, g_matRestitution = 0.0f;   /* env RRB_NOFILTER / RRB_NOCOMFIX / RRB_BODY_GRAVITY / RRB_NOFIELDS / RRB_FF_NOMASK */
static void SetShapeMask(ShapeDesc *gs, const void *mask)
{
    if (g_noFilter < 0) g_noFilter = getenv("RRB_NOFILTER") != NULL;
    if (!g_noFilter && mask) memcpy(gs->b + 0x58, mask, 16);
}

/* diagnostics: what kinds of shapes the game hands us (kind, type, group, mask) */
static void NoteMask(Scene *sc, DWORD kind, DWORD type, DWORD group, DWORD material, const DWORD *mask, float ext)
{
    int i;
    for (i = 0; i < sc->nMaskStat; i++) {
        struct MaskStat *m = &sc->maskStat[i];
        if (m->kind == kind && m->shapeType == type && m->group == group && m->material == material && !memcmp(m->mask, mask, 16)) {
            m->count++; if (ext > m->maxExt) m->maxExt = ext; return;
        }
    }
    if (sc->nMaskStat < 128) {
        struct MaskStat *m = &sc->maskStat[sc->nMaskStat++];
        m->kind = kind; m->shapeType = type; m->group = group; m->material = material; memcpy(m->mask, mask, 16); m->count = 1; m->maxExt = ext;
        sc->statDirty = 1;
    }
}
static void DumpMaskStats(Scene *sc)
{
    static const char *kinds[] = { "static", "kinematic", "debris" };
    int i;
    sc->statDirty = 0;
    Log("scene %p shape kinds (kind, shape type, group, game material, groupsMask bits0-3: count, largest extent):", (void *)sc);
    for (i = 0; i < sc->nMaskStat; i++) {
        struct MaskStat *m = &sc->maskStat[i];
        if (m->material == 0xFFFF)
            Log("   %-9s type %lu group %2lu material -  mask %08lX %08lX %08lX %08lX: %ld, %.2f", kinds[m->kind], m->shapeType, m->group,
                m->mask[0], m->mask[1], m->mask[2], m->mask[3], m->count, m->maxExt);
        else
            Log("   %-9s type %lu group %2lu material %2lu mask %08lX %08lX %08lX %08lX: %ld, %.2f", kinds[m->kind], m->shapeType, m->group,
                m->material, m->mask[0], m->mask[1], m->mask[2], m->mask[3], m->count, m->maxExt);
    }
}
static float ShapeExt(const ShapeDesc *gs)
{
    switch (U(gs, 0x04)) {
    case NX_SHAPE_BOX: { float a = F(gs, 0x6C), b = F(gs, 0x70), c = F(gs, 0x74); return a > b ? (a > c ? a : c) : (b > c ? b : c); }
    case NX_SHAPE_SPHERE: return F(gs, 0x6C);
    case NX_SHAPE_CAPSULE: return F(gs, 0x6C) + F(gs, 0x70) * 0.5f;
    }
    return 0;
}

/* RrbScene slot 0: createActor(RrbActorDesc*). Desc (0x64): +00/+04 vector<shapeDesc*>, +10 pose,
 * +40 body*, +44 density, +48 flags, +4C group, +50 groupsMask, +60 spacing. Body (0x44):
 * +00 massLocalPose, +30 mass, +34 linVel, +40 flags (0x80 kinematic, 0x01 no gravity). */
static Actor *CreateActorFromDesc(Scene *sc, const BYTE *d)
{
    BYTE **sb = (BYTE **)P(d, 0x00), **se = (BYTE **)P(d, 0x04);
    const BYTE *body = (const BYTE *)P(d, 0x40);
    int n = sb && se > sb ? (int)(se - sb) : 0, i, ok = 0;
    Actor *a = (Actor *)calloc(1, sizeof(Actor));
    float totalVol = 0, ext[3] = { 0, 0, 0 }, hullCentre[3] = { 0, 0, 0 };
    int hasCentre = 0, hasConvex = 0;
    a->vt = g_actorVt; a->scene = sc;
    memcpy(a->pose, d + 0x10, 48);
    a->hasBody = body != NULL;
    a->rrbFlags = ((U(d, 0x48) & 1) ? 2 : 0) | (body ? 0 : 1);
    a->group = W(d, 0x4C); memcpy(a->mask, d + 0x50, 16);
    a->density = F(d, 0x44);
    a->pShapes = (ShapeDesc *)calloc(n ? n : 1, sizeof(ShapeDesc));
    a->shapes = (Shape **)calloc(n ? n : 1, sizeof(Shape *)); a->capShapes = n ? n : 1;
    if (sc->descLogged < 25) {   /* diagnostics: the first descs APEX sends */
        sc->descLogged++;
        Log("RRB actor desc #%d: %d shapes, pos (%.2f, %.2f, %.2f), density %.3f, flags %lX, group %u, mask %08lX %08lX %08lX %08lX, +60 %.3f",
            sc->descLogged, n, F(d, 0x34), F(d, 0x38), F(d, 0x3C), F(d, 0x44), U(d, 0x48), W(d, 0x4C),
            U(d, 0x50), U(d, 0x54), U(d, 0x58), U(d, 0x5C), F(d, 0x60));
        if (body) Log("   body: mass %.4f, flags %lX, linVel (%.2f, %.2f, %.2f), massLocalPose rows (%.2f %.2f %.2f) (%.2f %.2f %.2f) (%.2f %.2f %.2f) t (%.3f %.3f %.3f)",
            F(body, 0x30), U(body, 0x40), F(body, 0x34), F(body, 0x38), F(body, 0x3C),
            F(body, 0), F(body, 4), F(body, 8), F(body, 12), F(body, 16), F(body, 20), F(body, 24), F(body, 28), F(body, 32),
            F(body, 36), F(body, 40), F(body, 44));
        for (i = 0; i < n && i < 3; i++)
            Log("   shape %d: type %lu, local t (%.3f, %.3f, %.3f), +38 %.3f +3C %.3f/%lu +40 %.3f, userData %p", i, U(sb[i], 0x30),
                F(sb[i], 36), F(sb[i], 40), F(sb[i], 44), F(sb[i], 0x38), F(sb[i], 0x3C), U(sb[i], 0x3C), F(sb[i], 0x40), P(sb[i], 0x34));
    }
    for (i = 0; i < n; i++) {
        Shape tmp; float vol = 0, e[3] = { 0, 0, 0 };
        if (!ConvertRrbShape(sc, sb[i], &a->pShapes[a->nPShapes], &tmp, &vol, e)) continue;
        SetShapeMask(&a->pShapes[a->nPShapes], a->mask);
        if (tmp.type == NX_SHAPE_CONVEX) {
            int id = (int)U(sb[i], 0x3C);
            hasConvex = 1;
            if (id >= 0 && id < sc->capHullExt) {
                memcpy(e, sc->hullExt[id * 2], 12); vol = 8 * e[0] * e[1] * e[2] * 0.6f;
                if (!ok) memcpy(hullCentre, sc->hullExt[id * 2 + 1], 12);   /* first shape: centre of mass guess */
                hasCentre = !ok;
            }
        }
        NoteMask(sc, MS_DEBRIS, tmp.type, a->group, 0xFFFF, a->mask, e[0] > e[1] ? (e[0] > e[2] ? e[0] : e[2]) : (e[1] > e[2] ? e[1] : e[2]));
        totalVol += vol;
        if (e[0] > ext[0]) ext[0] = e[0];
        if (e[1] > ext[1]) ext[1] = e[1];
        if (e[2] > ext[2]) ext[2] = e[2];
        a->shapes[a->nShapes] = (Shape *)malloc(sizeof(Shape));
        *a->shapes[a->nShapes] = tmp;
        a->shapes[a->nShapes]->owner = a;
        a->nShapes++; a->nPShapes++; ok++;
    }
    if (!ok) { free(a->pShapes); free(a->shapes); free(a); return NULL; }
    if (body) {
        float mass = F(body, 0x30), density = F(d, 0x44) > 0 ? F(d, 0x44) : 1.0f;
        float ix, iy, iz;
        if (!(mass > 0)) mass = density * (totalVol > 0 ? totalVol : 1e-3f);
        ix = mass / 3.0f * (ext[1] * ext[1] + ext[2] * ext[2]);
        iy = mass / 3.0f * (ext[0] * ext[0] + ext[2] * ext[2]);
        iz = mass / 3.0f * (ext[0] * ext[0] + ext[1] * ext[1]);
        if (!(ix > 0)) ix = iy = iz = mass * 0.01f;
        a->pBody = (BodyDesc *)malloc(sizeof(BodyDesc));
        BodyDefault(a->pBody, mass, ix, iy, iz);
        memcpy(a->pBody->b, body, 48);                       /* massLocalPose */
        {   /* a zero / non-rotation massLocalPose (seen as all zeros from Particles?) -> identity rotation */
            const float *r = (const float *)body; int k; float dl = 0;
            for (k = 0; k < 3; k++) dl += fabsf(r[k * 3] * r[k * 3] + r[k * 3 + 1] * r[k * 3 + 1] + r[k * 3 + 2] * r[k * 3 + 2] - 1.0f);
            if (dl > 0.01f) { float *m = (float *)a->pBody->b; memset(m, 0, 36); m[0] = m[4] = m[8] = 1.0f; }
            /* one convex chunk whose hull sits away from the actor origin (Destructible chunks are in
             * the whole object's frame) and no centre of mass given: put it at the hull centre, as
             * PhysX would compute it from the shape */
            if (hasCentre && ok == 1 && !g_noComFix && fabsf(r[9]) + fabsf(r[10]) + fabsf(r[11]) < 1e-6f) {
                const float *lp = (const float *)sb[0], *c = hullCentre; float *t = (float *)a->pBody->b + 9;
                for (k = 0; k < 3; k++) t[k] = lp[k * 3] * c[0] + lp[k * 3 + 1] * c[1] + lp[k * 3 + 2] * c[2] + lp[9 + k];
            }
        }
        memcpy(a->linVel, body + 0x34, 12);
        if (U(body, 0x40) & 0x80) { U(a->pBody, 0x6C) |= NX_BF_KINEMATIC; a->kinematic = 1; a->rrbFlags |= 1; }
        /* Body flag bit 0 is NX_BF_DISABLE_GRAVITY (APEX: 0x901 / 0x981 on the dream-sequence
         * debris). On the CPU, PhysX 2.8.1 honours it and the debris is moved only by the game's
         * force fields (CPU reference runs v0.14-v0.16). v0.1-v0.2.1 honoured it without the
         * fields, so the debris just floated; v0.2.2 ignored it, like the original RRB's own
         * per-body flag word, so the debris fell. v0.3 honours it and applies the force fields
         * (FieldsApply). Env RRB_BODY_GRAVITY ignores it again. */
        a->noGravity = (U(body, 0x40) & 0x01) && g_bodyNoGravity;
        if (a->noGravity) U(a->pBody, 0x6C) |= NX_BF_DISABLE_GRAVITY;
        if (hasConvex && F(body, 0x30) == 0 && a->density > 0) {
            /* APEX_Destructible's density-derived chunks on the game's CPU path. */
            F(a->pBody, 0x5C) = 0.01f;
            F(a->pBody, 0x60) = 0.0f;
            if (!g_noSleepFix) {   /* APEX's CPU chunks: energy sleep test, same cut-off as their 0.5 (v0.4.0) */
                U(a->pBody, 0x6C) |= NX_BF_ENERGY_SLEEP_TEST;
                F(a->pBody, 0x7C) = g_sleepEnergy;
            }
        }
        if (hasConvex && F(body, 0x30) == 0 && a->density > 0 && !g_noComFix) {
            ShapeDesc **list = (ShapeDesc **)_alloca(a->nPShapes * sizeof *list);
            for (i = 0; i < a->nPShapes; i++) list[i] = &a->pShapes[i];
            if (FitCpuMass(sc, list, a->nPShapes, a->density, a->pBody)) {
                mass = F(a->pBody, 0x3C);
                sc->cpuMassFits++;
            } else sc->cpuMassFallbacks++;
        }
        a->invMass = 1.0f / mass;
    }
    sc->actors = (Actor **)Grow(sc->actors, &sc->capActors, sc->nActors + 1, sizeof(Actor *));
    a->index = sc->nActors; sc->actors[sc->nActors++] = a;
    if (sc->running) {   /* the GRB scene is stepping: create it before the next simulate */
        sc->pending = (Actor **)Grow(sc->pending, &sc->capPending, sc->nPending + 1, sizeof(Actor *));
        sc->pending[sc->nPending++] = a;
    } else Materialize(a);
    sc->created++;
    return a;
}

static void RemoveFromScene(Scene *sc, Actor *a)
{
    int i = a->index;
    if (i >= 0 && i < sc->nActors && sc->actors[i] == a) {
        sc->actors[i] = sc->actors[--sc->nActors];
        sc->actors[i]->index = i;
    }
    a->index = -1;
}

static void ReleaseActorNow(Scene *sc, Actor *a)
{
    int k;
    RemoveFromScene(sc, a);
    for (k = 0; k < sc->nPending; k++) if (sc->pending[k] == a) {   /* never materialized */
        a->releasePending = 1; return;
    }
    if (a->grb) ((PFN_ReleaseActor)VT(sc->grb, GRB_SCENE_RELEASEACTOR))(sc->grb, 0, a->grb);
    for (k = 0; k < a->nShapes; k++) free(a->shapes[k]);
    free(a->shapes); free(a->pShapes); free(a->pBody); free(a);
    sc->released++;
}

/* ---- RrbActor vtable (18 slots; ret sizes from RRB.dll) ---- */
static void *TC RA_dtor(Actor *a, void *e, unsigned f) { return a; }                                   /* 0, ret 4 */
static DWORD TC RA_getNbShapes(Actor *a, void *e) { return a->nShapes; }                                /* 1 */
static Shape **TC RA_getShapes(Actor *a, void *e) { return a->shapes; }                                 /* 2 */
static Shape *TC RA_createShape(Actor *a, void *e, const BYTE *desc)                                    /* 3, ret 4 */
{
    Scene *sc = a->scene; ShapeDesc gs; Shape tmp, *s; float vol, ext[3];
    if (!ConvertRrbShape(sc, desc, &gs, &tmp, &vol, ext)) return NULL;
    SetShapeMask(&gs, a->mask);
    sc->apiCreateShape++;
    s = (Shape *)malloc(sizeof(Shape)); *s = tmp; s->owner = a;
    a->shapes = (Shape **)Grow(a->shapes, &a->capShapes, a->nShapes + 1, sizeof(Shape *));
    a->shapes[a->nShapes++] = s;
    if (a->grb) s->grb = ((PFN_CreateShape)VT(a->grb, GRB_ACTOR_CREATESHAPE))(a->grb, 0, &gs);
    else {
        a->pShapes = (ShapeDesc *)realloc(a->pShapes, (a->nPShapes + 1) * sizeof(ShapeDesc));
        a->pShapes[a->nPShapes++] = gs;
    }
    return s;
}
static void TC RA_releaseShape(Actor *a, void *e, Shape *s)                                             /* 4, ret 4 */
{
    int i;
    for (i = 0; i < a->nShapes; i++) if (a->shapes[i] == s) {
        if (a->grb && s->grb) ((PFN_ReleaseShape)VT(a->grb, GRB_ACTOR_RELEASESHAPE))(a->grb, 0, s->grb);
        a->shapes[i] = a->shapes[--a->nShapes];
        free(s);
        return;
    }
}
static void TC RA_setGlobalPose(Actor *a, void *e, const float *m)                                      /* 5, ret 4 */
{
    memcpy(a->pose, m, 48);
    a->scene->apiSetPose++;
    if (a->grb) ((PFN_SetMat)VT(a->grb, a->kinematic ? GRB_ACTOR_MOVEPOSE : GRB_ACTOR_SETPOSE))(a->grb, 0, m);
}
static void TC RA_setLinVel(Actor *a, void *e, const float *v)                                          /* 6, ret 4 */
{
    memcpy(a->linVel, v, 12);
    a->scene->apiSetVel++; if (a->scene->running) a->scene->apiSetVelRunning++;
    if (a->grb) ((PFN_SetVec)VT(a->grb, GRB_ACTOR_SETLINVEL))(a->grb, 0, v);
}
static void TC RA_setAngVel(Actor *a, void *e, const float *v)                                          /* 7, ret 4 */
{
    memcpy(a->angVel, v, 12);
    if (a->grb) ((PFN_SetVec)VT(a->grb, GRB_ACTOR_SETANGVEL))(a->grb, 0, v);
}
static void TC RA_addForceAtPos(Actor *a, void *e, const float *f, const float *p, int mode, int wake)  /* 8, ret 10h */
{
    /* GRB_1 honours NX_FORCE (0) and NX_IMPULSE (1) but silently drops NX_VELOCITY_CHANGE (2)
     * (measured): mass-scale the velocity modes. 2/4 -> impulse, 3 -> impulse, 5 (acceleration) -> force */
    float g[3]; int gm = mode;
    a->scene->apiForce++; if (a->scene->running) a->scene->apiForceRunning++;
    if (a->grb && mode >= 2 && mode <= 5) {
        float m = (mode != 3 && a->invMass > 0) ? 1.0f / a->invMass : 1.0f;
        g[0] = f[0] * m; g[1] = f[1] * m; g[2] = f[2] * m;
        gm = mode == 5 ? 0 : 1;
        f = g;
    }
    if (a->grb) ((PFN_ForceAtPos)VT(a->grb, GRB_ACTOR_FORCEATPOS))(a->grb, 0, f, p, gm, wake & 0xFF);
    else if (mode == 1 || mode == 2) {   /* pending: fold an impulse / velocity change into the start velocity */
        float k = mode == 1 ? a->invMass : 1.0f;
        a->linVel[0] += f[0] * k; a->linVel[1] += f[1] * k; a->linVel[2] += f[2] * k;
    }
}
static int TC RA_getType(Actor *a, void *e)                                                             /* 9 */
{
    if (a->rrbFlags & 2) return 2;
    return (~a->rrbFlags) & 1;
}

static int BoundsReason(const BYTE *owner, const float *position, float *limit)
{
    int axis;
    for (axis = 0; axis < 3; axis++) {
        float offset = F(owner, 0x1C8 + 4 * axis);
        float local = position[axis] - offset;
        float low = F(owner, 0x298 + 4 * axis), high = F(owner, 0x2A4 + 4 * axis);
        if (local < low || local > high) {
            *limit = offset + (local < low ? low : high);
            return CULL_X_MIN + axis * 2 + (local > high);
        }
    }
    return CULL_UNEXPLAINED;
}

static int RetainWeightlessDebris(Actor *a, const BYTE *owner, float *boundsInput)
{
    float inside[3], unusedLimit;
    int axis;
    if (!g_keepWeightlessDebris || !a->noGravity || !a->grb || !(a->mask[0] & APEX_DEBRIS_CHANNEL))
        return 0;
    for (axis = 0; axis < 3; axis++) {
        float offset = F(owner, 0x1C8 + 4 * axis);
        float low = F(owner, 0x298 + 4 * axis), high = F(owner, 0x2A4 + 4 * axis);
        inside[axis] = offset + 0.5f * low + 0.5f * high;
        if (!_finite(a->cullPosition[axis]) || !_finite(inside[axis]) || !(low <= high)) return 0;
    }
    if (BoundsReason(owner, inside, &unusedLimit) != CULL_UNEXPLAINED) return 0;

    /* APEX reads this scratch translation only for the bounds comparison.
     * Simulation and rendering continue to use the real actor pose. */
    memcpy(boundsInput, inside, sizeof inside);
    if (!a->retainedPastBounds) {
        a->retainedPastBounds = 1;
        a->scene->retainedPastBounds++;
    }
    return 1;
}

/* APEX passes the owning destructible in EBP. Both lists have already copied
 * the origin to scratch floats on their verified stack layouts. */
static __declspec(noinline) int __stdcall TraceActorType(Actor *a, const BYTE *returnAddress, const BYTE *owner, BYTE *apexStack)
{
    int type = RA_getType(a, NULL);
    if (returnAddress != g_apexTypeReturn[0] && returnAddress != g_apexTypeReturn[1]) return type;
    a->cullFrame = a->scene->frames;
    a->cullReason = CULL_UNEXPLAINED;
    if (type == 2) a->cullReason = CULL_ACTOR_STATE;
    else if (owner[0x2B8] & 0x80) {
        float originLimit;
        int originOutside = BoundsReason(owner, a->pose + 9, &originLimit) != CULL_UNEXPLAINED;
        a->cullReason = BoundsReason(owner, a->cullPosition, &a->cullLimit);
        if (type == 1 && a->cullReason != CULL_UNEXPLAINED &&
            RetainWeightlessDebris(a, owner, (float *)(apexStack + (returnAddress == g_apexTypeReturn[0] ? 0x2C : 0x38)))) {
            a->cullReason = CULL_UNEXPLAINED;
            return type;
        }
        if (originOutside && a->cullReason == CULL_UNEXPLAINED && !a->originOnlyOutside) {
            a->originOnlyOutside = 1;
            a->scene->originOnlyOutside++;
        } else if (!originOutside && a->cullReason != CULL_UNEXPLAINED && !a->massOnlyOutside) {
            a->massOnlyOutside = 1;
            a->scene->massOnlyOutside++;
        }
    }
    return type;
}

static __declspec(naked) int TC RA_getTypeTraced(Actor *a, void *unused)
{
    __asm {
        lea eax, [esp + 4]
        push eax
        push ebp
        push dword ptr [esp + 8]
        push ecx
        call TraceActorType
        ret
    }
}

static void BindApexBounds(void)
{
    const BYTE *module = (const BYTE *)GetModuleHandleA("APEX_Destructible.dll");
    /* Signature from the pose return through the bounds flag test, for each chunk list.
     * Each call's pose buffer is used only to copy its translation for the bounds test. */
    static const BYTE first[] = {
        0xD9, 0x40, 0x24, 0x83, 0xC0, 0x24, 0xD9, 0x5C, 0x24, 0x2C, 0xD9, 0x40,
        0x04, 0x8B, 0xCE, 0xD9, 0x5C, 0x24, 0x30, 0xD9, 0x40, 0x08, 0x8B, 0x06,
        0x8B, 0x50, 0x24, 0xD9, 0x5C, 0x24, 0x34, 0xFF, 0xD2, 0x83, 0xF8, 0x02,
        0x0F, 0x84, 0x84, 0x01, 0, 0, 0xF6, 0x85, 0xB8, 0x02, 0, 0, 0x80
    };
    static const BYTE second[] = {
        0xD9, 0x40, 0x24, 0x83, 0xC0, 0x24, 0xD9, 0x5C, 0x24, 0x38, 0xD9, 0x40,
        0x04, 0x8B, 0xCE, 0xD9, 0x5C, 0x24, 0x3C, 0xD9, 0x40, 0x08, 0x8B, 0x06,
        0x8B, 0x50, 0x24, 0xD9, 0x5C, 0x24, 0x40, 0xFF, 0xD2, 0x83, 0xF8, 0x02,
        0x0F, 0x84, 0x80, 0x01, 0, 0, 0xF6, 0x85, 0xB8, 0x02, 0, 0, 0x80
    };
    static const BYTE firstBoundsInput[] = {
        0xD9, 0x44, 0x24, 0x2C, 0xD8, 0xA5, 0xC8, 0x01, 0x00, 0x00, 0xD9, 0x5C, 0x24, 0x38,
        0xD9, 0x44, 0x24, 0x30, 0xD8, 0xA5, 0xCC, 0x01, 0x00, 0x00, 0xD9, 0x5C, 0x24, 0x3C,
        0xD9, 0x44, 0x24, 0x34, 0xD8, 0xA5, 0xD0, 0x01, 0x00, 0x00, 0xD9, 0x5C, 0x24, 0x40
    };
    static const BYTE secondBoundsInput[] = {
        0xD9, 0x44, 0x24, 0x38, 0xD8, 0xA5, 0xC8, 0x01, 0x00, 0x00, 0xD9, 0x5C, 0x24, 0x2C,
        0xD9, 0x44, 0x24, 0x3C, 0xD8, 0xA5, 0xCC, 0x01, 0x00, 0x00, 0xD9, 0x5C, 0x24, 0x30,
        0xD9, 0x44, 0x24, 0x40, 0xD8, 0xA5, 0xD0, 0x01, 0x00, 0x00, 0xD9, 0x5C, 0x24, 0x34
    };
    const IMAGE_DOS_HEADER *dos;
    const IMAGE_NT_HEADERS32 *pe;
    if (!module || g_apexTypeReturn[0]) return;
    dos = (const IMAGE_DOS_HEADER *)module;
    pe = (const IMAGE_NT_HEADERS32 *)(module + dos->e_lfanew);
    if (pe->FileHeader.TimeDateStamp != 0x4A843E01 || pe->OptionalHeader.SizeOfImage != 0x92000 ||
        memcmp(module + 0x50AC7, first, sizeof first) || memcmp(module + 0x50D7A, second, sizeof second) ||
        memcmp(module + 0x50AFE, firstBoundsInput, sizeof firstBoundsInput) ||
        memcmp(module + 0x50DB1, secondBoundsInput, sizeof secondBoundsInput)) {
        LOG_LIMITED(g_unimpl, 20, "APEX debris bounds: unrecognized APEX_Destructible build; using shipped pose behavior");
        return;
    }
    g_apexBoundsPoseReturn[0] = module + 0x50AC7;
    g_apexBoundsPoseReturn[1] = module + 0x50D7A;
    g_apexTypeReturn[0] = module + 0x50AE8;
    g_apexTypeReturn[1] = module + 0x50D9B;
    g_actorVt[9] = RA_getTypeTraced;
    Log("APEX debris bounds: %s for both verified APEX_Destructible lists", g_cpuCull ? "centre of mass, like APEX's CPU path (RRB_CPU_CULL)" : "actor origin, like the shipped GPU path");
}

static void NoteCullRelease(Scene *sc, const Actor *a)
{
    int reason = CULL_UNEXPLAINED;
    if (a->cullReason && sc->frames - a->cullFrame <= 2) reason = a->cullReason;
    else if (!a->nShapes) reason = CULL_NO_SHAPES;
    else if (((DWORD)(size_t)a->shapes[0]->userData >> 16) == 0xFFFF) reason = CULL_OWNER_SENTINEL;
    if (++sc->cullCounts[reason] <= 6) {
        if (reason >= CULL_X_MIN && reason <= CULL_Z_MAX)
            Log("APEX debris release: %s bound %.2f, centre of mass (%.2f, %.2f, %.2f), actor origin (%.2f, %.2f, %.2f), state frame %ld, release frame %ld",
                g_cullNames[reason], a->cullLimit, a->cullPosition[0], a->cullPosition[1], a->cullPosition[2],
                a->pose[9], a->pose[10], a->pose[11], a->cullFrame, sc->frames);
        else
            Log("APEX debris release: %s, actor origin (%.2f, %.2f, %.2f), release frame %ld",
                g_cullNames[reason], a->pose[9], a->pose[10], a->pose[11], sc->frames);
    }
}

static void CullStats(Scene *sc)
{
    LONG total = 0;
    int i;
    if (sc->retainedPastBounds) {
        int alive = 0;
        for (i = 0; i < sc->nActors; i++) alive += sc->actors[i]->retainedPastBounds;
        Log("Weightless debris retention through frame %ld: %d live bridge actors, %d alive past APEX bounds, %ld kept since scene load",
            sc->frames, sc->nActors, alive, sc->retainedPastBounds);
    }
    for (i = 0; i < CULL_REASON_COUNT; i++) total += sc->cullCounts[i];
    if (total == sc->cullLastReport) return;
    sc->cullLastReport = total;
    Log("APEX debris releases through frame %ld: %ld total; bounds x %ld/%ld y %ld/%ld z %ld/%ld (below/above); "
        "state 2 %ld, no shape %ld, owner sentinel %ld, unexplained %ld",
        sc->frames, total, sc->cullCounts[CULL_X_MIN], sc->cullCounts[CULL_X_MAX], sc->cullCounts[CULL_Y_MIN],
        sc->cullCounts[CULL_Y_MAX], sc->cullCounts[CULL_Z_MIN], sc->cullCounts[CULL_Z_MAX], sc->cullCounts[CULL_ACTOR_STATE],
        sc->cullCounts[CULL_NO_SHAPES], sc->cullCounts[CULL_OWNER_SENTINEL], sc->cullCounts[CULL_UNEXPLAINED]);
}

static __declspec(noinline) float *TC RA_getGlobalPose(Actor *a, void *e, float *out, int *typeOut)    /* 10, ret 8 */
{
    const void *caller = _ReturnAddress();
    ActorRefreshPose(a);
    if (typeOut) *typeOut = RA_getType(a, 0);
    memcpy(out, a->pose, 48);
    if (caller == g_apexBoundsPoseReturn[0] || caller == g_apexBoundsPoseReturn[1]) {
        float position[3];
        memcpy(position, a->pose + 9, sizeof position);
        if (!g_cpuCull) {   /* stock GPU path: APEX tests the actor origin (v0.4.0) */
            memcpy(a->cullPosition, position, sizeof position);
            return out;
        }
        if (a->hasBody && a->grb)
            ((PFN_GetVec)VT(a->grb, GRB_ACTOR_CMASSPOS))(a->grb, 0, position);
        else if (a->pBody) {
            const float *local = (const float *)a->pBody->b + 9;
            int axis;
            for (axis = 0; axis < 3; axis++)
                position[axis] += a->pose[axis * 3] * local[0] +
                                  a->pose[axis * 3 + 1] * local[1] +
                                  a->pose[axis * 3 + 2] * local[2];
        }
        if (!_finite(position[0]) || !_finite(position[1]) || !_finite(position[2]))
            memcpy(position, a->pose + 9, sizeof position);
        memcpy(a->cullPosition, position, sizeof position);
        memcpy(out + 9, position, sizeof position);
    }
    return out;
}
static float *TC RA_getLinVel(Actor *a, void *e, float *out)                                            /* 11, ret 4 */
{
    if (a->grb) ((PFN_GetVec)VT(a->grb, GRB_ACTOR_GETLINVEL))(a->grb, 0, out); else memcpy(out, a->linVel, 12);
    return out;
}
static float *TC RA_getAngVel(Actor *a, void *e, float *out)                                            /* 12, ret 4 */
{
    if (a->grb) ((PFN_GetVec)VT(a->grb, GRB_ACTOR_GETANGVEL))(a->grb, 0, out); else memcpy(out, a->angVel, 12);
    return out;
}
static float *TC RA_zeroVec(Actor *a, void *e, float *out) { out[0] = out[1] = out[2] = 0; return out; } /* 13, ret 4 */
static float TC RA_getInvMass(Actor *a, void *e) { return a->hasBody && !a->kinematic ? a->invMass : 0.0f; } /* 14 */
static float *TC RA_pose(Actor *a, void *e) { ActorRefreshPose(a); return a->pose; }                    /* 15 */
static int TC RA_flag15(Actor *a, void *e) { return 0; }                                                 /* 16 */
static int TC RA_isNonStatic(Actor *a, void *e) { return a->hasBody; }                                   /* 17 */

/* ---- RrbShape vtable (6 slots) ---- */
static void *TC RS_dtor(Shape *s, void *e, unsigned f) { return s; }                                    /* 0, ret 4 */
static float *TC RS_getGlobalPose(Shape *s, void *e, float *out, int x)                                 /* 1, ret 8 */
{
    float ap[12];
    RA_getGlobalPose(s->owner, 0, ap, NULL);
    Mat34Mul(out, ap, s->local);
    return out;
}
static float *TC RS_getLocalPose(Shape *s, void *e, float *out) { memcpy(out, s->local, 48); return out; } /* 2, ret 4 */
static void TC RS_setGlobalPose(Shape *s, void *e, const float *m)                                      /* 3, ret 4 */
{
    float ap[12], inv[12];
    RA_getGlobalPose(s->owner, 0, ap, NULL);
    Mat34InvRigid(inv, ap);
    Mat34Mul(s->local, inv, m);
    s->owner->scene->apiShapePose++;
    LOG_LIMITED(g_unimpl, 20, "RrbShape::setGlobalPose: stored locally only (GRB shape not moved)");
}
static void TC RS_setLocalPose(Shape *s, void *e, const float *m)                                       /* 4, ret 4 */
{
    memcpy(s->local, m, 48);
    LOG_LIMITED(g_unimpl, 20, "RrbShape::setLocalPose: stored locally only (GRB shape not moved)");
}
static void TC RS_saveToDesc(Shape *s, void *e, BYTE *desc)                                             /* 5, ret 4 */
{
    if (s->type == NX_SHAPE_BOX && desc) memcpy(desc + 0x38, s->dims, 12);
}

/* ------------------------------------------------------------------ interop with the game's 2.8.1 scene */
static Mirror *FindMirror(Scene *sc, void *nx)
{
    int i;
    for (i = 0; i < sc->nMirror; i++) if (sc->mirror[i].nx == nx) return &sc->mirror[i];
    return NULL;
}

/* 2.8.1 shape desc copy (same layout as 2.8.4 up to the subclass fields) -> GRB shape desc */
static int ConvertGameShape(Scene *sc, const BYTE *src, ShapeDesc *gs, DWORD kind)
{
    DWORD type = U(src, 0x04), flags = U(src, 0x38);
    if (flags & 0x17) return 0;   /* trigger shapes (bits 0-2) and NX_SF_DISABLE_COLLISION (bit 4) */
    ShapeBase(gs, type);
    memcpy(gs->b + 0x08, src + 0x08, 48);
    if (type <= NX_SHAPE_CAPSULE) memcpy(gs->b + 0x6C, src + 0x6C, 16);
    NoteMask(sc, kind, type, W(src, 0x3C), W(src, 0x3E), (const DWORD *)(src + 0x58), ShapeExt(gs));   /* +3E materialIndex */
    SetShapeMask(gs, src + 0x58);   /* the game's collision channels (UE3 groups mask) */
    switch (type) {
    case NX_SHAPE_PLANE:   memcpy(gs->b + 0x6C, src + 0x6C, 16); return 1;   /* normal, d */
    case NX_SHAPE_SPHERE:  F(gs, 0x6C) = F(src, 0x6C); return 1;
    case NX_SHAPE_BOX:     memcpy(gs->b + 0x6C, src + 0x6C, 12); return 1;
    case NX_SHAPE_CAPSULE: F(gs, 0x6C) = F(src, 0x6C); F(gs, 0x70) = F(src, 0x70); return 1;
    case NX_SHAPE_CONVEX:
    case NX_SHAPE_MESH: {
        void *m = ConvertGameMesh(sc, P(src, 0x6C), type == NX_SHAPE_CONVEX);
        if (!m) return 0;
        P(gs, 0x6C) = m;
        return 1;
    }
    }
    return 0;   /* heightfields (RRB ignored them too), wheels */
}

static void MirrorCreate(Scene *sc, const BYTE *p)
{
    /* payload: 2.8.1 NxActorDesc copy: pose +00, body* +30, flags +38, shapes +58/+5C;
     * then NxActor* +68, vector<NxShape*> +6C/+70 */
    BYTE **sb = (BYTE **)P(p, 0x58), **se = (BYTE **)P(p, 0x5C);
    void **nxs = (void **)P(p, 0x6C), **nxe = (void **)P(p, 0x70);
    const BYTE *body = (const BYTE *)P(p, 0x30);
    int n = sb && se > sb ? (int)(se - sb) : 0, i, k = 0;
    ShapeDesc *gs = (ShapeDesc *)_alloca(sizeof(ShapeDesc) * (n ? n : 1));
    ShapeDesc **list = (ShapeDesc **)_alloca(sizeof(void *) * (n ? n : 1));
    void **keep = (void **)_alloca(sizeof(void *) * (n ? n : 1));
    ActorDesc ad; BodyDesc bd; Mirror m;
    if (U(p, 0x38) & 1) return;          /* NX_AF_DISABLE_COLLISION */
    for (i = 0; i < n; i++) {
        if (!ConvertGameShape(sc, sb[i], &gs[k], body ? MS_KINEMATIC : MS_STATIC)) { sc->skippedShapes++; continue; }
        keep[k] = (nxs && nxs + i < nxe) ? nxs[i] : NULL;
        list[k] = &gs[k]; k++;
    }
    if (!k) return;
    memset(&m, 0, sizeof m);
    m.nx = P(p, 0x68);
    if (body) {   /* a moving CPU actor: kinematic proxy that follows it (record 0x35) */
        memcpy(&bd, body, sizeof bd);
        U(&bd, 0x6C) |= NX_BF_KINEMATIC;
        memset(bd.b + 0x40, 0, 24);   /* no start velocity */
        if (!(F(&bd, 0x3C) > 0)) F(&bd, 0x3C) = 1;
        if (!(F(&bd, 0x30) > 0)) F(&bd, 0x30) = F(&bd, 0x34) = F(&bd, 0x38) = 1;
        m.kinematic = 1;
    }
    ActorDefault(&ad, list, k, body ? &bd : NULL, (const float *)p);
    m.grb = ((PFN_CreateActor)VT(sc->grb, GRB_SCENE_CREATEACTOR))(sc->grb, 0, &ad);
    if (!m.grb) { LOG_LIMITED(sc->skippedShapes, 20, "GRB refused a mirrored %s actor (%d shapes)", body ? "kinematic" : "static", k); return; }
    {
        DWORD nb = ((PFN_GetNb)VT(m.grb, GRB_ACTOR_NBSHAPES))(m.grb, 0), j;
        void **arr = ((PFN_GetArr)VT(m.grb, GRB_ACTOR_SHAPES))(m.grb, 0);
        m.shapes = (MirrorShape *)malloc(k * sizeof *m.shapes);
        if (!m.shapes) {
            ((PFN_ReleaseActor)VT(sc->grb, GRB_SCENE_RELEASEACTOR))(sc->grb, 0, m.grb);
            return;
        }
        m.capShapes = k;
        for (j = 0; arr && j < nb && (int)j < k; j++) {
            MirrorShape pair = { keep[j], arr[j] };
            m.shapes[m.nShapes++] = pair;
        }
    }
    sc->mirror = (Mirror *)Grow(sc->mirror, &sc->capMirror, sc->nMirror + 1, sizeof(Mirror));
    sc->mirror[sc->nMirror++] = m;
    if (body) sc->kinematics++; else sc->statics++;
}

static void MirrorRelease(Scene *sc, void *nx)
{
    int i;
    for (i = 0; i < sc->nMirror; i++) if (sc->mirror[i].nx == nx) {
        ((PFN_ReleaseActor)VT(sc->grb, GRB_SCENE_RELEASEACTOR))(sc->grb, 0, sc->mirror[i].grb);
        if (sc->mirror[i].kinematic) sc->kinematics--; else sc->statics--;
        free(sc->mirror[i].shapes);
        sc->mirror[i] = sc->mirror[--sc->nMirror];
        return;
    }
}

/* diagnostics every 600 frames: are the GPU debris actually moving? */
#define GRB_ACTOR_ISSLEEPING 80
static void MotionStats(Scene *sc)
{
    int i, n = 0, slow = 0, sleeping = 0, kin = 0, noGrb = 0, t;
    double speed = 0; float v[3], lo = 3e38f, hi = -3e38f;
    char types[256]; int nt = 0;
    for (i = 0; i < sc->nActors; i++) {
        Actor *a = sc->actors[i]; float s;
        if (!a->hasBody) continue;
        if (a->kinematic) { kin++; continue; }
        if (!a->grb) { noGrb++; continue; }
        n++;
        ((PFN_GetVec)VT(a->grb, GRB_ACTOR_GETLINVEL))(a->grb, 0, v);
        s = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); speed += s;
        if (s < 0.05f) slow++;
        if (((BYTE (TC *)(void *, void *))VT(a->grb, GRB_ACTOR_ISSLEEPING))(a->grb, 0)) sleeping++;
        ActorRefreshPose(a);
        if (a->pose[11] < lo) lo = a->pose[11];
        if (a->pose[11] > hi) hi = a->pose[11];
    }
    Log("   debris: %d dynamic (+%d kinematic, %d not in GRB): %d sleeping, %d nearly still (< 0.05/s), mean speed %.2f, z %.1f..%.1f",
        n, kin, noGrb, sleeping, slow, n ? speed / n : 0, n ? lo : 0, n ? hi : 0);
    Log("   calls so far: setLinearVelocity %ld (%ld while stepping), addForceAtPos %ld (%ld while stepping), setGlobalPose %ld, createShape %ld, shape setGlobalPose %ld; queue errors %ld, kinematic moves %ld (%ld failed, %ld steps held before the first)",
        sc->apiSetVel, sc->apiSetVelRunning, sc->apiForce, sc->apiForceRunning, sc->apiSetPose, sc->apiCreateShape, sc->apiShapePose,
        sc->recErrors, sc->movesApplied, sc->moveErrors, sc->early35);
    types[0] = 0;
    for (t = 0; t < 256 && nt < 200; t++) if (sc->recTypes[t]) nt += _snprintf(types + nt, sizeof types - nt, " %02X:%ld", t, sc->recTypes[t]);
    Log("   queue record types so far:%s", types);
    if (g_sc.on)
        Log("   shape cache: %ld cooked (%.0f ms), %ld reused, %d shapes kept (%.1f MB)%s", g_cookStats.cooked, g_cookStats.cookMs,
            g_cookStats.cached, g_sc.n, g_sc.bytes / 1048576.0, g_sc.full ? ", full" : "");
}

static void InteropRecord(Scene *sc, BYTE *r)
{
            DWORD type = U(r, 0);
            sc->records++;
            sc->recTypes[type & 0xFF]++;
            switch (type) {
            case 0x00:   /* setGravity */
                ((PFN_SetVec)VT(sc->grb, GRB_SCENE_SETGRAVITY))(sc->grb, 0, (const float *)(r + 8));
                break;
            case 0x01: MirrorCreate(sc, (const BYTE *)P(r, 8)); break;
            case 0x13:   /* NxScene::createMaterial (2.8.1 NpScene slot 36); the original RRB ignores it */
            case 0x14:   /* releaseMaterial (slot 37) */
                sc->materialsDirty = 1;
                break;
            case 0x02: { void **pl = (void **)P(r, 8); if (pl) MirrorRelease(sc, pl[0]); break; }
            case 0x35: {   /* per-frame snapshot of the CPU scene's dynamic actors */
                BYTE **v = (BYTE **)P(r, 8), *x;
                if (!v) break;
                /* Only remember the pose here. GRB queues every moveGlobalPose in a command
                 * buffer that only its simulate drains, and APEX calls interop every CPU step
                 * even while it isn't stepping GRB (menus, loading, "disable GRB"). Moving here
                 * grew that buffer until a 1 GB allocation failed (GRB+93bbd writes to NULL). */
                for (x = v[0]; x && x < v[1]; x += 56) {
                    Mirror *m = FindMirror(sc, P(x, 52));
                    if (!m || !m->kinematic) continue;
                    QuatToMat34(m->target, (const float *)x, (const float *)(x + 16));
                    m->hasTarget = 1;
                }
                break;
            }
            case 0x47: {   /* NxActor::createShape: +4 actor, +8 NxShape*, +C shape desc copy */
                Mirror *m = FindMirror(sc, P(r, 4)); ShapeDesc gs;
                MirrorShape pair;
                if (!m || !ConvertGameShape(sc, (const BYTE *)P(r, 12), &gs, m->kinematic ? MS_KINEMATIC : MS_STATIC)) break;
                if (m->nShapes == m->capShapes) {
                    int capacity = m->capShapes * 2;
                    MirrorShape *shapes = (MirrorShape *)realloc(m->shapes, capacity * sizeof *shapes);
                    if (!shapes) break;
                    m->shapes = shapes;
                    m->capShapes = capacity;
                }
                pair.nx = P(r, 8);
                pair.grb = ((PFN_CreateShape)VT(m->grb, GRB_ACTOR_CREATESHAPE))(m->grb, 0, &gs);
                if (pair.grb) m->shapes[m->nShapes++] = pair;
                break;
            }
            case 0x48: {   /* NxActor::releaseShape: +4 actor, +8 NxShape* */
                Mirror *m = FindMirror(sc, P(r, 4)); int j;
                if (!m) break;
                for (j = 0; j < m->nShapes; j++) if (m->shapes[j].nx == P(r, 8)) {
                    ((PFN_ReleaseShape)VT(m->grb, GRB_ACTOR_RELEASESHAPE))(m->grb, 0, m->shapes[j].grb);
                    m->shapes[j] = m->shapes[--m->nShapes];
                    break;
                }
                break;
            }
            default: break;
            }
}

/* The game's material table, read from the 2.8.1 scene after its fetch (NpScene slot 79
 * getHighestMaterialIndex, slot 80 getMaterialFromIndex; NxMaterial slots 6/8/10 dynamic friction,
 * static friction, restitution, 18 flags, 20/22 friction/restitution combine mode; checked in
 * rrbdrive against the 2.8.1 core). Logged when it changes. Debris still use GRB material 0. */
static void LogGameMaterials(Scene *sc)
{
    int hi, i, changed = 0;
    sc->materialsDirty = 0;
    __try {
        hi = ((WORD (TC *)(void *, void *))VT(sc->game, 79))(sc->game, 0);
        if (hi > 63) hi = 63;
        for (i = 0; i <= hi; i++) {
            void *m = ((void *(TC *)(void *, void *, DWORD))VT(sc->game, 80))(sc->game, 0, (DWORD)i);
            float v[3] = { -1, -1, -1 }; DWORD modes = 0xFFFFFFFF;
            if (m) {
                v[0] = ((float (TC *)(void *, void *))VT(m, 6))(m, 0);
                v[1] = ((float (TC *)(void *, void *))VT(m, 8))(m, 0);
                v[2] = ((float (TC *)(void *, void *))VT(m, 10))(m, 0);
                modes = ((((DWORD (TC *)(void *, void *))VT(m, 20))(m, 0) & 0xFF) << 8) | (((DWORD (TC *)(void *, void *))VT(m, 22))(m, 0) & 0xFF);
            }
            if (i >= sc->nMatSeen || memcmp(sc->matSeen[i], v, 12) || sc->matModesSeen[i] != modes) {
                changed = 1;
                memcpy(sc->matSeen[i], v, 12); sc->matModesSeen[i] = modes;
            }
        }
        if (hi + 1 != sc->nMatSeen) changed = 1;
        sc->nMatSeen = hi + 1;
        if (changed && ++sc->materialLogs <= 20) {
            static const char *cm[] = { "average", "min", "multiply", "max" };
            Log("game materials (%d, highest index %d); debris use GRB material 0 (dynamic %.2f, static %.2f, restitution %.2f):", hi + 1, hi, g_matDynamic, g_matStatic, g_matRestitution);
            for (i = 0; i <= hi; i++) {
                DWORD fm = sc->matModesSeen[i] >> 8 & 0xFF, rm = sc->matModesSeen[i] & 0xFF;
                if (sc->matSeen[i][0] < 0) { Log("   material %2d: none", i); continue; }
                Log("   material %2d: dynamic friction %.3f, static friction %.3f, restitution %.3f, combine friction %s, restitution %s",
                    i, sc->matSeen[i][0], sc->matSeen[i][1], sc->matSeen[i][2], fm < 4 ? cm[fm] : "?", rm < 4 ? cm[rm] : "?");
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (++sc->materialLogs <= 20) Log("exception while reading the game's materials");
    }
}

static void Interop(Scene *sc)
{
    BYTE **q, *r, *b, *e;
    long cooked = g_cookStats.cooked, cached = g_cookStats.cached, statics = sc->statics;
    double t0 = RealMs(), cookMs = g_cookStats.cookMs, ms;
    if (!sc->queue) return;
    q = (BYTE **)sc->queue[0];
    b = q[0]; e = q[1];
    for (r = b; r && r < e; r += 64) {   /* one bad record must not drop the rest of the frame's records */
        __try { InteropRecord(sc, r); }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            if (++sc->recErrors <= 20) Log("exception while handling PhysX event record type 0x%02lX at %p", U(r, 0), r);
        }
    }
    ((void (TC *)(void *, void *, void *))VT(sc->game, 166))(sc->game, 0, sc->queue[0]);   /* clearQueue */
    if (sc->materialsDirty || !sc->nMatSeen) LogGameMaterials(sc);
    ms = RealMs() - t0;
    if (ms >= 5 && ++sc->slowInterops <= 200)
        Log("level shapes: %.1f ms on the game thread this frame: %ld cooked (%.1f ms), %ld from the shape cache, level actors %+ld",
            ms, g_cookStats.cooked - cooked, g_cookStats.cookMs - cookMs, g_cookStats.cached - cached, sc->statics - statics);
}

/* ------------------------------------------------------------------ force fields */
/* The game's PhysX 2.8.1 force fields only act on 2.8.1 actors, so on the GPU path nothing pulls
 * the debris (which is in GRB). Each GRB step, before simulate, every force field of the game
 * scene is read (forcefield.h) and applied to the GRB debris the way NpForceField::update does
 * it for CPU bodies: per field, per dynamic non-kinematic actor whose centre of mass is inside
 * an include shape, kernel force -> addForce (mode 0 or 5), kernel torque -> addTorque. */
#define FF_MAX_FIELDS 32
static FfField g_ff[FF_MAX_FIELDS];   /* only used under the scene lock, one scene steps at a time */

static void FieldLogSet(Scene *sc, FfField *ff, int nff)
{
    int i, j;
    Log("force fields in the game scene: %d (was %d)", nff, sc->nFfSeen);
    for (i = 0; i < nff && i < 24; i++) {
        FfField *f = &ff[i];
        char sh[300]; int n = 0;
        sh[0] = 0;
        for (j = 0; j < f->nGroups && n < 250; j++) {
            int k;
            for (k = 0; k < f->g[j].n && n < 250; k++) {
                const FfShape *S = &f->g[j].s[k];
                n += _snprintf(sh + n, sizeof sh - n, " %s%s (%.2f %.2f %.2f) at (%.1f, %.1f, %.1f)", f->g[j].exclude ? "exclude " : "",
                               S->type == FF_SPHERE ? "sphere" : S->type == FF_BOX ? "box" : "capsule r/half-h",
                               S->dims[0], S->dims[1], S->dims[2], S->m[9], S->m[10], S->m[11]);
            }
        }
        sh[sizeof sh - 1] = 0;
        Log("   #%d %p at (%.2f, %.2f, %.2f): coordinates %d, rigid-body type %d, flags %lX, group %u, mask %08lX %08lX %08lX %08lX, kernel %p (vtable %p, type %d), %d groups%s:%s",
            i + 1, f->ff, f->W[9], f->W[10], f->W[11], f->coords, f->rigidType, f->flags, f->group,
            f->mask[0], f->mask[1], f->mask[2], f->mask[3], f->kernel, f->kernel ? *(void **)f->kernel : NULL, f->kernelType,
            f->nGroups, f->unsupported ? " (convex shapes skipped)" : "", sh);
    }
    sc->nFfSeen = 0;
    for (i = 0; i < nff && i < 32; i++) { sc->ffSeen[sc->nFfSeen] = ff[i].ff; memcpy(sc->ffMaskSeen[sc->nFfSeen], ff[i].mask, 16); sc->nFfSeen++; }
}

static double ClockMs(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (g_testClockMs >= 0) return g_testClockMs;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return t.QuadPart * 1000.0 / f.QuadPart;
}

/* The step for this frame: apexDt, or the mean time of the last frames when they are shorter.
 * A mean keeps the step even, and over time it adds up to real time. Each frame counts for at most
 * 1/30 s, so a hitch, a pause or a load can't push the debris forward. */
static float RealTimeStep(Scene *sc, float apexDt)
{
    double now = ClockMs(), ms = now - sc->stepClock, mean = 0;
    int i, first = sc->stepClock == 0, real;
    sc->stepClock = now;
    if (!g_realTimeStep || first) return apexDt;
    if (ms < 0) ms = 0;
    if (ms > 1000.0 / 30.0) ms = 1000.0 / 30.0;
    sc->stepHist[sc->iStepHist] = ms;
    sc->iStepHist = (sc->iStepHist + 1) % STEP_HISTORY;
    if (sc->nStepHist < STEP_HISTORY) sc->nStepHist++;
    if (sc->nStepHist < STEP_HISTORY) return apexDt;
    for (i = 0; i < STEP_HISTORY; i++) mean += sc->stepHist[i];
    mean /= STEP_HISTORY;
    if (mean < 1.0) mean = 1.0;
    real = mean < STEP_STOCK_MS && mean * 0.001 < apexDt;
    if (real != sc->stepReal) {
        sc->stepReal = real;
        if (++sc->stepModeLogs <= 40)
            Log("scene %p: about %.0f fps, debris step %s", (void *)sc, 1000.0 / mean,
                real ? "follows the real frame time" : "is the stock 1/60 s per frame");
    }
    return real ? (float)(mean * 0.001) : apexDt;
}

static float StepTime(Scene *sc, float apexDt, int *fromCpu)
{
    *fromCpu = 0;
    if (!sc->ffBound && sc->game) {
        sc->ffBound = FfBind(sc->game) ? 1 : -1;
        Log("PhysX scene binding: %s", sc->ffBound > 0 ? "2.8.1 timing and force-field layout verified"
                                                       : "unsupported build; using APEX timing without bridge force fields");
    }
    if (sc->ffBound > 0 && g_cpuTime) {
        /* NpScene::simulate (2.8.1 +15EEEA) increments the serial at +4E4
         * and stores its elapsed time at +50C. APEX_RRB always supplies 1/60.
         * Consume each CPU step once so the last slow frame is never replayed. */
        DWORD serial = U(sc->game, 0x4E4);
        if (serial != sc->lastCpuStep) {
            float cpuDt = F(sc->game, 0x50C);
            sc->lastCpuStep = serial;
            if (cpuDt > 0 && cpuDt < HUGE_VALF) {
                *fromCpu = 1;
                return cpuDt;
            }
        }
    }
    return RealTimeStep(sc, apexDt > 0 && apexDt < HUGE_VALF ? apexDt : 1.0f / 60.0f);
}

static void FieldsApply(Scene *sc, float dt, int fromCpu)
{
    int nff = 0, n, i, j, changed;
    void **list;
    if (g_noFields || sc->ffBound <= 0) return;
    __try {
        n = ((PFN_FfCount)VT(sc->game, 16))(sc->game, 0);
        list = ((PFN_FfList)VT(sc->game, 17))(sc->game, 0);
        for (i = 0; list && i < n && nff < FF_MAX_FIELDS; i++)
            if (list[i] && FfRead(list[i], &g_ff[nff], &sc->ffStats)) nff++;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (++sc->ffErrors <= 10) Log("exception while reading the game's force fields");
        return;
    }
    changed = nff != sc->nFfSeen;
    for (i = 0; !changed && i < nff; i++) changed = g_ff[i].ff != sc->ffSeen[i];
    if (changed) FieldLogSet(sc, g_ff, nff);
    else for (i = 0; i < nff; i++)
        if (memcmp(sc->ffMaskSeen[i], g_ff[i].mask, 16)) {
            /* the game switches fields on and off for the debris through the field's groups mask
               (on the CPU it calls setGroupsMask every frame) */
            if (++sc->ffMaskLogs <= 200)
                Log("force field #%d %p groups mask %08lX %08lX %08lX %08lX -> %08lX %08lX %08lX %08lX", i + 1, g_ff[i].ff,
                    sc->ffMaskSeen[i][0], sc->ffMaskSeen[i][1], sc->ffMaskSeen[i][2], sc->ffMaskSeen[i][3],
                    g_ff[i].mask[0], g_ff[i].mask[1], g_ff[i].mask[2], g_ff[i].mask[3]);
            memcpy(sc->ffMaskSeen[i], g_ff[i].mask, 16);
        }
    if (!nff) return;
    sc->ffWinSteps++;
    sc->ffWinCpuSteps += fromCpu;
    sc->ffWinTime += dt;
    for (i = 0; i < sc->nActors; i++) {
        Actor *a = sc->actors[i];
        float p[3], v[3]; int got = 0;
        if (!a->grb || !a->hasBody || a->kinematic || a->releasePending) continue;
        __try {
            ((PFN_GetVec)VT(a->grb, GRB_ACTOR_CMASSPOS))(a->grb, 0, p);
            for (j = 0; j < nff; j++) {
                float F3[3], T3[3]; int mode;
                if (!FfNear(&g_ff[j], p)) continue;
                /* PhysX 2.8.1 only lets a field act on a shape that passes the scene's groups-mask
                   filter: in the dream sequence that is just the two swirl fields #11/#12 (mask word 2
                   0x02000000 meets the debris' word 0), until the game changes a field's mask */
                if (sc->filterKnown && !FfMaskPasses(g_ff[j].mask, a->mask, sc->filterOps, sc->filterBool, (const DWORD *)sc->filter0, (const DWORD *)sc->filter1)) {
                    sc->ffWinMaskRej++;
                    if (!g_ffNoMask) continue;
                }
                if (!got) { ((PFN_GetVec)VT(a->grb, GRB_ACTOR_GETLINVEL))(a->grb, 0, v); got = 1; }
                if (!FfEval(&g_ff[j], p, v, a->density, F3, T3, &mode, &sc->ffStats)) continue;
                ((void (TC *)(void *, void *, const float *, int, int))VT(a->grb, GRB_ACTOR_ADDFORCE))(a->grb, 0, F3, mode, 1);
                if (T3[0] != 0 || T3[1] != 0 || T3[2] != 0)
                    ((void (TC *)(void *, void *, const float *, int, int))VT(a->grb, GRB_ACTOR_ADDTORQUE))(a->grb, 0, T3, mode, 1);
                sc->ffWinForces++;
                {
                    double acc = sqrtf(F3[0] * F3[0] + F3[1] * F3[1] + F3[2] * F3[2]);
                    if (mode != 5) acc = a->invMass > 0 ? acc * a->invMass : 0;
                    sc->ffWinAccel += acc;
                    if (j < 32) { sc->ffWinPerField[j]++; sc->ffWinAccelPerField[j] += acc; }
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            if (++sc->ffErrors <= 10) Log("exception while applying force fields to RRB actor %p", (void *)a);
        }
    }
}

/* once a second while the game has force fields: what they did, and where the debris is
 * relative to them - the same "near each force field (10 / 40 units)" counts as the CPU
 * reference log (ArkhamPhysXFix.log, DebrisLog=1), fields numbered in creation order */
static void FieldStats(Scene *sc)
{
    int counts[2][24], i, j, nf = sc->nFfSeen < 24 ? sc->nFfSeen : 24, debris = 0, moving = 0, n = 0;
    double speedSum = 0;
    float zMin = 0, zMax = 0;
    char near_[400], per[400];
    if (!sc->ffWinSteps) return;
    memset(counts, 0, sizeof counts);
    for (i = 0; i < sc->nActors; i++) {
        Actor *a = sc->actors[i];
        float velocity[3], speed;
        if (!a->grb || !a->hasBody || a->kinematic) continue;
        ActorRefreshPose(a);
        if (!debris || a->pose[11] < zMin) zMin = a->pose[11];
        if (!debris || a->pose[11] > zMax) zMax = a->pose[11];
        debris++;
        ((PFN_GetVec)VT(a->grb, GRB_ACTOR_GETLINVEL))(a->grb, 0, velocity);
        speed = sqrtf(velocity[0] * velocity[0] + velocity[1] * velocity[1] + velocity[2] * velocity[2]);
        if (speed > 0.05f) {
            moving++;
            speedSum += speed;
        }
        for (j = 0; j < nf; j++) {
            float dx = a->pose[9] - g_ff[j].W[9], dy = a->pose[10] - g_ff[j].W[10], dz = a->pose[11] - g_ff[j].W[11], d2 = dx * dx + dy * dy + dz * dz;
            if (d2 < 100) counts[0][j]++;
            if (d2 < 1600) counts[1][j]++;
        }
    }
    near_[0] = 0;
    for (j = 0; j < nf && n < 380; j++) n += _snprintf(near_ + n, sizeof near_ - n, " #%d %d/%d", j + 1, counts[0][j], counts[1][j]);
    near_[sizeof near_ - 1] = 0;
    n = 0; per[0] = 0;
    for (j = 0; j < nf && n < 380; j++)
        if (sc->ffWinPerField[j])
            n += _snprintf(per + n, sizeof per - n, " #%d %.0f (|a| %.2f)", j + 1, (double)sc->ffWinPerField[j] / sc->ffWinSteps,
                           sc->ffWinAccelPerField[j] / sc->ffWinPerField[j]);
    per[sizeof per - 1] = 0;
    Log("force fields last %ld steps: %ld forces on GRB debris (%.0f per step), mean |acceleration| %.3f, %ld kernel false returns, "
        "%ld %s by the game's groups-mask filter; %d dynamic RRB actors; forces per step by field:%s; near each field (10 / 40 units):%s",
        sc->ffWinSteps, sc->ffWinForces, (double)sc->ffWinForces / sc->ffWinSteps, sc->ffWinForces ? sc->ffWinAccel / sc->ffWinForces : 0,
        sc->ffStats.falseReturns, sc->ffWinMaskRej, g_ffNoMask ? "would have been rejected (RRB_FF_NOMASK)" : "rejected",
        debris, per[0] ? per : " none", near_);
    if (debris)
        Log("   GRB motion: dt avg %.3f ms (%ld/%ld from CPU scene), %d/%d moving, mean moving speed %.2f, z %.1f..%.1f",
            sc->ffWinTime * 1000.0 / sc->ffWinSteps, sc->ffWinCpuSteps, sc->ffWinSteps,
            moving, debris, moving ? speedSum / moving : 0, zMin, zMax);
    sc->ffWinSteps = sc->ffWinForces = sc->ffWinMaskRej = 0; sc->ffWinAccel = 0; sc->ffStats.falseReturns = 0;
    sc->ffWinTime = 0; sc->ffWinCpuSteps = 0;
    memset(sc->ffWinPerField, 0, sizeof sc->ffWinPerField); memset(sc->ffWinAccelPerField, 0, sizeof sc->ffWinAccelPerField);
}

/* ------------------------------------------------------------------ RrbScene vtable (28 slots) */
static Actor *TC RSc_createActor(Scene *sc, void *e, const BYTE *desc)                       /* 0, ret 4 */
{
    Actor *a;
    if (!SceneValid(sc) || !desc) return NULL;
    EnterCriticalSection(&sc->cs);
    a = CreateActorFromDesc(sc, desc);
    LeaveCriticalSection(&sc->cs);
    return a;
}
static void *TC RSc_createActorSet(Scene *sc, void *e, void *x) { LOG_LIMITED(g_unimpl, 20, "RrbScene::createActorSet not implemented"); return NULL; } /* 1 */
static void *TC RSc_createForceField(Scene *sc, void *e, void *x) { LOG_LIMITED(g_unimpl, 20, "RrbScene::createForceField not implemented"); return NULL; } /* 2 */
/* 3: registerConvexMesh(desc{numVerts, numTris, vStride, tStride, verts, tris, ...}, x) -> id, ret 8 */
static int TC RSc_registerConvex(Scene *sc, void *e, const DWORD *d, void *x)
{
    void *mesh; int id; float lo[3] = { 3e38f, 3e38f, 3e38f }, hi[3] = { -3e38f, -3e38f, -3e38f }; DWORD i, stride; int k;
    if (!SceneValid(sc) || !d) return -1;
    stride = d[2] ? d[2] : 12;
    for (i = 0; i < d[0]; i++) {
        const float *v = (const float *)((const BYTE *)(size_t)d[4] + i * stride);
        for (k = 0; k < 3; k++) { if (v[k] < lo[k]) lo[k] = v[k]; if (v[k] > hi[k]) hi[k] = v[k]; }
    }
    mesh = CookConvexPoints((const BYTE *)(size_t)d[4], d[0], stride);
    if (!mesh) { Log("registerConvexMesh: cooking %lu points failed", d[0]); return -1; }
    EnterCriticalSection(&sc->cs);
    sc->convex = (void **)Grow(sc->convex, &sc->capConvex, sc->nConvex + 1, sizeof(void *));
    id = sc->nConvex; sc->convex[sc->nConvex++] = mesh;
    {   /* per id: AABB half extents [0..2] and centre [3..5] of the hull */
        int old = sc->capHullExt;
        if (id >= sc->capHullExt) {
            sc->capHullExt = id * 2 + 16;
            sc->hullExt = (float (*)[3])realloc(sc->hullExt, sc->capHullExt * 2 * sizeof(float[3]));
            memset(sc->hullExt + old * 2, 0, (sc->capHullExt - old) * 2 * sizeof(float[3]));
        }
        for (k = 0; k < 3; k++) { sc->hullExt[id * 2][k] = 0.5f * (hi[k] - lo[k]); sc->hullExt[id * 2 + 1][k] = 0.5f * (hi[k] + lo[k]); }
    }
    if (id < 5 || (id % 200) == 0)
        Log("registerConvexMesh #%d: %lu verts, half extents (%.3f, %.3f, %.3f), centre (%.3f, %.3f, %.3f)", id, d[0],
            sc->hullExt[id * 2][0], sc->hullExt[id * 2][1], sc->hullExt[id * 2][2],
            sc->hullExt[id * 2 + 1][0], sc->hullExt[id * 2 + 1][1], sc->hullExt[id * 2 + 1][2]);
    LeaveCriticalSection(&sc->cs);
    return id;
}
static void TC RSc_releaseActor(Scene *sc, void *e, Actor *a)                                /* 4, ret 4 */
{
    if (!SceneValid(sc) || !a) return;
    EnterCriticalSection(&sc->cs);
    if (g_apexTypeReturn[0] && !a->releasePending) NoteCullRelease(sc, a);
    if (sc->running) {   /* GRB is stepping: release before the next simulate */
        RemoveFromScene(sc, a);
        a->releasePending = 1;
        sc->pending = (Actor **)Grow(sc->pending, &sc->capPending, sc->nPending + 1, sizeof(Actor *));
        { int k, found = 0; for (k = 0; k < sc->nPending; k++) if (sc->pending[k] == a) found = 1;
          if (!found) sc->pending[sc->nPending++] = a; }
    } else ReleaseActorNow(sc, a);
    LeaveCriticalSection(&sc->cs);
}
static void TC RSc_releaseActorSet(Scene *sc, void *e, void *x) { }                           /* 5 */
static void TC RSc_releaseForceField(Scene *sc, void *e, void *x) { }                         /* 6 */
static void TC RSc_unregisterConvex(Scene *sc, void *e, int *id) { }                          /* 7: meshes are kept */
static void TC RSc_interop(Scene *sc, void *e, int skip)                                      /* 8, ret 4 */
{
    if (!SceneValid(sc)) return;
    EnterCriticalSection(&sc->cs);
    if (!sc->running) Interop(sc);
    LeaveCriticalSection(&sc->cs);
}
static void TC RSc_simulate(Scene *sc, void *e, float dt)                                     /* 9, ret 4 */
{
    int fromCpu;
    if (!SceneValid(sc) || sc->running) return;
    EnterCriticalSection(&sc->cs);
    dt = StepTime(sc, dt, &fromCpu);
    sc->stepMs += dt * 1000.0;
    FlushPending(sc);
    ApplyMoves(sc);
    FieldsApply(sc, dt, fromCpu);
    QueryPerformanceCounter(&sc->simT0);
    ((PFN_Simulate)VT(sc->grb, GRB_SCENE_SIMULATE))(sc->grb, 0, dt);
    sc->running = 1;
    LeaveCriticalSection(&sc->cs);
}
static void TC RSc_fetchResults(Scene *sc, void *e)                                           /* 10 */
{
    LARGE_INTEGER t0, t, f; double ms;
    if (!SceneValid(sc) || !sc->running) return;
    EnterCriticalSection(&sc->cs);
    QueryPerformanceCounter(&t0);
    ((PFN_Fetch)VT(sc->grb, GRB_SCENE_FETCH))(sc->grb, 0, 0xFFFFFFFF, 1, NULL);
    sc->running = 0;
    QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f);
    ms = (t.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart;
    sc->waitMs += ms; if (ms > sc->waitMax) sc->waitMax = ms;
    FlushPending(sc);   /* actors created / released while GRB was stepping */
    QueryPerformanceCounter(&t);
    ms = (t.QuadPart - sc->simT0.QuadPart) * 1000.0 / f.QuadPart;
    sc->simMs += ms; if (ms > sc->simMax) sc->simMax = ms;
    if (++sc->frames % 60 == 0) {
        FieldStats(sc);
        CullStats(sc);
    }
    if (sc->frames % 600 == 0) {
        Log("scene %p: %ld frames, %d RRB actors, %ld mirrored statics, %ld kinematic proxies, simulate->fetch avg %.2f ms (max %.2f, game blocked %.2f, max %.2f), debris step avg %.2f ms, %ld queue records, %ld shapes skipped",
            sc, sc->frames, sc->nActors, sc->statics, sc->kinematics, sc->simMs / 600, sc->simMax,
            sc->waitMs / 600, sc->waitMax, sc->stepMs / 600, sc->records, sc->skippedShapes);
        sc->simMs = 0; sc->simMax = 0; sc->waitMs = 0; sc->waitMax = 0; sc->stepMs = 0;
        MotionStats(sc);
        if (sc->statDirty) DumpMaskStats(sc);
    }
    LeaveCriticalSection(&sc->cs);
}
static int TC RSc_getNbActors(Scene *sc, void *e) { return sc->nActors; }                     /* 11 */
static Actor **TC RSc_getActors(Scene *sc, void *e) { return sc->actors; }                    /* 12 */
static float TC RSc_getSpacing(Scene *sc, void *e) { return sc->spacing; }                    /* 13 */
static int TC RSc_debugCount(Scene *sc, void *e) { return 0; }                                /* 14 */
static void *TC RSc_debugArray(Scene *sc, void *e) { return NULL; }                           /* 15 */
static void *TC RSc_getDebugRenderable(Scene *sc, void *e) { return SceneValid(sc) ? sc->debugRenderable : NULL; } /* 16: APEX dereferences it */
static float *TC RSc_getBounds(Scene *sc, void *e, float *out) { memcpy(out, sc->bounds, 24); return out; } /* 17, ret 4 */
static void TC RSc_setDebugVis(Scene *sc, void *e, int on) { sc->debugVis = on & 0xFF; }       /* 18, ret 4 */
static void TC RSc_setInt(Scene *sc, void *e, int v) { sc->setInt = v; }                      /* 19, ret 4 */
/* 20-23: the game's groups-mask filter setup, forwarded to GRB scene slots 55-58 */
#define GRB_SCENE_SETFILTEROPS 55
#define GRB_SCENE_SETFILTERBOOL 56
#define GRB_SCENE_SETFILTERCONST0 57
#define GRB_SCENE_SETFILTERCONST1 58
static void TC RSc_setFilterOps(Scene *sc, void *e, DWORD a, DWORD b, DWORD c)               /* 20, ret 0Ch */
{
    sc->filterOps[0] = a; sc->filterOps[1] = b; sc->filterOps[2] = c; sc->filterKnown = 1;
    Log("setFilterOps(%lu, %lu, %lu)%s", a, b, c, g_noFilter ? " (not forwarded: RRB_NOFILTER)" : "");
    if (!g_noFilter) ((void (TC *)(void *, void *, DWORD, DWORD, DWORD))VT(sc->grb, GRB_SCENE_SETFILTEROPS))(sc->grb, 0, a, b, c);
}
static void TC RSc_setFilterBool(Scene *sc, void *e, int v)                                   /* 21, ret 4 */
{
    sc->filterBool = v & 0xFF;
    Log("setFilterBool(%d)", sc->filterBool);
    if (!g_noFilter) ((void (TC *)(void *, void *, int))VT(sc->grb, GRB_SCENE_SETFILTERBOOL))(sc->grb, 0, sc->filterBool);
}
static void TC RSc_setFilter0(Scene *sc, void *e, const BYTE *m)                              /* 22, ret 4 */
{
    if (!m) return;
    memcpy(sc->filter0, m, 16);
    Log("setFilterConstant0(%08lX %08lX %08lX %08lX)", U(m, 0), U(m, 4), U(m, 8), U(m, 12));
    if (!g_noFilter) ((void (TC *)(void *, void *, const void *))VT(sc->grb, GRB_SCENE_SETFILTERCONST0))(sc->grb, 0, m);
}
static void TC RSc_setFilter1(Scene *sc, void *e, const BYTE *m)                              /* 23, ret 4 */
{
    if (!m) return;
    memcpy(sc->filter1, m, 16);
    Log("setFilterConstant1(%08lX %08lX %08lX %08lX)", U(m, 0), U(m, 4), U(m, 8), U(m, 12));
    if (!g_noFilter) ((void (TC *)(void *, void *, const void *))VT(sc->grb, GRB_SCENE_SETFILTERCONST1))(sc->grb, 0, m);
}
static void TC RSc_setBounds(Scene *sc, void *e, const float *b)                              /* 24, ret 4 */
{
    if (!b) return;
    memcpy(sc->bounds, b, 24);
    sc->hasBounds = b[0] <= b[3] && b[1] <= b[4] && b[2] <= b[5];
}
static void *TC RSc_getSdk(Scene *sc, void *e) { return &g_sdk; }                             /* 25 */
static int TC RSc_slot26(Scene *sc, void *e, void *x) { return 0; }                           /* 26, ret 4 */
static int TC RSc_slot27(Scene *sc, void *e, void *x)                                         /* 27, ret 4 */
{ int i; for (i = 0; i < MAX_SCENES; i++) if (g_scenes[i] == sc) return i; return 0; }

/* ------------------------------------------------------------------ PrbPhysicsSDK vtable (8 slots) */
/* 0: createScene(NxScene* gameScene, RrbSceneDesc*), ret 8. Desc: +00 gravity, +0C mesh cell size
 * (PhysXgrbSpacing, 0.25), +10 0.1, +14 0.01, +18 4 (iterations), +1C FLT_MAX (max velocity). */
static Scene *TC Sdk_createScene(void *t, void *e, void *game, const BYTE *d)
{
    BYTE sd[0x50]; Scene *sc; int slot;
    float cell = d ? F(d, 0x0C) : 1.0f, maxVel = d ? F(d, 0x1C) : 100.0f;
    int iters = d ? (int)U(d, 0x18) : 4;
    if (!g_backendOk) return NULL;
    BindApexBounds();
    for (slot = 0; slot < MAX_SCENES && g_scenes[slot]; slot++) ;
    if (slot == MAX_SCENES) { Log("createScene: too many scenes"); return NULL; }
    if (getenv("RRB_CELL")) cell = (float)atof(getenv("RRB_CELL"));
    if (!(cell > 0)) cell = 1.0f;
    if (iters < 1 || iters > 32) iters = 4;
    if (getenv("RRB_ITERS")) iters = atoi(getenv("RRB_ITERS"));
    if (!(maxVel > 0) || maxVel > 1000) maxVel = 1000;
    memset(sd, 0, sizeof sd);
    if (d) memcpy(sd, d, 12); else F(sd, 4) = -9.81f;
    F(sd, 0x0C) = cell;
    U(sd, 0x14) = U(sd, 0x18) = U(sd, 0x1C) = iters;
    F(sd, 0x20) = maxVel;
    /* GRB lets resting bodies sink 2 x skin width (measured: 0.025 -> 5 cm); 0.01 -> 2 cm */
    F(sd, 0x24) = getenv("RRB_SKIN") ? (float)atof(getenv("RRB_SKIN")) : 0.01f;
    F(sd, 0x34) = 1.0f / 60.0f;
    U(sd, 0x38) = 8;
    /* Apply each frame's field forces during that frame. With fixed 60 Hz
     * stepping, a short frame can queue forces without advancing the scene. */
    U(sd, 0x3C) = 1;   /* NX_TIMESTEP_VARIABLE */
    sc = (Scene *)calloc(1, sizeof(Scene));
    sc->vt = g_sceneVt;
    sc->game = game;
    sc->spacing = d ? F(d, 0x10) : 0.1f;
    InitializeCriticalSection(&sc->cs);
    sc->grb = ((void *(TC *)(void *, void *, void *, const void *))VT(g_grbSdk, 0))(g_grbSdk, 0, NULL, sd);
    Log("createScene(game scene %p): gravity (%.2f, %.2f, %.2f), cell %.3f, iterations %d, max velocity %.0f, skin %.3f -> GRB scene %p",
        game, F(sd, 0), F(sd, 4), F(sd, 8), cell, iters, maxVel, F(sd, 0x24), sc->grb);
    if (!sc->grb) { DeleteCriticalSection(&sc->cs); free(sc); return NULL; }
    {   /* friction into GRB material 0 (shapes all use index 0): table at scene+F0C, count +F14 */
        void **tab = *(void ***)((BYTE *)sc->grb + 0xF0C);
        BYTE md[0x30];
        memset(md, 0, sizeof md);
        F(md, 0x00) = g_matDynamic; F(md, 0x04) = g_matStatic; F(md, 0x08) = g_matRestitution;
        if (tab && tab[0]) ((void (TC *)(void *, void *, const void *))VT(tab[0], 2))(tab[0], 0, md);
    }
    if (game) {
        __try {
            sc->queue = ((void **(TC *)(void *, void *))VT(game, 165))(game, 0);
        } __except (EXCEPTION_EXECUTE_HANDLER) { sc->queue = NULL; }
        Log("registered the PhysX 2.8.1 event queue on the game scene: handle %p", (void *)sc->queue);
    }
    g_scenes[slot] = sc;
    return sc;
}
static void *TC Sdk_stub1(void *t, void *e, void *a) { LOG_LIMITED(g_unimpl, 20, "PrbPhysicsSDK slot 1-3 called (not implemented)"); return NULL; }
static int TC Sdk_slot4(void *t, void *e, void *a, void *b, void *c) { LOG_LIMITED(g_unimpl, 20, "PrbPhysicsSDK slot 4 called (not implemented)"); return 0; }
static int TC Sdk_stub2(void *t, void *e, void *a, void *b) { LOG_LIMITED(g_unimpl, 20, "PrbPhysicsSDK cook slot called (not implemented)"); return 0; }
static void TC Sdk_releaseScene(void *t, void *e, Scene *sc)                                  /* 7, ret 4 */
{
    int i;
    if (!SceneValid(sc)) return;
    EnterCriticalSection(&sc->cs);
    if (sc->running) ((PFN_Fetch)VT(sc->grb, GRB_SCENE_FETCH))(sc->grb, 0, 0xFFFFFFFF, 1, NULL);
    sc->running = 0;
    if (sc->queue && sc->game) {
        __try { ((void (TC *)(void *, void *, void *))VT(sc->game, 167))(sc->game, 0, sc->queue); }
        __except (EXCEPTION_EXECUTE_HANDLER) { }
    }
    ((void (TC *)(void *, void *, void *))VT(g_grbSdk, 1))(g_grbSdk, 0, sc->grb);
    for (i = 0; i < MAX_SCENES; i++) if (g_scenes[i] == sc) g_scenes[i] = NULL;
    CullStats(sc);
    Log("releaseScene %p (%ld frames, %ld actors created, %ld released)", sc, sc->frames, sc->created, sc->released);
    for (i = 0; i < sc->nActors; i++) {   /* GRB freed them with the scene */
        Actor *a = sc->actors[i]; int k;
        for (k = 0; k < a->nShapes; k++) free(a->shapes[k]);
        free(a->shapes); free(a->pShapes); free(a->pBody); free(a);
    }
    if (sc->nMaskStat) DumpMaskStats(sc);
    if (sc->triedMassScene)
        Log("density-derived convex mass properties: %ld computed by CPU PhysX, %ld estimated", sc->cpuMassFits, sc->cpuMassFallbacks);
    if (g_apexBoundsPoseReturn[0])
        Log("APEX debris bounds disagreements: %ld actors with origin only outside, %ld with centre of mass only outside",
            sc->originOnlyOutside, sc->massOnlyOutside);
    if (sc->massScene)
        ((PFN_ReleaseActor)VT(g_nx284, NX284_RELEASE_SCENE))(g_nx284, 0, sc->massScene);
    for (i = 0; i < sc->nMirror; i++) free(sc->mirror[i].shapes);
    free(sc->actors); free(sc->convex); free(sc->mirror); free(sc->meshes); free(sc->pending); free(sc->hullExt);
    LeaveCriticalSection(&sc->cs);
    DeleteCriticalSection(&sc->cs);
    free(sc);
}

/* ------------------------------------------------------------------ exports */
__declspec(dllexport) void *__cdecl PrbCreatePhysicsSDK(DWORD version, void *alloc, void *out, const DWORD *desc, int *err)
{
    static int tried;
    Log("PrbCreatePhysicsSDK(version %08lX, allocator %p, output %p, desc {%lu, %ld})", version, alloc, out,
        desc ? desc[0] : 0, desc ? (long)desc[1] : 0);
    if (!tried) {
        char ini[MAX_PATH];
        tried = 1;
        snprintf(ini, sizeof ini, "%s\\ArkhamPhysXFix.ini", g_dir);
        g_keepWeightlessDebris = GetPrivateProfileIntA("Bridge", "KeepWeightlessDebris", 0, ini) != 0;
        Log("Weightless debris retention: %s (KeepWeightlessDebris)", g_keepWeightlessDebris ? "on" : "off");
        g_realTimeStep = GetPrivateProfileIntA("Bridge", "RealTimeDebrisSpeed", 1, ini) != 0 && !getenv("RRB_FIXED_STEP");
        g_useShapeCache = GetPrivateProfileIntA("Bridge", "ShapeCache", 1, ini) != 0;
        g_noFilter = getenv("RRB_NOFILTER") != NULL; g_noComFix = getenv("RRB_NOCOMFIX") != NULL;
        g_bodyNoGravity = getenv("RRB_BODY_GRAVITY") == NULL;
        g_noFields = getenv("RRB_NOFIELDS") != NULL; g_ffNoMask = getenv("RRB_FF_NOMASK") != NULL;
        g_cpuCull = getenv("RRB_CPU_CULL") != NULL; g_cpuTime = getenv("RRB_CPU_TIME") != NULL;
        g_noSleepFix = getenv("RRB_NOSLEEPFIX") != NULL;
        if (getenv("RRB_SLEEP_ENERGY")) g_sleepEnergy = (float)atof(getenv("RRB_SLEEP_ENERGY"));
        if (getenv("RRB_MATERIAL")) sscanf(getenv("RRB_MATERIAL"), "%f,%f,%f", &g_matDynamic, &g_matStatic, &g_matRestitution);
        Log("contact material: dynamic friction %.2f, static friction %.2f, restitution %.2f (%s)", g_matDynamic, g_matStatic, g_matRestitution,
            getenv("RRB_MATERIAL") ? "RRB_MATERIAL" : "stock RRB solver defaults");
        Log("options: debris bounds point %s, step time %s, chunk sleeping %s %.2f)",
            g_cpuCull ? "centre of mass (RRB_CPU_CULL)" : "actor origin (stock GPU)",
            g_cpuTime ? "CPU scene elapsed time (RRB_CPU_TIME)" : g_realTimeStep ? "1/60 per frame (stock GPU), real frame time above 64 fps (RealTimeDebrisSpeed)"
                           : "APEX's fixed 1/60 per frame (stock GPU)",
            g_noSleepFix ? "GRB default (RRB_NOSLEEPFIX)" : "energy test, same cut-off as APEX's CPU chunks (GRB threshold",
            g_sleepEnergy);
        Log("options: groups-mask filtering %s, chunk centre-of-mass fix %s, body flag 1 (no gravity) %s, game force fields %s%s",
            g_noFilter ? "OFF" : "on", g_noComFix ? "OFF" : "on", g_bodyNoGravity ? "honoured, like PhysX on the CPU" : "ignored (RRB_BODY_GRAVITY)",
            g_noFields ? "OFF (RRB_NOFIELDS)" : "applied to GRB debris",
            g_noFields ? "" : g_ffNoMask ? " to every debris piece inside them (RRB_FF_NOMASK)" : " that the game's groups-mask filter lets through, like PhysX on the CPU");
        g_backendOk = InitBackend(desc ? desc[0] : 128);
    }
    if (err) *err = g_backendOk ? 0 : 1;
    Log("PrbCreatePhysicsSDK -> %s", g_backendOk ? "GRB_1 backend ready" : "FAILED (APEX will fall back to the CPU)");
    return g_backendOk ? &g_sdk : NULL;
}
/* Test hook for rrbdrive (APEX only looks up the two Prb exports): GRB's sleep state of an RRB
 * actor; -1 if it has no GRB body. */
__declspec(dllexport) int __cdecl RrbDebugIsSleeping(Actor *a)
{
    if (!a || !a->grb || !a->hasBody) return -1;
    return ((BYTE (TC *)(void *, void *))VT(a->grb, GRB_ACTOR_ISSLEEPING))(a->grb, 0) != 0;
}
/* Test hook for rrbdrive: run the frame timing on a virtual clock (ms); < 0 = real time */
__declspec(dllexport) void __cdecl RrbDebugSetClock(double ms) { g_testClockMs = ms; }
__declspec(dllexport) void __cdecl PrbReleasePhysicsSDK(void *sdk)
{
    Log("PrbReleasePhysicsSDK(%p)", sdk);
}

static void InitVtables(void)
{
    void *s[8] = { Sdk_createScene, Sdk_stub1, Sdk_stub1, Sdk_stub1, Sdk_slot4, Sdk_stub2, Sdk_stub2, Sdk_releaseScene };
    void *c[28] = { RSc_createActor, RSc_createActorSet, RSc_createForceField, RSc_registerConvex, RSc_releaseActor,
                    RSc_releaseActorSet, RSc_releaseForceField, RSc_unregisterConvex, RSc_interop, RSc_simulate,
                    RSc_fetchResults, RSc_getNbActors, RSc_getActors, RSc_getSpacing, RSc_debugCount, RSc_debugArray,
                    RSc_getDebugRenderable, RSc_getBounds, RSc_setDebugVis, RSc_setInt, RSc_setFilterOps,
                    RSc_setFilterBool, RSc_setFilter0, RSc_setFilter1, RSc_setBounds, RSc_getSdk, RSc_slot26, RSc_slot27 };
    void *a[18] = { RA_dtor, RA_getNbShapes, RA_getShapes, RA_createShape, RA_releaseShape, RA_setGlobalPose,
                    RA_setLinVel, RA_setAngVel, RA_addForceAtPos, RA_getType, RA_getGlobalPose, RA_getLinVel,
                    RA_getAngVel, RA_zeroVec, RA_getInvMass, RA_pose, RA_flag15, RA_isNonStatic };
    void *h[6] = { RS_dtor, RS_getGlobalPose, RS_getLocalPose, RS_setGlobalPose, RS_setLocalPose, RS_saveToDesc };
    memcpy(g_sdkVt, s, sizeof s); memcpy(g_sceneVt, c, sizeof c); memcpy(g_actorVt, a, sizeof a); memcpy(g_shapeVt, h, sizeof h);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID res)
{
    if (reason == DLL_PROCESS_ATTACH) {
        char path[MAX_PATH], *sl;
        DisableThreadLibraryCalls(inst);
        InitializeCriticalSection(&g_logCs);
        GetModuleFileNameA(inst, g_dir, sizeof g_dir);
        sl = strrchr(g_dir, '\\'); if (sl) *sl = 0;
        _snprintf(path, sizeof path, "%s\\RRB-bridge.log", g_dir); path[sizeof path - 1] = 0;
        g_log = fopen(path, "w");
        InitVtables();
        Log("RRB bridge %s (GRB_1 backend) loaded from %s", BRIDGE_VERSION, g_dir);
    } else if (reason == DLL_PROCESS_DETACH) {
        if (g_log && !res) { Log("unloaded"); fclose(g_log); g_log = NULL; }
    }
    return TRUE;
}
