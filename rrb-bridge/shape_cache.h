/* Shape cache (bridge v0.4.9): keeps the cooked form of the level and debris shapes.
 *
 * Every collision shape the game streams in has to be cooked for GRB on the game thread. Most are
 * tiny, but one cave mesh of 23,907 triangles takes about 135 ms, which is a visible stutter, and it
 * was cooked again every time the player came back. Creating a mesh from cooked data takes 0.6 ms.
 *
 * An entry is the exact byte stream the cooking DLL wrote. Its key is the SHA-256 of everything that
 * goes into cooking: the shape kind, the descriptor fields, all points and triangles, the cooking
 * DLL's own SHA-256 and its current NxCookingParams (GRB changes those). So a hit returns what
 * cooking would have written.
 *
 * File: %TEMP%\ArkhamPhysXFix\shapes-<cooking DLL hash>.bin = header, then records, only ever
 * appended to. Each record carries the SHA-256 of its data; loading stops at the first record that
 * doesn't check out and cuts the file there. Without a usable file the cache lives in memory only.
 *
 * Standalone except for Log() and HashBytes(), so tests\cooktest.c can drive it. */
#define SC_MAX_ENTRIES 32768
#define SC_SLOTS       65536              /* power of two, at least twice SC_MAX_ENTRIES */
#define SC_MAX_BYTES   (32u << 20)        /* cooked data kept (the game is a 32-bit process) */
#define SC_MAX_RECORD  (16u << 20)
#define SC_FORMAT      1
#define SC_RECORD      0x31444352u        /* "RCD1" */

typedef struct { char magic[8]; DWORD format, reserved; BYTE cookDigest[32]; } ScFileHeader;
typedef struct { DWORD magic, size; BYTE key[32], dataDigest[32]; } ScRecord;
typedef struct { BYTE key[32]; BYTE *data; DWORD size; } ScEntry;

typedef struct {
    int on;
    CRITICAL_SECTION cs;
    BYTE cookDigest[32];
    HANDLE file;                          /* INVALID_HANDLE_VALUE: memory only */
    ScEntry *e; int n, cap;
    int *slots;                           /* index + 1, 0 = empty */
    DWORD bytes;
    int loaded;                           /* entries that came from the file */
    LONG hits, misses, stored, full, writeErrors;
} ShapeCache;
static ShapeCache g_sc = { 0, { 0 }, { 0 }, INVALID_HANDLE_VALUE };

static int ScFind(const BYTE key[32], DWORD *slot)
{
    DWORD s = *(const DWORD *)key & (SC_SLOTS - 1);
    for (; g_sc.slots[s]; s = (s + 1) & (SC_SLOTS - 1))
        if (!memcmp(g_sc.e[g_sc.slots[s] - 1].key, key, 32)) { if (slot) *slot = s; return g_sc.slots[s] - 1; }
    if (slot) *slot = s;
    return -1;
}

/* takes a copy of the data; 0 = not kept (already there, full, or out of memory) */
static int ScInsert(const BYTE key[32], const void *data, DWORD size)
{
    DWORD slot; ScEntry *e;
    if (ScFind(key, &slot) >= 0) return 0;
    if (g_sc.n >= SC_MAX_ENTRIES || size > SC_MAX_BYTES - g_sc.bytes) { g_sc.full++; return 0; }
    if (g_sc.n == g_sc.cap) {
        int cap = g_sc.cap ? g_sc.cap * 2 : 1024;
        e = (ScEntry *)realloc(g_sc.e, cap * sizeof *e);
        if (!e) return 0;
        g_sc.e = e; g_sc.cap = cap;
    }
    e = &g_sc.e[g_sc.n];
    e->data = (BYTE *)malloc(size);
    if (!e->data) return 0;
    memcpy(e->key, key, 32); memcpy(e->data, data, size); e->size = size;
    g_sc.slots[slot] = ++g_sc.n;
    g_sc.bytes += size;
    return 1;
}

static void ScWriteHeader(void)
{
    ScFileHeader h = { { 'A', 'R', 'K', 'S', 'H', 'A', 'P', 'E' }, SC_FORMAT, 0 };
    DWORD w;
    memcpy(h.cookDigest, g_sc.cookDigest, 32);
    SetFilePointer(g_sc.file, 0, NULL, FILE_BEGIN);
    SetEndOfFile(g_sc.file);
    if (!WriteFile(g_sc.file, &h, sizeof h, &w, NULL) || w != sizeof h) {
        CloseHandle(g_sc.file); g_sc.file = INVALID_HANDLE_VALUE;
    }
}

/* reads the file into memory; returns the length of its good part (0 = not a cache file) */
static DWORD ScLoad(const BYTE *b, DWORD len)
{
    const ScFileHeader *h = (const ScFileHeader *)b;
    DWORD o = sizeof *h;
    BYTE d[32];
    if (len < sizeof *h || memcmp(h->magic, "ARKSHAPE", 8) || h->format != SC_FORMAT ||
        memcmp(h->cookDigest, g_sc.cookDigest, 32)) return 0;
    while (len - o >= sizeof(ScRecord)) {
        const ScRecord *r = (const ScRecord *)(b + o);
        if (r->magic != SC_RECORD || !r->size || r->size > SC_MAX_RECORD || r->size > len - o - sizeof *r) break;
        if (!HashBytes(r + 1, r->size, d) || memcmp(d, r->dataDigest, 32)) break;
        ScInsert(r->key, r + 1, r->size);
        o += sizeof *r + r->size;
    }
    g_sc.loaded = g_sc.n;
    return o;
}

/* dir: where the file goes (created if needed), NULL = memory only */
static void ScOpen(const BYTE cookDigest[32], const char *dir)
{
    char path[MAX_PATH], hex[17];
    DWORD len = 0, good = 0, got = 0; BYTE *b = NULL; int i;
    if (g_sc.on) return;
    InitializeCriticalSection(&g_sc.cs);
    memcpy(g_sc.cookDigest, cookDigest, 32);
    g_sc.slots = (int *)calloc(SC_SLOTS, sizeof(int));
    if (!g_sc.slots) return;
    g_sc.on = 1;
    if (!dir) { Log("shape cache: on, in memory only"); return; }
    for (i = 0; i < 8; i++) sprintf(hex + 2 * i, "%02x", cookDigest[i]);
    CreateDirectoryA(dir, NULL);
    if (_snprintf(path, sizeof path, "%s\\shapes-%s.bin", dir, hex) < 0) path[0] = 0;
    path[sizeof path - 1] = 0;
    /* one writer: a second game keeps its shapes in memory */
    g_sc.file = path[0] ? CreateFileA(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_ALWAYS,
                                      FILE_ATTRIBUTE_NORMAL, NULL) : INVALID_HANDLE_VALUE;
    if (g_sc.file == INVALID_HANDLE_VALUE) {
        Log("shape cache: on, in memory only (cannot open %s, error %lu)", path, GetLastError());
        return;
    }
    len = GetFileSize(g_sc.file, NULL);
    if (len != INVALID_FILE_SIZE && len >= sizeof(ScFileHeader) && len <= 2 * SC_MAX_BYTES && (b = (BYTE *)malloc(len)) != NULL &&
        ReadFile(g_sc.file, b, len, &got, NULL) && got == len)
        good = ScLoad(b, len);
    free(b);
    if (!good) ScWriteHeader();
    else if (good < len) {
        Log("shape cache: the file is damaged after %lu of %lu bytes; the rest is dropped", good, len);
        SetFilePointer(g_sc.file, good, NULL, FILE_BEGIN);
        SetEndOfFile(g_sc.file);
    }
    Log("shape cache: on, %d shapes (%.1f MB) loaded from %s", g_sc.n, g_sc.bytes / 1048576.0, path);
}

/* the cooked data for a key; stays valid until the process ends */
static const BYTE *ScGet(const BYTE key[32], DWORD *size)
{
    const BYTE *data = NULL; int i;
    if (!g_sc.on) return NULL;
    EnterCriticalSection(&g_sc.cs);
    i = ScFind(key, NULL);
    if (i >= 0) { data = g_sc.e[i].data; *size = g_sc.e[i].size; g_sc.hits++; } else g_sc.misses++;
    LeaveCriticalSection(&g_sc.cs);
    return data;
}

static void ScPut(const BYTE key[32], const void *data, DWORD size)
{
    if (!g_sc.on || !size || size > SC_MAX_RECORD) return;
    EnterCriticalSection(&g_sc.cs);
    if (ScInsert(key, data, size)) {
        g_sc.stored++;
        if (g_sc.file != INVALID_HANDLE_VALUE) {
            ScRecord *r = (ScRecord *)malloc(sizeof *r + size);
            DWORD w = 0, at = SetFilePointer(g_sc.file, 0, NULL, FILE_END);
            if (r) {
                r->magic = SC_RECORD; r->size = size;
                memcpy(r->key, key, 32); memcpy(r + 1, data, size);
                if (HashBytes(data, size, r->dataDigest) &&
                    (!WriteFile(g_sc.file, r, sizeof *r + size, &w, NULL) || w != sizeof *r + size)) {
                    /* disk full or similar: undo the part record and stop writing */
                    Log("shape cache: cannot write (error %lu); new shapes stay in memory", GetLastError());
                    g_sc.writeErrors++;
                    SetFilePointer(g_sc.file, at, NULL, FILE_BEGIN);
                    SetEndOfFile(g_sc.file);
                    CloseHandle(g_sc.file); g_sc.file = INVALID_HANDLE_VALUE;
                }
                free(r);
            }
        }
    }
    LeaveCriticalSection(&g_sc.cs);
}
