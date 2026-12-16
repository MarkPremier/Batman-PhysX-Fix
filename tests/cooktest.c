/* Shape cache test (rrb-bridge\shape_cache.h, CookMesh): runs the bridge's own cooking code with the
 * PhysX System Software's cooking DLL, outside the game.
 *  - what the cache returns is byte for byte what a fresh cook writes
 *  - any change to the points, triangles, flags or cooking settings misses
 *  - a new session reads everything back; a damaged, cut-off or foreign file is dropped safely
 *  - no file (locked folder) and cache off still work
 * Exit code 0 = pass. */
#include "..\rrb-bridge\rrb_bridge.c"

static int g_ok, g_bad;
#define CHECK(c, ...) do { if (c) g_ok++; else { g_bad++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define NHULL 400
static float g_h[NHULL][14][3];
static float *g_p; static DWORD *g_t; static WORD *g_t16;
static DWORD g_triDesc[16], g_tri16[16];
static int g_w = 110, g_hgt = 111;
static BYTE g_digest[32]; static char g_dir2[MAX_PATH], g_file[MAX_PATH];

static void Geometry(void)
{
    int i, j, k = 0, W = g_w, H = g_hgt;
    srand(7);
    for (i = 0; i < NHULL; i++) for (j = 0; j < 14; j++) for (k = 0; k < 3; k++) g_h[i][j][k] = rand() / 16384.0f - 1.0f;
    g_p = (float *)malloc(W * H * 12); g_t = (DWORD *)malloc((W - 1) * (H - 1) * 24); g_t16 = (WORD *)malloc((W - 1) * (H - 1) * 12);
    for (j = 0; j < H; j++) for (i = 0; i < W; i++) {
        float *q = g_p + 3 * (j * W + i);
        q[0] = i * 0.5f; q[1] = j * 0.5f; q[2] = (float)(2 * sin(i * 0.31) * cos(j * 0.17) + 0.3 * sin(i * 1.7 + j));
    }
    for (j = 0, k = 0; j < H - 1; j++) for (i = 0; i < W - 1; i++) {
        DWORD v = j * W + i;
        g_t[k++] = v; g_t[k++] = v + 1; g_t[k++] = v + W; g_t[k++] = v + 1; g_t[k++] = v + W + 1; g_t[k++] = v + W;
    }
    for (i = 0; i < k; i++) g_t16[i] = (WORD)g_t[i];
    g_triDesc[0] = W * H; g_triDesc[1] = k / 3; g_triDesc[2] = 12; g_triDesc[3] = 12;
    g_triDesc[4] = (DWORD)(size_t)g_p; g_triDesc[5] = (DWORD)(size_t)g_t;
    memcpy(g_tri16, g_triDesc, sizeof g_tri16); g_tri16[0] = 40 * g_w; g_tri16[1] = 39 * (g_w - 1) * 2; g_tri16[3] = 6; g_tri16[5] = (DWORD)(size_t)g_t16; g_tri16[6] = 2;
}

static void Close(void)   /* as if the process ended */
{
    int i;
    if (g_sc.file != INVALID_HANDLE_VALUE) CloseHandle(g_sc.file);
    for (i = 0; i < g_sc.n; i++) free(g_sc.e[i].data);
    free(g_sc.e); free(g_sc.slots); memset(&g_sc, 0, sizeof g_sc); g_sc.file = INVALID_HANDLE_VALUE;
}
static double All(int expectCooked, int expectCached, const char *what)   /* cooks every shape once */
{
    long c = g_cookStats.cooked, h = g_cookStats.cached; int i, null = 0; double t = RealMs();
    for (i = 0; i < NHULL; i++) if (!CookConvexPoints((const BYTE *)g_h[i], 14, 12)) null++;
    if (!CookTriangles(g_triDesc)) null++;
    if (!CookTriangles(g_tri16)) null++;
    t = RealMs() - t;
    CHECK(!null, "%s: %d shapes failed", what, null);
    CHECK(g_cookStats.cooked - c == expectCooked && g_cookStats.cached - h == expectCached, "%s: %ld cooked, %ld reused (expected %d, %d)",
          what, g_cookStats.cooked - c, g_cookStats.cached - h, expectCooked, expectCached);
    printf("%-34s %3ld cooked %3ld reused  %.1f ms\n", what, g_cookStats.cooked - c, g_cookStats.cached - h, t);
    return t;
}
static int Same(int from)   /* every cached entry against a fresh cook, in the order All() made them */
{
    int i, same = 0; static WORD *mats; if (!mats) mats = (WORD *)calloc(40000, 2);
    for (i = 0; i < NHULL + 2; i++) {
        MemStream ms = { g_msVt, 0, 0, 0, 0 }; DWORD d[13] = { 0 }; int ok;
        if (i < NHULL) { d[0] = 14; d[2] = 12; d[4] = (DWORD)(size_t)g_h[i]; d[6] = 4; ok = g_cookConvex(d, &ms); }
        else {
            const DWORD *s = i == NHULL ? g_triDesc : g_tri16;
            memcpy(d, s, 28); d[7] = 2; d[8] = (DWORD)(size_t)mats; d[9] = 0xFF; *(float *)&d[12] = 0.001f; ok = g_cookTri(d, &ms);
        }
        if (ok && from + i < g_sc.n && g_sc.e[from + i].size == ms.size && !memcmp(g_sc.e[from + i].data, ms.buf, ms.size)) same++;
        free(ms.buf);
    }
    return same;
}
static DWORD FileLen(void) { WIN32_FILE_ATTRIBUTE_DATA a; return GetFileAttributesExA(g_file, GetFileExInfoStandard, &a) ? a.nFileSizeLow : 0; }
static void Poke(DWORD at, int cut)
{
    HANDLE f = CreateFileA(g_file, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL); BYTE b; DWORD n;
    SetFilePointer(f, at, NULL, FILE_BEGIN);
    if (cut) SetEndOfFile(f);
    else { ReadFile(f, &b, 1, &n, NULL); b ^= 0x40; SetFilePointer(f, at, NULL, FILE_BEGIN); WriteFile(f, &b, 1, &n, NULL); }
    CloseHandle(f);
}

int main(int argc, char **argv)
{
    double cold, warm, t; int i, n; DWORD len, bad; float keep; DWORD kt;
    const int ALL = NHULL + 2;
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc < 2) return 2;
    strncpy(g_dir2, argv[1], sizeof g_dir2 - 1);
    Geometry();
    _putenv("RRB_NO_SHAPE_CACHE=1");
    if (!InitBackend(128)) { printf("no PhysX / GRB on this PC\n"); return 2; }
    {   HANDLE f = CreateFileA(g_cookPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        CHECK(CookingDigest(f, g_digest), "digest"); CloseHandle(f); }
    sprintf(g_file, "%s\\shapes-%02x%02x%02x%02x%02x%02x%02x%02x.bin", g_dir2, g_digest[0], g_digest[1], g_digest[2], g_digest[3],
            g_digest[4], g_digest[5], g_digest[6], g_digest[7]);
    DeleteFileA(g_file);

    All(ALL, 0, "cache off"); All(ALL, 0, "cache off again");

    ScOpen(g_digest, g_dir2);
    cold = All(ALL, 0, "first visit");
    n = Same(0); CHECK(n == ALL, "only %d of %d saved shapes match a fresh cook", n, ALL);
    warm = All(0, ALL, "second visit");
    CHECK(warm < cold / 4, "second visit took %.1f ms, first %.1f", warm, cold);
    Close(); len = FileLen(); printf("file: %lu bytes\n", len);

    t = RealMs(); ScOpen(g_digest, g_dir2); printf("new session: %d shapes read in %.1f ms\n", g_sc.n, RealMs() - t);
    CHECK(g_sc.loaded == ALL, "%d loaded", g_sc.loaded);
    n = Same(0); CHECK(n == ALL, "only %d of %d loaded shapes match a fresh cook", n, ALL);
    All(0, ALL, "new session");
    CHECK(FileLen() == len, "the file grew without new shapes");

    /* anything that changes the result must miss */
    #define MISS(what, expr) do { long c = g_cookStats.cooked; expr; CHECK(g_cookStats.cooked == c + 1, "%s: reused a shape it should not", what); } while (0)
    keep = g_h[3][5][1]; g_h[3][5][1] += 1e-6f; MISS("hull point", CookConvexPoints((const BYTE *)g_h[3], 14, 12)); g_h[3][5][1] = keep;
    MISS("one point fewer", CookConvexPoints((const BYTE *)g_h[3], 13, 12));
    keep = g_p[5000]; g_p[5000] += 1e-4f; MISS("mesh point", CookTriangles(g_triDesc)); g_p[5000] = keep;
    kt = g_t[9001]; g_t[9001] = g_t[9002]; g_t[9002] = kt; MISS("triangle order", CookTriangles(g_triDesc)); kt = g_t[9001]; g_t[9001] = g_t[9002]; g_t[9002] = kt;
    {   /* same 24 bytes of points seen as a hull and as other flags cannot collide: the head differs */
        BYTE old[12], now[12]; BOOL (__cdecl *setP)(const void *);
        setP = (BOOL (__cdecl *)(const void *))GetProcAddress(GetModuleHandleA(g_cookPath), "NxSetCookingParams");
        memcpy(old, g_getCookingParams(), 12); memcpy(now, old, 12); *(float *)(now + 4) += 0.005f;
        CHECK(setP != NULL, "NxSetCookingParams"); setP(now); MISS("cooking skin width", CookTriangles(g_triDesc));
        setP(old); memcpy(now, old, 12); now[8] ^= 1; setP(now); MISS("cooking speed hint", CookTriangles(g_triDesc)); setP(old);
    }
    {   /* a strided copy of the same hull is the same shape */
        float wide[14][5]; long c = g_cookStats.cached;
        for (i = 0; i < 14; i++) { memcpy(wide[i], g_h[9][i], 12); wide[i][3] = wide[i][4] = (float)i; }
        CHECK(CookConvexPoints((const BYTE *)wide, 14, 20) && g_cookStats.cached == c + 1, "strided points were not recognised");
    }
    All(0, ALL, "originals still there"); Close();

    /* damage: flip one byte in the middle, cut the file inside a record, wreck the header */
    len = FileLen(); bad = len / 3; Poke(bad, 0); ScOpen(g_digest, g_dir2);
    n = g_sc.loaded; CHECK(n > 0 && n < ALL, "damaged file: %d loaded", n);
    All(ALL - n, n, "damaged file"); Close();
    ScOpen(g_digest, g_dir2); All(0, ALL, "repaired file"); CHECK(Same(0) == ALL, "repaired file differs"); Close();
    Poke(FileLen() - 100, 1); ScOpen(g_digest, g_dir2); CHECK(g_sc.loaded == ALL - 1, "cut file: %d loaded", g_sc.loaded); All(1, ALL - 1, "cut-off file"); Close();
    Poke(2, 0); ScOpen(g_digest, g_dir2); CHECK(g_sc.loaded == 0, "foreign file accepted"); All(ALL, 0, "foreign file"); Close();
    Poke(20, 0); ScOpen(g_digest, g_dir2); CHECK(g_sc.loaded == 0, "other cooking DLL's file accepted"); Close();
    Poke(0, 1); ScOpen(g_digest, g_dir2); CHECK(g_sc.loaded == 0, "empty file"); All(ALL, 0, "empty file");

    /* second game while the first has the file */
    {   ShapeCache first = g_sc; memset(&g_sc, 0, sizeof g_sc); g_sc.file = INVALID_HANDLE_VALUE; len = FileLen();
        ScOpen(g_digest, g_dir2); CHECK(g_sc.on && g_sc.file == INVALID_HANDLE_VALUE, "second game wrote too");
        All(ALL, 0, "second game, first visit"); All(0, ALL, "second game, second visit"); CHECK(FileLen() == len, "second game changed the file");
        Close(); g_sc = first; Close(); }
    ScOpen(g_digest, "Z:\\no\\such\\folder"); CHECK(g_sc.on, "no folder"); All(ALL, 0, "no folder, first visit"); All(0, ALL, "no folder, second visit");

    /* full: nothing more is kept, shapes still work */
    g_sc.bytes = SC_MAX_BYTES - 10; g_h[0][0][0] += 0.25f; n = g_sc.n;
    CHECK(CookConvexPoints((const BYTE *)g_h[0], 14, 12) && g_sc.n == n && g_sc.full == 1, "full cache");

    printf("%d checks passed, %d failed\n", g_ok, g_bad);
    return g_bad ? 1 : 0;
}
