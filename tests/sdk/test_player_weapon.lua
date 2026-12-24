-- Exercise the public kits with the same names available to api = 1 scripts.
local here = arg[0]:match("^(.*)[/\\][^/\\]*$") or "."
package.path = here .. "/?.lua;" .. (os.getenv("SNAPMAP_SDK_LUA") or here .. "/../../src/sdk/lua") .. "/?.lua;" .. package.path
physics = require("sdk_physics")
local vec = physics.vec3
local cases, clock = 0, 0
local function check(name, ok)
  assert(ok, name)
  cases = cases + 1
end
function now() return clock end

local hooks, keys = {}, {}
on = {}
for _, kind in ipairs({ "camera", "player_move", "hud_paint", "weapon_fire", "weapon_deploy",
                        "before_weapon_holster", "before_player_input" }) do
  on[kind] = function(key, fn)
    assert(not hooks[kind])
    hooks[kind], keys[kind] = fn, key
  end
end
function on.unhook(kind, key)
  assert(hooks[kind] and keys[kind] == key)
  hooks[kind], keys[kind] = nil, nil
end

local ply = { pos = vec(0,0,0) }
local client, viewer, hidden = false, ply, false
net = { is_client = function() return client end }
player = { local_player = function() return viewer end }
ui = { hide_widget = function(widget, hide)
  assert(widget == "reticle" and hidden ~= hide)
  hidden = hide
end }
function ply:position() return self.pos end
function ply:set_water_level(level) self.level = level end

local kit = require("player")
check("right strafe uses the view basis", math.abs(kit.input_dir_yaw(90, 0, 1)) < 0.001)
check("zero input keeps yaw", kit.input_dir_yaw(195, 0, 0) == -165)
function physics.trace(a, b, opts)
  assert(a.x == 0 and a.y == -8 and a.z == 3 and b.x == -100 and opts.ignore == ply)
  return { fraction = 0.5 }
end
local cam = kit.third_person_camera({ distance = 100, right = 8, up = 3, wall_pad = 5, fov = 80 })
local view = { origin = ply.pos, angles = { pitch = 0, yaw = 0, roll = 0 } }
local result = hooks.camera(ply, view)
check("collision shortens the camera arm", result.origin:distance(vec(-45,-8,3)) == 0)
check("camera preserves view angles", result.angles == view.angles and result.drawviewer and result.fov == 80)
cam:disable()
check("disabled camera leaves view alone", hooks.camera(ply, view) == nil)
cam:remove()

local enters, exits = 0, 0
local water = kit.water_volume({
  mins = vec(-1,-1,-1), maxs = { 1, 1, 2 }, surface_band = 4,
  on_enter = function(e) assert(e == ply); enters = enters + 1 end,
  on_exit = function(e) assert(e == ply); exits = exits + 1 end,
})
hooks.player_move(ply)
hooks.player_move(ply)
check("one water entry at half depth", enters == 1 and water.is_inside() and ply.level == 0.5)
ply.pos = vec(0,0,3)
hooks.player_move(ply)
check("water exit clears level", exits == 1 and not water.is_inside(ply) and ply.level == 0)
ply.pos = vec(0,0,2)
hooks.player_move(ply)
check("surface is inclusive", enters == 2 and ply.level == 0.45)
water.remove()
check("water cleanup while submerged", ply.level == 0 and next(hooks) == nil)

local marker = require("hud").world_marker({ target = ply, offset = { 1, 2, 3 } })
local drawn
function ui.world_to_screen(pos)
  assert(pos:distance(vec(1,2,5)) == 0)
  return 15, 25, true
end
hooks.hud_paint({ circle = function(x, y) drawn = x == 15 and y == 25 end })
marker:remove()
check("world marker projects a typed offset and detaches", drawn and next(hooks) == nil)

local weapon = require("weapon")
local name, target, hit = "weapon/player/example", {}, nil
function ply:active_weapon() return name end
function ply:weapon_muzzle_pos(slot)
  assert(slot == 1)
  return self.pos, vec(1,0,0)
end
function target:damage_hit(opts) hit = opts; return true end
function physics.trace(a, b, opts)
  assert(a == ply.pos and b:distance(vec(32,0,2)) == 0 and opts.ignore == ply and opts.radius == 2)
  return { entity = target, point = vec(8,0,2), fraction = 0.25 }
end
local shots, paints = 0, 0
local spec = {
  cooldown = 1,
  primary_fire = function(e, def, info, handle)
    assert(def == name and info and handle)
    shots = shots + 1
    return false
  end,
}
local gun = weapon.register(name, spec)
check("primary-only registration", hooks.weapon_fire and not hooks.weapon_deploy and not hooks.hud_paint)
check("primary suppresses stock fire", hooks.weapon_fire(ply, name, {}) == false and shots == 1)
hooks.weapon_fire(ply, name, {})
check("cooldown rejects a second shot", shots == 1)
hooks.weapon_fire({}, name, {})
check("co-op player has a separate cooldown", shots == 2)
clock = 1
hooks.weapon_fire(ply, name, {})
check("cooldown expires on the game clock", shots == 3)
local opts = { slot = 1, range = 32, radius = 2, amount = 7, ignore = ply }
local tr = gun:hitscan(ply, opts)
check("muzzle trace lands a combat hit", tr.landed and hit.attacker == ply and hit.inflictor == ply
      and hit.amount == 7 and hit.point == tr.point and hit.dir == tr.forward)
check("trace options stay out of damage_hit", not hit.range and not hit.radius and not hit.slot and not hit.ignore
      and opts.range == 32 and opts.ignore == ply)
gun:unregister()
check("only installed hooks removed", next(hooks) == nil)

client = true
spec.reticle = function(_, e, ctx) assert(e == ply and ctx.weapon == name); paints = paints + 1 end
spec.secondary_fire = function() error("unexpected client fire") end
local client_gun = weapon.register(name, spec)
hit = nil
check("client cannot trace a shot or apply a hit", not client_gun:hitscan(ply, opts)
      and not client_gun:damage_hit(ply, target, opts) and not weapon.damage_hit(target, opts) and not hit)
check("client installs only presentation", hooks.hud_paint and not hooks.weapon_fire and not hooks.weapon_deploy
      and not hooks.before_weapon_holster and not hooks.before_player_input)
hooks.hud_paint({})
check("local reticle hides stock reticle", paints == 1 and hidden)
viewer = nil
hooks.hud_paint({})
check("no local player restores stock reticle", paints == 1 and not hidden)
viewer = ply
hooks.hud_paint({})
client_gun:unregister()
check("unregister restores reticle and clears hooks", paints == 2 and not hidden and next(hooks) == nil)
client = false
local ball = {pos=vec(320,32,0)}
function ball:exists() return not self.gone end
function ball:is_player() return false end
function ball:is_projectile() return true end
function ball:bounds() return vec(-1,-1,-1),vec(1,1,1) end
function ball:position() return self.pos end
function ball:velocity() return vec(-3000,0,0) end
function ball:remove() self.gone=true; return true end
function ply:exists() return true end
function ply:alive() return true end
function ply:launch(round,point,v)
  check("return uses player launch", round=="reflected" and point.x<320 and point.x>90 and v.x==900)
  return "shot"
end
function physics.entities_near() return {ply,ball} end
function physics.trace() return nil end
function physics.trace_box() return nil end
local beam = weapon.tractor_beam({speed=900,round=function(e) return "reflected" end})
local eye, aim = vec(0,0,0),vec(1,0,0)
check("no capture behind user", not beam:find(ply,eye,aim*(-1)))
local target=beam:find(ply,eye,aim)
client = true
check("client cannot acquire or consume a shot", not beam:find(ply,eye,aim)
      and not beam:catch(ply,target,0) and not ball.gone)
client = false
local other = {exists=function() return true end, is_player=function() return true end}
check("a fabricated claim cannot capture a player", not beam:catch(ply,{entity=other},0))
local grip=beam:catch(ply,target,0)
check("single claim consumes original shot", ball.gone and grip and not beam:catch(ply,target,0))
local other_beam = weapon.tractor_beam()
check("another beam cannot throw a held shot", not other_beam:release(grip,aim))
client = true
check("client cannot move or throw a held shot", not beam:hold(grip,eye,aim,.1) and not beam:release(grip,aim))
client = false
check("inertial hold", beam:hold(grip,eye,aim,.1).x < 300)
check("one return only", beam:release(grip,aim)=="shot" and not beam:release(grip,aim))
ball.gone = false
local second = beam:catch(ply,beam:find(ply,eye,aim),0)
function ply:alive() return false end
check("losing the owner drops the grip", second and not beam:hold(second,eye,aim,.1))
function ply:alive() return true end
check("a later life cannot launch the old shot", not beam:release(second,aim))

-- Incoming chest-aimed projectile (-30z below eye) inside shooter's outer AABB is caught cleanly,
-- while off-axis props at the same lateral offset stay unselected.
local chest_ball = {pos=vec(50,0,-30)}
function chest_ball:exists() return not self.gone end
function chest_ball:is_player() return false end
function chest_ball:is_projectile() return true end
function chest_ball:bounds() return vec(-1,-1,-1),vec(1,1,1) end
function chest_ball:position() return self.pos end
function chest_ball:velocity() return vec(-650,0,-10) end
function chest_ball:remove() self.gone=true; return true end
local off_prop = {pos=vec(50,0,-30)}
function off_prop:exists() return true end
function off_prop:is_player() return false end
function off_prop:is_projectile() return false end
function off_prop:monster_type() return nil end
function off_prop:is_pushable() return true end
function off_prop:bounds() return vec(-4,-4,-4),vec(4,4,4) end
function off_prop:position() return self.pos end
function off_prop:velocity() return vec(0,0,0) end
local shooter_box = {monster_type=function() return 1 end}
function physics.entities_near() return {ply, off_prop, chest_ball} end
function physics.trace() return {fraction=0.8, entity=shooter_box} end
local found_chest = beam:find(ply, eye, aim)
check("chest-aimed projectile caught despite eye offset and shooter box", found_chest and found_chest.entity == chest_ball)
chest_ball.pos = vec(480, 150, 0)
check("far off-axis projectile outside cone is rejected", not beam:find(ply, eye, aim))
chest_ball.gone = true
check("off-axis prop keeps pinpoint picking cone", not beam:find(ply, eye, aim))
print(string.format("%d cases, %d passed, 0 failed", cases, cases))
