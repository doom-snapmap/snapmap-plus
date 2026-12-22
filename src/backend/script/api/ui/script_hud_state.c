#include "script_hud_state.h"
#include "script_ui.h"
#include "../../script_internal.h"

#define SET(name) lua_setfield(L, -2, #name)
#define INT(name) lua_pushinteger(L, p->name); SET(name)
#define NUM(name) lua_pushnumber(L, p->name); SET(name)
#define BOOL(name) lua_pushboolean(L, p->name); SET(name)
#define STRING(name) lua_pushstring(L, p->name); SET(name)
#define OPTION(name) if (*p->name) { STRING(name); }
#define COLOR(name) push_color(L, p->name); SET(name)
#define FIELD(name, type) push_##type(L, &p->name); SET(name)
#define LIST(name, type) do { \
    int count = min((int)_countof(p->name), max(0, p->n_##name)); \
    lua_createtable(L, count, 0); \
    for (int i = 0; i < count; i++) { \
        push_##type(L, &p->name[i]); lua_rawseti(L, -2, i + 1); \
    } \
    SET(name); \
} while (0)

static void push_color(lua_State *L, const float rgba[4])
{
    lua_createtable(L, 4, 0);
    for (int i = 0; i < 4; i++) { lua_pushnumber(L, rgba[i]); lua_rawseti(L, -2, i + 1); }
}

static void push_powerup(lua_State *L, const sh_hud_powerup *p)
{
    lua_createtable(L, 0, 9);
    STRING(decl);
    STRING(name);
    OPTION(icon);
    BOOL(is_powerup);
    INT(remaining_ms);
    NUM(duration_ms);
    NUM(fraction);
    BOOL(indefinite);
    BOOL(paused);
}

static void push_keys_by_color(lua_State *L, const sh_hud_keys_by_color *p)
{
    lua_createtable(L, 0, 5);
    INT(red);
    INT(green);
    INT(blue);
    INT(yellow);
    INT(gray);
}

static void push_security(lua_State *L, const sh_hud_security *p)
{
    lua_createtable(L, 0, 5);
    BOOL(blue);
    BOOL(red);
    BOOL(yellow);
    BOOL(automap);
    BOOL(show);
}

static void push_keys(lua_State *L, const sh_hud_passes *p)
{
    lua_createtable(L, 0, 4);
    FIELD(cards, keys_by_color);
    FIELD(skulls, keys_by_color);
    INT(classic_flags);
    FIELD(security, security);
}

static void push_equipment(lua_State *L, const sh_hud_equipment *p)
{
    lua_createtable(L, 0, 9);
    BOOL(available);
    OPTION(decl);
    OPTION(name);
    OPTION(icon);
    OPTION(quick_icon);
    INT(charges);
    INT(max_charges);
    NUM(progress);
    BOOL(ready);
}

static void push_channel(lua_State *L, const sh_hud_channel *p)
{
    lua_createtable(L, 0, 2);
    NUM(warning);
    NUM(damage);
}

static void push_channels(lua_State *L, const sh_hud_channels *p)
{
    lua_createtable(L, 0, 5);
    FIELD(fire, channel);
    FIELD(radiation, channel);
    FIELD(lava, channel);
    FIELD(bio, channel);
    FIELD(xenon, channel);
}

static void push_hazards(lua_State *L, const sh_hud_hazards *p)
{
    lua_createtable(L, 0, 5);
    BOOL(active);
    OPTION(active_type);
    NUM(warning);
    NUM(damage);
    FIELD(channels, channels);
}

static void push_damage(lua_State *L, const sh_hud_damage *p)
{
    lua_createtable(L, 0, 10);
    INT(seq);
    NUM(hp_loss);
    NUM(armor_loss);
    BOOL(ouch);
    BOOL(blocked);
    BOOL(self_damage);
    BOOL(has_yaw);
    NUM(yaw_deg);
    INT(age_ms);
    NUM(alpha);
}

static void push_hit_confirm(lua_State *L, const sh_hud_hit_confirm *p)
{
    lua_createtable(L, 0, 6);
    BOOL(active);
    BOOL(critical);
    BOOL(weakspot);
    BOOL(headshot);
    INT(age_ms);
    NUM(alpha);
}

static void push_vitals(lua_State *L, const sh_hud_vitals *p)
{
    lua_createtable(L, 0, 24);
    NUM(health);
    NUM(max_health);
    NUM(armor);
    NUM(max_armor);
    BOOL(alive);
    BOOL(sprinting);
    NUM(stamina);
    BOOL(stamina_recharging);
    BOOL(jumping);
    INT(jump_count);
    INT(max_jumps);
    BOOL(gliding);
    NUM(glide_frac);
    BOOL(invulnerable);
    INT(invulnerable_ms);
    BOOL(god_mode);
    BOOL(infinite_health);
    NUM(attack_held_s);
    LIST(powerups, powerup);
    FIELD(keys, keys);
    FIELD(equipment, equipment);
    FIELD(hazards, hazards);
    LIST(damage_indicators, damage);
    FIELD(hit_confirm, hit_confirm);
}

static void push_slot(lua_State *L, const sh_hud_slot *p)
{
    lua_createtable(L, 0, 9);
    INT(slot);
    OPTION(decl);
    OPTION(icon);
    INT(count);
    BOOL(uses_ammo);
    BOOL(low);
    BOOL(empty);
    BOOL(owned);
    BOOL(equipped);
}

static void push_wedge(lua_State *L, const sh_hud_wedge *p)
{
    lua_createtable(L, 0, 7);
    INT(index);
    OPTION(decl);
    OPTION(icon);
    INT(ammo);
    BOOL(owned);
    BOOL(active);
    BOOL(selected);
}

static void push_wheel(lua_State *L, const sh_hud_wheel *p)
{
    lua_createtable(L, 0, 5);
    BOOL(open);
    INT(page);
    INT(hovered_index);
    OPTION(hovered_decl);
    LIST(wedges, wedge);
}

static void push_pool(lua_State *L, const sh_hud_pool *p)
{
    lua_createtable(L, 0, 3);
    INT(count);
    INT(max);
    BOOL(owned);
}

static void push_ammo(lua_State *L, const sh_hud_ammo *p)
{
    lua_createtable(L, 0, 4);
    STRING(decl);
    OPTION(label);
    INT(count);
    INT(max);
}

static void push_ammo_pools(lua_State *L, const sh_hud_ammo_pools *p)
{
    lua_createtable(L, 0, 7);
    FIELD(bullets, pool);
    FIELD(shells, pool);
    FIELD(rockets, pool);
    FIELD(cells, pool);
    FIELD(bfg, pool);
    FIELD(fuel, pool);
    LIST(list, ammo);
}

static void push_weapon(lua_State *L, const sh_hud_weapon *p)
{
    lua_createtable(L, 0, 29);
    OPTION(decl);
    OPTION(title);
    OPTION(icon);
    INT(count);
    INT(max);
    BOOL(low);
    BOOL(uses_ammo);
    BOOL(insufficient);
    BOOL(empty);
    BOOL(no_reserve);
    BOOL(infinite);
    BOOL(reloading);
    NUM(zoom);
    NUM(spread);
    BOOL(hostile_target);
    BOOL(lock_target);
    NUM(lock_frac);
    NUM(heat);
    NUM(cooling_frac);
    NUM(charge_frac);
    INT(gauge_count);
    INT(gauge_max);
    INT(special_mask);
    OPTION(mod_decl);
    OPTION(mod_name);
    OPTION(mod_icon);
    LIST(slots, slot);
    FIELD(wheel, wheel);
    FIELD(ammo_pools, ammo_pools);
}

static void push_corner(lua_State *L, const sh_hud_corner *p)
{
    lua_createtable(L, 0, 7);
    BOOL(active);
    INT(kind);
    STRING(kind_name);
    STRING(label);
    STRING(value);
    if (p->has_numeric) { NUM(numeric); }
    COLOR(color);
}

static void push_corners(lua_State *L, const sh_hud_corners *p)
{
    lua_createtable(L, 0, 3);
    FIELD(top_left, corner);
    FIELD(top_right, corner);
    FIELD(bottom, corner);
}

static void push_countdown(lua_State *L, const sh_hud_countdown *p)
{
    lua_createtable(L, 0, 3);
    BOOL(active);
    OPTION(kind);
    INT(remaining_ms);
}

static void push_match(lua_State *L, const sh_hud_match *p)
{
    lua_createtable(L, 0, 7);
    OPTION(state);
    INT(play_time_ms);
    INT(par_time_ms);
    BOOL(waiting);
    BOOL(over_par);
    FIELD(corners, corners);
    FIELD(countdown, countdown);
}

static void push_objective(lua_State *L, const sh_hud_objective *p)
{
    lua_createtable(L, 0, 14);
    INT(id);
    STRING(mode);
    STRING(text);
    STRING(sub_text);
    INT(icon);
    OPTION(icon_material);
    COLOR(color);
    BOOL(has_bar);
    NUM(progress);
    if (p->has_current) { NUM(current); }
    if (p->has_goal) { NUM(goal); }
    if (p->has_remaining_ms) { INT(remaining_ms); }
    OPTION(formatted_value);
    BOOL(center_bar);
}

static void push_main(lua_State *L, const sh_hud_main *p)
{
    lua_createtable(L, 0, 5);
    BOOL(active);
    INT(id);
    STRING(title);
    STRING(sub_text);
    INT(sub_count);
}

static void push_sub(lua_State *L, const sh_hud_sub *p)
{
    lua_createtable(L, 0, 6);
    INT(id);
    STRING(text);
    INT(current);
    INT(goal);
    NUM(progress);
    BOOL(completed);
}

static void push_capture(lua_State *L, const sh_hud_capture *p)
{
    lua_createtable(L, 0, 5);
    BOOL(active);
    BOOL(contested);
    NUM(progress);
    INT(owner_team);
    INT(capturing_team);
}

static void push_objectives(lua_State *L, const sh_hud_objectives *p)
{
    lua_createtable(L, 0, 4);
    LIST(items, objective);
    FIELD(main, main);
    LIST(subs, sub);
    FIELD(capture, capture);
}

static void push_poi(lua_State *L, const sh_hud_poi *p)
{
    lua_createtable(L, 0, 15);
    INT(id);
    NUM(x);
    NUM(y);
    NUM(z);
    INT(icon);
    OPTION(icon_material);
    STRING(label);
    COLOR(color);
    NUM(distance_m);
    BOOL(show_distance);
    BOOL(show_offscreen);
    BOOL(visible_only);
    BOOL(show_compass);
    if (p->has_occluded) { BOOL(occluded); }
    NUM(alpha);
}

static void push_speaker(lua_State *L, const sh_hud_speaker *p)
{
    lua_createtable(L, 0, 8);
    INT(entity_index);
    STRING(kind);
    STRING(label);
    OPTION(emblem);
    OPTION(sound);
    OPTION(subtitle);
    BOOL(is_global);
    INT(elapsed_ms);
}

static void push_voice_comm(lua_State *L, const sh_hud_voice_comm *p)
{
    lua_createtable(L, 0, 4);
    BOOL(active);
    OPTION(speaker);
    INT(face);
    OPTION(sound);
}

static void push_popup(lua_State *L, const sh_hud_popup *p)
{
    lua_createtable(L, 0, 5);
    BOOL(active);
    STRING(message);
    INT(elapsed_ms);
    INT(remaining_ms);
    INT(duration_ms);
}

static void push_transmission(lua_State *L, const sh_hud_transmission *p)
{
    lua_createtable(L, 0, 11);
    BOOL(active);
    STRING(speaker);
    INT(face);
    STRING(face_name);
    STRING(message);
    BOOL(incoming_intro);
    BOOL(encrypted);
    STRING(decryption_mode);
    INT(elapsed_ms);
    INT(remaining_ms);
    INT(duration_ms);
}

static void push_codex_banner(lua_State *L, const sh_hud_codex_banner *p)
{
    lua_createtable(L, 0, 7);
    BOOL(active);
    STRING(header);
    STRING(title);
    STRING(subtitle);
    OPTION(image);
    INT(remaining_ms);
    BOOL(modal_open);
}

static void push_callout(lua_State *L, const sh_hud_callout *p)
{
    lua_createtable(L, 0, 6);
    BOOL(active);
    STRING(header);
    STRING(subheader);
    STRING(text);
    COLOR(color);
    INT(remaining_ms);
}

static void push_ticker(lua_State *L, const sh_hud_ticker *p)
{
    lua_createtable(L, 0, 3);
    STRING(text);
    INT(remaining_ms);
    BOOL(self);
}

static void push_pickup(lua_State *L, const sh_hud_pickup *p)
{
    lua_createtable(L, 0, 5);
    STRING(text);
    OPTION(item_decl);
    OPTION(icon);
    INT(amount);
    INT(age_ms);
}

static void push_kill(lua_State *L, const sh_hud_kill *p)
{
    lua_createtable(L, 0, 4);
    STRING(victim);
    INT(points);
    INT(xp);
    INT(age_ms);
}

static void push_comms(lua_State *L, const sh_hud_comms *p)
{
    lua_createtable(L, 0, 9);
    LIST(speakers, speaker);
    FIELD(voice_comm, voice_comm);
    FIELD(popup, popup);
    FIELD(transmission, transmission);
    FIELD(codex_banner, codex_banner);
    FIELD(callout, callout);
    LIST(ticker, ticker);
    LIST(pickups, pickup);
    LIST(kills, kill);
}

static void push_state(lua_State *L, const sh_hud_state *p)
{
    lua_createtable(L, 0, 9);
    INT(frame);
    INT(time_ms);
    sh_hud_push_config(L); lua_setfield(L, -2, "active_hud");
    FIELD(vitals, vitals);
    FIELD(stock_weapon, weapon);
    FIELD(match, match);
    FIELD(objectives, objectives);
    LIST(pois, poi);
    FIELD(comms, comms);
}


static int push_event(lua_State *L, void *ctx)
{
    const sh_hud_event *p = ctx;
    if (!strcmp(p->kind, "damage_taken")) push_damage(L, &p->damage);
    else if (!strcmp(p->kind, "hit_confirmed")) {
        push_hit_confirm(L, &p->hit);
        OPTION(decl);
    } else if (!strcmp(p->kind, "kill_feed")) push_kill(L, &p->kill);
    else if (!strcmp(p->kind, "pickup") || !strcmp(p->kind, "weapon_pickup")) {
        push_pickup(L, &p->pickup);
        BOOL(is_weapon);
    } else if (!strcmp(p->kind, "notification")) {
        push_pickup(L, &p->pickup);
        INT(type_mask);
    } else if (!strcmp(p->kind, "speaker_start") || !strcmp(p->kind, "speaker_stop")) {
        push_speaker(L, &p->speaker);
        lua_pushstring(L, p->speaker.kind); SET(kind_name);
    } else if (!strcmp(p->kind, "popup_message")) push_popup(L, &p->popup);
    else if (!strcmp(p->kind, "transmission")) push_transmission(L, &p->transmission);
    else if (!strcmp(p->kind, "codex_notify")) {
        push_codex_banner(L, &p->codex);
        INT(show_type);
    } else push_callout(L, &p->callout);
    STRING(kind);
    INT(time_ms);
    return 1;
}

/* Native producers commit under this lock. Only the script thread sees
 * frame, history and the detached batch. No Lua allocation under the lock. */
#define HUD_QUEUE 256
static SRWLOCK lock = SRWLOCK_INIT;
static volatile LONG generation, sequence;
static uint32_t recipient;
static int valid, available;
static sh_hud_state pending, frame;
static sh_hud_event queue[HUD_QUEUE], batch[HUD_QUEUE];
static unsigned head, queued, dropped;
static struct {
    uint32_t spawn;
    sh_hud_event rows[HUD_QUEUE];
    int count;
} history;

long sh_hud_generation(void) { return generation; }

static void select_player(uint32_t spawn)
{
    if (recipient == spawn) return;
    valid = head = queued = 0;
    recipient = spawn;
}

void sh_hud_enqueue(const sh_hud_event *e, uint32_t spawn, long epoch)
{
    AcquireSRWLockExclusive(&lock);
    if (epoch == generation) {
        select_player(spawn);
        if (queued == HUD_QUEUE) { head++; queued--; dropped++; }
        queue[(head + queued++) % HUD_QUEUE] = *e;
    }
    ReleaseSRWLockExclusive(&lock);
}

void sh_hud_publish(const sh_hud_state *state, uint32_t spawn, long epoch)
{
    AcquireSRWLockExclusive(&lock);
    if (epoch == generation) {
        select_player(spawn);
        valid = state != NULL;
        if (state) pending = *state;
    }
    ReleaseSRWLockExclusive(&lock);
}

#ifdef SH_SCRIPT_PURE
void sh_script_hud_set_test_state(const sh_hud_state *state)
{
    uint32_t spawn;
    if (sh_hud_local_spawn(&spawn)) sh_hud_publish(state, spawn, generation);
}
void sh_script_hud_push_test_event(const sh_hud_event *event)
{
    uint32_t spawn;
    if (event && sh_hud_local_spawn(&spawn)) sh_hud_enqueue(event, spawn, generation);
}
#endif

static void remember(const sh_hud_event *e)
{
    int speaker = !strncmp(e->kind, "speaker_", 8);
    if (speaker) {
        for (int i = 0; i < history.count; i++) {
            sh_hud_event *old = &history.rows[i];
            if (!strcmp(old->kind, "speaker_start") && old->speaker.entity_index == e->speaker.entity_index) {
                memmove(old, old + 1, (--history.count - i) * sizeof *old);
                break;
            }
        }
        if (!strcmp(e->kind, "speaker_stop")) return;
    }
    if (!strcmp(e->kind, "notification") || !strcmp(e->kind, "weapon_pickup")) return;
    if (history.count == HUD_QUEUE) {
        memmove(history.rows, history.rows + 1, (--history.count) * sizeof *e);
    }
    history.rows[history.count++] = *e;
}

/* Match expiry to the display clock, retaining distinct equal impulses.
 * Speakers have an explicit stop, including natural completion. */
static void apply_history(void)
{
    sh_hud_vitals *v = &frame.vitals;
    sh_hud_comms *c = &frame.comms;
    int kept = 0;
    for (int i = 0; i < history.count; i++) {
        sh_hud_event *e = history.rows + i;
        int age = (int)min(INT_MAX, max(0LL, (long long)frame.time_ms - e->time_ms));
        if (!strcmp(e->kind, "speaker_start")) {
            e->speaker.elapsed_ms = age;
            if (c->n_speakers < _countof(c->speakers)) c->speakers[c->n_speakers++] = e->speaker;
        } else if (!strcmp(e->kind, "damage_taken") && age < 1200) {
            e->damage.age_ms = age;
            e->damage.alpha = 1 - age / 1200.f;
            if (v->n_damage_indicators == _countof(v->damage_indicators)) {
                memmove(v->damage_indicators, v->damage_indicators + 1,
                        --v->n_damage_indicators * sizeof e->damage);
            }
            v->damage_indicators[v->n_damage_indicators++] = e->damage;
        } else if (!strcmp(e->kind, "hit_confirmed")) {
            int duration = e->flash_ms > 0 ? e->flash_ms : 250;
            if (age >= duration) continue;
            v->hit_confirm = e->hit;
            v->hit_confirm.active = 1;
            v->hit_confirm.age_ms = age;
            v->hit_confirm.alpha = 1 - age / (float)duration;
        } else if (!strcmp(e->kind, "pickup") && age < 3000) {
            e->pickup.age_ms = age;
            if (c->n_pickups < _countof(c->pickups)) c->pickups[c->n_pickups++] = e->pickup;
        } else if (!strcmp(e->kind, "kill_feed") && age < 4000) {
            e->kill.age_ms = age;
            if (c->n_kills == _countof(c->kills))
                memmove(c->kills, c->kills + 1, --c->n_kills * sizeof e->kill);
            c->kills[c->n_kills++] = e->kill;
        } else if (!strcmp(e->kind, "callout") && age < e->callout.remaining_ms) {
            c->callout = e->callout;
            c->callout.remaining_ms -= age;
        } else if (!strcmp(e->kind, "popup_message") && age < e->popup.duration_ms) {
            c->popup = e->popup;
            c->popup.elapsed_ms = age;
            c->popup.remaining_ms = e->popup.duration_ms - age;
        } else if (!strcmp(e->kind, "transmission") && age < e->transmission.duration_ms) {
            c->transmission = e->transmission;
            c->transmission.elapsed_ms = age;
            c->transmission.remaining_ms = e->transmission.duration_ms - age;
        } else if (!strcmp(e->kind, "codex_notify") && age < e->codex.remaining_ms) {
            int modal = c->codex_banner.modal_open;
            c->codex_banner = e->codex;
            c->codex_banner.modal_open = modal;
            c->codex_banner.remaining_ms -= age;
        } else continue;
        if (kept != i) history.rows[kept] = *e;
        kept++;
    }
    history.count = kept;
}

const sh_hud_state *sh_hud_current(void)
{
    uint32_t spawn;
    return available && sh_hud_local_spawn(&spawn) && spawn == history.spawn ? &frame : NULL;
}

int sh_hud_push_state(lua_State *L)
{
    const sh_hud_state *s = sh_hud_current();
    if (!s) return ui_nil(L);
    push_state(L, s);
    return 1;
}

/* A mod owns its Lua VM. Copy plain values into a tree for this one paint
 * pass. Raw traversal never invokes a publisher's metatable in a reader. */
typedef struct hud_value {
    int type, end;
    union { lua_Integer integer; lua_Number number; struct { size_t offset, length; } str; };
} hud_value;
static hud_value values[8192];
static char strings[256 * 1024];
static int used, collecting, kit_present;
int sh_hud_kit_present(void) { return kit_present; }
static size_t bytes;

static int store_value(lua_State *L, int idx, int depth)
{
    if (used >= _countof(values) || depth > 8) return 0;
    hud_value *v = &values[used++];
    idx = lua_absindex(L, idx);
    v->type = lua_type(L, idx);
    switch (v->type) {
    case LUA_TBOOLEAN: v->integer = lua_toboolean(L, idx); break;
    case LUA_TNUMBER:
        if (lua_isinteger(L, idx)) { v->type = LUA_NUMTYPES; v->integer = lua_tointeger(L, idx); }
        else if (!isfinite(v->number = lua_tonumber(L, idx))) return 0;
        break;
    case LUA_TSTRING: {
        const char *s = lua_tolstring(L, idx, &v->str.length);
        if (v->str.length > sizeof strings - bytes) return 0;
        v->str.offset = bytes;
        memcpy(strings + bytes, s, v->str.length);
        bytes += v->str.length;
        break;
    }
    case LUA_TTABLE:
        lua_pushnil(L);
        while (lua_next(L, idx)) {
            if ((!lua_isinteger(L, -2) && lua_type(L, -2) != LUA_TSTRING) ||
                !store_value(L, -2, depth + 1) || !store_value(L, -1, depth + 1)) return 0;
            lua_pop(L, 1);
        }
        break;
    default: return 0;
    }
    v->end = used;
    return 1;
}

static int load_value(lua_State *L, int at)
{
    const hud_value *v = values + at++;
    switch (v->type) {
    case LUA_TBOOLEAN: lua_pushboolean(L, (int)v->integer); break;
    case LUA_NUMTYPES: lua_pushinteger(L, v->integer); break;
    case LUA_TNUMBER: lua_pushnumber(L, v->number); break;
    case LUA_TSTRING: lua_pushlstring(L, strings + v->str.offset, v->str.length); break;
    case LUA_TTABLE:
        lua_newtable(L);
        while (at < v->end) {
            at = load_value(L, at);
            at = load_value(L, at);
            lua_rawset(L, -3);
        }
        break;
    }
    return v->end;
}

static int publish_layer(lua_State *L)
{
    if (!collecting) return ui_bool(L, 0);
    luaL_checktype(L, 1, LUA_TTABLE);
    luaL_checkstack(L, 32, "HUD layer");
    int old = used;
    size_t start = bytes;
    lua_pushliteral(L, "salt");
    lua_pushstring(L, sh_script_salt(L));
    lua_rawset(L, 1);
    if (!store_value(L, 1, 0)) {
        used = old;
        bytes = start;
        return sh_script_refuse(L, "Publish a compact HUD table of numbers, strings and booleans");
    }
    lua_pushliteral(L, "kit");
    lua_rawget(L, 1);
    if (lua_toboolean(L, -1)) kit_present = 1;
    lua_pop(L, 1);
    return ui_bool(L, 1);
}

static int push_collector(lua_State *L, void *ctx)
{
    (void)ctx;
    lua_pushstring(L, sh_script_salt(L));
    lua_pushcfunction(L, publish_layer);
    return 2;
}

void sh_hud_push_layers(lua_State *L)
{
    luaL_checkstack(L, 32, "HUD layers");
    lua_pushstring(L, sh_script_salt(L)); SET(salt);
    lua_newtable(L);
    for (int i = 0, n = 0; i < used; ) {
        i = load_value(L, i);
        lua_rawseti(L, -2, ++n);
    }
    SET(layers);
}

void sh_hud_begin_paint(void)
{
    uint32_t spawn;
    unsigned n = 0;
    used = available = kit_present = 0;
    bytes = 0;
    if (!sh_hud_local_spawn(&spawn)) {
        AcquireSRWLockExclusive(&lock);
        valid = head = queued = 0;
        ReleaseSRWLockExclusive(&lock);
        history.count = 0;
        return;
    }
    AcquireSRWLockExclusive(&lock);
    select_player(spawn);
    if (valid) {
        frame = pending;
        available = 1;
        while (queued) {
            batch[n++] = queue[head++ % HUD_QUEUE];
            queued--;
        }
    }
    ReleaseSRWLockExclusive(&lock);
    if (!available) { history.count = 0; return; }
    if (spawn != history.spawn) { history.count = 0; history.spawn = spawn; }
    for (unsigned i = 0; i < n; i++) remember(batch + i);
    apply_history();
    if (sh_script_hook_active(SH_SCRIPT_HOOK_HUD_EVENT))
        for (unsigned i = 0; i < n; i++)
            sh_script_hook_dispatch(SH_SCRIPT_HOOK_HUD_EVENT, push_event, NULL, batch + i);
    collecting = 1;
    sh_script_hook_dispatch(SH_SCRIPT_HOOK_HUD_COLLECT, push_collector, NULL, NULL);
    collecting = 0;
}

void sh_hud_state_reset(void)
{
    AcquireSRWLockExclusive(&lock);
    InterlockedIncrement(&generation);
    valid = head = queued = dropped = 0;
    ReleaseSRWLockExclusive(&lock);
    history.count = available = used = kit_present = 0;
}

static __declspec(thread) sh_hud_hit_scope *outer;

static void vitality(void *p, double values[2])
{
    values[0] = fmax(0, UI_FIELD(p, 0x43bd4, float));
    values[1] = fmax(0, UI_FIELD(p, 0x43c20, float));
}

void sh_hud_hit_begin(sh_hud_hit_scope *h, void *p, void *attacker, void *inflictor)
{
#ifndef SH_SCRIPT_PURE
    if (!sh_hud_observing()) return;
#endif
    const sh_script_engine *e = sh_script_api_engine();
    h->generation = sh_hud_generation();
    __try {
        if (!sh_hud_local_spawn(&h->spawn) || p != sh_script_api_local_player()) return;
        vitality(p, h->before);
        h->damage.self_damage = p == attacker;
        h->damage.seq = InterlockedIncrement(&sequence);
        float a[3], b[3];
        void *source = attacker ? attacker : inflictor;
        if (source && source != p && e->origin && e->origin(p, a) && e->origin(source, b)) {
            double x = (double)b[0] - a[0], y = (double)b[1] - a[1];
            double fx = UI_FIELD(p, 0x27658, float), fy = UI_FIELD(p, 0x2765c, float);
            if (isfinite(x+y+fx+fy) && x*x+y*y > 1e-12 && fx*fx+fy*fy > 1e-12) {
                double deg = atan2(fx*y - fy*x, fx*x + fy*y) * 57.29577951308232;
                h->damage.yaw_deg = (float)(deg <= -180 ? 180 : deg);
                h->damage.has_yaw = 1;
            }
        }
        h->parent = outer;
        outer = h;
    } __except (UI_FAULT) { }
}

void sh_hud_hit_end(sh_hud_hit_scope *h, void *p, int success)
{
    if (outer != h) return;
    outer = h->parent;
    __try {
        uint32_t id;
        if (!success || !sh_hud_local_spawn(&id) || h->spawn != id || p != sh_script_api_local_player()) return;
        sh_hud_event event = {"damage_taken"};
        double after[2];
        vitality(p, after);
        for (int i = 0; i < 2; i++) {
            double delta = h->before[i] - after[i];
            for (sh_hud_hit_scope *up = h->parent; up; up = up->parent) {
                if (up->spawn == id) { up->nested[i] += delta; break; }
            }
            after[i] = fmax(0, delta - h->nested[i]);
        }
        event.damage = h->damage;
        event.damage.hp_loss = (float)after[0];
        event.damage.armor_loss = (float)after[1];
        event.damage.ouch = after[0] >= 20;
        event.damage.blocked = !after[0] && !after[1];
        sh_script_api_now_ms(&event.time_ms);
        sh_hud_enqueue(&event, id, h->generation);
    } __except (UI_FAULT) { }
}
