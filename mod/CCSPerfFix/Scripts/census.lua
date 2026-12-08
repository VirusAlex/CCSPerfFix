-- ccsperf census: what the scene draws right now, into the UE4SS log (and the console). Mesh, Niagara and light
-- components by the class of their actor: how many are visible and how many cast shadows; the idle wet-money effects;
-- where the player stands and looks. Takes about half a second on a big save (one scan of all such components).
local H = require('UEHelpers')
local M = {}

local function ownerClass(c)
    local o = c:GetOwner()
    if o and o:IsValid() then return o:GetClass():GetFName():ToString(), o end
end

function M.run(say)
    local t0 = os.clock()
    local pc = H.GetPlayerController()
    pcall(function()
        local pawn = pc.Pawn
        local p = pawn:K2_GetActorLocation()
        local r = pc:GetControlRotation()
        say(('census: player at (%.0f %.0f %.0f), pitch %.0f yaw %.0f'):format(p.X, p.Y, p.Z, r.Pitch, r.Yaw))
    end)
    local seen = {}
    for _, cls in ipairs({'StaticMeshComponent', 'InstancedStaticMeshComponent', 'HierarchicalInstancedStaticMeshComponent',
                          'SkeletalMeshComponent', 'NiagaraComponent', 'ProceduralMeshComponent', 'DynamicMeshComponent'}) do
        local n, vis, shadow, owners = 0, 0, 0, {}
        local instanced = cls:find('Instanced') ~= nil
        for _, c in ipairs(FindAllOf(cls) or {}) do
            local addr = c:GetAddress()
            if not seen[addr] then
                seen[addr] = true
                pcall(function()
                    local oc, owner = ownerClass(c)
                    if not oc then return end
                    n = n + 1
                    if not c:IsVisible() or c.bHiddenInGame or owner.bHidden then return end
                    vis = vis + 1
                    local cast = c.CastShadow and true or false
                    if cast then shadow = shadow + 1 end
                    local o = owners[oc] or {0, 0, 0}
                    o[1], o[2] = o[1] + 1, o[2] + (cast and 1 or 0)
                    if instanced then o[3] = o[3] + c:GetInstanceCount() end
                    owners[oc] = o
                end)
            end
        end
        say(('census %s: %d, %d visible, %d visible casting shadows'):format(cls, n, vis, shadow))
        local list = {}
        for k, v in pairs(owners) do list[#list + 1] = {k, v} end
        table.sort(list, function(a, b) return a[2][1] > b[2][1] end)
        for i = 1, math.min(15, #list) do
            local v = list[i][2]
            say(('census   %s: %d visible, %d shadow%s'):format(list[i][1], v[1], v[2],
                v[3] > 0 and (', ' .. v[3] .. ' instances') or ''))
        end
    end
    local idle, active = 0, 0
    for _, c in ipairs(FindAllOf('NiagaraComponent') or {}) do
        pcall(function()
            local a = c.Asset
            if a and a:IsValid() and a:GetFName():ToString() == 'NS_WetMoney' and c:IsVisible() then
                if c:IsActive() then active = active + 1 else idle = idle + 1 end
            end
        end)
    end
    say(('census wet effects visible: %d active, %d idle (idle ones should be 0 with NewCurrencyCore_PerfPackInit_P)')
        :format(active, idle))
    for _, cls in ipairs({'PointLightComponent', 'SpotLightComponent', 'RectLightComponent', 'DirectionalLightComponent'}) do
        local on, shadow, owners = 0, 0, {}
        for _, l in ipairs(FindAllOf(cls) or {}) do
            pcall(function()
                local oc, owner = ownerClass(l)
                if not oc or not l:IsVisible() or owner.bHidden or (l.Intensity or 1) <= 0 then return end
                on = on + 1
                local o = owners[oc] or {0, 0}
                o[1] = o[1] + 1
                if l.CastShadows then shadow = shadow + 1; o[2] = o[2] + 1 end
                owners[oc] = o
            end)
        end
        local list = {}
        for k, v in pairs(owners) do list[#list + 1] = ('%s %d/%d'):format(k, v[1], v[2]) end
        say(('census %s: %d on, %d with shadows; %s'):format(cls, on, shadow, table.concat(list, ', ')))
    end
    say(('census done in %.0f ms'):format((os.clock() - t0) * 1000))
end

return M
