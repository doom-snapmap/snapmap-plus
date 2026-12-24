-- Two weapon kit instances and two distinct game clocks. Drive real SDK
-- publishers, callbacks and presentation with an unreliable HUD snapshot.
local here = arg[0]:match("^(.*)[/\\][^/\\]*$") or "."
local dir = os.getenv("SNAPMAP_SDK_LUA") or here .. "/../../src/sdk/lua"
package.path = here .. "/?.lua;" .. dir .. "/?.lua;" .. package.path
local rifle = "mods/owner/weapon/rifle"
local function peer(count)
    local p = {name=rifle,count=count,mode=0}
    function p:exists() return true end
    function p:alive() return not self.dead end
    function p:active_weapon() return self.name end
    function p:weapon_state() return {weapon=self.name,shot_count=self.count,fire_mode=self.mode} end
    function p:weapon_set_submesh(mesh,visible)
        assert(self==player.local_player() and mesh=="scope")
        self.scope=visible
    end
    return p
end
local a,b = peer(1),peer(75)
local host = {viewer=a, time=102}
local guest = {viewer=b, time=3, client=true}
local realm = host
function now() return realm.time end
function clock() return realm.time end
local snapshot = {active_hud={theme="hidden",theme_salt=""},stock_weapon={decl="old"}}
ui = {hud_material=function(s) return "mods/owner/"..s end,hud_state=function() return snapshot end}
player = {local_player=function() return realm.viewer end, all=function() return {a,b} end}
local wire, receive
net = {is_client=function() return realm.client==true end,is_multiplayer=function() return true end}
function net.on(ch,fn,opts)
    assert(realm==guest and opts.from=="host" and opts.args[1]=="table" and opts.args[2]=="player?")
    receive=fn
    return {remove=function() receive=nil end}
end
function net.send(p,ch,data,owner)
    assert(realm==host and p==b and owner==b)
    wire=data
    return true
end
on={map_end=function() end,unhook=function(kind) realm[kind]=nil end}
for _,kind in ipairs({"hud_collect","hud_paint","hud_event","tick","weapon_fire","weapon_deploy"}) do
    on[kind]=function(key,fn) realm[kind]=fn end
end
local function frame()
    local row
    if snapshot then realm.hud_collect("owner",function(value) row=value end)
    else realm.hud_paint({salt="owner"}) end
    return row
end
local function setup()
    local hud=assert(loadfile(dir.."/hud.lua"))()
    package.loaded.hud=hud
    local weapon=assert(loadfile(dir.."/weapon.lua"))()
    local gun=weapon.register("weapon/rifle", {
        cooldown=2, heat_per_shot=.25, heat_decay=0, charge_decay=0,
        mods={{name="standard",submeshes={scope=false}},
              {name="scope",hands_action=false,submeshes={scope=true},
               on_enter=function() assert(realm==host) end}},
        hud={viewmodel=function(ctx)
            assert(ctx.player==realm.viewer and ctx.decl==rifle)
            realm.ctx=ctx
            local t=ctx.shot_time
            realm.lit=not not (t and now()>=t and now()-t<.125)
        end}
    })
    realm.gun,realm.hud=gun,hud
end
setup()
assert(host.gun:set_mod(b,2))
host.gun:set_charge(.75,b)
host.weapon_fire(b,"mods/another/weapon/rifle",{})
assert(host.gun:heat(b)==0)
host.weapon_fire(b,rifle,{})
host.weapon_fire(a,rifle,{})
host.time=103
host.tick()
assert(wire.swep.heat==.25 and wire.swep.cooldown==.5)
assert(frame().weapon.swep.mod==1 and not a.scope and not host.lit)
assert(not b.scope)
realm=guest
setup()
assert(not guest.weapon_fire and not guest.weapon_deploy and not guest.gun:set_mod(b,2))
assert(not frame().weapon and not guest.lit)
receive(1,wire,a)
assert(not frame().weapon and not b.scope)
-- Pinned publishers targeted the viewer and supplied only the sample.
receive(1,wire)
assert(frame().weapon.swep.mod==2 and b.scope and not guest.lit)
receive(1,{})
assert(not frame().weapon)
receive(1,wire,b)
assert(frame().weapon.swep.mod==2 and b.scope and not guest.lit)
assert(guest.gun:heat()==.25 and guest.gun:charge()==.75 and guest.gun:cooldown_fraction()==.5)
-- A stale HUD name must not select another recipe. A local shot does
-- not depend on the packet and an identical resend cannot replay it.
b.count=76
frame()
assert(guest.lit and guest.ctx.shot_time==3)
snapshot=nil
guest.time=3.2
receive(1,wire,b)
frame()
assert(not guest.lit and guest.ctx.shot_time==3)
b.count=77
frame()
assert(guest.lit and guest.ctx.shot_time==3.2)
guest.time=0
frame()
assert(not guest.lit and not guest.ctx.shot_time)
b.mode,b.count=1,102
frame()
assert(not guest.lit)
b.name="mods/another/weapon/rifle"
guest.ctx=nil
frame()
assert(not guest.ctx)
b.name,b.count=rifle,112
frame()
assert(not guest.lit and not guest.ctx.shot_time)
b.dead=true
guest.ctx=nil
frame()
assert(not guest.ctx)
guest.viewer=peer(128)
receive(1,wire,b)
frame()
assert(not guest.lit and not guest.ctx.packet and not guest.viewer.scope)
assert(guest.gun:mod_index()==1 and guest.gun:heat()==0)
guest.gun:unregister()
assert(not receive)
realm=host
host.gun:unregister()
print("Weapon local shot edges, view ownership and per-player presentation passed")
