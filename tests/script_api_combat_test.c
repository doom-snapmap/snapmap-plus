/* script_api_combat_test.c -- the combat calls of mod scripts (src/backend/script/api/render/script_api_render_combat.c) and the
 * delivery of the hooks' damage, death, pain, animation, frame-event and projectile records, against a fake engine.
 * It covers damage, hitscan, fx, sound, tags, fire and steer, each refusal's sentence, and scripts holding
 * thousands of projectiles that later vanish. */
#include "heap_out.h"
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script/script_runtime.h"
#include "script/script_hooks.h"
#include "script/script_api_common.h"
#include "script/api/physics/physics.h"
#include "script/api/render/script_api_combat.h"

static int g_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

#define SALT "combat01"

/* ------------------------------------------------------------ the source */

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

/* ------------------------------------------------------------- the world */

typedef struct fent {
    uint32_t id;
    int      kind;
    int      alive;
    float    pos[3], ax[9], vel[3];
    float    cur;
    float    twitch;
    int      pain;
    char     def[128];
    int      team;
    const void *faction, *definition;
    void *faction_decl;
    uint32_t master, owner;
    unsigned char live_fields[0x23d70];
} fent;

typedef struct fdecl { char type[16]; char name[128]; } fdecl;

#define ENTS 8192
static fent g_ents[ENTS];
static int g_nents;
static int g_ms;
static char g_events[16384];
static fent *g_world_ent;
static fdecl g_decls[] = {
    { "damage", "mods/" SALT "/damage/rock" },
    { "damage", "mods/" SALT "/damage/beam" },
    { "projectile", "mods/" SALT "/rocket" },
    { "sound", "mods/" SALT "/brute/roar_" SALT "" },
    { "damage", "mods/othermod/damage/rock" },
    { "damage", "damage/player/coop/loadout/fists" },
    { "damage", "damage/player/coop/loadout/fists_berserk" },
    { "damage", "damage/player/coop/loadout/combat_shotgun_mp_base" },
    { "damage", "damage/player/coop/loadout/rocket_launcher_mp_base" },
    { "damage", "damage/player/coop/loadout/chainsaw_sp_slash" },
    { "gorebehavior", "gorebehavior/firearm/chainsaw" },
    { "gorebehavior", "gorebehavior/fists_berserk" },
    { "material", "textures/scorch" },
};

enum { E_AI = 0, E_STOCK_AI, E_PLAYER, E_PROP, E_WALL };

static void yaw_axis(float yaw, float ax[9])
{
    double r = yaw * 3.14159265358979323846 / 180.0;
    memset(ax, 0, 9 * sizeof(float));
    ax[0] = (float)cos(r); ax[1] = (float)sin(r);
    ax[3] = -(float)sin(r); ax[4] = (float)cos(r);
    ax[8] = 1;
}

static fent *add_ent(int kind, const char *def, float x, float y, float z)
{
    fent *e = &g_ents[g_nents];
    memset(e, 0, sizeof *e);
    e->id = 0x20000u + (uint32_t)g_nents * 5u;
    e->kind = kind;
    e->alive = 1;
    e->cur = 100;
    *(float *)((char *)e + 0x23d68) = 1.0f;
    *(float *)((char *)e + 0x23d6c) = 1.0f;
    e->twitch = 2;
    e->pos[0] = x; e->pos[1] = y; e->pos[2] = z;
    yaw_axis(0, e->ax);
    strcpy_s(e->def, sizeof e->def, def);
    g_nents++;
    return e;
}

static fent *by_id(uint32_t id)
{
    uint32_t n;
    if (id == SH_SCRIPT_SPAWN_ID_WORLD) return g_world_ent;
    if (id < 0x20000u || (id - 0x20000u) % 5u) return NULL;
    n = (id - 0x20000u) / 5u;
    return n < (uint32_t)g_nents && g_ents[n].alive ? &g_ents[n] : NULL;
}

static fent *by_name(const char *name)
{
    int n = -1;
    if (sscanf_s(name, "ent%d", &n) != 1 || n < 0 || n >= g_nents) return NULL;
    return &g_ents[n];
}

static int g_launch_from;   /* launches the hook started on a tag */
static fdecl g_soul = {"entityDef", "mods/" SALT "/ai/soul"};
static int g_family_fault, g_friendly, g_hostile;
static fdecl g_ally_faction = {"faction", "faction/ally"}, g_enemy_faction = {"faction", "faction/enemy"};
static int g_decl_changes, g_name_changes;
static int g_summon_registrations;
static int g_owner_team = 2;
static void *f_resolve(uint32_t id) { return by_id(id); }
static uint32_t f_spawn_id(void *ent) { return ent ? ((fent *)ent)->id : SH_SCRIPT_SPAWN_ID_NONE; }
static int f_slots(void) { return g_nents; }
static uint32_t f_slot_spawn_id(int n) { return n >= 0 && n < g_nents && g_ents[n].alive ? g_ents[n].id : SH_SCRIPT_SPAWN_ID_NONE; }
static int f_kind(void *ent) { return ent ? ((fent *)ent)->kind : SH_SCRIPT_KIND_GONE; }
static int f_origin(void *ent, float out[3]) { memcpy(out, ((fent *)ent)->pos, 12); return 1; }
static int f_bounds_center(void *ent, float out[3])
{
    f_origin(ent, out);
    out[2] += 45.0f;
    return 1;
}
static int f_axis(void *ent, float out[9]) { memcpy(out, ((fent *)ent)->ax, 36); return 1; }
static int f_place(void *ent, const float *o, const float *a)
{
    if (o) memcpy(((fent *)ent)->pos, o, 12);
    if (a) memcpy(((fent *)ent)->ax, a, 36);
    return 1;
}
static int f_def_name(void *ent, char *out, size_t cap) { strcpy_s(out, cap, ((fent *)ent)->def); return 1; }

static void ev_cat(const char *s)
{
    if (strlen(g_events) + strlen(s) + 1 < sizeof g_events) strcat_s(g_events, sizeof g_events, s);
}

static int f_event(void *ent, const char *name, const sh_script_earg *a, int n, sh_script_earg *ret, int post)
{
    fent *e = (fent *)ent;
    char line[512];
    int i;
    size_t off = (size_t)_snprintf_s(line, sizeof line, _TRUNCATE, "%s%s@%s(", post ? "post " : "", name, e->def);
    for (i = 0; i < n && off < sizeof line; i++) {
        const char *sep = i ? "," : "";
        switch (a[i].type) {
        case 'i': off += _snprintf_s(line + off, sizeof line - off, _TRUNCATE, "%s%d", sep, a[i].i); break;
        case 'f': off += _snprintf_s(line + off, sizeof line - off, _TRUNCATE, "%s%g", sep, a[i].f); break;
        case 'v': case 'a':
            off += _snprintf_s(line + off, sizeof line - off, _TRUNCATE, "%s%c%.0f %.0f %.0f", sep, a[i].type, a[i].v[0],
                               a[i].v[1], a[i].v[2]);
            break;
        case 's': case '1': case '2': off += _snprintf_s(line + off, sizeof line - off, _TRUNCATE, "%s'%s'", sep, a[i].s); break;
        case 'd': off += _snprintf_s(line + off, sizeof line - off, _TRUNCATE, "%sd:%s", sep, ((fdecl *)a[i].p)->name); break;
        case 'e': off += _snprintf_s(line + off, sizeof line - off, _TRUNCATE, "%se:%s", sep, ((fent *)a[i].p)->def); break;
        case '4': off += _snprintf_s(line + off, sizeof line - off, _TRUNCATE, "%sNULL", sep); break;
        default: off += _snprintf_s(line + off, sizeof line - off, _TRUNCATE, "%s?", sep); break;
        }
    }
    strcat_s(line, sizeof line, ");");
    ev_cat(line);
    if (ret) memset(ret, 0, sizeof *ret);
    if (!strcmp(name, "dropEntity")) {
        int count = g_family_fault == 2 ? 2 : 1;
        if (g_family_fault == 4) return 1;
        if (g_family_fault == 5) add_ent(SH_SCRIPT_KIND_AI, "ai/demon/imp", 0, 0, 0);
        while (count-- > 0) {
            const char *defs[] = {g_soul.name};
            fent *child = add_ent(SH_SCRIPT_KIND_AI, g_soul.name, 0, 0, 0);
            CHECK(a[0].p == &g_soul && a[1].type == 'E' && !a[1].p && a[3].i == -1 && a[4].i == 0);
            child->team = g_family_fault == 3 ? 1 : a[5].i;
            child->faction = (g_family_fault == 1 || g_family_fault == 9 || g_family_fault == 11) ? &g_hostile : &g_friendly;
            child->faction_decl = (g_family_fault == 9 || g_family_fault == 10 || g_family_fault == 12) ? &g_enemy_faction : &g_ally_faction;
            child->definition = g_family_fault == 5 ? NULL : &g_soul;
            if (g_family_fault == 6) continue; /* The spawn observer missed this child. */
            if (g_family_fault == 7) sh_script_handles_ref(child->id);
            else if (g_family_fault == 8) sh_script_handles_add_named(17, child->id, g_soul.name, NULL);
            else sh_script_hooks_record(child->id, defs, 1, NULL);
        }
        return 1;
    }
    if (!strcmp(name, "setOwner")) { e->owner = ((fent *)a[0].p)->id; return 1; }
    if (!strcmp(name, "swapFaction")) {
        CHECK(n == 1 && a[0].type == 'd' && a[0].p == &g_ally_faction);
        ++g_decl_changes;
        if (g_family_fault != 12) e->faction_decl = a[0].p;
        return 1;
    }
    if (!strcmp(name, "bindToJointFlags")) {
        CHECK(a[1].i == 3 && a[2].i == 1);
        e->master = ((fent *)a[0].p)->id;
        return 1;
    }
    if (!strcmp(name, "getBindMaster") && ret) { ret->type = 'e'; ret->i = e->master; return 1; }
    if (!strcmp(name, "unbind")) { e->master = 0; return 1; }
    if (!strcmp(name, "getLinearVelocity") && ret) { ret->type = 'v'; memcpy(ret->v, e->vel, 12); }
    else if (!strcmp(name, "setLinearVelocity")) memcpy(e->vel, a[0].v, 12);
    else if (!strcmp(name, "remove")) e->alive = 0;
    else if (!strcmp(name, "damage")) e->cur -= 10;
    else if (!strcmp(name, "getJointHandle") && ret) { ret->type = 'i'; ret->i = !strcmp(a[0].s, "muzzle") ? 3 : -1; }
    else if (!strcmp(name, "getJointPos") && ret) {
        ret->type = 'v';
        ret->v[0] = e->pos[0] + 10; ret->v[1] = e->pos[1]; ret->v[2] = e->pos[2] + 50;
    } else if (!strcmp(name, "getJointAngle") && ret) { ret->type = 'v'; ret->v[0] = 0; ret->v[1] = 90; ret->v[2] = 0; }
    else if (!strcmp(name, "ae_launchProjectileAtTarget")) {
        /* the engine spawns the projectile at the joint and its launch hook notes it */
        fent *t = by_name(a[3].s), *p;
        int mod = -1;
        sh_script_handle owner = sh_script_handles_find(e->id, &mod);
        p = add_ent(SH_SCRIPT_KIND_OTHER, "projectile/stock_rocket", e->pos[0] + 10, e->pos[1], e->pos[2] + 50);
        if (t) {
            float d[3] = { t->pos[0] - p->pos[0], t->pos[1] - p->pos[1], t->pos[2] - p->pos[2] };
            float l = (float)sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (l > 0) { p->vel[0] = d[0] / l * 600; p->vel[1] = d[1] / l * 600; p->vel[2] = d[2] / l * 600; }
        }
        {   /* as the launch hook does: a launch ai:fire asked to start on a tag starts there */
            float o[3], ax[9];
            float *direct = (float *)((char *)e + 0x23d68);
            float *global = (float *)((char *)e + 0x23d6c);
            float d = *direct, g = *global;
            *direct = 0.75f;
            *global = 2.0f;
            int source = sh_script_combat_launch_from(owner, e, p, &mod, o, ax);
            CHECK(source == SH_LAUNCH_OVERRIDE || source == SH_LAUNCH_JOINT);
            if (source == SH_LAUNCH_OVERRIDE) { memcpy(p->pos, o, 12); memcpy(p->ax, ax, 36); g_launch_from++; }
            CHECK(*(float *)((char *)p + SH_COMBAT_PROJ_SCALE) == (e->kind == SH_SCRIPT_KIND_PLAYER ? 1.0f : 1.5f));
            *direct = d;
            *global = g;
        }
        if (owner && mod >= 0) sh_script_combat_launch(p->id, owner, mod);
    }
    return 1;
}

static void *f_spawn(const char *def, const float o[3], float yaw, const char **why)
{
    fent *e;
    const char *names[1];
    *why = NULL;
    if (strstr(def, "missing")) { *why = "it is not an entityDef of this mod's build"; return NULL; }
    e = add_ent(SH_SCRIPT_KIND_OTHER, def, o[0], o[1], o[2]);
    yaw_axis(yaw, e->ax);
    names[0] = def;
    sh_script_hooks_record(e->id, names, 1, NULL);
    return e;
}

/* a wall at x = 100 (the wall entity), the world nowhere else */
static int f_trace(const float a[3], const float b[3], uint32_t ignore, sh_script_trace *t)
{
    memset(t, 0, sizeof *t);
    t->fraction = 1;
    memcpy(t->end, b, 12);
    t->hit_spawn_id = SH_SCRIPT_SPAWN_ID_NONE;
    if (a[0] < 100 && b[0] >= 100 && fabsf(a[1]) < 50 && ignore != g_ents[E_WALL].id) {
        float f = (100 - a[0]) / (b[0] - a[0]);
        t->fraction = f;
        t->end[0] = 100; t->end[1] = a[1] + (b[1] - a[1]) * f; t->end[2] = a[2] + (b[2] - a[2]) * f;
        t->normal[0] = -1;
        t->hit_spawn_id = g_ents[E_WALL].id;
    }
    return 1;
}

static int f_time(int *ms) { *ms = g_ms; return 1; }

/* md6Def tags: every demon's model has "laser_source_1", 20 inches ahead of
 * its origin and 80 up, pointing straight up (its own axis, unlike the
 * parent joint's); "muzzle" is a joint, not a tag. */
static int f_tag(void *ent, const char *name, float pos[3], float axis[9])
{
    fent *e = (fent *)ent;
    static const float up[9] = { 0, 0, 1, 0, 1, 0, -1, 0, 0 };
    if (e->kind != SH_SCRIPT_KIND_AI || strcmp(name, "laser_source_1")) return 0;
    pos[0] = e->pos[0] + 20; pos[1] = e->pos[1]; pos[2] = e->pos[2] + 80;
    if (axis) memcpy(axis, up, sizeof up);
    return 1;
}

/* a render parm decl by its name (the recolour regions) */
static fdecl g_parms[8];
static void *f_decl(const char *type, const char *name)
{
    int i;
    if (!strcmp(type, "entityDef") && !strcmp(name, g_soul.name)) return &g_soul;
    if (strcmp(type, "renderParm")) return NULL;
    for (i = 0; i < 8; i++) {
        if (!g_parms[i].name[0]) { strcpy_s(g_parms[i].type, sizeof g_parms[i].type, type); strcpy_s(g_parms[i].name, sizeof g_parms[i].name, name); }
        if (!strcmp(g_parms[i].name, name)) return &g_parms[i];
    }
    return NULL;
}
static int f_slot_capacity(void) { return ENTS; }
static int f_snapshot(uint32_t *out, int capacity)
{
    int i;
    for (i = 0; i < capacity; ++i) out[i] = f_slot_spawn_id(i);
    return 1;
}
static int f_affiliation(void *ent, sh_script_affiliation *out)
{
    fent *e = (fent *)ent;
    out->team = e->definition ? e->team : g_owner_team;
    out->graph_name = e->faction ? e->faction : &g_friendly;
    out->faction_decl = e->faction_decl ? e->faction_decl : &g_ally_faction;
    return 1;
}
static int f_set_faction_name(void *ent, const void *name)
{
    CHECK(name == &g_friendly);
    ++g_name_changes;
    if (g_family_fault != 1) ((fent *)ent)->faction = name;
    return 1;
}
static void *f_entity_def(void *ent) { return (void *)((fent *)ent)->definition; }
static sh_script_handle f_record_spawn(void *ent, uint32_t id, int *full)
{
    const char *names[] = {((fent *)ent)->def, "mods/" SALT "/ai/soul_base"};
    CHECK(ent == by_id(id));
    ++g_summon_registrations;
    return sh_script_record_actor(ent, id, names, 2, NULL, full);
}
static const sh_script_engine k_engine = {
    f_resolve, f_spawn_id, f_slots, f_slot_spawn_id, f_kind, f_origin, f_axis, f_place, f_def_name, f_event,
    NULL, NULL, NULL, NULL, f_spawn, f_trace, f_time, NULL, NULL, f_tag, NULL, NULL, NULL, f_decl, NULL, f_bounds_center
};

/* the combat engine */
static void *c_decl(const char *type, const char *name)
{
    int i;
    for (i = 0; i < (int)(sizeof g_decls / sizeof g_decls[0]); i++)
        if (!strcmp(g_decls[i].type, type) && !strcmp(g_decls[i].name, name)) return &g_decls[i];
    return NULL;
}
static int c_radius(const float p[3], void *decl, void *inflictor, void *attacker)
{
    char line[256];
    _snprintf_s(line, sizeof line, _TRUNCATE, "radius(%.0f %.0f %.0f,%s,%s,%s);", p[0], p[1], p[2], ((fdecl *)decl)->name,
                ((fent *)inflictor)->def, ((fent *)attacker)->def);
    ev_cat(line);
    return 1;
}
static int c_explode(void *p)
{
    char line[160];
    _snprintf_s(line, sizeof line, _TRUNCATE, "explode(%s);", ((fent *)p)->def);
    ev_cat(line);
    ((fent *)p)->alive = 0;
    return 1;
}
static int c_pain(void *ai) { return ((fent *)ai)->pain; }
static int c_name(void *ent, char *out, size_t cap)
{
    _snprintf_s(out, cap, _TRUNCATE, "ent%d", (int)((fent *)ent - g_ents));
    return 1;
}
static int c_fx(const char *name)
{
    if (!strcmp(name, "FX_CINEMATIC_8")) return 222;
    if (!strcmp(name, "FX_NONE")) return 0;
    return -1;
}
static void *c_world(void) { return g_world_ent; }

static int c_start_fx(void *ent, int cond)
{
    char line[256];
    _snprintf_s(line, sizeof line, _TRUNCATE, "entity StartFX@%s(%d);", ((fent *)ent)->def, cond);
    ev_cat(line);
    return 1;
}
static int c_stop_fx(void *ent, int cond)
{
    char line[256];
    _snprintf_s(line, sizeof line, _TRUNCATE, "entity StopFX@%s(%d);", ((fent *)ent)->def, cond);
    ev_cat(line);
    return 1;
}

static int g_hard_hook = 1, g_hard_asked;
static int c_fx_hard_stops(void) { g_hard_asked++; return g_hard_hook; }

static int c_is_projectile(void *ent) { return ent && !strncmp(((fent *)ent)->def, "projectile/", 11); }
static float *c_twitch_weight(void *ent) { return &((fent *)ent)->twitch; }

static int c_draw_ribbon(void *ent, int ms, const float (*pts)[3], size_t n, const float rgba[4])
{
    CHECK(ent == &g_ents[E_AI] && ms == g_ms && n == 3);
    CHECK(pts[1][1] == 5 && pts[2][2] == 9 && rgba[3] == .5f);
    return 1;
}

static int strip_view_queries;
static int c_strip_view(const float *pivot,float *position)
{
    CHECK(pivot[0]==10 && pivot[1]==20 && pivot[2]==30);
    memcpy(position,pivot,3*sizeof(float)); position[0]+=100;
    ++strip_view_queries;
    return 1;
}

static int c_draw_strip(void *ent, int ms, const sh_ribbon_knot *p, size_t n, const float v[2])
{
    CHECK(ent && ms >= 0 && n == 2 && p[0].left[1] == 2 && p[1].right[2] == 8);
    CHECK(p[0].left[0]==(strip_view_queries ? 5 : 1) && p[1].right[0]==(strip_view_queries ? 10 : 6));
    CHECK(p[0].u == .25f && p[1].u == .5f && p[0].rgba[0] == 1 && p[1].rgba[3] == .75f);
    CHECK(v[0] == .3f && v[1] == .4f);
    return 1;
}

static const sh_script_combat_engine k_combat = { c_decl, c_radius, c_explode, c_pain, c_name, c_fx, c_world,
                                                 c_start_fx, c_stop_fx, NULL, c_fx_hard_stops, c_is_projectile, c_draw_ribbon,
                                                 c_twitch_weight, c_draw_strip, c_strip_view };

static void *h_resolve(uint32_t id) { return by_id(id); }

/* ------------------------------------------------------------ harness */

static int t_ent(lua_State *L)
{
    int n = (int)luaL_checkinteger(L, 1);
    sh_script_handle h;
    if (n < 0 || n >= g_nents) return 0;
    h = sh_script_handles_find(g_ents[n].id, NULL);
    if (!h) h = sh_script_handles_ref(g_ents[n].id);
    sh_script_push_entity(L, h);
    return 1;
}

/* add_projectile(x, y, z, vx, vy, vz) -> the entity number of a projectile the game launched (no mod's) */
static int t_add_projectile(lua_State *L)
{
    fent *p = add_ent(SH_SCRIPT_KIND_OTHER, "projectile/stock_plasma", (float)luaL_checknumber(L, 1),
                      (float)luaL_checknumber(L, 2), (float)luaL_checknumber(L, 3));
    p->vel[0] = (float)luaL_checknumber(L, 4); p->vel[1] = (float)luaL_checknumber(L, 5); p->vel[2] = (float)luaL_checknumber(L, 6);
    lua_pushinteger(L, g_nents - 1);
    return 1;
}

/* put(e, x, y, z, vx, vy, vz): place an entity and give it a velocity */
static int t_put(lua_State *L)
{
    fent *e = (fent *)sh_script_api_entity(L, 1, "put", NULL);
    if (!e) return 0;
    e->pos[0] = (float)luaL_checknumber(L, 2); e->pos[1] = (float)luaL_checknumber(L, 3); e->pos[2] = (float)luaL_checknumber(L, 4);
    e->vel[0] = (float)luaL_checknumber(L, 5); e->vel[1] = (float)luaL_checknumber(L, 6); e->vel[2] = (float)luaL_checknumber(L, 7);
    return 0;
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

static void world(void)
{
    static fent world_ent;
    g_nents = 0;
    g_events[0] = 0;
    g_ms = 5000;
    memset(&world_ent, 0, sizeof world_ent);
    world_ent.id = SH_SCRIPT_SPAWN_ID_WORLD;
    world_ent.alive = 1;
    strcpy_s(world_ent.def, sizeof world_ent.def, "world");
    g_world_ent = &world_ent;
    add_ent(SH_SCRIPT_KIND_AI, "mods/" SALT "/ai/brute", 0, 0, 0);
    add_ent(SH_SCRIPT_KIND_AI, "ai/demon/imp", 300, 0, 0);
    add_ent(SH_SCRIPT_KIND_PLAYER, "player/sp", 0, 200, 0);
    add_ent(SH_SCRIPT_KIND_OTHER, "mods/" SALT "/props/crate", 30, 40, 0);
    add_ent(SH_SCRIPT_KIND_OTHER, "decor/wall", 100, 0, 0);
}

static void run(const char *body)
{
    sh_script_mod_desc d;
    const char *names[1];
    int i;
    sh_script_map_end();
    sh_script_combat_reset();
    world();
    strcpy_s(g_text, sizeof g_text, body);
    d.salt = SALT;
    d.name = "Combat Test";
    sh_script_map_start(&d, 1, &g_src, 3, 5.0);
    for (i = 0; i < g_nents; i++) {
        names[0] = g_ents[i].def;
        sh_script_hooks_record(g_ents[i].id, names, 1, NULL);
    }
    sh_script_api_frame();
    sh_script_tick(5.0, 0.016);
}

static void frame(void)
{
    g_ms += 16;
    sh_script_api_frame();
    sh_script_tick(g_ms / 1000.0, 0.016);
}

static int has(const char *hay, const char *needle)
{
    int ok = strstr(hay, needle) != NULL;
    if (!ok) printf("  missing: %s\n  in: %s\n", needle, hay);
    return ok;
}

static void refused(const char *body, const char *line, const char *words)
{
    char want[256];
    run(body);
    CHECK(sh_script_status(SALT) == SH_SCRIPT_STOPPED);
    _snprintf_s(want, sizeof want, _TRUNCATE, "Script stopped: Combat Test, scripts\\main.lua line %s: ", line);
    CHECK(has(stop_now(), want));
    CHECK(has(g_stop, words));
}

static sh_script_handle handle_of(int n)
{
    return sh_script_handles_find(g_ents[n].id, NULL);
}

/* ------------------------------------------------------------ the tests */

static void test_damage(void)
{
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  print('d1', ent(1):damage('damage/rock', self))\n"
        "  print('d2', ent(2):damage('damage/beam'))\n"
        "  print('d3', ent(1):damage('mods/" SALT "/damage/rock', self, {x = 300, y = -100, z = 0}))\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "d1\ttrue"));
    CHECK(has(g_log, "d2\ttrue"));
    CHECK(has(g_log, "d3\ttrue"));
    /* from the attacker at the origin toward the imp at x = 300: yaw 0 */
    CHECK(has(g_events, "damage@ai/demon/imp(d:mods/" SALT "/damage/rock,a0 0 0,0,1,e:mods/" SALT "/ai/brute,0);"));
    /* no attacker: the world, straight down */
    CHECK(has(g_events, "damage@player/sp(d:mods/" SALT "/damage/beam,a90 0 0,0,1,e:world,0);"));
    /* from (300, -100) up the y axis: yaw 90 */
    CHECK(has(g_events, "damage@ai/demon/imp(d:mods/" SALT "/damage/rock,a0 90 0,0,1,e:mods/" SALT "/ai/brute,0);"));
}

static void test_draw_ribbon(void)
{
    run("api = 1\non.spawn('ai/brute',function(e) local p,x,y,z=e:tag_frame('laser_source_1');"
        "print('axes',p~=nil,x.z,y.y,z.x,e:tag_frame('missing')) end)");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING && has(log_now(), "axes\ttrue"));
    run("api = 1\non.spawn('ai/brute',function(e) print('strip',e:draw_ribbon_strip("
        "{{{1,2,3},{4,5,6},.25},{{2,3,4},{6,7,8},.5,{1,1,1,.75}}},{.3,.4})) end)");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING && has(log_now(), "strip\ttrue"));
    run("api = 1\non.spawn('ai/brute',function(e) print('strip',e:draw_ribbon_strip("
        "{{{1,2,3},{4,5,6},.25},{{2,3,4},{6,7,8},.5,{1,1,1,.75}}},{.3,.4},{view_offset={origin={10,20,30},distance=-4}})) end)");
    CHECK(strip_view_queries==1 && has(log_now(), "strip\ttrue"));
    strip_view_queries=0;
    refused("api = 1\non.spawn('ai/brute', function(e) e:draw_ribbon_strip({},{0,1}) end)", "2", "2 and 128");
    run("api = 1\non.spawn('ai/brute', function(e) print('drawn', e:draw_ribbon({{1,2,3},{x=4,y=5,z=6},{7,8,9}},{1,1,1,.5})) end)");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING && has(log_now(), "drawn\ttrue"));
    refused("api = 1\non.spawn('ai/brute', function(e) e:draw_ribbon({{0,0,0}}) end)", "2", "2 and 128");
    refused("api = 1\non.spawn('ai/brute', function(e) e:draw_ribbon({{0,0,0},{1,1,1}},{1,2,3,4}) end)", "2", "four colour channels");
}

/* The game's own Damage of an actor (script_api_combat.h actor_damage): the fake takes players and demons and logs
 * the inflictor and the attacker; anything else is no actor it can damage. */
static int c_actor_damage(void *victim, void *decl, void *inflictor, void *attacker, const float dir[3])
{
    char line[256];
    fent *v = (fent *)victim;
    (void)dir;
    if (v->kind != SH_SCRIPT_KIND_AI && v->kind != SH_SCRIPT_KIND_PLAYER) return 0;
    _snprintf_s(line, sizeof line, _TRUNCATE, "Damage@%s(d:%s,i:%s,a:%s);", v->def, ((fdecl *)decl)->name,
                ((fent *)inflictor)->def, ((fent *)attacker)->def);
    ev_cat(line);
    v->cur -= 10;
    return 1;
}

static void test_actor_damage(void)
{
    sh_script_combat_engine with = k_combat;
    with.actor_damage = c_actor_damage;
    sh_script_combat_set_engine(&with);
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  print('a1', ent(1):damage('damage/rock', self))\n"
        "  print('a2', ent(2):damage('damage/beam', self))\n"
        "  print('a3', ent(2):damage('damage/beam'))\n"
        "  print('a4', ent(3):damage('damage/rock', self))\n"
        "  local h = render.hitscan(self, {x = 0, y = 0, z = 10}, {x = 1, y = 0, z = 0}, 'damage/beam')\n"
        "  print('a5', h.entity:definition())\n"
        "end)\n");
    CHECK(has(log_now(), "a1\ttrue") && has(g_log, "a2\ttrue") && has(g_log, "a3\ttrue") && has(g_log, "a4\ttrue"));
    /* a demon and a player with an attacker: their own Damage, the attacker as inflictor and attacker */
    CHECK(has(g_events, "Damage@ai/demon/imp(d:mods/" SALT "/damage/rock,i:mods/" SALT "/ai/brute,a:mods/" SALT
              "/ai/brute);"));
    CHECK(has(g_events, "Damage@player/sp(d:mods/" SALT "/damage/beam,i:mods/" SALT "/ai/brute,a:mods/" SALT
              "/ai/brute);"));
    CHECK(strstr(g_events, "damage@ai/demon/imp(") == NULL);
    /* no attacker: the world's damage, by the event; not an actor: its own damage event */
    CHECK(has(g_events, "damage@player/sp(d:mods/" SALT "/damage/beam,a90 0 0,0,1,e:world,0);"));
    CHECK(has(g_events, "damage@mods/" SALT "/props/crate("));
    /* a hitscan with an attacker that hits the wall, no actor: the wall's own damage event */
    CHECK(has(g_log, "a5\tdecor/wall") && strstr(g_events, "Damage@decor/wall") == NULL &&
          has(g_events, "damage@decor/wall(d:mods/" SALT "/damage/beam,"));
    sh_script_combat_set_engine(&k_combat);
}

/* damage() answers whether the hit landed: a demon whose health reads answers true only when its health fell. The
 * fake actor Damage stops a hit on a demon at 60 health (as the game's team rule or an invulnerable demon would). */
static int f_ai_health(void *ai, float *cur, float *max)
{
    fent *e = (fent *)ai;
    if (e->kind != SH_SCRIPT_KIND_AI) return 0;
    *cur = e->cur;
    *max = 100;
    return 1;
}

static int c_actor_damage_stops_at_60(void *victim, void *decl, void *inflictor, void *attacker, const float dir[3])
{
    fent *v = (fent *)victim;
    (void)decl; (void)inflictor; (void)attacker; (void)dir;
    if (v->kind != SH_SCRIPT_KIND_AI && v->kind != SH_SCRIPT_KIND_PLAYER) return 0;
    if (v->cur > 60) v->cur -= 25;
    return 1;
}

static void test_damage_landed(void)
{
    sh_script_engine eng = k_engine;
    sh_script_combat_engine with = k_combat;
    eng.ai_health = f_ai_health;
    with.actor_damage = c_actor_damage_stops_at_60;
    sh_script_api_set_engine(&eng);
    sh_script_combat_set_engine(&with);
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  local imp = ent(1)\n"
        "  print('l1', imp:damage('damage/rock', self), imp:health())\n"
        "  print('l2', imp:damage('damage/rock', self), imp:health())\n"
        "  print('l3', imp:damage('damage/rock', self), imp:health())\n"
        "  print('l4', imp:damage('damage/rock'), imp:health())\n"
        "  print('l5', ent(3):damage('damage/rock', self))\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    /* 100 -> 75 -> 50: landed twice; at 50 the hit is stopped and lands nothing */
    CHECK(has(log_now(), "l1\ttrue\t75"));
    CHECK(has(g_log, "l2\ttrue\t50"));
    CHECK(has(g_log, "l3\tfalse\t50"));
    /* no attacker: the damage event (the fake's takes 10) */
    CHECK(has(g_log, "l4\ttrue\t40"));
    /* a crate has no health: whether the engine ran its damage event */
    CHECK(has(g_log, "l5\ttrue"));
    sh_script_combat_set_engine(&k_combat);
    sh_script_api_set_engine(&k_engine);
}

static void test_hitscan_radius(void)
{
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  local h = render.hitscan(self, {x = 0, y = 0, z = 10}, {x = 1, y = 0, z = 0}, 'damage/beam')\n"
        "  print('hit', h.position.x, h.normal.x, h.entity:definition())\n"
        "  print('miss', render.hitscan(nil, {x = 0, y = 0, z = 10}, {x = 0, y = 1, z = 0}, 'damage/beam'))\n"
        "  print('short', render.hitscan(nil, {x = 0, y = 0, z = 10}, {x = 1, y = 0, z = 0}, 'damage/beam', {range=50}))\n"
        "  print('radius', weapon.radius_damage({x = 5, y = 6, z = 7}, 'damage/rock', self))\n"
        "  print('world', weapon.radius_damage(self, 'damage/rock'))\n"
        "  local fx = weapon.explode({x = 1, y = 2, z = 3}, 'damage/rock', 'fx/blast', self)\n"
        "  print('explode', fx:definition(), fx:position().x)\n"
        "  print('bare', weapon.explode({x = 1, y = 2, z = 3}, 'damage/rock'))\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "hit\t100.0\t-1.0\tdecor/wall"));
    CHECK(has(g_log, "miss\tnil"));
    CHECK(has(g_log, "short\tnil"));
    CHECK(has(g_events, "damage@decor/wall(d:mods/" SALT "/damage/beam,a0 0 0,0,1,e:mods/" SALT "/ai/brute,0);"));
    CHECK(has(g_events, "radius(5 6 7,mods/" SALT "/damage/rock,mods/" SALT "/ai/brute,mods/" SALT "/ai/brute);"));
    CHECK(has(g_events, "radius(0 0 0,mods/" SALT "/damage/rock,world,world);"));
    CHECK(has(g_log, "radius\ttrue"));
    CHECK(has(g_log, "explode\tfx/blast\t1.0"));
    CHECK(has(g_log, "bare\tnil"));
}

static void test_effects(void)
{
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  print('fx', render.play_effect(self, 'FX_CINEMATIC_8'), render.stop_effect(self, 'FX_CINEMATIC_8'))\n"
        "  local e = render.play_effect('fx/beam_impact', {x = 10, y = 0, z = 0}, {x = 0, y = 1, z = 0})\n"
        "  print('placed', e:definition(), e:position().x, math.floor(e:yaw() + 0.5))\n"
        "  print('moved', render.move_effect(e, {x = 20, y = 0, z = 0}, {x = -1, y = 0, z = 0}), e:position().x, math.floor(e:yaw() + 0.5))\n"
        "  print('effect', render.play_effect(e, 'FX_CINEMATIC_8'), render.stop_effect(e, 'FX_NONE'))\n"
        "  print('stopped', render.stop_effect(e))\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "fx\ttrue\ttrue"));
    CHECK(has(g_events, "ae_startFX_Networked@mods/" SALT "/ai/brute(NULL,222);"));
    CHECK(has(g_events, "ae_stopFX_Networked@mods/" SALT "/ai/brute(NULL,222);"));
    CHECK(has(g_log, "placed\tfx/beam_impact\t10.0\t90"));
    CHECK(has(g_log, "moved\ttrue\t20.0\t180"));
    /* an effect entity answers no animation event: its conditions go to the engine's entity StartFX / StopFX */
    CHECK(has(g_log, "effect\ttrue\ttrue"));
    CHECK(has(g_events, "entity StartFX@mods/" SALT "/fx/beam_impact(222);"));
    CHECK(has(g_events, "entity StopFX@mods/" SALT "/fx/beam_impact(0);"));
    CHECK(!strstr(g_events, "ae_startFX_Networked@mods/" SALT "/fx/beam_impact"));
    CHECK(!strstr(g_events, "entity StartFX@mods/" SALT "/ai/brute"));
    CHECK(has(g_log, "stopped\ttrue"));
    CHECK(has(g_events, "post remove@mods/" SALT "/fx/beam_impact();"));
}

/* The Graphics SDK's calls: an SDK effect played at a point and on an entity's joint with a colour, an environment set
 * and cleared, an entity recoloured (sh_script_sdk_runtime faked: the server's answers). */
static char *fake_effect(const char *fx)
{
    size_t n = strlen(fx);
    char *r;
    if (n < 6 || strcmp(fx + n - 6, "/blast")) return NULL;
    r = (char *)malloc(n + 32);
    if (r) sprintf_s(r, n + 32, "snapmapplus/effect/%s", fx);
    return r;
}
static char *fake_env(const char *env)
{
    size_t n = strlen(env);
    if (n < 5 || strcmp(env + n - 5, "/hell")) return NULL;
    return _strdup("snapmapplus/effect/snapmapplus/sdk/0123456789abcdef");
}
static int g_sdk_logs;
static void fake_log(const char *line) { (void)line; g_sdk_logs++; }

static int active_areas, released_areas;
static int fake_add_area(const char *name, sh_script_env_area *a)
{
    if (!strstr(name, "/hell")) return -1;
    if (active_areas >= 2) return 0;
    CHECK(a->bounds[0] == 1 && a->bounds[3] == 6 && a->bounds[1] == 2 && a->bounds[4] == 5);
    a->decl = a;
    active_areas++;
    return 1;
}
static int fake_remove_area(sh_script_env_area *a)
{
    CHECK(a->decl == a && active_areas > 0);
    active_areas--;
    released_areas++;
    return 1;
}

static void test_sdk_calls(void)
{
    sh_script_sdk_runtime rt = { fake_effect, fake_env, fake_log, fake_add_area, fake_remove_area };
    sh_script_set_sdk_runtime(&rt);
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  local a = render.play_effect('blast', {x = 1, y = 2, z = 3})\n"
        "  print('at', a:definition(), a:position().x)\n"
        "  local b = render.play_effect('blast', self, 'head', { colour = {1, 0.5, 0} })\n"
        "  print('on', b:definition())\n"
        "  local c = render.play_effect('blast', self)\n"
        "  print('old', render.play_effect('fx/beam_impact', {x = 0, y = 0, z = 0}):definition())\n"
        "  print('env', render.set_environment('hell'), render.clear_environment())\n"
        "  print('recolour', self:recolour{ primary = {1, 0, 0}, pattern = { {0, 0, 1}, {1, 1, 1} }, seconds = 2 })\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    log_now();
    CHECK(has(g_log, "at\tsnapmapplus/effect/mods/" SALT "/blast\t1.0"));
    CHECK(has(g_log, "on\tsnapmapplus/effect/mods/" SALT "/blast"));
    CHECK(has(g_events, "bindToJoint@snapmapplus/effect/mods/" SALT "/blast(e:mods/" SALT "/ai/brute,'','head',0);"));
    CHECK(has(g_events, "setColor@snapmapplus/effect/mods/" SALT "/blast(1,0.5,0);"));
    CHECK(has(g_events, "bind@snapmapplus/effect/mods/" SALT "/blast(e:mods/" SALT "/ai/brute);"));
    /* a name that is not an SDK effect plays the mod's effect entity */
    CHECK(has(g_log, "old\tfx/beam_impact"));
    CHECK(has(g_log, "env\ttrue\ttrue"));
    CHECK(has(g_events, "post remove@snapmapplus/effect/snapmapplus/sdk/0123456789abcdef();"));
    CHECK(has(g_log, "recolour\ttrue"));
    CHECK(has(g_events, "lerpRenderParmFrom@mods/" SALT "/ai/brute(d:customprimaryalbedo,v1 0 0,1,v1 0 0,1,2000);"));
    CHECK(has(g_events, "lerpRenderParmFrom@mods/" SALT "/ai/brute(d:custompatternalbedo1,v1 1 1,1,v1 1 1,1,2000);"));
    refused("api = 1\non.spawn('ai/brute', function(self) render.set_environment('nowhere') end)\n", "2",
            "knows no environment \"nowhere\" of this mod; write one as environments/nowhere.decl");
    refused("api = 1\non.spawn('ai/brute', function(self) self:recolour{ primry = {1, 0, 0} } end)\n", "2",
            "knows no region \"primry\"; write primary");
    run("api=1\non.map_start(function()\n"
        "local lo, hi={x=6,y=2,z=0},{x=1,y=5,z=1}\n"
        "local a=assert(render.environment_area('hell',lo,hi)); hi.z=2; assert(render.environment_area('hell',lo,hi))\n"
        "hi.z=3; assert(render.environment_area('hell',lo,hi)==nil); assert(a:remove()); assert(a:remove())\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING && active_areas == 1 && released_areas == 1);
    sh_script_map_end();
    CHECK(active_areas == 0 && released_areas == 2);
    refused("api=1\non.map_start(function() render.environment_area('hell',{x=0,y=1,z=0},{x=1,y=1,z=1}) end)\n",
            "2", "two corners enclosing a box");
    sh_script_set_sdk_runtime(NULL);
    CHECK(g_sdk_logs == 0);
}

/* The hard stop rule: which stops end an action at once, which sound requests are held, which decls are named,
 * and the call. */
static void test_fx_model_birth(void)
{
    unsigned char manager[0xc0] = {0}, decl[0x98] = {0}, clock[0x20] = {0};
    unsigned char items[SH_FX_ITEM_SIZE * 2] = {0}, actions[SH_FX_ACTION_SIZE * 2] = {0};
    void *model = actions;
    float first, second;
    uint32_t seen = 0, i;
    *(void **)(manager + SH_FX_MGR_DECL) = decl;
    *(void **)(manager + SH_FX_MGR_ACTIONS) = actions;
    *(void **)(decl + SH_FX_DECL_ITEMS) = items;
    *(int *)(decl + SH_FX_DECL_COUNT) = 2;
    *(const char **)(decl + SH_COMBAT_DECL_NAME) = "mods/test/actor";
    *(const char **)(clock + SH_COMBAT_DECL_NAME) = "gpuparticletexanimparms0";
    *(int *)(items + SH_FX_ITEM_SIZE + SH_FX_ITEM_TYPE) = SH_FX_TYPE_MODEL;
    *(void **)(items + SH_FX_ITEM_SIZE + SH_FX_ITEM_CUSTOM_PARM) = clock;
    *(void **)(items + SH_FX_ITEM_SIZE + SH_FX_ITEM_CUSTOM_TABLE2) = clock;
    *(void **)(actions + SH_FX_ACTION_SIZE + SH_FX_ACTION_MODEL) = model;
    *(uint32_t *)(manager + SH_FX_MGR_RANDOM) = 17;
    CHECK(sh_fx_model_birth(manager, 1, 17) == NULL); /* ignored request */
    CHECK(sh_fx_model_birth(manager, 0, 10) == NULL && sh_fx_model_birth(manager, 2, 10) == NULL);
    CHECK(sh_fx_model_birth(manager, 1, 10) == model);
    first = sh_fx_model_seed(17, 100);
    second = sh_fx_model_seed(17, 101); /* same tick or recycled model */
    CHECK(first >= 0 && first < 1 && second >= 0 && second < 1 && first != second);
    for (i = 0; i < 1024; ++i) seen |= 1u << (unsigned)(sh_fx_model_seed(17, i) * 32.f);
    CHECK(seen == 0xffffffffu);
    *(const char **)(decl + SH_COMBAT_DECL_NAME) = "effects/stock";
    CHECK(sh_fx_model_birth(manager, 1, 10) == NULL);
    *(const char **)(decl + SH_COMBAT_DECL_NAME) = "mods/test/actor";
    *(void **)(items + SH_FX_ITEM_SIZE + SH_FX_ITEM_CUSTOM_TABLE2) = NULL;
    CHECK(sh_fx_model_birth(manager, 1, 10) == NULL); /* authored fixed start */
}

static void test_fx_hard_stops(void)
{
    int type;
    /* a model, a render parm item, the two blurs and a screen overlay end at the stop, waiting or running */
    CHECK(sh_fx_hard_ends(SH_FX_TYPE_MODEL, 0, 0) == 1 && sh_fx_hard_ends(SH_FX_TYPE_MODEL, 0, 1) == 1);
    CHECK(sh_fx_hard_ends(SH_FX_TYPE_RENDERPARM, 0, 0) == 1);
    CHECK(sh_fx_hard_ends(SH_FX_TYPE_BLUR_RADIAL, 0, 0) == 1 && sh_fx_hard_ends(SH_FX_TYPE_BLUR_GAUSSIAN, 0, 0) == 1);
    CHECK(sh_fx_hard_ends(SH_FX_TYPE_SCREEN_OVERLAY, 0, 0) == 1);
    /* a particle fades as the game fades it, unless it is a screen particle or still waits out its delay */
    CHECK(sh_fx_hard_ends(SH_FX_TYPE_PARTICLE, 0, 0) == 0);
    CHECK(sh_fx_hard_ends(SH_FX_TYPE_PARTICLE, 1, 0) == 1);
    CHECK(sh_fx_hard_ends(SH_FX_TYPE_PARTICLE, 0, 1) == 1);
    /* a light fades; one that waits is never started */
    CHECK(sh_fx_hard_ends(SH_FX_TYPE_LIGHT, 0, 0) == 0 && sh_fx_hard_ends(SH_FX_TYPE_LIGHT, 0, 1) == 1);
    /* every other kind keeps the game's stop: decals, sounds, shakes, ribbons ... */
    for (type = 0; type <= 24; type++) {
        if (type == SH_FX_TYPE_LIGHT || type == SH_FX_TYPE_PARTICLE || type == SH_FX_TYPE_MODEL
            || type == SH_FX_TYPE_RENDERPARM || type == SH_FX_TYPE_BLUR_RADIAL || type == SH_FX_TYPE_BLUR_GAUSSIAN
            || type == SH_FX_TYPE_SCREEN_OVERLAY) continue;
        CHECK(sh_fx_hard_ends(type, 0, 0) == 0 && sh_fx_hard_ends(type, 1, 1) == 0);
    }

    /* a sound item's request: held while its action is requested and started, unless the item allows a restart
     * before its end; inside its delay (requested, not started) and on a cleared action the game re-arms it */
    {
        static const struct { unsigned flags; int restart, held; } rows[] = {
            { 0x00, 0, 0 },                                                       /* cleared */
            { SH_FX_ACTION_REQUESTED, 0, 0 },                                     /* inside its delay */
            { SH_FX_ACTION_REQUESTED | 0x08u, 0, 0 },                             /* due to start */
            { SH_FX_ACTION_STARTED, 0, 0 },                                       /* started, not requested */
            { SH_FX_ACTION_REQUESTED | SH_FX_ACTION_STARTED, 0, 1 },              /* playing */
            { SH_FX_ACTION_REQUESTED | SH_FX_ACTION_STARTED | 0x08u, 0, 1 },
            { SH_FX_ACTION_REQUESTED | SH_FX_ACTION_STARTED | SH_FX_ACTION_FADING, 0, 1 },
            { SH_FX_ACTION_REQUESTED | SH_FX_ACTION_STARTED | 0x01u, 0, 1 },      /* hidden */
            { SH_FX_ACTION_REQUESTED | SH_FX_ACTION_STARTED, 1, 0 },              /* restart allowed */
            { SH_FX_ACTION_REQUESTED | SH_FX_ACTION_STARTED | SH_FX_ACTION_FADING, 1, 0 },
            { 0xFFFFFFFFu, 0, 1 }, { 0xFFFFFFFFu, 1, 0 },
        };
        size_t k;
        for (k = 0; k < sizeof rows / sizeof rows[0]; k++)
            CHECK(sh_fx_sound_held(SH_FX_TYPE_SOUND, rows[k].flags, rows[k].restart) == rows[k].held);
        /* every other kind keeps the game's request, whatever its state */
        for (type = 0; type <= 24; type++) {
            if (type == SH_FX_TYPE_SOUND) continue;
            CHECK(!sh_fx_sound_held(type, SH_FX_ACTION_REQUESTED | SH_FX_ACTION_STARTED, 0));
            CHECK(!sh_fx_sound_held(type, 0xFFFFFFFFu, 0));
        }
        CHECK(!sh_fx_sound_held(-1, 0xFFFFFFFFu, 0));
    }

    /* names: whole, or a prefix that ends in a slash; the game's own decls are never named */
    sh_fx_hard_reset();
    CHECK(sh_fx_hard_count() == 0 && !sh_fx_hard_is("mods/" SALT "/character/brute"));
    CHECK(!sh_fx_hard_add(NULL) && !sh_fx_hard_add(""));
    CHECK(sh_fx_hard_add("mods/" SALT "/character/brute") && sh_fx_hard_add("mods/" SALT "/character/brute"));
    CHECK(sh_fx_hard_count() == 1);
    CHECK(sh_fx_hard_is("mods/" SALT "/character/brute") && sh_fx_hard_is("MODS/" SALT "/Character/Brute"));
    CHECK(!sh_fx_hard_is("mods/" SALT "/character/brute2") && !sh_fx_hard_is("mods/" SALT "/character"));
    CHECK(!sh_fx_hard_is("character/hellknight") && !sh_fx_hard_is(NULL) && !sh_fx_hard_is(""));
    CHECK(sh_fx_hard_add("mods/othersalt/"));
    CHECK(sh_fx_hard_is("mods/othersalt/weapon/rocket") && !sh_fx_hard_is("mods/othersal/weapon/rocket"));
    sh_fx_hard_reset();
    CHECK(sh_fx_hard_count() == 0 && !sh_fx_hard_is("mods/othersalt/weapon/rocket"));

    /* the call: one decl of the mod, then every decl of the mod; it asks the engine for the hook each time */
    g_hard_asked = 0;
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  print('one', render.end_effects_at_once('character/brute'))\n"
        "  print('all', render.end_effects_at_once())\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "one\ttrue"));
    CHECK(has(g_log, "all\ttrue"));
    CHECK(g_hard_asked == 2 && sh_fx_hard_count() == 2);
    CHECK(sh_fx_hard_is("mods/" SALT "/character/brute") && sh_fx_hard_is("mods/" SALT "/weapon/anything"));
    CHECK(!sh_fx_hard_is("mods/othersalt/weapon/rocket") && !sh_fx_hard_is("character/hellknight"));

    /* without the hook nothing is named and the call says so */
    sh_fx_hard_reset();
    g_hard_hook = 0;
    run("api = 1\non.spawn('ai/brute', function(self)\n  print('off', render.end_effects_at_once())\nend)\n");
    CHECK(has(log_now(), "off\tfalse"));
    CHECK(sh_fx_hard_count() == 0);
    g_hard_hook = 1;
    sh_fx_hard_reset();
}

static void test_tag_pain_sight(void)
{
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  local o, f = self:tag('muzzle')\n"
        "  print('tag', o.x, o.z, math.floor(f.x * 100 + 0.5), math.floor(f.y * 100 + 0.5))\n"
        "  print('none', self:tag('nosuch'))\n"
        "  print('pain', self:pain(), ent(1):pain(), ent(3):pain())\n"
        "  print('sight', self:can_see_from(ent(2), 'muzzle'), self:can_see_from(ent(1), 'muzzle'))\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "tag\t10.0\t50.0\t0\t100"));
    CHECK(has(g_log, "none\tnil"));
    CHECK(has(g_log, "pain\tnil\tnil\tnil"));
    /* the player at (0, 200) is in the open; the imp at x = 300 is behind the wall */
    CHECK(has(g_log, "sight\ttrue\tfalse"));
    /* a reaction the engine set, read in a later frame */
    run("api = 1\n"
        "on.think('ai/brute', function(self) if self:pain() then print('painnow', self:pain(), ent(1):pain()) end end)\n");
    g_ents[E_AI].pain = 6;
    g_ents[E_STOCK_AI].pain = 9;
    frame();
    CHECK(has(log_now(), "painnow\tPAIN_FALTER\tPAIN_STAGGER"));
}

static void test_summons(void)
{
    sh_script_engine engine = k_engine;
    int i;
    engine.slots = f_slot_capacity;
    engine.spawn_ids = f_snapshot;
    engine.affiliation = f_affiliation;
    engine.set_faction_name = f_set_faction_name;
    engine.entity_def = f_entity_def;
    engine.record_spawn = f_record_spawn;
    sh_script_api_set_engine(&engine);
    run("api = 1\non.spawn('ai/brute', function(e)\n"
        " local souls={}; for i=1,5 do local c,why=e:summon('ai/soul','muzzle',true);assert(c,why);souls[i]=c end\n"
        " for _,c in ipairs(souls) do assert(c:release_summon()); assert(not c:release_summon()) end\n"
        " local c,why=e:summon('ai/soul','muzzle',false,false);assert(c,why);assert(not c:release_summon())\n"
        " assert(not e:summon('ai/soul','no_joint',true)); "
        "assert(not ent(1):summon('ai/soul','muzzle',true)); print('summons complete')\nend)\n");
    CHECK(has(log_now(), "summons complete"));
    for (i = g_nents - 6; i < g_nents; ++i) {
        CHECK(g_ents[i].alive && g_ents[i].definition == &g_soul && g_ents[i].team == 2 &&
              g_ents[i].master == 0 && g_ents[i].owner == g_ents[0].id);
        CHECK(i == g_nents - 1 ? fabsf(g_ents[i].ax[0] - g_ents[0].ax[0]) < 0.001f : fabsf(g_ents[i].ax[1] - 1) < 0.001f);
    }
    run("api = 1\non.spawn('ai/brute',function(e) assert(e:summon('ai/soul','muzzle',true)) end)\n"
        "on.think('ai/soul',function(child) print('released',child:release_summon()) end)\n");
    CHECK(g_ents[g_nents - 1].master == g_ents[0].id);
    g_ents[g_nents - 1].master = g_ents[1].id;
    frame();
    CHECK(has(log_now(), "released\tfalse") && g_ents[g_nents - 1].master == g_ents[1].id);
    g_ents[g_nents - 1].master = g_ents[0].id;
    g_ents[0].alive = 0;
    frame();
    CHECK(has(log_now(), "released\ttrue"));
    g_owner_team = 4;
    static const char *reasons[] = { "", "different social faction", "more than one", "different team", "did not create" };
    for (g_family_fault = 1; g_family_fault <= 4; ++g_family_fault) {
        run("api = 1\non.spawn('ai/brute', function(e)\n"
            " local c,why=e:summon('ai/soul','muzzle',true);assert(not c and why);print(why)\nend)\n");
        CHECK(has(log_now(), reasons[g_family_fault]));
        for (i = 0; i < g_nents; ++i) CHECK(g_ents[i].definition != &g_soul || !g_ents[i].alive);
    }
    g_family_fault = 5;
    run("api = 1\non.spawn('ai/brute', function(e) assert(e:summon('ai/soul','muzzle',true));print('found child') end)\n");
    CHECK(has(log_now(), "found child") && g_ents[g_nents - 2].alive && g_ents[g_nents - 1].master == g_ents[0].id);
    CHECK(g_summon_registrations == 0);
    for (g_family_fault = 6; g_family_fault <= 7; ++g_family_fault) {
        run("api = 1\non.spawn('ai/brute',function(e)\n"
            " local child,why=e:summon('ai/soul','muzzle',true);assert(child,why);assert(child:release_summon());print('owned now') end)\n"
            "on.spawn('ai/soul_base',function(c) print('base spawned') end)\n");
        CHECK(has(log_now(), "owned now"));
        frame();
        CHECK(has(log_now(), "base spawned"));
    }
    g_family_fault = 8;
    run("api = 1\non.spawn('ai/brute',function(e) local c,why=e:summon('ai/soul','muzzle',true);assert(not c);print(why) end)\n");
    CHECK(has(log_now(), "another mod") && g_summon_registrations == 2);
    for (g_family_fault = 9; g_family_fault <= 11; ++g_family_fault) {
        g_owner_team = g_family_fault == 9 ? -1 : 2;
        g_decl_changes = g_name_changes = 0;
        run("api = 1\non.spawn('ai/brute', function(e) local c,why=e:summon('ai/soul','muzzle');assert(c,why);print('inherited') end)\n");
        CHECK(has(log_now(), "inherited"));
        CHECK(g_ents[g_nents-1].team == g_owner_team && g_ents[g_nents-1].faction == &g_friendly &&
              g_ents[g_nents-1].faction_decl == &g_ally_faction);
        CHECK(g_decl_changes == (g_family_fault != 11) && g_name_changes == (g_family_fault != 10));
    }
    g_family_fault = 12;
    run("api = 1\non.spawn('ai/brute',function(e) local c,why=e:summon('ai/soul','muzzle');assert(not c);print(why) end)\n");
    CHECK(has(log_now(), "different faction declaration") && !g_ents[g_nents-1].alive);
    g_family_fault = 0;
    g_owner_team = 2;
    sh_script_api_set_engine(&k_engine);
}

/* A tag is its own point and axis; every call that takes a joint takes one. */
static void test_tags(void)
{
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  local o, f = self:tag('laser_source_1')\n"
        "  print('tag', o.x, o.z, f.x, f.z)\n"
        "  local j, g = self:tag('muzzle')\n"
        "  print('joint', j.x, j.z, math.floor(g.y * 100 + 0.5))\n"
        "  print('prop', ent(3):tag('laser_source_1'))\n"
        "  print('sight', self:can_see_from(ent(2), 'laser_source_1'))\n"
        "  local p = self:fire('rocket', 'laser_source_1', ent(2))\n"
        "  local v = p:velocity()\n"
        "  print('from tag', p:position().x, p:position().z, math.floor(v.y + 0.5), math.floor(v.z + 0.5))\n"
        "  local f = p:axis().forward\n"
        "  print('faces', (f.x * v.x + f.y * v.y + f.z * v.z) > 0.99 * math.sqrt(v.x * v.x + v.y * v.y + v.z * v.z))\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "tag\t20.0\t80.0\t0.0\t1.0"));
    CHECK(has(g_log, "joint\t10.0\t50.0\t100"));      /* the joint form still answers */
    CHECK(has(g_log, "prop\tnil"));                       /* a prop is no demon: no tags, no such joint */
    CHECK(has(g_log, "sight\ttrue"));
    /* The player's feet are at z=0. The native projectile target is its world bounds center at z=45. */
    CHECK(has(g_events, "ae_launchProjectileAtTarget@mods/" SALT "/ai/brute(NULL,d:mods/" SALT "/rocket,'laser_source_1','ent2',0);"));
    CHECK(has(g_log, "from tag\t20.0\t80.0\t588\t-103"));
    CHECK(g_launch_from == 1);                              /* started on the tag, not moved there */
    CHECK(has(g_log, "faces\ttrue"));              /* and turned to where it flies */
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  local p=self:fire('rocket', {x=13,y=7,z=89}, ent(2))\n"
        "  local o=p:position(); print('world',o.x,o.y,o.z)\n"
        "  local v=p:velocity(); print('world aim', math.floor(v.z/v.y*193+o.z+.5))\n"
        "end)\n");
    CHECK(has(log_now(), "world\t13.0\t7.0\t89.0"));
    CHECK(has(g_log, "world aim\t45"));
    CHECK(g_launch_from == 2);
}

static void test_stock_launch(void)
{
    sh_script_handle owner, stock;
    int mod = -1;
    float pos[3], axis[9];
    run("api = 1\non.spawn('ai/brute', function()\n"
        "  local actor = ent(1)\n"
        "  assert(actor:fire('rocket', 'muzzle', ent(2)))\n"
        "  assert(actor:launch('rocket', {10,20,30}, {0,0,450}))\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    stock = sh_script_handles_find(g_ents[E_STOCK_AI].id, &mod);
    CHECK(stock && mod < 0);
    CHECK(!sh_script_combat_launch_from(stock, &g_ents[E_STOCK_AI], &g_ents[g_nents-1], &mod, pos, axis) && mod < 0);
    CHECK(*(float *)((char *)&g_ents[g_nents-1] + SH_COMBAT_PROJ_SCALE) == 1.5f);
    for (int i = g_nents - 2; i < g_nents; ++i) {
        CHECK(sh_script_combat_launched(g_ents[i].id, &mod, &owner));
        CHECK(owner == stock && mod == sh_script_hooks_mod_find(SALT));
    }
    CHECK(g_ents[g_nents-1].pos[2] == 30);
    run("api = 1\non.spawn('ai/brute', function()\n"
        "  local player=ent(2); assert(not player:is_projectile())\n"
        "  local q=assert(player:launch('rocket',{20,0,10},{900,0,0}))\n"
        "  assert(q:is_projectile() and not ent(3):is_projectile())\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(sh_script_combat_launched(g_ents[g_nents-1].id, &mod, &owner));
    CHECK(owner == sh_script_handles_find(g_ents[E_PLAYER].id, NULL));
    CHECK(g_ents[g_nents-1].pos[0] == 20 && g_ents[g_nents-1].vel[0] == 900);
}

/* Nested in a Lua callback, after the sweep. The shot is pending until the next sweep. */
static int post_player_launch(lua_State *L)
{
    int slot = sh_script_hooks_mod_find(sh_script_salt(L));
    const char *chain[] = { "mods/" SALT "/player_shot" };
    fent *rocket = add_ent(SH_SCRIPT_KIND_OTHER, chain[0], 10, 0, 0);
    sh_script_handle player = sh_script_handles_ref(g_ents[E_PLAYER].id);
    sh_script_handle pending = sh_script_hooks_record(rocket->id, chain, 1, NULL);
    CHECK(sh_script_hook_subscribed(SH_SCRIPT_HOOK_WEAPON_PROJECTILE, slot));
    CHECK(pending && pending == sh_script_combat_launch(rocket->id, player, slot));
    CHECK(sh_script_weapon_projectile(slot, player, pending, "bullets/rocket") == 1);
    return 0;
}

static void test_weapon_projectile(void)
{
    int slot, foreign;
    sh_script_handle player, shot;
    fent *rocket;
    run("api = 1\n"
        "local early = false\n"
        "on.weapon_projectile('drive',function(p,q,name)\n"
        "  assert(early and p==ent(2) and name=='bullets/rocket')\n"
        "  assert(q:exists() and q:set_velocity({25,50,75}) and q:velocity().z==75)\n"
        "  assert(q:set_gravity(321) and q:gravity()==321)\n"
        "  assert(q:steer(p,900) and q:explode())\n"
        "  print('player launch',name)\n"
        "end)\n"
        "on.weapon_projectile('first',function() early=true end,{priority=5})\n");
    slot = sh_script_hooks_mod_find(SALT);
    CHECK(sh_script_hook_subscribed(SH_SCRIPT_HOOK_WEAPON_PROJECTILE, slot));
    player = sh_script_handles_ref(g_ents[E_PLAYER].id);
    rocket = add_ent(SH_SCRIPT_KIND_OTHER, "projectile/stock_rocket", 10, 0, 0);
    shot = sh_script_combat_launch(rocket->id, player, slot);
    CHECK(sh_script_queue_post(slot, SH_SCRIPT_EV_WEAPON_PROJECTILE, player, shot, 0, 0, "bullets/rocket", NULL) == 1);
    CHECK(!strstr(log_now(), "player launch"));
    frame();
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING && has(log_now(), "player launch\tbullets/rocket"));
    CHECK(has(g_events, "explode(projectile/stock_rocket);"));
    CHECK(sh_script_handle_mod(player) == SH_SCRIPT_HANDLE_FOREIGN);

    /* Owner thread, outside a Lua invocation. Gravity, velocity, steering and
     * detonation must all finish before returning, with no queued duplicate. */
    rocket = add_ent(SH_SCRIPT_KIND_OTHER, "projectile/instant", 10, 0, 0);
    shot = sh_script_combat_launch(rocket->id, player, slot);
    CHECK(sh_script_weapon_projectile(slot, player, shot, "bullets/rocket") == 1);
    CHECK(has(g_events, "explode(projectile/instant);"));
    CHECK(sh_script_queue_pending(slot) == 0);

    run("api = 1\nlocal inside=false\n"
        "on.weapon_projectile('nested',function(p,q,name)\n"
        "  assert(not inside and q:exists() and q:set_gravity(123))\n"
        "  print('nested shot',name)\n"
        "end)\n"
        "on.spawn('ai/brute',function() inside=true; post_player_launch(); inside=false end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING && has(log_now(), "nested shot\tbullets/rocket"));

    run("api = 1\non.weapon_projectile('gone', function() error('expired projectile') end)\n");
    slot = sh_script_hooks_mod_find(SALT);
    player = sh_script_handles_ref(g_ents[E_PLAYER].id);
    rocket = add_ent(SH_SCRIPT_KIND_OTHER, "projectile/stock_rocket", 10, 0, 0);
    shot = sh_script_combat_launch(rocket->id, player, slot);
    CHECK(sh_script_queue_post(slot, SH_SCRIPT_EV_WEAPON_PROJECTILE, player, shot, 0, 0, "bullets/rocket", NULL) == 1);
    rocket->alive = 0;
    frame();
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING && !sh_script_combat_launched(rocket->id, NULL, NULL));
    rocket = add_ent(SH_SCRIPT_KIND_OTHER, "projectile/stock_rocket", 10, 0, 0);
    shot = sh_script_combat_launch(rocket->id, player, slot);
    CHECK(sh_script_queue_post(slot, SH_SCRIPT_EV_WEAPON_PROJECTILE, player, shot, 0, 0, "bullets/rocket", NULL) == 1);
    g_ents[E_PLAYER].alive = 0;
    frame();
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING && !sh_script_handle_valid(player));
    CHECK(sh_script_handle_valid(shot) && !sh_script_queue_pending(slot));

    /* Even obtaining another mod's shot by a generic entity lookup gives no launch rights. */
    run("api = 1\non.weapon_projectile('own',function() end)\n"
        "on.think('ai/brute',function() local q=ent(5); if q then q:explode() end end)\n");
    foreign = sh_script_hooks_mod_add("othermod", "Other");
    player = sh_script_handles_ref(g_ents[E_PLAYER].id);
    rocket = add_ent(SH_SCRIPT_KIND_OTHER, "projectile/stock_rocket", 10, 0, 0);
    CHECK(sh_script_combat_launch(rocket->id, player, foreign));
    frame();
    CHECK(sh_script_status(SALT) == SH_SCRIPT_STOPPED && has(stop_now(), "cannot control another mod's projectile"));
    CHECK(!strstr(g_events, "explode("));
}

static void test_fire(void)
{
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  local p = self:fire('rocket', 'muzzle', ent(2))\n"
        "  print('fired', p:definition(), p:position().x, p:position().z)\n"
        "  print('steer', p:steer({x = 10, y = 0, z = 1000}))\n"
        "  local v = p:velocity(); print('vel', math.floor(v.x + 0.5), math.floor(v.z + 0.5))\n"
        "  print('fast', p:steer(ent(2), 1200))\n"
        "  v = p:velocity(); print('vel2', math.floor(v.y + 0.5))\n"
        "  print('boom', p:explode(), p:alive())\n"
        "  local q = self:fire('rocket', 'muzzle', {x = 10, y = 0, z = 1000})\n"
        "  v = q:velocity(); print('at point', math.floor(v.x + 0.5), math.floor(v.z + 0.5))\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "fired\tprojectile/stock_rocket\t10.0\t50.0"));
    CHECK(has(g_events, "ae_launchProjectileAtTarget@mods/" SALT "/ai/brute(NULL,d:mods/" SALT "/rocket,'muzzle','ent2',0);"));
    CHECK(has(g_log, "steer\ttrue"));
    CHECK(has(g_log, "vel\t0\t600"));
    CHECK(has(g_log, "fast\ttrue"));
    CHECK(has(g_log, "vel2\t1163"));   /* toward the player at (0, 200, 0) from (10, 0, 50) at 1200 */
    CHECK(has(g_log, "boom\ttrue\tfalse"));
    /* a position target: launched at the AI itself (its own name), then steered at the position */
    CHECK(has(g_events, "ae_launchProjectileAtTarget@mods/" SALT "/ai/brute(NULL,d:mods/" SALT "/rocket,'muzzle','ent0',0);"));
    CHECK(has(g_log, "at point\t0\t600"));
}

static void test_launch(void)
{
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  local p = self:launch('rocket', 'muzzle', {x = 300, y = -40, z = 450})\n"
        "  local v = p:velocity(); print('launched', p:definition(), v.x, v.y, v.z)\n"
        "  local q = self:launch('rocket', 'laser_source_1', {x = 0, y = 500, z = 0})\n"
        "  local w = q:velocity(); print('from tag', q:position().x, q:position().z, w.y)\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    /* launched by the engine's event at the demon itself, then given exactly the velocity asked for */
    CHECK(has(g_events, "ae_launchProjectileAtTarget@mods/" SALT "/ai/brute(NULL,d:mods/" SALT "/rocket,'muzzle','ent0',0);"));
    CHECK(has(g_events, "setLinearVelocity@projectile/stock_rocket(v300 -40 450);"));
    CHECK(has(log_now(), "launched\tprojectile/stock_rocket\t300.0\t-40.0\t450.0"));
    CHECK(has(g_log, "from tag\t20.0\t80.0\t500.0"));      /* started on the tag, flying along the velocity */
    refused("api = 1\non.spawn('ai/brute', function(self)\n  self:launch('rocket', 'muzzle', {x = 0, y = 0, z = 0})\nend)\n",
            "3", "\"launch\" needs a velocity that is not zero");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  self:launch('rocket', 'muzzle')\nend)\n",
            "3", "\"launch\" needs the velocity (x, y and z in units per second), got nothing");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  ent(3):launch('rocket', 'muzzle', {x = 1, y = 0, z = 0})\nend)\n",
            "3", "\"launch\" needs a player or demon");
}

static void test_gravity(void)
{
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  local p = self:launch('rocket', 'muzzle', {x = 300, y = 0, z = 450})\n"
        "  print('pulled', p:set_gravity(1066)); assert(p:gravity()==1066)\n"
        "  print('free', p:set_gravity(0))\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    /* the engine's setGravity event on the projectile, the vector straight down */
    CHECK(has(g_events, "setGravity@projectile/stock_rocket(v0 0 -1066);"));
    CHECK(has(g_events, "setGravity@projectile/stock_rocket(v0 0 -0);") || has(g_events, "setGravity@projectile/stock_rocket(v0 0 0);"));
    CHECK(has(log_now(), "pulled\ttrue"));
    CHECK(has(g_log, "free\ttrue"));
    refused("api = 1\non.spawn('ai/brute', function(self)\n"
            "  local p = self:launch('rocket', 'muzzle', {x = 1, y = 0, z = 0})\n  p:set_gravity(-5)\nend)\n",
            "4", "\"gravity\" needs a gravity of 0 or more, got -5");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  ent(3):set_gravity(1066)\nend)\n",
            "3", "\"gravity\" needs a projectile launched for this mod");
}

static void test_incoming(void)
{
    double enter = 0, leave = 0;
    const float o[3] = { -100, 0, 10 }, d[3] = { 1, 0, 0 }, up[3] = { 0, 0, 1 }, c[3] = { 0, 0, 10 }, h[3] = { 20, 20, 20 };
    float ax[9];
    yaw_axis(0, ax);
    CHECK(sh_script_combat_ray_box(o, d, c, ax, h, &enter, &leave) && fabs(enter - 80) < 1e-6 && fabs(leave - 120) < 1e-6);
    yaw_axis(90, ax);   /* turned a quarter: the same box on its side */
    CHECK(sh_script_combat_ray_box(o, d, c, ax, h, &enter, &leave) && fabs(enter - 80) < 1e-4);
    yaw_axis(0, ax);
    CHECK(!sh_script_combat_ray_box(o, up, c, ax, h, &enter, &leave));   /* straight up, beside the box */
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  local a = ent(add_projectile(1000, 0, 50, -800, 0, 0))\n"      /* at the demon, 1.25 s out */
        "  local b = ent(add_projectile(1000, 500, 50, -800, 0, 0))\n"    /* passes beside it */
        "  local c = ent(add_projectile(-300, 0, 50, 0, 0, 0))\n"         /* lying still */
        "  local d = ent(add_projectile(400, 0, 50, -1600, 0, 0))\n"      /* at the demon, 0.25 s out */
        "  local f = ent(add_projectile(-1000, 0, 50, -800, 0, 0))\n"     /* flying away */
        "  local own = self:launch('rocket', 'muzzle', {x = -800, y = 0, z = 0})\n"
        "  put(own, 500, 0, 50, -800, 0, 0)\n"                           /* the demon's own: never incoming */
        "  local list = self:incoming_projectiles({x = 105, y = 105, z = 105})\n"
        "  print('incoming', #list)\n"
        "  for i, r in ipairs(list) do print('at', i, r.projectile:position().x, string.format('%.3f', r.seconds)) end\n"
        "  put(self, 0, 0, 0, -800, 0, 0)\n"                             /* the demon runs from them */
        "  list = self:incoming_projectiles({x = 105, y = 105, z = 105})\n"
        "  print('running', #list, string.format('%.3f', list[1].seconds), list[2].projectile:position().x)\n"
        "  print('none', #ent(3):incoming_projectiles({x = 10, y = 10, z = 10}))\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "incoming\t2"));
    CHECK(has(g_log, "at\t1\t400.0\t0.250"));
    CHECK(has(g_log, "at\t2\t1000.0\t1.250"));
    /* the still one closes at 800 (300 / 800) and d at 400 / 800; a and f keep the demon's pace */
    CHECK(has(g_log, "running\t2\t0.375\t400.0"));
    CHECK(has(g_log, "none\t0"));
    refused("api = 1\non.spawn('ai/brute', function(self)\n  self:incoming_projectiles()\nend)\n",
            "3", "\"incoming_projectiles\" needs the box's size (x, y and z in units), got nothing");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  self:incoming_projectiles({x = 1, y = 0, z = 1})\nend)\n",
            "3", "\"incoming_projectiles\" needs a box size above 0 on x, y and z");
}

static void test_refusals(void)
{
    refused("api = 1\non.spawn('ai/brute', function(self)\n  ent(1):damage('damage/nosuch', self)\nend)\n",
            "3", "\"damage\" found no damage decl \"damage/nosuch\" in this mod; check the name and that the file is under decls\\damage");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  ent(1):damage('mods/othermod/damage/rock')\nend)\n",
            "3", "\"damage\" can only use this mod's own content; \"mods/othermod/damage/rock\" belongs to another mod");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  ent(1):damage('damage/rock', 'self')\nend)\n",
            "3", "\"damage\" needs the attacker as an entity, got text");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  ent(1):damage()\nend)\n",
            "3", "\"damage\" needs the damage (the name of a damage decl of this mod, or of DOOM's with native(name)), got nothing");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  render.hitscan(nil, self, {x = 0, y = 0, z = 0}, 'damage/rock')\nend)\n",
            "3", "\"hitscan\" needs a direction that is not zero");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  render.hitscan(nil, self, {x = 1, y = 0, z = 0}, 'damage/rock', {range=0})\nend)\n",
            "3", "\"hitscan\" needs a range of at least 1, got 0");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  render.play_effect(self, 'FX_NOPE')\nend)\n",
            "3", "\"play_effect\" knows no effect condition \"FX_NOPE\"; use one of the FX_ conditions the entity's fx decl lists");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  render.play_effect(42)\nend)\n",
            "3", "\"play_effect\" needs an entity and an effect condition, or the name of one of this mod's effect entities and a position; got number");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  render.stop_effect(self)\nend)\n",
            "3", "\"stop_effect\" without a condition removes an effect made by play_effect(effect, pos)");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  render.end_effects_at_once('mods/othersalt/character/x')\nend)\n",
            "3", "\"end_effects_at_once\" can only use this mod's own content");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  render.move_effect(ent(3), {x = 1, y = 2, z = 3})\nend)\n",
            "3", "\"move_effect\" moves an effect made by play_effect(effect, pos); this entity is not one");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  ent(3):fire('rocket', 'muzzle', ent(2))\nend)\n",
            "3", "\"fire\" works on demons; this entity is not one");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  self:fire('damage/rock', 'muzzle', ent(2))\nend)\n",
            "3", "\"fire\" found no projectile decl \"damage/rock\" in this mod");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  self:fire('rocket', 'muzzle')\nend)\n",
            "3", "\"fire\" needs the target (an entity, or a position with x, y and z), got nothing");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  ent(3):steer({x = 1, y = 2, z = 3})\nend)\n",
            "3", "\"steer\" needs a projectile launched for this mod");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  local p = self:fire('rocket', 'muzzle', ent(2))\n  p:steer(ent(2), -5)\nend)\n",
            "4", "\"steer\" needs a speed above 0, got -5");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  self:tag(5)\nend)\n",
            "3", "\"tag\" needs the tag or joint name as text, got a number");
    refused("api = 1\non.frame_event('ai/brute', 'a:b', function(self, args) end)\n",
            "2", "\"on.frame_event\" needs a command name without \":\" or spaces");
}

/* The hooks' records, posted as the detours post them, reach the handlers. */
static void test_death_before_removal(void)
{
    sh_script_event death = {0};
    sh_script_handle self;
    int mod;
    run("api = 1\nlocal seen={}\n"
        "on.spawn('ai/brute',function(e) seen[e]='spawn' end)\n"
        "on.damage('ai/brute',function(e) assert(seen[e]=='spawn'); seen[e]='damage' end)\n"
        "on.death('ai/brute',function(e,hit) assert(seen[e]=='damage' and hit.attacker==e); "
        "assert(hit.origin.x==2 and hit.origin.y==-3 and hit.origin.z==7 and hit.direction==nil); seen[e]='death' end)\n"
        "on.remove('ai/brute',function(e) assert(seen[e]=='death'); print('complete death') end)\n");
    self = handle_of(E_AI);
    mod = sh_script_hooks_mod_find(SALT);
    CHECK(sh_script_queue_post(mod, SH_SCRIPT_EV_DAMAGE, self, self, 0, 100, "suicide", NULL) == 1);
    death.kind = SH_SCRIPT_EV_DEATH;
    death.self = death.other = self;
    death.text = "suicide";
    death.flags = SH_SCRIPT_EVF_DEATH_ORIGIN;
    death.vec[3] = 2; death.vec[4] = -3; death.vec[5] = 7;
    CHECK(sh_script_queue_push(mod, &death) == 1);
    g_ents[E_AI].alive = 0;
    frame();
    CHECK(has(log_now(), "complete death"));
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
}

static void test_hook_records(void)
{
    sh_script_event ev;
    int mod;
    sh_script_handle self, imp, player, rocket;
    run("api = 1\n"
        "on.damage('ai/brute', function(self, hit)\n"
        "  print('damage', hit.amount, hit.damage, hit.location, hit.attacker:definition(), hit.inflictor:definition(), hit.direction.y)\n"
        "end)\n"
        "on.death('ai/brute', function(self, hit) print('death', hit.damage, hit.attacker:definition()) end)\n"
        "on.animation('ai/brute', 'throw', function(self) print('anim throw') end)\n"
        "on.animation('ai/brute', 'fsm_window:Combat:0.5', function(self) print('anim whole') end)\n"
        "on.frame_event('ai/brute', 'FSM_Window', function(self, args)\n"
        "  if #args == 1 then print('long frame', #args[1]) return end\n"
        "  print('frame', #args, args[1], args[2] + 1, math.type(args[2]))\n"
        "end)\n"
        "on.frame_event('ai/brute', 'throw', function(self, args) print('frame throw', #args) end)\n"
        "on.pain('ai/brute', function(self, reaction, damage, attacker)\n"
        "  print('pain', reaction, damage, attacker and attacker:definition())\n"
        "end)\n"
        "on.projectile('ai/brute', function(self, p, decl, origin, dir)\n"
        "  print('projectile', p:definition(), decl, origin.x, dir.x)\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    mod = sh_script_hooks_mod_find(SALT);
    self = handle_of(E_AI);
    imp = sh_script_handles_ref(g_ents[E_STOCK_AI].id);
    player = sh_script_handles_ref(g_ents[E_PLAYER].id);
    rocket = sh_script_handles_ref(add_ent(SH_SCRIPT_KIND_OTHER, "projectile/stock_rocket", 7, 0, 0)->id);

    memset(&ev, 0, sizeof ev);
    ev.kind = SH_SCRIPT_EV_DAMAGE; ev.self = self; ev.other = player; ev.third = imp; ev.amount = 25;
    ev.text = "damage/rock";
    ev.text2 = "left_forearm";
    ev.vec[1] = 1; ev.flags = SH_SCRIPT_EVF_VEC;
    CHECK(sh_script_queue_push(mod, &ev) == 1);
    CHECK(sh_script_queue_post(mod, SH_SCRIPT_EV_ANIM, self, 0, 0, 0, "throw", NULL) == 1);
    CHECK(sh_script_queue_post(mod, SH_SCRIPT_EV_ANIM, self, 0, 0, 0, "fsm_window:Combat:0.5", NULL) == 1);
    {
        /* a row of 400 characters: the command and its argument arrive whole */
        static char longrow[420];
        memcpy(longrow, "fsm_window:", 11);
        memset(longrow + 11, 'x', 389);
        longrow[400] = 0;
        CHECK(sh_script_queue_post(mod, SH_SCRIPT_EV_ANIM, self, 0, 0, 0, longrow, NULL) == 1);
    }
    memset(&ev, 0, sizeof ev);
    ev.kind = SH_SCRIPT_EV_PAIN; ev.self = self; ev.other = player;
    ev.text = "PAIN_FALTER";
    ev.text2 = "damage/rock";
    CHECK(sh_script_queue_push(mod, &ev) == 1);
    memset(&ev, 0, sizeof ev);
    ev.kind = SH_SCRIPT_EV_PROJECTILE; ev.self = self; ev.other = rocket;
    ev.text = "rocket";
    ev.vec[0] = 7; ev.vec[3] = 1; ev.flags = SH_SCRIPT_EVF_VEC;
    CHECK(sh_script_queue_push(mod, &ev) == 1);
    CHECK(sh_script_queue_post(mod, SH_SCRIPT_EV_DEATH, self, player, imp, 0, "damage/rock", NULL) == 1);
    frame();
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "damage\t25.0\tdamage/rock\tleft_forearm\tplayer/sp\tai/demon/imp\t1.0"));
    CHECK(has(g_log, "anim throw"));
    CHECK(has(g_log, "frame throw\t0"));
    CHECK(has(g_log, "anim whole"));
    /* the command matches without case; the arguments keep the row's case; numbers are numbers */
    CHECK(has(g_log, "frame\t2\tCombat\t1.5\tfloat"));
    CHECK(has(g_log, "long frame\t389"));
    CHECK(has(g_log, "pain\tPAIN_FALTER\tdamage/rock\tplayer/sp"));
    CHECK(has(g_log, "projectile\tprojectile/stock_rocket\trocket\t7.0\t1.0"));
    CHECK(has(g_log, "death\tdamage/rock\tplayer/sp"));
}

static int post_credited(lua_State *L)
{
    sh_script_event ev = {0};
    int mod = sh_script_hit_recipient(g_ents[E_AI].id, &ev.other);
    (void)L;
    ev.self = sh_script_handles_ref(g_ents[E_PLAYER].id);
    ev.flags = SH_SCRIPT_EVF_VEC; ev.vec[1] = 1; ev.amount = 1;
    if (mod >= 0) sh_script_hooks_queue_damage(-1, mod, &ev, NULL);
    return 0;
}

static void test_credited_hit(void)
{
    int mod, other_mod;
    sh_script_event ev = {0}, foreign;
    sh_script_handle attacker;
    const char *line;
    run("api = 1\n"
        "on.hit('ai/brute', function(self, victim, hit)\n"
        "  assert(hit.attacker==self and hit.direction.y==1 and not inside)\n"
        "  print('credited',victim:definition(),hit.amount,hit.damage,hit.location)\n"
        "  if hit.amount>1 then inside=true; post_credited(); inside=false end\n"
        "end)\n"
        "on.damage('ai/brute', function(self,hit) print('received',hit.amount) end)\n");
    mod = sh_script_hooks_mod_find(SALT);
    CHECK(sh_script_hit_recipient(g_ents[E_PLAYER].id, &attacker) == -1 && !attacker);
    CHECK(sh_script_hit_recipient(g_ents[E_AI].id, &attacker) == mod && attacker == handle_of(E_AI));
    ev.self = sh_script_handles_ref(g_ents[E_PLAYER].id);
    ev.other = attacker;
    ev.flags = SH_SCRIPT_EVF_VEC; ev.vec[1] = 1;
    ev.amount = 12.75f; ev.text2 = "body";
    other_mod = sh_script_hooks_mod_add("othermod", "Other Mod");
    sh_script_hooks_queue_damage(other_mod, mod, &ev, "mods/" SALT "/rock");
    CHECK(sh_script_queue_drain(other_mod, &foreign, 1) == 1);
    CHECK(foreign.kind == SH_SCRIPT_EV_DAMAGE && foreign.self == ev.self && foreign.other == ev.other &&
          !strcmp(foreign.text, "mods/" SALT "/rock") && foreign.amount == ev.amount);
    sh_script_event_release(&foreign);
    frame();
    line = strstr(log_now(), "credited\tplayer/sp\t12.75\trock\tbody");
    CHECK(line && strstr(line + 1, "credited\tplayer/sp\t12.75") == NULL);
    line = strstr(g_log, "credited\tplayer/sp\t1.0");
    CHECK(line && strstr(line + 1, "credited\tplayer/sp\t1.0") == NULL);
    CHECK(strstr(g_log, "received") == NULL);
    ev.amount = 1;
    sh_script_hooks_queue_damage(-1, mod, &ev, "damage/player/coop/loadout/bfg_mp_base_tendril");
    frame();
    CHECK(strstr(log_now(), "credited\tplayer/sp\t1.0\tdamage/player/coop/loadout/bfg_mp_base_tendril\tbody"));
    sh_script_hooks_queue_damage(-1, mod, &ev, "mods/" SALT "/gone");
    g_ents[E_AI].alive = 0;
    frame();
    CHECK(strstr(log_now(), "gone") == NULL);
    run("api = 1\non.damage('ai/brute', function() end)\n");
    CHECK(sh_script_hit_recipient(g_ents[E_AI].id, &attacker) == -1 && !attacker);
}

/* A script holds its projectiles for as long as it likes. */
static int remote_count(void) { return 1; }

static void test_projectiles_held(void)
{
    int i, steered, gone_ok;
    sh_script_set_remote_peers(remote_count);
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  assert(not self:fire('rocket', 'muzzle', ent(2)))\n"
        "  print('local attacker refused')\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING && has(log_now(), "local attacker refused"));
    CHECK(sh_script_combat_launches() == 0);
    sh_script_set_remote_peers(NULL);
    run("api = 1\n"
        "rockets = {}\n"
        "on.spawn('ai/brute', function(self)\n"
        "  for i = 1, 300 do rockets[i] = self:fire('rocket', 'muzzle', ent(2)) end\n"
        "  every(0, function()\n"
        "    local n = 0\n"
        "    for i = 1, #rockets do if rockets[i]:steer({x = i, y = 0, z = 100}) then n = n + 1 end end\n"
        "    print('steered', n)\n"
        "  end)\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(sh_script_combat_launches() == 300);
    for (i = 0; i < 30; i++) frame();
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "steered\t300"));
    /* every rocket goes (they hit something); the script keeps its handles */
    for (i = 0; i < g_nents; i++) if (!strcmp(g_ents[i].def, "projectile/stock_rocket")) g_ents[i].alive = 0;
    for (i = 0; i < 5; i++) frame();
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "steered\t0"));
    CHECK(sh_script_combat_launches() == 0);   /* the records went with their projectiles */
    steered = 0;
    (void)steered;

    /* A handle used after its projectile is gone: nil, nil, nil, false; the mod runs on. */
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  local p = self:fire('rocket', 'muzzle', ent(2))\n"
        "  after(0.05, function()\n"
        "    print('gone', p:steer({x = 1, y = 2, z = 3}), p:explode(), p:position(), p:alive(), tostring(p:steer(ent(2), 900)))\n"
        "  end)\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    for (i = 0; i < g_nents; i++) if (!strcmp(g_ents[i].def, "projectile/stock_rocket")) g_ents[i].alive = 0;
    for (i = 0; i < 6; i++) frame();
    gone_ok = sh_script_status(SALT) == SH_SCRIPT_RUNNING;
    CHECK(gone_ok);
    CHECK(has(log_now(), "gone\tfalse\tfalse\tnil\tfalse\tfalse"));
    CHECK(sh_script_combat_launches() == 0);

    /* 5,000 alive at once, all steered in one frame. */
    run("api = 1\n"
        "rockets = {}\n"
        "on.spawn('ai/brute', function(self)\n"
        "  for i = 1, 5000 do rockets[i] = self:fire('rocket', 'muzzle', ent(2)) end\n"
        "  after(0, function()\n"
        "    local n = 0\n"
        "    for i = 1, #rockets do if rockets[i]:steer(ent(2), 800) then n = n + 1 end end\n"
        "    print('five thousand', n)\n"
        "  end)\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    frame();
    frame();
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "five thousand\t5000"));
    CHECK(sh_script_combat_launches() == 5000);
}

static void test_ragdoll_on_next_damage(void)
{
    sh_script_handle h, other;
    sh_script_handle_change released[4];
    run("api = 1\n");
    h = handle_of(E_AI);
    other = sh_script_handles_add_named(0, add_ent(SH_SCRIPT_KIND_AI, g_ents[E_AI].def, 10, 0, 0)->id,
                                        g_ents[E_AI].def, NULL);
    CHECK(h && other && h != other);
    CHECK(!sh_script_combat_ragdolls_pending());
    CHECK(sh_script_combat_ragdoll_armed(h, 1) && !sh_script_combat_ragdoll_armed(h, 1));
    CHECK(!sh_script_combat_ragdoll_hit(other, 7, 1));
    CHECK(!sh_script_combat_ragdoll_hit(h, 0, 1) && !sh_script_combat_ragdoll_hit(h, 2, 1));
    CHECK(!sh_script_combat_ragdoll_hit(h, 7, 0) && sh_script_combat_ragdolls_pending());
    CHECK(sh_script_combat_ragdoll_hit(h, 7, 1) && !sh_script_combat_ragdoll_hit(h, 7, 1));
    CHECK(sh_script_combat_ragdoll_armed(h, 1) && sh_script_combat_ragdoll_armed(h, 0));
    CHECK(!sh_script_combat_ragdoll_hit(h, 3, 1));
    CHECK(sh_script_combat_ragdoll_armed(h, 1) && sh_script_combat_ragdoll_armed(other, 1));
    g_ents[E_AI].alive = 0;
    while (sh_script_handles_sweep(released, 4)) {}
    CHECK(!sh_script_combat_ragdoll_hit(h, 7, 1) && sh_script_combat_ragdolls_pending());
    sh_script_combat_reset();
    CHECK(!sh_script_combat_ragdolls_pending() && !sh_script_combat_ragdoll_hit(other, 7, 1));
}

static void test_twitch_response(void)
{
    sh_script_handle h;
    run("api = 1\non.spawn('ai/brute',function(e) assert(e:twitch_response({{100,.2},{500,.6},{'damage/burn',.1}})) end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    h = handle_of(E_AI);
    CHECK(!sh_script_combat_last_hit(h, NULL, NULL));
    sh_script_combat_note_hit(h, "rifle", 0, 100);
    CHECK(g_ents[E_AI].twitch == .4f);
    sh_script_combat_note_hit(h, "rifle", 0, 101);
    CHECK(g_ents[E_AI].twitch == 1.2f);
    sh_script_combat_note_hit(h, "DAMAGE/burn", 0, 101);
    CHECK(g_ents[E_AI].twitch == .2f);
    sh_script_combat_note_hit(h, "rifle", 0, 501);
    CHECK(g_ents[E_AI].twitch == 2);
    sh_script_combat_note_hit(h, "rifle", 0, 17);
    sh_script_combat_note_hit(handle_of(E_STOCK_AI), "rifle", 0, 17);
    CHECK(g_ents[E_AI].twitch == .4f && g_ents[E_STOCK_AI].twitch == 2);
    sh_script_combat_reset();
    CHECK(g_ents[E_AI].twitch == 2);
    refused("api = 1\non.spawn('ai/brute',function(e) e:twitch_response({{100,.2},{99,.5}}) end)\n",
            "2", "limits must increase");
}

static void test_records(void)
{
    char *decl = NULL, longdecl[600];
    sh_script_handle a = 0;
    int mod = -1;
    sh_script_combat_reset();
    CHECK(!sh_script_combat_last_hit(7, &decl, &a) && decl == NULL);
    sh_script_combat_note_hit(7, "damage/rock", 9, 5);
    sh_script_combat_note_hit(7, "damage/beam", 11, 5);
    CHECK(sh_script_combat_last_hit(7, &decl, &a) && decl && !strcmp(decl, "damage/beam") && a == 11);
    free(decl);
    /* a decl name of any length is kept whole */
    memset(longdecl, 'd', sizeof longdecl - 1);
    longdecl[sizeof longdecl - 1] = 0;
    sh_script_combat_note_hit(7, longdecl, 12, 5);
    CHECK(sh_script_combat_last_hit(7, &decl, &a) && decl && strlen(decl) == sizeof longdecl - 1 && a == 12);
    free(decl);
    CHECK(sh_script_combat_first_death(7) == 1);
    CHECK(sh_script_combat_first_death(7) == 0);
    CHECK(sh_script_combat_first_death(8) == 1);
    CHECK(!sh_script_combat_launched(0x1234, &mod, &a));
    sh_script_combat_note_launch(0x1234, 5, 2);
    CHECK(sh_script_combat_launched(0x1234, &mod, &a) && mod == 2 && a == 5);
    CHECK(!strcmp(sh_script_combat_pain_name(6), "PAIN_FALTER"));
    CHECK(sh_script_combat_pain_name(14) == NULL && sh_script_combat_pain_name(-1) == NULL);
    CHECK(sh_script_combat_channel("Weapon") == 7 && sh_script_combat_channel("item") == 14 && sh_script_combat_channel("x") == -1);
    sh_script_combat_reset();
    CHECK(!sh_script_combat_launched(0x1234, NULL, NULL));
    /* Many records at once, each released with its entity by the handle table's sweep. */
    {
        sh_script_handle_change ch[256];
        int i, n = 0;
        uint32_t base;
        run("api = 1\n");
        base = 0x20000u + (uint32_t)g_nents * 5u;
        for (i = 0; i < 3000; i++) {
            fent *p = add_ent(SH_SCRIPT_KIND_OTHER, "projectile/stock_rocket", 0, 0, 0);
            sh_script_handle h = sh_script_combat_launch(p->id, 5, 0);
            CHECK(h != 0);
            sh_script_combat_note_hit(h, "damage/rock", 9, 5);
            CHECK(sh_script_combat_first_death(h) == 1);
        }
        CHECK(sh_script_combat_launches() == 3000);
        for (i = 0; i < 3000; i++) g_ents[(base - 0x20000u) / 5u + (uint32_t)i].alive = 0;
        while ((n = sh_script_handles_sweep(ch, 256)) > 0) {}
        CHECK(sh_script_combat_launches() == 0);
        CHECK(!sh_script_combat_launched(base, NULL, NULL));
    }
}

static struct {
    int calls;
    void *victim, *decl, *inflictor, *attacker;
    float dir[3];
    sh_script_damage_hit hit;
} g_last_hit_ex;

static int c_actor_damage_ex_rec(void *victim, void *decl, void *inflictor, void *attacker,
                                 const float dir[3], const sh_script_damage_hit *hit)
{
    fent *v = (fent *)victim;
    g_last_hit_ex.calls++;
    g_last_hit_ex.victim = victim;
    g_last_hit_ex.decl = decl;
    g_last_hit_ex.inflictor = inflictor;
    g_last_hit_ex.attacker = attacker;
    memcpy(g_last_hit_ex.dir, dir, sizeof g_last_hit_ex.dir);
    if (hit) g_last_hit_ex.hit = *hit;
    else memset(&g_last_hit_ex.hit, 0, sizeof g_last_hit_ex.hit);
    if (v->kind == SH_SCRIPT_KIND_AI || v->kind == SH_SCRIPT_KIND_PLAYER) {
        float dmg = (hit && hit->has_amount) ? hit->amount : 25.0f;
        if (hit && hit->scale >= 0.0f) dmg *= hit->scale;
        v->cur -= dmg;
        return 1;
    }
    return 0;
}

static int f_ai_health_combat(void *ai, float *cur, float *max)
{
    fent *e = (fent *)ai;
    if (!e || e->kind != SH_SCRIPT_KIND_AI) return 0;
    *cur = e->cur;
    *max = 100.0f;
    return 1;
}

static int f_touching_combat(const float mins[3], const float maxs[3], uint32_t content_mask,
                             sh_script_bounds_hit *out, int max_hits)
{
    int i, n = 0;
    (void)content_mask;
    for (i = 0; i < g_nents && n < max_hits; i++) {
        fent *e = &g_ents[i];
        float bmin[3], bmax[3];
        if (!e->alive || e == g_world_ent) continue;
        bmin[0] = e->pos[0] - 12.0f; bmin[1] = e->pos[1] - 12.0f; bmin[2] = e->pos[2] - 12.0f;
        bmax[0] = e->pos[0] + 12.0f; bmax[1] = e->pos[1] + 12.0f; bmax[2] = e->pos[2] + 12.0f;
        if (mins[0] > bmax[0] || maxs[0] < bmin[0] ||
            mins[1] > bmax[1] || maxs[1] < bmin[1] ||
            mins[2] > bmax[2] || maxs[2] < bmin[2]) continue;
        out[n].spawn_id = e->id;
        memcpy(out[n].mins, bmin, 12);
        memcpy(out[n].maxs, bmax, 12);
        n++;
    }
    return n;
}

static void test_damage_hit_and_combat_sdk(void)
{
    sh_script_engine eng = k_engine;
    sh_script_combat_engine ce = k_combat;

    /* Pure C preset lookup table checks */
    CHECK(!strcmp(sh_script_combat_archetype_decl("melee"), "damage/player/coop/loadout/fists"));
    CHECK(!strcmp(sh_script_combat_archetype_decl("HEAVY_MELEE"), "damage/player/coop/loadout/fists_berserk"));
    CHECK(!strcmp(sh_script_combat_archetype_decl("shotgun"), "damage/player/coop/loadout/combat_shotgun_mp_base"));
    CHECK(!strcmp(sh_script_combat_archetype_decl("bfg"), "damage/player/coop/loadout/bfg_mp_base"));
    CHECK(sh_script_combat_archetype_decl("nonexistent") == NULL);
    CHECK(!strcmp(sh_script_combat_gore_decl("chainsaw"), "gorebehavior/firearm/chainsaw"));
    CHECK(!strcmp(sh_script_combat_gore_decl("none"), ""));
    CHECK(sh_script_combat_gore_decl("nonexistent") == NULL);

    eng.ai_health = f_ai_health_combat;
    eng.touching_bounds = f_touching_combat;
    ce.actor_damage_ex = c_actor_damage_ex_rec;
    sh_script_api_set_engine(&eng);
    sh_script_combat_set_engine(&ce);

    /* 1. Native damage_hit + method form + overrides */
    memset(&g_last_hit_ex, 0, sizeof g_last_hit_ex);
    run("api = 1\n"
        "on.map_start(function()\n"
        "  local ai0 = ent(0)\n"
        "  local ply = ent(2)\n"
        "  local ok = ai0:damage_hit({\n"
        "    amount = 55,\n"
        "    archetype = 'heavy_melee',\n"
        "    attacker = ply,\n"
        "    dir = { 1, 0, 0 },\n"
        "    gore = 'chainsaw',\n"
        "    impulse = 600,\n"
        "    falter = 2.5,\n"
        "    force_gib = true,\n"
        "  })\n"
        "  assert(ok == true)\n"
        "  print('hit1_ok')\n"
        "end)\n");
    CHECK(has(log_now(), "hit1_ok"));
    CHECK(g_last_hit_ex.calls == 1);
    CHECK(g_last_hit_ex.victim == &g_ents[E_AI] && g_last_hit_ex.attacker == &g_ents[E_PLAYER]);
    CHECK(!strcmp(((fdecl *)g_last_hit_ex.decl)->name, "damage/player/coop/loadout/fists_berserk"));
    CHECK(g_last_hit_ex.hit.has_amount == 1 && fabsf(g_last_hit_ex.hit.amount - 55.0f) < 0.01f);
    CHECK(g_last_hit_ex.hit.has_gore == 1 && g_last_hit_ex.hit.gore_decl &&
          !strcmp(((fdecl *)g_last_hit_ex.hit.gore_decl)->name, "gorebehavior/firearm/chainsaw"));
    CHECK(g_last_hit_ex.hit.has_impulse == 1 && fabsf(g_last_hit_ex.hit.impulse - 600.0f) < 0.01f);
    CHECK(g_last_hit_ex.hit.has_falter == 1 && fabsf(g_last_hit_ex.hit.falter_scale - 2.5f) < 0.01f);
    CHECK(g_last_hit_ex.hit.has_force_gib == 1 && g_last_hit_ex.hit.force_gib == 1);
    CHECK(fabsf(g_ents[E_AI].cur - 45.0f) < 0.01f);

    /* 2. Method form with gore=false & falter=false suppression + custom damage with archetype threat base */
    memset(&g_last_hit_ex, 0, sizeof g_last_hit_ex);
    run("api = 1\n"
        "on.map_start(function()\n"
        "  local ai0 = ent(0)\n"
        "  assert(ai0:damage_hit({ amount = 20, archetype = 'shotgun', gore = false, falter = false }) == true)\n"
        "  assert(ai0:damage_hit({ damage = 'damage/rock', archetype = 'rocket', amount = 30 }) == true)\n"
        "  print('hit2_ok')\n"
        "end)\n");
    CHECK(has(log_now(), "hit2_ok"));
    CHECK(g_last_hit_ex.calls == 2);
    CHECK(!strcmp(((fdecl *)g_last_hit_ex.decl)->name, "mods/" SALT "/damage/rock"));
    CHECK(g_last_hit_ex.hit.threat_base_decl &&
          !strcmp(((fdecl *)g_last_hit_ex.hit.threat_base_decl)->name, "damage/player/coop/loadout/rocket_launcher_mp_base"));
    CHECK(fabsf(g_ents[E_AI].cur - 50.0f) < 0.01f);

    /* 3. require('combat') Lua SDK: archetypes, resolve_archetype, resolve_gore, damage_hit, cone_hits, swing */
    memset(&g_last_hit_ex, 0, sizeof g_last_hit_ex);
    run("api = 1\n"
        "local combat = require('combat')\n"
        "assert(combat.archetypes.melee == 'damage/player/coop/loadout/fists')\n"
        "assert(combat.resolve_archetype('SHOTGUN') == 'damage/player/coop/loadout/combat_shotgun_mp_base')\n"
        "assert(combat.resolve_archetype('damage/custom/x') == 'damage/custom/x')\n"
        "assert(combat.resolve_gore('none') == false)\n"
        "assert(combat.resolve_gore('chainsaw') == 'gorebehavior/firearm/chainsaw')\n"
        "on.map_start(function()\n"
        "  local ai0 = ent(0)\n"
        "  local ai1 = ent(1)\n"
        "  local ply = ent(2)\n"
        "  put(ply, 0, 0, 0, 0, 0, 0)\n"
        "  put(ai0, 50, 0, 0, 0, 0, 0)\n"
        "  put(ai1, 90, 10, 0, 0, 0, 0)\n"
        "  put(ent(3), -200, 0, 0, 0, 0, 0)\n"
        "  put(ent(4), -300, 0, 0, 0, 0, 0)\n"
        "  -- cone_hits from (0,0,0) facing +X should hit ai0 and ai1 (both within 45 deg), ignore ply\n"
        "  local cone = combat.cone_hits({0,0,0}, {1,0,0}, 120, 45, { ignore = ply })\n"
        "  assert(#cone == 2 and cone[1].entity == ai0 and cone[2].entity == ai1, 'cone_hits failed: ' .. #cone)\n"
        "  -- cone facing -X should hit nothing in front\n"
        "  local back = combat.cone_hits({0,0,0}, {-1,0,0}, 120, 45, { ignore = ply })\n"
        "  assert(#back == 0)\n"
        "  -- swing across [10,0,0]->[100,0,0] radius 25 hits ai0 then ai1, dedups with hit_set across frames\n"
        "  local seen = {}\n"
        "  local cb_count = 0\n"
        "  local hits = combat.swing(ply, {\n"
        "    start_pos = {10, 0, 0},\n"
        "    end_pos   = {100, 0, 0},\n"
        "    radius    = 25,\n"
        "    dir       = {1, 0, 0},\n"
        "    amount    = 35,\n"
        "    archetype = 'chainsaw',\n"
        "    gore      = 'chainsaw',\n"
        "    hit_set   = seen,\n"
        "    on_hit    = function(h, landed) if landed then cb_count = cb_count + 1 end end,\n"
        "  })\n"
        "  assert(#hits == 2 and hits[1].entity == ai0 and hits[2].entity == ai1, 'swing expected 2, got ' .. #hits)\n"
        "  assert(cb_count == 2)\n"
        "  -- Second frame of same swing with same hit_set hits 0 (deduplicated!)\n"
        "  local hits2 = combat.swing(ply, {\n"
        "    start_pos = {10, 0, 0},\n"
        "    end_pos   = {100, 0, 0},\n"
        "    radius    = 25,\n"
        "    dir       = {1, 0, 0},\n"
        "    amount    = 35,\n"
        "    archetype = 'chainsaw',\n"
        "    hit_set   = seen,\n"
        "  })\n"
        "  assert(#hits2 == 0, 'hit_set must suppress repeat hits')\n"
        "  print('combat_sdk_ok')\n"
        "end)\n");
    CHECK(has(log_now(), "combat_sdk_ok"));
    CHECK(g_last_hit_ex.calls == 2);
    CHECK(fabsf(g_ents[E_AI].cur - 65.0f) < 0.01f);
    CHECK(fabsf(g_ents[E_STOCK_AI].cur - 65.0f) < 0.01f);

    sh_script_api_set_engine(&k_engine);
    sh_script_combat_set_engine(&k_combat);
}

static struct {
    int decal_calls, decal_removed, decal_resets, last_cull, last_handle;
    sh_script_decal_params last_parms;
    float last_pos[3], last_normal[3];
    int burn_calls, last_burn_enable, last_burn_force_lower;
    float last_burn_intensity, last_burn_rate;
    void *last_burn_ai, *last_burn_attacker;
    int owner_calls;
    void *last_fx_ent, *last_fx_owner;
} g_fire_decal;

static int c_project_decal_rec(const void *mat, const float pos[3], const float normal[3],
                               const sh_script_decal_params *parms, int cull, int *out_handle)
{
    g_fire_decal.decal_calls++;
    g_fire_decal.last_cull = cull;
    g_fire_decal.last_parms = *parms;
    memcpy(g_fire_decal.last_pos, pos, 12);
    memcpy(g_fire_decal.last_normal, normal, 12);
    (void)mat;
    if (!cull && out_handle) *out_handle = 42;
    return 1;
}

static int c_remove_decal_rec(int handle)
{
    g_fire_decal.decal_removed++;
    g_fire_decal.last_handle = handle;
    return handle == 42;
}

static void c_decal_reset_rec(void)
{
    g_fire_decal.decal_resets++;
}

static int c_set_burn_rec(void *ai, int enable, float intensity, float rate, int force_lower, void *attacker)
{
    g_fire_decal.burn_calls++;
    g_fire_decal.last_burn_ai = ai;
    g_fire_decal.last_burn_enable = enable;
    g_fire_decal.last_burn_intensity = intensity;
    g_fire_decal.last_burn_rate = rate;
    g_fire_decal.last_burn_force_lower = force_lower;
    g_fire_decal.last_burn_attacker = attacker;
    return 1;
}

static int c_set_effect_owner_rec(void *fx_ent, void *owner)
{
    g_fire_decal.owner_calls++;
    g_fire_decal.last_fx_ent = fx_ent;
    g_fire_decal.last_fx_owner = owner;
    return 1;
}

static int c_stop_gore_fx_rec(void *ent)
{
    return ent == &g_ents[0];
}

static void test_decal_burn_owner(void)
{
    sh_script_combat_engine ce = k_combat;
    ce.project_decal = c_project_decal_rec;
    ce.remove_decal = c_remove_decal_rec;
    ce.decal_reset = c_decal_reset_rec;
    ce.set_burn = c_set_burn_rec;
    ce.stop_gore_fx = c_stop_gore_fx_rec;
    ce.set_effect_owner = c_set_effect_owner_rec;
    sh_script_combat_set_engine(&ce);

    memset(&g_fire_decal, 0, sizeof g_fire_decal);
    run("api = 1\n"
        "on.map_start(function()\n"
        "  local ai0 = ent(0)\n"
        "  local ply = ent(2)\n"
        "  local ok,h = render.project_decal('textures/scorch', {10, 20, 30}, {0, 0, 2}, {\n"
        "    size = 64, depth = 24, lifetime = 20, fade_out = 4,\n"
        "    emissive_lifetime = 3.5, emissive_tint = {1, 0.25, 0, 8},\n"
        "  })\n"
        "  assert(ok and h == 42, 'expected handle 42')\n"
        "  assert(render.remove_decal(h) == true)\n"
        "  local c = render.project_decal('textures/scorch', {1, 2, 3}, {1, 0, 0}, { size = {40, 80}, cull = true })\n"
        "  assert(c == true)\n"
        "  assert(ai0:set_burn(true, { intensity = 0.85, rate = -0.1, force_lower = true, attacker = ply }) == true)\n"
        "  assert(ai0:set_burn(false) == true)\n"
        "  assert(ply:set_burn(true) == false)\n"
        "  assert(ai0:stop_gore_fx() == true and ply:stop_gore_fx() == false)\n"
        "  local fx = render.play_effect('fx/rock_burst', {10, 20, 0}, { owner = ply })\n"
        "  assert(fx ~= nil)\n"
        "  print('decal_burn_owner_ok')\n"
        "end)\n");
    CHECK(has(log_now(), "decal_burn_owner_ok"));
    CHECK(g_fire_decal.decal_calls == 2);
    CHECK(g_fire_decal.decal_removed == 1 && g_fire_decal.last_handle == 42);
    CHECK(g_fire_decal.last_cull == 1);
    CHECK(fabsf(g_fire_decal.last_parms.size[0] - 40.0f) < 0.01f && fabsf(g_fire_decal.last_parms.size[1] - 80.0f) < 0.01f);
    CHECK(fabsf(g_fire_decal.last_normal[0] - 1.0f) < 0.001f);
    CHECK(g_fire_decal.burn_calls == 2 && g_fire_decal.last_burn_enable == 0 && g_fire_decal.last_burn_ai == &g_ents[E_AI]);
    CHECK(g_fire_decal.owner_calls == 1 && g_fire_decal.last_fx_owner == &g_ents[E_PLAYER]);
    sh_script_combat_reset();
    CHECK(g_fire_decal.decal_resets >= 1);

    refused("api = 1\non.map_start(function()\n  render.project_decal('textures/scorch', {0,0,0}, {0,0,0})\nend)\n",
            "3", "\"project_decal\" needs a non-zero normal vector");
    refused("api = 1\non.map_start(function()\n  ent(0):set_burn(true, 1.5)\nend)\n",
            "3", "\"set_burn\" needs intensity between 0 and 1");

    sh_script_combat_set_engine(&k_combat);
}

static void test_client_realm_combat_refusals(void)
{
    sh_script_set_realm(SH_API_REALM_CLIENT);
    run("api = 1\n"
        "on.map_start(function()\n"
        "  local ai0 = ent(0)\n"
        "  local ply = ent(2)\n"
        "  local proj = ent(add_projectile(100, 0, 50, 100, 0, 0))\n"
        "  local function expect_host_only(name, fn)\n"
        "    local ok, err = pcall(fn)\n"
        "    assert(not ok, 'expected client refusal for ' .. name)\n"
        "    local want = '\"' .. name .. '\" runs on the host; this peer is a client'\n"
        "    assert(string.find(tostring(err), want, 1, true), 'bad error for ' .. name .. ': ' .. tostring(err))\n"
        "  end\n"
        "  -- All 6 previously-leaking FX/EMP mutators + all 7 damage mutators MUST refuse on client\n"
        "  expect_host_only('start_fx', function() ai0:start_fx('FX_BURN_1_START') end)\n"
        "  expect_host_only('start_fx', function() ai0:start_fx('FX_BURN_1_START') end)\n"
        "  expect_host_only('stop_gore_fx', function() ai0:stop_gore_fx() end)\n"
        "  expect_host_only('stop_fx', function() ai0:stop_fx('FX_BURN_1_START') end)\n"
        "  expect_host_only('emp_stun', function() ai0:emp_stun(true) end)\n"
        "  expect_host_only('emp_stun', function() ai0:emp_stun(true) end)\n"
        "  expect_host_only('render.hitscan', function() render.hitscan(nil,{0,0,0}, {1,0,0}, 'dmg/test') end)\n"
        "  expect_host_only('weapon.radius_damage', function() weapon.radius_damage({0,0,0}, 'dmg/test') end)\n"
        "  expect_host_only('damage', function() ai0:damage('dmg/test') end)\n"
        "  expect_host_only('damage', function() ai0:damage('dmg/test') end)\n"
        "  expect_host_only('damage_hit', function() ai0:damage_hit({ amount = 10 }) end)\n"
        "  expect_host_only('damage_hit', function() ai0:damage_hit({ amount = 10 }) end)\n"
        "  expect_host_only('explode', function() proj:explode() end)\n"
        "  -- Declarative client_callable read-only queries MUST remain allowed on client\n"
        "  local _ = ai0:pain()\n"
        "  local _2 = ai0:can_see_from(ply, 'eye')\n"
        "  local _3 = ai0:tag('muzzle')\n"
        "  print('client_combat_realm_ok')\n"
        "end)\n");
    CHECK(has(log_now(), "client_combat_realm_ok"));
    sh_script_map_end();
    sh_script_set_realm(SH_API_REALM_SERVER);
}

static void setup_combat_fixture(void)
{
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "ent", t_ent);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "add_projectile", t_add_projectile);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "put", t_put);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "post_credited", post_credited);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "post_player_launch", post_player_launch);
    sh_script_api_set_engine(&k_engine);
    sh_script_api_install(NULL, 0, NULL);
    ph_register_math();
    sh_script_combat_set_engine(&k_combat);
    sh_script_combat_register();
    sh_script_handles_set_resolver(h_resolve);
}

int main(void)
{
    setup_combat_fixture();
    sh_script_combat_register();   /* idempotent */
    test_damage();
    test_actor_damage();
    test_damage_landed();
    test_damage_hit_and_combat_sdk();
    test_decal_burn_owner();
    test_client_realm_combat_refusals();
    test_hitscan_radius();
    test_effects();
    test_sdk_calls();
    test_fx_hard_stops();
    test_fx_model_birth();
    test_draw_ribbon();
    test_twitch_response();
    test_ragdoll_on_next_damage();
    test_tag_pain_sight();
    test_tags();
    test_summons();
    test_fire();
    test_launch();
    test_stock_launch();
    test_weapon_projectile();
    test_gravity();
    test_incoming();
    test_refusals();
    test_hook_records();
    test_death_before_removal();
    test_credited_hit();
    test_projectiles_held();
    test_records();
    sh_script_map_end();
    CHECK(sh_script_bytes_in_use() == 0);
    printf(g_fail ? "script_api_combat_test: FAILED\n" : "script_api_combat_test: ok\n");
    return g_fail;
}
