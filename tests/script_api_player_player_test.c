#include "script_api_player_test.h"
#include "player_skin.h"

static sh_skin choices[] = {
    { .key = "default", .name = "Default Armor" },
    { .key = "mods/p1test/player_skins/blue", .name = "Blue", .salt = "p1test" }
};
static const sh_skin_list catalog = { choices, 2 };
static int selected;
static const sh_skin_list *skins(void) { return &catalog; }
static const char *skin(void *p) { return p == objects ? choices[selected].key : NULL; }
static int apply(void *p, const char *key, const char *salt)
{
    if (p != objects) return 0;
    if (!strcmp(key, "default")) selected = 0;
    else if (salt && !strcmp(salt, "p1test") && !strcmp(key, "blue")) selected = 1;
    else return 0;
    return 1;
}

static int enabled, expiry, mode, had_point;
static float water, gravity = 1, pitch, kick;
static int read_timer(void *e, int *a, int *b) { (void)e; *a = enabled; *b = expiry; return 1; }
static int set_timer(void *e, float seconds, int a, int b)
{
    (void)e; enabled = a; expiry = seconds > 0 ? 100 + (int)(seconds * 1000) : b;
    return 1;
}
static int impulse(void *e, const float v[3], int body, const float *point)
{
    (void)e; had_point = point && point[2] == 9 && v[0] == 3 && body == 2; return 1;
}
static int get_gravity(void *e, float v[3], float *s) { (void)e; v[2] = -800; *s = gravity; return 1; }
static int set_gravity(void *e, float s) { (void)e; gravity = s; return 1; }
static int get_water(void *e, float *v) { (void)e; *v = water; return 1; }
static int set_water(void *e, float v) { (void)e; water = v; return 1; }
static int move(void *e, int *v) { (void)e; *v = mode; return 1; }
static int noclip(void *e, int v) { (void)e; mode = v ? SH_MOVE_TYPE_NOCLIP : SH_MOVE_TYPE_NORMAL; return 1; }
static int yes(void *e, int *v) { (void)e; *v = 1; return 1; }
static int angles(void *e, float out[3]) { (void)e; out[0] = pitch; return 1; }
static int event(void *e, const char *name, const sh_script_earg *a, int n, sh_script_earg *out, int post)
{
    (void)e; (void)post;
    if (!strcmp(name, "setViewAngles") && n == 1) { pitch = a->v[0]; return 1; }
    if (!strcmp(name, "getPlayerHealth") || !strcmp(name, "getPlayerMaxHealth")) {
        *out = sh_script_earg_int(100);
        return 1;
    }
    return 0;
}
static int set_kick(void *e, int on, float p, float y, float r, float f)
{
    (void)e; (void)on; (void)y; (void)r; (void)f; kick = p; return 1;
}
static int get_kick(void *e, float v[4]) { (void)e; v[0] = kick; return 1; }
static int yaw(void *e, float y) { (void)e; return y == 45; }
static int clear_yaw(void *e) { (void)e; return 1; }
static int play(void *e, const sh_player_3p_anim_opts *o) { (void)e; return o->loop && o->rate == 2; }
static int stop(void *e, float b) { (void)e; return b == 0; }
static float demon_hp, demon_cam_dist, demon_cam_fov, demon_rm;
static int demon_reverts, demon_torso_ok;
static char demon_def[128];
static void *become_dm(void *p, const char *def, const sh_demon_become_opts *o)
{
    if (p != objects || !strcmp(def, "mods/p1test/missing")) return NULL;
    strcpy_s(demon_def, sizeof demon_def, def);
    demon_hp = (o && o->has_health) ? o->health : 300.0f;
    demon_cam_dist = (o && o->has_camera_distance) ? o->camera_distance : 140.0f;
    demon_cam_fov = (o && o->has_fov) ? o->fov : 96.0f;
    demon_present = 1;
    return objects + 3;
}
static int revert_dm(void *p)
{
    if (p != objects || !demon_present) return 0;
    demon_present = 0;
    demon_reverts++;
    return 1;
}
static void *cur_dm(void *p) { return (p == objects && demon_present) ? (objects + 3) : NULL; }
static void *owner_dm(void *d) { return (d == objects + 3 && demon_present) ? objects : NULL; }
static int cam_dm(void *d, float dist, int ms, int hf, float fov, int fms)
{
    (void)ms; (void)fms;
    if (d != objects + 3 || !demon_present) return 0;
    demon_cam_dist = dist;
    if (hf) demon_cam_fov = fov;
    return 1;
}
static int rm_dm(void *d, float pwr)
{
    if (d != objects + 3 || !demon_present) return 0;
    demon_rm = pwr;
    return 1;
}
static int torso_dm(void *d, const char *anim, int ms, int add)
{
    if (d != objects + 3 || !demon_present) return 0;
    demon_torso_ok = !strcmp(anim, "combat/axe_throw") && ms == 150 && add == 1;
    return demon_torso_ok;
}

int main(void)
{
    sh_script_engine e = { 0 };
    sh_script_player_engine pe = { 0 };
    sh_player_event ev = { objects, objects+1, "grenade", "use", 2, 1 };
    int f = 1, r = 2, u = 3, inhibited = 0;
    uint32_t buttons = 0;
    pe.skin_available = skins; pe.skin_current = skin; pe.skin_apply = apply;
    pe.invulnerability = read_timer; pe.set_invulnerability = set_timer;
    pe.get_gravity = get_gravity; pe.set_gravity_scale = set_gravity; pe.add_impulse = impulse;
    pe.get_water_level = get_water; pe.set_water_level = set_water; pe.get_move_type = move; pe.set_noclip = noclip;
    pe.is_on_ground = yes; pe.is_crouching = yes; pe.get_view_angles = angles;
    pe.set_view_kick = set_kick; pe.get_view_kick = get_kick;
    pe.set_body_yaw = yaw; pe.clear_body_yaw = clear_yaw;
    pe.play_3p_anim = play; pe.stop_3p_anim = stop;
    pe.become_demon = become_dm; pe.revert_demon = revert_dm;
    pe.demon_entity = cur_dm; pe.demon_owner = owner_dm;
    pe.set_demon_camera = cam_dm; pe.set_root_motion = rm_dm; pe.play_torso_anim = torso_dm;
    e.event = event;
    sh_script_player_set_engine(&pe);
    enabled = 1; expiry = 4100;
    start("api=1\nlocal p=assert(player.local_player())\n"
          "local list = player.skins(); assert(#list==2 and not list[1].mod and list[2].mod=='p1test' and list[2].name=='Blue')\n"
          "assert(p:skin()=='default' and p:set_skin('blue') and p:skin()==list[2].id)\n"
          "assert(not p:set_skin('missing') and not p:set_skin(false) and not p:set_skin('blue\\0bad'))\n"
          "assert(p:skin()==list[2].id and p:reset_skin() and p:skin()=='default')\n"
          "assert(players==nil and local_player==nil and player.all()[1]==p)\n"
          "assert(#player.all({alive=false})==0 and player.all({local_only=true,alive=true})[1]==p)\n"
          "assert(not pcall(player.all,42) and not pcall(player.all,{alive=1}) and not pcall(player.all,{local_only=0}))\n"
          "assert(not pcall(function() p:set_invulnerable(-1) end) and not pcall(function() p:set_invulnerable(.00001) end))\n"
          "assert(not pcall(function() p:set_invulnerable(1e9) end) and not pcall(function() p:set_invulnerable('no') end))\n"
          "assert(not pcall(function() p:set_view_angles({pitch=0,yaw='bad'}) end) and p:set_view_angles({pitch=3,yaw=4}))\n"
          "assert(not pcall(function() p:set_view_kick(1,2,3) end) and not pcall(function() p:gravity(2) end))\n"
          "assert(not pcall(function() p:add_impulse({1,2,3},{body=-1}) end))\n"
          "assert(not pcall(function() p:play_third_person_anim(1,{rate=0}) end))\n"
          "assert(p:is_invulnerable() and p:set_invulnerable(false) and not p:is_invulnerable())\n"
          "assert(p:set_invulnerable(true) and p:is_invulnerable() and p:set_invulnerable(1.25))\n"
          "assert(p:add_impulse({3,2,1},{body=2,point={7,8,9}}))\n"
          "assert(p:set_water_level(2) and p:water_level()==1 and p:is_on_ground() and p:is_crouching())\n"
          "assert(p:set_move_type('noclip') and p:move_type()=='noclip' and not p:set_move_type('dead'))\n"
          "assert(p:set_gravity(2)); local g,s=p:gravity(); assert(g.z==-800 and s==2)\n"
          "assert(p:set_view_angles(10,20) and p:view_angles().pitch==10)\n"
          "assert(p:set_view_kick({pitch=-4,yaw=2}) and p:view_kick().pitch==-4)\n"
          "assert(p:set_body_yaw(45) and p:body_yaw()==45 and p:clear_body_yaw() and p:body_yaw()==nil)\n"
          "assert(p:play_third_person_anim(3,{rate=2,loop=true}) and p:third_person_anim_state().playing)\n"
          "assert(p:stop_third_person_anim())\n"
          "assert(p:demon_entity()==nil and not p:is_demon_player() and p:demon_owner()==nil and not p:revert_demon())\n"
          "assert(not pcall(function() p:become_demon('') end) and not pcall(function() p:become_demon('x',{health=0}) end))\n"
          "assert(not pcall(function() p:become_demon('x',{camera_distance=-1}) end) and not pcall(function() p:become_demon('x',{fov=200}) end))\n"
          "assert(p:become_demon('missing')==nil)\n"
          "local dm=assert(p:become_demon('entities/marauder_demon',{health=600,camera_distance=145,fov=96}))\n"
          "assert(dm:is_demon_player() and dm:demon_owner()==p and p:demon_entity()==dm)\n"
          "assert(not pcall(function() dm:set_demon_camera(-5) end) and not pcall(function() dm:set_root_motion(-1) end))\n"
          "assert(not pcall(function() dm:play_torso_anim('') end) and not p:set_demon_camera(100))\n"
          "assert(dm:set_demon_camera(160,{duration=0.2,fov=102}) and dm:set_root_motion(1.0))\n"
          "assert(dm:play_torso_anim('combat/axe_throw',{blend=0.15,additive=true}))\n"
          "assert(p:revert_demon() and p:demon_entity()==nil)\n"
          "assert(not dm:is_demon_player() and dm:demon_owner()==nil and not dm:set_demon_camera(120) and not dm:set_root_motion(0) and not dm:play_torso_anim('x'))\n"
          "assert(p:become_demon('native:player/coop/demonplayer_revenant')~=nil)\n"
          "on.before_player_input('input',function(v,c) assert(v==p); c:set_button('USE'); assert(c:held('USE') and c:button('USE')~=0)\n"
          " assert(type(c:pressed('USE'))=='boolean' and not c:released('USE') and not c:key_held('SPACE'))\n"
          " c:clear_button('USE'); c:clear_move() end)\n"
          "on.before_player_use('a',function(v,target) assert(v==p and target~=nil); return false end)\n"
          "on.before_player_equipment('a',function(v,item,action) assert(item=='grenade' and action=='use'); return false end)\n"
          "on.player_inventory('a',function(v,item,action,n,a,b) assert(v==p and action=='added' and n==2 and a and not b) end)\n"
          "on.player_spawn('a',function(v,info) assert(v==p and info.first and info.count==2) end)\n"
          "on.sync_start('a',function(v,other,sync) assert(other~=nil and sync==p) end)\n"
          "on.sync_end('a',function(v,other,a,b,sync) assert(other~=nil and a and not b and sync==p) end)\n"
          "on.player_jump('a',function(v) assert(v==p) end)\n"
          "on.player_equipment('a',function(v,item,action) assert(action=='use') end)\n"
          "on.player_use('a',function(v,t) assert(v==p and t~=nil) end)\n", &e);
    CHECK(had_point && enabled && expiry == 1350);
    sh_script_player_dispatch_ucmd(sh_script_api_handle_of(objects), &f, &r, &u, &buttons, &inhibited);
    CHECK(!f && !r && !u && !buttons);
    CHECK(sh_script_player_event(SH_SCRIPT_HOOK_BEFORE_PLAYER_USE, &ev));
    CHECK(sh_script_player_event(SH_SCRIPT_HOOK_BEFORE_PLAYER_EQUIPMENT, &ev));
    sh_script_player_event(SH_SCRIPT_HOOK_PLAYER_USE, &ev);
    sh_script_player_event(SH_SCRIPT_HOOK_PLAYER_EQUIPMENT, &ev);
    sh_script_player_event(SH_SCRIPT_HOOK_PLAYER_SPAWN, &ev);
    sh_script_player_event(SH_SCRIPT_HOOK_PLAYER_JUMP, &ev);
    ev.sync = objects;
    sh_script_player_event(SH_SCRIPT_HOOK_SYNC_START, &ev);
    ev.flag_a = 1;
    sh_script_player_event(SH_SCRIPT_HOOK_SYNC_END, &ev);
    ev.action = "added";
    sh_script_player_event(SH_SCRIPT_HOOK_PLAYER_INVENTORY, &ev);
    running();
    CHECK(demon_hp == 300.0f && demon_cam_dist == 140.0f && demon_torso_ok && demon_rm == 1.0f);
    CHECK(!strcmp(demon_def, "player/coop/demonplayer_revenant") && demon_present == 1);
    sh_script_map_end();
    CHECK(!demon_present && demon_reverts == 2);
    CHECK(enabled && expiry == 4100);
    start("api=1\nlocal p=assert(player.local_player()); local uses=0\n"
          "on.before_player_equipment('quick',function(v,item,action)\n"
          " assert(v==p and item=='tesla' and action=='use'); uses=uses+1; if uses==1 then return false end end)\n"
          "on.player_equipment('quick',function(v,item,action)\n"
          " assert(uses==2 and v==p and item=='tesla' and action=='use'); uses=uses+1 end)\n"
          "after(.1,function() assert(uses==3) end)\n", &e);
    CHECK(!sh_script_player_throw_event(objects, "indexed", 3, 1));
    CHECK(!sh_script_player_throw_event(objects, NULL, 0, 1));
    CHECK(sh_script_player_throw_event(objects, "tesla", 0, 1));
    CHECK(!sh_script_player_throw_event(objects, "tesla", 0, 1));
    sh_script_player_throw_event(objects, "tesla", 0, 0);
    sh_script_tick(2.2, .016);
    running();
    sh_script_map_end();
    start("api=1\nlocal p=assert(player.local_player()); assert(p:set_invulnerable(true))\n"
          "after(.5,function() assert(player.local_player()==nil and #player.all()==0)\n"
          " assert(p:skin()==nil and not p:set_skin('blue') and not p:reset_skin())\n"
          " assert(p:is_invulnerable()==false and not p:set_invulnerable(1) and p:gravity()==nil)\n"
          " assert(p:body_yaw()==nil and p:third_person_anim_state()==nil and not p:clear_body_yaw())\n"
          " assert(p:demon_entity()==nil and p:become_demon('x')==nil and not p:revert_demon())\n"
          " assert(not p:set_gravity(1) and not p:set_water_level(0) and not p:add_impulse({0,0,1})) end)\n", &e);
    present = 0;
    sh_script_tick(2.6, 0.016);
    running();
    sh_script_map_end();
    CHECK(enabled && !expiry); /* Never restore a timer through a removed player. */
    present = second_player = 1;
    sh_script_set_realm(SH_API_REALM_CLIENT);
    start("api=1\nlocal p=assert(player.local_player()); local r=assert(player.all()[2])\n"
          "assert(r~=p and not r:set_view_kick({pitch=7}) and r:view_kick()==nil)\n"
          "assert(p:set_view_kick({pitch=3}) and p:view_kick().pitch==3)\n"
          "assert(not pcall(function() p:set_skin('blue') end))\n"
          "assert(not pcall(function() r:reset_skin() end))\n"
          "assert(not pcall(function() p:set_invulnerable(true) end))\n"
          "assert(not pcall(function() p:become_demon('x') end) and not pcall(function() p:revert_demon() end))\n"
          "assert(p:demon_entity()==nil and not p:is_demon_player() and p:demon_owner()==nil)\n"
          "assert(not pcall(function() r:add_impulse({1,2,3}) end))\n"
          "after(.5,function() assert(p:view_kick()==nil and not p:set_view_kick({pitch=9})) end)", &e);
    e.local_player = NULL;
    sh_script_api_set_engine(&e);
    sh_script_tick(2.6,.016);
    running();
    CHECK(kick==3 && !selected);
    sh_script_map_end();
    sh_script_set_realm(SH_API_REALM_SERVER);
    CHECK(!sh_script_bytes_in_use());
    return failures != 0;
}
