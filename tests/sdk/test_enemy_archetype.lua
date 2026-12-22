-- Native methods are intentionally limited to the calls the classes use.
local here = arg[0]:match("^(.*)[/\\][^/\\]*$") or "."
package.path = here .. "/?.lua;" .. (os.getenv("SNAPMAP_SDK_LUA") or (here .. "/../../src/sdk/lua")) .. "/?.lua;" .. package.path
physics = require("sdk_physics")
local vec = physics.vec3
local t, next_id = 0, 0
function now() return t end
local function noop() end
entity = {all=function() return {} end}
local bindings, shield = {}, nil
on = {signal=noop, wire=noop, entity_created=noop, entity_removed=noop,
      before_damage=function(_,fn) assert(not shield); shield=fn end}
function on.enemy(def)
  local b, hooks = {frames={}}, {}
  bindings[def] = b
  for _,name in ipairs({"spawn","think","death","remove","pain","damage"}) do
    hooks[name] = function(_,fn) b[name]=fn end
  end
  function hooks.frame_event(_,name,fn) assert(not b.frames[name]); b.frames[name]=fn end
  return hooks
end

local enemy = require("enemy")
local arch = require("enemy_archetype")
local sm = require("enemy_snapmap")
local function actor(def, pos)
  next_id = next_id+1
  local e = {id=next_id, pos=pos or vec(0,0,0), hp=100, memory={}, shots={}, hooks=bindings[def]}
  function e:spawn_id() return self.id,true end
  function e:get() end
  function e:alive() return self.hp>0 end
  function e:is_player() return false end
  function e:data() return self.memory end
  function e:health() return self.hp end
  function e:max_health() return 100 end
  function e:position() return self.pos end
  function e:set_position(p) self.pos=p end
  function e:distance(x) return self.pos:distance(x.pos) end
  function e:bounds() return vec(-6,-6,-8),vec(6,6,8) end
  function e:yaw() return 0 end
  function e:angle_to(x) return math.deg(math.atan(x.pos.y-self.pos.y,x.pos.x-self.pos.x)) end
  function e:disposition() return "hostile",true end
  function e:team() return "TEAM_NONE" end
  function e:relations() return self.rows end
  function e:can_see() return not self.blocked end
  function e:set_enemy(x) self.target=x end
  function e:enemy() return self.target end
  function e:focus(x) self.aim=x end
  function e:face_body(x) self.faced=x end
  function e:move_to(p) self.goal=p; return true end
  function e:move_done() return self.goal==nil end
  function e:stop() self.goal=nil end
  function e:trigger_pulled() return false end
  function e:damage_hit(hit) self.hit=hit; self.hp=self.hp-hit.amount end
  function e:fire(decl,tag,x,spread) self.shots[#self.shots+1]={decl,tag,x,spread} end
  function e:launch(decl,tag,vel)
    local p = {decl=decl, tag=tag, vel=vel, set_gravity=function(self_p, g) self_p.grav = g end}
    self.launches = self.launches or {}
    self.launches[#self.launches+1] = p
    return p
  end
  function e:tag(name) return self.pos + vec(4,0,12) end
  function e:flight_traversal() return false end
  function e:flight_enabled(b) self.air=b end
  function e:ragdoll_gravity(k) self.gravity=k end
  function e:remove() self.gone=true end
  function e:summon(d,tag,bound)
    assert(d=="helper" and tag=="pad" and not bound)
    self.child=actor()
    return self.child
  end
  function e:current_animation() return "idle" end
  function e:think(dt) t=t+dt; self.hooks.think(self,dt) end
  function e:spawn(x)
    self.rows={{entity=x,respect="peer",emotion="hate",awareness="confirmed"}}
    self.hooks.spawn(self)
  end
  return e
end

local foe = actor(nil,vec(120,0,0))
local base = enemy.ground_class({standoff=30, attacks={{range=60, amount=13, frame=3, fps=10}}})
local guard = base:extend({shield={scale=0.1}})
guard:bind("guard")
base:bind("base")
local a, b = actor("guard"), actor("base")
a:spawn(foe)
b:spawn(foe)
a:think(0)
assert(a.goal.x==90 and a.aim==foe)
assert(shield(a,{attacker=foe})==0.1 and shield(b,{attacker=foe})==nil)
assert(not shield(a,{direction=vec(1,0,0)}) and not shield(a,{}))
foe.pos=vec(40,0,0)
a:think(0)
a:think(0.19)
assert(not foe.hit and not a.goal)
a:think(0.02)
assert(foe.hp==87 and foe.hit.attacker==a)
assert(base:state(b).fighter.action==nil)
a.hooks.remove(a)
assert(not shield(a,{attacker=foe}))
assert(arch.ground({traversals=false}).traversals==false and arch.flight({perch=true}).perch)
assert(arch.turret==arch.stationary)

do
  local salvo = {kind="projectile", decl="shot", tags={"left","right"},
                 frames={2,4,4,10}, fps=10, range=100}
  enemy.ground_class({attacks={salvo}}):bind("salvo")
  local shooter = actor("salvo")
  shooter:spawn(foe)
  shooter:think(0)
  shooter:think(0.11)
  assert(#shooter.shots == 1)
  shooter:think(0.21)
  assert(#shooter.shots == 3 and shooter.shots[2][2] == "right")
  shooter:think(0.57)
  assert(#shooter.shots == 3)
  shooter:think(0.02)
  assert(#shooter.shots == 4)
  shooter.hooks.remove(shooter)
  for _,frames in ipairs({{}, {0}, {3,2}, {1.5}}) do
    salvo.frames = frames
    assert(not pcall(function() enemy.ground_class({attacks={salvo}}):bind("bad") end))
  end
end

local ceiling = 64
function physics.trace(p,q,opts)
  assert(opts.ignore)
  if opts.mins then return end
  assert(opts.radius==6)
  if q.z>ceiling then return {position=vec(p.x,p.y,ceiling)} end
  if q.z<0 then return {position=vec(p.x,p.y,0)} end
end
local flyer = enemy.flight_class({fly_offset=96, clearance=4, orbit=40, standoff=25, fall_gravity=1.5})
flyer:bind("air")
local f = actor("air",vec(0,0,32))
f:spawn(foe)
f:think(0)
assert(f.goal.z==52 and f.goal.y==40)
ceiling=18
f:think(0.25)
assert(not f.goal)
ceiling=64
flyer:extend({fly_offset=-100}):bind("low")
local low = actor("low",vec(0,0,32))
low:spawn(foe)
low:think(0)
assert(low.goal.z==12)
f.hooks.death(f,{})
assert(f.air==false and f.gravity==1.5 and not enemy.state(f))

local turret = enemy.stationary_class({ambush={emerge_radius=50, emerge_duration=0.3}, yaw_limit=35,
  attacks={{kind="projectile",decl="orb",tag="muzzle",range=300,cue="fire",duration=0.5}}})
turret:bind("turret")
assert(enemy.turret_class == enemy.stationary_class)
local gun = actor("turret")
local reclaimed = 0
local gun_teleporting = 1
local gun_ready_on_spawn = false
local base_gun_get = gun.get
function gun:get(path)
  if path == "aiVolatile.isTeleportingIn" then return gun_teleporting end
  return base_gun_get and base_gun_get(self, path) or nil
end
function gun:reclaim(park)
  assert(park == true)
  reclaimed = reclaimed + 1
  return gun_ready_on_spawn
end
gun.rows = {}
gun.hooks.spawn(gun)
assert(reclaimed == 1, "stationary turret must attempt reclaim/park immediately on spawn callback")
gun_ready_on_spawn = true
gun.pos = vec(0,0,.875)
function gun:set_position() error("reset a settled turret") end
gun:think(0)
assert(reclaimed == 2 and enemy.suspended(gun) == "teleport" and enemy.state(gun).released == false,
  "stationary turret must finish parking while suspended in teleport-in window")
gun_teleporting = 0
gun:think(0)
assert(not enemy.suspended(gun))
gun.rows = {{entity=foe,respect="peer",emotion="hate",awareness="confirmed"}}
gun:think(0)
gun.hooks.frames.fire(gun,{})
assert(#gun.shots==0)
gun:think(0.31)
gun.hooks.frames.fire(gun,{})
gun.hooks.frames.fire(gun,{})
assert(#gun.shots==1 and gun.shots[1][2]=="muzzle" and gun.shots[1][3]==foe)
gun:think(0.6)
gun:think(0)
gun.blocked=true
gun.hooks.frames.fire(gun,{})
assert(#gun.shots==1)
gun.blocked=false
foe.pos=vec(-40,0,0)
gun:think(1)
assert(not gun.aim and not gun.goal)
local inside = actor(nil,vec(230,0,0))
gun.rows[2]={entity=inside,respect="peer",emotion="hate",awareness="confirmed"}
gun:think(0.01)
assert(gun.aim==inside and gun.target==inside)
inside.pos=vec(330,0,0)
gun:think(0.01)
assert(not gun.aim and not gun.goal)

foe.pos=vec(80,0,0)
enemy.boss_class({phases={{below=0.5}},
  attacks={{phase=2,kind="summon",decl="helper",tag="pad",range=100}}}):bind("boss")
local boss = actor("boss")
boss:spawn(foe)
boss:think(0)
assert(not boss.child)
boss.hp=35
boss:think(0.01)
assert(enemy.helper_ids(boss)[1]==boss.child.id and sm.of(boss).home.x==0)
assert(boss.child:enemy()==foe)
boss.child.rows={}
assert(sm.acquire(sm.default_adapter(),boss.child)==foe)
function boss.child:disposition() return "friendly",false end
assert(sm.acquire(sm.default_adapter(),boss.child)==nil)
boss.hooks.remove(boss)
assert(boss.child.gone)
enemy.ground_class({rotate_attacks=true, death_anim="death/death", attacks={
  {kind="projectile", range=400, tag="muzzle", decl="shot"},
  {kind="melee", hull=true, range=10, amount=3, frames={2,4}, fps=10,
   hits={{amount=3},{amount=5}}, duration=.5},
}}):bind("wide")
local wide = actor("wide")
function wide:bounds() return vec(-140,-80,0),vec(140,80,100) end
function wide:force_animation(name,blend) self.dead_pose = name; assert(blend==0) end
local close = actor(nil,vec(150,0,0))
wide:spawn(close)
wide:think(0)
wide:think(.12)
assert(close.hp==97 and #wide.shots==0)
local fighter=enemy.state(wide).fighter
wide.hp=0
wide.hooks.death(wide)
wide:think(1)
assert(wide.dead_pose=="death/death" and not fighter.action and close.hp==97)
-- All ready variants at the same priority must be reachable.
enemy.ground_class({rotate_attacks=true,attacks={
  {kind="projectile",decl="left",tag="a",range=500,duration=.2},
  {kind="projectile",decl="right",tag="b",range=500,duration=.2},
}}):bind("volley")
local shooter = actor("volley")
shooter:spawn(close)
for i=1,3 do shooter:think(0); shooter:think(.21) end
assert(shooter.shots[1][1]=="left" and shooter.shots[2][1]=="right" and shooter.shots[3][1]=="left")

-- A target beyond contact range at the cue can still be reached mid-dive.
enemy.flight_class({attacks={{kind="dive",amount=6,range=350,reach=75,
  root_motion=true,contact=true,windup=.1,duration=1}}}):bind("diver")
local diver = actor("diver")
diver:spawn(close)
diver:think(0)
diver:think(.2)
assert(close.hp==97)
close.pos=vec(60,0,0)
diver:think(.2)
diver:think(.2)
assert(close.hp==91)

-- Bullet / hitscan attacks: decl-backed (forwards spread to e:fire) and pure-Lua zero-decl.
do
  enemy.stationary_class({attacks={
    {kind="bullet", decl="rifle_shot", tag="barrel", spread=2.5, range=400, duration=0.2},
  }}):bind("bullet_decl_turret")
  local bt = actor("bullet_decl_turret")
  function bt:reclaim() return true end
  bt:spawn(close)
  bt:think(0)
  assert(#bt.shots == 1 and bt.shots[1][1] == "rifle_shot" and bt.shots[1][2] == "barrel"
    and bt.shots[1][3] == close and bt.shots[1][4] == 2.5)

  local prev_trace = physics.trace
  physics.trace = function(p, q, opts)
    assert(opts.ignore)
    if opts.mins or opts.radius then return end
    return {point = close.pos, entity = close}
  end
  local hp_before = close.hp
  enemy.ground_class({attacks={
    {kind="bullet", tag="barrel", amount=4, pellets=3, spread=3, archetype="rifle", range=400, duration=0.2},
  }}):bind("bullet_lua_grunt")
  local bg = actor("bullet_lua_grunt")
  bg:spawn(close)
  bg:think(0)
  assert(close.hp == hp_before - 12 and close.hit.attacker == bg)
  physics.trace = prev_trace

  assert(not pcall(function()
    enemy.ground_class({attacks={{kind="bullet", tag="barrel", range=200}}}):bind("bad_bullet")
  end))
  assert(not pcall(function()
    enemy.ground_class({attacks={{kind="bullet", decl="s", tag="barrel", spread=200, range=200}}}):bind("bad_spread")
  end))
end

-- Ballistic gravity-arcing projectile attacks solve upward launch velocity and set projectile gravity.
do
  local target_far = actor(nil, vec(430, 0, 0))
  enemy.ground_class({attacks={
    {kind="projectile", decl="hellknight_shot", tag="d3_rmissile", speed=664.2, gravity=333.33, range=600, duration=0.2},
  }}):bind("ballistic_knight")
  local bk = actor("ballistic_knight")
  bk:spawn(target_far)
  bk:think(0)
  assert(bk.launches and #bk.launches == 1)
  local l = bk.launches[1]
  assert(l.decl == "hellknight_shot" and l.tag == "d3_rmissile" and math.abs(l.grav - 333.33) < 1e-4)
  assert(l.vel.z > 80 and math.abs(l.vel:length() - 664.2) < 0.05)
  -- Verify projectile lands at target center height at horizontal distance 426 (430 - tag.x=4):
  local tof = (430 - 4) / l.vel.x
  local z_at_target = 12 + l.vel.z * tof - 0.5 * 333.33 * tof * tof
  assert(math.abs(z_at_target - 0) < 0.5)

  assert(not pcall(function()
    enemy.ground_class({attacks={{kind="projectile", decl="s", tag="t", gravity=300, range=200}}}):bind("bad_grav_no_speed")
  end))
end
print("enemy archetypes passed")
