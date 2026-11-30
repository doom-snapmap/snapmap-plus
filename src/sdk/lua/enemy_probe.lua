-- enemy_probe.lua: wraps a brain so each demon logs what it does as "probe pose/tag/shot/frame/fire" lines to the
-- script log. Positions are in the demon's own frame (forward, left, up in game units).
--
--   sdk.bind("ai/demon/tyrant", require("enemy_probe").wrap(require("tyrant_brain").new(), { tags = { "rocket" } }))
--
-- A tag the model lacks is reported once as "probe tag <name> MISSING"; a fire state the game cannot be asked for
-- is "probe fire UNAVAILABLE".

local weapon = require("enemy_weapon")

local P = {}

local function sub(a, b) return { x = a.x - b.x, y = a.y - b.y, z = a.z - b.z } end
local function dot(a, b) return a.x * b.x + a.y * b.y + a.z * b.z end
local function len(a) return math.sqrt(dot(a, a)) end
local function deg(c) return math.deg(math.acos(math.max(-1, math.min(1, c)))) end

local function axes(e)
  local a = e:axis()
  return a.forward, a.left, a.up
end

-- world position -> fwd, left, up in e's frame
local function rel(e, p)
  local f, l, u = axes(e)
  local d = sub(p, e:position())
  return dot(d, f), dot(d, l), dot(d, u)
end

-- degrees between e's forward (flat) and the direction to p; signed, + to the left
local function bearing(e, p)
  local f, l = axes(e)
  local d = sub(p, e:position())
  return math.deg(math.atan(dot(d, l), dot(d, f)))
end

local function tag_of(e, name)
  local ok, p, f = pcall(e.tag, e, name)
  if ok and p then return p, f end
end

local function json_escape(s)
  return (tostring(s):gsub('\\', '\\\\'):gsub('"', '\\"'):gsub('\n', '\\n'):gsub('\r', '\\r'):gsub('\t', '\\t'))
end

local function json_encode(v)
  local tv = type(v)
  if v == nil then return "null" end
  if tv == "boolean" then return v and "true" or "false" end
  if tv == "number" then
    if v ~= v or v == math.huge or v == -math.huge then return "null" end
    return ("%.4g"):format(v)
  end
  if tv == "string" then return '"' .. json_escape(v) .. '"' end
  if tv == "table" then
    local n = #v
    local is_array = n > 0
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
      parts[i] = '"' .. json_escape(k) .. '":' .. json_encode(v[k])
    end
    return "{" .. table.concat(parts, ",") .. "}"
  end
  return '"' .. json_escape(tostring(v)) .. '"'
end

--- Emit one structured JSONL telemetry line. Shared by live probes and the headless simulator.
function P.emit(out, kind, fields)
  local rec = { probe = 2, kind = kind }
  local clock = rawget(_G, "now")
  if clock then rec.t = clock() end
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

  local function enemy_of(e)
    local ok, en = pcall(e.enemy, e)
    if ok and en and en:alive() then return en end
  end

  local function state_of(e)
    if type(e.state) == "table" then return e.state end
    return nil
  end

  w.spawn = function(e)
    local st = state_of(e)
    if st then st.probe_next = 0 end
    if as_json then
      P.emit(out, "spawn", { def = tostring(e:definition()), pos = e:position() })
    else
      out(("probe spawn %s"):format(tostring(e:definition())))
    end
    return brain.spawn(e)
  end

  w.think = function(e, dt)
    local t = now()
    local st = state_of(e)
    local next_t = st and st.probe_next or 0
    if t >= next_t then
      if st then st.probe_next = t + period end
      local en = enemy_of(e)
      local ok, anim = pcall(e.current_animation, e)
      local fok, fs = pcall(weapon.state, e)
      if as_json then
        local tag_map = {}
        for _, name in ipairs(tags) do
          local p = tag_of(e, name)
          if p then
            local a, b, c = rel(e, p)
            tag_map[name] = { a, b, c }
          elseif not missing[name] then
            missing[name] = true
            tag_map[name] = "MISSING"
          end
        end
        P.emit(out, "pose", {
          t = t,
          yaw = e:yaw(),
          enemy_bearing = en and bearing(e, en:position()) or nil,
          enemy_dist = en and e:distance(en) or nil,
          anim = ok and tostring(anim) or "?",
          fire = (fok and fs) and {
            mode = fs.mode, anim_mode = fs.anim_mode, pulled = fs.pulled,
            ready = fs.ready, focus = fs.focus_valid, muzzle = fs.on_target,
          } or nil,
          tags = next(tag_map) and tag_map or nil,
        })
      else
        -- the engine's fire state rides on the pose line
        local fire = "?"
        if fok and fs then
          fire = ("%s/%s/pulled=%s/ready=%s/focus=%s/muzzle=%s"):format(tostring(fs.mode), tostring(fs.anim_mode),
            tostring(fs.pulled), tostring(fs.ready), tostring(fs.focus_valid), tostring(fs.on_target))
        end
        out(("probe pose t=%.2f yaw=%.1f enemy_bearing=%s enemy_dist=%s anim=%s fire=%s"):format(t, e:yaw(),
          en and ("%.1f"):format(bearing(e, en:position())) or "none",
          en and ("%.0f"):format(e:distance(en)) or "none", ok and tostring(anim) or "?", fire))
        for _, name in ipairs(tags) do
          local p = tag_of(e, name)
          if p then
            out(("probe tag %s %.1f %.1f %.1f"):format(name, rel(e, p)))
          elseif not missing[name] then
            missing[name] = true
            out(("probe tag %s MISSING"):format(name))
          end
        end
      end
    end
    return brain.think(e, dt)
  end

  if as_json then
    w.damage = function(e, hit)
      P.emit(out, "damage", {
        amount = hit and hit.amount or nil,
        decl = hit and hit.damage or nil,
        joint = hit and hit.joint or nil,
      })
      return brain.damage(e, hit)
    end
    w.pain = function(e, reaction, damage, attacker)
      P.emit(out, "pain", { reaction = tostring(reaction), damage = damage })
      return brain.pain(e, reaction, damage, attacker)
    end
    w.death = function(e)
      P.emit(out, "death", { def = tostring(e:definition()) })
      return brain.death(e)
    end
  end

  w.projectile = function(e, p, decl, origin, dir)
    local o = origin or p:position()
    local best, best_d
    for _, name in ipairs(tags) do
      local tp = tag_of(e, name)
      if tp then
        local d = len(sub(tp, o))
        if not best_d or d < best_d then best, best_d = name, d end
      end
    end
    local en = enemy_of(e)
    local aim = nil
    if en and dir then
      local to = sub(en:position(), o)
      local n = len(to) * len(dir)
      if n > 0 then aim = deg(dot(to, dir) / n) end
    end
    if as_json then
      local a, b, c = rel(e, o)
      P.emit(out, "shot", {
        decl = tostring(decl), rel = { a, b, c }, nearest_tag = best, nearest_dist = best_d,
        aim_error = aim, enemy_bearing = en and bearing(e, en:position()) or nil,
      })
    else
      local fok, fs = pcall(weapon.state, e)
      if fok then
        out(("probe fire %s %s pulled=%s ready=%s focus=%s muzzle=%s radius=%s precision=%s require=%s"):format(
          tostring(fs.mode), tostring(fs.anim_mode), tostring(fs.pulled), tostring(fs.ready),
          tostring(fs.focus_valid), tostring(fs.on_target), fs.radius and ("%.1f"):format(fs.radius) or "?",
          tostring(fs.precision), tostring(fs.require_muzzle)))
      else
        out("probe fire UNAVAILABLE")
      end
      local a, b, c = rel(e, o)
      out(("probe shot %s %.1f %.1f %.1f | nearest %s %.1f | aim_error=%s | enemy_bearing=%s"):format(
        tostring(decl), a, b, c, tostring(best), best_d or -1, aim and ("%.1f"):format(aim) or "none",
        en and ("%.1f"):format(bearing(e, en:position())) or "none"))
    end
    return brain.projectile(e, p, decl, origin, dir)
  end

  w.frame = function(e, command, args)
    if as_json then
      P.emit(out, "frame", { command = tostring(command), args = args or {} })
    else
      local parts = {}
      for i, v in ipairs(args or {}) do parts[i] = tostring(v) end
      out(("probe frame %s %s"):format(command, table.concat(parts, ":")))
    end
    return brain.frame(e, command, args)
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
