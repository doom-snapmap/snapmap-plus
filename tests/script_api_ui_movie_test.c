// run-tests: ..\src\backend\script\api\player\script_api_player_camera.c
#define SH_UI_FIXTURE_ONLY
#include "script_api_ui_hud_test.c"
#include "script/api/ui/ui_movie.h"
#include "script/script_policy.h"

static int writes, reads, calls, destroyed, rendered, events, blocked;
static void *vt[11], *native_vt[11], *object = vt;
static ui_value attr, bound;
static unsigned char sprite[64];
static int console_set(lua_State *L)
{
    CHECK(!strcmp(lua_tostring(L,1),"presentation") && lua_tointeger(L,2)==3);
    ++writes;
    lua_pushboolean(L, 1);
    return 1;
}
static int console_get(lua_State *L) { ++reads; lua_pushinteger(L,3); return 1; }
static const sh_script_api_row console_rows[] = {
    {"get",console_get,SH_SCRIPT_API_FIELD,SH_API_NS_CONSOLE,SH_API_REALM_SHARED,SH_API_TEARDOWN_NONE,SH_API_NO_UPVALUE,1},
    {"set",console_set,SH_SCRIPT_API_FIELD,SH_API_NS_CONSOLE,SH_API_REALM_SHARED,SH_API_TEARDOWN_CVAR,SH_API_NO_UPVALUE,1}
};
static ui_value *get(void *obj, ui_value *out, const char *name, int proto)
{
    CHECK(obj == &object && proto);
    if (!strcmp(name, "twice")) *out = bound;
    else if (!strcmp(name,"x")) *out = attr;
    else if (!strcmp(name,"child")) { out->type = 8; out->object = obj; }
    return out;
}
static void set(void *obj, const char *name, ui_value *value)
{
    CHECK(obj == &object && !strcmp(name,"x"));
    attr = *value;
}
static void clear(void *obj) { CHECK(obj); }
static void global(void *mv, const char *name, ui_value *value)
{
    CHECK(mv && !strcmp(name,"twice"));
    bound = *value;
    ++calls;
}
static void init(void *obj) { CHECK(obj); }
static void *function(ui_value *v) { return v->type == 8 ? v->object : NULL; }
static void release(ui_value *v) { (void)v; }
static void cvar(void *mv, int offset, const char *name)
{
    void *obj = (uint8_t *)mv + offset;
    ui_value args[2] = {0}, out = {0};
    args[0].type = 3;
    args[0].string = name;
    args[1].type = 5;
    args[1].integer = 3;
    ui_list params = {args, 2, 2};
    ((ui_call)(*(void ***)obj)[10])(obj, &out, &object, &params);
    if (offset == 0xfe0 && !strcmp(name,"presentation")) CHECK(out.type == 5 && out.integer == 3);
    else CHECK(!out.type);
}
static void ctor(void *m, const char *name, void *sound, int flags)
{
    CHECK(!sound && !flags && !strcmp(name, "mods/" SALT "/intro"));
    UI_FIELD(m,0x190,void *) = &object;
    UI_FIELD(m,0x1a0,void *) = sprite;
    UI_FIELD(sprite,0x18,void *) = &object;
    UI_FIELD(m,0x1bc,float) = 640;
    UI_FIELD(m,0x1c0,float) = 360;
    UI_FIELD(m,0xfe0,void **) = native_vt;
    UI_FIELD(m,0x10a8,void **) = native_vt;
    sh_ui_movie_before_root(sprite);
    CHECK(native_vt[10] == NULL);
    cvar(m,0x10a8,"private");
    cvar(m,0x10a8,"readonly");
    cvar(m,0x10a8,"server");
    cvar(m,0xfe0,"private");
    blocked = !writes && !reads;
    cvar(m,0x10a8,"presentation");
    cvar(m,0xfe0,"presentation");
}
static void dtor(void *m) { CHECK(!UI_FIELD(m,0x1b4,char)); ++destroyed; }
static void activate(void *m, int time) { CHECK(time>=0); UI_FIELD(m,0x1b4,char)=1; }
static void deactivate(void *m) { UI_FIELD(m,0x1b4,char)=0; }
static void render(void *m, void *gui, int time, int force)
{
    CHECK(m && gui && time == 1250 && force);
    ++rendered;
}
static unsigned char input(void *m, ui_event *ev) { CHECK(m && ev->type==1); ++events; return 1; }

int main(void)
{
    static const sh_api_cvar_policy policy[] = {
        {"presentation",SH_API_ACCESS_WRITE_RESTORE,SH_API_REALM_CLIENT},
        {"private",SH_API_ACCESS_NONE,SH_API_REALM_CLIENT},
        {"readonly",SH_API_ACCESS_READ,SH_API_REALM_CLIENT},
        {"server",SH_API_ACCESS_WRITE_RESTORE,SH_API_REALM_SERVER}
    };
    ui_movie_ops ops = {ctor,dtor,activate,deactivate,render,input,global,init,function,NULL,NULL,release};
    vt[4]=(void *)get;
    vt[5]=(void *)set;
    native_vt[3]=(void *)clear;
    setup_ui();
    sh_policy_override(SH_POLICY_CVAR, policy, 4);
    sh_script_api_add_rows(console_rows, 2);
    sh_ui_movie_test(&ops);
    sh_ui_movie_register(NULL);
    refused("api=1\nui.movie(native('stock'))","own content");
    run("api=1\non.map_start(function()\n"
        " m=assert(ui.movie('intro')); assert(m:exists() and not m:is_shown() and not m:focus(true))\n"
        " assert(m:show() and m:focus(true) and m:is_focused())\n"
        " assert(m:hide() and not m:is_shown() and not m:is_focused())\n"
        " assert(m:show() and m:focus(true))\n"
        " assert(m:set_value('_root.child.x',4) and m:value('child.x')==4)\n"
        " assert(m:set_value('x','Hello') and m:value('x')=='Hello' and m:value('absent')==nil)\n"
        " assert(m:set_value('x',false) and m:value('x')==false and not m:set_value('_global.setCVarInteger',1))\n"
        " assert(not m:on('getCVarInteger',function() end))\n"
        " assert(m:on('twice',function(n) return n*2 end) and m:call('_global.twice',3)==6)\n"
        " assert(m:on('twice',nil) and m:call('_global.twice')==nil)\n"
        " on.hud_paint('film',function(hud) assert(hud.movie(m,{time=1.25,force=true})) end)\n"
        " print('movie ok') end)");
    CHECK(has(log_now(), "movie ok"));
    CHECK(blocked && writes == 1 && reads == 1 && calls == 2);
    CHECK(g_own[0xc45a]);
    ui_event ev = {1,7,1};
    site_ui_input_event ctx = {0};
    ctx.p1 = &ev;
    sh_script_hook_dispatch(SH_SCRIPT_HOOK_BEFORE_INPUT_EVENT,sh_ui_input_push,sh_ui_input_result,&ctx);
    CHECK(events == 1 && ctx.skip);
    sh_hud_op op = {0};
    CHECK(sh_script_hud_copy_ops(&op,1)==1 && op.kind==SH_HUD_OP_MOVIE);
    sh_ui_draw_movie(op.movie,&object,op.movie_ms,op.flags);
    int code = finish_ui();
    sh_ui_draw_movie(op.movie,&object,0,0);
    CHECK(destroyed==1 && rendered==1 && !g_own[0xc45a]);
    return code || g_fail;
}
