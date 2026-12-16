-- Ordered transitions for one spawn. A step can have below (HP fraction),
-- wounds (names), condition(e, state), and sync (started name or true).
-- Sync steps need fresh wound or condition evidence during that interaction.
local P = {}
local states = setmetatable({}, { __mode = "k" })
local partners = setmetatable({}, { __mode = "kv" })

local function field(e, key)
  if not e or not e.get then return nil end
  local ok, value = pcall(e.get, e, key)
  if ok then return value end
end

function P.clear(e)
  local cast = states[e] and states[e].cast
  if cast and cast.player and partners[cast.player] == e then partners[cast.player] = nil end
  states[e] = nil
end

function P.peek(e)
  local s = states[e]
  if s and e.spawn_id and s.generation ~= e:spawn_id() then
    P.clear(e)
    return nil
  end
  return s
end

function P.begin(e, steps)
  local s = { generation = e.spawn_id and e:spawn_id(), index = 1, steps = steps or {}, wounds = {} }
  states[e] = s
  return s
end

function P.of(e)
  return P.peek(e) or P.begin(e)
end

function P.mark(e, name)
  local s = P.of(e)
  if s.wounds[name] then return end
  s.wounds[name] = true
  if s.cast and not s.cast.ended then s.cast.opened[name] = true end
end

local function sample(e, s)
  local step = s.steps[s.index]
  if step and step.wounds and e.wounds_open then
    for _, name in ipairs(e:wounds_open() or {}) do P.mark(e, name) end
  end
end

function P.below(e, fraction)
  local hp, max = e:health(), e:max_health()
  return hp ~= nil and max ~= nil and max > 0 and hp < fraction * max
end

function P.sync_start(e, player, sync, name)
  local s = P.peek(e)
  if not s then return end
  if player then
    local previous = partners[player]
    if previous and previous ~= e then P.cancel(previous) end
    partners[player] = e
  end
  sample(e, s)
  local step = s.steps[s.index]
  s.cast = { player = player, sync = sync, opened = {}, index = s.index,
             name = name or field(sync, "startedSyncName") or (sync and sync.definition and sync:definition()) }
  if step and step.condition then s.cast.prior = step.condition(e, s) end
end

-- The native end notification precedes participant and camera release.
function P.sync_end(e, player, sync, cancelled)
  local s = P.peek(e)
  local cast = s and s.cast
  if not cast or cast.ended or cast.player ~= player or cast.sync ~= sync then return end
  sample(e, s)
  local step = s.steps[s.index]
  if step and step.condition and not cast.prior then cast.changed = step.condition(e, s) end
  cast.ended, cast.cancelled = true, cast.cancelled or cancelled == true
  if player and partners[player] == e then partners[player] = nil end
end

function P.cancel(e)
  local s = P.peek(e)
  if s and s.cast then s.cast.cancelled = true end
end

local function participating(e)
  if not e or not e.sync_partner then return false end
  local target, _, sync = e:sync_partner()
  return target ~= nil or sync ~= nil
end

function P.busy(e)
  local s = P.peek(e)
  local cast = s and s.cast
  if cast and ((not cast.ended and not cast.cancelled) or field(cast.sync, "isCurrentlyWorking") == true
      or field(cast.player, "inInteractionView") == true or participating(cast.player)) then return true end
  return field(e, "aiVolatile.playingSync") == true or participating(e)
end

local function ready(e, s, step, cast)
  local fresh = false
  for _, name in ipairs(step.wounds or {}) do
    if not s.wounds[name] then return false end
    if cast and cast.opened[name] then fresh = true end
  end
  if step.condition then
    if not step.condition(e, s) then return false end
    if cast and cast.changed then fresh = true end
  end
  if step.below and not P.below(e, step.below) then return false end
  if not step.sync then return true end
  return cast and cast.index == s.index and cast.ended and not cast.cancelled and fresh
      and (step.sync == true or step.sync == cast.name)
end

--- Consume a completed cast exactly once, including a failed attempt.
function P.update(e)
  local s = P.peek(e)
  if not s or not e:alive() then
    if s then s.cast = nil end
    return false
  end
  local step, cast = s.steps[s.index], s.cast
  if not step and not cast then return false end
  sample(e, s)
  if P.busy(e) then return false end
  s.cast = nil
  if not step or not ready(e, s, step, cast) then return false end
  s.index = s.index + 1
  return true
end

function P.nonlethal(e)
  local s = P.peek(e)
  local step = s and s.steps[s.index]
  return step ~= nil and (step.nonlethal == true or (step.sync and step.nonlethal ~= false) or false)
end

-- Only bound actors and explicit phase users have state. The two native end
-- flags are opaque, so neither is used as evidence of a successful phase.
if not (net and net.is_client and net.is_client()) and on and on.sync_start and on.sync_end then
  on.sync_start("enemy_phase.start", function(player, target, sync)
    if target then P.sync_start(target, player, sync) end
  end)
  on.sync_end("enemy_phase.end", function(player, target, _, _, sync)
    if target then
      P.sync_end(target, player, sync)
    elseif partners[player] then
      -- A disappearing participant can leave EndSync without a partner.
      -- Release the latch after the camera returns, without granting credit.
      P.cancel(partners[player])
      partners[player] = nil
    end
  end)
end

return P
