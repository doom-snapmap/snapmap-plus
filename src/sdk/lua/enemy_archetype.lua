-- enemy_archetype.lua: presence and locomotion archetypes for Enemy SDK actors.
-- Provides a uniform lifecycle for ground, flight, and stationary/ambush (burrow/emerge/retract)
-- enemies so ambush hazards and turrets share SnapMap spawn behaviors and targeting cleanly.

local snapmap = require("enemy_snapmap")
local status = require("enemy_status")

local M = {}

local function dist3(a, b)
  local dx, dy, dz = a.x - b.x, a.y - b.y, (a.z or 0) - (b.z or 0)
  return math.sqrt(dx * dx + dy * dy + dz * dz)
end

local function now_of(A)
  if A and type(A.now) == "function" then return A.now() end
  local clock = rawget(_G, "now")
  return clock and clock() or 0
end

local function anim_of(A, e)
  if A and type(A.current_animation) == "function" then
    local ok, v = pcall(A.current_animation, e)
    if ok then return v end
  end
  if type(e.current_animation) == "function" then
    local ok, v = pcall(e.current_animation, e)
    if ok then return v end
  end
  return nil
end

local function play_anim(A, e, dest, via, blend)
  if not dest then return false end
  if via and type(e.force_animation_via) == "function" then
    return e:force_animation_via(dest, via, blend or 0)
  end
  if A and type(A.play_anim) == "function" then
    return A.play_anim(e, dest, via, blend)
  end
  if type(e.force_animation) == "function" then
    return e:force_animation(dest, blend or 0)
  end
  return false
end

--- Create a stationary ambush controller (burrowed/hidden -> emerging -> active -> retracting -> hidden).
-- spec fields (all optional with sensible defaults):
--   emerge_radius (384), retract_radius (768), retract_delay (4.0),
--   emerge_duration (0.8), retract_duration (0.8),
--   hidden_anim, entrance_anim, idle_anim, exit_anim, blend (0),
--   always_emerge_unless_ambush (false), on_phase(e, old_phase, new_phase)
function M.ambush_stationary(A, spec)
  spec = spec or {}
  local cfg = {
    emerge_radius = spec.emerge_radius or 384,
    retract_radius = spec.retract_radius or 768,
    retract_delay = spec.retract_delay or 4.0,
    emerge_duration = spec.emerge_duration or 0.8,
    retract_duration = spec.retract_duration or 0.8,
    hidden_anim = spec.hidden_anim,
    entrance_anim = spec.entrance_anim,
    idle_anim = spec.idle_anim,
    exit_anim = spec.exit_anim,
    blend = spec.blend or 0,
    always_emerge_unless_ambush = spec.always_emerge_unless_ambush == true,
    on_phase = spec.on_phase,
  }
  local states = setmetatable({}, { __mode = "k" })
  local ctrl = { kind = "ambush_stationary", spec = cfg }

  local function set_phase(e, st, next_phase, t)
    local prev = st.phase
    if prev == next_phase then return end
    st.phase = next_phase
    st.phase_t = t
    if cfg.on_phase then cfg.on_phase(e, prev, next_phase) end
  end

  function ctrl:state(e)
    local st = states[e]
    if not st then
      st = { phase = "hidden", phase_t = 0, lost_t = nil, provoked = false }
      states[e] = st
    end
    return st
  end

  function ctrl:spawn(e)
    local st = self:state(e)
    local t = now_of(A)
    local sm = snapmap.of(e)
    st.lost_t = nil
    st.provoked = false
    if cfg.always_emerge_unless_ambush and sm.behavior ~= "ambush" then
      st.phase = "active"
      st.phase_t = t
      if cfg.idle_anim then play_anim(A, e, cfg.idle_anim, nil, cfg.blend) end
    else
      st.phase = "hidden"
      st.phase_t = t
      if cfg.hidden_anim then play_anim(A, e, cfg.hidden_anim, nil, cfg.blend) end
    end
    return st.phase
  end

  function ctrl:remove(e)
    states[e] = nil
  end

  function ctrl:provoke(e)
    self:state(e).provoked = true
  end

  function ctrl:is_active(e)
    return self:state(e).phase == "active"
  end

  function ctrl:is_hidden(e)
    return self:state(e).phase == "hidden"
  end

  --- Step the ambush lifecycle. Returns current phase ("hidden"|"emerging"|"active"|"retracting").
  function ctrl:tick(e, enemy)
    local st = self:state(e)
    local t = now_of(A)
    if status.native_control(A, e) then return st.phase end

    local pos = A.position(e)
    local epos = enemy and A.alive(enemy) and A.position(enemy) or nil
    local d = (pos and epos) and dist3(pos, epos) or math.huge
    local sm = snapmap.of(e)

    if st.phase == "hidden" then
      local trigger_r = sm.behavior == "hunt" and math.huge or cfg.emerge_radius
      if st.provoked or (epos and d <= trigger_r) then
        st.provoked = false
        st.lost_t = nil
        set_phase(e, st, "emerging", t)
        if cfg.entrance_anim then
          play_anim(A, e, cfg.idle_anim or cfg.entrance_anim, cfg.entrance_anim, cfg.blend)
        elseif cfg.idle_anim then
          play_anim(A, e, cfg.idle_anim, nil, cfg.blend)
        end
      end
      return st.phase
    end

    if st.phase == "emerging" then
      local cur = anim_of(A, e)
      local done_anim = (cfg.idle_anim and cur == cfg.idle_anim)
      local done_time = (t - st.phase_t) >= cfg.emerge_duration
      if done_anim or done_time then
        set_phase(e, st, "active", t)
      end
      return st.phase
    end

    if st.phase == "active" then
      if sm.behavior == "defend" or sm.behavior == "hunt" then
        st.lost_t = nil
        return st.phase
      end
      if not epos or d > cfg.retract_radius then
        st.lost_t = st.lost_t or t
        if (t - st.lost_t) >= cfg.retract_delay then
          set_phase(e, st, "retracting", t)
          if cfg.exit_anim then
            play_anim(A, e, cfg.hidden_anim or cfg.exit_anim, cfg.exit_anim, cfg.blend)
          elseif cfg.hidden_anim then
            play_anim(A, e, cfg.hidden_anim, nil, cfg.blend)
          end
        end
      else
        st.lost_t = nil
      end
      return st.phase
    end

    if st.phase == "retracting" then
      local cur = anim_of(A, e)
      local done_anim = (cfg.hidden_anim and cur == cfg.hidden_anim)
      local done_time = (t - st.phase_t) >= cfg.retract_duration
      if done_anim or done_time then
        set_phase(e, st, "hidden", t)
      end
      return st.phase
    end

    return st.phase
  end

  return ctrl
end

--- Lightweight descriptors for ground and flight archetypes so brains can declare their mode uniformly.
function M.ground(spec)
  return { kind = "ground", traversals = not (spec and spec.traversals == false), spec = spec or {} }
end

function M.flight(spec)
  return { kind = "flight", perch = spec and spec.perch == true, spec = spec or {} }
end

return M
