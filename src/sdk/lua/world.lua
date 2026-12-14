-- world.lua -- World Interaction, Volumes, Lights, Physics & Slow-Motion SDK Kit.
-- Native light, body and contact calls share entity lifetimes with the map.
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

local slowmo_timer = nil

local function normalize_vec(v, name)
    assert(type(v) == "table", name .. " needs a vector table { x, y, z }")
    local x = tonumber(v.x or v[1])
    local y = tonumber(v.y or v[2])
    local z = tonumber(v.z or v[3])
    assert(x and y and z, name .. " needs numeric x, y, z components")
    return physics.vec3(x, y, z)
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

-- Lights accept RGB either as separate components or as a table.
function M.set_light_color(ent, r, g, b)
    assert(ent ~= nil, "world.set_light_color needs an entity")
    local cr, cg, cb = normalize_rgb(r, g, b, "world.set_light_color")
    return ent:set_color({ cr, cg, cb, 1 })
end

function M.set_light_intensity(ent, intensity)
    local val = tonumber(intensity)
    assert(val and val >= 0, "world.set_light_intensity needs a non-negative number")
    return ent:set_intensity(val)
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
        return ent:set_radius(physics.vec3(x, y, z))
    end
    return ent:set_radius(x)
end

-- Turns a light on immediately, or fades it in over fade_time seconds.
function M.light_on(ent, fade_time)
    assert(ent ~= nil, "world.light_on needs an entity")
    local ft = tonumber(fade_time)
    if ft and ft > 0 then
        return ent:run_event("fadeInLight", ft)
    end
    return ent:set_on(true)
end

-- Turns a light off immediately, or fades it out over fade_time seconds.
function M.light_off(ent, fade_time)
    assert(ent ~= nil, "world.light_off needs an entity")
    local ft = tonumber(fade_time)
    if ft and ft > 0 then
        return ent:run_event("fadeOutLight", ft)
    end
    return ent:set_on(false)
end

-- Toggles a light between on and off, returning the new boolean on-state.
function M.light_toggle(ent, fade_time)
    assert(ent ~= nil, "world.light_toggle needs an entity")
    if ent:is_on() then
        M.light_off(ent, fade_time)
        return false
    end
    M.light_on(ent, fade_time)
    return true
end

function M.impulse(ent, vec, point)
    local v = normalize_vec(vec, "world.impulse")
    local p = point and normalize_vec(point, "world.impulse point")
    if ent:is_player() then
        return ent:add_impulse(v, p and { point = p })
    end
    return ent:apply_impulse(v, p)
end

function M.set_velocity(ent, vec)
    return ent:set_velocity(normalize_vec(vec, "world.set_velocity"))
end

function M.set_angular_velocity(ent, vec)
    local body = ent:physics_body()
    return body ~= nil and body:set_angular_velocity(normalize_vec(vec, "world.set_angular_velocity"))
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

-- These two filters let a callback suppress the event. Keep the returned key to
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

-- Touches belong to a trigger. A coordinate box has no receiver, so movement
-- and spawn notifications also check for crossings without a contact event.
-- callbacks: on_enter(ent, watcher), on_stay(ent, dt, watcher), on_exit(ent, watcher),
-- filter(ent), interval (stay only), content_mask, ignore, max_results, active, exit_on_remove.
function M.volume_watcher(center, half_extents, callbacks)
    assert(center ~= nil, "world.volume_watcher needs a center position or entity")
    local half = normalize_vec(half_extents, "world.volume_watcher half_extents")
    callbacks = callbacks or {}
    assert(type(callbacks) == "table", "world.volume_watcher needs a callbacks table")
    next_key = next_key + 1
    local key = "world.volume." .. next_key
    local qopts = extract_query_opts(callbacks)
    local active, removed = callbacks.active ~= false, false
    local inside, clips, handle = {}, {}, {}
    local timer, last_t

    local function anchored()
        return type(center) == "userdata" or type(center.position) == "function"
    end

    function handle:is_active() return active and not removed end
    function handle:contains(ent) return inside[ent] == true end
    function handle:inside()
        local list = {}
        for ent in pairs(inside) do list[#list + 1] = ent end
        return list
    end

    local function leave(ent)
        if not inside[ent] then return end
        inside[ent], clips[ent] = nil, nil
        if callbacks.on_exit then callbacks.on_exit(ent, handle) end
    end

    local function enter(ent)
        if inside[ent] or removed or not active then return end
        inside[ent] = true
        if callbacks.on_enter then callbacks.on_enter(ent, handle) end
    end

    local function seed()
        if not handle:is_active() then return end
        local hits = physics.overlap_box(center, half, qopts)
        local present = {}
        for _, ent in ipairs(hits) do
            if ent ~= center and (not callbacks.filter or callbacks.filter(ent)) then
                present[ent] = true
                enter(ent)
            end
        end
        for _, ent in ipairs(handle:inside()) do
            if not present[ent] then leave(ent) end
        end
    end

    -- Reject distant updates before querying the tree. A crossing still goes
    -- through overlap_box so mask, ignore and result limits apply to new bodies.
    local function changed(ent)
        if not handle:is_active() or not ent then return end
        if ent == center then return seed() end
        if qopts and qopts.ignore == ent then return end
        local pos = ent:position()
        if not pos then return leave(ent) end
        local origin = center
        if anchored() then origin = center:position() end
        if not origin then return end
        local lo, hi = ent:bounds()
        if lo then lo, hi = pos + lo, pos + hi else lo, hi = pos, pos end
        local intersects = physics.boxes_intersect(origin - half, origin + half, lo, hi)
        if intersects and callbacks.filter and not callbacks.filter(ent) then return leave(ent) end
        if intersects ~= handle:contains(ent) then seed() end
    end

    local function stay(members)
        local t = now()
        local dt = math.max(0, t - last_t)
        last_t = t
        for _, ent in ipairs(members) do
            if active and inside[ent] then callbacks.on_stay(ent, dt, handle) end
        end
    end

    function handle:step()
        if not self:is_active() then return end
        local previous = callbacks.on_stay and self:inside()
        seed()
        if previous then stay(previous) end
    end
    function handle:set_bounds(new_center, new_half_extents)
        if new_center ~= nil then center = new_center end
        if new_half_extents ~= nil then
            half = normalize_vec(new_half_extents, "world.volume_watcher:set_bounds")
        end
        clips = {}
        seed()
    end
    function handle:set_active(enabled)
        if removed or active == (enabled ~= false) then return end
        active = enabled ~= false
        if active then
            clips, last_t = {}, now()
            seed()
        end
    end
    function handle:pause() self:set_active(false) end
    function handle:resume() self:set_active(true) end
    function handle:remove()
        if removed then return end
        removed, active = true, false
        on.unhook("event", "touch", key)
        on.unhook("event", "untouch", key)
        on.unhook("entity_created", key)
        on.unhook("entity_removed", key)
        on.unhook("physics_update", key)
        if timer then timer:cancel() end
        local remaining = inside
        inside, clips = {}, {}
        if callbacks.exit_on_remove ~= false and callbacks.on_exit then
            for ent in pairs(remaining) do callbacks.on_exit(ent, self) end
        end
    end

    on.touch(key, function(subject, other, clip)
        if not handle:is_active() or not other then return end
        if not anchored() then return changed(other) end
        if subject ~= center or other == center then return end
        if not inside[other] then
            if qopts then seed()
            elseif not callbacks.filter or callbacks.filter(other) then enter(other) end
        end
        if inside[other] then
            clips[other] = clips[other] or {}
            clips[other][clip or 0] = true
        end
    end)
    on.untouch(key, function(subject, other, clip)
        if not handle:is_active() or not other then return end
        if not anchored() then return changed(other) end
        if subject ~= center then return end
        if clips[other] then
            clips[other][clip or 0] = nil
            if next(clips[other]) then return end
        end
        leave(other)
    end)
    on.entity_created(key, changed)
    on.entity_removed(key, function(ent)
        if ent == center then handle:remove() else leave(ent) end
    end)
    on.physics_update(key, function(ent, _, _, moved)
        if moved and not clips[ent] then changed(ent) end
    end)
    -- Only an explicit stay callback needs a clock. It visits known members.
    if callbacks.on_stay then
        last_t = now()
        local interval = tonumber(callbacks.interval) or 0.05
        timer = every(interval > 0 and interval or 0.05, function()
            if handle:is_active() then stay(handle:inside()) end
        end)
    end
    seed()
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
-- spawns a mod effect at a position / entity via render.play_effect.
function M.play_fx(target, where, ...)
    assert(target ~= nil, "world.play_fx needs a target entity or effect name")
    if type(where) == "number" or (type(where) == "string" and type(target) == "userdata") then
        return target:start_fx(where)
    end
    return render.play_effect(target, where, ...)
end

-- Stops an effect condition (string or numeric fxCondition_t) or removes a spawned effect entity.
function M.stop_fx(target, condition)
    assert(target ~= nil, "world.stop_fx needs a target entity")
    if condition ~= nil then
        return target:stop_fx(condition)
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
