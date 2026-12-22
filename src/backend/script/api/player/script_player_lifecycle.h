/* Player sites require both before and after phases, or an indirect receiver.
 * Keep the exact native signatures here and the placement data in hooks/player.json. */
#ifndef SH_SCRIPT_PLAYER_LIFECYCLE_H
#define SH_SCRIPT_PLAYER_LIFECYCLE_H
#include "../weapon/script_api_weapon.h"
#include "../../../player_hud.h"

static struct {
    uint32_t id;
    int valid;
} spawn_seen[PLAYER_SLOTS];

static int watching_player(int kind)
{
    return sh_script_on_owner_thread() && sh_script_hook_active(kind) &&
           sh_script_realm() != SH_API_REALM_CLIENT;
}

static void report_spawn(void *player, int finalized, int flag)
{
    sh_player_event ev = { player };
    uint32_t id = spawn_id_of_player(player);
    unsigned slot = id % PLAYER_SLOTS;
    if (id == SH_SCRIPT_SPAWN_ID_NONE) return;
    ev.first = !spawn_seen[slot].valid || spawn_seen[slot].id != id;
    if (!ev.first && !finalized) return;
    spawn_seen[slot].id = id;
    spawn_seen[slot].valid = 1;
    ev.flag_a = finalized ? flag : -1;
    ev.count = *(const int *)((const uint8_t *)player + 0x27d70);
    sh_script_player_event(SH_SCRIPT_HOOK_PLAYER_SPAWN, &ev);
}

/* Initial placement can precede script registration and does not always
 * pass through RespawnFinalize. A full spawn id distinguishes a new join. */
static void initial_players(void)
{
    const sh_script_engine *e = sh_script_api_engine();
    if (!watching_player(SH_SCRIPT_HOOK_PLAYER_SPAWN) || !e || !e->resolve || !e->slot_spawn_id) return;
    int limit = e->slots ? e->slots() : PLAYER_SLOTS;
    for (int i = 0; i < PLAYER_SLOTS && i < limit; i++) {
        uint32_t id = e->slot_spawn_id(i);
        if (id == SH_SCRIPT_SPAWN_ID_NONE || id == SH_SCRIPT_SPAWN_ID_WORLD) continue;
        if (spawn_seen[i].valid && spawn_seen[i].id == id) continue;
        void *player = e->resolve(id);
        if (sh_script_api_kind(player) == SH_SCRIPT_KIND_PLAYER) report_spawn(player, 0, 0);
    }
}

static void respawn(void *player, unsigned char flag)
{
    typedef void (*fn)(void *, unsigned char);
    ((fn)sh_hook_site_original(SH_API_SITE_PLAYER_RESPAWN, NULL))(player, flag);
    sh_skin_spawn(player);
    sh_player_hud_spawn(player);
    if (watching_player(SH_SCRIPT_HOOK_PLAYER_SPAWN)) report_spawn(player, 1, flag);
}

int sh_skin_watch_respawn(void)
{
    return sh_hook_site_place_with(SH_API_SITE_PLAYER_RESPAWN, respawn);
}

/* The first word of an idManagedClassPtr is its spawn id. Resolve it again
 * instead of retaining a cached engine pointer across a script callback. */
static void *player_reference(const void *player, size_t offset)
{
    const sh_script_engine *e = sh_script_api_engine();
    uint32_t id = *(const uint32_t *)((const uint8_t *)player + offset);
    return e && e->resolve && id != SH_SCRIPT_SPAWN_ID_NONE ? e->resolve(id) : NULL;
}

static unsigned char use_focus(void *player)
{
    typedef unsigned char (*fn)(void *);
    fn orig = (fn)sh_hook_site_original(SH_API_SITE_PLAYER_USE, NULL);
    sh_player_event ev = { player };
    if (!watching_player(SH_SCRIPT_HOOK_BEFORE_PLAYER_USE) && !watching_player(SH_SCRIPT_HOOK_PLAYER_USE))
        return orig(player);
    const sh_script_engine *e = sh_script_api_engine();
    uint32_t target = *(const uint32_t *)((const uint8_t *)player + 0x27dc0);
    ev.other = e && e->resolve && target != SH_SCRIPT_SPAWN_ID_NONE ? e->resolve(target) : NULL;
    if (sh_script_player_event(SH_SCRIPT_HOOK_BEFORE_PLAYER_USE, &ev)) return 0;
    unsigned char used = orig(player);
    if (used) {
        /* The interaction may clear focus or remove its target. */
        if (ev.other) ev.other = e->resolve(target);
        sh_script_player_event(SH_SCRIPT_HOOK_PLAYER_USE, &ev);
    }
    return used;
}

static uint64_t player_jump(uint32_t id)
{
    typedef uint64_t (*fn)(uint32_t);
    uint64_t result = ((fn)sh_hook_site_original(SH_API_SITE_PLAYER_JUMP, NULL))(id);
    if (watching_player(SH_SCRIPT_HOOK_PLAYER_JUMP)) {
        const sh_script_engine *e = sh_script_api_engine();
        sh_player_event ev = { e && e->resolve ? e->resolve(id) : NULL };
        if (sh_script_api_kind(ev.player) == SH_SCRIPT_KIND_PLAYER)
            sh_script_player_event(SH_SCRIPT_HOOK_PLAYER_JUMP, &ev);
    }
    return result;
}

static const char *inventory_name(const void *decl)
{
    return decl ? *(const char *const *)((const uint8_t *)decl + 8) : NULL;
}

static unsigned char equipment(unsigned site, void *player, void *decl, const char *action)
{
    typedef unsigned char (*fn)(void *, void *);
    fn orig = (fn)sh_hook_site_original(site, NULL);
    if (!watching_player(SH_SCRIPT_HOOK_BEFORE_PLAYER_EQUIPMENT) &&
        !watching_player(SH_SCRIPT_HOOK_PLAYER_EQUIPMENT)) return orig(player, decl);
    sh_player_event ev = { player, NULL, inventory_name(decl), action };
    if (sh_script_player_event(SH_SCRIPT_HOOK_BEFORE_PLAYER_EQUIPMENT, &ev)) return 0;
    unsigned char ok = orig(player, decl);
    if (ok) sh_script_player_event(SH_SCRIPT_HOOK_PLAYER_EQUIPMENT, &ev);
    return ok;
}

static unsigned char use_equipment(void *player, void *decl)
{
    return equipment(SH_API_SITE_PLAYER_EQUIP, player, decl, "use");
}

static unsigned char pickup_equipment(void *player, void *decl)
{
    return equipment(SH_API_SITE_PLAYER_PICKUP, player, decl, "pickup");
}

static void inventory_change(void *player, void *item, const char *action, int count, int a, int b)
{
    if (item && watching_player(SH_SCRIPT_HOOK_PLAYER_INVENTORY)) {
        void *decl = *(void **)((uint8_t *)item + 0x30);
        sh_player_event ev = { player, NULL, inventory_name(decl), action, count, 0, a, b };
        sh_script_player_event(SH_SCRIPT_HOOK_PLAYER_INVENTORY, &ev);
    }
}

static void inventory_added(void *player, void *item, int count, unsigned char a, unsigned char b)
{
    typedef void (*fn)(void *, void *, int, unsigned char, unsigned char);
    inventory_change(player, item, "added", count, a, b);
    ((fn)sh_hook_site_original(SH_API_SITE_PLAYER_ADDED, player))(player, item, count, a, b);
}

static void inventory_removed(void *player, void *item)
{
    typedef void (*fn)(void *, void *);
    inventory_change(player, item, "removed", 0, -1, -1);
    ((fn)sh_hook_site_original(SH_API_SITE_PLAYER_REMOVED, player))(player, item);
}

/* mostRecentSyncEntity is the interaction itself. EndSync walks its
 * activeParticipants list, whose entries begin with a managed actor id. */
static void *sync_partner(void *player, void *sync)
{
    if (!sync) return NULL;
    const uint8_t *list = (const uint8_t *)sync + 0x4508;
    const uint8_t *entries = *(const uint8_t *const *)list;
    int count = *(const int *)(list + 8);
    for (int i = 0; entries && i < count; ++i) {
        void *actor = player_reference(entries, (size_t)i * 0xe0);
        if (actor && actor != player) return actor;
    }
    return NULL;
}

static void start_sync(void *player, void *sync, void *data)
{
    typedef void (*fn)(void *, void *, void *);
    ((fn)sh_hook_site_original(SH_API_SITE_PLAYER_START_SYNC, player))(player, sync, data);
    if (watching_player(SH_SCRIPT_HOOK_SYNC_START)) {
        sh_player_event ev = { player, sync_partner(player, sync) };
        ev.sync = sync;
        sh_script_player_event(SH_SCRIPT_HOOK_SYNC_START, &ev);
    }
}

static void end_sync(void *player, unsigned char a, unsigned char b)
{
    typedef void (*fn)(void *, unsigned char, unsigned char);
    if (watching_player(SH_SCRIPT_HOOK_SYNC_END)) {
        sh_player_event ev = { player };
        ev.sync = player_reference(player, 0xda38);
        ev.other = sync_partner(player, ev.sync);
        ev.flag_a = a;
        ev.flag_b = b;
        sh_script_player_event(SH_SCRIPT_HOOK_SYNC_END, &ev);
    }
    ((fn)sh_hook_site_original(SH_API_SITE_PLAYER_END_SYNC, player))(player, a, b);
}

static const struct {
    int kind;
    unsigned site;
    void *trampoline;
} lifecycle[] = {
    { SH_SCRIPT_HOOK_PLAYER_SPAWN, SH_API_SITE_PLAYER_RESPAWN, respawn },
    { SH_SCRIPT_HOOK_BEFORE_PLAYER_USE, SH_API_SITE_PLAYER_USE, use_focus },
    { SH_SCRIPT_HOOK_PLAYER_USE, SH_API_SITE_PLAYER_USE, use_focus },
    { SH_SCRIPT_HOOK_PLAYER_JUMP, SH_API_SITE_PLAYER_JUMP, player_jump },
    { SH_SCRIPT_HOOK_BEFORE_PLAYER_EQUIPMENT, SH_API_SITE_WEAPON_THROW_ITEM, sh_script_weapon_throw },
    { SH_SCRIPT_HOOK_PLAYER_EQUIPMENT, SH_API_SITE_WEAPON_THROW_ITEM, sh_script_weapon_throw },
    { SH_SCRIPT_HOOK_BEFORE_PLAYER_EQUIPMENT, SH_API_SITE_PLAYER_EQUIP, use_equipment },
    { SH_SCRIPT_HOOK_BEFORE_PLAYER_EQUIPMENT, SH_API_SITE_PLAYER_PICKUP, pickup_equipment },
    { SH_SCRIPT_HOOK_PLAYER_EQUIPMENT, SH_API_SITE_PLAYER_EQUIP, use_equipment },
    { SH_SCRIPT_HOOK_PLAYER_EQUIPMENT, SH_API_SITE_PLAYER_PICKUP, pickup_equipment },
    { SH_SCRIPT_HOOK_PLAYER_INVENTORY, SH_API_SITE_PLAYER_ADDED, inventory_added },
    { SH_SCRIPT_HOOK_PLAYER_INVENTORY, SH_API_SITE_PLAYER_REMOVED, inventory_removed },
    { SH_SCRIPT_HOOK_SYNC_START, SH_API_SITE_PLAYER_START_SYNC, start_sync },
    { SH_SCRIPT_HOOK_SYNC_END, SH_API_SITE_PLAYER_END_SYNC, end_sync }
};

static const char *place_lifecycle(int kind)
{
    for (size_t i = 0; i < sizeof lifecycle / sizeof *lifecycle; i++)
        if (kind == lifecycle[i].kind && !sh_hook_site_place_with(lifecycle[i].site, lifecycle[i].trampoline))
            return sh_hook_site_why(lifecycle[i].site);
    return NULL;
}

static void register_lifecycle(void)
{
    for (size_t i = 0; i < sizeof lifecycle / sizeof *lifecycle; i++) {
        sh_hook_site_use(lifecycle[i].site, lifecycle[i].kind);
        sh_script_set_hook_place(lifecycle[i].kind, place_lifecycle);
        sh_script_set_hook_idle(lifecycle[i].kind, sh_hook_sites_idle);
    }
    sh_script_api_add_ticker(initial_players);
}

#endif
