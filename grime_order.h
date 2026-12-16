/*
 * v0.19: flat grime sheets are drawn before smoke and other see-through things.
 *
 * The game draws see-through objects in order of TranslucencySortPriority, then far to near by the
 * distance to each object's centre. The dirt on walls and floors is a flat see-through sheet (meshes
 * FX_Grime_Plane01 and FX_Grime_FakeA02) lying on the surface, and a whole PhysX smoke effect is one
 * object, so turning the camera can change which centre is nearer. The sheet is then drawn over the
 * smoke and looks like a piece of wall in front of it. The developers gave 524 of the 19,894 sheets
 * priority -1, but most have none.
 *
 * This gives every sheet without a priority of its own -1 as well. The priority is copied into the
 * renderer's record of an object (FPrimitiveSceneInfo) by its constructor (ShippingPC-BmGame.exe
 * +6de990), which has one caller (+6f4693). That call is redirected to GrimeOrderHook, which runs the
 * constructor and then changes the copy; the game's own object isn't touched. The same meshes also
 * carry light beams, trees, blood and signs, so every material must be an FX_Grime_ one as well.
 */
#define GO_RVA_CALL 0x6f4693u /* E8 rel32 in the only caller */
#define GO_RVA_CTOR 0x6de990u
#define GO_RVA_VTABLE 0x1abf5b8u /* UStaticMeshComponent */
#define GO_RVA_NAMES 0x22a1c74u  /* the game's name table: FNameEntry **data, int count */
#define GO_OFF_NAME 0x20         /* UObject: Name (index into the table) */
#define GO_OFF_PRIORITY 0x140    /* UPrimitiveComponent: TranslucencySortPriority */
#define GO_OFF_MATERIALS 0x1a4   /* UMeshComponent: Materials (data, count) */
#define GO_OFF_MESH 0x1b4        /* UStaticMeshComponent: StaticMesh */
#define GO_OFF_INFO_PRIORITY 0x28 /* FPrimitiveSceneInfo: its copy of the priority */

typedef void *(__fastcall *PFN_SceneInfoCtor)(void *self, void *edx, void *component, void *proxy, void *scene);
static PFN_SceneInfoCtor g_goCtor;
static unsigned char *g_goBase;
static LONG g_goMoved;

/* Is this game object's name FX_Grime_...? */
static int GrimeName(const unsigned char *object)
{
    const unsigned char **table = *(const unsigned char ***)(g_goBase + GO_RVA_NAMES);
    int count = *(const int *)(g_goBase + GO_RVA_NAMES + 4);
    int index = *(const int *)(object + GO_OFF_NAME);
    const unsigned char *entry;
    if (!table || index < 0 || index >= count)
        return 0;
    entry = table[index];
    /* entry+8 bit 0: wide characters (never the case for these names); the text starts at +10h */
    return entry && !(entry[8] & 1) && !_strnicmp((const char *)entry + 0x10, "FX_Grime_", 9);
}

/* Is this component a flat grime sheet without a sort priority of its own? */
static int IsPlainGrimeSheet(const unsigned char *c)
{
    const unsigned char *mesh, *const *materials;
    int i, n;
    if (!c || *(unsigned char *const *)c != g_goBase + GO_RVA_VTABLE || *(const int *)(c + GO_OFF_PRIORITY) != 0)
        return 0;
    mesh = *(const unsigned char *const *)(c + GO_OFF_MESH);
    if (!mesh || !GrimeName(mesh))
        return 0;
    /* no material here = the mesh's own, which is a grime one for both meshes */
    materials = *(const unsigned char *const *const *)(c + GO_OFF_MATERIALS);
    n = *(const int *)(c + GO_OFF_MATERIALS + 4);
    for (i = 0; i < n; i++)
        if (materials[i] && !GrimeName(materials[i]))
            return 0;
    return 1;
}

static void *__fastcall GrimeOrderHook(void *self, void *edx, void *component, void *proxy, void *scene)
{
    void *info = g_goCtor(self, edx, component, proxy, scene);
    int sheet = 0;
    __try {
        sheet = IsPlainGrimeSheet((const unsigned char *)component);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        sheet = 0;
    }
    if (sheet) {
        LONG n = InterlockedIncrement(&g_goMoved);
        *(int *)((unsigned char *)info + GO_OFF_INFO_PRIORITY) = -1;
        if (n == 1 || n % 1000 == 0) {
            char msg[120];
            wsprintfA(msg, "grime sheets: %ld drawn before smoke so far", n);
            LogLine(msg);
        }
    }
    return info;
}

/* base = the game exe's load address. 1 = applied, 0 = not the expected code, -1 = VirtualProtect failed */
static int GrimeOrderApply(unsigned char *base)
{
    static const struct {
        unsigned rva, len;
        unsigned char b[12];
    } sig[] = {
        {GO_RVA_CALL - 5, 12, {0x53, 0x57, 0x56, 0x8b, 0xc8, 0xe8, 0xf8, 0xa2, 0xfe, 0xff, 0x8b, 0xf8}}, /* the call */
        {0x6de9f3, 11, {0x8b, 0x8b, 0x40, 0x01, 0x00, 0x00, 0x89, 0x4d, 0x28, 0x8b, 0xcb}}, /* copies +140h to +28h */
        {0x7299f3, 12, {0x8b, 0x4e, 0x28, 0xf3, 0x0f, 0x11, 0x40, 0x08, 0x89, 0x48, 0x04, 0x89}}, /* +28h is the sort key */
        {0x70be74, 11, {0x33, 0xd2, 0x3b, 0xe8, 0x0f, 0x9f, 0xc2, 0x8d, 0x54, 0x12, 0xff}}, /* compared signed, lowest first */
        {0x5799da, 6, {0xc7, 0x06, 0xb8, 0xf5, 0xeb, 0x01}},                               /* UStaticMeshComponent's vtable */
        {0x55731e, 6, {0x8b, 0x85, 0xb4, 0x01, 0x00, 0x00}},                               /* StaticMesh */
        {0x557298, 6, {0x3b, 0xb5, 0xa8, 0x01, 0x00, 0x00}},                               /* Materials: count */
        {0x557310, 9, {0x8b, 0x8d, 0xa4, 0x01, 0x00, 0x00, 0x8b, 0x04, 0xb1}},             /* Materials: data */
        {0x2703, 9, {0x83, 0x79, 0x04, 0xff, 0x74, 0x05, 0x8d, 0x41, 0x20}},               /* an object's name */
        {0x1cad01, 8, {0xa1, 0x74, 0x1c, 0x6a, 0x02, 0x8b, 0x34, 0xb0}},                   /* name table */
        {0x1cad5f, 9, {0xf6, 0x46, 0x08, 0x01, 0x74, 0x05, 0x8d, 0x46, 0x10}},             /* name entry */
    };
    unsigned char *call = base + GO_RVA_CALL;
    DWORD old;
    int i;
    __try {
        const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
        /* the code above holds absolute addresses, so it only matches at the exe's own base */
        if (base != (unsigned char *)0x400000 || nt->Signature != IMAGE_NT_SIGNATURE ||
            nt->OptionalHeader.SizeOfImage < GO_RVA_NAMES + 0x1000)
            return 0;
        for (i = 0; i < (int)(sizeof(sig) / sizeof(sig[0])); i++)
            if (memcmp(base + sig[i].rva, sig[i].b, sig[i].len))
                return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    if (!VirtualProtect(call + 1, 4, PAGE_EXECUTE_READWRITE, &old))
        return -1;
    g_goBase = base;
    g_goCtor = (PFN_SceneInfoCtor)(base + GO_RVA_CTOR);
    *(LONG *)(call + 1) = (LONG)((unsigned char *)GrimeOrderHook - (call + 5));
    VirtualProtect(call + 1, 4, old, &old);
    FlushInstructionCache(GetCurrentProcess(), call, 5);
    return 1;
}
