/*
 * Runs the game's own particle-effect setup code (ShippingPC-BmGame.exe +a11450 -> +a0a0a0) outside
 * the game, with particle_limits.h patched in, and measures every buffer it asks for.
 * The exe's bytes are mapped at 0x400000 in a suspended copy of this test; the game's entry point is
 * never run. Its allocator, scene lookup and PhysX scene are small stand-ins below.
 * Usage: limittest <path to ShippingPC-BmGame.exe>
 */
#include <windows.h>
#include <float.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char g_lastLog[300];
static void LogLine(const char *m) { lstrcpynA(g_lastLog, m, sizeof(g_lastLog)); }
#include "../particle_limits.h"

#define BASE 0x400000u
#define SIZE 0x26b3000u
static int g_fail, g_pass;
static void Check(int ok, const char *what, int a, int b)
{
    if (ok) g_pass++;
    else { g_fail++; printf("FAIL %s (%d, expected %d)\n", what, a, b); }
}

/* stand-ins */
static unsigned g_alloc[64];
static int g_nAlloc, g_asserts, g_descMax, g_fluids;
static void *__cdecl F_Malloc(unsigned n, unsigned align)
{
    /* each buffer ends right before an inaccessible page, so writing past it faults */
    unsigned pages = (n + 0xfff) & ~0xfffu;
    char *p = VirtualAlloc(NULL, pages + 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    DWORD old;
    VirtualProtect(p + pages, 0x1000, PAGE_NOACCESS, &old);
    memset(p, 0xcd, pages);
    if (g_nAlloc < 64) g_alloc[g_nAlloc++] = n;
    (void)align;
    return p + pages - ((n + 3) & ~3u);
}
static void __cdecl F_Assert(void) { g_asserts++; }
static void *__cdecl F_Memset(void *p, int c, size_t n) { return memset(p, c, n); }
static void __cdecl F_Free(void *p) { (void)p; }
static char __fastcall S_True(void *t, void *e) { (void)t; (void)e; return 1; }
static int g_fakeFluid;
static void *__fastcall S_CreateFluid(void *t, void *e, const unsigned char *d) { (void)t; (void)e; g_descMax = *(const int *)(d + 0x40); g_fluids++; return &g_fakeFluid; }
static unsigned __fastcall S_Zero(void *t, void *e) { (void)t; (void)e; return 0; }
static float __fastcall S_Param(void *t, void *e, int p) { (void)t; (void)e; return p == 0x4e ? 925.0f : 0.0f; }
static void *g_sceneVt[256], *g_objVt[64], *g_sdkVt[64];
static void *g_scene = g_sceneVt, *g_obj = g_objVt, *g_sdk = g_sdkVt;
static unsigned char g_ini[0x600];
static void *__fastcall F_RetObj(void *t, void *e) { (void)t; (void)e; return &g_obj; }
static void *__fastcall F_RetScene(void *t, void *e) { (void)t; (void)e; return &g_scene; }
static void *__fastcall F_Ini(void *t, void *e, int x) { (void)t; (void)e; (void)x; return g_ini; }
static void Jump(unsigned rva, void *to)
{
    unsigned char *a = (unsigned char *)(BASE + rva);
    a[0] = 0xe9;
    *(LONG *)(a + 1) = (LONG)((unsigned char *)to - (a + 5));
}

static int __stdcall Faulted(EXCEPTION_POINTERS *ep)
{
    printf("exception %08lx at %p, address %08lx\n", ep->ExceptionRecord->ExceptionCode, ep->ExceptionRecord->ExceptionAddress,
           (unsigned long)(ep->ExceptionRecord->NumberParameters > 1 ? ep->ExceptionRecord->ExceptionInformation[1] : 0));
    return EXCEPTION_EXECUTE_HANDLER;
}

typedef void *(__fastcall *PFN_Create)(void *cfg, void *edx);

static void Create(const unsigned char *defaults, int max, float rest, float coll, int expect, int times)
{
    static const unsigned mul[] = {36, 8, 12, 4, 4, 0 /* packets */, 0 /* packets */, 16, 2, 12, 8};
    unsigned char cfg[0x100];
    char what[120];
    int t, i;
    memcpy(cfg, defaults, sizeof(cfg));
    *(int *)(cfg + PL_OFF_MAX) = max;
    *(float *)(cfg + PL_OFF_REST) = rest;
    *(float *)(cfg + PL_OFF_COLLISION) = coll;
    for (t = 0; t < times; t++) {
        *(void **)(cfg + 0x84) = NULL; /* no system yet: the game clears this when one is destroyed */
        g_nAlloc = g_asserts = g_descMax = g_fluids = 0;
        __try {
            ((PFN_Create)(BASE + 0xa11450))(cfg, NULL);
        } __except (Faulted(GetExceptionInformation())) {
            Check(0, "ran without a fault", max, t);
            return;
        }
        sprintf(what, "%d/%g/%g run %d", max, rest, coll, t + 1);
        Check(g_fluids == 1 && g_asserts == 0, "one fluid created, no game asserts", g_fluids * 100 + g_asserts, 100);
        Check(g_descMax == expect, what, g_descMax, expect);
        Check(g_nAlloc >= 12 && g_alloc[0] == 0x8c, "allocation order", g_nAlloc, 12);
        for (i = 0; i < 11; i++)
            if (mul[i]) {
                sprintf(what, "%d/%g/%g buffer %d", max, rest, coll, i);
                Check(g_alloc[i + 1] == (unsigned)expect * mul[i], what, (int)g_alloc[i + 1], expect * (int)mul[i]);
            }
    }
}

static LONG CALLBACK FirstChance(EXCEPTION_POINTERS *ep)
{
    unsigned *sp = (unsigned *)ep->ContextRecord->Esp;
    int i, n = 0;
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    printf("fault at %08lx, address %08lx; game code on the stack:", ep->ContextRecord->Eip, (unsigned long)ep->ExceptionRecord->ExceptionInformation[1]);
    for (i = 0; i < 400 && n < 8; i++)
        if (sp[i] > BASE + 0x1000 && sp[i] < BASE + 0x1a28000) { printf(" %08x", sp[i]); n++; }
    printf("\n");
    return EXCEPTION_CONTINUE_SEARCH;
}

static int Child(const char *exe)
{
    unsigned char *img, *file, cfg[0x100];
    IMAGE_NT_HEADERS32 *nt;
    IMAGE_SECTION_HEADER *s;
    FILE *f = fopen(exe, "rb");
    long n;
    int i, r;
    setvbuf(stdout, NULL, _IONBF, 0);
    AddVectoredExceptionHandler(1, FirstChance);
    img = VirtualAlloc((void *)BASE, SIZE, MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!f || img != (void *)BASE) { printf("setup failed (file %p, image %p)\n", (void *)f, img); return 3; }
    fseek(f, 0, SEEK_END); n = ftell(f); rewind(f);
    file = malloc(n);
    if (fread(file, 1, n, f) != (size_t)n) return 3;
    fclose(f);
    nt = (IMAGE_NT_HEADERS32 *)(file + ((IMAGE_DOS_HEADER *)file)->e_lfanew);
    memcpy(img, file, nt->OptionalHeader.SizeOfHeaders);
    for (i = 0, s = IMAGE_FIRST_SECTION(nt); i < nt->FileHeader.NumberOfSections; i++, s++)
        memcpy(img + s->VirtualAddress, file + s->PointerToRawData, min(s->SizeOfRawData, s->Misc.VirtualSize));
    free(file);
    Jump(0x13df40, F_Malloc);
    Jump(0x2311e0, F_Assert);
    Jump(0x1637612, F_Memset);
    Jump(0xa00700, F_RetObj);   /* effect -> game physics scene */
    Jump(0x5eef90, F_RetScene); /* -> PhysX scene */
    Jump(0x5ef050, F_RetObj);   /* -> compartment */
    Jump(0x5c6b40, F_Ini);
    Jump(0x5d78a0, S_Zero);     /* "hardware PhysX present?" reads the game's SDK state; only sets a flag */
    *(void **)0x1e2952c = (void *)_fpclass;
    *(void **)0x1e294e4 = (void *)F_Free;
    *(void **)0x26b63dc = &g_sdk;
    *(void **)0x26b62b8 = g_ini;
    for (i = 0; i < 256; i++) g_sceneVt[i] = (void *)S_Zero;
    for (i = 0; i < 64; i++) g_objVt[i] = g_sdkVt[i] = (void *)S_Zero;
    g_sceneVt[0x22c / 4] = (void *)S_True;
    g_sceneVt[0x1f8 / 4] = (void *)S_CreateFluid;
    g_sdkVt[3] = (void *)S_Param;

    /* the PhysXParticleSystem defaults from Engine.u */
    memset(cfg, 0, sizeof(cfg));
    *(float *)(cfg + 0x38) = 0.5f; *(float *)(cfg + 0x3c) = 0.5f; *(float *)(cfg + 0x40) = 0.05f; *(float *)(cfg + 0x44) = 0.5f;
    cfg[0x48] = 3; *(float *)(cfg + 0x4c) = 64.0f; cfg[0x60] = 2; cfg[0x61] = 2;
    *(float *)(cfg + 0x68) = 1000.0f; *(float *)(cfg + 0x6c) = 2.0f; *(float *)(cfg + 0x70) = 20.0f; *(float *)(cfg + 0x74) = 6.0f;
    *(float *)(cfg + 0x78) = 0.2f;

    printf("original code:\n");
    for (i = 0; i < 6; i++)
        Create(cfg, g_plRules[i].oldMax, g_plRules[i].rest, g_plRules[i].collision, g_plRules[i].oldMax, 1);
    Create(cfg, 32767, 64.0f, 10.0f, 32767, 1);
    printf("  %d ok, %d failed\n", g_pass, g_fail);

    { /* a different exe must be left alone */
        unsigned char *b = img + 0xa0a1d5, k = *b;
        LONG rel = *(LONG *)(img + PL_RVA_CALL + 1);
        *b ^= 1;
        r = ParticleLimitApply(img);
        Check(r == 0 && *(LONG *)(img + PL_RVA_CALL + 1) == rel, "unknown build refused", r, 0);
        *b = k;
    }
    r = ParticleLimitApply(img);
    Check(r == 1, "patch applied", r, 1);
    if (r != 1) return 1;

    printf("with the new limits (each effect created three times):\n");
    for (i = 0; i < 6; i++) {
        int j;
        Create(cfg, g_plRules[i].oldMax, g_plRules[i].rest, g_plRules[i].collision, g_plRules[i].newMax, 3);
        printf("  %s\n", g_lastLog);
        for (j = 0; j < 6; j++) /* a raised effect must not match any rule */
            Check(!(g_plRules[i].newMax == g_plRules[j].oldMax && g_plRules[i].rest == g_plRules[j].rest &&
                    g_plRules[i].collision == g_plRules[j].collision), "raised value matches a rule", i, j);
    }
    { /* others stay as they are: sparks, paper, Max_B6 steam, fog, default */
        static const struct { int m; float r, c; } o[] = {{1000, 64, 10}, {3000, 10, 2}, {3000, 15, 40}, {3000, 12, 15}, {2000, 13, 35},
                                                          {8000, 25, 45}, {10000, 25, 20}, {32767, 64, 10}, {70, 40, 10}};
        LONG before = g_plRaised;
        for (i = 0; i < (int)(sizeof(o) / sizeof(o[0])); i++)
            Create(cfg, o[i].m, o[i].r, o[i].c, o[i].m, 2);
        Check(g_plRaised == before, "other effects untouched", g_plRaised, before);
        Check(g_plRaised == 6, "raised once per effect", g_plRaised, 6);
    }
    printf("%d checks passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}

int main(int argc, char **argv)
{
    STARTUPINFOA si = {sizeof(si)};
    PROCESS_INFORMATION pi;
    char self[MAX_PATH], cmd[2 * MAX_PATH + 40];
    DWORD code = 3;
    if (argc == 3 && !strcmp(argv[1], "child"))
        return Child(argv[2]);
    if (argc != 2) return 2;
    GetModuleFileNameA(NULL, self, MAX_PATH);
    sprintf(cmd, "\"%s\" child \"%s\"", self, argv[1]);
    if (!CreateProcessA(self, cmd, NULL, NULL, TRUE, CREATE_SUSPENDED, NULL, NULL, &si, &pi)) return 3;
    /* keep the game's fixed address free before the child's heaps are made */
    if (!VirtualAllocEx(pi.hProcess, (void *)BASE, SIZE, MEM_RESERVE, PAGE_EXECUTE_READWRITE)) {
        printf("could not reserve the exe's address range (%lu)\n", GetLastError());
        TerminateProcess(pi.hProcess, 3);
        return 3;
    }
    ResumeThread(pi.hThread);
    WaitForSingleObject(pi.hProcess, 60000);
    GetExitCodeProcess(pi.hProcess, &code);
    if (code == STILL_ACTIVE) { TerminateProcess(pi.hProcess, 3); code = 4; }
    printf("exit code %lu\n", code);
    return (int)code;
}
