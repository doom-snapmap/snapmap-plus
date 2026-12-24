/* The catalog owns its strings. A sheet and a Play each take one snapshot,
 * so an index refresh cannot invalidate either a menu label or a live key. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include "player_skin.h"
#include "modserve.h"
#include "config_json.h"
#include "../common/text.h"

void sh_skin_list_free(sh_skin_list *list)
{
    for (size_t i = 0; i < list->count; i++) {
        free(list->items[i].name);
        free(list->items[i].hands);
        free(list->items[i].body);
    }
    free(list->items);
    memset(list, 0, sizeof *list);
}

int sh_skin_find(const sh_skin_list *list, const char *key, const char *salt)
{
    if (!key || !*key) return -1;
    char full[SH_SKIN_KEY_CAP];
    if (sh_skin_stock(key) < 0 && strncmp(key, "mods/", 5)) {
        if (!salt || !*salt) return -1;
        if (!strncmp(key, SH_SKIN_PATH, sizeof SH_SKIN_PATH - 1)) key += sizeof SH_SKIN_PATH - 1;
        if (snprintf(full, sizeof full, "mods/%s/" SH_SKIN_PATH "%s", salt, key) >= (int)sizeof full) return -1;
        key = full;
    }
    for (size_t i = 0; i < list->count; i++)
        if (!strcmp(key, list->items[i].key)) return (int)i;
    return -1;
}

static void add_skin(void *context, const char *salt, const char *id, const char *name,
                     const char *hands, const char *body, int mesh, int fallback)
{
    sh_skin_list *list = context;
    sh_skin skin = {0};
    if (salt) {
        if (strlen(salt) >= sizeof skin.salt ||
            snprintf(skin.key, sizeof skin.key, "mods/%s/" SH_SKIN_PATH "%s", salt, id) >= (int)sizeof skin.key) return;
        strcpy_s(skin.salt, sizeof skin.salt, salt);
        snprintf(skin.tag, sizeof skin.tag, "#str_sh_skin_%s_%s", salt, id);
    } else {
        strcpy_s(skin.key, sizeof skin.key, id);
        snprintf(skin.tag, sizeof skin.tag, "#str_sh_skin_%s", id);
    }
    if (sh_skin_find(list, skin.key, NULL) >= 0) return;
    sh_skin *items = realloc(list->items, (list->count + 1) * sizeof *items);
    if (!items) return;
    list->items = items;
    skin.name = sh_text(name);
    skin.hands = sh_text(hands);
    skin.body = sh_text(body);
    skin.mesh = mesh;
    skin.fallback = fallback < 0 ? 0 : fallback;
    if (!skin.name || (hands && !skin.hands) || (body && !skin.body)) {
        free(skin.name); free(skin.hands); free(skin.body);
        return;
    }
    items[list->count++] = skin;
}

static int skin_order(const void *left, const void *right)
{
    const sh_skin *a = left, *b = right;
    int cmp = _stricmp(a->name, b->name);
    return cmp ? cmp : strcmp(a->key, b->key);
}

void sh_skin_list_read(sh_skin_list *list, int active)
{
    sh_skin_list_free(list);
    for (int i = 0; i < SH_SKIN_STOCK; i++) {
        add_skin(list, NULL, sh_skin_keys[i], sh_skin_titles[i], NULL, NULL, 0, i);
        if (list->count != (size_t)i + 1) { sh_skin_list_free(list); return; }
    }
    sh_modserve_each_skin(active, add_skin, list);
    if (list->count > SH_SKIN_STOCK)
        qsort(list->items + SH_SKIN_STOCK, list->count - SH_SKIN_STOCK, sizeof *list->items, skin_order);
}

char *sh_skin_schemas(char *schemas)
{
    sh_skin_list list = {0};
    sh_text_buf out = {0};
    sh_skin_list_read(&list, 0);
    sh_text_append_str(&out, "{\"" SH_SKIN_TILE "\":{\"label\":\"Player Skin\",\"properties\":["
        "{\"key\":\"" SH_SKIN_FIELD "\",\"label\":\"Skin\",\"type\":\"enum\",\"defaultValue\":\"default\",\"options\":[");
    for (size_t i = 0; i < list.count; i++) {
        const sh_skin *s = &list.items[i];
        sh_text_append_str(&out, i ? ",{\"value\":" : "{\"value\":");
        sh_json_append_quoted(&out, s->key, strlen(s->key));
        sh_text_append_str(&out, ",\"label\":");
        sh_json_append_quoted(&out, s->name, strlen(s->name));
        sh_text_append_str(&out, "}");
    }
    sh_text_append_str(&out, "]},{\"key\":\"" SH_SKIN_SPAWN "\",\"label\":\"Apply On Spawn\","
                             "\"type\":\"bool\",\"defaultValue\":false}]}");
    if (schemas && schemas[0] == '{' && schemas[1] && schemas[1] != '}') {
        sh_text_append_str(&out, ",");
        sh_text_append_str(&out, schemas + 1);
    } else sh_text_append_str(&out, "}");
    sh_skin_list_free(&list);
    if (out.oom) { free(out.p); return schemas; }
    free(schemas);
    return out.p;
}

int sh_skin_pin(const char *def)
{
    if (!def) return 0;
    if (!_stricmp(def, SH_SKIN_TILE "/apply")) return 1;
    if (!_stricmp(def, SH_SKIN_TILE "/all")) return 2;
    if (!_stricmp(def, SH_SKIN_TILE "/reset")) return 3;
    return 0;
}

static SRWLOCK catalog_lock = SRWLOCK_INIT;
static sh_skin_list available;
const sh_skin_list *sh_skin_available(void) { return &available; }

int sh_skin_is_hands(const char *model)
{
    int found = 0;
    AcquireSRWLockShared(&catalog_lock);
    if (model) for (size_t i = SH_SKIN_STOCK; i < available.count; i++) {
        const char *fp = available.items[i].hands;
        if (fp && !_stricmp(fp, model)) { found = 1; break; }
    }
    ReleaseSRWLockShared(&catalog_lock);
    return found;
}

#include "backend_log.h"
#include "engine_globals.h"
#include "hook.h"
#include "patch.h"
#include "signatures.h"
#include "script/script_hooks.h"
#include "script/script_api_common.h"
#include "script/api/net/script_api_net.h"

typedef void (*model_fn)(void *);
static model_fn select_hands, rebuild_body, update_models;
static model_fn update_customization, clear_attachments;
typedef int (*set_model_fn)(void *, void *, void *);
typedef void (*customize_fn)(void *, void *, void *, int, unsigned char, unsigned char, void *);
static set_model_fn set_model;
static customize_fn customize;
static void **common_slot;
static void (*apply_mask)(void *, void *);
static int ready;
static volatile LONG playing;
static char spawn_key[SH_SKIN_KEY_CAP];
static int spawn_uid = -1;

typedef struct skin_slot {
    void *player, *normal, *classic, *body;
    uint32_t id;
    int index, mp_hands, mp_body;
    void *stock_model, *sync, *observer;
    int refresh, spawn_output, retry, requested_snapshot;
#ifdef SH_DIAG
    LARGE_INTEGER requested;
#endif
} skin_slot;

static skin_slot slots[SH_SKIN_SLOTS];

int sh_skin_running(void) { return playing != 0; }

/* Network callbacks never resolve entities. Only the corresponding live
 * networked spawn may consume a host decision, including on a late join. */
static SRWLOCK wire_lock = SRWLOCK_INIT;
static struct {
    uint32_t id;
    char key[SH_SKIN_KEY_CAP];
} pending[SH_SKIN_SLOTS];
static volatile LONG dirty, requests;

void sh_skin_receive(int peer, unsigned slot, uint32_t id, const char *key)
{
    if (!playing) return;
    AcquireSRWLockExclusive(&wire_lock);
    if (!playing) { ReleaseSRWLockExclusive(&wire_lock); return; }
    if (!key) {
        if ((unsigned)peer < SH_NET_MAX_PEERS) InterlockedOr(&requests, 1L << peer);
    } else if (slot < SH_SKIN_SLOTS && strlen(key) < SH_SKIN_KEY_CAP) {
        pending[slot].id = id;
        strcpy_s(pending[slot].key, SH_SKIN_KEY_CAP, key);
        InterlockedOr(&dirty, 1L << slot);
    }
    ReleaseSRWLockExclusive(&wire_lock);
}

static int slot_of(void *p)
{
    const sh_script_engine *e = sh_script_api_engine();
    if (!playing || !p || !e || !e->spawn_id) return -1;
    int n = sh_script_net_slot_of(p);
    return (unsigned)n < SH_SKIN_SLOTS ? n : -1;
}

static skin_slot *current(void *p, int slot)
{
    if (!p || slot < 0) return NULL;
    skin_slot *s = &slots[slot];
    return s->player == p && s->id == sh_script_api_engine()->spawn_id(p) ? s : NULL;
}

const char *sh_skin_current(void *player)
{
    int slot = slot_of(player);
    skin_slot *s = current(player, slot);
    return slot < 0 ? NULL : s ? available.items[s->index].key : "default";
}

#define PTR(p, off) (*(void **)((uint8_t *)(p) + (off)))
#define BYTE_AT(p, off) (*((uint8_t *)(p) + (off)))

static int choose(void *p, int slot, int index)
{
    if (slot < 0 || index < 0 || (size_t)index >= available.count) return 0;
    const sh_skin *skin = &available.items[index];
    skin_slot next = {0};
#ifdef SH_DIAG
    QueryPerformanceCounter(&next.requested);
#endif
    next.player = p;
    next.id = sh_script_api_engine()->spawn_id(p);
    const skin_slot *old = current(p, slot);
    next.stock_model = old ? old->stock_model : NULL;
    next.requested_snapshot = old && old->requested_snapshot;
    next.refresh = 1;
    next.index = index;
    next.mp_hands = !skin->hands && !skin->fallback;
    next.mp_body = !skin->body && !skin->fallback;
    int local = p == sh_script_api_local_player();
    if (local) {
        if (skin->hands) next.normal = next.classic = sh_modserve_engine_decl("md6Def", skin->hands);
        else {
            static const int fp[] = { 0xb4a8, 0xb4b0, 0xb4c8 };
            static const int d1[] = { 0xb4b8, 0xb4c0, 0xb4d0 };
            next.normal = PTR(p, fp[skin->fallback]);
            next.classic = PTR(p, d1[skin->fallback]);
        }
    }
    if (skin->body) next.body = skin->mesh ? sh_modserve_body_model(skin->body) :
                                            sh_modserve_engine_decl("entityDef", skin->body);
    else if (skin->fallback == 1) next.body = sh_modserve_body_model("snapmapplus/bare_hands.md6");
    else next.body = PTR(p, skin->fallback == 2 ? 0xb398 : 0xb388);
    if ((local && (!next.normal || !next.classic)) || !next.body) {
#ifdef SH_DIAG
        char line[420];
        snprintf(line, sizeof line, "Player Skin: %s missing normal=%d centered=%d body=%d",
                 skin->key, !next.normal, !next.classic, !next.body);
        backend_log(line);
#endif
        return 0;
    }
    slots[slot] = next;
    if (local) BYTE_AT(p, 0xb512) = 1;
    BYTE_AT(p, 0xb513) = 1;
    return 1;
}

int sh_skin_apply(void *player, const char *key, const char *salt)
{
    if (!playing || !ready || !sh_script_hooks_on_game_thread() || sh_skin_client()) return 0;
    int slot = slot_of(player), index = sh_skin_find(&available, key, salt);
    if (slot < 0 || sh_script_net_slot_player(slot) != player) return 0;
    skin_slot *prior = current(player, slot);
    if (prior && prior->body && prior->index == index) {
        prior->refresh = 1;
        return 1;
    }
    if (!choose(player, slot, index)) return 0;
    slots[slot].retry = !sh_skin_send(-1, slot, slots[slot].id, available.items[index].key);
    return 1;
}

static int apply_node(void *p, const char *key)
{
    if (sh_skin_apply(p, key, NULL)) return 1;
    /* The slot can precede its stock declarations during SetupPlayer.
     * Report a fallback only when it actually succeeded. */
    if (!sh_skin_apply(p, "default", NULL)) return 0;
    char line[420];
    snprintf(line, sizeof line, "Player Skin: %.255s is unavailable. Using Default Armor.", key ? key : "");
    backend_log(line);
    return 1;
}

int sh_skin_input(int pin, void *activator, const char *key)
{
    int changed = 0;
    if (!playing || sh_skin_client() || pin < 1 || pin > 3) return 0;
    if (pin == 3 || !key) key = "default";
    if (pin != 2)
        return activator && sh_script_api_kind(activator) == SH_SCRIPT_KIND_PLAYER &&
               apply_node(activator, key);
    for (int i = 0; i < SH_SKIN_SLOTS; i++) {
        void *p = sh_script_net_slot_player(i);
        if (p) changed |= apply_node(p, key);
    }
    return changed;
}

void sh_skin_spawn(void *p)
{
    int slot = slot_of(p);
    if (slot < 0) return;
    if (sh_skin_client()) {
        slots[slot].requested_snapshot = 0;
    } else if (spawn_key[0] && apply_node(p, spawn_key) && spawn_uid >= 0)
        slots[slot].spawn_output = 1;
}

static __declspec(thread) int inside_models;

/* idTreeAnimator starts with one visible bit per mesh. MP customization
 * replaces those bits by name, including on the aligned sync body. Only
 * the local sync camera sits inside the head. Its mask belongs to that
 * animator, never to the shared model or the observer's movement rig. */
static void skin_visibility(void *anim, int camera)
{
    void *def = anim ? PTR(anim, 0xe90) : NULL;
    void *mesh = def ? PTR(def, 0x60) : NULL;
    if (!mesh) return;
    unsigned count = *(unsigned *)((uint8_t *)mesh + 0xa0);
    if (!count || count > 64) return;
    uint64_t bits = count == 64 ? UINT64_MAX : (UINT64_C(1) << count) - 1;
    void **parts = PTR(mesh, 0x98);
    if (camera && parts) for (unsigned i = 0; i < count; i++) {
        const char *name = parts[i] ? PTR(parts[i], 0x10) : NULL;
        if (name && (!_strnicmp(name, "head", 4) || !_strnicmp(name, "helmet", 6) ||
                     !_stricmp(name, "face") || !_strnicmp(name, "face_", 5)))
            bits &= ~(UINT64_C(1) << i);
    }
    *(uint64_t *)((uint8_t *)anim + 0xee8) = bits;
}

static void skin_layers(void *p, const skin_slot *s)
{
    int local = p == sh_script_api_local_player();
    void *hands = local ? PTR(p, 0x17330) : NULL, *body = PTR(p, 0xd180);
    if (!s->mp_hands && hands &&
        (PTR(hands, 0xe90) == s->normal || PTR(hands, 0xe90) == s->classic))
        skin_visibility(hands, 0);
    if (!s->mp_body && body && PTR(body, 0x6d0) == s->body)
        skin_visibility(PTR(body, 0x3db0), local);
}

/* PlayerSetModel replaces the movement animator and rebuilds the entity
 * FX manager. The embedded gore component owns another manager whose
 * borrowed tree animator otherwise outlives that model. Only follow an
 * existing attachment to the displaced animator (never the sync body). */
static void follow_wound_animator(void *p, void *previous)
{
    uint8_t *manager = (uint8_t *)p + 0x43da0 + 0x6c8;
    if (!previous) return;
    /* idTreeAnimator derives from idRenderModel. Both borrowed slots
     * can alias the retiring model, or point at independent objects. */
    if (PTR(manager, 0x28) == previous) PTR(manager, 0x28) = PTR(p, 0x3db0);
    if (PTR(manager, 0x30) == previous) PTR(manager, 0x30) = PTR(p, 0x3db0);
}

static void rebuild_player_model(void *p, model_fn rebuild)
{
    void *previous = PTR(p, 0x3db0);
    rebuild(p);
    follow_wound_animator(p, previous);
}

/* The aligned entity owns the sync mesh. Ordinary locomotion is drawn by
 * idPlayer itself. Use the resolved mesh of the aligned entity, including
 * inherited renderModelInfo, after the game accepts the new sync body. */
static void locomotion(void *p, skin_slot *s)
{
    void *body = PTR(p, 0xd180), *model = PTR(p, 0x3db0);
    if (!body || !model || PTR(body, 0x6d0) != s->body || !PTR(body, 0x3db0) ||
        !PTR(p, 0x44c48) || BYTE_AT(p, 0xb513) ||
        (BYTE_AT(p, 0xb512) && p == sh_script_api_local_player())) return;
    void *active = PTR(model, 0xe90);
    if (!active) return;
    if (!s->stock_model) s->stock_model = active;
    void *sync = PTR(PTR(body, 0x3db0), 0xe90);
    if (!s->mp_body && sync && sync != s->sync) {
        s->sync = sync;
        s->observer = sh_modserve_observer_model(sync);
        if (!s->observer) backend_log("Player Skin: unsupported movement mesh");
    }
    void *target = s->mp_body ? s->stock_model : s->observer;
    if (!target) return;
    if (target != active) {
        if (!set_model(p, target, PTR(p, 0x44c48))) return;
        follow_wound_animator(p, model);
        model = PTR(p, 0x3db0);
        if (!model || PTR(model, 0xe90) != target) return;
        s->refresh = 1;
    }
    /* The customization object is embedded. Its first member points to the
     * mesh mask owner. Attached armor pieces are separate render models. */
    uint8_t *armor = (uint8_t *)p + 0xb3a0;
    int count = *(int *)(armor + 0x98);
    if (!s->mp_body) {
        if (count) clear_attachments(armor);
        /* A profile update can change just the mask, without adding a piece. */
        skin_visibility(model, 0);
    } else if (s->refresh && common_slot && *common_slot && PTR(p, 0xb3a0)) {
        void *common = *common_slot;
        void *world = ((void *(*)(void *))PTR(PTR(common, 0), 0x280))(common);
        if (!world) return;
        /* UpdateCustomization skips unchanged revisions. Rebuild the local
         * attachments directly without publishing a customization change. */
        customize(armor, world, model, *(int *)((uint8_t *)p + 8), 1, 0,
                  s->mp_hands && p == sh_script_api_local_player() ? PTR(p, 0x17330) : NULL);
    }
    s->refresh = 0;
}

static void customization_hook(void *p)
{
    int slot = playing && sh_script_hooks_on_game_thread() ? slot_of(p) : -1;
    skin_slot *s = current(p, slot);
    if (!s || !s->body || (s->mp_body && s->mp_hands)) {
        if (slot < 0) update_customization(p);
        else rebuild_player_model(p, update_customization);
        return;
    }
    /* Keep the native update (including its revision and network work).
     * The selector gates MP sync and hand selection, but customize can
     * still process the observer and pass the aligned animator a second
     * time. Reconcile both sides before returning to the caller. */
    unsigned char selector = BYTE_AT(p, 0x45eb5);
    __try {
        if (!s->mp_body && (!s->mp_hands || p != sh_script_api_local_player())) BYTE_AT(p, 0x45eb5) = 1;
        rebuild_player_model(p, update_customization);
    } __finally {
        BYTE_AT(p, 0x45eb5) = selector;
    }
    s = current(p, slot);
    if (!s || !s->body) return;
    s->refresh = 1;
    skin_layers(p, s);
    if (!inside_models) locomotion(p, s);
}

static skin_slot *track(void *p, int slot)
{
    skin_slot *s = current(p, slot);
    if (inside_models) return s;
    if (!s) {
        slots[slot] = (skin_slot){p, NULL, NULL, NULL, sh_script_api_engine()->spawn_id(p), 0};
        s = slots + slot;
    }
    /* A slot can become visible before its actor resolves. In that case
     * keep the spawn choice pending through SetupPlayer. */
    if (!s->body && spawn_key[0] && !sh_skin_client() && sh_script_net_slot_player(slot) == p)
        sh_skin_spawn(p);
    if ((dirty & (1L << slot)) && sh_skin_client() && SH_NET_IS_NETWORKED(s->id)) {
        char key[SH_SKIN_KEY_CAP] = "";
        AcquireSRWLockExclusive(&wire_lock);
        if (pending[slot].id == (s->id & SH_NET_ID_MASK)) {
            strcpy_s(key, sizeof key, pending[slot].key);
        }
        ReleaseSRWLockExclusive(&wire_lock);
        if (*key) {
            int index = sh_skin_find(&available, key, NULL);
            if (index < 0) index = 0;
            /* The wire may beat SetupPlayer. Retain the latest choice until
             * its declarations are ready. Never clear a newer callback. */
            if ((s->body && s->index == index) || choose(p, slot, index)) {
                AcquireSRWLockExclusive(&wire_lock);
                if (pending[slot].id == (s->id & SH_NET_ID_MASK) && !strcmp(pending[slot].key, key))
                    InterlockedAnd(&dirty, ~(1L << slot));
                ReleaseSRWLockExclusive(&wire_lock);
            }
        }
    }
    /* The player can enter the slot table before local control is known. */
    if (s->body && !s->normal && p == sh_script_api_local_player()) {
        int pulse = s->spawn_output, retry = s->retry;
        if (choose(p, slot, s->index)) {
            s->spawn_output = pulse;
            s->retry = retry;
        }
    }
    return s;
}

static void spawn_output(void *p, skin_slot *s)
{
    if (s->spawn_output && !s->refresh) {
        s->spawn_output = 0;
        sh_skin_spawn_output(spawn_uid, p);
    }
}

static void models(void *p, model_fn original, int phase)
{
    int slot = playing && sh_script_hooks_on_game_thread() ? slot_of(p) : -1;
    if (slot < 0) { original(p); return; }
    skin_slot *s = track(p, slot);
    int local = p == sh_script_api_local_player();
    if (!s || !s->body || (local ? !s->normal : phase != 2)) {
        rebuild_player_model(p, original);
        return;
    }
    /* Use the stock Doom-hands branch only during selection. The map's
     * useSPModels byte is also consulted by respawn and must not leak. */
    void *fp = PTR(p, 0xb4c8), *d1 = PTR(p, 0xb4d0), *tp = PTR(p, 0xb398);
    void *mp = PTR(p, 0xb388), *suit = PTR(p, 0xb390);
    unsigned char selector = BYTE_AT(p, 0x45eb5);
    inside_models++;
    __try {
        if (local) {
            PTR(p, 0xb4c8) = s->normal;
            PTR(p, 0xb4d0) = s->classic;
        }
        /* In MP the selector can bypass useSPModels and choose either
         * profile slot via +b511. Scope both to this rebuild only. */
        if (!s->mp_body) PTR(p, 0xb388) = PTR(p, 0xb390) = s->body;
        PTR(p, 0xb398) = s->body;
        BYTE_AT(p, 0x45eb5) = 1;
        rebuild_player_model(p, original);
        if (phase || s->refresh) skin_layers(p, s);
        if (!phase && inside_models == 1) locomotion(p, s);
#ifdef SH_DIAG
        if (s->requested.QuadPart && !phase && !s->refresh) {
            LARGE_INTEGER end, hz;
            QueryPerformanceCounter(&end);
            QueryPerformanceFrequency(&hz);
            char line[420];
            void *body = PTR(p, 0xd180), *hands = PTR(p, 0x17330), *walk = PTR(p, 0x3db0);
            void *sync = body ? PTR(body, 0x3db0) : NULL;
            snprintf(line, sizeof line, "Player Skin: slot=%d key=%s update_ms=%.3f attachments=%d hands=%llx sync=%llx observer=%llx",
                     slot, available.items[s->index].key,
                     (end.QuadPart - s->requested.QuadPart) * 1000.0 / hz.QuadPart,
                     *(int *)((uint8_t *)p + 0xb438),
                     hands ? *(uint64_t *)((uint8_t *)hands + 0xee8) : 0,
                     sync ? *(uint64_t *)((uint8_t *)sync + 0xee8) : 0,
                     walk ? *(uint64_t *)((uint8_t *)walk + 0xee8) : 0);
            backend_log(line);
            s->requested.QuadPart = 0;
        }
#endif
        /* Each side can independently fall back to customizable MP armor. */
        if ((phase == 1 && s->mp_hands) || (phase == 2 && s->mp_body)) {
            void *body = PTR(p, 0xd180);
            void *anim = phase == 1 ? PTR(p, 0x17330) : body ? PTR(body, 0x3db0) : NULL;
            void *custom = PTR(p, 0xb3a0);
            if (anim && custom) apply_mask(anim, (uint8_t *)custom + 0x140);
        }
    } __finally {
        BYTE_AT(p, 0x45eb5) = selector;
        if (local) {
            PTR(p, 0xb4c8) = fp;
            PTR(p, 0xb4d0) = d1;
        }
        PTR(p, 0xb388) = mp;
        PTR(p, 0xb390) = suit;
        PTR(p, 0xb398) = tp;
        inside_models--;
    }
    /* SetupPlayer constructs hands before the SnapMap action queue. Send
     * the spawn pulse once the outer update has settled the model and
     * restored the selector. A downstream action may reenter this hook. */
    if (!phase && !inside_models) spawn_output(p, s);
}

static void select_hook(void *p) { models(p, select_hands, 1); }
static void rebuild_hook(void *p) { models(p, rebuild_body, 2); }
static void update_hook(void *p) { models(p, update_models, 0); }

/* UpdateWeapon only runs for the locally controlled player. Observers
 * need the aligned entity (sync) and the movement model (ordinary play),
 * without running another player's hands or weapon state machine. Honor
 * the same aligned-body lock as PlayerUpdateModels. */
static void observer_frame(void *p, skin_slot *s)
{
    void *body = PTR(p, 0xd180);
    if (!body || !PTR(p, 0x3db0) || !PTR(p, 0x44c48) ||
        *(uint32_t *)((uint8_t *)p + 0xd178) != *(uint32_t *)((uint8_t *)p + 0xd17c)) return;
    if (PTR(body, 0x6d0) != s->body) {
        if (BYTE_AT(body, 0x6f0) & 4) return;
        rebuild_hook(p);
        body = PTR(p, 0xd180);
        if (!body || PTR(body, 0x6d0) != s->body) return;
        s->refresh = 1;
    }
    BYTE_AT(p, 0xb513) = 0;
    if (!s->mp_body || s->refresh) skin_layers(p, s);
    locomotion(p, s);
    spawn_output(p, s);
}

void sh_skin_frame(void)
{
    if (!playing || inside_models) return;
    int client = sh_skin_client();
    LONG peers = InterlockedExchange(&requests, 0);
    for (int i = 0; playing && i < SH_SKIN_SLOTS; i++) {
        void *p = sh_script_net_slot_player(i);
        if (!p) { slots[i] = (skin_slot){0}; continue; }
        skin_slot *s = track(p, i);
        if (!s) continue;
        void *viewer = sh_script_api_local_player();
        int local = p == viewer;
        if (client && local && !s->requested_snapshot && SH_NET_IS_NETWORKED(s->id))
            s->requested_snapshot = sh_skin_send(-1, 0, 0, NULL);
        if (!s->body) continue;
        if (!client) {
            const char *key = available.items[s->index].key;
            if (s->retry) s->retry = !sh_skin_send(-1, i, s->id, key);
            else for (int j = 0; j < SH_NET_MAX_PEERS; j++)
                if ((peers & (1L << j)) && !sh_skin_send(j, i, s->id, key)) s->retry = 1;
        }
        if (viewer && !local) observer_frame(p, s);
    }
}

/* The hands graph registers reaction +0x38 in the animator list. Match
 * the native layer check before starting a reaction it cannot play. */
static int reaction_enabled(void *p, void *reaction)
{
    uint8_t *graph = (uint8_t *)p + 0x17338;
    void **layers = PTR(graph, 0x2988);
    unsigned char *flags = PTR(graph, 0x29a0);
    int count = *(int *)(graph + 0x2990);
    if (layers && flags)
        for (int i = 0; i < count; i++)
            if (layers[i] == (uint8_t *)reaction + 0x38) return (flags[i] & 2) != 0;
    return 0;
}

#ifndef SH_SKIN_PURE
typedef void (*reaction_fn)(void *, void *, int, void *);
static reaction_fn play_reaction;
static void reaction_hook(void *reaction, void *entry, int state, void *direction)
{
    if (playing && entry && sh_script_hooks_on_game_thread()) {
        void *p = PTR(reaction, 0x30);
        skin_slot *s = current(p, slot_of(p));
        if (s && s->body && !s->mp_hands && !reaction_enabled(p, reaction)) return;
    }
    play_reaction(reaction, entry, state, direction);
}

int sh_skin_install(const uint8_t *base)
{
    sig_result a, b, c, d, model, armor, clear, update, reaction;
    common_slot = (void **)glb_resolve(base, "validator_manager", NULL);
    if (!common_slot ||
        sh_sig_resolve_id(base, SH_SIG_HandsPlayReaction, &reaction) != SIG_OK ||
        sh_sig_resolve_id(base, SH_SIG_PlayerSetModel, &model) != SIG_OK ||
        sh_sig_resolve_id(base, SH_SIG_PlayerApplyCustomization, &armor) != SIG_OK ||
        sh_sig_resolve_id(base, SH_SIG_PlayerClearAttachments, &clear) != SIG_OK ||
        sh_sig_resolve_id(base, SH_SIG_PlayerUpdateCustomization, &update) != SIG_OK) return 0;
    if (sh_sig_resolve_id(base, SH_SIG_PlayerSelectHands, &a) != SIG_OK ||
        sh_sig_resolve_id(base, SH_SIG_PlayerRebuildBody, &b) != SIG_OK ||
        sh_sig_resolve_id(base, SH_SIG_PlayerUpdateModels, &c) != SIG_OK ||
        sh_sig_resolve_id(base, SH_SIG_PlayerApplyMeshMask, &d) != SIG_OK) return 0;
    select_hands = (model_fn)hook_prepare((void *)a.addr, select_hook, SH_SIG_STEAL_PlayerSelectHands);
    rebuild_body = (model_fn)hook_prepare((void *)b.addr, rebuild_hook, SH_SIG_STEAL_PlayerRebuildBody);
    update_models = (model_fn)hook_prepare((void *)c.addr, update_hook, SH_SIG_STEAL_PlayerUpdateModels);
    apply_mask = (void (*)(void *, void *))d.addr;
    set_model = (set_model_fn)model.addr;
    clear_attachments = (model_fn)clear.addr;
    customize = (customize_fn)armor.addr;
    update_customization = (model_fn)hook_prepare((void *)update.addr, customization_hook,
                                                  SH_SIG_STEAL_PlayerUpdateCustomization);
    play_reaction = (reaction_fn)hook_prepare((void *)reaction.addr, reaction_hook, SH_SIG_STEAL_HandsPlayReaction);
    ready = select_hands && rebuild_body && update_models && update_customization && play_reaction &&
            hook_commit(play_reaction) == B2_PATCH_OK &&
            hook_commit(update_customization) == B2_PATCH_OK &&
            hook_commit(select_hands) == B2_PATCH_OK && hook_commit(rebuild_body) == B2_PATCH_OK &&
            hook_commit(update_models) == B2_PATCH_OK;
    if (ready) sh_script_net_set_skin_receiver(sh_skin_receive);
    return ready;
}
#endif

void sh_skin_map_end(void)
{
    playing = 0;
    spawn_key[0] = 0;
    spawn_uid = -1;
    memset(slots, 0, sizeof slots);
    AcquireSRWLockExclusive(&wire_lock);
    InterlockedExchange(&requests, 0);
    memset(pending, 0, sizeof pending);
    InterlockedExchange(&dirty, 0);
    ReleaseSRWLockExclusive(&wire_lock);
    AcquireSRWLockExclusive(&catalog_lock);
    sh_skin_list_free(&available);
    ReleaseSRWLockExclusive(&catalog_lock);
}

int sh_skin_play(const char *json, size_t len)
{
    sh_skin_map_end();
    if (!ready) return 0;
    sh_skin_list fresh = {0};
    sh_skin_list_read(&fresh, 1);
    AcquireSRWLockExclusive(&catalog_lock);
    available = fresh;
    ReleaseSRWLockExclusive(&catalog_lock);
    mpj *root = json && strstr(json, SH_SKIN_TILE) ? mpj_parse_decoded(json, len, 256) : NULL;
    const mpj *ents = mpj_get(root, "entities");
    int placed = 0;
    for (int i = 0; ents && ents->type == MPJ_ARR && i < ents->n; i++) {
        const mpj *def = mpj_get(ents->items[i], "entityDef");
        if (!mpj_str_is(mpj_get(def, "inherit"), SH_SKIN_TILE)) continue;
        placed = 1;
        const mpj *props = mpj_get(mpj_get(mpj_get(def, "state"), "edit"), "sh_props");
        const mpj *on = mpj_get(props, SH_SKIN_SPAWN);
        const char *key = sh_skin_string(props, SH_SKIN_FIELD);
        if (on && on->type == MPJ_BOOL && on->b) {
            const mpj *uid = mpj_get(ents->items[i], "uniqueId");
            long long value = uid ? mpj_int(uid) : -1;
            spawn_uid = value >= 0 && value <= INT_MAX ? (int)value : -1;
            strcpy_s(spawn_key, sizeof spawn_key, key && strlen(key) < sizeof spawn_key ? key : "default");
        }
    }
    mpj_free(root);
    playing = available.count >= SH_SKIN_STOCK && (placed || sh_script_hooks_open() || sh_skin_client() ||
                                                        available.count > SH_SKIN_STOCK);
    if (playing) {
        sh_modserve_skin_register();
        sh_script_net_ensure_recv();
        if (!sh_script_player_start_tick()) backend_log("Player Skin: frame hook unavailable.");
        if (spawn_key[0] && !sh_skin_watch_respawn()) backend_log("Player Skin: respawn hook unavailable.");
    }
    return placed;
}
