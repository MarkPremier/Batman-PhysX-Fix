/* GRB harness, stage A: can the RTX 4080 load GRB_1_x86.dll's CUDA modules?
 * Loads each extracted fatbin (modules\fatNN.bin) with cuModuleLoadDataEx, the
 * same path cudart takes at startup. No SASS in GRB_1 matches sm_89, so every
 * module has to be JIT-compiled from its sm_52 PTX. Prints the JIT error log on
 * failure. 32-bit build only (that is what the game and GRB_1 are). */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

typedef int CUresult;
typedef int CUdevice;
typedef void *CUcontext;
typedef void *CUmodule;
typedef void *CUfunction;
enum { CU_JIT_INFO_LOG_BUFFER = 3, CU_JIT_INFO_LOG_BUFFER_SIZE_BYTES = 4,
       CU_JIT_ERROR_LOG_BUFFER = 5, CU_JIT_ERROR_LOG_BUFFER_SIZE_BYTES = 6 };

#define CUAPI __stdcall
static CUresult (CUAPI *p_cuInit)(unsigned);
static CUresult (CUAPI *p_cuDeviceGet)(CUdevice *, int);
static CUresult (CUAPI *p_cuDeviceGetName)(char *, int, CUdevice);
static CUresult (CUAPI *p_cuDeviceComputeCapability)(int *, int *, CUdevice);
static CUresult (CUAPI *p_cuCtxCreate)(CUcontext *, unsigned, CUdevice);
static CUresult (CUAPI *p_cuModuleLoadDataEx)(CUmodule *, const void *, unsigned, int *, void **);
static CUresult (CUAPI *p_cuModuleUnload)(CUmodule);
static CUresult (CUAPI *p_cuGetErrorName)(CUresult, const char **);

static void *Need(HMODULE m, const char *n)
{
    void *p = (void *)GetProcAddress(m, n);
    if (!p) { printf("missing export %s\n", n); exit(2); }
    return p;
}

static const char *ErrName(CUresult r)
{
    const char *s = "?";
    if (p_cuGetErrorName) p_cuGetErrorName(r, &s);
    return s;
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "modules";
    HMODULE cu = LoadLibraryA("nvcuda.dll");
    CUdevice dev; CUcontext ctx; char name[256]; int maj = 0, min = 0, i, ok = 0, bad = 0;
    if (!cu) { printf("nvcuda.dll not loadable (err %lu)\n", GetLastError()); return 2; }
    *(void **)&p_cuInit = Need(cu, "cuInit");
    *(void **)&p_cuDeviceGet = Need(cu, "cuDeviceGet");
    *(void **)&p_cuDeviceGetName = Need(cu, "cuDeviceGetName");
    *(void **)&p_cuDeviceComputeCapability = Need(cu, "cuDeviceComputeCapability");
    *(void **)&p_cuCtxCreate = Need(cu, "cuCtxCreate_v2");
    *(void **)&p_cuModuleLoadDataEx = Need(cu, "cuModuleLoadDataEx");
    *(void **)&p_cuModuleUnload = Need(cu, "cuModuleUnload");
    *(void **)&p_cuGetErrorName = (void *)GetProcAddress(cu, "cuGetErrorName");

    if (p_cuInit(0) || p_cuDeviceGet(&dev, 0) || p_cuCtxCreate(&ctx, 0, dev)) { printf("CUDA init failed\n"); return 2; }
    p_cuDeviceGetName(name, sizeof name, dev);
    p_cuDeviceComputeCapability(&maj, &min, dev);
    printf("device: %s (sm_%d%d), 32-bit process\n", name, maj, min);

    for (i = 0; i < 64; i++) {
        char path[MAX_PATH], err[16384], info[4096];
        FILE *f; long n; void *buf; CUmodule mod = 0; CUresult r; DWORD t0;
        int opt[4] = { CU_JIT_ERROR_LOG_BUFFER, CU_JIT_ERROR_LOG_BUFFER_SIZE_BYTES,
                       CU_JIT_INFO_LOG_BUFFER, CU_JIT_INFO_LOG_BUFFER_SIZE_BYTES };
        void *val[4];
        sprintf(path, "%s\\fat%02d.bin", dir, i);
        if (!(f = fopen(path, "rb"))) break;
        fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
        buf = malloc(n); fread(buf, 1, n, f); fclose(f);
        err[0] = info[0] = 0;
        val[0] = err; val[1] = (void *)(size_t)sizeof err; val[2] = info; val[3] = (void *)(size_t)sizeof info;
        t0 = GetTickCount();
        r = p_cuModuleLoadDataEx(&mod, buf, 4, opt, val);
        if (r == 0) { ok++; printf("fat%02d OK   (%lu ms JIT)\n", i, GetTickCount() - t0); p_cuModuleUnload(mod); }
        else {
            char *line;
            bad++;
            printf("fat%02d FAIL %d %s\n", i, r, ErrName(r));
            for (line = strtok(err, "\n"); line; line = strtok(NULL, "\n"))
                printf("      %s\n", line);
        }
        free(buf);
    }
    printf("summary: %d modules load, %d fail\n", ok, bad);
    return bad ? 1 : 0;
}
