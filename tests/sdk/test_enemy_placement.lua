-- test_enemy_placement.lua: the Enemy SDK's reading of a placed demon's editor properties, the spawn behaviours a
-- script-driven brain honours and the enemy it is given (enemy_snapmap.lua, required as enemy_placement), over a fake
-- map whose relations stand in for ai:relations. Run: lua54 tests/sdk/test_enemy_placement.lua from the repository root.
local here = (arg and arg[0] or ""):match("^(.*)[/\\][^/\\]*$") or "."
package.path = (os.getenv("SNAPMAP_SDK_LUA") or (here .. "/../../src/sdk/lua")) .. "/?.lua;" .. package.path

local failed, cases = 0, 0
local function check(name, ok, detail)
  cases = cases + 1
  if ok then print("PASS " .. name) else failed = failed + 1; print("FAIL " .. name .. (detail and (": " .. tostring(detail)) or "")) end
end

-- A fake map.
package.path = here .. "/?.lua;" .. package.path
physics = require("sdk_physics")
local world, hooks, delayed, scans
local class = "idPlaceableSnapAIEncounter"
on = {}
for _, name in ipairs({ "entity_created", "entity_removed", "signal", "wire" }) do
  on[name] = function(key, fn, opts)
    if opts and opts.class == "idSnapMapGameEntity_Encounter" then hooks.node = fn; return end
    assert(not hooks[name])
    hooks[name] = { key = key, fn = fn, opts = opts }
  end
end
function after(dt, fn)
  assert(dt == 0 and not delayed)
  delayed = fn
end
local function ent(t)
  t.fields = t.fields or {}
  local e = {}
  function e:class() return t.class or "idEntity" end
  function e:get(path)
    local v = t.fields[path]
    if v == nil then error("has no field named " .. path) end
    return v
  end
  function e:position() return t.pos end
  function e:snapmap_order() return false end
  function e:team() return t.fields.team or "TEAM_NONE" end
  function e:disposition(other)
    if self:team() ~= "TEAM_NONE" and self:team() == other:team() then return "friendly", true end
    return "hostile", true
  end
  function e:is_player() return t.player == true end
  function e:monster_type() return t.demon and "heavy" or nil end
  function e:alive() return t.dead ~= true end
  function e:distance(o) local a, b = t.pos, o:position(); return math.sqrt((a.x - b.x) ^ 2 + (a.y - b.y) ^ 2 + (a.z - b.z) ^ 2) end
  e.t = t
  world[#world + 1] = e
  if e:class() == class then hooks.entity_created.fn(e) end
  return e
end
entity = { all = function(filter)
  if filter == "idSnapMapGameEntity_Encounter" then return {} end
  scans = scans + 1
  assert(filter == class and scans == 1)
  local out = {}
  for _, x in ipairs(world) do if x:class() == filter then out[#out+1] = x end end
  return out
end }
player = {}
function player.all() error("the SDK chose a target by listing players; the engine's relations decide") end

local rel = {}           -- [demon] = the engine's relation rows of that demon (ai:relations)
local enemy = {}
local moves = {}
local function adapter()
  local A = {}
  A.enemy = function(e) return enemy[e] end
  A.set_enemy = function(e, t) enemy[e] = t end
  A.alive = function(t) return t ~= nil and t:alive() end
  A.position = function(t) return t:position() end
  A.distance = function(e, t) return e:distance(t) end
  A.relations = function(e) return rel[e] or {} end
  A.entities_near = function(pos, r)
    local out = {}
    for _, x in ipairs(world) do
      local p = x:position()
      if p and math.sqrt((p.x - pos.x) ^ 2 + (p.y - pos.y) ^ 2) <= r then out[#out + 1] = x end
    end
    return out
  end
  A.move_to = function(e, pos, flags) moves[#moves + 1] = { e = e, pos = pos } end
  A.move_to_entity = function(e, t, radius, flags, arrival) moves[#moves + 1] = { e = e, target = t, arrival = arrival } end
  A.encounter_role = function() return "ROLE_NONE" end
  return A
end

local function fresh()
  package.loaded["enemy_placement"] = nil
  package.loaded["enemy_snapmap"] = nil
  hooks, delayed, scans = {}, nil, 0
  world, rel, enemy, moves = {}, {}, {}, {}
  return require("enemy_placement")
end

local function placed(P, behavior, team, extra)
  local demon = ent({ class = "idAI2", demon = true, pos = { x = 0, y = 0, z = 0 },
                      fields = { team = team or "TEAM_NONE", ["aiEditable.spawnSettings.initialRole"] = extra and extra.role or "ROLE_NONE" } })
  ent({ class = "idPlaceableSnapAIEncounter", pos = { x = 0, y = 0, z = 0 }, fields = {
    entity = demon, spawnBehavior = "SNAP_AI_SPAWN_BEHAVIOR_" .. behavior, ["encounterMods.healthMod"] = 2.5,
    ["encounterMods.damageMod"] = 0.5, staggerEnabled = true, staggerPercentageOverride = 0.2, onlyDieFromGK = true,
    teleportSpawn = false, gameTeam = team or "TEAM_NONE" } })
  return demon
end

-- What the editor says.
do
  local P = fresh()
  local d = placed(P, "HUNT", "TEAM_TWO")
  local s = P.of(d)
  check("a placed demon's editor properties are read from its placeable",
        s.behavior == "hunt" and s.health_mod == 2.5 and s.damage_mod == 0.5 and s.stagger == true and
        s.stagger_at == 0.2 and s.glory_kill_only == true and s.teleport == false and s.placeable ~= nil)
  check("the record is read once per demon", P.of(d) == s)
  local lone = ent({ class = "idAI2", demon = true, pos = { x = 9, y = 9, z = 0 }, fields = { team = "TEAM_NONE" } })
  local l = P.of(lone)
  check("a demon no placeable spawned is default with modifiers of 1", l.behavior == "default" and l.health_mod == 1 and l.placeable == nil)
end

-- Point orders on the ground use a horizontal radius. Flyers must also reach the height.
do
  for _, mode in ipairs({ "AIMOVEMODE_AIR", "AIMOVEMODE_GROUND" }) do
    local P, A = fresh(), adapter()
    local d = ent({ class = "idAI2", demon = true, pos = { x = 0, y = 0, z = 0 },
                    fields = { ["aiConstants.movement.defaultMovementMode"] = mode } })
    local s = P.of(d)
    s.order = { kind = "position", pos = { x = 0, y = 0, z = 128 } }
    P.think(A, d)
    check(mode .. " order at the same horizontal position", (s.order ~= nil) == (mode == "AIMOVEMODE_AIR"))
    d.t.pos.z = 110
    P.think(A, d)
    check(mode .. " order inside arrival radius completes", s.order == nil)
  end
end

-- A placeable can precede, follow or outlive a spawned demon.
do
  local P = fresh()
  check("the two kit names share one index", require("enemy_snapmap") == P)
  check("only encounter creations and AI spawn wires are watched", hooks.entity_created.opts.class == class
        and hooks.signal.key == "ai_spawned" and hooks.wire.opts.def == "snapmaps/listener/encounter/ai_spawned")
  local d = ent({ demon = true })
  local s = P.of(d)
  local p = ent({ class = class, fields = { spawnBehavior = "SNAP_AI_SPAWN_BEHAVIOR_AMBUSH" } })
  check("an unlinked spawn keeps defaults", not s.placeable and s.behavior == "default")
  p.t.fields.entity = d
  hooks.signal.fn(p, d)
  check("ai_spawned updates the original record", P.of(d) == s and s.behavior == "ambush" and P.placeable(d) == p)
  local other = ent({ demon = true })
  local o = P.of(other)
  p.t.fields.entity = other
  p.t.fields.staggerEnabled = false
  hooks.wire.fn({}, other)
  check("relink drops the previous actor and preserves false settings", not s.placeable and s.behavior == "default"
        and o.placeable == p and o.stagger == false)
  hooks.entity_removed.fn(other)
  check("actor removal forgets its link", P.placeable(other) == nil)
  p.t.fields.entity = d
  delayed()
  check("one deferred read catches a link written after spawn", s.placeable == p)
  hooks.entity_removed.fn(p)
  check("placeable removal clears its modifiers", not s.placeable and s.behavior == "default" and s.health_mod == 1)
  for i = 1, 1000 do P.of(d) end
  check("no scans during think or relink", scans == 1)
end

-- The bound brain and status policy must see the same encounter through a late link.
do
  local P, bound, events = fresh(), {}, {}
  local p = ent({ class = class, fields = { staggerEnabled = false, onlyDieFromGK = true } })
  local d = ent({ demon = true })
  local record, removed, death_hit
  local def = "ai/brute"
  function on.enemy(name) assert(name == def); return bound, true end
  for _, hook in ipairs({ "spawn", "think", "damage", "death", "remove", "pain", "projectile" }) do
    bound[hook] = function(name, fn) assert(name == def); events[hook] = fn end
  end
  function bound.frame_event(name, command, fn) assert(name == def and type(fn) == "function") end
  local status = require("enemy_status")
  local brain = {
    spawn = function(e) record = P.of(e) end,
    death = function(e, hit) assert(e == d); death_hit = hit end,
    remove = function(e) removed = e end,
  }
  check("bind preserves the brain", require("enemy").bind(def, brain) == brain)
  events.spawn(d)
  check("one deferred link across spawn and brain setup", delayed and not record.placeable)
  p.t.fields.entity = d
  delayed()
  local policy = status.policy(d)
  check("late linked policy reaches the running brain", record.placeable == p and not policy.stagger_enabled
        and policy.glory_kill_only and scans == 1)
  function d:sync_partner() return self.partner end
  d.partner = ent({})
  check("native sync takes control", status.native_control(nil, d))
  d.partner = nil
  check("native sync releases control", not status.native_control(nil, d))
  local hit = { amount = 9 }
  events.death(d, hit)
  check("death forwards the hit record", death_hit == hit)
  events.remove(d)
  check("bound removal drops the encounter link", removed == d and P.placeable(d) == nil)
end

-- A relation row as the engine keeps it: hostile rows carry an emotion of the combat band.
local function row(x, emotion, awareness) return { entity = x, respect = "minion", emotion = emotion or "destroy", awareness = awareness or "confirmed" } end

-- The enemy is 2016's pick from the engine's relations.
local function scene(behavior, team)
  local P = fresh()
  local A = adapter()
  local d = placed(P, behavior, team)
  local near = ent({ player = true, pos = { x = 500, y = 0, z = 0 }, fields = { team = "TEAM_NONE" } })
  local far = ent({ player = true, pos = { x = 2000, y = 0, z = 0 }, fields = { team = "TEAM_NONE" } })
  return P, A, d, near, far
end

do
  local P, A, d, player, ai = scene("DEFAULT", "TEAM_ONE")
  player.t.fields.team, ai.t.fields.team, ai.t.player = "TEAM_TWO", "TEAM_TWO", false
  local seen, clears, reads = {}, 0, 0
  A.can_see = function(_, x) return seen[x] end
  A.relations = function(e) reads = reads + 1; return rel[e] end
  function d:set_enemy(x, options)
    assert(x == nil and options.clear)
    clears, enemy[self] = clears + 1, nil
  end
  function d:disposition(x) return "hostile", true, not x.t.downed end
  rel[d] = { row(player), row(ai, "destroy", "suspected") }
  check("initial confirmed player", P.acquire(A, d) == player)
  player.t.downed, seen[ai] = true, true
  check("downed player yields to visible suspected demon in one snapshot",
        P.acquire(A, d) == ai and clears == 1 and reads == 2)
  player.t.downed, rel[d][1].life = false, 2
  check("stale confirmation behind a wall cannot reclaim a fight", P.acquire(A, d) == ai)
  ai.t.dead, enemy[d] = true, nil
  check("lost native pointer still clears pursuit once", not P.acquire(A, d) and clears == 2)
  check("empty wave stays released", not P.acquire(A, d) and clears == 2)
  seen[player] = true
  check("new sight admits the next life", P.acquire(A, d) == player)
  rel[d][1].life, seen[player] = 3, false
  check("respawn between two thinks also invalidates confirmation", not P.acquire(A, d))
  seen[player], player.t.fields.team = true, "TEAM_SPECTATOR"
  check("spectator is excluded", not P.acquire(A, d))
  ai.t.dead = false
  check("next wave wakes combat", P.acquire(A, d) == ai)
  d.t.fields.team = "TEAM_TWO"
  check("observer SetTeam invalidates the current target", not P.acquire(A, d))
end

do
  local P, A, d, near, far = scene("DEFAULT")
  P.acquire(A, d)
  check("no enemy while the engine relates it to no one", enemy[d] == nil)
  rel[d] = { row(far, "destroy", "suspected") }
  P.acquire(A, d)
  check("no enemy from a relation below confirmed awareness", enemy[d] == nil)
  rel[d] = { row(far), row(near) }
  P.acquire(A, d)
  check("the nearest of the most hostile confirmed relations", enemy[d] == near)
  rel[d] = { row(far, "destroy"), row(near, "dislike") }
  enemy[d] = nil
  P.acquire(A, d)
  check("a more hostile relation goes before a nearer one", enemy[d] == far)
  rel[d] = { row(far, "destroy", "lost"), row(near, "dislike") }
  P.acquire(A, d)
  check("a lost, unseen target yields to a confirmed hostile", enemy[d] == near)
  far.t.dead = true
  P.acquire(A, d)
  check("a dead enemy is replaced by the next pick", enemy[d] == near)
  rel[d] = { row(near, "neutral") }
  local other = ent({ player = true, pos = { x = 700, y = 0, z = 0 } })
  rel[d][2] = row(other)
  P.acquire(A, d)
  check("an enemy that is no longer hostile (a team change) is replaced", enemy[d] == other)
  rel[d] = { row(near, "friendly") }
  enemy[d] = nil
  P.acquire(A, d)
  check("a friendly relation is never an enemy", enemy[d] == nil)
end

do
  -- single player, no co-op tracking, an adapter without A.relations: a scripted demon with the player in view at
  -- 800 units whose awareness word is not yet confirmed
  local P = fresh()
  local A = adapter()
  local d = placed(P, "DEFAULT", "TEAM_NONE")
  local player = ent({ player = true, pos = { x = 800, y = 0, z = 0 }, fields = { team = "TEAM_NONE" } })
  A.relations = nil                                         -- an adapter without A.relations
  function d:relations() return { row(player, "anger", "unaware") } end   -- Snapmap+'s own call answers
  local seen = false
  A.can_see = function(e, t) return seen and t == player end
  P.acquire(A, d)
  check("unseen and unaware: no enemy yet", enemy[d] == nil)
  seen = true
  P.acquire(A, d)
  check("the player in view at 800 units is engaged at once, through e:relations() when the adapter has none",
        enemy[d] == player)
  function d:relations() return { row(player, "anger", "suspected") } end
  enemy[d] = nil
  seen = false
  P.acquire(A, d)
  check("not seen and only suspected: still none (2016's combat band waits for confirmed)", enemy[d] == nil)
end

do
  -- the teams and the bots are the engine's: the same rows give the same choice whatever the team fields say
  local P = fresh()
  local A = adapter()
  local d = placed(P, "DEFAULT", "TEAM_ONE")
  local rival = ent({ class = "idAI2", demon = true, pos = { x = 300, y = 0, z = 0 }, fields = { team = "TEAM_TWO" } })
  local bot = ent({ player = true, pos = { x = 200, y = 0, z = 0 }, fields = { team = "TEAM_TWO" } })
  local mate = ent({ class = "idAI2", demon = true, pos = { x = 100, y = 0, z = 0 }, fields = { team = "TEAM_ONE" } })
  rel[d] = { row(rival), row(bot), row(mate, "squadmate") }
  P.acquire(A, d)
  check("a bot of another team is an enemy like any player, its own team never", enemy[d] == bot)
  bot.t.dead = true
  P.acquire(A, d)
  check("the demon of another team next", enemy[d] == rival)
end

do
  -- Target focus switching: switch to higher hostility, clearly closer equal hostility, or confirmed over lost.
  local P = fresh()
  local A = adapter()
  local d = placed(P, "DEFAULT", "TEAM_ONE")
  local far_enemy = ent({ class = "idAI2", demon = true, pos = { x = 800, y = 0, z = 0 } })
  local near_enemy = ent({ class = "idAI2", demon = true, pos = { x = 300, y = 0, z = 0 } })
  local close_tie = ent({ class = "idAI2", demon = true, pos = { x = 250, y = 0, z = 0 } })
  rel[d] = { row(far_enemy, "destroy", "confirmed") }
  P.acquire(A, d)
  check("starts on the available enemy", enemy[d] == far_enemy)
  rel[d] = { row(far_enemy, "destroy", "confirmed"), row(near_enemy, "destroy", "confirmed") }
  P.acquire(A, d)
  check("switches focus to a clearly closer enemy of the same hostility", enemy[d] == near_enemy)
  rel[d] = { row(near_enemy, "destroy", "confirmed"), row(close_tie, "destroy", "confirmed") }
  P.acquire(A, d)
  check("hysteresis holds focus when another enemy is only slightly closer", enemy[d] == near_enemy)
  rel[d] = { row(near_enemy, "destroy", "confirmed"), row(far_enemy, "destroy_at_all_costs", "confirmed") }
  P.acquire(A, d)
  check("switches focus to a strictly more hostile confirmed enemy", enemy[d] == far_enemy)
  rel[d] = { row(far_enemy, "destroy", "lost"), row(near_enemy, "destroy", "confirmed") }
  P.acquire(A, d)
  check("switches focus from a lost target to a confirmed target of equal hostility", enemy[d] == near_enemy)
end

do
  local P, A, d, near, far = scene("DEFEND")
  P.install(A)
  A.move_to(d, { x = 2000, y = 0, z = 5 })
  local m = moves[#moves].pos
  check("defend: a move beyond 512 units of its place is pulled back to 512", math.abs(m.x - 512) < 0.01 and m.y == 0 and m.z == 5)
  A.move_to(d, { x = 300, y = 400, z = 0 })
  m = moves[#moves].pos
  check("defend: a move inside its radius is left as it is", m.x == 300 and m.y == 400)
  A.move_to_entity(d, far, 100, nil, "continue")
  m = moves[#moves]
  check("defend: chasing an enemy outside the radius stops at the radius", m.pos ~= nil and math.abs(m.pos.x - 512) < 0.01)
  A.move_to_entity(d, near, 100, nil, "continue")
  check("defend: chasing an enemy inside the radius preserves the pursuit",
        moves[#moves].target == near and moves[#moves].arrival == "continue")
  d.t.fields["aiEditable.spawnSettings.initialRole"] = "ROLE_DEFEND"
  check("the FSM reads the role the engine gave the demon", A.encounter_role(d) == "ROLE_DEFEND")
  rel[d] = { row(far) }
  P.acquire(A, d)
  check("defend: it still takes the engine's enemy", enemy[d] == far)
end

do
  local P, A, d = scene("DEFEND")
  local s = P.observe_position(d, A.position(d))
  local home = s.home
  local stops, orders = 0, 0
  A.stop = function() stops = stops + 1 end
  d.snapmap_order = function() orders = orders + 1 end
  for i = 1, 8 do
    d.t.pos = { x = 50 * i, y = 0, z = 0 }
    P.observe_position(d, A.position(d))
  end
  check("native patrol keeps its original defend position", s.home == home)
  s.order = { kind = "position", pos = home }
  d.t.pos = { x = 1000, y = 0, z = 0 }
  P.observe_position(d, A.position(d))
  check("a teleport updates the defend position without consuming an order or stopping native movement",
        s.home == d.t.pos and s.order == nil and orders == 0 and stops == 0)
  d.t.pos = { x = 1600, y = 0, z = 0 }
  P.think(A, d)
  check("the scripted brain still stops its move and checks orders on a teleport", stops == 1 and orders == 1)
end

do
  local P, A, d, near, far = scene("DEFAULT")
  P.install(A)
  A.move_to(d, { x = 2000, y = 0, z = 0 })
  check("default: moves are not held to a radius", moves[#moves].pos.x == 2000)
  check("default: no role", A.encounter_role(d) == "ROLE_NONE")
end

-- An adapter can return nil when the senses table is unavailable.
do
  local P, A, d = scene("DEFAULT")
  A.relations = function() return nil end
  check("a missing senses table supplies no enemy", P.acquire(A, d) == nil)
end

print(string.format("%d cases, %d passed, %d failed", cases, cases - failed, failed))
os.exit(failed == 0 and 0 or 1)
