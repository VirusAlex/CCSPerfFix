-- Money packs on pallets as instances, the way the game draws bills and coins in containers (2026-11-24).
--
-- When a container (a pallet) takes an object, the game builds a temporary visual object of it and keeps a record
-- (UContainerObjectComponent content data); objects whose own bSupportsInstancing is true are then drawn as instances
-- of a shared instanced mesh with the record's mesh and materials, the others are spawned as actors (15 000 pack
-- actors with 14 components each on the user's save: most of the time of a save's restoration). Packs are not
-- instancing-capable in the game, and each pack makes its own dynamic materials (wetness, dirt, marks, a random seed).
--
-- Right after a visual pack's Initialize this sets, for a clean pack (no marks on its top or bottom bill, no saved
-- modifier such as dirt, wetness, ink or goo), the two mesh slots to the game's shared materials of its top and
-- bottom bills (FL_Visual Get Desired Pack Material: denomination, fake, rare) and its bSupportsInstancing to true;
-- such packs are then drawn as instances, all packs of one look on a container in one instanced mesh. Marked or worn
-- packs, mixed packs (bills of several denominations: the Blueprint paints their tape grey in the pack's own material
-- and their sides vary with the seed), packs whose material is not a shared one (NewCurrencyCore without its cooked
-- materials hands out dynamic ones) and physical packs keep the game's way (actors, their own materials): the flag
-- is always set, as a pooled actor keeps it. Lost on instanced packs: the random per-pack seed variation (the pallet
-- batching drops it too).
--
-- A pack actor comes back from the pool with the shared materials set here for an earlier pack, while the Blueprint
-- remakes its own dynamic materials only when the base material changes and otherwise keeps updating the old ones
-- (tape, wetness, dirt, marks) that are no longer on the mesh. Every pack kept the game's way gets its own dynamic
-- materials (TopMaterial, BottomMaterial) put back on the mesh. A visual pack without bills yet (the game fills it later
-- without another Initialize, as a money block in hand does) is left the game's way as well.
local M = {samples = {}}

local PACK = '/Game/Core/Objects/BP_MoneyPack.BP_MoneyPack_C'
local stats = {instanced = 0, unfilled = 0, marked = 0, worn = 0, mixed = 0, dynamic = 0, physical = 0, restored = 0,
    errors = 0}
local flv, utils, micClass, installed, mixedTag

local function valid(o) return o ~= nil and o:IsValid() end

-- true for a pack without bills yet: the game takes it from the pool and fills it afterwards without another
-- Initialize (a money block in hand: GetVisualObject, then OverrideData), and its denomination here is still the one of
-- the pooled actor's former pack (2026-11-24: two mixed hryvnia packs in hand got the shared 2000 material, blue tape);
-- true as well when it cannot be read
local function unfilled(pack)
    local ok, n = pcall(function() return pack.CompositionObject.InnerStates:GetArrayNum() end)
    return not ok or n == 0
end

-- true for a pack of several denominations; true as well when the tag cannot be read
local function mixed(pack)
    mixedTag = mixedTag or {TagName = FName('Object.Property.Mixed')}
    local ok, has = pcall(function() return pack.GameplayTags:HasTag(mixedTag, false) end)
    return not ok or has == true
end

-- the pack's own dynamic materials back on its mesh where a shared one set here for an earlier pack still is
local function restoreOwn(pack)
    local mesh = pack.Mesh
    local own = {pack.TopMaterial, pack.BottomMaterial}
    for slot = 0, 1 do
        local m = own[slot + 1]
        if valid(m) then
            local current = mesh:GetMaterial(slot)
            if not valid(current) or current:GetAddress() ~= m:GetAddress() then
                mesh:SetMaterial(slot, m)
                stats.restored = stats.restored + 1
            end
        end
    end
end

local function tagCount(container)
    local ok, n = pcall(function() return container.GameplayTags:GetArrayNum() end)
    return ok and n or 0
end

-- a modifier above zero (dirt, wetness, ink, goo, ...) on the pack's modifier component (its saved modifiers are there
-- after Initialize); true when it cannot be read. (FindTypedObjectData_Modifier hands its map to Lua empty.)
local function worn(pack)
    local any, n = false, 0
    local read = pcall(function()
        pack.ModifierObject.SelfModifiers:ForEach(function(key, value)
            local v = value:get()
            n = n + 1
            if type(v) ~= 'number' or v > 0 then any = true end
            if #M.samples < 8 and type(v) == 'number' and v > 0 then
                M.samples[#M.samples + 1] = key:get().TagName:ToString() .. '=' .. tostring(v)
            end
        end)
    end)
    return any or not read
end

local function shared(material)
    return valid(material) and micClass ~= nil and material:IsA(micClass)
end

local function onInitialize(ctx, visual)
    local pack = ctx:get()
    if not valid(pack) then return end
    local instance = false
    local ok, err = pcall(function()
        if not visual:get() then
            stats.physical = stats.physical + 1
            return
        end
        if unfilled(pack) then
            stats.unfilled = stats.unfilled + 1
            return
        end
        if tagCount(pack.TopMarks) > 0 or tagCount(pack.BottomMarks) > 0 then
            stats.marked = stats.marked + 1
            return
        end
        if worn(pack) then
            stats.worn = stats.worn + 1
            return
        end
        if mixed(pack) then
            stats.mixed = stats.mixed + 1
            return
        end
        local world = pack:GetWorld()
        local top = flv['Get Desired Pack Material'](flv, pack.TopRare, pack.TopFake, pack.TopDenomination, world)
        local bottom = flv['Get Desired Pack Material'](flv, pack.BottomRare, pack.BottomFake, pack.BottomDenomination, world)
        if not (shared(top) and shared(bottom)) then
            stats.dynamic = stats.dynamic + 1
            return
        end
        pack.Mesh:SetMaterial(0, top)
        pack.Mesh:SetMaterial(1, bottom)
        instance = true
        stats.instanced = stats.instanced + 1
    end)
    if not ok then
        stats.errors = stats.errors + 1
        if stats.errors == 1 then print('[CCSPerfFix] pack_instancing: ' .. tostring(err) .. '\n') end
    end
    if not instance then
        local okR, errR = pcall(restoreOwn, pack)
        if not okR then
            stats.errors = stats.errors + 1
            if stats.errors == 1 then print('[CCSPerfFix] pack_instancing: ' .. tostring(errR) .. '\n') end
        end
    end
    pcall(function() pack.bSupportsInstancing = instance end)
end

-- installs the hook once the pack class and FL_Visual are loaded (they load with the first world)
function M.install()
    if installed then return true end
    -- the classes through the engine (loaded ones come back at once), never StaticFindObject while they may not be
    -- loaded: for an object that is not loaded UE4SS 3.0.1 walks every UObject, and in a big save that walk crashed
    -- the game (2026-12-02, see uv_lighting.lua); the default object is looked up only once its class is loaded
    local k = StaticFindObject('/Script/Engine.Default__KismetSystemLibrary')
    if not valid(k) then return false end
    local loaded = {}
    for _, path in ipairs({PACK, '/Game/Core/Objects/System/FL_Visual.FL_Visual_C'}) do
        local ok, cls = pcall(function() return k:LoadClassAsset_Blocking(k:Conv_SoftClassPathToSoftClassRef(k:MakeSoftClassPath(path))) end)
        if not (ok and valid(cls)) then return false end
        loaded[#loaded + 1] = cls
    end
    flv = StaticFindObject('/Game/Core/Objects/System/FL_Visual.Default__FL_Visual_C')
    utils = StaticFindObject('/Script/CashCleanerSim.Default__InteractiveObjectUtils')
    micClass = StaticFindObject('/Script/Engine.MaterialInstanceConstant')
    if not (valid(flv) and valid(utils) and valid(micClass)) then return false end
    RegisterHook(PACK .. ':Initialize', onInitialize)
    installed = true
    return true
end

function M.stats()
    return stats
end

return M
