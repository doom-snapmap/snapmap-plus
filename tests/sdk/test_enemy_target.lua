-- test_enemy_target.lua: DOOM 2016's Shared_SocialRelationAvailable as the Enemy SDK evaluates it (enemy_target.lua):
-- the bands and defaults, the players filters, the awareness band, the 10,000-unit range, and the pick (the nearest of
-- the most hostile emotion present). Run: lua54 tests/sdk/test_enemy_target.lua from the repository root.
local here = (arg and arg[0] or ""):match("^(.*)[/\\][^/\\]*$") or "."
package.path = (os.getenv("SNAPMAP_SDK_LUA") or (here .. "/../../src/sdk/lua")) .. "/?.lua;" .. package.path

package.path = here .. "/?.lua;" .. package.path
physics = require("sdk_physics")
local T = require("enemy_target")
local failed, cases = 0, 0
local function check(name, ok, detail)
  cases = cases + 1
  if ok then print("PASS " .. name) else failed = failed + 1; print("FAIL " .. name .. (detail and (": " .. tostring(detail)) or "")) end
end

local function ent(x, player)
  local e = { pos = physics.vec3(x, 0, 0), player = player }
  function e:is_player() return self.player == true end
  function e:alive() return not self.dead end
  function e:team() return self.side or "TEAM_NONE" end
  function e:relations() return nil end
  function e:disposition(other)
    if other.prop then return nil end
    return other.friendly and "friendly" or "hostile", not other.neutral
  end
  function e:awareness(other) return other.aware end
  function e:position() return self.pos end
  function e:bounds() return physics.vec3(-1,-1,0), physics.vec3(1,1,2) end
  function e:view_angles() return { pitch = 0, yaw = self.yaw, roll = 0 } end
  function e:active_weapon() return self.weapon end
  function e:weapon_prop(k) assert(k == "offensive_capabilities"); return self.tags end
  return e
end
local rows = {}
local A = {
  relations = function() return rows end,
  alive = function(t) return t ~= nil and not t.dead end,
  distance = function(e, t) return math.abs(t.pos.x - e.pos.x) end,
  off_limits = function(e, t) return t.off == true end,
}
local me = ent(0)
local function row(x, emotion, awareness, respect, unlimited)
  return { entity = x, emotion = emotion, awareness = awareness or "confirmed", respect = respect or "minion", unlimited = unlimited }
end

do
  local b = T.band({})
  check("the condition's own defaults: every respect, every emotion, every awareness",
        b[1] == 0 and b[2] == 6 and b[3] == 0 and b[4] == 14 and b[5] == 0 and b[6] == 4)
  b = T.band({ minEmotion = "EMOTION_DESTROY_AT_ALL_COSTS", maxEmotion = "EMOTION_ANGER", awareness_min = "AIAWARE_SUSPECTED",
               maxRespect = "RESPECT_PEER" })
  check("bands are read by name", b[3] == 4 and b[4] == 7 and b[5] == 2 and b[2] == 3)
  b = T.band({ maxEmotion = "EMOTION_ONLY_IN_ANOTHER_GAME" })
  check("a name this game lacks leaves the bound at its default", b[4] == 14)
  b = T.band({ minEmotion = "EMOTION_DESTROY_AT_ALL_COSTS", maxEmotion = "EMOTION_DESTROY_PRIORITY" })
  check("destroy_priority stays in the destroy hostility band instead of admitting friendlies", b[3] == 4 and b[4] == 5)
end

do
  local p1, p2, d1 = ent(300, true), ent(100, true), ent(50)
  rows = { row(d1, "destroy"), row(p1, "destroy"), row(p2, "anger") }
  local list, pick = T.available(A, me, { maxEmotion = "EMOTION_ANGER" })
  check("every hostile row in the band is admitted", #list == 3)
  check("the pick is the nearest of the most hostile emotion", pick == d1)
  local _, pp = T.available(A, me, { playersOnly = true })
  check("playersOnly: players and bots alone", pp == p1)
  local _, np = T.available(A, me, { noPlayers = true })
  check("noPlayers: no player and no bot", np == d1)
  local _, nb = T.available(A, me, { minEmotion = "EMOTION_HATE", maxEmotion = "EMOTION_ANGER" })
  check("the emotion band", nb == p2)
end

do
  local near, far, wide = ent(9000), ent(12000), ent(20000)
  rows = { row(far, "destroy"), row(near, "hate"), row(wide, "destroy", nil, nil, true) }
  local list, pick = T.available(A, me, {})
  check("beyond 10,000 units a row is out, unless it is not range-limited", #list == 2 and pick == wide)
  local narrow = T.relations(A, me, { range = 9500 })
  check("a source game's narrower range", #narrow == 2 and narrow[1].entity == near)
  near.pos.z = 5000
  A.flat_distance = function(e, t) return math.abs(t.pos.x - e.pos.x) end
  local distance = A.distance
  A.distance = function(e, t) return math.sqrt((t.pos.x - e.pos.x) ^ 2 + (t.pos.z - e.pos.z) ^ 2) end
  check("flat: the range on the ground plane", #T.relations(A, me, { range = 9500, flat = true }) == 2 and
        #T.relations(A, me, { range = 9500 }) == 1)
  A.distance = distance
  near.pos.z = 0
end

do
  local a, b2 = ent(100), ent(200)
  rows = { row(a, "destroy", "suspected"), row(b2, "destroy", "confirmed") }
  local _, pick = T.available(A, me, { awareness_min = "AIAWARE_CONFIRMED" })
  check("the awareness band", pick == b2)
  b2.off = true
  local list = T.relations(A, me, { awareness_min = "AIAWARE_CONFIRMED", filterOutOffLimits = true })
  check("filterOutOffLimits drops a target the demon may not reach", #list == 0)
  check("ambientOnly admits nothing for a demon without ambient social behaviour", #T.relations(A, me, { ambientOnly = true }) == 0)
  b2.dead = true
  check("a dead entity is no relation", #T.relations(A, me, {}) == 1)
end

do
  local t = ent(100)
  rows = { row(t, "destroy", "lost") }
  check("holds: an enemy out of sight is still held", T.holds(A, me, t, T.COMBAT))
  rows = { row(t, "neutral") }
  check("holds: not once the relation is no longer hostile", not T.holds(A, me, t, T.COMBAT))
  check("holds: nothing held without an enemy", not T.holds(A, me, nil, T.COMBAT))
end

-- an entity at no measurable point: 2016 measures the pick's square in a float against FLT_MAX, so such a row
-- counts as a relation but is never picked, and a bucket holding only such rows gives no pick at all
do
  local player = ent(800, true)
  for _, where in ipairs({ { "an infinite point", math.huge }, { "a NaN point", 0 / 0 }, { "a point whose square overflows a float", 2e19 } }) do
    local odd = ent(where[2])
    rows = { row(odd, "destroy_at_all_costs", nil, nil, true), row(player, "destroy") }
    local list, pick = T.available(A, me, {})
    check("an entity at " .. where[1] .. " counts as a relation but is never picked", #list == 2 and pick == nil)
    rows = { row(odd, "destroy", nil, nil, true), row(player, "destroy") }
    local _, p2 = T.available(A, me, {})
    check("a measurable row of the same emotion is picked over one at " .. where[1], p2 == player)
  end
  rows = { row(ent(1e18), "destroy", nil, nil, true) }
  local _, far = T.available(A, me, {})
  check("a far row whose float square still fits is picked, as the engine picks it", far ~= nil)
  check("measurable: finite and its square below FLT_MAX", T.measurable(800) and not T.measurable(math.huge)
        and not T.measurable(0 / 0) and not T.measurable(nil) and not T.measurable(2e19))
end

do
  rows = {}
  local none = {}
  for k, v in pairs(A) do none[k] = v end
  none.relations = nil
  local list, pick = T.available(none, me, {})
  check("nil from ai:relations gives no candidates", #list == 0 and pick == nil)
end

do
  local bot, prop, mate = ent(100, true), ent(10), ent(20)
  prop.prop, mate.friendly = true, true
  rows = { row(prop, "destroy"), row(mate, "destroy"), row(bot, "destroy") }
  rows[3].awareness, bot.aware = nil, "confirmed"
  local list, pick = T.available(A, me, T.COMBAT)
  check("actor, team disposition and per-target awareness override stale rows", #list == 1 and pick == bot)
  bot.neutral = true
  check("unassigned actors require independent hostility", not T.holds(A, me, bot, T.COMBAT))
  me.side = "TEAM_ONE"
  check("team mode follows the team-aware result", T.holds(A, me, bot, T.COMBAT))
  me.side = nil
  bot.yaw = 180
  check("aim uses the player's view and local bounds", T.aimed_at(A, me, bot))
  bot.yaw = 90
  check("aim outside the cone is rejected", not T.aimed_at(A, me, bot))
  bot.weapon = "mods/example/weapon/player/coop/loadout/combat_shotgun_mp_base"
  check("a misleading mod name supplies no tags", T.weapon_tags(bot) == nil)
  bot.tags = "MELEE RANGE_SHORT"
  check("explicit weapon metadata supplies exact tags", T.has_offensive_capabilities(bot, "MELEE", "RANGE")
        and not T.has_offensive_capabilities(bot, "RANGE", nil))
  bot.weapon, bot.tags = "weapon/player/coop/loadout/pistol_mp_base", nil
  check("stock tags use exact equipped decls", T.has_offensive_capabilities(bot, "DPS_LOW", "MELEE"))
  bot.weapon = "weapon/player/coop/loadout/plasma_rifle_sp_stun_mastered"
  check("stock variants have explicit tags", T.has_offensive_capabilities(bot, "RANGE_MID DPS_MID", "MELEE"))
  bot.tags = "RANGE_SHORT MELEE"
  check("pickup metadata overrides stock tags", T.has_offensive_capabilities(bot, "MELEE", "DPS_MID"))
  check("non-player actors have no player weapon", T.weapon_tags(me) == nil)
end

print(string.format("%d cases, %d passed, %d failed", cases, cases - failed, failed))
os.exit(failed == 0 and 0 or 1)
