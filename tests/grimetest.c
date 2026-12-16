/*
 * Runs the game's own object set-up code (ShippingPC-BmGame.exe +6f468e -> +6de990) and its sort for
 * see-through objects (+70bdb0) outside the game, with and without grime_order.h patched in.
 * The exe's bytes are mapped at 0x400000 in a suspended copy of this test; the game's entry point is
 * never run. The game objects are small stand-ins.
 * Usage: grimetest <path to ShippingPC-BmGame.exe>
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char g_lastLog[300];
static void LogLine(const char *m) { lstrcpynA(g_lastLog, m, sizeof(g_lastLog)); }
#include "../grime_order.h"

#define BASE 0x400000u
#define SIZE 0x26b3000u
static int g_fail, g_pass;
static void Check(int ok, const char *what, int a, int b)
{
    if (ok) g_pass++;
    else { g_fail++; printf("FAIL %s (%d, expected %d)\n", what, a, b); }
}

/* stand-ins */
static int g_asserts, g_drawn;
static unsigned char g_outer[0x100], g_proxy[0x100], g_scene[0x100];
static void *g_proxyVt[16];
static void __cdecl F_Assert(void) { g_asserts++; }
static void *__cdecl F_Memset(void *p, int c, size_t n) { return memset(p, c, n); }
static void *__fastcall F_Outermost(void *t, void *e) { (void)t; (void)e; return g_outer; }
static int __fastcall S_Zero(void *t, void *e) { (void)t; (void)e; return 0; }
static void __fastcall S_DrawStatic(void *t, void *e, void *pdi) { (void)t; (void)e; (void)pdi; g_drawn++; }
static void Jump(unsigned rva, void *to)
{
    unsigned char *a = (unsigned char *)(BASE + rva);
    a[0] = 0xe9;
    *(LONG *)(a + 1) = (LONG)((unsigned char *)to - (a + 5));
}

/* the game's name table */
static unsigned char g_names[64][0x60];
static unsigned char *g_table[64];
static int g_nNames;
static int Name(const char *s)
{
    int i;
    for (i = 0; i < g_nNames; i++)
        if (!strcmp((char *)g_names[i] + 0x10, s)) return i;
    strcpy((char *)g_names[g_nNames] + 0x10, s);
    *(int *)(g_names[g_nNames] + 8) = g_nNames << 1;
    g_table[g_nNames] = g_names[g_nNames];
    *(unsigned char ***)(BASE + GO_RVA_NAMES) = g_table;
    *(int *)(BASE + GO_RVA_NAMES + 4) = g_nNames + 1;
    return g_nNames++;
}
static void *Object(const char *name)
{
    unsigned char *o = calloc(1, 0x100);
    *(int *)(o + GO_OFF_NAME) = Name(name);
    return o;
}
/* mats: names separated by commas, "-" for none, "" for an empty list */
static unsigned char *Component(const char *mesh, const char *mats, int priority)
{
    unsigned char *c = calloc(1, 0x1f0);
    void **m = calloc(8, 4);
    char buf[200], *t;
    int n = 0;
    *(unsigned *)c = BASE + GO_RVA_VTABLE;
    *(int *)(c + GO_OFF_PRIORITY) = priority;
    *(void **)(c + GO_OFF_MESH) = mesh ? Object(mesh) : NULL;
    strcpy(buf, mats);
    for (t = strtok(buf, ","); t; t = strtok(NULL, ",")) m[n++] = strcmp(t, "-") ? Object(t) : NULL;
    *(void ***)(c + GO_OFF_MATERIALS) = n ? m : NULL;
    *(int *)(c + GO_OFF_MATERIALS + 4) = n;
    return c;
}

/* runs the game's own instructions: push scene, proxy, component / mov ecx,eax / call / mov edi,eax / jmp */
static unsigned g_back, g_esp0, g_esp1;
static __declspec(naked) void *__cdecl CallSite(void *info, void *component, void *proxy, void *scene)
{
    __asm {
        push ebp
        mov ebp, esp
        push ebx
        push esi
        push edi
        mov g_back, offset back
        mov eax, [ebp + 8]
        mov esi, [ebp + 12]
        mov edi, [ebp + 16]
        mov ebx, [ebp + 20]
        mov g_esp0, esp
        mov ecx, 0xaf468e
        jmp ecx
    back:
        mov g_esp1, esp
        mov esp, g_esp0
        mov eax, edi
        pop edi
        pop esi
        pop ebx
        pop ebp
        ret
    }
}
static __declspec(naked) void Return(void) { __asm { jmp g_back } }

static unsigned char *Make(unsigned char *component)
{
    unsigned char *info = malloc(0xa8), *r, before[0x1f0];
    memset(info, 0xcd, 0xa8);
    memcpy(before, component, sizeof(before));
    g_asserts = g_drawn = 0;
    r = CallSite(info, component, g_proxy, g_scene);
    Check(r == info && g_esp0 == g_esp1, "returned the object, stack in order", (int)(g_esp1 - g_esp0), 0);
    Check(g_asserts == 0 && g_drawn == 1, "no game asserts, static parts drawn once", g_asserts * 10 + g_drawn, 1);
    *(void **)(component + 0x4c) = *(void **)(before + 0x4c); /* the game links the two here */
    Check(!memcmp(before, component, sizeof(before)), "the game's own object unchanged", 0, 0);
    return info;
}
static int Prio(unsigned char *info) { return *(int *)(info + 0x28); }

typedef struct { unsigned char *info; int priority; float distance; } Sorted;
typedef void(__cdecl *PFN_Sort)(Sorted *, int);
/* Position in drawing order after the game's own sort */
static void Sort(unsigned char **infos, const float *dist, int n, unsigned char **out)
{
    Sorted s[64];
    int i;
    for (i = 0; i < n; i++) { s[i].info = infos[i]; s[i].priority = Prio(infos[i]); s[i].distance = dist[i]; }
    ((PFN_Sort)(BASE + 0x70bdb0))(s, n);
    for (i = 0; i < n; i++) out[i] = s[i].info;
}
static int Before(unsigned char **o, unsigned char *a, unsigned char *b)
{
    for (;; o++) if (*o == a) return 1; else if (*o == b) return 0;
}

static LONG CALLBACK FirstChance(EXCEPTION_POINTERS *ep)
{
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && ep->ContextRecord->Eip >= BASE && ep->ContextRecord->Eip < BASE + SIZE)
        printf("fault in game code at %08lx, address %08lx\n", ep->ContextRecord->Eip, (unsigned long)ep->ExceptionRecord->ExceptionInformation[1]);
    return EXCEPTION_CONTINUE_SEARCH;
}

static const struct { const char *mesh, *mats; int priority, expect; } g_cases[] = {
    /* as placed in the game */
    {"FX_Grime_Plane01", "FX_Grime_Plane02_m", 0, -1},
    {"FX_Grime_Plane01", "FX_Grime_Plane07_m", 0, -1},
    {"FX_Grime_Plane01", "", 0, -1},
    {"FX_Grime_Plane01", "-", 0, -1},
    {"FX_Grime_Plane01", "FX_Grime_Waterstain_Brown_INST", 0, -1},
    {"FX_Grime_FakeA02", "FX_Grime_FakeAO01_Mat", 0, -1},
    {"FX_Grime_FakeA02", "", 0, -1},
    /* the developers' own priorities stay */
    {"FX_Grime_Plane01", "FX_Grime_Plane02_m", 2, 2},
    {"FX_Grime_Plane01", "FX_Grime_Plane02_m", -1, -1},
    {"FX_Grime_Plane01", "FX_Grime_Plane02_m", -1000, -1000},
    {"FX_Grime_Plane01", "FX_Grime_Plane02_m", 300000, 300000},
    /* the same flat shape used for something else */
    {"FX_Grime_Plane01", "ow_obj_Distance_Fx_Lightbeams_m", 0, 0},
    {"FX_Grime_Plane01", "VEG_Trees_Gardens_Distance_MAT", 0, 0},
    {"FX_Grime_Plane01", "FX_Godray_IvyPlantRED_INST", 0, 0},
    {"FX_Grime_Plane01", "ORN_Symbols_Cypher_Mat", 0, 0},
    {"FX_Grime_Plane01", "FX_Grime_Plane02_m,FX_BloodSplat1_M", 0, 0},
    /* other objects */
    {"FX_GasPlane", "FX_Gas_m", 0, 0},
    {"water_Plane", "FX_Grime_Plane01_m", 0, 0},
    {"TexPropPlane", "", 200, 200},
    {"FX_Grim", "", 0, 0},
    {NULL, "FX_Grime_Plane02_m", 0, 0},
};
#define NCASES ((int)(sizeof(g_cases) / sizeof(g_cases[0])))

static void Corner(int fixed)
{
    /* the video: smoke, the sheet behind it and a light beam; the camera turns and the sheet's centre
       becomes the nearer one */
    unsigned char *smoke = Component("smoke", "", 0), *o[40], *in[40];
    unsigned char *s, *g, *b;
    float d[40];
    int i, k, n, flips = 0;
    *(void **)smoke = (void *)(BASE + 0x1abe0a8); /* not a StaticMeshComponent */
    s = Make(smoke);
    g = Make(Component("FX_Grime_Plane01", "FX_Grime_Plane02_m", 0));
    b = Make(Component("FX_Grime_Plane01", "ow_obj_Distance_Fx_Lightbeams_m", 0));
    for (n = 3; n <= 40; n += 37) /* short lists and long ones take different paths in the game's sort */
        for (k = 0; k < 2; k++) {
            in[0] = s; d[0] = 500.0f;
            in[1] = g; d[1] = k ? 450.0f : 550.0f;
            in[2] = b; d[2] = k ? 520.0f : 480.0f;
            for (i = 3; i < n; i++) {
                in[i] = Make(Component(i % 2 ? "FX_Grime_Plane01" : "FX_GasPlane", i % 2 ? "FX_Grime_Plane02_m" : "x", 0));
                d[i] = (float)((i * 7919) % 1000);
            }
            Sort(in, d, n, o);
            if (fixed) Check(Before(o, g, s), "sheet drawn before the smoke", 0, 1);
            else Check(Before(o, g, s) == !k, "original: order follows the distance", k, k);
            flips += !Before(o, g, s);
            Check(Before(o, b, s) == k, "light beam still sorted by distance", k, k);
            for (i = 1; i < n; i++) { /* within one priority still far to near */
                float a1 = 0, a2 = 0; int j;
                for (j = 0; j < n; j++) { if (in[j] == o[i - 1]) a1 = d[j]; if (in[j] == o[i]) a2 = d[j]; }
                Check(Prio(o[i - 1]) < Prio(o[i]) || (Prio(o[i - 1]) == Prio(o[i]) && a1 >= a2), "priority, then far to near", i, n);
            }
        }
    printf("  sheet drawn over the smoke in %d of 4 views\n", flips);
}

static int Child(const char *exe)
{
    unsigned char *img, *file, *c, *orig[NCASES], *info;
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
    Jump(0x2311e0, F_Assert);
    Jump(0x1637612, F_Memset);
    Jump(0x1d7350, F_Outermost);
    Jump(0x6f469e, Return); /* the end of the piece of game code that is run */
    for (i = 0; i < 16; i++) g_proxyVt[i] = (void *)S_Zero;
    g_proxyVt[2] = (void *)S_DrawStatic;
    *(void **)g_proxy = g_proxyVt;
    *(void **)(BASE + GO_RVA_VTABLE + 0x24c) = (void *)S_Zero; /* asks the object for a flag */
    *(void **)(BASE + 0x1abe0a8 + 0x24c) = (void *)S_Zero;
    Name("None");

    printf("original code:\n");
    for (i = 0; i < NCASES; i++) {
        orig[i] = Make(Component(g_cases[i].mesh, g_cases[i].mats, g_cases[i].priority));
        Check(Prio(orig[i]) == g_cases[i].priority, "original priority copied", Prio(orig[i]), g_cases[i].priority);
    }
    Corner(0);

    { /* a different exe must be left alone */
        static const unsigned at[] = {0x6de9f5, 0x7299f5, 0x5799dc, 0x557320, 0x55729a, 0x557312, 0x270b, 0x1cad02, 0x6f4690};
        LONG rel = *(LONG *)(img + GO_RVA_CALL + 1);
        for (i = 0; i < (int)(sizeof(at) / sizeof(at[0])); i++) {
            img[at[i]] ^= 1;
            r = GrimeOrderApply(img);
            Check(r == 0 && *(LONG *)(img + GO_RVA_CALL + 1) == rel, "unknown build refused", r, 0);
            img[at[i]] ^= 1;
        }
    }
    r = GrimeOrderApply(img);
    Check(r == 1, "patch applied", r, 1);
    if (r != 1) return 1;

    printf("with the fix:\n");
    for (i = 0; i < NCASES; i++) {
        c = Component(g_cases[i].mesh, g_cases[i].mats, g_cases[i].priority);
        info = Make(c);
        Check(Prio(info) == g_cases[i].expect, g_cases[i].mats, Prio(info), g_cases[i].expect);
        /* nothing else in the record changes (pointers to the stand-ins aside) */
        *(int *)(info + 0x28) = *(int *)(orig[i] + 0x28);
        *(void **)(info + 8) = *(void **)(orig[i] + 8);
        Check(!memcmp(info, orig[i], 0xa8), "rest of the record identical", i, i);
        /* the same object set up again (the game does this when it moves) */
        Check(Prio(Make(c)) == g_cases[i].expect, "same result the second time", i, i);
    }
    Corner(1);
    printf("  %s\n", g_lastLog);

    /* damaged or unusual data: no crash, no change */
    c = Component("FX_Grime_Plane01", "FX_Grime_Plane02_m", 0); *(int *)(*(unsigned char **)(c + GO_OFF_MESH) + GO_OFF_NAME) = 99999;
    Check(Prio(Make(c)) == 0, "name index past the table", 1, 0);
    c = Component("FX_Grime_Plane01", "FX_Grime_Plane02_m", 0); *(int *)(*(unsigned char **)(c + GO_OFF_MESH) + GO_OFF_NAME) = -1;
    Check(Prio(Make(c)) == 0, "negative name index", 1, 0);
    c = Component("FX_Grime_Plane01", "FX_Grime_Plane02_m", 0); *(void **)(c + GO_OFF_MATERIALS) = (void *)8;
    Check(Prio(Make(c)) == 0, "bad material list", 1, 0);
    c = Component("FX_Grime_Plane01", "FX_Grime_Plane02_m", 0); *(void **)(c + GO_OFF_MESH) = (void *)16;
    Check(Prio(Make(c)) == 0, "bad mesh pointer", 1, 0);
    c = Component("FX_Grime_Plane01", "FX_Grime_Plane02_m", 0); *(unsigned *)c = BASE + 0x1abf840; *(void **)(BASE + 0x1abf840 + 0x24c) = (void *)S_Zero;
    Check(Prio(Make(c)) == 0, "other kinds of mesh component left alone", 1, 0);

    { /* cost */
        LARGE_INTEGER q0, q1, qf;
        c = Component("FX_Grime_Plane01", "FX_Grime_Plane02_m", 0);
        QueryPerformanceFrequency(&qf); QueryPerformanceCounter(&q0);
        for (i = r = 0; i < 1000000; i++) r += IsPlainGrimeSheet(c);
        QueryPerformanceCounter(&q1);
        Check(r == 1000000, "recognised every time", r, 1000000);
        printf("  cost: %.0f ns per object, only when it is set up\n", (double)(q1.QuadPart - q0.QuadPart) * 1000.0 / (double)qf.QuadPart);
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
