// run-tests: ..\src\backend\script\api\player\script_api_player_camera.c
#define SH_UI_FIXTURE_ONLY
#include "script_api_ui_hud_test.c"
#include "script/api/ui/ui_player.h"

static ui_element items[4];
static ui_motor motors[4];
static int visible, notices, stops;
static void *material[2]={NULL,"_white"}, *named[2]={NULL,"buzz"};
static void *find_decl(const char *type, const char *name)
{
    if (!strcmp(type,"rumble") && !strcmp(name,"buzz")) return named;
    if (!strcmp(type,"material") && !strcmp(name,"_white")) return material;
    return NULL;
}
static void make(ui_idstr *s, const char *text) { s->data=text; }
static void drop(ui_idstr *s) { (void)s; }
static int create(void *hud, ui_idstr *s)
{
    ui_list *list = (ui_list *)((uint8_t *)hud + 0x46e8);
    list->data = items;
    list->capacity = 4;
    CHECK(strstr(s->data,"smp_" SALT "_")==s->data);
    items[list->count++].name.data = _strdup(s->data);
    return 1;
}
static int destroy(void *hud, ui_idstr *s)
{
    ui_list *list = (ui_list *)((uint8_t *)hud + 0x46e8);
    for (int i=0; i<list->count; ++i) {
        if (strcmp(items[i].name.data,s->data)) continue;
        free((void *)items[i].name.data);
        items[i]=items[--list->count];
        return 1;
    }
    return 0;
}
static void layout(void *hud, int state, int remember)
{
    if (remember) UI_FIELD(hud,0x33c,int)=UI_FIELD(hud,0x334,int);
    UI_FIELD(hud,0x334,int)=UI_FIELD(hud,0x338,int)=state;
}
static void notify(void *hud, ui_notice *n)
{
    CHECK(n->kind==0x80000 && n->strings.count==1 && n->delay==500);
    CHECK(!strcmp(((ui_idstr *)n->strings.data)->data,"Ready"));
    ++UI_FIELD(hud,0x2f8,int);
    ++notices;
}
static int shown(void) { return visible; }
static void rumble(void *p, void *d, float *o, int force)
{
    (void)o; (void)force;
    CHECK(p==g_own+0x45cd0);
    motors[1].decl=d;
    motors[1].active=1;
    ++motors[1].start;
}
static void raw(void *p,float a,int am,float b,int bm,float c,int cm,float d,int dm,float *o,int force)
{
    (void)a; (void)am; (void)c; (void)cm; (void)d; (void)dm;
    CHECK(b==0.5f && bm==125);
    rumble(p,NULL,o,force);
}
static void stop(void *p, void *d)
{
    CHECK(p && d==named);
    motors[1].active=0;
    ++stops;
}
static const char *enum_name(const char *e, long long n)
{
    (void)e;
    return n ? "HUDSTATE_NORMAL" : "HUDSTATE_NONE";
}
static int enum_value(const char *e,const char *s,long long *n)
{
    (void)e;
    *n=1;
    return !strcmp(s,"HUDSTATE_NORMAL");
}
static int enable(lua_State *L)
{
    (void)L;
    UI_FIELD(g_own,0x45ce0,void *)=motors;
    UI_FIELD(g_own,0x45ce8,int)=4;
    motors[0].active=1;
    visible=1;
    return 0;
}
int main(void)
{
    ui_player_ops ops={make,make,drop,create,destroy,layout,notify,shown,rumble,raw,stop,enum_name,enum_value};
    g_engine_fake.decl=find_decl;
    setup_ui();
    sh_ui_player_test(&ops);
    sh_ui_player_register(NULL);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL,"enable",enable);
    refused("api=1\nent(0):set_hud_state('invalid')","Choose a member");
    refused("api=1\nent(0):rumble({bad=true})","Unknown rumble option");
    refused("api=1\nent(0):rumble({low=2})","levels from 0 to 1");
    run("api=1\nlocal p=ent(0)\n"
        "assert(not p:rumble({}) and not p:rumble('missing'))\n"
        "assert(not ent(1):hud_element('remote') and not ent(1):rumble({low=1}))\n"
        "local a=assert(ui.hud_element('first',{text='First'}))\n"
        "local b=assert(p:hud_element('second',{visible=false,rect={1,2,3,4}}))\n"
        "assert(not ui.hud_element('first') and a:remove() and not a:exists() and not a:show())\n"
        "assert(b:exists() and not b:is_shown() and b:show() and b:is_shown() and b:hide())\n"
        "assert(b:set_text('OK') and b:text()=='OK' and b:set_text_scale(1.5) and b:text_scale()==1.5)\n"
        "assert(b:rect()[3]==3 and b:set_rect(2,3,4,5) and b:rect()[4]==5)\n"
        "assert(b:set_color({0,1,0,1}) and b:color()[2]==1 and b:set_uv(0,0,1,0.5) and b:uv()[4]==0.5)\n"
        "assert(b:set_alignment('right') and b:alignment()=='right')\n"
        "assert(b:set_material(native('_white')) and b:material()=='_white' and not b:set_material('missing'))\n"
        "assert(p:hud_state()=='HUDSTATE_NONE' and p:set_hud_state('HUDSTATE_NORMAL',{remember=true}))\n"
        "assert(p:hud_state()=='HUDSTATE_NORMAL' and not p:hud_notify('hidden'))\n"
        "enable(); assert(p:hud_notify('Ready',{delay=0.5}))\n"
        "assert(p:rumble(native('buzz')) and p:stop_rumble(native('buzz')) and not p:stop_rumble())\n"
        "assert(p:rumble({low=0.5,seconds=0.125}))\n"
        "print('player ok')");
    CHECK(has(log_now(),"player ok"));
    CHECK(stops==1 && notices==1 && motors[1].active);
    int code=finish_ui();
    CHECK(!UI_FIELD(g_own,0xe768+0x46e8+8,int));
    CHECK(!UI_FIELD(g_own,0xe768+0x338,int));
    CHECK(motors[0].active && !motors[1].active);
    return code || g_fail;
}
