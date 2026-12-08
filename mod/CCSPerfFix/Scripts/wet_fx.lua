-- Idle wet-money effects of money packs. Every pack carries a Niagara component with NS_WetMoney (water drips) that
-- the game activates only while the pack is wet (BP_MoneyPack: WetFX.SetActive(wet and not contained)). An inactive
-- component keeps its render proxy all the same, so on a big save tens of thousands of dry packs cost the renderer
-- every frame (2026-11-22, copy of a save with 15 455 packs, 1920x1080: 48-50 FPS, with the idle effects hidden 60).
-- Here an inactive wet effect is hidden and shown again the moment the game activates it: a post-hook of
-- ActorComponent:SetActive, which the pack Blueprint calls for it, and one pass over the world once it is restored.
-- The hook goes in only then: while a save loads the packs switch their effects about 16 times each (246 000
-- calls for 15 600 packs), and the hook made the world restoration 13 s longer. NewCurrencyCore_PerfPackInit_P
-- does the same inside the Blueprint at no cost; this module is for setups without it.
local M = {}
local ASSET_NAME = 'NS_WetMoney'
local enabled, installed = false, false
local niagaraClass, wetAsset
local sweptWorld
local stats = {hidden = 0, shown = 0, calls = 0}

local function valid(o) return o ~= nil and o:IsValid() end
local function say(msg) print('[CCSPerfFix] wet_fx: ' .. msg .. '\n') end

local function isWet(c)
    if not valid(niagaraClass) then
        niagaraClass = StaticFindObject('/Script/Niagara.NiagaraComponent')
        if not valid(niagaraClass) then return false end
    end
    if not (valid(c) and c:IsA(niagaraClass)) then return false end
    local a = c.Asset
    if not valid(a) then return false end
    if wetAsset then return a:GetAddress() == wetAsset end
    if a:GetFName():ToString() == ASSET_NAME then
        wetAsset = a:GetAddress()
        return true
    end
    return false
end

-- visible exactly while active
local function sync(c, show)
    local active = c:IsActive()
    local want = active or show
    if c:IsVisible() ~= want then
        c:SetVisibility(want, false)
        if want then stats.shown = stats.shown + 1 else stats.hidden = stats.hidden + 1 end
    end
end

local function onSetActive(ctx)
    if not enabled then return end
    local c = ctx:get()
    if isWet(c) then
        stats.calls = stats.calls + 1
        sync(c, false)
    end
end

function M.install()
    if installed then return true end
    local ok, err = pcall(RegisterHook, '/Script/Engine.ActorComponent:SetActive', onSetActive, onSetActive)
    if not ok then
        say('cannot hook ActorComponent:SetActive: ' .. tostring(err))
        return false
    end
    installed = true
    return true
end

function M.request() enabled = true end

-- every wet effect of the world: hidden while inactive (show: all of them visible again, as the game has them)
local function pass(show)
    local t0 = os.clock()
    local wet, before = 0, stats.hidden + stats.shown
    for _, c in ipairs(FindAllOf('NiagaraComponent') or {}) do
        if isWet(c) then
            wet = wet + 1
            sync(c, show)
        end
    end
    return wet, stats.hidden + stats.shown - before, (os.clock() - t0) * 1000
end

-- once per restored world
function M.update(worldAddress)
    if not worldAddress or sweptWorld == worldAddress then return end
    if not installed and not M.install() then return end
    if not enabled then return end
    sweptWorld = worldAddress
    local early = stats.hidden
    local wet, changed, ms = pass(false)
    say(('%d wet effects in the world, %d hidden or shown by the pass (%.0f ms), %d hidden before it')
        :format(wet, changed, ms, early))
end

-- a new save or map: pass again once it is restored
function M.forget() sweptWorld = nil end

function M.enable(on)
    if on then
        if not installed then M.install() end
        enabled = installed
        sweptWorld = nil
    else
        enabled = false
        local wet, changed = pass(true)
        say(('off: %d wet effects, %d shown again'):format(wet, changed))
    end
end

function M.inspect()
    local wet, idleVisible, active = 0, 0, 0
    for _, c in ipairs(FindAllOf('NiagaraComponent') or {}) do
        if isWet(c) then
            wet = wet + 1
            if c:IsActive() then active = active + 1 elseif c:IsVisible() then idleVisible = idleVisible + 1 end
        end
    end
    return {enabled = enabled, wet = wet, active = active, idleVisible = idleVisible,
            hidden = stats.hidden, shown = stats.shown, calls = stats.calls}
end

return M
