// run-tests: ..\src\backend\mp_json.c ..\src\backend\modmap.c
#include "script/api/snapmap/script_api_snapmap_test.h"

static sh_script_node_value values[10][5];
static int events, notified, outputs;

static int count(void *ctx, int type) { return 1; }
static int get(void *ctx, int type, int i, sh_script_node_value *out)
{
    *out = values[type][out->slot];
    return 1;
}
static int set(void *ctx, int type, int i, const sh_script_node_value *v, sh_script_node_value *stored)
{
    *stored = values[type][v->slot] = *v;
    return 1;
}
static int event(void *ctx, int i, sh_script_handle by)
{
    CHECK(i == 0 && sh_script_handle_spawn_id(by) == 2);
    ++events;
    return 1;
}
static int slot(void *ctx, sh_script_handle h) { return sh_script_handle_spawn_id(h) == 1 ? 2 : -1; }
static int output(void *ctx, sh_script_handle h, const char *pin, sh_script_handle by)
{
    ++outputs;
    return !strcmp(pin, "done");
}
static int mark(lua_State *L) { ++notified; return 0; }
int sh_snap_push_resource(lua_State *, void *);
int sh_snap_push_variable(lua_State *, void *);

int main(void)
{
    const char *map = "{\"entities\":[],\"variables\":{"
        "\"color\":[{\"info\":{\"name\":\"c\"}}],\"playerResource\":[{\"info\":{\"name\":\"p\"}}],"
        "\"teamResource\":[{\"info\":{\"name\":\"t\"}}],\"persistentInteger\":[{\"info\":{\"name\":\"i\"}}],"
        "\"customEvent\":[{\"info\":{\"name\":\"start\"}}],\"cachedEntity\":[{\"info\":{\"name\":\"e\"}}]}}";
    sh_script_node_ops ops = {0};
    sh_script_logic_node_ops ln = {0};
    site_snapmap_resource r = {0};
    site_snapmap_variable v = {0};
    char err[128];
    CHECK(sh_script_node_map_load(map, strlen(map), err, sizeof err));
    ops.var_count = count;
    ops.var_get = get;
    ops.var_set = set;
    ops.event = event;
    ops.player_slot = slot;
    ln.fire_output = output;
    sh_script_node_set_ops(&ops);
    sh_script_logic_node_set_ops(&ln);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "mark", mark);
    start("api = 1\n"
          "on.variable('watch',function(k,v,w) assert((k=='p' and v==8 and w==2) or (k=='i' and v==19 and w==nil)) mark() end)\n"
          "on.node_input('*','start',function(n,a,p) assert(n:fire_output('done',a)) end)\n"
          "on.map_start(function()\n"
          "assert(node==nil and snapmap.node('abc').name=='abc')\n"
          "local ok,n=snapmap.node('absent'):fire() assert(not ok and n==0)\n"
          "assert(type(ent(1):node_props())=='table')\n"
          "local ok,c=vars.set('c',{r=.5,g=.25,b=0,a=1}) assert(ok and c.r==.5 and vars.get('c').g==.25)\n"
          "assert(vars.set('p',8,ent(1)) and vars.get('p',2)==8)\n"
          "assert(vars.set('t',9,4) and vars.get('t',4)==9)\n"
          "assert(vars.set('i',19) and vars.get('i')==19)\n"
          "assert(vars.set('e',ent(2)) and vars.get('e')==ent(2))\n"
          "assert(vars.set('e',nil) and vars.get('e')==nil)\n"
          "assert(vars.fire('start',ent(2)))\n"
          "assert(not pcall(vars.set,'t',2,5) and not pcall(vars.get,'p',-1))\n"
          "assert(not pcall(vars.set,'c',{}) and not pcall(vars.fire,'i') and not pcall(vars.get,'start'))\n"
          "end)\n");
    running();
    CHECK(events == 1);
    r.p1 = SH_SCRIPT_VAR_PLAYER; r.p3 = 2;
    v.p1 = SH_SCRIPT_VAR_PERSIST;
    sh_script_hook_dispatch(SH_SCRIPT_HOOK_VARIABLE, sh_snap_push_resource, NULL, &r);
    sh_script_hook_dispatch(SH_SCRIPT_HOOK_VARIABLE, sh_snap_push_variable, NULL, &v);
    CHECK(notified == 2);
    CHECK(sh_script_node_dispatch_input(sh_script_api_handle_of(&ents[1]), 0, "test", "test", "start", NULL, 0, NULL, 0) == 1);
    CHECK(outputs == 1);
    running();
    sh_script_map_end();
    sh_script_node_map_clear();
    return fail;
}
