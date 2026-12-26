-- Simulate snapshots and two co-op endpoints. The native suite separately
-- exercises the same kit in isolated, sandboxed mod VMs.
local here = arg[0]:match("^(.*)[/\\][^/\\]*$") or "."
local dir = os.getenv("SNAPMAP_SDK_LUA") or here .. "/../../src/sdk/lua"
package.path = here .. "/?.lua;" .. dir .. "/?.lua;" .. package.path
local state = {time_ms=1000,active_hud={theme="default",theme_salt="",crosshair="default"},
    stock_weapon={decl="mods/publisher/weapon/rifle",uses_ammo=true,count=13,max=80,low=true,
        icon="stock/rifle",slots={},wheel={open=false},ammo_pools={bullets={count=13}}},
    vitals={health=90,armor=25,attack_held_s=0}}
local cfg = state.active_hud
local realm,client,remote,delivered,fail,sends = {},false,nil,nil,false,0
local ply = {}
function ply:active_weapon() return state.stock_weapon.decl end
function ply:alive() return true end
function ply:exists() return true end
player = {local_player=function() return ply end, all=function() return {ply} end}
net = {is_client=function() return client end,is_multiplayer=function() return true end}
function net.on(ch,fn,opts)
    assert(ch=="rifle_state" and opts.from=="host")
    delivered=fn
    return {remove=function() delivered=nil end}
end
local wire_time=0
function clock() return wire_time end
function net.send(p,ch,data,owner)
    assert(p==ply and ch=="rifle_state" and owner==ply)
    if fail then fail=false; return false end
    sends=sends+1
    local host=player.local_player
    player.local_player=function() return ply end
    delivered(1,data,owner)
    player.local_player=host
    return true
end
on={}
for _,kind in ipairs({"hud_paint","hud_event","hud_collect","tick"}) do
    on[kind]=function(key,fn) realm[kind]=fn end
end
function on.map_end(fn) realm.finish=fn end
function on.unhook(kind,key) realm[kind]=nil end
local masks,ops = {},{}
ui = {
    player_hud=function() return cfg end,hud_state=function() return state end,
    hide_widget=function(k,v) assert(masks[k]~=v); masks[k]=v; return true end,
    measure_text=function(t,o) return #t*9*o.scale,16*o.scale end,
    hud_material=function(name) return type(name)=="table" and name.name or "mods/publisher/"..name end,
    world_to_screen=function() return 1260,540,true end
}
function native(name) return {name=name} end
local h={width=1280,height=720,salt="publisher"}
for _,op in ipairs({"quad","text","image","line","arc"}) do
    h[op]=function(...) ops[#ops+1]={op,...} end
end
local function text_drawn(text)
    for _,op in ipairs(ops) do
        if op[1]=="text" and op[4]==text then
            assert(op[5].shadow and op[5].shear_x==-.18)
            return true
        end
    end
end
local function paint()
    h.layers,ops={},{}
    realm.hud_collect(h.salt,function(row) row.salt=h.salt; h.layers[1]=row end)
    realm.hud_paint(h)
end
local kit=assert(loadfile(dir.."/hud.lua"))()
local data,exclusive,cursors,views,host_reads = nil,false,0,0,0
local function publish(k)
    return k.publish_weapon({["weapon/rifle"]={title="Rifle"}},{
        channel="rifle",
        state=function(p,d,e)
            assert(not client and p==ply and d==ply:active_weapon() and e.title=="Rifle")
            host_reads=host_reads+1
            return data
        end,
        viewmodel=function(ctx) assert(ctx.decl==ply:active_weapon()); views=views+1 end,
        exclusive_cursor=function() return exclusive end,
        cursor=function(ctx,c,tokens) cursors=cursors+1 end
    })
end
local weapon=publish(kit)
paint()
assert(#ops==0 and not masks.weaponinfo and views==1)
for _,case in ipairs({
    {{mode="magazine",clip=4,clip_size=20,reserve=41,reloading=true,reload_frac=.25,
        aux={kind="alt_pool",count=23,icon="aux"}}, "4","/ 41","RELOADING","23"},
    {{mode="pool",count=12,max=100,aux={kind="meter",value=.4}}, "12"},
    {{mode="heat",heat=.87,overheated=true,cooldown_frac=.3}, "87%","OVERHEAT"},
    {{mode="charge",charges=3,max_charges=5,progress=.6,aux={kind="pips",count=2,max=4}}, "3","READY"},
    {{mode="none"},"Rifle"}
}) do
    data=case[1]
    data.title,data.icon="Rifle","icons/rifle"
    paint()
    assert(masks.weaponinfo and not masks.quickinfo and masks.reticle and not masks.weapon_sel)
    assert(ops[1][1]=="quad" and ops[1][3][4]==.72)
    local q=ops[1][2]
    assert(math.abs((q[7]-q[1])/(q[8]-q[2])+.22)<1e-6)
    assert(ops[5][1]=="image" and ops[5][6].name=="mods/publisher/icons/rifle")
    assert(data.icon=="icons/rifle")
    if data.mode=="heat" then assert(ops[2][3][2]==.22 and #ops>24) end
    if data.mode=="magazine" then assert(ops[2][3][2]==.62) end
    for i=2,#case do assert(text_drawn(case[i]),case[i]) end
end
local spear=kit.register_ability("spear",function(p,s)
    return {label="SPEAR",slot=1,icon=native("spear"),progress=.6,charges=1,bind_hint="Q"}
end)
data=nil
paint()
assert(text_drawn("SPEAR") and not masks.weaponinfo and not masks.reticle)
local overlays,reticles,seen,face,updates=0,0,{},nil,0
local overlay=kit.register_overlay("spear",{layer="world",draw=function(c,s,tokens)
    local x,y,visible=c:world_to_screen({1,2,3})
    if visible then c:arc(x,y,30,0,s.abilities[1].progress*360,{color=tokens.accent}) end
    overlays=overlays+1
end})
kit.register_overlay("aim",{layer="reticle",draw=function() reticles=reticles+1 end})
local slots={}
for _,key in ipairs({"vitals","weapon","abilities","crosshair","objectives","match","comms","poi","weapon_wheel"}) do
    slots[key]=function(c,s,t)
        seen[key]=(seen[key] or 0)+1
        assert(c.width==640 and c.height==480 and c.left==10 and c.top==3)
        assert(c.full_width==1120 and c.full_height==480 and c.tokens.font=="classic")
        local x,y=c:world_to_screen({})
        assert(x==320 and y==240 and s.weapon.ammo_pools.bullets.count==13)
        face=t.face
    end
end
kit.register_theme("classic",{virtual_size={640,480},safe_frame_16_9=true,safe_insets={left=10,top=3},
    tokens={font="classic",accent={.1,.8,.7,1}},slots=slots,
    init=function(t) t.face="idle" end,
    on_event=function(ev,s,t)
        if ev.kind=="damage_taken" then
            t.face=ev.ouch and "ouch" or ev.yaw_deg<0 and "right" or "left"
            t.until_ms=s.time_ms+300
        end
    end,
    update=function(dt,s,t)
        if updates>0 then assert(dt>0) end
        updates=updates+1
        local v=s.vitals
        t.band=math.min(4,math.floor((100-math.min(100,v.health))*5/101))
        if s.time_ms>(t.until_ms or 0) then t.face=v.attack_held_s>=2 and "angry" or "idle" end
        if not v.alive then t.face="dead" elseif v.god_mode then t.face="god" end
        t.face=t.face..t.band
    end})
cfg.theme,cfg.theme_salt="classic","publisher"
h.width,h.height=2520,1080
data={mode="magazine",clip=2,clip_size=30,extra={hits=0},icon="own"}
state.vitals.alive=true
realm.hud_event({kind="damage_taken",yaw_deg=-60})
local before=cursors
paint()
assert(face=="right0" and seen.crosshair==1 and cursors==before and not masks.weapon_sel)
assert(masks.health and masks.equipment and masks.gauss_ammo and masks.vega_vo and masks.poi)
assert(seen.match and seen.comms and seen.objectives and seen.abilities and overlays==1 and reticles==1)
state.stock_weapon.wheel.open=true
state.time_ms,state.vitals.health=1400,17
realm.hud_event({kind="damage_taken",ouch=true})
exclusive=true
paint()
assert(face=="ouch4" and cursors==before+1 and seen.crosshair==1 and masks.weapon_sel and seen.weapon_wheel==1)
cfg.crosshair="dot"
state.time_ms,state.vitals.attack_held_s=1800,2.2
paint()
assert(face=="angry4" and cursors==before+1 and seen.crosshair==1 and not masks.reticle and reticles==2)
state.time_ms,state.vitals.god_mode=1900,true
paint()
assert(face=="god4")
cfg.crosshair="default"
kit.register_theme("light",{slots={vitals=function() end}})
cfg.theme="light"
paint()
assert(not masks.weapon_sel and not masks.gauss_ammo and text_drawn("SPEAR") and text_drawn("2"))
cfg.theme="minimal"
paint()
assert(text_drawn("17") and text_drawn("2 / 0") and not text_drawn("SPEAR") and not masks.health)
cfg.theme="hidden"
before=views
paint()
assert(#ops==0 and views==before+1 and not masks.reticle and not masks.weaponinfo)
overlay:remove(); spear:remove()

-- A rejected send retries, equal states coalesce, nil clears the remote,
-- and the client never executes the authoritative callback.
local host=realm
realm,client={},true
remote=publish(assert(loadfile(dir.."/hud.lua"))())
client=false
player.local_player=function() return nil end
fail=true
host.tick();host.tick();host.tick()
assert(sends==1 and remote.remote.icon=="mods/publisher/own")
data.extra.hits=3
wire_time=.11
host.tick()
assert(sends==2 and remote.remote.extra.hits==3)
player.local_player=function() return ply end
client,cfg.theme=true,"default"
before=host_reads
paint()
assert(host_reads==before and text_drawn("2") and ops[5][6].name=="mods/publisher/own")
local clip,reserve=1,192
function ply:weapon_magazine() return clip,30,reserve end
local visor
ui.set_native_weapon_hud=function(spec) visor=spec; return true end
state.vitals.hit_confirm={active=true,critical=true,alpha=.75}
paint()
assert(visor.primary_text=="1" and visor.title:find("/ 192") and not masks.weaponinfo)
assert(#ops==4 and ops[1][1]=="line" and ops[1][7][4]==.75)
clip=0
paint()
assert(visor.primary_text=="0" and visor.empty and remote.remote.clip==2)
state.vitals.hit_confirm=nil
ui.set_native_weapon_hud=nil
clip,reserve=30,162
paint()
assert(text_drawn("30") and text_drawn("/ 162") and host_reads==before)
ply.weapon_magazine=nil
player.local_player=function() return nil end
client,data=false,nil
host.tick();host.tick()
assert(sends==3 and not remote.remote)
remote:remove()
realm,masks=host,{}
weapon:remove()
assert(not delivered and not realm.tick)
-- SWEP meters contribute automatically, and unregister releases the mask.
package.loaded.hud=kit
player.local_player=function() return ply end
function now() return 1 end
local swep=require("weapon").register("weapon/rifle",{initial_heat=.8,icon="rifle"})
paint()
assert(masks.weaponinfo and text_drawn("80%"))
local native_spec,native_live="unset",true
ui.set_native_weapon_hud=function(spec) native_spec=spec; return native_live end
paint()
assert(not masks.weaponinfo and #ops==0 and type(native_spec)=="table" and native_spec.primary_text=="20%" and native_spec.bar_pct==20)
swep:unregister()
paint()
assert(not masks.weaponinfo and native_spec==nil)
ui.set_native_weapon_hud=nil

-- Native demon, equipment, prompt, and transmission publishers obey Default-HUD invariant.
cfg.theme,cfg.theme_salt="default",""
local nd_spec,ne_spec,np_spec
ui.set_native_demon_hud=function(spec) nd_spec=spec; return true end
ui.set_native_equipment_hud=function(spec) ne_spec=spec; return true end
ui.set_native_prompt_hud=function(spec) np_spec=spec; return true end
local dpub=kit.publish_demon("marauder",{sync=false,title="Marauder",icon="icons/marauder",state=function()
    return {health=480,health_max=600,armor=120,armor_max=200,timer_remaining=20,timer_duration=45,
        abilities={{id="axe",label="AXE",icon="icons/axe",ready=true,progress=1}}}
end})
local epub=kit.publish_equipment("belch",{sync=false,label="FLAME BELCH",icon="icons/belch",slot="shoulder",state=function()
    return {charges=0,max_charges=1,progress=0.35,ready=false}
end})
local ppub=kit.publish_prompt("use_door",{state=function()
    return {text="Open Sanctum",bind_text="[E]",progress=0.5}
end})
local tpub=kit.publish_transmission("vega_line",{state=function()
    return {speaker="VEGA",subtitle="Portal stabilized.",duration_s=4.0,remaining_s=3.0}
end})
local function no_masks()
    for _,v in pairs(masks) do if v then return false end end
    return true
end
paint()
assert(#ops==0 and no_masks())
assert(type(nd_spec)=="table" and nd_spec.health==480 and nd_spec.show_visor==true)
assert(type(ne_spec)=="table" and math.abs(ne_spec.progress-0.35)<1e-4 and ne_spec.ready==false)
assert(type(np_spec)=="table" and np_spec.text=="Open Sanctum" and np_spec.bind_text=="[E]" and math.abs(np_spec.progress-0.5)<1e-4)

local themed_seen={}
local custom_demon_theme=kit.register_theme("sentinel_warlord",{slots={
    vitals=function(c,s) themed_seen.demon=s.demon; c:text(10,10,tostring(s.demon and s.demon.health or 0)) end,
    abilities=function(c,s) themed_seen.eq=s.equipment end,
    comms=function(c,s) themed_seen.tr=s.transmission end,
    prompt=function(c,s) themed_seen.pr=s.interact_prompt end,
}})
cfg.theme,cfg.theme_salt="sentinel_warlord","publisher"
paint()
assert(nd_spec==nil and ne_spec==nil and np_spec==nil)
assert(themed_seen.demon and themed_seen.demon.health==480)
assert(themed_seen.eq and themed_seen.eq.label=="FLAME BELCH")
assert(themed_seen.tr and themed_seen.tr.speaker=="VEGA" and themed_seen.tr.subtitle=="Portal stabilized.")
assert(themed_seen.pr and themed_seen.pr.text=="Open Sanctum")
custom_demon_theme.remove()
dpub:remove(); epub:remove(); ppub:remove(); tpub:remove()
cfg.theme,cfg.theme_salt="default",""
paint()
assert(#ops==0 and no_masks())
ui.set_native_demon_hud,ui.set_native_equipment_hud,ui.set_native_prompt_hud=nil,nil,nil

print("HUD themes, Praetor modes, Classic faces, Chain Spear and co-op passed")
