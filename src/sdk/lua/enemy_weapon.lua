-- enemy_weapon.lua: how a demon of the Enemy SDK holds and fires its weapon: W.equip, W.fire_mode and W.tick(e, dt)
-- once a frame to keep the aim focus on the enemy. It keeps no fire state: answers are read from the game's fire
-- control and orders are the game's own events. Once a demon holds a weapon, has an aim focus and is in a firing mode,
-- the engine pulls the trigger when its fire gate (CheckPullTrigger) passes, draws the burst from the weapon decl's
-- skillSettings and launches each projectile (on.projectile hears them); the decls supply firingInterval, maxRange,
-- the muzzle tag, and the aim and turn entries (W.hold says when the turn entry is missing).

local status = require("enemy_status")
local target_rule = require("enemy_target")
local W = {}

W.MODES = { "HOLDFIRE", "WEAPON_EXPLICIT_RELEASE", "WEAPON", "FIREWHENREADY", "SPRAYWHENREADY" }

local function memory(e)
  local s = e:data()
  s.weapon = s.weapon or {}
  return s.weapon
end

--- Put an item in the demon's hand: its decl name (as its startingInventory names it) or its
-- inventory index. Answers the hand the game put it in, "left" or "right".
function W.equip(e, item)
  local _, hand = e:equip(item)
  return hand
end

--- The engine's fire mode. W.fire_mode(e, "FIREWHENREADY") sets it (a name with or without the
-- AIFIREMODE_ prefix, or 0 to 4); W.fire_mode(e) answers the mode the script events set and the
-- mode the animation events set, as the game's names.
function W.fire_mode(e, mode)
  if mode == nil then
    local _, current, anim = e:fire_mode()
    return current, anim
  end
  return e:fire_mode(mode)
end

--- The engine's fire control pulls the trigger and draws the burst from the weapon decl (the game's
-- ae_aIPullTrigger path; a bare pullTrigger event would skip the fire control and a demon in the WEAPON
-- mode would release at once without a shot). With check = true the game's fire gate runs first and the trigger
-- is pulled only when it passes. Answers whether the trigger is held afterwards.
function W.pull(e, check)
  return e:pull_trigger(check and true or false)
end

--- The engine releases the trigger.
function W.release(e)
  e:release_trigger()
end

--- Pull (on) or release (not on). The shape the adapter's trigger has.
function W.trigger(e, on, check)
  if on then return W.pull(e, check) end
  W.release(e)
end

--- The trigger is held now: the weapon's own trigger state.
function W.pulled(e)
  return e:trigger_pulled()
end

--- The weapon's wait since its last burst has passed: the engine's own next-pull time against the
-- game clock.
function W.ready(e)
  return e:weapon_ready()
end

--- The engine's muzzle test: whether a shot along the barrel would pass through the sphere at the
-- aim focus point. test is "pull" (default), "firing" or "plain". Answers the engine's answer
-- (nil when this session cannot ask it) and a table of what it read: focus_valid, point, radius,
-- precision, require_muzzle, tracking, body_rotation.
function W.on_target(e, test)
  return e:muzzle_on_target(test)
end

--- The engine's aim focus: an entity (tracked, at the aim point named: "CENTER" when none is
-- given, "BEST" as the game's own focus on an enemy), a position (fixed) or nil (cleared). Without
-- a valid focus the engine's fire gate never passes.
local function focus(e, target, aim_point)
  if aim_point ~= nil and target and type(target) ~= "table" then e:focus(target, aim_point) else e:focus(target) end
end

function W.focus(e, target, aim_point)
  local m = memory(e)
  if status.native_control(nil, e) then m.suspended = true; return false end
  focus(e, target, aim_point)
  m.fixed = type(target) == "table" and target.x ~= nil
  m.focus, m.suspended = target, nil
  m.aim_point = aim_point
end

--- Stand the demon still the engine's way and let the engine turn it toward its focus: ends the
-- pending move, orders the engine's idle with a turn in place type ("RELAXED", "COMBAT" the
-- default, "INCOVER"). Answers true when the engine will turn it, else false and why.
function W.hold(e, turn)
  if status.native_control(nil, e) then return false, "native control" end
  return e:hold(turn)
end

--- What the engine holds for this demon's weapon, as one table: fire mode, animation fire mode,
-- trigger, wait over, aim focus, the muzzle test and its inputs. For a probe line.
function W.state(e)
  local _, mode, anim = e:fire_mode()
  local on, info = e:muzzle_on_target()
  info = info or {}
  return { mode = mode, anim_mode = anim, pulled = e:trigger_pulled(), ready = e:weapon_ready(),
           focus_valid = info.focus_valid, on_target = on, radius = info.radius, precision = info.precision,
           require_muzzle = info.require_muzzle, point = info.point }
end

--- Once a frame. The engine's aim focus tracks the entity it was given and nothing else, so when the
-- demon's enemy changes the focus follows it (unless the script gave a fixed point). Everything else
-- a frame brings (the pull, the burst, the release, the shots) is the engine's.
function W.suspend(e)
  memory(e).suspended = true
  if e:trigger_pulled() then e:release_trigger() end
end

function W.clear(e)
  local s = e:data()
  if s then s.weapon = nil end
end

function W.tick(e, dt)
  local m = memory(e)
  if status.native_control(nil, e) then m.suspended = true; return end
  if m.fixed then
    if m.suspended then focus(e, m.focus) end
  else
    local enemy = e:enemy()
    if enemy and e.disposition and not target_rule.hostile(e, enemy) then enemy = nil end
    if m.suspended or m.focus ~= enemy then
      focus(e, enemy, m.aim_point)
      m.focus = enemy
    end
  end
  m.suspended = nil
end

return W
