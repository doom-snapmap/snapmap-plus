-- world.lua -- World Interaction, Volumes, Lights, Physics & Slow-Motion SDK Kit.
-- Built cleanly over DOOM's universal buses: run_event, on.event, idTypeInfo
-- reflection (e:get / e:set), synchronous KD-tree queries (overlap_box /
-- overlap_sphere), and native idGameTimeManagerLocal slow-motion.
--
-- Usage:
--   local world = require("world")
--   world.set_light_color(lamp, 1.0, 0.25, 0.1)
--   world.set_light_intensity(lamp, 2.5)
--   world.impulse(crate, { x = 0, y = 0, z = 450 })
--   local h = world.on_activate(door, function(ent, activator) ... end)
--   local vol = world.volume_watcher(center, { x = 128, y = 128, z = 64 }, {
--       on_enter = function(ent) ... end,
--       on_stay  = function(ent, dt) ... end,
--       on_exit  = function(ent) ... end,
--   })
--   world.slow_mo(0.25, 2.0)

local M = {}

local light_state = setmetatable({}, { __mode = "k" })
local slowmo_timer = nil

local function normalize_vec(v, name)
    assert(type(v) == "table", name .. " needs a vector table { x, y, z }")
    local x = tonumber(v.x or v[1])
    local y = tonumber(v.y or v[2])
    local z = tonumber(v.z or v[3])
    assert(x and y and z, name .. " needs numeric x, y, z components")
    return { x = x, y = y, z = z }
end

local function normalize_rgb(r, g, b, name)
    if type(r) == "table" then
        local cr = tonumber(r.r or r.x or r[1])
        local cg = tonumber(r.g or r.y or r[2])
        local cb = tonumber(r.b or r.z or r[3])
        assert(cr and cg and cb, name .. " needs numeric r, g, b color components")
        return cr, cg, cb
    end
    local cr, cg, cb = tonumber(r), tonumber(g), tonumber(b)
    assert(cr and cg and cb, name .. " needs numeric r, g, b color components")
    return cr, cg, cb
end

local function filter_list(list, predicate)
    if type(predicate) ~= "function" then return list end
    local out = {}
    for i = 1, #list do
        local ent = list[i]
        if predicate(ent) then out[#out + 1] = ent end
    end
    return out
end

local function extract_query_opts(opts)
    if type(opts) ~= "table" then return nil end
    if opts.content_mask == nil and opts.ignore == nil and opts.max_results == nil then
        return nil
    end
    return {
        content_mask = opts.content_mask,
        ignore       = opts.ignore,
        max_results  = opts.max_results,
    }
end

-- ---- Lights (native idLight / idSnapMapGameEntity_Light events + reflection) ----

-- Sets a light entity's RGB color via DOOM's native setColor(r, g, b) event.
-- Accepts either (ent, r, g, b) or (ent, { r, g, b }).
function M.set_light_color(ent, r, g, b)
    assert(ent ~= nil, "world.set_light_color needs an entity")
    local cr, cg, cb = normalize_rgb(r, g, b, "world.set_light_color")
    return ent:run_event("setColor", cr, cg, cb)
end

-- Sets a light entity's intensity via reflected idLight fields and refreshes
-- the light's render parameters while preserving its current RGB color.
function M.set_light_intensity(ent, intensity)
    assert(ent ~= nil, "world.set_light_intensity needs an entity")
    local val = tonumber(intensity)
    assert(val ~= nil and val >= 0, "world.set_light_intensity needs a non-negative number")

    local set_ok = false
    if ent.set then
        local ok, res = pcall(ent.set, ent, "lightIntensity", val)
        if ok and res then
            set_ok = true
        else
            local ok2, res2 = pcall(ent.set, ent, "lightScale", val)
            if ok2 and res2 then set_ok = true end
        end
    end

    local cr, cg, cb = 1.0, 1.0, 1.0
    local got_color = false
    if ent.run_event then
        local ok, col = pcall(ent.run_event, ent, "getColor")
        if ok and type(col) == "table" then
            cr = tonumber(col.x or col.r or col[1]) or 1.0
            cg = tonumber(col.y or col.g or col[2]) or 1.0
            cb = tonumber(col.z or col.b or col[3]) or 1.0
            got_color = true
        end
        if got_color or not set_ok then
            pcall(ent.run_event, ent, "setLightParms", cr, cg, cb, val)
        else
            pcall(ent.run_event, ent, "setColor", cr, cg, cb)
        end
    end
    return true
end

-- Sets a light's radius uniformly (rx) or per-axis (rx, ry, rz).
function M.set_light_radius(ent, rx, ry, rz)
    assert(ent ~= nil, "world.set_light_radius needs an entity")
    local x = tonumber(rx)
    assert(x and x >= 0, "world.set_light_radius needs a non-negative radius")
    if ry ~= nil or rz ~= nil then
        local y = tonumber(ry) or x
        local z = tonumber(rz) or x
        assert(y >= 0 and z >= 0, "world.set_light_radius needs non-negative radii")
        return ent:run_event("setRadiusXYZ", x, y, z)
    end
    return ent:run_event("setRadius", x)
end

-- Turns a light on immediately, or fades it in over fade_time seconds.
function M.light_on(ent, fade_time)
    assert(ent ~= nil, "world.light_on needs an entity")
    light_state[ent] = true
    local ft = tonumber(fade_time)
    if ft and ft > 0 then
        return ent:run_event("fadeInLight", ft)
    end
    return ent:run_event("on")
end

-- Turns a light off immediately, or fades it out over fade_time seconds.
function M.light_off(ent, fade_time)
    assert(ent ~= nil, "world.light_off needs an entity")
    light_state[ent] = false
    local ft = tonumber(fade_time)
    if ft and ft > 0 then
        return ent:run_event("fadeOutLight", ft)
    end
    return ent:run_event("off")
end

-- Toggles a light between on and off, returning the new boolean on-state.
function M.light_toggle(ent, fade_time)
    assert(ent ~= nil, "world.light_toggle needs an entity")
    local is_on = light_state[ent]
    if is_on == nil then
        is_on = true
        if ent.get then
            local ok, v = pcall(ent.get, ent, "startOn")
            if ok and type(v) == "boolean" then is_on = v end
        end
    end
    if is_on then
        M.light_off(ent, fade_time)
        return false
    else
        M.light_on(ent, fade_time)
        return true
    end
end

-- ---- Physics & Impulses (native idPhysics_Player / applyImpulse / startRagdoll) ----

-- Applies a physics impulse vector to any entity (routes players through native
-- idPhysics_Player:add_impulse and props/bodies through the engine applyImpulse event).
-- Note: DOOM 2016's applyImpulse applies at the entity's origin; optional point is accepted for API compatibility.
function M.impulse(ent, vec, point)
    assert(ent ~= nil, "world.impulse needs an entity")
    local v = normalize_vec(vec, "world.impulse")
    if point ~= nil then normalize_vec(point, "world.impulse point") end
    if ent.is_player and ent:is_player() and ent.add_impulse then
        return ent:add_impulse(v)
    end
    return ent:run_event("applyImpulse", v)
end

-- Sets an entity's linear velocity (routes players through idPhysics_Player and
-- non-players through setLinearVelocity).
function M.set_velocity(ent, vec)
    assert(ent ~= nil, "world.set_velocity needs an entity")
    local v = normalize_vec(vec, "world.set_velocity")
    if ent.set_velocity then
        return ent:set_velocity(v)
    end
    return ent:run_event("setLinearVelocity", v)
end

-- Sets an entity's angular velocity via the native setAngularVelocity event.
function M.set_angular_velocity(ent, vec)
    assert(ent ~= nil, "world.set_angular_velocity needs an entity")
    local v = normalize_vec(vec, "world.set_angular_velocity")
    return ent:run_event("setAngularVelocity", v)
end

-- Switches an actor / articulated entity into ragdoll physics via startRagdoll.
function M.ragdoll(ent)
    assert(ent ~= nil, "world.ragdoll needs an entity")
    return ent:run_event("startRagdoll")
end

-- ---- Doors, Movers, Triggers & Universal Event Listeners (K0 on.event) ----

-- Runs an entity's native activate(activator) event (doors, relays, lights, spawners).
function M.activate(ent, activator)
    assert(ent ~= nil, "world.activate needs an entity")
    return ent:run_event("activate", activator or ent)
end

-- Activates all wired targets of an entity via native activateTargets(activator).
function M.trigger(ent, activator)
    assert(ent ~= nil, "world.trigger needs an entity")
    return ent:run_event("activateTargets", activator or ent)
end

-- Opens an openable entity (door / container) on behalf of user (default ent).
function M.open(ent, user)
    assert(ent ~= nil, "world.open needs an entity")
    return ent:run_event("open", user or ent)
end

-- Closes an openable entity (door / container) on behalf of user (default ent).
function M.close(ent, user)
    assert(ent ~= nil, "world.close needs an entity")
    return ent:run_event("close", user or ent)
end

-- Moves a mover entity to an absolute world position immediately or over time.
function M.move_to(ent, pos, duration_s, accel_s, decel_s)
    assert(ent ~= nil, "world.move_to needs an entity")
    local p = normalize_vec(pos, "world.move_to")
    if duration_s ~= nil then
        local t = tonumber(duration_s)
        assert(t and t >= 0, "world.move_to needs a non-negative duration")
        return ent:run_event("moveToPosOverTime", p, t, tonumber(accel_s) or 0, tonumber(decel_s) or 0)
    end
    return ent:run_event("moveToPos", p)
end

-- Shows or hides an entity via DOOM's native show / hide events.
function M.set_visible(ent, visible)
    assert(ent ~= nil, "world.set_visible needs an entity")
    if visible then
        return ent:run_event("show")
    end
    return ent:run_event("hide")
end

-- Event observers are keyed per registration. Keep the returned key to
-- unsubscribe with on.unhook("event", name, key).
local next_key = 0
local function observe(name, target, fn)
    next_key = next_key + 1
    local key = "world." .. name .. "." .. next_key
    local opts = type(target) == "string" and { class = target } or nil
    if target and not opts then key = target end
    if on.before_event(name, key, fn, opts) then return key end
end

function M.on_activate(target, fn)
    assert(type(fn) == "function", "world.on_activate needs a callback function")
    return observe("activate", target, function(entity, args, name)
        return fn(entity, args[1], name)
    end)
end

function M.on_touch(target, fn)
    assert(type(fn) == "function", "world.on_touch needs a callback function")
    return observe("touch", target, function(entity, args, name)
        return fn(entity, args[1], args[2] or 0, name)
    end)
end

-- ---- Volumes & Spatial Queries (powered by K3 synchronous KD-tree queries) ----

-- Synchronous box query returning distinct entities touching the AABB, with optional opts.filter.
function M.entities_in_box(center, half_extents, opts)
    local ents = physics.overlap_box(center, half_extents, extract_query_opts(opts))
    return filter_list(ents, type(opts) == "table" and opts.filter or nil)
end

-- Synchronous sphere query returning distinct entities nearest first, with optional opts.filter.
function M.entities_in_sphere(center, radius, opts)
    local ents = physics.overlap_sphere(center, radius, extract_query_opts(opts))
    return filter_list(ents, type(opts) == "table" and opts.filter or nil)
end

-- Polled 3D trigger / water / gravity / hazard volume watcher backed by K3 overlap_box + every().
-- callbacks: {
--   on_enter = fn(ent, watcher),
--   on_stay  = fn(ent, dt, watcher),
--   on_exit  = fn(ent, watcher),
--   filter   = fn(ent) -> boolean,
--   interval = number (seconds, default 0.05),
--   content_mask = integer, ignore = entity|entity[], max_results = integer,
--   active = boolean (default true), exit_on_remove = boolean (default true),
-- }
function M.volume_watcher(center, half_extents, callbacks)
    assert(center ~= nil, "world.volume_watcher needs a center position or entity")
    local half = normalize_vec(half_extents, "world.volume_watcher half_extents")
    callbacks = callbacks or {}
    assert(type(callbacks) == "table", "world.volume_watcher needs a callbacks table")

    local cur_center = center
    local cur_half = half
    local interval = tonumber(callbacks.interval) or 0.05
    if interval <= 0 then interval = 0.05 end
    local active = (callbacks.active ~= false)
    local removed = false
    local inside = {}
    local last_t = now()
    local qopts = extract_query_opts(callbacks)

    local handle = {}

    local function step()
        if removed or not active then return end
        local t = now()
        local dt = t - last_t
        if dt < 0 then dt = 0 end
        last_t = t

        local hits = physics.overlap_box(cur_center, cur_half, qopts)
        local present = {}
        for i = 1, #hits do
            local ent = hits[i]
            if ent ~= nil and (type(callbacks.filter) ~= "function" or callbacks.filter(ent)) then
                present[ent] = true
                if not inside[ent] then
                    inside[ent] = true
                    if type(callbacks.on_enter) == "function" then
                        callbacks.on_enter(ent, handle)
                    end
                elseif type(callbacks.on_stay) == "function" then
                    callbacks.on_stay(ent, dt, handle)
                end
            end
        end

        local exited = {}
        for ent in pairs(inside) do
            if not present[ent] then exited[#exited + 1] = ent end
        end
        for i = 1, #exited do
            local ent = exited[i]
            inside[ent] = nil
            if type(callbacks.on_exit) == "function" then
                callbacks.on_exit(ent, handle)
            end
        end
    end

    local timer = every(interval, step)

    function handle:step() step() end
    function handle:contains(ent) return inside[ent] == true end
    function handle:inside()
        local list = {}
        for ent in pairs(inside) do list[#list + 1] = ent end
        return list
    end
    function handle:set_bounds(new_center, new_half_extents)
        if new_center ~= nil then cur_center = new_center end
        if new_half_extents ~= nil then
            cur_half = normalize_vec(new_half_extents, "world.volume_watcher:set_bounds")
        end
    end
    function handle:set_active(on_flag)
        active = (on_flag ~= false)
        if active then last_t = now() end
    end
    function handle:pause() active = false end
    function handle:resume()
        active = true
        last_t = now()
    end
    function handle:is_active() return active and not removed end
    function handle:remove()
        if removed then return end
        removed = true
        active = false
        if timer and timer.cancel then timer:cancel() end
        if callbacks.exit_on_remove ~= false and type(callbacks.on_exit) == "function" then
            local remaining = {}
            for ent in pairs(inside) do remaining[#remaining + 1] = ent end
            inside = {}
            for i = 1, #remaining do
                callbacks.on_exit(remaining[i], handle)
            end
        else
            inside = {}
        end
    end

    return handle
end

-- ---- Slow-Motion & Time (native idGameTimeManagerLocal + after() auto-restore) ----

local function cancel_slowmo_timer()
    if slowmo_timer and slowmo_timer.cancel then
        slowmo_timer:cancel()
    end
    slowmo_timer = nil
end

-- Reads or immediately sets gameplay time scale via native game.time_scale().
function M.time_scale(scale)
    if scale == nil then return game.time_scale() end
    cancel_slowmo_timer()
    return game.set_time_scale(scale)
end

-- Starts native slow-motion at `scale` (0.01..10). When `duration_s` is given
-- and > 0, passes duration to the engine AND schedules an after() auto-restore
-- guard that cancels cleanly on overlap or world.reset_time().
-- opts (optional table): { ease_in = sec, ease_out = sec, duration = sec }.
function M.slow_mo(scale, duration_s, opts)
    local dur = duration_s
    local cfg = opts
    if type(duration_s) == "table" then
        cfg = duration_s
        dur = cfg.duration
    end
    cfg = cfg or {}
    dur = dur ~= nil and tonumber(dur) or 0
    assert(dur >= 0, "world.slow_mo needs a non-negative duration")

    cancel_slowmo_timer()

    local ok = game.start_slow_motion(scale, {
        ease_in  = cfg.ease_in or 0,
        duration = dur,
        ease_out = cfg.ease_out or 0,
    })

    local my_token = {}
    local active_token = my_token
    if ok and dur > 0 then
        local t
        t = after(dur, function()
            if slowmo_timer == t then
                slowmo_timer = nil
                game.stop_slow_motion(false)
            end
        end)
        slowmo_timer = t
    end

    return {
        started = ok,
        stop = function(_, immediate)
            if active_token ~= nil then
                active_token = nil
                cancel_slowmo_timer()
                return game.stop_slow_motion(immediate == true)
            end
            return false
        end,
    }
end

-- Immediately restores gameplay time scale to 1.0 and cancels any active slow-motion.
function M.reset_time()
    cancel_slowmo_timer()
    return game.stop_slow_motion(true)
end

-- ---- FX & Environment Convenience ----

-- Starts an effect condition on an entity (string or numeric fxCondition_t) or
-- spawns a mod effect at a position / entity via play_effect.
function M.play_fx(target, where, ...)
    assert(target ~= nil, "world.play_fx needs a target entity or effect name")
    if type(where) == "number" then
        return target:run_event("startFX", where)
    end
    return render.play_effect(target, where, ...)
end

-- Stops an effect condition (string or numeric fxCondition_t) or removes a spawned effect entity.
function M.stop_fx(target, condition)
    assert(target ~= nil, "world.stop_fx needs a target entity")
    if type(condition) == "number" then
        return target:run_event("stopFX", condition)
    end
    return render.stop_effect(target, condition)
end

function M.set_environment(name, opts)
    return render.set_environment(name, opts)
end

function M.clear_environment()
    return render.clear_environment()
end

function M.environment_area(name, corner_a, corner_b)
    return render.environment_area(name, corner_a, corner_b)
end

return M
