-- player.lua -- Player Camera, Swimming Volumes & 3P Action-RPG / Dark Souls Kit
-- built on top of the DOOM 2016 Engine API (play_third_person_anim, set_body_yaw,
-- on.camera, on.before_player_input, on.player_move, on.before_damage, on.hud_paint,
-- combat.swing / combat.damage_hit, and ui.world_to_screen).

local M = {}

local DEG2RAD = math.pi / 180.0
local RAD2DEG = 180.0 / math.pi

local next_key_id = 0
local function alloc_key(prefix, explicit)
    if type(explicit) == "string" and explicit ~= "" then return explicit end
    next_key_id = next_key_id + 1
    return prefix .. ":" .. tostring(next_key_id)
end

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

local function normalize_angle(deg)
    local a = (deg + 180.0) % 360.0
    if a < 0 then a = a + 360.0 end
    return a - 180.0
end

local function angle_delta(from_deg, to_deg)
    return normalize_angle(to_deg - from_deg)
end

local function safe_now()
    if type(now) == "function" then
        local t = now()
        if type(t) == "number" then return t end
    end
    return 0.0
end

local function read_view_yaw(ply)
    if ply and ply.view_angles then
        local ok, ang = pcall(function() return ply:view_angles() end)
        if ok and type(ang) == "table" then
            return tonumber(ang.yaw or ang[2]) or 0.0
        end
    end
    if ply and ply.yaw then
        local ok, y = pcall(function() return ply:yaw() end)
        if ok and type(y) == "number" then return y end
    end
    return 0.0
end

local function read_pos(ent)
    if not ent then return nil end
    if type(ent) == "table" and (ent.x ~= nil or ent[1] ~= nil) and type(ent.position) ~= "function" then
        return { x = vx(ent), y = vy(ent), z = vz(ent) }
    end
    if ent.position then
        local ok, p = pcall(function() return ent:position() end)
        if ok and type(p) == "table" then
            return { x = vx(p), y = vy(p), z = vz(p) }
        end
    end
    return nil
end

local function is_ent_alive(ent)
    if not ent then return false end
    if ent.alive then
        local ok, a = pcall(function() return ent:alive() end)
        if ok then return a == true end
    end
    if ent.health then
        local ok, hp = pcall(function() return ent:health() end)
        if ok and type(hp) == "number" then return hp > 0 end
    end
    return read_pos(ent) ~= nil
end

-- Computes a 360-degree / 8-way world yaw in degrees from camera yaw and
-- player movement axes (forward > 0 forward, right > 0 strafe right).
-- Returns cam_yaw_deg when movement input is zero.
function M.input_dir_yaw(cam_yaw_deg, forward, right)
    local f = tonumber(forward) or 0
    local r = tonumber(right) or 0
    local cy_deg = tonumber(cam_yaw_deg) or 0
    if math.abs(f) < 1e-4 and math.abs(r) < 1e-4 then
        return normalize_angle(cy_deg)
    end
    local rad = cy_deg * DEG2RAD
    local cy, sy = math.cos(rad), math.sin(rad)
    -- DOOM basis: forward = (cos yaw, sin yaw), right = (sin yaw, -cos yaw)
    local dx = f * cy + r * sy
    local dy = f * sy - r * cy
    return normalize_angle(math.atan(dy, dx) * RAD2DEG)
end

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
        local hit = physics.trace(pivot, desired, { ignore = ply })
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

local function resolve_query_player(ply)
    if ply ~= nil then return ply end
    if type(player) == "table" and type(player.local_player) == "function" then
        local lp = player.local_player()
        if lp then return lp end
    end
    if type(player) == "table" and type(player.all) == "function" then
        local ps = player.all()
        if ps and ps[1] then return ps[1] end
    end
    return nil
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
    local state = setmetatable({}, { __mode = "k" })

    on.player_move(key, function(ply)
        if not ply then return end
        local pos = ply:position()
        if not pos then return end
        local px, py, pz = vx(pos), vy(pos), vz(pos)
        local in_xy = px >= minx and px <= maxx and py >= miny and py <= maxy
        local in_z  = pz >= minz and pz <= maxz
        local was_in = (state[ply] == true)
        if in_xy and in_z then
            local depth = maxz - pz
            local frac = math.max(0.45, math.min(1.0, depth / band))
            ply:set_water_level(frac)
            if not was_in then
                state[ply] = true
                if spec.on_enter then spec.on_enter(ply) end
            end
        elseif was_in then
            state[ply] = false
            ply:set_water_level(0.0)
            if spec.on_exit then spec.on_exit(ply) end
        end
    end)

    return {
        is_inside = function(ply)
            if ply ~= nil then return state[ply] == true end
            local q = resolve_query_player(nil)
            if q and state[q] == true then return true end
            for _, v in pairs(state) do
                if v == true then return true end
            end
            return false
        end,
        remove = function()
            on.unhook("player_move", key)
            local ps = type(player) == "table" and type(player.all) == "function" and player.all() or nil
            if ps then
                for i = 1, #ps do
                    local ply = ps[i]
                    if ply and state[ply] then
                        ply:set_water_level(0.0)
                    end
                end
            end
            for k in pairs(state) do state[k] = nil end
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
    local state = setmetatable({}, { __mode = "k" })

    local function pstate(ply)
        local s = state[ply]
        if not s then
            s = { last_dodge = -999, iframe_until = -999 }
            state[ply] = s
        end
        return s
    end

    on.before_damage(key, function(victim)
        if victim and victim:is_player() then
            local s = state[victim]
            if s and now() <= s.iframe_until then
                return false
            end
        end
    end)

    return {
        trigger = function(ply, dir_xy)
            if not ply then return false end
            local s = pstate(ply)
            local t = now()
            if (t - s.last_dodge) < cooldown then return false end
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
            s.last_dodge = t
            s.iframe_until = t + iframes
            return true
        end,
        in_iframes = function(ply)
            local q = resolve_query_player(ply)
            local s = q and state[q] or nil
            if s then return now() <= s.iframe_until end
            if ply == nil then
                local t = now()
                for _, entry in pairs(state) do
                    if t <= entry.iframe_until then return true end
                end
            end
            return false
        end,
        remove = function()
            on.unhook("before_damage", key)
            for k in pairs(state) do state[k] = nil end
        end,
    }
end

-- Full 8-way / 360-degree Dark Souls omni-directional roll over native 3P body yaw,
-- optional MD6 root-motion clip playback (or ease-out velocity-curve fallback),
-- configurable i-frame window, stamina cost hook, and recovery input lock.
--
-- dir_yaw: number (degrees), {x, y} direction table, or nil (uses opts.forward/right or view yaw)
-- opts: {
--   anim = string|integer|nil, root_motion = boolean (default true when anim set),
--   blend_in = 0.05, blend_out = 0.08, rate = 1.0, flags = 0,
--   duration = 0.55, recovery_lock = duration,
--   iframe_start = 0.05, iframe_end = 0.35,
--   speed = 11.5, lift = 1.2,               -- velocity-curve fallback when no root-motion clip runs
--   stamina_cost = 0, can_spend_stamina = fn(cost)->bool, spend_stamina = fn(cost),
--   stamina = { current = n, max = n },     -- optional shared stamina pool table
--   lock_input = true, restore_yaw = true,
--   on_iframe_dodge = fn(hit), on_finish = fn(ply, cancelled),
--   key = string
-- }
function M.omni_roll(ply, dir_yaw, opts)
    assert(ply ~= nil, "player.omni_roll needs a player entity")
    opts = opts or {}

    local cost = tonumber(opts.stamina_cost) or 0
    if cost > 0 then
        if type(opts.can_spend_stamina) == "function" then
            if not opts.can_spend_stamina(cost) then return nil, "not enough stamina" end
        elseif type(opts.stamina) == "table" then
            if (tonumber(opts.stamina.current) or 0) < cost then return nil, "not enough stamina" end
        end
        if type(opts.spend_stamina) == "function" then
            local spent = opts.spend_stamina(cost)
            if spent == false then return nil, "not enough stamina" end
        elseif type(opts.stamina) == "table" then
            opts.stamina.current = math.max(0, (tonumber(opts.stamina.current) or 0) - cost)
        end
    end

    local roll_yaw
    if type(dir_yaw) == "number" then
        roll_yaw = normalize_angle(dir_yaw)
    elseif type(dir_yaw) == "table" then
        local dx, dy = tonumber(vx(dir_yaw)) or 0, tonumber(vy(dir_yaw)) or 0
        if math.abs(dx) > 1e-4 or math.abs(dy) > 1e-4 then
            roll_yaw = normalize_angle(math.atan(dy, dx) * RAD2DEG)
        else
            roll_yaw = read_view_yaw(ply)
        end
    else
        roll_yaw = M.input_dir_yaw(read_view_yaw(ply), opts.forward or 0, opts.right or 0)
    end

    local key          = alloc_key("player:omni_roll", opts.key)
    local duration     = math.max(0.05, tonumber(opts.duration) or 0.55)
    local rec_lock     = tonumber(opts.recovery_lock) or duration
    local iframe_start = tonumber(opts.iframe_start) or 0.05
    local iframe_end   = tonumber(opts.iframe_end) or 0.35
    local lock_input   = (opts.lock_input ~= false)
    local restore_yaw  = (opts.restore_yaw ~= false)
    local speed        = tonumber(opts.speed) or 11.5
    local lift         = tonumber(opts.lift) or 1.2
    local blend_in     = tonumber(opts.blend_in) or 0.05
    local blend_out    = tonumber(opts.blend_out) or 0.08
    local rate         = tonumber(opts.rate) or 1.0
    local start_t      = safe_now()
    local active       = true
    local using_rm     = false
    local played_anim  = false
    local end_timer    = nil

    if ply.set_body_yaw then
        ply:set_body_yaw(roll_yaw)
    end

    if opts.anim ~= nil and ply.play_third_person_anim then
        local want_rm = (opts.root_motion ~= false)
        played_anim = ply:play_third_person_anim(opts.anim, {
            blend_in    = blend_in,
            rate        = rate,
            duration    = duration,
            root_motion = want_rm,
            yaw         = roll_yaw,
            flags       = opts.flags,
        }) == true
        using_rm = played_anim and want_rm
    end

    local rad = roll_yaw * DEG2RAD
    local rdx, rdy = math.cos(rad), math.sin(rad)

    if not using_rm and ply.add_impulse then
        ply:add_impulse({ x = rdx * speed, y = rdy * speed, z = lift })
    end

    local function finish(cancelled)
        if not active then return end
        active = false
        on.unhook("before_damage", key)
        if lock_input then on.unhook("before_player_input", key) end
        if not using_rm then on.unhook("player_move", key) end
        if end_timer and end_timer.cancel then end_timer:cancel() end
        end_timer = nil
        if played_anim and ply.stop_third_person_anim then
            ply:stop_third_person_anim(blend_out)
        end
        if restore_yaw and ply.clear_body_yaw then
            ply:clear_body_yaw()
        end
        if type(opts.on_finish) == "function" then
            opts.on_finish(ply, cancelled == true)
        end
    end

    on.before_damage(key, function(victim, hit)
        if not active or victim ~= ply then return end
        local el = safe_now() - start_t
        if el >= duration then
            finish(false)
            return
        end
        if el >= iframe_start and el <= iframe_end then
            if type(opts.on_iframe_dodge) == "function" then
                opts.on_iframe_dodge(hit)
            end
            return false
        end
    end)

    if lock_input then
        on.before_player_input(key, function(p, cmd)
            if not active or p ~= ply then return end
            local el = safe_now() - start_t
            if el >= duration then
                finish(false)
                return
            end
            if el < rec_lock and cmd then
                if cmd.clear_move then cmd:clear_move() end
                if cmd.clear_button then
                    cmd:clear_button("PRIMARY")
                    cmd:clear_button("SECONDARY")
                    cmd:clear_button("MELEE")
                end
            end
        end)
    end

    if not using_rm then
        on.player_move(key, function(p)
            if not active or p ~= ply then return end
            local el = safe_now() - start_t
            if el >= duration then
                finish(false)
                return
            end
            -- Smooth ease-out horizontal velocity curve during roll travel window.
            local u = math.max(0.0, math.min(1.0, el / duration))
            local falloff = (1.0 - u) * (1.0 - u)
            if p.velocity and p.set_velocity then
                local v = p:velocity()
                local vz_cur = v and vz(v) or 0.0
                p:set_velocity({ x = rdx * speed * falloff, y = rdy * speed * falloff, z = vz_cur })
            end
        end)
    end

    if type(after) == "function" then
        end_timer = after(duration, function() finish(false) end)
    end

    return {
        active = function()
            if active and (safe_now() - start_t) >= duration then finish(false) end
            return active
        end,
        in_iframes = function()
            if not active then return false end
            local el = safe_now() - start_t
            if el >= duration then finish(false); return false end
            return el >= iframe_start and el <= iframe_end
        end,
        elapsed = function() return math.max(0.0, safe_now() - start_t) end,
        yaw = function() return roll_yaw end,
        used_root_motion = function() return using_rm end,
        cancel = function() finish(true) end,
        remove = function() finish(true) end,
    }
end

-- Dark Souls target lock-on controller: target acquisition & left/right switching
-- over overlap_sphere + facing cone, 3P over-shoulder lock-on camera solver,
-- optional decoupled body facing, and optional HUD world_to_screen target marker.
--
-- opts: {
--   max_range = 700, break_range = 850, max_angle = 65,
--   los = false, predicate = fn(ent)->bool,
--   distance = 140, right = 26, up = 22, target_z = 48, fov = nil, wall_pad = 12,
--   face_target = true, should_face = fn()->bool,
--   marker = true, marker_color = {1, 0.9, 0.3, 0.95}, marker_radius = 7,
--   on_lock = fn(target), on_unlock = fn(prev_target, reason),
--   key = string
-- }
function M.lock_on(ply, opts)
    assert(ply ~= nil, "player.lock_on needs a player entity")
    opts = opts or {}

    local key          = alloc_key("player:lock_on", opts.key)
    local max_range    = tonumber(opts.max_range) or 700
    local break_range  = tonumber(opts.break_range) or (max_range * 1.25)
    local max_angle    = tonumber(opts.max_angle) or 65
    local cos_min      = math.cos(math.min(180, max_angle) * DEG2RAD)
    local want_los     = (opts.los == true)
    local distance     = tonumber(opts.distance) or 140
    local cam_right    = tonumber(opts.right) or 26
    local cam_up       = tonumber(opts.up) or 22
    local target_z     = tonumber(opts.target_z) or 48
    local fov          = opts.fov and tonumber(opts.fov) or nil
    local wall_pad     = tonumber(opts.wall_pad) or 12
    local face_target  = (opts.face_target ~= false)
    local draw_marker  = (opts.marker ~= false)
    local marker_color = opts.marker_color or { 1, 0.9, 0.3, 0.95 }
    local marker_rad   = tonumber(opts.marker_radius) or 7
    local locked       = nil
    local removed      = false

    local function default_predicate(ent)
        if not ent or ent == ply then return false end
        if ent.is_player then
            local ok, is_p = pcall(function() return ent:is_player() end)
            if ok and is_p then return false end
        end
        return is_ent_alive(ent)
    end

    local function valid_target(ent)
        if not ent or ent == ply then return false end
        if type(opts.predicate) == "function" then
            if not opts.predicate(ent) then return false end
        elseif not default_predicate(ent) then
            return false
        end
        return read_pos(ent) ~= nil
    end

    local function drop_lock(reason)
        local prev = locked
        if not prev then return end
        locked = nil
        if face_target and ply.clear_body_yaw then
            ply:clear_body_yaw()
        end
        if type(opts.on_unlock) == "function" then
            opts.on_unlock(prev, reason or "cleared")
        end
    end

    local function gather_candidates(origin, fwd, right_vec, cone_cos)
        if type(physics.overlap_sphere) ~= "function" then return {} end
        local raw = physics.overlap_sphere(origin, max_range, { ignore = ply }) or {}
        local out = {}
        local ox, oy, oz = vx(origin), vy(origin), vz(origin)
        for i = 1, #raw do
            local ent = raw[i]
            if valid_target(ent) then
                local p = read_pos(ent)
                local dx, dy, dz = p.x - ox, p.y - oy, (p.z + target_z) - oz
                local dist = math.sqrt(dx * dx + dy * dy + dz * dz)
                if dist > 1e-4 and dist <= max_range then
                    local nx, ny, nz = dx / dist, dy / dist, dz / dist
                    local dot = nx * fwd[1] + ny * fwd[2] + nz * fwd[3]
                    if dot >= cone_cos - 1e-6 then
                        local blocked = false
                        if want_los and type(physics.trace) == "function" then
                            local tr = physics.trace(origin, { x = p.x, y = p.y, z = p.z + target_z }, { ignore = ply })
                            if tr and tr.entity ~= ent and tr.fraction and tr.fraction < 0.98 then
                                blocked = true
                            end
                        end
                        if not blocked then
                            local side = nx * right_vec[1] + ny * right_vec[2] + nz * right_vec[3]
                            -- Prefer targets closest to center crosshair, tie-breaking by distance.
                            local score = (1.0 - dot) * 2.0 + (dist / max_range) * 0.5
                            out[#out + 1] = {
                                entity = ent,
                                pos    = p,
                                dist   = dist,
                                dot    = dot,
                                side   = side,
                                score  = score,
                            }
                        end
                    end
                end
            end
        end
        return out
    end

    local function current_basis()
        local ang = (ply.view_angles and ply:view_angles()) or { pitch = 0, yaw = read_view_yaw(ply), roll = 0 }
        local p = tonumber(ang.pitch or ang[1]) or 0
        local y = tonumber(ang.yaw or ang[2]) or 0
        local fwd, right_vec, up_vec = angles_to_basis(p, y)
        return fwd, right_vec, up_vec, p, y
    end

    local function acquire()
        if removed then return nil end
        local origin = read_pos(ply)
        if not origin then return nil end
        local fwd, right_vec = current_basis()
        local cands = gather_candidates(origin, fwd, right_vec, cos_min)
        if #cands == 0 then return nil end
        table.sort(cands, function(a, b) return a.score < b.score end)
        locked = cands[1].entity
        if type(opts.on_lock) == "function" then opts.on_lock(locked) end
        return locked
    end

    local function switch_target(dir)
        if removed then return nil end
        local d = tonumber(dir) or 1
        if not locked then return acquire() end
        local origin = read_pos(ply)
        local cur_pos = read_pos(locked)
        if not origin or not cur_pos then return acquire() end
        local dx, dy = cur_pos.x - origin.x, cur_pos.y - origin.y
        local base_yaw = math.atan(dy, dx) * RAD2DEG
        local fwd, right_vec = angles_to_basis(0, base_yaw)
        local cands = gather_candidates(origin, fwd, right_vec, -1.0)
        local best = nil
        local best_metric = math.huge
        for i = 1, #cands do
            local c = cands[i]
            if c.entity ~= locked then
                local side_ok = (d > 0 and c.side > 0.02) or (d < 0 and c.side < -0.02)
                if side_ok then
                    local metric = math.abs(c.side) + (c.dist / max_range) * 0.25
                    if metric < best_metric then
                        best_metric = metric
                        best = c.entity
                    end
                end
            end
        end
        if best then
            locked = best
            if type(opts.on_lock) == "function" then opts.on_lock(locked) end
        end
        return locked
    end

    on.camera(key, function(p, view)
        if removed or p ~= ply or not locked then return end
        if not valid_target(locked) then
            drop_lock("lost")
            return
        end
        local ppos = read_pos(ply)
        local tpos = read_pos(locked)
        if not ppos or not tpos then
            drop_lock("lost")
            return
        end
        local dx = tpos.x - ppos.x
        local dy = tpos.y - ppos.y
        local dz = (tpos.z + target_z) - (ppos.z + target_z)
        local dist_xy = math.sqrt(dx * dx + dy * dy)
        local dist3 = math.sqrt(dx * dx + dy * dy + dz * dz)
        if dist3 > break_range then
            drop_lock("range")
            return
        end
        local yaw = math.atan(dy, dx) * RAD2DEG
        local pitch = math.max(-45.0, math.min(45.0, -math.atan(dz, math.max(1.0, dist_xy)) * RAD2DEG + 8.0))
        local fwd, right_vec, up_vec = angles_to_basis(pitch, yaw)
        local ox, oy, oz = vx(view.origin), vy(view.origin), vz(view.origin)
        local pivot = {
            x = ox + right_vec[1] * cam_right + up_vec[1] * cam_up,
            y = oy + right_vec[2] * cam_right + up_vec[2] * cam_up,
            z = oz + right_vec[3] * cam_right + up_vec[3] * cam_up,
        }
        local desired = {
            x = pivot.x - fwd[1] * distance,
            y = pivot.y - fwd[2] * distance,
            z = pivot.z - fwd[3] * distance,
        }
        local final_pos = desired
        if type(physics.trace) == "function" then
            local hit = physics.trace(pivot, desired, { ignore = ply })
            if hit and hit.fraction and hit.fraction < 1.0 then
                local d = math.max(0.25, distance * hit.fraction - wall_pad)
                final_pos = {
                    x = pivot.x - fwd[1] * d,
                    y = pivot.y - fwd[2] * d,
                    z = pivot.z - fwd[3] * d,
                }
            end
        end
        if face_target and ply.set_body_yaw then
            if type(opts.should_face) ~= "function" or opts.should_face(ply, locked) then
                ply:set_body_yaw(yaw)
            end
        end
        return {
            origin = final_pos,
            angles = { pitch = pitch, yaw = yaw, roll = 0 },
            fov = fov,
            drawviewer = true,
        }
    end)

    if draw_marker then
        on.hud_paint(key, function(h)
            if removed or not locked or not h or not ui.world_to_screen then return end
            if type(player) == "table" and type(player.local_player) == "function" then
                local lp = player.local_player()
                if lp and lp ~= ply then return end
            end
            local tpos = read_pos(locked)
            if not tpos then return end
            local sx, sy, on_screen = ui.world_to_screen({ x = tpos.x, y = tpos.y, z = tpos.z + target_z })
            if not sx or not on_screen then return end
            if h.circle then
                h.circle(sx, sy, marker_rad, { color = marker_color, filled = false, thickness = 2, segments = 16 })
                h.circle(sx, sy, 2.5, { color = marker_color, filled = true, thickness = 1, segments = 12 })
            end
        end)
    end

    return {
        acquire   = acquire,
        clear     = function() drop_lock("cleared") end,
        toggle    = function()
            if locked then drop_lock("toggled"); return nil end
            return acquire()
        end,
        switch    = switch_target,
        target    = function() return locked end,
        is_locked = function() return locked ~= nil end,
        remove    = function()
            if removed then return end
            drop_lock("removed")
            removed = true
            on.unhook("camera", key)
            if draw_marker then on.unhook("hud_paint", key) end
        end,
    }
end

-- Timed Dark Souls parry / riposte window over on.before_damage.
-- Negates an incoming melee hit during [startup, startup + duration], triggers
-- stun/falter on the attacker via combat.damage_hit, opens a riposte window,
-- and calls opts.on_parry(attacker, hit).
--
-- opts: {
--   startup = 0.0, duration = 0.25, riposte_window = 1.2,
--   max_range = 200, half_angle = nil, anim = nil, blend_in = 0.04,
--   stun_damage = 0, stun_archetype = "heavy_melee",
--   predicate = fn(hit)->bool,
--   on_parry = fn(attacker, hit), on_miss = fn(),
--   key = string
-- }
function M.parry_window(ply, opts)
    assert(ply ~= nil, "player.parry_window needs a player entity")
    opts = opts or {}

    local combat_ok, combat = pcall(require, "combat")
    local key           = alloc_key("player:parry", opts.key)
    local startup       = math.max(0.0, tonumber(opts.startup) or 0.0)
    local duration      = math.max(0.02, tonumber(opts.duration) or 0.25)
    local riposte_dur   = math.max(0.0, tonumber(opts.riposte_window) or 1.2)
    local max_range     = opts.max_range and tonumber(opts.max_range) or nil
    local half_angle    = opts.half_angle and tonumber(opts.half_angle) or nil
    local stun_damage   = tonumber(opts.stun_damage) or 0
    local stun_arch     = opts.stun_archetype or "heavy_melee"
    local start_t       = safe_now()
    local end_t         = start_t + startup + duration
    local parried       = false
    local closed        = false
    local riposte_tgt   = nil
    local riposte_until = -999
    local end_timer     = nil

    if opts.anim ~= nil and ply.play_third_person_anim then
        ply:play_third_person_anim(opts.anim, {
            blend_in = tonumber(opts.blend_in) or 0.04,
            duration = startup + duration,
            rate     = tonumber(opts.rate) or 1.0,
        })
    end

    local function close_window(missed)
        if closed then return end
        closed = true
        on.unhook("before_damage", key)
        if end_timer and end_timer.cancel then end_timer:cancel() end
        end_timer = nil
        if missed and not parried and type(opts.on_miss) == "function" then
            opts.on_miss()
        end
    end

    on.before_damage(key, function(victim, hit)
        if closed or parried or victim ~= ply then return end
        local t = safe_now()
        if t > end_t then
            close_window(true)
            return
        end
        if t < (start_t + startup) then return end
        if type(opts.predicate) == "function" and not opts.predicate(hit) then return end

        local attacker = hit and hit.attacker or nil
        if attacker and (max_range or half_angle) then
            local ppos = read_pos(ply)
            local apos = read_pos(attacker)
            if ppos and apos then
                local dx, dy, dz = apos.x - ppos.x, apos.y - ppos.y, apos.z - ppos.z
                local dist = math.sqrt(dx * dx + dy * dy + dz * dz)
                if max_range and dist > max_range then return end
                if half_angle and dist > 1e-4 then
                    local yaw = read_view_yaw(ply) * DEG2RAD
                    local dot = (dx * math.cos(yaw) + dy * math.sin(yaw)) / math.max(1e-4, math.sqrt(dx * dx + dy * dy))
                    if dot < math.cos(half_angle * DEG2RAD) - 1e-6 then return end
                end
            end
        end

        parried = true
        riposte_tgt = attacker
        riposte_until = t + riposte_dur
        close_window(false)

        if attacker and combat_ok and combat and type(combat.damage_hit) == "function" then
            pcall(function()
                combat.damage_hit(attacker, {
                    amount    = stun_damage,
                    archetype = stun_arch,
                    attacker  = ply,
                    falter    = true,
                    gore      = false,
                })
            end)
        end

        if type(opts.on_parry) == "function" then
            opts.on_parry(attacker, hit)
        end
        return false
    end)

    if type(after) == "function" then
        end_timer = after(startup + duration, function() close_window(true) end)
    end

    return {
        is_active = function()
            if closed then return false end
            local t = safe_now()
            if t > end_t then close_window(true); return false end
            return t >= (start_t + startup)
        end,
        is_parried = function() return parried end,
        can_riposte = function(target)
            if not parried or safe_now() > riposte_until then return false end
            if target ~= nil then return target == riposte_tgt end
            return riposte_tgt ~= nil
        end,
        riposte_target = function()
            if not parried or safe_now() > riposte_until then return nil end
            return riposte_tgt
        end,
        elapsed = function() return math.max(0.0, safe_now() - start_t) end,
        cancel  = function() close_window(false) end,
        remove  = function() close_window(false) end,
    }
end

-- Finite-state Action-RPG controller managing idle -> roll / attack / parry / stagger
-- transitions with input buffering, cancel windows, and optional stamina regeneration.
--
-- spec: {
--   buffer_window = 0.22,
--   stamina_max = 100, stamina_regen = 28, stamina_regen_delay = 0.6,
--   auto_tick = true,
--   actions = {
--     roll    = { duration = 0.55, cancel_after = 0.45, stamina_cost = 25, ... },
--     attack  = { duration = 0.50, cancel_after = 0.35, stamina_cost = 20, ... },
--     parry   = { duration = 0.45, cancel_after = 0.35, stamina_cost = 15, ... },
--     stagger = { duration = 0.60, interrupt = true },
--   },
--   on_transition = fn(from_state, to_state, payload)
-- }
function M.action_controller(ply, spec)
    assert(ply ~= nil, "player.action_controller needs a player entity")
    spec = spec or {}

    local buffer_window = tonumber(spec.buffer_window) or 0.22
    local stamina = {
        current     = tonumber(spec.stamina_max) or 100,
        max         = tonumber(spec.stamina_max) or 100,
        regen       = tonumber(spec.stamina_regen) or 28,
        regen_delay = tonumber(spec.stamina_regen_delay) or 0.6,
        last_spend  = -999,
    }

    local defaults = {
        roll    = { duration = 0.55, cancel_after = 0.45, stamina_cost = 25 },
        attack  = { duration = 0.50, cancel_after = 0.35, stamina_cost = 20 },
        parry   = { duration = 0.45, cancel_after = 0.35, stamina_cost = 15 },
        stagger = { duration = 0.60, cancel_after = 0.60, stamina_cost = 0, interrupt = true },
    }
    local actions = {}
    for k, v in pairs(defaults) do
        local copy = {}
        for fk, fv in pairs(v) do copy[fk] = fv end
        actions[k] = copy
    end
    if type(spec.actions) == "table" then
        for k, v in pairs(spec.actions) do
            local dst = actions[k] or {}
            for fk, fv in pairs(v) do dst[fk] = fv end
            actions[k] = dst
        end
    end

    local state          = "idle"
    local state_elapsed  = 0.0
    local state_duration = 0.0
    local state_cancel   = 0.0
    local state_ctx      = nil
    local sub_handle     = nil
    local buffered       = nil
    local tick_timer     = nil
    local last_tick_t    = safe_now()
    local removed        = false

    local function spend_stamina(cost)
        cost = tonumber(cost) or 0
        if cost <= 0 then return true end
        if stamina.current + 1e-6 < cost then return false end
        stamina.current = math.max(0.0, stamina.current - cost)
        stamina.last_spend = safe_now()
        return true
    end

    local function exit_current(next_state)
        local prev = state
        local act = actions[prev]
        if sub_handle and sub_handle.cancel then
            sub_handle.cancel()
        end
        sub_handle = nil
        if act and type(act.on_exit) == "function" then
            act.on_exit(ply, state_ctx, next_state)
        end
        state = "idle"
        state_elapsed = 0.0
        state_duration = 0.0
        state_cancel = 0.0
        state_ctx = nil
        return prev
    end

    local function enter_action(name, payload)
        local act = actions[name]
        if not act then return false, "unknown action" end
        local cost = tonumber(payload and payload.stamina_cost or act.stamina_cost) or 0
        if cost > 0 and stamina.current + 1e-6 < cost then
            return false, "not enough stamina"
        end
        local prev = exit_current(name)
        spend_stamina(cost)

        local dur = tonumber(payload and payload.duration or act.duration) or 0.5
        local can = tonumber(payload and payload.cancel_after or act.cancel_after) or dur
        state          = name
        state_elapsed  = 0.0
        state_duration = math.max(0.01, dur)
        state_cancel   = math.max(0.0, math.min(state_duration, can))
        state_ctx      = { action = name, payload = payload, started = safe_now() }

        if type(act.on_enter) == "function" then
            sub_handle = act.on_enter(ply, state_ctx)
        elseif name == "roll" then
            local roll_opts = {}
            for k, v in pairs(act) do roll_opts[k] = v end
            if type(payload) == "table" then
                for k, v in pairs(payload) do roll_opts[k] = v end
            end
            roll_opts.stamina_cost = 0
            roll_opts.duration = state_duration
            sub_handle = M.omni_roll(ply, payload and payload.yaw or nil, roll_opts)
        elseif name == "parry" then
            local parry_opts = {}
            for k, v in pairs(act) do parry_opts[k] = v end
            if type(payload) == "table" then
                for k, v in pairs(payload) do parry_opts[k] = v end
            end
            parry_opts.duration = parry_opts.window or state_duration
            sub_handle = M.parry_window(ply, parry_opts)
        elseif act.anim ~= nil and ply.play_third_person_anim then
            ply:play_third_person_anim(act.anim, {
                blend_in    = act.blend_in or 0.05,
                rate        = act.rate or 1.0,
                duration    = state_duration,
                root_motion = act.root_motion == true,
            })
        end

        if type(spec.on_transition) == "function" then
            spec.on_transition(prev, state, payload)
        end
        return true
    end

    local function can_enter_now(name)
        local act = actions[name]
        if not act then return false end
        if state == "idle" then return true end
        if act.interrupt == true then return true end
        if state ~= "stagger" and state_elapsed >= state_cancel then return true end
        return false
    end

    local function try_consume_buffer()
        if not buffered then return false end
        local age = safe_now() - buffered.time
        if age > buffer_window then
            buffered = nil
            return false
        end
        if can_enter_now(buffered.name) then
            local b = buffered
            buffered = nil
            return enter_action(b.name, b.payload)
        end
        return false
    end

    local function update(dt)
        if removed then return end
        local t = safe_now()
        if dt == nil then
            dt = math.max(0.0, t - last_tick_t)
        end
        last_tick_t = t

        if state == "idle" then
            if (t - stamina.last_spend) >= stamina.regen_delay and stamina.current < stamina.max then
                stamina.current = math.min(stamina.max, stamina.current + stamina.regen * dt)
            end
            try_consume_buffer()
            return
        end

        state_elapsed = state_elapsed + dt
        local act = actions[state]
        if act and type(act.on_update) == "function" then
            act.on_update(ply, dt, state_ctx)
        end

        if state_elapsed >= state_duration then
            local prev = exit_current("idle")
            if type(spec.on_transition) == "function" then
                spec.on_transition(prev, "idle", nil)
            end
            try_consume_buffer()
        elseif state_elapsed >= state_cancel then
            try_consume_buffer()
        end
    end

    if spec.auto_tick ~= false and type(every) == "function" then
        tick_timer = every(0, function() update() end)
    end

    return {
        request = function(self_or_name, maybe_name, maybe_payload)
            local name, payload
            if type(self_or_name) == "table" then
                name, payload = maybe_name, maybe_payload
            else
                name, payload = self_or_name, maybe_name
            end
            if removed or not actions[name] then return false, "unknown action" end
            if can_enter_now(name) then
                return enter_action(name, payload)
            end
            buffered = { name = name, payload = payload, time = safe_now() }
            return false, "buffered"
        end,
        force_stagger = function(a, b, c)
            local duration, extra
            if type(a) == "table" then duration, extra = b, c else duration, extra = a, b end
            if removed then return false end
            buffered = nil
            local p = {}
            if type(extra) == "table" then
                for k, v in pairs(extra) do p[k] = v end
            end
            if duration ~= nil then p.duration = duration end
            return enter_action("stagger", p)
        end,
        update = function(a, b)
            if type(a) == "table" then update(b) else update(a) end
        end,
        state = function() return state, state_elapsed, state_duration end,
        is_busy = function() return state ~= "idle" end,
        buffered = function() return buffered and buffered.name or nil end,
        clear_buffer = function() buffered = nil end,
        stamina = function() return stamina.current, stamina.max end,
        spend_stamina = function(a, b)
            if type(a) == "table" then return spend_stamina(b) else return spend_stamina(a) end
        end,
        remove = function()
            if removed then return end
            removed = true
            buffered = nil
            if tick_timer and tick_timer.cancel then tick_timer:cancel() end
            tick_timer = nil
            if state ~= "idle" then exit_current("idle") end
        end,
    }
end

return M
