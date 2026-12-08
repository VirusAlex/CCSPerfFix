-- Batch the visual-only packs attached to pallets (wooden and plastic ones). Their original actors keep ownership and
-- collision. Custom primitive data, if a pack has any, is part of the group key and set on the instanced component.
-- Coin rolls are left alone: their material is not built for instanced meshes, batched rolls were drawn with the
-- engine's default material (2026-11-23).
local H = require('UEHelpers')
local M = {}
local containers, membership = {}, {}
local worldAddress, enabled, work = nil, false, nil
local failed = false
local classes, libraries
local bootstrapped, nextScan, nextDistance, nextWorld = false, 0, 0, 0
local sampleCursor, observedWorld
local minimum, maxInstances = 4, 112
local nearSquared, farSquared = 150^2, 195^2
local noName
local identity = {
    Translation={X=0,Y=0,Z=0},
    Rotation={X=0,Y=0,Z=0,W=1},
    Scale3D={X=1,Y=1,Z=1},
}
local function valid(o) return o ~= nil and o:IsValid() end
local function log(s) print('[PalletRender] ' .. s .. '\n') end
local function address(o) return valid(o) and o:GetAddress() or nil end
local function vector(v) return {X=v.X,Y=v.Y,Z=v.Z} end
local function copyTransform(t)
    local q = t.Rotation
    return {Translation=vector(t.Translation),Rotation={X=q.X,Y=q.Y,Z=q.Z,W=q.W},Scale3D=vector(t.Scale3D)}
end
local function currentWorld()
    local gi = H.GetGameInstance()
    if valid(gi) then return gi:GetWorld() end
end

local function materialKey(mid)
    if not valid(mid) then return nil end
    if not mid:IsA(classes.mid) then return 'u:' .. mid:GetAddress() end
    local parent = mid.Parent
    if not valid(parent) then return nil end
    for _, field in ipairs({'DoubleVectorParameterValues','RuntimeVirtualTextureParameterValues','SparseVolumeTextureParameterValues','FontParameterValues'}) do
        if mid[field]:GetArrayNum() ~= 0 then return nil end
    end
    local values = {}
    for _, field in ipairs({'ScalarParameterValues','VectorParameterValues','TextureParameterValues'}) do
        local params = mid[field]
        for i=1,params:GetArrayNum() do
            local row = params[i]
            local info, value = row.ParameterInfo, row.ParameterValue
            local name = info.Name:ToString()
            if name ~= 'Seed' or field ~= 'ScalarParameterValues' then
                local key = field:sub(1,1) .. name .. ':' .. tostring(info.Association) .. ':' .. info.Index .. '='
                if field == 'ScalarParameterValues' then
                    value = string.format('%a',value)
                elseif field == 'VectorParameterValues' then
                    value = string.format('%a/%a/%a/%a',value.R,value.G,value.B,value.A)
                else
                    value = address(value) or 0
                end
                values[#values+1] = key .. value
            end
        end
    end
    table.sort(values)
    return 'm:' .. parent:GetAddress() .. '|' .. table.concat(values,'|')
end

local function destroy(component, owner)
    if valid(component) then
        component:SetVisibility(false,false)
        if valid(owner) then component:K2_DestroyComponent(owner) end
    end
end

local function drop(state)
    state.version = state.version + 1
    for _, entry in ipairs(state.entries or {}) do
        membership[entry.id] = nil
        if valid(entry.mesh) then entry.mesh:SetVisibility(true,false) end
    end
    for _, component in ipairs(state.components or {}) do destroy(component,state.pallet) end
    state.entries, state.components = {}, {}
    state.readyAt = os.clock() + 0.7
    state.built = false
end

local function dropWorld()
    for _, state in pairs(containers) do drop(state) end
    containers, membership, work, worldAddress = {}, {}, nil, nil
    nextScan, nextDistance, nextWorld = 0, 0, 0
    sampleCursor, observedWorld = nil, nil
end

local function invalidateContainer(context)
    local object = context:get()
    local state = containers[address(object)]
    if state then drop(state) end
end

local function invalidatePack(context)
    local state = membership[address(context:get())]
    if state then drop(state) end
end

local function bind(path, callback)
    if valid(StaticFindObject(path)) then RegisterHook(path,callback); return true end
end

-- the pack class through the engine (loaded: at once), never StaticFindObject while it may not be loaded: for an object
-- that is not loaded UE4SS 3.0.1 walks every UObject, and in a big save that walk crashed the game (2026-12-02, see
-- uv_lighting.lua)
local function packClass()
    local k = H.GetKismetSystemLibrary()
    local ok, cls = pcall(function()
        return k:LoadClassAsset_Blocking(k:Conv_SoftClassPathToSoftClassRef(k:MakeSoftClassPath('/Game/Core/Objects/BP_MoneyPack.BP_MoneyPack_C')))
    end)
    return ok and valid(cls) and cls or nil
end

local function bootstrap()
    if bootstrapped then return true end
    local pack = packClass()
    if not pack then return false end
    classes = {
        mid=StaticFindObject('/Script/Engine.MaterialInstanceDynamic'),
        ism=StaticFindObject('/Script/Engine.InstancedStaticMeshComponent'),
        pack=pack,
    }
    libraries = {
        math=StaticFindObject('/Script/Engine.Default__KismetMathLibrary'),
        material=StaticFindObject('/Script/Engine.Default__KismetMaterialLibrary'),
    }
    for _, object in pairs(classes) do if not valid(object) then return false end end
    for _, object in pairs(libraries) do if not valid(object) then return false end end
    noName = FName('None')
    local containerClass = '/Script/CashCleanerSim.ContainerObjectComponent:'
    bind(containerClass .. 'ShowContent',function(context,shown)
        local state = containers[address(context:get())]
        if state then state.hidden = not shown:get(); drop(state) end
    end)
    for _, name in ipairs({'VisualizeContent','OnInnerStatesAdded','OnInnerStatesRemoved','OnInnerStatesProcessed','SetClosed'}) do
        bind(containerClass .. name,invalidateContainer)
    end
    bind('/Script/CashCleanerSim.InteractiveObject:Initialize',invalidatePack)
    for _, name in ipairs({'UpdateMaterials','HandleModifiers','UpdateSeed'}) do
        bind('/Game/Core/Objects/BP_MoneyPack.BP_MoneyPack_C:' .. name,invalidatePack)
    end
    bootstrapped = true
    return true
end

local palletClasses = {'BP_Pallet_C', 'BP_PlasticPallet_C'}
local function findPallets(w, now)
    for _, palletClass in ipairs(palletClasses) do
        for _, pallet in ipairs(FindAllOf(palletClass) or {}) do
            local comp = valid(pallet) and pallet.ContainerComponent or nil
            if valid(comp) and address(pallet:GetWorld()) == w then
                local id = comp:GetAddress()
                if not containers[id] then
                    containers[id] = {container=comp,pallet=pallet,version=0,readyAt=now,entries={},components={},
                                      position=vector(pallet:K2_GetActorLocation())}
                end
            end
        end
    end
end

local function frozenMaterial(world, original)
    if not original:IsA(classes.mid) then return original end
    local frozen = libraries.material:CreateDynamicMaterialInstance(world,original.Parent,noName,1)
    assert(valid(frozen),'cannot retain instanced pack material')
    frozen:CopyParameterOverrides(original)
    return frozen
end

local function gather(job, pack)
    if not valid(pack) or not pack:IsA(classes.pack) or not pack.bInitialized or not pack.bVisual or pack.bHidden then return end
    local state = job.state
    local root = pack.RootComponent
    local anchor = valid(root) and root:GetAttachParent() or nil
    local mesh = pack.Mesh
    if not valid(anchor) or address(anchor:GetOwner()) ~= state.pallet:GetAddress()
       or not valid(mesh) or not mesh:IsVisible() or mesh.bHiddenInGame or mesh.CastShadow or not valid(mesh.StaticMesh) then return end
    local materials, fields = {}, {tostring(anchor:GetAddress()),tostring(mesh.StaticMesh:GetAddress())}
    local slots = mesh:GetNumMaterials()
    for slot=0,slots-1 do
        local material = mesh:GetMaterial(slot)
        local key = materialKey(material)
        if not key then return end
        materials[#materials+1] = material
        fields[#fields+1] = key
    end
    if slots == 0 then return end
    -- custom primitive data: instances of one group share one set of values
    local cpd = {}
    local readable = pcall(function()
        local data = mesh.CustomPrimitiveData.Data
        for i=1,data:GetArrayNum() do
            local v = data[i]
            if type(v) ~= 'number' then v = v:get() end
            cpd[i] = assert(tonumber(v))
        end
    end)
    if not readable then return end -- a pack whose data cannot be read keeps its own mesh
    if #cpd > 0 then
        local values = {}
        for i,v in ipairs(cpd) do values[i] = string.format('%a',v) end
        fields[#fields+1] = 'cpd=' .. table.concat(values,',')
    end
    local key = table.concat(fields,'\n')
    local group = job.groups[key]
    if not group or #group.items >= maxInstances then
        group={anchor=anchor,asset=mesh.StaticMesh,materials=materials,cpd=cpd,items={}}
        job.groups[key]=group
        job.order[#job.order+1]=group
    end
    local relative = libraries.math:MakeRelativeTransform(mesh:K2_GetComponentToWorld(),anchor:K2_GetComponentToWorld())
    group.items[#group.items+1] = {actor=pack,id=pack:GetAddress(),mesh=mesh,pose=copyTransform(relative)}
end

local function contentCount(container)
    local n = 0
    container.Content:ForEach(function() n = n + 1 end)
    return n
end

local function start(state, world)
    local items = {}
    state.container.Content:ForEach(function(_, value) items[#items+1] = value:get() end)
    state.contentCount = #items
    return {state=state,version=state.version,world=world,items=items,groups={},order={},item=1,group=1,instance=1}
end

local function prepare(job, group)
    local pallet = job.state.pallet
    local component = pallet:AddComponentByClass(classes.ism,true,identity,true)
    assert(valid(component),'cannot create instanced component')
    job.state.components[#job.state.components+1] = component
    component:SetVisibility(false,false)
    assert(component:SetStaticMesh(group.asset),'cannot assign pack mesh')
    component:SetCollisionEnabled(0)
    component:SetGenerateOverlapEvents(false)
    component:SetCastShadow(false)
    for slot,material in ipairs(group.materials) do
        component:SetMaterial(slot-1,frozenMaterial(job.world,material))
    end
    for i,value in ipairs(group.cpd or {}) do component:SetCustomPrimitiveDataFloat(i-1,value) end
    group.component = component
end

local function finish(job, group)
    local component, state = group.component, job.state
    state.pallet:FinishAddComponent(component,true,identity)
    assert(component:K2_AttachToComponent(group.anchor,noName,0,0,0,false),'cannot attach pack instances to pallet')
    for _, item in ipairs(group.items) do
        assert(valid(item.mesh) and valid(item.actor) and item.actor.bVisual and item.mesh:IsVisible())
    end
    for _, item in ipairs(group.items) do
        state.entries[#state.entries+1] = item
        membership[item.id]=state
        item.mesh:SetVisibility(false,false)
    end
    component:SetVisibility(true,false)
end

local function advance(job)
    local state = job.state
    if state.version ~= job.version or state.near or not valid(state.pallet) or not valid(state.container) then return true end
    if job.item <= #job.items then
        local last = math.min(job.item+23,#job.items)
        for i=job.item,last do gather(job,job.items[i]) end
        job.item = last+1
        return
    end
    local group = job.order[job.group]
    while group and #group.items < minimum do
        job.group = job.group+1
        group = job.order[job.group]
    end
    if not group then
        state.built = true
        state.dataCount = state.container.ContentData:GetArrayNum()
        return true
    end
    if not group.component then prepare(job,group) end
    local last = math.min(job.instance+31,#group.items)
    for i=job.instance,last do
        local item = group.items[i]
        assert(valid(item.actor) and valid(item.mesh) and item.actor.bVisual and item.mesh:IsVisible())
        assert(group.component:AddInstance(item.pose,false)>=0,'cannot add pack instance')
    end
    job.instance = last+1
    if job.instance > #group.items then
        finish(job,group)
        job.group,job.instance=job.group+1,1
    end
end

local function samplePallet()
    if sampleCursor and not containers[sampleCursor] then sampleCursor = nil end
    local id,state = next(containers,sampleCursor)
    if not id then id,state = next(containers) end
    if not state then return end
    sampleCursor = id
    if not valid(state.pallet) or not valid(state.container) then
        drop(state)
        containers[id],sampleCursor = nil,nil
        return
    end
    state.position = vector(state.pallet:K2_GetActorLocation())
    if state.built and state.dataCount ~= state.container.ContentData:GetArrayNum() then drop(state); return end
    -- the game restores a loaded save's pallet visuals in its own native loop, which calls none of the hooked
    -- container functions: a pallet batched before that finished gets more visual packs later. Recount its content
    -- at most every 15 s and rebuild it when that changed (2026-11-23: 11 000 packs stayed unbatched after an early
    -- settle of the world restoration).
    local now = os.clock()
    if state.built and (state.nextContentCheck or 0) <= now then
        state.nextContentCheck = now + 15
        if contentCount(state.container) ~= state.contentCount then drop(state) end
    end
end

local function monitorCamera(now)
    local controller = H.GetGameplayStatics():GetPlayerController(observedWorld,0)
    local manager = valid(controller) and controller.PlayerCameraManager or nil
    if not valid(manager) then nextDistance=now+0.5; return end
    local view = vector(manager:GetCameraLocation())
    for _,state in pairs(containers) do
        local p = state.position
        local x,y,z = p.X-view.X,p.Y-view.Y,p.Z-view.Z
        local dist = x*x+y*y+z*z
        local wasNear = state.near
        state.near = dist<nearSquared or (wasNear and dist<farSquared)
        if state.near and not wasNear and (state.built or #state.components>0) then drop(state) end
    end
    nextDistance = now+0.23
end

local function tick()
    if not enabled or not bootstrap() then return end
    local now = os.clock()
    if nextWorld<=now then
        local world = currentWorld()
        local w = address(world)
        if w~=worldAddress then dropWorld(); worldAddress=w end
        observedWorld,nextWorld = world,now+0.45
    end
    if not worldAddress or not valid(observedWorld) then return end
    if nextScan<=now then findPallets(worldAddress,now); nextScan=now+7.5 end
    samplePallet()
    if nextDistance<=now then monitorCamera(now) end
    if not work then
        for _, state in pairs(containers) do
            if not state.built and not state.near and not state.hidden and state.readyAt <= now then
                local ok, job = pcall(start,state,observedWorld)
                if ok then work = job else log(tostring(job)); state.readyAt = now + 30 end
                break
            end
        end
    end
    if not work then return end
    local ok, done = pcall(advance,work)
    if not ok then
        log(tostring(done))
        drop(work.state)
        work.state.readyAt = now + 30
    end
    if not ok or done then work = nil end
end

function M.enable(on)
    if on == enabled or (on and failed) then return end
    enabled = on
    if not on then dropWorld() end
end

function M.inspect()
    local stats = {pallets=0, packs=0, components=0, pending=0}
    for _, state in pairs(containers) do
        if state.built then
            stats.pallets = stats.pallets+1
            stats.packs = stats.packs + #state.entries
            stats.components = stats.components + #state.components
        elseif not state.near and not state.hidden then
            stats.pending = stats.pending + 1
        end
    end
    return stats
end

function M.tick()
    if not enabled then return end
    local ok,err = pcall(tick)
    if not ok then
        enabled, failed = false, true
        pcall(dropWorld)
        log(tostring(err))
    end
end
return M

