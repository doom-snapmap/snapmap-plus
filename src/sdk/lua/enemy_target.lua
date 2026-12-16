-- enemy_target.lua: who a demon fights, chosen as DOOM 2016's own demons choose (the Enemy SDK's generic tier). It
-- reproduces the condition Shared_SocialRelationAvailable (VK 0x1405F4930) that the engine's state machines use and a
-- scripted demon never runs: rows from ai:relations() (senses' GetRelations VK 0x1404AAA30 / GL 0x1404A91B0) whose
-- respect, emotion and awareness lie in the bands and within 10,000 units, then playersOnly / noPlayers filters and
-- the nearest of the most hostile emotion (VK 0x1404AAD10 / GL 0x1404A9490, distance squared in single precision).
-- Band defaults are the class's constructor (VK 0x141302930); a source game's condition may narrow range and flat.

local T = {}

T.RANGE = 10000          -- GetRelations' distance, units (Eternal's class: 190.48 m, the same)

-- 2016's enums (enumvals: socialRespect_t, socialEmotion_t, aiAwareness_t), by the words ai:relations() answers.
-- destroy_priority (a newer idTech emotion) shares destroy's combat hostility rank rather than falling through to max.
T.RESPECT = { min = 0, peon = 1, minion = 2, peer = 3, leader = 4, worship = 5, max = 6 }
T.EMOTION = { min = 0, terrified = 1, fear = 2, wary = 3, destroy_at_all_costs = 4, destroy = 5,
              destroy_priority = 5, hate = 6, anger = 7, dislike = 8, annoyed = 9, neutral = 10,
              friendly = 11, squadmate = 12, partner = 13, max = 14 }
T.AWARE = { unaware = 0, lost = 1, suspected = 2, confirmed = 3, max = 4 }

-- The band a demon fights in: 2016's own entry into combat (behavior_shared, shared_combat_check1: any respect,
-- EMOTION_DESTROY_AT_ALL_COSTS..EMOTION_DISLIKE, at AIAWARE_CONFIRMED).
T.COMBAT = { minEmotion = "EMOTION_DESTROY_AT_ALL_COSTS", maxEmotion = "EMOTION_DISLIKE",
             awareness_min = "AIAWARE_CONFIRMED" }
-- The band the generic tier gives a demon its first enemy in: the combat band, where an entity the demon sees now
-- (A.can_see: sight state, seen within the last second, a clear line) counts as confirmed. Relation rows and
-- awareness are refreshed only in turns and by events (senses update VK 0x1404AE3C0) and nothing forces a scripted
-- demon's awareness in single player, so a hostile it sees is engaged at once.
T.FIND = { minEmotion = "EMOTION_DESTROY_AT_ALL_COSTS", maxEmotion = "EMOTION_DISLIKE",
           awareness_min = "AIAWARE_CONFIRMED", sight_confirms = true }

local function word(name, prefix)
  if type(name) ~= "string" then return nil end
  return (name:gsub("^" .. prefix, "")):lower()
end

local function rank(tbl, name, prefix, default)
  local w = word(name, prefix)
  local v = w and tbl[w]
  if v == nil then return default end
  return v
end

--- The condition's bands as numbers: { r0, r1, e0, e1, a0, a1 }.
function T.band(p)
  p = p or {}
  return {
    rank(T.RESPECT, p.minRespect, "RESPECT_", T.RESPECT.min), rank(T.RESPECT, p.maxRespect, "RESPECT_", T.RESPECT.max),
    rank(T.EMOTION, p.minEmotion, "EMOTION_", T.EMOTION.min), rank(T.EMOTION, p.maxEmotion, "EMOTION_", T.EMOTION.max),
    rank(T.AWARE, p.awareness_min, "AIAWARE_", T.AWARE.unaware), rank(T.AWARE, p.awareness_max, "AIAWARE_", T.AWARE.max),
  }
end

local function rows_of(A, e)
  if A.relations then return A.relations(e) end
  return e:relations()
end
T.rows_of = rows_of

-- Disposition is defined only for actors. The team test governs team play,
-- while an unassigned actor also needs the independent hostility test.
local function assigned(team)
  return team ~= nil and team ~= "TEAM_NONE"
end

--- Cooperation requires both current team agreement and friendly disposition.
function T.is_ally(e, x)
  if not e or not x or e == x or not e:alive() or not x:alive() then return false end
  local a, b = e:team(), x:team()
  if (assigned(a) or assigned(b)) and a ~= b then return false end
  return e:disposition(x) == "friendly"
end

function T.hostile(e, x)
  if not e or not x or e == x or not x:alive() then return false end
  -- An MP equipment hologram is animated, not an Actor. It can only
  -- qualify through a sensed hostile row and never through Actor slots.
  local known, class = pcall(function() return x:class() end)
  if known and class == "idHologram" then
    if assigned(e:team()) and e:team() == x:team() then return false end
    for _, r in ipairs(e:relations() or {}) do
      local emotion = T.EMOTION[r.emotion]
      if r.entity == x and emotion and emotion >= T.EMOTION.destroy_at_all_costs
          and emotion <= T.EMOTION.dislike then return true end
    end
    return false
  end
  local disposition, hostile, available = e:disposition(x)
  if disposition ~= "hostile" or available == false or x:team() == "TEAM_SPECTATOR" then return false end
  local team = e:team()
  if assigned(team) then return team ~= x:team() end
  return hostile == true
end

local function admitted(e, x, emotion, A)
  -- A replay may supply social rows for plain records with no Actor
  -- methods. Live handles always have disposition and must recheck it.
  if type(e) == "table" and not e.disposition and A and A.alive then
    return A.alive(x)
  end
  if emotion >= T.EMOTION.destroy_at_all_costs and emotion <= T.EMOTION.dislike then return T.hostile(e, x) end
  if emotion >= T.EMOTION.friendly then return T.is_ally(e, x) end
  return x:alive() and e:disposition(x) ~= nil
end

-- A player can respawn on the same handle. Do not spend a previous life's
-- confirmation until this observer has seen the player again.
local lives = setmetatable({}, { __mode = "k" })

function T.lost(e, x)
  local seen = lives[e]
  if seen and seen[x] ~= nil then seen[x] = false end
end

local function fresh(A, e, r)
  local x = r.entity
  local life = r.life or 0
  local seen = lives[e]
  if not seen then
    seen = setmetatable({}, { __mode = "k" })
    lives[e] = seen
  end
  if seen[x] ~= nil and seen[x] ~= life and not (A.can_see and A.can_see(e, x)) then return false end
  seen[x] = life
  return true
end

--- The relations of demon e that condition p admits: { { entity, respect, emotion, awareness, distance }, ... } with
-- numbers for the words.
function T.relations(A, e, p)
  p = p or {}
  local b = T.band(p)
  local out = {}
  if p.ambientOnly then return out end     -- 2016: only a demon whose behaviour runs its ambient social behaviour
  for _, r in ipairs(rows_of(A, e) or {}) do
    local x = r.entity
    local respect, emotion = T.RESPECT[r.respect], T.EMOTION[r.emotion]
    if x ~= nil and x ~= e and respect and emotion and respect >= b[1] and respect <= b[2]
        and emotion >= b[3] and emotion <= b[4] and admitted(e, x, emotion, A) then
      local aware = T.AWARE[r.awareness or e:awareness(x) or "unaware"] or 0
      local d = p.flat and A.flat_distance and A.flat_distance(e, x) or A.distance(e, x)
      local in_range = r.unlimited or (type(d) == "number" and d < (p.range or T.RANGE))
      local player = (A.is_player or x.is_player)(x)
      if in_range and not (p.playersOnly and not player) and not (p.noPlayers and player)
          and (not player or emotion < T.EMOTION.destroy_at_all_costs or emotion > T.EMOTION.dislike
               or fresh(A, e, r))
          and ((aware >= b[5] and aware <= b[6]) or (p.sight_confirms and A.can_see and A.can_see(e, x)))
          and not (p.filterOutOffLimits and A.off_limits and A.off_limits(e, x)) then
        out[#out + 1] = { observer = e, adapter = A, entity = x, respect = respect, emotion = emotion,
                          awareness = aware, distance = d }
      end
    end
  end
  return out
end

-- 2016 starts the pick's best at FLT_MAX (VK 0x1404AAD10) and only a smaller squared distance replaces it, so a row
-- whose entity is at no measurable point (NaN, infinite, or a square past a float) is never picked but still counts
-- as a relation. Only a row with no range (r.unlimited) can be unmeasurable: a ranged row fails the range first.
local FLT_MAX = 3.4028234663852886e38
local function measurable(d) return type(d) == "number" and d == d and d * d < FLT_MAX end
T.measurable = measurable

--- 2016's pick among admitted relations: the nearest measurable row of the most hostile emotion present, or nil.
-- The most hostile emotion counts whether or not its rows are measurable, so a bucket of only unmeasurable rows gives
-- no pick (it does not give way to a less hostile one).
function T.pick(list, observer)
  local worst, best
  for _, r in ipairs(list) do
    local e = observer or r.observer
    if not e or admitted(e, r.entity, r.emotion, r.adapter) then
      if not worst or r.emotion < worst then worst, best = r.emotion, nil end
      if r.emotion == worst and measurable(r.distance) and (not best or r.distance < best.distance) then best = r end
    end
  end
  return best and best.entity or nil
end

--- The condition evaluated: the admitted relations and the pick.
function T.available(A, e, p)
  local list = T.relations(A, e, p)
  return list, T.pick(list)
end

--- true when demon e still holds t in condition p's respect and emotion bands (awareness aside: a demon keeps an
-- enemy it has lost sight of, and DOOM 2016's search takes over from there).
function T.holds(A, e, t, p)
  if not admitted(e, t, T.EMOTION.destroy, A) then return false end
  local q = {}
  for k, v in pairs(p or {}) do q[k] = v end
  q.awareness_min, q.awareness_max, q.filterOutOffLimits = nil, nil, nil
  for _, r in ipairs(T.relations(A, e, q)) do
    if r.entity == t then return true end
  end
  return false
end

local function entity_forward(A, t)
  if A and A.forward then
    local f = A.forward(t)
    if f then return f end
  end
  if t:is_player() then
    local view = t:view_angles()
    if view then return physics.angle_vectors(view) end
  end
  local axis = t:axis()
  return axis and axis.forward
end

local function entity_center(A, e)
  local pos = A and A.position and A.position(e) or e:position()
  if not pos then return nil end
  local mins, maxs = e:bounds()
  if mins then return pos + (mins + maxs) * 0.5 end
  return physics.vec3(pos.x, pos.y, pos.z)
end

--- true and angle in degrees when target is aiming within cone_deg (default 15) of e.
function T.aimed_at(A, e, target, cone_deg)
  if not e or not target then return false, nil end
  local f = entity_forward(A, target)
  local tp = entity_center(A, target)
  local ep = entity_center(A, e)
  if not f or not tp or not ep then return false, nil end
  local delta = ep - tp
  f = physics.vec3(f.x, f.y, f.z)
  local d, fl = delta:length(), f:length()
  if d < 1e-4 or fl < 1e-4 then return false, nil end
  local cos_a = math.max(-1, math.min(1, delta:dot(f) / (d * fl)))
  local deg = math.deg(math.acos(cos_a))
  return deg <= (cone_deg or 15), deg
end

local aim_watch = setmetatable({}, { __mode = "k" })

--- Continuous seconds that `target` has been aiming within `cone_deg` (default 15) of `e`.
function T.aimed_duration(A, e, target, now, cone_deg)
  if not e or not target or type(now) ~= "number" then return 0 end
  local aimed = T.aimed_at(A, e, target, cone_deg)
  local st = aim_watch[e]
  if not aimed then
    if st then st.target = nil; st.since = nil end
    return 0
  end
  if not st or st.target ~= target or not st.since or now < st.since then
    aim_watch[e] = { target = target, since = now }
    return 0
  end
  return now - st.since
end

-- Explicit pickup metadata also works for mod weapons. Only exact stock
-- definitions have built-in tags. A similarly named mod may play differently.
local stock = {}
local function loadout(tags, names)
  for _, name in ipairs(names) do stock["weapon/player/coop/loadout/" .. name] = tags end
end
loadout("RANGE_SHORT MELEE", { "fists", "fists_berserk", "chainsaw_mp_base" })
loadout("RANGE_SHORT DPS_HIGH HIGH_SPREAD", {
  "combat_shotgun_mp_base", "super_shotgun_mp_base", "combat_shotgun_sp_burst", "combat_shotgun_sp_burst_mastered",
})
loadout("RANGE_SHORT DPS_HIGH HIGH_SPREAD EXPLOSIVE", {
  "combat_shotgun_mp_pop_rockets", "combat_shotgun_mp_pop_rockets_mastered",
})
loadout("RANGE_MID DPS_LOW", { "pistol_mp_base" })
loadout("RANGE_MID RANGE_LONG DPS_MID", {
  "heavy_assault_rifle_mp_base", "heavy_assault_rifle_mp_zoom", "heavy_assault_rifle_mp_zoom_mastered",
  "heavy_assault_rifle_sp_detonate", "heavy_assault_rifle_sp_detonate_mastered",
  "plasma_rifle_mp_base", "plasma_rifle_mp_field", "plasma_rifle_sp_stun", "plasma_rifle_sp_stun_mastered",
  "flare_rifle_mp_burn",
})
loadout("RANGE_MID RANGE_LONG DPS_HIGH", { "chaingun_mp_base", "chaingun_mp_gatling" })
loadout("RANGE_MID RANGE_LONG DPS_HIGH SLOW EXPLOSIVE", { "rocket_launcher_mp_base", "rocket_launcher_mp_detonate" })
loadout("RANGE_LONG DPS_HIGH", {
  "gauss_rifle_mp_base", "gauss_rifle_sp_charged_sniper", "vortex_rifle_mp_charge", "static_cannon_mp_base",
})
loadout("RANGE_LONG DPS_HIGH SLOW EXPLOSIVE", { "bfg_mp_base" })
loadout("RANGE_SHORT RANGE_MID DPS_MID", { "lightning_gun_mp_chain" })

function T.weapon_tags(target)
  if not target or not target:is_player() or not target:alive() then return nil end
  local name = target:active_weapon()
  if not name then return nil end
  local tags = target:weapon_prop("offensive_capabilities")
  if type(tags) == "string" then return tags end
  return stock[name:lower()]
end

--- True when `target`'s equipped weapon satisfies all `require_str` tags and none of `exclude_str`.
function T.has_offensive_capabilities(target, require_str, exclude_str)
  local tags = T.weapon_tags(target)
  local padded = tags and (" " .. tags .. " ") or ""
  if require_str and require_str ~= "" then
    if not tags then return false end
    for token in require_str:gmatch("%S+") do
      if not padded:find(" " .. token .. " ", 1, true) then return false end
    end
  end
  if exclude_str and exclude_str ~= "" and tags then
    for token in exclude_str:gmatch("%S+") do
      if padded:find(" " .. token .. " ", 1, true) then return false end
    end
  end
  return true
end

return T
