-- enemy_status.lua: shared status, interrupt and reaction bus for Enemy SDK actors.
-- Coordinates native engine pain/sync ownership with scripted stun, freeze, electricity,
-- falter cooldowns and SnapMap stagger/glory-kill policy without duplicating logic per demon.

local snapmap = require("enemy_snapmap")

local M = {}

M.RESERVED_NATIVE = {
  PAIN_STAGGER = true,
  PAIN_STAGGER_VULNERABLE = true,
  PAIN_KNOCKDOWN = true,
  PAIN_DEATH = true,
  PAIN_FULL_GIB = true,
}

M.INTERRUPT_REACTIONS = {
  PAIN_INTERRUPT = true,
  PAIN_FALTER = true,
  PAIN_FALTER_LIGHT = true,
  PAIN_PUSHBACK = true,
  PAIN_STUN = true,
  PAIN_STUN_LOOP = true,
  PAIN_STAGGER = true,
  PAIN_STAGGER_VULNERABLE = true,
  PAIN_KNOCKDOWN = true,
  PAIN_DEATH = true,
  PAIN_FULL_GIB = true,
}

local records = setmetatable({}, { __mode = "k" })

local function now_of(A)
  if A and type(A.now) == "function" then return A.now() end
  local clock = rawget(_G, "now")
  return clock and clock() or 0
end

local function field(e, path)
  if e == nil or type(e.get) ~= "function" then return nil end
  local ok, v = pcall(function() return e:get(path) end)
  if ok then return v end
  return nil
end

--- Per-entity status record (created on demand).
function M.of(e)
  local s = records[e]
  if not s then
    s = {
      active = {},       -- kind -> { until_t, source }
      cooldowns = {},    -- kind -> ready_t
      last_pain = nil,
      last_pain_t = -1,
      pain_blocked_until = 0,
    }
    records[e] = s
  end
  return s
end

--- Clear per-entity status state (call on remove/reset).
function M.clear(e)
  records[e] = nil
end

--- True when DOOM's native pain/stagger or sync-kill state owns the actor.
function M.native_control(A, e)
  if A and type(A.engine_pain) == "function" and A.engine_pain(e) then return true end
  if field(e, "aiVolatile.playingSync") == true then return true end
  return false
end

--- SnapMap encounter stagger/glory-kill policy for actor e.
function M.policy(e)
  local sm = snapmap.of(e)
  return {
    stagger_enabled = sm.stagger ~= false,
    stagger_at = sm.stagger_at,
    glory_kill_only = sm.glory_kill_only == true,
    health_mod = sm.health_mod or 1,
    damage_mod = sm.damage_mod or 1,
  }
end

--- True if reaction is reserved for DOOM's native engine state machine.
function M.is_reserved_native(reaction)
  return M.RESERVED_NATIVE[reaction] == true
end

--- Record a pain callback from the engine and optionally start a status timer.
function M.on_pain(e, reaction, duration, t)
  local s = M.of(e)
  local now_t = t or now_of(nil)
  s.last_pain = reaction
  s.last_pain_t = now_t
  if duration and duration > 0 then
    M.apply(e, reaction, duration, now_t, "engine")
  end
  return M.INTERRUPT_REACTIONS[reaction] == true
end

--- Apply a timed status effect (e.g. "electricity", "freeze", "stun", "daze", or a PAIN_* name).
function M.apply(e, kind, duration, t, source)
  local s = M.of(e)
  local now_t = t or now_of(nil)
  local until_t = (duration == nil or duration <= 0) and math.huge or (now_t + duration)
  local cur = s.active[kind]
  if cur and cur.until_t > until_t then
    until_t = cur.until_t
  end
  s.active[kind] = { until_t = until_t, source = source or "script" }
  return until_t
end

--- End a named status effect immediately.
function M.cancel(e, kind)
  local s = records[e]
  if s then s.active[kind] = nil end
end

--- True while status `kind` is active at time `t`.
function M.has(e, kind, t)
  local s = records[e]
  if not s then return false end
  local row = s.active[kind]
  if not row then return false end
  local now_t = t or now_of(nil)
  if now_t >= row.until_t then
    s.active[kind] = nil
    return false
  end
  return true
end

--- Prune expired statuses and return a sorted list of active status names.
function M.active_list(e, t)
  local s = records[e]
  if not s then return {} end
  local now_t = t or now_of(nil)
  local out = {}
  for kind, row in pairs(s.active) do
    if now_t >= row.until_t then
      s.active[kind] = nil
    else
      out[#out + 1] = kind
    end
  end
  table.sort(out)
  return out
end

--- Start or test a pain/falter gate cooldown.
function M.set_cooldown(e, kind, seconds, t)
  local s = M.of(e)
  local now_t = t or now_of(nil)
  s.cooldowns[kind] = now_t + (seconds or 0)
end

function M.on_cooldown(e, kind, t)
  local s = records[e]
  if not s then return false end
  local ready = s.cooldowns[kind]
  if not ready then return false end
  return (t or now_of(nil)) < ready
end

--- True when either native engine control or any active scripted interrupt blocks attack starts.
function M.is_interrupted(A, e, t)
  if M.native_control(A, e) then return true end
  local s = records[e]
  if not s then return false end
  local now_t = t or now_of(A)
  for kind, row in pairs(s.active) do
    if now_t >= row.until_t then
      s.active[kind] = nil
    elseif M.INTERRUPT_REACTIONS[kind] or kind == "stun" or kind == "freeze"
        or kind == "electricity" or kind == "daze" then
      return true
    end
  end
  return false
end

--- Convenience check for brains before selecting a new attack.
function M.can_attack(A, e, t)
  return not M.is_interrupted(A, e, t)
end

return M
