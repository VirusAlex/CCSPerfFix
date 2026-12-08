-- UV lamps in scenes with many overlapping lights. Three independent settings (config.lua):
-- optimizeUVLighting, with virtual shadow maps: while 20+ UV lamps shine, shorten their dim tail (radius 580 -> 440 cm,
--   the light at the lamp and the near falloff kept), distant local lights in VSM mode 2 and
--   r.Shadow.RadiusThreshold 0.08. Shadows stay on.
-- uvLightingRegularShadows, with regular shadow maps (virtual ones off, as on low shadow settings): while 20+ UV lamps
--   shine, r.Shadow.RadiusThreshold 0.08, so objects that cover less than that part of the screen cast no shadow.
--   2026-11-22, copy of a save with 29 lamps, 1920x1080: +3..7 FPS; the shorter radius gave nothing there.
-- uvLampShadows = false: UV lamps cast no shadows at all (+10..14 FPS there; their light then passes through objects).
--   Both of the last two may be on: the threshold then still trims the shadows of the other lights.
local H = require('UEHelpers')
local cfg = require('config')
local M = {}
local shadowMode = 'r.Shadow.Virtual.DistantLightMode'
local minimumShadowScreenRadius = 'r.Shadow.RadiusThreshold'
local denseShadowThreshold = 0.08
local lampClasses = {
    '/Game/Core/Objects/BP_UVLamp.BP_UVLamp_C',
    '/Game/Core/Objects/BP_UVLamp_Big.BP_UVLamp_Big_C',
}
local pointClass = '/Script/Engine.PointLightComponent'
local scanInterval = 5
local minimumLights = 20
local lampRadius, lampFalloff = 580, 8
local optimizedRadius = 440
local optimizedFalloff = lampFalloff * (optimizedRadius / lampRadius)^2

M.options = {
    vsm = cfg.optimizeUVLighting == true,
    regular = cfg.uvLightingRegularShadows == true,
    lampShadows = cfg.uvLampShadows ~= false,
}

local world, previousMode, previousThreshold, regularThreshold, nextScan
local edited, unshadowed = {}, {}
local function valid(o) return o ~= nil and o:IsValid() end
local function matches(a, b) return math.abs(a - b) < 0.001 end
local function say(msg) print('[CCSPerfFix] uv_lighting: ' .. msg .. '\n') end

local function unwrap(o)
    if o and type(o.get) == 'function' then return o:get() end
    return o
end

function M.wanted()
    return M.options.vsm or M.options.regular or not M.options.lampShadows
end

-- The classes are found once and kept; a lamp class is taken by loading its asset (one in memory comes back at once),
-- never by a name search. StaticFindObject of a class that is not loaded (BP_UVLamp_Big_C in a world without a big UV
-- lamp) makes UE4SS 3.0.1 walk every UObject, and in a big save that walk meets an object being destroyed: the game
-- crashed in UObject::GetOutermost reading 0xffffffffffffffff about 90 s after loading, every time (2026-12-02, a
-- player's save of 1100 hours, reproduced with it). A loaded class is kept in a rooted ObjectLibrary, so the garbage
-- collector does not unload it between scans.
local classes, holder, holders = {}, nil, 0
local function keep(obj)
    if not valid(holder) then
        local cls = StaticFindObject('/Script/Engine.ObjectLibrary') -- an engine class: always loaded
        holders = holders + 1
        holder = StaticConstructObject(cls, cls:GetOuter(), FName('CCSPerfFixUVLampClasses' .. holders), 0, 0x40000000)
        holder.bUseWeakReferences = false
    end
    local objects = unwrap(holder.Objects)
    objects[objects:GetArrayNum() + 1] = obj
end
local function classOf(path, load)
    local c = classes[path]
    if c ~= nil and valid(c) then return c end
    classes[path] = nil
    if load then
        local k = H.GetKismetSystemLibrary()
        local ok, loaded = pcall(function()
            return k:LoadClassAsset_Blocking(k:Conv_SoftClassPathToSoftClassRef(k:MakeSoftClassPath(path)))
        end)
        c = ok and loaded or nil
        if valid(c) then pcall(keep, c) end
    else
        c = StaticFindObject(path)
    end
    if not valid(c) then return nil end
    classes[path] = c
    return c
end

-- every UV lamp light of the world
local function lampLights(scene)
    local lights, seen = {}, {}
    local components = classOf(pointClass, false)
    if not valid(components) then return lights end
    local gameplay = H.GetGameplayStatics()
    for _, path in ipairs(lampClasses) do
        local klass = classOf(path, true)
        if valid(klass) then
            local actors = {}
            gameplay:GetAllActorsOfClass(scene, klass, actors)
            actors = unwrap(actors)
            local count = type(actors) == 'table' and #actors or actors:GetArrayNum()
            for i = 1, count do
                local actor = unwrap(actors[i])
                local light = valid(actor) and actor:GetComponentByClass(components) or nil
                if valid(light) and not seen[light:GetAddress()] then
                    seen[light:GetAddress()] = true
                    lights[#lights + 1] = light
                end
            end
        end
    end
    return lights
end

-- shining lamps that cast shadows (or would, without uvLampShadows = false)
local function shining(light)
    local id = light:GetAddress()
    return light:IsVisible() and (light.CastShadows or unshadowed[id] ~= nil) and light.Intensity > 0
        and not light.bUseInverseSquaredFalloff
end

-- the lamps whose radius the virtual shadow map mode shortens: the stock lamp light, or one shortened already
local function stockRadius(light)
    return edited[light:GetAddress()] or
        (matches(light.AttenuationRadius, lampRadius) and matches(light.LightFalloffExponent, lampFalloff))
end

local function restoreThreshold(system, previous)
    if previous ~= nil and valid(world)
        and matches(system:GetConsoleVariableFloatValue(minimumShadowScreenRadius), denseShadowThreshold) then
        system:ExecuteConsoleCommand(world, minimumShadowScreenRadius .. ' ' .. previous, nil)
    end
end

local function raiseThreshold(system, scene)
    local threshold = system:GetConsoleVariableFloatValue(minimumShadowScreenRadius)
    if threshold >= denseShadowThreshold then return nil end
    system:ExecuteConsoleCommand(scene, minimumShadowScreenRadius .. ' ' .. denseShadowThreshold, nil)
    assert(matches(system:GetConsoleVariableFloatValue(minimumShadowScreenRadius), denseShadowThreshold),
        'Shadow screen radius threshold was rejected')
    return threshold
end

-- the virtual shadow map settings back to the game's (the regular threshold and lamp shadows stay)
local function resetDense()
    local system = H.GetKismetSystemLibrary()
    if previousMode ~= nil and valid(world) and system:GetConsoleVariableIntValue(shadowMode) == 2 then
        system:ExecuteConsoleCommand(world, shadowMode .. ' ' .. previousMode, nil)
    end
    restoreThreshold(system, previousThreshold)
    for _, light in pairs(edited) do
        if valid(light) then
            if matches(light.AttenuationRadius, optimizedRadius) then light:SetAttenuationRadius(lampRadius) end
            if matches(light.LightFalloffExponent, optimizedFalloff) then light:SetLightFalloffExponent(lampFalloff) end
        end
    end
    previousMode, previousThreshold, edited = nil, nil, {}
end

function M.reset()
    resetDense()
    restoreThreshold(H.GetKismetSystemLibrary(), regularThreshold)
    regularThreshold = nil
    local n = 0
    for _, light in pairs(unshadowed) do
        if valid(light) and not light.CastShadows then
            light:SetCastShadows(true)
            n = n + 1
        end
    end
    if n > 0 then say(('%d UV lamps cast shadows again'):format(n)) end
    world, nextScan, unshadowed = nil, nil, {}
end

-- a setting switched for the session (ccsperf uv ...): everything goes back, the next scan applies the new set
function M.set(option, value)
    M.reset()
    M.options[option] = value
end

function M.update(scene)
    if not valid(scene) then return end
    if valid(world) and world:GetAddress() ~= scene:GetAddress() then M.reset() end
    local now = os.clock()
    if nextScan and now < nextScan then return end
    world, nextScan = scene, now + scanInterval
    for id, light in pairs(edited) do
        if not valid(light) then edited[id] = nil end
    end
    for id, light in pairs(unshadowed) do
        if not valid(light) then unshadowed[id] = nil end
    end
    local lights = lampLights(scene)

    if not M.options.lampShadows then
        local n = 0
        for _, light in ipairs(lights) do
            if light.CastShadows then
                light:SetCastShadows(false)
                unshadowed[light:GetAddress()] = light
                n = n + 1
            end
        end
        if n > 0 then say(('%d UV lamps without shadows (uvLampShadows = false)'):format(n)) end
    end

    local found, vsmFound = {}, {}
    for _, light in ipairs(lights) do
        if shining(light) then
            found[#found + 1] = light
            if stockRadius(light) then vsmFound[#vsmFound + 1] = light end
        end
    end
    local system = H.GetKismetSystemLibrary()
    local virtual = system:GetConsoleVariableIntValue('r.Shadow.Virtual.Enable') == 1

    local vsmWanted = M.options.vsm and virtual and #vsmFound >= minimumLights
    if previousMode ~= nil and not vsmWanted then resetDense() end

    -- regular shadow maps: only the shadow size threshold
    if M.options.regular and not virtual and #found >= minimumLights then
        if regularThreshold == nil then
            regularThreshold = raiseThreshold(system, scene)
            if regularThreshold ~= nil then
                say(('%d UV lamps shine: r.Shadow.RadiusThreshold %g -> %g (uvLightingRegularShadows)')
                    :format(#found, regularThreshold, denseShadowThreshold))
            end
        end
    elseif regularThreshold ~= nil then
        restoreThreshold(system, regularThreshold)
        say('r.Shadow.RadiusThreshold back to ' .. regularThreshold)
        regularThreshold = nil
    end

    -- virtual shadow maps: the stock lamps counted, as before
    if vsmWanted then
        if previousMode == nil then
            local current = system:GetConsoleVariableIntValue(shadowMode)
            if current == 1 then
                previousMode = current
                system:ExecuteConsoleCommand(scene, shadowMode .. ' 2', nil)
                assert(system:GetConsoleVariableIntValue(shadowMode) == 2, 'Virtual shadow map mode was rejected')
                previousThreshold = raiseThreshold(system, scene)
                say(('optimized shadows for %d nearby UV lights'):format(#vsmFound))
            end
        end
        if previousMode ~= nil then
            for _, light in ipairs(vsmFound) do
                local id = light:GetAddress()
                if not edited[id] then
                    edited[id] = light
                    light:SetAttenuationRadius(optimizedRadius)
                    light:SetLightFalloffExponent(optimizedFalloff)
                end
            end
        end
    end
end

return M
