/* The frame pump updates key state before cursor dispatch. Feed only
 * scalar device data to scripts, never console commands or event pointers. */
#include "script_ui.h"
#include "../../../engine_dialog.h"
#ifndef SH_SCRIPT_PURE
#include "../../../engine_globals.h"
#endif

typedef struct ui_key_name {
    int number;
    const char *name;
    void *unused[2];
} ui_key_name;

static const ui_key_name *names;
static const uint8_t *down, *bindings;
static const int *user, *override_user;
static void **game;
static int (*ask)(unsigned, unsigned, const char *);
static int (*poll)(int);
static void (*release)(int);

typedef struct ui_dialog {
    int ticket, ref;
    lua_State *L;
    char salt[SH_SCRIPT_SALT_CAP];
} ui_dialog;
static ui_dialog pending;

static const char *key_name(int key)
{
    if (names && key > 0 && key < 296) {
        for (const ui_key_name *p = names; p->name; ++p)
            if (p->number == key) return p->name;
    }
    return NULL;
}

static int l_ui_key_name(lua_State *L)
{
    lua_Integer n = luaL_checkinteger(L, 1);
    lua_pushstring(L, n > 0 && n < 296 ? key_name((int)n) : NULL);
    return 1;
}

static int l_ui_key_down(lua_State *L)
{
    lua_Integer n = 0;
    if (!down || !names) return ui_nil(L);
    if (lua_type(L, 1) == LUA_TSTRING) {
        const char *key = ui_string(L, 1);
        for (const ui_key_name *p = names; p->name; ++p)
            if (!_stricmp(p->name, key)) { n = p->number; break; }
        if (!n) return sh_script_refuse(L, "ui.key_down needs an engine key name, got %s", key);
    } else n = luaL_checkinteger(L, 1);
    if (n <= 0 || n >= 296) return ui_nil(L);
    return ui_bool(L, down[n]);
}

static int l_ui_keys_for(lua_State *L)
{
    const char *command = ui_string(L, 1);
    ui_opts(L, 2, SH_API_PART_UI_INPUT, "keys_for");
    lua_Integer set = ui_int(L, 2, "set", -1);
    if (set < -1 || set > 10) return sh_script_refuse(L, "ui.keys_for needs a set from 0 to 10");
    if (!bindings || !user || !override_user || !names) return ui_nil(L);
    int u = *override_user >= 0 ? *override_user : *user;
    if (u < 0 || u >= 4) return ui_nil(L);
    int n = 0;
    lua_createtable(L, 2, 0);
    for (int k = 1; k < 296; ++k) {
        for (int b = 0; b < 11; ++b) {
            if (set >= 0 && b != set) continue;
            const uint8_t *entry = bindings + u * 0x7f300 + (296 * b + k) * 0xa0;
            const char *value = UI_FIELD(entry, 0, const char *);
            if (UI_FIELD(entry, -8, int) && value && !_stricmp(value, command)) {
                const char *name = key_name(k);
                if (name) { lua_pushstring(L, name); lua_rawseti(L, -2, ++n); }
                break;
            }
        }
    }
    return 1;
}

int sh_ui_input_push(lua_State *L, void *context)
{
    const ui_event *e = ((site_ui_input_event *)context)->p1;
    static const char *const kinds[] = {"none","key","char","mouse","mouse_leave","joystick","console","touchpad"};
    lua_createtable(L, 0, 8);
    if (!e) return 1;
    lua_pushstring(L, (unsigned)e->type < _countof(kinds) ? kinds[e->type] : "unknown");
    lua_setfield(L, -2, "kind");
    lua_pushinteger(L, e->device); lua_setfield(L, -2, "device");
    lua_pushinteger(L, e->value); lua_setfield(L, -2, "value");
    lua_pushinteger(L, e->value2); lua_setfield(L, -2, "value2");
    if (e->type == 1) {
        lua_pushinteger(L, e->value); lua_setfield(L, -2, "key_num");
        lua_pushstring(L, key_name(e->value)); lua_setfield(L, -2, "key");
        lua_pushboolean(L, e->value2); lua_setfield(L, -2, "down");
    } else if (e->type == 2) {
        lua_pushinteger(L, e->value); lua_setfield(L, -2, "char");
    } else if (e->type == 3) {
        lua_pushinteger(L, e->value); lua_setfield(L, -2, "dx");
        lua_pushinteger(L, e->value2); lua_setfield(L, -2, "dy");
    }
    return 1;
}

int sh_ui_input_result(lua_State *L, int first, int count, void *context)
{
    site_ui_input_event *frame = context;
    if (!count || !lua_isboolean(L, first) || lua_toboolean(L, first)) return 0;
    /* The pump continues to the shell when ProcessEvent returns zero. */
    frame->ret = 1;
    frame->skip = 1;
    return 1;
}

static int l_ui_is_paused(lua_State *L)
{
    if (!game || !*game) return ui_nil(L);
    void *g = *game;
    unsigned char (*paused)(void *) = (unsigned char (*)(void *))(*(void ***)g)[0x298 / 8];
    return ui_bool(L, paused(g));
}

static int l_ui_ask(lua_State *L)
{
    const char *title = ui_string(L, 1), *text = ui_string(L, 2);
    char message[SH_DIALOG_TEXT_CAP];
    ui_opts(L, 3, SH_API_PART_UI_INPUT, "ask");
    int notice = ui_flag(L, 3, "notice", 0);
    if (snprintf(message, sizeof message, "%s\n%s", title, text) >= (int)sizeof message)
        return sh_script_refuse(L, "ui.ask needs a shorter title and text to fit the shell dialog");
    if (pending.ticket || !ask || !poll || !release) return ui_bool(L, 0);
    int ref = LUA_NOREF;
    if (ui_field(L, 3, "callback")) {
        luaL_checktype(L, -1, LUA_TFUNCTION);
        ref = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    int ticket = ask(0x29, notice ? 0 : 6, message);
    if (!ticket) {
        luaL_unref(L, LUA_REGISTRYINDEX, ref);
        return ui_bool(L, 0);
    }
    pending.ticket = ticket;
    pending.ref = ref;
    pending.L = ui_state(L);
    strcpy_s(pending.salt, sizeof pending.salt, sh_script_salt(L));
    return ui_bool(L, 1);
}

static int answer_job(lua_State *L)
{
    ui_dialog *result = lua_touserdata(L, 1);
    lua_rawgeti(L, LUA_REGISTRYINDEX, result->ref);
    luaL_unref(L, LUA_REGISTRYINDEX, result->ref);
    lua_pushboolean(L, result->ticket == SH_ENGINE_DIALOG_ACCEPTED);
    lua_call(L, 1, 0);
    return 0;
}

static void poll_dialog(void)
{
    if (!pending.ticket) return;
    int result = poll(pending.ticket);
    if (result == SH_ENGINE_DIALOG_PENDING) return;
    ui_dialog done = pending;
    memset(&pending, 0, sizeof pending);
    release(done.ticket);
    done.ticket = result;
    if (done.ref != LUA_NOREF) sh_script_call_on_state(done.L, answer_job, &done);
}

static void close_dialog(const char *salt)
{
    if (!pending.ticket || strcmp(salt, pending.salt)) return;
    release(pending.ticket);
    memset(&pending, 0, sizeof pending);
}

#include "script_api_ui_input.gen.h"

void sh_ui_input_register(const uint8_t *base)
{
#ifndef SH_SCRIPT_PURE
    const uint8_t *kn = ui_sig(base, SH_SIG_UiKeyNames);
    const uint8_t *state = ui_sig(base, SH_SIG_UiKeyWriter);
    const uint8_t *list = ui_sig(base, SH_SIG_UiBindings);
    names = kn ? ui_relative(kn + 39) : NULL;
    down = state ? ui_relative(state + 10) : NULL;
    if (list) {
        override_user = ui_relative(list + 32);
        user = ui_relative(list + 45);
        bindings = ui_relative(list + 69);
    }
    game = (void **)glb_resolve(base, "game_manager_slot", NULL);
    ask = sh_engine_dialog_ask;
    poll = sh_engine_dialog_poll;
    release = sh_engine_dialog_release;
#else
    (void)base;
#endif
    sh_script_api_add_rows(k_api_ui_input, K_API_UI_INPUT_COUNT);
    sh_script_api_add_mod_closer(close_dialog);
    sh_script_api_add_ticker(poll_dialog);
}

#ifdef SH_SCRIPT_PURE
void sh_ui_input_test(const void *table, const uint8_t *state, const uint8_t *binds, void **slot,
                      int (*open_dialog)(unsigned, unsigned, const char *), int (*answer)(int), void (*close)(int))
{
    static const int zero, automatic = -1;
    names = table;
    down = state;
    bindings = binds;
    user = &zero;
    override_user = &automatic;
    game = slot;
    ask = open_dialog;
    poll = answer;
    release = close;
}
#endif
