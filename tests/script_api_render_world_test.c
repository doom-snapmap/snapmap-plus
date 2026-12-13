// run-tests: ..\src\backend\script\api\ai\script_api_ai_summon.c ..\src\backend\script\api\physics\script_api_physics_bind.c ..\src\backend\script\script_api_reflect.c ..\src\backend\script\script_reflect.c
#define SH_RENDER_FIXTURE_ONLY
#include "script_api_render_combat_test.c"

#define FIELD(p,off,type) (*(type *)((unsigned char *)(p)+(off)))
static unsigned char gm[0x298140], rw[64], areas[128], portals[32], root[80], mgr[0x7b50], tracker[0x320];
static unsigned char lamp[0x1000], model[0x200], decl[128], decls[64], store[256], op[8];
static unsigned char *model_ptr = model, *parm_store = store, *item = decl;
static unsigned char **store_slot = &parm_store;
static float values[4] = {1,2,3,4};
static int dest, writes, dirty;
static void *vt[77], *lvt[36], *mvt[602];

static void *game(void) { return gm; }
static void *resolve(uint32_t id) { return id == g_ents[0].id ? (g_ents[0].alive ? lamp : NULL) : h_resolve(id); }
static uint32_t spawn_id(void *e) { return e == lamp ? g_ents[0].id : f_spawn_id(e); }
static int kind(void *e) { return e == lamp ? SH_SCRIPT_KIND_OTHER : f_kind(e); }
static int is_light(void *p, const char *name)
{
    return p == lamp && (!strcmp(name, "idLight") || !strcmp(name, "idSnapMapGameEntity_Light"));
}
static unsigned char **get_model(void *p) { (void)p; return &model_ptr; }
static void active(void *e, int flag) { CHECK(e == lamp && flag == 8); ++dirty; }
static void power(void *e, float v) { FIELD(e, 0xf74, float) = v; }
static void turn(void *e, unsigned char v) { FIELD(e, 0xf78, unsigned char) = v; }
static void color(void *e, const float *v) { memcpy((char *)e+0xf64, v, 16); }
static int area(void *w, const float *v) { CHECK(w == rw && v[0] == 0); return 0; }
static void set_bits(void *w, int i, unsigned mask)
{
    CHECK(w == rw && i == 0 && FIELD(areas,0x70,int) == 1);
    FIELD(portals,0x10,unsigned) = mask;
    ++writes;
}
static unsigned char trace(void *w, float *hit, const float *a, const float *b)
{
    CHECK(w == rw && a[1] == 0 && b[1] == 10);
    hit[0] = .5f; hit[2] = 5; hit[6] = 1;
    return 1;
}
static void *get_decl(const char *type, const char *name)
{
    return !strcmp(type,"renderParm") && !strcmp(name,"color") ? decl : NULL;
}
static void *get_list(const char *type, void **reg) { (void)type; (void)reg; return decls; }
static void set_global(void *s, void *d, const float *v)
{
    CHECK(s == store && d == decl);
    memcpy(store+0x80, v, 16);
}
static void set_poi(void *m, int *i, void *e) { CHECK(m == mgr); FIELD(tracker,*i*0xa0+128,void *) = e; }
static void remove_poi(void *m, void *e)
{
    CHECK(m == mgr && e == lamp);
    FIELD(tracker,128,void *) = NULL;
}


#include "script/script_api_reflect.h"

static int class_size(void *ctx, const char *name, uint32_t *size)
{
    (void)ctx;
    if (!strcmp(name,"portalArea_t")) *size = 184;
    else if (!strcmp(name,"portalOpening_t")) *size = 96;
    else if (!strcmp(name,"doublePortal_t")) *size = 32;
    else return 0;
    return 1;
}
static const char *parent_class(void *ctx, const char *name) { (void)ctx; (void)name; return NULL; }
static int field(void *ctx, const char *name, uint32_t i, sh_rf_field *out)
{
    sh_rf_field f = {"int", "", "areaNum", 0, 4};
    (void)ctx;
    if (i) return 0;
    if (!strcmp(name,"portalOpening_t")) f.name = "intoArea";
    if (!strcmp(name,"doublePortal_t")) { f.name = "blockingBits"; f.offset = 16; }
    *out = f;
    return 1;
}
static int read_mem(void *ctx, const void *p, void *out, size_t n) { (void)ctx; memcpy(out,p,n); return 1; }
static int radius_event(void *ent, const char *name, const sh_script_earg *a, int n, sh_script_earg *ret, int post)
{
    if (ent != lamp) return f_event(ent, name, a, n, ret, post);
    CHECK(!strcmp(name,"setRadiusXYZ") && n == 3);
    for (int i=0;i<3;++i) FIELD(lamp,0xc9c+i*4,float) = a[i].f;
    return 1;
}

static int draws, debug_enabled;
static int cvar_set(lua_State *L)
{
    CHECK(!strcmp(lua_tostring(L,1),"r_showDebugTools"));
    debug_enabled = lua_toboolean(L,2);
    lua_pushboolean(L,1);
    return 1;
}
static int cvar_get(lua_State *L) { lua_pushinteger(L,debug_enabled); return 1; }
static const sh_script_api_row console_rows[] = {
    { "get", cvar_get, SH_SCRIPT_API_FIELD, SH_API_NS_CONSOLE, SH_API_REALM_SHARED, SH_API_TEARDOWN_NONE, SH_API_NO_UPVALUE, 1 },
    { "set", cvar_set, SH_SCRIPT_API_FIELD, SH_API_NS_CONSOLE, SH_API_REALM_SHARED, SH_API_TEARDOWN_CVAR, SH_API_NO_UPVALUE, 1 }
};
static void *get_debug(void *w) { return w; }
static void box(void *p, const float *c, const float *bounds, const float *o, int ms, unsigned char depth)
{
    CHECK(p == rw && c[1] == 1 && bounds[4] == 10 && o[0] == 1 && ms == 500 && depth == 0);
    ++draws;
}
static void poly(void *p, const float *c, const void *w, int ms, unsigned char depth)
{
    CHECK(p == rw && c[1] == .5f && FIELD(w,8,int) == 3 && FIELD(w,16,float *)[6] == 10 && !ms && depth);
    ++draws;
}
static void label(void *p, const char *text, const float *pos, float scale, float angle, const float *c,
                  unsigned char center, int ms, unsigned char depth, unsigned char bold)
{
    CHECK(p == rw && !strcmp(text,"Hi") && pos[0] == 0 && scale == 2 && !angle && c[3] == 1);
    CHECK(center && !ms && depth && bold);
    ++draws;
}


/* Two mods make independent journal entries for the same portal on one map. */
static int both_list(void *ctx, const char *salt, sh_script_file_fn fn, void *fnctx)
{
    (void)salt;
    return src_list(ctx, SALT, fn, fnctx);
}
static int both_read(void *ctx, const char *salt, const char *rel, char **text, size_t *len)
{
    const char *state = strcmp(salt, SALT) ? "2" : "1";
    sprintf_s(g_text,sizeof g_text,"api=1\non.map_start(function() assert(render.set_portal_state(0,%s)) end)",state);
    return src_read(ctx, SALT, rel, text, len);
}
static void two_mods(void)
{
    sh_script_mod_desc mods[2] = {{SALT,"First"}, {"render02","Second"}};
    sh_script_source both={NULL,both_list,both_read,src_release};
    FIELD(areas,0x70,int) = 1;
    FIELD(portals,0x10,int) = 4;
    writes = 0;
    world();
    sh_script_map_start(mods, 2, &both, 3, 5.0);
    sh_script_api_frame();
    sh_script_tick(5.0, .016);
    CHECK(sh_script_status(SALT)==SH_SCRIPT_RUNNING);
    CHECK(sh_script_status("render02")==SH_SCRIPT_RUNNING);
    CHECK(sh_script_teardown_open(SH_API_TEARDOWN_ENVIRONMENT,SALT)==1);
    CHECK(sh_script_teardown_open(SH_API_TEARDOWN_ENVIRONMENT,"render02")==1);
    CHECK(writes == 2 && FIELD(portals,0x10,int) != 4);
    sh_script_map_end();
    CHECK(writes == 3 && FIELD(portals,0x10,int) == 4);
}

int main(void)
{
    sh_script_engine e = k_engine;
    sh_render_engine r = {game, 8, get_list, &store_slot, set_global, active, turn, power, NULL, NULL, NULL, set_poi};
    sh_rf_host host = {NULL, class_size, parent_class, field, NULL, NULL, read_mem};
    e.event = radius_event;
    e.is_class = is_light;
    e.resolve = resolve;
    e.spawn_id = spawn_id;
    e.kind = kind;
    e.decl = get_decl;
    setup_render(&e, &k_combat, &r);
    sh_script_handles_set_resolver(resolve);
    sh_script_reflect_ops ops = {0};
    sh_script_api_reflect_set(&host,&ops);
    sh_script_api_add_rows(console_rows,2);
    FIELD(gm,0x285bf0,void *) = rw;
    FIELD(gm,0x298128,void *) = root;
    FIELD(root,0x48,void *) = mgr;
    FIELD(mgr,0,void *) = mvt;
    mvt[601] = (void *)remove_poi;
    mgr[0x7b30] = 1;
    FIELD(mgr,0x7b38,void *) = tracker;
    FIELD(rw,0,void *) = vt;
    FIELD(rw,8,void *) = areas;
    FIELD(areas,0x68,void *) = portals;
    FIELD(areas,0x70,int) = 1;
    FIELD(areas,0x50,void *) = areas;
    FIELD(areas,0x58,int) = 1;
    FIELD(portals,0,void *) = FIELD(portals,8,void *) = &dest;
    vt[63] = (void *)trace;
    vt[74] = vt[75] = (void *)area;
    vt[76] = (void *)set_bits;
    FIELD(lamp,0,void *) = lvt;
    lvt[28] = (void *)get_model;
    lvt[35] = (void *)color;
    FIELD(lamp,0xea8,void *) = lamp;
    FIELD(model,0x174,float) = .5f;
    FIELD(model,0x1b0,void *) = op;
    FIELD(model,0x1b8,int) = FIELD(model,0x1bc,int) = 1;
    FIELD(model,0x1c8,void *) = values;
    FIELD(op,2,short) = 1;
    FIELD(decl,0x68,int) = 1;
    FIELD(decls,0x20,void *) = &item;
    FIELD(decls,0x28,int) = 1;

    checked_run(
        "assert(render.environment()==nil and render.area_at(a)==0 and render.find_portal(a,b)==0)\n"
        "local t=render.trace_visible(a,b); assert(t.hit and t.position.y==5 and t.normal.z==1)\n"
        "for _,i in ipairs({-2,-1,1,4294967296}) do assert(not render.set_portal_state(i,3) and "
        "render.portal_state(i)==nil and render.portal_data(i)==nil) end\n"
        "assert(not render.set_portal_state(0,8) and render.set_portal_state(0,2))\n"
        "local data=render.portal_data(0); assert(data.area==0 and data.into_area==0 and data.blocking_bits==2)\n"
        "assert(render.portal_state(0)==2 and render.set_portal_state(0,1))\n"
        "assert(render.set_parm(1,{2,3,4,5}) and render.parm('color')[3]==4)\n"
        "assert(not render.set_parm(-1,1) and not pcall(render.set_parm,1,{}))\n"
        "assert(e:opacity()==.5 and e:render_parm(1)[4]==4 and e:refresh_visuals())\n"
        "assert(not e:is_on() and e:set_on(true) and e:is_on())\n"
        "assert(e:set_intensity(2) and e:set_intensity(3) and e:intensity()==3)\n"
        "assert(e:set_color({1,.5,0}) and e:color()[2]==.5)\n"
        "assert(e:radius().x==0 and e:set_radius({12,13,14}) and e:radius().y==13 and not pcall(function() e:set_radius(-1) end))\n"
        "assert(e:set_poi({element=0}) and e:poi()==0 and render.clear_pois() and e:poi()==nil)\n"
        "assert(e:set_poi({}) and not pcall(function() e:set_poi({element=5}) end))\n"
        "assert(not pcall(function() render.cvar('unknown') end) and not pcall(function() render.set_cvar('unknown',0) end))\n"
        "assert(not render.draw_box(a,b) and not render.draw_polygon({a,b,{0,0,1}}) and not render.draw_text('x',a))\n"
        "assert(not pcall(render.draw_polygon,{a,b}))\n");
    CHECK(writes == 2 && dirty == 6 && FIELD(store,0x80,float) == 2);
    sh_script_map_end();
    CHECK(writes == 3 && FIELD(portals,0x10,int) == 0 && FIELD(store,0x80,float) == 0);
    CHECK(!lamp[0xf78] && FIELD(lamp,0xf74,float) == 0 && FIELD(tracker,128,void *) == NULL);
    vt[39] = (void *)get_debug;
    vt[21] = (void *)poly;
    vt[22] = (void *)box;
    vt[23] = (void *)label;
    checked_run(
        "assert(render.set_cvar('r_showDebugTools',false) and render.cvar('r_showDebugTools')==0)\n"
        "assert(render.draw_box(a,b,{duration=.5,depth_test=false,origin={1,2,3}}))\n"
        "assert(render.draw_polygon({a,b,{1,2,3}},{color={1,.5,0}}))\n"
        "assert(render.draw_text('Hi',a,{scale=2,center=true,bold=true}))\n"
        "assert(render.cvar('r_showDebugTools')==1 and render.set_portal_state(0,2) and e:set_on(true))");
    CHECK(draws == 3);
    g_ents[0].alive = 0;
    FIELD(areas,0x70,int) = 0;
    sh_script_map_end();
    CHECK(writes == 4 && lamp[0xf78]);
    two_mods();
    return finish_render();
}
