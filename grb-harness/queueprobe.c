/* Probe for the replacement RRB.dll: register the hidden PhysX 2.8.1 event queue on a real
 * 2.8.1 scene (NpScene slot 165, as RRB.dll does), create/release a few actors and shapes,
 * step, and dump the 64-byte records so the bridge's interop decoder is written against real
 * data. NpScene slots: 165 registerEventQueue() -> handle {queue*, NpScene*}, 166
 * clearQueue(queue*), 167 unregisterEventQueue(handle). queue = vector {begin, end, ...}.
 * usage: queueprobe */
#include <windows.h>
#include <psapi.h>
#include <stdio.h>
#pragma comment(lib, "psapi.lib")
#define main grb_main
#include "grbtest.c"
#undef main

#define LOADER_281 "C:\\Program Files (x86)\\NVIDIA Corporation\\PhysX\\Common\\PhysXLoader.dll"
typedef void *(__cdecl *PFN_NxCreate)(DWORD ver, void *alloc, void *out, const DWORD *desc, DWORD *err);
static void __fastcall Q_report(void *t, void *e, int code, const char *msg, const char *file, int line) { printf("  [2.8.1 report %d] %s\n", code, msg); }
static int __fastcall Q_assert(void *t, void *e, const char *msg, const char *file, int line) { printf("  [2.8.1 ASSERT] %s\n", msg); return 1; }
static void __fastcall Q_print(void *t, void *e, const char *msg) { }
static void *g_qOutVt[3] = { Q_report, Q_assert, Q_print };
static struct { void **vt; } g_qOut = { g_qOutVt };

static void Actor281(ActorDesc *a, ShapeDesc **shapes, int n, BodyDesc *body, float x, float y, float z)
{
    ActorDefault(a, shapes, n, body, x, y, z);
    P(a, 0x58) = shapes; P(a, 0x5C) = shapes + n; P(a, 0x60) = shapes + n; P(a, 0x64) = NULL;
}

static void Hex(const char *tag, const void *p, int n)
{
    const DWORD *d = (const DWORD *)p; int i;
    printf("    %s %p:", tag, p);
    for (i = 0; i < n / 4; i++) { if (i && i % 8 == 0) printf("\n%*s", (int)strlen(tag) + 16, ""); printf(" %08lX", d[i]); }
    printf("\n");
}
static int Readable(const void *p, int n)
{
    MEMORY_BASIC_INFORMATION mb;
    if (!p || !VirtualQuery(p, &mb, sizeof mb) || mb.State != MEM_COMMIT || (mb.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return 0;
    return (const BYTE *)p + n <= (const BYTE *)mb.BaseAddress + mb.RegionSize;
}

static void **g_handle;
static void Dump(void *scene, const char *when)
{
    DWORD **q = (DWORD **)g_handle[0];   /* vector {begin, end, cap} */
    BYTE *b = (BYTE *)q[0], *e = (BYTE *)q[1], *r;
    printf("== queue after %s: %d records\n", when, (int)((e - b) / 64));
    for (r = b; r < e; r += 64) {
        DWORD type = *(DWORD *)r;
        printf("  type 0x%02lX  src %08lX  +8 %08lX +C %08lX +10 %08lX +14 %08lX\n", type, *(DWORD *)(r + 4),
               *(DWORD *)(r + 8), *(DWORD *)(r + 12), *(DWORD *)(r + 16), *(DWORD *)(r + 20));
        if (type == 0x01) {
            BYTE *pl = *(BYTE **)(r + 8); BYTE **sb, **se; int k;
            Hex("actor-desc copy", pl, 0x74);
            sb = *(BYTE ***)(pl + 0x58); se = *(BYTE ***)(pl + 0x5C);
            for (k = 0; sb && sb + k < se && k < 4; k++) Hex("  shape desc", sb[k], 0x80);
            if (Readable(*(void **)(pl + 0x30), 0x88)) Hex("  body desc", *(void **)(pl + 0x30), 0x88);
        }
        if (type == 0x35) {
            DWORD *v = *(DWORD **)(r + 8);
            if (Readable(v, 12)) {
                BYTE *vb = (BYTE *)v[0], *ve = (BYTE *)v[1];
                printf("    0x35 vector %p: %d entries of 56 bytes\n", (void *)v, vb ? (int)((ve - vb) / 56) : -1);
                if (vb && vb < ve) Hex("  first entry", vb, 56);
            } else Hex("  +8 raw", r + 8, 32);
        }
        if (type == 0x47) { Hex("  rec", r, 64); if (Readable(*(void **)(r + 12), 0x80)) Hex("  shape desc", *(void **)(r + 12), 0x80); }
        if (type == 0x02 || type == 0x48) Hex("  rec", r, 64);
    }
    ((void (__fastcall *)(void *, void *, void *))VT(scene, 166))(scene, 0, g_handle[0]);
    printf("  (cleared: %d records left)\n", (int)((((BYTE **)g_handle[0])[1] - ((BYTE **)g_handle[0])[0]) / 64));
}

int main(void)
{
    HMODULE loader = LoadLibraryExA(LOADER_281, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    PFN_NxCreate create = loader ? (PFN_NxCreate)GetProcAddress(loader, "NxCreatePhysicsSDK") : NULL;
    DWORD desc[16] = { 0x10000, 0x100, 0x800, 0, 0x80000000, 0x80, 0xFFFFFFFF };
    DWORD err = 0xFFFFFFFF;
    BYTE cd[0x100];
    void *sdk, *scene, *ground, *ball, *box, *box2, *shape;
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!create) { printf("no system PhysXLoader\n"); return 2; }
    sdk = create(0x02080100, NULL, &g_qOut, desc, &err);
    printf("2.8.1 SDK %p (error %lu)\n", sdk, err);
    if (!sdk) return 2;
    memset(cd, 0, sizeof cd);
    F(cd, 0x04) = -9.81f; F(cd, 0x2C) = 1.0f / 60.0f; U(cd, 0x30) = 2; U(cd, 0x4C) = 0x44;
    U(cd, 0x80) = 5; U(cd, 0x84) = 4; U(cd, 0x8C) = 100;
    scene = ((PFN_CreateActor)VT(sdk, 4))(sdk, 0, cd);
    printf("scene %p, vtable slot 165 = core+%lX\n", scene, (DWORD)((BYTE *)VT(scene, 165) - (BYTE *)GetModuleHandleA("PhysXCore.dll")));
    g_handle = ((void **(__fastcall *)(void *, void *))VT(scene, 165))(scene, 0);
    printf("registerEventQueue -> handle %p {queue %p, scene %p}\n", (void *)g_handle, g_handle[0], g_handle[1]);
    {   /* static ground box 50 x 0.5 x 50 at y -0.5 */
        ShapeDesc s; ShapeDesc *l[1] = { &s }; ActorDesc a;
        ShapeBase(&s, 2); F(&s, 0x6C) = 50; F(&s, 0x70) = 0.5f; F(&s, 0x74) = 50;
        Actor281(&a, l, 1, NULL, 0, -0.5f, 0);
        ground = ((PFN_CreateActor)VT(scene, 7))(scene, 0, &a);
    }
    {   /* static sphere r 1 at (5, 1, 0) */
        ShapeDesc s; ShapeDesc *l[1] = { &s }; ActorDesc a;
        ShapeBase(&s, 1); F(&s, 0x6C) = 1.0f;
        Actor281(&a, l, 1, NULL, 5, 1, 0);
        ball = ((PFN_CreateActor)VT(scene, 7))(scene, 0, &a);
    }
    {   /* dynamic box at (0, 2, 0), moving +x at 1 m/s */
        ShapeDesc s; ShapeDesc *l[1] = { &s }; ActorDesc a; BodyDesc b;
        ShapeBase(&s, 2); F(&s, 0x6C) = F(&s, 0x70) = F(&s, 0x74) = 0.5f;
        BodyDefault(&b, 1, 0.5f, 0.5f, 0.5f); F(&b, 0x40) = 1;
        Actor281(&a, l, 1, &b, 0, 2, 0);
        box = ((PFN_CreateActor)VT(scene, 7))(scene, 0, &a);
        Actor281(&a, l, 1, &b, 0, 4, 3);
        box2 = ((PFN_CreateActor)VT(scene, 7))(scene, 0, &a);
    }
    printf("actors: ground %p ball %p box %p box2 %p\n", ground, ball, box, box2);
    Dump(scene, "creating 4 actors");
    ((PFN_Simulate)VT(scene, 140))(scene, 0, 1.0f / 60.0f);
    ((PFN_Fetch)VT(scene, 142))(scene, 0, 0xFFFFFFFF, 1, NULL);
    Dump(scene, "one simulate + fetchResults");
    {   /* add a capsule shape to the box (NxActor slot 17 createShape), then release box2 */
        ShapeDesc s;
        ShapeBase(&s, 3); F(&s, 0x6C) = 0.2f; F(&s, 0x70) = 1.0f; F(&s, 0x74 - 0x74 + 0x50 + 0x00) = F(&s, 0x50);
        shape = ((void *(__fastcall *)(void *, void *, const void *))VT(box, 17))(box, 0, &s);
        printf("createShape(capsule) -> %p\n", shape);
        ((void (__fastcall *)(void *, void *, void *))VT(scene, 8))(scene, 0, box2);
    }
    Dump(scene, "createShape + releaseActor");
    ((void (__fastcall *)(void *, void *, void *))VT(scene, 167))(scene, 0, g_handle);
    printf("unregistered; done\n");
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}
