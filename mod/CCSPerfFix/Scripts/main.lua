-- CCSPerfFix: performance patches for Cash Cleaner Simulator (see ../README.md).
-- Reads the field offsets the patches need from the game's reflection data, writes them with the options of
-- config.lua to ../ccs_perf.ini, then loads ../ccs_perf.dll, which finds the code by byte patterns and patches
-- the running game in memory. What the dll did is in ../ccs_perf.log and is copied to UE4SS.log.
-- Console command (UE4SS console or the game's console with ConsoleEnablerMod): ccsperf [stats|off|on]
local cfg = require('config')

local ROOT = debug.getinfo(1, 'S').source:gsub('^@', ''):gsub('\\', '/'):match('^(.*)/Scripts/')
local DLL = (ROOT .. '/ccs_perf.dll'):gsub('/', '\\')
local function say(msg) print('[CCSPerfFix] ' .. tostring(msg) .. '\n') end

local fns = {}
local function call(name)
    if fns[name] == nil then
        local f, err = package.loadlib(DLL, name)
        if not f then
            say('cannot load ' .. DLL .. ' (' .. name .. '): ' .. tostring(err))
            fns[name] = false
        else
            fns[name] = f
        end
    end
    if fns[name] then fns[name]() end
end

-- the dll appends to its log; copy the new lines to UE4SS.log (and to a console when one asked)
local shown = 0
local function echo(ar)
    local f = io.open(ROOT .. '/ccs_perf.log', 'r')
    if not f then return end
    local n = 0
    for line in f:lines() do
        n = n + 1
        if n > shown then
            say(line)
            if ar then pcall(function() ar:Log('[CCSPerfFix] ' .. line) end) end
        end
    end
    f:close()
    shown = n
end

-- the log is per game session
do
    local f = io.open(ROOT .. '/ccs_perf.log', 'w')
    if f then f:close() end
end

local function valid(o) return o ~= nil and o:IsValid() end

-- The game build (game_build.lua). On a build this version was not checked on (known_builds.lua) the patches that
-- rely on the game's internal data layout (content cache, parallel placement: native) or on its Blueprint internals
-- (pack instancing) stay off unless config.unknownGameBuild = 'all'; the others check the game's code themselves.
local okG, gameBuild = pcall(require, 'game_build')
local build, buildProblem
if okG then
    local okI, a, b = pcall(gameBuild.identify)
    if okI then build, buildProblem = a, b else buildProblem = tostring(a) end
else
    buildProblem, gameBuild = tostring(gameBuild), {show = function() return false end}
end
local knownBuild
if build then
    local okK, known = pcall(require, 'known_builds')
    knownBuild = okK and type(known) == 'table' and known[build.id] or nil
end
local safeMode = not knownBuild and cfg.unknownGameBuild ~= 'all'
local SAFE_OFF = 'content cache, parallel placement, pack instancing'
if knownBuild then
    say('game build: ' .. knownBuild)
else
    say(('game build %s is not one this version was checked on%s: %s'):format(build and build.id or '?',
        buildProblem and (' (' .. buildProblem .. ')') or '',
        safeMode and ('safe mode, off: ' .. SAFE_OFF .. ' (config unknownGameBuild = "all" turns them on)')
            or 'all patches on (config unknownGameBuild = "all")'))
    -- also on screen once a world with the Messenger mod's actor is there (that mod is optional)
    local tries = 0
    LoopInGameThreadWithDelay(5000, function()
        if tries < 0 or tries > 120 then return end
        tries = tries + 1
        local text = safeMode and ('CCSPerfFix: the game was updated, this build is not checked yet. Safe mode: ' ..
            SAFE_OFF .. ' are off.') or 'CCSPerfFix: the game was updated, this build is not checked yet (all patches on).'
        if gameBuild.show(text) then tries = -1; say('game build: the warning is on screen') end
    end)
end

local worldRestore = require('world_restore')
if cfg.parallelRollRestore ~= false then require('roll_plan') end
local palletRequested = cfg.palletRenderInstancing == true
local palletRender = palletRequested and require('pallet_render') or nil
if cfg.batchPackAppearance ~= false or palletRender then require('pack_appearance') end
local wetFx = cfg.hideIdleWetFX ~= false and require('wet_fx') or nil
if wetFx then wetFx.request() end  -- the hook goes in once the world is restored
-- packs on pallets as instances: the hook must be in before a save is loaded (classes load in the menu)
local packInstancing = cfg.packInstancing == true and not safeMode and require('pack_instancing') or nil
if packInstancing then
    local reported = false
    LoopInGameThreadWithDelay(1000, function()
        if reported then return end
        local okI, done = pcall(packInstancing.install)
        if okI and done then
            reported = true
            say('pack_instancing: on (clean visual packs are drawn as instances)')
        elseif not okI then
            reported = true
            say('pack_instancing: ERROR ' .. tostring(done))
        end
    end)
end

-- Keep a small warm reserve. The pool can create actors on demand when the
-- default overdraft and injection options are enabled.
ExecuteInGameThread(function()
    local ok, err = pcall(function()
        local settings = StaticFindObject('/Script/CashCleanerSim.Default__ProjectSettings')
        if not valid(settings) or not settings.bAllowInteractiveObjectPoolOverdraft
            or not settings.bAllowInteractiveObjectPoolInjection then return end
        local system = StaticFindObject('/Script/Engine.Default__KismetSystemLibrary')
        if not valid(system) then return end
        local stock = {BP_MoneyBill_C = 6000, BP_MoneyCoin_C = 500, BP_Goldingot_C = 500}
        settings.InteractiveObjectPoolPopulation:ForEach(function(key, entry)
            local path = system:Conv_SoftClassReferenceToString(key:get()):ToString()
            local class = path:match('^/Game/Core/Objects/[^/%.]+%.([%w_]+)$')
            local options = entry:get()
            if stock[class] and options.Instant == stock[class] then
                local previous = options.Instant
                options.Instant = 256
                say(('startup_pool: %s reserve %d -> %d'):format(class, previous, options.Instant))
            end
        end)
    end)
    if not ok then say('startup_pool: ' .. tostring(err)) end
end)

-- offsets of UCompositionObjectComponent::InnerStates and ::InteractiveObject, AInteractiveObject::bVisual
local function offsets()
    local comp = StaticFindObject('/Script/CashCleanerSim.CompositionObjectComponent')
    local actor = StaticFindObject('/Script/CashCleanerSim.InteractiveObject')
    if not (valid(comp) and valid(actor)) then return nil end
    local o = {}
    comp:ForEachProperty(function(p)
        local n = p:GetFName():ToString()
        if n == 'InnerStates' then o.innerStates = p:GetOffset_Internal()
        elseif n == 'InteractiveObject' then o.interactiveObject = p:GetOffset_Internal() end
    end)
    actor:ForEachProperty(function(p)
        if p:GetFName():ToString() == 'UniqueID' then o.uniqueId = p:GetOffset_Internal() end
        if p:GetFName():ToString() == 'bVisual' then
            -- a bool is tested in its byte (Offset_Internal + ByteOffset) with ByteMask: right for a native bool
            -- (ByteMask 1, values 0 and 1) and for a bit field
            local byte, mask = p:GetOffset_Internal(), 0xFF
            pcall(function()
                byte = byte + (p:GetByteOffset() or 0)
                mask = p:GetByteMask() or 0xFF
            end)
            o.bVisualByte, o.bVisualMask = byte, mask
        end
    end)
    -- visual_stack: only the counters' hopper stacks get a window (other stacks keep their whole list: Marked Counter
    -- Four Slots takes the bills of a bay from the bay's stack); the dll reads the class name of the stack and checks
    -- where it reads it on this known class object first. The game's hopper stack classes (marked counter, tier 2,
    -- tier 3), at most 4.
    pcall(function()
        for i, name in ipairs({'BP_MoneyCounterStack_C', 'BP_MoneyCounterStack600_C', 'BP_MoneyCounterStack900_C'}) do
            o['visualClass' .. (i - 1)] = FName(name):GetComparisonIndex()
        end
        o.layoutObject, o.layoutClass = comp:GetAddress(), comp:GetClass():GetAddress()
        o.layoutName = FName('CompositionObjectComponent'):GetComparisonIndex()
    end)
    -- content_cache: the stored object state and the data structs its key reads (offsets and struct addresses)
    local function fields(path, names)
        local s = StaticFindObject(path)
        if not valid(s) then return end
        s:ForEachProperty(function(p)
            local key = names[p:GetFName():ToString()]
            if key then o[key] = p:GetOffset_Internal() end
        end)
        return s
    end
    local container = StaticFindObject('/Script/CashCleanerSim.ContainerObjectComponent')
    if valid(container) then
        container:ForEachProperty(function(p)
            local n = p:GetFName():ToString()
            if n == 'ContentData' then o.contentData = p:GetOffset_Internal()
            elseif n == 'ContentVolume' then o.contentVolume = p:GetOffset_Internal()
            elseif n == 'InteractiveObject' then o.containerObject = p:GetOffset_Internal() end
        end)
    end
    fields('/Script/CashCleanerSim.InteractiveObjectState',
        {LoadedObjectClass = 'stateClass', Data = 'stateData', objectClass = 'stateObjectClass'})
    -- the classes whose content records are reused (money packs): FName index of the class asset name
    local okN, idx = pcall(function() return FName('BP_MoneyPack_C'):GetComparisonIndex() end)
    if okN and idx then o.contentClass0 = idx end
    local generic = fields('/Script/CashCleanerSim.InteractiveObjectData_Generic', {GameplayTags = 'genericTags'})
    local composition = fields('/Script/CashCleanerSim.InteractiveObjectData_Composition',
        {InnerStates = 'compositionInner', AtomicStates = 'compositionAtomic'})
    local volume = fields('/Script/CashCleanerSim.InteractiveObjectData_Volume', {Volume = 'volumeValue'})
    local modifier = fields('/Script/CashCleanerSim.InteractiveObjectData_Modifier', {Modifiers = 'modifierMap'})
    if modifier then o.structModifier = modifier:GetAddress() end
    if generic and composition and volume then
        o.structGeneric, o.structComposition, o.structVolume = generic:GetAddress(), composition:GetAddress(), volume:GetAddress()
    end
    return o
end

local function writeIni(o)
    local f = io.open(ROOT .. '/ccs_perf.ini', 'w')
    if not f then say('cannot write ' .. ROOT .. '/ccs_perf.ini'); return false end
    f:write('; written by Scripts/main.lua at every start, edit Scripts/config.lua instead\n[patch]\n')
    f:write(('spin=%d\nvisual_stack=%d\nlimit=%d\nstackUpdateMs=%d\n'):format(cfg.spin == false and 0 or 1,
        cfg.visual_stack == false and 0 or 1, tonumber(cfg.limit) or 300,
        math.floor((tonumber(cfg.stackUpdateInterval) or 0) * 1000 + 0.5)))
    f:write(('rhiSamplerTrap=%d\nrhiSamplerDump=%d\nrhiSamplerTrapTest=%d\n'):format(cfg.rhiSamplerTrap == false and 0 or 1,
        cfg.rhiSamplerTrapDump and 1 or 0, cfg.rhiSamplerTrapTest and 1 or 0))
    f:write(('save_scan=%d\n'):format(cfg.saveScan == false and 0 or 1))
    if cfg.rhiSamplerDumpDir then f:write(('rhiSamplerDumpDir=%s\n'):format(tostring(cfg.rhiSamplerDumpDir))) end
    for _, k in ipairs({'innerStates', 'interactiveObject', 'bVisualByte', 'bVisualMask', 'visualClass0', 'visualClass1',
            'visualClass2', 'visualClass3', 'layoutObject', 'layoutClass', 'layoutName'}) do
        if o and o[k] then f:write(('%s=%d\n'):format(k, o[k])) end
    end
    f:write(('contentCache=%d\n'):format(safeMode and 0 or (tonumber(cfg.contentCache) or 0)))
    f:write(('parallelPlacement=%d\n'):format(cfg.parallelPlacement and not safeMode and 1 or 0))
    f:write(('placementWorkers=%d\n'):format(tonumber(cfg.placementWorkers) or 6))
    for _, k in ipairs({'containerObject', 'uniqueId', 'contentData', 'contentVolume', 'stateClass', 'stateObjectClass', 'contentClass0', 'stateData', 'genericTags', 'compositionInner',
            'compositionAtomic', 'volumeValue', 'structGeneric', 'structComposition', 'structVolume', 'structModifier', 'modifierMap'}) do
        if o and o[k] then f:write(('%s=%s\n'):format(k, ('%d'):format(o[k]))) end
    end
    f:close()
    return true
end

local applied = false
local function apply()
    local o = offsets()
    if not o then return false end
    if not (o.innerStates and o.interactiveObject and o.bVisualByte) then
        say('field offsets not found in the reflection data, visual_stack stays off')
    end
    if writeIni(o) then call('ccs_perf_apply') end
    echo()
    applied = true
    return true
end

-- Piles tick less often (config.pileTickInterval): set on each pile when it is made, before it registers its
-- tick (the interval is a plain property of the actor's tick function, no game function is called here).
local PILES = {'/Game/Core/Objects/BP_MoneyPile.BP_MoneyPile_C', '/Game/Core/Objects/BP_MoneyPackPile.BP_MoneyPackPile_C'}
local pileInterval = tonumber(cfg.pileTickInterval) or 0
local pilesSet = 0
if pileInterval > 0 then
    for _, path in ipairs(PILES) do
        local short, reported = path:match('%.([%w_]+)$'), false
        NotifyOnNewObject(path, function(pile)
            local ok, err = pcall(function() pile.PrimaryActorTick.TickInterval = pileInterval end)
            if ok then pilesSet = pilesSet + 1 end
            if not reported then
                reported = true
                if ok then
                    local okR, v = pcall(function() return pile.PrimaryActorTick.TickInterval end)
                    say(('pile_tick: %s ticks every %s s (read back: %s)'):format(short, pileInterval, okR and tostring(v) or 'failed'))
                else
                    say('pile_tick: ERROR ' .. short .. ': ' .. tostring(err))
                end
            end
        end)
    end
end

-- VSync off (config.forceVSyncOff): r.VSync is read every 5 s and set to 0 when the game has turned it on
-- (the loop is registered here, at load, never from a callback).
if cfg.forceVSyncOff then
    local okH, H = pcall(require, 'UEHelpers')
    local KSL, reported = nil, false
    LoopInGameThreadWithDelay(5000, function()
        local ok, err = pcall(function()
            KSL = KSL or StaticFindObject('/Script/Engine.Default__KismetSystemLibrary')
            if not (KSL and KSL:IsValid()) then KSL = nil; return end
            local okV, v = pcall(function() return KSL:GetConsoleVariableIntValue('r.VSync') end)
            if okV and v == 0 then return end
            local world = okH and H.GetWorld() or nil
            if not (world and world:IsValid()) then return end
            KSL:ExecuteConsoleCommand(world, 'r.VSync 0', nil)
            if not reported then reported = true; say('vsync: r.VSync was ' .. tostring(okV and v or '?') .. ', set to 0') end
        end)
        if not ok and not reported then reported = true; say('vsync: ERROR ' .. tostring(err)) end
    end)
    say('vsync: kept off (forceVSyncOff)')
end

-- the game's classes normally exist when the mod starts; if not, try again on the game thread
if not apply() then
    LoopInGameThreadWithDelay(2000, function()
        if applied then return end
        pcall(apply)
    end)
end


-- HZB switches global render state. Keep the stock mode through every map load.
local H = require('UEHelpers')
local hzbRequested = cfg.hzbOcclusion == true
local hzbOriginal, hzbCheckedWorld
local uvRequested = cfg.optimizeUVLighting == true or cfg.uvLightingRegularShadows == true or cfg.uvLampShadows == false
local uvLighting
local transitHookInstalled = false
local transitEvent = '/Script/CashCleanerSim.SaveSubsystem:TransitToSaveData'

local function renderContext()
    local gi = H.GetGameInstance()
    local world = valid(gi) and gi:GetWorld() or nil
    local library = H.GetKismetSystemLibrary()
    if valid(world) and valid(library) then return world, library end
end

-- Sun shadow cascades (config.sunShadowCascades): r.Shadow.CSM.MaxCascades at most that many, checked every 5 s (the
-- game sets it again whenever its graphics settings are applied; a lower value of the game is left alone). 0: the
-- game's own. 2026-11-22, copy of a save, 1920x1080, the game's 3 cascades: 2 gave +2..4 FPS; 1 gave +5..6 FPS but
-- lost the patches of sunlight on the floor.
local sunCascades = math.max(0, math.floor(tonumber(cfg.sunShadowCascades) or 0))
local sunEnabled = sunCascades > 0
local sunOriginal, sunReported
local function capSunCascades()
    local world, lib = renderContext()
    if not world then return end
    local name = 'r.Shadow.CSM.MaxCascades'
    local current = lib:GetConsoleVariableIntValue(name)
    if sunEnabled then
        if current > sunCascades then
            sunOriginal = current
            lib:ExecuteConsoleCommand(world, name .. ' ' .. sunCascades, nil)
            if not sunReported then
                sunReported = true
                say(('sun_shadows: %s %d -> %d'):format(name, current, lib:GetConsoleVariableIntValue(name)))
            end
        end
    elseif sunOriginal ~= nil then
        if current == sunCascades then lib:ExecuteConsoleCommand(world, name .. ' ' .. sunOriginal, nil) end
        say(('sun_shadows: off, %s=%d'):format(name, lib:GetConsoleVariableIntValue(name)))
        sunOriginal, sunReported = nil, false
    end
end
if sunEnabled then say('sun_shadows: at most ' .. sunCascades .. ' cascades (sunShadowCascades)') end
LoopInGameThreadWithDelay(5000, function()
    if not sunEnabled and sunOriginal == nil then return end
    local ok, err = pcall(capSunCascades)
    if not ok and not sunReported then sunReported = true; say('sun_shadows: ERROR ' .. tostring(err)) end
end)

local function setHZB(enabled)
    local world, lib = renderContext()
    if not world then return nil end
    local name = 'r.HZBOcclusion'
    local current = lib:GetConsoleVariableIntValue(name)
    if enabled == true and current == 0 then
        lib:ExecuteConsoleCommand(world, name .. ' 1', nil)
        current = lib:GetConsoleVariableIntValue(name)
        if current ~= 1 then error('r.HZBOcclusion rejected 1') end
        hzbOriginal = 0
    elseif enabled == false and hzbOriginal ~= nil then
        -- Keep any value changed explicitly since the mod applied HZB.
        if current == 1 then
            lib:ExecuteConsoleCommand(world, name .. ' ' .. hzbOriginal, nil)
            current = lib:GetConsoleVariableIntValue(name)
            if current ~= hzbOriginal then error('r.HZBOcclusion restore failed') end
        end
        hzbOriginal = nil
    end
    return current
end

local function reportHZB(enabled, reason)
    local ok, value = pcall(setHZB, enabled)
    if not ok then
        say('hzb: ' .. tostring(value))
    elseif value ~= nil then
        say('hzb: r.HZBOcclusion=' .. value .. (reason and ' (' .. reason .. ')' or ''))
        return value
    end
end

local loadLimit = tonumber(cfg.loadFrameRateLimit) or 0
local pauseLoadShadows = cfg.pauseShadowsDuringLoad == true
local loadGuard

local function capLoadFrames()
    local world, lib = renderContext()
    if not world then return end
    local guard = loadGuard or {from=world:GetAddress()}
    local cap = lib:GetConsoleVariableFloatValue('t.MaxFPS')
    if loadLimit > 0 and guard.fps == nil and (cap <= 0 or cap > loadLimit) then
        lib:ExecuteConsoleCommand(world, 't.MaxFPS ' .. loadLimit, nil)
        if lib:GetConsoleVariableFloatValue('t.MaxFPS') == loadLimit then
            guard.fps = cap
            say('load_frame_rate: capped FPS at ' .. loadLimit .. ' during restore')
        end
    end
    if pauseLoadShadows and guard.shadows == nil then
        local quality = lib:GetConsoleVariableIntValue('r.ShadowQuality')
        if quality > 0 then
            lib:ExecuteConsoleCommand(world, 'r.ShadowQuality 0', nil)
            if lib:GetConsoleVariableIntValue('r.ShadowQuality') == 0 then
                guard.shadows = quality
                say('load_render: paused dynamic shadows during restore')
            end
        end
    end
    if guard.fps ~= nil or guard.shadows ~= nil then
        guard.deadline = os.clock() + 100
        loadGuard = guard
    end
end

local function releaseLoadFrames()
    local guard = loadGuard
    if not guard then return end
    local settled = worldRestore.settledWorld()
    if (not settled or settled == guard.from) and os.clock() < guard.deadline then return end
    local world, lib = renderContext()
    if not world then return end
    if guard.shadows and lib:GetConsoleVariableIntValue('r.ShadowQuality') == 0 then
        lib:ExecuteConsoleCommand(world, 'r.ShadowQuality ' .. guard.shadows, nil)
        say('load_render: restored shadow quality ' .. lib:GetConsoleVariableIntValue('r.ShadowQuality'))
    end
    if guard.fps ~= nil and lib:GetConsoleVariableFloatValue('t.MaxFPS') == loadLimit then
        lib:ExecuteConsoleCommand(world, 't.MaxFPS ' .. guard.fps, nil)
        say('load_frame_rate: restored t.MaxFPS=' .. lib:GetConsoleVariableFloatValue('t.MaxFPS'))
    end
    loadGuard = nil
end

local function suspendHZB(reason)
    if uvLighting then
        local ok, err = pcall(uvLighting.reset)
        if not ok then say('uv_lighting: ' .. tostring(err)) end
    end
    if palletRender then palletRender.enable(false) end
    if wetFx then wetFx.forget() end
    hzbCheckedWorld = nil
    if hzbOriginal ~= nil then reportHZB(false, reason) end
    worldRestore.reset()
end

local mapHookInstalled = type(RegisterLoadMapPreHook) == 'function'
if mapHookInstalled then
    RegisterLoadMapPreHook(function() suspendHZB('map load') end)
end

local function updateHZB()
    if not mapHookInstalled or (not hzbRequested and not uvRequested) then return false end
    if not transitHookInstalled then
        if not valid(StaticFindObject(transitEvent)) then return false end
        RegisterHook(transitEvent, function() suspendHZB('save transition') end)
        transitHookInstalled = true
    end
    local address = worldRestore.settledWorld()
    if not address then return false end
    if hzbRequested and hzbCheckedWorld ~= address then
        hzbCheckedWorld = address
        reportHZB(true, 'world settled')
    end
    return true
end

local function installLoadCapHook(path, onLoad)
    if not valid(StaticFindObject(path)) then return false end
    RegisterHook(path, onLoad)
    return true
end

local loadHook, backupHook
LoopInGameThreadWithDelay(1000, function()
    if palletRequested and worldRestore.settledWorld() then palletRender.enable(true) end
    if wetFx then
        local okW, errW = pcall(wetFx.update, worldRestore.settledWorld())
        if not okW then say('wet_fx: ' .. tostring(errW)) end
    end
    if loadLimit > 0 or pauseLoadShadows then
        local ok, err = pcall(function()
            loadHook = loadHook or installLoadCapHook('/Script/CashCleanerSim.SaveSubsystem:Load',
                function(_, _, _, minimal)
                    if not minimal:get() then capLoadFrames() end
                end)
            backupHook = backupHook or installLoadCapHook('/Script/CashCleanerSim.SaveSubsystem:LoadBackup',
                function(_, _, _, _, minimal)
                    if not minimal:get() then capLoadFrames() end
                end)
            releaseLoadFrames()
        end)
        if not ok then say('load_frame_rate: ' .. tostring(err)) end
    end
    local ok, err = pcall(updateHZB)
    if not ok then
        hzbRequested = false
        say('hzb: disabled after ' .. tostring(err))
    end
    if uvRequested and mapHookInstalled and transitHookInstalled and worldRestore.settledWorld() then
        local uok, problem = pcall(function()
            uvLighting = uvLighting or require('uv_lighting')
            uvLighting.update(renderContext())
        end)
        if not uok then
            uvRequested = false
            pcall(uvLighting.reset)
            say('uv_lighting: disabled after ' .. tostring(problem))
        end
    end
end)

RegisterConsoleCommandHandler('ccsperf', function(full, params, ar)
    local what = params and params[1] or 'stats'
    if what == 'build' then
        say(('game build %s: %s'):format(build and build.id or '?', knownBuild or (safeMode and
            ('not checked, safe mode (off: ' .. SAFE_OFF .. ')') or 'not checked, all patches on')))
        return true
    end
    if what == 'pallets' and palletRender then
        if params[2] == 'off' then
            palletRequested = false
            palletRender.enable(false)
        elseif params[2] == 'on' then
            palletRequested = true
            if worldRestore.settledWorld() then palletRender.enable(true) end
        end
        local stats = palletRender.inspect()
        say(('pallet_render: %d packs, %d groups, %d pallets, %d pending'):format(
            stats.packs,stats.components,stats.pallets,stats.pending))
        if packInstancing then
            local i = packInstancing.stats()
            say(('pack_instancing: instanced %d, kept as actors: without bills yet %d, marked %d, worn %d, mixed %d, without shared materials %d, physical %d; own materials put back %d; errors %d')
                :format(i.instanced, i.unfilled, i.marked, i.worn, i.mixed, i.dynamic, i.physical, i.restored, i.errors))
            for _, line in ipairs(packInstancing.samples) do say('pack_instancing: modifiers ' .. line) end
        end
        return true
    end
    if what == 'wetfx' and wetFx then
        if params[2] == 'off' then wetFx.enable(false) elseif params[2] == 'on' then wetFx.enable(true) end
        local s = wetFx.inspect()
        say(('wet_fx: %s; %d wet effects, %d active, %d idle and visible; hidden %d, shown %d, hooked calls %d'):format(
            s.enabled and 'on' or 'off', s.wet, s.active, s.idleVisible, s.hidden, s.shown, s.calls))
        return true
    end
    if what == 'census' then
        -- what the scene draws now (census.lua), into the log and the console
        local okC, err = pcall(function()
            require('census').run(function(line)
                say(line)
                if ar then pcall(function() ar:Log('[CCSPerfFix] ' .. line) end) end
            end)
        end)
        if not okC then say('census: ' .. tostring(err)) end
        return true
    end
    if what == 'uv' then
        -- ccsperf uv off|on: the whole module; ccsperf uv vsm|regular|shadows off|on: one setting for the session
        local okU, err = pcall(function()
            uvLighting = uvLighting or require('uv_lighting')
            local option = ({vsm = 'vsm', regular = 'regular', shadows = 'lampShadows'})[params[2] or '']
            if option and (params[3] == 'on' or params[3] == 'off') then
                uvLighting.set(option, params[3] == 'on')
                uvRequested = uvLighting.wanted()
            elseif params[2] == 'off' then
                uvRequested = false
                uvLighting.reset()
            elseif params[2] == 'on' then
                uvRequested = uvLighting.wanted()
            end
            local o = uvLighting.options
            say(('uv_lighting: %s; virtual shadows %s, regular shadows %s, lamp shadows %s'):format(
                uvRequested and 'on' or 'off', o.vsm and 'on' or 'off', o.regular and 'on' or 'off',
                o.lampShadows and 'on' or 'off'))
        end)
        if not okU then say('uv_lighting: ' .. tostring(err)) end
        return true
    end
    if what == 'sun' then
        if params[2] == 'off' then sunEnabled = false; pcall(capSunCascades)
        elseif params[2] == 'on' then sunEnabled = sunCascades > 0; pcall(capSunCascades) end
        local world, lib = renderContext()
        say(('sun_shadows: %s, r.Shadow.CSM.MaxCascades=%s'):format(sunEnabled and ('at most ' .. sunCascades) or 'off',
            lib and tostring(lib:GetConsoleVariableIntValue('r.Shadow.CSM.MaxCascades')) or '?'))
        return true
    end
    if what == 'hzb' then
        local setting = params[2]
        if setting == 'off' then
            hzbRequested, hzbCheckedWorld = false, nil
            reportHZB(false)
        elseif setting == 'on' then
            hzbRequested, hzbCheckedWorld = true, nil
            if not mapHookInstalled then
                say('hzb: map-load hook is unavailable')
            elseif not updateHZB() then
                say('hzb: waiting for world restoration')
            end
        else
            reportHZB(nil)
        end
        return true
    end
    if what == 'off' then call('ccs_perf_undo')
    elseif what == 'on' then
        if writeIni(offsets()) then call('ccs_perf_apply') end
    end
    call('ccs_perf_stats')
    echo(ar)
    local line = ('pile_tick: %s piles tick every %s s'):format(pilesSet, pileInterval > 0 and pileInterval or 'frame')
    say(line)
    if ar then pcall(function() ar:Log('[CCSPerfFix] ' .. line) end) end
    return true
end)
