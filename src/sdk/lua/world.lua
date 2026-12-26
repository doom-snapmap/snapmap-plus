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

---@type World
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

-- A placement owns a frame, independent state and its controllers. The
-- engine gives us the columns of the signed permutation, including mirrors.
local Room, Feature = {}, {}
Room.__index, Feature.__index = Room, Feature
local registrations, features, keys = {}, {}, {}
local installed, ending, clock, serial = false, false, 0, 0
local previous, guards, held = {}, {}, {}
local install, publish, dispose, occupants
local function client() return net and net.is_client and net.is_client() end
local function online() return net and net.is_multiplayer and net.is_multiplayer() end
local function number(n)
    assert(type(n)=="number" and n==n and math.abs(n)<math.huge, "expected a finite number")
    return n
end
local function positive(n)
    assert(number(n)>0, "expected a positive duration or speed")
    return n
end
local function vec(p)
    assert(type(p)=="table", "expected a vector")
    return physics.vec3(number(p.x or p[1]),number(p.y or p[2]),number(p.z or p[3]))
end
local function length(p) return math.sqrt(p.x*p.x+p.y*p.y+p.z*p.z) end
local function copy(t)
    local out={}
    for k,v in pairs(t) do out[k]=v end
    return out
end
local function invoke(fn, ...)
    if fn then return fn(...) end
end
local function live(room)
    if room and room.removed then return false end
    return true
end
local function orient(room,v,inverse)
    v=vec(v)
    if not room then return v end
    local x,y=room.basis[1],room.basis[2]
    if inverse then return physics.vec3(x.x*v.x+x.y*v.y,y.x*v.x+y.y*v.y,v.z) end
    return physics.vec3(x.x*v.x+y.x*v.y,x.y*v.x+y.y*v.y,v.z)
end
local function point(room,p)
    if not room then return vec(p) end
    return room.origin+orient(room,p)
end
local function localize(room,p)
    if not room then return vec(p) end
    return orient(room,vec(p)-room.origin,true)
end
local function angles(room,a)
    local sign=room and room.mirrored and -1 or 1
    -- Reflect the left axis back to obtain a proper engine frame.
    return {pitch=number(a.pitch or a[1] or 0),
        yaw=((room and room.yaw or 0)+sign*number(a.yaw or a[2] or 0))%360,
        roll=sign*number(a.roll or a[3] or 0)}, sign<0
end
function Room:point(p)
    if not live(self) then return nil,"stale_room" end
    return point(self,p)
end
function Room:local_point(p)
    if not live(self) then return nil,"stale_room" end
    return localize(self,p)
end
function Room:dir(v)
    if not live(self) then return nil,"stale_room" end
    return orient(self,v)
end
function Room:angles(a)
    if not live(self) then return nil,"stale_room" end
    return angles(self,a)
end
local function bounds(s)
    local lo,hi
    if s.center then
        local c,h=vec(s.center),vec(s.half_extents)
        lo,hi=c-h,c+h
    else
        lo,hi=vec(s.mins or s[1]),vec(s.maxs or s[2])
    end
    assert(lo.x<=hi.x and lo.y<=hi.y and lo.z<=hi.z,"inverted box")
    return lo,hi
end
local function box(room,lo,hi)
    lo,hi=bounds({lo,hi})
    local c=point(room,(lo+hi)*0.5)
    local v=orient(room,(hi-lo)*0.5)
    local h=physics.vec3(math.abs(v.x),math.abs(v.y),math.abs(v.z))
    return c-h,c+h,c,h
end
function Room:box(lo,hi)
    if not live(self) then return nil,"stale_room" end
    return box(self,lo,hi)
end
local function inside(p,a,b)
    return p.x>=a.x and p.x<b.x and p.y>=a.y and p.y<b.y and p.z>=a.z and p.z<b.z
end
function Room:contains(p,zone)
    if not live(self) then return nil,"stale_room" end
    p=localize(self,p)
    if type(zone)=="string" then zone=assert(self.spec.zones[zone],"unknown room zone") end
    if zone then return inside(p,bounds(zone)) end
    if self.spec.cells then
        for _,cell in ipairs(self.spec.cells) do if inside(p,bounds(cell)) then return true end end
        return false
    end
    return inside(p,self.local_min,self.local_max)
end
function Room:entities(filter)
    if not live(self) then return nil,"stale_room" end
    if client() then return nil,"server_only" end
    local f=type(filter)=="table" and copy(filter) or {name=filter}
    f.generation=self.generation
    return snapmap.module_entities(self.index,f)
end
function Room:entity(key)
    local list,why=self:entities(type(key)=="number" and {id=key} or {name=key})
    if not list then return nil,why end
    if #list~=1 then return nil,#list==0 and "missing" or "ambiguous" end
    return list[1]
end
local function resolve(room,value)
    if type(value)=="string" or type(value)=="number" then
        assert(room,"a local entity name needs a room")
        return room:entity(value)
    end
    return value
end
function Room:lockdown(lock,reason)
    if not live(self) then return nil,"stale_room" end
    if client() then return false,"server_only" end
    assert(type(lock)=="boolean","lockdown needs a boolean")
    if self.locked==lock then return false end
    self.locked,self.state.locked=lock,lock
    for _,f in ipairs(features) do
        if f.room==self and not f.removed and f.lockdown then f:lockdown(lock) end
    end
    invoke(self.spec.on_lockdown,self,lock,reason)
    publish(self)
    return true
end
function M.modules(name) return snapmap.modules(name) end

-- Replicate small changes only. Keys are mod-scoped. A peer can join after a
-- move has started, so durable state never replays arrival or use callbacks.
local function channel(room,id)
    local key="world."..(room and room.index or "map").."."..id
    assert(#key<=64,"use a shorter world feature id")
    return key
end
local function present(o,data)
    if o.removed then return end
    if data==nil and o.received then
        if o.index then dispose(o,"unregister") else o:remove() end
        return
    end
    if type(data)~="table" or not data.seq or data.seq<=(o.received or 0) then return end
    local room=o.room or (o.state and o.spec and o.index and o)
    if room and data.frame~=room.frame then return end
    o.received=data.seq
    if o.room==nil and o.index then
        o.locked=data.locked
        for k in pairs(o.replicated or {}) do o.state[k]=nil end
        o.replicated=data
        for k,v in pairs(data) do o.state[k]=v end
    else
        o.status=copy(data)
        if o.apply then o:apply(data) end
        if room then room.state.features[o.id]=o:state() end
    end
    if room then invoke(room.spec.on_present,room,room.state) end
end
local function listen(o)
    if not client() then return end
    o.listener=net.on_var(o.key,function(data) present(o,data) end)
    present(o,net.var(o.key))
end
publish=function(o)
    if client() or o.removed or not online() then return end
    local data={}
    if o.status then
        data=copy(o.status)
    else
        -- Skip local references, including controllers stored in room.state.
        data.locked=o.locked
        for k,v in pairs(o.state) do
            if type(k)=="string" and (type(v)=="number" or type(v)=="boolean" or type(v)=="string") then
                data[k]=v
            end
        end
    end
    local room=o.room or (o.index and o)
    data.frame=room and room.frame
    local old=o.sent
    if old then
        local changed=false
        for k,v in pairs(data) do if old[k]~=v then changed=true; break end end
        for k in pairs(old) do if k~="seq" and data[k]==nil then changed=true; break end end
        if not changed then return end
    end
    serial=serial+1
    data.seq=serial
    if net.set_var(o.key,data) then o.sent=data end
end
local function forget(o)
    if o.listener then o.listener:remove(); o.listener=nil end
    if o.sent then net.set_var(o.key,nil); o.sent=nil end
    keys[o.key]=nil
end
function Feature:state() return copy(self.status) end
function Feature:is_enabled() return self.status.enabled and not self.removed end
function Feature:set_enabled(b)
    if self.removed or client() then return false end
    assert(type(b)=="boolean","set_enabled needs a boolean")
    if self.status.enabled~=b then
        self.status.enabled=b
        if self.enable then self:enable(b) end
        publish(self)
    end
    return true
end
function Feature:remove()
    if self.removed then return end
    self.removed=true
    self.status.enabled=false
    if self.cleanup then self:cleanup() end
    if self.room then self.room.state.features[self.id]=nil end
    forget(self)
end
local function feature(room,s,kind)
    assert(not ending and live(room),"stale_room")
    install()
    local id=s.id
    if not id then
        local owner=room or M
        owner.counter=(owner.counter or 0)+1
        id=kind..owner.counter
    end
    local key=channel(room,id)
    assert(not keys[key],"duplicate world feature "..key)
    return setmetatable({room=room,spec=s,key=key,id=id,kind=kind,
        status={enabled=s.enabled~=false}},Feature)
end
local function attach(f)
    keys[f.key]=f
    features[#features+1]=f
    listen(f)
    publish(f)
    return f
end
local function exit(room,a,reason)
    local member=room.inside[a]
    if not member then return end
    room.inside[a]=nil
    if member.player then room.players=room.players-1 end
    invoke(room.spec.on_exit,room,a,reason)
    if member.player and room.players==0 then invoke(room.spec.on_empty,room) end
end
dispose=function(room,reason)
    if room.removed or room.closing then return end
    room.closing=true
    for a in pairs(room.inside) do exit(room,a,reason) end
    for _,f in ipairs(features) do if f.room==room then f:remove() end end
    invoke(room.spec.on_remove,room,reason)
    room.removed=true
    forget(room)
end
local function instantiate(reg)
    if reg.removed or ending then return end
    for _,r in ipairs(M.modules(reg.name)) do
        if reg.removed then break end
        local key=channel(r,"room")
        if not reg.rooms[r.index] then
            assert(not keys[key],"duplicate room controller for "..r.name)
            setmetatable(r,Room)
            r.state,r.spec,r.inside,r.players,r.locked={features={}},reg.spec,{},0,false
            r.client,r.key=client(),key
            r.frame=table.concat({r.name,r.rotation,r.origin.x,r.origin.y,r.origin.z},"/")
            keys[key],reg.rooms[r.index]=r,r
            reg.order[#reg.order+1]=r
            invoke(r.spec.on_ready,r)
            if not r.removed then
                listen(r)
                publish(r)
                if not client() then occupants(r) end
            end
        end
    end
end
function M.register_module(name,spec)
    assert(type(name)=="string" and type(spec)=="table" and not ending,"expected a module name and spec")
    install()
    local reg={name=name,spec=spec,rooms={},order={}}
    function reg:remove()
        if self.removed then return end
        self.removed=true
        for _,r in ipairs(self.order) do dispose(r,"unregister") end
        self.order,self.rooms={},{}
    end
    reg.unregister=reg.remove
    registrations[#registrations+1]=reg
    instantiate(reg)
    return reg
end

-- Use one complete actor set per simulation tick. A capped overlap result
-- cannot distinguish a disconnect from an actor beyond its result limit.
local actors
local function visitors()
    if actors then return actors end
    actors={}
    for _,a in ipairs(player.all({alive=true})) do actors[#actors+1]=a end
    for _,a in ipairs(entity.all("ai")) do if a:alive() then actors[#actors+1]=a end end
    return actors
end
occupants=function(room)
    local seen={}
    for _,a in ipairs(visitors()) do
        if room.removed then return end
        local p=a:position()
        if p and a:alive() and room:contains(p) then
            seen[a]=true
            if not room.inside[a] then
                local ply=a:is_player()
                room.inside[a]={player=ply}
                if ply then room.players=room.players+1 end
                invoke(room.spec.on_enter,room,a)
                if ply and room.players==1 and not room.removed then invoke(room.spec.on_first_enter,room,a) end
            end
        end
    end
    for a in pairs(room.inside) do
        if not seen[a] then exit(room,a,not a:exists() and "removed" or not a:alive() and "death" or "exit") end
    end
end

local function sound(name,p,loop)
    if name and p then return audio.play_at(name,p,{looping=loop==true}) end
end
-- Send a one-shot cue separately from the persistent loop. A native sound
-- reference belongs to its own VM, so only send the field that selects it.
local function one_shot(f,p,field)
    if not f.spec[field] or not p then return end
    sound(f.spec[field],p)
    if online() then
        serial=serial+1
        net.send("remote","world.sound",f.key,p,field,serial)
    end
end
local function angular_distance(a,b)
    local function delta(x,y) return math.abs((x-y+180)%360-180) end
    return math.max(delta(a.pitch,b.pitch),delta(a.yaw,b.yaw),delta(a.roll,b.roll))
end
local function pose(room,k)
    local p=k.position or k.pos or (not k.angles and k)
    return {position=p and point(room,p),angles=k.angles and angles(room,k.angles),
        duration=k.duration,speed=k.speed,accel=k.accel,decel=k.decel}
end
local function solid(e)
    local info=e and physics.mover_info(e)
    if not info then return nil,"missing_mover" end
    if not info.has_clip or info.no_push then return nil,"no_pusher" end
    if online() and not info.synchronized then return nil,"not_synchronized" end
    return info
end

-- One writer for every moving solid. The engine pushes riders and resolves
-- contacts. Elapsed time alone cannot complete a segment.
local function mechanism(room,s,kind,parts)
    local f=feature(room,s,kind)
    local st=f.status
    local queue,step={},1
    st.stop,st.moving,st.locked=s.start or 1,false,s.locked==true
    local policy=s.blocked or (kind=="door" and "reverse" or "stop")
    assert(policy=="stop" or policy=="reverse","unknown block policy")
    local count=#parts[1].path
    assert(count>=2 and st.stop%1==0 and st.stop>=1 and st.stop<=count,"invalid mover path")
    for _,part in ipairs(parts) do
        assert(#part.path==count,"mismatched mover paths")
        if not client() then
            local info,why=solid(part.ent)
            if not info then return nil,why end
            part.initial=info.position
        end
    end
    local playing
    function f:apply(data)
        local pos=data.at or (room and room.origin)
        if playing then playing:stop(50); playing=nil end
        if data.moving then playing=sound(s.sound_loop,pos,true) end
        if s.portal_sound_door~=nil then
            if self.original==nil then self.original=audio.portal_openness(s.portal_sound_door) end
            if self.original~=nil then
                audio.set_portal_openness(s.portal_sound_door,data.stop==2 and not data.moving and 1 or 0)
            end
        end
    end
    local function halt()
        if not client() and st.moving then
            for _,part in ipairs(parts) do
                if part.ent:exists() then
                    part.ent:run_event("stopMoving")
                    part.ent:run_event("stopRotating")
                end
            end
        end
        st.moving,st.target=false,nil
    end
    function f:stop()
        if client() then return false end
        halt()
        queue={}
        self:apply(st)
        publish(self)
        return true
    end
        local function restore_solid()
            if not client() then
                for _,part in ipairs(parts) do
                    if part.cleared and part.ent and part.ent:exists() and part.ent.set_solid then
                        part.ent:set_solid(true)
                    end
                    part.cleared=false
                end
            end
        end
        function f:cleanup()
            halt()
            restore_solid()
            if playing then playing:stop(0) end
            if self.original~=nil then audio.set_portal_openness(s.portal_sound_door,self.original) end
        end
    function f:enable(b)
        if not b then self:stop()
        elseif kind=="rotator" then self:start() end
    end
    function f:current_stop() return self.status.stop end
    local function begin(i,obstruction)
        if client() or not f:is_enabled() then return false,"disabled" end
        if kind=="door" and i==2 and not obstruction and (st.locked or st.lockdown) then return false,"locked" end
        if not parts[1].path[i] then return false,"invalid_stop" end
        if st.moving and st.target==i then return true end
        restore_solid()
        local duration=0
        for _,part in ipairs(parts) do
            local info,why=solid(part.ent)
            if not info then return false,why end
            local k=part.path[i]
            local distance=k.position and length(k.position-info.position) or 0
            local turn=k.angles and angular_distance(info.angles,k.angles) or 0
            local speed=k.speed or s.speed
            local t=k.duration or s.duration or s.seconds
            if not t and speed then t=math.max(distance,turn)/positive(speed) end
            if t==0 and distance+turn==0 then t=nil end
            duration=math.max(duration,positive(t or 1))
            part.start=info.position
        end
        local k=parts[1].path[i]
        local accel,decel=number(k.accel or s.accel or 0),number(k.decel or s.decel or 0)
        assert(accel>=0 and decel>=0 and accel+decel<=duration,"invalid acceleration times")
        if st.moving then halt() end
        st.target,st.moving,st.blocked,st.started,st.duration=i,true,false,clock,duration
        st.at=parts[1].start
        for _,part in ipairs(parts) do
            local dest,e=part.path[i],part.ent
            if dest.position then M.move_to(e,dest.position,duration,accel,decel) end
            if dest.angles then
                e:run_event("time",duration)
                e:run_event("accelTime",accel)
                e:run_event("decelTime",decel)
                e:run_event("rotateToShortest",dest.angles)
            end
        end
        if s.fx_start and st.at then render.play_effect(s.fx_start,st.at) end
        one_shot(f,st.at,"sound_start")
        f:apply(st)
        publish(f)
        return true
    end
    function f:go(i)
        if not self:is_enabled() or client() then return false,"disabled" end
        if not parts[1].path[i] then return false,"invalid_stop" end
        if kind=="elevator" and st.moving then
            if i==st.target then return true end
            for _,v in ipairs(queue) do if v==i then return true end end
            if #queue>=math.min(s.queue_limit or count,count) then return false,"queue_full" end
            queue[#queue+1]=i
            return true
        end
        return begin(i)
    end
    function f:next() return self:go((queue[#queue] or st.target or st.stop)%count+1) end
    function f:start() return self:go(st.stop==count and 1 or st.stop+1) end
    function f:reverse()
        step=-step
        return begin(st.moving and st.stop or (st.stop-1+step)%count+1)
    end
    function f:advance()
        if #queue>0 then return begin(table.remove(queue,1)) end
        if kind=="door" then return end
        if s.ping_pong and (st.stop==count or st.stop==1) then step=st.stop==1 and 1 or -1 end
        local i=st.stop+step
        if s.loop then i=(i-1)%count+1 end
        if (s.loop or s.ping_pong or kind=="mover" and count>2) and parts[1].path[i] then begin(i) end
    end
    function f:tick(dt)
        if self.automatic then self:automatic(dt) end
        if not st.moving then return end
        local arrived,blocked=true,false
        for _,part in ipairs(parts) do
            local info=solid(part.ent)
            if not info then st.blocked=true; self:stop(); return end
            local dest=part.path[st.target]
            local there=(not dest.position or length(dest.position-info.position)<=0.5) and
                (not dest.angles or angular_distance(info.angles,dest.angles)<=0.5)
            if playing and part==parts[1] then playing:set_position(info.position) end
            if info.blocked or (not there and not info.moving and clock>st.started+0.05) then blocked=true end
            if info.moving or not there then arrived=false end
        end
        if blocked then
            local target=st.target
            self:stop()
            st.blocked=true
            if policy=="reverse" and (kind=="door" and target==1 or kind~="door" and st.stop~=target) then
                step=-step
                begin(kind=="door" and 2 or st.stop,true)
            end
            publish(self)
            invoke(s.on_blocked,room,target,self)
        elseif arrived then
            st.stop,st.target,st.moving,st.arrived=st.target,nil,false,clock
            st.at=parts[1].ent:position()
            if kind=="door" and st.stop==2 and s.open_solid==false then
                for _,part in ipairs(parts) do
                    if part.ent and part.ent:exists() and part.ent.set_solid and part.ent:set_solid(false) then
                        part.cleared=true
                    end
                end
            end
            self:apply(st)
            if s.fx_stop and st.at then render.play_effect(s.fx_stop,st.at) end
            one_shot(self,st.at,"sound_stop")
            publish(self)
            invoke(s.on_arrive,room,st.stop,self)
            if self:is_enabled() and not st.moving then self:advance() end
        end
    end
    return f
end
local function platform(room,s,kind)
    local path={}
    for _,v in ipairs(assert(s.stops or s.path,"expected stops or path")) do path[#path+1]=pose(room,v) end
    local f,why=mechanism(room,s,kind,{{ent=not client() and resolve(room,s.entity),path=path}})
    if not f then return nil,why end
    attach(f)
    if not client() and (s.auto_start or kind=="mover" and s.auto_start~=false and (s.loop or s.ping_pong or #path>2)) then f:start() end
    return f
end
function M.mover(room,s) return platform(room,s,"mover") end
function M.elevator(room,s) return platform(room,s,"elevator") end

function M.door(room,s)
    local parts={}
    for i,leaf in ipairs(s.leaves or s.entities or {s}) do
        local part=type(leaf)=="table" and leaf.entity and leaf or {entity=leaf}
        local e=not client() and resolve(room,part.entity)
        local closed=part.closed or s.closed
        local a=closed and pose(room,closed) or {}
        local open=part.open or s.open
        local b=open and pose(room,open) or {}
        local offset=part.open_offset or s.open_offset
        local turn=part.open_angles or s.open_angles
        if not client() then
            local info,why=solid(e)
            if not info then return nil,why end
            if offset or b.position then a.position=a.position or info.position end
            if offset then b.position=a.position+orient(room,offset)*(i==2 and not part.open_offset and -1 or 1) end
            if turn or b.angles then a.angles=a.angles or info.angles end
            if turn then
                b.angles=angles(room,turn)
                if i==2 and not part.open_angles then b.angles.yaw=2*a.angles.yaw-b.angles.yaw end
            end
            assert(b.position or b.angles,"door needs an open pose")
        end
        parts[i]={ent=e,path={a,b}}
    end
    local f,why=mechanism(room,s,"door",parts)
    if not f then return nil,why end
    function f:open()
        if self.status.stop==2 and not self.status.moving then return true end
        return self:go(2)
    end
    function f:close()
        if self.status.stop==1 and not self.status.moving and not self.status.blocked then return true end
        return self:go(1)
    end
    function f:toggle()
        if (self.status.target or self.status.stop)==2 then return self:close() end
        return self:open()
    end
    function f:set_locked(b)
        if client() or self.removed then return false end
        self.status.locked=b==true
        if b then self:close() end
        publish(self)
        return true
    end
    function f:lockdown(b)
        self.status.lockdown=b
        if b then self:close() end
        publish(self)
    end
    function f:automatic()
        local st=self.status
        if s.auto_open_radius and not st.locked and not st.lockdown then
            local center=s.at and point(room,s.at) or parts[1].initial
            for _,a in ipairs(visitors()) do
                if a:is_player() and length(a:position()-center)<=s.auto_open_radius then
                    st.arrived=clock
                    self:open()
                    return
                end
            end
        end
        if s.hold_time and st.stop==2 and not st.moving and clock>=(st.arrived or 0)+s.hold_time then self:close() end
    end
    if room and room.locked then f.status.lockdown=true end
    return attach(f)
end

-- Compose a world-axis turn with the original forward/left/up frame.
-- Short native segments also let an arbitrary rotation axis cross 360 degrees.
local function spin(a,u,degrees)
    local p,y,r=math.rad(a.pitch),math.rad(a.yaw),math.rad(a.roll)
    local cp,sp,cy,sy,cr,sr=math.cos(p),math.sin(p),math.cos(y),math.sin(y),math.cos(r),math.sin(r)
    local c,s=math.cos(math.rad(degrees)),math.sin(math.rad(degrees))
    local function rotate(x,y,z)
        local cross=physics.vec3(u.y*z-u.z*y,u.z*x-u.x*z,u.x*y-u.y*x)
        return physics.vec3(x,y,z)*c+cross*s+u*((1-c)*(x*u.x+y*u.y+z*u.z))
    end
    local x=rotate(cp*cy,cp*sy,-sp)
    local l=rotate(sr*sp*cy-cr*sy,sr*sp*sy+cr*cy,sr*cp)
    local z=rotate(cr*sp*cy+sr*sy,cr*sp*sy-sr*cy,cr*cp)
    return {pitch=math.deg(math.atan(-x.z,math.sqrt(x.x*x.x+x.y*x.y))),
        yaw=math.deg(math.atan(x.y,x.x)),roll=math.deg(math.atan(l.z,z.z))}
end
function M.rotator(room,s)
    local e=not client() and resolve(room,s.entity)
    local path={{},{}}
    local f,why=mechanism(room,s,"rotator",{{ent=e,path=path}})
    if not f then return nil,why end
    if not client() then
        local initial=physics.mover_info(e).angles
        local u=orient(room,s.axis or {0,0,1})
        u=u*((room and room.mirrored and -1 or 1)/positive(length(u)))
        local rate=number(s.deg_per_sec or 90)
        local remaining=s.duration and positive(s.duration)
        local total=0
        local function segment()
            local i=3-f.status.stop
            if type(s.angles)=="table" then
                path[i]={angles=angles(room,s.angles),duration=s.duration or 1}
            else
                local degrees=type(s.angles)=="number" and s.angles
                if degrees then
                    if not remaining then remaining=math.abs(degrees)/positive(math.abs(rate)) end
                    rate=(degrees-total)/remaining
                end
                local t=math.min(90/positive(math.abs(rate)),remaining or math.huge)
                total=total+rate*t
                if remaining then remaining=remaining-t end
                path[i]={angles=spin(initial,u,total),duration=t}
            end
            return f:go(i)
        end
        function f:start()
            total=0
            remaining=s.duration
            initial=physics.mover_info(e).angles
            return segment()
        end
        function f:advance()
            if type(s.angles)~="table" and (not remaining or remaining>1e-6) then return segment() end
            if s.loop then return self:start() end
        end
    end
    attach(f)
    if not client() and s.auto_start~=false and f:is_enabled() then f:start() end
    return f
end

-- Slab test for an actor which crossed the entire pad between samples.
local function crossing(a,b,lo,hi)
    local first,last=0,1
    for _,k in ipairs({"x","y","z"}) do
        local d=b[k]-a[k]
        if d==0 then
            if a[k]<lo[k] or a[k]>=hi[k] then return false end
        else
            local x,y=(lo[k]-a[k])/d,(hi[k]-a[k])/d
            first=math.max(first,math.min(x,y))
            last=math.min(last,math.max(x,y))
        end
    end
    return first<last
end
local function volume(room,s,kind)
    local f=feature(room,s,kind)
    local lo,hi=bounds(s)
    local mode=s.actors or "players"
    assert(mode=="all" or mode=="players" or mode=="ai","unknown actor group")
    local active,delays={},{}
    function f:contains(p) return inside(localize(room,p),lo,hi) end
    function f:enable() active,delays={},{} end
    function f:tick(dt)
        local keep={}
        for _,a in ipairs(visitors()) do
            if not self:is_enabled() then return end
            if a:alive() and (mode=="all" or (mode=="players")==a:is_player()) then
                local p=a:position()
                if p then
                    local inner=self:contains(p)
                    local swept=kind=="jump_pad" and previous[a] and not active[a] and
                        crossing(localize(room,previous[a]),localize(room,p),lo,hi)
                    local guarded=kind=="teleporter" and guards[a] and guards[a][self]
                    if (inner or swept) and not guarded and (not delays[a] or clock>=delays[a]) then
                        if kind=="hazard" then
                            active[a]=self:hurt(a,p,active[a] or clock+(s.grace or 0))
                        elseif not active[a] and self:enter(a,p) then
                            delays[a]=clock+(s.cooldown or 0)
                        end
                    end
                    if inner then keep[a]=active[a] or true end
                end
            end
        end
        active=keep
        for a,t in pairs(delays) do if clock>=t or not a:alive() then delays[a]=nil end end
    end
    return f
end

local function cue(f,p,fx,field)
    if fx then render.play_effect(fx,p) end
    one_shot(f,p,f.spec[field] and field or "sound")
end
function M.hazard_volume(room,s)
    local f=volume(room,s,"hazard")
    local interval=positive(s.interval or 1)
    assert(number(s.grace or 0)>=0,"negative grace")
    function f:hurt(a,p,due)
        while clock+1e-8>=due and a:alive() and self:is_enabled() do
            a:damage_hit({amount=s.damage or 10,archetype=s.archetype,damage=s.damage_decl,
                inflictor=resolve(room,s.inflictor),attacker=resolve(room,s.attacker),
                impulse=type(s.knockback)=="number" and s.knockback or nil})
            if type(s.knockback)=="table" then M.impulse(a,orient(room,s.knockback)) end
            cue(self,p,s.fx,"sound")
            due=due+interval
        end
        return due
    end
    return attach(f)
end

function M.jump_pad(room,s)
    local f=volume(room,s,"jump_pad")
    local velocity=s.velocity and orient(room,s.velocity)
    local target=s.target and point(room,s.target)
    local time=positive(s.flight_time or 1)
    assert(velocity or target,"jump pad needs a target or velocity")
    function f:enter(a,p)
        if a:is_player() and a:move_type()~="normal" then return false end
        local gravity,scale
        if s.gravity then gravity=orient(room,s.gravity)
        elseif a:is_player() then gravity,scale=a:gravity()
        else
            local g=tonumber(console.get("g_gravity"))
            if g then gravity=physics.vec3(0,0,-math.abs(g)) end
        end
        if velocity and not gravity then gravity=physics.vec3(0,0,0) end
        if not gravity then return false end
        gravity=gravity*(scale or 1)
        local launch=velocity or (target-p-gravity*(0.5*time*time))*(1/time)
        local lo,hi=a:bounds()
        if not lo then return false end
        local from=p
        local samples=math.max(1,math.ceil((target and time or 0.1)*20))
        for i=1,samples do
            local t=(target and time or 0.1)*i/samples
            local to=p+launch*t+gravity*(0.5*t*t)
            local hit=physics.trace_box(from,to,lo,hi,{ignore=a,
                mask=a:is_player() and physics.MASK_PLAYERSOLID or physics.MASK_DEMON})
            if hit and hit.fraction<1 then self.status.blocked=true; return false end
            from=to
        end
        if not a:set_velocity(launch) then return false end
        self.status.blocked=false
        cue(self,p,s.launch_fx or s.fx,"launch_sound")
        invoke(s.on_launch,room,a,launch)
        return true
    end
    return attach(f)
end

local function endpoint(d)
    if not d then return nil,nil,"no_destination" end
    if not d.module then return vec(d.anchor or d.position or d),nil end
    local found
    for _,r in ipairs(M.modules(d.module)) do
        if d.instance==nil or d.instance==r.index or d.instance==r.instance_id then
            if found then return nil,nil,"ambiguous" end
            found=r
        end
    end
    if not found then return nil,nil,"missing_room" end
    return point(found,d.anchor),found
end
function M.teleporter(room,s)
    local f=volume(room,s,"teleporter")
    function f:enter(a,p)
        local d=s.destination or s.target
        if type(d)=="function" then d=d(room,a,self) end
        local to,dest,why=endpoint(d)
        local opts={}
        if to then
            local v=a:velocity()
            if s.momentum=="clear" or s.preserve_velocity==false then opts.velocity=physics.vec3(0,0,0)
            elseif v then
                opts.velocity=(s.momentum=="preserve" or s.rotate_velocity==false) and v or
                    orient(dest,orient(room,v,true))
            end
            if d.angles then opts.angles=angles(dest,d.angles)
            elseif d.yaw then opts.yaw=angles(dest,{yaw=d.yaw}).yaw
            else
                local ang=a:is_player() and a:view_angles() or a:angles()
                if ang then
                    local sign=room and room.mirrored and -1 or 1
                    opts.angles=angles(dest,{yaw=(ang.yaw-(room and room.yaw or 0))*sign,
                        pitch=ang.pitch,roll=ang.roll*sign})
                end
            end
            local ok
            ok,why=physics.try_travel(a,to,opts)
            if ok then
                previous[a]=nil
                local landing={}
                for _,other in ipairs(features) do
                    if other.kind=="teleporter" and other:is_enabled() and other:contains(to) then
                        landing[other]=true
                    end
                end
                guards[a]=landing
                cue(self,p,s.departure_fx or s.fx,"departure_sound")
                cue(self,to,s.arrival_fx or s.fx,"arrival_sound")
                invoke(s.on_travel,room,a,to)
                return true
            end
        end
        invoke(s.on_blocked,room,a,why)
        return false
    end
    return attach(f)
end

-- Read the host's user command for each player. No client supplies a target,
-- a range or a duration. Resolve simultaneous requests in player slot order.
local input_hook,prompt_pub
local function use_hooks()
    if not client() and not input_hook then
        input_hook=true
        on.before_player_input("world.use",function(a,cmd) held[a]=cmd:held("USE") end)
    end
    if not prompt_pub and on and type(on.hud_collect)=="function" and type(on.hud_paint)=="function" then
        local ok_h,hud_kit=pcall(require,"hud")
        if ok_h and hud_kit and type(hud_kit.publish_prompt)=="function" then
            prompt_pub=hud_kit.publish_prompt("world.prompt",{
                state=function(p)
                    local viewer=p or (player and player.local_player and player.local_player())
                    if not viewer then return nil end
                    for _,f in ipairs(features) do
                        local st=f.status
                        if f.kind=="interactable" and f.spec.prompt and f:is_enabled() and not st.locked and st.at then
                            local pos=viewer:position()
                            if pos and length(pos-st.at)<=(f.spec.reach or 96) then
                                local prog=f._hold_progress and f._hold_progress(viewer) or nil
                                return {
                                    text=tostring(f.spec.prompt),
                                    bind_text=tostring(f.spec.bind_text or "[USE]"),
                                    progress=prog,
                                }
                            end
                        end
                    end
                    return nil
                end,
            })
        end
    end
end
function M.interactable(room,s)
    local f=feature(room,s,"interactable")
    local ent=not client() and resolve(room,s.entity)
    local at=s.at and point(room,s.at)
    local reach=positive(s.reach or 96)
    local pressing,until_time={},0
    assert(client() or ent or at,"interactable needs an entity or position")
    f.status.locked=s.locked==true
    f.status.at=at or (ent and ent:position())
    f._hold_progress=function(a)
        local down=pressing[a]
        local ht=tonumber(s.hold_time) or 0
        if type(down)=="number" and ht>0 then
            return math.max(0,math.min(1,(clock-down)/ht))
        end
        return nil
    end
    use_hooks()
    function f:set_locked(b)
        if client() or self.removed then return false end
        self.status.locked=b==true
        pressing={}
        publish(self)
        return true
    end
    function f:enable() pressing={} end
    function f:valid(a)
        if not self:is_enabled() or self.status.locked or clock<until_time or not a:alive() or not a:is_player() then return false end
        if s.team and a:team()~=s.team then return false end
        local pos=a:position()
        if ent and not ent:exists() then return false end
        local target=at or ent:position()
        if not pos or not target or length(pos-target)>reach then return false end
        if s.los then
            local hit=physics.trace(pos,target,{ignore=a})
            if hit and (not ent or hit.entity~=ent) then return false end
        end
        return true
    end
    function f:tick()
        if ent and not at then
            local p=ent:position()
            if p and (not self.status.at or length(p-self.status.at)>1) then self.status.at=p; publish(self) end
        end
        local keep={}
        for _,a in ipairs(visitors()) do
            if held[a] then
                local down=pressing[a]
                if down==true then keep[a]=true
                elseif self:valid(a) then
                    down=down or clock
                    keep[a]=down
                    if clock-down+1e-8>=(s.hold_time or 0) then
                        keep[a]=true
                        until_time=clock+(s.cooldown or 0)
                        self.status.used=clock
                        cue(self,self.status.at,s.fx,"sound")
                        publish(self)
                        if ent and s.signal then ent:signal(s.signal,a) end
                        if ent and s.input then ent:input(s.input,a) end
                        invoke(s.on_use,room,a,self)
                        break
                    end
                end
            end
        end
        pressing=keep
    end
    return attach(f)
end

function M.ambience(room,s)
    local f=feature(room,s,"ambience")
    local lo,hi
    if s.mins or s.center then lo,hi=bounds(s)
    elseif room then lo,hi=room.local_min,room.local_max end
    local a,b,center
    if lo then a,b,center=box(room,lo,hi) end
    local sample=s.at and point(room,s.at) or center
    local lights,area,restore={},nil,nil
    local fade=number(s.fade or s.fade_time or 0)
    local elapsed,active=0,false
    local env=s.environment_area or s.environment
    local reverb=type(s.reverb)=="string" and {bus=s.reverb} or s.reverb
    local function bind_sound()
        if not sample or not reverb or restore then return end
        local id,group=audio.sound_area(sample)
        if not id or id==0 or not group then return end
        local old=audio.area_environment(sample)
        if old and audio.set_area_environment(sample,reverb.bus,reverb) then restore=old end
    end
    local function release()
        if area then area:remove(); area=nil end
        if restore then audio.set_area_environment(sample,restore.bus,restore); restore=nil end
        for _,l in ipairs(lights) do
            if l.ent:exists() then
                l.ent:set_color(l.color)
                l.ent:set_intensity(l.intensity)
                l.ent:set_on(l.on)
            end
        end
        lights,active={},false
    end
    function f:enable(enabled)
        if not enabled then return release() end
        if active then return end
        active,elapsed=true,0
        if not client() then
            if env then area=render.environment_area(env,assert(a),b) end
            for _,ref in ipairs(s.lights or {}) do
                local e=resolve(room,ref)
                if e then
                    lights[#lights+1]={ent=e,color=e:color(),intensity=e:intensity(),on=e:is_on()}
                    e:set_on(true)
                end
            end
        end
        bind_sound()
    end
    function f:apply(data) self:enable(data.enabled) end
    function f:tick(dt)
        if not active then return end
        bind_sound()
        if client() then return end
        if elapsed>fade and not s.flicker then return end
        elapsed=elapsed+dt
        local t=fade>0 and math.min(1,elapsed/fade) or 1
        local amount=s.flicker==true and 0.15 or (s.flicker or 0)
        local pulse=1-amount*0.5*(1+math.sin(elapsed*(s.frequency or 13)*2*math.pi))
        for _,l in ipairs(lights) do
            if l.ent:exists() then
                if s.color then
                    local r,g,b=normalize_rgb(s.color,nil,nil,"ambience")
                    local x,y,z=normalize_rgb(l.color,nil,nil,"light color")
                    M.set_light_color(l.ent,x+(r-x)*t,y+(g-y)*t,z+(b-z)*t)
                end
                local target=(s.intensity or l.intensity)*pulse
                l.ent:set_intensity(math.max(0,l.intensity+(target-l.intensity)*t))
            end
        end
    end
    f.cleanup=release
    if not client() and f:is_enabled() then f:enable(true); f:tick(0) end
    return attach(f)
end

local function compact(list)
    local j=0
    for i=1,#list do
        if not list[i].removed then j=j+1; list[j]=list[i] end
    end
    for i=#list,j+1,-1 do list[i]=nil end
end
local function tick(dt)
    clock=clock+dt
    actors=nil
    for a,landing in pairs(guards) do
        local p=a:alive() and a:position()
        for f in pairs(landing) do
            if not p or not f:is_enabled() or not f:contains(p) then landing[f]=nil end
        end
        if not next(landing) then guards[a]=nil end
    end
    for i=1,#features do
        local f=features[i]
        if f:is_enabled() and (not client() or f.kind=="ambience") then f:tick(dt) end
        if not f.removed and (not f.sent or f.kind=="jump_pad") then publish(f) end
    end
    for i=1,#registrations do
        local reg=registrations[i]
        for _,r in ipairs(reg.order) do
            if not r.removed and not client() then
                occupants(r)
                if not r.removed then
                    if r.spec.interval and r.spec.on_tick then
                        local step=positive(r.spec.interval)
                        r.elapsed=(r.elapsed or 0)+dt
                        while not r.removed and r.elapsed+1e-8>=step do
                            r.elapsed=r.elapsed-step
                            r.spec.on_tick(r,step)
                        end
                    else invoke(r.spec.on_tick,r,dt) end
                    publish(r)
                end
            end
        end
    end
    previous={}
    for _,a in ipairs(actors or {}) do if a:alive() then previous[a]=a:position() end end
    held,actors={},nil
    compact(features)
    compact(registrations)
end
local sound_listener
local function unload()
    if ending then return end
    ending=true
    for _,reg in ipairs(registrations) do
        for _,r in ipairs(reg.order) do dispose(r,"map_end") end
    end
    for _,f in ipairs(features) do f:remove() end
    if sound_listener then sound_listener:remove() end
    if input_hook then on.unhook("before_player_input","world.use"); input_hook=nil end
    if prompt_pub then prompt_pub:remove(); prompt_pub=nil end
    on.unhook("tick","world.tick")
    on.unhook("modules_ready","world.ready")
    on.unhook("modules_end","world.end")
    registrations,features,keys,previous,guards,held={},{},{},{},{},{}
end
install=function()
    if installed then return end
    installed=true
    on.modules_ready("world.ready",function()
        for i=1,#registrations do instantiate(registrations[i]) end
    end)
    on.modules_end("world.end",unload)
    on.map_end(unload)
    on.tick("world.tick",tick)
    if client() then
        sound_listener=net.on("world.sound",function(sender,key,p,field,seq)
            local f=keys[key]
            if sender==-1 and f and f.received and f.status and seq>(f.last_sound or 0) then
                f.last_sound=seq
                sound(f.spec[field],p)
            end
        end)
    end
end

return M
