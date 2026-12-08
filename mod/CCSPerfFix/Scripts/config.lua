-- CCSPerfFix settings. Restart the game after a change.
return {
    -- Speed up savable pointer searches on the supported build and AVX2 CPUs.
    saveScan = true,

    -- The game's AsyncRoutine worker threads wait in a busy loop and keep two CPU cores at 100% all the time.
    -- true: they sleep 1 ms between checks.
    spin = true,

    -- Money counters hand the display stack of their hopper the whole hopper for every bill, which gets slow
    -- with big hoppers (tens of thousands of bills). Over `limit` bills the stack gets a few hundred of them
    -- instead (the oldest, at the bottom, and the newest, on top): it looks and animates the same. Only hopper
    -- stacks: other stacks always get all their bills (a bay of Marked Counter Four Slots keeps its bills in its
    -- stack). true: on.
    visual_stack = true,

    -- Not less than 300 (smaller values would change what you see).
    limit = 300,

    -- Seconds between two updates of a big hopper stack for bills counted (bills thrown in or taken out always
    -- update it at once). 0: every bill, as the game. 0.2: a bit faster with many counters counting; the
    -- bottom bill of the stack may lag behind the counting by up to that time.
    stackUpdateInterval = 0.2,

    -- Money piles and pack piles check every frame which bills or packs fell on them and take them in (with 20+
    -- piles about 5% of the game thread). Seconds between these checks: 0.1 means 10 times a second, a delay
    -- nobody sees. 0: every frame, as the game does it.
    pileTickInterval = 0.1,

    -- VSync makes the game wait for the monitor: on a 60 Hz screen a frame that takes a bit longer than 1/60 s
    -- waits for the next one, so the game drops straight to 30 FPS. Some setups lock the game's VSync switch
    -- (DLSS). true: the mod keeps VSync off (r.VSync 0, checked every 5 s). false: the game's setting.
    forceVSyncOff = false,

    -- Enable hierarchical depth culling after world restoration. ccsperf hzb off disables it for the session.
    hzbOcclusion = true,

    -- Cap FPS during a full save load, then restore the previous limit. 0 disables this guard.
    loadFrameRateLimit = 0,

    -- Pause dynamic shadows while a full save is being restored.
    pauseShadowsDuringLoad = true,

    -- Draw distant pallet packs with shared mesh instances. Close packs retain their individual materials.
    palletRenderInstancing = true,

    -- Every money pack carries a water-drip effect (NS_WetMoney) that runs only while the pack is wet, yet even
    -- switched off it costs the renderer: with 15 000 dry packs about 10 FPS. NewCurrencyCore_PerfPackInit_P
    -- (NewCurrency) fixes this inside the pack Blueprint at no cost; keep false with it. true, only without that
    -- pak: the mod hides a switched-off effect and shows it again when the game switches it on, from the moment
    -- the world is restored (a pass of about 0.4 s then, and a Lua hook on every switch). ccsperf wetfx off/on.
    hideIdleWetFX = false,

    -- Preserve shadow casting while reducing overlap in dense UV lighting scenes (with virtual shadow maps, as on
    -- high shadow settings). ccsperf uv vsm on/off.
    optimizeUVLighting = true,

    -- The same for regular shadows (virtual shadow maps off, as on low shadow settings): while 20+ UV lamps shine,
    -- objects that cover less than 8% of the screen cast no shadow (r.Shadow.RadiusThreshold 0.08). About +3..7 FPS
    -- with 29 lamps; small distant shadows disappear (hardly visible in a test by day and at night).
    -- ccsperf uv regular on/off.
    uvLightingRegularShadows = true,

    -- false: UV lamps cast no shadows at all. About +10..14 FPS with 29 lamps; their light then passes through
    -- objects (hardly visible in a test by day and at night: the UV glow of the bills stays). true: the game's.
    -- ccsperf uv shadows on/off.
    uvLampShadows = false,

    -- The sun's shadow cascades, at most this many (the game uses 3). 2: about +2..4 FPS, the patches of sunlight on
    -- the floor stay. 0: the game's own. ccsperf sun on/off.
    sunShadowCascades = 2,

    -- Loading a save: every pack a container (a pallet) holds is first built as a temporary object, only to
    -- read its size, volume and tags. Packs whose saved states agree give the same result. 2: the first result
    -- of each kind is reused for the others (no temporary object); 1: the game still builds every one and
    -- ccs_perf.log counts how often the results agree (ccsperf); 0: off.
    contentCache = 2,

    -- Loading a save: where a container (a pallet) puts its content is computed by one worker thread of the
    -- game, one container at a time. true: placementWorkers containers are computed at once, on more routines of the game's kind.
    parallelPlacement = true,
    -- How many containers at once (the game's memory allocator has one lock: 3 and more were slower than 2).
    placementWorkers = 2,

    -- Clean money packs on pallets drawn as instances, the way the game draws bills in containers: no actor per
    -- pack, a much faster restoration of a save. Marked, worn or mixed packs stay actors with their own look.
    packInstancing = true,

    -- A game build this version was not checked on (after a Steam update; known_builds.lua lists the checked ones,
    -- ccsperf build shows the current one). 'safe': the content cache, the parallel placement and the pack
    -- instancing stay off (they rely on the game's internal data layout or Blueprint internals); the other
    -- patches check the game's code themselves. 'all': everything as configured here.
    unknownGameBuild = 'safe',

    -- Diagnostics for a crash in the game's DirectX 12 renderer (a bad sampler pointer in the virtual shadow map
    -- pass, seen 2026-11-17). true: every sampler pointer is checked before the renderer reads it; a bad one is
    -- logged to ccs_perf.log and used as "no sampler" instead of crashing the game.
    rhiSamplerTrap = true,
    -- true: at the first bad pointer a full memory dump is written (as big as the game's memory, several GB;
    -- the game stops for a while), so the cause can be traced. Into rhiSamplerDumpDir, default the mod folder.
    rhiSamplerTrapDump = false,
    -- rhiSamplerDumpDir = [[D:\dumps]],
}
