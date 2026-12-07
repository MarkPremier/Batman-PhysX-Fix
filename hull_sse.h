/*
 * v0.9: SSE replacement for PhysX 2.8.1's small-hull projection loop.
 *
 * PhysXCore.dll+2068a0 projects a convex hull onto an axis (min/max of dot(vertex, axis)),
 * the innermost step of convex-vs-convex collision tests. Hulls with fewer than 32
 * vertices (all the debris chunks) use a brute-force x87 loop with two fnstsw branches per
 * vertex; in the Scarecrow 2 pile-up that loop alone was 18% of all PhysX CPU time.
 *
 * This file replaces that path (RVA 206a64..206b2e) with an SSE loop that does 4 vertices
 * per iteration. The arithmetic is done in the same order with the same float operations,
 * so the results are bit-identical to the original whenever the x87 unit runs in 24-bit
 * precision (Direct3D's default); otherwise they differ by at most rounding (~1e-7).
 * NaN dot products are ignored exactly like the original (min/max keep their old value).
 *
 * Shared by physxloader_proxy.c and the unit test, so it must not depend on the proxy.
 */
#include <xmmintrin.h>

#define HULL_RVA_BRUTE  0x206A64 /* brute-force path entry (jb/je from 2068bc/2068c5 only) */
#define HULL_RVA_FLTMIN 0x2F0610 /* -FLT_MAX, the initial max */
#define HULL_RVA_FLTMAX 0x2F0614 /* +FLT_MAX, the initial min */
#define HULL_BRUTE_LEN  203 /* through its ret 14h */

/* M = 3x3 rotation (row-major, M0..M8) followed by a translation-like row M9..M11;
 * a = the axis. Writes min/max of dot(v_i, R*a) + dot(M9..11, a). */
static void __cdecl ProjectHullSSE(const float *v, unsigned n, const float *M, const float *a, float *outMin,
                                   float *outMax)
{
    /* same grouping as the original: (M1*a1 + a0*M0) + M2*a2, etc. */
    float L0 = (M[1] * a[1] + a[0] * M[0]) + M[2] * a[2];
    float L1 = (M[4] * a[1] + a[0] * M[3]) + M[5] * a[2];
    float L2 = (M[7] * a[1] + a[0] * M[6]) + M[8] * a[2];
    float t, mnS, mxS;
    __m128 l0 = _mm_set1_ps(L0), l1 = _mm_set1_ps(L1), l2 = _mm_set1_ps(L2);
    __m128 mn = _mm_set1_ps(3.402823466e+38f), mx = _mm_set1_ps(-3.402823466e+38f);
    unsigned i = 0;
    for (; i + 4 <= n; i += 4, v += 12) {
        /* x0 y0 z0 x1 | y1 z1 x2 y2 | z2 x3 y3 z3 -> X, Y, Z */
        __m128 p = _mm_loadu_ps(v), q = _mm_loadu_ps(v + 4), r = _mm_loadu_ps(v + 8);
        __m128 u = _mm_shuffle_ps(q, r, _MM_SHUFFLE(1, 0, 2, 2));       /* q2 q2 r0 r1 */
        __m128 X = _mm_shuffle_ps(p, u, _MM_SHUFFLE(3, 0, 3, 0));       /* p0 p3 q2 r1 */
        __m128 Y = _mm_shuffle_ps(_mm_shuffle_ps(p, q, _MM_SHUFFLE(0, 0, 1, 1)),
                                  _mm_shuffle_ps(q, r, _MM_SHUFFLE(2, 2, 3, 3)),
                                  _MM_SHUFFLE(2, 0, 2, 0));             /* p1 q0 q3 r2 */
        __m128 Z = _mm_shuffle_ps(_mm_shuffle_ps(p, q, _MM_SHUFFLE(1, 1, 2, 2)),
                                  _mm_shuffle_ps(r, r, _MM_SHUFFLE(3, 3, 0, 0)),
                                  _MM_SHUFFLE(2, 0, 2, 0));             /* p2 q1 r0 r3 */
        /* d = (v1*L1 + v0*L0) + v2*L2, as in the original */
        __m128 d = _mm_add_ps(_mm_add_ps(_mm_mul_ps(Y, l1), _mm_mul_ps(X, l0)), _mm_mul_ps(Z, l2));
        /* minps/maxps return the 2nd operand for NaN and for ties: NaN ignored, ties keep the old value */
        mn = _mm_min_ps(d, mn);
        mx = _mm_max_ps(d, mx);
    }
    mn = _mm_min_ps(mn, _mm_shuffle_ps(mn, mn, _MM_SHUFFLE(1, 0, 3, 2)));
    mn = _mm_min_ss(mn, _mm_shuffle_ps(mn, mn, _MM_SHUFFLE(2, 3, 0, 1)));
    mx = _mm_max_ps(mx, _mm_shuffle_ps(mx, mx, _MM_SHUFFLE(1, 0, 3, 2)));
    mx = _mm_max_ss(mx, _mm_shuffle_ps(mx, mx, _MM_SHUFFLE(2, 3, 0, 1)));
    for (; i < n; i++, v += 3) {
        __m128 d = _mm_add_ss(_mm_add_ss(_mm_mul_ss(_mm_load_ss(v + 1), l1), _mm_mul_ss(_mm_load_ss(v), l0)),
                              _mm_mul_ss(_mm_load_ss(v + 2), l2));
        mn = _mm_min_ss(d, mn);
        mx = _mm_max_ss(d, mx);
    }
    _mm_store_ss(&mnS, mn);
    _mm_store_ss(&mxS, mx);
    t = (M[10] * a[1] + a[0] * M[9]) + M[11] * a[2];
    *outMin = mnS + t;
    *outMax = t + mxS;
}

/* Entered by jmp at RVA 206a64 inside the function's frame (ebp set up, ebx/esi/edi pushed,
 * esp = ebp-28h): eax = vertex count, edi = hull (vertex array at +0Ch, 12-byte stride),
 * [ebp+8] = axis, [ebp+0Ch] = matrix, [ebp+14h]/[ebp+18h] = out min/max.
 * Finishes the function exactly like the original epilogue (ret 14h). */
static __declspec(naked) void Stub_ProjectHull(void)
{
    __asm {
        push dword ptr [ebp+18h]
        push dword ptr [ebp+14h]
        push dword ptr [ebp+8]
        push dword ptr [ebp+0Ch]
        push eax
        push dword ptr [edi+0Ch]
        call ProjectHullSSE
        add esp, 24
        mov ecx, dword ptr [ebp+0Ch] ; register state the original leaves behind
        mov eax, dword ptr [ebp+14h]
        mov edx, dword ptr [ebp+18h]
        pop edi
        pop esi
        pop ebx
        mov esp, ebp
        pop ebp
        ret 14h
    }
}

/* the original brute-force path; dwords at +4B and +51 are relocated addresses (checked separately) */
static const unsigned char g_hullSig[HULL_BRUTE_LEN] = {
    0x8b, 0x4d, 0x0c, 0x8b, 0x75, 0x08, 0xd9, 0x41, 0x04, 0xd8, 0x4e, 0x04, 0x8b, 0x7f, 0x0c, 0xd9, 0x06, 0x8b,
    0xd8, 0xd8, 0x09, 0xde, 0xc1, 0xd9, 0x41, 0x08, 0xd8, 0x4e, 0x08, 0xde, 0xc1, 0xd9, 0x41, 0x10, 0xd8, 0x4e,
    0x04, 0xd9, 0x06, 0xd8, 0x49, 0x0c, 0xde, 0xc1, 0xd9, 0x41, 0x14, 0xd8, 0x4e, 0x08, 0xde, 0xc1, 0xd9, 0x41,
    0x1c, 0xd8, 0x4e, 0x04, 0xd9, 0x06, 0xd8, 0x49, 0x18, 0xde, 0xc1, 0xd9, 0x41, 0x20, 0xd8, 0x4e, 0x08, 0xde,
    0xc1, 0xd9, 0x05, 0x14, 0x06, 0x2f, 0x10, 0xd9, 0x05, 0x10, 0x06, 0x2f, 0x10, 0x3b, 0xc2, 0x74, 0x3a, 0x8b,
    0xc7, 0xd9, 0x40, 0x04, 0x4b, 0xd8, 0xcc, 0x83, 0xc7, 0x0c, 0xd9, 0x00, 0xd8, 0xce, 0xde, 0xc1, 0xd9, 0x40,
    0x08, 0xd8, 0xcc, 0xde, 0xc1, 0xd8, 0xd2, 0xdf, 0xe0, 0xf6, 0xc4, 0x05, 0x7a, 0x06, 0xdd, 0xda, 0xd9, 0xc1,
    0xd9, 0xca, 0xd8, 0xd1, 0xdf, 0xe0, 0xf6, 0xc4, 0x41, 0x75, 0x04, 0xdd, 0xd9, 0xeb, 0x02, 0xdd, 0xd8, 0x3b,
    0xda, 0x75, 0xc6, 0x8b, 0x45, 0x14, 0xdd, 0xdc, 0x8b, 0x55, 0x18, 0xdd, 0xda, 0xdd, 0xd8, 0x5f, 0xd9, 0x18,
    0xd9, 0x1a, 0xd9, 0x41, 0x28, 0xd8, 0x4e, 0x04, 0xd9, 0x06, 0xd8, 0x49, 0x24, 0xde, 0xc1, 0xd9, 0x41, 0x2c,
    0xd8, 0x4e, 0x08, 0x5e, 0x5b, 0xde, 0xc1, 0xd9, 0x00, 0xd8, 0xc1, 0xd9, 0x18, 0xd8, 0x02, 0xd9, 0x1a, 0x8b,
    0xe5, 0x5d, 0xc2, 0x14, 0x00};

/* 1 = patched, 0 = not the expected PhysXCore build, -1 = could not write the code */
static int HullFixApply(unsigned char *core)
{
    unsigned char *at = core + HULL_RVA_BRUTE, buf[HULL_BRUTE_LEN];
    DWORD old;
    __try {
        memcpy(buf, at, sizeof(buf));
        if (*(DWORD *)(buf + 0x4B) != (DWORD)(core + HULL_RVA_FLTMAX) ||
            *(DWORD *)(buf + 0x51) != (DWORD)(core + HULL_RVA_FLTMIN) ||
            *(float *)(core + HULL_RVA_FLTMAX) != 3.402823466e+38f ||
            *(float *)(core + HULL_RVA_FLTMIN) != -3.402823466e+38f)
            return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    *(DWORD *)(buf + 0x4B) = 0x102F0614; /* compare the relocated dwords as if at the preferred base */
    *(DWORD *)(buf + 0x51) = 0x102F0610;
    if (memcmp(buf, g_hullSig, sizeof(buf)))
        return 0;
    if (!VirtualProtect(at, 6, PAGE_EXECUTE_READWRITE, &old))
        return -1;
    /* 6 bytes (mov ecx,[ebp+0Ch] / mov esi,[ebp+8]) -> jmp Stub_ProjectHull + nop */
    at[0] = 0xE9;
    *(LONG *)(at + 1) = (LONG)((unsigned char *)Stub_ProjectHull - (at + 5));
    at[5] = 0x90;
    VirtualProtect(at, 6, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, 6);
    return 1;
}
