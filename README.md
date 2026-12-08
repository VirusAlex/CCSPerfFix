# CCSPerfFix

[![Nexus Mods](https://img.shields.io/badge/Nexus%20Mods-More%20Currencies%20and%20Performance-d98f40?logo=nexusmods&logoColor=white)](https://www.nexusmods.com/cashcleanersimulator/mods/201)
[![Version](https://img.shields.io/badge/version-1.3.5-2f80ed)](https://www.nexusmods.com/cashcleanersimulator/mods/201?tab=files)
[![Game](https://img.shields.io/badge/game-Cash%20Cleaner%20Simulator-1b2838?logo=steam&logoColor=white)](https://store.steampowered.com/app/2488370/)
[![UE4SS](https://img.shields.io/badge/requires-UE4SS-555555)](https://www.nexusmods.com/cashcleanersimulator/mods/25)
[![License: MIT](https://img.shields.io/badge/license-MIT-3da639)](LICENSE)

Performance fixes for Cash Cleaner Simulator: UE4SS Lua mod with native DLLs (`ccs_perf.dll`, `roll_plan.dll`).
Performance part of [More Currencies and Performance](https://www.nexusmods.com/cashcleanersimulator/mods/201),
works without the currencies ([CCSMoreCurrencies](https://github.com/VirusAlex/CCSMoreCurrencies)).

## Requirements

- [UE4SS for Cash Cleaner Simulator](https://www.nexusmods.com/cashcleanersimulator/mods/25).
- AVX2 CPU for `saveScan`.
- `NewCurrencyCore_PerfPackInit_P`, `NewCurrencyCore_PerfCoinRoll_P` (CCSMoreCurrencies) for `batchPackAppearance`,
  `parallelRollRestore`.

## Settings (`Scripts/config.lua`)

| Setting | Default | Effect |
|---|---|---|
| `saveScan` | on | AVX2 pointer search in world restoration |
| `parallelRollRestore` | on | Coin roll plans read from the save on a worker thread |
| `batchPackAppearance` | on | One appearance update per pack during restoration |
| `palletRenderInstancing` | on | Pallet packs drawn as shared mesh instances after restoration |
| `contentCache` | 2 | Container content records reused, no temporary packs |
| `parallelPlacement`, `placementWorkers` | on, 2 | Parallel container placement |
| `packInstancing` | on | Clean pallet packs drawn as instances |
| `spin` | on | Game worker threads sleep 1 ms instead of busy waiting |
| `visual_stack`, `limit`, `stackUpdateInterval` | on, 300, 0.2 | Counter hopper stacks get 290-600 bills, not the whole hopper |
| `pileTickInterval` | 0.1 | Piles check incoming money every 0.1 s |
| `optimizeUVLighting`, `uvLightingRegularShadows` | on | Cheaper UV lamp shadows |
| `uvLampShadows` | off | UV lamps cast no shadows |
| `sunShadowCascades` | 2 | Sun shadow cascades (game: 3) |
| `hzbOcclusion` | on | HZB occlusion after restoration |
| `pauseShadowsDuringLoad`, `loadFrameRateLimit` | on, 0 | Shadows paused, FPS cap during save load |
| `hideIdleWetFX` | off | Idle wet-money effects hidden (only without `NewCurrencyCore_PerfPackInit_P`) |
| `forceVSyncOff` | off | `r.VSync 0` kept |
| `rhiSamplerTrap`, `rhiSamplerTrapDump` | on, off | Bad sampler pointer in the D3D12 renderer: logged, not a crash |
| `unknownGameBuild` | `safe` | Unchecked game build: content cache, parallel placement, pack instancing off |

Measured:

- save restoration: 33.1 s to 18.4 s
- 28 counters with hoppers up to 52 000 bills: 84 to 109 FPS

## Installation

Copy `CCSPerfFix` into `CashCleanerSimulator\Binaries\Win64\ue4ss\Mods\`. Disable: rename `enabled.txt` to
`enabled.txt_`. Log: `ccs_perf.log`, copied to `UE4SS.log`.

Console: `ccsperf` (state, counters), `ccsperf off|on`, `ccsperf build|pallets|census|wetfx|uv|sun|hzb`.

## Safety

- Code sites found by byte patterns. A pattern not found exactly once: the fix is skipped and logged.
- Field offsets read from UE4SS reflection at every start.
- Game build check (`Scripts/game_build.lua`, `Scripts/known_builds.lua`). Unknown build: `unknownGameBuild`.
- Shared variable `CCSPerfFix.restoringWorld`: `true` until a loaded save settles.

## Build

- `build.cmd` (Visual Studio 2022 or Build Tools, x64): `ccs_perf.dll`, `roll_plan.dll` into `mod\CCSPerfFix`.
- `test\test.cmd`: offline tests (hopper window, save scan, roll plan, UE4SS Lua bridge).

## License

MIT ([LICENSE](LICENSE)). `src/third_party/miniz`: miniz 3.0.2, MIT.
