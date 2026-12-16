/*
 * Batman: Arkham Asylum GPU PhysX fix - PhysXLoader.dll proxy (v0.1, diagnostics)
 *
 * Same approach as the Cryostasis PhysX Fix: this DLL sits next to
 * ShippingPC-BmGame.exe as PhysXLoader.dll, forwards every export to NVIDIA's real
 * PhysXLoader.dll, and wraps what the game hands to PhysX. GPU PhysX stays on.
 *
 * v0.1 finds the root cause of:
 *   - the crash when leaving the Morgue after the first Scarecrow sequence
 *   - the frame-rate collapse in the second Scarecrow sequence
 * by recording, in ArkhamPhysXFix.log next to the game exe:
 *   - every PhysX error / warning / assert the SDK reports (de-duplicated, with
 *     per-10-second counts so error spam - the cause of the Cryostasis stutter -
 *     shows up)
 *   - which PhysX/APEX/GRB/CUDA modules are actually loaded (and when)
 *   - every serious CPU exception with module+offset and a call stack, plus a
 *     minidump (ArkhamPhysXFix_crash_N.dmp, at most 3) for crash analysis.
 *
 * One behaviour change: if PhysX reports an assert and the game answers
 * "breakpoint" (which raises int3 = instant crash in a shipping build), the proxy
 * answers "continue" instead and logs it.
 *
 * Build: build.cmd (MSVC, x86).
 */
#include <windows.h>
#include <tlhelp32.h>
#include <string.h>
#include <intrin.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#pragma intrinsic(_ReturnAddress)

#define FIX_VERSION "0.19.0"
#pragma comment(lib, "winmm.lib")
#include <mmsystem.h>
#include <pdh.h>
#pragma comment(lib, "pdh.lib")

static volatile LONG g_exiting; /* process is terminating: never block on a lock */

/* ---- logging -------------------------------------------------------------- */

static char g_dir[MAX_PATH];     /* folder of this DLL, with trailing backslash */
static char g_logPath[MAX_PATH];
static CRITICAL_SECTION g_logLock;
static int g_logReady;

static void LogLine(const char *msg)
{
    HANDLE f;
    DWORD w;
    SYSTEMTIME t;
    char buf[1100];
    if (!g_logReady)
        return;
    GetLocalTime(&t);
    wsprintfA(buf, "%02d:%02d:%02d.%03d  ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    lstrcpynA(buf + 14, msg, (int)sizeof(buf) - 16);
    { /* PhysX/APEX messages contain newlines: keep one entry per line */
        char *c;
        int len = lstrlenA(buf);
        while (len > 14 && (buf[len - 1] == '\n' || buf[len - 1] == '\r'))
            buf[--len] = 0;
        for (c = buf; *c; c++)
            if (*c == '\n' || *c == '\r')
                *c = ' ';
    }
    lstrcatA(buf, "\r\n");
    if (g_exiting) {
        if (!TryEnterCriticalSection(&g_logLock))
            return;
    } else {
        EnterCriticalSection(&g_logLock);
    }
    f = CreateFileA(g_logPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (f != INVALID_HANDLE_VALUE) {
        WriteFile(f, buf, (DWORD)strlen(buf), &w, NULL);
        CloseHandle(f);
    }
    LeaveCriticalSection(&g_logLock);
}

/* "PhysXCore.dll+1a2b3c" for any address */
static void DescribeAddress(const void *addr, char *out, int outLen)
{
    HMODULE hm = NULL;
    char mod[MAX_PATH];
    const char *name;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)addr, &hm) &&
        GetModuleFileNameA(hm, mod, MAX_PATH)) {
        name = strrchr(mod, '\\');
        name = name ? name + 1 : mod;
        if (lstrlenA(name) > outLen - 12)
            name += lstrlenA(name) - (outLen - 12);
        wsprintfA(out, "%s+%lx", name, (unsigned long)((const char *)addr - (const char *)hm));
    } else {
        wsprintfA(out, "%p", addr);
    }
}

/* ---- NVIDIA real loader --------------------------------------------------- */

static const char *g_names[10] = {
    "NxCreateModule", "NxCreatePhysicsSDK", "NxCreatePhysicsSDKWithID",
    "NxGetCookingLib", "NxGetCookingLibWithID", "NxGetFoundationSDK",
    "NxGetPhysicsSDK", "NxGetPhysicsSDKAllocator", "NxGetUtilLib",
    "NxReleasePhysicsSDK"};
static FARPROC g_fn[10];
static HMODULE g_real;
static volatile LONG g_initDone;

static HMODULE LoadRealLoader(void)
{
    static const char *envs[2] = {"%ProgramFiles(x86)%", "%ProgramFiles%"};
    char path[MAX_PATH * 2];
    int i;
    for (i = 0; i < 2; i++) {
        DWORD n = ExpandEnvironmentStringsA(envs[i], path, MAX_PATH);
        HMODULE h;
        if (n == 0 || n >= MAX_PATH || path[0] == '%')
            continue;
        lstrcatA(path, "\\NVIDIA Corporation\\PhysX\\Common\\PhysXLoader.dll");
        h = LoadLibraryA(path);
        if (h)
            return h;
    }
    return NULL;
}

static void __cdecl EnsureInit(void)
{
    int i;
    if (g_initDone)
        return;
    g_real = LoadRealLoader();
    if (!g_real) {
        LogLine("ERROR: NVIDIA PhysXLoader.dll not found in Program Files\\NVIDIA Corporation\\PhysX\\Common");
        MessageBoxA(NULL,
                    "Arkham PhysX Fix: NVIDIA PhysX (PhysXLoader.dll) was not found.\n"
                    "Install NVIDIA PhysX System Software, or delete PhysXLoader.dll from the game's Binaries folder.",
                    "Arkham Asylum PhysX Fix", MB_ICONERROR);
        ExitProcess(1);
    }
    for (i = 0; i < 10; i++)
        g_fn[i] = GetProcAddress(g_real, g_names[i]);
    InterlockedExchange(&g_initDone, 1);
}

#define FORWARD(name, idx)                          \
    __declspec(naked) void Fwd_##name(void)          \
    {                                                \
        __asm call EnsureInit                        \
        __asm jmp dword ptr [g_fn + idx * 4]         \
    }

FORWARD(NxCreateModule, 0)
FORWARD(NxCreatePhysicsSDKWithID, 2)
FORWARD(NxGetCookingLib, 3)
FORWARD(NxGetCookingLibWithID, 4)
FORWARD(NxGetFoundationSDK, 5)
FORWARD(NxGetPhysicsSDK, 6)
FORWARD(NxGetPhysicsSDKAllocator, 7)
FORWARD(NxGetUtilLib, 8)
FORWARD(NxReleasePhysicsSDK, 9)

/* ---- PhysX error report table ---------------------------------------------- */

#define MAX_MSGS 256
typedef struct {
    unsigned hash;
    int code;
    LONG total;
    LONG window; /* count since the last summary */
    char text[200];
} MsgEntry;

static MsgEntry g_msgs[MAX_MSGS];
static int g_msgCount;
static LONG g_msgOverflow;
static CRITICAL_SECTION g_msgLock;

static const char *ErrorCodeName(int code)
{
    static const char *n[] = {"NO_ERROR", "INVALID_PARAMETER", "INVALID_OPERATION", "OUT_OF_MEMORY",
                              "INTERNAL_ERROR", "ASSERTION", "DB_INFO", "DB_WARNING", "DB_PRINT"};
    return (code >= 0 && code <= 8) ? n[code] : "UNKNOWN";
}

static unsigned HashStr(unsigned h, const char *s)
{
    if (!s)
        return h;
    while (*s)
        h = h * 31u + (unsigned char)*s++;
    return h;
}

/* Records one report. The first occurrence is logged in full immediately; repeats
   are only counted and appear in the 10-second summaries. */
static void RecordReport(int code, const char *msg, const char *file, int line)
{
    unsigned h = HashStr(HashStr((unsigned)code * 2654435761u + (unsigned)line, msg), file);
    int i, isNew = 0;
    char text[200], full[700], where[64];
    EnterCriticalSection(&g_msgLock);
    for (i = 0; i < g_msgCount; i++)
        if (g_msgs[i].hash == h)
            break;
    if (i == g_msgCount) {
        if (g_msgCount < MAX_MSGS) {
            const char *base = file ? strrchr(file, '\\') : NULL;
            base = base ? base + 1 : (file ? file : "?");
            wsprintfA(text, "%s: %.150s (%.30s:%d)", ErrorCodeName(code), msg ? msg : "(null)", base, line);
            g_msgs[i].hash = h;
            g_msgs[i].code = code;
            lstrcpynA(g_msgs[i].text, text, sizeof(g_msgs[i].text));
            g_msgCount++;
            isNew = 1;
        } else {
            g_msgOverflow++;
            i = -1;
        }
    }
    if (i >= 0) {
        g_msgs[i].total++;
        g_msgs[i].window++;
    }
    LeaveCriticalSection(&g_msgLock);
    if (isNew) {
        DescribeAddress(_ReturnAddress(), where, sizeof(where));
        wsprintfA(full, "PhysX %s [new] %.400s | file %.120s:%d | reported from %s", ErrorCodeName(code),
                  msg ? msg : "(null)", file ? file : "?", line, where);
        LogLine(full);
    }
}

static void LogAllSceneStats(int final);

static void LogSummary(int final)
{
    int i;
    LONG windowTotal = 0;
    char buf[400];
    if (g_exiting) {
        if (!TryEnterCriticalSection(&g_msgLock))
            return;
    } else {
        EnterCriticalSection(&g_msgLock);
    }
    for (i = 0; i < g_msgCount; i++)
        windowTotal += g_msgs[i].window;
    if (windowTotal || final) {
        if (final)
            wsprintfA(buf, "Totals for this session (%d distinct PhysX reports, %ld not tracked):", g_msgCount,
                      g_msgOverflow);
        else
            wsprintfA(buf, "PhysX reports in the last 10 s: %ld", windowTotal);
        LogLine(buf);
        for (i = 0; i < g_msgCount; i++) {
            LONG n = final ? g_msgs[i].total : g_msgs[i].window;
            if (n) {
                wsprintfA(buf, "    %6ld x  %s", n, g_msgs[i].text);
                LogLine(buf);
            }
            g_msgs[i].window = 0;
        }
    }
    LeaveCriticalSection(&g_msgLock);
    LogAllSceneStats(final);
}

/* ---- NxUserOutputStream wrapper ---------------------------------------------
 * PhysX 2.8 NxUserOutputStream vtable:
 *   0 reportError(NxErrorCode, const char *msg, const char *file, int line)
 *   1 reportAssertViolation(const char *msg, const char *file, int line) -> NxAssertResponse
 *   2 print(const char *msg)
 * thiscall methods are implemented/called as __fastcall (ecx = this, edx unused). */

typedef void(__fastcall *PFN_ReportError)(void *self, void *edx, int code, const char *msg, const char *file, int line);
typedef int(__fastcall *PFN_ReportAssert)(void *self, void *edx, const char *msg, const char *file, int line);
typedef void(__fastcall *PFN_Print)(void *self, void *edx, const char *msg);

typedef struct {
    void **vtbl;
    void *inner; /* the game's own output stream, or NULL */
} OutStream;

static OutStream g_out;
static LONG g_assertOverrides;

static void __fastcall Out_ReportError(OutStream *self, void *edx, int code, const char *msg, const char *file, int line)
{
    RecordReport(code, msg, file, line);
    if (self->inner)
        (*(PFN_ReportError *)(*(char **)self->inner + 0))(self->inner, edx, code, msg, file, line);
}

static int __fastcall Out_ReportAssert(OutStream *self, void *edx, const char *msg, const char *file, int line)
{
    int r = 0; /* NX_AR_CONTINUE */
    RecordReport(5, msg, file, line);
    if (self->inner)
        r = (*(PFN_ReportAssert *)(*(char **)self->inner + 4))(self->inner, edx, msg, file, line);
    if (r == 2) { /* NX_AR_BREAKPOINT -> int3 -> crash in a shipping build */
        char buf[300];
        LONG n = InterlockedIncrement(&g_assertOverrides);
        if (n <= 20) {
            wsprintfA(buf, "Assert answered with BREAKPOINT by the game; continuing instead (#%ld): %.200s", n,
                      msg ? msg : "");
            LogLine(buf);
        }
        r = 1; /* NX_AR_IGNORE */
    }
    return r;
}

static void __fastcall Out_Print(OutStream *self, void *edx, const char *msg)
{
    RecordReport(8, msg, NULL, 0);
    if (self->inner)
        (*(PFN_Print *)(*(char **)self->inner + 8))(self->inner, edx, msg);
}

static void __fastcall Out_Dtor(OutStream *self, void *edx, unsigned flags)
{
    (void)self; (void)edx; (void)flags; /* static object: never freed */
}

static void *g_outVtbl[4] = {(void *)Out_ReportError, (void *)Out_ReportAssert, (void *)Out_Print, (void *)Out_Dtor};

/* ---- loaded-module watcher ------------------------------------------------- */

static int IsInteresting(const char *name)
{
    static const char *keys[] = {"physx", "nxcooking", "apex", "rrb", "grb", "cudart", "nvcuda", "pxtask", NULL};
    char low[MAX_PATH];
    int i;
    lstrcpynA(low, name, MAX_PATH);
    CharLowerA(low);
    for (i = 0; keys[i]; i++)
        if (strstr(low, keys[i]))
            return 1;
    return 0;
}

#define MAX_MODS 64
static char g_seenMods[MAX_MODS][MAX_PATH];
static int g_seenCount;

static void ScanModules(void)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    MODULEENTRY32 me;
    char now[MAX_MODS][MAX_PATH];
    int nNow = 0, i, j;
    if (snap == INVALID_HANDLE_VALUE)
        return;
    me.dwSize = sizeof(me);
    if (Module32First(snap, &me)) {
        do {
            if (IsInteresting(me.szModule) && nNow < MAX_MODS)
                lstrcpynA(now[nNow++], me.szExePath, MAX_PATH);
        } while (Module32Next(snap, &me));
    }
    CloseHandle(snap);
    for (i = 0; i < nNow; i++) {
        for (j = 0; j < g_seenCount; j++)
            if (!lstrcmpiA(now[i], g_seenMods[j]))
                break;
        if (j == g_seenCount) {
            char buf[MAX_PATH + 64], ver[48] = "";
            DWORD dummy, sz = GetFileVersionInfoSizeA(now[i], &dummy);
            if (sz && sz < 65536) {
                void *vi = HeapAlloc(GetProcessHeap(), 0, sz);
                VS_FIXEDFILEINFO *ffi;
                UINT len;
                if (vi && GetFileVersionInfoA(now[i], 0, sz, vi) && VerQueryValueA(vi, "\\", (void **)&ffi, &len))
                    wsprintfA(ver, " (v%u.%u.%u.%u)", HIWORD(ffi->dwFileVersionMS), LOWORD(ffi->dwFileVersionMS),
                              HIWORD(ffi->dwFileVersionLS), LOWORD(ffi->dwFileVersionLS));
                if (vi)
                    HeapFree(GetProcessHeap(), 0, vi);
            }
            wsprintfA(buf, "Module loaded: %s%s", now[i], ver);
            LogLine(buf);
        }
    }
    for (j = 0; j < g_seenCount; j++) {
        for (i = 0; i < nNow; i++)
            if (!lstrcmpiA(now[i], g_seenMods[j]))
                break;
        if (i == nNow) {
            char buf[MAX_PATH + 32];
            wsprintfA(buf, "Module unloaded: %s", g_seenMods[j]);
            LogLine(buf);
        }
    }
    for (i = 0; i < nNow; i++)
        lstrcpynA(g_seenMods[i], now[i], MAX_PATH);
    g_seenCount = nNow;
}

static void QlReport(void);
static DWORD WINAPI MonitorThread(void *arg)
{
    int tick = 0;
    (void)arg;
    for (;;) {
        Sleep(2000);
        ScanModules();
        QlReport();
        if (++tick % 5 == 0)
            LogSummary(0);
    }
}

/* ---- sampling CPU profiler ----------------------------------------------------
 * Every ~2 ms each game thread is briefly suspended and its instruction pointer
 * recorded. Nothing that can take a lock (heap, loader, file I/O) runs while a
 * thread is suspended: addresses are mapped to modules afterwards from a private
 * module table. Every 10 s the busiest threads are logged with their CPU time and
 * where it was spent. This shows whether the Scarecrow slowdown is CPU PhysX
 * (PhysXCore.dll), waiting on the GPU (nvcuda), APEX, or the game itself. */

#define PROF_MAX_THREADS 128
#define PROF_MAX_MODS    256
#define PROF_HOT_BUCKETS 64
#define PROF_WAIT_SITES  24
#define PROF_STACK_DW    768 /* 3 KB of stack scanned per waiting sample */

typedef struct {
    DWORD tid;
    HANDLE h;
    ULONGLONG cpuStart; /* kernel+user 100ns at window start */
    LONG samples;
    LONG modHits[PROF_MAX_MODS + 1]; /* last = unknown */
    DWORD hotAddr[PROF_HOT_BUCKETS];
    LONG hotHits[PROF_HOT_BUCKETS];
    int alive;
    /* v0.7: where the thread is blocked when sampled inside a Windows wait
     * (first two return addresses outside system DLLs, found by scanning its stack) */
    LONG waitSamples;
    DWORD waitA[PROF_WAIT_SITES], waitB[PROF_WAIT_SITES];
    LONG waitHits[PROF_WAIT_SITES];
} ProfThread;

typedef struct {
    DWORD base, end;
    char name[40];
    int system; /* Windows / C runtime DLL: frames in it are not a "wait site" */
} ProfMod;

static ProfThread g_pt[PROF_MAX_THREADS];
static int g_ptCount;
static ProfMod g_pm[PROF_MAX_MODS];
static int g_pmCount;
static DWORD g_profTid;

static ULONGLONG ThreadCpu(HANDLE h)
{
    FILETIME c, e, k, u;
    if (!GetThreadTimes(h, &c, &e, &k, &u))
        return 0;
    return (((ULONGLONG)k.dwHighDateTime << 32) | k.dwLowDateTime) + (((ULONGLONG)u.dwHighDateTime << 32) | u.dwLowDateTime);
}

static void ProfRefreshModules(void)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    MODULEENTRY32 me;
    static unsigned char live[PROF_MAX_MODS];
    int n = 0;
    if (snap == INVALID_HANDLE_VALUE)
        return;
    me.dwSize = sizeof(me);
    memset(live, 0, sizeof(live));
    if (Module32First(snap, &me)) {
        do {
            int i;
            DWORD b = (DWORD)(ULONG_PTR)me.modBaseAddr;
            /* keep existing index for a module already known (stable histograms) */
            for (i = 0; i < g_pmCount; i++)
                if (g_pm[i].base == b && !lstrcmpiA(g_pm[i].name, me.szModule))
                    break;
            if (i == g_pmCount && g_pmCount < PROF_MAX_MODS) {
                g_pm[g_pmCount].base = b;
                g_pm[g_pmCount].end = b + me.modBaseSize;
                lstrcpynA(g_pm[g_pmCount].name, me.szModule, sizeof(g_pm[0].name));
                {
                    static const char *sys[] = {"ntdll.dll", "kernel32.dll", "kernelbase.dll", "win32u.dll",
                                                "user32.dll", "msvcr80.dll", "msvcr90.dll", "msvcrt.dll",
                                                "ucrtbase.dll", "combase.dll", "rpcrt4.dll", "gdi32.dll",
                                                "gdi32full.dll", "sechost.dll"};
                    int s;
                    g_pm[g_pmCount].system = 0;
                    for (s = 0; s < (int)(sizeof(sys) / sizeof(sys[0])); s++)
                        if (!lstrcmpiA(me.szModule, sys[s]))
                            g_pm[g_pmCount].system = 1;
                }
                g_pmCount++;
            }
            if (i < PROF_MAX_MODS)
                live[i] = 1;
            n++;
        } while (Module32Next(snap, &me));
    }
    CloseHandle(snap);
    /* An unloaded DLL keeps its index (histograms) but not its addresses: another DLL can be
     * loaded there. Before 0.18.1 the bridge's cooking DLL was reported as PhysXDevice.dll. */
    if (n)
        for (n = 0; n < g_pmCount; n++)
            if (!live[n])
                g_pm[n].base = g_pm[n].end = 0;
}

static int ProfModIndex(DWORD eip)
{
    int i;
    for (i = 0; i < g_pmCount; i++)
        if (eip >= g_pm[i].base && eip < g_pm[i].end)
            return i;
    return PROF_MAX_MODS;
}

static void ProfRefreshThreads(void)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te;
    DWORD pid = GetCurrentProcessId();
    int i;
    if (snap == INVALID_HANDLE_VALUE)
        return;
    for (i = 0; i < g_ptCount; i++)
        g_pt[i].alive = 0;
    te.dwSize = sizeof(te);
    if (Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID != pid || te.th32ThreadID == g_profTid)
                continue;
            for (i = 0; i < g_ptCount; i++)
                if (g_pt[i].tid == te.th32ThreadID)
                    break;
            if (i == g_ptCount) {
                HANDLE h;
                if (g_ptCount >= PROF_MAX_THREADS)
                    continue;
                h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE,
                               te.th32ThreadID);
                if (!h)
                    continue;
                memset(&g_pt[i], 0, sizeof(g_pt[i]));
                g_pt[i].tid = te.th32ThreadID;
                g_pt[i].h = h;
                g_pt[i].cpuStart = ThreadCpu(h);
                g_ptCount++;
            }
            g_pt[i].alive = 1;
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);
    /* drop exited threads */
    for (i = 0; i < g_ptCount;) {
        if (!g_pt[i].alive) {
            CloseHandle(g_pt[i].h);
            g_pt[i] = g_pt[--g_ptCount];
        } else {
            i++;
        }
    }
}

/* 1 if 'ret' looks like a return address: inside a non-system module and right
 * after a call instruction */
static int ProfIsReturnAddr(DWORD ret)
{
    int m = ProfModIndex(ret);
    const unsigned char *p = (const unsigned char *)(ULONG_PTR)ret;
    if (m == PROF_MAX_MODS || g_pm[m].system || ret - g_pm[m].base < 0x1000)
        return 0;
    __try {
        if (p[-5] == 0xE8)                                    /* call rel32 */
            return 1;
        if (p[-6] == 0xFF && (p[-5] & 0x38) == 0x10)          /* call [disp32] / [reg+disp32] */
            return 1;
        if (p[-3] == 0xFF && (p[-2] & 0xF8) == 0x50)          /* call [reg+disp8] */
            return 1;
        if (p[-2] == 0xFF && ((p[-1] & 0xF8) == 0xD0 || (p[-1] & 0xF8) == 0x10)) /* call reg / [reg] */
            return 1;
        if (p[-7] == 0xFF && p[-6] == 0x94)                   /* call [reg*s+disp32] */
            return 1;
        if (p[-4] == 0xFF && p[-3] == 0x54)                   /* call [reg*s+disp8] */
            return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return 0;
}

static DWORD g_gameTid; /* thread that calls NxScene::simulate (the game thread) */

/* ---- v0.8: deep PhysX profile -------------------------------------------------
 * For every sample whose EIP is inside PhysXCore.dll (any thread): exclusive hits
 * per 16-byte code block, and inclusive hits per return address into PhysXCore
 * found on the stack (each counted once per sample). Seconds with heavy PhysX
 * work are written to ArkhamPhysXFix_prof.txt for offline analysis against the
 * disassembly: inclusive counts say which PhysX phase (broad phase, contacts,
 * solver, islands...) the step time goes to. */
#define DP_SIZE 16384
typedef struct {
    DWORD rva;
    LONG n;
} DpEnt;
static DpEnt g_dpExcl[DP_SIZE], g_dpIncl[DP_SIZE];
static LONG g_dpSamples, g_dpDumps;
static int g_coreMod = -1;

static void DpAdd(DpEnt *t, DWORD rva)
{
    DWORD k = (rva * 2654435761u) >> 18, probes;
    for (probes = 0; probes < 64; probes++, k = (k + 1) & (DP_SIZE - 1)) {
        if (t[k].n && t[k].rva == rva) {
            t[k].n++;
            return;
        }
        if (!t[k].n) {
            t[k].rva = rva;
            t[k].n = 1;
            return;
        }
    }
}

static int DpCmp(const void *a, const void *b)
{
    return ((const DpEnt *)b)->n - ((const DpEnt *)a)->n;
}

static void DpWrite(HANDLE f, const char *s)
{
    DWORD w;
    WriteFile(f, s, (DWORD)lstrlenA(s), &w, NULL);
}

static void DpDumpSection(HANDLE f, DpEnt *t, char tag, int top)
{
    static DpEnt tmp[DP_SIZE];
    int n = 0, i;
    char line[64];
    for (i = 0; i < DP_SIZE; i++)
        if (t[i].n)
            tmp[n++] = t[i];
    qsort(tmp, (size_t)n, sizeof(DpEnt), DpCmp);
    for (i = 0; i < n && i < top; i++) {
        wsprintfA(line, "%c %lx %ld\r\n", tag, (unsigned long)tmp[i].rva, tmp[i].n);
        DpWrite(f, line);
    }
}

/* once per second from the profiler thread */
static void DpReport(void)
{
    if (g_dpSamples >= 160 && g_dpDumps < 40) {
        char path[MAX_PATH], line[128];
        SYSTEMTIME t;
        HANDLE f;
        wsprintfA(path, "%sArkhamPhysXFix_prof.txt", g_dir);
        f = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f != INVALID_HANDLE_VALUE) {
            GetLocalTime(&t);
            wsprintfA(line, "=== %02d:%02d:%02d PhysXCore samples %ld (v%s)\r\n", t.wHour, t.wMinute, t.wSecond, g_dpSamples,
                      FIX_VERSION);
            DpWrite(f, line);
            DpDumpSection(f, g_dpExcl, 'E', 200);
            DpDumpSection(f, g_dpIncl, 'I', 300);
            CloseHandle(f);
            if (g_dpDumps++ == 0)
                LogLine("deep PhysX profile: heavy PhysX seconds are written to ArkhamPhysXFix_prof.txt");
        }
    }
    g_dpSamples = 0;
    memset(g_dpExcl, 0, sizeof(g_dpExcl));
    memset(g_dpIncl, 0, sizeof(g_dpIncl));
}

static void DpSample(DWORD eip, const DWORD *stk, int n)
{
    DWORD base = g_pm[g_coreMod].base, end = g_pm[g_coreMod].end, seen[48];
    int k, ns = 0;
    g_dpSamples++;
    DpAdd(g_dpExcl, (eip - base) & ~0xFu);
    for (k = 0; k < n && ns < 48; k++) {
        DWORD r = stk[k];
        int s, dup = 0;
        if (r <= base || r >= end || !ProfIsReturnAddr(r))
            continue;
        for (s = 0; s < ns; s++)
            if (seen[s] == r) { dup = 1; break; }
        if (dup)
            continue;
        seen[ns++] = r;
        DpAdd(g_dpIncl, r - base);
    }
}

static void ProfSampleOnce(void)
{
    static DWORD eips[PROF_MAX_THREADS];
    static DWORD stk[PROF_MAX_THREADS][PROF_STACK_DW];
    static int stkN[PROF_MAX_THREADS];
    static char inCore[PROF_MAX_THREADS];
    int i;
    CONTEXT ctx;
    if (g_coreMod < 0 || g_coreMod >= g_pmCount || lstrcmpiA(g_pm[g_coreMod].name, "PhysXCore.dll")) {
        g_coreMod = -1;
        for (i = 0; i < g_pmCount; i++)
            if (!lstrcmpiA(g_pm[i].name, "PhysXCore.dll"))
                g_coreMod = i;
    }
    /* phase 1: suspend / get context / copy some stack / resume. No locks: the
     * copy is a plain memcpy of committed stack memory above ESP. */
    for (i = 0; i < g_ptCount; i++) {
        eips[i] = 0;
        stkN[i] = 0;
        inCore[i] = 0;
        if (SuspendThread(g_pt[i].h) == (DWORD)-1)
            continue;
        ctx.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(g_pt[i].h, &ctx)) {
            int m = ProfModIndex(ctx.Eip);
            eips[i] = ctx.Eip;
            inCore[i] = (char)(m == g_coreMod && m >= 0);
            if (m != PROF_MAX_MODS && (g_pm[m].system || inCore[i])) {
                MEMORY_BASIC_INFORMATION mbi;
                DWORD esp = ctx.Esp & ~3u;
                if (VirtualQuery((void *)(ULONG_PTR)esp, &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT) {
                    DWORD end = (DWORD)(ULONG_PTR)mbi.BaseAddress + (DWORD)mbi.RegionSize;
                    DWORD n = (end - esp) / 4;
                    if (n > PROF_STACK_DW)
                        n = PROF_STACK_DW;
                    __try {
                        memcpy(stk[i], (void *)(ULONG_PTR)esp, n * 4);
                        stkN[i] = (int)n;
                    } __except (EXCEPTION_EXECUTE_HANDLER) {
                        stkN[i] = 0;
                    }
                }
            }
        }
        ResumeThread(g_pt[i].h);
    }
    /* phase 2: attribute */
    for (i = 0; i < g_ptCount; i++) {
        int m, b, slot = -1;
        DWORD bucket;
        if (!eips[i])
            continue;
        m = ProfModIndex(eips[i]);
        g_pt[i].modHits[m]++;
        g_pt[i].samples++;
        if (inCore[i]) {
            DpSample(eips[i], stk[i], stkN[i]);
        } else if (stkN[i]) { /* blocked in Windows: who called into it? */
            DWORD a = 0, c = 0;
            int k, w;
            for (k = 0; k < stkN[i]; k++)
                if (ProfIsReturnAddr(stk[i][k])) {
                    if (!a)
                        a = stk[i][k];
                    else if (stk[i][k] != a) {
                        c = stk[i][k];
                        break;
                    }
                }
            g_pt[i].waitSamples++;
            slot = -1;
            for (w = 0; w < PROF_WAIT_SITES; w++) {
                if (g_pt[i].waitHits[w] && g_pt[i].waitA[w] == a && g_pt[i].waitB[w] == c) { slot = w; break; }
                if (slot < 0 && !g_pt[i].waitHits[w]) slot = w;
            }
            if (slot >= 0) {
                g_pt[i].waitA[slot] = a;
                g_pt[i].waitB[slot] = c;
                g_pt[i].waitHits[slot]++;
            }
            slot = -1;
        }
        bucket = eips[i] & ~0xFFu; /* 256-byte buckets */
        for (b = 0; b < PROF_HOT_BUCKETS; b++) {
            if (g_pt[i].hotAddr[b] == bucket) { slot = b; break; }
            if (slot < 0 && !g_pt[i].hotHits[b]) slot = b;
        }
        if (slot >= 0) {
            g_pt[i].hotAddr[slot] = bucket;
            g_pt[i].hotHits[slot]++;
        }
    }
}

static void ProfAddr(DWORD a, char *out, int size)
{
    int m = ProfModIndex(a);
    if (!a)
        lstrcpynA(out, "-", size);
    else if (m == PROF_MAX_MODS)
        wsprintfA(out, "%08lx", (unsigned long)a);
    else
        wsprintfA(out, "%s+%lx", g_pm[m].name, (unsigned long)(a - g_pm[m].base));
}

static void ProfReportWaits(ProfThread *t, const char *who)
{
    char line[700], part[160], x[64], y[64];
    int k;
    if (t->waitSamples < 5 || t->samples <= 0)
        return;
    wsprintfA(line, "      %swaiting %ld%% of samples, in:", who, t->waitSamples * 100 / t->samples);
    for (k = 0; k < 4; k++) {
        int best = -1, w;
        for (w = 0; w < PROF_WAIT_SITES; w++)
            if (t->waitHits[w] > 0 && (best < 0 || t->waitHits[w] > t->waitHits[best]))
                best = w;
        if (best < 0)
            break;
        ProfAddr(t->waitA[best], x, sizeof(x));
        ProfAddr(t->waitB[best], y, sizeof(y));
        wsprintfA(part, " %s<-%s(%ld%%)", x, y, t->waitHits[best] * 100 / t->samples);
        if (lstrlenA(line) + lstrlenA(part) < (int)sizeof(line) - 1)
            lstrcatA(line, part);
        t->waitHits[best] = -t->waitHits[best];
    }
    LogLine(line);
}

static void ProfReport(DWORD windowMs)
{
    int order[PROF_MAX_THREADS], n = 0, i, j, shown = 0, gameShown = 0;
    ULONGLONG cpu[PROF_MAX_THREADS], total = 0;
    char line[700], part[96];
    for (i = 0; i < g_ptCount; i++) {
        ULONGLONG now = ThreadCpu(g_pt[i].h);
        cpu[i] = now > g_pt[i].cpuStart ? now - g_pt[i].cpuStart : 0;
        g_pt[i].cpuStart = now;
        total += cpu[i];
        order[n++] = i;
    }
    for (i = 0; i < n; i++)
        for (j = i + 1; j < n; j++)
            if (cpu[order[j]] > cpu[order[i]]) { int t = order[i]; order[i] = order[j]; order[j] = t; }
    wsprintfA(line, "CPU profile, last %lu ms: process CPU %lu ms (%lu%% of one core)", windowMs,
              (unsigned long)(total / 10000), (unsigned long)(windowMs ? total / 100 / windowMs : 0));
    LogLine(line);
    for (i = 0; i < n && shown < 3; i++) {
        ProfThread *t = &g_pt[order[i]];
        int top[6], k, cnt = 0;
        if (cpu[order[i]] / 10000 < windowMs / 20 || !t->samples) /* < 5% of a core: skip */
            break;
        wsprintfA(line, "  thread %5lu  CPU %5lu ms (%3lu%%)  samples %ld:", t->tid,
                  (unsigned long)(cpu[order[i]] / 10000), (unsigned long)(cpu[order[i]] / 100 / windowMs), t->samples);
        /* top 6 modules for this thread */
        for (k = 0; k < 6; k++) {
            int best = -1, m;
            for (m = 0; m <= PROF_MAX_MODS; m++) {
                int used = 0, q;
                for (q = 0; q < cnt; q++) if (top[q] == m) used = 1;
                if (!used && t->modHits[m] && (best < 0 || t->modHits[m] > t->modHits[best]))
                    best = m;
            }
            if (best < 0)
                break;
            top[cnt++] = best;
            wsprintfA(part, " %s %ld%%", best == PROF_MAX_MODS ? "?" : g_pm[best].name,
                      t->modHits[best] * 100 / t->samples);
            if (lstrlenA(line) + lstrlenA(part) < (int)sizeof(line) - 1)
                lstrcatA(line, part);
        }
        LogLine(line);
        /* hottest code locations of this thread */
        lstrcpyA(line, "      hot:");
        for (k = 0; k < 4; k++) {
            int best = -1, b;
            for (b = 0; b < PROF_HOT_BUCKETS; b++)
                if (t->hotHits[b] > 0 && (best < 0 || t->hotHits[b] > t->hotHits[best]))
                    best = b;
            if (best < 0)
                break;
            {
                int m = ProfModIndex(t->hotAddr[best]);
                wsprintfA(part, " %s+%lx(%ld%%)", m == PROF_MAX_MODS ? "?" : g_pm[m].name,
                          (unsigned long)(t->hotAddr[best] - (m == PROF_MAX_MODS ? 0 : g_pm[m].base)),
                          t->hotHits[best] * 100 / t->samples);
                if (lstrlenA(line) + lstrlenA(part) < (int)sizeof(line) - 1)
                    lstrcatA(line, part);
            }
            t->hotHits[best] = -t->hotHits[best]; /* mark used */
        }
        LogLine(line);
        if (t->tid == g_gameTid)
            gameShown = 1;
        ProfReportWaits(t, t->tid == g_gameTid ? "game thread " : "");
        shown++;
    }
    if (!gameShown && g_gameTid) /* the game thread matters even when it is mostly waiting */
        for (i = 0; i < g_ptCount; i++)
            if (g_pt[i].tid == g_gameTid) {
                wsprintfA(line, "  game thread %5lu  CPU %5lu ms (%3lu%%)", g_gameTid, (unsigned long)(cpu[i] / 10000),
                          (unsigned long)(windowMs ? cpu[i] / 100 / windowMs : 0));
                LogLine(line);
                ProfReportWaits(&g_pt[i], "");
                break;
            }
    /* reset window */
    for (i = 0; i < g_ptCount; i++) {
        g_pt[i].samples = 0;
        g_pt[i].waitSamples = 0;
        memset(g_pt[i].modHits, 0, sizeof(g_pt[i].modHits));
        memset(g_pt[i].hotAddr, 0, sizeof(g_pt[i].hotAddr));
        memset(g_pt[i].hotHits, 0, sizeof(g_pt[i].hotHits));
        memset(g_pt[i].waitHits, 0, sizeof(g_pt[i].waitHits));
    }
}

static void LogSceneTiming(void);
static void LogLostPairStats(void);

/* ---- v0.7: GPU engine use (Windows "GPU Engine" counters, this process only) and
 * disk reads, once per second: tells a GPU-bound or loading stall from a CPU one. */
static PDH_HQUERY g_pdhQuery;
static PDH_HCOUNTER g_pdhGpu;
static int g_pdhState; /* 0 untried, 1 ok, -1 unavailable */
static ULONGLONG g_lastIoRead, g_lastIoOther;

static void LogSystemStats(void)
{
    char line[400], part[80];
    IO_COUNTERS io;
    double eng[6] = {0}; /* 3D, Compute, Copy, VideoDecode, VideoEncode, other */
    static const char *engName[6] = {"3D", "compute(CUDA)", "copy", "video decode", "video encode", "other"};
    int haveGpu = 0, i;
    if (g_pdhState == 0) {
        char path[128];
        g_pdhState = -1;
        wsprintfA(path, "\\GPU Engine(pid_%lu_*)\\Utilization Percentage", GetCurrentProcessId());
        if (PdhOpenQueryA(NULL, 0, &g_pdhQuery) == ERROR_SUCCESS) {
            if (PdhAddEnglishCounterA(g_pdhQuery, path, 0, &g_pdhGpu) == ERROR_SUCCESS) {
                PdhCollectQueryData(g_pdhQuery);
                g_pdhState = 1;
            } else {
                PdhCloseQuery(g_pdhQuery);
            }
        }
        if (g_pdhState < 0)
            LogLine("GPU engine counters not available (no GPU line in the log)");
    }
    if (g_pdhState > 0 && PdhCollectQueryData(g_pdhQuery) == ERROR_SUCCESS) {
        static char buf[64 * 1024];
        DWORD size = sizeof(buf), count = 0;
        PDH_FMT_COUNTERVALUE_ITEM_A *items = (PDH_FMT_COUNTERVALUE_ITEM_A *)buf;
        if (PdhGetFormattedCounterArrayA(g_pdhGpu, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &size, &count, items) ==
            ERROR_SUCCESS) {
            DWORD k;
            haveGpu = 1;
            for (k = 0; k < count; k++) {
                const char *n = items[k].szName, *e = strstr(n, "engtype_");
                double v = items[k].FmtValue.CStatus == ERROR_SUCCESS ? items[k].FmtValue.doubleValue : 0;
                int which = 5;
                if (e) {
                    e += 8;
                    which = !lstrcmpiA(e, "3D") ? 0 : !_strnicmp(e, "Compute", 7) ? 1 : !lstrcmpiA(e, "Copy") ? 2
                          : !lstrcmpiA(e, "VideoDecode") ? 3 : !lstrcmpiA(e, "VideoEncode") ? 4 : 5;
                }
                if (v > eng[which]) /* busiest engine of each type */
                    eng[which] = v;
            }
        }
    }
    lstrcpyA(line, "  system:");
    if (haveGpu) {
        lstrcatA(line, " GPU busy");
        for (i = 0; i < 6; i++)
            if (i < 3 || eng[i] >= 1.0) {
                _snprintf(part, sizeof(part), " %s %.0f%%", engName[i], eng[i]);
                part[sizeof(part) - 1] = 0;
                lstrcatA(line, part);
            }
        lstrcatA(line, ";");
    }
    if (GetProcessIoCounters(GetCurrentProcess(), &io)) {
        if (g_lastIoRead || g_lastIoOther) {
            _snprintf(part, sizeof(part), " disk/file reads %.1f MB in %lu ops",
                      (double)(io.ReadTransferCount - g_lastIoRead) / (1024.0 * 1024.0),
                      (unsigned long)(io.ReadOperationCount - g_lastIoOther));
            part[sizeof(part) - 1] = 0;
            lstrcatA(line, part);
        }
        g_lastIoRead = io.ReadTransferCount;
        g_lastIoOther = io.ReadOperationCount;
    }
    LogLine(line);
}

static DWORD WINAPI ProfilerThread(void *arg)
{
    DWORD windowStart = GetTickCount(), lastRefresh = 0;
    int f12Down = 0;
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    timeBeginPeriod(1);
    ProfRefreshModules();
    ProfRefreshThreads();
    for (;;) {
        DWORD now;
        Sleep(2);
        now = GetTickCount();
        if (now - lastRefresh >= 1000) {
            ProfRefreshModules();
            ProfRefreshThreads();
            lastRefresh = now;
        }
        ProfSampleOnce();
        { /* F12 = "it's slow now" marker (also Steam's screenshot key) */
            int down = (GetAsyncKeyState(VK_F12) & 0x8000) != 0;
            if (down && !f12Down)
                LogLine("=================== MARK: F12 pressed ===================");
            f12Down = down;
        }
        if (now - windowStart >= 1000) {
            ProfReport(now - windowStart);
            LogSceneTiming();
            LogLostPairStats();
            LogSystemStats();
            DpReport();
            windowStart = now;
        }
    }
}

static void StartProfilerIfGame(void)
{
    static volatile LONG started;
    char exe[MAX_PATH], *name;
    GetModuleFileNameA(NULL, exe, MAX_PATH);
    name = strrchr(exe, '\\');
    name = name ? name + 1 : exe;
    if (lstrcmpiA(name, "ShippingPC-BmGame.exe"))
        return;
    if (InterlockedExchange(&started, 1))
        return;
    CloseHandle(CreateThread(NULL, 0, ProfilerThread, NULL, 0, &g_profTid));
    LogLine("CPU profiler started (samples every ~2 ms, report every 1 s, F12 = mark)");
}

/* ---- CPU scene multithreading ---------------------------------------------------
 * Profiling the end of Scarecrow's second nightmare showed one PhysX thread at
 * 80-90% inside PhysXCore.dll while the game's main thread waited for it: the
 * debris pile is simulated on the CPU (the game's GPU rigid body path, GRB /
 * RRB.dll, cannot run on current GPUs), and on a single thread. PhysX 2.8 can
 * spread CPU simulation over internal worker threads (NX_SF_ENABLE_MULTITHREAD +
 * internalThreadCount); the game never enables it. This hooks
 * NxPhysicsSDK::createScene and turns it on for software (CPU) scenes. GPU
 * effects (cloth, fluids/particles in GPU compartments) are unchanged.
 *
 * NxSceneDesc (PhysX 2.8, NX_BOOL = int), offsets used: */
#define VT_SDK_CREATESCENE         0x10
#define SD_MAXITER                 0x30
#define SD_TIMESTEPMETHOD          0x34
#define SD_SIMTYPE                 0x40
#define SD_GROUNDPLANE             0x44
#define SD_BOUNDSPLANES            0x48
#define SD_FLAGS                   0x4c
#define SD_CUSTOMSCHEDULER         0x50
#define SD_INTERNALTHREADCOUNT     0x60
#define SD_THREADMASK              0x6c
#define SD_BACKGROUNDTHREADCOUNT   0x70
#define SD_SUBDIVISIONLEVEL        0x80
#define SD_DYNTREEREBUILDRATE      0x8c
#define SD_SIZE                    0xa4
#define SD_CONTACTMODIFY           0x1c
#define SD_PAIRFILTERING           0x28
#define NX_SF_SIMULATE_SEPARATE_THREAD 0x4
#define NX_SF_ENABLE_MULTITHREAD   0x8

/* Multi-SAP broad phase (validated by PhysXCore 2.8.1 PhysicsSDK::createScene):
 * bpType at +0x94 (1 = NX_BP_TYPE_SAP_MULTI) needs nbGridCellsX/Y at +0x98/+0x9C
 * (power of two, 1..8) and maxBounds (NxBounds3*) at +0x38. */
#define SD_MAXBOUNDS               0x38
#define SD_UPAXIS                  0x7c
#define SD_BPTYPE                  0x94
#define SD_GRIDCELLSX              0x98
#define SD_GRIDCELLSY              0x9c

typedef void *(__fastcall *PFN_CreateScene)(void *sdk, void *edx, const void *desc);
static PFN_CreateScene g_origCreateScene;
static int g_cfgThreads; /* 0 off by default, -1 auto, n = internal worker threads */
static int g_cfgFastPairs = 1; /* v0.6 lost-pair lookup fix */
static int g_cfgFastHull = 1;  /* v0.9 SSE hull projection */
static int g_cfgClothDamping = 1; /* v0.17 keep cloth damping inside PhysX's 0-1 range */
static int g_cfgParticleLimits = 1; /* v0.18 higher limits for six smoke / steam effects */
static int g_cfgGrimeOrder = 1;     /* v0.19 flat grime sheets are drawn before smoke */
static int g_cfgQuickLoadFix = 1; /* v0.13 QuickLoad allocator thread check (Morgue crash) */
static float g_cfgPaperMaxDist = 0.0f; /* v0.11 (off by default since v0.12.1): cap on fluid collision distance (PhysX units), 0 = off */
static int g_cfgDebrisLog = 0;   /* v0.14: [Diagnostics] DebrisLog, CPU debris / force-field log */
static int g_cfgPaperDiag = 0;    /* v0.10: floating paper + cloth measurements (off by default since v0.12.1) */
static LONG g_sceneCount;
static int g_cfgMultiSap, g_cfgGridCells = 8;
static int g_cfgUpAxis = 2; /* 0 keep the game's, 1 Y, 2 Z (UE3 is Z-up); the multi-SAP grid spans the other two axes */
static float g_cfgBounds[6]; /* NxBounds3: min xyz, max xyz */
static int g_cfgBoundsOk;

static int PatchVtableSlot(void *obj, unsigned off, void *hook, void **orig);
static void HookSceneVtable(void *scene);

static int ParseVec3(const char *s, float *v)
{
    return sscanf(s, " %f , %f , %f", &v[0], &v[1], &v[2]) == 3;
}

static int ReadConfig(void)
{
    char ini[MAX_PATH], buf[128];
    wsprintfA(ini, "%sArkhamPhysXFix.ini", g_dir);
    g_cfgMultiSap = (int)GetPrivateProfileIntA("Broadphase", "MultiSAP", 0, ini);
    g_cfgGridCells = (int)GetPrivateProfileIntA("Broadphase", "GridCells", 8, ini);
    if (g_cfgGridCells != 1 && g_cfgGridCells != 2 && g_cfgGridCells != 4 && g_cfgGridCells != 8)
        g_cfgGridCells = 8;
    g_cfgUpAxis = (int)GetPrivateProfileIntA("Broadphase", "UpAxis", 2, ini);
    if (g_cfgUpAxis < 0 || g_cfgUpAxis > 2)
        g_cfgUpAxis = 2;
    g_cfgBoundsOk = 0;
    GetPrivateProfileStringA("Broadphase", "BoundsMin", "", buf, sizeof(buf), ini);
    if (ParseVec3(buf, g_cfgBounds)) {
        GetPrivateProfileStringA("Broadphase", "BoundsMax", "", buf, sizeof(buf), ini);
        if (ParseVec3(buf, g_cfgBounds + 3) && g_cfgBounds[3] > g_cfgBounds[0] && g_cfgBounds[4] > g_cfgBounds[1] &&
            g_cfgBounds[5] > g_cfgBounds[2])
            g_cfgBoundsOk = 1;
    }
    g_cfgFastPairs = (int)GetPrivateProfileIntA("PhysX", "FastPairLookup", 1, ini) != 0;
    g_cfgFastHull = (int)GetPrivateProfileIntA("PhysX", "FastHullProjection", 1, ini) != 0;
    g_cfgQuickLoadFix = (int)GetPrivateProfileIntA("PhysX", "QuickLoadThreadFix", 1, ini) != 0;
    g_cfgClothDamping = (int)GetPrivateProfileIntA("PhysX", "ClothDampingFix", 1, ini) != 0;
    g_cfgParticleLimits = (int)GetPrivateProfileIntA("PhysX", "ThickerSmoke", 1, ini) != 0;
    g_cfgGrimeOrder = (int)GetPrivateProfileIntA("PhysX", "GrimeBehindSmoke", 1, ini) != 0;
    g_cfgPaperDiag = (int)GetPrivateProfileIntA("Paper", "Diagnostics", 0, ini) != 0;
    g_cfgDebrisLog = (int)GetPrivateProfileIntA("Diagnostics", "DebrisLog", 0, ini) != 0;
    GetPrivateProfileStringA("Paper", "MaxCollisionDistance", "0", buf, sizeof(buf), ini);
    g_cfgPaperMaxDist = (float)atof(buf);
    if (!(g_cfgPaperMaxDist > 0.0f && g_cfgPaperMaxDist <= 10.0f))
        g_cfgPaperMaxDist = 0.0f;
    g_cfgThreads = (int)GetPrivateProfileIntA("PhysX", "CpuWorkerThreads", 0, ini);
    if (g_cfgThreads < 0) {
        SYSTEM_INFO si;
        int n;
        GetSystemInfo(&si);
        n = (int)si.dwNumberOfProcessors;
        /* leave room for the game's main, render and audio threads */
        g_cfgThreads = n >= 12 ? 4 : n >= 8 ? 3 : n >= 6 ? 2 : n >= 4 ? 1 : 0;
    }
    if (g_cfgThreads > 16)
        g_cfgThreads = 16;
    return g_cfgThreads;
}

static void DebrisRegister(void *scene, const void *desc);
static void *__fastcall Hook_CreateScene(void *sdk, void *edx, const void *desc)
{
    const unsigned char *d = (const unsigned char *)desc;
    unsigned char copy[SD_SIZE];
    const void *use = desc;
    char msg[400];
    void *scene;
    LONG idx = InterlockedIncrement(&g_sceneCount);
    if (d) {
        unsigned flags = *(const unsigned *)(d + SD_FLAGS);
        unsigned simType = *(const unsigned *)(d + SD_SIMTYPE);
        unsigned maxIter = *(const unsigned *)(d + SD_MAXITER);
        unsigned tsm = *(const unsigned *)(d + SD_TIMESTEPMETHOD);
        unsigned gp = *(const unsigned *)(d + SD_GROUNDPLANE), bp = *(const unsigned *)(d + SD_BOUNDSPLANES);
        unsigned sched = *(const unsigned *)(d + SD_CUSTOMSCHEDULER);
        unsigned ithreads = *(const unsigned *)(d + SD_INTERNALTHREADCOUNT);
        unsigned bgthreads = *(const unsigned *)(d + SD_BACKGROUNDTHREADCOUNT);
        unsigned subdiv = *(const unsigned *)(d + SD_SUBDIVISIONLEVEL);
        unsigned rebuild = *(const unsigned *)(d + SD_DYNTREEREBUILDRATE);
        unsigned cmod = *(const unsigned *)(d + SD_CONTACTMODIFY);
        unsigned pfilt = *(const unsigned *)(d + SD_PAIRFILTERING);
        unsigned bpType = *(const unsigned *)(d + SD_BPTYPE);
        const float *mb = *(const float *const *)(d + SD_MAXBOUNDS);
        int modified = 0;
        int sane = maxIter >= 1 && maxIter <= 128 && tsm <= 2 && simType <= 1 && gp <= 1 && bp <= 1 &&
                   ithreads <= 64 && bgthreads <= 64 && subdiv <= 16 && rebuild >= 5 && rebuild <= 100000 && bpType <= 1;
        wsprintfA(msg, "createScene #%ld: simType %u (%s), flags %08x, maxIter %u, timestep method %u, internalThreads %u, "
                       "backgroundThreads %u, customScheduler %08x, contactModify %08x, pairFiltering %08x, layout %s",
                  idx, simType, simType ? "HW" : "SW/CPU", flags, maxIter, tsm, ithreads, bgthreads, sched, cmod, pfilt,
                  sane ? "ok" : "UNEXPECTED");
        LogLine(msg);
        _snprintf(msg, sizeof(msg), "  broadphase type %u (%s), grid %ux%u, upAxis %u, maxTimestep %.5f, maxBounds %s",
                  bpType, bpType ? "multi-SAP" : "single SAP", *(const unsigned *)(d + SD_GRIDCELLSX),
                  *(const unsigned *)(d + SD_GRIDCELLSY), *(const unsigned *)(d + SD_UPAXIS),
                  *(const float *)(d + 0x2c), mb ? "set" : "none");
        msg[sizeof(msg) - 1] = 0;
        LogLine(msg);
        if (mb && sane) {
            _snprintf(msg, sizeof(msg), "  game maxBounds: (%.1f, %.1f, %.1f) - (%.1f, %.1f, %.1f)", mb[0], mb[1], mb[2],
                      mb[3], mb[4], mb[5]);
            msg[sizeof(msg) - 1] = 0;
            LogLine(msg);
        }
        if (sane)
            memcpy(copy, d, SD_SIZE);
        if (!sane) {
            const unsigned *w = (const unsigned *)d;
            int i;
            for (i = 0; i < SD_SIZE / 4; i += 8) {
                wsprintfA(msg, "  desc+%02x: %08x %08x %08x %08x %08x %08x %08x %08x", i * 4, w[i], w[i + 1], w[i + 2],
                          w[i + 3], w[i + 4], w[i + 5], w[i + 6], w[i + 7]);
                LogLine(msg);
            }
            LogLine("  scene left unchanged (descriptor layout not recognised)");
        } else if (simType != 0) {
            LogLine("  scene left unchanged (hardware scene)");
        } else if (sched) {
            LogLine("  scene left unchanged (game uses its own scheduler)");
        } else if (g_cfgThreads <= 0) {
            LogLine("  scene left unchanged (CpuWorkerThreads = 0 in ArkhamPhysXFix.ini)");
        } else if ((flags & NX_SF_ENABLE_MULTITHREAD) && ithreads >= (unsigned)g_cfgThreads) {
            LogLine("  scene already multithreaded");
        } else {
            *(unsigned *)(copy + SD_FLAGS) = flags | NX_SF_ENABLE_MULTITHREAD;
            *(unsigned *)(copy + SD_INTERNALTHREADCOUNT) = (unsigned)g_cfgThreads;
            *(unsigned *)(copy + SD_THREADMASK) = 0; /* let PhysX pick the cores */
            modified = 1;
            wsprintfA(msg, "  -> CPU multithreading enabled: %d internal worker thread(s)", g_cfgThreads);
            LogLine(msg);
        }
        if (sane && simType == 0 && g_cfgMultiSap) {
            if (!g_cfgBoundsOk) {
                LogLine("  multi-SAP requested but BoundsMin/BoundsMax in ArkhamPhysXFix.ini are missing or invalid");
            } else if (bpType == 1) {
                LogLine("  scene already uses multi-SAP");
            } else {
                *(unsigned *)(copy + SD_BPTYPE) = 1;
                *(unsigned *)(copy + SD_GRIDCELLSX) = (unsigned)g_cfgGridCells;
                *(unsigned *)(copy + SD_GRIDCELLSY) = (unsigned)g_cfgGridCells;
                if (!mb)
                    *(const float **)(copy + SD_MAXBOUNDS) = g_cfgBounds;
                /* PhysX lays the grid on the two axes that aren't "up"; with the game's upAxis 0 it
                   would use Y/Z, so give it the real up axis to split the level along X/Y */
                if (g_cfgUpAxis && *(const unsigned *)(d + SD_UPAXIS) == 0) {
                    *(unsigned *)(copy + SD_UPAXIS) = (unsigned)g_cfgUpAxis;
                    wsprintfA(msg, "  -> upAxis set to %d (%c-up)", g_cfgUpAxis, g_cfgUpAxis == 2 ? 'Z' : 'Y');
                    LogLine(msg);
                }
                modified = 1;
                _snprintf(msg, sizeof(msg), "  -> multi-SAP broadphase enabled: %dx%d grid over (%.1f, %.1f, %.1f) - (%.1f, %.1f, %.1f)%s",
                          g_cfgGridCells, g_cfgGridCells, g_cfgBounds[0], g_cfgBounds[1], g_cfgBounds[2], g_cfgBounds[3],
                          g_cfgBounds[4], g_cfgBounds[5], mb ? " (game's own maxBounds kept)" : "");
                msg[sizeof(msg) - 1] = 0;
                LogLine(msg);
            }
        }
        if (modified)
            use = copy;
    }
    scene = g_origCreateScene(sdk, edx, use);
    if (!scene && use != desc) {
        LogLine("  createScene failed with the changed settings: retrying with the game's original settings");
        scene = g_origCreateScene(sdk, edx, desc);
    }
    wsprintfA(msg, "  -> scene %p", scene);
    LogLine(msg);
    if (scene) {
        HookSceneVtable(scene);
        DebrisRegister(scene, desc);
    }
    return scene;
}

/* ---- v0.4 diagnostics: actor positions / shape skin width / cloth / fluids ------
 * NxScene 2.8.1 vtable (virtual dtor at slot 0): 7 createActor, 126 createFluid,
 * 131 createCloth. NxActorDesc: globalPose NxMat34 +0x00 (t at +0x24), body* +0x30,
 * density +0x34, type +0x54, shapes NxArray (first/last) right after.
 * NxShapeDesc: vtable +0, type +4, localPose +8..+37, skinWidth +0x4C (-1 = SDK default).
 * NxClothDesc: clothMesh +0, globalPose +4 (t at +0x28), thickness +0x34, density +0x38,
 * bending +0x3C, stretching +0x40, damping +0x44, friction +0x48. */
#define VT_SCENE_CREATEACTOR  (7 * 4)
#define VT_SCENE_CREATEFLUID  (126 * 4)
#define VT_SCENE_CREATECLOTH  (131 * 4)

typedef void *(__fastcall *PFN_Create1)(void *self, void *edx, const void *desc);
static PFN_Create1 g_origCreateActor, g_origCreateFluid, g_origCreateCloth;
static volatile LONG g_sceneHooked;

#define MAX_STAT_SCENES 8
typedef struct {
    void *scene;
    LONG actors, statics, dynamics, shapes, shapesDefaultSkin, lastLogged;
    float mn[3], mx[3]; /* bounds of all actor positions */
    float dmn[3], dmx[3]; /* bounds of dynamic actor positions */
    int haveAll, haveDyn;
} SceneStats;
static SceneStats g_ss[MAX_STAT_SCENES];
static CRITICAL_SECTION g_statLock;
static int g_statInit;
#define MAX_SKINS 24
static float g_skinVals[MAX_SKINS];
static int g_skinCount;
static LONG g_cloths, g_fluids;

static int Finite(float f)
{
    return f == f && f < 1e7f && f > -1e7f;
}

static SceneStats *StatsFor(void *scene)
{
    int i, free = -1;
    for (i = 0; i < MAX_STAT_SCENES; i++) {
        if (g_ss[i].scene == scene)
            return &g_ss[i];
        if (!g_ss[i].scene && free < 0)
            free = i;
    }
    if (free < 0)
        free = (int)(((ULONG_PTR)scene >> 4) % MAX_STAT_SCENES); /* recycle */
    memset(&g_ss[free], 0, sizeof(g_ss[free]));
    g_ss[free].scene = scene;
    return &g_ss[free];
}

static void Grow(float *mn, float *mx, int *have, const float *p)
{
    int k;
    if (!*have) {
        for (k = 0; k < 3; k++)
            mn[k] = mx[k] = p[k];
        *have = 1;
        return;
    }
    for (k = 0; k < 3; k++) {
        if (p[k] < mn[k])
            mn[k] = p[k];
        if (p[k] > mx[k])
            mx[k] = p[k];
    }
}

static void LogStats(SceneStats *s, const char *why)
{
    char msg[400];
    _snprintf(msg, sizeof(msg),
              "actor stats (%s) scene %p: %ld actors (%ld static, %ld dynamic), %ld shapes (%ld default skin width); "
              "positions (%.1f, %.1f, %.1f) - (%.1f, %.1f, %.1f); dynamic (%.1f, %.1f, %.1f) - (%.1f, %.1f, %.1f)",
              why, s->scene, s->actors, s->statics, s->dynamics, s->shapes, s->shapesDefaultSkin, s->mn[0], s->mn[1],
              s->mn[2], s->mx[0], s->mx[1], s->mx[2], s->dmn[0], s->dmn[1], s->dmn[2], s->dmx[0], s->dmx[1], s->dmx[2]);
    msg[sizeof(msg) - 1] = 0;
    LogLine(msg);
}

static void NoteSkin(float skin, unsigned type, void *scene)
{
    int i;
    char msg[200];
    for (i = 0; i < g_skinCount; i++)
        if (g_skinVals[i] == skin)
            return;
    if (g_skinCount >= MAX_SKINS)
        return;
    g_skinVals[g_skinCount++] = skin;
    _snprintf(msg, sizeof(msg), "shape skin width: new value %.5f (first seen on shape type %u, scene %p)", skin, type,
              scene);
    msg[sizeof(msg) - 1] = 0;
    LogLine(msg);
}

#define MAX_SHAPES_READ 64
static void InspectActorDesc(void *scene, const unsigned char *d)
{
    float t[3] = {0, 0, 0};
    int haveBody = 0, posOk = 0, nShapes = 0, i;
    float skins[MAX_SHAPES_READ];
    unsigned types[MAX_SHAPES_READ];
    SceneStats *s;
    if (!g_statInit)
        return;
    /* read everything first under SEH (no lock held), then update the stats */
    __try {
        int off;
        t[0] = *(const float *)(d + 0x24);
        t[1] = *(const float *)(d + 0x28);
        t[2] = *(const float *)(d + 0x2c);
        posOk = Finite(t[0]) && Finite(t[1]) && Finite(t[2]);
        haveBody = *(const void *const *)(d + 0x30) != NULL;
        /* shapes array: a plausible NxArray (first, last) right after the base desc */
        for (off = 0x58; off <= 0x5c; off += 4) {
            const unsigned char *const *first = *(const unsigned char *const *const *)(d + off);
            const unsigned char *const *last = *(const unsigned char *const *const *)(d + off + 4);
            int n;
            if (!first || last < first || ((const char *)last - (const char *)first) % 4)
                continue;
            n = (int)(last - first);
            if (n < 1 || n > 512)
                continue;
            for (i = 0; i < n && nShapes < MAX_SHAPES_READ; i++) {
                const unsigned char *sd = first[i];
                unsigned type;
                float skin;
                if (!sd)
                    continue;
                type = *(const unsigned *)(sd + 4);
                skin = *(const float *)(sd + 0x4c);
                if (type > 12 || !(skin == -1.0f || (skin >= 0.0f && skin < 100.0f)))
                    continue;
                types[nShapes] = type;
                skins[nShapes++] = skin;
            }
            break;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        /* keep whatever was read before the fault */
    }
    EnterCriticalSection(&g_statLock);
    s = StatsFor(scene);
    s->actors++;
    if (haveBody)
        s->dynamics++;
    else
        s->statics++;
    if (posOk) {
        Grow(s->mn, s->mx, &s->haveAll, t);
        if (haveBody)
            Grow(s->dmn, s->dmx, &s->haveDyn, t);
    }
    for (i = 0; i < nShapes; i++) {
        s->shapes++;
        if (skins[i] == -1.0f)
            s->shapesDefaultSkin++;
        else
            NoteSkin(skins[i], types[i], scene);
    }
    if (s->actors % 1000 == 0)
        LogStats(s, "running");
    LeaveCriticalSection(&g_statLock);
}

static void *__fastcall Hook_CreateActor(void *scene, void *edx, const void *desc)
{
    if (desc)
        InspectActorDesc(scene, (const unsigned char *)desc);
    return g_origCreateActor(scene, edx, desc);
}

/* ---- v0.17: cloth damping ---------------------------------------------------------------
 * The game sometimes calls NxCloth::setDampingCoefficient with a value outside 0-1. PhysX
 * 2.8.1 then logs an error and keeps the old damping, so the cloth never gets the change.
 * This passes the nearest allowed value instead. NpCloth vtable slot 7 (PhysXCore 2.8.1
 * +1053c0); the hook goes in only if that function refers to its own error text. */
#define VT_CLOTH_SETDAMPING (7 * 4)
typedef void(__fastcall *PFN_ClothSetDamping)(void *cloth, void *edx, float v);
static PFN_ClothSetDamping g_origClothSetDamping;
static LONG g_clothDampTried, g_clothDampFixed;

static void __fastcall Hook_ClothSetDamping(void *cloth, void *edx, float v)
{
    float use = v > 1.0f ? 1.0f : v < 0.0f ? 0.0f : v; /* NaN stays as it is: PhysX rejects it */
    if (use != v && v == v) {
        LONG n = InterlockedIncrement(&g_clothDampFixed);
        if (n <= 20 || n % 100 == 0) {
            char msg[260], where[64];
            DescribeAddress(_ReturnAddress(), where, sizeof(where));
            _snprintf(msg, sizeof(msg), "cloth damping #%ld: the game asked for %.4f on cloth %p, using %.1f (from %s)", n, v, cloth, use, where);
            msg[sizeof(msg) - 1] = 0;
            LogLine(msg);
        }
    }
    g_origClothSetDamping(cloth, edx, use);
}

static void ClothDampingInstall(void *cloth)
{
    static const unsigned char head[] = {0x55, 0x8b, 0xec, 0x56, 0x8b, 0xf1, 0x8b, 0x4e, 0x0c, 0xe8};
    static const char text[] = "NxCloth::setDampingCoefficient";
    int ok = 0, i;
    if (!g_cfgClothDamping || InterlockedExchange(&g_clothDampTried, 1))
        return;
    __try {
        const unsigned char *fn = *(const unsigned char **)(*(char **)cloth + VT_CLOTH_SETDAMPING);
        if (!memcmp(fn, head, sizeof(head)))
            for (i = 0x60; i < 0xb0 && !ok; i++)
                if (fn[i] == 0x68) { /* push offset "NxCloth::setDampingCoefficient: ..." */
                    const char *s = *(const char *const *)(fn + i + 1);
                    MEMORY_BASIC_INFORMATION mi;
                    if (VirtualQuery(s, &mi, sizeof(mi)) && mi.Type == MEM_IMAGE && mi.State == MEM_COMMIT &&
                        !strncmp(s, text, sizeof(text) - 1))
                        ok = 1;
                }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = 0;
    }
    if (ok)
        ok = PatchVtableSlot(cloth, VT_CLOTH_SETDAMPING, (void *)Hook_ClothSetDamping, (void **)&g_origClothSetDamping);
    LogLine(ok ? "cloth damping fix: installed (values outside 0-1 are moved into range)"
               : "cloth damping fix: not installed, this PhysX core's setDampingCoefficient doesn't match 2.8.1");
}

static void ClothRemember(void *scene, void *cloth, const unsigned char *d, LONG n);
static void DumpDesc(const char *what, const void *desc, int bytes);

static void *__fastcall Hook_CreateCloth(void *scene, void *edx, const void *desc)
{
    void *cloth = g_origCreateCloth(scene, edx, desc);
    LONG n = InterlockedIncrement(&g_cloths);
    if (cloth)
        ClothDampingInstall(cloth);
    if (desc && cloth)
        ClothRemember(scene, cloth, (const unsigned char *)desc, n);
    if (desc && (n <= 40 || n % 100 == 0)) {
        char msg[400], where[64];
        const float *f = (const float *)desc;
        DescribeAddress(_ReturnAddress(), where, sizeof(where));
        __try {
            _snprintf(msg, sizeof(msg),
                      "createCloth #%ld at (%.2f, %.2f, %.2f): thickness %.4f, density %.3f, bending %.3f, stretching %.3f, "
                      "damping %.3f, friction %.3f -> %p (from %s)",
                      n, f[0x28 / 4], f[0x2c / 4], f[0x30 / 4], f[0x34 / 4], f[0x38 / 4], f[0x3c / 4], f[0x40 / 4],
                      f[0x44 / 4], f[0x48 / 4], cloth, where);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            wsprintfA(msg, "createCloth #%ld: descriptor unreadable", n);
        }
        msg[sizeof(msg) - 1] = 0;
        LogLine(msg);
    }
    return cloth;
}

/* raw dump of a descriptor: hex words, with the float value where the word looks like one */
static void DumpDesc(const char *what, const void *desc, int bytes)
{
    const unsigned *w = (const unsigned *)desc;
    int i, k, n = bytes / 4;
    char msg[600];
    for (i = 0; i < n; i += 8) {
        int len = _snprintf(msg, sizeof(msg), "  %s+%03x:", what, i * 4);
        for (k = i; k < i + 8 && k < n && len > 0 && len < (int)sizeof(msg) - 40; k++) {
            unsigned v = 0;
            float f;
            int ok = 1;
            __try {
                v = w[k];
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                ok = 0;
            }
            if (!ok) {
                len += _snprintf(msg + len, sizeof(msg) - len, " ????????");
                continue;
            }
            memcpy(&f, &v, 4);
            if (v && (v >> 23 & 0xff) > 0x60 && (v >> 23 & 0xff) < 0x98)
                len += _snprintf(msg + len, sizeof(msg) - len, " %08x(%g)", v, f);
            else
                len += _snprintf(msg + len, sizeof(msg) - len, " %08x", v);
        }
        msg[sizeof(msg) - 1] = 0;
        LogLine(msg);
    }
}

static void NoteSceneFluid(void *scene);

/* ---- v0.10: floating paper diagnostics ------------------------------------------------
 * The loose paper is a PhysX fluid (particles, gravity off + externalAcceleration
 * (0,0,-2), so it drifts down slowly). PhysX keeps fluid particles collisionDistance =
 * collisionDistanceMultiplier / restParticlesPerMeter away from surfaces; the game asks
 * for 1 / 1.4286 = 0.7 units. Once a second this reads the particle buffer the game gave
 * PhysX (NxFluidDesc.particlesWriteData) and, for a sample of particles at rest, casts a
 * ray straight down (NxScene::raycastClosestShape, vtable slot 112) to measure how high
 * above the surface below they really rest.
 * 2.8.1 NxFluidDesc: restParticlesPerMeter +48, collisionDistanceMultiplier +58,
 * externalAcceleration +74, particlesWriteData +D4 = NxParticleData {numParticlesPtr,
 * bufferPos, bufferVel, bufferLife, bufferDensity, bufferId, bufferFlag,
 * bufferCollisionNormal, then the 7 byte strides in the same order, name}. */
static LONGLONG Qpc(void);
static double g_qpcMs;
#define VT_SCENE_RAYCASTCLOSESTSHAPE (112 * 4)
#define FD_RESTPERMETER 0x48
#define FD_COLLDISTMULT 0x58
#define FD_EXTACCEL     0x74
#define FD_WRITEDATA    0xD4
#define PAPER_MAX_FLUIDS 4
#define PAPER_RAYS       256
#define PAPER_BUCKETS    10
typedef void *(__fastcall *PFN_RaycastClosest)(void *scene, void *edx, const float *ray, int shapesType, void *hit,
                                               unsigned groups, float maxDist, unsigned hintFlags,
                                               const void *groupsMask, void **cache);
typedef struct {
    void *scene, *fluid;
    unsigned *numPtr;
    const unsigned char *pos, *vel, *nrm;
    unsigned posStride, velStride, nrmStride, maxParticles;
    float collDist, accel[3];
    LONGLONG last;
    LONG samples;
} PaperFluid;
static PaperFluid g_paper[PAPER_MAX_FLUIDS];
static int g_paperCount;
static const float g_gapEdges[PAPER_BUCKETS - 1] = {0.05f, 0.1f, 0.2f, 0.35f, 0.5f, 0.65f, 0.8f, 1.2f, 2.5f};

static void PaperRemember(void *scene, void *fluid, const unsigned char *d, float collDist)
{
    PaperFluid *p;
    if (!fluid || g_paperCount >= PAPER_MAX_FLUIDS)
        return;
    p = &g_paper[g_paperCount];
    memset(p, 0, sizeof(*p));
    p->scene = scene;
    p->fluid = fluid;
    p->maxParticles = *(const unsigned *)(d + 0x40);
    p->numPtr = *(unsigned *const *)(d + FD_WRITEDATA);
    p->pos = *(const unsigned char *const *)(d + FD_WRITEDATA + 4);
    p->vel = *(const unsigned char *const *)(d + FD_WRITEDATA + 8);
    p->nrm = *(const unsigned char *const *)(d + FD_WRITEDATA + 28);
    p->posStride = *(const unsigned *)(d + FD_WRITEDATA + 32);
    p->velStride = *(const unsigned *)(d + FD_WRITEDATA + 36);
    p->nrmStride = *(const unsigned *)(d + FD_WRITEDATA + 56);
    p->collDist = collDist;
    memcpy(p->accel, d + FD_EXTACCEL, 12);
    g_paperCount++;
}

/* game thread, right after fetchResults returned true for 'scene' (not simulating) */
static void PaperSample(void *scene)
{
    int f;
    if (!g_cfgPaperDiag)
        return;
    for (f = 0; f < g_paperCount; f++) {
        PaperFluid *p = &g_paper[f];
        LONGLONG now = Qpc();
        unsigned n, i, step, total = 0, moving = 0, touching = 0, onFloor = 0, restNoContact = 0;
        unsigned rays = 0, hitsAll = 0, onDynamic = 0, gapHist[PAPER_BUCKETS] = {0};
        double gapSum = 0, gapSumTouch = 0;
        unsigned touchRays = 0;
        float gaps[PAPER_RAYS], down[3];
        float zMin = 1e30f, zMax = -1e30f;
        char msg[600];
        int len, k;
        PFN_RaycastClosest ray;
        if (p->scene != scene || !p->numPtr || !p->pos || (p->last && (now - p->last) * g_qpcMs < 1000.0) ||
            p->samples >= 900)
            continue;
        p->last = now;
        ray = *(PFN_RaycastClosest *)(*(unsigned char **)scene + VT_SCENE_RAYCASTCLOSESTSHAPE);
        {
            /* "down" = the fluid's acceleration direction (gravity is disabled for it) */
            float l = sqrtf(p->accel[0] * p->accel[0] + p->accel[1] * p->accel[1] + p->accel[2] * p->accel[2]);
            if (l < 1e-6f) {
                down[0] = 0; down[1] = 0; down[2] = -1;
            } else {
                down[0] = p->accel[0] / l; down[1] = p->accel[1] / l; down[2] = p->accel[2] / l;
            }
        }
        __try {
            n = *p->numPtr;
            if (n > p->maxParticles || !n)
                continue;
            step = n / PAPER_RAYS + 1;
            for (i = 0; i < n; i++) {
                const float *ps = (const float *)(p->pos + i * p->posStride);
                const float *vs = p->vel ? (const float *)(p->vel + i * p->velStride) : NULL;
                const float *ns = p->nrm ? (const float *)(p->nrm + i * p->nrmStride) : NULL;
                float sp = vs ? sqrtf(vs[0] * vs[0] + vs[1] * vs[1] + vs[2] * vs[2]) : 0.0f;
                float nl = ns ? ns[0] * ns[0] + ns[1] * ns[1] + ns[2] * ns[2] : 0.0f;
                int touch = nl > 0.25f, onFl = touch && -(ns[0] * down[0] + ns[1] * down[1] + ns[2] * down[2]) > 0.7f;
                total++;
                if (ps[2] < zMin) zMin = ps[2];
                if (ps[2] > zMax) zMax = ps[2];
                if (touch) touching++;
                if (onFl) onFloor++;
                if (sp > 0.3f) {
                    moving++;
                    continue;
                }
                if (!touch)
                    restNoContact++;
                /* resting particle: measure the gap to whatever is below it */
                if (i % step == 0 && rays < PAPER_RAYS) {
                    float r[6], hit[32], gapAll = -1.0f, gapStatic = -1.0f;
                    r[0] = ps[0]; r[1] = ps[1]; r[2] = ps[2];
                    r[3] = down[0]; r[4] = down[1]; r[5] = down[2];
                    memset(hit, 0, sizeof(hit));
                    if (ray(scene, 0, r, 3 /* all shapes */, hit, 0xFFFFFFFF, 5.0f, 0x1F, NULL, NULL))
                        gapAll = hit[9]; /* distance */
                    memset(hit, 0, sizeof(hit));
                    if (ray(scene, 0, r, 1 /* static shapes */, hit, 0xFFFFFFFF, 5.0f, 0x1F, NULL, NULL))
                        gapStatic = hit[9];
                    rays++;
                    if (gapAll < 0)
                        continue; /* nothing below within 5 units */
                    if (gapStatic < 0 || gapAll < gapStatic - 0.01f)
                        onDynamic++;
                    gaps[hitsAll++] = gapAll;
                    gapSum += gapAll;
                    if (touch) {
                        gapSumTouch += gapAll;
                        touchRays++;
                    }
                    for (k = 0; k < PAPER_BUCKETS - 1 && gapAll >= g_gapEdges[k]; k++)
                        ;
                    gapHist[k]++;
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            LogLine("  paper: could not read the fluid's particle buffer (sampling stopped)");
            p->numPtr = NULL;
            continue;
        }
        p->samples++;
        /* median of the measured gaps */
        {
            float med = -1.0f;
            if (hitsAll) {
                unsigned a, b;
                for (a = 1; a < hitsAll; a++) { /* insertion sort, <= 256 values */
                    float v = gaps[a];
                    for (b = a; b > 0 && gaps[b - 1] > v; b--)
                        gaps[b] = gaps[b - 1];
                    gaps[b] = v;
                }
                med = gaps[hitsAll / 2];
            }
            len = _snprintf(msg, sizeof(msg),
                            "  paper fluid %p: %u particles (z %.1f..%.1f), %u moving, %u touching a surface (%u from "
                            "above), %u at rest with no contact; gap below resting particles (%u rays, %u hit, %u on "
                            "dynamic objects): median %.3f, mean %.3f, mean while touching %.3f; PhysX collision "
                            "distance %.3f",
                            p->fluid, total, zMin, zMax, moving, touching, onFloor, restNoContact, rays, hitsAll,
                            onDynamic, med, hitsAll ? gapSum / hitsAll : -1.0, touchRays ? gapSumTouch / touchRays : -1.0,
                            p->collDist);
        }
        msg[sizeof(msg) - 1] = 0;
        LogLine(msg);
        len = _snprintf(msg, sizeof(msg), "    gap histogram:");
        for (k = 0; k < PAPER_BUCKETS && len < (int)sizeof(msg) - 40; k++) {
            if (k < PAPER_BUCKETS - 1)
                len += _snprintf(msg + len, sizeof(msg) - len, " <%.2f:%u", g_gapEdges[k], gapHist[k]);
            else
                len += _snprintf(msg + len, sizeof(msg) - len, " more:%u", gapHist[k]);
        }
        msg[sizeof(msg) - 1] = 0;
        LogLine(msg);
    }
}

/* ---- v0.12: floating paper, part 2: cloth sheets ----------------------------------------
 * The loose sheets at the start of Scarecrow 2 are PhysX cloth (createCloth, thickness 0.01,
 * placed at floor height), not the fluid. The game gives PhysX a vertex buffer to write each
 * sheet's vertices into (NxClothDesc.meshData: verticesPosBegin, verticesNormalBegin,
 * pos stride, normal stride, maxVertices, numVerticesPtr, ...). Its offset in the 2.8.1
 * desc is found by pattern (two pointers, two small strides, a vertex count, a pointer), and
 * the first descs are dumped so the layout can be checked. Every 2 s, for each sheet, rays
 * are cast straight down from its lowest vertex and its centre (starting 0.5 above them, so
 * a vertex slightly inside the floor still measures, as a negative gap). */
#define CLOTH_MAX 96
static CRITICAL_SECTION g_timeLock;
typedef struct {
    void *scene, *cloth;
    const unsigned char *pos;
    unsigned *numPtr;
    unsigned stride, maxV;
    float thickness;
    LONG id;
} ClothRec;
static ClothRec g_clothRec[CLOTH_MAX];
static int g_clothRecCount;
static LONGLONG g_clothLast;
static LONG g_clothSamples, g_clothLayoutLogged;

static int Readable(const void *p, unsigned len)
{
    MEMORY_BASIC_INFORMATION mbi;
    if (!p || (ULONG_PTR)p < 0x10000 || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
        (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || !(mbi.Protect & 0xEE))
        return 0;
    return (const unsigned char *)p + len <= (const unsigned char *)mbi.BaseAddress + mbi.RegionSize;
}

static void ClothRemember(void *scene, void *cloth, const unsigned char *d, LONG n)
{
    int off, found = -1;
    ClothRec *c;
    __try {
        if (n <= 3)
            DumpDesc("clothDesc", d, 0x140);
        for (off = 0x60; off <= 0x120; off += 4) {
            const unsigned *w = (const unsigned *)(d + off);
            if (Readable((void *)(ULONG_PTR)w[0], 12) && (w[2] >= 12 && w[2] <= 64) && (w[1] == 0 || w[3] >= 12) &&
                w[4] >= 3 && w[4] <= 65536 && Readable((void *)(ULONG_PTR)w[5], 4)) {
                found = off;
                break;
            }
        }
        if (found < 0) {
            if (n <= 5)
                LogLine("  cloth: vertex buffer not found in the descriptor (no measurements for this sheet)");
            return;
        }
        if (!InterlockedExchange(&g_clothLayoutLogged, 1)) {
            char msg[160];
            wsprintfA(msg, "  cloth: meshData found at clothDesc+%x (vertex stride %u, max vertices %u)", found,
                      *(const unsigned *)(d + found + 8), *(const unsigned *)(d + found + 16));
            LogLine(msg);
        }
        EnterCriticalSection(&g_timeLock);
        {
            /* fill a copy, then publish it (the sampler reads without the lock) */
            ClothRec t;
            c = &t;
            c->scene = scene;
            c->cloth = cloth;
            c->pos = (const unsigned char *)(ULONG_PTR) * (const unsigned *)(d + found);
            c->stride = *(const unsigned *)(d + found + 8);
            c->maxV = *(const unsigned *)(d + found + 16);
            c->numPtr = (unsigned *)(ULONG_PTR) * (const unsigned *)(d + found + 20);
            c->thickness = *(const float *)(d + 0x34);
            c->id = n;
            if (g_clothRecCount < CLOTH_MAX) {
                g_clothRec[g_clothRecCount] = t;
                g_clothRecCount++;
            } else {
                g_clothRec[n % CLOTH_MAX] = t; /* oldest sheets get replaced */
            }
        }
        LeaveCriticalSection(&g_timeLock);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

static float RayDownGap(void *scene, PFN_RaycastClosest ray, const float *p, int shapes)
{
    float r[6], hit[32];
    r[0] = p[0]; r[1] = p[1]; r[2] = p[2] + 0.5f;
    r[3] = 0; r[4] = 0; r[5] = -1;
    memset(hit, 0, sizeof(hit));
    if (!ray(scene, 0, r, shapes, hit, 0xFFFFFFFF, 10.0f, 0x1F, NULL, NULL))
        return 99.0f;
    return hit[9] - 0.5f;
}

/* game thread, right after fetchResults returned true for 'scene' */
static void ClothSample(void *scene)
{
    static const float edges[] = {-0.05f, 0.02f, 0.05f, 0.1f, 0.2f, 0.4f, 0.8f, 2.0f};
    int i, k, hist[9] = {0}, measured = 0, printed = 0;
    LONGLONG now = Qpc();
    PFN_RaycastClosest ray;
    char msg[400];
    if (!g_cfgPaperDiag || !g_clothRecCount || (g_clothLast && (now - g_clothLast) * g_qpcMs < 2000.0) ||
        g_clothSamples >= 300)
        return;
    g_clothLast = now;
    g_clothSamples++;
    ray = *(PFN_RaycastClosest *)(*(unsigned char **)scene + VT_SCENE_RAYCASTCLOSESTSHAPE);
    for (i = 0; i < g_clothRecCount; i++) {
        ClothRec *c = &g_clothRec[i];
        unsigned n, v;
        float lo[3], cen[3] = {0, 0, 0}, zMax = -1e30f, gLow, gLowS, gCen;
        if (c->scene != scene || !c->pos)
            continue;
        __try {
            n = *c->numPtr;
            if (!n || n > c->maxV)
                continue;
            lo[2] = 1e30f;
            for (v = 0; v < n; v++) {
                const float *p = (const float *)(c->pos + v * c->stride);
                cen[0] += p[0]; cen[1] += p[1]; cen[2] += p[2];
                if (p[2] < lo[2]) {
                    lo[0] = p[0]; lo[1] = p[1]; lo[2] = p[2];
                }
                if (p[2] > zMax)
                    zMax = p[2];
            }
            cen[0] /= n; cen[1] /= n; cen[2] /= n;
            if (!Finite(lo[2]) || !Finite(cen[2]))
                continue;
            gLow = RayDownGap(scene, ray, lo, 3);
            gLowS = RayDownGap(scene, ray, lo, 1);
            gCen = RayDownGap(scene, ray, cen, 3);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            c->pos = NULL; /* buffer gone (sheet released) */
            continue;
        }
        measured++;
        for (k = 0; k < 8 && gLow >= edges[k]; k++)
            ;
        hist[k]++;
        if (printed < 40) {
            _snprintf(msg, sizeof(msg),
                      "    cloth #%ld: %u verts, centre (%.2f, %.2f, %.2f), height span %.3f; gap below lowest vertex %.3f "
                      "(static only %.3f), below centre %.3f",
                      c->id, n, cen[0], cen[1], cen[2], zMax - lo[2], gLow, gLowS, gCen);
            msg[sizeof(msg) - 1] = 0;
            LogLine(msg);
            printed++;
        }
    }
    if (measured) {
        _snprintf(msg, sizeof(msg),
                  "  cloth sheets: %d measured; gap below lowest vertex: <-0.05:%d <0.02:%d <0.05:%d <0.10:%d <0.20:%d "
                  "<0.40:%d <0.80:%d <2.0:%d more/none:%d",
                  measured, hist[0], hist[1], hist[2], hist[3], hist[4], hist[5], hist[6], hist[7], hist[8]);
        msg[sizeof(msg) - 1] = 0;
        LogLine(msg);
    }
}

static void *__fastcall Hook_CreateFluid(void *scene, void *edx, const void *desc)
{
    void *fluid;
    LONG n;
    float collDist = -1.0f, oldMult = 0.0f, rpm = 0.0f;
    int overridden = 0;
    __try {
        const unsigned char *d = (const unsigned char *)desc;
        rpm = *(const float *)(d + FD_RESTPERMETER);
        oldMult = *(const float *)(d + FD_COLLDISTMULT);
        /* v0.11 floating paper fix: PhysX holds resting particles exactly collisionDistance
         * (= multiplier / restParticlesPerMeter) above the floor; the paper asks for 0.7 units.
         * Cap it; the game's desc is restored right after the call. */
        if (g_cfgPaperMaxDist > 0.0f && rpm > 0.0f && oldMult / rpm > g_cfgPaperMaxDist) {
            *(float *)(d + FD_COLLDISTMULT) = g_cfgPaperMaxDist * rpm;
            overridden = 1;
        }
        if (rpm > 0.0f)
            collDist = *(const float *)(d + FD_COLLDISTMULT) / rpm;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    fluid = g_origCreateFluid(scene, edx, desc);
    if (overridden)
        *(float *)((unsigned char *)desc + FD_COLLDISTMULT) = oldMult;
    n = InterlockedIncrement(&g_fluids);
    __try {
        PaperRemember(scene, fluid, (const unsigned char *)desc, collDist);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    if (overridden) {
        char msg[160];
        _snprintf(msg, sizeof(msg),
                  "  fluid %p: collision distance %.3f -> %.3f (ini MaxCollisionDistance; multiplier %.4f -> %.4f)", fluid,
                  oldMult / rpm, collDist, oldMult, g_cfgPaperMaxDist * rpm);
        msg[sizeof(msg) - 1] = 0;
        LogLine(msg);
    }
    NoteSceneFluid(scene);
    if (n <= 20 || n % 100 == 0) {
        char msg[260], where[64];
        unsigned maxP = 0;
        __try {
            maxP = *(const unsigned *)((const unsigned char *)desc + 0x40); /* maxParticles */
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        DescribeAddress(_ReturnAddress(), where, sizeof(where));
        _snprintf(msg, sizeof(msg), "createFluid #%ld in scene %p -> %p: limit %u particles, spacing %.1f, collision %.1f (from %s)",
                  n, scene, fluid, maxP, rpm > 0.0f ? 50.0f / rpm : 0.0f, collDist * 50.0f, where);
        msg[sizeof(msg) - 1] = 0;
        LogLine(msg);
        if (desc && n <= 4)
            DumpDesc("fluidDesc", desc, 0x200);
    }
    return fluid;
}

/* ---- v0.6: lost-pair lookup fix ---------------------------------------------------
 * The v0.5 run showed the pile-up slowdown is PhysX's own simulation thread at
 * ~80% of a core, a third of it at PhysXCore+bf870. That is a nested linear search
 * in the 2.8.1 core's per-step pair update: the broad phase hands back the M shape
 * pairs it lost this step (copied into a stack/heap array), then for each of the
 * scene's N contact interactions the core scans the whole array for that
 * interaction's pair (O(N x M)). With ~3000 debris chunks both numbers are in the
 * thousands every step.
 *
 * This replaces the scan with a hash lookup that has the same result: a match is
 * removed once (multiset), (a,b) matches (b,a), and on a match the core's own code
 * runs (marks the interaction, does its swap-remove on the original array - we
 * always hand it index 0, which keeps its bookkeeping in range; the array is only
 * freed afterwards). Patched at two sites, each checked byte-for-byte first:
 *   RVA bf7c4  mov eax,[edi+1D0h]        after the array is filled: build the index
 *   RVA bf864  xor esi,esi / cmp [ebp-10h],esi   start of the scan: look up instead
 * Different scenes simulate on different threads, so the index is per thread. */
#define LP_RVA_BUILD     0xBF7C4
#define LP_RVA_BUILD_RET 0xBF7CA
#define LP_RVA_FIND      0xBF864
#define LP_RVA_FOUND     0xBF88F
#define LP_RVA_NOTFOUND  0xBF8C4

typedef struct {
    unsigned a, b, count, used; /* used: slot ever filled since the last build */
} LpEntry;
typedef struct {
    LpEntry *e;
    unsigned cap, alloc, left;
    /* stats since the last flush */
    unsigned stepLookups, stepM;
} LpTable;

static DWORD g_lpTls = TLS_OUT_OF_INDEXES;
static void *g_lpRetBuild, *g_lpRetFound, *g_lpRetNotFound;
static volatile LONG g_lpBuilds, g_lpMaxM, g_lpLookups, g_lpHits, g_lpMaxLookups;
static volatile LONG64 g_lpOldCompares; /* what the original scan would have done (upper bound N x M per step) */

static unsigned LpHash(unsigned lo, unsigned hi)
{
    unsigned h = lo * 0x9E3779B1u ^ (hi + 0x7F4A7C15u) * 0x85EBCA77u;
    return h ^ (h >> 15);
}

static void LpAtomicMax(volatile LONG *v, LONG x)
{
    LONG cur = *v;
    while (x > cur) {
        LONG prev = InterlockedCompareExchange(v, x, cur);
        if (prev == cur)
            break;
        cur = prev;
    }
}

static void LpFlush(LpTable *t)
{
    if (t->stepLookups || t->stepM) {
        InterlockedExchangeAdd(&g_lpLookups, (LONG)t->stepLookups);
        LpAtomicMax(&g_lpMaxLookups, (LONG)t->stepLookups);
        LpAtomicMax(&g_lpMaxM, (LONG)t->stepM);
        InterlockedExchangeAdd64(&g_lpOldCompares, (LONG64)t->stepLookups * (LONG64)t->stepM);
    }
    t->stepLookups = 0;
    t->stepM = 0;
}

static void __cdecl LostPairsBuild(const unsigned *pairs, unsigned m)
{
    LpTable *t = (LpTable *)TlsGetValue(g_lpTls);
    unsigned cap = 64, i;
    if (!t) {
        t = (LpTable *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(LpTable));
        if (!t)
            return;
        TlsSetValue(g_lpTls, t);
    }
    LpFlush(t);
    InterlockedIncrement(&g_lpBuilds);
    t->stepM = m;
    t->left = 0;
    if (!m) {
        t->cap = 0;
        return;
    }
    while (cap < m * 2)
        cap <<= 1;
    if (cap > t->alloc) {
        LpEntry *n = (LpEntry *)HeapAlloc(GetProcessHeap(), 0, cap * sizeof(LpEntry));
        if (!n) {
            t->cap = 0; /* lookups then report "not found"; cannot happen in practice */
            return;
        }
        if (t->e)
            HeapFree(GetProcessHeap(), 0, t->e);
        t->e = n;
        t->alloc = cap;
    }
    t->cap = cap;
    memset(t->e, 0, cap * sizeof(LpEntry));
    for (i = 0; i < m; i++) {
        unsigned x = pairs[i * 2], y = pairs[i * 2 + 1];
        unsigned lo = x < y ? x : y, hi = x < y ? y : x;
        unsigned k = LpHash(lo, hi) & (cap - 1);
        for (;;) {
            LpEntry *e = &t->e[k];
            if (!e->used) {
                e->used = 1;
                e->a = lo;
                e->b = hi;
                e->count = 1;
                break;
            }
            if (e->a == lo && e->b == hi) {
                e->count++;
                break;
            }
            k = (k + 1) & (cap - 1);
        }
    }
    t->left = m;
}

/* 1 = the pair was in this step's lost-pair list (and is now taken out of it) */
static int __cdecl LostPairsTake(unsigned x, unsigned y)
{
    LpTable *t = (LpTable *)TlsGetValue(g_lpTls);
    unsigned lo, hi, k;
    if (!t)
        return 0;
    t->stepLookups++;
    if (!t->left || !t->cap)
        return 0;
    lo = x < y ? x : y;
    hi = x < y ? y : x;
    k = LpHash(lo, hi) & (t->cap - 1);
    for (;;) {
        LpEntry *e = &t->e[k];
        if (!e->used)
            return 0;
        if (e->a == lo && e->b == hi) {
            if (!e->count)
                return 0;
            e->count--;
            t->left--;
            InterlockedIncrement(&g_lpHits);
            return 1;
        }
        k = (k + 1) & (t->cap - 1);
    }
}

/* at RVA bf7c4: ebx = pair array, [ebp-10h] = pair count, edi = scene context */
static __declspec(naked) void Stub_LostPairsBuild(void)
{
    __asm {
        pushad
        pushfd
        push dword ptr [ebp-10h]
        push ebx
        call LostPairsBuild
        add esp, 8
        popfd
        popad
        mov eax, dword ptr [edi+1D0h] ; the instruction we replaced
        jmp dword ptr [g_lpRetBuild]
    }
}

/* at RVA bf864: edx/ecx = the interaction's two shape ids */
static __declspec(naked) void Stub_LostPairsFind(void)
{
    __asm {
        pushad
        pushfd
        push ecx
        push edx
        call LostPairsTake
        add esp, 8
        test eax, eax
        jnz found
        popfd
        popad
        jmp dword ptr [g_lpRetNotFound]
    found:
        popfd
        popad
        xor esi, esi ; index for the core's swap-remove; see above
        jmp dword ptr [g_lpRetFound]
    }
}

static int WriteJump(unsigned char *at, void *to, int len)
{
    DWORD old;
    int i;
    if (!VirtualProtect(at, (SIZE_T)len, PAGE_EXECUTE_READWRITE, &old))
        return 0;
    at[0] = 0xE9;
    *(LONG *)(at + 1) = (LONG)((unsigned char *)to - (at + 5));
    for (i = 5; i < len; i++)
        at[i] = 0x90;
    VirtualProtect(at, (SIZE_T)len, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, (SIZE_T)len);
    return 1;
}

static void InstallLostPairsFix(void)
{
    /* bytes around both sites in PhysXCore 2.8.1.58 (no relocations in them) */
    static const unsigned char sigBuild[] = {0x53, 0x51, 0xE8, 0x8C, 0x30, 0x0F, 0x00, 0x8B, 0x87, 0xD0, 0x01, 0x00,
                                             0x00, 0x8B, 0x50, 0x74, 0x8B, 0x48, 0x78};
    static const unsigned char sigFind[] = {0x33, 0xF6, 0x39, 0x75, 0xF0, 0x76, 0x59, 0xEB, 0x03, 0x8D, 0x49, 0x00,
                                            0x8B, 0x04, 0xF3, 0x3B, 0xD0, 0x75, 0x06, 0x3B, 0x4C, 0xF3, 0x04, 0x74,
                                            0x12, 0x3B, 0x54, 0xF3, 0x04, 0x75, 0x04, 0x3B, 0xC8, 0x74, 0x08, 0x46,
                                            0x3B, 0x75, 0xF0, 0x72, 0xE3, 0xEB, 0x35};
    static volatile LONG done;
    unsigned char *core = (unsigned char *)GetModuleHandleA("PhysXCore.dll");
    char msg[200];
    if (!g_cfgFastPairs) {
        LogLine("lost-pair lookup fix: off (ini FastPairLookup=0)");
        return;
    }
    if (!core || InterlockedExchange(&done, 1))
        return;
    __try {
        if (memcmp(core + LP_RVA_BUILD - 7, sigBuild, sizeof(sigBuild)) ||
            memcmp(core + LP_RVA_FIND, sigFind, sizeof(sigFind))) {
            LogLine("lost-pair lookup fix: NOT applied (PhysXCore.dll is not the expected 2.8.1.58 build)");
            return;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("lost-pair lookup fix: NOT applied (could not read PhysXCore.dll code)");
        return;
    }
    g_lpTls = TlsAlloc();
    if (g_lpTls == TLS_OUT_OF_INDEXES) {
        LogLine("lost-pair lookup fix: NOT applied (TlsAlloc failed)");
        return;
    }
    g_lpRetBuild = core + LP_RVA_BUILD_RET;
    g_lpRetFound = core + LP_RVA_FOUND;
    g_lpRetNotFound = core + LP_RVA_NOTFOUND;
    /* index first, then the lookup: the lookup must never run without a fresh index */
    if (!WriteJump(core + LP_RVA_BUILD, (void *)Stub_LostPairsBuild, 6) ||
        !WriteJump(core + LP_RVA_FIND, (void *)Stub_LostPairsFind, 5)) {
        LogLine("lost-pair lookup fix: NOT applied (VirtualProtect failed)");
        return;
    }
    wsprintfA(msg, "lost-pair lookup fix: applied at PhysXCore.dll+%x and +%x", LP_RVA_BUILD, LP_RVA_FIND);
    LogLine(msg);
}

#include "quickload_fix.h"

static void InstallQuickLoadFix(void *alloc)
{
    char msg[200];
    int r;
    if (!g_cfgQuickLoadFix) {
        LogLine("QuickLoad allocator thread fix (Morgue crash): off (ini QuickLoadThreadFix=0)");
        return;
    }
    r = QuickLoadFixApply(GetModuleHandleA("PhysXExtensions.dll"), alloc);
    if (r == 1)
        wsprintfA(msg, "QuickLoad allocator thread fix (Morgue crash): applied (PhysXExtensions.dll at %p, allocator %p)",
                  (void *)g_qlExt, alloc);
    else if (r == 2)
        lstrcpyA(msg, "QuickLoad allocator thread fix (Morgue crash): already applied");
    else if (r < 0)
        lstrcpyA(msg, "QuickLoad allocator thread fix (Morgue crash): NOT applied (VirtualProtect failed)");
    else
        lstrcpyA(msg, "QuickLoad allocator thread fix (Morgue crash): NOT applied (allocator or PhysXExtensions.dll "
                      "is not the expected 2.8.1 QuickLoad build; nothing changed)");
    LogLine(msg);
}

#include "particle_limits.h"

static void InstallParticleLimits(void)
{
    static volatile LONG done;
    int r;
    if (!g_cfgParticleLimits) {
        LogLine("thicker smoke: off (ini ThickerSmoke=0)");
        return;
    }
    if (InterlockedExchange(&done, 1))
        return;
    r = ParticleLimitApply((unsigned char *)GetModuleHandleA(NULL));
    LogLine(r > 0   ? "thicker smoke: applied (higher particle limits for six smoke and steam effects)"
            : r < 0 ? "thicker smoke: NOT applied (VirtualProtect failed)"
                    : "thicker smoke: NOT applied (the game exe is not the expected build; nothing changed)");
}

#include "grime_order.h"

static void InstallGrimeOrder(void)
{
    static volatile LONG done;
    int r;
    if (!g_cfgGrimeOrder) {
        LogLine("grime behind smoke: off (ini GrimeBehindSmoke=0)");
        return;
    }
    if (InterlockedExchange(&done, 1))
        return;
    r = GrimeOrderApply((unsigned char *)GetModuleHandleA(NULL));
    LogLine(r > 0   ? "grime behind smoke: applied (flat grime sheets are drawn before smoke)"
            : r < 0 ? "grime behind smoke: NOT applied (VirtualProtect failed)"
                    : "grime behind smoke: NOT applied (the game exe is not the expected build; nothing changed)");
}

/* called by the monitor thread every 2 s: logs QuickLoad activity when it changes */
static void QlReport(void)
{
    static LONG lastStarts, lastForeign, lastFallback;
    static int lastMode = -1;
    unsigned char *o = g_qlObj;
    LONG starts = g_qlStarts, foreign = g_qlForeign, fallback = g_qlFallback;
    int mode;
    char msg[300];
    if (!o || g_exiting)
        return;
    __try { /* the object belongs to the game and may already be gone at shutdown */
        mode = (QL_TRACKING(o) ? 1 : 0) | (QL_ACCEL(o) ? 2 : 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    if (starts == lastStarts && foreign == lastForeign && fallback == lastFallback && mode == lastMode)
        return;
    wsprintfA(msg,
              "QuickLoad: mode now %s; load-mode starts %ld (last by thread %ld, arena %ld KB); other-thread "
              "allocations kept off the load arena %ld (each one could have crashed before v0.13); arena-full "
              "fallbacks %ld",
              mode == 0 ? "normal" : mode == 1 ? "tracking" : mode == 2 ? "accelerated" : "tracking+accelerated",
              starts, g_qlLastStartTid, g_qlLastArena / 1024, foreign, fallback);
    LogLine(msg);
    lastStarts = starts;
    lastForeign = foreign;
    lastFallback = fallback;
    lastMode = mode;
}

#include "hull_sse.h"

static void InstallHullFix(void)
{
    static volatile LONG done;
    unsigned char *core = (unsigned char *)GetModuleHandleA("PhysXCore.dll");
    char msg[160];
    int r;
    if (!g_cfgFastHull) {
        LogLine("SSE hull projection: off (ini FastHullProjection=0)");
        return;
    }
    if (!core || InterlockedExchange(&done, 1))
        return;
    r = HullFixApply(core);
    if (r == 1) {
        wsprintfA(msg, "SSE hull projection: applied at PhysXCore.dll+%x", HULL_RVA_BRUTE);
        LogLine(msg);
    } else {
        LogLine(r ? "SSE hull projection: NOT applied (VirtualProtect failed)"
                  : "SSE hull projection: NOT applied (PhysXCore.dll is not the expected 2.8.1.58 build)");
    }
}

static void LogLostPairStats(void)
{
    LONG builds = InterlockedExchange(&g_lpBuilds, 0);
    LONG maxM = InterlockedExchange(&g_lpMaxM, 0);
    LONG lookups = InterlockedExchange(&g_lpLookups, 0);
    LONG hits = InterlockedExchange(&g_lpHits, 0);
    LONG maxLookups = InterlockedExchange(&g_lpMaxLookups, 0);
    LONG64 old = InterlockedExchange64(&g_lpOldCompares, 0);
    char msg[300];
    if (!builds || (!maxM && !hits))
        return;
    _snprintf(msg, sizeof(msg),
              "  lost-pair lookups: %ld updates, lost pairs max %ld/update, interactions checked %ld (max %ld/update), "
              "matched %ld; original scan would have needed up to %.1f million compares",
              builds, maxM, lookups, maxLookups, hits, (double)old / 1e6);
    msg[sizeof(msg) - 1] = 0;
    LogLine(msg);
}

/* ---- v0.5: per-scene step timing (simulate / checkResults / fetchResults) ---- */
#define VT_SCENE_SIMULATE     (140 * 4)
#define VT_SCENE_CHECKRESULTS (141 * 4)
#define VT_SCENE_FETCHRESULTS (142 * 4)
/* ---- v0.14 debris / force-field log: the CPU build as the reference for the GPU bridge ----
 * Uses PhysXCore 2.8.1's hidden event queue (NpScene slots 165 register, 166 clear, 167
 * unregister; the queue RRB.dll used, see grb-bridge\NOTES.md "RRB <-> APEX map, part 2").
 * Every mutating scene call pushes a 64-byte record (+0 type, +4 object, +8 payload) to every
 * registered queue; we drain and clear ours after each completed fetchResults. Records used:
 *   0x00 setGravity (vec3 at +8)      0x01 createActor (payload: NxActorDesc copy, NxActor* +68)
 *   0x02 releaseActor (payload[0] = NxActor*)
 *   0x08 createForceField (payload 0xAC bytes, built from the NxForceFieldDesc)  0x09 release
 *   0x35 per-fetch snapshot: vector of {quat, pos, linVel, angVel, NxActor*} (56 bytes each)
 *   0x80-0x9F force-field / kernel / shape-group calls (dumped raw, first few of each)
 * APEX debris = an actor whose shape groupsMask bits0 has 0x02000000 (seen in the RRB logs).
 * Off unless [Diagnostics] DebrisLog=1. */
#define VT_SDK_RELEASESCENE (5 * 4)
#define VT_SCENE_REGQUEUE 165
#define VT_SCENE_CLEARQUEUE 166
#define VT_SCENE_UNREGQUEUE 167
#define DEBRIS_CHANNEL 0x02000000u
typedef void(__fastcall *PFN_ReleaseScene)(void *sdk, void *edx, void *scene);
static PFN_ReleaseScene g_origReleaseScene;

typedef struct {
    void *nx;           /* NULL = empty, (void*)1 = deleted */
    unsigned bflags;
    unsigned char debris, haveV, haveP;
    float v[3];
    float p[3];         /* v0.15: last snapshot position */
} DbActor;
#define DB_SLOTS 32768
static DbActor *g_dbTab;
static LONG g_dbUsed, g_dbDead;

typedef struct {
    void *ff;                  /* NpForceField* (payload+0) */
    const unsigned char *kA;   /* kernel from the desc (payload+0x70) */
    const unsigned char *kB;   /* kernel from the setKernel record 0x87 */
    unsigned char snapA[0x40], snapB[0x40];
    int okA, okB, num, alive, coords;
    float pose[12], poseLogged[12];
    int havePose, haveLogged;
    LONG poseSets, poseSetsLogged;
    LONGLONG born;
} DbField;
#define DB_FIELDS 64

typedef struct {
    void *scene;
    void **handle;
    float g[3];
    float pendingDt;
    LONGLONG lastLog, lastSummary;
    LONG rec[256];
    LONG created, createdDebris, createdDebrisNoGrav, released, loggedDebris, loggedOther, ffDumped, ffTypeDumped[32];
    /* 1 s window, from the 0x35 snapshots */
    LONG snaps, entries, dEntries, dMoving;
    LONG cls[2][4];        /* [no-gravity flag][free fall, weightless, other, measured] for moving debris */
    double accSum[2][3];   /* summed accel of the "other" class */
    double speedSum;
    float zmin, zmax;
    int haveZ;
    /* v0.15: debris cloud (centroid of the previous window is the reference point) */
    double cSum[3], c2Sum;
    LONG cN, near5, near20;
    float cPrev[3];
    int haveCPrev;
    /* v0.15: addForce / addTorque / setLinearVelocity records on debris */
    LONG fRec, fDebris, tRec, tDebris, vRec, vDebris, fMode[8];
    double fMagSum, fRadSum, tMagSum;
    LONG fDumped, tDumped, vDumped, lateFf;
    double vSetSum, vPrevSum;   /* v0.16: |v| APEX sets on debris, and the debris' |v| before */
    LONG vSetN, vSetZero;
    /* v0.15: force fields */
    DbField ff[DB_FIELDS];
    LONG nff;
} DbScene;
#define DB_SCENES 8
static DbScene g_db[DB_SCENES];

static unsigned DbHash(void *p)
{
    return (unsigned)(((ULONG_PTR)p >> 3) * 2654435761u) & (DB_SLOTS - 1);
}
static DbActor *DbFind(void *nx)
{
    unsigned h = DbHash(nx), i;
    if (!g_dbTab)
        return NULL;
    for (i = 0; i < DB_SLOTS; i++, h = (h + 1) & (DB_SLOTS - 1)) {
        if (!g_dbTab[h].nx)
            return NULL;
        if (g_dbTab[h].nx == nx)
            return &g_dbTab[h];
    }
    return NULL;
}
static void DbRehash(void)
{
    DbActor *old = g_dbTab, *nt = (DbActor *)calloc(DB_SLOTS, sizeof(DbActor));
    int i;
    if (!nt)
        return;
    g_dbTab = nt;
    g_dbUsed = g_dbDead = 0;
    for (i = 0; i < DB_SLOTS; i++)
        if (old[i].nx && old[i].nx != (void *)1) {
            unsigned h = DbHash(old[i].nx);
            while (g_dbTab[h].nx)
                h = (h + 1) & (DB_SLOTS - 1);
            g_dbTab[h] = old[i];
            g_dbUsed++;
        }
    free(old);
}
static DbActor *DbInsert(void *nx)
{
    DbActor *a = DbFind(nx);
    unsigned h;
    if (a)
        return a;
    if (g_dbUsed + g_dbDead > DB_SLOTS * 3 / 4)
        DbRehash();
    if (g_dbUsed > DB_SLOTS * 3 / 4)
        return NULL; /* full: stop tracking new actors */
    h = DbHash(nx);
    while (g_dbTab[h].nx && g_dbTab[h].nx != (void *)1)
        h = (h + 1) & (DB_SLOTS - 1);
    if (g_dbTab[h].nx == (void *)1)
        g_dbDead--;
    memset(&g_dbTab[h], 0, sizeof(DbActor));
    g_dbTab[h].nx = nx;
    g_dbUsed++;
    return &g_dbTab[h];
}
static void DbRemove(void *nx)
{
    DbActor *a = DbFind(nx);
    if (a) {
        a->nx = (void *)1;
        g_dbUsed--;
        g_dbDead++;
    }
}

static DbScene *DbFor(void *scene)
{
    int i;
    for (i = 0; i < DB_SCENES; i++)
        if (g_db[i].scene == scene)
            return &g_db[i];
    return NULL;
}

/* raw dump: 16 bytes per line as 4 hex words and 4 floats */
static void DbDump(const char *what, const void *p, unsigned len)
{
    char msg[300];
    unsigned o;
    if (!Readable(p, len)) {
        _snprintf(msg, sizeof(msg), "    %s at %p: not readable", what, p);
        msg[sizeof(msg) - 1] = 0;
        LogLine(msg);
        return;
    }
    __try {
        for (o = 0; o < len; o += 16) {
            const unsigned *w = (const unsigned *)((const unsigned char *)p + o);
            const float *f = (const float *)w;
            _snprintf(msg, sizeof(msg), "    %s+%02X: %08X %08X %08X %08X | %g %g %g %g", what, o, w[0], w[1], w[2], w[3],
                      f[0], f[1], f[2], f[3]);
            msg[sizeof(msg) - 1] = 0;
            LogLine(msg);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("    (fault while dumping)");
    }
}

static void DebrisRegister(void *scene, const void *desc)
{
    char msg[200];
    int i, k = -1;
    if (!g_cfgDebrisLog)
        return;
    if (!g_dbTab)
        g_dbTab = (DbActor *)calloc(DB_SLOTS, sizeof(DbActor));
    for (i = 0; i < DB_SCENES && k < 0; i++)
        if (g_db[i].scene == scene)
            k = i;
    for (i = 0; i < DB_SCENES && k < 0; i++)
        if (!g_db[i].scene)
            k = i;
    if (k < 0 || !g_dbTab) {
        LogLine("debris log: too many scenes (or no memory), not watching the new one");
        return;
    }
    memset(&g_db[k], 0, sizeof(DbScene));
    g_db[k].scene = scene;
    if (desc && Readable(desc, 12))
        memcpy(g_db[k].g, desc, 12);
    __try {
        g_db[k].handle = ((void **(__fastcall *)(void *, void *))(*(void ***)scene)[VT_SCENE_REGQUEUE])(scene, NULL);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_db[k].handle = NULL;
    }
    _snprintf(msg, sizeof(msg), "debris log: watching scene %p (event queue %p), gravity (%.2f, %.2f, %.2f)", scene,
              g_db[k].handle, g_db[k].g[0], g_db[k].g[1], g_db[k].g[2]);
    msg[sizeof(msg) - 1] = 0;
    LogLine(msg);
    if (!g_db[k].handle)
        g_db[k].scene = NULL;
}

static void DebrisNoteDt(void *scene, float dt)
{
    DbScene *s;
    if (!g_cfgDebrisLog || !(s = DbFor(scene)))
        return;
    s->pendingDt += dt;
}

/* v0.15: who calls NxActor addForce (slot 72), addTorque (74), setLinearVelocity (56)? The NpActor
 * vtable is shared by every actor, so it is patched once, on the first dynamic actor created.
 * Calls are tallied by return address and logged once a second (top callers). */
#define VT_ACTOR_SETLINVEL (56 * 4)
#define VT_ACTOR_ADDFORCE (72 * 4)
#define VT_ACTOR_ADDTORQUE (74 * 4)
typedef void(__fastcall *PFN_ActorVec)(void *a, void *edx, const float *v, int mode, int wake);
typedef void(__fastcall *PFN_ActorSetVec)(void *a, void *edx, const float *v);
static PFN_ActorVec g_origAddForce, g_origAddTorque;
static PFN_ActorSetVec g_origSetLinVel;
static int g_dbActorHooked;
#define DB_CALLERS 24
typedef struct {
    const void *ret;
    int which;  /* 0 addForce, 1 addTorque, 2 setLinearVelocity */
    LONG n;
} DbCaller;
static DbCaller g_dbCallers[DB_CALLERS];
static LONG g_dbCallTotal[3], g_dbCallOther;
static CRITICAL_SECTION g_dbCallLock;

static void DbTally(const void *ret, int which)
{
    int i;
    EnterCriticalSection(&g_dbCallLock);
    g_dbCallTotal[which]++;
    for (i = 0; i < DB_CALLERS; i++) {
        if (g_dbCallers[i].ret == ret && g_dbCallers[i].which == which) {
            g_dbCallers[i].n++;
            break;
        }
        if (!g_dbCallers[i].ret) {
            g_dbCallers[i].ret = ret;
            g_dbCallers[i].which = which;
            g_dbCallers[i].n = 1;
            break;
        }
    }
    if (i == DB_CALLERS)
        g_dbCallOther++;
    LeaveCriticalSection(&g_dbCallLock);
}
static void __fastcall Hook_AddForce(void *a, void *edx, const float *v, int mode, int wake)
{
    DbTally(_ReturnAddress(), 0);
    g_origAddForce(a, edx, v, mode, wake);
}
static void __fastcall Hook_AddTorque(void *a, void *edx, const float *v, int mode, int wake)
{
    DbTally(_ReturnAddress(), 1);
    g_origAddTorque(a, edx, v, mode, wake);
}
static void __fastcall Hook_SetLinVel(void *a, void *edx, const float *v)
{
    DbTally(_ReturnAddress(), 2);
    g_origSetLinVel(a, edx, v);
}
static void DbHookActor(void *nx)
{
    char msg[200];
    int a, b, c;
    if (g_dbActorHooked)
        return;
    g_dbActorHooked = 1;
    InitializeCriticalSection(&g_dbCallLock);
    a = PatchVtableSlot(nx, VT_ACTOR_ADDFORCE, (void *)Hook_AddForce, (void **)&g_origAddForce);
    b = PatchVtableSlot(nx, VT_ACTOR_ADDTORQUE, (void *)Hook_AddTorque, (void **)&g_origAddTorque);
    c = PatchVtableSlot(nx, VT_ACTOR_SETLINVEL, (void *)Hook_SetLinVel, (void **)&g_origSetLinVel);
    _snprintf(msg, sizeof(msg), "debris log: NxActor vtable %p call counters: addForce %s, addTorque %s, setLinearVelocity %s",
              *(void **)nx, a ? "ok" : "FAILED", b ? "ok" : "FAILED", c ? "ok" : "FAILED");
    msg[sizeof(msg) - 1] = 0;
    LogLine(msg);
}
static void DbLogCallers(void)
{
    static const char *nm[3] = {"addForce", "addTorque", "setLinearVelocity"};
    DbCaller c[DB_CALLERS];
    LONG tot[3], other;
    char msg[900], where[64];
    int i, j, n;
    if (!g_dbActorHooked)
        return;
    EnterCriticalSection(&g_dbCallLock);
    memcpy(c, g_dbCallers, sizeof(c));
    memcpy(tot, g_dbCallTotal, sizeof(tot));
    other = g_dbCallOther;
    memset(g_dbCallers, 0, sizeof(g_dbCallers));
    memset(g_dbCallTotal, 0, sizeof(g_dbCallTotal));
    g_dbCallOther = 0;
    LeaveCriticalSection(&g_dbCallLock);
    if (!tot[0] && !tot[1] && !tot[2])
        return;
    for (i = 0; i < DB_CALLERS; i++) /* sort by count */
        for (j = i + 1; j < DB_CALLERS; j++)
            if (c[j].n > c[i].n) {
                DbCaller t = c[i];
                c[i] = c[j];
                c[j] = t;
            }
    n = _snprintf(msg, sizeof(msg), "  NxActor calls last 1 s (via vtable): addForce %ld, addTorque %ld, setLinearVelocity %ld; by caller:",
                  tot[0], tot[1], tot[2]);
    for (i = 0; i < DB_CALLERS && c[i].ret && n > 0 && n < (int)sizeof(msg) - 100; i++) {
        DescribeAddress(c[i].ret, where, sizeof(where));
        n += _snprintf(msg + n, sizeof(msg) - n, " %s %s %ld;", nm[c[i].which], where, c[i].n);
    }
    if (other && n > 0 && n < (int)sizeof(msg) - 40)
        _snprintf(msg + n, sizeof(msg) - n, " (other callers %ld)", other);
    msg[sizeof(msg) - 1] = 0;
    LogLine(msg);
}

static DbField *DbFieldFor(DbScene *s, const void *ff)
{
    int i;
    for (i = 0; i < s->nff; i++)
        if (s->ff[i].alive && s->ff[i].ff == ff)
            return &s->ff[i];
    return NULL;
}

static void DbCreate(DbScene *s, const unsigned char *p)
{
    const unsigned char *body = *(const unsigned char *const *)(p + 0x30);
    const unsigned char *const *sb = *(const unsigned char *const *const *)(p + 0x58);
    const unsigned char *const *se = *(const unsigned char *const *const *)(p + 0x5C);
    void *nx = *(void *const *)(p + 0x68);
    unsigned m0 = 0, m2 = 0, bflags;
    int n = (sb && se > sb && se - sb < 256) ? (int)(se - sb) : 0, i, debris = 0;
    DbActor *a;
    char msg[500];
    s->created++;
    if (!body || !nx)
        return; /* statics are not tracked */
    bflags = *(const unsigned *)(body + 0x6C);
    DbHookActor(nx);
    for (i = 0; i < n; i++)
        if (sb[i]) {
            unsigned b0 = *(const unsigned *)(sb[i] + 0x58);
            if (!i) {
                m0 = b0;
                m2 = *(const unsigned *)(sb[i] + 0x60);
            }
            if (b0 & DEBRIS_CHANNEL)
                debris = 1;
        }
    a = DbInsert(nx);
    if (a) {
        a->bflags = bflags;
        a->debris = (unsigned char)debris;
        a->haveV = 0;
    }
    if (debris) {
        s->createdDebris++;
        if (bflags & 1)
            s->createdDebrisNoGrav++;
    }
    if ((debris && s->loggedDebris < 12) || (!debris && s->loggedOther < 8)) {
        const float *t = (const float *)(p + 0x24);
        if (debris)
            s->loggedDebris++;
        else
            s->loggedOther++;
        _snprintf(msg, sizeof(msg),
                  "  %s actor %p: pos (%.2f, %.2f, %.2f), %d shapes (first: type %u, groupsMask %08X/%08X), actor flags %X, "
                  "group %u, forceFieldMaterial %u; body flags %X (%s), mass %g, damping lin %g ang %g, vel (%.2f, %.2f, %.2f), "
                  "sleep energy %g",
                  debris ? "debris" : "dynamic", nx, t[0], t[1], t[2], n, n && sb[0] ? *(const unsigned *)(sb[0] + 4) : 0, m0, m2,
                  *(const unsigned *)(p + 0x38), *(const unsigned short *)(p + 0x3C), *(const unsigned short *)(p + 0x44),
                  bflags, (bflags & 1) ? "NO GRAVITY" : "gravity", *(const float *)(body + 0x3C), *(const float *)(body + 0x5C),
                  *(const float *)(body + 0x60), *(const float *)(body + 0x40), *(const float *)(body + 0x44),
                  *(const float *)(body + 0x48), *(const float *)(body + 0x7C));
        msg[sizeof(msg) - 1] = 0;
        LogLine(msg);
    }
}

/* createForceField record 0x08: payload = {NpForceField* +0, NxForceFieldDesc copy from +4}, so desc
 * offsets are +4 here: pose +04, actor +34, coordinates +38, includeGroupShapes +3C/+40, shapeGroups
 * +4C/+50, group +5C, groupsMask +60, kernel +70, fluid/cloth/softBody/rigidBody type +78..+84,
 * flags +88, variety +8C. */
static void DbForceField(DbScene *s, const unsigned char *r)
{
    const unsigned char *p = *(const unsigned char *const *)(r + 8);
    char msg[400];
    DbField *f = NULL;
    int full;
    if (s->nff < DB_FIELDS) {
        f = &s->ff[s->nff++];
        memset(f, 0, sizeof(*f));
        f->num = s->nff;
        f->alive = 1;
        f->born = Qpc();
    }
    full = s->ffDumped < 24;
    s->ffDumped++;
    if (Readable(p, 0x90)) {
        const float *t = (const float *)(p + 0x28);
        if (f) {
            f->ff = *(void *const *)p;
            f->coords = *(const int *)(p + 0x38);
            f->kA = *(const unsigned char *const *)(p + 0x70);
            f->okA = f->kA && Readable(f->kA, 0x40);
            if (f->okA)
                memcpy(f->snapA, f->kA, 0x40);
            memcpy(f->pose, p + 4, 48);
            memcpy(f->poseLogged, p + 4, 48);
            f->havePose = f->haveLogged = 1;
        }
        _snprintf(msg, sizeof(msg),
                  "force field created (#%ld in scene %p): NpForceField %p at (%.2f, %.2f, %.2f), actor %p, coordinates %d, "
                  "group %u, groupsMask %08X %08X %08X %08X, kernel %p (vtable %p), types fluid %d cloth %d softBody %d "
                  "rigidBody %d, flags %X, variety %u",
                  s->ffDumped, s->scene, *(void *const *)p, t[0], t[1], t[2], *(void *const *)(p + 0x34), *(const int *)(p + 0x38),
                  *(const unsigned short *)(p + 0x5C), *(const unsigned *)(p + 0x60), *(const unsigned *)(p + 0x64),
                  *(const unsigned *)(p + 0x68), *(const unsigned *)(p + 0x6C), *(void *const *)(p + 0x70),
                  f && f->okA ? *(void *const *)f->kA : NULL, *(const int *)(p + 0x78), *(const int *)(p + 0x7C),
                  *(const int *)(p + 0x80), *(const int *)(p + 0x84), *(const unsigned *)(p + 0x88),
                  *(const unsigned short *)(p + 0x8C));
    } else {
        _snprintf(msg, sizeof(msg), "force field created (#%ld in scene %p): payload %p not readable", s->ffDumped, s->scene, p);
    }
    msg[sizeof(msg) - 1] = 0;
    LogLine(msg);
    if (!full)
        return;
    DbDump("payload", p, 0xB0);
    if (Readable(p, 0x90)) {
        const void *kernel = *(const void *const *)(p + 0x70);
        const unsigned char *const *fb = *(const unsigned char *const *const *)(p + 0x3C);
        const unsigned char *const *fe = *(const unsigned char *const *const *)(p + 0x40);
        const void *const *gb = *(const void *const *const *)(p + 0x4C);
        const void *const *ge = *(const void *const *const *)(p + 0x50);
        int i;
        if (kernel)
            DbDump("kernel", kernel, 0x40);
        if (fb && fe > fb && fe - fb < 8)
            for (i = 0; i < fe - fb; i++) {
                char name[40];
                wsprintfA(name, "include shape %d", i);
                DbDump(name, fb[i], 0x70);
            }
        if (gb && ge > gb && ge - gb < 8)
            for (i = 0; i < ge - gb; i++) {
                char name[40];
                wsprintfA(name, "shape group %d", i);
                DbDump(name, gb[i], 0x40);
            }
    }
}

/* v0.15: kernel parameter changes (the game edits its kernel object and bumps a counter; the core
 * copies it with update()). Logs changed dwords of the 0x40-byte object as hex and float. */
static void DbKernelDiff(DbField *f, const char *which, const unsigned char *k, unsigned char *snap)
{
    char msg[700];
    int o, n, changed = 0;
    if (!k || !Readable(k, 0x40))
        return;
    n = _snprintf(msg, sizeof(msg), "  force field #%d kernel %s %p changed:", f->num, which, k);
    __try {
        for (o = 0; o < 0x40; o += 4) {
            unsigned nv = *(const unsigned *)(k + o), ov = *(const unsigned *)(snap + o);
            if (nv != ov) {
                changed++;
                if (n > 0 && n < (int)sizeof(msg) - 60)
                    n += _snprintf(msg + n, sizeof(msg) - n, " +%02X %g -> %g (%08X);", o, *(const float *)&ov,
                                   *(const float *)&nv, nv);
            }
        }
        if (changed)
            memcpy(snap, k, 0x40);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    if (changed) {
        msg[sizeof(msg) - 1] = 0;
        LogLine(msg);
    }
}

static void DbSnapshot(DbScene *s, const unsigned char *r, float dt)
{
    const unsigned char *const *v = *(const unsigned char *const *const *)(r + 8);
    const unsigned char *x;
    float gl = sqrtf(s->g[0] * s->g[0] + s->g[1] * s->g[1] + s->g[2] * s->g[2]), gu[3] = {0, 0, -1};
    int k;
    if (!v)
        return;
    if (gl > 0)
        for (k = 0; k < 3; k++)
            gu[k] = s->g[k] / gl;
    s->snaps++;
    for (x = v[0]; x && x < v[1]; x += 56) {
        DbActor *a = DbFind(*(void *const *)(x + 52));
        const float *pos = (const float *)(x + 16), *vel = (const float *)(x + 28);
        float sp;
        s->entries++;
        if (!a || !a->debris)
            continue;
        s->dEntries++;
        memcpy(a->p, pos, 12);
        a->haveP = 1;
        for (k = 0; k < 3; k++)
            s->cSum[k] += pos[k];
        s->c2Sum += (double)pos[0] * pos[0] + (double)pos[1] * pos[1] + (double)pos[2] * pos[2];
        s->cN++;
        if (s->haveCPrev) {
            float d0 = pos[0] - s->cPrev[0], d1 = pos[1] - s->cPrev[1], d2 = pos[2] - s->cPrev[2];
            float d = d0 * d0 + d1 * d1 + d2 * d2;
            if (d < 25.0f)
                s->near5++;
            if (d < 400.0f)
                s->near20++;
        }
        sp = sqrtf(vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]);
        if (!s->haveZ) {
            s->zmin = s->zmax = pos[2];
            s->haveZ = 1;
        } else {
            if (pos[2] < s->zmin)
                s->zmin = pos[2];
            if (pos[2] > s->zmax)
                s->zmax = pos[2];
        }
        if (sp >= 0.05f) {
            s->dMoving++;
            s->speedSum += sp;
            if (a->haveV && dt > 0 && gl > 0) {
                float acc[3], along, lat2 = 0, lat;
                int f = (a->bflags & 1) ? 1 : 0, c;
                for (k = 0; k < 3; k++)
                    acc[k] = (vel[k] - a->v[k]) / dt;
                along = acc[0] * gu[0] + acc[1] * gu[1] + acc[2] * gu[2];
                for (k = 0; k < 3; k++) {
                    float d = acc[k] - along * gu[k];
                    lat2 += d * d;
                }
                lat = sqrtf(lat2);
                if (along > 0.75f * gl && along < 1.25f * gl && lat < 0.25f * gl)
                    c = 0; /* free fall under gravity */
                else if (fabsf(along) < 0.1f * gl && lat < 0.1f * gl)
                    c = 1; /* weightless: coasting */
                else {
                    c = 2; /* something else: contacts, damping, force fields */
                    for (k = 0; k < 3; k++)
                        s->accSum[f][k] += acc[k];
                }
                s->cls[f][c]++;
                s->cls[f][3]++;
            }
        }
        memcpy(a->v, vel, 12);
        a->haveV = 1;
    }
}

/* v0.16: where is the debris bunched up? Bins every tracked debris actor's last position into 4-unit
 * cells and logs the 3 fullest cells, how many pieces are slow, and per force field how many pieces
 * are within 10 / 40 units of its origin. Uses the positions from the latest snapshot. */
#define DB_CELLS 16384
typedef struct { int x, y, z; LONG n, slow; double sx, sy, sz; } DbCell;
static DbCell *g_dbCells;
static void DbClusters(DbScene *s)
{
    char msg[900];
    int i, k, n = 0, nTotal = 0, nSlow = 0, top[3] = {-1, -1, -1};
    LONG near10[DB_FIELDS], near40[DB_FIELDS];
    if (!g_dbTab)
        return;
    if (!g_dbCells && !(g_dbCells = (DbCell *)malloc(DB_CELLS * sizeof(DbCell))))
        return;
    memset(g_dbCells, 0, DB_CELLS * sizeof(DbCell));
    memset(near10, 0, sizeof(near10));
    memset(near40, 0, sizeof(near40));
    for (i = 0; i < DB_SLOTS; i++) {
        DbActor *a = &g_dbTab[i];
        int cx, cy, cz;
        unsigned h;
        float sp;
        if (!a->nx || a->nx == (void *)1 || !a->debris || !a->haveP)
            continue;
        nTotal++;
        sp = a->haveV ? sqrtf(a->v[0] * a->v[0] + a->v[1] * a->v[1] + a->v[2] * a->v[2]) : 0;
        if (sp < 2.0f)
            nSlow++;
        for (k = 0; k < s->nff; k++) {
            DbField *f = &s->ff[k];
            float d0, d1, d2, d;
            if (!f->alive || !f->havePose)
                continue;
            d0 = a->p[0] - f->pose[9];
            d1 = a->p[1] - f->pose[10];
            d2 = a->p[2] - f->pose[11];
            d = d0 * d0 + d1 * d1 + d2 * d2;
            if (d < 100.0f)
                near10[k]++;
            if (d < 1600.0f)
                near40[k]++;
        }
        cx = (int)floorf(a->p[0] / 4.0f);
        cy = (int)floorf(a->p[1] / 4.0f);
        cz = (int)floorf(a->p[2] / 4.0f);
        h = ((unsigned)cx * 73856093u ^ (unsigned)cy * 19349663u ^ (unsigned)cz * 83492791u) & (DB_CELLS - 1);
        for (k = 0; k < DB_CELLS; k++, h = (h + 1) & (DB_CELLS - 1)) {
            DbCell *c = &g_dbCells[h];
            if (!c->n) {
                c->x = cx;
                c->y = cy;
                c->z = cz;
                n++;
            } else if (c->x != cx || c->y != cy || c->z != cz)
                continue;
            c->n++;
            c->sx += a->p[0];
            c->sy += a->p[1];
            c->sz += a->p[2];
            if (sp < 2.0f)
                c->slow++;
            break;
        }
    }
    if (!nTotal)
        return;
    for (i = 0; i < DB_CELLS; i++) {
        LONG c = g_dbCells[i].n;
        if (!c)
            continue;
        if (top[0] < 0 || c > g_dbCells[top[0]].n) {
            top[2] = top[1];
            top[1] = top[0];
            top[0] = i;
        } else if (top[1] < 0 || c > g_dbCells[top[1]].n) {
            top[2] = top[1];
            top[1] = i;
        } else if (top[2] < 0 || c > g_dbCells[top[2]].n)
            top[2] = i;
    }
    k = _snprintf(msg, sizeof(msg), "  debris clusters: %d pieces in %d occupied 4-unit cells, %d slower than 2/s; fullest:", nTotal, n,
                  nSlow);
    for (i = 0; i < 3 && top[i] >= 0 && k > 0; i++) {
        DbCell *c = &g_dbCells[top[i]];
        k += _snprintf(msg + k, sizeof(msg) - k, " %ld at (%.1f, %.1f, %.1f) [%ld slow];", c->n, c->sx / c->n, c->sy / c->n,
                       c->sz / c->n, c->slow);
    }
    if (k > 0 && s->nff)
        k += _snprintf(msg + k, sizeof(msg) - k, " near each force field (10 / 40 units):");
    for (i = 0; i < s->nff && k > 0 && k < (int)sizeof(msg) - 24; i++)
        if (s->ff[i].alive)
            k += _snprintf(msg + k, sizeof(msg) - k, " #%d %ld/%ld", s->ff[i].num, near10[i], near40[i]);
    msg[sizeof(msg) - 1] = 0;
    LogLine(msg);
}

static void DbWindow(DbScene *s, LONGLONG now)
{
    char msg[700];
    int f;
    if (s->dEntries || s->createdDebris) {
        char part[2][200];
        for (f = 0; f < 2; f++) {
            LONG o = s->cls[f][2];
            if (!s->cls[f][3])
                lstrcpyA(part[f], "none measured");
            else
                _snprintf(part[f], sizeof(part[f]), "%ld measured: %ld free fall, %ld weightless, %ld other (mean %.1f, %.1f, %.1f)",
                          s->cls[f][3], s->cls[f][0], s->cls[f][1], o, o ? s->accSum[f][0] / o : 0.0,
                          o ? s->accSum[f][1] / o : 0.0, o ? s->accSum[f][2] / o : 0.0);
            part[f][sizeof(part[f]) - 1] = 0;
        }
        _snprintf(msg, sizeof(msg),
                  "debris scene %p: created so far %ld (%ld with no-gravity flag), released %ld actors; last 1 s: %ld snapshots, "
                  "%ld debris entries (%ld moving, mean speed %.2f), z %.1f..%.1f; accel of moving debris: gravity flag: %s; "
                  "no-gravity flag: %s",
                  s->scene, s->createdDebris, s->createdDebrisNoGrav, s->released, s->snaps, s->dEntries, s->dMoving,
                  s->dMoving ? s->speedSum / s->dMoving : 0.0, s->haveZ ? s->zmin : 0.0f, s->haveZ ? s->zmax : 0.0f, part[0],
                  part[1]);
        msg[sizeof(msg) - 1] = 0;
        LogLine(msg);
    }
    if (s->cN) {
        double c[3], spread;
        int k;
        for (k = 0; k < 3; k++)
            c[k] = s->cSum[k] / s->cN;
        spread = s->c2Sum / s->cN - (c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
        _snprintf(msg, sizeof(msg),
                  "  debris cloud: centroid (%.1f, %.1f, %.1f), RMS spread %.1f; of %ld entries %ld within 5 and %ld within 20 of "
                  "the previous centroid",
                  c[0], c[1], c[2], spread > 0 ? sqrt(spread) : 0.0, s->cN, s->near5, s->near20);
        msg[sizeof(msg) - 1] = 0;
        LogLine(msg);
        for (k = 0; k < 3; k++)
            s->cPrev[k] = (float)c[k];
        s->haveCPrev = 1;
    }
    if (s->fRec || s->tRec || s->vRec) {
        _snprintf(msg, sizeof(msg),
                  "  force records last 1 s: addForce %ld (%ld on debris: mean |F| %.3f, mean toward-centroid part %.3f, modes "
                  "%ld/%ld/%ld/%ld/%ld/%ld), addTorque %ld (%ld on debris, mean |T| %.3f), setLinearVelocity %ld (%ld on debris)",
                  s->fRec, s->fDebris, s->fDebris ? s->fMagSum / s->fDebris : 0.0, s->fDebris ? s->fRadSum / s->fDebris : 0.0,
                  s->fMode[0], s->fMode[1], s->fMode[2], s->fMode[3], s->fMode[4], s->fMode[5], s->tRec, s->tDebris,
                  s->tDebris ? s->tMagSum / s->tDebris : 0.0, s->vRec, s->vDebris);
        msg[sizeof(msg) - 1] = 0;
        LogLine(msg);
    }
    if (s->vSetN) {
        _snprintf(msg, sizeof(msg), "  setLinearVelocity on debris: %ld calls, mean |v| set %.2f (debris |v| before %.2f), %ld set to zero",
                  s->vSetN, s->vSetSum / s->vSetN, s->vPrevSum / s->vSetN, s->vSetZero);
        msg[sizeof(msg) - 1] = 0;
        LogLine(msg);
    }
    s->vSetSum = s->vPrevSum = 0;
    s->vSetN = s->vSetZero = 0;
    DbClusters(s);
    DbLogCallers();
    {
        int i;
        for (i = 0; i < s->nff; i++) {
            DbField *f = &s->ff[i];
            float dt0, dt1, dt2, dr = 0;
            int k;
            if (!f->alive)
                continue;
            if (f->okA)
                DbKernelDiff(f, "(desc)", f->kA, f->snapA);
            if (f->okB)
                DbKernelDiff(f, "(setKernel)", f->kB, f->snapB);
            if (!f->havePose)
                continue;
            dt0 = f->pose[9] - f->poseLogged[9];
            dt1 = f->pose[10] - f->poseLogged[10];
            dt2 = f->pose[11] - f->poseLogged[11];
            for (k = 0; k < 9; k++)
                dr = max(dr, fabsf(f->pose[k] - f->poseLogged[k]));
            if (dt0 * dt0 + dt1 * dt1 + dt2 * dt2 > 0.25f || dr > 0.02f) {
                const float *m = f->pose;
                _snprintf(msg, sizeof(msg),
                          "  force field #%d pose now (%.2f, %.2f, %.2f), rot rows (%.3f %.3f %.3f)(%.3f %.3f %.3f)(%.3f %.3f %.3f); "
                          "moved %.2f, %ld setPose calls since last line",
                          f->num, m[9], m[10], m[11], m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8],
                          sqrtf(dt0 * dt0 + dt1 * dt1 + dt2 * dt2), f->poseSets - f->poseSetsLogged);
                msg[sizeof(msg) - 1] = 0;
                LogLine(msg);
                memcpy(f->poseLogged, f->pose, 48);
                f->poseSetsLogged = f->poseSets;
            }
        }
    }
    memset(s->cSum, 0, sizeof(s->cSum));
    s->c2Sum = 0;
    s->cN = s->near5 = s->near20 = 0;
    s->fRec = s->fDebris = s->tRec = s->tDebris = s->vRec = s->vDebris = 0;
    memset(s->fMode, 0, sizeof(s->fMode));
    s->fMagSum = s->fRadSum = s->tMagSum = 0;
    s->snaps = s->entries = s->dEntries = s->dMoving = 0;
    memset(s->cls, 0, sizeof(s->cls));
    memset(s->accSum, 0, sizeof(s->accSum));
    s->speedSum = 0;
    s->haveZ = 0;
    s->lastLog = now;
}

static void DbRecordTypes(DbScene *s, const char *why)
{
    char msg[900];
    int t, n;
    n = _snprintf(msg, sizeof(msg), "debris log %s, scene %p, event records by type:", why, s->scene);
    for (t = 0; t < 256 && n > 0 && n < (int)sizeof(msg) - 16; t++)
        if (s->rec[t])
            n += _snprintf(msg + n, sizeof(msg) - n, " %02X:%ld", t, s->rec[t]);
    msg[sizeof(msg) - 1] = 0;
    LogLine(msg);
}

static void DebrisDrain(void *scene)
{
    DbScene *s;
    unsigned char **q, *r, *b, *e;
    float dt;
    LONGLONG now;
    if (!g_cfgDebrisLog || !(s = DbFor(scene)) || !s->handle)
        return;
    dt = s->pendingDt;
    s->pendingDt = 0;
    __try {
        q = (unsigned char **)s->handle[0];
        b = q[0];
        e = q[1];
        for (r = b; r && r < e; r += 64) {
            unsigned type = *(const unsigned *)r;
            __try {
                s->rec[type & 0xFF]++;
                switch (type) {
                case 0x00: {
                    const float *g = (const float *)(r + 8);
                    if (fabsf(g[0] - s->g[0]) + fabsf(g[1] - s->g[1]) + fabsf(g[2] - s->g[2]) > 0.01f) {
                        char msg[160];
                        _snprintf(msg, sizeof(msg), "debris log: scene %p gravity set to (%.2f, %.2f, %.2f)", scene, g[0], g[1],
                                  g[2]);
                        msg[sizeof(msg) - 1] = 0;
                        LogLine(msg);
                        memcpy(s->g, g, 12);
                    }
                    break;
                }
                case 0x01:
                    DbCreate(s, *(const unsigned char *const *)(r + 8));
                    break;
                case 0x02: {
                    void *const *pl = *(void *const *const *)(r + 8);
                    if (pl) {
                        DbRemove(pl[0]);
                        s->released++;
                    }
                    break;
                }
                case 0x08:
                    DbForceField(s, r);
                    break;
                case 0x09: {
                    char msg[160];
                    DbField *f = DbFieldFor(s, *(void *const *)(r + 4));
                    if (f) {
                        f->alive = 0;
                        _snprintf(msg, sizeof(msg), "force field #%d released (object %p) after %.1f s, %ld setPose calls", f->num,
                                  f->ff, (double)(Qpc() - f->born) * g_qpcMs / 1000.0, f->poseSets);
                        msg[sizeof(msg) - 1] = 0;
                    } else {
                        wsprintfA(msg, "force field released (object %p)", *(void *const *)(r + 4));
                    }
                    LogLine(msg);
                    break;
                }
                case 0x35:
                    DbSnapshot(s, r, dt);
                    break;
                case 0x5C:
                case 0x66:
                case 0x68: {
                    /* inline: +4 NpActor, +8 vector, +0x20 force mode (addForce/addTorque) */
                    DbActor *a = DbFind(*(void *const *)(r + 4));
                    const float *v = (const float *)(r + 8);
                    int deb = a && a->debris;
                    LONG *dumped = type == 0x66 ? &s->fDumped : type == 0x68 ? &s->tDumped : &s->vDumped;
                    if (deb && *dumped < 3) {
                        char name[40];
                        (*dumped)++;
                        wsprintfA(name, "rec %02X (debris)", type);
                        DbDump(name, r, 48);
                    }
                    if (type == 0x66) {
                        s->fRec++;
                        if (deb) {
                            float m = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                            unsigned mode = *(const unsigned *)(r + 0x20);
                            s->fDebris++;
                            s->fMagSum += m;
                            s->fMode[mode < 8 ? mode : 7]++;
                            if (s->haveCPrev && a->haveP && m > 0) {
                                float d[3], dl;
                                int k;
                                for (k = 0; k < 3; k++)
                                    d[k] = s->cPrev[k] - a->p[k];
                                dl = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                                if (dl > 1e-3f)
                                    s->fRadSum += (v[0] * d[0] + v[1] * d[1] + v[2] * d[2]) / dl;
                            }
                        }
                    } else if (type == 0x68) {
                        s->tRec++;
                        if (deb) {
                            s->tDebris++;
                            s->tMagSum += sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                        }
                    } else {
                        s->vRec++;
                        if (deb) {
                            float m = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                            s->vDebris++;
                            s->vSetSum += m;
                            s->vSetN++;
                            if (m < 0.01f)
                                s->vSetZero++;
                            if (a->haveV)
                                s->vPrevSum += sqrtf(a->v[0] * a->v[0] + a->v[1] * a->v[1] + a->v[2] * a->v[2]);
                        }
                    }
                    break;
                }
                case 0x85: {
                    /* force field setPose: +4 NpForceField, +8 NxMat34 inline */
                    DbField *f = DbFieldFor(s, *(void *const *)(r + 4));
                    if (f) {
                        memcpy(f->pose, r + 8, 48);
                        f->havePose = 1;
                        f->poseSets++;
                    }
                    break;
                }
                default:
                    if (type == 0x87) {
                        /* setKernel: +8 kernel */
                        DbField *f = DbFieldFor(s, *(void *const *)(r + 4));
                        const unsigned char *k = *(const unsigned char *const *)(r + 8);
                        if (f && k != f->kB) {
                            f->kB = k;
                            f->okB = k && Readable(k, 0x40);
                            if (f->okB)
                                memcpy(f->snapB, k, 0x40);
                            if (f->okB && (double)(Qpc() - f->born) * g_qpcMs > 1000.0) {
                                char msg[160];
                                _snprintf(msg, sizeof(msg), "  force field #%d: setKernel %p (vtable %p) %.1f s after creation", f->num, k,
                                          *(void *const *)k, (double)(Qpc() - f->born) * g_qpcMs / 1000.0);
                                msg[sizeof(msg) - 1] = 0;
                                LogLine(msg);
                                DbDump("    kernel", k, 0x40);
                            }
                        }
                    } else if (type >= 0x86 && type <= 0x92 && type != 0x8A && type != 0x8B && s->lateFf < 60) {
                        /* any other force-field property set well after creation */
                        DbField *f = DbFieldFor(s, *(void *const *)(r + 4));
                        if (f && (double)(Qpc() - f->born) * g_qpcMs > 1000.0) {
                            char name[60];
                            s->lateFf++;
                            wsprintfA(name, "late rec %02X on force field #%d", type, f->num);
                            DbDump(name, r, 48);
                        }
                    }
                    if (type >= 0x80 && type <= 0x9F && s->ffTypeDumped[type - 0x80] < 4) {
                        char name[40];
                        s->ffTypeDumped[type - 0x80]++;
                        wsprintfA(name, "rec %02X", type);
                        DbDump(name, r, 32);
                        if (*(void *const *)(r + 8))
                            DbDump("  payload", *(void *const *)(r + 8), 0x40);
                    }
                    break;
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }
        ((void(__fastcall *)(void *, void *, void *))(*(void ***)scene)[VT_SCENE_CLEARQUEUE])(scene, NULL, s->handle[0]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("debris log: fault while reading the event queue; stopped for this scene");
        s->handle = NULL;
        return;
    }
    now = Qpc();
    if (!s->lastLog)
        s->lastLog = s->lastSummary = now;
    if ((double)(now - s->lastLog) * g_qpcMs >= 1000.0)
        DbWindow(s, now);
    if ((double)(now - s->lastSummary) * g_qpcMs >= 60000.0) {
        DbRecordTypes(s, "60 s");
        s->lastSummary = now;
    }
}

static void __fastcall Hook_ReleaseScene(void *sdk, void *edx, void *scene)
{
    DbScene *s = g_cfgDebrisLog ? DbFor(scene) : NULL;
    if (s) {
        DbRecordTypes(s, "scene released");
        if (s->handle) {
            __try {
                ((void(__fastcall *)(void *, void *, void *))(*(void ***)scene)[VT_SCENE_UNREGQUEUE])(scene, NULL, s->handle);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }
        s->scene = NULL;
        s->handle = NULL;
    }
    g_origReleaseScene(sdk, edx, scene);
}

typedef void(__fastcall *PFN_Simulate)(void *scene, void *edx, float dt);
typedef int(__fastcall *PFN_CheckResults)(void *scene, void *edx, int status, int block);
typedef int(__fastcall *PFN_FetchResults)(void *scene, void *edx, int status, int block, unsigned *err);
static PFN_Simulate g_origSimulate;
static PFN_CheckResults g_origCheckResults;
static PFN_FetchResults g_origFetchResults;

#define MAX_TIMED_SCENES 8
typedef struct {
    void *scene;
    LONGLONG lastSim, simStart;
    int pending, fluids;
    /* current 1 s window */
    int steps, fetchCalls, fetchBlocking, checkCalls, checkTrue;
    double intervalSum, intervalMax, dtSum, simCallSum, simCallMax, waitSum, waitMax, latSum, latMax;
    double checkWaitSum, checkWaitMax;
} SceneTiming;
static SceneTiming g_st[MAX_TIMED_SCENES];
static CRITICAL_SECTION g_timeLock;
static double g_qpcMs;

static SceneTiming *TimingFor(void *scene)
{
    int i, free = -1;
    for (i = 0; i < MAX_TIMED_SCENES; i++) {
        if (g_st[i].scene == scene)
            return &g_st[i];
        if (!g_st[i].scene && free < 0)
            free = i;
    }
    if (free < 0)
        free = (int)(((ULONG_PTR)scene >> 4) % MAX_TIMED_SCENES);
    memset(&g_st[free], 0, sizeof(g_st[free]));
    g_st[free].scene = scene;
    return &g_st[free];
}

static LONGLONG Qpc(void)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

static void NoteSceneFluid(void *scene)
{
    if (!g_qpcMs)
        return;
    EnterCriticalSection(&g_timeLock);
    TimingFor(scene)->fluids++;
    LeaveCriticalSection(&g_timeLock);
}

static void __fastcall Hook_Simulate(void *scene, void *edx, float dt)
{
    LONGLONG t0 = Qpc(), t1;
    SceneTiming *s;
    g_gameTid = GetCurrentThreadId();
    g_origSimulate(scene, edx, dt);
    DebrisNoteDt(scene, dt);
    t1 = Qpc();
    EnterCriticalSection(&g_timeLock);
    s = TimingFor(scene);
    if (s->lastSim) {
        double iv = (double)(t0 - s->lastSim) * g_qpcMs;
        s->intervalSum += iv;
        if (iv > s->intervalMax)
            s->intervalMax = iv;
    }
    s->lastSim = t0;
    s->simStart = t0;
    s->pending = 1;
    s->steps++;
    s->dtSum += dt;
    {
        double c = (double)(t1 - t0) * g_qpcMs;
        s->simCallSum += c;
        if (c > s->simCallMax)
            s->simCallMax = c;
    }
    LeaveCriticalSection(&g_timeLock);
}

static void NoteResults(void *scene, LONGLONG t1)
{
    SceneTiming *s = TimingFor(scene);
    if (s->pending) {
        double lat = (double)(t1 - s->simStart) * g_qpcMs;
        s->latSum += lat;
        if (lat > s->latMax)
            s->latMax = lat;
        s->pending = 0;
    }
}

static int __fastcall Hook_CheckResults(void *scene, void *edx, int status, int block)
{
    LONGLONG t0 = Qpc();
    int r = g_origCheckResults(scene, edx, status, block);
    LONGLONG t1 = Qpc();
    EnterCriticalSection(&g_timeLock);
    {
        SceneTiming *s = TimingFor(scene);
        double w = (double)(t1 - t0) * g_qpcMs;
        s->checkWaitSum += w;
        if (w > s->checkWaitMax)
            s->checkWaitMax = w;
        s->checkCalls++;
        if (r & 0xff) {
            s->checkTrue++;
            NoteResults(scene, t1);
        }
    }
    LeaveCriticalSection(&g_timeLock);
    return r;
}

static int __fastcall Hook_FetchResults(void *scene, void *edx, int status, int block, unsigned *err)
{
    LONGLONG t0 = Qpc(), t1;
    int r = g_origFetchResults(scene, edx, status, block, err);
    t1 = Qpc();
    EnterCriticalSection(&g_timeLock);
    {
        SceneTiming *s = TimingFor(scene);
        double w = (double)(t1 - t0) * g_qpcMs;
        s->fetchCalls++;
        if (block & 0xff)
            s->fetchBlocking++;
        s->waitSum += w;
        if (w > s->waitMax)
            s->waitMax = w;
        if (r & 0xff)
            NoteResults(scene, t1);
    }
    LeaveCriticalSection(&g_timeLock);
    if (r & 0xff)
        DebrisDrain(scene);
    if ((r & 0xff) && g_paperCount)
        PaperSample(scene);
    if ((r & 0xff) && g_clothRecCount)
        ClothSample(scene);
    return r;
}

/* one line per scene that stepped in the last second (called by the profiler thread) */
static void LogSceneTiming(void)
{
    SceneTiming snap[MAX_TIMED_SCENES];
    int i;
    if (!g_qpcMs)
        return;
    EnterCriticalSection(&g_timeLock);
    memcpy(snap, g_st, sizeof(snap));
    for (i = 0; i < MAX_TIMED_SCENES; i++) {
        SceneTiming *s = &g_st[i];
        s->steps = s->fetchCalls = s->fetchBlocking = s->checkCalls = s->checkTrue = 0;
        s->intervalSum = s->intervalMax = s->dtSum = s->simCallSum = s->simCallMax = 0;
        s->waitSum = s->waitMax = s->latSum = s->latMax = 0;
        s->checkWaitSum = s->checkWaitMax = 0;
    }
    LeaveCriticalSection(&g_timeLock);
    for (i = 0; i < MAX_TIMED_SCENES; i++) {
        SceneTiming *s = &snap[i];
        char msg[520];
        if (!s->scene || !s->steps)
            continue;
        _snprintf(msg, sizeof(msg),
                  "  physx step scene %p%s: %d steps, interval avg %.1f / max %.1f ms, dt avg %.4f; inside simulate() %.1f ms total / max %.1f; "
                  "fetchResults %d calls (%d blocking) waited %.1f ms total / max %.1f; results ready after avg %.1f / max %.1f ms; "
                  "checkResults %d (%d ready) waited %.1f ms total / max %.1f",
                  s->scene, s->fluids ? " [fluids]" : "", s->steps, s->steps > 1 ? s->intervalSum / (s->steps - 1) : 0.0,
                  s->intervalMax, s->dtSum / s->steps, s->simCallSum, s->simCallMax, s->fetchCalls, s->fetchBlocking,
                  s->waitSum, s->waitMax, s->steps ? s->latSum / s->steps : 0.0, s->latMax, s->checkCalls, s->checkTrue,
                  s->checkWaitSum, s->checkWaitMax);
        msg[sizeof(msg) - 1] = 0;
        LogLine(msg);
    }
}

static void HookSceneVtable(void *scene)
{
    char msg[160];
    if (!g_statInit) {
        LARGE_INTEGER f;
        InitializeCriticalSection(&g_statLock);
        InitializeCriticalSection(&g_timeLock);
        QueryPerformanceFrequency(&f);
        g_qpcMs = 1000.0 / (double)f.QuadPart;
        g_statInit = 1;
    }
    if (InterlockedExchange(&g_sceneHooked, 1))
        return; /* every scene shares PhysXCore's NpScene vtable */
    wsprintfA(msg, "scene hooks: simulate %s, checkResults %s, fetchResults %s",
              PatchVtableSlot(scene, VT_SCENE_SIMULATE, (void *)Hook_Simulate, (void **)&g_origSimulate) ? "ok" : "FAILED",
              PatchVtableSlot(scene, VT_SCENE_CHECKRESULTS, (void *)Hook_CheckResults, (void **)&g_origCheckResults)
                  ? "ok"
                  : "FAILED",
              PatchVtableSlot(scene, VT_SCENE_FETCHRESULTS, (void *)Hook_FetchResults, (void **)&g_origFetchResults)
                  ? "ok"
                  : "FAILED");
    LogLine(msg);
    wsprintfA(msg, "scene hooks: createActor %s, createFluid %s, createCloth %s",
              PatchVtableSlot(scene, VT_SCENE_CREATEACTOR, (void *)Hook_CreateActor, (void **)&g_origCreateActor) ? "ok"
                                                                                                                    : "FAILED",
              PatchVtableSlot(scene, VT_SCENE_CREATEFLUID, (void *)Hook_CreateFluid, (void **)&g_origCreateFluid) ? "ok"
                                                                                                                    : "FAILED",
              PatchVtableSlot(scene, VT_SCENE_CREATECLOTH, (void *)Hook_CreateCloth, (void **)&g_origCreateCloth) ? "ok"
                                                                                                                    : "FAILED");
    LogLine(msg);
}

/* stats for every scene whose actor count changed, called from the 10 s summary */
static void LogAllSceneStats(int final)
{
    int i;
    if (!g_statInit)
        return;
    if (g_exiting) {
        if (!TryEnterCriticalSection(&g_statLock))
            return;
    } else {
        EnterCriticalSection(&g_statLock);
    }
    for (i = 0; i < MAX_STAT_SCENES; i++)
        if (g_ss[i].scene && g_ss[i].actors && (final || g_ss[i].actors != g_ss[i].lastLogged)) {
            LogStats(&g_ss[i], final ? "session" : "10 s");
            g_ss[i].lastLogged = g_ss[i].actors;
        }
    LeaveCriticalSection(&g_statLock);
}

/* ---- SDK parameters (skin width etc.) ---- */
#define VT_SDK_SETPARAMETER 0x08
#define VT_SDK_GETPARAMETER 0x0c
typedef int(__fastcall *PFN_SetParam)(void *sdk, void *edx, int param, float value);
typedef float(__fastcall *PFN_GetParam)(void *sdk, void *edx, int param);
static PFN_SetParam g_origSetParam;

static const char *ParamName(int p)
{
    static const char *n[] = {"PENALTY_FORCE", "SKIN_WIDTH", "DEFAULT_SLEEP_LIN_VEL_SQUARED",
                              "DEFAULT_SLEEP_ANG_VEL_SQUARED", "BOUNCE_THRESHOLD", "DYN_FRICT_SCALING",
                              "STA_FRICT_SCALING", "MAX_ANGULAR_VELOCITY", "CONTINUOUS_CD", "VISUALIZATION_SCALE"};
    return p >= 0 && p < (int)(sizeof(n) / sizeof(n[0])) ? n[p] : "";
}

static int __fastcall Hook_SetParameter(void *sdk, void *edx, int param, float value)
{
    char msg[200];
    int ok = g_origSetParam(sdk, edx, param, value);
    _snprintf(msg, sizeof(msg), "SDK setParameter(%d %s, %.5f) -> %s", param, ParamName(param), value, ok ? "ok" : "rejected");
    msg[sizeof(msg) - 1] = 0;
    LogLine(msg);
    return ok;
}

static void LogSdkParams(void *sdk)
{
    PFN_GetParam get = *(PFN_GetParam *)(*(char **)sdk + VT_SDK_GETPARAMETER);
    char msg[300];
    int p;
    _snprintf(msg, sizeof(msg), "SDK parameters now:");
    for (p = 1; p <= 8; p++) {
        char part[80];
        _snprintf(part, sizeof(part), " %s=%.5f", ParamName(p), get(sdk, NULL, p));
        part[sizeof(part) - 1] = 0;
        if (lstrlenA(msg) + lstrlenA(part) < (int)sizeof(msg) - 1)
            lstrcatA(msg, part);
    }
    LogLine(msg);
}

static int PatchVtableSlot(void *obj, unsigned off, void *hook, void **orig)
{
    void **slot = (void **)(*(char **)obj + off);
    DWORD old;
    if (*slot == hook)
        return 1;
    if (!VirtualProtect(slot, sizeof(void *), PAGE_EXECUTE_READWRITE, &old))
        return 0;
    *orig = *slot;
    *slot = hook;
    VirtualProtect(slot, sizeof(void *), old, &old);
    FlushInstructionCache(GetCurrentProcess(), slot, sizeof(void *));
    return 1;
}

/* ---- NxCreatePhysicsSDK ------------------------------------------------------ */

typedef void *(__cdecl *PFN_CreateSDK)(unsigned ver, void *alloc, void *out, const void *desc, int *err);
static volatile LONG g_monitorStarted;

void *__cdecl Proxy_NxCreatePhysicsSDK(unsigned ver, void *alloc, void *out, const void *desc, int *err)
{
    void *sdk;
    char msg[300];
    int localErr = -1;
    EnsureInit();
    g_out.vtbl = g_outVtbl;
    g_out.inner = out;
    wsprintfA(msg, "NxCreatePhysicsSDK(version %08x, game output stream %p) called from", ver, out);
    {
        char where[64];
        DescribeAddress(_ReturnAddress(), where, sizeof(where));
        lstrcatA(msg, " ");
        lstrcatA(msg, where);
    }
    LogLine(msg);
    if (desc) {
        const unsigned *d = (const unsigned *)desc;
        wsprintfA(msg, "  NxPhysicsSDKDesc words: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x",
                  d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7], d[8], d[9], d[10], d[11]);
        LogLine(msg);
    }
    sdk = ((PFN_CreateSDK)g_fn[1])(ver, alloc, &g_out, desc, err ? err : &localErr);
    wsprintfA(msg, "  -> SDK %p, error code %d, PhysXCore.dll at %p", sdk, err ? *err : localErr,
              (void *)GetModuleHandleA("PhysXCore.dll"));
    LogLine(msg);
    if (sdk) {
        /* only for the game itself (the launcher also creates an SDK) */
        char exe[MAX_PATH], *name;
        GetModuleFileNameA(NULL, exe, MAX_PATH);
        name = strrchr(exe, '\\');
        name = name ? name + 1 : exe;
        if (!lstrcmpiA(name, "ShippingPC-BmGame.exe")) {
            ReadConfig();
            InstallLostPairsFix();
            InstallHullFix();
            InstallQuickLoadFix(alloc);
            InstallParticleLimits();
            InstallGrimeOrder();
            if (PatchVtableSlot(sdk, VT_SDK_CREATESCENE, (void *)Hook_CreateScene, (void **)&g_origCreateScene)) {
                wsprintfA(msg, "createScene hook installed (CPU worker threads setting: %d, multi-SAP %s)", g_cfgThreads,
                          !g_cfgMultiSap ? "off" : g_cfgBoundsOk ? "on" : "on but bounds missing");
                LogLine(msg);
            } else {
                LogLine("ERROR: could not hook createScene");
            }
            if (!PatchVtableSlot(sdk, VT_SDK_SETPARAMETER, (void *)Hook_SetParameter, (void **)&g_origSetParam))
                LogLine("ERROR: could not hook setParameter");
            if (g_cfgDebrisLog) {
                if (PatchVtableSlot(sdk, VT_SDK_RELEASESCENE, (void *)Hook_ReleaseScene, (void **)&g_origReleaseScene))
                    LogLine("debris log on ([Diagnostics] DebrisLog=1): releaseScene hook installed");
                else {
                    LogLine("ERROR: could not hook releaseScene; debris log off");
                    g_cfgDebrisLog = 0;
                }
            }
            LogSdkParams(sdk);
        }
    }
    ScanModules();
    if (InterlockedExchange(&g_monitorStarted, 1) == 0)
        CloseHandle(CreateThread(NULL, 0, MonitorThread, NULL, 0, NULL));
    StartProfilerIfGame();
    return sdk;
}

/* ---- crash diagnostics -------------------------------------------------------- */

typedef BOOL(WINAPI *PFN_MiniDumpWriteDump)(HANDLE, DWORD, HANDLE, int, void *, void *, void *);
typedef struct {
    DWORD ThreadId;
    EXCEPTION_POINTERS *ExceptionPointers;
    BOOL ClientPointers;
} MDEI;

static LONG g_excLogged, g_dumps;

static void WriteDump(EXCEPTION_POINTERS *ep)
{
    static PFN_MiniDumpWriteDump pWrite;
    char path[MAX_PATH], buf[MAX_PATH + 48];
    HANDLE f;
    MDEI mei;
    LONG n = InterlockedIncrement(&g_dumps);
    if (n > 3)
        return;
    if (!pWrite) {
        HMODULE dbg = LoadLibraryA("dbghelp.dll");
        if (dbg)
            pWrite = (PFN_MiniDumpWriteDump)GetProcAddress(dbg, "MiniDumpWriteDump");
        if (!pWrite)
            return;
    }
    wsprintfA(path, "%sArkhamPhysXFix_crash_%ld.dmp", g_dir, n);
    f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return;
    mei.ThreadId = GetCurrentThreadId();
    mei.ExceptionPointers = ep;
    mei.ClientPointers = FALSE;
    /* MiniDumpWithIndirectlyReferencedMemory (0x40) | MiniDumpWithDataSegs (0x1) | MiniDumpWithHandleData (0x4) */
    if (pWrite(GetCurrentProcess(), GetCurrentProcessId(), f, 0x45, &mei, NULL, NULL))
        wsprintfA(buf, "  minidump written: %s", path);
    else
        wsprintfA(buf, "  minidump FAILED (%lu)", GetLastError());
    CloseHandle(f);
    LogLine(buf);
}

static void LogStack(CONTEXT *ctx)
{
    DWORD ebp = ctx->Ebp;
    int i;
    char line[400], one[80];
    lstrcpyA(line, "  stack:");
    for (i = 0; i < 16 && ebp; i++) {
        DWORD next, ret;
        __try {
            next = ((DWORD *)ebp)[0];
            ret = ((DWORD *)ebp)[1];
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            break;
        }
        DescribeAddress((void *)ret, one, sizeof(one));
        if (lstrlenA(line) + lstrlenA(one) + 4 >= (int)sizeof(line)) {
            LogLine(line);
            lstrcpyA(line, "        ");
        }
        lstrcatA(line, " <- ");
        lstrcatA(line, one);
        if (next <= ebp)
            break;
        ebp = next;
    }
    LogLine(line);
}

static LONG CALLBACK ExceptionLogger(EXCEPTION_POINTERS *ep)
{
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    /* the profiler thread reads other threads' stacks and code under __try (e.g. a module that was
     * just unloaded); those faults are expected and handled, and must not use up the log/dump budget */
    if (g_profTid && GetCurrentThreadId() == g_profTid)
        return EXCEPTION_CONTINUE_SEARCH;
    if ((code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_ILLEGAL_INSTRUCTION ||
         code == EXCEPTION_STACK_OVERFLOW || code == EXCEPTION_INT_DIVIDE_BY_ZERO ||
         code == EXCEPTION_PRIV_INSTRUCTION || code == EXCEPTION_BREAKPOINT ||
         code == 0xC0000409 /* stack buffer overrun */ || code == 0xC0000374 /* heap corruption */) &&
        InterlockedIncrement(&g_excLogged) <= 40) {
        char where[80], msg[300];
        CONTEXT *c = ep->ContextRecord;
        DescribeAddress(ep->ExceptionRecord->ExceptionAddress, where, sizeof(where));
        wsprintfA(msg, "Exception %08lx at %s (info %lx %lx) thread %lu", code, where,
                  ep->ExceptionRecord->NumberParameters > 0 ? (unsigned long)ep->ExceptionRecord->ExceptionInformation[0] : 0,
                  ep->ExceptionRecord->NumberParameters > 1 ? (unsigned long)ep->ExceptionRecord->ExceptionInformation[1] : 0,
                  GetCurrentThreadId());
        LogLine(msg);
        wsprintfA(msg, "  eax=%08lx ebx=%08lx ecx=%08lx edx=%08lx esi=%08lx edi=%08lx ebp=%08lx esp=%08lx",
                  c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Ebp, c->Esp);
        LogLine(msg);
        LogStack(c);
        LogSummary(0); /* PhysX reports leading up to the exception */
        WriteDump(ep);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH) {
        char *slash, exe[MAX_PATH], buf[MAX_PATH + 80];
        DisableThreadLibraryCalls(inst);
        InitializeCriticalSection(&g_logLock);
        InitializeCriticalSection(&g_msgLock);
        if (GetModuleFileNameA(inst, g_dir, MAX_PATH) && (slash = strrchr(g_dir, '\\')) != NULL) {
            slash[1] = 0;
            wsprintfA(g_logPath, "%sArkhamPhysXFix.log", g_dir);
            g_logReady = 1;
        }
        AddVectoredExceptionHandler(1, ExceptionLogger);
        GetModuleFileNameA(NULL, exe, MAX_PATH);
        wsprintfA(buf, "---- game started (Arkham Asylum PhysX Fix %s) %s ----", FIX_VERSION, exe);
        LogLine(buf);
    } else if (reason == DLL_PROCESS_DETACH) {
        if (reserved)
            InterlockedExchange(&g_exiting, 1);
        LogSummary(1);
        LogLine("---- PhysXLoader proxy unloaded ----");
    }
    return TRUE;
}
