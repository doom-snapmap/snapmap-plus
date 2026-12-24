// run-tests: ..\src\backend\script\api\ui\script_api_ui_hud.c
#include "script_api_player_test.h"
#include "script/api/ui/script_api_hud.h"

static void *active;
static uint32_t mask = 2;
static int transition, resets, pushes;
static void *body(void *p) { (void)p; return objects+1; }
static void *camera(void *p) { (void)p; return active; }
static int set_camera(void *p, void *cam) { (void)p; active = cam; pushes++; return 1; }
static int release_camera(void *p, void *cam)
{
    (void)p;
    if (active != cam) return 0;
    active = NULL;
    return 1;
}
static int reset_camera(void *p) { (void)p; active = NULL; resets++; return 1; }
static int reasons(void *p, uint32_t *out) { (void)p; *out = mask; return 1; }
static int hands(void *p, int enable, int t, uint32_t bits)
{
    (void)p;
    transition = t;
    if (enable) mask &= ~bits; else mask |= bits;
    return 1;
}
static int fade(void *p, float dur, const float *a, const float *b, float hold, int priority)
{
    (void)p;
    return dur == .5f && a[0] == 1 && b[3] == 0 && hold == .25f && priority == 3;
}
static int letterbox(void *p, float dur, float from, float to)
{
    (void)p;
    return dur == .5f && from == 1 && to == 2;
}

static int placed_class(void *ent, const char *cls)
{
    if (ent != objects + 2) return is_class(ent, cls);
    return !strcmp(cls, "idEntity") || !strcmp(cls, "idSnapMapGameEntity_Camera");
}

int main(void)
{
    sh_script_engine e = { 0 };
    sh_script_camera_engine c = { 0 };
    sh_camera_snapshot snap = { { 11, 22, 33 }, { 1,0,0, 0,1,0, 0,0,1 }, 90, 75, 1, 2 };
    c.third_person_body = body; c.fp_reasons = reasons; c.set_fp_hands = hands;
    c.camera = camera; c.set_camera = set_camera; c.release_camera = release_camera; c.reset_camera = reset_camera;
    c.fade_screen = fade; c.fade_letterbox = letterbox;
    sh_script_camera_set_engine(&c);
    sh_script_hud_register();
    start("api=1\nlocal p=assert(player.local_player())\n"
          "local cam=assert(entity.all('camera')[1]); assert(p:camera()==nil)\n"
          "assert(p:third_person_body() and not p:set_camera(p:third_person_body()))\n"
          "assert(not pcall(function() p:set_fp_hands(false,{reason=1}) end))\n"
          "assert(not pcall(function() p:set_fp_hands(false,{transition=5}) end))\n"
          "assert(not pcall(function() p:fade_screen(.1,{from=3}) end))\n"
          "assert(not pcall(function() p:fade_screen(.1,{hold=-1}) end))\n"
          "assert(not pcall(function() p:fade_screen(.1,{priority=1.1}) end))\n"
          "assert(cam:activate(p) and p:camera()==cam and p:set_camera(cam))\n"
          "assert(cam:view()==nil and cam:fov()==nil and cam:deactivate())\n"
          "assert(p:set_camera(cam) and p:release_camera(cam) and p:camera()==nil)\n"
          "assert(p:release_camera() and cam:activate())\n"
          "after(.5,function() assert(cam:view()==nil and cam:fov()==nil) end)\n"
          "after(1,function() local v=assert(cam:view()); local x,y=cam:fov()\n"
          " assert(v.origin.y==22 and v.forward.x==1 and v.left.y==1 and v.up.z==1)\n"
          " assert(x==90 and y==75 and v.fov==x and v.fov_y==y) end)\n"
          "local visible,bits=p:fp_hands(); assert(not visible and bits==2)\n"
          "assert(p:set_fp_hands(true,{reason=2}) and p:fp_hands())\n"
          "assert(p:set_fp_hands(false,{transition=3}) and not p:fp_hands())\n"
          "assert(p:fade_screen(.5,{from={1,0,0,1},to={0,0,0,0},hold=.25,priority=3}))\n"
          "assert(p:fade_letterbox(.5,1,2))\n", &e);
    CHECK(active == objects+2 && pushes == 3 && resets == 1);
    CHECK(mask == 4 && transition == 3);
    sh_script_camera_publish(&snap);
    sh_script_tick(2.6, 0.016);
    running();
    snap.camera_id = 3;
    sh_script_camera_publish(&snap);
    sh_script_tick(3.1, 0.016);
    running();
    sh_script_map_end();
    CHECK(!active && mask == 2);
    start("api=1\nlocal p=player.local_player(); local cam=assert(entity.all('camera')[1])\n"
          "after(.5,function() assert(not p:set_camera(cam) and not p:release_camera(cam))\n"
          " assert(not cam:activate(p) and not cam:deactivate(p) and cam:view()==nil and cam:fov()==nil) end)\n", &e);
    camera_present = 0;
    sh_script_tick(2.6, 0.016);
    running();
    sh_script_map_end();
    CHECK(resets == 1 && !active);
    camera_present = 1;
    start("api=1\nlocal p=player.local_player()\n"
          "after(.5,function() local cam=assert(entity.all('camera')[1])\n"
          " assert(#entity.all('idCamera')==0 and cam==entity.all('idSnapMapGameEntity_Camera')[1])\n"
          " assert(cam==entity.all('snapmap_camera')[1] and cam:activate(p) and p:camera()==cam)\n"
          " assert(cam:view()==nil and ui.world_to_screen({100,0,0})==nil) end)\n"
          "after(1,function() local cam=assert(p:camera())\n"
          " local v=assert(cam:view()); local x,y=cam:fov()\n"
          " assert(v.fov==90 and x==90 and y==75 and cam:deactivate(p))\n"
          " assert(not p:camera() and cam:view()==nil and select(3,ui.world_to_screen({100,0,0}))) end)\n", &e);
    e.is_class = placed_class;
    sh_script_api_set_engine(&e);
    sh_camera_snapshot normal = { {0}, {1,0,0, 0,1,0, 0,0,1}, 90, 75, 1, SH_SCRIPT_SPAWN_ID_NONE };
    sh_script_camera_publish(&normal);
    sh_script_tick(2.6, 0.016);
    running();
    CHECK(pushes == 4 && active);
    snap.origin[0] = 200;
    sh_script_camera_publish(&snap);
    sh_script_tick(3.1, 0.016);
    running();
    CHECK(!active && sh_script_camera_snapshot(&snap) && snap.camera_id == SH_SCRIPT_SPAWN_ID_NONE);
    sh_script_map_end();
    CHECK(!sh_script_camera_snapshot(&snap));
    /* A camera activated by the map has no script-owned stack entry. */
    start("api=1\nafter(.5,function() local p=player.local_player()\n"
          " assert(p:camera():deactivate(p) and select(3,ui.world_to_screen({100,0,0}))) end)\n", &e);
    sh_script_camera_publish(&normal);
    active = objects+2;
    snap = normal;
    snap.camera_id = 3;
    snap.origin[0] = 200;
    sh_script_camera_publish(&snap);
    sh_script_tick(2.6, 0.016);
    running();
    CHECK(!active && sh_script_camera_snapshot(&snap) && snap.camera_id == SH_SCRIPT_SPAWN_ID_NONE);
    sh_script_map_end();
    second_player = 1;
    sh_script_set_realm(SH_API_REALM_CLIENT);
    mask = 0;
    start("api=1\nlocal p=assert(player.local_player()); local r=assert(player.all()[2])\n"
          "assert(r~=p and not r:set_fp_hands(false) and r:fp_hands()==nil)\n"
          "assert(not r:set_camera(nil) and not r:fade_letterbox(.5,1,2))\n"
          "assert(p:set_fp_hands(false))\n"
          "after(.5,function() assert(not p:set_fp_hands(true) and p:fp_hands()==nil) end)\n", &e);
    CHECK(mask == 4);
    local_index = 2;
    sh_script_tick(2.6,.016);
    running();
    sh_script_map_end();
    CHECK(mask == 4);
    sh_script_set_realm(SH_API_REALM_SERVER);
    CHECK(!sh_script_bytes_in_use());
    return failures != 0;
}
