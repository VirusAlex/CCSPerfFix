-- Temporarily widen the container reconstruction slice for a freshly loaded save.
local H = require('UEHelpers')
local beginDelay, budgetDuration, settleDelay = 10, 75, 8
local multiplier, maxBudget, minimumSize = 4, 8, 64

local function valid(object)
    return object ~= nil and object:IsValid()
end

local function currentWorld()
    local gi = H.GetGameInstance()
    if valid(gi) then return gi:GetWorld() end
end

local function log(message)
    print('[CCSPerfFix] world_restore: ' .. message .. '\n')
end

-- Other mods can wait for the end of a restoration: the shared variable 'CCSPerfFix.restoringWorld' is true from a map
-- load until the loaded save has settled, false otherwise (MarkPrinter waits with its hook on every object's
-- Initialize, 2026-11-23).
local announced
local function announce(restoring)
    if announced == restoring then return end
    announced = restoring
    if ModRef and ModRef.SetSharedVariable then
        pcall(ModRef.SetSharedVariable, ModRef, 'CCSPerfFix.restoringWorld', restoring)
    end
end

local seenWorld, active, settledWorld
local function undo(state)
    if not state.changed then return end
    local restored = 0
    for _, entry in ipairs(state.changed) do
        local comp = entry.component
        if valid(comp) and comp.ContentRecreationBudget == entry.applied then
            comp.ContentRecreationBudget = entry.original
            restored = restored + 1
        end
    end
    state.changed = nil
    if restored > 0 then log(('restored %d container budgets'):format(restored)) end
end

local function reset()
    announce(true)
    if not active and not settledWorld then return end
    local world, state = currentWorld(), active
    -- Stay disarmed in the outgoing world, even if the transition is asynchronous.
    seenWorld = valid(world) and world:GetAddress() or nil
    active, settledWorld = nil, nil
    if state then
        local ok, err = pcall(undo, state)
        if not ok then log(tostring(err)) end
    end
end

-- Called again every 2 s until the budget expires: a save is applied bit by bit (after a pause right at loading no
-- container had its 64 items yet when the first boost came, 2026-11-23), so containers that grew big later get
-- their boost too. Each container is boosted once; undo() restores them all.
local function boost(state, world, now)
    local changed, boosted = state.changed or {}, state.boostedSet or {}
    local filled, big, added = 0, 0, 0
    for _, comp in ipairs(FindAllOf('ContainerObjectComponent') or {}) do
        local owner = valid(comp) and comp.InteractiveObject or nil
        if valid(owner) and valid(owner:GetWorld()) and owner:GetWorld():GetAddress() == state.world then
            local n = comp.ContentData:GetArrayNum()
            if n > 0 then filled = filled + 1 end
            if n >= minimumSize then big = big + 1 end
            local id = comp:GetAddress()
            if n >= minimumSize and comp.bContentRecreationBudgetSet and not boosted[id] then
                local original = comp.ContentRecreationBudget
                local applied = math.min(original * multiplier, maxBudget)
                if original > 0 and applied > original then
                    comp.ContentRecreationBudget = applied
                    boosted[id] = true
                    added = added + 1
                    changed[#changed + 1] = {
                        component = comp, original = original, applied = comp.ContentRecreationBudget,
                    }
                end
            end
        end
    end
    state.changed, state.boostedSet = changed, boosted
    if state.boosted then
        if added > 0 then log(('boosted %d more container budgets (%d in all)'):format(added, #changed)) end
        return
    end
    -- no container has its saved content yet: the save is still being applied (it waits while the game is paused).
    -- Try again on the next tick, for up to a minute.
    if filled == 0 and now - state.ready < 60 then return end
    state.boosted = true
    state.boostedAt = now
    local library = StaticFindObject('/Script/Engine.Default__SubsystemBlueprintLibrary')
    local klass = StaticFindObject('/Script/CashCleanerSim.InteractiveObjectSubsystem')
    if valid(library) and valid(klass) then
        state.objects = library:GetWorldSubsystem(world, klass)
    end
    state.lastChange = now
    log(('boosted %d container budgets %.2fs after world readiness (%d containers with content, %d big)')
        :format(#state.changed, now - state.ready, filled, big))
end

local function tick()
    local now, world = os.clock(), currentWorld()
    if not valid(world) then return end
    local address = world:GetAddress()
    if active and active.world ~= address then
        undo(active)
        active = nil
    end
    if seenWorld ~= address then
        settledWorld = nil
        local gm = world.AuthorityGameMode
        if not valid(gm) then return end
        if gm:GetClass():GetFName():ToString() ~= 'BP_TheMainGameMode_C' then
            seenWorld = address
            announce(false)
            return
        end
        local ps = FindFirstOf('BP_GameplayPlayerState_C')
        if not valid(ps) or not valid(ps:GetWorld()) or ps:GetWorld():GetAddress() ~= address then return end
        seenWorld = address
        active = {world = address, ready = now}
        announce(true)
    end
    if not active then return end
    -- The budget can expire while containers are still being reconstructed.
    -- Keep observing the world so its render optimizations can start later.
    if active.changed and now - (active.boostedAt or active.ready) >= budgetDuration then
        undo(active)
        log('container budget expired; still following world restoration')
    end
    if not active.boosted then
        -- while the game is paused its containers have no recreation budget yet (boosting then found none):
        -- boost once it runs
        if H.GetGameplayStatics():IsGamePaused(world) then return end
        if now - active.ready >= beginDelay then
            boost(active, world, now)
        end
        return
    end
    if active.changed and (active.nextBoost or 0) <= now then
        active.nextBoost = now + 2
        boost(active, world, now)
    end
    if valid(active.objects) then
        -- a paused game (its menu, or the window in the background) restores nothing: that is no settling
        -- (2026-11-23: a save settled at 2260 of its 16842 visual objects, and the pallet batching started early)
        if H.GetGameplayStatics():IsGamePaused(world) then
            if not active.pauseSeen then
                active.pauseSeen = true
                log('the game is paused: waiting for it before settling')
            end
            active.lastChange = now
            return
        end
        -- settled once the count stays within a small band for settleDelay seconds: money counters and other machines
        -- working in a loaded save make and remove a few objects all the time (2026-11-24: a save moved between 1651
        -- and 1658 for minutes after its restoration and never settled), while a restoration adds hundreds a second
        local count = active.objects.VisualObjectsList:GetArrayNum()
        if not active.count or math.abs(count - active.count) > math.max(16, math.floor(active.count * 0.002)) then
            active.count, active.lastChange = count, now
        elseif now - active.lastChange >= settleDelay then
            undo(active)
            settledWorld, active = address, nil
            announce(false)
            log(('settled with %d visual objects'):format(count))
        end
    end
end

LoopInGameThreadWithDelay(500, function()
    local ok, err = pcall(tick)
    if not ok then
        if active then pcall(undo, active) end
        active, settledWorld = nil, nil
        announce(false)
        log(tostring(err))
    end
end)

return {
    settledWorld = function()
        if not settledWorld then return nil end
        local world = currentWorld()
        if valid(world) and world:GetAddress() == settledWorld then return settledWorld end
    end,
    reset = reset,
}
