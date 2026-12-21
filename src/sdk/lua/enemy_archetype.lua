-- enemy_archetype.lua: presence and locomotion archetypes for Enemy SDK actors.
-- Provides a uniform lifecycle for ground, flight, and stationary/ambush (burrow/emerge/retract)
-- enemies so ambush hazards and turrets share SnapMap spawn behaviors and targeting cleanly.

local snapmap = require("enemy_snapmap")
local status = require("enemy_status")

local M = {}

local function dist3(a, b)
  return physics.vec3(a.x, a.y, a.z or 0):distance(physics.vec3(b.x, b.y, b.z or 0))
end

local function now_of(A)
  return A and A.now and A.now() or now()
end

local function anim_of(A, e)
  if A and A.current_animation then return A.current_animation(e) end
  return e:current_animation()
end

local function play_anim(A, e, dest, via, blend)
  if not dest then return false end
  if via then
    return e:force_animation_via(dest, via, blend or 0)
  end
  if A and type(A.play_anim) == "function" then
    return A.play_anim(e, dest, via, blend)
  end
  return e:force_animation(dest, blend or 0)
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

-- Opt in with an attack list. Older brains use ground and flight as passive
-- descriptors, sometimes with a complete movement controller of their own.
local Driver = {}
Driver.__index = Driver
local locomotion = require("enemy_locomotion")
local fire = require("enemy_weapon")
local combat = require("combat")
local target_rule = require("enemy_target")
local phase = require("enemy_phase")
local moving = {leap=true, charge=true, dive=true}

local function attack(row, fixed)
  local a = {}
  for k, value in pairs(row) do a[k] = value end
  a.kind = a.kind or "melee"
  a.min_range, a.range = a.min_range or 0, a.range or 96
  a.reach = a.reach or (moving[a.kind] and 96 or a.range)
  if a.frames then
    assert(not (a.cue or a.windup or a.frame or a.count or a.interval) and #a.frames > 0,
      "Use frames and fps alone to schedule a volley")
    for i, f in ipairs(a.frames) do
      assert(f % 1 == 0 and f >= (a.frames[i-1] or 1), "List positive hit frames in order")
    end
    a.frame, a.count = a.frames[1], #a.frames
  end
  a.windup = a.windup or 0
  if a.frame then
    assert(a.fps and a.fps > 0 and a.frame >= 1, "Give the hit frame a positive frame rate")
    a.windup = (a.frame - 1) / a.fps
  end
  a.count, a.interval = a.count or 1, a.interval or 0
  local last = a.frames and (a.frames[a.count] - 1) / a.fps or a.windup + (a.count - 1) * a.interval
  a.duration = a.duration or (last + 0.25)
  a.cooldown = a.cooldown or 0
  assert(a.min_range >= 0 and a.range >= a.min_range and a.reach >= 0, "Check the attack range")
  assert(a.count >= 1 and a.count % 1 == 0 and a.windup >= 0 and a.interval >= 0
    and a.duration >= last and a.cooldown >= 0, "Fit every hit inside the attack duration")
  assert(not (fixed and moving[a.kind]), "A fixed mount cannot charge")
  if a.kind == "projectile" or a.kind == "summon" then
    assert(a.decl and (a.tags and #a.tags > 0 or not a.tags and a.tag),
      "Give each launch a definition and a tag")
  elseif a.kind == "shockwave" then
    assert(a.damage, "Give a shockwave a radius damage declaration")
  elseif a.kind == "melee" or moving[a.kind] then
    assert(a.damage or a.amount, "Give a contact attack damage or an amount")
  else
    assert(a.kind == "trigger" or (a.kind == "custom" and a.execute), "Unknown enemy attack kind")
  end
  return a
end

local function controller(self, A, spec, sdk)
  if not spec.attacks and not self.spec.attacks then return end
  local cfg = setmetatable({}, {__index = self.spec})
  for k, v in pairs(spec) do cfg[k] = v end
  local fixed = self.kind == "stationary"
  local d = setmetatable({cfg=cfg, A=A, sdk=sdk, fixed=fixed, flies=self.kind=="flight",
    shield=cfg.shield, cues={}, attacks={}}, Driver)
  if d.shield then
    assert((d.shield.scale or 0) >= 0 and (d.shield.scale or 0) <= 1, "Use a shield scale from zero to one")
  end
  if fixed and cfg.ambush then d.presence = M.ambush_stationary(A, cfg.ambush) end
  if not fixed and not d.flies then d.locomotion = cfg.locomotion or locomotion.new(A) end
  for _, row in ipairs(cfg.attacks) do
    local a = attack(row, fixed)
    d.attacks[#d.attacks + 1] = a
    d.max_range = math.max(d.max_range or 0, a.range)
    if a.cue then d.cues[a.cue] = true end
  end
  if fixed then
    d.max_range = cfg.track_range or d.max_range or math.huge
    -- A nearby actor behind a mount cannot monopolize its aim.
    d.observer = setmetatable({prefer_target=function(e, target)
      local state = sdk.state(e)
      return state and d:in_arc(e, target, state.fighter)
    end}, {__index=A})
  end
  if not cfg.standoff then
    local first = d.attacks[1]
    cfg.standoff = first and math.max(first.min_range, math.min(64, first.range * 0.75)) or 64
  end
  return d
end

function Driver:spawn(e, state)
  local placement = snapmap.of(e)
  state.fighter = {ready={}, yaw=e:yaw(), home=placement.home}
  if self.flies then placement.flies = true end
end

-- A pre-damage multiplier composes with the map's modifiers. A missing
-- direction and attacker do not establish that the hit crossed the shield.
function Driver:guard(e, hit, state)
  local shield = self.shield
  if not hit or hit.attacker == e or not e:alive() or status.is_interrupted(self.A, e)
      or (shield.when and not shield.when(e, hit, state)) then return end
  local dir = hit.direction
  local dx, dy
  if dir then dx, dy = -dir.x, -dir.y
  elseif hit.attacker then
    local p, q = self.A.position(e), self.A.position(hit.attacker)
    if not p or not q then return end
    dx, dy = q.x-p.x, q.y-p.y
  else return end
  local yaw = e:yaw()
  if not yaw or dx*dx + dy*dy < 1e-8 then return end
  local bearing = math.deg(math.atan(dy, dx))
  if math.abs((bearing-yaw+180)%360-180) <= (shield.half_angle or 60) then
    return shield.scale or 0
  end
end

function Driver:interrupt(e, state, reason)
  local s = state.fighter
  if s.action and s.action.trigger and fire.pulled(e) then fire.release(e) end
  if s.destination and not state.released and not reason then self.A.stop(e) end
  s.action, s.destination, s.repath = nil, nil, nil
  if self.locomotion and not self.cfg.locomotion then self.locomotion:forget(e) end
  if self.fixed and s.focus then fire.focus(e, nil); s.focus = nil end
end

function Driver:finish(e, removed, state)
  local s = state.fighter
  if not removed then
    if s.action and s.action.trigger then fire.release(e) end
    if self.flies then
      e:flight_enabled(false)
      e:ragdoll_gravity(self.cfg.fall_gravity or 1)
    end
    if self.cfg.death_damage then
      weapon.explode(e:position(), self.cfg.death_damage, self.cfg.death_effect, e)
    end
  end
  s.action = nil
  if self.fixed then fire.clear(e) end
end

local function center(e, pos)
  local lo, hi = e:bounds()
  if not lo or not hi then return physics.vec3(pos.x, pos.y, pos.z) end
  return physics.vec3(pos.x+(lo.x+hi.x)/2, pos.y+(lo.y+hi.y)/2, pos.z+(lo.z+hi.z)/2)
end

function Driver:in_arc(e, target, s)
  if self.A.distance(e, target) > self.max_range then return false end
  local p, q = self.A.position(e), self.A.position(target)
  if not p or not q or not s.yaw then return false end
  local a, b = center(e, p), center(target, q)
  local dx, dy = b.x-a.x, b.y-a.y
  local yaw = math.deg(math.atan(dy, dx))
  local pitch = math.deg(math.atan(b.z-a.z, math.sqrt(dx*dx+dy*dy)))
  return math.abs((yaw-s.yaw+180)%360-180) <= (self.cfg.yaw_limit or 180)
     and math.abs(pitch - (self.cfg.pitch or 0)) <= (self.cfg.pitch_limit or 90)
end

function Driver:move(e, target, s, t, rush)
  if self.fixed or (self.flies and e:flight_traversal()) then return end
  if s.repath and t < s.repath then return end
  local A, cfg = self.A, self.cfg
  local p, q = A.position(e), A.position(target)
  if not p or not q then return end
  local dx, dy = q.x-p.x, q.y-p.y
  local horizontal = math.sqrt(dx*dx + dy*dy)
  local distance = rush and rush.reach * 0.5 or cfg.standoff
  local x, y = dx/math.max(1,horizontal), dy/math.max(1,horizontal)
  local goal = physics.vec3(q.x-x*distance, q.y-y*distance, q.z)
  local flags = {run=true, aim_while_moving=true}
  if self.flies then
    local z = center(target, q).z
    if not rush then
      z = z + (cfg.fly_offset or 64)
      if math.abs(p.z-z) < (cfg.hover_band or 12) then z = p.z end
      local orbit = cfg.orbit or 0
      goal.x, goal.y = goal.x - y*orbit, goal.y + x*orbit
      flags.strafe = orbit ~= 0
    end
    local lo, hi = e:bounds()
    if not lo or not hi then return end
    goal.z = rush and z-(lo.z+hi.z)/2 or z
    goal = locomotion.flight_goal(A, e, goal, cfg.clearance)
  end
  s.repath = t + (cfg.repath or 0.2)
  if not goal then
    A.stop(e)
    s.destination = nil
    return
  end
  if s.destination and not A.move_done(e) and dist3(s.destination, goal) < 8 then return end
  local accepted
  if self.flies then
    accepted = A.move_to(e, goal, flags)
  else
    local dest = self.locomotion:find("ground", e, target, {pos=goal})
    if not dest then return end
    dest.flags = flags
    accepted = self.locomotion:go(e, dest)
  end
  if accepted == false then return end
  s.destination = goal
  return true
end

local function facing(e, target, a)
  local angle = e:angle_to(target)
  return angle and math.abs(angle) <= (a.half_angle or 45)
end

function Driver:impact(e, action, state)
  local a, target, n = action.attack, action.target, action.hits
  if target ~= state.target or not target_rule.hostile(e, target) or not self.A.can_see(e, target)
      or (self.fixed and not self:in_arc(e, target, state.fighter)) then return end
  if not facing(e, target, a) then return end
  local tag = a.tags and a.tags[(n-1)%#a.tags+1] or a.tag
  if self.A.distance(e, target) > a.reach then return end
  if a.kind == "projectile" then
    e:fire(a.decl, tag, target)
  elseif a.kind == "trigger" then
    action.trigger = fire.pull(e, true)
  elseif a.kind == "summon" then
    local helper = e:summon(a.decl, tag, false)
    if helper and not self.sdk.own(e, helper) then
      helper:remove()
      error("Bind a summoned enemy with helper = true")
    end
  elseif a.kind == "shockwave" then
    weapon.radius_damage(e:position(), a.damage, e)
  elseif a.kind == "custom" then
    a.execute(e, target, n, state)
  else
    combat.damage_hit(target, {attacker=e, from=e, amount=a.amount, damage=a.damage,
      impulse=a.impulse, archetype=a.archetype})
  end
end

-- A cue and a timer are mutually exclusive. Advance before the engine call
-- because a hit can synchronously kill the attacker or interrupt this action.
function Driver:advance(e, state, t)
  local s = state.fighter
  local action = s.action
  local a = action.attack
  while s.action == action and action.hits < a.count and t >= action.next_hit do
    action.hits = action.hits + 1
    if a.frames and action.hits < a.count then
      action.next_hit = action.started + (a.frames[action.hits + 1] - 1) / a.fps
    else
      action.next_hit = action.next_hit + a.interval
    end
    self:impact(e, action, state)
  end
  if s.action == action and t >= action.ends then
    if action.trigger then fire.release(e) end
    if moving[a.kind] then self.A.stop(e); s.destination = nil end
    s.action, s.repath = nil, nil
  end
end

function Driver:frame(e, channel, state)
  local action = state.fighter.action
  local t = now_of(self.A)
  if action and action.attack.cue == channel and action.hits == 0 and t <= action.ends
      and self.A.enemy(e) == action.target then
    action.next_hit = t
    self:advance(e, state, t)
  end
end

function Driver:hold(e, state)
  local s, A, home = state.fighter, self.A, snapmap.of(e).home
  if s.home ~= home then s.home, s.yaw = home, e:yaw() end
  if not A.move_done(e) then A.stop(e) end
  local p = A.position(e)
  if p and home and dist3(p, home) > 0.5 then
    e:set_position(physics.vec3(home.x, home.y, home.z))
  end
end

-- A dive clip or an impulse can move the actor past a legal destination.
-- Use the same clearance checks for recovery, including after losing sight.
function Driver:flight_return(e)
  local sm, p = snapmap.of(e), self.A.position(e)
  if sm.behavior ~= "defend" or not sm.home or not p or sm.order then return end
  local d = dist3(p, sm.home)
  if d <= snapmap.DEFEND_RADIUS + 0.01 then return end
  local k = (snapmap.DEFEND_RADIUS - snapmap.ORDER_ARRIVE) / d
  local h = sm.home
  return physics.vec3(h.x+(p.x-h.x)*k, h.y+(p.y-h.y)*k, h.z+(p.z-h.z)*k)
end

function Driver:recover_flight(e, home)
  if e:flight_traversal() then return end
  local goal = locomotion.flight_goal(self.A, e, home, self.cfg.clearance)
  if goal then return self.A.move_to(e, goal, {run=true}) end
  self.A.stop(e)
  return false
end

function Driver:tick(e, dt, state)
  local s, target, A, cfg = state.fighter, state.target, self.A, self.cfg
  local t = now_of(A)
  if not target or (self.fixed and not self:in_arc(e, target, s)) then
    if s.action then self:interrupt(e, state) end
    if s.focus then fire.focus(e, nil); s.focus = nil end
    return
  end
  local distance = A.distance(e, target)
  local can_see = A.can_see(e, target)
  if self.fixed and s.focus ~= target then
    fire.focus(e, target)
    s.focus = target
  end
  if can_see then snapmap.face_body(e, target, cfg.turn_blend or 1, 0) end
  if s.action then
    if not can_see and s.action.trigger then self:interrupt(e, state); return end
    self:advance(e, state, t)
    return
  end
  local current = phase.of(e).index
  local in_range = false
  for _, a in ipairs(self.attacks) do
    if can_see and (not a.phase or current == a.phase) and distance >= a.min_range and distance <= a.range
        and (not a.when or a.when(e, target, state)) then
      in_range = true
      if t >= (s.ready[a] or 0) and facing(e, target, a) then
        if not self.fixed and not self.flies then A.stop(e) end
        s.repath, s.destination = nil, nil
        if moving[a.kind] and not a.root_motion and not self:move(e, target, s, t, a) then return end
        if self.flies and not moving[a.kind] then self:move(e, target, s, t) end
        if a.animation and play_anim(A, e, a.idle or cfg.idle_anim or a.animation,
            (a.idle or cfg.idle_anim) and a.animation, a.blend) == false then
          if moving[a.kind] then A.stop(e) end
          return
        end
        s.action = {attack=a, target=target, hits=0, started=t, ends=t+a.duration,
          next_hit=a.cue and math.huge or t+a.windup}
        s.ready[a] = t + a.duration + a.cooldown
        self:advance(e, state, t)
        return
      end
    end
  end
  if self.flies or not in_range then self:move(e, target, s, t)
  elseif s.destination then A.stop(e); s.destination = nil end
end

function M.ground(spec)
  return {kind="ground", traversals=not (spec and spec.traversals == false), spec=spec or {}, controller=controller}
end

function M.flight(spec)
  return {kind="flight", perch=spec and spec.perch == true, spec=spec or {}, controller=controller}
end

function M.stationary(spec)
  return {kind="stationary", spec=spec or {}, controller=controller}
end

M.turret = M.stationary

function M.boss(spec)
  local base = M.ground(spec)
  base.kind = "boss"
  return base
end

return M
