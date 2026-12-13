/* Local player presentation. Only an owned element name, never an index,
 * survives a frame. State and motor changes are keyed by player spawn id. */
#include "ui_player.h"
#include "../render/render_colour.h"
#ifndef SH_SCRIPT_PURE
#include "../../../engine_globals.h"
#include "../../../engine_build.h"
#include "../../../engine_cvar_read.h"
#include "../../script_api_reflect.h"
#endif

typedef char check_ui_layout[sizeof(ui_element) == 0xa8 && sizeof(ui_notice) == 96 && sizeof(ui_motor) == 64 ? 1 : -1];
enum { PLAYER_HUD = 0xe768, HUD_LIST = 0x46e8, HUD_STATE = 0x334, HUD_NEXT = 0x338, HUD_PREVIOUS = 0x33c,
       HUD_NOTICES = 0x2f0, PLAYER_RUMBLE = 0x45cd0 };
static ui_player_ops ops;

typedef struct element_ref {
    struct element_ref *next;
    uint64_t key;
    uint32_t spawn;
    char salt[SH_SCRIPT_SALT_CAP];
    char name[];
} element_ref;
static element_ref *elements;
static uint64_t serial;

static uint8_t *local(lua_State *L, const char *call)
{
    void *player = sh_script_api_entity(L, 1, call, NULL);
    return player && player == sh_script_api_local_player() ? player : NULL;
}

static uint8_t *resolve_player(uint32_t spawn)
{
    const sh_script_engine *e = sh_script_api_engine();
    return e->resolve ? e->resolve(spawn) : NULL;
}

static ui_element *lookup(uint8_t *player, const char *name)
{
    if (!player) return NULL;
    ui_list *list = (ui_list *)(player + PLAYER_HUD + HUD_LIST);
    ui_element *item = list->data;
    if (item && list->count <= list->capacity)
        for (int i = 0; i < list->count; ++i)
            if (item[i].name.data && !_stricmp(item[i].name.data, name)) return item + i;
    return NULL;
}

static void *element_object(int kind, uint64_t key, const char **cls)
{
    (void)kind;
    if (cls) *cls = "scriptHUDElement_t";
    for (element_ref *r = elements; r; r = r->next)
        if (r->key == key) return lookup(resolve_player(r->spawn), r->name);
    return NULL;
}

static int delete_element(element_ref **link)
{
    element_ref *r = *link;
    uint8_t *player = resolve_player(r->spawn);
    if (lookup(player, r->name)) {
        ui_idstr name;
        ops.make(&name, r->name);
        int ok = ops.destroy(player + PLAYER_HUD, &name);
        ops.drop(&name);
        if (!ok) return 0;
    }
    *link = r->next;
    free(r);
    return 1;
}

static ui_element *element(lua_State *L)
{
    return sh_script_check_handle(L, 1, SH_API_KIND_HUD_ELEMENT, "HUD element", NULL);
}

static void four(lua_State *L, int first, float *v, int table)
{
    for (int i = 0; i < 4; ++i) {
        if (table) lua_rawgeti(L, first, i + 1);
        v[i] = (float)sh_script_api_check_number(L, table ? -1 : first + i, "HUD element", "coordinate");
        if (table) lua_pop(L, 1);
    }
}

static int push_four(lua_State *L, const float *a, const float *b)
{
    lua_createtable(L, 4, 0);
    for (int i = 0; i < 4; ++i) {
        lua_pushnumber(L, i < 2 ? a[i] : b[i - 2]);
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

static void set_rect(ui_element *el, const float rect[4])
{
    memcpy(el->xy, rect, sizeof el->xy);
    memcpy(el->size, rect + 2, sizeof el->size);
}

static int create_element(lua_State *L, uint8_t *player, int i)
{
    const char *salt = sh_script_salt(L);
    const char *key = ui_string(L, i);
    if (!*key) return sh_script_refuse(L, "hud_element needs a nonempty name");
    ui_opts(L, ++i, SH_API_PART_UI_PLAYER, "hud_element");
    const char *label = ui_str(L, i, "text", "");
    int alignment = ui_align(L, ui_str(L, i, "alignment", "left"));
    int visible = ui_flag(L, i, "visible", 1);
    float scale = (float)ui_num(L, i, "text_scale", 1);
    if (!(scale > 0)) return sh_script_refuse(L, "hud_element needs a positive text_scale");
    float rect[4] = {0,0,64,64}, uv[4] = {0,0,1,1}, color[4] = {1,1,1,1};
    if (ui_field(L, i, "rect")) { luaL_checktype(L, -1, LUA_TTABLE); four(L, lua_gettop(L), rect, 1); lua_pop(L, 1); }
    if (ui_field(L, i, "uv")) { luaL_checktype(L, -1, LUA_TTABLE); four(L, lua_gettop(L), uv, 1); lua_pop(L, 1); }
    if (ui_field(L, i, "color")) { read_colour(L, lua_gettop(L), "hud_element", "color", color, 0); lua_pop(L, 1); }
    void *mat = NULL;
    if (ui_field(L, i, "material")) {
        mat = sh_script_decl_find("material", sh_script_check_name(L, lua_gettop(L), "hud_element", 1, NULL));
        lua_pop(L, 1);
        if (!mat) return ui_failed(L, "The requested material is unavailable");
    }
    const sh_script_engine *e = sh_script_api_engine();
    if (!player || !e->spawn_id || !ops.create || !ops.destroy || !ops.assign || !ops.make || !ops.drop)
        return ui_failed(L, "The local HUD is unavailable");
    const char *full = lua_pushfstring(L, "smp_%s_%s", salt, key);
    if (lookup(player, full)) return ui_failed(L, "This mod already has an element with that name");
    size_t len = strlen(full) + 1;
    element_ref *r = calloc(1, sizeof *r + len);
    if (!r) return ui_failed(L, "Could not allocate the HUD element");
    memcpy(r->name, full, len);
    strcpy_s(r->salt, sizeof r->salt, salt);
    r->spawn = e->spawn_id(player);
    ui_idstr name;
    ops.make(&name, full);
    int ok = ops.create(player + PLAYER_HUD, &name);
    ui_element *el = ok ? lookup(player, full) : NULL;
    ops.drop(&name);
    if (!el) { free(r); return ui_failed(L, "The player HUD refused this element"); }
    r->key = ++serial;
    r->next = elements;
    elements = r;
    el->visible = (unsigned char)visible;
    el->alignment = alignment;
    el->scale = scale;
    if (mat) el->material = mat;
    set_rect(el, rect);
    memcpy(el->uv, uv, sizeof uv);
    memcpy(el->color, color, sizeof color);
    ops.assign(&el->text, label);
    sh_script_push_handle(L, SH_API_KIND_HUD_ELEMENT, r->key);
    return 1;
}

static int l_ui_hud_element(lua_State *L) { return create_element(L, sh_script_api_local_player(), 1); }
static int l_hud_element(lua_State *L) { return create_element(L, local(L, "hud_element"), 2); }
static int l_element_remove(lua_State *L)
{
    uint64_t id;
    if (!sh_script_check_handle(L, 1, SH_API_KIND_HUD_ELEMENT, "remove", &id)) return ui_bool(L, 0);
    element_ref **link = &elements;
    while (*link && (*link)->key != id) link = &(*link)->next;
    return ui_bool(L, *link && delete_element(link));
}
static int visibility(lua_State *L, int show)
{
    ui_element *el = element(L);
    if (el) el->visible = (unsigned char)show;
    return ui_bool(L, el != NULL);
}
static int l_element_show(lua_State *L) { return visibility(L, 1); }
static int l_element_hide(lua_State *L) { return visibility(L, 0); }
static int l_element_is_shown(lua_State *L)
{
    ui_element *el = element(L);
    return el ? ui_bool(L, el->visible) : ui_nil(L);
}
static int l_element_text(lua_State *L)
{
    ui_element *el = element(L);
    lua_pushstring(L, el ? el->text.data : NULL);
    return 1;
}
static int l_element_set_text(lua_State *L)
{
    const char *s = ui_string(L, 2);
    ui_element *el = element(L);
    if (el) ops.assign(&el->text, s);
    return ui_bool(L, el != NULL);
}
static int l_element_material(lua_State *L)
{
    ui_element *el = element(L);
    lua_pushstring(L, el && el->material ? UI_FIELD(el->material, 8, const char *) : NULL);
    return 1;
}
static int l_element_set_material(lua_State *L)
{
    const char *name = sh_script_check_name(L, 2, "set_material", 1, NULL);
    void *mat = sh_script_decl_find("material", name);
    ui_element *el = element(L);
    if (el && mat) el->material = mat;
    return ui_bool(L, el && mat);
}
static int l_element_rect(lua_State *L)
{
    ui_element *el = element(L);
    return el ? push_four(L, el->xy, el->size) : ui_nil(L);
}
static int l_element_set_rect(lua_State *L)
{
    float rect[4];
    four(L, 2, rect, 0);
    ui_element *el = element(L);
    if (el) set_rect(el, rect);
    return ui_bool(L, el != NULL);
}
static int l_element_uv(lua_State *L)
{
    ui_element *el = element(L);
    return el ? push_four(L, el->uv, el->uv + 2) : ui_nil(L);
}
static int l_element_set_uv(lua_State *L)
{
    float uv[4];
    four(L, 2, uv, 0);
    ui_element *el = element(L);
    if (el) memcpy(el->uv, uv, sizeof uv);
    return ui_bool(L, el != NULL);
}
static int l_element_color(lua_State *L)
{
    ui_element *el = element(L);
    return el ? push_four(L, el->color, el->color + 2) : ui_nil(L);
}
static int l_element_set_color(lua_State *L)
{
    float color[4];
    read_colour(L, 2, "set_color", "color", color, 0);
    ui_element *el = element(L);
    if (el) memcpy(el->color, color, sizeof color);
    return ui_bool(L, el != NULL);
}
static int l_element_text_scale(lua_State *L)
{
    ui_element *el = element(L);
    if (!el) return ui_nil(L);
    lua_pushnumber(L, el->scale);
    return 1;
}
static int l_element_set_text_scale(lua_State *L)
{
    float scale = (float)sh_script_api_check_number(L, 2, "set_text_scale", "scale");
    if (!(scale > 0)) return sh_script_refuse(L, "set_text_scale needs a positive scale");
    ui_element *el = element(L);
    if (el) el->scale = scale;
    return ui_bool(L, el != NULL);
}
static int l_element_alignment(lua_State *L)
{
    ui_element *el = element(L);
    if (!el) return ui_nil(L);
    lua_pushstring(L, el->alignment == 1 ? "right" : el->alignment == 2 ? "center" : "left");
    return 1;
}
static int l_element_set_alignment(lua_State *L)
{
    int align = ui_align(L, ui_string(L, 2));
    ui_element *el = element(L);
    if (el) el->alignment = align;
    return ui_bool(L, el != NULL);
}

#define HUD_ENUM "idPlayerHud::hudState_t"
typedef struct layout_change {
    struct layout_change *next;
    uint32_t spawn;
    char salt[SH_SCRIPT_SALT_CAP];
    int state, original, history;
} layout_change;
static layout_change *changes;

static int l_hud_state(lua_State *L)
{
    uint8_t *player = local(L, "hud_state");
    if (!player || !ops.enum_name) return ui_nil(L);
    lua_pushstring(L, ops.enum_name(HUD_ENUM, UI_FIELD(player, PLAYER_HUD + HUD_STATE, int)));
    return 1;
}

static int enum_option(lua_State *L, const char *type, const char *s)
{
    long long value;
    if (!ops.enum_value || !ops.enum_value(type, s, &value))
        return sh_script_refuse(L, "Choose a member of %s, got %s", type, s);
    return (int)value;
}

static int l_set_hud_state(lua_State *L)
{
    uint8_t *player = local(L, "set_hud_state");
    const sh_script_engine *e = sh_script_api_engine();
    if (!player || !ops.layout || !e->spawn_id) return ui_bool(L, 0);
    int state = enum_option(L, HUD_ENUM, ui_string(L, 2));
    ui_opts(L, 3, SH_API_PART_UI_PLAYER, "set_hud_state");
    int remember = ui_flag(L, 3, "remember", 0);
    const char *salt = sh_script_salt(L);
    uint32_t spawn = e->spawn_id(player);
    uint8_t *hud = player + PLAYER_HUD;
    int original = UI_FIELD(hud, HUD_NEXT, int), history = UI_FIELD(hud, HUD_PREVIOUS, int);
    layout_change **link = &changes;
    while (*link) {
        layout_change *r = *link;
        if (r->spawn == spawn) {
            original = r->original;
            history = r->history;
            if (!strcmp(r->salt, salt)) break;
        }
        link = &r->next;
    }
    layout_change *r = *link;
    if (r) *link = r->next;
    else if (!(r = malloc(sizeof *r))) return ui_bool(L, 0);
    r->spawn = spawn;
    strcpy_s(r->salt, sizeof r->salt, salt);
    r->original = original;
    r->history = history;
    r->state = state;
    r->next = changes;
    changes = r;
    ops.layout(hud, state, remember);
    return ui_bool(L, UI_FIELD(hud, HUD_NEXT, int) == state);
}

static int notice_kind(lua_State *L, const char *key, int fallback)
{
    const char *s = ui_str(L, 3, key, NULL);
    return s ? enum_option(L, "hudNotificationType_t", s) : fallback;
}

static int l_hud_notify(lua_State *L)
{
    uint8_t *player = local(L, "hud_notify");
    const char *text = ui_string(L, 2);
    ui_opts(L, 3, SH_API_PART_UI_PLAYER, "hud_notify");
    if (!player || !ops.notify || !ops.visible || !ops.visible() || !ops.make || !ops.drop)
        return ui_bool(L, 0);
    ui_notice n = {0};
    n.kind = notice_kind(L, "kind", 0x80000);
    n.coexist = notice_kind(L, "coexist", 0);
    n.replace_kind = notice_kind(L, "replace_kind", 0);
    n.multiple = (unsigned char)ui_flag(L, 3, "multiple", 0);
    n.replace = (unsigned char)ui_flag(L, 3, "replace", 0);
    double delay = ui_num(L, 3, "delay", 0);
    if (delay < 0 || delay > INT_MAX / 1000) return sh_script_refuse(L, "Use a nonnegative HUD delay in seconds");
    n.delay = (int)(delay * 1000);
    uint8_t *hud = player + PLAYER_HUD;
    ui_list *queue = (ui_list *)(hud + HUD_NOTICES);
    int before = queue->count;
    ui_idstr message;
    ops.make(&message, text);
    n.strings.data = &message;
    n.strings.count = n.strings.capacity = 1;
    ops.notify(hud, &n);
    ops.drop(&message);
    return ui_bool(L, queue->count > before);
}

/* StopRumble clears every matching declaration. Clear just the owned slot
 * for anonymous effects and for a declaration shared by multiple callers. */
typedef struct motor_ref {
    uint32_t spawn;
    char salt[SH_SCRIPT_SALT_CAP];
    int start;
    void *decl;
} motor_ref;
static motor_ref owned[4];

static int stop_owned(const char *salt, uint8_t *player, void *decl)
{
    int stopped = 0;
    for (int i = 0; i < 4; ++i) {
        motor_ref *r = &owned[i];
        if (!r->salt[0] || strcmp(salt, r->salt) || (decl && decl != r->decl)) continue;
        uint8_t *p = resolve_player(r->spawn);
        if (player && player != p) continue;
        r->salt[0] = 0;
        if (!p) continue;
        uint8_t *comp = p + PLAYER_RUMBLE;
        ui_list *list = (ui_list *)(comp + 16);
        ui_motor *slots = list->data;
        if (!slots || list->count <= i || list->count > 4 || !slots[i].active ||
            slots[i].decl != r->decl || slots[i].start != r->start) continue;
        int shared = !r->decl;
        for (int j = 0; j < list->count; ++j)
            if (j != i && slots[j].decl == r->decl) shared = 1;
        if (shared) memset(&slots[i], 0, sizeof slots[i]);
        else ops.stop(comp, r->decl);
        stopped = 1;
    }
    return stopped;
}

/* A Decl already carries the canonical name resolved by the game's decl
 * route. Check its class and lifetime through the public handle methods. */
static void *rumble_decl(lua_State *L, int i, const char *call)
{
    if (!luaL_testudata(L, i, "decl"))
        return sh_script_decl_find("rumble", sh_script_check_name(L, i, call, 1, NULL));
    lua_getfield(L, i, "type");
    lua_pushvalue(L, i);
    lua_call(L, 1, 1);
    if (_stricmp(ui_string(L, -1), "rumble")) sh_script_refuse(L, "%s needs a rumble declaration", call);
    lua_pop(L, 1);
    lua_getfield(L, i, "name");
    lua_pushvalue(L, i);
    lua_call(L, 1, 1);
    const char *name = lua_tostring(L, -1);
    void *decl = name ? sh_script_decl_find("rumble", name) : NULL;
    lua_pop(L, 1);
    return decl;
}

static int l_stop_rumble(lua_State *L)
{
    uint8_t *player = local(L, "stop_rumble");
    void *decl = NULL;
    if (!lua_isnoneornil(L, 2)) {
        decl = rumble_decl(L, 2, "stop_rumble");
        if (!decl) return ui_bool(L, 0);
    }
    return ui_bool(L, player && stop_owned(sh_script_salt(L), player, decl));
}

static int l_rumble(lua_State *L)
{
    uint8_t *player = local(L, "rumble");
    const sh_script_engine *e = sh_script_api_engine();
    if (!player || !e->spawn_id || !ops.stop || !ops.raw || !ops.rumble) return ui_bool(L, 0);
    void *decl = NULL;
    int opts = lua_istable(L, 2);
    if (opts) {
        static const char *const allowed[] = {
            "name","origin","force","seconds","low","high","left","right",
            "low_seconds","high_seconds","left_seconds","right_seconds"
        };
        lua_pushnil(L);
        while (lua_next(L, 2)) {
            const char *key = ui_string(L, -2);
            size_t k = 0;
            while (k < _countof(allowed) && strcmp(allowed[k], key)) ++k;
            if (k == _countof(allowed)) return sh_script_refuse(L, "Unknown rumble option %s", key);
            lua_pop(L, 1);
        }
    }
    if (!opts || ui_field(L, 2, "name")) {
        decl = rumble_decl(L, opts ? lua_gettop(L) : 2, "rumble");
        if (opts) lua_pop(L, 1);
        if (!decl) return ui_bool(L, 0);
    }
    float origin[3] = {0};
    if (ui_field(L, 2, "origin")) {
        sh_script_api_check_vec(L, lua_gettop(L), "rumble", "origin", origin);
        lua_pop(L, 1);
    } else if (e->origin) e->origin(player, origin);
    int force = ui_flag(L, 2, "force", 0);
    uint8_t *comp = player + PLAYER_RUMBLE;
    ui_list *list = (ui_list *)(comp + 16);
    ui_motor before[4] = {0};
    if (list->count < 0 || list->count > 4 || (list->count && !list->data)) return ui_bool(L, 0);
    if (list->count) memcpy(before, list->data, list->count * sizeof *before);
    if (decl) ops.rumble(comp, decl, origin, force);
    else {
        const char *levels[] = {"high", "low", "left", "right"};
        const char *times[] = {"high_seconds", "low_seconds", "left_seconds", "right_seconds"};
        double seconds = ui_num(L, 2, "seconds", 0.25);
        float v[4];
        int ms[4];
        for (int i = 0; i < 4; ++i) {
            double t = ui_num(L, 2, times[i], seconds);
            v[i] = (float)ui_num(L, 2, levels[i], 0);
            if (t < 0 || t > INT_MAX / 1000 || v[i] < 0 || v[i] > 1)
                return sh_script_refuse(L, "Use rumble levels from 0 to 1 and nonnegative durations");
            ms[i] = (int)(t * 1000);
        }
        if (!((v[0] && ms[0]) || (v[1] && ms[1]) || (v[2] && ms[2]) || (v[3] && ms[3])))
            return ui_bool(L, 0);
        ops.raw(comp, v[0], ms[0], v[1], ms[1], v[2], ms[2], v[3], ms[3], origin, force);
    }
    ui_motor *slots = list->data;
    for (int i = 0; slots && i < list->count && i < 4; ++i) {
        if (slots[i].active && slots[i].decl == decl && memcmp(slots + i, before + i, sizeof *slots)) {
            owned[i].spawn = e->spawn_id(player);
            owned[i].start = slots[i].start;
            owned[i].decl = decl;
            strcpy_s(owned[i].salt, sizeof owned[i].salt, sh_script_salt(L));
            return ui_bool(L, 1);
        }
    }
    return ui_bool(L, 0);
}

static void close_player(const char *salt)
{
    stop_owned(salt, NULL, NULL);
    element_ref **link = &elements;
    while (*link) {
        element_ref *r = *link;
        if (strcmp(r->salt, salt)) link = &r->next;
        else if (!delete_element(link)) { *link = r->next; free(r); }
    }
    layout_change **next = &changes;
    while (*next) {
        layout_change *r = *next;
        if (strcmp(r->salt, salt)) { next = &r->next; continue; }
        layout_change *top = changes;
        while (top->spawn != r->spawn) top = top->next;
        *next = r->next;
        uint8_t *p = resolve_player(r->spawn);
        if (p && top == r) {
            layout_change *older = r->next;
            while (older && older->spawn != r->spawn) older = older->next;
            ops.layout(p + PLAYER_HUD, older ? older->state : r->original, 0);
            if (!older) UI_FIELD(p, PLAYER_HUD + HUD_PREVIOUS, int) = r->history;
        }
        free(r);
    }
}

#ifdef SH_SCRIPT_PURE
void sh_ui_player_test(const ui_player_ops *test) { ops = *test; }
#else
static const void *cvar_slot;
static int hud_visible(void)
{
    int v = 0;
    void *cv = sh_engine_cvar_find(cvar_slot, SH_IDCVAR_NAME_FOR_LOOKUP, "g_setting_hud_show");
    return cv && sh_engine_cvar_read_int(cv, &v) && v;
}
#endif

#include "script_api_ui_player.gen.h"

void sh_ui_player_register(const uint8_t *base)
{
#ifdef SH_SCRIPT_PURE
    (void)base;
#else
    cvar_slot = (const void *)glb_resolve(base, "cvar_system_slot", NULL);
    ops.enum_name = sh_script_enum_member_name;
    ops.enum_value = sh_script_enum_value;
    ops.visible = hud_visible;
    ops.make = (void (*)(ui_idstr *, const char *))ui_sig(base, SH_SIG_IdStrCtor);
    ops.assign = (void (*)(ui_idstr *, const char *))ui_sig(base, SH_SIG_IdStrAssignCStr);
    ops.drop = (void (*)(ui_idstr *))ui_sig(base, SH_SIG_IdStrDtor);
    ops.create = (int (*)(void *, ui_idstr *))ui_sig(base, SH_SIG_UiElementCreate);
    ops.destroy = (int (*)(void *, ui_idstr *))ui_sig(base, SH_SIG_UiElementDestroy);
    ops.layout = (void (*)(void *, int, int))ui_sig(base, SH_SIG_UiSetHudState);
    ops.notify = (void (*)(void *, ui_notice *))ui_sig(base, SH_SIG_UiNotify);
    ops.rumble = (void (*)(void *, void *, float *, int))ui_sig(base, SH_SIG_UiPlayRumble);
    ops.raw = (void (*)(void *, float, int, float, int, float, int, float, int, float *, int))ui_sig(base, SH_SIG_UiRumbleRaw);
    ops.stop = (void (*)(void *, void *))ui_sig(base, SH_SIG_UiStopRumble);
#endif
    static const sh_script_handle_ops handles = {element_object};
    sh_script_handle_kind_ops(SH_API_KIND_HUD_ELEMENT, &handles);
    sh_script_api_add_rows(k_api_ui_player, K_API_UI_PLAYER_COUNT);
    sh_script_api_add_mod_closer(close_player);
}
