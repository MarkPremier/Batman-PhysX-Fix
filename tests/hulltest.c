/* Compare PhysXCore 2.8.1's own hull projection (brute path) against the SSE replacement. */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <float.h>
#include <math.h>
#include "hull_sse.h"

typedef void(__fastcall *PFN_Proj)(void *obj, void *edx, const float *axis, const float *M, int unused, float *mn,
                                   float *mx);

#define NCASE 200000
static float g_res[NCASE][2];

typedef struct {
    unsigned pad0, pad1, n;
    float *verts;
} Hull;
typedef struct {
    char pad[0x28];
    Hull **pp;
    int hillData; /* +2Ch: 0 forces the brute path */
} Shape;
typedef struct {
    void *vt;
    Shape *s;
} Obj;

static unsigned g_rng = 12345;
static unsigned Rnd(void)
{
    g_rng = g_rng * 1664525u + 1013904223u;
    return g_rng >> 8;
}
static float Rf(float lo, float hi)
{
    return lo + (hi - lo) * (float)(Rnd() & 0xFFFF) / 65535.0f;
}

static float g_verts[64 * 3 + 16];
static float g_M[12], g_a[3];
static Hull g_hull;
static Hull *g_hp = &g_hull;
static Shape g_shape;
static Obj g_obj;

static void MakeCase(int c)
{
    unsigned i;
    g_rng = 0x9E3779B9u * (unsigned)(c + 1);
    g_hull.n = c % 41; /* 0..40 vertices (>= 32 also goes brute when hillData == 0) */
    for (i = 0; i < g_hull.n * 3; i++)
        g_verts[i] = Rf(-50.0f, 50.0f);
    for (i = 0; i < 12; i++)
        g_M[i] = Rf(-2.0f, 2.0f);
    for (i = 0; i < 3; i++)
        g_a[i] = Rf(-1.0f, 1.0f);
    if (c % 97 == 5 && g_hull.n) { /* NaN vertex */
        unsigned k = Rnd() % g_hull.n;
        g_verts[k * 3 + (Rnd() % 3)] = (float)NAN;
    }
    if (c % 89 == 7 && g_hull.n > 3) { /* duplicate vertices / ties */
        memcpy(g_verts + 3, g_verts, 12);
        memcpy(g_verts + 6, g_verts, 12);
    }
    if (c % 83 == 3 && g_hull.n) { /* infinities */
        g_verts[(Rnd() % g_hull.n) * 3] = (c & 1) ? INFINITY : -INFINITY;
    }
}

static int Same(float a, float b)
{
    return !memcmp(&a, &b, 4) || (a != a && b != b);
}

static double RunAll(PFN_Proj f, int store, int *mism, double *maxRel, int pc24)
{
    LARGE_INTEGER t0, t1, fq;
    int c;
    double tot = 0;
    unsigned cw;
    _controlfp_s(&cw, pc24 ? _PC_24 : _PC_53, _MCW_PC);
    for (c = 0; c < NCASE; c++) {
        float mn = 0, mx = 0;
        MakeCase(c);
        QueryPerformanceCounter(&t0);
        f(&g_obj, 0, g_a, g_M, 0, &mn, &mx);
        QueryPerformanceCounter(&t1);
        tot += (double)(t1.QuadPart - t0.QuadPart);
        if (store) {
            g_res[c][0] = mn;
            g_res[c][1] = mx;
        } else {
            int k;
            float r[2] = {mn, mx};
            for (k = 0; k < 2; k++) {
                if (!Same(r[k], g_res[c][k])) {
                    double d = fabs((double)r[k] - g_res[c][k]), s = fabs((double)g_res[c][k]) + 1.0;
                    if (d / s > *maxRel || d != d)
                        *maxRel = d != d ? 1e30 : d / s;
                    if (pc24 && ++*mism <= 5)
                        printf("  case %d (n=%u) %s: original %.9g, SSE %.9g\n", c, g_hull.n, k ? "max" : "min",
                               g_res[c][k], r[k]);
                    else if (!pc24)
                        ++*mism;
                }
            }
        }
    }
    _controlfp_s(&cw, _PC_53, _MCW_PC);
    QueryPerformanceFrequency(&fq);
    return tot / (double)fq.QuadPart;
}

/* timing on typical debris hulls (8..31 verts), many calls */
static double Bench(PFN_Proj f)
{
    LARGE_INTEGER t0, t1, fq;
    int c, rep;
    volatile float sink = 0;
    QueryPerformanceFrequency(&fq);
    QueryPerformanceCounter(&t0);
    for (rep = 0; rep < 200; rep++)
        for (c = 8; c < 32; c++) {
            float mn, mx;
            g_hull.n = (unsigned)c;
            f(&g_obj, 0, g_a, g_M, 0, &mn, &mx);
            sink += mn + mx;
            g_a[0] += 1e-6f;
        }
    QueryPerformanceCounter(&t1);
    return (double)(t1.QuadPart - t0.QuadPart) * 1e9 / (double)fq.QuadPart / (200.0 * 24.0);
}

int main(void)
{
    HMODULE core = LoadLibraryA("C:\\Program Files (x86)\\NVIDIA Corporation\\PhysX\\Engine\\v2.8.1\\PhysXCore.dll");
    PFN_Proj f;
    int mism = 0, i, r;
    double maxRel = 0, tOrig, tNew, bOrig, bNew;
    if (!core) {
        printf("LoadLibrary failed %lu\n", GetLastError());
        return 1;
    }
    printf("PhysXCore at %p\n", (void *)core);
    f = (PFN_Proj)((unsigned char *)core + 0x2068A0);
    g_hull.verts = g_verts;
    g_shape.pp = &g_hp;
    g_shape.hillData = 0;
    g_obj.s = &g_shape;

    /* 1. original, x87 in 24-bit precision (Direct3D default) */
    RunAll(f, 1, &mism, &maxRel, 1);
    for (i = 0; i < 20; i++) bOrig = Bench(f);
    bOrig = Bench(f);
    for (i = 0; i < 5; i++) { double b = Bench(f); if (b < bOrig) bOrig = b; }

    r = HullFixApply((unsigned char *)core);
    printf("HullFixApply -> %d\n", r);
    if (r != 1)
        return 1;
    {
        unsigned char *p = (unsigned char *)core + 0x206A64;
        printf("patched bytes: %02x %02x %02x %02x %02x %02x\n", p[0], p[1], p[2], p[3], p[4], p[5]);
    }
    mism = 0;
    RunAll(f, 0, &mism, &maxRel, 1);
    printf("PC24: %d cases, %d values differ (max rel diff %.3g)\n", NCASE, mism, maxRel);
    for (i = 0; i < 5; i++) { double b = Bench(f); if (!i || b < bNew) bNew = b; }

    /* 2. 53-bit precision: re-run the original? It's patched now, so reload a second copy is not possible;
          instead compare SSE against the PC24 original results with a tolerance. */
    {
        int m53 = 0;
        double rel53 = 0;
        RunAll(f, 0, &m53, &rel53, 0);
        printf("(SSE does not depend on x87 precision: re-run gives %d differences vs PC24 original)\n", m53);
    }
    printf("time per call, 8..31 verts: original %.1f ns, SSE %.1f ns (%.2fx)\n", bOrig, bNew, bOrig / bNew);
    (void)tOrig; (void)tNew;
    return mism ? 2 : 0;
}
