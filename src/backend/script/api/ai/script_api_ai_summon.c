/* Spawn a mod's AI on its summoner's team through DOOM's dropEntity event. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "../../script_api_common.h"
#include "script_summon.h"

static int unavailable(lua_State *L, const char *why)
{
    lua_pushnil(L);
    lua_pushstring(L, why);
    return 2;
}

static int option(lua_State *L, int index, const char *name, int fallback)
{
    if (lua_isnoneornil(L, index)) return fallback;
    if (!lua_isboolean(L, index)) sh_script_refuse(L, "\"summon\" needs true or false for %s", name);
    return lua_toboolean(L, index);
}

static int attachment(const sh_script_engine *e, void *owner, const char *tag, float pos[3], float axis[9], int *joint)
{
    sh_script_earg a = sh_script_earg_text('s', tag), r;
    double pitch, yaw, roll, sp, cp, sy, cy, sr, cr;
    const double rad = 0.017453292519943295;
    if (e->tag_pose && e->tag_pose(owner, tag, pos, axis, joint) == 1) return *joint >= 0;
    if (!sh_script_api_event(owner, "getJointHandle", &a, 1, &r) || r.type != 'i' || r.i < 0) return 0;
    *joint = r.i;
    a = sh_script_earg_int(*joint);
    if (!sh_script_api_event(owner, "getJointPos", &a, 1, &r) || r.type != 'v') return 0;
    memcpy(pos, r.v, sizeof r.v);
    if (!sh_script_api_event(owner, "getJointAngle", &a, 1, &r) || r.type != 'v') return 0;
    pitch = r.v[0] * rad; yaw = r.v[1] * rad; roll = r.v[2] * rad;
    sp = sin(pitch); cp = cos(pitch); sy = sin(yaw); cy = cos(yaw); sr = sin(roll); cr = cos(roll);
    axis[0] = (float)(cp * cy); axis[1] = (float)(cp * sy); axis[2] = (float)-sp;
    axis[3] = (float)(sr * sp * cy - cr * sy); axis[4] = (float)(sr * sp * sy + cr * cy); axis[5] = (float)(sr * cp);
    axis[6] = (float)(cr * sp * cy + sr * sy); axis[7] = (float)(cr * sp * sy - sr * cy); axis[8] = (float)(cr * cp);
    return 1;
}

/* Compare spawn generations across the synchronous event, including allocations in recycled slots. */
static uint32_t *slot_buffer(lua_State *L, int slots)
{
    size_t bytes = (size_t)slots * 2 * sizeof(uint32_t);
    uint32_t *out;
    lua_getfield(L, LUA_REGISTRYINDEX, "sh.summon.slots");
    if (lua_isuserdata(L, -1) && lua_rawlen(L, -1) == bytes) return (uint32_t *)lua_touserdata(L, -1);
    lua_pop(L, 1);
    out = (uint32_t *)lua_newuserdatauv(L, bytes, 0);
    lua_pushvalue(L, -1);
    lua_setfield(L, LUA_REGISTRYINDEX, "sh.summon.slots");
    return out;
}

static int bindings(lua_State *L)
{
    if (!luaL_getsubtable(L, LUA_REGISTRYINDEX, "sh.summon.bindings")) {
        lua_newtable(L);
        lua_pushliteral(L, "k");
        lua_setfield(L, -2, "__mode");
        lua_setmetatable(L, -2);
    }
    return lua_gettop(L);
}

static int master(const sh_script_engine *e, void *child, void **out)
{
    sh_script_earg r;
    if (!sh_script_api_event(child, "getBindMaster", NULL, 0, &r) || r.type != 'e') return 0;
    *out = e->resolve((uint32_t)r.i);
    return 1;
}

static void discard(void *child)
{
    if (!sh_script_api_post(child, "remove", NULL, 0)) sh_script_api_event(child, "remove", NULL, 0, NULL);
}

static int rolled_back(lua_State *L, void *child, const char *why)
{
    if (child) discard(child);
    return unavailable(L, why);
}

static const char *inherit_affiliation(const sh_script_engine *e, void *child, const sh_script_affiliation *owner)
{
    sh_script_affiliation current;
    if (!e->affiliation(child, &current)) return "DOOM could not read the summoned actor's affiliation.";
    if (current.team != owner->team) return "DOOM assigned the summoned actor a different team.";
    if (current.faction_decl == owner->faction_decl && current.graph_name == owner->graph_name) return NULL;

    if (current.faction_decl != owner->faction_decl) {
        sh_script_earg faction = {0};
        if (!owner->faction_decl) return "The summoner has no faction declaration to give the new actor.";
        faction.type = 'd';
        faction.p = owner->faction_decl;
        if (!sh_script_api_event(child, "swapFaction", &faction, 1, NULL))
            return "DOOM could not apply the summoner's faction declaration.";
    }
    if (current.graph_name != owner->graph_name &&
        (!e->set_faction_name || !e->set_faction_name(child, owner->graph_name)))
        return "DOOM could not apply the summoner's social faction.";
    if (!e->affiliation(child, &current)) return "DOOM could not verify the summoned actor's affiliation.";
    if (current.team != owner->team) return "The summoned actor changed team during faction assignment.";
    if (current.faction_decl != owner->faction_decl) return "The summoned actor kept a different faction declaration.";
    if (current.graph_name != owner->graph_name) return "The summoned actor kept a different social faction.";
    return NULL;
}

static int l_summon(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    const char *def = sh_script_check_name(L, 2, "summon", 0, NULL);
    const char *tag = sh_script_api_check_text(L, 3, "summon", "the tag or joint name", SH_SCRIPT_TEXT_ANY);
    int bind = option(L, 4, "bind", 0), use_axis = option(L, 5, "useTagAxis", 1);
    int i, slots, matches = 0, changed = 0, mod = -1, full = 0, joint = -1, table, dropped, observed;
    uint32_t child_id = SH_SCRIPT_SPAWN_ID_NONE;
    sh_script_handle owner_h, child_h;
    void *owner = sh_script_api_entity(L, 1, "summon", &owner_h), *child = NULL, *decl, *bound;
    sh_script_affiliation affiliation;
    const char *why;
    float pos[3], axis[9], offset[3];
    uint32_t *before, *after;
    sh_script_earg a[6] = {0};

    if (!owner) return unavailable(L, "The summoner is no longer in the map.");
    if (!sh_script_api_owns(L, owner_h)) return unavailable(L, "This mod does not own the summoner.");
    if (sh_script_api_kind(owner) != SH_SCRIPT_KIND_AI) return unavailable(L, "The summoner is not an AI actor.");
    if (!e || !e->slots || !e->spawn_ids || !e->slot_spawn_id || !e->resolve || !e->entity_def ||
        !e->affiliation || !e->place || !e->axis || !e->bounds_center || !e->decl)
        return unavailable(L, "DOOM's summon services are unavailable.");
    decl = e->decl("entityDef", def);
    if (!decl) return unavailable(L, "The summoned entity definition is unavailable.");
    why = sh_script_api_spawn_refusal(decl);
    if (why) return unavailable(L, why);
    if (!sh_script_api_shared_actor(owner)) return unavailable(L, "The summoner is not shared with the session.");
    if (!attachment(e, owner, tag, pos, axis, &joint))
        return unavailable(L, "The summoner's attachment has no current pose.");
    if (!use_axis && !e->axis(owner, axis)) return unavailable(L, "DOOM could not read the summoner's facing.");
    if (!e->affiliation(owner, &affiliation)) return unavailable(L, "DOOM could not read the summoner's affiliation.");
    if (!e->bounds_center(owner, offset)) return unavailable(L, "DOOM could not read the summoner's bounds.");
    slots = e->slots();
    if (slots <= 0) return unavailable(L, "No map is running.");
    sh_script_api_check_room(L, "summon");
    table = bindings(L);
    before = slot_buffer(L, slots);
    after = before + slots;
    if (!e->spawn_ids(before, slots)) return unavailable(L, "DOOM's entity list is unavailable.");
    for (i = 0; i < 3; ++i) offset[i] = pos[i] - offset[i];
    a[0].type = 'd'; a[0].p = decl;
    a[1].type = 'E'; /* The source actor places the child without throwing it at a user. */
    a[2] = sh_script_earg_vec(offset);
    a[3] = sh_script_earg_int(-1);
    a[4] = sh_script_earg_int(0);
    a[5] = sh_script_earg_int(affiliation.team);
    dropped = sh_script_api_event(owner, "dropEntity", a, 6, NULL);
    observed = e->spawn_ids(after, slots);
    if (!observed) {
        for (i = 0; i < slots; ++i) after[i] = e->slot_spawn_id(i);
    }
    for (i = 0; i < slots; ++i) {
        void *obj, *actual;
        if (before[i] == after[i] || after[i] == SH_SCRIPT_SPAWN_ID_NONE || !(obj = e->resolve(after[i]))) continue;
        ++changed;
        actual = e->entity_def(obj);
        if (actual == decl || (!actual && sh_script_handle_has_def(sh_script_handles_find(after[i], NULL), def))) {
            if (++matches == 1) { child = obj; child_id = after[i]; }
            else discard(obj);
        }
    }
    if (!dropped) return rolled_back(L, child, "DOOM could not dispatch dropEntity on the summoner.");
    if (!observed) return rolled_back(L, child, "DOOM could not read its entity list after the summon.");
    if (!child) return unavailable(L, changed ? "None of the new entities matched the requested definition."
                                              : "DOOM did not create a surviving entity for the summon.");
    if (matches > 1) return rolled_back(L, child, "DOOM created more than one actor with the requested definition.");
    if (!sh_script_api_shared_actor(child)) return rolled_back(L, child, "The summoned actor is not shared with the session.");
    if (sh_script_api_kind(child) != SH_SCRIPT_KIND_AI) return rolled_back(L, child, "The summoned entity is not an AI actor.");
    child_h = sh_script_handles_find(child_id, &mod);
    if ((!child_h || mod == SH_SCRIPT_HANDLE_FOREIGN) && e->record_spawn)
        child_h = e->record_spawn(child, child_id, &full);
    if (full) return rolled_back(L, child, "SnapMap+ ran out of memory recording the summoned actor.");
    if (!child_h || sh_script_handle_mod(child_h) < 0)
        return rolled_back(L, child, "The summoned actor's declaration did not register a script owner.");
    if (!sh_script_api_owns(L, child_h)) return rolled_back(L, child, "The summoned actor belongs to another mod.");
    why = inherit_affiliation(e, child, &affiliation);
    if (why) return rolled_back(L, child, why);
    if (!e->place(child, pos, axis)) return rolled_back(L, child, "DOOM could not place the summoned actor at the attachment.");
    a[0] = sh_script_earg_entity(owner);
    if (!sh_script_api_event(child, "setOwner", a, 1, NULL))
        return rolled_back(L, child, "DOOM could not set the summoned actor's collision owner.");
    if (bind) {
        a[1] = sh_script_earg_int(joint);
        a[2] = sh_script_earg_int(1); /* BIND_ORIENTED, preserving the tag's offset from its joint. */
        if (!sh_script_api_event(child, "bindToJointFlags", a, 3, NULL))
            return rolled_back(L, child, "DOOM could not bind the summoned actor to the joint.");
        if (!master(e, child, &bound)) return rolled_back(L, child, "DOOM could not read the summoned actor's binding.");
        if (!bound) return rolled_back(L, child, "The summoned actor remained unbound after the joint bind.");
        if (bound != owner) return rolled_back(L, child, "The summoned actor was bound to a different entity.");
    }
    sh_script_push_entity(L, child_h);
    if (bind) {
        lua_pushvalue(L, -1);
        lua_pushinteger(L, owner_h);
        lua_rawset(L, table);
    }
    return 1;
}

static int l_release(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    sh_script_handle child_h;
    void *child = sh_script_api_entity(L, 1, "release_summon", &child_h), *bound = NULL;
    int table = bindings(L), ok = 0;
    sh_script_handle parent;
    lua_pushvalue(L, 1);
    lua_rawget(L, table);
    parent = (sh_script_handle)lua_tointeger(L, -1);
    if (parent && child && sh_script_api_owns(L, child_h) && e && e->resolve && master(e, child, &bound)) {
        if (!bound) ok = 1;
        else if (bound == sh_script_handle_entity(parent)) {
            ok = sh_script_api_event(child, "unbind", NULL, 0, NULL) && master(e, child, &bound) && !bound;
        }
    }
    if (ok || !child) { lua_pushvalue(L, 1); lua_pushnil(L); lua_rawset(L, table); }
    lua_pushboolean(L, ok);
    return 1;
}

#include "script_api_ai_summon.gen.h"

void sh_script_summon_register(void)
{
    sh_script_api_add_rows(k_api_ai_summon, K_API_AI_SUMMON_COUNT);
}
