-- weapon.lua -- Scripted Weapon (SWEP) domain kit over the DOOM 2016 Engine API.
-- Usage:
--   local weapon = require("weapon")
--   weapon.register("weapon/player/my_blade", {
--       cooldown = 0.45,
--       on_deploy = function(ply) ... end,
--       on_holster = function(ply) ... end,
--       primary_fire = function(ply, name, info)
--           -- custom attack; return false to suppress stock firing
--           return false
--       end,
--       secondary_fire = function(ply, name) ... end,
--       draw_hud = function(hud, ply) ... end,
--   })

local M = {}

local function matches_def(actual, wanted)
    if type(actual) ~= "string" or type(wanted) ~= "string" then return false end
    if actual == wanted then return true end
    local n = #wanted
    if #actual > n and actual:sub(#actual - n) == "/" .. wanted then return true end
    return false
end

function M.register(def_name, spec)
    assert(type(def_name) == "string" and def_name ~= "", "weapon.register needs a weapon decl name")
    assert(type(spec) == "table", "weapon.register needs a spec table")

    local key = "swep:" .. def_name
    local last_primary = -999
    local last_secondary = -999
    local cooldown = tonumber(spec.cooldown) or 0
    local alt_cooldown = tonumber(spec.alt_cooldown) or cooldown
    local alt_mask = tonumber(spec.alt_button) or 4 -- BUTTON_ALTFIRE / SECONDARY

    if spec.on_deploy then
        on.weapon_deploy(key, function(ply, name)
            if matches_def(name, def_name) then
                spec.on_deploy(ply, name)
            end
        end)
    end

    if spec.on_holster then
        on.weapon_holster(key, function(ply, name)
            if matches_def(name, def_name) then
                spec.on_holster(ply, name)
            end
        end)
    end

    if spec.primary_fire then
        on.weapon_fire(key, function(ply, name, info)
            if not matches_def(name, def_name) then return end
            local t = now()
            if cooldown > 0 and (t - last_primary) < cooldown then
                return false
            end
            last_primary = t
            return spec.primary_fire(ply, name, info)
        end)
    end

    if spec.secondary_fire then
        on.player_input(key .. ":alt", function(ply, cmd)
            local active = ply:active_weapon()
            if not matches_def(active, def_name) then return end
            if ((cmd.buttons or 0) & alt_mask) ~= 0 then
                local t = now()
                if alt_cooldown <= 0 or (t - last_secondary) >= alt_cooldown then
                    last_secondary = t
                    spec.secondary_fire(ply, active, cmd)
                end
                if spec.suppress_alt then
                    cmd.buttons = (cmd.buttons or 0) & (~alt_mask)
                end
            end
        end)
    end

    if spec.draw_hud then
        on.hud_paint(key .. ":hud", function(hud)
            local ps = players()
            local ply = ps and ps[1]
            if not ply then return end
            local active = ply:active_weapon()
            if matches_def(active, def_name) then
                spec.draw_hud(hud, ply, active)
            end
        end)
    end

    return {
        name = def_name,
        unregister = function()
            on.unhook("weapon_deploy", key)
            on.unhook("weapon_holster", key)
            on.unhook("weapon_fire", key)
            on.unhook("player_input", key .. ":alt")
            on.unhook("hud_paint", key .. ":hud")
        end,
    }
end

return M
