-- enemy_probe.lua: wraps a brain so each demon logs what it does as "probe pose/tag/shot/frame/fire" lines to the
-- script log. Positions are in the demon's own frame (forward, left, up in game units).
--
--   sdk.bind("ai/demon/tyrant", require("enemy_probe").wrap(require("tyrant_brain").new(), { tags = { "rocket" } }))
--
-- A tag the model lacks is reported once as "probe tag <name> MISSING".

local weapon = require("enemy_weapon")
local status = require("enemy_status")
local phase = require("enemy_phase")

local P = {}

local function deg(c) return math.deg(math.acos(math.max(-1, math.min(1, c)))) end

local function axes(e)
  local a = e:axis()
  return a.forward, a.left, a.up
end

-- world position -> fwd, left, up in e's frame
local function rel(e, p)
  local f, l, u = axes(e)
  local d = p - e:position()
  return d:dot(f), d:dot(l), d:dot(u)
end

-- degrees between e's forward (flat) and the direction to p; signed, + to the left
local function bearing(e, p)
  local f, l = axes(e)
  local d = p - e:position()
  return math.deg(math.atan(d:dot(l), d:dot(f)))
end

local function json_escape(s)
  return (tostring(s):gsub('\\', '\\\\'):gsub('"', '\\"'):gsub('\n', '\\n'):gsub('\r', '\\r'):gsub('\t', '\\t'))
end

local function json_encode(v, key)
  local tv = type(v)
  if v == nil then return "null" end
  if tv == "boolean" then return v and "true" or "false" end
  if tv == "number" then
    if v ~= v or v == math.huge or v == -math.huge then return "null" end
    if v % 1 == 0 then return tostring(v) end
    return ("%.9g"):format(v)
  end
  if tv == "string" then return '"' .. json_escape(v) .. '"' end
  if tv == "table" then
    local n = #v
    local is_array = n > 0 or key == "helper_ids"
    if is_array then
      for k in pairs(v) do
        if type(k) ~= "number" or k < 1 or k > n or k % 1 ~= 0 then is_array = false; break end
      end
    end
    if is_array then
      local parts = {}
      for i = 1, n do parts[i] = json_encode(v[i]) end
      return "[" .. table.concat(parts, ",") .. "]"
    end
    local keys = {}
    for k in pairs(v) do keys[#keys + 1] = tostring(k) end
    table.sort(keys)
    local parts = {}
    for i = 1, #keys do
      local k = keys[i]
      parts[i] = '"' .. json_escape(k) .. '":' .. json_encode(v[k], k)
    end
    return "{" .. table.concat(parts, ",") .. "}"
  end
  return '"' .. json_escape(tostring(v)) .. '"'
end

local requested = setmetatable({}, { __mode = "k" })
local watching = false

local function identity(e)
  if e and e.spawn_id then return e:spawn_id() end
end

--- Optional per-actor context. Pool units and behavior groups belong to
-- the brain and can be supplied by opts.telemetry(e, kind).
function P.snapshot(e)
  local s = phase.peek(e)
  local cast = s and s.cast
  local target = e:enemy()
  local reason = status.native_reason(nil, e)
  local rec = {
    generation = identity(e), hp = e:health(), max_health = e:max_health(),
    current_target = identity(target), requested_target = requested[e],
    phase = s and s.index, sync_name = cast and cast.name,
    native_control = reason ~= nil, native_reason = reason,
    helper_ids = require("enemy").helper_ids(e),
  }
  if s then
    rec.wounds = {}
    for k, v in pairs(s.wounds) do rec.wounds[k] = v end
  end
  if cast and cast.sync and cast.sync.position then
    local a, b = cast.sync:position(), e:position()
    if a and b then rec.anchor_delta = { x = a.x - b.x, y = a.y - b.y, z = a.z - b.z } end
  end
  return rec
end

--- Pass an actor as the optional fourth argument to include its snapshot.
function P.emit(out, kind, fields, e)
  local rec = e and P.snapshot(e) or {}
  rec.probe, rec.kind = 2, kind
  rec.t = now()
  if fields then
    for k, v in pairs(fields) do rec[k] = v end
  end
  (out or print)("PROBE_JSON " .. json_encode(rec))
  return rec
end

P.json_encode = json_encode

-- Returns a brain that logs and delegates to `brain`; opts.tags (tag names), opts.every (seconds, default 0.5),
-- opts.print (default print), opts.format ("text" default or "json" for structured JSONL telemetry).
function P.wrap(brain, opts)
  opts = opts or {}
  local tags, period = opts.tags or {}, opts.every or 0.5
  local out = opts.print or print
  local as_json = opts.format == "json"
  local missing = {}
  local w = setmetatable({}, { __index = brain })
  local telemetry = as_json and opts.telemetry
  local ownership = setmetatable({}, { __mode = "k" })
  if telemetry and not watching and on.ai_enemy_changed then
    watching = true
    on.ai_enemy_changed("enemy_probe.request", function(e, t) requested[e] = identity(t) end)
  end

  local function emit(e, kind, fields)
    if telemetry then
      if type(telemetry) == "function" then
        for k, value in pairs(telemetry(e, kind) or {}) do fields[k] = value end
      end
      local rec = P.emit(out, kind, fields, e)
      if kind == "spawn" then ownership[e] = rec.native_reason or false end
      return rec
    end
    return P.emit(out, kind, fields)
  end

  local function enemy_of(e)
    local en = e:enemy()
    if en and en:alive() then return en end
  end

  w.spawn = function(e, ...)
    local st = e:data()
    if st then st.probe_next = 0 end
    if as_json then
      emit(e, "spawn", { def = tostring(e:definition()), pos = e:position() })
    else
      out(("probe spawn %s"):format(tostring(e:definition())))
    end
    if brain.spawn then return brain.spawn(e, ...) end
  end

  local function sample(e, dt, ...)
    local t = now()
    local st = e:data()
    local next_t = st and st.probe_next or 0
    if telemetry then
      local held, prior = status.native_reason(nil, e) or false, ownership[e]
      if prior ~= nil and prior ~= held then
        local transition = not held and "released" or prior and "changed" or "acquired"
        emit(e, "ownership", { transition = transition, release_reason = prior and (prior .. "_ended") or nil })
      end
      ownership[e] = held
    end
    if t >= next_t then
      if st then st.probe_next = t + period end
      local en = enemy_of(e)
      local anim = e:current_animation()
      local fs = weapon.state(e)
      if as_json then
        local tag_map = {}
        for _, name in ipairs(tags) do
          local p = e:tag(name)
          if p then
            local a, b, c = rel(e, p)
            tag_map[name] = { a, b, c }
          elseif not missing[name] then
            missing[name] = true
            tag_map[name] = "MISSING"
          end
        end
        emit(e, "pose", {
          t = t,
          yaw = e:yaw(),
          enemy_bearing = en and bearing(e, en:position()) or nil,
          enemy_dist = en and e:distance(en) or nil,
          anim = anim and tostring(anim) or "?",
          fire = {
            mode = fs.mode, anim_mode = fs.anim_mode, pulled = fs.pulled,
            ready = fs.ready, focus = fs.focus_valid, muzzle = fs.on_target,
          },
          tags = next(tag_map) and tag_map or nil,
        })
      else
        -- the engine's fire state rides on the pose line
        local fire = ("%s/%s/pulled=%s/ready=%s/focus=%s/muzzle=%s"):format(tostring(fs.mode), tostring(fs.anim_mode),
            tostring(fs.pulled), tostring(fs.ready), tostring(fs.focus_valid), tostring(fs.on_target))
        out(("probe pose t=%.2f yaw=%.1f enemy_bearing=%s enemy_dist=%s anim=%s fire=%s"):format(t, e:yaw(),
          en and ("%.1f"):format(bearing(e, en:position())) or "none",
          en and ("%.0f"):format(e:distance(en)) or "none", anim and tostring(anim) or "?", fire))
        for _, name in ipairs(tags) do
          local p = e:tag(name)
          if p then
            out(("probe tag %s %.1f %.1f %.1f"):format(name, rel(e, p)))
          elseif not missing[name] then
            missing[name] = true
            out(("probe tag %s MISSING"):format(name))
          end
        end
      end
    end
  end
  if brain.think or not (brain.combat_think or brain.idle_think) then
    w.think = function(e, dt, ...)
      sample(e, dt)
      if brain.think then return brain.think(e, dt, ...) end
    end
  else
    for _, name in ipairs({"combat_think", "idle_think"}) do
      w[name] = function(e, dt, ...)
        sample(e, dt)
        if brain[name] then return brain[name](e, dt, ...) end
      end
    end
  end

  if as_json then
    w.damage = function(e, hit, ...)
      emit(e, "damage", {
        amount = hit and hit.amount or nil,
        decl = hit and (hit.damage_decl or hit.damage) or nil,
        joint = hit and hit.location or nil,
      })
      if brain.damage then return brain.damage(e, hit, ...) end
    end
    w.pain = function(e, reaction, damage, attacker, ...)
      emit(e, "pain", { reaction = tostring(reaction), damage = damage })
      if brain.pain then return brain.pain(e, reaction, damage, attacker, ...) end
    end
    w.death = function(e, hit, ...)
      emit(e, "death", { def = tostring(e:definition()) })
      if brain.death then return brain.death(e, hit, ...) end
    end
  end

  w.projectile = function(e, p, decl, origin, dir, ...)
    local o = origin or p:position()
    local best, best_d
    for _, name in ipairs(tags) do
      local tp = e:tag(name)
      if tp then
        local d = tp:distance(o)
        if not best_d or d < best_d then best, best_d = name, d end
      end
    end
    local en = enemy_of(e)
    local aim = nil
    if en and dir then
      local to = en:position() - o
      local n = to:length() * dir:length()
      if n > 0 then aim = deg(to:dot(dir) / n) end
    end
    if as_json then
      local a, b, c = rel(e, o)
      emit(e, "shot", {
        decl = tostring(decl), rel = { a, b, c }, nearest_tag = best, nearest_dist = best_d,
        aim_error = aim, enemy_bearing = en and bearing(e, en:position()) or nil,
      })
    else
      local fs = weapon.state(e)
      out(("probe fire %s %s pulled=%s ready=%s focus=%s muzzle=%s radius=%s precision=%s require=%s"):format(
        tostring(fs.mode), tostring(fs.anim_mode), tostring(fs.pulled), tostring(fs.ready),
        tostring(fs.focus_valid), tostring(fs.on_target), fs.radius and ("%.1f"):format(fs.radius) or "?",
        tostring(fs.precision), tostring(fs.require_muzzle)))
      local a, b, c = rel(e, o)
      out(("probe shot %s %.1f %.1f %.1f | nearest %s %.1f | aim_error=%s | enemy_bearing=%s"):format(
        tostring(decl), a, b, c, tostring(best), best_d or -1, aim and ("%.1f"):format(aim) or "none",
        en and ("%.1f"):format(bearing(e, en:position())) or "none"))
    end
    if brain.projectile then return brain.projectile(e, p, decl, origin, dir, ...) end
  end

  w.frame = function(e, command, args, ...)
    if as_json then
      emit(e, "frame", { command = tostring(command), args = args or {} })
    else
      local parts = {}
      for i, v in ipairs(args or {}) do parts[i] = tostring(v) end
      out(("probe frame %s %s"):format(command, table.concat(parts, ":")))
    end
    if brain.frame then return brain.frame(e, command, args, ...) end
  end

  return w
end

function P.wrap_json(brain, opts)
  local o = {}
  for k, v in pairs(opts or {}) do o[k] = v end
  o.format = "json"
  return P.wrap(brain, o)
end

return P
