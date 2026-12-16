-- One placement, one node, real Enemy SDK modules and simulated engine hooks.
local here = arg[0]:match("^(.*)[/\\][^/\\]*$") or "."
package.path = here .. "/?.lua;" .. (os.getenv("SNAPMAP_SDK_LUA") or (here .. "/../../src/sdk/lua")) .. "/?.lua;" .. package.path
physics = require("sdk_physics")
local events, hooks, callbacks = {}, {}, {}
on = { enemy = function() return callbacks end }
for _, name in ipairs({"entity_created", "entity_removed", "signal", "wire", "sync_start", "sync_end", "ai_enemy_changed"}) do
  on[name] = function(_, f) hooks[name] = f end
end
for _, name in ipairs({"spawn", "think", "damage", "death", "hit", "remove", "pain", "projectile"}) do
  callbacks[name] = function(_, f) events[name] = f end
end
function callbacks.frame_event() end
local t = 0
function now() return t end
function after(_, f) f() end
entity = { all = function() return {} end }
local removed = {}
local function actor(id, side)
  local e = { id = id, side = side, pos = physics.vec3(0,0,0), hp = 80, max = 100,
              enabled = true, at = 0, fields = {}, state = {}, focus_writes = 0, moves = 0 }
  function e:spawn_id() if not self.gone then return self.id, not self.foreign end end
  function e:definition() return "actors/example" end
  function e:position() return self.pos end
  function e:get(key) return self.fields[key] end
  function e:alive() return not self.gone and self.hp > 0 end
  function e:is_player() return self.player == true end
  function e:data() return self.state end
  function e:health() return self.hp end
  function e:max_health() return self.max end
  function e:stagger_policy() return self.at, self.enabled end
  function e:enemy() return self.current end
  function e:set_enemy(x, options)
    assert(x or (options and options.clear))
    self.current = x
  end
  function e:relations() return self.rows end
  function e:distance(x) return self.pos:distance(x.pos) end
  function e:team() return self.side or "TEAM_NONE" end
  function e:disposition(x) return x.friendly and "friendly" or "hostile", not x.friendly end
  function e:native_follow_path() return false end
  function e:sync_partner() return self.partner end
  function e:pain() return self.reaction end
  function e:focus(x) self.focus_writes = self.focus_writes + 1; self.aim = x end
  function e:move_to(p) self.moves = self.moves + 1; self.goal = p end
  function e:move_done() return self.finished end
  function e:remove() removed[#removed + 1] = self.id end
  return e
end

local sdk, sm, status = require("enemy"), require("enemy_snapmap"), require("enemy_status")
local phase, target = sdk.phase, require("enemy_target")
local W, L = require("enemy_weapon"), require("enemy_locomotion")
local combat, probe = require("combat"), require("enemy_probe")
local e, rival, player = actor(16779393, "TEAM_ONE"), actor(2, "TEAM_TWO"), actor(3, "TEAM_TWO")
player.player = true
local noop = function() end
local last
sdk.bind("actors/example", {
  spawn = noop, think = noop, death = noop, remove = noop,
  damage = function(_, hit) last = hit end, hit = function(_, _, hit) last = hit end,
})
events.spawn(e)
local record = sm.of(e)
assert(not record.placeable and record.stagger and record.stagger_at == 0 and record.max_health == 100)
e.enabled, e.max, e.at = false, 200, 0.25
assert(sm.of(e) == record and not record.stagger and record.max_health == 200 and record.stagger_at == 0.25)
local tile = actor(9)
tile.fields = { entity = e, spawnBehavior = "SNAP_AI_SPAWN_BEHAVIOR_DEFEND", onlyDieFromGK = true,
                teleportSpawn = true, ["encounterMods.healthMod"] = 2, ["encounterMods.damageMod"] = 3 }
function tile:sh_props() return { variant = "second", linked = false } end
hooks.entity_created(tile)
assert(record.props.variant == "second" and record.props.linked == false and record.teleport)
assert(record.behavior == "defend" and record.health_mod == 2 and record.damage_mod == 3)
assert(status.policy(e, rival).glory_kill_only and status.policy(e, rival).nonlethal)
hooks.entity_removed(tile)
e.enabled = true
assert(not status.policy(e, rival).glory_kill_only and status.policy(e, rival).terminal_attacker)
assert(not status.policy(e, rival).stagger_enabled and status.policy(e, player).stagger_enabled)

local function row(x) return { entity=x, respect="peer", emotion="hate", awareness="confirmed" } end
rival.pos, player.pos = physics.vec3(10,0,0), physics.vec3(60,0,0)
e.rows = { row(rival), row(player) }
local A = sm.default_adapter()
local old = target.relations(A, e, target.COMBAT)
assert(sm.acquire(e) == rival and target.holds(A, e, rival, target.COMBAT))
rival.side = "TEAM_ONE" -- relation and disposition still stale
assert(target.pick(old) == player and not target.holds(A, e, rival, target.COMBAT))
assert(sm.acquire(e) == player)
rival.friendly = true
assert(target.is_ally(e, rival))
rival.side = "TEAM_TWO"
assert(not target.is_ally(e, rival))
rival.friendly = false

local sync = actor(7)
sync.fields.startedSyncName = "first"
local s = phase.begin(e, { { below = 0.5 }, { sync = "first", wounds = {"right"} },
                          { sync = "next", wounds = {"left", "cannon"} } })
e.max = 100
events.think(e, 0)
assert(s.index == 1)
e.max = 200
events.think(e, 0)
assert(s.index == 2 and status.policy(e, player).phase_gate and not status.policy(e, rival).nonlethal)
hooks.sync_end(player, e, false, false, sync)
assert(not phase.update(e))
hooks.sync_start(player, e, sync)
hooks.sync_end(player, e, false, false, sync)
assert(not phase.update(e) and s.index == 2)
local loco = L.new(A)
e.current = rival
loco:go(e, loco:find("ground", e, rival))
W.tick(e, 0)
assert(e.moves == 1 and e.focus_writes == 1)
hooks.sync_start(player, e, sync)
phase.mark(e, "right")
assert(not phase.update(e) and not status.can_attack(A, e))
player.fields.inInteractionView = true
hooks.sync_end(player, e, false, false, sync)
assert(not phase.update(e))
W.tick(e, 0)
W.focus(e, player)
loco:tick(e, 1)
assert(not loco:go(e, { mode="ground", pos=e.pos }))
assert(e.moves == 1 and e.focus_writes == 1)
player.fields.inInteractionView, e.partner = false, player
assert(not phase.update(e))
e.partner = nil
rival.pos = physics.vec3(70,0,0)
assert(phase.update(e) and s.index == 3 and not phase.update(e))
W.tick(e, 0)
loco:tick(e, 0)
assert(e.moves == 2 and e.goal.x == 70 and e.focus_writes == 2 and e.aim == rival)
e.reaction = "PAIN_TWITCH"
assert(status.can_attack(A, e))
e.reaction = "PAIN_STAGGER"
assert(not status.can_attack(A, e))
e.reaction = nil
sync.fields.startedSyncName = "next"
hooks.sync_start(player, e, sync)
phase.mark(e, "left")
hooks.sync_end(player, e, false, false, sync)
assert(not phase.update(e))
hooks.sync_start(player, e, sync)
phase.mark(e, "cannon")
hooks.sync_end(player, e, false, false, sync)
assert(phase.update(e) and s.index == 4 and s.wounds.left and s.wounds.right and s.wounds.cannon)
for _, outcome in ipairs({"cancel", "death", "generation"}) do
  s = phase.begin(e, { { sync = true, wounds = {"flag"} } })
  hooks.sync_start(player, e, sync)
  phase.mark(e, "flag")
  if outcome == "cancel" then phase.cancel(e)
  elseif outcome == "death" then e.hp = 0
  else e.id = e.id + 1 end
  hooks.sync_end(player, e, false, false, sync)
  assert(not phase.update(e) and s.index == 1)
  e.hp = 80
end
assert(not phase.of(e).wounds.flag)
assert(sdk.state(e) == nil)
events.spawn(e)

-- No end partner or explicit cancellation without an end must release the
-- latch, but the late wound or condition must not grant another phase.
local condition = false
s = phase.begin(e, { { sync = "next", condition = function() return condition end } })
hooks.sync_start(player, e, sync)
hooks.sync_end(player, e, false, false, sync)
condition = true
assert(not phase.update(e))
condition = false
hooks.sync_start(player, e, sync)
condition, player.fields.inInteractionView = true, true
hooks.sync_end(player, nil, false, false, sync)
assert(phase.busy(e) and not phase.update(e))
player.fields.inInteractionView = false
assert(not phase.busy(e) and not phase.update(e))
condition = false
hooks.sync_start(player, e, sync)
phase.cancel(e)
assert(not phase.busy(e) and not phase.update(e))
hooks.sync_start(player, e, sync)
condition = true
hooks.sync_end(player, e, false, false, sync)
assert(phase.update(e) and s.index == 2)
s = phase.begin(e, { { sync = "next", wounds = {"late"} } })
hooks.sync_start(player, e, sync)
hooks.sync_end(player, e, false, false, sync)
phase.mark(e, "late")
assert(not phase.update(e))
e.finished = true
loco:tick(e, 0)
e.reaction = "PAIN_FALTER"
loco:tick(e, 0)
e.reaction = nil
loco:tick(e, 0)
assert(e.moves == 2)

function rival:damage_hit(opts) assert(opts.damage); return opts.damage end
for _, name in ipairs({"damage/zion/firearm/sp/bfg_charge_sphere_arc", "damage/player/mp/power/bfg_tendril",
                       "damage/player/coop/loadout/bfg_mp_base_tendril"}) do
  assert(combat.damage_hit(rival, {damage_decl=name}) == name)
  events.hit(e, rival, {damage=name})
  assert(last.damage_decl == name and status.is_bfg_tendril(last))
  events.damage(e, {damage=name})
  assert(combat.is_bfg_tendril(last.damage_decl) and not combat.is_bfg_tendril(name:upper()))
  assert(not combat.is_bfg_tendril(name .. "_blast") and not combat.is_bfg_tendril("mods/x/" .. name))
end
assert(not status.is_bfg_tendril(combat.archetypes.bfg))

local outer, inner, gone, other, held = actor(10), actor(11), actor(12), actor(13), actor(14)
events.spawn(rival)
assert(not sdk.own(e, rival))
other.foreign, held.partner = true, e
assert(not sdk.own(e, nil) and not sdk.own(e, other) and not sdk.own(e, player) and not sdk.own(e, e))
assert(sdk.own(e, outer) and sdk.own(outer, inner) and not sdk.own(inner, e))
assert(sdk.own(e, gone) and sdk.own(e, held) and not sdk.own(rival, inner))
assert(sdk.disown(e, held) and not sdk.disown(e, held) and sdk.own(e, held))
gone.gone = true
local logs = {}
local function out(line) logs[#logs+1] = line end
local w = probe.wrap_json({think=noop}, {print=out, telemetry=function() return {pool_units=123, group=3} end})
hooks.ai_enemy_changed(e, player)
sync.pos = physics.vec3(12,1,2)
hooks.sync_start(player, e, sync)
local rec = probe.emit(out, "test", nil, e)
assert(rec.generation == e.id and rec.hp == 80 and rec.max_health == 200 and rec.phase == 1)
assert(rec.sync_name == "next" and rec.anchor_delta.x == 12 and rec.helper_ids[2] == 11)
assert(rec.current_target == 2 and rec.requested_target == 3 and logs[1]:find(tostring(e.id), 1, true))
e.state.probe_next = 10
w.think(e, 0)
hooks.sync_end(player, e, false, false, sync)
w.think(e, 0)
assert(logs[2]:find('"transition":"released"') and logs[2]:find('"pool_units":123') and logs[2]:find('"group":3'))
assert(logs[2]:find('"release_reason":"sync_ended"'))
events.death(e, {})
assert(probe.json_encode({helper_ids=sdk.helper_ids(e)}) == '{"helper_ids":[]}')
events.remove(e)
assert(table.concat(removed, ",") == "11,10")
assert(sdk.own(rival, actor(20)))
events.remove(rival)
events.remove(rival)
assert(table.concat(removed, ",") == "11,10,20")
-- Optional hooks, class inheritance and the two realms share one definition.
local frames, calls, pauses, resumes, bound = {}, 0, {}, {}, 0
function callbacks.frame_event(_, name, fn) assert(not frames[name]); frames[name] = fn end
local unit = actor(100, "TEAM_ONE")
unit.rows = { row(player) }
function unit:run_event(name) assert(name == "isHidden"); return self.hidden and 1 or 0 end
function unit:combat_mods() return self.factor or 2, 3, false end
function unit:native_follow_path() return self.path end
function unit:snapmap_order() local o = self.order; self.order = nil; return o ~= nil, o end
function unit:release(search) self.search = search; return true end
function unit:reclaim() self.search = false; return not self.wait end
function unit:stop() self.goal = nil end
local Basic = sdk.class({
  frame_events = {"extra","pull_trigger"},
  init = function(_, st) st.count = 0 end,
  bind = function() bound = bound + 1 end,
  suspend = function(_, why) pauses[#pauses+1] = why end,
  resume = function(_, why) resumes[#resumes+1] = why end,
})
local Guard = Basic:extend({
  combat_think = function(actor, dt, target, st)
    assert(actor == unit and target == player and st == sdk.state(actor))
    st.count = st.count + 1
  end,
  frame_events = {"extra","other"},
  frame = function(e, name, args, st) assert(st == sdk.state(e)); calls = calls+1 end,
  client = {bind = function() bound = bound+10 end},
})
net = {is_client = function() return true end}
sdk.on_spawn("guard", function() error("client registered a server hook") end)
Guard:bind("guard")
assert(bound == 10 and not next(frames))
net = nil
local observed
sdk.on_spawn("guard", function(e, st) assert(e == unit); observed = st end)
Guard:bind("guard")
assert(bound == 11 and frames.extra and frames.other and frames.pull_trigger)
events.spawn(unit)
local st = Guard:state(unit)
assert(observed and observed == st)
local function step() events.think(unit, 0.05) end
unit.path, unit.hidden, unit.fields["aiVolatile.isTeleportingIn"] = true, true, 1
step(); step(); frames.extra(unit,{})
unit.hidden = false
step()
unit.fields["aiVolatile.isTeleportingIn"] = 2
step(); frames.other(unit,{})
assert(table.concat(pauses,",") == "hidden,teleport,path" and calls == 0 and st.count == 0)
unit.path, unit.wait = false, true
step(); frames.extra(unit,{})
assert(st.claiming and st.count == 0 and calls == 0)
unit.wait = false
step(); frames.extra(unit,{})
assert(st.count == 1 and calls == 1 and resumes[1] == "path")
unit.order = {kind="position", pos=physics.vec3(500,0,0)}
step(); frames.extra(unit,{})
assert(unit.goal.x == 500 and pauses[4] == "order" and calls == 1)
unit.pos = physics.vec3(0,0,400)
step()
assert(st.count==2 and sm.of(unit).home.z == 400 and resumes[2]=="order")
assert(sdk.scale_damage(unit, 7) == 14)
unit.factor, unit.rows = 0, {}
step()
assert(unit.search and sdk.scale_damage(unit, 7) == 0)
unit.id = 101
assert(not Guard:state(unit))
events.spawn(unit)
assert(Guard:state(unit) ~= st and Guard:state(unit).count == 0)
events.death(unit, {})
step(); frames.other(unit,{})
assert(not Guard:state(unit) and not phase.peek(unit) and calls == 1)
events.remove(unit)
sdk.bind("empty", {})
events.spawn(unit); step(); events.remove(unit)
assert(not sdk.state(unit))
print("enemy lifecycle passed")
