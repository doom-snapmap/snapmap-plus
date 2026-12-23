-- The native suite passes the embedded chunk and real Vec3 constructor.
local library=...
local v=vector
local zero=v(0,0,0)
local function near(a,b) assert(math.abs(a-b)<0.001,a.." / "..b) end
local function same(p,q) near(p.x,q.x); near(p.y,q.y); near(p.z,q.z) end

local remote,ready=false,false
local hooks,vars,listeners={},{},{}
local events,writes=0,0
local sounds,played={},0
net={
    is_client=function() return remote end,
    is_multiplayer=function() return true end,
    set_var=function(key,data)
        assert(not remote and #key<=64)
        vars[key]=data
        writes=writes+1
        return true
    end,
    var=function(k) return vars[k] end,
    on_var=function(k,fn)
        listeners[k]=fn
        return {remove=function() listeners[k]=nil end}
    end,
    send=function(to,channel,...)
        assert(not remote and to=="remote" and channel=="world.sound")
        sounds[#sounds+1]={...}
        return true
    end,
    on=function(channel,fn)
        listeners[channel]=fn
        return {remove=function() listeners[channel]=nil end}
    end
}
on={unhook=function(name) hooks[name]=nil end,map_end=function(fn) hooks.map_end=fn end}
for _,k in ipairs({"modules_ready","modules_end","tick","before_player_input","hud_paint"}) do
    on[k]=function(key,fn) hooks[k]=fn end
end
local function tick(dt) hooks.tick(dt,0) end
local function actor(pos,ply)
    local a={pos=pos,v=v(3,0,0),hits=0,ply=ply}
    function a:position() return self.pos end
    function a:is_player() return self.ply end
    function a:exists() return not self.gone end
    function a:alive() return self:exists() and not self.dead end
    function a:gravity() return v(0,0,-10),1 end
    function a:move_type() return self.mode or "normal" end
    function a:velocity() return self.v end
    function a:set_velocity(x) self.v=x; self.launched=(self.launched or 0)+1; return true end
    function a:view_angles() return {pitch=5,yaw=0,roll=20} end
    function a:bounds() return v(-1,-1,0),v(1,1,2) end
    function a:damage_hit(t) assert(not remote and t.amount==7); self.hits=self.hits+1 end
    function a:signal(name,p) self.signal_name=name end
    return a
end
local ply=actor(zero,true)
local ai=actor(v(50,0,0),false)
player={all=function() assert(not remote); return {ply} end,local_player=function() return ply end}
entity={all=function(k) assert(not remote and k=="ai"); return {ai} end}

local function solid(p)
    local e=actor(p,false)
    e.a={pitch=0,yaw=0,roll=0}
    function e:run_event(name,to,duration,accel,decel)
        assert(not remote)
        if name=="moveToPosOverTime" then self.to,self.duration,self.moving=to,duration,true
        elseif name=="rotateToShortest" then self.turn,self.moving=to,true
        elseif name=="stopMoving" or name=="stopRotating" then self.moving,self.blocked=false,false
        else assert(name=="time" or name=="accelTime" or name=="decelTime") end
        events=events+1
        return true
    end
    function e:arrive()
        self.pos,self.a=self.to or self.pos,self.turn or self.a
        self.moving=false
    end
    function e:set_solid(on)
        self.no_clip=not on
        return true
    end
    return e
end
local lift=solid(zero)
local pairsXY={{1,0,0,1},{0,-1,1,0},{-1,0,0,-1},{0,1,-1,0},
    {-1,0,0,1},{0,1,1,0},{1,0,0,-1},{0,-1,-1,0}}
snapmap={
    modules=function(name)
        local t={}
        if not ready or (name and name~="test") then return t end
        for i,m in ipairs(pairsXY) do
            t[i]={name="test",index=i-1,generation=1,origin=v(100*(i-1),0,0),rotation=i-1,
                yaw=({0,90,180,270,180,90,0,270})[i],mirrored=i>4,
                basis={v(m[1],m[3],0),v(m[2],m[4],0),v(0,0,1)},
                local_min=v(-10,-10,-10),local_max=v(10,10,10),portals=i==2 and {} or nil}
        end
        return t
    end,
    module_entities=function(index,f)
        assert(not remote and f.generation==1)
        return index==0 and (f.id==7 or f.name=="lift") and {lift} or {}
    end
}
local travel,obstacle,unfit=0,false,false
physics={
    vec3=v,
    mover_info=function(e)
        assert(not remote)
        if e.gone then return end
        return {has_clip=not e.no_clip,no_push=e.no_push,synchronized=not e.no_sync,
            position=e.pos,angles=e.a,moving=e.moving,blocked=e.blocked}
    end,
    try_travel=function(a,p,opts)
        assert(not remote)
        if unfit then return false,"blocked" end
        travel=travel+1
        a.pos,a.v,a.view=p,opts.velocity,opts.angles or {yaw=opts.yaw}
        return true
    end,
    trace_box=function() if obstacle then return {fraction=0.2} end end,
    trace=function() if obstacle then return {fraction=0.2} end end
}
local bus,door,areas="old",0.25,0
audio={
    sound_area=function() return 1,0 end,
    area_environment=function() return {bus=bus} end,
    set_area_environment=function(_,b) bus=b; return true end,
    portal_openness=function() return door end,
    set_portal_openness=function(_,b) door=b end,
    play_at=function()
        played=played+1
        return {stop=function() end,set_position=function() end}
    end
}
local fx_played={}
render={
    environment_area=function(name,lo,hi)
        assert(not remote and name=="sky")
        areas=areas+1
        return {remove=function() areas=areas-1 end}
    end,
    play_effect=function(name,pos)
        fx_played[#fx_played+1]={name=name,pos=pos}
        return true
    end
}
local world=library()
local rooms,enter,leave,first,empty,locks,removed={},0,0,0,0,0,0
local reg=world.register_module("test",{
    on_ready=function(r) rooms[#rooms+1]=r end,
    on_enter=function() enter=enter+1 end,
    on_exit=function() leave=leave+1 end,
    on_first_enter=function() first=first+1 end,
    on_empty=function() empty=empty+1 end,
    on_lockdown=function() locks=locks+1 end,
    on_remove=function() removed=removed+1 end
})
assert(#rooms==0)
ready=true
hooks.modules_ready()
assert(#rooms==8 and rooms[1].state~=rooms[2].state and first==1 and enter==1)
local expected={{2,5},{-5,2},{-2,-5},{5,-2},{-2,5},{5,2},{2,-5},{-5,-2}}
for i,r in ipairs(rooms) do
    local d=v(expected[i][1],expected[i][2],7)
    same(r:dir({2,5,7}),d)
    same(r:point({2,5,7}),d+r.origin)
    same(r:local_point(d+r.origin),v(2,5,7))
    local lo,hi,c,h=r:box({-2,-5,-7},{2,5,7})
    same(h,v(math.abs(d.x),math.abs(d.y),7)); same(c,r.origin)
    same(lo,c-h); same(hi,c+h)
    local a,mirror=r:angles({10,30,12})
    near(a.yaw,(r.yaw+(i>4 and -30 or 30))%360)
    assert(mirror==(i>4) and a.roll==(i>4 and -12 or 12))
    assert(r:contains(r:point({-10,0,0})) and not r:contains(r:point({10,0,0})))
    assert(not r:contains(r.origin,{mins={1,1,1},maxs={2,2,2}}))
end
local r=rooms[1]
assert(r:entity("lift")==lift and r:entity(7)==lift and not rooms[2]:entity("lift"))
assert(r:lockdown(true) and not r:lockdown(true) and r:lockdown(false) and locks==2)
ply.dead=true; tick(.01); tick(.01); assert(empty==1 and leave==1)
ply.dead=false; tick(.01); assert(first==2)
local stops={{0,0,0},{0,0,10},{0,0,20}}
lift.no_clip=true; assert(not world.mover(r,{entity=lift,path=stops}))
lift.no_clip=false; lift.no_sync=true; assert(not world.mover(r,{entity=lift,path=stops}))
lift.no_sync=false
local arrived=0
local f=world.elevator(r,{id="lift",entity="lift",speed=5,stops=stops,
    sound_start="lift_up",sound_stop="lift_down",
    on_arrive=function() arrived=arrived+1 end})
assert(f:go(2) and f:go(3) and f:go(3))
assert(lift.duration==2 and lift.to.z==10)
tick(3); assert(arrived==0)
lift:arrive(); tick(.1); assert(f:current_stop()==2 and lift.to.z==20)
lift:arrive(); tick(.1); assert(f:current_stop()==3 and not f:state().moving and arrived==2)
assert(#sounds==4 and played==4 and sounds[1][3]=="sound_start" and sounds[4][3]=="sound_stop")
f:next(); lift.blocked=true; tick(.1); assert(f:state().blocked and not lift.moving)
local left,right=solid(zero),solid(zero)
local door1=world.door(r,{entities={left,right},open_offset={8,0,0},portal_sound_door=0,hold_time=.5})
door1:set_locked(true); assert(not door1:open()); door1:set_locked(false)
door1:open(); assert(left.to.x==8 and right.to.x==-8)
left:arrive(); right:arrive(); tick(.1); assert(door==1)
tick(.6); assert(left.to.x==0 and door==0)
left.blocked=true; tick(.1); assert(left.to.x==8 and door1:state().target==2)
door1:remove(); assert(door==.25)
local rotor=solid(zero)
local rot=world.rotator(rooms[5],{entity=rotor,deg_per_sec=90,duration=1})
near(rotor.turn.yaw,-90)
rotor:arrive(); tick(1); assert(not rot:state().moving)
local mover=world.mover(rooms[2],{entity=left,path={{0,0,0},{10,0,0}},ping_pong=true})
same(left.to,v(100,10,0))
left:arrive(); tick(1); same(left.to,v(100,0,0)); mover:remove()
local hinged=world.door(rooms[5],{entity=right,open_angles={yaw=90},open_solid=false,fx_start="door_dust_start",fx_stop="door_dust_end"})
hinged:open(); near(right.turn.yaw,90); assert(#fx_played==1 and fx_played[1].name=="door_dust_start")
right:arrive(); tick(.1); assert(right.no_clip and #fx_played==2 and fx_played[2].name=="door_dust_end")
assert(hinged:close() and not right.no_clip)
right:arrive(); tick(.1); hinged:open(); right:arrive(); tick(.1); assert(right.no_clip)
hinged:remove(); assert(not right.no_clip)

local zone={center=zero,half_extents={1,1,1},damage=7,actors="all",grace=.2,interval=.1}
ai.pos=zero
local hazard=world.hazard_volume(r,zone)
tick(0); tick(.51); assert(ply.hits==4 and ai.hits==4)
hazard:set_enabled(false); tick(1); assert(ply.hits==4)
hazard:remove(); hazard:remove()
local pad=world.jump_pad(r,{center=zero,half_extents={1,1,1},target={10,0,0},flight_time=2})
tick(.1); same(ply.v,v(5,0,10)); tick(.1); assert(ply.launched==1)
ply.pos=v(-2,0,0); tick(.1); ply.pos=v(2,0,0); tick(.1); assert(ply.launched==2)
pad:remove()
local explicit=world.jump_pad(nil,{center=zero,half_extents={1,1,1},velocity={0,0,20}})
ply.mode="spectator"; ply.pos=zero; tick(.01); assert(ply.launched==2)
ply.mode=nil; ply.pos=v(2,0,0); tick(.01)
obstacle=true; ply.pos=zero; tick(.01); assert(explicit:state().blocked)
obstacle=false; explicit:remove()
local function portal(a,b)
    return world.teleporter(a,{center=zero,half_extents={1,1,1},
        destination={module="test",instance=b.index,anchor=zero}})
end
local outbound,inbound=portal(r,rooms[2]),portal(rooms[2],r)
unfit=true; tick(.01); assert(travel==0)
ply.pos=v(2,0,0); tick(.01); unfit=false
ply.pos=zero; ply.v=v(3,0,0); tick(.01); tick(.1)
same(ply.pos,v(100,0,0)); same(ply.v,v(0,3,0)); near(ply.view.yaw,90); assert(travel==1)
local overlap=world.hazard_volume(rooms[2],{center=zero,half_extents={1,1,1},damage=7})
tick(.01); assert(ply.hits==5 and travel==1); overlap:remove()
ply.pos=v(102,0,0); tick(.01); ply.pos=v(100,0,0); tick(.01); assert(travel==2)
outbound:remove(); inbound:remove()
local used=0
local button=world.interactable(r,{entity=lift,at=zero,signal="go",reach=4,hold_time=.2,cooldown=1,los=true,
    fx="use_spark",sound="use_click",
    on_use=function(_,who) assert(who==ply); used=used+1 end})
local function press(dt)
    hooks.before_player_input(ply,{held=function(_,b) return b=="USE" end})
    tick(dt)
end
button:set_locked(true); press(.3); button:set_locked(false)
obstacle=true; press(.3); obstacle=false; press(.1); assert(used==0)
press(.21); press(.1); assert(used==1 and lift.signal_name=="go" and fx_played[#fx_played].name=="use_spark")
tick(.01); press(.3); assert(used==1); tick(1); press(.1); press(.3); assert(used==2)
local lamp=actor(zero,false)
function lamp:intensity() return self.power or 1 end
function lamp:is_on() return false end
function lamp:color() return {0,0,0,1} end
function lamp:set_on(on) self.on=on end
function lamp:set_color(c) self.rgb=c end
function lamp:set_intensity(x) self.power=x end
local ambience=world.ambience(r,{lights={lamp},fade=1,intensity=3,color={1,1,0},environment="sky",reverb="hall"})
tick(.5); near(lamp.power,2); near(lamp.rgb[1],.5); assert(bus=="hall" and areas==1)
ambience:remove(); assert(lamp.power==1 and not lamp.on and bus=="old" and areas==0)
r.state.visited=true
tick(.01)
local sent=writes
tick(.01); assert(writes==sent)
local saved={}
for k,t in pairs(vars) do saved[k]=t end
reg:unregister(); reg:remove()
assert(removed==8 and not f:is_enabled() and not r:point(zero))
hooks.modules_end()
remote=true
vars=saved
local calls,before_join=events,played
local client=library()
local shown,late=0
client.register_module("test",{
    on_ready=function(room)
        if room.index==0 then late=client.elevator(room,{id="lift",entity="lift",stops=stops,
            sound_start="lift_up",sound_stop="lift_down"}) end
    end,
    on_present=function(room,state) if room.index==0 and state.visited then shown=shown+1 end end
})
tick(1)
assert(shown>=1 and late:current_stop()==3 and events==calls)
assert(played==before_join)
local play=listeners["world.sound"]
play(1,"world.0.lift",zero,"sound_start",500)
play(-1,"world.0.lift",zero,"sound_start",501)
play(-1,"world.0.lift",zero,"sound_start",501)
assert(played==before_join+1)
listeners["world.0.lift"]({seq=0,stop=1,frame=vars["world.0.lift"].frame})
assert(late:current_stop()==3 and not late:go(1))
listeners["world.0.lift"](nil)
assert(not late:is_enabled() and not listeners["world.0.lift"])
hooks.modules_end()
assert(not next(listeners))
print("world SDK host and client checks passed")
