-- Merge visual-only appearance updates while a loaded world settles.
local H = require('UEHelpers')
local cfg = require('config')
local palletRender = cfg.palletRenderInstancing == true and require('pallet_render') or nil
local classPath = '/Game/Core/Objects/BP_MoneyPack.BP_MoneyPack_C'
local loadEvent = '/Script/CashCleanerSim.SaveSubsystem:Load'
local queued, order = {}, {}
local active, replaying, installed, replayTag, cancelTag
local combined, applied = 0, 0

local function valid(o) return o ~= nil and o:IsValid() end
local function log(s) print('[CCSPerfFix] pack_appearance: ' .. s .. '\n') end

local function apply(pack, address)
    if not valid(pack) then return false end
    local world = pack:GetWorld()
    local current = pack.bInitialized and pack.bVisual and valid(world) and world:GetAddress() == address
    if replayTag then
        local tags = pack.Tags
        tags[tags:GetArrayNum() + 1] = current and replayTag or cancelTag
        pack:UpdateMaterials()
    elseif current then
        pack:UpdateMaterials()
    end
    if current then pack:HandleModifiers() end
    return current
end
local function applyQueuedAppearance()
    if #order == 0 then return end
    local entries = order
    queued, order = {}, {}
    local game = H.GetGameInstance()
    local world = valid(game) and game:GetWorld() or nil
    local address = valid(world) and world:GetAddress()
    replaying = true
    for _, pack in ipairs(entries) do
        local ok, done = pcall(apply, pack, address)
        if not ok then
            active = nil
            log(tostring(done))
        elseif done then
            applied = applied + 1
            if applied == 10000 then
                log(('applied %d packs, combined %d earlier requests'):format(applied, combined))
            end
        end
    end
    replaying = false
end

LoopInGameThreadAfterFrames(1, function()
    applyQueuedAppearance()
    if palletRender then palletRender.tick() end
end)

local function install()
    if not valid(StaticFindObject(loadEvent)) then return end
    installed = true
    local system = H.GetKismetSystemLibrary()
    local class = system:LoadClassAsset_Blocking(system:Conv_SoftClassPathToSoftClassRef(system:MakeSoftClassPath(classPath)))
    if not valid(class) then return end
    local probe = FName('CCSDeferredPackAppearanceProbe')
    if probe:ToString() ~= 'CCSDeferredPackAppearanceProbe' then return end
    local marker = FName('CCSReplayPackAppearance')
    local cancel = FName('CCSCancelPackAppearance')
    if marker:ToString() == 'CCSReplayPackAppearance' and cancel:ToString() == 'CCSCancelPackAppearance' then
        cancelTag = cancel
        replayTag = marker
        log('direct replay enabled')
    end

    RegisterHook(classPath .. ':IsReadyToBeCombined', function(context)
        if not active or replaying then return end
        if os.clock() >= active then active = nil; return end
        local pack = context:get()
        if not valid(pack) or not pack:ActorHasTag(probe) then return end
        local address = pack:GetAddress()
        if queued[address] then
            combined = combined + 1
        else
            queued[address] = true
            order[#order + 1] = pack
        end
        return true
    end)
    RegisterHook(loadEvent, function()
        active = os.clock() + 65
        combined, applied = 0, 0
        log('enabled during world restoration')
    end)
end

LoopInGameThreadWithDelay(500, function()
    if installed or cfg.batchPackAppearance == false then return end
    local ok, err = pcall(install)
    if not ok then
        installed = true
        log(tostring(err))
    end
end)

return true
