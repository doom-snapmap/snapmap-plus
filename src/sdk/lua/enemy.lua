-- One binding per definition, one control record per actor generation.

local S = {}
local snapmap = require("enemy_snapmap")
local status = require("enemy_status")
S.phase = require("enemy_phase")

-- Entity handles are interned per generation. Keep children reachable until
-- teardown even if a parent has already disappeared from the world.
local children = setmetatable({}, { __mode = "k" })
local parent = setmetatable({}, { __mode = "k" })
local retired = setmetatable({}, { __mode = "k" })
local actors = setmetatable({}, { __mode = "k" })
local hosts = setmetatable({}, { __mode = "k" })

local function helper_id(h)
  if not h or not h.spawn_id or h:is_player() then return nil end
  local id, mine = h:spawn_id()
  if mine and not retired[h] then return id end
end

--- Register one mod-owned helper. A helper may itself own children.
function S.own(owner, helper, target)
  local id = helper_id(helper)
  if not id or hosts[helper] or not helper_id(owner) or (parent[helper] and parent[helper] ~= owner) then return false end
  local ancestor = owner
  while ancestor do
    if ancestor == helper then return false end
    ancestor = parent[ancestor]
  end
  children[owner] = children[owner] or {}
  children[owner][helper], parent[helper] = id, owner
  if target then snapmap.inherit_target(helper, target) end
  return true
end

function S.disown(owner, helper)
  if not owner or parent[helper] ~= owner then return false end
  children[owner][helper], parent[helper] = nil, nil
  return true
end

local function collect(owner, ids)
  for h, id in pairs(children[owner] or {}) do
    if helper_id(h) == id then ids[#ids + 1] = id end
    collect(h, ids)
  end
end

function S.helper_ids(owner)
  local ids = {}
  collect(owner, ids)
  table.sort(ids)
  return ids
end

local function retire(owner)
  local list = children[owner]
  children[owner], retired[owner] = nil, true
  if parent[owner] then S.disown(parent[owner], owner) end
  if not list then return end
  for h, id in pairs(list) do
    parent[h] = nil
    local live = helper_id(h) == id
    retire(h)
    -- An active sync owns its participants until the native finish action.
    if live then
      if S.phase.busy(h) then
        -- Defer until a subsequent engine tick, including camera release.
        if on.tick then
          local key = "enemy.retire." .. tostring(id)
          on.tick(key, function()
            if h:spawn_id() == id and S.phase.busy(h) then return end
            on.unhook("tick", key)
            if h:spawn_id() == id then h:remove() end
          end)
        end
      else h:remove() end
    end
  end
end

-- Native damage and hit events carry the decl name in damage. Keep that
-- field for existing brains and expose the same name for combat.damage_hit.
local function hit_record(hit)
  if hit and hit.damage_decl == nil then hit.damage_decl = hit.damage end
  return hit
end

-- the animation-layer ae_notify rows a brain hears
S.FRAME_EVENTS = { "fsm_interrupt_window", "blackboard", "blackboard_remove", "end_spline", "laser_state",
                   "pull_trigger", "equip", "laser_autostop", "eternal" }

local Class = {}
Class.__index = Class

function S.class(spec)
  return setmetatable({spec = spec or {}}, Class)
end

-- Keep settings on the class until bind time. A derived class can replace an
-- attack list or a distance without sharing timers with any of its siblings.
local function parent(kind, spec)
  local arch = require("enemy_archetype")[kind]()
  return S.class({archetype = arch, attacks = {}}):extend(spec or {})
end

function S.ground_class(spec) return parent("ground", spec) end
function S.flight_class(spec) return parent("flight", spec) end
function S.stationary_class(spec) return parent("stationary", spec) end
S.turret_class = S.stationary_class
function S.boss_class(spec) return parent("boss", spec) end

function Class:extend(extra)
  local spec = {}
  for k, v in pairs(self.spec) do spec[k] = v end
  for k, v in pairs(extra) do spec[k] = v end
  if self.spec.frame_events and extra.frame_events then
    spec.frame_events = {}
    for _, list in ipairs({self.spec.frame_events, extra.frame_events}) do
      for _, name in ipairs(list) do table.insert(spec.frame_events, name) end
    end
  end
  return S.class(spec)
end

function Class:bind(def)
  S.bind(def, self.spec)
  return self
end

local function generation(e)
  if e.spawn_id then return e:spawn_id() end
end

-- Use the generation record because a map actor can select the same behavior
-- under a different definition. Only opted-in receivers affect the verdict.
local guarding = false
local function guard(e, hit)
  local r = actors[e]
  if r and r.driver and r.driver.shield and S.state(e) then
    return r.driver:guard(e, hit, r.state)
  end
end

function S.state(e)
  local r = actors[e]
  if r and not r.dead and r.id == generation(e) then return r.state end
end

function Class:state(e) return S.state(e) end

-- Native hit and projectile calls already include this factor. Use this for
-- computations outside those calls, such as predicting the size of a hit.
function S.scale_damage(e, amount)
  return amount * snapmap.of(e).damage_scale
end

local function reason(A, e)
  local ok, hidden = pcall(function() return e:run_event("isHidden") end)
  if ok and (hidden == true or hidden == 1) then return "hidden" end
  if snapmap.teleporting(e) then return "teleport" end
  if e.native_follow_path and e:native_follow_path() then return "path" end
  return status.interrupt_reason(A, e)
end

function S.suspended(e)
  local r = actors[e]
  return not r or r.dead or r.id ~= generation(e) or not e:alive() or r.reason
      or r.state.released or reason(r.adapter, e)
end

local function channels(extra)
  local names = {}
  for _, list in ipairs({S.FRAME_EVENTS, extra or {}}) do
    for _, name in ipairs(list) do names[name] = true end
  end
  return names
end

-- Client hooks use ordinary presentation listeners. on.enemy would request
-- script control of a body that belongs to the server.
local function presentation(def, spec)
  local client = spec.client
  if not client then return end
  if client.bind then client.bind(def) end
  for _, name in ipairs({"spawn","think","damage","hit","pain","death","remove","projectile"}) do
    if client[name] then on[name](def, client[name]) end
  end
  if client.frame then
    for name in pairs(channels(client.frame_events or spec.frame_events)) do
      on.frame_event(def, name, function(e, args) client.frame(e, name, args) end)
    end
  end
end

-- Supplement the host's existing binding (for example a generated wound
-- table). Ordinary on.spawn only matches the named entityDef, whereas the
-- host also receives map actors that select its unique behavior.
local spawn_listeners = {}
function S.on_spawn(def, fn)
  if net and net.is_client and net.is_client() then return end
  local list = spawn_listeners[def] or {}
  list[#list + 1] = fn
  spawn_listeners[def] = list
end

function S.bind(def, spec)
  spec = spec or {}
  if net and net.is_client and net.is_client() then
    presentation(def, spec)
    return spec
  end
  local A = snapmap.install(spec.adapter)
  local arch, loco, fire = spec.archetype, spec.locomotion, spec.weapon
  local driver = arch and arch.controller and arch:controller(A, spec, S)
  if driver then
    arch = driver.presence
    loco = loco or driver.locomotion
    if fire == nil then fire = not driver.fixed end
    if driver.shield and not guarding then
      on.before_damage("enemy.shield", guard)
      guarding = true
    end
  end
  if fire == true then fire = require("enemy_weapon") end
  if spec.bind then spec.bind(def) end
  local hooks = on.enemy(def)
  local function spawn(e)
    local old = actors[e]
    if old then
      retire(e)
      snapmap.forget(e)
      status.clear(e)
    end
    hosts[e], retired[e] = not spec.helper, nil
    local state = {}
    actors[e] = {id = generation(e), state = state, adapter = A, driver = driver}
    S.phase.begin(e, driver and driver.cfg.phases or spec.phases)
    snapmap.spawned(e)
    if driver then
      driver:spawn(e, state)
      if driver.fixed then
        local ready
        if A.reclaim then ready = A.reclaim(e)
        elseif e.reclaim then ready = snapmap.reclaim(e) end
        if ready ~= nil then state.released = (ready == false) end
      end
    end
    if spec.init then spec.init(e, state) end
    if arch and arch.spawn then arch:spawn(e) end
    local list = spawn_listeners[def]
    if list then for _, fn in ipairs(list) do fn(e, state) end end
    if spec.spawn then spec.spawn(e, state) end
  end
  hooks.spawn(def, spawn)

  local function transition(e, r, why)
    local prev = r.reason
    if prev == why then return end
    if prev == "path" then snapmap.finish_native_path(e) end
    if prev == "defend" and not why and A.focus then A.focus(e, r.state.target) end
    r.reason = why
    if why then
      if why == "path" then r.state.released, r.state.claiming = true, nil end
      if fire and fire.suspend then fire.suspend(e) end
      if loco and loco.suspend then loco:suspend(e, why) end
      if driver then driver:interrupt(e, r.state, why) end
      if spec.suspend then spec.suspend(e, why, r.state) end
    elseif spec.resume then
      spec.resume(e, prev, r.state)
    end
  end

  hooks.think(def, function(e, dt)
    local r = actors[e]
    if not r or r.dead or r.id ~= generation(e) or not e:alive() then return end
    local state = r.state
    if S.phase.update(e) and spec.on_phase then spec.on_phase(e, S.phase.of(e).index, state) end
    status.update(A, e)
    local why = reason(A, e)
    if why == "teleport" and driver and driver.fixed and state.released ~= false then
      local ready
      if A.reclaim then ready = A.reclaim(e)
      elseif e.reclaim then ready = snapmap.reclaim(e) end
      if ready ~= nil then state.released = (ready == false) end
    end
    if why then transition(e, r, why); return end
    if r.reason and r.reason ~= "order" and r.reason ~= "defend" then transition(e, r, nil) end
    local search = spec.native_search
    if type(search) == "function" then search = search(e, state) end
    if search == nil then search = not spec.think end
    local air_home = driver and driver.flies and driver:flight_return(e)
    if driver and (driver.fixed or air_home) then search = false end
    local observer = driver and driver.observer or A
    local target, goal = snapmap.control(observer, e, state, search, spec.leave_combat, spec.manual_orders == "raw")
    if state.changed_target and loco and loco.target_changed then loco:target_changed(e) end
    state.target = target
    if air_home and not goal and not state.released and driver:flight_return(e) then
      local start = r.reason ~= "defend"
      transition(e, r, "defend")
      if start or not r.home_move or A.move_done(e) then
        r.home_move = driver:recover_flight(e, air_home)
      end
      return
    end
    local home = not goal and not state.released and not state.claiming
        and not (driver and driver.fixed) and snapmap.return_home(e)
    if home then
      local start = r.reason ~= "defend"
      transition(e, r, "defend")
      if start then
        e:stop()
        if A.focus then A.focus(e, nil) end
        r.turn_time, r.home_move = 0, nil
      end
      -- Some bodies lack a zero-travel turn. Let the native clip turn first,
      -- then steer at a bounded rate if the actor still faces away from home.
      local angle = e.angle_to and e:angle_to(home) or 0
      if math.abs(angle) > 35 then
        local step = math.min(dt, 0.05)
        r.turn_time = r.turn_time + step
        if r.turn_time <= 0.4 then
          e:face(home, { travel = 16 })
        else
          local yaw = e:yaw()
          local limit = step * 240
          if yaw then e:set_yaw(yaw + math.max(-limit, math.min(limit, angle))) end
        end
      elseif not r.home_move or e:move_done() then
        A.move_to(e, home)
        r.home_move = true
      end
      return
    end
    if goal and not spec.manual_orders and not (driver and driver.fixed) then
      transition(e, r, "order")
      if not state.claiming then A.move_to(e, goal) end
      return
    end
    transition(e, r, nil)
    if driver and (state.changed_target or (state.released and state.fighter.action)) then
      driver:interrupt(e, state)
    end
    if driver and driver.fixed and not state.released then driver:hold(e, state) end
    if arch and arch.tick then
      arch:tick(e, target)
      if arch.is_active and not arch:is_active(e) then
        if driver then driver:interrupt(e, state) end
        return
      end
    end
    if not state.released then
      if loco then loco:tick(e, dt) end
      if fire then fire.tick(e, dt) end
      if driver then driver:tick(e, dt, state) end
    end
    if spec.think then spec.think(e, dt, state)
    elseif target and spec.combat_think then spec.combat_think(e, dt, target, state)
    elseif not target and not state.claiming and spec.idle_think then spec.idle_think(e, dt, state) end
  end)

  hooks.damage(def, function(e, hit)
    local state = S.state(e)
    if state then status.tendril(A, e, hit_record(hit)) end
    if spec.damage then return spec.damage(e, hit_record(hit), state) end
  end)
  if spec.hit then
    hooks.hit(def, function(e, victim, hit) return spec.hit(e, victim, hit_record(hit), S.state(e)) end)
  end
  hooks.pain(def, function(e, reaction, damage, attacker)
    local r = actors[e]
    if not r or not S.state(e) then return end
    if status.on_pain(e, reaction) then transition(e, r, reason(A, e) or "pain") end
    if spec.pain then spec.pain(e, reaction, damage, attacker, r.state) end
  end)
  if spec.projectile then
    hooks.projectile(def, function(e, p, decl, origin, dir)
      if not S.suspended(e) then spec.projectile(e, p, decl, origin, dir, S.state(e)) end
    end)
  end
  if spec.frame or (driver and next(driver.cues)) then
    local frame_channels = channels(spec.frame_events)
    if driver then for name in pairs(driver.cues) do frame_channels[name] = true end end
    for name in pairs(frame_channels) do
      hooks.frame_event(def, name, function(e, args)
        if S.suspended(e) then return end
        local state = S.state(e)
        if driver then driver:frame(e, name, state) end
        if spec.frame then spec.frame(e, name, args, state) end
      end)
    end
  end

  local function finish(e, removed, hit)
    local r = actors[e]
    if not r or (generation(e) and generation(e) ~= r.id) then return end
    local state = r.state
    if not r.dead then
      r.dead = true
      if driver then driver:finish(e, removed, state) end
      retire(e)
      S.phase.cancel(e)
      if arch and arch.remove then arch:remove(e) end
      if loco and loco.forget then loco:forget(e) end
      if fire and fire.clear then fire.clear(e) end
      S.phase.clear(e)
      status.clear(e)
      snapmap.forget(e)
      r.state = nil
      if not removed and spec.death then spec.death(e, hit_record(hit), state) end
    end
    if removed then
      actors[e], hosts[e] = nil, nil
      if spec.remove then spec.remove(e, state) end
    end
  end
  hooks.death(def, function(e, hit) finish(e, false, hit) end)
  hooks.remove(def, function(e) finish(e, true) end)
  return spec
end

return S
