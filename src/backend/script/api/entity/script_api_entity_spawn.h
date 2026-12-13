/* Spawn edits belong to a single instance. Validate the entire Lua dictionary
 * before CreateEntity. The edit-state argument to CreateEntity is a flags
 * structure. Per-instance values live in the new object before FinishSpawn. */
#ifndef SH_SCRIPT_ENTITY_SPAWN_H
#define SH_SCRIPT_ENTITY_SPAWN_H

typedef struct spawn_edit {
    float angles[3], scale[3];
    int rotated, scaled, args;
} spawn_edit;

static void spawn_axes(const float angles[3], float ax[9])
{
    double p = fmod(angles[0], 360) * PI / 180, y = fmod(angles[1], 360) * PI / 180;
    double r = fmod(angles[2], 360) * PI / 180;
    double cp = cos(p), sp = sin(p), cy = cos(y), sy = sin(y), cr = cos(r), sr = sin(r);
    ax[0] = (float)(cp * cy); ax[1] = (float)(cp * sy); ax[2] = (float)-sp;
    ax[3] = (float)(sr * sp * cy - cr * sy);
    ax[4] = (float)(sr * sp * sy + cr * cy);
    ax[5] = (float)(sr * cp);
    ax[6] = (float)(cr * sp * cy + sr * sy);
    ax[7] = (float)(cr * sp * sy - sr * cy);
    ax[8] = (float)(cr * cp);
}

static void read_spawn_edit(lua_State *L, int idx, spawn_edit *edit, double *yaw)
{
    const char *call = "entity.spawn";
    entity_options(L, idx, call, "angles yaw scale args");
    if (entity_option(L, idx, "yaw")) {
        *yaw = sh_script_api_check_number(L, -1, call, "yaw");
        lua_pop(L, 1);
    }
    edit->angles[1] = (float)fmod(*yaw, 360.0);
    if (entity_option(L, idx, "angles")) {
        sh_script_api_check_vec(L, -1, call, "pitch, yaw and roll", edit->angles);
        edit->rotated = 1;
        lua_pop(L, 1);
    }
    if (entity_option(L, idx, "scale")) {
        if (lua_type(L, -1) == LUA_TNUMBER) {
            double s = sh_script_api_check_number(L, -1, call, "scale");
            edit->scale[0] = edit->scale[1] = edit->scale[2] = (float)s;
        } else sh_script_api_check_vec(L, -1, call, "scale", edit->scale);
        for (int i = 0; i < 3; i++)
            if (!isfinite(edit->scale[i]) || edit->scale[i] <= 0)
                sh_script_refuse(L, "entity.spawn needs a positive scale on every axis");
        edit->scaled = 1;
        lua_pop(L, 1);
    }
    if (entity_option(L, idx, "args")) {
        if (!lua_istable(L, -1)) sh_script_refuse(L, "entity.spawn needs args as a table of edit properties");
        edit->args = lua_gettop(L);
        lua_pushnil(L);
        if (!lua_next(L, edit->args)) edit->args = 0;
        else lua_pop(L, 2);
    }
}

#ifndef SH_SCRIPT_PURE
typedef void *(*entity_create_fn)(void *, void *, void *);
typedef void (*entity_finish_fn)(void *, void *, int, unsigned long long, int, void *);

#include "script_api_entity_edits.h"

static void *spawn_edited(lua_State *L, const char *def, const float *pos, spawn_edit *edit, const char **why)
{
    entity_create_fn create = (entity_create_fn)sh_sig_address(SH_SIG_SceneCreateEntity);
    entity_finish_fn finish = (entity_finish_fn)sh_sig_address(SH_SIG_SceneFinishSpawn);
    void *gm = sh_entity_gamemgr(), *decl = sh_script_decl_find("entityDef", def);
    uint8_t arguments[32] = { 0 }, *obj = NULL;
    float ax[9];
    size_t count = 0;
    spawn_value *values = NULL;
    const char *cls = NULL;
    if (!decl) { *why = "the entityDef is not loaded"; return NULL; }
    if ((*why = sh_script_api_spawn_refusal(decl)) != NULL) return NULL;
    *why = "the game's spawn calls are unavailable";
    if (!gm || !create || !finish) return NULL;
    __try {
        void **table = *(void ***)gm;
        if (table[0x448 / 8] != (void *)create || table[0x458 / 8] != (void *)finish) return NULL;
        cls = *(const char **)((uint8_t *)decl + 0x60);
    } __except (entity_fault(GetExceptionCode())) { return NULL; }
    if (edit->args) values = spawn_properties(L, edit->args, cls, &count);
    spawn_axes(edit->angles, ax);
    arguments[4] = arguments[12] = arguments[13] = arguments[17] = 1;
    arguments[8] = 2;
    *why = "the game could not create the edited entity";
    __try {
        obj = create(gm, decl, arguments);
        if (!obj) return NULL;
        memcpy(obj + 0x3a8, pos, 3 * sizeof(float));
        memcpy(obj + 0x3b4, ax, sizeof ax);
        if (edit->scaled) memcpy(obj + 0x438, edit->scale, sizeof edit->scale);
        spawn_apply(obj, values, count);
        finish(gm, obj, -1, SH_SCRIPT_SPAWN_ID_NONE, -1, NULL);
    } __except (entity_fault(GetExceptionCode())) { return NULL; }
    sh_script_api_post(obj, "show", NULL, 0);
    *why = NULL;
    return obj;
}
#else
static void *spawn_edited(lua_State *L, const char *def, const float *pos, spawn_edit *edit, const char **why)
{
    float ax[9];
    void *ent;
    if (edit->args || edit->scaled) {
        *why = "the test engine does not provide reflected spawn edits";
        return NULL;
    }
    ent = eng()->spawn(def, pos, edit->angles[1], why);
    spawn_axes(edit->angles, ax);
    if (ent && eng()->place) eng()->place(ent, NULL, ax);
    return ent;
}
#endif
#endif
