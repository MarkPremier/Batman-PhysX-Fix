# Batman: Arkham Asylum PhysX Fix

This fixes PhysX slowdowns, crashes and inaccuracies in *Batman: Arkham Asylum* (GOTY, PC) **with GPU PhysX left on High**. It has two parts:

1. **`PhysXLoader.dll` (proxy):** loads in front of NVIDIA's PhysX loader. It fixes the CPU-side PhysX bottlenecks and logs what PhysX does.
2. **`RRB.dll` (GPU bridge):** replaces the game's GPU rigid-body module. The original `RRB.dll` is a CUDA 3.0 binary with kernels only for sm_1x and sm_20 GPUs and no PTX, so it can't run on any modern NVIDIA card, and the game silently falls back to the CPU. The bridge runs the same debris on NVIDIA's later GPU rigid-body library (`GRB_1_x86.dll`) and follows the original solver's rules.

> **Status: experimental.** The proxy has been used through full play sessions. The GPU bridge has been played in game through Scarecrow's second and third nightmares. The Scarecrow 2 replay verified weightless debris retention in v0.4.5. Version 0.4.6 applies it to matching debris across levels. Proxy 0.17.0 and bridge 0.4.8 add the frame-rate and cloth fixes below; they were played through Scarecrow's first nightmare and out of the Morgue at 120 fps. Proxy 0.18.0 adds the thicker smoke option, played in game with four of its six effects. Bridge 0.4.9 adds the shape cache, which has had two game runs, the second one after a restart. Proxy 0.19.0 stops dirty wall pieces jumping in front of smoke, checked in game in the Cell Block. In-game checks on other levels are pending. See `HANDOVER.md` for the full development log.

## What it fixes

| Problem | Fix | Where |
|---|---|---|
| Frame rate collapses during the debris pile-up at the end of Scarecrow's second nightmare | PhysX 2.8.1 checked every contact against every dropped broad-phase pair (O(N×M)). This becomes a hash lookup with the same result. The small-hull projection gets an SSE version (bit-identical, about twice as fast). Optional CPU worker threads exist but are off by default, because they break the comet-rock wall smash in Scarecrow's third nightmare. | proxy |
| Crash when leaving the Morgue after Scarecrow 1 ("General protection fault" in `APEX_release.dll`) | PhysX's QuickLoad allocator hands its loading-thread-only memory pool to the render thread because of a broken thread check. The fix restores the check and adds a heap fallback when the pool is full. | proxy (passes its unit test; the crash hasn't recurred, so it's not yet confirmed in game) |
| GPU PhysX debris runs on the CPU on modern GPUs | A replacement `RRB.dll` on GRB_1 uses APEX's fixed 1/60 step, the game's force fields and groups masks, and the original solver's contact material (friction 0.5, no bounce). The release INI enables weightless debris retention across levels. | bridge |
| GPU debris run too fast above 60 fps | The original moves GPU debris 1/60 s per rendered frame, so at 120 fps they move twice as fast. Above about 64 fps the bridge uses the real frame time instead. At the game's normal 62 fps cap nothing changes. Below 60 fps GPU debris still slow down with the game, as in the original. | bridge (tested from 30 to 240 fps; played in game at 120 fps) |
| Stutters when a new area loads | The bridge converts every level shape for the GPU while the game waits, and one big cave mesh alone takes about 0.13 s. The bridge now keeps the converted shapes in memory and on disk and reuses them, so each shape is converted only once. The game's own loading and the graphics driver compiling shaders can still cause stutters. | bridge (tested outside the game: 208 ms the first time, 2.5 ms after that, same bytes; in game the big cave mesh took 114 ms the first time and 2 ms on the way back) |
| Some cloth ignores a setting the game gives it | The game limits its other cloth settings to PhysX's 0–1 range but not damping, and asks for 10. PhysX refuses it and keeps the old value. The fix uses the nearest allowed value, 1. | proxy (tested on real PhysX 2.8.1 cloth, and it corrects the value in game; whether the change is visible isn't known) |
| Six smoke and steam effects ask for more particles than their limit allows, so part of the smoke is never made | The fix raises those six limits (`ThickerSmoke=1`). The original game has the same limits on every PC, so this goes beyond the original look; `ThickerSmoke=0` keeps it. | proxy (tested on the game's own setup code; played in game with four of the six; the two in Intensive Treatment's cold smoke room haven't been) |
| Pieces of dirty wall jump in front of smoke as the camera turns | The dirt is a flat see-through sheet, and the game sorts those and the smoke by distance. The fix draws the sheets first (`GrimeBehindSmoke=1`), as the game already does for some of them. `0` keeps the original order. | proxy (tested on the game's own set-up and sorting code; played in game in the Cell Block) |
| Diagnosing all of the above | Logging, PhysX error capture, crash minidumps, a debris and force-field log | proxy |

Each proxy patch checks a byte signature first. If your PhysX core doesn't match, the patch is skipped and the log says so.

## Requirements

- *Batman: Arkham Asylum Game of the Year Edition* (Steam), with PhysX set to **High** in the launcher.
- **NVIDIA PhysX System Software** (legacy 9.x). It provides:
  - the PhysX 2.8.1 core the game uses: `...\NVIDIA Corporation\PhysX\Engine\v2.8.1\`;
  - for the GPU bridge, the PhysX 2.8.4 core (`Engine\549B931E903E\`) and `GRB_1_x86.dll` (`Engine\07022E82A068\`).
- **For the GPU bridge only:**
  - an NVIDIA GPU with a current driver. Nothing else is needed: the bridge converts the debris and level shapes for the GPU with the PhysX System Software's own 2.8.1 `PhysXCooking.dll`. It loads a private copy from `%TEMP%\ArkhamPhysXFix\`, so it doesn't share the game's copy. The simulation itself runs on the GPU either way.
  - *Optional:* if you have a PhysX 2.8.4 `PhysXCooking.dll`, rename it to `PhysXCooking284.dll` and put it next to `RRB.dll`. If the bridge cannot load or initialize it, it tries the 2.8.1 DLL. Both give identical results in the test driver. The optional file comes from NVIDIA.

## Install

1. Close the game.
2. **Back up the game's own `Binaries\RRB.dll`**, for example to `RRB.dll.original`. The bridge replaces it.
3. Copy everything in [`install/`](install/) into `...\Batman Arkham Asylum GOTY\Binaries\`:
   - `PhysXLoader.dll`: the proxy;
   - `ArkhamPhysXFix.ini`: the proxy settings, each documented in the file;
   - `RRB.dll`: the GPU bridge (skip it if you only want the proxy).
4. Play. The logs go to `Binaries\ArkhamPhysXFix.log` (proxy) and `Binaries\RRB-bridge.log` (bridge).

**Uninstall:**
- Delete `PhysXLoader.dll` and `ArkhamPhysXFix.ini` from `Binaries\` (and `PhysXCooking284.dll`, if you added one).
- Put your original `RRB.dll` back.
- Optionally delete `%TEMP%\ArkhamPhysXFix\`, which holds the bridge's private copy of the cooking DLL and its saved level shapes (32 MB at most).

The game never shipped its own `PhysXLoader.dll` in `Binaries`, so without the proxy it uses NVIDIA's system loader again.

### Weightless debris retention

`KeepWeightlessDebris=1` under `[Bridge]` in `ArkhamPhysXFix.ini` allows dynamic, weightless APEX debris on the GPU to survive bounds crossings. The original GPU eligibility sizes, gravity-driven debris rules and scene cleanup apply. Set it to `0` to restore the original GPU bounds removal.

### Debris speed at high frame rates

`RealTimeDebrisSpeed=1` under `[Bridge]` keeps GPU debris at the right speed above about 64 fps. It's on by default, also when the setting is missing from an older INI. Set it to `0` for the original 1/60 s per frame.

### Bridge options (environment variables, for testing)

| Variable | Effect |
|---|---|
| `RRB_MATERIAL=dyn,static,restitution` | Contact material. Default `0.5,0.5,0`, the original RRB solver's fixed values. |
| `RRB_CPU_CULL`, `RRB_CPU_TIME`, `RRB_NOSLEEPFIX` | Use the CPU fallback's rules instead of the stock GPU path's: removal by centre of mass, the CPU scene's step time, and GRB's default sleeping. |
| `RRB_FIXED_STEP` | Always step debris 1/60 s per frame, like `RealTimeDebrisSpeed=0`. |
| `RRB_SLEEP_ENERGY` | GRB sleep-energy threshold for debris chunks (default 2.0, calibrated to APEX's CPU value of 0.5). |
| `RRB_GRB_DLL`, `RRB_PHYSXCORE284`, `RRB_COOKING284`, `RRB_COOKING281` | Override the paths to GRB_1, the 2.8.4 core, the optional 2.8.4 cooking DLL and the 2.8.1 fallback source. The fallback requires a readable source on every launch. |

## Build

You need Visual Studio with the C++ x86 tools.

- `build.cmd` builds `PhysXLoader.dll` (from `physxloader_proxy.c`).
- `rrb-bridge\build.cmd` builds `rrb-bridge\out\RRB.dll` and the `rrbdrive.exe` test driver. The driver compares the bridge against real PhysX 2.8.1. Set `RRB_COOKING284` to test with a 2.8.4 cooking DLL; without one, it uses the 2.8.1 fallback.
- `tests\` has the unit tests: the force-field evaluator against real PhysX 2.8.1, the cloth damping fix on real PhysX cloth, the particle limits on the game's own setup code, the bridge's shape cache, the hull patch, the QuickLoad fix, and the debris log.
- `grb-harness\` has the standalone GRB_1 experiments the bridge was built from.

## Documentation

- [`HANDOVER.md`](HANDOVER.md): the full development log, with every finding, run analysis, version and rollback.
- [`grb-bridge/NOTES.md`](grb-bridge/NOTES.md): research notes on the original RRB.dll, APEX_RRB, PhysX 2.8.1's hidden event queue and GRB_1.

This is an unofficial fan fix. It isn't affiliated with or endorsed by NVIDIA, Rocksteady, Warner Bros. or DC. NVIDIA's DLLs, the game's files and any disassembly of them are not included.
