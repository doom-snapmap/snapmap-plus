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
  if a.contact then assert(moving[a.kind], "A contact window needs a moving attack") end
  if a.hits then
    assert(a.frames and #a.hits == #a.frames, "Give each contact frame one damage row")
  end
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
    if a.kind == "projectile" then
      if a.gravity ~= nil then
        assert(type(a.gravity) == "number" and a.gravity >= 0, "Use a non-negative projectile gravity")
      end
      if a.speed ~= nil then
        assert(type(a.speed) == "number" and a.speed > 0, "Use a positive projectile speed")
      end
      if a.gravity and a.gravity > 0 then
        assert(a.speed and a.speed > 0, "Give a gravity-arcing projectile attack a positive speed")
      end
      if a.arc ~= nil then
        assert(a.arc == "low" or a.arc == "high", "Use projectile arc 'low' or 'high'")
      end
      if a.lead ~= nil then
        assert(type(a.lead) == "number" and a.lead >= 0 and a.lead <= 2, "Use a target lead factor from 0 to 2")
      end
      if a.spread ~= nil then
        assert(type(a.spread) == "number" and a.spread >= 0 and a.spread <= 180, "Use a projectile spread from 0 to 180 degrees")
      end
    end
  elseif a.kind == "bullet" or a.kind == "hitscan" then
    assert(a.tags and #a.tags > 0 or not a.tags and a.tag, "Give each bullet attack a muzzle tag or joint")
    assert(a.decl or a.damage or a.amount or a.archetype,
      "Give each bullet attack a hitscan projectile decl, damage decl, amount, or archetype")
    if a.spread ~= nil then
      assert(type(a.spread) == "number" and a.spread >= 0 and a.spread <= 180, "Use a bullet spread from 0 to 180 degrees")
    end
    if a.pellets ~= nil then
      assert(type(a.pellets) == "number" and a.pellets >= 1 and a.pellets % 1 == 0, "Use a positive whole pellet count")
    end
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
    a.priority = a.priority or (a.kind == "melee" and 1 or 0)
    a.order = #d.attacks + 1
    d.attacks[#d.attacks + 1] = a
    d.max_range = math.max(d.max_range or 0, a.range)
    if a.cue then d.cues[a.cue] = true end
  end
  table.sort(d.attacks, function(a,b)
    if a.priority == b.priority then return a.order < b.order end
    return a.priority > b.priority
  end)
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
  if self.flies then
    placement.flies = true
    if self.cfg.helper then e:flight_enabled(true) end
  end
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
  local action = s.action
  s.action, s.destination, s.repath = nil, nil, nil
  if not removed then
    if action and action.trigger then fire.release(e) end
    if self.cfg.death_anim then e:force_animation(self.cfg.death_anim, 0) end
    if self.flies then
      e:flight_enabled(false)
      e:ragdoll_gravity(self.cfg.fall_gravity or 1)
    end
    if self.cfg.death_damage and not state.detonated then
      weapon.explode(e:position(), self.cfg.death_damage, self.cfg.death_effect, e)
    end
  end
  if self.fixed then fire.clear(e) end
end

-- Minimum 3D separation of the local collision boxes, including height.
-- Ranged attacks and approach distances still use origin distance.
local function separation(A, e, target, fallback)
  local p, q = A.position(e), A.position(target)
  local lo, hi = e:bounds()
  local a, b = target:bounds()
  if not (p and q and lo and hi and a and b) then return fallback end
  local function gap(k)
    local d = q[k]-p[k]
    return math.max(0, d+a[k]-hi[k], lo[k]-d-b[k])
  end
  return math.sqrt(gap("x")^2 + gap("y")^2 + gap("z")^2)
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

--- Solve initial launch velocity vec3 (and flight time in seconds) for a projectile fired from `from`
-- to `to` at scalar `speed` (units/s) under downward acceleration `gravity` (units/s^2).
-- When `high_arc` is true, picks the mortar/lob root; otherwise picks the direct low-arc root.
-- Beyond maximum ballistic envelope, fires at the optimal inclined-plane range angle.
function M.solve_ballistic_arc(from, to, speed, gravity, high_arc)
  assert(from and to and type(speed) == "number" and speed > 0, "solve_ballistic_arc needs from, to, and speed > 0")
  local g = tonumber(gravity) or 0
  local dx, dy, dz = to.x - from.x, to.y - from.y, (to.z or 0) - (from.z or 0)
  if g <= 0 then
    local d = physics.vec3(dx, dy, dz)
    local len = d:length()
    if len <= 1e-6 then return physics.vec3(speed, 0, 0), 0 end
    return d * (speed / len), len / speed
  end
  local h = math.sqrt(dx * dx + dy * dy)
  if h < 1e-3 then
    local v = physics.vec3(0, 0, dz >= 0 and speed or -speed)
    return v, math.abs(dz) / speed
  end
  local v2 = speed * speed
  local disc = v2 * v2 - g * (g * h * h + 2 * dz * v2)
  local tan_theta
  if disc >= 0 then
    local root = math.sqrt(disc)
    tan_theta = (high_arc and (v2 + root) or (v2 - root)) / (g * h)
  else
    -- Target beyond max envelope: optimal max-range elevation onto target slope atan2(dz, h).
    tan_theta = (dz + math.sqrt(h * h + dz * dz)) / h
  end
  local cos_t = 1 / math.sqrt(1 + tan_theta * tan_theta)
  local sin_t = tan_theta * cos_t
  local horiz = speed * cos_t
  return physics.vec3((dx / h) * horiz, (dy / h) * horiz, speed * sin_t), h / math.max(1e-3, horiz)
end

local function perturb_dir(dir, spread_deg)
  if not spread_deg or spread_deg <= 0 then return dir end
  local up = math.abs(dir.z) > 0.999 and physics.vec3(1, 0, 0) or physics.vec3(0, 0, 1)
  local left = up:cross(dir):normalized()
  local orth = dir:cross(left):normalized()
  local cos_max = math.cos(math.rad(spread_deg))
  local cos_t = 1 - math.random() * (1 - cos_max)
  local sin_t = math.sqrt(math.max(0, 1 - cos_t * cos_t))
  local phi = 2 * math.pi * math.random()
  return (dir * cos_t + (left * math.cos(phi) + orth * math.sin(phi)) * sin_t):normalized()
end

local function fire_lua_bullets(A, e, target, tag, a, n)
  local from = tag and e:tag(tag) or nil
  if not from then
    local p = A.position(e)
    if not p then return end
    from = center(e, p)
  end
  local q = A.position(target)
  if not q then return end
  local aim = center(target, q)
  local dir = (aim - physics.vec3(from.x, from.y, from.z))
  if dir:length() <= 1e-6 then return end
  dir = dir:normalized()
  local hit_row = a.hits and a.hits[n] or a
  local range = math.max(1, a.reach or a.range or 4096)
  local spread = a.spread or 0
  local pellets = a.pellets or 1
  if a.sound then e:play_sound(a.sound, "weapon") end
  if hit_row.damage and not hit_row.amount and not a.archetype then
    render.hitscan(e, from, dir, hit_row.damage, {
      range = range,
      spread = spread,
      count = pellets,
      tracer_decl = a.tracer,
      decal = a.decal,
    })
    return
  end
  local up = math.abs(dir.z) > 0.999 and physics.vec3(1, 0, 0) or physics.vec3(0, 0, 1)
  local left = up:cross(dir):normalized()
  local orth = dir:cross(left):normalized()
  local cos_max = math.cos(math.rad(spread))
  for k = 1, pellets do
    local ray = dir
    if spread > 0 then
      local u1 = pellets > 1 and ((k - 1 + math.random()) / pellets) or math.random()
      local u2 = math.random()
      local cos_t = 1 - u1 * (1 - cos_max)
      local sin_t = math.sqrt(math.max(0, 1 - cos_t * cos_t))
      local phi = 2 * math.pi * u2
      ray = (dir * cos_t + (left * math.cos(phi) + orth * math.sin(phi)) * sin_t):normalized()
    end
    local finish = physics.vec3(from.x, from.y, from.z) + ray * range
    local tr = physics.trace(from, finish, { ignore = e })
    local end_pt = (tr and tr.point) or finish
    if a.tracer then
      render.draw_beam(from, end_pt, a.tracer)
    end
    if tr and tr.entity and tr.entity:alive() then
      combat.damage_hit(tr.entity, {
        attacker = e,
        from = from,
        point = tr.point,
        dir = ray,
        amount = hit_row.amount,
        damage = hit_row.damage,
        archetype = a.archetype or "rifle",
        impulse = a.impulse,
        gore = a.gore,
      })
    end
  end
end

function Driver:impact(e, action, state)
  local a, target, n = action.attack, action.target, action.hits
  if target ~= state.target or not target_rule.hostile(e, target) or not self.A.can_see(e, target)
      or (self.fixed and not self:in_arc(e, target, state.fighter)) then return end
  if not facing(e, target, a) then return end
  local tag = a.tags and a.tags[(n-1)%#a.tags+1] or a.tag
  local distance = self.A.distance(e, target)
  if a.hull then distance = separation(self.A, e, target, distance) end
  if distance > a.reach then return end
  if a.kind == "projectile" then
    if a.gravity and a.gravity > 0 and a.speed and a.speed > 0 then
      local from = tag and e.tag and e:tag(tag) or nil
      if not from then
        local p = self.A.position(e)
        if not p then return end
        from = center(e, p)
      end
      local q = self.A.position(target)
      if not q then return end
      local aim = center(target, q)
      local high = a.arc == "high"
      local vel, tof = M.solve_ballistic_arc(from, aim, a.speed, a.gravity, high)
      if a.lead and a.lead > 0 and target.velocity then
        local tv = target:velocity()
        if tv then
          aim = physics.vec3(aim.x + tv.x * tof * a.lead, aim.y + tv.y * tof * a.lead, aim.z)
          vel = M.solve_ballistic_arc(from, aim, a.speed, a.gravity, high)
        end
      end
      if a.spread and a.spread > 0 then
        vel = perturb_dir(vel:normalized(), a.spread) * a.speed
      end
      local proj = e.launch and e:launch(a.decl, tag, vel) or e:fire(a.decl, tag, target, a.spread)
      if proj and proj.set_gravity then proj:set_gravity(a.gravity) end
    else
      e:fire(a.decl, tag, target, a.spread)
    end
  elseif a.kind == "bullet" or a.kind == "hitscan" then
    if a.decl then
      e:fire(a.decl, tag, target, a.spread)
    else
      fire_lua_bullets(self.A, e, target, tag, a, n)
    end
  elseif a.kind == "trigger" then
    action.trigger = fire.pull(e, true)
  elseif a.kind == "summon" then
    local helper = e:summon(a.decl, tag, false)
    if helper and not self.sdk.own(e, helper, target) then
      helper:remove()
      error("Bind a summoned enemy with helper = true")
    end
  elseif a.kind == "shockwave" then
    weapon.radius_damage(e:position(), a.damage, e)
  elseif a.kind == "custom" then
    a.execute(e, target, n, state)
  else
    local hit = a.hits and a.hits[n] or a
    combat.damage_hit(target, {attacker=e, from=e, amount=hit.amount, damage=hit.damage,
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
    -- A charge can reach its intended victim after the opening frame.
    -- Keep a single pending hit until contact or the end of this action.
    if a.contact and self.A.distance(e, action.target) > a.reach then break end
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
  -- Static movement owns translation. Replaying the spawn coordinates
  -- fights floor settlement and legitimate map teleports.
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
  if can_see then snapmap.face_body(e, target, cfg.turn_blend or 1, self.fixed and 1 or 0) end
  if s.action then
    if not can_see and s.action.trigger then self:interrupt(e, state); return end
    self:advance(e, state, t)
    return
  end
  local current = phase.of(e).index
  local in_range = false
  local gap, chosen
  for _, a in ipairs(self.attacks) do
    if chosen and a.priority < chosen.priority then break end
    if a.hull and not gap then gap = separation(A, e, target, distance) end
    local range = a.hull and gap or distance
    if can_see and (not a.phase or current == a.phase) and range >= a.min_range and range <= a.range
        and (not a.when or a.when(e, target, state)) then
      in_range = true
      if t >= (s.ready[a] or 0) and facing(e, target, a) then
        -- Preserve list order by default. Cyclic sets prefer an unused
        -- variant, then the one played least recently at the same priority.
        if not chosen or not s.ready[a] or s.ready[a]-a.cooldown-a.duration <
            s.ready[chosen]-chosen.cooldown-chosen.duration then chosen = a end
        if not cfg.rotate_attacks or not s.ready[chosen] then break end
      end
    end
  end
  if chosen then
    local a = chosen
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
    if a.start then a.start(e, target, state) end
    if not s.action then return end
    self:advance(e, state, t)
    return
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
