// run-tests: ..\src\backend\script\api\player\script_api_player_camera.c
/* The UI suites exercise actual Lua rows with a local player and a second,
 * non-local entity. Native operations are supplied by each suite. */
#include "heap_out.h"
#include "typeinfo.h"

/* The stock clip adapter resolves fields only in the live engine. */
int sh_typeinfo_class_field(const char *type, uint32_t index, sh_ti_field *out)
{
    (void)type; (void)index; (void)out;
    return 0;
}
#include "script/api/ui/script_ui.h"
#include "script/api/ui/script_api_hud.h"
#include "script/script_hooks.h"
static int g_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)
#define SALT "uitest01"

static char g_text[16384];
static int src_list(void *ctx, const char *salt, sh_script_file_fn fn, void *fnctx)
{
    (void)ctx;
    if (strcmp(salt, SALT)) return 0;
    fn(fnctx, "main.lua");
    return 1;
}
static int src_read(void *ctx, const char *salt, const char *rel, char **text, size_t *len)
{
    (void)ctx;
    if (strcmp(salt, SALT) || _stricmp(rel, "main.lua")) return 0;
    *len = strlen(g_text);
    *text = (char *)malloc(*len + 1);
    memcpy(*text, g_text, *len + 1);
    return 1;
}
static void src_release(void *ctx, char *text) { (void)ctx; free(text); }
static const sh_script_source g_src = { NULL, src_list, src_read, src_release };

/* ---- the world ---- */
#define ID_OWN   0x10000u
#define ID_OTHER 77u
static unsigned char g_own[0x48000], g_other[0x48000];
static char g_events[8192];
static sh_script_engine g_engine_fake;
static void *local = g_own;
static void *f_player(void) { return local; }
static void *f_resolve(uint32_t id) { return id == ID_OWN ? (void *)&g_own : id == ID_OTHER ? (void *)&g_other : NULL; }
static uint32_t f_spawn_id(void *ent) { return ent == &g_own ? ID_OWN : ent == &g_other ? ID_OTHER : SH_SCRIPT_SPAWN_ID_NONE; }
static int f_slots(void) { return 2; }
static uint32_t f_slot_spawn_id(int n) { return n == 0 ? ID_OWN : n == 1 ? ID_OTHER : SH_SCRIPT_SPAWN_ID_NONE; }
static int f_kind(void *ent) { (void)ent; return SH_SCRIPT_KIND_PLAYER; }
static int t_ent(lua_State *L)
{
    uint32_t id = luaL_checkinteger(L, 1) ? ID_OTHER : ID_OWN;
    sh_script_handle h = sh_script_handles_find(id, NULL);
    if (!h) h = sh_script_handles_ref(id);
    sh_script_push_entity(L, h);
    return 1;
}

static char g_log[65536];
static void log_cat(void *ctx, const char *line)
{
    (void)ctx;
    if (strlen(g_log) + strlen(line) + 2 < sizeof g_log) { strcat_s(g_log, sizeof g_log, line); strcat_s(g_log, sizeof g_log, "\n"); }
}
static const char *log_now(void)
{
    g_log[0] = 0;
    sh_script_log_read(SALT, log_cat, NULL);
    return g_log;
}
static char g_stop[4096];
static const char *stop_now(void)
{
    g_stop[0] = 0;
    HOS(g_stop, sh_script_stop_line_dup(SALT));
    return g_stop;
}
static int has(const char *hay, const char *needle)
{
    int ok = strstr(hay, needle) != NULL;
    if (!ok) printf("  missing \"%s\" in:\n%s\n", needle, hay);
    return ok;
}

static void run(const char *body)
{
    sh_script_mod_desc d;
    const char *names[1];
    sh_script_map_end();
    memset(&g_own, 0, sizeof g_own);
    memset(&g_other, 0, sizeof g_other);
    g_events[0] = 0;
    strcpy_s(g_text, sizeof g_text, body);
    d.salt = SALT;
    d.name = "Game Test";
    sh_script_map_start(&d, 1, &g_src, 3, 5.0);
    names[0] = "mods/" SALT "/ai/tyrant";
    sh_script_hooks_record(ID_OWN, names, 1, NULL);
    names[0] = "ai/demon/imp";
    sh_script_hooks_record(ID_OTHER, names, 1, NULL);
    sh_script_api_frame();
    sh_script_tick(5.0, 0.016);
}

static void refused(const char *body, const char *want)
{
    run(body);
    CHECK(sh_script_status(SALT) == SH_SCRIPT_STOPPED);
    CHECK(has(stop_now(), want));
}


static void setup_ui(void)
{
    g_engine_fake.resolve = f_resolve;
    g_engine_fake.spawn_id = f_spawn_id;
    g_engine_fake.slots = f_slots;
    g_engine_fake.slot_spawn_id = f_slot_spawn_id;
    g_engine_fake.kind = f_kind;
    g_engine_fake.local_player = f_player;
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "ent", t_ent);
    sh_script_api_set_engine(&g_engine_fake);
    sh_script_api_install(NULL, 0, NULL);
    sh_script_handles_set_resolver(f_resolve);
    sh_script_hud_register();
}

static int finish_ui(void)
{
    if (sh_script_status(SALT) == SH_SCRIPT_STOPPED) {
        printf("Unexpected Lua stop: %s\n", stop_now());
        CHECK(0);
    }
    sh_script_map_end();
    CHECK(sh_script_bytes_in_use() == 0);
    return g_fail;
}

#ifndef SH_UI_FIXTURE_ONLY
static int f_hud_kind(void *ent) { return ent == &g_own ? SH_SCRIPT_KIND_PLAYER : SH_SCRIPT_KIND_AI; }
static int g_hud_available = 1;

static int f_hud_text(void *ent, const char *name, int slot, const char *text, const float rgba[4])
{
    char line[256];
    if (ent != &g_own || !g_hud_available) return 0;
    if (text[0]) sprintf_s(line, sizeof line, "show %s %d '%s' %g,%g,%g,%g;", name, slot, text,
                           rgba[0], rgba[1], rgba[2], rgba[3]);
    else sprintf_s(line, sizeof line, "hide %s;", name);
    strcat_s(g_events, sizeof g_events, line);
    return 1;
}

static void test_hud_text(void)
{
    g_engine_fake.kind = f_hud_kind;
    g_engine_fake.hud_text = f_hud_text;
    sh_script_api_set_engine(&g_engine_fake);
    run("api = 1\n"
        "print('placed', ui.show_text(ent(0), 'bottom', 'First', nil, 8))\n"
        "print('updated', ui.show_text(ent(0), 'bottom', 'Second', {0.2, 0.5, 1}, 1))\n"
        "print('stays', ui.show_text(ent(0), 'top right', 'Right'))\n"
        "ui.show_text(ent(0), 'top left', 'Short', nil, 5)\n"
        "print('cleared', ui.show_text(ent(0), 'top left', ''))\n");
    CHECK(has(log_now(), "placed\ttrue") && has(log_now(), "updated\ttrue") && has(log_now(), "stays\ttrue"));
    CHECK(has(g_events, "show smp_" SALT "_text_2 2 'Second' 0.2,0.5,1,1;"));
    CHECK(has(log_now(), "cleared\ttrue") && has(g_events, "hide smp_" SALT "_text_0;"));
    g_events[0] = 0;
    sh_script_tick(10, 0.1);
    CHECK(has(g_events, "hide smp_" SALT "_text_2;"));
    CHECK(!strstr(g_events, "_text_1"));
    g_events[0] = 0;
    sh_script_map_end();
    CHECK(has(g_events, "hide smp_" SALT "_text_1;"));
    CHECK(!strstr(g_events, "_text_2"));
    g_hud_available = 0;
    run("api = 1\nprint('occupied', ui.show_text(ent(0), 'bottom', 'First'))\n");
    CHECK(has(log_now(), "occupied\tfalse") && !g_events[0]);
    sh_script_map_end();
    CHECK(!g_events[0]);
    g_hud_available = 1;
    refused("api = 1\nui.show_text(ent(1), 'bottom', 'Hello')\n", "needs a player as its first value");
    g_engine_fake.kind = f_kind;
    sh_script_api_set_engine(&g_engine_fake);
}


static int loads, restores;

static void *load_font(void *list, const char *family, int make_default, int quiet)
{
    CHECK(list == &loads && !strcmp(family, "korataki_rg") && make_default == 1 && quiet == 0);
    ++loads;
    return (void *)family;
}

static void restore(void *hud)
{
    CHECK(hud == g_own + SH_HUD_PLAYER_HUD_OFF);
    ++restores;
}

static void test_stock_restore(void)
{
    unsigned char *hud = g_own + SH_HUD_PLAYER_HUD_OFF;
    uint32_t *el = &UI_FIELD(hud, SH_HUD_PLAYER_ELEMENTS_OFF, uint32_t);
    uint32_t *sp = &UI_FIELD(hud, SH_HUD_PLAYER_SPECIAL_OFF, uint32_t);
    const char *body = "api=1\nassert(ui.set_stock_mask({hide_mask=9,show_mask=2,special_hide=4,special_show=8}))";
    run(body);
    *el = 1; *sp = 4;
    sh_script_hud_test_update(hud, restore, 0);
    sh_script_hud_test_update(hud, restore, 0);
    CHECK(*el == 2 && *sp == 8);
    *el |= 16;
    sh_script_hud_clear_owner(SALT);
    CHECK(restores == 1 && *el == 17 && *sp == 4);
    sh_script_hud_reset();
    CHECK(restores == 1);
    run(body);
    *el = 9; *sp = 4;
    sh_script_hud_test_update(hud, restore, 0);
    sh_script_hud_test_update(hud, restore, 1);
    CHECK(restores == 2 && *el == 9 && *sp == 4);
    sh_script_hud_test_update(hud, restore, 0);
    sh_script_hud_reset();
    CHECK(restores == 3 && *el == 9 && *sp == 4);
    run(body);
    *el = 9;
    sh_script_hud_test_update(hud, restore, 0);
    local = NULL;
    sh_script_hud_clear_owner(SALT);
    CHECK(*el == 2 && restores == 3);
    local = g_own;
    sh_script_hud_test_update(hud, restore, 0);
    CHECK(*el == 9 && restores == 4);
    run(body);
    sh_script_hud_test_update(hud, restore, 0);
    local = g_other;
    sh_script_hud_reset();
    CHECK(!UI_FIELD(g_other + SH_HUD_PLAYER_HUD_OFF, SH_HUD_PLAYER_ELEMENTS_OFF, uint32_t));
    CHECK(restores == 4);
    local = g_own;
    for (int i = 0; i < 5; ++i) {
        run(body);
        *el = 9;
        sh_script_hud_test_update(hud, restore, 0);
        CHECK(*el == 2);
        sh_script_hud_test_world(i == 0, i == 1 ? 2 : 3, i == 2, i != 3, i != 4);
        sh_script_hud_clear_owner(SALT);
        CHECK(*el == 2 && restores == 4);
        *el = 32;
        sh_script_hud_test_world(0, 3, 0, 1, 1);
        sh_script_hud_test_update(hud, restore, 1);
        CHECK(*el == 32 && restores == 4);
        sh_script_hud_reset();
    }
}

int main(void)
{
    setup_ui();
    test_hud_text();
    test_stock_restore();
    run("api=1\n"
        "local kit=require('hud')\n"
        "assert(kit.suppress('panel',{'ammo','reticle'}))\n"
        "assert(kit.suppress('weapon',{'WEAPONINFO','crosshair'}))\n"
        "kit.unsuppress('panel'); assert(ui.stock_mask()==10)\n"
        "kit.unsuppress('weapon','ammo'); assert(ui.stock_mask()==8)\n"
        "kit.unsuppress('weapon'); assert(ui.stock_mask()==0)\n"
        "print('claims released')\n");
    CHECK(has(log_now(), "claims released"));
    sh_script_hud_test_font(&loads, load_font);
    refused("api=1\nui.measure_text('x',{font='unknown'})", "Unknown font");
    refused("api=1\nui.measure_text('x',2,true)", "options");
    run("api=1\n"
        "assert(show_text==nil and ui.set_stock_mask({hide_mask=1}) and ui.stock_mask()==1)\n"
        "assert(ui.hide_widget('reticle') and ui.stock_mask()==9 and not ui.hide_widget('bad'))\n"
        "assert(ui.set_cursor(true) and select(3,ui.cursor()))\n"
        "local w,h=ui.measure_text('ABC',{scale=2,font='korataki_rg'}); assert(w>0 and h>0)\n"
        "assert(ui.world_to_screen({1,0,0})==nil)\n"
        "on.hud_paint('draw',function(hud)\n"
        " assert(hud.rect(1,2,3,4) and hud.outline(1,2,3,4,1))\n"
        " assert(hud.bar(1,2,3,4,0.5) and hud.image(1,2,3,4,'pic'))\n"
        " assert(hud.image_rot(1,2,3,4,45,'pic') and hud.line(0,1,2,3,1))\n"
        " assert(hud.circle(10,10,6,{filled=true,segments=12}) and hud.arc(10,10,8,0,90,{thickness=2}))\n"
        " assert(hud.text(1,2,'OK',{scale=2,color={1,0,0,1},align='center',font='korataki_rg'}))\n"
        " assert(not hud.text(0,0,'') and not pcall(hud.text,0,0,'x',{invalid=true}))\n"
        " saved=hud; print('paint ok') end)\n"
        "after(0.05,function() if saved then assert(not saved.rect(1,1,1,1)) end end)");
    sh_script_tick(5.1, 0.1);
    CHECK(has(log_now(), "paint ok") && loads >= 2);
    sh_hud_op ops[64];
    int count = sh_script_hud_copy_ops(ops, 64);
    CHECK(count >= 9);
    if (count) {
        sh_hud_op *last = &ops[count - 1];
        CHECK(last->align == 2 && last->scale == 2 && last->font && !strcmp(last->font,"korataki_rg"));
    }
    int result = finish_ui();
    CHECK(!sh_script_hud_cursor_enabled());
    return result || g_fail;
}
#endif
