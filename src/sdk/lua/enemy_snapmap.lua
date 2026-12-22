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
local selected = setmetatable({}, { __mode = "k" })
local inherited = setmetatable({}, { __mode = "k" })

-- Summon may return before the child's spawn callback. Keep the first
-- pursuit separate from placement and relinquish it once senses catch up.
function P.inherit_target(e, foe)
  if not target.hostile(e, foe) then return end
  inherited[e] = foe
  e:set_enemy(foe)
end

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
local NODE = "idSnapMapGameEntity_Encounter"
local encounters, by_demon, nodes = {}, {}, {}
local sources = setmetatable({}, { __mode = "k" })

function P.teleporting(e)
  return field(e, "aiVolatile.isTeleportingIn") == 1
end
local seeded, pending = false, false

-- A placement describes the initial settings. The conductor can write both
-- fields again without changing the placement (and nodes have none).
local function live(s, e)
  if e.stagger_policy then
    local at, enabled = e:stagger_policy()
    if at ~= nil then s.stagger_at = at end
    if enabled ~= nil then s.stagger = enabled end
  end
  if e.max_health then s.max_health = e:max_health() end
  local source = s.placeable or sources[e]
  if source then
    local prefix = s.placeable and "encounterMods." or "encounterAIModifiers."
    s.health_mod = field(source, prefix .. "healthMod") or s.health_mod
    s.damage_mod = field(source, prefix .. "damageMod") or s.damage_mod
    s.behavior = word(field(source, "spawnBehavior"), "SNAP_AI_SPAWN_BEHAVIOR_") or s.behavior
    s.glory_kill_only = field(source, "onlyDieFromGK") == true
  end
  local scale, global, forced
  if e.combat_mods then scale, global, forced = e:combat_mods() end
  if forced ~= nil then s.glory_kill_only = forced end
  s.damage_mod = global or s.damage_mod
  s.damage_scale = scale or s.damage_mod
  if not source and field(e, "aiEditable.spawnSettings.initialRole") == "ROLE_DEFEND" then
    s.behavior = "defend"
  end
  return s
end

-- Keep the same record when the engine links the encounter after brain.spawn.
local function apply(s, p)
  s.placeable = p
  s.props = p and p.sh_props and p:sh_props() or {}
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
    if records[old] then apply(records[old], nil); live(records[old], old) end
  end
  encounters[p] = nil
end

local function link(p)
  local e = field(p, "entity")
  if encounters[p] == (e or false) then return end
  if encounters[p] ~= e then unlink(p) end
  encounters[p] = e or false
  if e then
    by_demon[e] = p
    if records[e] then apply(records[e], p); live(records[e], e) end
  end
end

-- Logic nodes own a list of managed pointers. A later wave may replace the
-- list while actors from an earlier wave are still in the world.
local function link_node(node)
  nodes[node] = true
  for _, e in pairs(field(node, "spawnedAI") or {}) do
    sources[e] = node
    if records[e] then live(records[e], e) end
  end
end

local function refresh()
  for node in pairs(nodes) do link_node(node) end
  for p in pairs(encounters) do link(p) end
end

function P.forget(e)
  selected[e], inherited[e] = nil, nil
  if encounters[e] ~= nil then unlink(e) end
  if nodes[e] then
    nodes[e] = nil
    for actor, node in pairs(sources) do if node == e then sources[actor] = nil end end
  end
  sources[e] = nil
  local p = by_demon[e]
  if p then encounters[p] = false end
  by_demon[e], records[e] = nil, nil
end

-- A class-filtered replay includes encounters already in the map. Coalesce
-- spawns within one engine call to read links made after the spawn callbacks.
function P.spawned(e)
  if records[e] then live(records[e], e) end
  if by_demon[e] or pending or (not next(encounters) and not next(nodes)) then return end
  pending = true
  after(0, function()
    pending = false
    refresh()
  end)
end

if not (net and net.is_client and net.is_client()) then
  on.entity_created("enemy_snapmap.encounter", link_node, { class = NODE })
  on.entity_created("enemy_snapmap.placed", link, { class = CLASS })
  on.entity_removed("enemy_snapmap.removed", P.forget)
  on.signal("ai_spawned", function(source)
    if encounters[source] ~= nil then link(source) else refresh() end
  end)
  on.wire("enemy_snapmap.spawned", refresh, { def = "snapmaps/listener/encounter/ai_spawned" })
end

--- The placed object that spawned demon e, or nil for a script or Spawn Encounter.
function P.placeable(e)
  -- A brain can run before the first entity_created replay.
  if not seeded then
    seeded = true
    for _, p in ipairs(entity.all(CLASS)) do link(p) end
    for _, node in ipairs(entity.all(NODE)) do link_node(node) end
  end
  return by_demon[e]
end

function P.of(e)
  local s = records[e]
  if s then return live(s, e) end
  s = { home = e:position(), flies = field(e, "aiConstants.movement.defaultMovementMode") == "AIMOVEMODE_AIR" }
  local p = P.placeable(e)
  apply(s, p)
  records[e] = s
  if not p then P.spawned(e) end
  return live(s, e)
end

--- Ready-to-use adapter for brains that use the Entity methods directly.
function P.default_adapter()
  return P.install({
    alive = function(e) return e ~= nil and e:alive() end,
    position = function(e) return e:position() end,
    distance = function(e, t) return e:distance(t) or math.huge end,
    can_see = function(e, t) return e:can_see(t) == true end,
    enemy = function(e) return e:enemy() end,
    set_enemy = function(e, t) return e:set_enemy(t) end,
    stop = function(e) return e:stop() end,
    move_to = function(e, pos, flags) return e:move_to(pos, 0, flags) end,
    move_to_entity = function(e, t, radius, flags) return e:move_to_entity(t, radius, flags) end,
    move_done = function(e) return e:move_done() end,
    now = function() return now() end,
  })
end

local default
local function adapter(A, e)
  if e == nil then e, A = A, nil end
  if A then return A, e end
  default = default or P.default_adapter()
  return default, e
end

--- Give demon e 2016's enemy when it holds none in 2016's combat band, or switch focus when another confirmed
-- hostile has higher hostility, or equal hostility and is either clearly closer (> 128 units) or confirmed while
-- the held target is out of sight.
function P.acquire(A, e)
  A, e = adapter(A, e)
  local t = A.enemy(e)
  local old = selected[e] or t
  -- enemy() can already be nil for noTarget or a removed handle. Keep the
  -- last selection until its pursuit and native focus have been retired.
  local list = target.relations(A, e, target.FIND)
  local seed = inherited[e]
  if seed then
    if #list > 0 or not target.hostile(e, seed) then
      inherited[e] = nil
    else
      if t ~= seed and A.set_enemy(e, seed) == false then return nil end
      selected[e] = seed
      return seed
    end
  end
  if A.prefer_target then
    local preferred = {}
    for _, row in ipairs(list) do
      if A.prefer_target(e, row.entity) then preferred[#preferred + 1] = row end
    end
    -- Retain perception for ambush detection when no target is in arc.
    if #preferred > 0 then list = preferred end
  end
  local cur, confirmed, present = nil, {}, false
  for _, r in ipairs(list) do
    if r.entity == old then present = true end
    if r.entity == t then cur = r end
    if r.awareness >= target.AWARE.confirmed then confirmed[#confirmed + 1] = r end
  end
  if old and not present then target.lost(e, old) end
  -- Sight alone can take an empty slot. Only a confirmed challenger can
  -- displace a valid incumbent, with the usual distance hysteresis.
  local pick = target.pick(cur and confirmed or list)
  if cur and pick ~= t then
    local better = false
    for _, best in ipairs(confirmed) do
      if best.entity == pick and (best.emotion < cur.emotion
          or (best.emotion == cur.emotion and (cur.awareness < target.AWARE.confirmed
              or (target.measurable(cur.distance) and best.distance + 128 < cur.distance)))) then
        better = true
      end
    end
    if not better then pick = t end
  end
  local changed = old ~= pick or t ~= pick
  if changed and (old or t) then
    if A.clear_enemy then A.clear_enemy(e)
    elseif e.set_enemy then e:set_enemy(nil, {clear = true})
    else A.set_enemy(e, nil) end
  end
  if changed and pick then
    if A.set_enemy(e, pick) == false then pick = nil end
  end
  selected[e] = pick
  return pick
end

--- pos, pulled back to within `radius` of `home` on the ground plane.
function P.clamp(pos, home, radius)
  local d = dist2d(pos, home)
  if d <= radius then return pos end
  return physics.vec3(home.x, home.y, pos.z) + (flat(pos) - flat(home)) * (radius / d)
end

-- An attack can carry a defender across the leash without a move order.
-- Constrain only the excess root motion on clear ground. Never snap across
-- an obstacle or correct a long displacement without navigation.
function P.return_home(e)
  local s = P.of(e)
  if s.behavior == "defend" and s.home and not s.order and not s.flies then
    local pos = e:position()
    local d = pos and dist2d(pos, s.home) or 0
    if not s.returning and d > P.DEFEND_RADIUS and d <= P.DEFEND_RADIUS + P.ORDER_ARRIVE
       and e:is_on_ground() then
      local edge = P.clamp(pos, s.home, P.DEFEND_RADIUS)
      if e:clear_walk_line(edge) and e:set_position(edge) then
        s.last = edge
        return
      end
    end
    if d > (s.returning and P.DEFEND_RADIUS - P.ORDER_ARRIVE or P.DEFEND_RADIUS) then
      if not s.returning then
        s.returning = P.clamp(pos, s.home, P.DEFEND_RADIUS - 2 * P.ORDER_ARRIVE)
      end
      return s.returning
    end
  end
  s.returning = nil
end

--- The goal of demon e's Follow order now (a position), or nil when none holds.
-- ends here.
function P.order_goal(A, e)
  A, e = adapter(A, e)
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
  local last = s.last
  local jumped = last and pos and ((pos.x-last.x)^2 + (pos.y-last.y)^2 + (pos.z-last.z)^2 > P.JUMP^2)
  s.last = pos
  if jumped then
    s.order = nil
    s.home, s.returning = pos, nil
  end
  return s, jumped
end

--- Process orders, notice teleports and choose a target while the scripted brain owns the demon.
function P.think(A, e, raw_orders)
  A, e = adapter(A, e)
  local pos = A.position(e)
  local s, jumped = P.observe_position(e, pos)
  if jumped and A.stop then A.stop(e) end
  if raw_orders ~= true and e.snapmap_order then
    local _, o = e:snapmap_order()
    if o and not jumped then s.order = o end
  end
  local goal = P.order_goal(A, e)
  if goal and pos and s.order.kind ~= "entity" and reached(pos, goal, s.flies) then s.order = nil end
  return P.acquire(A, e)
end

-- Reclaim the body only after a valid target or an order. A failed reclaim
-- leaves native search in charge until its state has actually exited.
function P.control(A, e, state, search, leave, raw_orders)
  local current = state.target or selected[e] or A.enemy(e)
  local t = P.think(A, e, raw_orders)
  state.changed_target = current ~= t or (t ~= nil and state.claiming == true)
  local goal = P.order_goal(A, e)
  if not search then
    if state.released then
      local ready
      if A.reclaim then ready = A.reclaim(e)
      elseif e.reclaim then ready = P.reclaim(e) end
      if ready == false then
        state.released, state.claiming = true, true
        return nil, goal
      end
    end
    state.released, state.claiming = false, nil
    return t, goal
  end
  if t or goal then
    if state.released ~= false then
      local ready
      if A.reclaim then ready = A.reclaim(e)
      elseif e.reclaim then ready = P.reclaim(e) end
      if ready == false then
        state.released, state.claiming = true, true
        return nil, goal
      end
    end
    state.released, state.claiming = false, nil
    return t, goal
  end
  if state.changed_target or state.claiming or not state.released then
    if leave then leave(e, state) end
    local released
    if A.release then released = A.release(e)
    elseif e.release then released = e:release(true) end
    state.released, state.claiming = released ~= false, nil
  end
end

--- Make the adapter honour SnapMap: a Follow order's goal takes every move the brain asks for, a defending demon's
-- moves stay within its radius, and the FSM reads the role the engine gave the demon. Once per adapter.
function P.install(A)
  if not A then return P.default_adapter() end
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
