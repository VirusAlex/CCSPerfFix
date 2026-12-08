-- Identity of the installed game build (2026-11-24): the shipping exe's PE header (link time stamp, image size,
-- checksum) and the sizes of the game's own containers in Content/Paks (a content-only Steam update can leave the
-- exe as it was). Mods compare it with the builds they were made and checked for. Only the game's own files are read,
-- never the ~mods folder. The same identity is computed by NewCurrency's tools/game_build.py.
local M = {}

-- The DLC's container is not in it (2026-11-29): players without the DLC have none, and their identity differed
-- from the same build with it (a false "other build" warning, CCSPerfFix in safe mode). The mods copy nothing from it.
local CONTAINERS = {
    'CashCleanerSimulator-Windows.utoc', 'CashCleanerSimulator-Windows.ucas', 'CashCleanerSimulator-Windows.pak',
    'global.utoc', 'global.ucas',
}

local function size(path)
    local f = io.open(path, 'rb')
    if not f then return '-' end
    local n = f:seek('end')
    f:close()
    return tostring(n)
end

-- folder of the game's binaries (…/CashCleanerSimulator/Binaries/Win64), from this file's own path
local function binaries()
    local here = debug.getinfo(1, 'S').source:gsub('^@', ''):gsub('\\', '/')
    return here:match('^(.*)/ue4ss/Mods/')
end

-- {id = 'exe <stamp>-<image>-<checksum> content <sizes>', exe = ..., content = ...}, or nil and the reason
function M.identify()
    local win64 = binaries()
    if not win64 then return nil, 'the game folder is not found from ' .. tostring(debug.getinfo(1, 'S').source) end
    local f = io.open(win64 .. '/CashCleanerSim-Win64-Shipping.exe', 'rb')
    if not f then return nil, 'the game exe cannot be read' end
    local head = f:read(4096)
    f:close()
    if not head or #head < 512 then return nil, 'the game exe header is short' end
    local pe = string.unpack('<I4', head, 0x3C + 1)
    if pe + 24 + 68 > #head or head:sub(pe + 1, pe + 4) ~= 'PE\0\0' then return nil, 'the game exe header is unknown' end
    local stamp = string.unpack('<I4', head, pe + 8 + 1)
    local image = string.unpack('<I4', head, pe + 24 + 56 + 1)
    local checksum = string.unpack('<I4', head, pe + 24 + 64 + 1)
    local paks = win64:gsub('/Binaries/Win64$', '') .. '/Content/Paks/'
    local sizes = {}
    for i, name in ipairs(CONTAINERS) do sizes[i] = size(paks .. name) end
    local exe = ('%08x-%08x-%08x'):format(stamp, image, checksum)
    local content = table.concat(sizes, '-')
    return {id = ('exe %s content %s'):format(exe, content), exe = exe, content = content}
end

-- a message on screen through the Messenger logic mod (ModActor_C) when it is installed, else nothing; true if shown
function M.show(text)
    local shown = false
    pcall(function()
        for _, actor in ipairs(FindAllOf('ModActor_C') or {}) do
            if actor:IsValid() and actor:GetFullName():find('/Game/Mods/Messenger/ModActor', 1, true) then
                actor:ShowMessage(text)
                shown = true
                return
            end
        end
    end)
    return shown
end

return M
