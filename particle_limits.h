/*
 * v0.18: higher particle limits for six smoke / steam effects.
 *
 * Every PhysX particle effect (UPhysXParticleSystem) has its own MaxParticles. When an effect is
 * full, PhysX refuses new particles ("Not all requested fluid particles created; maximum
 * reached"). Reading all game packages, only the six effects below can ask for more than their
 * limit (spawn rate x lifetime x emitters placed in the level). This raises just those. It goes
 * beyond the original game, which has the same limits on every PC.
 *
 * The game sizes every per-particle buffer from the effect's MaxParticles in one constructor
 * (ShippingPC-BmGame.exe +a0a0a0), which has a single caller (+a114c5). That call is redirected
 * to ParticleLimitHook, which raises the value first, so the buffers and PhysX's own limit grow
 * together. Other effects already run this code at 32767. The raised value stays in the effect
 * object and matches no rule, so creating the effect again can't raise it twice.
 */
#define PL_RVA_CALL 0xa114c5u /* E8 rel32 in the only caller */
#define PL_RVA_CTOR 0xa0a0a0u
#define PL_OFF_MAX 0x30       /* UPhysXParticleSystem: MaxParticles, CollisionDistance, RestParticleDistance */
#define PL_OFF_COLLISION 0x34
#define PL_OFF_REST 0x64

typedef struct {
    int oldMax;
    float rest, collision;
    int newMax;
    const char *name;
} PlRule;

static const PlRule g_plRules[] = {
    {3000, 17.0f, 15.0f, 6600, "steam fog (Cave_C1)"},            /* wants 5950 */
    {6800, 10.0f, 55.0f, 12400, "falling cold smoke (Max_A1)"},   /* wants 11250 */
    {3000, 10.0f, 20.0f, 5500, "cold smoke (Max_A1)"},            /* wants 4940 */
    {2000, 15.0f, 15.0f, 3000, "smoke from grates (Cell_B2)"},    /* wants 2625 */
    {3000, 10.0f, 25.0f, 4200, "steam pipes (Max_C1)"},           /* wants 3712 */
    {3000, 25.0f, 15.0f, 4000, "cold smoke (Cell_B3)"},           /* wants 3510 */
};

typedef void *(__fastcall *PFN_ParticleSystemCtor)(void *self, void *edx, void *cfg);
static PFN_ParticleSystemCtor g_plCtor;
static LONG g_plRaised;

/* Raises cfg's limit if a rule matches; returns the rule or NULL. */
static const PlRule *ParticleLimitRaise(void *cfg)
{
    unsigned char *c = (unsigned char *)cfg;
    int i;
    if (!c)
        return NULL;
    for (i = 0; i < (int)(sizeof(g_plRules) / sizeof(g_plRules[0])); i++) {
        const PlRule *r = &g_plRules[i];
        if (*(int *)(c + PL_OFF_MAX) == r->oldMax && *(float *)(c + PL_OFF_REST) == r->rest &&
            *(float *)(c + PL_OFF_COLLISION) == r->collision) {
            *(int *)(c + PL_OFF_MAX) = r->newMax;
            return r;
        }
    }
    return NULL;
}

static void *__fastcall ParticleLimitHook(void *self, void *edx, void *cfg)
{
    const PlRule *r = ParticleLimitRaise(cfg);
    if (r) {
        LONG n = InterlockedIncrement(&g_plRaised);
        if (n <= 40 || n % 100 == 0) {
            char msg[200];
            wsprintfA(msg, "particle limit #%ld: %d -> %d for an effect set up like %s", n, r->oldMax, r->newMax, r->name);
            LogLine(msg);
        }
    }
    return g_plCtor(self, edx, cfg);
}

/* base = the game exe's load address. 1 = applied, 0 = not the expected code, -1 = VirtualProtect failed */
static int ParticleLimitApply(unsigned char *base)
{
    /* push esi / mov ecx,eax / call +a0a0a0 */
    static const unsigned char sigCall[] = {0x56, 0x8b, 0xc8, 0xe8, 0xd6, 0x8b, 0xff, 0xff};
    /* start of the constructor (the two absolute addresses in it are left out) */
    static const unsigned char sigCtor[] = {0x55, 0x8b, 0xec, 0x83, 0xe4, 0xc0, 0x6a, 0xff, 0x68};
    /* +a0a1d1: the first buffer = MaxParticles * 36: mov ecx,[esi+54h] / mov eax,[ecx+30h] / lea edx,[eax+eax*8] / add edx,edx twice */
    static const unsigned char sigSize[] = {0x8b, 0x4e, 0x54, 0x8b, 0x41, 0x30, 0x8d, 0x14, 0xc0, 0x03, 0xd2, 0x03, 0xd2};
    /* +a0691c: PhysX's limit = the same field: mov ecx,[ebx+54h] / mov edx,[ecx+30h] / mov [ebp+40h],edx */
    static const unsigned char sigDesc[] = {0x8b, 0x4b, 0x54, 0x8b, 0x51, 0x30, 0x89, 0x55, 0x40};
    unsigned char *call = base + PL_RVA_CALL;
    DWORD old;
    __try {
        const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.SizeOfImage < PL_RVA_CALL + 0x1000)
            return 0;
        if (memcmp(call - 3, sigCall, sizeof(sigCall)) || memcmp(base + PL_RVA_CTOR, sigCtor, sizeof(sigCtor)) ||
            memcmp(base + 0xa0a1d1, sigSize, sizeof(sigSize)) || memcmp(base + 0xa0691c, sigDesc, sizeof(sigDesc)))
            return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    if (!VirtualProtect(call + 1, 4, PAGE_EXECUTE_READWRITE, &old))
        return -1;
    g_plCtor = (PFN_ParticleSystemCtor)(base + PL_RVA_CTOR);
    *(LONG *)(call + 1) = (LONG)((unsigned char *)ParticleLimitHook - (call + 5));
    VirtualProtect(call + 1, 4, old, &old);
    FlushInstructionCache(GetCurrentProcess(), call, 5);
    return 1;
}
