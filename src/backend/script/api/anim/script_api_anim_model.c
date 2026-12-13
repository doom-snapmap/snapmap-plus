/* Per-instance skeletal reads and appearance changes. No shared mesh is edited. */
#include "script_anim.h"
#include "script_api_body.h"

typedef const char *(*joint_name_fn)(void *, int);
typedef void *(*skin_list_fn)(void *);
typedef int (*skin_index_fn)(void *, const char *);
typedef void (*set_skin_fn)(void *, const char *, int, float);
typedef void (*set_material_fn)(void *, int, void *);

static int read_model(sh_anim_model *m)
{
    __try {
        m->tree = ANIM_PTR(m->entity, 0x3db0);
        m->decl = m->tree ? ANIM_PTR(m->tree, 0xe90) : NULL;
        m->model = m->decl ? ANIM_PTR(m->decl, 0x60) : NULL;
        m->skel = m->model ? ANIM_PTR(m->model, 0x138) : NULL;
        return m->model != NULL;
    } __except (ANIM_AV) { return 0; }
}

int sh_anim_model_of(lua_State *L, const char *call, sh_anim_model *m)
{
    const sh_script_engine *e = sh_script_api_engine();
    m->entity = sh_script_api_entity(L, 1, call, &m->handle);
    /* Also check the actual receiver of a saved method called as a function. */
    if (!m->entity || !e || !e->is_class || e->is_class(m->entity, "idAnimatedEntity") != 1) return 0;
    return read_model(m);
}

int sh_anim_current(const sh_anim_model *m)
{
    const sh_script_engine *e = sh_script_api_engine();
    sh_anim_model now;
    uint32_t id = sh_script_handle_spawn_id(m->handle);
    if (id == SH_SCRIPT_SPAWN_ID_NONE || !e || !e->resolve) return 0;
    now.entity = e->resolve(id);
    return now.entity == m->entity && read_model(&now) && now.tree == m->tree &&
           now.model == m->model && now.decl == m->decl && now.skel == m->skel;
}

typedef struct joint_info {
    const char *name;
    int parent;
} joint_info;

/* parentTblOffset is a byte offset into the same packed block as numJoints.
 * GetJointName translates the skeleton's local index via the global pool. */
static int skeleton(const sh_anim_model *m, joint_info joints[256])
{
    joint_name_fn name = ANIM_FN(AnimJointName, joint_name_fn);
    if (!m->skel || !name) return 0;
    __try {
        void *data = ANIM_PTR(m->skel, 0x40);
        if (!data) return 0;
        int n = ANIM_AT(uint16_t, data, 2), offset = ANIM_AT(uint16_t, data, 12);
        if (n > 256 || offset < 64 || offset + n * 2 > ANIM_AT(uint16_t, data, 0)) return 0;
        for (int i = 0; i < n; i++) {
            int parent = ANIM_AT(int16_t, data, offset + i * 2);
            if (parent >= i || parent < -1) return 0;
            joints[i].parent = parent;
            joints[i].name = name(m->decl, i);
            if (!joints[i].name || !*joints[i].name) return 0;
        }
        return n;
    } __except (ANIM_AV) { return 0; }
}

static int l_joints(lua_State *L)
{
    sh_anim_model m;
    joint_info joints[256];
    int n = sh_anim_model_of(L, "joints", &m) ? skeleton(&m, joints) : 0;
    if (!n) return sh_anim_fail(L, 0, "the entity has no loaded skeleton");
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) {
        lua_createtable(L, 0, 3);
        lua_pushinteger(L, i); lua_setfield(L, -2, "index");
        lua_pushstring(L, joints[i].name); lua_setfield(L, -2, "name");
        lua_pushinteger(L, joints[i].parent); lua_setfield(L, -2, "parent");
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

/* The completed pose is a 3x4 matrix with basis vectors in columns.
 * Invert the parent's linear part including any non-uniform joint scale. */
static int relative_to(const float *parent, float *matrix)
{
    float inverse[9], child[12];
    for (int i = 0; i < 3; i++) {
        int a = (i + 1) % 3, b = (i + 2) % 3;
        for (int j = 0; j < 3; j++) {
            int u = ((j + 1) % 3) * 4, v = ((j + 2) % 3) * 4;
            inverse[i*3+j] = parent[u+a]*parent[v+b] - parent[u+b]*parent[v+a];
        }
    }
    float det = inverse[0]*parent[0] + inverse[1]*parent[4] + inverse[2]*parent[8];
    if (!isfinite(det) || det == 0) return 0;
    memcpy(child, matrix, sizeof child);
    for (int i = 3; i < 12; i += 4) child[i] -= parent[i];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 4; j++)
            matrix[i*4+j] = (inverse[i*3]*child[j] + inverse[i*3+1]*child[4+j] + inverse[i*3+2]*child[8+j]) / det;
    return 1;
}

static int l_joint_transform(lua_State *L)
{
    static const char *const keys[] = { "space", NULL };
    const sh_script_engine *e = sh_script_api_engine();
    sh_anim_model m;
    joint_info joints[256];
    float mat[24], origin[3], axes[9];
    int ids[2], tick, i = -1;
    sh_anim_options(L, 3, "joint_transform", keys);
    lua_pushliteral(L, "space"); lua_rawget(L, 3);
    const char *space = lua_isnil(L, -1) ? "world" :
        sh_script_api_check_text(L, -1, "joint_transform", "space", SH_SCRIPT_TEXT_ANY);
    int world = !strcmp(space, "world"), local = !strcmp(space, "local");
    if (!world && !local && strcmp(space, "model"))
        return luaL_error(L, "joint_transform needs world, model or local space");
    int n = sh_anim_model_of(L, "joint_transform", &m) ? skeleton(&m, joints) : 0;
    if (!n) return sh_anim_fail(L, 0, "the entity has no loaded skeleton");
    if (lua_isinteger(L, 2)) {
        lua_Integer id = lua_tointeger(L, 2);
        if (id >= 0 && id < n) i = (int)id;
    } else {
        const char *name = sh_script_api_check_text(L, 2, "joint_transform", "a joint name or index", SH_SCRIPT_TEXT_ANY);
        for (int j = 0; j < n; j++) if (!_stricmp(joints[j].name, name)) { i = j; break; }
    }
    if (i < 0) return sh_anim_fail(L, 0, "choose a joint returned by joints()");
    ids[0] = i;
    ids[1] = joints[i].parent;
    int paired = local && ids[1] >= 0;
    if (!e->joint_snapshot || !e->joint_snapshot(m.entity, ids, paired ? 2 : 1, mat, &tick))
        return sh_anim_fail(L, 0, "the entity has no published pose");
    if (paired && !relative_to(mat + 12, mat)) return sh_anim_fail(L, 0, "the parent joint has zero scale");
    if (world) {
        int (*axis)(void *, float *) = e->body_axis ? e->body_axis : e->axis;
        if (!e->origin || !axis || !e->origin(m.entity, origin) || !axis(m.entity, axes))
            return sh_anim_fail(L, 0, "the entity has no world transform");
        memcpy(mat + 12, mat, 12 * sizeof(float));
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 4; c++)
                mat[4*r+c] = axes[r]*mat[12+c] + axes[3+r]*mat[16+c] + axes[6+r]*mat[20+c] + (c == 3 ? origin[r] : 0);
    }
    for (int k = 0; k < 12; k++)
        if (!isfinite(mat[k])) return sh_anim_fail(L, 0, "the joint transform is not finite");
    for (int k = 0; k < 4; k++) {
        int c = (k+3)%4;
        float v[3] = {mat[c], mat[c+4], mat[c+8]};
        sh_script_api_push_vec(L, v);
    }
    return 4;
}

typedef struct mesh_override { void *material; int index, pad; } mesh_override;
typedef struct look {
    int visible, skin;
    float weight;
    void *material;
} look;
typedef struct surface {
    const char *name, *material;
    look state;
} surface;
enum { VISIBILITY, MATERIAL, SKIN };

static int mesh_count(const sh_anim_model *m)
{
    __try {
        int n = ANIM_AT(int, m->model, 0xa0);
        return ANIM_PTR(m->model, 0x98) && n > 0 ? n : 0;
    } __except (ANIM_AV) { return 0; }
}

static int override_index(void *tree, int index)
{
    mesh_override *entries = ANIM_PTR(tree, 0xed0);
    int n = ANIM_AT(int, tree, 0xed8);
    for (int i = 0; i < n; i++) if (entries[i].index == index) return i;
    return -1;
}

static int mesh_info(const sh_anim_model *m, int i, surface *out)
{
    __try {
        void *mesh = ((void **)ANIM_PTR(m->model, 0x98))[i];
        if (!mesh) return 0;
        int at = override_index(m->tree, i);
        mesh_override *entries = ANIM_PTR(m->tree, 0xed0);
        out->state.material = at < 0 ? NULL : entries[at].material;
        void *mat = out->state.material ? out->state.material : ANIM_PTR(mesh, 0x30);
        out->name = ANIM_PTR(mesh, 0x10);
        out->material = mat ? ANIM_PTR(mat, 8) : NULL;
        out->state.visible = (int)((ANIM_AT(uint64_t, m->tree, 0xee8) >> (i & 63)) & 1);
        return out->name != NULL;
    } __except (ANIM_AV) { return 0; }
}

static int l_surfaces(lua_State *L)
{
    sh_anim_model m;
    if (!sh_anim_model_of(L, "surfaces", &m)) return sh_anim_fail(L, 0, "the entity has no loaded model");
    int n = mesh_count(&m);
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) {
        surface s = {0};
        if (!mesh_info(&m, i, &s)) return sh_anim_fail(L, 0, "the model has an unreadable mesh");
        lua_createtable(L, 0, 4);
        lua_pushinteger(L, i); lua_setfield(L, -2, "index");
        lua_pushstring(L, s.name); lua_setfield(L, -2, "name");
        lua_pushstring(L, s.material); lua_setfield(L, -2, "material");
        lua_pushboolean(L, s.state.visible); lua_setfield(L, -2, "visible");
        lua_rawseti(L, -2, i+1);
    }
    return 1;
}

static int find_mesh(lua_State *L, const sh_anim_model *m, const char *call, surface *s)
{
    int n = mesh_count(m);
    if (lua_isinteger(L, 2)) {
        lua_Integer i = lua_tointeger(L, 2);
        if (i >= 0 && i < n && mesh_info(m, (int)i, s)) return (int)i;
    } else {
        const char *name = sh_script_api_check_text(L, 2, call, "a surface name or index", SH_SCRIPT_TEXT_ANY);
        for (int i = 0; i < n; i++)
            if (mesh_info(m, i, s) && !_stricmp(name, s->name)) return i;
    }
    return -1;
}

/* Model skin names are interned strings in 32-byte records. The setter
 * treats a missing name (including an invalid numeric index) as fatal. */
static int skin_info(const sh_anim_model *m, look *state, const char *want, int *index,
                     const char **current, void **list, int *count)
{
    __try {
        void *skins = ((skin_list_fn)sh_anim_slot(m->tree, 0x38))(m->tree);
        state->skin = ANIM_AT(int16_t, m->tree, 0xefe);
        state->weight = ANIM_AT(float, m->tree, 0xef8);
        *list = skins ? ANIM_PTR(skins, 0x58) : NULL;
        *count = *list ? ANIM_AT(int, skins, 0x60) : 0;
        *current = state->skin >= 0 && state->skin < *count ? ANIM_PTR(*list, state->skin * 32) : NULL;
        *index = want && skins ? ANIM_FN(AnimSkinIndex, skin_index_fn)(skins, want) : -1;
        return !want || (*index >= 0 && *index < *count && *index <= INT16_MAX);
    } __except (ANIM_AV) { return 0; }
}

static int apply_look(const sh_anim_model *m, int kind, int index, const look *value)
{
    void *tree = m->tree;
    __try {
        if (kind == VISIBILITY) {
            uint64_t bit = UINT64_C(1) << index;
            if (value->visible) ANIM_AT(uint64_t, tree, 0xee8) |= bit;
            else ANIM_AT(uint64_t, tree, 0xee8) &= ~bit;
        } else if (kind == MATERIAL) {
            if (value->material) {
                ANIM_FN(AnimSetMeshMaterial, set_material_fn)(tree, index, value->material);
                int at = override_index(tree, index);
                return at >= 0 && ((mesh_override *)ANIM_PTR(tree, 0xed0))[at].material == value->material;
            }
            /* A null material entry still shadows the model. Remove just
             * this record and leave list storage with the engine. */
            int at = override_index(tree, index);
            if (at >= 0) {
                mesh_override *entries = ANIM_PTR(tree, 0xed0);
                int n = ANIM_AT(int, tree, 0xed8);
                memmove(entries+at, entries+at+1, (size_t)(n-at-1) * sizeof *entries);
                ANIM_AT(int, tree, 0xed8) = n-1;
            }
        } else {
            void *skins = ((skin_list_fn)sh_anim_slot(tree, 0x38))(tree);
            if (!ANIM_PTR(tree, 0xe98) || !skins || !ANIM_PTR(skins, 0x58) || ANIM_AT(int, skins, 0x60) <= 0)
                return 0;
            /* A null name updates morph buffers without looking up a name.
             * This also restores the no-skin sentinel safely. */
            ANIM_AT(int16_t, tree, 0xefe) = (int16_t)value->skin;
            ANIM_FN(AnimSetDamageSkin, set_skin_fn)(tree, NULL, 0, value->weight);
        }
        return 1;
    } __except (ANIM_AV) { return 0; }
}

typedef struct change {
    struct change *next;
    sh_anim_model model;
    int kind, index;
    look before;
    unsigned journal;
    char *salt;
} change;
static change *changes;

static int same_property(const change *c, const sh_anim_model *m, int kind, int index)
{
    return c->model.handle == m->handle && c->model.tree == m->tree && c->model.model == m->model &&
           c->model.decl == m->decl && c->model.skel == m->skel &&
           c->kind == kind && c->index == index;
}

static int restore(void *object)
{
    change *c = object, *newer = NULL, **link = &changes;
    int ok = 1;
    while (*link && *link != c) {
        if (same_property(*link, &c->model, c->kind, c->index)) newer = *link;
        link = &(*link)->next;
    }
    if (!*link) return 0;
    *link = c->next;
    /* A mod can close while another mod's override is still on top. */
    if (newer) newer->before = c->before;
    else if (sh_anim_current(&c->model)) ok = apply_look(&c->model, c->kind, c->index, &c->before);
    free(c->salt);
    free(c);
    return ok;
}

static int change_look(lua_State *L, const sh_anim_model *m, int kind, int index, const look *before, const look *after)
{
    const char *salt = sh_script_salt(L);
    change *c;
    for (c = changes; c && !same_property(c, m, kind, index); c = c->next) {}
    int fresh = !c || strcmp(c->salt, salt);
    if (fresh) {
        c = calloc(1, sizeof *c);
        if (!c || !(c->salt = _strdup(salt))) {
            free(c);
            return sh_anim_fail(L, 1, "there is no memory to save this appearance");
        }
        c->model = *m;
        c->kind = kind;
        c->index = index;
        c->before = *before;
        c->journal = sh_script_teardown_track(SH_API_TEARDOWN_ENTITY, salt, restore, c);
        if (!c->journal) {
            free(c->salt); free(c);
            return sh_anim_fail(L, 1, "the original appearance could not be recorded");
        }
        c->next = changes;
        changes = c;
    }
    if (!apply_look(m, kind, index, after)) {
        if (fresh) { sh_script_teardown_done(c->journal); restore(c); }
        return sh_anim_fail(L, 1, "the animator could not apply this appearance");
    }
    return sh_anim_ok(L);
}

static int mesh_property(lua_State *L, const char *call, int kind, int write)
{
    sh_anim_model m;
    surface s = {0};
    if (!sh_anim_model_of(L, call, &m)) return sh_anim_fail(L, write, "the entity has no loaded model");
    int i = find_mesh(L, &m, call, &s);
    if (i < 0) return sh_anim_fail(L, write, "choose a surface returned by surfaces()");
    if (!write) {
        if (kind == VISIBILITY) { lua_pushboolean(L, s.state.visible); return 1; }
        lua_pushstring(L, s.material);
        lua_pushboolean(L, s.state.material != NULL);
        return 2;
    }
    look value = {0};
    if (kind == VISIBILITY) {
        if (i >= 64) return sh_anim_fail(L, 1, "this mesh has no independent bit in the 64-bit visibility mask");
        luaL_checktype(L, 3, LUA_TBOOLEAN);
        value.visible = lua_toboolean(L, 3);
    } else if (!lua_isnil(L, 3)) {
        const char *name = sh_script_api_check_text(L, 3, call, "a material or nil", SH_SCRIPT_TEXT_ANY);
        value.material = sh_script_decl_find("material", name);
        if (!value.material) return sh_anim_fail(L, 1, "choose a loaded material or nil to clear the override");
    }
    return change_look(L, &m, kind, i, &s.state, &value);
}

static int l_is_surface_visible(lua_State *L) { return mesh_property(L, "is_surface_visible", VISIBILITY, 0); }
static int l_set_surface_visible(lua_State *L) { return mesh_property(L, "set_surface_visible", VISIBILITY, 1); }
static int l_surface_material(lua_State *L) { return mesh_property(L, "surface_material", MATERIAL, 0); }
static int l_set_surface_material(lua_State *L) { return mesh_property(L, "set_surface_material", MATERIAL, 1); }

static const char *skin_name(void *list, int i)
{
    __try { return ANIM_PTR(list, (size_t)i * 32); }
    __except (ANIM_AV) { return NULL; }
}

static int l_damage_skin(lua_State *L)
{
    sh_anim_model m;
    look state = {0};
    int index, count;
    void *list;
    const char *name;
    if (!sh_anim_model_of(L, "damage_skin", &m) ||
        !skin_info(&m, &state, NULL, &index, &name, &list, &count))
        return sh_anim_fail(L, 0, "the entity has no loaded model");
    lua_pushstring(L, name);
    lua_pushnumber(L, state.weight);
    lua_createtable(L, count, 0);
    for (int i = 0; i < count; i++) {
        const char *item = skin_name(list, i);
        if (!item) return sh_anim_fail(L, 0, "the model has an unreadable skin");
        lua_pushstring(L, item);
        lua_rawseti(L, -2, i+1);
    }
    return 3;
}

static int l_set_damage_skin(lua_State *L)
{
    static const char *const keys[] = { "weight", NULL };
    sh_anim_model m;
    look state = {0}, value = {0};
    int count;
    void *list;
    const char *name, *want = lua_isnil(L, 2) ? NULL :
        sh_script_api_check_text(L, 2, "set_damage_skin", "a skin name or nil", SH_SCRIPT_TEXT_ANY);
    sh_anim_options(L, 3, "set_damage_skin", keys);
    value.weight = (float)sh_anim_number(L, 3, "set_damage_skin", "weight", want ? 1 : 0, 1);
    if (!sh_anim_model_of(L, "set_damage_skin", &m) ||
        !skin_info(&m, &state, want, &value.skin, &name, &list, &count))
        return sh_anim_fail(L, 1, "choose a name from damage_skin() or nil to clear the skin");
    if (count <= 0)
        return sh_anim_fail(L, 1, "the model has no damage skins");
    return change_look(L, &m, SKIN, 0, &state, &value);
}

static void model_gone(sh_script_handle handle)
{
    sh_anim_channel_gone(handle);
    for (change *c = changes, *next; c; c = next) {
        next = c->next;
        if (c->model.handle == handle) {
            sh_script_teardown_done(c->journal);
            restore(c);
        }
    }
}

#include "script_api_anim_model.gen.h"

void sh_anim_register(const sh_anim_host *host)
{
    sh_script_api_add_rows(k_api_anim_model, K_API_ANIM_MODEL_COUNT);
    sh_script_body_set_model_cleanup(model_gone);
    sh_anim_channel_register(host);
}
