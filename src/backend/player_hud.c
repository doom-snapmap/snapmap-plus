/* A property sheet and a Play own separate copies. Only the main thread
 * resolves players and changes their choices. Network callbacks stage keys. */
#include <windows.h>
#include "player_hud.h"
#include "player_skin.h"
#include "modserve.h"
#include "config_json.h"
#include "backend_log.h"
#include "script/script_api_common.h"
#include "script/script_hooks.h"
#include "script/api/net/script_api_net.h"
#include "script/api/ui/script_api_hud.h"
#include "../common/text.h"

static sh_hud_list available[HUD_KINDS];
static const sh_player_hud_config defaults = { { { "default", "default", "default" } }, "", 0 };

void sh_player_hud_free(sh_hud_list lists[HUD_KINDS])
{
    for (int k = 0; k < HUD_KINDS; k++) {
        sh_hud_list *list = lists+k;
        for (size_t i = 0; i < list->count; i++) {
            free(list->items[i].name);
            free(list->items[i].material);
            sh_font_release(list->items[i].font);
        }
        free(list->items);
        *list = (sh_hud_list){0};
    }
}

static const sh_hud_choice *find_choice(const sh_hud_list *list, const char *key)
{
    for (size_t i = 0; key && i < list->count; i++)
        if (!strcmp(list->items[i].key,key)) return list->items+i;
    return NULL;
}

static void add_choice(sh_hud_list *list, sh_hud_choice *c, const char *name)
{
    sh_hud_choice *items = NULL;
    if (name && !find_choice(list,c->key) && (c->name = sh_text(name)))
        items = realloc(list->items,(list->count+1)*sizeof *items);
    if (!items) {
        free(c->name); free(c->material);
        sh_font_release(c->font);
        return;
    }
    list->items = items;
    items[list->count++] = *c;
}

typedef struct catalog_ctx { sh_hud_list *lists; int active; } catalog_ctx;
static void add_row(void *ctx, const char *salt, int k, const mpj *row)
{
    catalog_ctx *catalog = ctx;
    const char *id = hud_string(row,"id");
    sh_hud_choice c = {0};
    if (!id || strlen(salt) >= sizeof c.salt ||
        snprintf(c.key,sizeof c.key,"mods/%s/%s/%s",salt,hud_catalogs[k],id) >= (int)sizeof c.key) return;
    strcpy_s(c.salt,sizeof c.salt,salt);
    snprintf(c.tag,sizeof c.tag,"#str_sh_%s_%s_%s",hud_catalogs[k],salt,id);
    if (k == HUD_FONT && catalog->active && !(c.font = sh_font_load(row,salt))) return;
    if (k == HUD_CROSS) {
        c.material = sh_text(hud_string(row,"material"));
        c.size = (float)mpj_num(mpj_get(row,"size"));
        if (!(c.size > 0 && c.size <= 65535)) c.size = 48;
    }
    add_choice(catalog->lists+k,&c,hud_string(row,"name"));
}

static int choice_order(const void *a, const void *b)
{
    const sh_hud_choice *x = a, *y = b;
    int cmp = _stricmp(x->name,y->name);
    return cmp ? cmp : strcmp(x->key,y->key);
}

void sh_player_hud_catalog(sh_hud_list lists[HUD_KINDS], int active)
{
    size_t stock[HUD_KINDS] = {0};
    catalog_ctx ctx = {lists,active};
    for (size_t i = 0; i < _countof(hud_stock); i++) {
        int k = hud_stock[i].kind;
        sh_hud_choice c = {0};
        strcpy_s(c.key,sizeof c.key,hud_stock[i].key);
        strcpy_s(c.tag,sizeof c.tag,hud_stock[i].tag);
        add_choice(lists+k,&c,hud_stock[i].label);
        stock[k] = lists[k].count;
    }
    sh_modserve_each_hud(active,add_row,&ctx);
    for (int k = 0; k < HUD_KINDS; k++)
        if (lists[k].count > stock[k])
            qsort(lists[k].items+stock[k],lists[k].count-stock[k],sizeof(sh_hud_choice),choice_order);
}

char *sh_player_hud_schemas(char *schemas)
{
    static const char *const labels[] = { "HUD Theme", "Crosshair", "HUD Font" };
    sh_hud_list lists[HUD_KINDS] = {0};
    sh_text_buf out = {0};
    sh_player_hud_catalog(lists,0);
    sh_text_append_str(&out,"{\"" SH_HUD_TILE "\":{\"label\":\"Player HUD\",\"properties\":[");
    for (int k = 0; k < HUD_KINDS; k++) {
        sh_text_append_str(&out,k ? ",{\"key\":\"" : "{\"key\":\"");
        sh_text_append_str(&out,hud_fields[k]);
        sh_text_append_str(&out,"\",\"label\":\"");
        sh_text_append_str(&out,labels[k]);
        sh_text_append_str(&out,"\",\"type\":\"enum\",\"defaultValue\":\"default\",\"options\":[");
        for (size_t i = 0; i < lists[k].count; i++) {
            const sh_hud_choice *c = lists[k].items+i;
            sh_text_append_str(&out,i ? ",{\"value\":" : "{\"value\":");
            sh_json_append_quoted(&out,c->key,strlen(c->key));
            sh_text_append_str(&out,",\"label\":");
            sh_json_append_quoted(&out,c->name,strlen(c->name));
            sh_text_append_str(&out,"}");
        }
        sh_text_append_str(&out,"]}");
    }
    sh_text_append_str(&out,",{\"key\":\"" SH_HUD_SPAWN "\",\"label\":\"Apply On Spawn\","
                            "\"type\":\"bool\",\"defaultValue\":false}]}");
    if (schemas && schemas[0]=='{' && schemas[1] && schemas[1]!='}') {
        sh_text_append_str(&out,","); sh_text_append_str(&out,schemas+1);
    } else sh_text_append_str(&out,"}");
    sh_player_hud_free(lists);
    if (out.oom) { free(out.p); return schemas; }
    free(schemas);
    return out.p;
}

int sh_player_hud_pin(const char *def)
{
    if (!def) return 0;
    if (!_stricmp(def, SH_HUD_TILE "/apply")) return 1;
    if (!_stricmp(def, SH_HUD_TILE "/all")) return 2;
    if (!_stricmp(def, SH_HUD_TILE "/reset")) return 3;
    return 0;
}

sh_custom_font *sh_player_hud_font(const char *key)
{
    const sh_hud_choice *c = find_choice(available+HUD_FONT,key);
    return c ? c->font : NULL;
}

typedef struct hud_rule { int uid; sh_player_hud_config cfg; } hud_rule;
typedef struct hud_slot {
    uint32_t id;
    int valid, spawn;
    sh_player_hud_config cfg;
    int retry, assigned;
} hud_slot;
static hud_rule *rules;
static int nrules;
static hud_slot slots[SH_HUD_SLOTS];
/* An all-players input can precede the host slot or a joining peer. */
static sh_player_hud_config everyone;
static int have_everyone;
static volatile LONG running;
static SRWLOCK wire_lock = SRWLOCK_INIT;
static struct { uint32_t id; sh_hud_keys keys; } pending[SH_HUD_SLOTS];
static unsigned dirty, requests;

int sh_player_hud_running(void) { return running != 0; }

static sh_player_hud_config selection(const char *keys[HUD_KINDS])
{
    sh_player_hud_config cfg = defaults;
    for (int k = 0; keys && k < HUD_KINDS; k++) {
        const sh_hud_choice *c = find_choice(available+k,keys[k]);
        if (!c) continue;
        strcpy_s(cfg.keys.value[k],SH_HUD_KEY_CAP,c->key);
        if (k == HUD_CROSS) {
            cfg.material = c->material ? c->material : "";
            cfg.size = c->size;
        }
    }
    return cfg;
}

static void receive(int peer, unsigned slot, uint32_t id, const sh_hud_keys *keys)
{
    AcquireSRWLockExclusive(&wire_lock);
    if (running) {
        if (!keys) {
            if ((unsigned)peer < SH_NET_MAX_PEERS) requests |= 1u << peer;
        } else if (slot < SH_HUD_SLOTS) {
            pending[slot].keys = *keys;
            pending[slot].id = id;
            dirty |= 1u << slot;
        }
    }
    ReleaseSRWLockExclusive(&wire_lock);
}

void sh_player_hud_install(void)
{
    sh_script_net_set_hud_receiver(receive);
}

static hud_slot *current(unsigned slot, void *p)
{
    const sh_script_engine *e = sh_script_api_engine();
    if (!p || slot >= SH_HUD_SLOTS || !e || !e->spawn_id) return NULL;
    hud_slot *s = slots+slot;
    return s->valid && s->id == e->spawn_id(p) ? s : NULL;
}

const sh_player_hud_config *sh_player_hud_local(void)
{
    if (!running) return &defaults;
    void *p = sh_script_api_local_player();
    hud_slot *s = p ? current(sh_script_net_slot_of(p),p) : NULL;
    return s ? &s->cfg : &defaults;
}

static hud_slot *track(unsigned slot, void *player)
{
    hud_slot *s = current(slot,player);
    if (s) return s;
    const sh_script_engine *e = sh_script_api_engine();
    if (slot >= SH_HUD_SLOTS || !player || !e || !e->spawn_id) return NULL;
    s = slots+slot;
    *s = (hud_slot){ e->spawn_id(player), 1, 1, defaults };
    return s;
}

static void assign(unsigned slot, hud_slot *s, const sh_player_hud_config *cfg)
{
    s->assigned = 1;
    if (!memcmp(&s->cfg.keys, &cfg->keys, sizeof cfg->keys)) return;
    s->cfg = *cfg;
    s->retry = !sh_player_hud_send(-1,slot,s->id,&s->cfg.keys);
}

int sh_player_hud_input(int pin, void *activator, const char *keys[HUD_KINDS])
{
    if (!running || sh_skin_client() || pin < 1 || pin > 3) return 0;
    sh_player_hud_config cfg = pin == 3 ? defaults : selection(keys);
    int single = pin != 2 && activator && sh_script_api_kind(activator) == SH_SCRIPT_KIND_PLAYER;
    int applied = 0;
    if (!single) {
        everyone = cfg;
        have_everyone = 1;
        applied = 1;
    }
    for (int i = 0; i < SH_HUD_SLOTS; i++) {
        void *p = sh_script_net_slot_player(i);
        if (!p || (single && p != activator)) continue;
        hud_slot *s = track(i,p);
        if (s) { assign(i,s,&cfg); applied = 1; }
    }
    return applied;
}

void sh_player_hud_spawn(void *p)
{
    if (!running) return;
    hud_slot *s = track(sh_script_net_slot_of(p),p);
    if (s) s->spawn = 1;
}

/* The first game frame is late enough for relay targets and covers players
 * which never pass through RespawnFinalize. Never call Lua or fire a relay
 * while holding the receive lock. */
void sh_player_hud_frame(void)
{
    if (!running) return;
    int client = sh_skin_client();
    AcquireSRWLockExclusive(&wire_lock);
    unsigned peers = requests;
    requests = 0;
    ReleaseSRWLockExclusive(&wire_lock);
    for (int i = 0; i < SH_HUD_SLOTS; i++) {
        void *p = sh_script_net_slot_player(i);
        /* The client consumes only its own selection. A slot can be
         * populated a frame before the game assigns local control. */
        if (!p || (client && p != sh_script_api_local_player())) {
            slots[i].valid = 0;
            continue;
        }
        hud_slot *s = track(i,p);
        if (!s) continue;
        if (!client && s->retry) s->retry = !sh_player_hud_send(-1,i,s->id,&s->cfg.keys);
        if (s->spawn) {
            s->spawn = 0;
            if (client) {
                s->spawn = !SH_NET_IS_NETWORKED(s->id) || !sh_player_hud_send(-1,0,0,NULL);
            } else if (!nrules && have_everyone && !s->assigned) {
                assign(i,s,&everyone);
            } else for (int j = 0; j < nrules; j++) {
                assign(i,s,&rules[j].cfg);
                if (rules[j].uid >= 0) sh_player_hud_output(rules[j].uid,p);
                if (!running || current(i,sh_script_net_slot_player(i)) != s) break;
            }
        }
        if (!running) return;
        if (client) {
            sh_hud_keys keys;
            int apply = 0;
            AcquireSRWLockExclusive(&wire_lock);
            if ((dirty & (1u << i)) && SH_NET_IS_NETWORKED(s->id) &&
                (s->id & SH_NET_ID_MASK) == pending[i].id) {
                keys = pending[i].keys;
                dirty &= ~(1u << i);
                apply = 1;
            }
            ReleaseSRWLockExclusive(&wire_lock);
            if (apply) {
                const char *values[] = { keys.value[0], keys.value[1], keys.value[2] };
                s->cfg = selection(values);
            }
        } else for (int j = 0; j < SH_NET_MAX_PEERS; j++)
            if ((peers & (1u << j)) && !sh_player_hud_send(j,i,s->id,&s->cfg.keys)) s->retry = 1;
    }
}

void sh_player_hud_map_end(void)
{
    AcquireSRWLockExclusive(&wire_lock);
    int was_running = running;
    running = 0;
    requests = dirty = 0;
    memset(pending,0,sizeof pending);
    ReleaseSRWLockExclusive(&wire_lock);
    if (!was_running) {
        const sh_hud_list *fonts = available+HUD_FONT;
        was_running = fonts->count && fonts->items[fonts->count-1].font != NULL;
    }
    if (was_running) sh_script_hud_reset();
    have_everyone = 0;
    memset(slots,0,sizeof slots);
    free(rules); rules = NULL; nrules = 0;
    sh_player_hud_free(available);
}

int sh_player_hud_play(const char *json, size_t len)
{
    sh_player_hud_map_end();
    sh_player_hud_catalog(available,1);
    mpj *root = json && strstr(json,SH_HUD_TILE) ? mpj_parse_decoded(json,len,256) : NULL;
    const mpj *ents = mpj_get(root,"entities");
    int placed = 0;
    for (int i = 0; ents && ents->type == MPJ_ARR && i < ents->n; i++) {
        const mpj *ent = ents->items[i], *def = mpj_get(ent,"entityDef");
        if (!mpj_str_is(mpj_get(def,"inherit"),SH_HUD_TILE)) continue;
        placed = 1;
        const mpj *props = mpj_get(mpj_get(mpj_get(def,"state"),"edit"),"sh_props");
        const mpj *on = mpj_get(props,SH_HUD_SPAWN);
        if (!on || on->type != MPJ_BOOL || !on->b) continue;
        hud_rule *more = realloc(rules,(nrules+1)*sizeof *more);
        if (!more) { backend_log("Player HUD: no memory for spawn settings."); break; }
        rules = more;
        const char *keys[HUD_KINDS];
        for (int k = 0; k < HUD_KINDS; k++) keys[k] = hud_string(props,hud_fields[k]);
        const mpj *uid = mpj_get(ent,"uniqueId");
        long long value = uid ? mpj_int(uid) : -1;
        rules[nrules++] = (hud_rule){ value >= 0 && value <= INT_MAX ? (int)value : -1, selection(keys) };
    }
    mpj_free(root);
    if (placed) {
        sh_modserve_skin_register();
        running = 1;
        sh_script_net_ensure_recv();
        if (!sh_script_player_start_tick()) backend_log("Player HUD: frame hook unavailable.");
        if (nrules && !sh_skin_watch_respawn()) backend_log("Player HUD: respawn hook unavailable.");
    }
    return placed;
}
