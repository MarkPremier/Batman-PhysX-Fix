# Arkham Asylum PhysX Fix: handover

**Current state (2026-12-16).** Proxy v0.18.1 and bridge v0.4.9 are installed and published as the pre-release
`v0.18.1-bridge0.4.9`. New since `v0.16.1-bridge0.4.6`: cloth damping fix (0.17.0), thicker smoke (0.18.0), profiler name fix
(0.18.1), real-time debris speed above 64 fps (bridge 0.4.8) and the shape cache (bridge 0.4.9). All have had at least one clean
game run; the smoke change was played with one of its six effects (cave fog). `KeepWeightlessDebris=1` as before.
Open: the remaining stutters are mostly waits in the NVIDIA driver (last section).

State as of 2026-12-07 16:15: **GPU bridge work SHELVED ("put this on ice")** after the v0.3.1 run still looked
glitchy. v0.3.1 stays installed as `Binaries\RRB.dll`; the user chose to keep it while the work is shelved.
See the last two sections ("v0.3.0 game run and bridge v0.3.1", "v0.3.1 game run and SHELVED") for
where it stands and what to try next. Earlier state lines:
State as of 2026-12-07 16:00: **GPU bridge v0.3.1 is installed** (fixes v0.3.0's "debris balls up at once").
Below, the v0.3.0 notes still apply.
State as of 2026-12-07 15:46: **GPU bridge v0.3.0 is installed** (`Binaries\RRB.dll` + `Binaries\PhysXCooking284.dll`)
next to the **v0.16.0** proxy (`Binaries\PhysXLoader.dll`, `[Diagnostics] DebrisLog=1` still on in the installed ini).
v0.3.0 applies the game's PhysX 2.8.1 force fields to the GRB debris and honours the debris no-gravity flag, so the
Scarecrow dream-sequence debris should behave like the CPU reference. It passed the offline force-field test against
real PhysX 2.8.1 (`tests\fftest.cmd`) and the bridge driver 38/38, also on the installed copy. **Not yet run in game.**
Undo: copy `original-backup\RRB.dll` over `Binaries\RRB.dll` and delete `Binaries\PhysXCooking284.dll`.
v0.13's Morgue crash fix (see "Morgue crash" below) passed its unit test but hasn't been run in game yet.

## What the user wants (hard rules)

- Fix Batman: Arkham Asylum GOTY's PhysX problems while **GPU PhysX stays on High**. Never suggest
  PhysX Off/Normal or lower settings as a fix. The user rejects those outright. The model to follow is
  the Cryostasis fix: a proxy `PhysXLoader.dll` that logs, finds the root cause and patches it.
- The original complaints:
  1. Frame-rate collapse in Scarecrow's 2nd nightmare. A debris pile-up near the end grows from
     577 to ~3300 dynamic actors.
  2. A crash when leaving the Morgue after Scarecrow 1. It has **never reproduced** since work began.
  3. Floating paper and debris. The user has now **dropped this** ("forget the paper thing").
- Saves: the user makes their own saves. Don't back up the autosave. Don't restore or overwrite
  save slots unless asked.
- The user tests in game and says "Done, read the log". Read the whole run, not just the last
  minute (see "Reading the log" below).

## Files

| Path (game root = `P:\SteamLibrary\steamapps\common\Batman Arkham Asylum GOTY`) | What |
|---|---|
| `ArkhamPhysXFix\physxloader_proxy.c` | The whole proxy (~2650 lines, C, MSVC x86) |
| `ArkhamPhysXFix\hull_sse.h` | v0.9 SSE convex-hull projection patch (also used by the unit test) |
| `ArkhamPhysXFix\quickload_fix.h` | v0.13 Morgue crash fix (QuickLoad allocator thread check), shared with its unit test |
| `ArkhamPhysXFix\tests\` | `debristest.c` + `debristest.cmd` (v0.14 debris log: builds a fake `ShippingPC-BmGame.exe` in `tests\debris-run\`, runs it against the built proxy; check `tests\debris-run\ArkhamPhysXFix.log`), `qltest.c` (QuickLoad fix against the real `Binaries\PhysXExtensions.dll`; build with `build_qltest.cmd`), `hulltest.c` (hull patch against the real PhysXCore), `fftest.c` + `fftest.cmd` (bridge v0.3 force-field evaluator `rrb-bridge\forcefield.h` against real PhysX 2.8.1 fields; builds into `tests\ff-run\`, prints PASS/FAIL) |
| `ArkhamPhysXFix\physxloader_proxy.def` | Export forwards |
| `ArkhamPhysXFix\ArkhamPhysXFix.ini` | Settings, copied next to the DLL |
| `ArkhamPhysXFix\build.cmd` | Build script. Output: `ArkhamPhysXFix\PhysXLoader.dll` |
| `ArkhamPhysXFix\grb-bridge\` | Research for the long change (see below): `NOTES.md`, kernel/vtable dumps, `tools\*.py` |
| `ArkhamPhysXFix\grb-harness\` | GRB go/no-go tests: `jittest.c` (CUDA module JIT), `grbtest.c` (`grbtest [boxes|cubes|debris|level] [actors] [steps] [friction] [skin] [gpu|cpu] [mesh cells]`: standalone GPU scene, same scene on the 2.8.4 CPU SDK with `cpu`; env SUBSTEPS, GRBCELL, PHYSXCORE, DUMPMESH, WHOFELL), `findslot.py` (vtable slot from an error-string xref), `build.cmd <name>`, `cdis.py`/`dumpall.py` (capstone disassembly), `grb1_dis.txt` (full GRB_1 disassembly, 14 MB), `modules\` (extracted fatbins) |
| `ArkhamPhysXFix\save-backup\` | Old slot backups from 2026-12-06/07 (`Save2-autosave-0001.sgd` = checkpoint just before the pile-up) |
| `Binaries\PhysXLoader.dll` + `Binaries\ArkhamPhysXFix.ini` | Installed copy |
| `Binaries\ArkhamPhysXFix.log` | Run log (appends; ~4 MB now) |
| `Binaries\ArkhamPhysXFix_prof.txt` | Deep CPU profile written in heavy PhysX seconds |
| `Binaries\ArkhamPhysXFix_crash_1..3.dmp` | **Junk.** v0.8 false positives (profiler AVs that were caught). Safe to delete; the user was given the command but hasn't run it |

How the proxy works:
- The game loads `PhysXLoader.dll` from the exe folder first, so the proxy sits there.
- It loads NVIDIA's real loader from `C:\Program Files (x86)\NVIDIA Corporation\PhysX\Common\` and
  forwards all 10 exports.
- The game's core is **PhysXCore 2.8.1.58** at
  `C:\Program Files (x86)\NVIDIA Corporation\PhysX\Engine\v2.8.1\PhysXCore.dll`. Its preferred base
  is 0x10000000 and it gets ASLR-relocated. All patches are RVA-based and byte-signature checked.
  If the signature doesn't match, the patch is skipped and the log says so.

Uninstall: delete `Binaries\PhysXLoader.dll` and `Binaries\ArkhamPhysXFix.ini`. The game never
shipped its own loader in `Binaries`; without the proxy it uses NVIDIA's system loader.

## Build and install

1. Make sure the game isn't running: `Get-Process ShippingPC-BmGame`.
2. Build from PowerShell. The vswhere "not recognized" line it prints is harmless:
   ```
   cmd /c "`"P:\SteamLibrary\steamapps\common\Batman Arkham Asylum GOTY\ArkhamPhysXFix\build.cmd`""
   ```
3. Copy `ArkhamPhysXFix\PhysXLoader.dll` and `ArkhamPhysXFix\ArkhamPhysXFix.ini` to `Binaries\`.
4. Bump `FIX_VERSION` in the .c for every build. The log's "game started" line shows it.

Toolchain: VS 2026 Community (18). The 2019 BuildTools install has no C++ tools.

## What is active now (v0.14.0, ini defaults)

| Feature | ini key | Default | Effect |
|---|---|---|---|
| Logging, error capture, crash dumps (max 3), module list | always | on | PhysX errors/asserts de-duplicated with counts; exceptions get module+offset, a stack and a minidump |
| Assert → continue | always | on | If PhysX asserts and the game answers "breakpoint" (int3 = instant crash in shipping builds), the proxy answers "continue" and logs it |
| CPU worker threads | `[PhysX] CpuWorkerThreads` | 0 in the INIs and in proxy v0.16.1 when the key is missing. See "A/B run 2" | Sets NX_SF_ENABLE_MULTITHREAD + internalThreadCount on software scenes in createScene |
| Fast lost-pair lookup (v0.6) | `[PhysX] FastPairLookup` | 1 | Patches RVA bf7c4/bf864. PhysX 2.8.1 scanned every broadphase lost pair for every interaction (O(N×M), the real pile-up hot spot). Replaced with a per-thread hash; same result. Unit test: 6M queries, 0 mismatches |
| SSE hull projection (v0.9) | `[PhysX] FastHullProjection` | 1 | jmp at RVA 206a64 (brute path of 2068a0, hulls under 32 vertices). Bit-identical under x87 PC24, 2.15× faster per call. Test: scratchpad `lptest\hulltest.c` |
| QuickLoad allocator thread fix (v0.13) | `[PhysX] QuickLoadThreadFix` | 1 | Morgue crash fix: points PhysXExtensions.dll's `GetCurrentThread` import (IAT RVA 1b008, used only by QuickLoad) at a function that returns the real thread ID, and patches allocator vtable slots 2/3/4 (RVA 1b708..1b710) to fall back to the normal heap when the load arena is full. Logs "QuickLoad: ..." lines on changes |
| Debris / force-field log (v0.14) | `[Diagnostics] DebrisLog` | 0 in code, **1 in the installed ini** | Registers on PhysX 2.8.1's hidden event queue (NpScene slots 165-167, the one RRB.dll uses) and hooks SDK releaseScene (slot 5) to unregister. Logs the first 12 APEX debris actors (groupsMask bits0 0x02000000) and 8 other dynamics per scene with body flags (0x901 = NO GRAVITY), mass, damping, masks, forceFieldMaterial; raw dumps of every force field, its kernel and include shapes; a 1 s "debris scene ..." line classing moving debris by measured acceleration (free fall / weightless / other) split by the no-gravity flag; event-record counts every 60 s and at scene release. Read-only |
| Multi-SAP broadphase (v0.4) | `[Broadphase] MultiSAP` | 0 | **Tested, rejected.** No speed-up, and debris landed in the wrong place |
| Scene step timing, per-thread wait sites, GPU engine % (PDH), disk reads | always | on | One "physx step" line per scene per second, plus a profile when PhysX is heavy |
| Deep profile file (v0.8) | always | on | `ArkhamPhysXFix_prof.txt` for heavy seconds |
| Paper/cloth diagnostics (v0.10/v0.12) | `[Paper] Diagnostics` | **0** | Raycast measurements of fluid particles and cloth sheets. Off since v0.12.1 |
| Fluid collision-distance cap (v0.11) | `[Paper] MaxCollisionDistance` | **0** (off) | See "Floating paper" below. Off since v0.12.1, at the user's request |

Separate from the proxy:
- `UserEngine.ini` (UTF-16 LE) in `OneDrive\Documents\Square Enix\Batman Arkham Asylum GOTY\BmGame\Config`.
- PhysX heap was set to 256 and the mesh cache to 16 earlier.
- The backup is `UserEngine.ini.bak-physx`.

## Results so far

### Pile-up slowdown (Scarecrow 2, ~4 s before the nightmare ends)

| Version | Steps/s during pile-up | Notes |
|---|---|---|
| v0.5 (baseline) | 10–22 | dt clamped to 0.0417. Sim thread 81% busy in PhysXCore+bf870 (the lost-pair scan) |
| v0.6 | 8–25 | Patch confirmed (skips ~1.6 billion compares/s; results ready in 20–39 ms vs 60–100 ms). That run also had odd 630 ms stalls with idle CPU; never seen again, cause unknown |
| v0.7 | 33–45 | User: "didn't notice slowdown". 25–31 ms frames, max 49 ms |
| v0.8 | 27–38 | Game thread waits 660–690 ms/s in checkResults(block). Sim thread ~19 ms/step, and game and PhysX don't overlap |
| v0.9 | 31–38 | 2068a0 dropped from 18% to under 1%, but the overall gain is within noise. The sim thread now spin-waits on workers (134a10, 13%) |

Remaining exclusive hot spots, all small: 1d4790 ~9.5%, 1c5310 ~9%, 204780 ~8.5%. This is
diminishing returns. The structure is the pile-up's ~3000 convex debris chunks going through
CPU narrowphase (1e14c0 → 1f5f50 → 1f52c0) inside Scene::step (0c1100).

Why it's CPU at all: the game's GPU rigid-body path (APEX_RRB → `RRB.dll`) can't run on this
GPU (RTX 4080 Super), so APEX falls back to CPU rigid bodies for the debris. That's the reason for
the long change below.

### Morgue crash (likely root cause found, fix in v0.13)

It never reproduced in this project's sessions, so the cause was found statically.

**Evidence:**
- A Steam report of the crash ("apex error physx in morgue level", 2015) shows
  "Rendering thread exception: General protection fault!" at APEX_release.dll+aa80.
- Other users report APEX_release.dll faults at +a618 and +ca98.
- All three addresses are the same code: an APEX array shrinking itself.
  `NxGetApexSDK()->vt[0x24]()` gets the allocator, then the code calls `realloc(ptr-0x10, n+0x10)`
  through vtable slot 0x10 and writes the header to the result with no NULL check.
- So the crash happens when the allocator's realloc returns NULL.

**The allocator:**
- The game creates it at ShippingPC-BmGame.exe+640d8b: `NxCreateExtension(2)` in PhysXExtensions.dll
  (ExtensionQuickLoad, 2.8.1, time stamp 4A7C6C02), then vtable slot 3 wraps the game's allocator.
- The game passes the result to NxCreatePhysicsSDK, and APEX takes it via `foundation->getAllocator()`
  (see the NxCreateApexSDK call at exe+640f1c).
- While a level part streams in, QuickLoad goes into "tracking" or "accelerated" mode. In accelerated
  mode malloc and realloc carve from one fixed arena, return NULL when it's full, and realloc doesn't
  copy.

**The bug:**
- The arena mode is meant only for the thread that started it. The check compares
  `GetCurrentThread()` and `GetCurrentProcess()` against stored values.
- Those are pseudo-handles (-2 and -1), identical in every thread, so the check always passes.
- So the rendering thread's APEX allocations go to the load arena during a load. That fits a crash at a
  door that streams the next area in, and the timing anecdotes (which door, PhysX level).

**Unit test (`tests\qltest.c`, real DLL):**
- Original code: a second thread's malloc, typed malloc and realloc all return NULL while the main
  thread is accelerating.
- With the fix:
  - the second thread uses the normal heap;
  - the owner thread still uses the arena;
  - an arena-full realloc falls back instead of returning NULL;
  - normal mode is unchanged.

**Not yet confirmed in game.** The QuickLoad warning strings ("Reallocation during acceleration")
never appeared in any log so far, and no run has crashed. The new "QuickLoad:" log lines will show
whether the game enters the load mode at the Morgue door and how many other-thread allocations the
fix redirected. The crash logging (VEH + minidump + stack) stays armed.

### Floating paper (dropped by the user 2026-12-07)

- **Paper:** a GPU PhysX fluid. maxParticles 32767, restParticlesPerMeter 1.4286, collision
  multiplier 1.0, so it keeps **0.7 units** from every surface. Measured resting at a median
  0.700, which confirms the cause.
- **The cap:** v0.11/v0.12 capped it to 0.1 in createFluid. On another fluid it worked exactly
  (rested at 0.100).
- **Not checked:** the paper fluid itself was never seen with the cap. It spawns ~4 s after loading
  the desktop save "Scarecrows Second Nightmare" (Admin_S2).
- **Cloth:** loose sheets at the start of the nightmare are PhysX cloth. The user said they look fine.
- **Now:** everything paper-related is off by default but the code is still there.

## The potential long change: GPU rigid bodies (GRB bridge)

Goal: make the debris run on the GPU, as on 2009 hardware, instead of the CPU fallback. This is
the only route that removes the pile-up cost rather than shaving it. Full notes are in
`ArkhamPhysXFix\grb-bridge\NOTES.md`.

**Why `RRB.dll` can't run:**
- It holds only sm_10/11/20 SASS with no PTX, so there's no JIT for modern GPUs.
- It imports `cudart32_30_9.dll`, which isn't installed.
- `bPhysXuseGRB=True` loads it anyway and fails.

**Dead route:** a fake cudart plus a kernel swap. Only 1 of 35 RRB kernels exists in NVIDIA's
`GRB_1_x86.dll` (Engine\07022E82A068, CUDA 6.5, has sm_52 PTX), and its signature differs.

**Open route:** a full API bridge, i.e. a replacement `RRB.dll` built on `GRB_1_x86.dll`.

- **The RRB side is small and known.** APEX_RRB only calls PrbCreatePhysicsSDK and
  PrbReleasePhysicsSDK; everything else goes through vtables:
  - PrbPhysicsSDK: 8 slots
  - RrbSceneInternal: 28
  - RrbActorInternal: 18
  - RrbShape: 5
- **The GRB_1 side is mapped:** GrbCreatePhysicsSDK, a 2-slot SDK and an NxScene-style scene
  (~190 slots).
- **Blocker:** GRB_1 needs a PhysX **2.8.4** CPU scene as its interop partner. It calls internal
  NpScene slots 80 and 168–170 on it. Batman's 2.8.1 scene has slots only up to 169, and its 168/169
  are different methods.
  - So the bridge would also have to run Batman on a 2.8.4 core, or emulate the 2.8.4 GRB interop
    protocol, which is RTTI-stripped.
  - The public NxScene slots 0–156 line up between 2.8.1 and 2.8.3; descriptor layouts haven't
    been compared yet.
- **Prior art:** github.com/RetardedRooster/bureau-physx-rtx50-fix (The Bureau, which natively
  speaks GRB 1.1). Lessons that carry over:
  - 8 of 22 PTX modules in GRB_1 fail to JIT on current drivers (`cvta.<space>.u32 %r, symbol;`).
    The fix is mov + cvta from a register.
  - GRB_1 rebuilds the static grid on every static add/remove, which causes 30–60 ms stutters.
  - APEX only loads GRB if the two heap sizes total under 512 MB.
- **Size:** multi-day reverse engineering with an uncertain outcome. It's three unknown protocols:
  RRB↔APEX, RRB→GRB scene/actor translation, and 2.8.4 core interop.
- **Go/no-go harness: GO (2026-12-07).** `ArkhamPhysXFix\grb-harness\` (`build.cmd jittest`,
  `build.cmd grbtest`). Nothing in it touches the game install.
  - All 22 GRB_1 CUDA modules JIT from PTX on the RTX 4080 SUPER with 0 failures (no PTX patch
    needed on this card/driver).
  - A standalone GRB scene (no interop CPU scene) simulates on the GPU: ~238 kernel
    launches/step, 0 errors, exact free fall, boxes land on a static ground and collide with each
    other with no interpenetration.
  - Needed: a real PhysX 2.8.4 SDK as GrbCreatePhysicsSDK's first argument (created by loading
    `Engine\549B931E903E\PhysXCore.dll` and calling `NpCreatePhysicsSDK`, because PhysXLoader
    won't map 2.8.4 without a registered app GUID), and a 2.8.4 PhysXCooking.dll for
    `NxGetCookingLib` (none in the PhysX runtime; the harness borrows The Swarm's 2.8.4.6 copy
    from a local The Swarm install).
  - Scene desc +14/+18/+1C are solver iteration counts (0 = no contacts) and +20 is a max-velocity
    clamp (0 = nothing falls). Full field/vtable map in `grb-bridge\NOTES.md`.
  - **Convex debris at pile-up scale (2026-12-07): GPU ~4-5 ms/step vs CPU ~49-58 ms/step.**
    `grbtest debris 3000 600 0.5 <skin> gpu|cpu` drops 3000 cooked convex rubble hulls into a
    6 x 6 m walled bin and runs the identical scene on GRB and on the PhysX 2.8.4.12 CPU SDK. GRB
    stays at ~4-5 ms/step from 8 to 3000 actors (launch-overhead bound, ~346 launches/step,
    0 errors). The CPU climbs to ~49 ms (skin 0.005) / ~58 ms (skin 0.025) once the pile forms,
    which is 10-12x slower. `cubes` mode checks convex rest heights; GPU and CPU agree to 2 mm.
  - Friction works standalone by loading it into GRB's default material 0. Shape material indices
    other than 0 need the interop step's physx->grb table.
  - A skin width of 0.025 is too thick for 15 cm debris. Pieces sink 5 cm into each other on both
    GPU and CPU (it's PhysX behaviour, not a GRB bug); 0.005 piles properly. Worth checking what
    skin Batman's debris actually use.
  - **Triangle-mesh level (2026-12-07): works.** `grbtest level 3000 540 0.5 0.005 gpu|cpu 128`
    puts the pile on a cooked 32k/131k-triangle floor. GRB runs ~4-5 ms/step against 65-77 ms
    on the CPU (~15x), or ~8 ms against ~135 ms with 2 substeps, which stops thin pieces
    tunnelling through the mesh (both solvers tunnel without them).
    Needs GRB's own cooking recipe: per-triangle material indices, heightFieldVerticalAxis 0xFF,
    and a positive grid cell size in scene desc +0C. Otherwise GRB crashes or ignores the mesh.
  - **Stutter confirmed:** each triangle-mesh static added or removed rebuilds GRB's whole
    triangle grid. That costs +11 ms at 65k tris and +35 ms at 262k on the next step. Box statics
    cost nothing. A bridge must batch these rebuilds or replace the grid builder (as the Bureau shim does).
  - **Dual core (2026-12-07): works.** `grb-harness\dualtest.c` runs the game's 2.8.1 SDK
    (stepping a 200-cube scene at 60 Hz on its own thread) and the 2.8.4 core + GRB_1 in one
    process. Over ~11 s: GRB had 1,038,001 kernel launches with 0 failed and kept the same ms/step;
    2.8.1 had 0 errors and 0 failed fetches, with no step gap over 17 ms. Note the 2.8.1 NxActorDesc
    shapes array is at +58 (2.8.4: +5C). Details in NOTES.md "Dual core".
  - **RRB <-> APEX mapped (2026-12-07).** The game uses a small, fully known surface: two exports,
    PrbPhysicsSDK createScene/releaseScene, ~14 RrbScene slots, 8 RrbActor slots, 2 RrbShape slots
    plus two raw fields (shape+08 owner, +44 userData). Users: APEX_Particles (box debris) and
    APEX_Destructible (convex chunks); the exe creates the module when bPhysXuseGRB is on.
    Key finding: RRB sees the level through a **hidden event queue in the game's own PhysXCore
    2.8.1** (non-public NpScene slots 165-167): every createActor/createShape/release is copied
    into it, plus a per-frame snapshot of dynamic actors (mirrored as kinematics). Nothing goes
    back to the CPU scene. So a replacement RRB.dll can run GRB_1 standalone and feed it from that
    queue -- no 2.8.4 interop scene needed. Details and bridge design: NOTES.md parts 1-3.
  - **GRB_1 kinematics / velocity / forces work (2026-12-07):** `grbtest kine` passes 14/14
    (kinematic from desc flag 0x80 follows moveGlobalPose exactly and pushes debris; set/get
    velocity; addForceAtPos impulse exact). Caveat: GRB clamps spin at a fixed 7 rad/s. Every
    RrbActor call APEX makes now has a tested GRB_1 equivalent (NOTES.md).
  - **Replacement RRB.dll v0.1 built and passing in a harness (2026-12-07).** Source and build in
    `ArkhamPhysXFix\rrb-bridge\` (`build.cmd` -> `out\RRB.dll` + `out\rrbdrive.exe`). It loads
    the 2.8.4 core, a 2.8.4 PhysXCooking.dll (`PhysXCooking284.dll` next to RRB.dll; today The
    Swarm's copy on D:) and GRB_1, and mirrors the game's 2.8.1 scene through the event queue.
    `rrbdrive` (a real 2.8.1 CPU scene driven in APEX's per-frame order) passes 26/26: Particles
    boxes and Destructible convex chunks land on mirrored CPU boxes, 2.8.1-cooked triangle meshes
    and convexes; a CPU dynamic pushes GPU debris; kinematics, impulses, getType, create/release
    while stepping. ~4 ms per frame. Two GRB quirks handled: sinking = 2 x skin (default skin
    now 0.01), NX_VELOCITY_CHANGE ignored (converted to impulse). Gaps: force fields, collision
    filtering, rotated-pose math unverified.
  - **Installed in the game 2026-12-07 13:55 (untested in game):** `Binaries\RRB.dll` = bridge
    v0.1 (641,024 bytes), `Binaries\PhysXCooking284.dll` = The Swarm's 2.8.4 cooking DLL. The
    original RRB.dll (5,064,000 bytes) is in `ArkhamPhysXFix\original-backup\RRB.dll`. The
    installed copy passed the driver 26/26. Config already has bPhysXuseGRB=True and
    PhysXgrbSpacing=10 (-> triangle-grid cell size). Log: `Binaries\RRB-bridge.log`.
    **Undo:** copy `original-backup\RRB.dll` back over `Binaries\RRB.dll` and delete
    `Binaries\PhysXCooking284.dll` (the original never loads anyway: missing cudart32_30_9).
  - **First game run with v0.1 (14:00-14:06):** the GPU path ran (up to 1,878 debris, ~14 ms per
    step) but debris hung still in mid-air (user's video). Likely cause: v0.1 ignored the game's
    collision channels (NxGroupsMask), so player-only / blocking volumes trapped debris. GRB_1
    supports PhysX's groups-mask filter (proved in the driver). Also fixed a caught crash in GRB
    moveGlobalPose before the first step. **v0.2 installed 14:16** (driver 28/28, untested in game)
    with filtering + much more logging. Log of the v0.1 run: `rrb-bridge\game-run-v0.1.log`.
    Details: NOTES.md "First game run".
  - **v0.2 game run (14:17): R6025 "pure virtual function call" after ~14 s.** GRB buffers every
    actor call until its next simulate; APEX calls interop every CPU step even while GRB isn't
    stepping, and the bridge sent a move per kinematic proxy per call, so the buffer reached 1 GB
    and an allocation failed. **v0.2.1 installed 14:24:** proxies move once per GRB step to their
    latest pose. Driver 29/29 (new idle-GRB check: 0 MB growth vs 66 MB in v0.2.0). Details:
    NOTES.md "Second game run". The driver overwrites `Binaries\RRB-bridge.log` when run on the
    installed copy: save the game's log first.
  - **v0.2.1 game run (14:24): no crash, debris still wrong.** Real cause, also behind v0.1's
    hanging debris: APEX sends every debris body with flags 0x901, and bit 0 is PhysX's "disable
    gravity". The bridge passed it to GRB, so no debris had gravity. The original RRB ignores it
    for gravity. **v0.2.2 installed 14:33** ignores it too. Driver 32/32 (new: a 0x901 box falls;
    rotated statics and kinematic proxies match the CPU scene). Log of the run:
    `rrb-bridge\game-run-v0.2.1.log`. Details: NOTES.md "Third game run".
  - **v0.2.2 game run (14:37): debris fell and slept, but the user found it more broken** (in the
    dream sequence the debris should float, so the no-gravity flag is probably intended there).
    **The user chose to go back to the CPU build: the bridge was removed at 14:40.**
    `Binaries\RRB.dll` is the original again and `PhysXCooking284.dll` was moved to `rrb-bridge\`.
    The bridge source, v0.2.2 build (`rrb-bridge\out\RRB.dll`) and driver stay for a later retry;
    see NOTES.md "Fourth game run".

Smaller alternative if the user only wants more CPU speed:
- Rebalance the work between the sim thread and the workers. 134a10 is a spin-wait, so the sim
  thread waits on workers.
- Or SSE-rewrite the next hot spots (1d4790, 1c5310, 204780).
- Expect single-digit-percent gains each.

## Reading the log

- Each launch writes a `---- game started (Arkham Asylum PhysX Fix x.y.z) <exe> ----` line.
  BmLauncher.exe writes one too, so look for the ShippingPC-BmGame.exe line.
- One run can include several level loads. Check every `createScene #N` and `createFluid #N`
  time in the run before concluding anything.
- Pile-up signature: "physx step scene ..." lines with steps/s dropping and "dynamic actors"
  jumping to ~3000. It happens ~4 s before the nightmare scene is destroyed.
- Map profile RVAs to functions with the scratchpad helpers (`dpmap.py`, `core_funcs.pkl`,
  `core_dis.txt`). They're in the old session's temp scratchpad, which may be gone; rebuild them with
  `dumpbin /disasm` on PhysXCore.dll if needed. Profile samples inside the proxy count as
  PhysXLoader.dll.

## Key PhysX 2.8.1 internals used

- **NpScene vtable:** core+306c3c, 170 slots. Hooked slots:
  - 7 createActor
  - 126 createFluid
  - 131 createCloth
  - 140 simulate
  - 141 checkResults
  - 142 fetchResults
  - 112 = raycastClosestShape (ret 20h; hit.distance at +0x24)
- **createScene desc:**
  - bpType at +0x94 (1 = multi-SAP)
  - grid cells at +0x98/+0x9C
  - maxBounds pointer at +0x38
- **NxFluidDesc:**
  - maxParticles +0x40
  - restParticlesPerMeter +0x48
  - collisionDistanceMultiplier +0x58
  - externalAcceleration +0x74
  - particlesWriteData +0xD4
- **NxClothDesc:** meshData at +0x90.
- **Save slots:** `C:\Program Files (x86)\Steam\userdata\<SteamID>\35140\remote\SaveN.sgd` (slot 3 =
  `Save2.sgd`). When restoring, copy the file, then set LastWriteTime to now so Steam Cloud keeps it.
  - Slot 3 was restored from `save-backup\Save2-autosave-0001.sgd` (just before the pile-up) on
    2026-12-07. The restored file's SHA-256 matched the backup.
  - The user's own Scarecrow 2 saves are in the `Second Nightmare` folder on the user's Desktop.

## CPU reference run with the v0.14 debris log (2026-12-07 14:55-14:56, Scarecrow dream sequence)

Log copy: `ArkhamPhysXFix\rrb-bridge\cpu-reference-v0.14.log`. The scene is 3492E000, created at 14:55:28.
- **Every dream debris piece has the no-gravity flag.** That's 2,530 APEX debris actors, all with body flags
  0x901/0x981, groupsMask 0x02000000, convex shapes. On the CPU they really are weightless: only
  ~0.02% of the samples show free fall. So the bridge was right to honour bit 0 (v0.2.1) and wrong
  to ignore it (v0.2.2).
- **13 force fields move the debris.** All were created at 14:55:32.4-32.6, about 5 s before the
  debris. Payload offsets are the desc offsets +4 (there's a vtable at +0): pose +04..+30, coordinates
  +38 (2 = cylindrical for most, 1 = spherical for #3), kernel +70, types +78..+84 = 2/3/3/3, flags +88 = 0x1E0
  (volumetric scaling on all four). Positions are around (396-432, 656, 0-3).
- **The kernel is the game's own code.** It's a custom NxForceFieldKernel subclass whose vtable is at
  0x020B536C in ShippingPC-BmGame.exe .rdata (functions at 0xD6xxxx). Parameters seen in the setKernel
  record 0x87: 18, 1/18, 7.897, 4, 0, inf, 5000, 300, -100. It looks like UE3's tornado/vortex kernel.
- **The core applies the result to every debris piece every frame.** Records 0x66 NpActor[72]
  addForce and 0x68 NpActor[74] addTorque ran ~7.5 M times each over 2,741 frames, which is ~2,750 per
  frame = once per debris piece. Records 0x85 (field setPose) and 0x8B ran 32,916 times = 13 fields x
  2,532 frames, so the fields move every frame. 0x5C setLinearVelocity ran ~784 times per frame.
- **Result:** at any moment ~77% of the moving debris are being pushed and ~23% coast. The mean
  acceleration vector turns around z with a period of ~10 s (swirl). Speed climbs to ~22 units/s and
  stays there. The cloud spreads to z -200..+612 and never settles.
- **Why the bridge looked wrong:** in the v0.2.1 run APEX called RrbActor addForceAtPos 0 times. The
  bridge doesn't evaluate force fields (records 0x08/0x83-0x92), so the GPU debris just coasted.
- **What the bridge would need:** mirror the 13 fields (pose updates via 0x85, include groups via
  0x83/0x8A/0x8B, cylindrical/spherical coordinates, volumetric scaling). Each GRB step it would call
  the game's own kernel for each debris piece on the CPU and apply the force and torque to the GRB
  actor. The kernel's evaluate signature (2.8.1 NxForceFieldKernel) and how the core uses the
  coordinates still have to be confirmed by disassembly.

## CPU run to the end with v0.15 (2026-12-07 15:16:47-15:18:00; log `rrb-bridge\cpu-reference-v0.15.log`)
- **Same 13 fields at the same places.** Kernel classes used: 0x020B536C (tornado, cylindrical, 10 fields)
  and 0x01FC0E94 (spherical coordinates, fields #3/#8/#10). groupsMask bits0 = 2 on all of them, bits2 =
  0x113FD on #3-#5.
- **The fields never change.** No pose change, no kernel byte change and no new setKernel in 73 s. The
  game re-sends setPose (0x85) and setGroupsMask (0x8B) with the same values every frame.
- **Every push on the debris comes from PhysX's field code**: addForce at PhysXCore+13c6aa and addTorque
  (zero torque) at +13c6bd, mode 5 = NX_ACCELERATION, one each per debris piece per step. The game's own
  addForce calls (exe+12c1c1d, +12bbcf8) hit only non-debris actors. APEX_Destructible+50588 calls
  setLinearVelocity on the debris, up to ~95k/s, but falls to ~3k/s at the end.
- **The end (convergence/lag):** from 15:17:47 the game's step dt drops from 0.016 to 0.005/0.003 (slow
  motion). Mean |accel| goes from ~8 to ~33, and at 15:17:49 lost broadphase pairs jump from ~100 to
  6,000-8,000 per update. PhysX steps fall from 62/s to ~21/s: that is the pile-up/lag. The v0.15 cloud
  stats used the whole-cloud centroid, which is dragged around by pieces flying away (z up to 990), so
  they don't locate the pile. v0.16 (installed 15:21) adds a 4-unit grid cluster finder, debris counts
  near each field, and the |v| APEX sets.

## CPU run with v0.16 (2026-12-07 15:24-15:26; log `rrb-bridge\cpu-reference-v0.16.log`)
- **Where the pile forms:** at the two spherical-coordinate fields #8 and #10 (kernel 0x01FC0E94), both at about
  (474.4, 539.5, 85.2). From 15:26:24 there are ~850-1,200 pieces within 40 units of them and up to 18 within 10.
  At 15:26:35-38 the fullest 4-unit cells are all at (474, 534-546, 78-86). Field #12 holds most of the cloud
  earlier (up to ~1,300 within 40 units).
- **Speed:** APEX_Destructible+50588 clamps every debris piece to exactly 24.00 units/s with setLinearVelocity
  (mean |v| before the clamp 25.5-27). Field accelerations average ~34 units/s^2, all mode 5.
- **The lag:** PhysX step dt rises from 0.016 to 0.03-0.04 (61 -> ~23 steps/s), and lost broadphase pairs reach
  ~8,000 per update as the pile packs together.
- **No force-field scaling:** no variety/material records (0x0E-0x11), so the PhysX scale table is all 1.0.
- 0x2F gains 13 records between the last 60 s summary and scene release (one per field?); fields are never
  released with 0x09. Not needed by the bridge (it reads the field list from the scene each step).

## Bridge v0.3.0: force fields (2026-12-07 15:46, installed, not yet run in game)
- **Why the GPU path needs it:** the 2.8.1 field code (NpForceField::update) only pushes 2.8.1 actors; GPU debris
  lives in GRB. Also, on the GPU path the game creates each field with one complete desc: the v0.2.2 game log
  has only the 13 0x08 records, none of the 0x83/0x85/0x86-0x92 records the CPU path sends. So the bridge
  doesn't mirror records: each GRB step it reads the scene's live field list (NpScene slots 16/17) and the field,
  shape-group and shape objects directly (`rrb-bridge\forcefield.h` has every offset, all from PhysXCore 2.8.1
  disassembly; `FfBind` refuses any other PhysXCore build).
- **Semantics, as in PhysXCore 1013BCC0** (reversed by a subagent; details in the scratchpad notes, summarised in
  forcefield.h): point = debris centre of mass; include shapes sphere/box/capsule (convex skipped and logged);
  coordinates cartesian / spherical / cylindrical (toroidal = cartesian for custom kernels); kernel = the game's
  object, evaluate = vt[2]; rigid type 3 + flag 0x100 -> NX_ACCELERATION and force / desc density (125 for the
  dream debris); type 3 without 0x100 -> NX_FORCE; type 2 -> acceleration; type 4 -> skipped. Applied with GRB
  addForce (slot 72) / addTorque (74) before GRB simulate. Body flag 1 (no gravity) is honoured again (env
  `RRB_BODY_GRAVITY` ignores it; `RRB_NOFIELDS` turns the fields off).
- **Groups-mask filter not applied:** with the game's filter (OR, OR, SWAP_AND, true, constants 0, checked by calling
  PhysXCore's own op table) the field masks (2,0,0,0 / 2,0,0x113FD,0) would reject every debris piece
  (0x02000000,0,0x02482065,0), but the CPU runs show every piece near a field being pushed. The bridge log
  counts what the filter would have rejected.
- **Tests:** `tests\fftest.cmd` builds 5 real 2.8.1 fields (custom kernel with the game's interface; capsule, sphere,
  rotated box; shapes from the desc and from getIncludeShapeGroup()->createShape; types 2/3/4; all coordinate
  modes) and 400 bodies, and compares forecast forces with PhysX's own addForce/addTorque records: 2,400
  actor-steps, 0 mismatches, worst relative error 5e-7. Driver `rrbdrive` adds 5 checks (fields in the CPU
  scene accelerating GRB debris: -2 / -4 / +3 m/s^2 exact, 0 for type 4 and outside) and now expects a 0x901
  box to float: 38/38.
- **Bridge log (`Binaries\RRB-bridge.log`):** the field set when it changes (pose, coordinates, type, flags,
  kernel, shapes), then once a second: forces applied, mean |acceleration|, kernel false returns, mask-filter
  rejects, and debris counts within 10 / 40 units of each field, the same counts as the CPU log's "near each
  force field" for comparison. The proxy's DebrisLog still runs alongside.
- **What to compare in game:** the pile at fields #8/#10 near (474, 540, 85) at the end; ~34 mean |acceleration|;
  speed clamped at 24 by APEX (APEX calls the bridge's setLinearVelocity); no lag.

## v0.3.0 game run and bridge v0.3.1 (2026-12-07 15:50-16:00)
- **v0.3.0 run (15:50-15:51; logs `rrb-bridge\game-run-v0.3.0.log` + `-proxy.log`):** user: "not swirling, just
  converging in a ball like at the end". The bridge applied ~7 fields per piece per step (15,202 forces for
  2,172 pieces), mean |a| ~20; within 15 s ~1,200 pieces were within 10 units of fields #8/#10.
- **Cause:** fields #7-#13 are huge (#8 sphere r 244, #10 r 156, capsules r 115-119 / half-height 157) and
  cover the whole arena. PhysX 2.8.1 only lets a field act on shapes that pass the scene's groups-mask
  filter (OR, OR, SWAP_AND; true; 0, 0). Only #11/#12 (mask 2,0,**02000000**,0) meet the debris
  (02000000,0,02482065,0); the others (2,0,0,0 / 2,0,113FD,0) don't. The v0.3.0 notes' claim that the filter
  rejects every field was wrong: it missed #11/#12. Fits the CPU logs: ~1.8 forces per piece per step,
  mean |F| 1.6-4.4 early. At 15:26:33 in the CPU run a third field per piece starts acting (forces/s
  187k -> 280k, mean |F| 17 -> 34): the game switches a field on for the debris (it re-sends
  setGroupsMask, 0x8B, every frame), and that's the end pull into the ball.
- **v0.3.1 (installed 16:00, md5 D403747F...):** FieldsApply skips a field when FfMaskPasses (field's live
  mask at NpForceField+8C, actor mask, RRB scene filter) fails, so a mid-run mask change is picked up the
  next step. The log adds "forces per step by field" (with mean |a|) and a line whenever a field's groups
  mask changes. Env `RRB_FF_NOMASK` brings back the v0.3.0 behaviour.
- **Tests:** `tests\fftest.cmd` now uses the game's filter, the game's field masks via
  NxForceField::setGroupsMask (2.8.1 vtable slot 17, NpForceField vtable PhysXCore+30165C, writes +8C..+98
  and sends 0x8B) and the real debris masks, and switches a field on at step 5. PASS: 151 inside-but-filtered
  pairs, 0 mismatches against real PhysX 2.8.1. rrbdrive 40/40 (adds a masked-off field and one switched
  on by a mask change at frame 10). NpScene 2.8.1 filter slots: 55 setFilterOps, 56 setFilterBool,
  57/58 constants (same as GRB_1).
- **To check in the next run:** the bridge log should show forces only from #11/#12 during the swirl
  (~2 per piece, |a| ~2-4), then a "force field #N groups mask ... ->" line near the end and a third
  field joining. If no mask line appears, the game doesn't switch masks on the GPU path, and the end pull
  won't happen (debris keeps swirling until the level ends).

## v0.3.1 game run and SHELVED (2026-12-07 16:10-16:11)
- **User verdict:** "They still look glitching. Put this on ice for now." The GPU bridge work is on hold.
  Resume only if the user asks.
- **Logs:** `rrb-bridge\game-run-v0.3.1.log` (bridge) and `-proxy.log`. There are two scene loads (16:10:23
  and 16:11:01, so the user restarted once), and the scene was released at 16:11:29.
- **What now matches the CPU reference:** only the swirl fields #11/#12 act (~2 forces per piece per step,
  ~90% of inside-a-field pairs filtered out), mean |a| 1.6-4.4, the same as CPU early on. Later #12's mean |a|
  rises to ~12 (CPU's per-force mean also rises over the sequence).
- **Not seen:** no field groups-mask change lines, so the end-of-sequence switch never showed. The
  run may not have reached the end, or the game doesn't switch masks on the GPU path. Unknown.
- **New in this run:** 25 caught exceptions while handling PhysX event records (18 x 0x47, 7 x 0x01) during
  the first seconds of debris. v0.3.0's run had none. They're caught and the game carried on, but they're
  worth a look first if this resumes.
- **The "glitching" isn't diagnosed yet.** Candidates, in rough order:
  1. the event-record exceptions above (lost actor updates)
  2. APEX's 24 u/s speed clamp (setLinearVelocity) racing with the bridge's step/force timing
  3. GRB contact behaviour with the convex chunks (skin 0.01)
  4. differences in how often forces are applied per frame (bridge: once per GRB step; CPU: every
     2.8.1 substep)
  A side-by-side video of CPU vs GPU would narrow it down.
- **Undo / return to the CPU build:** copy `original-backup\RRB.dll` over `Binaries\RRB.dll` and delete
  `Binaries\PhysXCooking284.dll` (keep the copy in `rrb-bridge\`). The proxy (v0.16, DebrisLog=1) is
  independent; set `[Diagnostics] DebrisLog=0` when the logging is no longer wanted.

## Bridge v0.3.2 (2026-12-07)

- The first v0.3.1 crash dump shows a type-5 GRB convex shape descriptor pointing to
  `8E813568`, which the bridge log identifies as a converted four-vertex triangle mesh.
  The scene's cache was keyed only by the address of the source PhysX mesh. When PhysX
  reused that address, the bridge supplied the old converted object. The createShape
  exception and the createActor exceptions in the proxy log reach the same GRB convex code.
- Both event handlers use `ConvertGameMesh`. The cache now checks the source address, mesh
  type and a hash of the vertex data and, for triangle meshes, the index data. Failed cooks
  are left out of the cache.
- The bridge driver passed 40/40, the force-field test found zero mismatches across 2,400
  actor-steps, and a focused test confirmed that a reused source address with a different
  type or changed vertices is recooked while an unchanged mesh hits the cache.
- Installed `Binaries\RRB.dll` MD5 `423446005A003E9D5C36A18DDE6EBB17`. The v0.3.1 binary is
  in `rrb-bridge\RRB-v0.3.1.dll`. The v0.16.0 proxy and its debris logging remain installed.
- Replay Scarecrow 2 through the end on High and check the whole run for queue exceptions,
  field-mask changes and visible debris glitches. The crash dump confirms the mesh mismatch,
  and the effect of the fix on the visible glitch still needs a game run.

## v0.3.2 replay and bridge v0.3.3 (2026-12-07)

- The v0.3.2 replay was at 16:49–16:50. The debris still swirled incorrectly. Archived logs
  are `rrb-bridge\game-run-v0.3.2.log` and `-proxy.log`. The run logged zero event-queue errors,
  only fields #11/#12 acted on GRB debris, and there was no mask transition before the run ended.
  The GPU cloud's vertical extent at comparable debris counts was smaller than in the CPU reference.
- GRB's fixed 60 Hz step accumulated short frames. At 16.1 ms the first call advanced nothing
  and the next call applied both queued forces in one step. A regression using 16.1, 5 and 3 ms
  reproduced this on v0.3.2. A second check confirmed overlapping fields combine correctly.
- v0.3.3 steps GRB with the elapsed time passed by the game. The new driver passes 42/42,
  including the per-frame velocity check. Motion logging now reports mean dt and moving debris
  speed, count and z range once per 60 frames while fields are active.
- Installed MD5 `F508544C2B6E44BD3A3EAA689FFDCCD5`. Rollback is
  `rrb-bridge\RRB-v0.3.2.dll`. Visual parity and the late pull still need an in-game replay.

## v0.3.3 full replay and bridge v0.3.5 (2026-12-07)

- The 16:54–16:57 v0.3.3 run looked better to the user. Archived logs are
  `rrb-bridge\game-run-v0.3.3.log` and `-proxy.log`. There were zero queue errors. Fields
  #11/#12 drove the early swirl. The masks switched through the later stages and field #8
  switched on at 16:56:53.989. Mean acceleration reached ~34 and over 800 GPU chunks came
  within 40 units of the final pull. The CPU reference and GPU run had different live
  debris counts and vertical spread, so these checks do not establish visual parity.
- During the final pull, the CPU scene averaged 1.6 ms per step for a second, while the
  GPU log stayed at 16.667 ms. APEX_RRB calls simulate with a fixed 1/60. Bridge v0.3.4
  reads the latest CPU step from the verified 2.8.1 NpScene layout. NpScene::simulate
  increments a serial at +4E4 and records elapsed time at +50C. The bridge consumes
  each published step once, with the APEX time as fallback when there is no fresh CPU
  step. When APEX starts GRB first, the CPU time is from the preceding update.
- The review also found that compound CPU actors could leave stale colliders in GRB.
  A mirror tracked only 16 shapes, though GRB received every shape. v0.3.5 keeps a
  growable CPU-to-GPU shape map for both shapes created with the actor and shapes
  added later. The new regression verifies both boxes fall after removal of shapes
  17 and 18. On v0.3.4 both boxes stay on the stale colliders at y=1.080.
- v0.3.5 passed 44/44 driver checks, including the slow-motion and compound-removal
  regressions. The force-field evaluator still agrees with PhysX 2.8.1 on all 2,400
  checked actor-steps. Mass and inertia are still approximate, and the GRB contact
  solver and APEX debris lifetime differences still need in-game comparison.
- Installed `Binaries\RRB.dll` MD5 `BD8FEFB92FD8A3DCF9A47CD5BE1EF1E6`. The previous
  game-tested build is `rrb-bridge\RRB-v0.3.3.dll`. For the next run, load slot 3 on
  High and check the final pull, CPU timing source counts, and debris motion.

## v0.3.5 full replay and bridge v0.3.6 release trace (2026-12-07)

- Logs from 17:09–17:11 are `rrb-bridge\game-run-v0.3.5.log` and `-proxy.log`.
  The GPU ran the scene for 4,888 frames with zero queue errors or caught exceptions.
  Its logged motion windows used CPU timing on 4,439 of 4,440 steps, including the drop
  to approximately 3–4 ms when field #8 switched on. The final pull reached mean
  acceleration 33.517. The GPU peaked at 1,829 dynamic chunks and had 949 at the last
  sample, 912 of them within 40 units of field #8. GPU actor origins reached z=157.3,
  below the CPU fallback's upper envelope. Neither count establishes the stock GPU count.
- The game's APEX_Destructible GPU tick at +509F0 can ask the RRB module to release
  chunks whose owner lookup fails, whose actor reports type 2, or whose reported actor
  position crosses the owner's enabled valid bounds. The CPU path at +50308 checks
  the same valid-bounds flag and limits using centre of mass, and also has per-chunk
  lifetime and distance checks. The original RRB actor type logic agrees with the
  bridge for the flags it supplies. Keep the shipped culling rules while diagnosing
  why chunks reach them at different times.
- v0.3.6 instruments the two known getType calls (+50AE8/+50D9B) by using their owning
  destructible and the pose already returned to APEX. The bridge checks the module
  build and caller bytes, then correlates an observed type/bounds rejection with the
  deferred release for that actor. Logs include per-axis bounds counts, sample poses
  with limits, and an unexplained category. Releases with no shape or the owner
  sentinel are reported separately as observations at release time.
- All 44 driver checks passed. A focused test against the shipped DLL verified the
  signature binding, x86 caller-context wrapper, all six bounds faces, type 2,
  disabled bounds, and stale observations. Installed MD5 `E9A3173E4D4A6E13E2D0175046A435DC`.
  Rollback is `rrb-bridge\RRB-v0.3.5.dll`. The build adds observations only, with
  no changes to the culling rules, force parameters, or saves.

## v0.3.6 full replay (2026-12-07)

- The 17:26–17:28 run is archived in `rrb-bridge\game-run-v0.3.6.log` and `-proxy.log`.
  APEX requested all 1,149 removals in the same frame that its bounds check failed.
  There were zero state-2, missing-shape, owner-sentinel, unexplained releases, or logged exceptions.
  Counts by face: x below/above 345/20, y 52/146, z 3/583. The early top crossings were
  at z=148.24 or 157.04. The later wave was mostly across the low-x face, e.g. x=339.84.
- The live GPU count peaked at 1,871; 998 remained at the last sample. Field #8 activated
  at 17:28:11.787 and the last sample recorded 959 within 40 units, with mean field
  acceleration 33.577. There is no evidence for tuning lifetimes or widening the assets'
  bounds. A stock GPU comparison needs the original trajectories, especially in the swirl.
- Confirmed in the stock code: APEX_RRB +4E2E reads the 1/60 constant and passes it to
  RrbScene::simulate at +4E3B. The legacy RRB +50CF3 stores that argument and +50D3C
  copies it into its simulation submission. The bridge currently substitutes the CPU
  scene's elapsed time when a fresh CPU step is available. This is a specific compatibility
  difference to compare against the stock GPU path, separate from the verified culling rule.

## Bridge v0.3.7 (2026-12-07)

- Using the CPU path as the reference where stock GPU motion is unverified, an asymmetric
  tetrahedron exposed a large difference. At density 125, v0.3.6 estimated mass 450
  from its bounding box while PhysX 2.8.1 calculated 125. The older build also failed
  centre-of-mass and off-centre impulse comparisons.
- `FitCpuMass` creates an isolated, unstepped CPU PhysX 2.8.4 scene on demand. For
  density-derived convex RRB actors it reads mass, local mass pose and principal inertia
  from a temporary actor using the cooked GRB shapes. PhysX 2.8.4 matched 2.8.1 on the
  test chunk (mass and centre of mass to displayed precision, principal inertia within
  0.00002). The regression covers the installed GPU backend as well as the CPU API.
- Uses the APEX CPU chunk defaults of 0.01 linear damping and zero angular damping for
  these chunks. Explicit-mass bodies retain the prior path. The bridge logs CPU mass
  calculation and fallback counts at scene release. The force and culling rules are unchanged.
- 48/48 driver checks passed, including mass, both impulses and a one-second coast.
  The force-field evaluator had zero mismatches over 2,400 actor-steps. A synthetic
  benchmark computed 2,500 mass-property sets in about 7 ms total on this machine.
- Installed `Binaries\RRB.dll` MD5 `5440F8DFA7639759CF6422E21DE5635E`.
  Rollback is `rrb-bridge\RRB-v0.3.6.dll`. No save changes. Compare a full replay's
  release counts, cloud spread and final pull against v0.3.6. The isolated tests do
  not establish identical full-scene contact dynamics or visual parity.

## v0.3.7 full replay (2026-12-07)

- Archived bridge and proxy logs in `rrb-bridge\game-run-v0.3.7.log` and `-proxy.log`.
  The scene ran 4,988 GRB frames with zero bridge queue errors and zero exceptions.
  All 2,097 created chunks used CPU-calculated mass properties, with zero estimates.
- Compared with v0.3.6, peak live GPU chunks were 1,860 vs 1,871, highest z was 157.4
  vs 157.3, recorded bounds releases were 1,054 vs 1,149, and last live counts were
  1,043 vs 998. All releases in both runs came from APEX's bounds. The run also
  spawned 50 fewer chunks, so these counts do not isolate the effect of the mass fix.
- In the last v0.3.7 sample, the final pull averaged 33.937 units/s^2, with 1,010
  of 1,043 chunks within 40 units and 502 within 10 units of field #8. The v0.3.7
  sample came about 0.3 seconds later relative to field activation than the last
  v0.3.6 sample, and the slow-motion windows differed. The encounter follows the
  same force-field sequence while retaining a much smaller cloud than the CPU
  fallback, which tracked about 2,520 near the end. That comparison does not establish
  how the original legacy GPU solver populated the scene.

## Bridge v0.3.8 (2026-12-07)

- CPU-style debris is the reference. The installed GOTY APEX_Destructible and APEX_RRB
  DLLs match cached Steam depot 35141, manifest 873843482869406112. The CPU culling
  path reads the global centre of mass. The stock GPU culling path reads the origin.
- The bridge supplies the global centre of mass at the two verified GPU bounds pose
  calls (+50AC7 and +50D7A). APEX still owns the enabled flag, bounds, and release
  decision. Rendering and shape poses use the actor origin. The rule covers both GPU
  destructible chunk lists scene-wide. An unrecognized APEX build uses the stock pose.
- The release log includes both points and reports how many actors had either point
  outside while the other was inside. In the v0.3.7 run, the final-pull sample included
  1,043 GPU debris actors and 75 tracked CPU debris actors. The CPU-only replay tracked
  2,520. Align the next replay to final-pull activation to measure the change.
- All 48 driver checks passed. The PhysX 2.8.1 force-field comparison had zero mismatches
  over 2,400 actor-steps. A focused x86 test checked the shipped signatures, both callers,
  six bounds faces, exact-edge inclusion, regular pose queries and pending rotated poses.
- Installed Binaries/RRB.dll MD5 38251D1609BB20341BF7DD6BDE67ED9D.
  Rollback is rrb-bridge/RRB-v0.3.7.dll.

## v0.3.8 game run: Scarecrow 3 and the checkpoint reload (2026-12-07 18:18-18:31)

Logs: `rrb-bridge\game-run-v0.3.8.log` (bridge) and `rrb-bridge\game-run-v0.3.8-proxy.log` (proxy). The run covers Scarecrow 2 (game scene 34DDE000, 2,175 GPU debris), then the Scarecrow 3 fight (0E565400, 18:19:56-18:29:27), then a reload of the Scarecrow 3 checkpoint (8BB7CB00, 18:29:27-18:31:03). Bridge: 0 queue errors, 0 failures.

The user reported that "PhysX objects despawn after a load and don't come back".

- **Scarecrow 3 first attempt:** the debris is not there at level load. It is spawned in waves by the fight script:
  - 18:24:01: 913 pieces near (447, 631, 18), 0.7 s after mask switches on fields #3/#4/#8/#9/#10.
  - About 18:24:57.
  - About 18:27:31.
  - At each wave, new destructible actors show up in the game's own 2.8.1 scene. In the bridge's cumulative shape-kind count, kinematic convex shapes with mask 02000000/02080061 went 43 -> 1,009 -> 1,754. The proxy's game-scene CPU debris went 48 -> 156 -> 347 -> 424.
  - In total there were 2,250 GPU debris; 1,293 were still alive at the reload.
- **After the reload:** the game rebuilds the scene in its start-of-fight state: the same 21 fields, the same 1,400+ convex registrations, 43 destructible shapes and 48 CPU debris. Then it resumes at a later stage (field #15 on at 18:29:51, #15 off / #16 on at 18:30:54).
  - No wave ever fires again.
  - APEX creates 0 destructible actors in the game scene, and 0 RRB actors reach the bridge.
  - The debris built up before the checkpoint is not saved by the game and is not replayed.
- **Conclusion:** the bridge is not losing anything; it is never asked. Nothing broke in the bridge, and the missing debris is decided upstream of RRB, in the game's script or save state.
  - Not yet proven to be stock behaviour. The decisive A/B test is to reload the same Scarecrow 3 checkpoint with `original-backup\RRB.dll` (APEX CPU fallback, proxy DebrisLog=1) and see whether the CPU path also comes back empty. Swapping RRB.dll is the user's call.
- **Earlier reloads:** the Scarecrow 2 reloads in the v0.3.1 run (16:10 and 16:11) came back with full debris, because Scarecrow 2 spawns its debris at scene start.
- **Side finding (not the user's complaint):** from 18:24:19, about 25 gravity-flag CPU debris in the game's 2.8.1 scene fall forever (z reaches -267,000, speed about 1,800). These are game-scene actors the bridge doesn't touch. The CPU reference runs (Scarecrow 2) never showed this. Unexamined.
- **Possible fix directions, if the A/B shows the stock game does the same:**
  - (a) Accept it as game behaviour.
  - (b) Re-trigger the fractures after load from the proxy: find APEX destructible actors in APEX_Destructible.dll and apply damage to the ones the script fractured before the checkpoint. This needs the wave list and an applyDamage hook. It is a big job and changes game state.
  - The bridge itself cannot respawn visible debris, because APEX owns the render chunks.
- **A/B setup (2026-12-07 ~19:15, user "Yes, swap it"):** `Binaries\RRB.dll` is now the ORIGINAL (MD5 119D48D5...), so APEX falls back to CPU. The bridge v0.3.8 is saved as `rrb-bridge\RRB-v0.3.8.dll` (also `rrb-bridge\out\RRB.dll`). The proxy DebrisLog=1 is still on. Next: the user reloads the Scarecrow 3 checkpoint and plays on. Read the proxy log to see whether any new debris waves spawn. Reinstalling the bridge afterwards is the user's call.
- **A/B result (CPU, original RRB.dll; runs 19:10 and 19:12, log `rrb-bridge\cpu-reload-s3-v0.16.log`):** two reloads of the Scarecrow 3 checkpoint, at 19:11:33 (43 s played) and 19:13:29 (18 s).
  - Both rebuilt the same start-of-fight state as the GPU reload: 21 fields, 48 CPU debris.
  - Neither created any new debris. The user confirmed in game: "the physx debris didn't spawn back with the cpu either".
  - **STOCK BEHAVIOUR:** the Scarecrow 3 debris lost on a checkpoint load is not a bridge bug.
  - A real fix would mean re-spawning and fracturing the destructibles from the pre-checkpoint waves after a load. In the GPU first attempt, the wave destructibles only appear in the game scene at wave time (43 -> 1,009 -> 1,754 shapes), so they would have to be spawned through UE3/APEX with rendering. This is a large game-level mod; feasibility is unknown.
  - `Binaries\RRB.dll` is still the ORIGINAL until the user says to reinstall the bridge (`rrb-bridge\RRB-v0.3.8.dll`).
- **Bridge reinstalled (2026-12-07, user "Yes, reinstall"):** `Binaries\RRB.dll` = v0.3.8 again (MD5 38251D16...). `PhysXCooking284.dll` is in place.

## Why the GPU path removes more debris than the CPU fallback (2026-12-07, analysis only)

- **Scarecrow 2 numbers:**
  - CPU v0.16: 2,527 created, about 105 actor releases by 15:26:24 and 265 at the end. The cloud kept rising (centroid z 54 -> 212, RMS spread 23 -> 369, max z 875).
  - GPU v0.3.8: 2,175 created and 620 released, 550 of them above the bounds' top face. z stayed at or below about 157.
- **APEX_Destructible has the same valid-bounds test in both ticks** (DestructibleScene vtable 0x88104):
  - CPU tick: slot 3, `4FD90`. It walks the CPU debris list at scene+0x90 (0x1C-byte entries) every frame. The bounds test is at `50308`: centre of mass from actor vt+0xAC, minus the destructible's reference point at +0x1C8, against min +0x298 and max +0x2A4, only when flag +0x2B8 bit 0x80 is set. Reason codes: 0x80 bounds, 0x10 lifetime (flag bit 0x08), 0x20 max separation (flag bit 0x10). The removal call is 0x10002577. After that come the speed clamp (+0x2B0) and sleep handling.
  - GPU tick: slot 7, `509F0`. Same test at `50AF1` and `50DA4`, using the pose origin.
  - The CPU loop's gates: module vt slot 21 (`6AB80`) checks that the shape maps to an APEX destructible, and the shape->chunk lookup must have a valid owner.
- **Open question:** the CPU-fallback logs show that the test effectively never fired in Scarecrow 2, even though pieces went far above z 157. Not yet resolved. Candidates: a gate before `50308` that fails for fallback debris, or bit 0x80 not set on that path. A proxy logging build (CPU run) that counts how often the test is reached, the flag state and the bounds would settle it.

## Bridge v0.4.0: stock GPU rules (2026-12-07, user: "Enable the gpu accurate rules, I want it authentic", then items 1-3)

Installed `Binaries\RRB.dll` MD5 `4E2CA3EC6D399D2CDC5630B131012A10` (copy `rrb-bridge\RRB-v0.4.0.dll`). Rollback is `rrb-bridge\RRB-v0.3.8.dll`. The v0.3.8 source was not kept separately; its behaviour = env `RRB_CPU_CULL=1 RRB_CPU_TIME=1 RRB_NOSLEEPFIX=1`.

- **Removal test point = actor origin**, like the shipped GPU path (APEX_Destructible +50AC7/+50D7A). The v0.3.8 centre-of-mass substitution is now only on with env `RRB_CPU_CULL`. The release tracing and "APEX debris release" logs are unchanged.
- **Step time = APEX's fixed 1/60 per frame**, like the stock RRB (APEX_RRB +4E2E -> legacy RRB +50D3C). The game is capped at 62 fps with vsync. During the game's slow motion, GPU debris now keep full speed, as on the original GPU path. Env `RRB_CPU_TIME` restores the v0.3.4-v0.3.8 CPU-elapsed timing. The force-field binding is still used for the fields.
- **Chunk sleeping = APEX's CPU chunk setting:** density-derived convex chunks get NX_BF_ENERGY_SLEEP_TEST.
  - APEX's CPU chunks use sleep energy 0.5. GRB measures it about 4x lower, so the GRB threshold is 2.0. Calibrated in rrbdrive against the real 2.8.1 core: weightless chunks drifting at 0.07/s sleep at frame 23 (GPU) vs 24 (CPU), and at 0.10/s both stay awake. The cut-off is about 0.085/s on both.
  - With GRB's default, a drifting chunk never sleeps.
  - Env `RRB_NOSLEEPFIX` restores GRB's default; `RRB_SLEEP_ENERGY=x` overrides the threshold.
- **Materials (logging only, item 1):**
  - The 2.8.1 event-queue record 0x13 is the material desc copy (NxMaterialDesc: dynF +0, staticF +4, restitution +8, anisotropic +C/+10, dir +14, flags +20, friction combine +24, restitution combine +28; material index at +30). It is produced at PhysXCore 2.8.1 +160157, with the payload built at +15A060. The bridge now logs `game material N: ...` (up to 64 per scene).
  - The shape-kinds table now has a "material" column: the 2.8.1 shape desc +3E materialIndex for mirrored statics/kinematics, "-" for RRB debris.
  - **The original RRB ignores record 0x13, and RRB descs carry no material,** so the stock GPU path used one global contact setting. Debris still use friction 0.5/0.6, restitution 0.1 in GRB material 0. After a logging run, decide whether to apply the game's materials (CPU-like) or keep the global setting (stock GPU).
- **Tests:**
  - rrbdrive 51/51. The slow-motion timing check now expects the stock 1/60 per APEX frame (it expects CPU timing when `RRB_CPU_TIME` is set).
  - New checks: dropped chunk rests and sleeps; drift below the cut-off sleeps and above it stays awake, against 2.8.1.
  - The asymmetric-convex CPU reference body uses sleep energy 0.5.
  - New test-only export `RrbDebugIsSleeping` (APEX only looks up the two Prb exports).
  - fftest: 0 mismatches over 2,400 actor-steps.
  - Running rrbdrive from `out\` needs env `RRB_COOKING284=<Binaries>\PhysXCooking284.dll` (the fallback path is The Swarm's copy on D:).
- **Next:** a GPU run with Scarecrow 2/3 debris. Read the `game material` lines and the shape-kinds material columns, the "debris: ... sleeping" counts, and the removal counts (origin-based again).

## v0.4.0 game run (Scarecrow 2 to the end, 2026-12-07 19:47–19:49) and bridge v0.4.1

Logs: `rrb-bridge/game-run-v0.4.0.log`, `rrb-bridge/game-run-v0.4.0-proxy.log`. No exceptions.

- **Options were active:** origin bounds, fixed 1/60 step (every motion line has dt 16.667 ms, 0/60 from the CPU scene, so debris keeps full speed in slow motion, as on the stock GPU path), and energy sleep at 2.0.
- **Totals:** 2,086 created, 1,155 released over 4,792 frames.
- **Removals, origin (v0.4.0) vs centre of mass (v0.3.8), at matching frames:** 324 vs 321 at frame 1500, 566 vs 556 at frame 1800. Origin removes about 2% more. Nearly all removals are above the z bound.
- **Sleeping:** 0 sleeping in Scarecrow 2. The debris sits inside the nightmare force fields (about 2,300 forces per step, mean speed about 23/s), so it never comes to rest. v0.3.8 shows the same. The sleep rule is verified in rrbdrive instead.
- **Materials, first attempt was wrong:** record 0x13 (createMaterial) does not carry an NxMaterialDesc at +8. It logged zeros and a pointer as the index.
- **Material slots, verified with rrbdrive MATPROBE on the 2.8.1 core:**
  - NpScene: 79 getHighestMaterialIndex (returns a WORD), 80 getMaterialFromIndex(index).
  - NxMaterial: 6 dynamic friction, 8 static friction, 10 restitution, 18 flags, 20 friction combine mode, 22 restitution combine mode (0 average, 1 min, 2 multiply, 3 max).
- **Material indices used by the game's shapes:**
  - CPU debris twins and most statics use material 1.
  - 7 and 8 appear on kinematics with mask 0x200 or 0x4.
  - 9 to 14 appear on kinematics with mask 0x20.
  - 0, 2 to 6, 15 and 16 appear on a few statics.

### Bridge v0.4.1 (installed, MD5 8DBDF5D433D5D5E565034A56520F481C; saved as `rrb-bridge/RRB-v0.4.1.dll`)
- This version only logs the materials; it changes no behaviour.
- Records 0x13/0x14 mark the material table dirty. After each interop drain, `LogGameMaterials` reads the table through slots 79/80 and the getters, then logs `game materials (N, highest index H)` with one line per material. It logs only when the table changes, at most 20 times.
- Debris still uses GRB material 0 (dynamic 0.50, static 0.60, restitution 0.10).
- **Tests:**
  - rrbdrive passes 51/51.
  - With `MATPROBE=1`, the bridge logs material 1 as 0.370/0.410/0.230, combine max/min, which matches what was set.
  - The default material 0 reads as all zeros (the 2.8.1 default).
- **Next:** one game run to read the game's values. Then the user decides whether to apply the per-shape materials to debris or keep the stock single setting; the original RRB ignored materials.
- **Rollback:** copy `rrb-bridge/RRB-v0.4.0.dll` to `Binaries/RRB.dll`.

## v0.4.1 game run (Scarecrow 2, 2026-12-07 20:08–20:10): the game's materials

Logs: `rrb-bridge/game-run-v0.4.1.log`, `rrb-bridge/game-run-v0.4.1-proxy.log`. No exceptions. The main scene had 3,788 frames, 2,169 debris created, 795 released, and 0 sleeping (force fields, as in v0.4.0).

**Material table:** the main level has 17 materials, the front-end scene 5 and the menu 2. Every material combines friction by **multiply** and restitution by **max**, except material 0.

| index | dynamic / static friction | restitution | used by (shapes in the main scene) |
|---|---|---|---|
| 0 | 0 / 0 (2.8.1 default, never set) | 0 | 4 kinematics |
| 1 | 0.70 / 0.70 | 0.30 | **2,455 of 2,472 statics, 3,346 of 3,789 kinematics** (incl. the CPU debris twins) |
| 2 | 0.70 / 0.70 | 0.30 | 50 kinematics |
| 3, 4 | 0.70 / 0.70 | 0.025 | 93 + 168 kinematics |
| 5 | 0 / 0 | 0.30 | 5 statics |
| 6 | 0.70 / 0.70 | 0 | 1 static |
| 7 | 0.60 / 0.60 | 0.30 | 42 kinematics |
| 8, 12, 14, 15, 16 | 0.70 / 0.70 | 0.30 | few |
| 9 | 1.30 / 1.30 | 0.001 | 6 kinematics |
| 10 | 1.30 / 1.30 | 0.30 | 6 kinematics |
| 11 | 0.90 / 0.90 | 0.30 | 2 kinematics |
| 13 | 0.50 / 0.50 | 0.30 | 2 kinematics |

**What the CPU path gives:** APEX's CPU chunks use material 1. A chunk resting on level geometry (material 1) gets friction 0.7 × 0.7 = **0.49** and restitution max(0.3, 0.3) = **0.30**. The bridge uses 0.5 / 0.6 / 0.10 in GRB material 0, so friction is about the same but debris bounces a third as much.

**What the stock GPU path gave is not proven:**
- RRB descs carry no material index, so stock debris used GRB material index 0.
- GRB's own default material 0 has no friction (see grb-bridge/NOTES.md, the standalone box test).
- Under the game's multiply combine, that would give 0 friction against the level, unless GRB's interop replaced material 0, which was never verified.

Applying material 1's values to GRB material 0 (0.7 / 0.7 / 0.3, multiply/max) would match the CPU path for nearly every contact. It would only be off for the rare special surfaces, such as the high-friction materials 9 and 10.

## What friction and bounce the stock GPU debris had (static analysis of original RRB.dll, 2026-12-07)

**Correction to the previous section:** the stock GPU path never used GRB. The original `RRB.dll` (5 MB) has its own CUDA rigid-body solver. Its classes are PxgCudaRBPipelineStages, with a CPU copy in PxgHlsRBPipelineStages. Its kernels include sphere-voxelised contacts, generateConstraints and KernelRigidBodySolver. So GRB's zero-friction default material is irrelevant to what was authentic.

**Findings:**
- **Materials:** the original RRB ignores the game's materials. Records 0x13/0x14 aren't handled, and RRB actor and shape descs carry no material.
- **Baked-in constants:** the solver and contact kernels have no friction or restitution value compiled into their constant banks.
- **Runtime parameters:** the solver's only runtime contact parameters are the `__constant__ cParams` block (0x1C bytes).
  - `simulate()` (RRB+50CC0) copies it every step from RrbSceneInternal +0x870..+0x888 into the command block (+0x2B0, `rep movsd` of 7 dwords). The solver launcher (RRB+0FAE0) then uploads it.
  - The scene constructor (RRB+54C92..54D72) sets it once: **+870 = RrbSceneDesc +0x14 (the game passes 0.01), +874 = 0, +878 = 0.5, +87C = 0.5, +880 = -2.** +884/+888 are never written.
  - Nothing else in the DLL writes +874..+880, so these values are fixed for every level and every object.
- **Inferred, not confirmed by reading the consuming code:** the field meanings follow the PhysX 2.8 pattern: restitution 0, friction 0.5 / 0.5, bounce threshold -2 (exactly the 2.8 SDK default). The CPU copy of the solver (RRB+82060 → RRB+791F0, the per-constraint normal impulse) takes these values through per-constraint arrays; I didn't trace that far.
- **Practical reading:** the stock GPU debris used one fixed setting everywhere, friction 0.5 and no bounce.
- **Comparison:**
  - CPU path: material 1 against material 1 gives friction 0.49, bounce 0.30.
  - Bridge (v0.1 onward): 0.5 dynamic / 0.6 static friction, 0.10 restitution in GRB material 0.

### Bridge v0.4.2: stock RRB contact material (installed 2026-12-07, user chose "Stock GPU (0.5, no bounce)")
- **What changed:** GRB material 0, used by every bridge shape, is now dynamic friction 0.5, static friction 0.5, restitution 0. These are the original RRB solver's fixed defaults (see above). v0.4.1 and earlier used 0.5 / 0.6 / 0.1.
- **Override:** env `RRB_MATERIAL="dynamic,static,restitution"`. `RRB_MATERIAL=0.5,0.6,0.1` gives the old behaviour.
- **Logging:** the log prints a `contact material:` line at startup, and the game-material lines name the values in use.
- **MD5** DFA7666F280BF6316E4FA636D0F968B5, saved as `rrb-bridge/RRB-v0.4.2.dll`.
- **Tests:** rrbdrive 51/51 (`out/drive_v042.txt`).
- **Rollback:** `rrb-bridge/RRB-v0.4.1.dll`.
- **Reference video:** the user supplied a 480p 2009 GPU capture of the Scarecrow fight (their Desktop, `YTSave.to_..._NVIDIA-PhysX-Enabled_001_480p(1).mp4`).
  - At 22–25 s, the floor tiles break into a dense pile that the vortex drags and swirls. Pieces clump; no visible bouncing.
  - That fits low or zero restitution, but 480p/30 fps can't measure friction or bounce.

## v0.4.2 game run (Scarecrow 3 from the start, 2026-12-07 20:55–21:00)

Logs: `rrb-bridge/game-run-v0.4.2.log`, `rrb-bridge/game-run-v0.4.2-proxy.log`.
- **Save:** the user's own "Scarecrows Third Nightmare" save (Desktop `Third Nightmare` folder) was copied into slot 4 (`Save3.sgd`). It was restored again after the run, at the user's request.
- **Settings active:** contact material 0.5 / 0.5 / 0, origin removal, fixed 1/60 step, energy sleep. No exceptions in either log.
- **Debris waves spawned normally from this save:**
  - 960 debris at 20:56:37;
  - a quiet stretch where the 24 remaining pieces all fell asleep;
  - then 570 → 975 → 1,325 debris at 20:58:28–20:58:57.
  - Main scene totals: 12,478 frames, 2,266 created, 986 released, almost all (938) below the z bound, falling off the floating platforms.
- **Same as v0.3.8 Scarecrow 3:** 2,250 created, 958 released, the same wave sizes, and sleeping counts that rise the same way (61 at the end vs 53).
  - The new material doesn't change the overall flow; force fields drive this debris (700–1,300 forces per step).
- **Frame pacing during the waves (20:58–21:00):** PhysX steps every 16.5 ms on average, with a worst frame of 23 ms. GPU 3D load is about 50%.
- **Long pauses in the log:** the 51 s and 33 s gaps (20:56:26, 20:57:25) are a level load and a pause, not stalls.

## Scarecrow 3 comet rocks vs the breakable wall (user report, 2026-12-07)

**User report:** on a checkpoint restart the comet-like rocks hit the wall and break it (their recording, 21:06:54–21:07:12). On a normal first pass they "hit too early and bounce off before the wall breaks".

Logs: `rrb-bridge/game-run-v0.4.2b.log` and `-proxy.log` (first pass 21:04, restarts 21:06:30, 21:06:56, 21:08:06), plus the first passes in `game-run-v0.3.8*` and `game-run-v0.4.2*`.

- **The rocks:** 22 CPU sphere actors (radius about 1.9, groupsMask word 0 = 0x100). The game drives them with `setLinearVelocity` from `ShippingPC-BmGame.exe+5d580d` (about 1,340 calls/s = 22 × 60), and force fields #6/#7 (field mask 0x100) push them. The bridge only mirrors them as kinematic proxies.
- **The wall:** a CPU APEX destructible until it fractures. Only the chunks go to the bridge (494 RRB actors). So the bridge has no part in whether a rock impact breaks it.
- **Restarts (all three the same):** rocks start, then about 2.5 s later the wall breaks **progressively** while the rocks are still flying at full rate: 250 → 308 → 493 chunks over about 3 s. This is the impact-driven look in the recording.
- **First passes (v0.3.8, v0.4.2, v0.4.2b, all the same):** the rocks fly at full rate for about 4 s, then their velocity calls drop (they have hit and stopped being steered). About 1 s later the **whole wall breaks at once** (546 chunks in one second, 21:04:31.66). Fields #6/#7 have already been switched off by then (on for 5.7 s). This looks like a scripted fallback break after impact damage never landed.
- **Not the cause:** the CPU step is identical in both (dt 0.0161 at 16.5 ms frames), and the bridge version doesn't matter (0.3.8 to 0.4.2b).
- **First-pass-only state:** about 25 game-driven CPU pieces (of 54 tracked) sink through the floor at a steady 12/s at 21:03:30–21:03:37 and then free-fall forever (z −36,000 by the wall break), plus about 3,000 CPU actors vs fewer after a restart. These are probably the scripted pieces, not bridge debris.
- **No reference yet:** no CPU-only log covers this section (the `cpu-reference-*` runs never reach it), so whether the first-pass bounce is stock is unknown.
- **Proposed A/B (user's call):** play the first pass once with `FastPairLookup=0`, `FastHullProjection=0` and `CpuWorkerThreads=0` (these are the proxy's CPU-scene changes; its logging stays on).
  - Progressive break → one of those patches is responsible; then bisect.
  - Still bouncing → not the proxy; then the original RRB.dll (CPU fallback) run would show whether it's stock.
- **A/B set up (2026-12-07, user approved):** the installed `Binaries\ArkhamPhysXFix.ini` now has `CpuWorkerThreads=0`, `FastPairLookup=0` and `FastHullProjection=0`. QuickLoadThreadFix and DebrisLog are unchanged, and so is the bridge (v0.4.2).
  - The previous ini is saved in the session scratchpad as `ArkhamPhysXFix.ini.before-ab`.
  - **Restore after the test:** set the three values back to -1, 1 and 1.
  - Expect the Scarecrow 2 debris pile to run slower while these are off.

### A/B run 1: CPU patches off (2026-12-07 21:18–21:20). The rocks break the wall on a first pass
Logs: `rrb-bridge/game-run-v0.4.2-ab1.log` and `-ab1-proxy.log`. Settings: `CpuWorkerThreads=0`, `FastPairLookup=0`, `FastHullProjection=0`; the proxy log confirms all three were off. Bridge v0.4.2. Played from the Desktop "Scarecrows Third Nightmare" save. The user reports "it seemed to work fine".
- **Comet section, first pass:**
  - fields #6/#7 on at 21:20:16.298; rocks start about 21:20:17.2;
  - the wall starts fracturing at 21:20:19.4, about 2.2 s after the rocks start, while the rocks are still at full rate (1,341–1,360 calls/s);
  - RRB chunks 22 → 45 → 316 → 487 → 510 over about 3 s, the same progressive, impact-driven break as the restarts;
  - fields #6/#7 off at 21:20:22.059, after the break.
- **Conclusion:** all three earlier first passes with the patches on bounced, and this one with them off broke. So one of the proxy's CPU patches causes the first-pass bounce. It's not stock behaviour and not the bridge.
- **Prime suspect:** `CpuWorkerThreads`. It turns on `NX_SF_ENABLE_MULTITHREAD` (4 internal threads), and the game installs a contact-modify callback (`contactModify 025dcae4` in createScene) that then runs on PhysX worker threads with a different island/solver order. The other two patches are pure lookups that were tested for identical results.
- **Other checks:** no errors or exceptions in either log. Frames: CPU step interval 16.5–16.8 ms, worst 31.5 ms during the break. The main scene totals 3,543 frames, 1,416 created, 906 released.
- **Run 2 set up:** the installed ini now has `FastPairLookup=1`, `FastHullProjection=1` and `CpuWorkerThreads=0`.

### A/B run 2: only CpuWorkerThreads off (2026-12-07 21:24–21:26). Worker threads confirmed as the cause
Logs: `rrb-bridge/game-run-v0.4.2-ab2.log` and `-ab2-proxy.log`. Settings: `FastPairLookup=1` and `FastHullProjection=1` (both "applied" in the proxy log), `CpuWorkerThreads=0` ("scene left unchanged"). Played from the same save. The user reports "seems to work".
- **Comet section, first pass:**
  - rocks start about 21:25:50.9; field #6 on at 21:25:50.124;
  - the wall fractures from about 21:25:53.4 while the rocks are still at full rate (1,360 calls/s), progressively over about 3 s;
  - field #6 off at 21:25:55.857, after the break.
  - This matches the restarts and A/B run 1.
- **Other checks:** no errors or exceptions. The main scene totals 3,452 frames, 1,419 created, 894 released.
- **Cause:** `CpuWorkerThreads` (NX_SF_ENABLE_MULTITHREAD). With it on, the game's rock impacts stop damaging the APEX wall on a first pass. The two lookup patches are cleared.
- **Change:**
  - `CpuWorkerThreads=0` in both the installed `Binaries\ArkhamPhysXFix.ini` and `install/ArkhamPhysXFix.ini`, with a warning in the ini comment;
  - README updated.
  - The proxy's built-in default (used only when the ini key is missing) is still -1. Changing it needs a proxy rebuild (not done).
- **Scarecrow 2 pile:** the lost-pair lookup was the real hot spot (O(N×M)), and with the bridge the pile runs on the GPU anyway. Worker threads weren't needed there.

### Are FastPairLookup / FastHullProjection still needed with the GPU bridge? (2026-12-07)
- **Lost-pair lookup:** the compares it avoids peak at 0.0–0.5 million/s in every bridge run, including the Scarecrow 2 pile replays (v0.3.2–v0.4.1) and S3 runs with up to 33 lost pairs per update. The CPU fallback (`cpu-reference-v0.16.log`) peaks at 3,038 million/s with 8,211 lost pairs per update.
- **CPU step with the bridge:** about 1.4 ms per step through S3 with or without the patches (A/B run 1 vs run 2). The 15–22 ms one-second peaks are a level-load hitch present in every configuration.
- **Conclusion:** with the bridge working, neither patch does measurable work. They are kept on as a safety net:
  - if the bridge fails to start (for example, no PhysXCooking284.dll), the debris falls back to the CPU and the Scarecrow 2 pile needs them again;
  - proxy-only users need them;
  - run 2 showed they don't affect the comet rocks.

## Release v0.16.0-bridge0.4.2 (2026-12-07)
- **GitHub pre-release:** `v0.16.0-bridge0.4.2` on commit 6732982.
- **Asset:** `ArkhamPhysXFix-proxy0.16.0-bridge0.4.2.zip`, 381,189 bytes, SHA-256 38dcd7a9...daf135 (re-uploaded with the updated README status). It contains the `install/` files (`PhysXLoader.dll` MD5 9a6fc35c..., `RRB.dll` MD5 DFA7666F..., ini with `CpuWorkerThreads=0` and `DebrisLog=0`) plus README.md.
- **Local copy:** the zip is in the repo root and ignored via `/*.zip` in `.gitignore`.

## Bridge v0.4.3: no 2.8.4 cooking DLL needed (2026-12-07, built, not installed)
- **Why:** NVIDIA's 2.8.4 `PhysXCooking.dll` can't go in the public repo or release. The user's copy came from another game's install, and redistributing it isn't licensed. So could the bridge do without it?
- **Finding:** the PhysX System Software's own 2.8.1 `Engine\v2.8.1\PhysXCooking.dll`, which every user already has, exports the same functions (`NxInitCooking`, `NxCookConvexMesh`, `NxCookTriangleMesh`, `NxGetCookingInterface`). The 2.8.4 core loads 2.8.1-cooked meshes.
  - **Only snag:** GRB asks `NxGetCookingLib(0x02080400)` and the 2.8.1 DLL refuses that version (NULL → crash in rrbdrive). The bridge's `NxGetCookingLib` hook now retries with 0x02080100.
- **Result:** rrbdrive gives 51/51 with either DLL, and the outputs are **identical** apart from frame timing: every resting height, position, push row and force-field acceleration.
  - Outputs: `out/drive_v043.txt` (2.8.4) and `out/drive_v043_cook281.txt` (2.8.1 fallback).
- **Search order in v0.4.3:**
  1. `RRB_COOKING284` env, or `PhysXCooking284.dll` next to RRB.dll (unchanged, still preferred when present);
  2. otherwise the 2.8.1 DLL (`RRB_COOKING281` env, or the PhysX System Software path).
- **Private copy:** the game itself has that 2.8.1 DLL loaded (via its NxCooking.dll), and cooking keeps global state: init/close, and the cooking params GRB sets for its triangle-mesh recipe. So the bridge copies it to `%TEMP%\ArkhamPhysXFix\PhysXCooking281-rrb.dll` and loads that, a separate module. The DLL imports only KERNEL32 and WSOCK32 (static CRT), so the copy loads anywhere.
- **MD5** E3A130A8DEAB0615CDB506F624865EB8, saved as `rrb-bridge/RRB-v0.4.3.dll`.
- **Not yet played in game.** To test the fallback in game: install v0.4.3 and move `Binaries\PhysXCooking284.dll` aside. The log should show `using a private copy` and the `refused, 2.8.1 interface` line.
- **Rollback:** `rrb-bridge/RRB-v0.4.2.dll`, plus put PhysXCooking284.dll back.

## Release v0.16.0-bridge0.4.3 (2026-12-07, user: "do this, it can be pushed")
- **Commit d32c10c:** bridge v0.4.3 source, `install/RRB.dll` = v0.4.3 (MD5 E3A130A8...), and the README (the 2.8.4 cooking DLL is optional, plus uninstall and env notes).
- **GitHub pre-release:** `v0.16.0-bridge0.4.3`. Asset `ArkhamPhysXFix-proxy0.16.0-bridge0.4.3.zip`, 382,443 bytes, SHA-256 3190819d...ff0ea02.
- **Still not played in game:** the user's own install has v0.4.2 plus PhysXCooking284.dll. The release notes say so and link v0.4.2 as the fallback.
- **Installed for the in-game test (2026-12-07, user "Yes, install it"):**
  - `Binaries\RRB.dll` = v0.4.3 (MD5 E3A130A8...).
  - `Binaries\PhysXCooking284.dll` renamed to `PhysXCooking284.dll.aside`, so the 2.8.1 fallback runs. An identical copy is in `rrb-bridge\`.
  - The ini is unchanged: `CpuWorkerThreads=0`, the lookup patches on, `DebrisLog=1`.
  - **Rollback:** copy `rrb-bridge/RRB-v0.4.2.dll` to `Binaries\RRB.dll` and rename the `.aside` file back.

## v0.4.3 game run: 2.8.1 cooking fallback in game (2026-12-07 21:47–21:49). Works
Logs: `rrb-bridge/game-run-v0.4.3.log` and `-proxy.log`. Bridge v0.4.3, `PhysXCooking284.dll` renamed aside. The user reports "looks fine".
- **Fallback taken:**
  - `no 2.8.4 cooking DLL ... using a private copy`;
  - `cooking: %TEMP%\ArkhamPhysXFix\PhysXCooking281-rrb.dll`;
  - `GRB asked for the cooking library (version 02080400): refused, 2.8.1 interface -> ...`;
  - GRB on the RTX 4080 SUPER for every scene.
  - 2,314 game convex meshes converted, plus 9 triangle meshes, as in v0.4.2. No failures or exceptions.
- **Section:** the slot had autosaved at the comet wall during A/B run 2, so this run loaded at that checkpoint and continued 30 s further into the next wave.
- **Matches the v0.4.2b restart at the same checkpoint:**

  | Seconds after load | v0.4.2b | v0.4.3 |
  |---|---|---|
  | 8 | 250 moving at 11.82 | 250 at 11.88 |
  | 9 | 308 at 12.84 | 308 at 12.86 |
  | 12 | 494 at 12.64 | 491 at 12.65 |

  - The game drives the chunks (speed about 12.7, force fields).
  - One chunk released below the z bound at 21:48:51.
  - The next wave at +33 s grows 940 → 1,253, with 3 releases below the x bound.
- **Frames:**
  - 60 fps (16.5 ms) except the usual load hitch 4 s after the checkpoint load (21:48:31–32, worst frame 525 ms; v0.4.2 runs show the same);
  - GPU 3D about 50% during the 1,253-chunk wave.
- **Conclusion:** the 2.8.1 cooking path works in game, so the 2.8.4 DLL is optional. The install is left as is: v0.4.3 with `PhysXCooking284.dll.aside`.

## Proxy v0.16.1 and bridge v0.4.4 (2026-12-07)

- The source, packaged and installed INIs use `CpuWorkerThreads=0`. A missing
  INI or missing key also leaves the CPU scene alone. Explicit `-1` still enables
  auto mode.
- The bridge validates the required exports, interface version and initialization
  before selecting a cooking DLL. If optional 2.8.4 fails, it tries the configured
  2.8.1 source. That source must be readable even when temp copies exist. The
  bridge stages the source and loads a private copy whose SHA-256 matches it.
- The real 51-check GPU driver passed with working 2.8.4, plain 2.8.1, an unusable
  optional DLL, a wrong-version override and a matching copy held by another
  process. A mismatched cached copy was replaced. A missing source with both old
  and new temp copies present returned the expected CPU fallback. The proxy
  tests passed with an absent INI, an absent key, the source INI and explicit auto.
  The force-field evaluator matched all 2,400 CPU actor-steps.
- Game and `install/` DLLs match the tested builds. Proxy MD5
  `06CA741FD6116D534DE5CD82181413FB` and bridge MD5
  `EF18EEAD8C9E67E3760E5C3A4B99E020`. Rollback copies are
  `original-backup/PhysXLoader-v0.16.0.dll` and `rrb-bridge/RRB-v0.4.3.dll`.
  The first in-game replay of these builds is pending.
- Release bundle `ArkhamPhysXFix-proxy0.16.1-bridge0.4.4.zip` for tag
  `v0.16.1-bridge0.4.4` contains the two tested DLLs, the release INI and README.
  SHA-256 `C7F2B83367EF87BAE08CA024164B09CA40F498BD096BD9E8FD5425DCEA5EDF1E`.

## Local bridge v0.4.5 and Scarecrow 2 debris retention (2026-12-07)

- Experimental `[Bridge] KeepScarecrow2Debris=1` in the installed INI. The bridge
  identifies the scene from the authored pull sphere and two swirl capsules.
  It retains eligible weightless destructible chunks that would cross APEX bounds.
  It uses the game-created actors, with the existing forces and poses. Scene
  teardown and normal owner and actor-state releases still apply.
- The older CPU run tracked 2,520 chunks near final-pull activation, about 1,490
  within 40 units of the pull. Compare both figures at the same event on replay.
  Bridge logs now report live GPU bodies and how many survived an APEX bounds
  crossing. `DebrisLog=1` in the installed INI records the CPU-side bodies.
- Both shipped APEX caller signatures and scratch layouts passed the focused
  test, as did scene and actor scoping. All 51 bridge checks passed. An in-game
  count and visual comparison are pending.
- Installed `Binaries/RRB.dll` MD5 `8828309323177676525D7290402F630A`.
  Set `KeepScarecrow2Debris=0` for normal stock-GPU bounds. The v0.4.4 rollback is
  `rrb-bridge/RRB-v0.4.4.dll`. The public release and packaged DLL are v0.4.4.

## Scarecrow 2 replay and local bridge v0.4.6 (2026-12-07)

- The v0.4.5 replay loaded the pre-ending autosave and reached the final pull.
  There were 2,122 GPU chunks created and zero individual releases through scene
  teardown. The last sample recorded 1,014 that had crossed APEX bounds. The CPU
  side tracked 75 more, for 2,197 live chunks combined. At about 3.7 seconds after
  pull activation, 1,074 GPU and 28 CPU chunks were within 40 units of the pull.
  The CPU reference tracked about 2,520 live and 1,490 in that range. The bridge
  had zero queue errors. Both logs are archived as `rrb-bridge/game-run-v0.4.5*.log`.
- Version 0.4.6 uses the same bounds behavior for dynamic GPU APEX actors with
  gravity disabled and the debris collision channel set, regardless of scene or
  active force fields. Gravity-driven fragments and normal owner or scene
  releases keep their APEX behavior. Counts are logged even in scenes without
  force fields.
- `[Bridge] KeepWeightlessDebris=1` is enabled locally. Set it to 0 for stock
  GPU bounds. Both configurations passed all 51 bridge checks. The focused test
  covered both shipped APEX call sites across two scenes without force fields,
  plus gravity-driven, unrelated, pending, and state-driven releases. In-game
  validation on other levels is pending.
- Installed `Binaries/RRB.dll` MD5 `D3F3EAF763DC3B3C9ED936F0EB0BF8BE`.
  Rollback is `rrb-bridge/RRB-v0.4.5.dll` with `KeepScarecrow2Debris=1`.

## Local bridge v0.4.7 and minimum GPU debris size (2026-12-07)

- The v0.4.5 replay created 2,122 GPU actors and released zero. During the
  shatter, CPU scene actor releases rose from 97 to 369. CPU fallback had only
  eight releases over the corresponding creation window. The event totals
  include other actors. Temporary parents or alternate fracture paths are
  plausible, with per-fragment identity still unverified.
- In the stock APEX destructible creation function, the GPU route at +4E91C
  requires enabled RRB, a positive actor budget, the deepest chunk level, and
  the authored minimum scaled AABB dimension on all three axes (+4E955).
  The observed allocation of 2,122 was below the logged 3,500 budget.
- `[Bridge] WeightlessGpuMinExtentPercent=50` applies half the authored size
  cutoff to eligible dynamic, gravity-disabled actors with the debris collision
  channel in the shape template. For a threshold of 0.50 the routing test uses
  0.25. The remaining APEX gates and the actual fragment geometry are retained.
  Set the option to 100 for the stock cutoff.
- The focused test executed the shipped three-axis comparison with the stock
  and adjusted thresholds. It covered otherwise identical gravity-driven,
  kinematic and unrelated actors and verified byte-for-byte hook rollback.
  The standard bridge driver passed all 51 checks. The next replay will show
  whether more bodies enter GRB and whether the combined live count increases.
- Installed `Binaries/RRB.dll` MD5 `6A31ADCF956883070F515CD90DA5B626`.
  The rollback DLL is `rrb-bridge/RRB-v0.4.6.dll`.

## v0.4.7 replay and rollback to v0.4.6 (2026-12-07)

- The smaller cutoff replay created 2,333 GPU chunks with none released,
  compared with 2,122 in the prior retention replay. Both runs mirrored 1,791
  statics and reported no skipped shapes. The user saw debris clip through
  terrain. The logs contain aggregate motion and cannot identify the contact
  or the affected chunks.
- Restored the tested v0.4.6 DLL, MD5 `D3F3EAF763DC3B3C9ED936F0EB0BF8BE`.
  Removed the experimental size-routing patch from source and its INI setting.
  `KeepWeightlessDebris=1` remains enabled. Archived the experimental binary
  and both replay logs under `rrb-bridge/`.

## Proxy v0.17.0 and bridge v0.4.8: debris speed above 60 fps, cloth damping (2026-12-16)

User: "any other fixes you can think of", then "Yes, build both". Built, tested and installed.
**Not yet run in game. Not committed, pushed or released.**

**Debris speed (bridge v0.4.8, `[Bridge] RealTimeDebrisSpeed=1`, default on)**
- APEX_RRB passes 1/60 to `RrbScene::simulate` once per rendered frame. At the 62 fps cap that is
  right; at 120 fps the debris lived 2.00 s per real second (measured in rrbdrive with
  `RRB_FIXED_STEP=1`).
- `RealTimeStep()` in `rrb_bridge.c` averages the time between the last 16 GRB steps. Each frame
  counts for at most 1/30 s, so a hitch or pause can't throw debris forward. If the mean is under
  15.5 ms (about 64.5 fps), the step is that mean; otherwise it is APEX's 1/60, unchanged.
- It uses wall-clock time, not the CPU scene's, so debris still don't slow in the game's slow motion
  (the stock GPU rule the user chose in v0.4.0). Below 60 fps debris still slow down, as in stock:
  longer or extra steps would cost most exactly when the game is already slow.
- `RRB_CPU_TIME` still takes priority. `RRB_FIXED_STEP` or the ini at 0 restores the old step.
- The 600-frame log line now also gives the time the game was blocked in GRB's fetch and the mean
  debris step. "about N fps, debris step ..." is logged when the mode changes.
- Tests: rrbdrive 73/73 (51 old checks, 22 new). The new ones cover 30, 60, uneven 62, 75, 120,
  uneven 144 and 240 fps on a virtual clock (`RrbDebugSetClock`, a new test export): coasting speed,
  force-field and gravity acceleration, rest height, sleeping and a 2 s hitch. One check runs on the
  real clock at 120 fps. At 60 fps the output of the 51 old checks is identical to v0.4.6.

**Cloth damping (proxy v0.17.0, `[PhysX] ClothDampingFix=1`, default on)**
- The logs show "NxCloth::setDampingCoefficient: dampingCoefficient must be 0-1!" in many runs.
  PhysX rejects the call and the cloth keeps its old damping.
- The proxy hooks NpCloth vtable slot 7 (core +1053c0) at the first createCloth and moves the value
  to 0 or 1. It installs only if the function refers to its own error text. NaN is passed through.
- **Unknown until a game run:** which values the game asks for. The log says so: "cloth damping #N:
  the game asked for X on cloth ...". If that error still appears with the fix installed, the value
  is NaN. If cloth looks wrong (stiff or slow), set `ClothDampingFix=0` and look at the values.
- Test: `tests\clothtest.cmd` (real 2.8.1 cloth; fix on, off, and with no ini) passes.

**Installed:** `Binaries\RRB.dll` MD5 `5301047612A305F14E52D38D038C9FE2`, `Binaries\PhysXLoader.dll` MD5
`1CF9C790B4E21CF01249D69A0835263F`; the same files are in `install\`. Both keys were added to the installed ini.
**Rollback:** `rrb-bridge\RRB-v0.4.6.dll`, `original-backup\PhysXLoader-v0.16.1.dll` and
`original-backup\ArkhamPhysXFix-v0.16.1-installed.ini`. The last v0.4.6 bridge log is kept as
`rrb-bridge\game-run-v0.4.6-last.log`.

**Next:** a game run. At the normal cap, check that debris look as before and read the cloth damping lines.
The high-frame-rate part needs a run with the frame cap raised. Leaving the Morgue after Scarecrow 1 would
also test the QuickLoad fix: across 137 log samples it has never had to step in.

**Other idea, not built:** some fluids reach their particle limit ("addParticles: ... maximum reached", up to 857
refused calls in 10 s). The game allocates the particle buffers itself, so raising maxParticles needs care.

**Build note (2026-12-16):** the user's PATH has a stray `"` after `GitHub CLI`, which breaks vcvars32.bat
("\Windows was unexpected at this time"). Strip it in the shell first: `$env:Path = $env:Path -replace '"',''`.

**Test setup (2026-12-16):** at the user's request the frame cap is raised for the next run: `MaxSmoothedFrameRate` 62 -> 120 in
`Documents\Square Enix\Batman Arkham Asylum GOTY\BmGame\Config\BmEngine.ini` (backup `BmEngine.ini.bak-62fps` next to it). Put it
back to 62 after the test. If the log still shows about 62 steps per second, the game rebuilt the file.

**Saves (2026-12-16):** at the user's request all four slots were copied to `save-backup/slots-2026-12-16_*`, then slot 1 (`Save0.sgd`)
was replaced with "First Scarecrow Nightmare" from the user's save pack, to test leaving the Morgue. Restore slot 1 only if asked.

## v0.17.0 / v0.4.8 game run: Scarecrow 1 to the Morgue exit at 120 fps (2026-12-16 20:47-20:53)

Logs: `rrb-bridge\game-run-v0.4.8.log` and `game-run-v0.4.8-proxy.log`. The user loaded the pack's "First Scarecrow
Nightmare" from slot 1 with the cap at 120, then played on. No crash, exception, Windows error or driver reset.

- **Frame rate:** median 118-119 fps. Worst frame in the nightmare 27.9 ms. After it, five loads/streaming
  moments of 114-257 ms and one of 43 ms.
- **Debris step:** 8.37-8.40 ms average through the nightmare (the old build would have used 16.67 ms, twice the
  speed). About 1,000 GPU chunks, mean speed about 17 u/s. The game was blocked in GRB's fetch for only 0.2 ms per
  frame (max 5.7 ms after loading), so one GPU step per frame is affordable at 120 fps. 0 queue errors.
  All GPU chunks went when the nightmare ended (20:51:19); the bridge had nothing to step after that.
- **Cloth:** 25 sheets were created; 11 had a damping request, every one for **10.0**, now set to 1.0. No PhysX rejection
  left. The caller (exe +606350) limits bending and stretching to 0-1 itself and leaves damping out, so limiting
  it to 1 matches the game's own handling. The same function turns the cloth's damping flag on or off from a mesh
  setting (+1A8 bit 1). The log doesn't show that flag, so a visible effect is unproven.
- **Morgue crash fix:** 981 load-mode starts, 0 other-thread allocations, 0 full arenas. It never had to step in,
  so the run doesn't prove it. The save went from 10/42 to 11/42 in Medical.
- The frame cap is back at 62 (the game had kept the file at 120). Slot 1 now holds the user's test progress; the
  original is in `save-backup\slots-2026-12-16_2046`.
- **User verdict:** debris and cloth "looked right". Next: commit and pre-release, only with the user's OK.

## Particle limits ("maximum reached") - investigated 2026-12-16, built as proxy v0.18.0 (next section)

Every PhysX particle effect is a `PhysXParticleSystem` object with its own `MaxParticles` (config object +30h; the
game's editor code limits it to 1-32767, default 32767). When an effect is full, PhysX refuses new particles. The
game only retires old ones when the total over **all** effects passes `ParticlesLodMax` (15000, WorldInfo default).

Read from all 2596 packages: 98 effect/map entries. Worst-case demand = spawn rate x average lifetime x placed
emitters, all near (LOD 0). Effects spawned by script are not counted. Only these want more than their limit:

| Map | Effect | Limit | Wants |
|---|---|---|---|
| Cave_C1 | SteamFog_Cave_C1 | 3000 | 5950 |
| Max_A1 | coldsmoke_fall | 6800 | 11250 |
| Max_A1 | ColdSmoke01 | 3000 | 4940 |
| Cell_B2 | Smoke_Grate_Cell_B2 | 2000 | 2625 |
| Max_C1 | Smoke_C1 (steam pipes) | 3000 | 3712 |
| Cell_B3 | ColdSmoke_Cell_B2 | 3000 | 3510 |

The 18:20 refusals in the 18:18 session were Max_C1's steam pipes (descriptor: 3000, rest 10, collision 25). The
effects in the 23:20 session and at 18:31 are unknown. The original game has these limits on every PC, so raising
them is an enhancement, not a compatibility fix.

**How it could be done:** the constructor at exe +A0A0A0 (`FPhysXParticleSystem`, config = [ebp+8], this = ecx) sizes all
per-particle buffers from config +30h, and the later users (+9F17E0, +9FBD60, +9FC0D0, +A00E40, +A06530) read the same field.
Raise the field at entry, before the allocations. createFluid is too late: the buffers exist by then. The change
must be safe to repeat (old value -> fixed new value, never a multiplication), because the fluid is created again
from the same config and buffers at +A0AEB0. Other maps already run this code at 32767. Check the function bytes first.

## Proxy v0.18.0: `ThickerSmoke` (2026-12-16, user said "Yes, build it")

- **Code:** `particle_limits.h`, `InstallParticleLimits` in `physxloader_proxy.c`, ini `[PhysX] ThickerSmoke` (default 1).
- **How:** the rel32 of the only call to the `FPhysXParticleSystem` constructor (exe +A114C5 -> +A0A0A0) is redirected to
  `ParticleLimitHook`, which raises the effect's MaxParticles and then calls the original. It goes in only if SizeOfImage and four
  code signatures match. Nothing else in the exe changes, and the file on disk is not touched.
- **Rules** (limit / spacing / collision distance -> new limit): 3000/17/15 -> 6600, 6800/10/55 -> 12400, 3000/10/20 -> 5500,
  2000/15/15 -> 3000, 3000/10/25 -> 4200, 3000/25/15 -> 4000. No raised value matches a rule, so it can't be raised twice.
- Effects with the same three values on other maps are raised too (Max_B1, B3, C5, S3, Medical_A, B5, Cave_B5, C6). They want
  no more than their old limit, so they should look the same. Cave_B5's IvyPodFog wants exactly 3000.
- All effects together are still held to about 15000 by the game. Max_A1 can ask for 16190, so there the game may retire old smoke.
- **Log:** "thicker smoke: applied ...", "particle limit #N: old -> new ...", and createFluid lines now show limit, spacing and
  collision distance.
- **Test:** `tests\limittest.cmd` maps the installed exe's code at 0x400000 in a helper process (the game's entry point never runs), with
  stand-ins for the allocator, scene and SDK, and runs the real +A11450 -> +A0A0A0 path. 556/556: buffer sizes and PhysX's limit follow
  the new value, creating an effect three times is stable, nine other effect setups are untouched, and a changed exe is refused.
  clothtest, fftest and debristest pass with the v0.18.0 DLL.
- **Installed:** PhysXLoader.dll MD5 0FEC271464C8A058DED754BB399806A0. Rollback: `original-backup\PhysXLoader-v0.17.0.dll` and
  `original-backup\ArkhamPhysXFix-v0.17.0-installed.ini`.
- **Next:** a game run near one of the six effects. Max_C1 is confirmed from the logs. "maximum reached" should be gone there.
- **Save for the test (2026-12-16):** slots copied to `save-backup\slots-2026-12-16_2146`, then slot 1 replaced at the user's request with the new pack's
  "Sewer/Right Before Cutscene Of The Main Sewer Junction" (about 980 units from the first Cave_C1 fog emitter).

## v0.18.0 game run: cave fog (2026-12-16 21:47-21:51), and the traversal stutters

Logs: `rrb-bridge\game-run-v0.18.0-proxy.log` and `game-run-v0.18.0-bridge.log`. Slot 1, "Right Before Cutscene Of The Main Sewer Junction".
No crash, exception, Windows error or PhysX rejection. The user: "They look fine, but I noticed some small stutters when traversing".

- **ThickerSmoke works:** "particle limit #1: 3000 -> 6600 for an effect set up like steam fog (Cave_C1)", the fluid was created with
  6600, no "maximum reached". PhysX results took about 1.5 ms per frame in the fog (0.9 before it); 61-62 steps per second throughout.
- **Stutters: five single long frames** in 80 s of play: 172 ms (21:50:22), 133 (21:51:01), 134 (:07), 159 (:11) and 70 (:26), all while the
  game streamed the next area. The fog isn't the cause: at 21:50:22 its whole setup fits in a 27 ms gap in the bridge log.
- **Cause of 21:51:01 and 21:51:11: the bridge.** `CookTriangles` cooks one static level mesh (12,394 verts, 23,907 tris) on the game
  thread, and cooks it AGAIN when the player comes back (new mesh address, so `ConvertGameMesh`'s cache misses; no log line until it's
  done). About 390 convex hulls follow in the same burst (about 42 ms).
  - Measured outside the game (bridge code, 2.8.1 cooking DLL): 12,210 verts / 23,980 tris cook in **135 ms**; creating the mesh from
    already cooked data takes **0.6 ms**. 390 hulls of 14 points: 36 ms.
  - Present in every bridge version and in the published release.
- The other three are mostly the game's own streaming (bridge share roughly 20-40 ms each).
- **Profiler trap:** "PhysXDevice.dll" in the CPU profile from bridge v0.4.3 on is really the private cooking DLL.
  `ProfRefreshModules` never drops unloaded modules, and the copy lands on PhysXDevice's old address. `PhysXCooking284.dll` had the
  same share in v0.4.2, so v0.4.3 was not a regression.
- **Proposed (built as bridge v0.4.9, next section):** keep the cooked data, keyed by the geometry (full compare or strong hash, plus cooking DLL digest), in memory and
  on disk. That removes the second cook and, from the second visit on, the first. A first visit still cooks once unless it's done on
  another thread. Also drop unloaded modules from the profiler's table.

## Bridge v0.4.9: shape cache, and proxy v0.18.1 (2026-12-16, user said "Yes, build it")

- **Code:** `rrb-bridge\shape_cache.h`, `CookMesh` and `StartShapeCache` in `rrb_bridge.c`. Ini `[Bridge] ShapeCache` (default 1).
  Test env: `RRB_NO_SHAPE_CACHE`, `RRB_SHAPE_CACHE_DIR`.
- **How:** an entry is the exact byte stream the cooking DLL wrote. The key is the SHA-256 of the kind, descriptor fields, all points and
  triangles, the cooking DLL's SHA-256 and the current `NxCookingParams` (GRB changes those). Used for level hulls and meshes, and for
  APEX chunk hulls (`registerConvexMesh`).
- **File:** `%TEMP%\ArkhamPhysXFix\shapes-<hash>.bin`, append only, SHA-256 per record. Loading cuts the file at the first bad record.
  One writer; a second game runs from memory. 32 MB limit, then nothing more is added (the log says "full").
- **Not fixed:** the first time a shape is seen it is still cooked on the game thread. GRB's own work per actor and the game's streaming remain.
- **New log lines:** "shape cache: on, N shapes loaded"; "level shapes: X ms on the game thread this frame: N cooked, N from the shape
  cache" (frames of 5 ms or more); triangle meshes show cooked/cached and the time. Hull lines stop after 20 (each one was flushed to disk).
- **Proxy v0.18.1:** only the profiler fix; unloaded DLLs no longer keep their addresses. "PhysXDevice.dll" should be gone from the CPU profile
  and the private cooking DLL shown under its own name.
- **Tests:** `tests\cooktest.cmd` 54/54: 402 shapes 208 ms first, 2.5 ms after; saved bytes equal a fresh cook; changed points, triangle order
  and cooking settings miss; damaged, cut-off, foreign, locked and missing files are safe. rrbdrive 73/73 with the cache off, cold and warm;
  the outputs differ only in addresses and timings. limittest 556/556, clothtest, fftest and debristest pass.
- **Installed** (also in `install\`): RRB.dll MD5 41C4A94A35479E5103766892AFEAA897, PhysXLoader.dll MD5 20CAE2A3464840AD43134C0D0DB9E776.
  Rollback: `rrb-bridge\RRB-v0.4.8.dll`, `original-backup\PhysXLoader-v0.18.0.dll`, `original-backup\ArkhamPhysXFix-v0.18.0-installed.ini`.
- **Next:** a game run. Slot 1 has autosaved into Cave_C1. Walk to the next area, back, and there again; then quit, start again and repeat. Expected: the 23,907-triangle
  mesh "cooked" once, "from the shape cache" afterwards and in the second session.

### v0.4.9 game run, 2026-12-16 22:02-22:04 (one launch only, cache file empty at the start)

- User: "it still seems to be ther". Logs: `rrb-bridge\game-run-v0.4.9.log` and `game-run-v0.4.9-proxy.log`. Ended normally.
- **The cache works within a session:** the 23,907-triangle mesh took 114 ms the first time (22:03:58) and 2.2 ms on the return (22:04:29).
- **First visits still cook:** 22:03:48 (80.8 ms of cooking in a 355 ms frame), 22:03:58 (112.7 of 135 ms), 22:04:03 (24.2 of 148 ms). All of that is now in
  the cache file, so a second launch should skip it. **That launch hasn't been played.**
- **What is left on return trips:** 22:04:29 (83 ms; the same spot was 159 ms in the 0.18.0 run) and 22:04:35 (93 ms, about 18 ms of it bridge work). In both
  seconds the render thread waits in the NVIDIA driver (`nvd3dum.dll+13d0cd`, about 90 / 60 ms of samples) and the game thread waits at
  `ShippingPC-BmGame.exe+1104807` (about 70 / 30 ms), probably for the render thread. Normal seconds have almost none (mean 0.2 ms).
  The same driver wait is in the long frames of cpu-reference v0.15 and v0.16, so it doesn't need GPU debris. What the driver waits for is **not known**
  (resource creation or upload while streaming is a guess). Samples are 1% = 10 ms, so these are rough.
- **Next:** the second launch. If the return-trip stutters still bother the user, time the D3D9 calls made in long frames before trying any fix.

### v0.4.9 second launch, 2026-12-16 22:09-22:10 (cache file from the first launch)

- User: "I notixced one bug stutter". Logs: `rrb-bridge\game-run2-v0.4.9.log` and `game-run2-v0.4.9-proxy.log`. Ended normally.
- **The cache works after a restart:** 681 shapes loaded, **0 cooked in the whole run**. The big mesh took 2.1 and 2.6 ms.
- **Long frames in play (first launch -> this one):** 22:09:41, about 4 s after the load (355 -> 353 ms); 22:09:56 (148 -> 102); 22:10:15 (83 -> 67);
  22:10:33 (93 -> 102). The 135 ms frame at the big mesh is gone. The user didn't say which one they felt; 353 ms is by far the longest.
- **The 353 ms frame:** the render thread waits about 320 ms in the NVIDIA driver (`nvd3dum.dll+13d0cd`). Meanwhile the driver's worker thread runs NVIDIA's
  shader compiler (`nvgpucomp32.dll`), about 150 ms of samples. The bridge used 34.6 ms in that frame, with 1,274 shapes from the cache.
- **It repeats every launch:** compiler time shows up at the same points in all three cave runs of 2026-12-16 and in cpu-reference v0.16
  (about 180 ms in a 348 ms frame), so it isn't caused by GPU debris.
- **No disk cache seen:** no file in the NVIDIA or D3DSCache folders was written during the three runs, so the driver seems to compile this game's shaders
  again on every launch. That is an inference, not proven.
- **Not explained:** the 67-102 ms frames also wait in the driver but show little or no compiling (the log lists only the three busiest threads).
- **Idea, not built:** record the shader and state combinations the game draws with, and draw them off screen during loading. It needs D3D9 hooks, is
  riskier than anything in the proxy so far, and would only help the compile part.

### Shader setting test, 2026-12-16 22:18-22:20 (`bInitializeShadersOnDemand=False`, after the release)

- Changed at the user's request in the user's `BmEngine.ini`, `[Engine.ISVHacks]` (backup beside it: `BmEngine.ini.bak-shaders-on-demand`). The game ships
  `True`; the stock engine file (`Engine\Config\BaseEngine.ini`) has `False`. The game kept the value. User: "seems better".
- Logs: `rrb-bridge\game-run3-v0.4.9.log` and `game-run3-v0.4.9-proxy.log`. No crash or exception.
- **Longest frames, previous run -> this run:** about 4 s after the load 353 -> 165 ms; next area (1,255-vertex mesh) 102 -> 37 ms.
- Compiler samples (`nvgpucomp32.dll`) moved earlier: 22:19:12, :13 and :15 (150, 130, 80 ms) in frames of at most 32 ms, then about 120 ms in the 165 ms frame.
- Scene creation to the level's statics: 4.3 s, against 3.5 s before, so loading may be about 1 s longer.
- **Not tested:** the way back (the two return pauses were 67 and 102 ms); this run has no return trip. One run only, memory use not measured.
- It's a game setting, not part of the release. The README doesn't mention it yet.
- **Next test:** slot 1 replaced at the user's request with the pack's "After Scarecrows Third Nightmare" (steam pipes, Max_C1); all slots copied to `save-backup\slots-2026-12-16_2221` first. Expect "particle limit: 3000 -> 4200" in the log.

### Steam pipes run, 2026-12-16 22:22-22:29 (pack save "After Scarecrows Third Nightmare", shader setting still `False`)

- User: "looks good". Logs: `rrb-bridge\game-run4-v0.4.9.log` and `game-run4-v0.4.9-proxy.log`. No crash or exception.
- `ThickerSmoke`: steam pipes (Max_C1) 3000 -> 4200, limit accepted. Second of the six effects seen in game.
- **Pauses:** 256 ms once after loading, 169 ms of it the bridge (251 new shapes cooked in 68 ms, 1,283 level actors added). After that no frame over 37 ms
  apart from one that can't be judged (next line), including three returns to the same area (22:23:27, 22:29:06, 22:29:32).
- The 312 s without physics steps (22:23:44-22:28:55) was a pause or menu screen: the frame limiter ran, GPU 4%, no disk reads. 133 shapes (51.6 ms) were cooked as
  play resumed, so a pause there would be hidden in that number.
- **Next:** slot 1 now has the pack's "Right Before Getting To Harleys Hostages Boss" (Cell_B3, 3000 -> 4000). Slots copied first to `save-backup\slots-2026-12-16_2230`.

### Cell Block smoke run, 2026-12-16 23:12-23:15, and the user's video (smoke hidden by the wall)

- Save: "Right Before Getting To Harleys Hostages Boss". Logs: `rrb-bridge\game-run5-v0.4.9.log` and `game-run5-v0.4.9-proxy.log`. No crash or exception.
- `ThickerSmoke`: cold smoke (Cell_B3) 3000 -> 4000, limit accepted. Third of the six effects seen in game.
- **Pauses:** 341 ms and 101 ms right after the load (203 ms of the first is the bridge: 466 new shapes cooked in 121 ms, 1,558 level actors).
  The 12.8 s and 10.5 s gaps are the user's pause screen around the recording.
- **The video:** smoke pours down a wall in Cell_B3. Facing the corner it covers the wall. As the camera turns left, whole wall pieces (stained lower wall, with
  straight edges and a cut-out for a box) show at full contrast in front of the smoke. The left piece flips first (7.13-7.20 s), the big one at
  about 7.5 s, and both flip back when the camera turns back (9.3-9.5 s).
- **Reading:** draw order. A see-through dirt layer on the wall and the smoke are sorted as whole objects by distance, and the order swaps with the camera angle.
  Inferred from the video; not checked in the renderer. Neither the proxy nor the bridge changes drawing, so it should be in the original game too, but nobody
  has compared. Test: same spot with `ThickerSmoke=0`.
- Smoke effects not yet seen in game: the grates (Cell_B2) and both Max_A1 effects.
- **Compared 23:18-23:20 with `ThickerSmoke=0`** (log `rrb-bridge\game-run6-v0.4.9-proxy.log`: "thicker smoke: off", both cold smoke limits 3000). User: "it still
  happens". So `ThickerSmoke` doesn't cause the wall flaw. Still not compared without the proxy and bridge, or with `bInitializeShadersOnDemand=True`.
- Same load with the shapes cached: the pause after loading was 221 ms (341 ms the first time), the bridge's part 86.8 ms (203 ms), 0 cooked.
- `ThickerSmoke=1` again in the installed ini afterwards, at the user's request, for one more look.

## Proxy v0.19.0: `GrimeBehindSmoke` (2026-12-16, user: "Can you see if you can fix the issue")

- **State:** built, tested outside the game, installed in `Binaries\` and `install\` (MD5 A519F1BA1A06F1DF9783EFBC3B7E639D). Seen in game and
  released (see the end of this section). Rollback: `original-backup\PhysXLoader-v0.18.1.dll` and
  `ArkhamPhysXFix-v0.18.1-installed.ini`, or `GrimeBehindSmoke=0`.
- **Cause of the wall flaw:** the dirt is a flat translucent sheet (mesh `FX_Grime_Plane01`, also `FX_Grime_FakeA02`). One with `FX_Grime_Plane02_m` is at
  [4126,-5894,322], right at the `ColdSmoke_Cell_B3_BlueGreen` emitter [4124,-5883,464]. The game sorts translucent objects whole, so sheet and smoke swap order
  as the camera turns. That is the original game's sorting; neither the proxy nor the bridge touched it. (Not compared without them in game.)
- **The sort** (`ShippingPC-BmGame.exe`, RVAs): `+729680` adds an object to the list (entry: object, priority, distance), `+70bdb0` sorts by priority (signed, lowest
  first), then far to near. The priority is `TranslucencySortPriority` (component +140h), copied to `FPrimitiveSceneInfo` +28h by its constructor
  `+6de990`, called only from `+6f4693`.
- **All packages:** 19,894 such sheets in 215 packages. The developers gave 524 of them priority -1 and 716 priority 2; most have none.
- **Fix** (`grime_order.h`): redirects that one call; after the constructor, sheets without their own priority get -1 in the renderer's copy. Needs the exact
  class `UStaticMeshComponent`, a mesh named `FX_Grime_*` and only `FX_Grime_*` materials (or none = the mesh's own), because the same mesh also carries light beams,
  trees, blood and signs. The smoke's own order isn't changed. 11 code signatures are checked first.
- **Offsets found:** UObject Name +20h, component StaticMesh +1b4h, Materials +1a4h/+1a8h, name table at VA 26a1c74 (entry text at +10h).
- **Test:** `tests\grimetest.cmd` runs the game's own constructor and sort: 946 checks pass; the sheet is drawn over the smoke in 2 of 4 views without the fix, 0 of 4 with
  it. limittest still 556/556.
- **Possible side effects to look for:** blood, puddles and posters lying on grime are now always drawn over it; sheets with the developers' priority 2 still
  draw over smoke.
- **In the log:** "grime behind smoke: applied" and "grime sheets: N drawn before smoke so far" (first one, then every 1000).
- **In-game check:** slot 1 (Harley save), the same corner, turn the camera left and back.
- **In-game check, 2026-12-16 23:32-23:33** (logs `rrb-bridge\game-run7-v0.4.9*.log`): user "looks good" at the Harley save. Log: "grime behind smoke: applied", "grime
  sheets: 1 drawn before smoke so far", cold smoke limit 3000 -> 4000. No crash or exception. Longest frame after the load 226 ms (bridge 86.7 ms, 0 cooked). Short run
  (about 24 s in the level); blood, puddles and posters weren't commented on separately.
- **Next:** slot 1 now has the pack's "Right Before Saving Quincy Sharp" (Cell_B2, smoking floor grates, 2000 -> 3000; MD5 E5761261FD2FA330F5E80A5680279138). Slots
  copied first to `save-backup\slots-2026-12-16_2335`; slots 2-4 unchanged.
- **Grates run, 2026-12-16 23:35-23:39** (logs `rrb-bridge\game-run8-v0.4.9*.log`): `ThickerSmoke` 2000 -> 3000 for the Cell_B2 grates and 3000 -> 4000 for a second cold
  smoke effect there, both accepted: fourth of the six effects seen in game. No crash, exception or error. 162 ms right after the load (185 shapes cooked in 39 ms), then
  nothing over 60 ms in play; 111 ms when leaving. The 31.7 s gap is a pause screen. The user reported no flaw, and didn't comment on the look in detail.
- Still not seen in game: both Max_A1 cold smoke effects.
- **Release:** the user asked to push and publish this version as it is ("Push this and publish it"): pre-release `v0.19.0-bridge0.4.9`.
