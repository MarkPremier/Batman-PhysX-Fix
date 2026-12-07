# GRB bridge research notes

Goal: make Batman's GPU rigid bodies (APEX_RRB -> RRB.dll) run on modern GPUs,
so the Scarecrow 2 debris pile-up runs on the GPU instead of the CPU fallback.

## Why RRB.dll can't run
- Fat binaries hold only sm_10/11/20 SASS, no PTX -> no JIT for Kepler+.
- Imports cudart32_30_9.dll (not installed).

## Route 1: fake cudart32_30_9.dll + swap in GRB_1 kernels -- DEAD
- RRB registers 180 kernel instances (35 distinct kernels), 7 vars, 69 textures (rrb_regs.json).
- GRB_1_x86.dll (Engine\07022E82A068, CUDA 6.5, sm_30/35/50/52 ELF + sm_52 PTX) has 163
  distinct kernels (grb_kernels.json). Only 1 base name in common (integrateAtomPoses) and its
  signature differs. The "70 shared cudakernel names" were profiler labels, not kernels.

## Route 2: full API bridge (replacement RRB.dll on top of GRB_1) -- open
- APEX_RRB only GetProcAddress's PrbCreatePhysicsSDK / PrbReleasePhysicsSDK; everything else is
  vtable calls.
- RRB (RTTI present):
  - PrbCreatePhysicsSDK(a1, a2, NxUserOutputStream*, desc) cdecl; desc[0] must be > 0.
  - PrbPhysicsSDK vtable 0x104B1DC0, 8 slots:
    0 createScene(desc), 1-3 create force-field shape descs (0x60/0x60/0x3C),
    4/5 create mesh-like objects from desc, 6 copy 0x18-byte struct, 7 releaseScene.
  - RrbSceneInternal vtable 0x104B299C, 28 slots (RrbScene is all _purecall).
  - RrbActorInternal vtable 0x104B186C, 18 slots. RrbShape 5 slots.
- GRB_1 (RTTI stripped):
  - GrbCreatePhysicsSDK(sdkVersion, a2?, NxUserAllocator*, NxUserOutputStream*,
    desc{heapMB, heapMB, ...} (sum <= 1024), errorCode*) cdecl. Returns singleton.
  - SDK vtable 0x1014EEEC, 2 slots: 0 createScene(a, desc) thiscall ret 8 (desc 0x50 bytes,
    gravity at +0), 1 releaseScene(scene).
  - Scene vtable 0x1014FA48: NxScene-style, many small getters, much larger than RRB's.
  - Imports only NxGetCookingLib from PhysXLoader; cudart32_65.dll is installed.
- MSVC NxUserAllocator vtable: 0 mallocDEBUG(5), 4 mallocDEBUG(3), 8 malloc(size,type),
  0xC malloc(size), 0x10 realloc, 0x14 free.

## GRB_1 scene findings (2026-12-07)
- Scene vtable follows NxScene 2.8 order with virtual dtor at slot 0 (same as 2.8.1 NpScene):
  7 createActor, 8 releaseActor, 11 createSpringAndDamperEffector, 141 simulate(dt),
  142 checkResults (stub, returns false), 143 fetchResults(status, block, err*), 160 setInteropScene.
  Simulation runs on its own thread (events at scene+B20/B24).
- createScene(NxScene* interop, desc[0x50]): gravity +0..+8, maxTimestep +34, maxIter +38,
  timeStepMethod +3C, heap sizes +40/+44/+48 (0 = SDK default). The rest is unknown.
- BLOCKER: GRB_1 needs a real PhysX *2.8.4* CPU scene as its interop partner. It calls the interop
  scene's vtable slots 80 (+0x140, material lookup), 168, 169 and 170 (+0x2A0..+0x2A8, interop
  register/step/unregister). Batman's 2.8.1 NxScene only has slots 0..169, so slot 170 doesn't exist and
  168/169 are different methods. A bridge would also have to implement or emulate the
  2.8.4 core-side GRB interop protocol (RTTI-stripped in all installed 2.8.4 cores) to feed Batman's
  static level geometry and materials to GRB. That is a third unknown protocol on top of RRB<->APEX and
  RRB->GRB scene/actor translation.

## Prior art: github.com/RetardedRooster/bureau-physx-rtx50-fix (checked 2026-12-07)
- The Bureau runs PhysX 2.8.4 + APEX 1.2.3 whose GRB module already speaks the GRB SDK 1.1 API
  (Grb* exports), so its shim only swaps in NVIDIA's GRB_1_x86.dll (built for Arkham *Origins*).
- GRB_1 caveat they found: 8 of its 22 PTX modules fail to JIT on current drivers
  ("cvta.<space>.u32 %r, symbol;"). Fix: rewrite as mov + cvta from a register. Any GRB_1 use
  here needs the same patch.
- GRB_1 rebuilt the whole static-mesh grid on every static add/remove (30-60 ms stutters); their
  shim replaces the grid builder. Huge bounds triangles made it walk billions of cells.
- APEX only loads GRB if the two GRB heap sizes together stay under 512 MB.
- Their nvcuda.dll proxy swaps the game's old CUDA modules for NVIDIA's PTX builds of the *same*
  modules. Not usable here: no installed NVIDIA DLL contains RRB's kernels (searched all of
  PhysX\, no PTX build exists), and no cudart32_30_9.dll is installed.
- 2.8.1 vs 2.8.3 (F232A762B0C8, RTTI) NpScene: public NxScene slots 0..156 line up 1:1; 2.8.3
  appends 2 methods at 157-158 and the internal NpScene slots shift by 2. So GRB_1's interop
  slots 168-170 are *internal* NpScene methods of a specific 2.8.4 core build.
- Possible (still large) route: run Batman on a 2.8.4 core (vtables look append-only; descriptor
  struct layouts not yet compared), plus the RRB->GRB 1.1 translation layer, plus the PTX patch.

## Go/no-go harness: GO (2026-12-07)
Folder `ArkhamPhysXFix\grb-harness\` (build: `build.cmd jittest` / `build.cmd grbtest`, 32-bit).

Stage A, `jittest.exe`: all 22 GRB_1 fatbins load with cuModuleLoadDataEx on the RTX 4080 SUPER
(sm_89, driver 621.47, 32-bit process), every one JIT-compiled from its sm_52 PTX (16-781 ms each),
**0 failures**. The Bureau's "8 of 22 PTX modules fail to JIT" does NOT happen here (it may be
RTX 50 / driver specific). PTX entries are compressed in the fatbin; the driver handles that.

Stage B, `grbtest.exe`: standalone GRB scene (no interop CPU scene), a 40x1x40 static box as the
ground and 8 dynamic 1 m boxes in a staggered column, 180 steps at 60 Hz:
- ~238 kernel launches/step, 119-123 distinct kernels, 0 launch errors, cudaGetLastError 0.
- Exact free fall (44.1 m in 3 s), boxes land on the ground at y = 0.45 (2 x skin width 0.025),
  the column topples and the boxes knock each other metres apart, 0 interpenetrating pairs.
- 180 steps of this tiny scene take ~0.8-1.0 s (~5 ms/step, launch overhead dominated).
- Gap (fixed in the convex stage below): **no friction** (top box keeps sliding at 3 m/s). GRB's material table is probably empty
  standalone; in real use materials come from the game scene (interop / createMaterial, scene
  slot 36). Not investigated yet.

What it took (all needed by any bridge):
- `GrbCreatePhysicsSDK(NxPhysicsSDK* sdk284, 0, NxUserAllocator*, NxUserOutputStream*, desc, err*)`:
  arg 1 is **a real PhysX 2.8.4 SDK**, not a version. Scene slot 85 returns it and GRB calls its
  vtable +48h, which is **createConvexMesh** (slot 18; not createTriangleMesh as first written), to
  turn static shapes (planes, boxes) into meshes. desc = {sceneHeapMB, tempHeapMB, 0}.
- PhysXLoader's `NxCreatePhysicsSDK(0x02080400)` fails with NXCE_PHYSX_NOT_FOUND: 2.8.4 cores are
  mapped only for registered app GUIDs. Worked around by loading
  `Engine\549B931E903E\PhysXCore.dll` (2.8.4.12) by path and calling its
  `NpCreatePhysicsSDK(ver, alloc, out, desc, err*)` (the call the loader makes). desc =
  {65536, 256, 2048, 0, flags 1 = NX_SDKF_NO_HARDWARE, 32, 0xFFFFFFFF}.
- GRB imports `NxGetCookingLib(0x02080400)` from PhysXLoader, which resolves only with GUID
  8F2594AC-F8B3-47f2-BDFC-86310FED9255 and the PhysX system software ships **no 2.8.4
  PhysXCooking.dll** (games bundled it). Harness IAT-hooks it to a PhysXCooking 2.8.4.6 found in
  another installed game (The Swarm). A real bridge needs a redistributable source for this DLL
  (or Batman's own 2.8.1 NxCooking if the format is accepted - untested).
- Scene desc (0x50, copied to the scene in createScene): gravity +0; **+0C = triangle-mesh grid
  cell size** (GRB logs "cellSize="; <= 0 makes every triangle-mesh contact vanish, no effect without
  meshes; the harness first had -2 there as a guess); +10 float unknown; **+14/+18/+1C = solver iteration counts** (0 = no contacts at all; launches
  scale with them; +14 or +18 alone stop penetration, +1C alone does not); **+20 = max linear
  velocity** (1 -> 2 m/s cap, >= 10 free fall; 0 = bodies never fall); +24 default skin width;
  +34 maxTimestep, +38 maxIter, +3C timeStepMethod (0 fixed); +40/44/48 heaps (0 = SDK default).
  Harness uses 8/8/8, 100, 0.025, 1/60, 8, 0.
- Scene vtable (NxScene 2.8 order, dtor at 0): 5 setGravity, 6 getGravity, 7 createActor,
  36 createMaterial, 47 setGroupCollisionFlag (**empty stub**), 55 setFilterOps, 56 setFilterBool
  (byte at scene+ED0), 57/58 setFilterConstant0/1, 85 getPhysicsSDK, 141 simulate(dt),
  143 fetchResults(status, block, err*) (signals the sim thread and waits). Groups-mask filtering:
  pairs collide when (G0 op0 K0) op2 (G1 op1 K1) == filterBool, so filterBool must stay false with
  zero masks.
- NxActorDesc / NxBodyDesc / NxShapeDesc are the plain PhysX 2.8 layouts: actor pose +0, body*
  +30h, group +3Ch, type +54h, shapes NxArray {alloc +58h, first +5Ch, last +60h}; body inertia
  +30h, mass +3Ch, linVel +40h, flags +6Ch (bit 7 kinematic); shape type +4 (0 plane, 1 sphere,
  2 box, 3 capsule, 5 convex (meshData +6Ch), 6 mesh, 7 heightfield), localPose +8, density +44h,
  mass +48h, skinWidth +4Ch, box dims / plane normal +6Ch, plane d +78h. Actor flags & 3
  (disable collision/response) -> GRB flag 0x10000.
- GRB actor vtable: 9 = getGlobalPose(NxMat34* ret) (pose at actor+8, t at +2Ch).

Meaning for the bridge: the GPU side is viable on this card. The open work is unchanged in kind
(RRB<->APEX translation, feeding Batman's statics/materials, a 2.8.4 SDK + cooking next to the
game's 2.8.1 core), but the scariest unknown (does GRB_1 run at all on Ada, standalone, without a
2.8.4 interop scene) is answered: yes, as long as a 2.8.4 SDK object exists for mesh creation.
Not yet tested: convex shapes (Batman's debris are convexes), triangle-mesh statics, thousands of
actors, the static-grid rebuild stutter, and coexistence of the 2.8.4 core with the game's 2.8.1
core in one process.

## Convex debris stage: GPU 10-12x faster than CPU (2026-12-07)
`grbtest [boxes|cubes|debris] [actors=3000] [steps=360] [friction=0.5] [skin=0.025] [gpu|cpu]`.
`debris` drops cooked convex rubble (12 hulls of 16 random points, ~0.15-0.4 m, 2 kg, random spin)
from a 14x14 grid into a 6 x 6 m bin with 8 m walls. `cpu` runs the identical scene on the
PhysX 2.8.4.12 CPU SDK (single-threaded SW scene, per-body solver iterations 8).

3000 actors, 600 steps, ms per simulate+fetch(block) once the pile has formed:

| skin  | GRB (RTX 4080 SUPER) | 2.8.4 CPU      | pile (avg/max y) GPU / CPU | deep overlaps GPU / CPU |
|-------|----------------------|----------------|----------------------------|-------------------------|
| 0.005 | 4.1-5.4 (max ~7)     | 48-50 (max 56) | 0.15/0.44 / 0.10/0.31      | 31 / 52                 |
| 0.025 | 3.5-5.5 (max ~7)     | 57-59 (max 65) | 0.04/0.23 / 0.00/0.17, 146 escaped the bin | 558 / 381 |

- GRB time is flat from 8 to 3000 actors (~346 launches/step, 123 distinct kernels, 0 errors):
  launch overhead dominates, the GPU is far from saturated. The first step costs ~150-190 ms
  (lazy CUDA heap/context setup), which a bridge should pay at level load.
- `cubes` (four 1 m convex cubes stacked) rests at 0.448/1.398/2.346/3.296 on GPU and
  0.450/1.398/2.348/3.298 on CPU: convex-ground and convex-convex contacts match PhysX.
- Skin 0.025 lets 15 cm debris sink 5 cm (2 x skin) into each other on **both** solvers, so the
  flat pile is PhysX behaviour, not a GRB bug. Find out what skin Batman's debris actually uses.

What convex needed:
- Cooking: The Swarm's PhysXCooking 2.8.4.6 C exports `NxInitCooking(alloc, out)` and
  `NxCookConvexMesh(desc, NxStream&)` (cdecl). NxConvexMeshDesc = 7 dwords {numVerts, numTris,
  pointStride, triStride, points, tris, flags}; flags 4 = NX_CF_COMPUTE_CONVEX (confirmed: cooker
  copies 7 dwords, tests flags & 4 and & 8 inflate).
- NxStream vtable (from GRB's own at 0x10150248): 0 dtor, 1 readByte, 2 readWord, 3 readDword,
  4 readFloat, 5 readDouble, 6 readBuffer, 7-12 store* (return NxStream&). Harness: `MemStream`.
- 2.8.4.12 NpPhysicsSDK vtable (0x102CDCE0 in 549B931E903E, found from error-string xrefs with
  `grb-harnessindslot.py`): 4 createScene, 8 createTriangleMesh, 9 releaseTriangleMesh,
  18 createConvexMesh, 19 releaseConvexMesh.
- **Meshes must be created on the 2.8.4 SDK GRB was given:** GRB's convex path (10113940 ->
  10112D30) reads `[NxConvexMesh + 8]`, the core's internal mesh object, and its mass data at
  +70h..+BCh, and calls its vtable +2Ch. A bridge cannot hand GRB Batman's 2.8.1 meshes; it has
  to re-cook them (2.8.1 `saveToDesc` -> 2.8.4 cooking -> 2.8.4 createConvexMesh).
- Shape: type 5, meshData +6Ch.

Friction / materials:
- GRB createMaterial (scene slot 36) works, but shape material indices are **PhysX** indices.
  GRB maps index != 0 through a physx->grb table that only the interop step fills (lookup
  inlined in 7 places, e.g. 10112D00: index < count ? table[index] & 0x7FFF : warning "physx
  material doesn't exist. Maybe you need to step the interop?" and 0). Index 0 maps to GRB
  material 0.
- Standalone fix: load the friction into GRB material 0. Material table at scene+F08
  {+4 array, +C count}, material {vt 0x1014FD40, +8 u16 index}, material vtable slot 2 =
  loadFromDesc(NxMaterialDesc: dynF +0, staticF +4, restitution +8, ...). With 0.5/0.6/0.1 the
  sliding top box stops at x = 5.0 (it was 15.3 and still going).
- A bridge with many materials has to fill the physx->grb map itself (or emulate the interop).

2.8.4 CPU scene for reference (NxSceneDesc 2.8.4, checkValid at core+1EE70 returns codes):
gravity +0, maxTimestep +2Ch, maxIter +30h (>=1), timeStepMethod +34h (<=3), maxBounds +38h,
+48h boundsPlanes (needs maxBounds, 5), +7Ch upAxis, +80h subdivisionLevel, +84h staticStructure
(must be 3 or 4, else 6), +88h dynamicStructure (1/2 need maxBounds, 7), +8Ch
dynamicTreeRebuildRateHint (>= 5, else 9), +94h bpType (1 = grid: +98h/+9Ch cells, power of 2
<= 8), +50h customScheduler (with +60h/+70h thread counts: 10/11). NpScene vtable matches NxScene
order (createActor 7, simulate 141, fetch 143); NpActor getGlobalPose is slot 9 like GRB's.

## Triangle-mesh level stage: works, 15-17x faster than CPU; mesh statics stutter (2026-12-07)
`grbtest level <actors> <steps> <friction> <skin> gpu|cpu <cells/side>`: the debris pile lands on
a cooked bumpy triangle-mesh floor (20 x 20 m grid, +-0.12 m bumps, 2 x cells^2 triangles) inside
the box-wall bin. From step 300 a static event every 30 steps: add box, remove box, add a second
copy of the level mesh 30 m away, remove it; the call and the following step are timed. Env
SUBSTEPS=n sets maxTimestep = 1/(60n) on both solvers (GRB desc +34h, CPU desc +2Ch).

3000 actors, skin 0.005, ms/step once piled (lost = pieces under the floor):

| floor tris | substeps | GRB ms (lost)  | 2.8.4 CPU ms (lost) |
|------------|----------|----------------|---------------------|
| 32k        | 1        | 4.2-4.6 (150)  | 64-66 (204)         |
| 131k       | 1        | 3.4-4.9 (642)  | 76 (589)            |
| 32k        | 2        | 7.6-8.1 (16)   | 124-135 (56)        |

Static add/remove (GRB; the CPU shows nothing measurable):
| event                       | 32k-tri level                  | 131k-tri level                  |
|-----------------------------|--------------------------------|---------------------------------|
| add/remove box static       | no hitch (next step 4-5 ms)    | ~+3 ms once, else none          |
| add triangle-mesh static    | call ~1 ms, next step 15 ms    | call 2-3 ms, next step 37-39 ms |
| remove triangle-mesh static | next step 10 ms                | next step 21-22 ms              |
GRB rebuilds the **whole** triangle grid on every mesh add/remove ("makeTriangleGrid" over all
static triangles: 5 ms per 33k tris on add, about half that on remove). This is the Bureau fix's
stutter. Box statics become convexes and don't touch the grid. If Batman's "hundreds of static
compound shapes" are triangle meshes created mid-level, a bridge needs to batch them (one rebuild per
frame) or replace the grid builder like the Bureau shim does.

What triangle meshes needed (recipe copied from GRB's own heightfield cooking at 10112A1A):
- NxTriangleMeshDesc (0x34): numVerts, numTris, pointStride 12, triStride 12, points, tris,
  flags 0, **materialIndexStride 2 + materialIndices** (+1C/+20), **heightFieldVerticalAxis =
  0xFF** (NX_NOT_HEIGHTFIELD; 0 means X axis), heightFieldVerticalExtent, pmap 0,
  convexEdgeThreshold 0.001. Cooked with NxCookTriangleMesh, created with SDK slot 8.
- With axis 0 or no material array the cooked mesh lacks the data GRB reads straight from the
  core's internal mesh ([meshData+8]): +20h count (< 256 checked), +24h u16 per triangle, +28h
  table; it then reads NULL at GRB+107021 and crashes. (+50h holds the material array in every
  installed 2.8.4 core, so the core build is not the issue.) Internal mesh vtable +58h = numVerts,
  +5Ch = numTris. A bridge must re-cook Batman's level meshes this way.
- Shape: type 6, meshData +6C, meshFlags +70, meshPagingMode +74 (all 0 here).
- Thin pieces tunnel through the one-sided mesh on **both** solvers when they land fast (the
  3000-stack drops from up to 7 m). 2 substeps fix it for GRB (0.5% lost) at about 2x cost. With
  skin 0.025 ~38% of the 5 cm-thin hulls rest with their centre on the surface and drop through on
  both solvers whatever the substeps: a harness-scale artefact (Batman's debris are in Unreal-scale
  units, so 0.025 is relatively tiny there).

## Dual core: 2.8.1 and 2.8.4 + GRB in one process: works (2026-12-07)
`grb-harness\dualtest.c` (build: `build.cmd dualtest`) includes grbtest.c unchanged and first
brings up the game's own 2.8.1 SDK through the system PhysXLoader (NxCreatePhysicsSDK 0x02080100
with the game's NxPhysicsSDKDesc words 10000 100 800 0 80000000 80 FFFFFFFF). It creates a scene
with the game's flags (+4C = 0x44), a 100 x 100 ground box and 200 falling cubes, and steps that
scene at 60 Hz on its own thread while grbtest runs its GRB scene on the 2.8.4 core
(`GetModuleHandleA("PhysXCore.dll")` is redirected to the 2.8.4 core via EnumProcessModules).
- Two separate cores load side by side (`Engine\v2.8.1\PhysXCore.dll` and
  `Engine\549B931E903E\PhysXCore.dll`). No symbol, TLS or allocator clash.
- `dualtest debris 3000 3000 0.5 0.005` (~11 s wall): GRB 1,038,001 kernel launches, 0 failed,
  3.4-4.2 ms/step, identical to grbtest alone. 2.8.1: 701 steps at 62.4/s, 0 failed fetches,
  0 error reports, longest gap between steps 17 ms, 0.5 ms/step.
- 2.8.1 boxes behave the same alone (`set DUAL281ONLY=12`) and beside GRB. The few boxes found
  below y=0 sit at z ~ 51, past the ground's edge (50); they slid off. 14 did that alone and 1
  beside GRB, so it's the test scene, not interference.
- Gotcha: the 2.8.1 NxActorDesc keeps its shapes NxArray 4 bytes earlier than 2.8.4
  (first +58, last +5C, end +60; 2.8.1 createActor core+161590, read at core+161d1f). Using the
  2.8.4 layout makes 2.8.1 log "Creating static compound shape" and crash.
- Earlier "2.8.1 thread stops after 2.6 s" was a misreading: grbtest's `t=` is simulated time;
  600 GRB steps take only ~2.6 s of wall time.
- 2.8.1 scene vtable used: SDK slot 4 createScene; scene slots 7 createActor, 140 simulate,
  142 fetchResults; actor slot 9 getGlobalPose.

## RRB <-> APEX map, part 1: APEX_RRB.dll (2026-12-07)
APEX_RRB.dll (base 0x10000000, RTTI, built "APEX_Batman\module\rrb", PhysX 2.8.1) is a thin
module. Users of the module: APEX_Particles ("Unable to load RRB module") and APEX_Destructible
("grb: set rrb actor count %d"). The exe only reads bPhysXuseGRB / PhysXgrbSpacing.
- **Load (ModuleRRB::init = slot 8, 0x100021D0), NxModuleRRBDesc:** +04 -> m+68, +08 -> m+6C,
  +0C -> m+7C, +10 -> m+70 (must be != 0 for isEnabled), +14 -> m+74, +18 -> m+64,
  +1C byte -> m+80, +20 gpuDeviceOrdinal (-1 = "RRB disabled", -2 = ask apexSDK vt+BC; < 0 after
  that = "no CUDA capable GPU"), +24 -> PrbPhysicsSDKDesc word 0.
  `LoadLibraryW("RRB.dll")`, then
  `PrbCreatePhysicsSDK(0x02080100, NxUserAllocator* (module's own, m+84), NxUserOutputStream*
  (apexSDK vt+B8), PrbPhysicsSDKDesc* {desc+24, ordinal}, int* err)` -> m+78.
  PrbReleasePhysicsSDK is kept in a global (0x10016510) for shutdown. m+81 = enabled.
  Compare GRB_1: `GrbCreatePhysicsSDK(version, a2, allocator, outputStream, desc, err*)`: the same
  shape plus one extra arg.
- **ModuleRRB (NxModuleRRB) vtable 0x1001392c, 26 slots:** 0-5 forward to the NiModule base
  (name etc.), 6 (apexScene) lazily creates a 0x34-byte object on the module scene, 7 (2 floats)
  NiModule, 8 init, 9 setFlag(bool) -> m+80 and every RrbScene slot 18, 10 getFlag, 11/12/13/17
  float setters (m+68 / m+64 / m+74 / m+7C; they only reach new scenes), 14 (apexScene, bounds*)
  grows the scene's bounds and calls the module scene's slot 7, 15 createActor(desc, apexScene) ->
  RrbScene slot 0 with a 0x64-byte RrbActorDesc copy (shape-pointer array at +0/+4/+8, NxMat34
  pose at +10..+3F, +40 dword, +44 float, +48 dword, +4C word, +50..+5C dwords, +60 float),
  16 (apexScene, obj) queues obj for RrbScene slot 4 before the next step (release), 18 (a1, a2,
  apexScene) -> RrbScene slot 3 (int, -1 without SDK), 19 (x) -> PrbPhysicsSDK slot 2,
  20 (0x28-byte desc, a2, apexScene) -> PrbPhysicsSDK slot 4 with desc+20 = scene float,
  21 (apexScene) -> module-scene interface, 22 isEnabled (m+81 && m+70), 23 disableGRB /
  24 enableGRB (print "disable/enable GRB", flip m+81), 25 dtor.
- **Scene creation (RRBModuleScene slot 9 setPhysXScene(NxScene*), 0x10004E60):** RrbSceneDesc on
  the stack: +00..08 gravity (NxScene vt+18 = getGravity), +0C m+68, +10 m+64, +14 m+64 / 10,
  +18 m+70, +1C m+74. `rrbScene = PrbPhysicsSDK slot 0 createScene(NxScene* gameScene, desc)`:
  RRB gets the game's 2.8.1 scene as its interop partner, just as GRB_1 wants its 2.8.4 scene.
  Then RrbScene slot 18(m+80), slot 20(1, 1, 6), slot 21(1), slot 22(&zero vec4), slot 23(&zero
  vec4). NULL scene -> PrbPhysicsSDK slot 7 releaseScene.
- **Per frame (RRBModuleScene slot 7 / slot 13):** slot 7 = release queued objects (RrbScene
  slot 4 each), tick listeners, and if enabled and the bounds aren't empty: union with the APEX
  scene bounds, RrbScene slot 24(bounds*), reset bounds, RrbScene slot 9 simulate(1/60 fixed),
  mark running. Slot 13 = if running RrbScene slot 10 fetchResults(), then slot 8(!enabled).
  Slot 12 = RrbScene slot 16 (stats) to the APEX stats.
- RrbScene slots used by APEX_RRB: 0, 3, 4, 8, 9, 10, 16, 18, 20, 21, 22, 23, 24.
  PrbPhysicsSDK slots: 0, 2, 4, 7.

## RRB <-> APEX map, part 2: RRB.dll and its interop with the game's 2.8.1 core (2026-12-07)
Record tables and RRB's interop switch: `grb-bridge\interop\` (types3.txt = record type ->
PhysXCore producer, interop.txt = RRB switch at 0x1004B2B0, prod.txt = producer code,
shapeconv.txt). Checked by hand: the system `v2.8.1\PhysXCore.dll` NpScene vtable (core+306c3c)
has exactly 170 slots (0..169), and RRB calls `scene->vt[166](queue)` via a {queue, scene} handle.
- **Interop is a hidden event queue inside PhysXCore 2.8.1 (the "PhysX_2.8.1_GPU" branch is
  the shipping 2.8.1 core).** Non-public NpScene slots: 165 (+294) `registerEventQueue()` ->
  heap handle {queue*, NpScene*} (queue vector at NpScene+6C8); 166 (+298) `clearQueue(q)` frees
  record payloads; 167 (+29C) `unregisterEventQueue(handle)`; 168 getNbQueues; 169
  pushRecord(rec, idx). Every mutating NpScene/NpActor/NpShape/NpForceField method pushes a
  64-byte record (+0 type, +4 source object, +8 payload, payloads heap-owned by the core) to every
  registered queue. RRB registers in createScene and drains + clears each frame in RrbScene slot 8
  `interop(bool skip)`, which APEX calls after the CPU fetch.
- **Records RRB handles** (the other ~124 types are ignored): 0x00 setGravity; 0x01 createActor
  (0x7C-byte NxActorDesc copy, NxActor* at +68, vector<NxShape*> at +6C/+70; collision-disabled
  actors skipped; dynamic CPU actors become **kinematic** RRB proxies, statics stay static);
  0x02 releaseActor; 0x08/0x09 create/releaseForceField; 0x1B-0x1E filter ops/bool/constants;
  0x35 pushed from NpScene::fetchResults ("interopFetchResultsPhysXside"): vector of
  {quat, pos, linVel, angVel, NxActor*} for every dynamic CPU actor -> RRB sets its kinematic
  proxies; 0x47/0x48 NxActor create/releaseShape; 0x83/0x84 force-field shape group shapes;
  0x8A/0x8B force-field setGroup/setGroupsMask. setGlobalPose/moveGlobal* (0x3F-0x46) ignored.
- **Shapes:** plane/sphere/box/capsule/wheel converted directly; triangle mesh via
  NxTriangleMesh::saveToDesc (the only public call RRB makes) + PrbPhysicsSDK cook (6) +
  createTriangleMesh (1); convex on a static becomes a triangle mesh; convex on a dynamic via
  cookConvexMesh (5) + createConvexMesh (2); **heightfields are never read** (empty type-7 desc).
- **Nothing goes back to the CPU scene.** One-way: CPU world -> RRB (statics + kinematic proxies
  of CPU dynamics); RRB debris -> APEX rendering. CPU objects don't feel the GPU debris.
- **Caveat:** only actors created after the RRB scene registers its queue are mirrored, so the
  RRB scene must exist before the level streams in (APEX creates it at scene setup).
- **PrbPhysicsSDK (8):** 0 createScene(NxScene*, desc) (0x8C8-byte RrbSceneInternal; desc
  +0C -> 848, +10 -> 844 (guess: particle radius), +14 -> 870, +18 -> 850, +1C -> 854),
  1 createTriangleMesh(6-dword cooked desc {nVerts, nTris, ptStride, triStride, pts, tris}),
  2 createConvexMesh, 3 createHeightField(NxHeightFieldDesc&), 4 cook variant (3 args; APEX's
  0x28-byte desc = 6 mesh dwords, +18 flags, +1C radius), 5 cookConvexMesh(desc, out),
  6 cookTriangleMesh(desc, out), 7 releaseScene.
- **RrbScene(Internal) (26/28):** 0 createActor(RrbActorDesc 0x64: shapes vector +0, NxMat34 pose
  +10..+3C, body desc* +40 (0x44 bytes, flags +40, 0x80 kinematic), density +44, flags +48, group
  +4C, groupsMask +50, +60 float overrides scene 844), 1 createActorSet (guess), 2
  createForceField, 3 registerConvexMesh(cooked, ?) -> int id, 4 releaseActor, 5 releaseActorSet,
  6 releaseForceField, 7 unregisterConvexMesh, 8 interop(bool skip), 9 simulate(dt),
  10 fetchResults, 11 getNbActors, 12 getActors, 13-15 debug particle radius/count/array (guess),
  16 getDebugRenderable, 17 getBounds(6 floats), 18 setDebugVisualization(bool) (guess), 19 set(int)
  -> +6A0, 20 setFilterOps, 21 setFilterBool, 22/23 setFilterConstant0/1, 24 setBounds(6 floats),
  25 getPhysicsSDK, 26/27 internal. Mutations are queued as 0x128-byte commands in a double buffer.
- **RrbActor (18):** 0 dtor, 1 getNbShapes, 2 getShapes, 3 createShape, 4 releaseShape,
  5 setGlobalPose(NxMat34), 6/7 set lin/ang velocity (guess), 8 unknown (4 args), 9 getType,
  10 getGlobalPose(out, int* type), 11/12 vec3 getters (guess pos / linVel), 13 zero vec3,
  14 getInvMass, 15 computed pose, 16 flag (+15), 17 isNonStatic (+14).
  RrbShape (5): 0 dtor, 1 getGlobalPose, 2 getLocalPose, 3 unknown, 4 setLocalPose, 5 per class.
- **Threading:** RRB runs one worker thread per scene (priority 15, owns the CUDA context).
  simulate signals it; fetchResults blocks until the step is done. Same model as GRB_1.

## RRB <-> APEX map, part 3: who calls what (2026-12-07)
Scratch dumps: scratchpad `agentA\` (not kept).
- **Exe (fn ~A40F80-A41200):** creates Destructible, Particles, then `createModule("RRB")` (global
  026B63F4) only if `bPhysXuseGRB` and a GPU check (A33040/A33080) pass. Then module slot 5
  (param 0 "ParticleSize" = 5), slot 8 init(desc), slot 22 isEnabled (false -> module dropped).
  NxModuleRRBDesc as the exe fills it: +04 PhysXgrbSpacing (default 0.25), +08 0.01, +0C 10.0,
  +10 int 4, +14 FLT_MAX, +18 0.1, +1C byte 1, +20 ordinal -2, +24 0x80 (= PrbPhysicsSDKDesc
  word 0; guess: heap MB). Per level (~A404D0-A40688): slot 12 / slot 13 with level floats.
  So RrbSceneDesc = {gravity, +0C 0.25 spacing, +10 0.1, +14 0.01, +18 4, +1C FLT_MAX}.
- **APEX_Particles** (only for assets whose module string is "RRB"): createActor via module
  slot 15 with one **box** shape (half extents 0.5 x bounds x scale), body mass 0, linVel from
  the emitter, flags 0; registers itself through slot 21's interface; each frame reads
  RrbActor slot 10 getGlobalPose into its instance buffer (instanced mesh render). Never
  releases its actors (they die with the scene).
- **APEX_Destructible:** slot 18 registers a chunk's convex hull (ConvexMeshDesc 0x28: numVerts,
  numTris, vertStride, triStride, verts*, tris* from the cooked NxConvexMesh; +24 1e10) -> int
  mesh index; slot 15 createActor with convex shapes (type 5, mesh index at shape desc +3C) and
  desc +60 = the chunk size threshold; slot 16 release (deferred); slot 14 scene bounds; slot 22
  isEnabled; slot 23/24 via setRrbActorCount(n) (0 -> disable). Its tick (100509F0) walks its RRB
  actors: slot 9 state (2 = release), slot 10 pose, slot 11 getLinearVelocity, slot 6
  setLinearVelocity (speed clamp), slot 1/2 shapes; slot 8 addForceAtPos(force*, pos*, mode 1,
  wake 1) on hits; slot 3 createShape when a chunk splits; RrbShape slot 1 getGlobalPose for
  render poses, slot 3 setGlobalPose.
- **Fields read/written directly (a replacement must keep them):** RrbShape+08 = owner actor*,
  RrbShape+44 = userData ((destructibleIdx << 16) | chunkIdx).
- RrbActorDesc 0x64: shapes vector +00/+04/+08, NxMat34 pose +10, bodyDesc* +40, density +44,
  flags +48, u16 group +4C, NxGroupsMask +50..+5C, spacing +60. RrbBodyDesc 0x44: massLocalPose
  +00, mass +30, linVel +34, flags +40 (0x80 kinematic, 0x01 no gravity). RrbShapeDesc >= 0x48:
  localPose +00, type +30 (2 box, 5 convex), userData +34, box half-extents +38 / convex mesh
  index +3C, +40 0, +44 1.0.

## Bridge design: replacement RRB.dll on GRB_1 (proposal, 2026-12-07)
The whole surface the game uses is small and now known:
- Exports PrbCreatePhysicsSDK(version, allocator, outputStream, {heapMB, ordinal}*, err*) and
  PrbReleasePhysicsSDK.
- PrbPhysicsSDK slots 0 createScene, 7 releaseScene (2/4 are reachable via module slots 19/20,
  nobody calls them; 1/2/5/6 only RRB's own interop uses).
- RrbScene slots 0, 3, 4, 8, 9, 10, 16, 18, 20-24 (+ 11/12/17 cheap).
- RrbActor slots 1, 2, 3, 6, 8, 9, 10, 11; RrbShape slots 1, 3 + fields +08/+44.

Backend: a private 2.8.4 SDK + a standalone GRB_1 scene (as grbtest does), next to the game's
2.8.1 core (proven OK by dualtest). Mapping:
| RRB | GRB_1 / 2.8.4 |
|---|---|
| createScene(NxScene* game, desc) | GRB createScene(NULL interop, desc: gravity, iterations, grid cell size) + register a 2.8.1 event queue on the game scene (NpScene slots 165-167) |
| interop(): records 0x01/0x02/0x47/0x48 (statics) | GRB statics: box/sphere/capsule/plane direct; triangle meshes re-cooked by 2.8.4 cooking with GRB's recipe; batch adds (each mesh static rebuilds GRB's triangle grid) |
| interop(): record 0x35 (dynamic CPU actors) | GRB kinematic actors, pose set each frame (**untested in GRB**) |
| registerConvexMesh(desc) -> index | 2.8.4 cookConvexMesh + createConvexMesh (works in grbtest) |
| createActor (box / convex shapes) | GRB createActor (works for 3000 convex debris) |
| simulate / fetchResults | GRB slot 141/143 (runs on its own thread too) |
| actor pose / velocity / addForceAtPos / state | GRB NxActor-style slots (**velocity and force untested**) |
| shapes: getGlobalPose, userData +44, owner +08 | own wrapper objects holding the GRB shape |

Open items before writing it: (a) GRB kinematic actors + set pose / velocity / addForceAtPos in
the harness; (b) what RRB's "spacing" (0.25) and sceneDesc +10/+14/+18/+1C mean on GRB (sphere
particle spacing for RRB's own collision; GRB uses real hulls, so maybe unused); (c) filter ops
/ groups masks; (d) the PhysX proxy can register its own event queue the same way, which gives
milestone (2) (log Batman's real statics/debris) almost for free.

## GRB_1 kinematics, velocity and forces: all work (2026-12-07)
`grbtest kine 0 0 0.5 0.025` (output `grb-harness\kine_gpu.txt`): 14/14 checks pass, 0 failed
kernel launches, ~5 ms/step.
- **GRB_1 actor vtable** (live at GRB+14EA60, no RTTI) follows NxActor 2.8 order exactly (slot 0
  dtor): 9 getGlobalPose, 13 moveGlobalPose, 17 createShape, 18 releaseShape, 19/20
  getNbShapes/getShapes, 21/22 set/getGroup, 25-27 actor flags, 29 isDynamic, 45/46 set/getMass,
  56/57 set lin/ang velocity, 58/59 get lin/ang velocity, 68 addForceAtPos(force*, pos*, mode,
  wake) (ret 10h), 69-71 the local variants, 72-75 addForce/LocalForce/Torque/LocalTorque, 80
  isSleeping, 87 wakeUp, 89/90/91 raise/clear/readBodyFlag, 99 linearSweep (stub). Mutators
  queue commands (moveGlobalPose = cmd 0x34, body flags = 0x2D) applied at the next simulate.
  Stubs: moveGlobalPosition/Orientation (14-16), setMaxAngularVelocity/CCD/momentum (60-65),
  saveToDesc, setName, dominance groups.
- **Kinematics:** NxBodyDesc flags (+6C) 0x80 at creation makes a kinematic (readBodyFlag
  says so, isDynamic 1). moveGlobalPose each step: pose error 0.0000 over a 4 s, 3 m/s sweep; it
  pushes all 5 cubes in its path; a kinematic platform ignores gravity and the cube landing on
  it (cube rests at 2.300 = top + 0.25 - 2 x skin). raiseBodyFlag(0x80) on a live dynamic box
  also works (lifted exactly 1 m), but readBodyFlag keeps reporting the creation-time state.
- **Velocity:** setLinearVelocity (2, 3, 0) -> (2.00, 2.67, 0) after one step (gravity), cube
  flies. getLinearVelocity returns the last simulated value: a set isn't visible until the next
  step (fine for Destructible's read-clamp-write).
- **addForceAtPos(NX_IMPULSE = 1):** gravity-free (NX_BF_DISABLE_GRAVITY honoured) 2 kg cube,
  impulse (0, 0, 1.5) at +0.2 m: lin 0.750, ang 3.600 rad/s, both exact (r x J / I).
- **GRB clamps spin at a fixed 7 rad/s** (PhysX's default) and ignores the body's
  maxAngularVelocity (+64) and setMaxAngularVelocity (stub). Fast-spinning debris will look
  calmer than PhysX/RRB would make it, unless RRB has the same cap (unknown).
- So every RrbActor call APEX makes has a direct GRB_1 equivalent: RRB slot 10 getGlobalPose ->
  9, 11 getLinearVelocity -> 58, 6 setLinearVelocity -> 56, 8 addForceAtPos -> 68, 3/4
  create/releaseShape -> 17/18, 1/2 -> 19/20, kinematic proxies (interop record 0x35) -> desc flag
  0x80 + moveGlobalPose (13).

## Replacement RRB.dll v0.1: works in the harness, 26/26 (2026-12-07)
Source `ArkhamPhysXFix\rrb-bridge\`: `rrb_bridge.c` + `RRB.def` -> `out\RRB.dll` (exports
PrbCreatePhysicsSDK / PrbReleasePhysicsSDK, cdecl); `rrbdrive.c` -> `out\rrbdrive.exe` (driver);
`build.cmd` builds both. Run `out\rrbdrive.exe [RRB.dll] [seconds]`; exit code = failed checks.
The DLL logs to `RRB-bridge.log` next to itself.
- **Backend:** PrbCreatePhysicsSDK loads the 2.8.4 cooking DLL (`PhysXCooking284.dll` next to
  RRB.dll, or env RRB_COOKING284), the 2.8.4 core (Engine\549B931E903E, env RRB_PHYSXCORE284),
  NpCreatePhysicsSDK(0x02080400), GRB_1 (env RRB_GRB_DLL) with its NxGetCookingLib import patched
  to the 2.8.4 cooking interface, then GrbCreatePhysicsSDK(heap = desc[0] MB, temp 64 MB).
  Any failure -> returns NULL + err 1 (APEX should then fall back to the CPU, as it does today).
- **createScene(game NxScene, desc):** GRB scene with gravity from the desc, triangle-grid cell =
  desc +0C (0.25), iterations = desc +18 (4), max velocity min(desc +1C, 1000), skin 0.01
  (env RRB_SKIN / RRB_CELL / RRB_ITERS), friction 0.5/0.6 into GRB material 0; registers the
  2.8.1 event queue (NpScene slot 165) on the game scene.
- **Actors:** RrbActorDesc -> GRB actor (box, convex by registerConvexMesh id). Mass 0 (Particles)
  -> density x volume; inertia from the box / hull half extents. Kinematic (body flag 0x80),
  no-gravity (0x01), getType 2 (desc flag bit 0) kept. Actors created / released between simulate
  and fetchResults are queued and applied right after fetch. Shapes are our own 0x58-byte
  objects with owner at +08 and userData at +44 (Destructible pokes them directly).
- **Interop (RrbScene slot 8, after fetch):** walks the queue: 0x00 gravity; 0x01 createActor ->
  GRB static, or a kinematic proxy for a CPU dynamic (trigger / disable-collision shapes and
  NX_AF_DISABLE_COLLISION actors skipped; plane/sphere/box/capsule direct; 2.8.1 convex and
  triangle meshes -> saveToDesc (slot 0) -> re-cooked on 2.8.4 with GRB's recipe, cached per mesh);
  0x02 release; 0x35 kinematic proxies follow the CPU poses (moveGlobalPose); 0x47/0x48 shape
  add/remove. Then clearQueue (slot 166). releaseScene unregisters (slot 167).
- **Measured fixes:** GRB lets resting bodies sink 2 x skin width (0.025 -> 5 cm; so default skin
  0.01 -> 2 cm). GRB silently drops NX_VELOCITY_CHANGE (2) in addForceAtPos (impulse works), so
  the bridge mass-scales modes 2/4 to impulse and 5 (acceleration) to force.
- **Driver checks (all pass, ~4 ms per frame incl. the CPU step):** 25 Particles boxes rest on
  the mirrored CPU ground box (0.080 = 0.1 half - 2 cm); 12 Destructible convex chunks rest
  (0.230); 5 boxes rest on a 2.8.1-cooked CPU triangle-mesh floor (0.580); a box rests on a
  2.8.1-cooked CPU static convex cube (1.080); a CPU dynamic sliding at 2 m/s (gravity off) pushes
  6 GPU boxes through its kinematic proxy; RRB kinematic moved by setGlobalPose; getType 1/2;
  getInvMass; actor created + one released while GRB steps; getNbActors; shape +08/+44 fields
  and getGlobalPose; addForceAtPos velocity change -> vy 2.84 (3 - g/60); releaseActor;
  releaseScene. The game's 2.8.1 PhysXCooking.dll and the 2.8.4 one (same file name) coexist.
- **Same limit as the original RRB:** only CPU actors created after createScene are mirrored
  (a pillar created before is ignored). APEX creates the RRB scene at scene setup, before the
  level streams in, so this should not matter in game.
- **Not done / untested:** force fields (0x08/0x09, 0x83/0x84), collision filtering (groups,
  groupsMask, filter ops 0x1B-0x1E, RrbScene 20-23 are stored only); heightfields and wheels
  skipped; RrbShape set*Pose only stored locally; rotated poses through QuatToMat34 / Mat34Mul
  assume row-major NxMat33 (only identity rotations were exercised); each mesh static added
  mid-level rebuilds GRB's triangle grid (+11-35 ms hitch); multiple shapes per RRB actor
  untested; GPU heap sizing for ~3000 debris actors in game unknown.

## First game run (v0.1, 2026-12-07 13:57-14:06) and v0.2
Log kept as `rrb-bridge\game-run-v0.1.log`; the user's video showed debris hanging still in mid-air
during Scarecrow 2.
- Worked: backend up, 4 scenes, gravity (0, 0, -30) (Z up; GRB handles it, checked with ZUP=1 in
  the driver), PhysXgrbSpacing 10 -> grid cell 10, ~1,800-2,200 mirrored statics, ~400-660 kinematic
  proxies, up to 1,878 RRB debris actors, simulate->fetch ~14 ms. One 32 s simulate->fetch gap
  at 14:05:09-14:05:51 when ~1,900 debris spawned (cause unknown).
- Crash (caught): GRB+93bbd writes through NULL in moveGlobalPose (actor slot 13) when record 0x35
  is applied before the GRB scene has ever stepped (APEX calls interop with no simulate on short-lived
  scenes). The single __try then dropped the rest of every frame's records. v0.2: 0x35 skipped until
  the first fetch; each record has its own __try.
- **Likely cause of the hanging debris: no collision filtering.** UE3 sets every shape's NxGroupsMask
  (bits0 = own channel, bits2 = channels it blocks) and the scene filter (OR, OR, SWAP_AND; true;
  0; 0) - exactly what APEX passes to RrbScene 20-23. v0.1 dropped the masks, so in GRB every
  player-only / camera / blocking volume became solid for debris. **GRB_1 implements the PhysX
  filter** (scene slots 55 setFilterOps, 56 setFilterBool, 57/58 setFilterConstant0/1, stored at
  scene+EC4/ED0/EA4/EB4 and read again at GRB+1095D9; 47 setGroupCollisionFlag is an empty stub).
  Proven in the driver: with the filter forwarded and zero masks nothing collides at all; with
  UE3-style masks everything lands and a player-only volume lets debris through.
- v0.2 (`BRIDGE_VERSION 0.2.0`): forwards 20-23 to GRB 55-58; copies the 2.8.1 shape desc
  groupsMask (+58) into mirrored shapes and RrbActorDesc +50 into every debris shape; hull centre
  used as the centre of mass for single-chunk actors when APEX gives none (no visible effect in
  the driver: GRB seems to compute it); zero massLocalPose rotation -> identity. Env RRB_NOFILTER /
  RRB_NOCOMFIX switch these off. Diagnostics: first 25 RRB actor descs, convex hull extents and
  centres, per-scene table of shape kinds (static / kinematic / debris x type x group x mask, count,
  largest extent), and every 600 frames: debris sleeping / still / mean speed / z range, API call
  counts (incl. while stepping), queue record type counts. Driver: 28/28.

## Second game run (v0.2, 2026-12-07 14:17): R6025 crash, fixed in v0.2.1
14 s after loading, the game died with "R6025 pure virtual function call". The proxy log showed
the same GRB+93bbd write-through-NULL, now every frame, from record 0x35 with the scene well past
its first step. Real cause: **GRB queues every actor call (moveGlobalPose = slot 13, also setPose 5,
setLinVel 56, ...) as a 0x210-byte command in a per-frame buffer that only its simulate drains.**
GRB+114440 grows it by doubling (GRB+1E20); at 0x1FFFFF entries (1.1 GB) the allocation fails and
the memcpy writes to NULL. APEX calls interop every CPU step even when it isn't stepping GRB
(here the CPU scene sub-stepped at ~700 Hz, dt 0.0014, with "disable GRB" logged), and the bridge
issued one move per kinematic proxy per call: ~100 proxies x 700 Hz filled 1 GB in ~14 s. The
v0.1 "crash before the first step" was the same thing. After repeated failures GRB's state broke
and the process died with R6025.
- v0.2.1: record 0x35 only stores each proxy's latest pose (Mirror.target); ApplyMoves issues one
  moveGlobalPose per proxy just before each GRB simulate (still none before the first step, which
  keeps the targets), each under __try. Stats line: "kinematic moves N (failed, steps held)".
- Driver check 29: 40,000 CPU steps + interop with GRB idle: v0.2.0 grows private memory 66 MB,
  v0.2.1 0 MB. Driver 29/29 (also on the installed copy).
- The crash run's bridge log was overwritten by the driver run on the installed copy (the driver
  writes RRB-bridge.log next to the DLL it loads): copy `Binaries\RRB-bridge.log` away first.

## Third game run (v0.2.1, 2026-12-07 14:24-14:27): debris had no gravity; fixed in v0.2.2
Log: `rrb-bridge\game-run-v0.2.1.log`. No crash; up to 1,538 debris, simulate->fetch ~15 ms,
0 queue errors, ~400 kinematic moves per step. But the debris never settled: after 60 s only 23 of
244 asleep, mean speed still 1.3, z range -31..157.
- **Cause (the real one behind v0.1's "hanging debris" too): every debris RrbBodyDesc has flags
  0x901** = NxBodyDesc default 0x900 + bit 0 NX_BF_DISABLE_GRAVITY. The bridge passed bit 0 on,
  and GRB honours it (driver: a box with 0x901 hangs at exactly its start height). The original
  RRB createActor (0x10051CA0) only stores (body.flags & 1) | (desc.flags & 1 ? 2 : 0) in its own
  per-body flag word; the game's debris falls under scene gravity there.
- v0.2.2: bit 0 ignored (env RRB_BODY_NOGRAVITY restores the old mapping); "options:" line says so.
- Ruled out with new driver checks: rotations. Static NxMat34 (memcpy) and the 0x35 quaternion ->
  matrix path both match 2.8.1 (CPU box and GRB box land on a plank rotated 40 deg about y, as a
  static and as a CPU dynamic seen through its kinematic proxy). NxMat33 is row-major.
- First RRB actor descs (debris): 1 convex shape at identity local pose, actor pose = the whole
  destructible's pose, mass 0 / density 125, massLocalPose = principal axes + hull centre,
  groupsMask 02000000 / 02482065 (or 02482865). Driver: 32/32.

## Fourth game run (v0.2.2, 14:37-14:39) and rollback to the CPU build
Log: `rrb-bridge\game-run-v0.2.2.log`. Debris now fell and slept (343 of 800 asleep 20 s in),
but the user judged it more broken: in the Scarecrow dream sequence the debris is meant to float,
so the no-gravity flag (0x901) is probably intended there and v0.2.1's floating was right for that
scene. What was still wrong in v0.2.1 is unknown (no recording of that run).
**At the user's request the GPU bridge was removed (14:40):** `Binaries\RRB.dll` = original again
(md5 119d48d5...), `PhysXCooking284.dll` moved to `rrb-bridge\`, last bridge log moved to
`rrb-bridge\RRB-bridge-last.log`. The game is back on the CPU build (proxy v0.13.0).
To retry later: install `rrb-bridge\out\RRB.dll` (v0.2.2; run with env RRB_BODY_NOGRAVITY=1 for
v0.2.1 behaviour) and copy `PhysXCooking284.dll` back into `Binaries\`. Open questions if resumed:
whether RRB really applied gravity to 0x901 bodies (maybe the game only sets bit 0 in floating
scenes), force fields (not implemented), the 32 s stall seen in v0.1.

## Next milestone
(1) dual core: DONE. (3) RRB<->APEX map: DONE (parts 1-3 + bridge design above).
(4) GRB kinematics / velocity / forces: DONE (above). (5) replacement RRB.dll v0.1: DONE in the
harness (above).
(6) in-game test: INSTALLED 2026-12-07 13:55 (original in `ArkhamPhysXFix\original-backup\RRB.dll`,
bridge in `Binaries\RRB.dll`, The Swarm's cooking as `Binaries\PhysXCooking284.dll`;
bPhysXuseGRB=True, PhysXgrbSpacing=10 already in the config). Read `Binaries\RRB-bridge.log`
after the user plays (the Scarecrow 2 pile-up is the test).
(2) log Batman's real statics/debris: the bridge log now covers most of this (mesh conversions,
per-600-frame scene stats); extend if needed.

Tools: tools\*.py (pefile; disassembly via VS dumpbin /disasm with MSYS_NO_PATHCONV=1).
