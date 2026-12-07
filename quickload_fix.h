/*
 * v0.13: Morgue crash fix - PhysXExtensions.dll QuickLoad allocator thread check.
 *
 * The game hands PhysX (and through it APEX) the allocator of PhysXExtensions'
 * ExtensionQuickLoad (NxCreateExtension(2), then its vtable slot 3 = wrap allocator,
 * called from ShippingPC-BmGame.exe+640d8b). While a level part streams in, QuickLoad can
 * switch to "tracking" or "accelerated" mode. In accelerated mode malloc/realloc carve
 * blocks out of one fixed arena: realloc does NOT copy the old data, and both return
 * NULL once the arena is full. free() is ignored.
 *
 * That mode is meant only for the thread that started it: each call compares
 * GetCurrentThread()/GetCurrentProcess() with the values stored at the start. Those
 * are pseudo-handles (the constants -2 and -1, the same in every thread), so the check
 * always passes and EVERY thread - the rendering thread too - gets the arena allocator
 * while the load runs.
 *
 * APEX's arrays shrink by calling allocator->realloc() and write the header into the
 * result without a NULL check (APEX_release.dll+a618 / +aa80 / +ca98). The reported Morgue
 * crash, "Rendering thread exception: General protection fault" in APEX_release.dll+aa80,
 * is exactly that write after realloc returned NULL.
 *
 * Fix, without changing what the loading thread itself does:
 *  1. PhysXExtensions.dll's import of GetCurrentThread (used only by these QuickLoad
 *     checks) returns the real thread id instead, so only the thread that started
 *     tracking/acceleration gets the arena; all other threads use the normal heap.
 *     GetCurrentProcess is left alone (the CRT needs the real pseudo-handle).
 *  2. Safety net: if the arena is full while accelerating, malloc/realloc fall back to the
 *     normal allocator instead of returning NULL (realloc in this mode never copies, so
 *     the fallback behaves the same, just without the crash).
 *
 * Only PhysXExtensions.dll 2.8.1 (time stamp 4A7C6C02) is patched; every patched byte is
 * checked first. Shared by physxloader_proxy.c and the unit test.
 */

#define QL_STAMP         0x4A7C6C02u
#define QL_RVA_IAT_THR   0x1B008 /* IAT slot: KERNEL32!GetCurrentThread */
#define QL_RVA_ALLOC_VT  0x1B700 /* NxUserAllocator vtable of ExtensionQuickLoad */
#define QL_RVA_START_TRK 0x3283  /* return addresses of the two "store owner" calls */
#define QL_RVA_START_ACC 0x334A

/* object = allocator pointer - 4 */
#define QL_TRACKING(o)  (((volatile unsigned char *)(o))[0x1C])
#define QL_ACCEL(o)     (((volatile unsigned char *)(o))[0x1D])
#define QL_ARENA_BASE(o) (*(volatile DWORD *)((unsigned char *)(o) + 0x3C))
#define QL_ARENA_POS(o)  (*(volatile DWORD *)((unsigned char *)(o) + 0x40))
#define QL_ARENA_END(o)  (*(volatile DWORD *)((unsigned char *)(o) + 0x44))
#define QL_OWNER(o)      (*(volatile DWORD *)((unsigned char *)(o) + 0x48))

static const unsigned short g_qlThrSites[7] = {0x327D, 0x3344, 0x3643, 0x36C4, 0x37D3, 0x3854, 0x3954};

static unsigned char *g_qlExt;          /* PhysXExtensions.dll base */
static unsigned char *volatile g_qlObj; /* the game's ExtensionQuickLoad object */
static volatile LONG g_qlForeign;       /* calls from other threads kept off the arena */
static volatile LONG g_qlFallback;      /* arena-full allocations served by the normal heap */
static volatile LONG g_qlStarts;        /* tracking/acceleration starts seen */
static volatile LONG g_qlLastStartTid;
static volatile LONG g_qlLastArena;

typedef void *(__fastcall *PFN_QlMalloc)(void *self, void *edx, size_t size);
typedef void *(__fastcall *PFN_QlMallocT)(void *self, void *edx, size_t size, int type);
typedef void *(__fastcall *PFN_QlRealloc)(void *self, void *edx, void *p, size_t size);
static PFN_QlMalloc g_qlOrigMalloc;
static PFN_QlMallocT g_qlOrigMallocT;
static PFN_QlRealloc g_qlOrigRealloc;

#pragma intrinsic(_ReturnAddress)

static HANDLE WINAPI Ql_GetCurrentThread(void)
{
    DWORD tid = GetCurrentThreadId();
    unsigned char *o = g_qlObj;
    if (o) {
        DWORD rva = (DWORD)(ULONG_PTR)_ReturnAddress() - (DWORD)(ULONG_PTR)g_qlExt;
        if (rva == QL_RVA_START_TRK || rva == QL_RVA_START_ACC) {
            InterlockedIncrement(&g_qlStarts);
            InterlockedExchange(&g_qlLastStartTid, (LONG)tid);
            InterlockedExchange(&g_qlLastArena, rva == QL_RVA_START_ACC
                                                    ? (LONG)(QL_ARENA_END(o) - QL_ARENA_BASE(o)) : 0);
        } else if ((QL_TRACKING(o) || QL_ACCEL(o)) && QL_OWNER(o) != tid) {
            InterlockedIncrement(&g_qlForeign);
        }
    }
    return (HANDLE)(ULONG_PTR)tid;
}

/* self = allocator (object + 4); the wrapped normal allocator is at self + 4 */
static void *QlInnerMalloc(void *self, size_t size)
{
    void **inner = *(void ***)((unsigned char *)self + 4);
    return ((PFN_QlMalloc)((*(void ***)inner)[3]))(inner, 0, size);
}

static void *__fastcall Ql_Malloc(void *self, void *edx, size_t size)
{
    void *r = g_qlOrigMalloc(self, edx, size);
    if (!r && size && QL_ACCEL((unsigned char *)self - 4)) {
        InterlockedIncrement(&g_qlFallback);
        r = QlInnerMalloc(self, size);
    }
    return r;
}

static void *__fastcall Ql_MallocT(void *self, void *edx, size_t size, int type)
{
    void *r = g_qlOrigMallocT(self, edx, size, type);
    if (!r && size && QL_ACCEL((unsigned char *)self - 4)) {
        InterlockedIncrement(&g_qlFallback);
        r = QlInnerMalloc(self, size);
    }
    return r;
}

static void *__fastcall Ql_Realloc(void *self, void *edx, void *p, size_t size)
{
    void *r = g_qlOrigRealloc(self, edx, p, size);
    if (!r && size && QL_ACCEL((unsigned char *)self - 4)) {
        /* the accelerated realloc never copies either: same result, minus the NULL */
        InterlockedIncrement(&g_qlFallback);
        r = QlInnerMalloc(self, size);
    }
    return r;
}

static int QlPatchDword(void *at, DWORD value)
{
    DWORD old;
    if (!VirtualProtect(at, 4, PAGE_READWRITE, &old))
        return 0;
    *(volatile DWORD *)at = value;
    VirtualProtect(at, 4, old, &old);
    return 1;
}

/* 1 = applied, 0 = not the expected DLL/object (nothing changed), -1 = VirtualProtect failed,
 * 2 = already applied */
static int QuickLoadFixApply(HMODULE extMod, void *alloc)
{
    unsigned char *ext = (unsigned char *)extMod;
    DWORD iat, vt, *slots;
    int i;
    if (!ext || !alloc)
        return 0;
    if (g_qlObj)
        return 2;
    __try {
        IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(ext + ((IMAGE_DOS_HEADER *)ext)->e_lfanew);
        if (nt->FileHeader.TimeDateStamp != QL_STAMP)
            return 0;
        iat = (DWORD)(ULONG_PTR)(ext + QL_RVA_IAT_THR);
        vt = (DWORD)(ULONG_PTR)(ext + QL_RVA_ALLOC_VT);
        if (*(DWORD *)alloc != vt) /* the game's allocator must be this QuickLoad object */
            return 0;
        for (i = 0; i < 7; i++) { /* call dword ptr [GetCurrentThread] */
            unsigned char *s = ext + g_qlThrSites[i];
            if (s[0] != 0xFF || s[1] != 0x15 || *(DWORD *)(s + 2) != iat)
                return 0;
        }
        if (*(FARPROC *)iat != GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetCurrentThread") &&
            *(FARPROC *)iat != GetProcAddress(GetModuleHandleA("kernelbase.dll"), "GetCurrentThread"))
            return 0;
        slots = (DWORD *)vt;
        if (slots[2] != (DWORD)(ULONG_PTR)(ext + 0x3850) || slots[3] != (DWORD)(ULONG_PTR)(ext + 0x37D0) ||
            slots[4] != (DWORD)(ULONG_PTR)(ext + 0x3950))
            return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    g_qlExt = ext;
    g_qlOrigMallocT = (PFN_QlMallocT)(ULONG_PTR)slots[2];
    g_qlOrigMalloc = (PFN_QlMalloc)(ULONG_PTR)slots[3];
    g_qlOrigRealloc = (PFN_QlRealloc)(ULONG_PTR)slots[4];
    if (!QlPatchDword(&slots[2], (DWORD)(ULONG_PTR)Ql_MallocT) || !QlPatchDword(&slots[3], (DWORD)(ULONG_PTR)Ql_Malloc) ||
        !QlPatchDword(&slots[4], (DWORD)(ULONG_PTR)Ql_Realloc))
        return -1;
    g_qlObj = (unsigned char *)alloc - 4;
    if (!QlPatchDword((void *)(ULONG_PTR)iat, (DWORD)(ULONG_PTR)Ql_GetCurrentThread))
        return -1;
    return 1;
}
