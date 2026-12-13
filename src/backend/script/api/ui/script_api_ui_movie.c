/* An AS2 object reference never crosses the Lua boundary. Each movie
 * owns its native callbacks and the backing text of borrowed AS2 atoms. */
#include "ui_movie.h"
#include "../../script_policy.h"
#ifndef SH_SCRIPT_PURE
#include "../../../hook.h"
#endif

enum { SWF_GLOBAL = 0x190, SWF_ROOT = 0x1a0, SWF_ACTIVE = 0x1b4,
       CVAR_GET = 0xfe0, CVAR_SET = 0x10a8, PLAYER_CONSUME = 0xc45a };
typedef struct movie movie;
typedef struct binding {
    unsigned char object[0xc0];
    movie *owner;
    struct binding *next;
    int ref;
    char key[];
} binding;
typedef struct atom {
    struct atom *next;
    char text[];
} atom;
struct movie {
    unsigned char swf[0x33d8];
    movie *next;
    char salt[SH_SCRIPT_SALT_CAP];
    lua_State *L;
    uint64_t id, start;
    binding *callbacks;
    atom *strings;
    void *vt[3][11];
    int guarded;
};
typedef struct invocation {
    movie *mv;
    ui_value *out;
    ui_list *args;
    int ref, operation;
} invocation;

static ui_movie_ops ops;
static movie *movies, *focused;
static __declspec(thread) movie *building;
static uint64_t serial;
static int ready;
static uint32_t held_spawn;
static unsigned char held_value;
static CRITICAL_SECTION lock;
static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK init_lock(PINIT_ONCE init, PVOID param, PVOID *ctx)
{
    (void)init; (void)param; (void)ctx;
    InitializeCriticalSection(&lock);
    return TRUE;
}

static void *movie_object(int kind, uint64_t id, const char **cls)
{
    (void)kind; (void)cls;
    for (movie *m = movies; m; m = m->next) if (m->id == id) return m->swf;
    return NULL;
}

static movie *check_movie(lua_State *L)
{
    movie *m = sh_script_check_handle(L, 1, SH_API_KIND_MOVIE, "movie", NULL);
    return m && m->L == ui_state(L) ? m : NULL;
}

static int push_scalar(lua_State *L, ui_value *v)
{
    switch (v->type) {
    case 1: case 2: {
        ui_idstr s;
        ops.string(v, &s);
        lua_pushstring(L, s.data);
        ops.drop(&s);
        break;
    }
    case 3: lua_pushstring(L, v->string); break;
    case 4: lua_pushnumber(L, v->number); break;
    case 5: lua_pushinteger(L, v->integer); break;
    case 7: lua_pushboolean(L, (unsigned char)v->integer != 0); break;
    default: lua_pushnil(L);
    }
    return 1;
}

static ui_value scalar(lua_State *L, movie *m, int i)
{
    ui_value v = {0};
    switch (lua_type(L, i)) {
    case LUA_TNIL: v.type = 6; break;
    case LUA_TBOOLEAN: v.type = 7; v.integer = lua_toboolean(L, i); break;
    case LUA_TNUMBER:
        if (lua_isinteger(L, i)) { v.type = 5; v.integer = lua_tointeger(L, i); }
        else { v.type = 4; v.number = sh_script_api_check_number(L, i, "movie", "number"); }
        break;
    case LUA_TSTRING: {
        const char *s = ui_string(L, i);
        atom *a = m->strings;
        while (a && strcmp(a->text, s)) a = a->next;
        if (!a) {
            size_t len = strlen(s) + 1;
            a = malloc(sizeof *a + len);
            if (!a) luaL_error(L, "Movie string allocation failed");
            memcpy(a->text, s, len);
            a->next = m->strings;
            m->strings = a;
        }
        v.type = 3;
        v.string = a->text;
        break;
    }
    default: sh_script_refuse(L, "Use a scalar movie value or nil");
    }
    return v;
}

/* Use the same generated policy, native console dispatcher and restore
 * journal as render.set_cvar. The mod's global console table is mutable. */
static int invoke_job(lua_State *L)
{
    invocation *job = lua_touserdata(L, 1);
    int n = job->args->count;
    ui_value *args = job->args->data;
    if (n < 0 || n > INT_MAX - 8 || (n && !args) || !lua_checkstack(L, n + 8)) return 0;
    if (job->operation) {
        int set = job->operation == 2;
        if (n < 1 + set || args->type < 1 || args->type > 3) return 0;
        push_scalar(L, args);
        const char *name = lua_tostring(L, -1);
        const sh_api_cvar_policy *p = name ? sh_policy_cvar(name) : NULL;
        if (!p || !sh_policy_cvar_access(name, NULL) ||
            (set && (p->access != SH_API_ACCESS_WRITE_RESTORE || p->realm != SH_API_REALM_CLIENT))) return 0;
        lua_newtable(L);
        sh_script_api_fill(L, SH_API_NS_CONSOLE);
        if (lua_getfield(L, -1, set ? "set" : "get") != LUA_TFUNCTION) return 0;
        lua_pushstring(L, name);
        if (set) {
            push_scalar(L, args + 1);
            if (!lua_isnumber(L, -1)) return 0;
            lua_pushinteger(L, lua_tointeger(L, -1));
            lua_remove(L, -2);
        }
        if (lua_pcall(L, 1 + set, 1, 0) || set) return 0;
        job->out->type = 5;
        job->out->integer = lua_isboolean(L, -1) ? lua_toboolean(L, -1) : lua_tointeger(L, -1);
    } else if (job->ref != LUA_NOREF) {
        lua_rawgeti(L, LUA_REGISTRYINDEX, job->ref);
        for (int i = 0; i < n; ++i) push_scalar(L, args + i);
        lua_call(L, n, 1);
        *job->out = scalar(L, job->mv, -1);
    }
    return 0;
}

static ui_value *invoke(movie *m, ui_value *out, ui_list *args, int op, int ref)
{
    invocation job = {m, out, args, ref, op};
    memset(out, 0, sizeof *out);
    if (args && m->L && sh_script_on_owner_thread()) sh_script_call_on_state(m->L, invoke_job, &job);
    return out;
}
static ui_value *read_cvar(void *obj, ui_value *out, void *self, ui_list *args)
{
    (void)self;
    return invoke((movie *)((uint8_t *)obj - CVAR_GET), out, args, 1, LUA_NOREF);
}
static ui_value *write_cvar(void *obj, ui_value *out, void *self, ui_list *args)
{
    (void)self;
    return invoke((movie *)((uint8_t *)obj - CVAR_SET), out, args, 2, LUA_NOREF);
}
static ui_value *callback(void *obj, ui_value *out, void *self, ui_list *args)
{
    binding *b = obj;
    (void)self;
    return invoke(b->owner, out, args, 0, b->ref);
}

/* The constructor has bound both function objects but has not run frame
 * zero. Replace Call only on these embedded objects, including all copies
 * of their AS2 references. No shared vtable or SetGlobal is changed. */
void sh_ui_movie_before_root(void *sprite)
{
    movie *m = building;
    if (!m || !sprite || m->guarded || sprite != UI_FIELD(m, SWF_ROOT, void *)) return;
    for (int i = 0; i < 3; ++i) {
        void ***obj = (void ***)(m->swf + (i == 1 ? CVAR_SET : CVAR_GET));
        memcpy(m->vt[i], *obj, sizeof m->vt[i]);
        m->vt[i][10] = i == 0 ? (void *)read_cvar : i == 1 ? (void *)write_cvar : (void *)callback;
        if (i < 2) *obj = m->vt[i];
    }
    m->guarded = 1;
}

#ifndef SH_SCRIPT_PURE
typedef void (*root_fn)(void *, void *, const char *, int);
static root_fn original_root;
static void init_root(void *sprite, void *parent, const char *name, int depth)
{
    if (building) sh_ui_movie_before_root(sprite);
    original_root(sprite, parent, name, depth);
}
#endif

static void release_focus(void)
{
    if (!focused) return;
    const sh_script_engine *engine = sh_script_api_engine();
    void *p = engine->resolve ? engine->resolve(held_spawn) : NULL;
    if (p) UI_FIELD(p, PLAYER_CONSUME, unsigned char) = held_value;
    focused = NULL;
}

static void check_focus(void)
{
    if (!focused) return;
    const sh_script_engine *e = sh_script_api_engine();
    if (!focused->swf[SWF_ACTIVE] || !e->resolve || !e->resolve(held_spawn) ||
        e->resolve(held_spawn) != sh_script_api_local_player()) release_focus();
}

static int focused_input(lua_State *L)
{
    check_focus();
    if (!focused || focused->L != ui_state(L)) return 0;
    ui_event ev = {0};
    static const char *const types[] = {"none","key","char","mouse","mouse_leave","joystick"};
    const char *kind = ui_str(L, 1, "kind", "");
    for (int i = 1; i < (int)_countof(types); ++i) if (!strcmp(types[i], kind)) ev.type = i;
    if (!ev.type) return 0;
    ev.device = (int)ui_int(L, 1, "device", 0);
    ev.value = (int)ui_int(L, 1, "value", 0);
    ev.value2 = (int)ui_int(L, 1, "value2", 0);
    EnterCriticalSection(&lock);
    int consumed = ops.event(focused->swf, &ev);
    LeaveCriticalSection(&lock);
    return consumed ? ui_bool(L, 0) : 0;
}

static int l_movie_focus(lua_State *L)
{
    movie *m = check_movie(L);
    luaL_checktype(L, 2, LUA_TBOOLEAN);
    if (!m) return ui_bool(L, 0);
    if (!lua_toboolean(L, 2)) {
        if (focused == m) release_focus();
        return ui_bool(L, 1);
    }
    const sh_script_engine *e = sh_script_api_engine();
    uint8_t *player = sh_script_api_local_player();
    if (!m->swf[SWF_ACTIVE] || !player || !e->spawn_id || !e->resolve) return ui_bool(L, 0);
    lua_getglobal(L, "on");
    lua_getfield(L, -1, "before_input_event");
    lua_pushliteral(L, "smp_movie_focus");
    lua_pushcfunction(L, focused_input);
    if (lua_pcall(L, 2, 0, 0)) return ui_bool(L, 0);
    release_focus();
    focused = m;
    held_spawn = e->spawn_id(player);
    held_value = player[PLAYER_CONSUME];
    player[PLAYER_CONSUME] = 1;
    return ui_bool(L, 1);
}

static int l_movie_is_focused(lua_State *L)
{
    movie *m = check_movie(L);
    check_focus();
    return m ? ui_bool(L, focused == m) : ui_nil(L);
}

static int l_movie_is_shown(lua_State *L)
{
    movie *m = check_movie(L);
    return m ? ui_bool(L, m->swf[SWF_ACTIVE]) : ui_nil(L);
}
static int l_movie_show(lua_State *L)
{
    movie *m = check_movie(L);
    if (!m) return ui_bool(L, 0);
    EnterCriticalSection(&lock);
    ops.activate(m->swf, (int)(GetTickCount64() - m->start));
    LeaveCriticalSection(&lock);
    return ui_bool(L, m->swf[SWF_ACTIVE]);
}
static int l_movie_hide(lua_State *L)
{
    movie *m = check_movie(L);
    if (!m) return ui_bool(L, 0);
    if (focused == m) release_focus();
    EnterCriticalSection(&lock);
    ops.deactivate(m->swf);
    LeaveCriticalSection(&lock);
    return ui_bool(L, !m->swf[SWF_ACTIVE]);
}

static int l_hud_movie(lua_State *L)
{
    movie *m = check_movie(L);
    ui_opts(L, 2, SH_API_PART_UI_MOVIE, "movie");
    if (!m || !m->swf[SWF_ACTIVE]) return ui_bool(L, 0);
    double ms = ui_num(L, 2, "time", (double)(GetTickCount64() - m->start) / 1000) * 1000;
    if (ms < 0 || ms > INT_MAX) return sh_script_refuse(L, "Use movie time in seconds");
    return ui_bool(L, sh_ui_queue_movie(m->id, (int)ms, ui_flag(L, 2, "force", 0)));
}

void sh_ui_draw_movie(uint64_t id, void *gui, int time, int flag)
{
    EnterCriticalSection(&lock);
    __try {
        movie *m = movie_object(0, id, NULL);
        if (m && m->swf[SWF_ACTIVE]) ops.render(m->swf, gui, time, flag);
    } __finally { LeaveCriticalSection(&lock); }
}

typedef ui_value *(*get_fn)(void *, ui_value *, const char *, int);
typedef void (*set_fn)(void *, const char *, ui_value *);
static int reserved(const char *s)
{
    return !_stricmp(s, "setCVarInteger") || !_stricmp(s, "getCVarInteger");
}

static int access_path(lua_State *L, int action)
{
    movie *m = check_movie(L);
    const char *path = ui_string(L, 2);
    if (!m || !*path || path[0] == '.' || strstr(path, "..") || path[strlen(path)-1] == '.')
        return action == 1 ? ui_bool(L, 0) : ui_nil(L);
    int n = lua_gettop(L) - 2;
    if (action == 1) { luaL_checkany(L, 3); n = 1; }
    if (!action) n = 0;
    ui_value *values = lua_newuserdatauv(L, sizeof *values * n, 0);
    for (int i = 0; i < n; ++i) values[i] = scalar(L, m, 3 + i);
    char *key = lua_newuserdatauv(L, strlen(path)+1, 0);
    memcpy(key, path, strlen(path)+1);
    int ok = 0;
    ui_value owner = {0}, value = {0}, result = {0};
    EnterCriticalSection(&lock);
    void *obj = UI_FIELD(UI_FIELD(m, SWF_ROOT, void *), 0x18, void *);
    if (!strncmp(key, "_global.", 8)) { obj = UI_FIELD(m, SWF_GLOBAL, void *); key += 8; }
    else if (!strncmp(key, "_root.", 6)) key += 6;
    while (obj) {
        char *dot = strchr(key, '.');
        if (dot) *dot = 0;
        void **vt = *(void ***)obj;
        if (!dot && action == 1) {
            if (!reserved(key)) {
                ((set_fn)vt[5])(obj, key, values);
                ok = 1;
            }
            break;
        }
        ((get_fn)vt[4])(obj, &value, key, 1);
        if (!dot) {
            if (action == 2) {
                void *fn = ops.function(&value);
                if (fn) {
                    ui_list args = {values,n,n,0};
                    ((ui_call)(*(void ***)fn)[10])(fn, &result, obj, &args);
                }
            } else { result = value; value.type = 0; }
            break;
        }
        ops.release(&owner);
        owner = value;
        memset(&value, 0, sizeof value);
        obj = owner.type == 8 ? owner.object : NULL;
        key = dot + 1;
    }
    ops.release(&owner);
    ops.release(&value);
    LeaveCriticalSection(&lock);
    if (action == 1) return ui_bool(L, ok);
    push_scalar(L, &result);
    ops.release(&result);
    return 1;
}
static int l_movie_get(lua_State *L) { return access_path(L, 0); }
static int l_movie_set(lua_State *L) { return access_path(L, 1); }
static int l_movie_call(lua_State *L) { return access_path(L, 2); }

static int l_movie_on(lua_State *L)
{
    movie *m = check_movie(L);
    const char *s = ui_string(L, 2);
    if (!m || !*s || reserved(s) || strchr(s, '.')) return ui_bool(L, 0);
    int ref = LUA_NOREF;
    if (!lua_isnil(L, 3)) {
        luaL_checktype(L, 3, LUA_TFUNCTION);
        lua_pushvalue(L, 3);
        ref = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    binding *b = m->callbacks;
    while (b && strcmp(b->key, s)) b = b->next;
    if (!b && ref == LUA_NOREF) return ui_bool(L, 0);
    if (!b) {
        b = calloc(1, sizeof *b + strlen(s) + 1);
        if (!b) { luaL_unref(L, LUA_REGISTRYINDEX, ref); return ui_bool(L, 0); }
        ops.object(b);
        UI_FIELD(b, 8, int) = 0x40000000;
        UI_FIELD(b, 0, void **) = m->vt[2];
        b->owner = m;
        b->ref = LUA_NOREF;
        memcpy(b->key, s, strlen(s) + 1);
        b->next = m->callbacks;
        m->callbacks = b;
    }
    luaL_unref(L, LUA_REGISTRYINDEX, b->ref);
    b->ref = ref;
    ui_value value = {0};
    if (ref != LUA_NOREF) { value.type = 8; value.object = b; }
    EnterCriticalSection(&lock);
    ops.global(m->swf, b->key, &value);
    LeaveCriticalSection(&lock);
    return ui_bool(L, 1);
}

static void destroy_movie(movie *m)
{
    if (focused == m) release_focus();
    m->L = NULL;
    if (m->swf[SWF_ACTIVE]) ops.deactivate(m->swf);
    for (binding *b = m->callbacks; b; b = b->next)
        ((void (*)(void *))m->vt[2][3])(b);
    ops.dtor(m->swf);
    while (m->callbacks) {
        binding *b = m->callbacks;
        m->callbacks = b->next;
        free(b);
    }
    while (m->strings) {
        atom *a = m->strings;
        m->strings = a->next;
        free(a);
    }
    free(m);
}

static void close_movies(const char *salt)
{
    EnterCriticalSection(&lock);
    movie **link = &movies;
    while (*link) {
        movie *m = *link;
        if (strcmp(salt, m->salt)) link = &m->next;
        else { *link = m->next; destroy_movie(m); }
    }
    LeaveCriticalSection(&lock);
}

static int l_ui_movie(lua_State *L)
{
    const char *name = sh_script_check_name(L, 1, "ui.movie", 0, NULL);
    if (!ready || building) return ui_failed(L, "The guarded SWF loader is unavailable");
    movie *m = calloc(1, sizeof *m);
    if (!m) return ui_failed(L, "Could not allocate a movie");
    m->L = ui_state(L);
    m->start = GetTickCount64();
    strcpy_s(m->salt, sizeof m->salt, sh_script_salt(L));
    building = m;
    ops.ctor(m->swf, name, NULL, 0);
    building = NULL;
    if (!m->guarded || !UI_FIELD(m, SWF_ROOT, void *) || !UI_FIELD(m, SWF_GLOBAL, void *) ||
        !(UI_FIELD(m, 0x1bc, float) > 0 && UI_FIELD(m, 0x1c0, float) > 0)) {
        destroy_movie(m);
        return ui_failed(L, "Could not load this mod's SWF movie");
    }
    if (m->swf[SWF_ACTIVE]) ops.deactivate(m->swf);
    m->id = ++serial;
    EnterCriticalSection(&lock);
    m->next = movies;
    movies = m;
    LeaveCriticalSection(&lock);
    sh_script_push_handle(L, SH_API_KIND_MOVIE, m->id);
    return 1;
}

#ifdef SH_SCRIPT_PURE
void sh_ui_movie_test(const ui_movie_ops *test) { ops = *test; ready = 1; }
#else
static int install_guard(const uint8_t *base)
{
    if (original_root) return hook_is_installed((void *)original_root);
    void *entry = ui_sig(base, SH_SIG_UiSwfRoot);
    uint8_t *call = ui_sig(base, SH_SIG_UiRootCall);
    if (!entry || !call || *call != 0xe8 || ui_relative(call + 5) != entry) return 0;
    original_root = (root_fn)hook_prepare(entry, (void *)init_root, 20);
    if (!original_root) return 0;
    hook_commit((void *)original_root);
    return hook_is_installed((void *)original_root);
}
#endif

#include "script_api_ui_movie.gen.h"

void sh_ui_movie_register(const uint8_t *base)
{
    InitOnceExecuteOnce(&once, init_lock, NULL, NULL);
#ifdef SH_SCRIPT_PURE
    (void)base;
#else
    ops.ctor = (void (*)(void *, const char *, void *, int))ui_sig(base, SH_SIG_UiSwfCtor);
    ops.dtor = (void (*)(void *))ui_sig(base, SH_SIG_UiSwfDtor);
    ops.activate = (void (*)(void *, int))ui_sig(base, SH_SIG_UiSwfActivate);
    ops.deactivate = (void (*)(void *))ui_sig(base, SH_SIG_UiSwfDeactivate);
    ops.render = (void (*)(void *, void *, int, int))ui_sig(base, SH_SIG_UiSwfRender);
    ops.event = (unsigned char (*)(void *, ui_event *))ui_sig(base, SH_SIG_UiSwfEvent);
    ops.global = (void (*)(void *, const char *, ui_value *))ui_sig(base, SH_SIG_UiSwfGlobal);
    ops.object = (void (*)(void *))ui_sig(base, SH_SIG_UiSwfObject);
    ops.function = (void *(*)(ui_value *))ui_sig(base, SH_SIG_UiSwfFunction);
    ops.string = (void (*)(ui_value *, ui_idstr *))ui_sig(base, SH_SIG_UiSwfString);
    ops.drop = (void (*)(ui_idstr *))ui_sig(base, SH_SIG_IdStrDtor);
    ops.release = (void (*)(ui_value *))ui_sig(base, SH_SIG_SwfValueDestroy);
    ready = ops.ctor && ops.dtor && ops.activate && ops.deactivate && ops.render && ops.event &&
            ops.global && ops.object && ops.function && ops.string && ops.drop && ops.release && install_guard(base);
#endif
    static const sh_script_handle_ops handles = {movie_object};
    sh_script_handle_kind_ops(SH_API_KIND_MOVIE, &handles);
    sh_script_api_add_rows(k_api_ui_movie, K_API_UI_MOVIE_COUNT);
    sh_script_api_add_mod_closer(close_movies);
    sh_script_api_add_ticker(check_focus);
}
