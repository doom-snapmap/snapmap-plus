-- Standalone contact and physics events. No game clock advances implicitly.
local here = arg[0]:match("^(.*)[/\\][^/\\]*$") or "."
package.path = here .. "/?.lua;" .. (os.getenv("SNAPMAP_SDK_LUA") or here .. "/../../src/sdk/lua") .. "/?.lua;" .. package.path
physics = require("sdk_physics")
local vec = physics.vec3
local world = require("world")
local cases, queries, time = 0, 0, 0
local function check(name, condition)
  assert(condition, name)
  cases = cases + 1
end

local hooks = {}
on = {}
for _, kind in ipairs({ "touch", "untouch", "entity_created", "entity_removed", "physics_update" }) do
  hooks[kind] = {}
  on[kind] = function(key, fn)
    assert(not hooks[kind][key])
    hooks[kind][key] = fn
    return true
  end
end
function on.unhook(kind, key, event_key)
  if kind == "event" then kind, key = key, event_key
  else assert(kind ~= "touch" and kind ~= "untouch") end
  assert(hooks[kind][key])
  hooks[kind][key] = nil
end
local function send(kind, ...)
  for _, fn in pairs(hooks[kind]) do fn(...) end
end
local tick
function every(seconds, fn)
  assert(seconds == 0.25 and tick == nil)
  tick = fn
  return { cancel = function() tick = nil end }
end
function now() return time end

local zero, half = vec(0,0,0), vec(4,4,4)
local function body(x)
  local e = { pos = vec(x,0,0) }
  function e:position() return self.pos end
  function e:bounds() return vec(-1,-1,-1), vec(1,1,1) end
  return e
end
local trigger, a, b, prop = body(0), body(2), body(12), body(3)
local scene = { a, b, prop }
function physics.overlap_box(center, extents, opts)
  queries = queries + 1
  local pos = center.pos or center
  local out = {}
  for _, e in ipairs(scene) do
    if e ~= center and (not opts or opts.ignore ~= e) and math.abs(e.pos.x-pos.x) <= extents.x + 1 then
      out[#out+1] = e
    end
  end
  return out
end

local enters, exits = 0, 0
local function entered(e, h) assert(h:contains(e)); enters = enters + 1 end
local function exited(e, h) assert(not h:contains(e)); exits = exits + 1 end
local vol = world.volume_watcher(trigger, half, {
  filter = function(e) return e ~= prop end, on_enter = entered, on_exit = exited,
})
check("initial overlap is synchronous and filtered", enters == 1 and vol:contains(a) and #vol:inside() == 1)
send("touch", trigger, a, 0)
send("touch", trigger, a, 0)
send("touch", trigger, a, 1)
send("touch", prop, b, 1)
send("touch", trigger, nil, 1)
send("touch", trigger, prop, 1)
send("physics_update", prop, 0.01, 1, true)
send("untouch", trigger, a, 0)
check("duplicate and unrelated touches, multiple clips", enters == 1 and exits == 0)
send("untouch", trigger, a, 1)
send("untouch", trigger, a, 1)
check("last clip exits once without polling", exits == 1 and queries == 1 and not tick)
vol:pause()
send("touch", trigger, a, 0)
check("pause ignores touches", enters == 1 and not vol:is_active())
vol:resume()
check("resume reseeds", enters == 2 and vol:is_active())
send("entity_removed", a)
check("removed occupant exits", exits == 2)
send("entity_created", a)
check("a spawn already inside enters", enters == 3)
vol:set_bounds(vec(12,0,0), half)
check("moving bounds reconciles membership", exits == 3 and enters == 4 and vol:contains(b))
b.pos = vec(30,0,0)
send("physics_update", b, 0.01, 1, true)
check("movement crosses a box without contacts", exits == 4)
b.pos = vec(17,0,0)
send("physics_update", b, 0.01, 2, true)
check("local bounds reach the box edge", enters == 5)
local before = queries
send("physics_update", b, 0.01, 3, true)
send("physics_update", a, 0.01, 4, false)
check("no repeat query for a steady member", queries == before)
vol:remove()
vol:remove()
vol:resume()
check("teardown is final and exits once", exits == 5 and not vol:is_active())

local dt
local first = world.volume_watcher(zero, half, {
  active = false, ignore = prop, interval = 0.25, on_stay = function(_, elapsed) dt = elapsed end,
})
check("inactive watchers start empty", #first:inside() == 0)
first:resume()
before = queries
time = 0.25
tick()
check("stay visits seeded members without polling", dt == time and queries == before and #first:inside() == 1)
time = 0.375
first:step()
check("manual step reconciles and reports elapsed stay time", dt == 0.125 and queries == before + 1)
local second = world.volume_watcher(trigger, half, { exit_on_remove = false, on_exit = exited })
first:remove()
check("independent keys and timer cleanup", not tick and next(hooks.touch) and second:contains(a))
send("entity_removed", trigger)
check("removing the trigger removes the watcher silently", not second:is_active() and exits == 5)
for kind, handlers in pairs(hooks) do check(kind .. " unhooked", next(handlers) == nil) end
print(string.format("%d cases, %d passed, 0 failed", cases, cases))
