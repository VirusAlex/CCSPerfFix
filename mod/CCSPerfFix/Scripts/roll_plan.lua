-- Plan restoration of uniform coin rolls from the selected save on a background worker.
local H = require('UEHelpers')
local root = debug.getinfo(1, 'S').source:gsub('^@', ''):gsub('\\', '/'):match('^(.*)/Scripts/')
local dll = root .. '/RestorePlan/roll_plan.dll'
local rollClass = '/Game/Core/Objects/BP_MoneyCoinRoll.BP_MoneyCoinRoll_C'
local loadEvent = '/Script/CashCleanerSim.SaveSubsystem:Load'
local expiry = 68
local rows, byFirst, deadline, begun, hits = {}, {}, nil, nil, 0

local function log(message)
    print('[CCSPerfFix] roll_plan: ' .. message .. '\n')
end

local function valid(object)
    return object ~= nil and object:IsValid()
end

local function unpackParam(parameter)
    if type(parameter) == 'userdata' then return parameter:get() end
    return parameter
end

local function guidBytes(guid)
    return string.pack('<I4I4I4I4', guid.A & 0xffffffff, guid.B & 0xffffffff, guid.C & 0xffffffff, guid.D & 0xffffffff)
end

local function clear()
    rows, byFirst, deadline, begun, hits = {}, {}, nil, nil, 0
end

local function parsePlan(raw)
    assert(raw:sub(1, 5) == 'CCSR1', 'unrecognized coin composition plan')
    local count, cursor = string.unpack('<I4', raw, 6)
    assert(count > 0 and count <= 100000, 'invalid plan size')
    for _ = 1, count do
        local id, coinCount, nameLength
        id, coinCount, nameLength, cursor = string.unpack('<c16I2I1', raw, cursor)
        local tag = raw:sub(cursor, cursor + nameLength - 1)
        assert(coinCount > 0 and coinCount <= 1024 and tag:find('^Object%.Property%.Denomination%.%u+%.%w+$'),
            'invalid plan row')
        cursor = cursor + nameLength
        local members = raw:sub(cursor, cursor + coinCount * 16 - 1)
        assert(#members == coinCount * 16, 'incomplete plan row')
        cursor = cursor + coinCount * 16
        local recipe = { count = coinCount, members = members }
        rows[id] = recipe
        local first = members:sub(1, 16)
        if byFirst[first] == nil then
            byFirst[first] = recipe
        elseif byFirst[first] and byFirst[first].members ~= members then
            byFirst[first] = false
        end
    end
    assert(cursor == #raw + 1, 'unexpected end of plan')
    return count
end

local initialized, unbound
local function install()
    if not valid(StaticFindObject(loadEvent)) then return end
    local match = package.loadlib(dll, 'match_roll_members')
    local start = package.loadlib(dll, 'start_roll_plan')
    local take = package.loadlib(dll, 'take_roll_plan')
    initialized = true
    if not (match and start and take) then return end

    local system = H.GetKismetSystemLibrary()
    local class = system:LoadClassAsset_Blocking(system:Conv_SoftClassPathToSoftClassRef(system:MakeSoftClassPath(rollClass)))
    if not valid(class) then return end
    local scope = FName('CCSPreparedCoinComposition')
    RegisterHook(rollClass .. ':NeedAlignOnThrown', function(context)
        if not deadline then return end
        local roll = context:get()
        if not valid(roll) or not roll:ActorHasTag(scope) then return end
        if not next(rows) then
            local raw = take()
            if not raw then return end
            local ok, count = pcall(parsePlan, raw)
            if not ok then clear(); return end
            log(('prepared %d rolls, first use %.3fs after load request'):format(count, os.clock() - begun))
        end
        local comp = roll.CompositionObject
        if not valid(comp) then return end
        local states = comp.InnerStates
        local count = states:GetArrayNum()
        if count < 3 then return end
        local recipe = rows[guidBytes(roll.UniqueID)] or byFirst[guidBytes(states[1])]
        if not recipe or recipe.count ~= count or not match(states:GetArrayDataAddress(), recipe.members) then return end
        hits = hits + 1
        if hits == 1 or hits == 1000 then log(('used verified compositions %d times'):format(hits)) end
        return true
    end)
    RegisterHook(loadEvent, function(_, _, slot, backup)
        clear()
        local index = unpackParam(slot)
        if type(index) ~= 'number' or index < 0 or index > 999 or unpackParam(backup) then return end
        local saved = system:GetProjectSavedDirectory():ToString():gsub('\\', '/'):gsub('/+$', '')
        local started = start(saved .. ('/SaveGames/PlayerDataSlot%d.sav'):format(index))
        if started then
            begun = os.clock()
            deadline = begun + expiry
            log(('submitted slot %d'):format(index))
        elseif started == nil and not unbound then
            -- nil: roll_plan.dll found no Lua bridge in this UE4SS build (src/ue4ss_lua.inc)
            unbound = true
            log('off: roll_plan.dll cannot use this UE4SS build, coin rolls are restored as without the mod')
        end
    end)
end

LoopInGameThreadWithDelay(500, function()
    if deadline and os.clock() >= deadline then clear() end
    if initialized then return end
    local ok, err = pcall(install)
    if not ok then
        initialized = true
        log(tostring(err))
    end
end)

return true
