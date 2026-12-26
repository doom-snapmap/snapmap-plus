-- Compare the public tables returned by the actual kits (including aliases) to both LuaLS views.
local here = arg[0]:match("^(.*)[/\\][^/\\]*$") or "."
local root = here .. "/../.."
local dir = root .. "/src/sdk/lua"
package.path = here .. "/?.lua;" .. dir .. "/?.lua;" .. package.path
physics = require("sdk_physics")
net = { is_client = function() return true end }
on = {}

local function read(path)
    local file = assert(io.open(path, "r"))
    local text = file:read("a"):gsub("\r", "")
    file:close()
    assert(load(text, "@" .. path))
    return text
end

local function fields(source, class)
    local block = assert(source:match("%-%-%-@class " .. class .. "\n(.-)\n\n"), "missing " .. class)
    local result = {}
    for key, signature in block:gmatch("%-%-%-@field ([%w_]+)%?? ([^\n]+)") do
        assert(not result[key], "duplicate " .. class .. "." .. key)
        result[key] = signature
    end
    return result
end

local aggregate = read(root .. "/docs/snapmap-plus.d.lua")
local classes, count, symbols = {}, 0, 0
for name, class in aggregate:gmatch('%-%-%-@overload fun%(name: "([%w_]+)"%): (%w+)') do
    local stub = read(dir .. "/types/kits/" .. name .. ".d.lua")
    assert(stub:match("^%-%-%-@meta " .. name .. "\n"), "wrong module " .. name)
    assert(stub:find("---@type " .. class .. "\nlocal kit = {}\nreturn kit", 1, true), "wrong class for " .. name)
    local exports = require(name)
    assert(type(exports) == "table", "expected module " .. name)
    local declared = fields(aggregate, class)
    if name == "enemy_placement" then
        assert(exports == require("enemy_snapmap"), "enemy_placement no longer aliases enemy_snapmap")
    else
        local module = fields(stub, class)
        for key, signature in pairs(declared) do
            assert(module[key] == signature, "inconsistent signature " .. name .. "." .. key)
            module[key] = nil
        end
        assert(next(module) == nil, "extra stub fields for " .. name)
    end
    for key, signature in pairs(declared) do
        local value = exports[key]
        assert(value ~= nil, "stale declaration " .. name .. "." .. key)
        local kind = signature:match("^fun%(") and "function" or signature == "number" and "number" or "table"
        assert(type(value) == kind, "wrong export type " .. name .. "." .. key)
        symbols = symbols + 1
    end
    for key in pairs(exports) do
        if key ~= "__index" then
            assert(declared[key], "missing declaration " .. name .. "." .. key)
        end
    end
    assert(not classes[name], "duplicate kit " .. name)
    classes[name] = class
    count = count + 1
end
assert(count == 16, "expected all 16 embedded kits")
-- weapon.class rejects unknown fields and type mismatches. Each option offered by the
-- editor must be accepted by the real constructor. Binding is covered by test_weapon_class.
local weapon = require("weapon")
local sample = { boolean = true, number = 0, fun = function() end }
local options = {}
for key, signature in pairs(fields(aggregate, "WeaponClassSpec")) do
    options[key] = assert(sample[signature:match("^%w+")], "missing sample for " .. key)
end
assert(type(weapon.class(options).bind) == "function")
assert(type(weapon.class({reticle = {}, hud = {}}).bind) == "function")
print(("checked %d exports across %d kits"):format(symbols, count))
