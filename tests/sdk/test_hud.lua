-- Two independent kit instances model the two Lua realms and a directed wire.
local here = arg[0]:match("^(.*)[/\\][^/\\]*$") or "."
local file = (os.getenv("SNAPMAP_SDK_LUA") or here .. "/../../src/sdk/lua") .. "/hud.lua"
local hooks, masks, calls, client, received, sends = {}, {}, 0, false, nil, 0
on = {}
for _, kind in ipairs({"hud_paint","tick"}) do
    on[kind] = function(key, fn) hooks[key..kind] = fn end
end
function on.map_end(fn) hooks.finish = fn end
function on.unhook(kind,key) hooks[key..kind] = nil end
ui = {hide_widget = function(k,v)
    assert(masks[k] ~= v)
    masks[k], calls = v, calls+1
    return true
end, measure_text = function(_,opts) return opts.scale*32,opts.scale*16 end}
local kit = assert(loadfile(file))()
kit.suppress("A",{"ammo","WEAPONINFO","crosshair"})
kit.suppress("B","reticle")
kit.suppress("A","reticle")
assert(calls==2 and kit.is_suppressed("RETICLE"))
kit.unsuppress("A","ammo")
assert(calls==3 and masks.reticle and not kit.is_suppressed("weaponinfo"))
kit.unsuppress("A")
assert(calls==3)
hooks.finish()
assert(not kit.is_suppressed("crosshair") and calls==4)
kit.suppress("A","all")
kit.suppress("B","health")
kit.unsuppress("A")
assert(masks.health and not masks.reticle)
kit.unsuppress("B")

local args
local h = {width=2520,height=1080}
for _,op in ipairs({"rect","outline","text","image","image_rot","line","circle","arc","bar"}) do
    h[op] = function(...) args={...} end
end
for _,width in ipairs({1920,1728,2520}) do
    h.width=width
    local c=kit.canvas(h,{padding=10})
    for i,name in ipairs({"top_left","top_center","top_right","center_left","center","center_right",
                          "bottom_left","bottom_center","bottom_right"}) do
        local x,y=c:anchor(name)
        local pad=math.max(0,(width-1920)/3)+10
        assert(x==pad+((i-1)%3)*(c.width/2-pad) and y==10+math.floor((i-1)/3)*350)
    end
    local opts={scale=2,thickness=2}
    c:text(2,4,"x",opts)
    assert(args[1]==3 and args[2]==6 and args[4].scale==3 and opts.scale==2)
    local w,ht=c:measure("x",opts)
    assert(w==64 and ht==32)
    c:circle(2,4,6,opts)
    assert(args[3]==9 and args[4].thickness==3 and opts.thickness==2)
    c:arc(2,4,6,30,60,opts)
    assert(args[5]==60 and args[6].thickness==3)
    c:line(2,4,6,8,2)
    assert(args[4]==12 and args[5]==3)
    c:outline(2,4,6,8,2)
    assert(args[5]==3)
    for _,op in ipairs({"rect","image","image_rot","bar"}) do
        c[op](c,2,4,6,8,0.5)
        assert(args[3]==9 and args[4]==12 and args[5]==0.5)
    end
end

local p={weapon="mods/abc/weapon/test",live=true,loaded=3}
function p:alive() return self.live end
function p:exists() return true end
function p:active_weapon() return self.weapon end
function p:weapon_magazine() return self.loaded,8,17 end
function p:hands_state() return {node=self.node} end
function p:health() return 75 end
function p:max_health() return 100 end
function p:get(path) return path=="playerHealth.components[1].cur" and 25 or 50 end
player={local_player=function() return p end,all=function() return {p} end}
net={is_client=function() return client end,is_multiplayer=function() return true end}
function net.on(ch,fn,opts)
    assert(opts.from=="host" and ch=="test_state" and opts.args[2]=="player?")
    received=fn
    return {remove=function() received=nil end}
end
local fail,t=true,0
function clock() return t end
function net.send(target,ch,v,owner)
    assert(target==p and ch=="test_state" and owner==p)
    if fail then fail=false; return false end
    sends=sends+1
    local host=player.local_player
    player.local_player=function() return p end
    received(1,v,owner)
    player.local_player=host
    return true
end
local extra={nested={kills=1}}
local ctx
local function spec(key)
    return {key=key,channel="test",weapons={"weapon/test"},reticle=true,
        extra=function() return extra end,draw=function(c) ctx=c end}
end
local host=kit.weapon_hud(spec("host"))
client=true
local remote=assert(loadfile(file))().weapon_hud(spec("client"))
player.local_player=function() return nil end
hooks.hosttick(); hooks.hosttick(); hooks.hosttick()
assert(sends==1)
extra.nested.kills=2
p.node="reloadinto"
for i=1,9 do t=i/100; hooks.hosttick() end
assert(sends==1)
t=.11
hooks.hosttick(); hooks.hosttick()
assert(sends==2)
p.loaded=0
player.local_player=function() return p end
local other=setmetatable({}, {__index=p})
received(1,{},other)
received(1,{weapon=p.weapon,loaded=99},other)
hooks.clienthud_paint(h)
assert(ctx.loaded==3 and ctx.capacity==8 and ctx.reserve==17 and ctx.reloading and ctx.extra.nested.kills==2)
assert(masks.reticle and masks.weaponinfo)
player.local_player=function() return other end
hooks.clienthud_paint(h)
assert(ctx.loaded==0)
player.local_player=function() return nil end
t=1.2
p.loaded=3
hooks.hosttick()
assert(sends==2)
p.loaded=2
hooks.hosttick()
assert(sends==3 and remote.remote.loaded==2)
player.local_player=function() return p end
received(1,{weapon=p.weapon,loaded=1})
assert(remote.remote_owner==p and remote.remote.loaded==1)
p.loaded=0
player.local_player=function() return p end
p.weapon="stock"
hooks.clienthud_paint(h)
assert(not masks.reticle and not masks.weaponinfo)
player.local_player=function() return nil end
hooks.hosttick(); hooks.hosttick()
assert(sends==4 and not remote.remote and not remote.remote_owner)
player.local_player=function() return p end
p.weapon="mods/abc/weapon/test"
hooks.clienthud_paint(h)
p.live=false
hooks.clienthud_paint(h)
assert(not masks.reticle)
remote:remove(); host:remove()
assert(not received and not hooks.hosttick and not hooks.clienthud_paint)
p.live=true
local panel=kit.player_hud({key="player",hide_stock={"health"},bindings={score=function() return 42 end},
    draw=function(v) ctx=v end})
hooks.playerhud_paint(h)
assert(ctx.health==75 and ctx.max_health==100 and ctx.armor==25 and ctx.max_armor==50)
assert(ctx.score==42 and ctx.alive and ctx.player==p and ctx.loaded==0 and masks.health)
panel:disable()
assert(not masks.health and not panel:is_enabled())
panel:enable(); hooks.playerhud_paint(h)
assert(masks.health)
panel:set_enabled(false); panel:remove(); panel:enable()
assert(not masks.health and not panel:is_enabled() and not hooks.playerhud_paint)
print("HUD claims, layout, sync and lifecycle passed")
