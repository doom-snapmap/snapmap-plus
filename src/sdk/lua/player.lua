-- player.lua -- Player Camera, Swimming Volumes & Combat Movement domain kit
-- built on top of the DOOM 2016 Engine API (on.camera, on.player_move,
-- on.before_damage, set_water_level, add_impulse).

local M = {}

local DEG2RAD = math.pi / 180.0

local function angles_to_basis(pitch_deg, yaw_deg)
    local sp, cp = math.sin(pitch_deg * DEG2RAD), math.cos(pitch_deg * DEG2RAD)
    local sy, cy = math.sin(yaw_deg * DEG2RAD), math.cos(yaw_deg * DEG2RAD)
    local fwd   = { cp * cy, cp * sy, -sp }
    local right = { sy, -cy, 0 }
    local up    = { sp * cy, sp * sy, cp }
    return fwd, right, up
end

local function vx(v) return v.x or v[1] or 0 end
local function vy(v) return v.y or v[2] or 0 end
local function vz(v) return v.z or v[3] or 0 end

-- Collision-traced 3rd-person orbit / over-the-shoulder camera (DOOM world units).
-- opts: { distance=135, right=24, up=16, fov=85, wall_pad=12,
--         key="tp_cam", enabled=true }
function M.third_person_camera(opts)
    opts = opts or {}
    local key = tostring(opts.key or "player:third_person_camera")
    local cfg = {
        distance = tonumber(opts.distance) or 135,
        right    = tonumber(opts.right) or 24,
        up       = tonumber(opts.up) or 16,
        fov      = opts.fov and tonumber(opts.fov) or nil,
        wall_pad = tonumber(opts.wall_pad) or 12,
        enabled  = (opts.enabled ~= false),
    }

    on.camera(key, function(ply, view)
        if not cfg.enabled then return end
        if type(opts.predicate) == "function" and not opts.predicate(ply, view) then return end
        local ang = view.angles or { 0, 0, 0 }
        local fwd, right, up = angles_to_basis(ang.pitch or ang[1] or 0, ang.yaw or ang[2] or 0)
        local ox, oy, oz = vx(view.origin), vy(view.origin), vz(view.origin)
        local pivot = {
            x = ox + right[1] * cfg.right + up[1] * cfg.up,
            y = oy + right[2] * cfg.right + up[2] * cfg.up,
            z = oz + right[3] * cfg.right + up[3] * cfg.up,
        }
        local desired = {
            x = pivot.x - fwd[1] * cfg.distance,
            y = pivot.y - fwd[2] * cfg.distance,
            z = pivot.z - fwd[3] * cfg.distance,
        }
        local hit = trace(pivot, desired, 0, ply)
        local final_pos = desired
        if hit and hit.fraction and hit.fraction < 1.0 then
            local dist = math.max(0.25, cfg.distance * hit.fraction - cfg.wall_pad)
            final_pos = {
                x = pivot.x - fwd[1] * dist,
                y = pivot.y - fwd[2] * dist,
                z = pivot.z - fwd[3] * dist,
            }
        end
        return {
            origin = final_pos,
            angles = ang,
            fov = cfg.fov,
            drawviewer = true,
        }
    end)

    return {
        enable     = function() cfg.enabled = true end,
        disable    = function() cfg.enabled = false end,
        is_enabled = function() return cfg.enabled end,
        set        = function(patch)
            for k, v in pairs(patch or {}) do cfg[k] = v end
        end,
        remove     = function() on.unhook("camera", key) end,
    }
end

-- Native 3D swimming volume powered by idPhysics_Player::WaterMove.
-- spec: { mins={x,y,z}, maxs={x,y,z}, key="water_1",
--         on_enter=fn(ply), on_exit=fn(ply), surface_band=1.6 }
function M.water_volume(spec)
    assert(type(spec) == "table" and type(spec.mins) == "table" and type(spec.maxs) == "table",
        "player.water_volume needs mins and maxs vectors")
    local key = tostring(spec.key or "player:water_volume")
    local minx, miny, minz = vx(spec.mins), vy(spec.mins), vz(spec.mins)
    local maxx, maxy, maxz = vx(spec.maxs), vy(spec.maxs), vz(spec.maxs)
    local band = tonumber(spec.surface_band) or 1.6
    local inside = false

    on.player_move(key, function(ply)
        local pos = ply:position()
        if not pos then return end
        local px, py, pz = vx(pos), vy(pos), vz(pos)
        local in_xy = px >= minx and px <= maxx and py >= miny and py <= maxy
        local in_z  = pz >= minz and pz <= maxz
        if in_xy and in_z then
            local depth = maxz - pz
            local frac = math.max(0.45, math.min(1.0, depth / band))
            ply:set_water_level(frac)
            if not inside then
                inside = true
                if spec.on_enter then spec.on_enter(ply) end
            end
        elseif inside then
            inside = false
            ply:set_water_level(0.0)
            if spec.on_exit then spec.on_exit(ply) end
        end
    end)

    return {
        is_inside = function() return inside end,
        remove = function()
            on.unhook("player_move", key)
            local ps = players()
            local ply = ps and ps[1]
            if ply and inside then ply:set_water_level(0.0) end
            inside = false
        end,
    }
end

-- Souls-like dodge/roll with directional impulse and optional invulnerability frames.
-- spec: { impulse=9.5, lift=1.5, iframes=0.35, cooldown=0.8, key="dodge" }
function M.dodge(spec)
    spec = spec or {}
    local key = tostring(spec.key or "player:dodge")
    local impulse = tonumber(spec.impulse) or 9.5
    local lift = tonumber(spec.lift) or 1.5
    local iframes = tonumber(spec.iframes) or 0.35
    local cooldown = tonumber(spec.cooldown) or 0.8
    local last_dodge = -999
    local iframe_until = -999

    on.before_damage(key, function(victim)
        if victim and victim:is_player() and now() <= iframe_until then
            return false
        end
    end)

    return {
        trigger = function(ply, dir_xy)
            if not ply then return false end
            local t = now()
            if (t - last_dodge) < cooldown then return false end
            local dx, dy = 0, 0
            if type(dir_xy) == "table" then
                dx, dy = tonumber(vx(dir_xy)) or 0, tonumber(vy(dir_xy)) or 0
            else
                local ang = ply:view_angles()
                local yaw = (ang and (ang.yaw or ang[2]) or 0) * DEG2RAD
                dx, dy = math.cos(yaw), math.sin(yaw)
            end
            local len = math.sqrt(dx * dx + dy * dy)
            if len > 1e-4 then dx, dy = dx / len, dy / len end
            ply:add_impulse({ x = dx * impulse, y = dy * impulse, z = lift })
            last_dodge = t
            iframe_until = t + iframes
            return true
        end,
        in_iframes = function() return now() <= iframe_until end,
        remove = function() on.unhook("before_damage", key) end,
    }
end

return M
