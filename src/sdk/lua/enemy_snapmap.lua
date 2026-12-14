-- enemy_snapmap.lua: SnapMap's rules for a demon its own brain drives (the Enemy SDK's generic tier). The engine
-- applies the encounter's modifiers, team and teleport-in whatever drives the demon; this module supplies what the
-- stock AI's state machine does itself: Spawn Behavior, Follow orders and the choice of an enemy.
--
-- Spawn Behavior (DOOM 2016 0x140737180): default, ambush (768-unit perception radius) and hunt act through the
-- engine's perception; defend also holds a position within 512 units of the placement (ROLE_DEFEND), done here.
-- The Enemy SDK leaves path-point orders to SnapMap's own state. Other Follow orders redirect the brain's movement
-- requests because an animation requested during a move the brain did not start cancels that move. Team and
-- position are read from the engine every think; a jump no walk covers ends the order and the current move.
-- The encounter index follows entity lifetimes. Orders and targets use the demon's current state.

local target = require("enemy_target")

local P = {}

P.DEFEND_RADIUS = 512
P.ORDER_ARRIVE = 64     -- a path or position order is done this close to its goal
P.JUMP = 256            -- a move past this in one think is the engine's (a teleport): no demon walks it

local records = setmetatable({}, { __mode = "k" })

function P.face_body(e, target, fraction, min_angle)
  return e:face_body(target, fraction, min_angle)
end

--- Request the body and wait until DOOM has finished leaving its native behavior.
function P.reclaim(e)
  return e:reclaim(true)
end

function P.pursue(e, target, radius, flags, stop)
  flags = flags or {}
  return e:pursue(target, { radius = radius, run = flags.run, strafe = flags.strafe,
    aim_while_moving = flags.aim_while_moving, stop_at_target = stop })
end

function P.finish_native_path(e)
  local s = records[e]
  if s then
    -- The path replaced the previous order and may have crossed the room between script updates.
    s.last = nil
    s.order = nil
  end
end

-- Optional reflected placement fields vary by class. get raises for a missing path.
local function field(e, path)
  local ok, v = pcall(function() return e:get(path) end)
  if ok then return v end
  return nil
end

local function word(v, prefix)
  if type(v) ~= "string" then return nil end
  return (v:gsub("^" .. prefix, "")):lower()
end

local function flat(p)
  return physics.vec3(p.x, p.y, 0)
end

local function dist2d(a, b)
  return flat(a):distance(flat(b))
end

local function reached(pos, goal, flies)
  local d = flies and physics.vec3(pos.x, pos.y, pos.z):distance(goal) or dist2d(pos, goal)
  return d <= P.ORDER_ARRIVE
end

local CLASS = "idPlaceableSnapAIEncounter"
local encounters, by_demon = {}, {}
local seeded, pending = false, false

-- Keep the same record when the engine links the encounter after brain.spawn.
local function apply(s, p)
  s.placeable = p
  s.behavior = p and word(field(p, "spawnBehavior"), "SNAP_AI_SPAWN_BEHAVIOR_") or "default"
  s.health_mod = p and field(p, "encounterMods.healthMod") or 1
  s.damage_mod = p and field(p, "encounterMods.damageMod") or 1
  s.stagger = p and field(p, "staggerEnabled")
  s.stagger_at = p and field(p, "staggerPercentageOverride")
  s.glory_kill_only = p and field(p, "onlyDieFromGK") == true
  s.teleport = p and field(p, "teleportSpawn") == true
end

local function unlink(p)
  local old = encounters[p]
  if old and by_demon[old] == p then
    by_demon[old] = nil
    if records[old] then apply(records[old], nil) end
  end
  encounters[p] = nil
end

local function link(p)
  local e = field(p, "entity")
  if encounters[p] ~= e then unlink(p) end
  encounters[p] = e or false
  if e then
    by_demon[e] = p
    if records[e] then apply(records[e], p) end
  end
end

local function refresh()
  for p in pairs(encounters) do link(p) end
end

function P.forget(e)
  if encounters[e] ~= nil then unlink(e) end
  local p = by_demon[e]
  if p then encounters[p] = false end
  by_demon[e], records[e] = nil, nil
end

-- A class-filtered replay includes encounters already in the map. Coalesce
-- spawns within one engine call to read links made after the spawn callbacks.
function P.spawned(e)
  if by_demon[e] or pending or not next(encounters) then return end
  pending = true
  after(0, function()
    pending = false
    refresh()
  end)
end

on.entity_created("enemy_snapmap.placed", link, { class = CLASS })
on.entity_removed("enemy_snapmap.removed", P.forget)
on.signal("ai_spawned", function(source)
  if encounters[source] ~= nil then link(source) else refresh() end
end)
on.wire("enemy_snapmap.spawned", refresh, { def = "snapmaps/listener/encounter/ai_spawned" })

--- The placed object that spawned demon e, or nil for a script or Spawn Encounter.
function P.placeable(e)
  -- A brain can run before the first entity_created replay.
  if not seeded then
    seeded = true
    for _, p in ipairs(entity.all(CLASS)) do link(p) end
  end
  return by_demon[e]
end

function P.of(e)
  local s = records[e]
  if s then return s end
  s = { home = e:position(), flies = field(e, "aiConstants.movement.defaultMovementMode") == "AIMOVEMODE_AIR" }
  local p = P.placeable(e)
  apply(s, p)
  records[e] = s
  if not p then P.spawned(e) end
  return s
end

--- Give demon e 2016's enemy when it holds none in 2016's combat band, or switch focus when another confirmed
-- hostile has higher hostility, or equal hostility and is either clearly closer (> 128 units) or confirmed while
-- the held target is out of sight.
function P.acquire(A, e)
  local t = A.enemy(e)
  if t then
    -- Evaluate the held target and confirmed challengers from one senses snapshot.
    local cur, confirmed = nil, {}
    for _, r in ipairs(target.relations(A, e, { minEmotion = target.COMBAT.minEmotion,
                                                maxEmotion = target.COMBAT.maxEmotion })) do
      if r.entity == t then cur = r end
      if r.awareness >= target.AWARE.confirmed then confirmed[#confirmed + 1] = r end
    end
    if cur then
      local pick = target.pick(confirmed)
      if pick and pick ~= t then
        for _, best in ipairs(confirmed) do
          if best.entity == pick and (best.emotion < cur.emotion
              or (best.emotion == cur.emotion
                  and (cur.awareness < target.AWARE.confirmed
                       or (target.measurable(cur.distance) and best.distance + 128 < cur.distance)))) then
            A.set_enemy(e, pick)
            return pick
          end
        end
      end
      return t
    end
  end
  local _, pick = target.available(A, e, target.FIND)
  if pick ~= nil and pick ~= t then A.set_enemy(e, pick) end
  return pick
end

--- pos, pulled back to within `radius` of `home` on the ground plane.
function P.clamp(pos, home, radius)
  local d = dist2d(pos, home)
  if d <= radius then return pos end
  return physics.vec3(home.x, home.y, pos.z) + (flat(pos) - flat(home)) * (radius / d)
end

--- The goal of demon e's Follow order now (a position), or nil when none holds. An order whose target is gone
-- ends here.
function P.order_goal(A, e)
  local s = P.of(e)
  local o = s.order
  if not o then return nil end
  if o.kind == "position" then return o.pos end
  if o.target == nil or not A.alive(o.target) and o.kind == "entity" then s.order = nil return nil end
  local pos = A.position(o.target)
  if pos == nil then s.order = nil return nil end
  return pos
end

--- Track a demon's defend position even while native AI owns its movement and orders.
function P.observe_position(e, pos)
  local s = P.of(e)
  local jumped = s.last and pos and dist2d(pos, s.last) > P.JUMP
  s.last = pos
  if jumped then
    s.order = nil
    s.home = pos
  end
  return s, jumped
end

--- Process orders, notice teleports and choose a target while the scripted brain owns the demon.
function P.think(A, e)
  local pos = A.position(e)
  local s, jumped = P.observe_position(e, pos)
  if jumped and A.stop then A.stop(e) end
  local _, o = e:snapmap_order()
  if o then s.order = o end
  local goal = P.order_goal(A, e)
  if goal and pos and s.order.kind ~= "entity" and reached(pos, goal, s.flies) then s.order = nil end
  return P.acquire(A, e)
end

--- Make the adapter honour SnapMap: a Follow order's goal takes every move the brain asks for, a defending demon's
-- moves stay within its radius, and the FSM reads the role the engine gave the demon. Once per adapter.
function P.install(A)
  if A.snapmap_installed then return A end
  A.snapmap_installed = true
  local move_to, move_to_entity = A.move_to, A.move_to_entity
  A.move_to = function(e, pos, flags)
    local s = P.of(e)
    local goal = P.order_goal(A, e)
    if goal then pos = goal
    elseif s.behavior == "defend" and s.home and pos then pos = P.clamp(pos, s.home, P.DEFEND_RADIUS) end
    return move_to(e, pos, flags)
  end
  A.move_to_entity = function(e, t, radius, flags, arrival)
    local s = P.of(e)
    local goal = P.order_goal(A, e)
    if goal then return move_to(e, goal, flags) end
    if s.behavior == "defend" and s.home then
      local tp = A.position(t)
      if tp then
        local c = P.clamp(tp, s.home, P.DEFEND_RADIUS)
        if c ~= tp then return move_to(e, c, flags) end
      end
    end
    return move_to_entity(e, t, radius, flags, arrival)
  end
  A.encounter_role = function(e)
    if e == nil then return "ROLE_NONE" end
    local role = field(e, "aiEditable.spawnSettings.initialRole")
    if type(role) == "string" then return role end
    return P.of(e).behavior == "defend" and "ROLE_DEFEND" or "ROLE_NONE"
  end
  return A
end

return P
