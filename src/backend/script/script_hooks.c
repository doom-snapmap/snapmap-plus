/* script_hooks.c -- see script_hooks.h. The pure part (mod table, owner match, tick and gate decisions) builds
 * alone with SH_SCRIPT_PURE; the engine part needs the backend. */
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../common/text.h"
#include "script_hooks.h"
#include "../diag_status.h"

/* ---- the mods of this map ---------------------------------------------- */

typedef struct mod_slot {
    int used;
    char salt[SH_SCRIPT_SALT_MAX + 1];
    char *name;              /* malloc'd display name */
} mod_slot;

/* Slots are allocated once and kept for the session, so a slot pointer read under the lock stays valid; the
 * slot array is read under g_mods_lock because job-thread hooks read it. */
static mod_slot **g_mods;
static int g_nslots, g_cslots;
static int g_mod_count;
static SRWLOCK g_mods_lock = SRWLOCK_INIT;

static void hooks_log(const char *fmt, ...);

static int salt_ok(const char *s)
{
    size_t n = s ? strlen(s) : 0;
    size_t i;
    if (!n || n > SH_SCRIPT_SALT_MAX) return 0;
    for (i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return 0;
    }
    return 1;
}

static mod_slot *slot_at(int mod)
{
    mod_slot *m = NULL;
    AcquireSRWLockShared(&g_mods_lock);
    if (mod >= 0 && mod < g_nslots && g_mods[mod]->used) m = g_mods[mod];
    ReleaseSRWLockShared(&g_mods_lock);
    return m;
}

/* A free slot, made when every slot is used; -1 without memory (or past the
 * handle table's mod number range, 0x7FFF). Main thread. */
static int free_slot(void)
{
    int i;
    mod_slot *m;
    for (i = 0; i < g_nslots; i++) if (!g_mods[i]->used) return i;
    if (g_nslots >= 0x7FFF) return -1;
    m = (mod_slot *)calloc(1, sizeof *m);
    if (!m) return -1;
    AcquireSRWLockExclusive(&g_mods_lock);
    if (g_nslots == g_cslots) {
        int cap = g_cslots ? g_cslots * 2 : 16;
        mod_slot **grown = (mod_slot **)realloc(g_mods, (size_t)cap * sizeof *grown);
        if (!grown) { ReleaseSRWLockExclusive(&g_mods_lock); free(m); return -1; }
        g_mods = grown;
        g_cslots = cap;
    }
    g_mods[g_nslots] = m;
    i = g_nslots++;
    ReleaseSRWLockExclusive(&g_mods_lock);
    return i;
}

int sh_script_hooks_mod_add(const char *salt, const char *display_name)
{
    int i, at;
    const char *shown = display_name && display_name[0] ? display_name : salt;
    char *name;
    if (!salt_ok(salt)) {
        hooks_log("Mod scripts: a mod with scripts has no valid identity, so its scripts do not run in this map.");
        return -1;
    }
    i = sh_script_hooks_mod_find(salt);
    if (i >= 0) return i;
    at = free_slot();
    name = at >= 0 ? _strdup(shown) : NULL;
    if (at < 0 || !name || !sh_script_queue_open(at)) {
        free(name);
        hooks_log("Mod scripts: %s's scripts do not run in this map because there was not enough memory for them.",
                  shown);
        return -1;
    }
    AcquireSRWLockExclusive(&g_mods_lock);
    free(g_mods[at]->name);
    memset(g_mods[at], 0, sizeof *g_mods[at]);
    g_mods[at]->used = 1;
    strncpy_s(g_mods[at]->salt, sizeof g_mods[at]->salt, salt, _TRUNCATE);
    g_mods[at]->name = name;
    g_mod_count++;
    ReleaseSRWLockExclusive(&g_mods_lock);
    return at;
}

int sh_script_hooks_mod_count(void)
{
    return g_mod_count;
}

const char *sh_script_hooks_mod_salt(int mod)
{
    mod_slot *m = slot_at(mod);
    return m ? m->salt : NULL;
}

static const char *relative_name(int mod, const char *full)
{
    const char *salt = sh_script_hooks_mod_salt(mod);
    size_t n = salt ? strlen(salt) : 0;
    if (!full) return "";
    if (n && !_strnicmp(full, "mods/", 5) && !_strnicmp(full + 5, salt, n) && full[5 + n] == '/' && full[6 + n])
        full += 6 + n;
    return full;
}

void sh_script_hooks_queue_damage(int victim_mod, int source_mod, const sh_script_event *damage, const char *decl)
{
    sh_script_event ev = *damage;
    if (victim_mod >= 0) {
        ev.kind = SH_SCRIPT_EV_DAMAGE;
        ev.text = relative_name(victim_mod, decl);
        sh_script_queue_push(victim_mod, &ev);
    }
    if (source_mod >= 0) {
        ev.kind = SH_SCRIPT_EV_HIT;
        ev.self = damage->other;
        ev.other = damage->self;
        ev.text = relative_name(source_mod, decl);
        sh_script_queue_push(source_mod, &ev);
    }
}

float sh_script_player_hit_loss(const sh_script_player_hit *hit, float after)
{
    float loss = hit->before - after;
    sh_script_player_hit *p;
    for (p = hit->outer; p; p = p->outer) {
        if (p->player == hit->player) {
            p->nested += loss;
            break;
        }
    }
    loss -= hit->nested;
    return loss > 0 ? loss : 0;
}

const char *sh_script_hooks_mod_name(int mod)
{
    mod_slot *m = slot_at(mod);
    return m ? m->name : NULL;
}

int sh_script_hooks_mod_find(const char *salt)
{
    int i, found = -1;
    if (!salt) return -1;
    AcquireSRWLockShared(&g_mods_lock);
    for (i = 0; i < g_nslots && found < 0; i++)
        if (g_mods[i]->used && !_stricmp(g_mods[i]->salt, salt)) found = i;
    ReleaseSRWLockShared(&g_mods_lock);
    return found;
}

static void mods_clear(void)
{
    int i;
    AcquireSRWLockExclusive(&g_mods_lock);
    for (i = 0; i < g_nslots; i++) g_mods[i]->used = 0;   /* the name stays until the slot is used again */
    g_mod_count = 0;
    ReleaseSRWLockExclusive(&g_mods_lock);
    sh_script_queue_close_all();
}

void sh_script_hooks_mods_reset(void)
{
    mods_clear();
}

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

/* The salt of "mods/<salt>/..." (either separator) into out; 0 when the name
 * is not in that shape. */
static int salt_of(const char *name, char *out, size_t cap)
{
    size_t n = 0;
    if (!name || lower(name[0]) != 'm' || lower(name[1]) != 'o' || lower(name[2]) != 'd' || lower(name[3]) != 's' ||
        (name[4] != '/' && name[4] != '\\'))
        return 0;
    name += 5;
    while (name[n] && name[n] != '/' && name[n] != '\\') {
        if (n + 1 >= cap) return 0;
        out[n] = name[n];
        n++;
    }
    if (!n || !name[n] || !name[n + 1]) return 0;   /* a salt and something under it */
    out[n] = 0;
    return 1;
}

int sh_script_hooks_owner_of(const char *const *names, int count)
{
    char salt[SH_SCRIPT_SALT_MAX + 2];
    int i, m;
    if (!names || count <= 0 || !g_mod_count) return -1;
    for (i = 0; i < count; i++) {
        if (!salt_of(names[i], salt, sizeof salt)) continue;
        if ((m = sh_script_hooks_mod_find(salt)) >= 0) return m;
    }
    return -1;
}

sh_script_handle sh_script_hooks_record(uint32_t spawn_id, const char *const *names, int count, int *full)
{
    char *chain;
    size_t used = 0, total = 1;
    int i, mod;
    sh_script_handle h;
    if (full) *full = 0;
    mod = sh_script_hooks_owner_of(names, count);
    if (mod < 0) return 0;
    for (i = 0; i < count; i++) total += (names[i] ? strlen(names[i]) : 0) + 1;
    chain = (char *)malloc(total);
    if (!chain) { if (full) *full = 1; return 0; }
    chain[0] = 0;
    for (i = 0; i < count; i++) {
        size_t n = names[i] ? strlen(names[i]) : 0, k;
        if (!n) continue;
        if (used) chain[used++] = '\n';
        for (k = 0; k < n; k++) chain[used + k] = (char)lower((unsigned char)names[i][k]);
        used += n;
        chain[used] = 0;
    }
    h = sh_script_handles_claim(mod, spawn_id, chain, full);
    free(chain);
    return h;
}

/* ---- decisions ------------------------------------------------------------ */

/* Console requests belong to this Play. Keep the current realm through the old
 * scripts' end handlers and apply the selection only after a successful reload. */
static int g_request_client, g_present_as_client;

static void reset_presentation(void)
{
    g_request_client = g_present_as_client = 0;
}

int sh_script_hooks_tick_client(int detected)
{
    return detected == 0 && g_present_as_client ? 1 : detected;
}

int sh_script_tick_decide(const sh_script_tick_state *s)
{
    if (!s || s->open <= 0) return SH_SCRIPT_TICK_IDLE;
    if (s->in_tick) return SH_SCRIPT_TICK_REENTERED;
    if (s->on_main != 1) return s->on_main == 0 ? SH_SCRIPT_TICK_OFF_MAIN : SH_SCRIPT_TICK_UNKNOWN;
    if (s->is_client == 1) return SH_SCRIPT_TICK_CLIENT;
    if (s->is_client != 0) return SH_SCRIPT_TICK_UNKNOWN;
    if (s->loading == 1) return s->started ? SH_SCRIPT_TICK_LEFT : SH_SCRIPT_TICK_LOADING;
    if (s->loading != 0) return SH_SCRIPT_TICK_UNKNOWN;
    if (s->in_play == 1) return SH_SCRIPT_TICK_RUN;
    if (s->in_play == 0) return s->started ? SH_SCRIPT_TICK_END : SH_SCRIPT_TICK_NOT_PLAY;
    return SH_SCRIPT_TICK_UNKNOWN;
}

const char *sh_script_tick_name(int d)
{
    switch (d) {
    case SH_SCRIPT_TICK_RUN: return "run";
    case SH_SCRIPT_TICK_END: return "end";
    case SH_SCRIPT_TICK_LEFT: return "left the map";
    case SH_SCRIPT_TICK_CLIENT: return "client";
    case SH_SCRIPT_TICK_IDLE: return "idle";
    case SH_SCRIPT_TICK_REENTERED: return "re-entered";
    case SH_SCRIPT_TICK_OFF_MAIN: return "off the main thread";
    case SH_SCRIPT_TICK_UNKNOWN: return "state unknown";
    case SH_SCRIPT_TICK_LOADING: return "loading";
    case SH_SCRIPT_TICK_NOT_PLAY: return "not in Play";
    default: return "?";
    }
}

int sh_script_gate_opens(int gate)
{
    return gate == SH_SCRIPT_GATE_PLAY;
}

static const char *gate_name(int gate)
{
    return gate == SH_SCRIPT_GATE_PLAY ? "Play build" : gate == SH_SCRIPT_GATE_MAP_LOAD ? "map load" : "gate";
}

#include "../player_skin.h"
#include "../player_hud.h"
#include "api/ui/script_api_hud.h"
#ifdef SH_SCRIPT_PURE

static void hooks_log(const char *fmt, ...)
{
    (void)fmt;
}

/* The tests drive the mod table directly. */
void sh_script_hooks_test_reset(void)
{
    mods_clear();
}

/* Without the engine there is no Play: nothing is open and nothing reloads,
 * unless a test says a Play runs. */
static int g_test_play;

void sh_script_hooks_test_play(int on)
{
    g_test_play = on != 0;
    if (!g_test_play) reset_presentation();
}

int sh_script_hooks_open(void)
{
    return g_test_play;
}

int sh_script_hooks_reload(void)
{
    int n;
    if (!g_test_play) return 0;
    sh_script_map_close(0);
    n = sh_script_map_open();
    if (n > 0) g_present_as_client = g_request_client;
    else reset_presentation();
    return n > 0 ? n : 0;
}

#else /* the engine side ------------------------------------------------- */

#include "../backend_log.h"
#include "../feature_health.h"
#include "../entity.h"
#include "../hook.h"
#include "../engine_globals.h"
#include "../companion_engine.h"
#include "api/ai/script_api_ai.h"
#include "../../fault_shield/load_screen_stop.h"
#include "script_source.h"
#include "api/ui/script_hud_text.h"
#include "../commands.h"
#include "../cmd_lists.h"
#include "script_api_common.h"
#include "api/render/script_api_combat.h"
#include "api/weapon/weapon_objects.h"
#include "script_api_reflect.h"
#include "api/anim/script_api_body.h"
#include "script_api_game.h"
#include "api/physics/script_api_bind.h"
#include "api/player/script_api_player.h"
#include "api/player/script_api_camera.h"
#include "api/weapon/script_api_weapon.h"
#include "api/ui/script_api_hud.h"
#include "api/audio/script_api_audio.h"
#include "api/snapmap/script_api_snapmap.h"
#include "script_event_bus.h"
#include "script_hook_sites.h"
#include "api/net/script_api_net.h"
#include "../modscope.h"
#include "../modserve.h"

#define LOAD_SCREEN_RUNNING_BYTE 0x4B2   /* idLoadScreen thread: 1 while it draws (load_screen_stop.c) */
#define EDITOR_ACTIVE_BYTE       0x09    /* idSnapEditorLocal: set while editing, clear during every SnapMap Play */
#define CHAIN_MAX                9       /* an entityDef and its inherits in the mods namespace */

typedef void (*tick_fn)(void *superscript);
typedef unsigned char (*is_client_fn)(void *gm);
typedef void *(*lookup_fn)(void *gm, const uint32_t *spawn_id);

static tick_fn       g_orig_tick;
static void         *g_tick_target;
static is_client_fn  g_is_client;
static void         *g_lookup;           /* idGameLocal vtable +0x7F0, checked against the live vtable */
static const uint32_t *g_main_tid;
static const uint8_t *g_load_screen;     /* idLoadScreen; its first field is the thread object */
static const uint8_t *g_editor;          /* the idSnapEditorLocal singleton (glb "editor_singleton") */
static int           g_resolved;

static int           g_open;             /* states this map opened */
static int           g_started;          /* the runtime had a tick this map */
static int           g_in_tick;
static int           g_player_started;   /* player selections can run without a script VM */
static int           g_close_pending;    /* CancelMapChange during the tick: close after it */
static int           g_close_pending_handlers;
static uint32_t      g_frame;
static volatile LONG g_routing;          /* records are accepted for this map's states */
static volatile LONG g_full_logged;
static char *g_log_last;   /* the last line logged, malloc'd */
static int           g_vtable_checked;   /* 1 verified, -1 refused */
static double        g_time;             /* seconds of script frames this Play */
static LARGE_INTEGER g_last_frame;       /* the previous script frame's game milliseconds + 1 */

static void commit_combat_hooks(void);
static const uint8_t *g_proj_module;
static void          *g_proj_collide_base;
static sh_site_patch  g_proj_collide_site;

static void hooks_log(const char *fmt, ...)
{
    char *line;
    va_list ap;
    va_start(ap, fmt);
    line = sh_vtextf(fmt, ap);
    va_end(ap);
    if (!line) return;
    /* the same line again says nothing new */
    if (g_log_last && !strcmp(line, g_log_last)) { free(line); return; }
    backend_log(line);
    free(g_log_last);
    g_log_last = line;
}

/* Only access violations are contained; an engine idException must reach
 * the engine's own handler. */
static int av_only(DWORD code)
{
    return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

static void *read_ptr(const void *base, size_t off)
{
    void *p = NULL;
    __try { p = *(void * const *)((const uint8_t *)base + off); }
    __except (av_only(GetExceptionCode())) { p = NULL; }
    return p;
}

static void *vfn(void *obj, size_t slot)
{
    void **vt = obj ? (void **)read_ptr(obj, 0) : NULL;
    return vt ? read_ptr(vt, slot) : NULL;
}

static int on_main(void)
{
    uint32_t id = 0;
    if (!g_main_tid) return -1;
    __try { id = *(const volatile uint32_t *)g_main_tid; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
    if (!id) return -1;
    return id == GetCurrentThreadId() ? 1 : 0;
}

static int loading(void)
{
    if (!g_load_screen) return -1;
    __try {
        const uint8_t *thread = *(const uint8_t *const volatile *)g_load_screen;
        if (!thread) return 0;
        return *(const volatile uint8_t *)(thread + LOAD_SCREEN_RUNNING_BYTE) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

/* 1 during SnapMap Play of any kind (the editor is inactive), 0 while the
 * editor is active, -1 unknown. */
static int editor_inactive(void)
{
    uint8_t active;
    if (!g_editor) return -1;
    __try { active = *(const volatile uint8_t *)(g_editor + EDITOR_ACTIVE_BYTE); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
    return active ? 0 : 1;
}

static int is_client(void)
{
    void *gm = sh_entity_gamemgr();
    if (!gm || !g_is_client) return -1;
    return g_is_client(gm) ? 1 : 0;
}

/* idGameLocal vtable +0x7F8: the +0x7F0 lookup, then the idEntity cast
 * (VK 0x1403912A0, GL 0x140390B70). Used once the live game's +0x7F0 slot is
 * proven to hold the resolved lookup (checked once, at the first resolve). */
static int vtable_ok(void);

static void *resolve_spawn_id(uint32_t spawn_id)
{
    void *gm = sh_entity_gamemgr();
    lookup_fn f;
    if (!gm || !vtable_ok()) return NULL;
    f = (lookup_fn)vfn(gm, SH_SCRIPT_GAME_LOOKUP_SLOT + 8);
    return f ? f(gm, &spawn_id) : NULL;
}

static int vtable_ok(void)
{
    void *gm;
    if (g_vtable_checked) return g_vtable_checked == 1;
    gm = sh_entity_gamemgr();
    if (!gm) return 0;
    g_vtable_checked = vfn(gm, SH_SCRIPT_GAME_LOOKUP_SLOT) == g_lookup ? 1 : -1;
    if (g_vtable_checked != 1)
        hooks_log("Mod scripts are unavailable: the game's entity lookup is not where this version of Snapmap+ "
                  "expects it.");
    return g_vtable_checked == 1;
}

static uint32_t spawn_id_of(void *entity)
{
    void *gm = sh_entity_gamemgr();
    uint32_t id = SH_SCRIPT_SPAWN_ID_NONE;
    if (!gm || !entity) return id;
    __try {
        int num = *(const int *)((const uint8_t *)entity + SH_SCRIPT_ENT_NUMBER);
        if (num >= 0 && num < SH_SCRIPT_ENT_NUMBER_WORLD)
            id = *(const uint32_t *)((const uint8_t *)gm + SH_SCRIPT_GAME_SPAWN_IDS + (size_t)num * 4);
    } __except (av_only(GetExceptionCode())) {
        id = SH_SCRIPT_SPAWN_ID_NONE;
    }
    return id;
}

/* End-of-map state includes the client warning, even without a Lua state. */
/* The script policy can leave zero Lua states. Keep just the HUD notification
 * alive until a client frame has a player and an initialized message clip. */
static const char *g_script_warning;
static ULONGLONG g_warning_until;
static int g_warning_printed;

static void client_warning(void)
{
    static const float white[4] = {1, 1, 1, 1};
    const char *clip = "snapmapPlusScriptsOff";
    if (!g_warning_printed) {
        sh_printf("%s\n", g_script_warning);
        g_warning_printed = 1;
    }
    if (!g_warning_until) {
        if (sh_script_hud_text(sh_script_api_local_player(), clip, 2, g_script_warning, white))
            g_warning_until = GetTickCount64() + 8000;
    } else if (GetTickCount64() >= g_warning_until &&
               sh_script_hud_text(sh_script_api_local_player(), clip, 2, "", NULL)) {
        g_script_warning = NULL;
    }
}

/* Stop routing before running the end handlers and closing each state. */
static void map_close(int run_end_handlers)
{
    g_script_warning = NULL;
    g_player_started = 0;
    sh_cmd_map_target_clear();
    /* A map with built-in relays and no Lua states still owns reliable
     * queues. There is no VM closer to release those at this gate. */
    if (!g_open && (sh_skin_running() || sh_player_hud_running())) sh_script_net_reset();
    sh_skin_map_end();
    if (!g_open) {
        sh_player_hud_map_end();
        sh_script_game_map_cvars_end();
        g_close_pending = 0;
        return;
    }
    InterlockedExchange(&g_routing, 0);
    sh_script_map_close(run_end_handlers);
    sh_player_hud_map_end();
    sh_site_patch_restore(&g_proj_collide_site);
    reset_presentation();
    sh_script_set_realm(SH_API_REALM_SERVER);
    mods_clear();
    sh_script_combat_reset();
    sh_script_handles_reset();
    sh_script_touch_reset();
    sh_ai_destructible_reset();     /* a map's scripts name their destructibles again */
    g_open = 0;
    g_started = 0;
    g_frame = 0;
    g_time = 0;
    g_last_frame.QuadPart = 0;
    g_close_pending = 0;
}

static int prologue_ok(void)
{
    int same = 0;
    __try { same = !memcmp(g_tick_target, k_script_tick_prologue, SH_SCRIPT_TICK_STOLEN); }
    __except (EXCEPTION_EXECUTE_HANDLER) { same = 0; }
    return same;
}

/* The frame time from the game clock (idGameLocal vtable +0x220): game milliseconds since the previous
 * script frame, 0 for the first. g_last_frame holds the previous milliseconds plus one (0: none yet); an
 * unreadable clock is logged once and script time stands still for that frame. */
static double frame_seconds(void)
{
    static volatile LONG logged;
    int ms = 0;
    double dt = 0;
    if (!sh_script_api_now_ms(&ms)) {
        if (!InterlockedExchange(&logged, 1))
            hooks_log("Mod scripts: the game clock could not be read, so script time does not advance this frame.");
        return 0;
    }
    if (g_last_frame.QuadPart && (LONGLONG)ms + 1 >= g_last_frame.QuadPart)
        dt = (double)((LONGLONG)ms + 1 - g_last_frame.QuadPart) / 1000.0;
    g_last_frame.QuadPart = (LONGLONG)ms + 1;
    g_time += dt;
    return dt;
}

static void run_tick(void)
{
    sh_script_tick_state s;
    int d;
    if (on_main() != 1) return;
    memset(&s, 0, sizeof s);
    s.open = g_open;
    int net_selections = sh_player_hud_running() || sh_skin_running();
    int selections = net_selections || sh_script_game_target_cvars_running();
    if (!s.open && !g_script_warning && !selections) return;
    s.in_tick = g_in_tick;
    s.on_main = 1;
    s.is_client = sh_script_hooks_tick_client(is_client());
    s.loading = loading();
    s.in_play = editor_inactive();
    if (g_script_warning && !s.in_tick && s.is_client == 1 && s.loading == 0 && s.in_play == 1)
        client_warning();
    if (!s.open && g_player_started && !s.in_tick && (s.loading == 1 || s.in_play == 0)) {
        map_close(0);
        return;
    }
    if (selections && !s.in_tick && s.loading == 0 && s.in_play == 1 && s.is_client >= 0) {
        g_in_tick = g_player_started = 1;
        if (!s.open && net_selections) sh_script_net_drain();
        sh_skin_frame();
        if (!g_close_pending && sh_player_hud_running()) {
            sh_player_hud_frame();
            if (!s.open && !g_close_pending) sh_script_hud_tick();
        }
        g_in_tick = 0;
        if (g_close_pending) { map_close(g_close_pending_handlers); return; }
    }
    if (!s.open) return;
    s.started = g_started;
    d = sh_script_tick_decide(&s);
    switch (d) {
    case SH_SCRIPT_TICK_RUN: {
        double dt;
        sh_script_set_realm(SH_API_REALM_SERVER);
        g_in_tick = 1;
        g_started = 1;
        g_frame++;
        dt = frame_seconds();
        sh_script_api_frame();
        __try {
            sh_script_tick(g_time, dt);
        } __except (av_only(GetExceptionCode())) {
            hooks_log("Mod scripts stopped for this map after an internal fault in Snapmap+; the game goes on. "
                      "Please report it with this log.");
            g_close_pending = 1;
            g_close_pending_handlers = 0;
        }
        g_in_tick = 0;
        if (g_close_pending) map_close(g_close_pending_handlers);
        break;
    }
    case SH_SCRIPT_TICK_END:
        map_close(1);
        break;
    case SH_SCRIPT_TICK_LEFT:
        map_close(0);
        break;
    case SH_SCRIPT_TICK_CLIENT: {
        /* M2 Client Presentation Realm: allow co-op clients to run presentation scripts
         * (camera, hud, ui, player_input, player_anim, audio, draw3d, net, read-only queries)
         * and client-safe frame tickers (including sh_script_audio_tick for 3D entity-attached
         * PCM/speech voices) via sh_script_tick once loaded and in Play, refusing server mutations. */
        double dt;
        if (s.loading == 1) {
            if (s.started) map_close(0);
            break;
        }
        if (s.loading != 0) break;
        if (s.in_play == 0) {
            if (s.started) map_close(1);
            break;
        }
        if (s.in_play != 1) break;
        if (!g_started)
            hooks_log("SCRIPTS: running mod scripts in client presentation realm");
        sh_script_set_realm(SH_API_REALM_CLIENT);
        g_in_tick = 1;
        g_started = 1;
        g_frame++;
        dt = frame_seconds();
        __try {
            sh_script_api_frame();
            sh_script_tick(g_time, dt);
        } __except (av_only(GetExceptionCode())) {
            hooks_log("Mod scripts stopped for this map after an internal fault in Snapmap+; the game goes on. "
                      "Please report it with this log.");
            g_close_pending = 1;
            g_close_pending_handlers = 0;
        }
        g_in_tick = 0;
        if (g_close_pending) map_close(g_close_pending_handlers);
        break;
    }
    default:
        break;
    }
}

/* The SuperScript per-frame wrapper (script_hooks.h: main thread, inside
 * idGameLocal::RunFrame after the entity think loop). */
static void tick_detour(void *superscript)
{
    g_orig_tick(superscript);
    run_tick();
}

static int commit_tick(const char *phase)
{
    void *tramp;
    if (g_orig_tick && hook_is_installed((void *)g_orig_tick)) return 1;
    if (!prologue_ok()) {
        hooks_log("Mod scripts are unavailable: the game's frame function is not the expected one (another tool "
                  "may have changed it).");
        return 0;
    }
    tramp = hook_prepare(g_tick_target, (void *)tick_detour, SH_SCRIPT_TICK_STOLEN);
    if (!tramp) {
        hooks_log("Mod scripts are unavailable: the frame hook could not be prepared (%s).", hook_last_failure());
        return 0;
    }
    g_orig_tick = (tick_fn)tramp;
    if (hook_commit(tramp) != B2_PATCH_OK) {
        if (hook_unpatch(tramp)) g_orig_tick = NULL;
        hooks_log("Mod scripts are unavailable: the frame hook could not be installed.");
        return 0;
    }
    hooks_log("SCRIPTS: frame hook installed at %p (%s)", g_tick_target, phase);
    return 1;
}

int sh_script_player_start_tick(void)
{
    return g_resolved && commit_tick("Player selections");
}

void sh_script_hooks_gate(int gate)
{
    int n;
    if (!g_resolved) return;
    if (on_main() != 1) return;   /* both gates are main-thread gates; another caller is ignored */
    if (g_in_tick) return;        /* a gate cannot run inside the frame; never close under the runtime */
    map_close(0);                 /* the departed map's entities are gone at a map gate */
    InterlockedExchange(&g_full_logged, 0);
    free(g_log_last);
    g_log_last = NULL;            /* a new map may say again what the last one said */
    sh_script_handles_reset();
    sh_script_touch_reset();
    sh_ai_destructible_reset();     /* a map's scripts name their destructibles again */
    if (!sh_script_gate_opens(gate)) return;
    n = sh_script_map_open();
    const char *warning = n >= 0 ? sh_script_source_warning(1) : NULL;
    if ((n > 0 || warning) && !commit_tick(gate_name(gate))) {
        sh_script_map_close(0);
        mods_clear();
        return;
    }
    g_script_warning = warning;   /* the first client frame decides whether to show it */
    g_warning_until = 0;
    g_warning_printed = 0;
    if (n <= 0) {
        if (n < 0) hooks_log("Mod scripts do not run in this map: its mods could not be read.");
        sh_script_map_close(0);
        mods_clear();
        return;
    }
    commit_combat_hooks();
    sh_script_combat_reset();
    g_open = n;
    g_started = 0;
    g_time = 0;
    g_last_frame.QuadPart = 0;
    InterlockedExchange(&g_routing, 1);
    hooks_log("SCRIPTS: %d mod(s) with scripts prepared at the %s", n, gate_name(gate));
}

int sh_script_hooks_open(void)
{
    return g_open > 0;
}

int sh_script_hooks_reload(void)
{
    int n;
    if (!g_resolved || !g_open || g_in_tick || on_main() != 1) return 0;
    InterlockedExchange(&g_routing, 0);
    sh_script_module_reload(1);
    sh_script_map_close(g_started);
    sh_site_patch_restore(&g_proj_collide_site);
    mods_clear();
    sh_script_combat_reset();     /* restore live actors before releasing their handles */
    sh_script_handles_reset();
    sh_script_touch_reset();
    sh_ai_destructible_reset();     /* a map's scripts name their destructibles again */
    g_open = 0;
    g_started = 0;
    g_time = 0;
    g_last_frame.QuadPart = 0;
    n = sh_script_map_open();
    if (n <= 0) {
        sh_script_module_reload(0);
        sh_script_map_close(0);
        mods_clear();
        reset_presentation();
        sh_script_set_realm(SH_API_REALM_SERVER);
        return 0;
    }
    g_present_as_client = g_request_client;
    g_open = n;
    InterlockedExchange(&g_routing, 1);
    return n;
}

sh_script_handle sh_script_hooks_record_live(void *entity, uint32_t spawn_id, int *full)
{
    const char *names[CHAIN_MAX];
    int count = sh_companions_def_chain(entity, names, CHAIN_MAX);
    return sh_script_record_actor(entity, spawn_id, names, count, sh_script_ai_behavior, full);
}

int sh_script_hooks_walk_live(void)
{
    void *gm = sh_entity_gamemgr();
    int num, added = 0;
    if (!g_open || !gm || !vtable_ok()) return 0;
    for (num = 0; num < SH_SCRIPT_ENT_NUMBER_WORLD; num++) {
        uint32_t id;
        void *ent;
        int mod, full = 0;
        id = *(const uint32_t *)((const uint8_t *)gm + SH_SCRIPT_GAME_SPAWN_IDS + (size_t)num * 4);
        if (id == SH_SCRIPT_SPAWN_ID_NONE || id == SH_SCRIPT_SPAWN_ID_WORLD) continue;
        if (sh_script_handles_find(id, &mod) && mod >= 0) continue;
        ent = resolve_spawn_id(id);
        if (!ent) continue;
        if (sh_script_hooks_record_live(ent, id, &full)) added++;
        else if (full) break;
    }
    return added;
}

static void scan_placed_entities(void)
{
    int walked = 0;
    __try { walked = sh_script_hooks_walk_live(); }
    __except (av_only(GetExceptionCode())) {
        hooks_log("Mod scripts: a fault while reading the map's entities was contained; entities the spawn "
                  "hook did not see are not driven by their scripts.");
    }
    if (walked) hooks_log("SCRIPTS: %d placed entities recorded from the live entity list", walked);
}

int sh_script_hooks_spawn_wanted(void)
{
    return g_open > 0;
}

void sh_script_hooks_after_spawn(void *entity, const char *const *names, int count)
{
    int full = 0;
    uint32_t id;
    if (!g_open || !entity) return;
    if (!count && !sh_script_enemy_bindings_ready()) return;
    if (is_client() == 1) return;   /* a client's entities are the server's; it runs no script */
    id = spawn_id_of(entity);
    if (!sh_script_record_actor(entity, id, names, count, sh_script_ai_behavior, &full) &&
        full && !InterlockedExchange(&g_full_logged, 1))
        hooks_log("Mod scripts: there was not enough memory to record a scripted entity.");
}

void sh_script_hooks_map_cancel(int aborting)
{
    g_script_warning = NULL;
    if (g_in_tick) {
        g_close_pending = 1;
        g_close_pending_handlers = 0;
        return;
    }
    map_close(!aborting && g_started);
}

int sh_script_hooks_on_game_thread(void) { return on_main() == 1; }

int sh_script_hooks_in_play(void) { return editor_inactive(); }

sh_script_handle sh_script_hooks_handle_of(void *entity, int *mod)
{
    if (mod) *mod = -1;
    if (!g_routing || !entity) return 0;
    return sh_script_handles_find(spawn_id_of(entity), mod);
}

uint32_t sh_script_hooks_frame(void)
{
    return g_frame;
}

static void *own(const sig_result *r, int i)
{
    return r[i].status == SIG_OK ? (void *)r[i].addr : NULL;
}

/* ---- damage, death, pain, animation notify and projectile hooks ----------
 *
 * Six detours, committed with the frame hook at the first Play with scripts and never unhooked. Each calls the
 * engine's own function, then posts one record to the queue of the mod whose entity it concerns (script_queue.h);
 * no Lua runs inside them, and they may run on AI prethink and animWeb job threads.
 *   OnDamage dispatcher  (entity, attacker spawn id, amount): damage reported by SuperScript; for an idAI2
 *                        the Damage_Apply record (per-thread context) adds the decl, first-hit zone, direction.
 *   Damage_Apply         (ai, record): sets the context, calls through, clears it.
 *   idPlayer::Damage     verifies health and armor loss from an attack on a player.
 *   idAI2::Killed        (ai, inflictor, attacker, parms, ...): the death, once per entity.
 *   SetPainReaction      (ai, reaction, ms): a pain reaction started, with the last hit's decl and attacker.
 *   OnAnimNotify         (entity, message): an md6 row ae_notify "<message>" ran.
 *   idProjectile::Launch (projectile, owner, origin, axis, ...): a scripted entity's shot or a player's mod shot. */

typedef void (*on_damage_fn)(void *entity, uint32_t attacker_spawn_id, float amount);
typedef void (*damage_apply_fn)(void *ai, void *record);
typedef void (*killed_fn)(void *ai, void *inflictor, void *attacker, void *parms, uint64_t a5, void *a6, void *a7,
                          uint64_t a8);
typedef void (*set_pain_fn)(void *ai, int reaction, int ms);
typedef void (*anim_notify_fn)(void *entity, const char *message);
typedef void (*launch_fn)(void *projectile, void *owner, const float *origin, const float *axis, void *a5,
                          uint64_t a6, uint64_t a7, uint64_t a8);
typedef int  (*proj_collide_fn)(void *projectile, int body_id_flags, const uint8_t *collision, const float *velocity);

typedef struct combat_hook {
    const char *what;            /* for the log line */
    void       *target;
    void       *detour;
    size_t      stolen;
    size_t      rip_load;        /* non-zero: use hook_prepare_rip_load at this byte offset */
    uint8_t     bytes[48];   /* the window as resolved (hook_prepare takes at most 48) */
    void       *tramp;
} combat_hook;

enum { CH_ON_DAMAGE, CH_DAMAGE_APPLY, CH_PLAYER_DAMAGE, CH_DEMON_DAMAGE, CH_PLAYER_DEATH, CH_DEMON_DEATH, CH_LANDING, CH_AI_DAMAGE, CH_KILLED, CH_SET_PAIN, CH_ANIM_NOTIFY, CH_LAUNCH, CH_AF_START, CH_COUNT };
static combat_hook g_ch[CH_COUNT];
static void (*g_ai_self_event)(void *ai, void *receiver, void *event_def);
static void *g_start_ragdoll;

static void af_start_detour(void *figure)
{
    ((void (*)(void *))g_ch[CH_AF_START].tramp)(figure);
    sh_script_body_af_started(figure);
}

static int af_gravity(void *physics, float v[3], int write)
{
    __try {
        void **methods=*(void ***)physics;
        if (write) ((void (*)(void *, const float *))methods[0xc0 / sizeof(void *)])(physics,v);
        else memcpy(v,((const float *(*)(void *))methods[0xc8 / sizeof(void *)])(physics),3*sizeof(float));
    } __except (av_only(GetExceptionCode())) { return 0; }
    return 1;
}
static int         g_ch_committed;
static DWORD       g_damage_tls = TLS_OUT_OF_INDEXES;
static __declspec(thread) sh_script_player_hit *t_player_hit;
static uint32_t g_player_health, g_player_armor;

typedef struct damage_ctx { void *ai; const uint8_t *record; struct damage_ctx *outer; } damage_ctx;

/* A whole copy of an engine string (malloc'd), or NULL when it is unreadable. */
static char *engine_dup(const char *s)
{
    size_t n = 0;
    char *out;
    if (!s) return NULL;
    __try { n = strlen(s); } __except (av_only(GetExceptionCode())) { return NULL; }
    out = (char *)malloc(n + 1);
    if (!out) return NULL;
    __try { memcpy(out, s, n); out[n] = 0; } __except (av_only(GetExceptionCode())) { free(out); return NULL; }
    return out;
}

/* The name of the decl at `decl` (idDecl +0x08), malloc'd; NULL when unreadable. */
static char *decl_name(const void *decl)
{
    return engine_dup((const char *)read_ptr(decl, SH_COMBAT_DECL_NAME));
}

/* A handle a script can hold for an entity, by spawn id (0 for none or the world). */
static sh_script_handle handle_for_id(uint32_t id)
{
    sh_script_handle h;
    if (id == SH_SCRIPT_SPAWN_ID_NONE || id == SH_SCRIPT_SPAWN_ID_WORLD) return 0;
    h = sh_script_handles_find(id, NULL);
    return h ? h : sh_script_handles_ref(id);
}

static sh_script_handle handle_for(void *entity)
{
    return entity ? handle_for_id(spawn_id_of(entity)) : 0;
}

static void on_damage_detour(void *entity, uint32_t attacker_id, float amount)
{
    sh_script_event ev;
    damage_ctx *ctx;
    char *decl = NULL, *zone = NULL;
    int mod = -1, source;
    sh_script_handle self, attacker;
    ((on_damage_fn)g_ch[CH_ON_DAMAGE].tramp)(entity, attacker_id, amount);
    if (!g_routing) return;
    if (t_player_hit && t_player_hit->player == entity) return;
    source = sh_script_hit_recipient(attacker_id, &attacker);
    self = sh_script_hooks_handle_of(entity, &mod);
    if (!self || mod < 0) {
        if (source < 0) return;
        self = handle_for(entity);
        if (!self) return;
    }
    memset(&ev, 0, sizeof ev);
    ev.kind = SH_SCRIPT_EV_DAMAGE;
    ev.self = self;
    ev.other = attacker ? attacker : handle_for_id(attacker_id);
    ev.amount = amount;
    ctx = g_damage_tls != TLS_OUT_OF_INDEXES ? (damage_ctx *)TlsGetValue(g_damage_tls) : NULL;
    if (ctx && ctx->ai == entity) {
        const uint8_t *rec = ctx->record;
        const char *zone_at = NULL;
        void *decl_at = NULL;
        __try {
            int hits = *(const int *)(rec + SH_COMBAT_REC_HITS), i;
            ev.third = handle_for(*(void * const *)(rec + SH_COMBAT_REC_INFLICTOR));
            decl_at = *(void * const *)(rec + SH_COMBAT_REC_DECL);
            memcpy(ev.vec, rec + SH_COMBAT_REC_DIR, 3 * sizeof(float));
            ev.flags |= SH_SCRIPT_EVF_VEC;
            /* the engine's own record: at most SH_COMBAT_REC_ZONES_MAX hits are laid out in it */
            if (hits > SH_COMBAT_REC_ZONES_MAX) hits = SH_COMBAT_REC_ZONES_MAX;
            for (i = 0; i < hits && !zone_at; i++) {
                const char *const *z = *(const char *const *const *)(rec + SH_COMBAT_REC_ZONE + (size_t)i * 8);
                if (z && *z && **z) zone_at = *z;
            }
        } __except (av_only(GetExceptionCode())) {
            ev.flags = 0;
            decl_at = NULL;
            zone_at = NULL;
        }
        decl = decl_name(decl_at);
        zone = engine_dup(zone_at);
        ev.text2 = zone;
    }
    if (mod >= 0) sh_script_combat_note_hit(self, relative_name(mod, decl), ev.other, amount);
    sh_script_hooks_queue_damage(mod, source, &ev, decl);
    free(decl);
    free(zone);
}

static void damage_apply_detour(void *ai, void *record)
{
    damage_ctx ctx;
    int tls = g_damage_tls != TLS_OUT_OF_INDEXES;
    if (g_routing && g_ai_self_event && sh_script_combat_ragdolls_pending()) {
        int mod = -1;
        sh_script_handle owner = sh_script_hooks_handle_of(ai, &mod);
        int result = *(const int *)((const uint8_t *)record + SH_COMBAT_REC_RESULT);
        if (mod >= 0 && sh_script_combat_ragdoll_hit(owner, result, is_client() == 0))
            g_ai_self_event(ai, ai, g_start_ragdoll);
    }
    ctx.ai = ai;
    ctx.record = (const uint8_t *)record;
    ctx.outer = tls ? (damage_ctx *)TlsGetValue(g_damage_tls) : NULL;
    if (tls) TlsSetValue(g_damage_tls, &ctx);
    ((damage_apply_fn)g_ch[CH_DAMAGE_APPLY].tramp)(ai, record);
    if (tls) TlsSetValue(g_damage_tls, ctx.outer);
}

static int player_vitals_layout(void)
{
    const sh_rf_host *h = sh_script_reflect_host();
    sh_rf_field hp, components, cur;
    uint32_t stride;
    if (!h || !sh_rf_find_field(h, "idPlayer", "playerHealth", &hp) ||
        !sh_rf_find_field(h, hp.type, "components", &components) ||
        !h->class_size(h->ctx, components.type, &stride) || !stride ||
        components.size / stride < 2 || !sh_rf_find_field(h, components.type, "cur", &cur) ||
        strcmp(cur.type, "float") || cur.size != sizeof(float)) return 0;
    g_player_health = hp.offset + components.offset + cur.offset;
    g_player_armor = g_player_health + stride;
    return 1;
}

static int player_vitality(const void *player, float *total)
{
    const uint8_t *p = (const uint8_t *)player;
    float health, armor, max_hp;
    if (sh_script_api_kind((void *)player) == SH_SCRIPT_KIND_DEMON_PLAYER) {
        if (!sh_script_api_health((void *)player, &health, &max_hp)) return 0;
        *total = health > 0 ? health : 0;
        return 1;
    }
    if (!g_player_armor) return 0;
    __try {
        health = *(const float *)(p + g_player_health);
        armor = *(const float *)(p + g_player_armor);
    } __except (av_only(GetExceptionCode())) { return 0; }
    *total = (health > 0 ? health : 0) + (armor > 0 ? armor : 0);
    return 1;
}

typedef struct landing_ctx {
    void *player;
    float height, velocity[3];
} landing_ctx;

static __declspec(thread) landing_ctx *t_fall;

static void push_damage_vec(lua_State *L, const float v[3])
{
    lua_newtable(L);
    lua_pushnumber(L, v[0]); lua_setfield(L, -2, "x");
    lua_pushnumber(L, v[1]); lua_setfield(L, -2, "y");
    lua_pushnumber(L, v[2]); lua_setfield(L, -2, "z");
    lua_getfield(L, LUA_REGISTRYINDEX, "snapmap.Vec3");
    lua_setmetatable(L, -2);
}

static void push_fall(lua_State *L, const landing_ctx *fall)
{
    lua_createtable(L, 0, 2);
    lua_pushnumber(L, fall->height); lua_setfield(L, -2, "height");
    push_damage_vec(L, fall->velocity); lua_setfield(L, -2, "velocity");
}

static int push_landing(lua_State *L, void *raw)
{
    landing_ctx *fall = raw;
    sh_script_push_entity(L, handle_for(fall->player));
    push_fall(L, fall);
    return 2;
}

/* The test runs on airborne and grounded steps alike. Snapshot the old
 * apex and incoming velocity before the engine resets them on contact.
 * Only Damage inside this call receives the fall filter context. */
static void landing_detour(void *player, const float *origin, const float *velocity)
{
    typedef void (*landing_fn)(void *, const float *, const float *);
    landing_fn orig = (landing_fn)g_ch[CH_LANDING].tramp;
    landing_ctx fall = { player }, *outer = t_fall;
    const uint8_t *p = player;
    if (!g_routing || !sh_script_on_owner_thread() || p[0x14d98] || !origin || !velocity ||
        (!sh_script_hook_active(SH_SCRIPT_HOOK_PLAYER_LAND) &&
         !sh_script_hook_active(SH_SCRIPT_HOOK_BEFORE_DAMAGE))) {
        orig(player, origin, velocity);
        return;
    }
    /* Player fall distance includes the engine's 16 unit step allowance. */
    fall.height = *(const float *)(p + 0x14d90) - *(const float *)(p + 0x14e58 + SH_PHYS_ORIGIN_OFF + 8) + 16.0f;
    memcpy(fall.velocity, velocity, sizeof fall.velocity);
    t_fall = &fall;
    __try { orig(player, origin, velocity); }
    __finally { t_fall = outer; }
    if (p[0x14d98] && p[0x16990] && sh_script_hook_active(SH_SCRIPT_HOOK_PLAYER_LAND))
        sh_script_hook_dispatch_on(SH_SCRIPT_HOOK_PLAYER_LAND, player, push_landing, NULL, &fall);
}

typedef struct before_damage_ctx {
    uint64_t view;
    const landing_ctx *fall;
    sh_script_handle victim_h;
    sh_script_handle attacker_h;
    sh_script_handle inflictor_h;
    const char *decl;
    float scale;
    int has_dir;
    float dir[3];
    int cancel;
    void *redirect;
} before_damage_ctx;

static int push_before_damage(lua_State *L, void *raw)
{
    before_damage_ctx *c = (before_damage_ctx *)raw;
    sh_script_push_entity(L, c->victim_h);
    lua_newtable(L);
    sh_weapon_damage_fields(L, c->view);
    sh_script_push_entity(L, c->attacker_h);
    lua_setfield(L, -2, "attacker");
    sh_script_push_entity(L, c->inflictor_h);
    lua_setfield(L, -2, "inflictor");
    lua_pushstring(L, c->decl ? c->decl : "");
    lua_setfield(L, -2, "damage");
    lua_pushnumber(L, (lua_Number)c->scale);
    lua_setfield(L, -2, "scale");
    if (c->fall) { push_fall(L, c->fall); lua_setfield(L, -2, "fall"); }
    if (c->has_dir) {
        push_damage_vec(L, c->dir);
        lua_setfield(L, -2, "direction");
    }
    return 2;
}

/* A filter (docs/engine-api.md): a cancel stops the chain (1); a transform (scale, target) changes what the next
 * mod's handler sees and lets it run (0). */
static int consume_before_damage(lua_State *L, int base, int nret, void *raw)
{
    before_damage_ctx *c = (before_damage_ctx *)raw;
    int t;
    if (nret <= 0) return 0;
    t = lua_type(L, base);
    if (t == LUA_TNIL) return 0;
    if (t == LUA_TBOOLEAN) {
        if (!lua_toboolean(L, base)) { c->cancel = 1; return 1; }
        return 0;
    }
    if (t == LUA_TNUMBER) {
        double mult = lua_tonumber(L, base);
        if (mult != mult || mult <= 0.0) { c->cancel = 1; return 1; }
        c->scale = (float)(c->scale * mult);
        return 0;
    }
    if (t == LUA_TTABLE) {
        lua_getfield(L, base, "cancel");
        if (lua_toboolean(L, -1)) { lua_pop(L, 1); c->cancel = 1; return 1; }
        lua_pop(L, 1);
        lua_getfield(L, base, "scale");
        if (lua_type(L, -1) == LUA_TNUMBER) {
            double s = lua_tonumber(L, -1);
            if (s != s || s <= 0.0) { lua_pop(L, 1); c->cancel = 1; return 1; }
            c->scale = (float)s;
        }
        lua_pop(L, 1);
        lua_getfield(L, base, "target");
        if (lua_type(L, -1) == LUA_TUSERDATA) {
            sh_script_handle th = (sh_script_handle)sh_script_check_entity(L, -1, "before_damage");
            void *te = th ? sh_script_handle_entity(th) : NULL;
            if (te) { c->redirect = te; c->victim_h = th; }
        }
        lua_pop(L, 1);
        return 0;
    }
    return 0;
}

static __declspec(thread) int t_before_damage_depth;

/* Returns 1 to proceed (possibly with updated *scale / *redirect), 0 to cancel damage completely. */
static int before_damage_check(void *victim, void *inflictor, void *attacker, void *parms,
                               float *scale, const float *dir, const void *trace, void **redirect_out)
{
    before_damage_ctx ctx;
    char *decl = NULL;
    if (redirect_out) *redirect_out = NULL;
    if (!g_routing || !sh_script_hook_active(SH_SCRIPT_HOOK_BEFORE_DAMAGE)) return 1;
    if (!sh_script_on_owner_thread()) return 1;
    if (t_before_damage_depth >= 4) return 1;
    memset(&ctx, 0, sizeof ctx);
    if (t_fall && t_fall->player == victim && !t_before_damage_depth) ctx.fall = t_fall;
    ctx.victim_h = handle_for(victim);
    if (!ctx.victim_h) return 1;
    ctx.attacker_h = handle_for(attacker);
    ctx.inflictor_h = handle_for(inflictor);
    decl = decl_name(read_ptr(parms, SH_COMBAT_PARMS_DECL));
    ctx.decl = decl;
    ctx.scale = *scale;
    if (dir) {
        __try { memcpy(ctx.dir, dir, sizeof ctx.dir); ctx.has_dir = 1; }
        __except (av_only(GetExceptionCode())) { ctx.has_dir = 0; }
    }
    ctx.view = sh_weapon_damage_begin(parms, trace);
    t_before_damage_depth++;
    sh_script_hook_dispatch_on(SH_SCRIPT_HOOK_BEFORE_DAMAGE, victim, push_before_damage, consume_before_damage, &ctx);
    t_before_damage_depth--;
    sh_weapon_damage_end(ctx.view);
    free(decl);
    if (ctx.cancel) return 0;
    *scale = ctx.scale;
    if (redirect_out && ctx.redirect && ctx.redirect != victim) *redirect_out = ctx.redirect;
    return 1;
}

typedef struct after_damage_ctx {
    before_damage_ctx base;
    float dealt;
    float health;
    int has_health;
    int killed;
} after_damage_ctx;

static int push_after_damage(lua_State *L, void *raw)
{
    after_damage_ctx *c = (after_damage_ctx *)raw;
    push_before_damage(L, &c->base);
    lua_pushnumber(L, (lua_Number)c->dealt);
    lua_setfield(L, -2, "dealt");
    if (c->has_health) {
        lua_pushnumber(L, (lua_Number)c->health);
        lua_setfield(L, -2, "health");
    }
    lua_pushboolean(L, c->killed);
    lua_setfield(L, -2, "killed");
    return 2;
}

static __declspec(thread) int t_after_damage_depth;

static void after_damage_notify(void *victim, void *inflictor, void *attacker, void *parms,
                                float scale, const float *dir, const void *trace, float dealt)
{
    after_damage_ctx ctx;
    const sh_script_engine *engine;
    char *decl = NULL;
    float cur = 0.0f, max = 0.0f;
    if (!g_routing || !sh_script_hook_active(SH_SCRIPT_HOOK_AFTER_DAMAGE)) return;
    if (!sh_script_on_owner_thread() || t_after_damage_depth >= 4) return;
    memset(&ctx, 0, sizeof ctx);
    ctx.base.victim_h = handle_for(victim);
    if (!ctx.base.victim_h) return;
    ctx.base.attacker_h = handle_for(attacker);
    ctx.base.inflictor_h = handle_for(inflictor);
    decl = decl_name(read_ptr(parms, SH_COMBAT_PARMS_DECL));
    ctx.base.decl = decl;
    ctx.base.scale = scale;
    if (dir) {
        __try { memcpy(ctx.base.dir, dir, sizeof ctx.base.dir); ctx.base.has_dir = 1; }
        __except (av_only(GetExceptionCode())) { ctx.base.has_dir = 0; }
    }
    ctx.dealt = dealt;
    engine = sh_script_api_engine();
    if (sh_script_api_kind(victim) == SH_SCRIPT_KIND_PLAYER && g_player_health) {
        cur = *(const float *)((const uint8_t *)victim + g_player_health);
        ctx.has_health = 1;
        ctx.health = cur;
        ctx.killed = cur <= 0.0f;
    } else if ((sh_script_api_kind(victim) == SH_SCRIPT_KIND_AI ||
                sh_script_api_kind(victim) == SH_SCRIPT_KIND_DEMON_PLAYER) &&
               engine && engine->ai_health && engine->ai_health(victim, &cur, &max)) {
        ctx.has_health = 1;
        ctx.health = cur;
        ctx.killed = cur <= 0.0f;
    }
    ctx.base.view = sh_weapon_damage_begin(parms, trace);
    t_after_damage_depth++;
    sh_script_hook_dispatch_on(SH_SCRIPT_HOOK_AFTER_DAMAGE, victim, push_after_damage, NULL, &ctx);
    t_after_damage_depth--;
    sh_weapon_damage_end(ctx.base.view);
    free(decl);
}

/* Damage as every actor class's virtual slot takes it: seven arguments, one hit record. idAI2's slot hands that
 * record to its body with a count of 1; only the body takes a count, and only its one direct caller gives more. */
typedef float (*actor_damage_slot_fn)(void *, void *, void *, void *, float, const float *, void *);

/* Detours idAI2's Damage body, which takes the hit records and their count. A redirect goes through the new
 * victim's slot, so it carries the first record. */
static float ai_damage_detour(void *ai, void *inflictor, void *attacker, void *parms, float scale,
                              const float *direction, void *traces, int num_traces)
{
    typedef float (*ai_damage_fn)(void *, void *, void *, void *, float, const float *, void *, int);
    ai_damage_fn apply = (ai_damage_fn)g_ch[CH_AI_DAMAGE].tramp;
    void *redirect = NULL;
    uint8_t resolved_trace[0x80];
    float dealt;
    /* Convex idProjectile sweeps stop against CONTENTS_AI (trace.c.type != 4), which prevents idAI2::Damage_Calculate
     * from resolving skeletal hitTestGroup spheres (headshots, weakpoints, locational gore). Upgrade direct
     * projectile hits via a point CONTENTS_SHOTCLIP query along the impact centerline before dispatching damage. */
    if (num_traces == 1 && traces && direction && inflictor && inflictor != ai) {
        int32_t ctype = 4;
        float pt[3] = {0, 0, 0};
        int have_pt = 0;
        __try {
            const uint8_t *tr = (const uint8_t *)traces;
            ctype = *(const int32_t *)(tr + 0x34u);
            if (ctype != 4) {
                const float *endpos = (const float *)(tr + 0x04u);
                const float *cpoint = (const float *)(tr + SH_COMBAT_TRACE_POINT);
                if (endpos[0] != 0.0f || endpos[1] != 0.0f || endpos[2] != 0.0f) {
                    memcpy(pt, endpos, sizeof pt);
                    have_pt = 1;
                } else if (cpoint[0] != 0.0f || cpoint[1] != 0.0f || cpoint[2] != 0.0f) {
                    memcpy(pt, cpoint, sizeof pt);
                    have_pt = 1;
                }
            }
        } __except (av_only(GetExceptionCode())) {
            have_pt = 0;
        }
        if (have_pt && ctype != 4) {
            const char *icls = sh_script_reflect_class_of(inflictor);
            if (icls && sh_script_reflect_is_a(icls, "idProjectile") &&
                sh_script_combat_resolve_ai_shot_trace(ai, inflictor, pt, 0, direction, parms, resolved_trace)) {
                traces = resolved_trace;
            }
        }
    }
    if (!before_damage_check(ai, inflictor, attacker, parms, &scale, direction, num_traces > 0 ? traces : NULL, &redirect)) return 0.0f;
    if (redirect) {
        void *slot = NULL;
        __try { slot = (*(void ***)redirect)[SH_COMBAT_DAMAGE_VSLOT]; }
        __except (av_only(GetExceptionCode())) { slot = NULL; }
        if (slot) {
            return ((actor_damage_slot_fn)slot)(redirect, inflictor, attacker, parms, scale, direction, traces);
        }
    }
    dealt = apply(ai, inflictor, attacker, parms, scale, direction, traces, num_traces);
    after_damage_notify(ai, inflictor, attacker, parms, scale, direction, num_traces > 0 ? traces : NULL, dealt);
    return dealt;
}

static float damage_player(int which, void *player, void *inflictor, void *attacker, void *parms, float scale,
                                  const float *direction, void *hit)
{
    actor_damage_slot_fn apply = (actor_damage_slot_fn)g_ch[which].tramp;
    sh_script_player_hit current = {player, 0, 0, t_player_hit};
    sh_script_event ev = {0};
    float after, dealt = 0.0f;
    char *decl = NULL;
    void *redirect = NULL;
    int source = -1, victim = -1;
    if (!before_damage_check(player, inflictor, attacker, parms, &scale, direction, hit, &redirect)) return 0.0f;
    if (redirect) {
        void *slot = NULL;
        __try { slot = (*(void ***)redirect)[SH_COMBAT_DAMAGE_VSLOT]; }
        __except (av_only(GetExceptionCode())) { slot = NULL; }
        if (slot) return ((actor_damage_slot_fn)slot)(redirect, inflictor, attacker, parms, scale, direction, hit);
    }
    if (which == CH_DEMON_DAMAGE)
        return apply(player, inflictor, attacker, parms, scale, direction, hit);
    sh_hud_hit_scope hud_hit = {0};
    sh_hud_hit_begin(&hud_hit, player, attacker, inflictor);
    if (g_routing) {
        if (attacker) source = sh_script_hit_recipient(spawn_id_of(attacker), &ev.other);
        ev.self = sh_script_hooks_handle_of(player, &victim);
    }
    if ((source < 0 && victim < 0 && !current.outer) || !player_vitality(player, &current.before)) {
        __try { dealt = apply(player, inflictor, attacker, parms, scale, direction, hit); }
        __finally { sh_hud_hit_end(&hud_hit, player, !AbnormalTermination()); }
        after_damage_notify(player, inflictor, attacker, parms, scale, direction, hit, dealt);
        return dealt;
    }
    if (source >= 0 || victim >= 0) {
        if (!ev.self) ev.self = handle_for(player);
        if (!ev.other) ev.other = handle_for(attacker);
        ev.third = handle_for(inflictor);
        decl = decl_name(read_ptr(parms, SH_COMBAT_PARMS_DECL));
        if (direction) { memcpy(ev.vec, direction, 3 * sizeof(float)); ev.flags |= SH_SCRIPT_EVF_VEC; }
    }
    t_player_hit = &current;
    __try { dealt = apply(player, inflictor, attacker, parms, scale, direction, hit); }
    __finally {
        sh_hud_hit_end(&hud_hit, player, !AbnormalTermination());
        t_player_hit = current.outer;
        if (!AbnormalTermination() && player_vitality(player, &after)) {
            ev.amount = sh_script_player_hit_loss(&current, after);
            if (ev.self && ev.amount > 0) sh_script_hooks_queue_damage(victim, source, &ev, decl);
        }
        free(decl);
    }
    after_damage_notify(player, inflictor, attacker, parms, scale, direction, hit, dealt);
    return dealt;
}

static float player_damage_detour(void *player, void *inflictor, void *attacker, void *parms,
                                  float scale, const float *direction, void *hit)
{
    return damage_player(CH_PLAYER_DAMAGE, player, inflictor, attacker, parms, scale, direction, hit);
}

static float demon_damage_detour(void *player, void *inflictor, void *attacker, void *parms,
                                 float scale, const float *direction, void *hit)
{
    return damage_player(CH_DEMON_DAMAGE, player, inflictor, attacker, parms, scale, direction, hit);
}

static int32_t read_i32(const void *base, size_t off)
{
    int32_t v = 0;
    if (!base) return 0;
    __try { v = *(const int32_t *)((const uint8_t *)base + off); }
    __except (av_only(GetExceptionCode())) { v = 0; }
    return v;
}

/* Both player implementations take five parameters. A transformed player
 * forwards the same kill to its human owner, so report only the outer
 * victim. A respawn can reuse a handle and must permit another death. */
typedef struct forwarded_death { void *parms, *attacker, *inflictor; } forwarded_death;
static __declspec(thread) forwarded_death *t_forwarded_death;

static void player_death(int which, void *player, void *inflictor, void *attacker, void *parms, uint64_t detail)
{
    typedef void (*death_fn)(void *, void *, void *, void *, uint64_t);
    death_fn orig = (death_fn)g_ch[which].tramp;
    sh_script_event ev = {0};
    char *name = NULL;
    forwarded_death frame = { parms, attacker, inflictor }, *outer = t_forwarded_death;
    if (g_routing && sh_script_hook_active(SH_SCRIPT_HOOK_KILL) &&
        !(which == CH_PLAYER_DEATH && outer && outer->parms == parms &&
          outer->attacker == attacker && outer->inflictor == inflictor)) {
        const sh_script_engine *engine = sh_script_api_engine();
        ev.kind = SH_SCRIPT_EV_KILL;
        ev.self = handle_for(player);
        ev.other = handle_for(attacker);
        ev.third = handle_for(inflictor);
        ev.text = name = decl_name(read_ptr(parms, SH_COMBAT_PARMS_DECL));
        ev.extra[0] = read_i32(parms, SH_COMBAT_PARMS_TYPES);
        if (engine && engine->origin && engine->origin(player, ev.vec)) ev.flags |= SH_SCRIPT_EVF_VEC;
    }
    if (which == CH_DEMON_DEATH) t_forwarded_death = &frame;
    __try { orig(player, inflictor, attacker, parms, detail); }
    __finally {
        t_forwarded_death = outer;
        if (!AbnormalTermination() && ev.self) sh_script_hook_post(SH_SCRIPT_HOOK_KILL, &ev);
        free(name);
    }
}

static void player_killed_detour(void *ply, void *inflictor, void *attacker, void *parms, uint64_t detail)
{
    player_death(CH_PLAYER_DEATH, ply, inflictor, attacker, parms, detail);
}

static void demon_killed_detour(void *ply, void *inflictor, void *attacker, void *parms, uint64_t detail)
{
    player_death(CH_DEMON_DEATH, ply, inflictor, attacker, parms, detail);
}

static void killed_detour(void *ai, void *inflictor, void *attacker, void *parms, uint64_t a5, void *a6, void *a7,
                          uint64_t a8)
{
    sh_script_event ev, kev;
    char *name = NULL;
    int mod = -1;
    int want_kill = g_routing && sh_script_hook_active(SH_SCRIPT_HOOK_KILL);
    sh_script_handle self = sh_script_hooks_handle_of(ai, &mod);
    sh_script_handle victim = self;
    memset(&ev, 0, sizeof ev);
    memset(&kev, 0, sizeof kev);
    if ((self && mod >= 0) || want_kill) {
        const sh_script_engine *engine = sh_script_api_engine();
        sh_script_handle att_h, inf_h;
        float pos[3] = { 0, 0, 0 };
        int have_pos = (engine && engine->origin && engine->origin(ai, pos)) ? 1 : 0;
        if (!victim && want_kill) victim = handle_for(ai);
        att_h = handle_for(attacker);
        inf_h = handle_for(inflictor);
        name = decl_name(read_ptr(parms, SH_COMBAT_PARMS_DECL));
        if (self && mod >= 0) {
            ev.kind = SH_SCRIPT_EV_DEATH;
            ev.self = self;
            ev.other = att_h;
            ev.third = inf_h;
            ev.text = relative_name(mod, name);
            if (have_pos) {
                memcpy(ev.vec + 3, pos, 3 * sizeof(float));
                ev.flags |= SH_SCRIPT_EVF_DEATH_ORIGIN;
            }
        }
        if (want_kill && victim) {
            kev.kind = SH_SCRIPT_EV_KILL;
            kev.self = victim;
            kev.other = att_h;
            kev.third = inf_h;
            kev.text = name;
            kev.extra[0] = read_i32(parms, SH_COMBAT_PARMS_TYPES);
            if (have_pos) {
                memcpy(kev.vec, pos, 3 * sizeof(float));
                kev.flags |= SH_SCRIPT_EVF_VEC;
            }
        }
    }
    ((killed_fn)g_ch[CH_KILLED].tramp)(ai, inflictor, attacker, parms, a5, a6, a7, a8);
    if (victim && sh_script_combat_first_death(victim)) {
        if (self && mod >= 0) sh_script_queue_push(mod, &ev);
        if (want_kill && kev.self) sh_script_hook_post(SH_SCRIPT_HOOK_KILL, &kev);
    }
    free(name);
}

static void set_pain_detour(void *ai, int reaction, int ms)
{
    sh_script_event ev;
    const char *name;
    char *decl = NULL;
    int mod = -1;
    sh_script_handle self;
    ((set_pain_fn)g_ch[CH_SET_PAIN].tramp)(ai, reaction, ms);
    name = sh_script_combat_pain_name(reaction);
    if (!name || reaction == SH_COMBAT_PAIN_NONE) return;
    self = sh_script_hooks_handle_of(ai, &mod);
    if (!self || mod < 0) return;
    memset(&ev, 0, sizeof ev);
    ev.kind = SH_SCRIPT_EV_PAIN;
    ev.self = self;
    ev.text = name;
    sh_script_combat_last_hit(self, &decl, &ev.other);
    ev.text2 = decl;
    sh_script_queue_push(mod, &ev);
    free(decl);
}

static void anim_notify_detour(void *entity, const char *message)
{
    int mod = -1;
    sh_script_handle self;
    char *text;
    ((anim_notify_fn)g_ch[CH_ANIM_NOTIFY].tramp)(entity, message);
    self = sh_script_hooks_handle_of(entity, &mod);
    if (!self || mod < 0 || !message) return;
    text = engine_dup(message);   /* the row's whole text */
    if (text && text[0]) {
        if (g_ai_self_event && !strcmp(text, "snapmap+:ragdoll_on_damage") &&
            sh_script_api_kind(entity) == SH_SCRIPT_KIND_AI)
            sh_script_combat_ragdoll_armed(self, 1);
        else if (!strcmp(text, "snapmap+:cancel_ragdoll_on_damage"))
            sh_script_combat_ragdoll_armed(self, 0);
        else
            sh_script_queue_post(mod, SH_SCRIPT_EV_ANIM, self, 0, 0, 0.0f, text, NULL);
    }
    free(text);
}

/* The player and the projectile's entityDef can both be stock. Only the actual projectile decl
 * identifies the mod allowed to steer this shot. Never claim the player or route via an ancestor. */
static void player_projectile(void *player, void *projectile, const char *decl)
{
    int slot, claimed;
    uint32_t id;
    sh_script_handle self, shot;
    if (sh_script_realm() != SH_API_REALM_SERVER) return;
    slot = sh_script_hooks_owner_of(&decl, 1);
    if (!sh_script_hook_subscribed(SH_SCRIPT_HOOK_WEAPON_PROJECTILE, slot)) return;
    id = spawn_id_of(projectile);
    if (id == SH_SCRIPT_SPAWN_ID_NONE || id == SH_SCRIPT_SPAWN_ID_WORLD) return;
    if (sh_script_handles_find(id, &claimed) && claimed >= 0 && claimed != slot) return;
    if (sh_script_combat_launched(id, NULL, NULL)) return;
    self = handle_for(player);
    if (!self) return;
    shot = sh_script_combat_launch(id, self, slot);
    if (shot) sh_script_weapon_projectile(slot, self, shot, relative_name(slot, decl));
}

static void launch_detour(void *projectile, void *owner, const float *origin, const float *axis, void *a5,
                          uint64_t a6, uint64_t a7, uint64_t a8)
{
    sh_script_event ev;
    char *name;
    int mod = -1;
    uint32_t id;
    sh_script_handle self;
    float from[3], heading[9];
    self = owner ? sh_script_hooks_handle_of(owner, &mod) : 0;
    int source = self ? sh_script_combat_launch_from(self, owner, projectile, &mod, from, heading) : SH_LAUNCH_NATIVE;
    if (source == SH_LAUNCH_OVERRIDE) {
        origin = from;
        axis = heading;
#ifdef SH_DIAG
        if (sh_diag_note_listening) {
            char text[1024];
            char *actor = engine_dup((const char *)read_ptr(owner, SH_COMBAT_ENT_NAME));
            char *shot = engine_dup((const char *)read_ptr(projectile, SH_COMBAT_ENT_NAME));
            int len = _snprintf_s(text, sizeof text, _TRUNCATE,
                "nativeLaunch\t%s\t%s\t%.7g,%.7g,%.7g\t%.7g,%.7g,%.7g;%.7g,%.7g,%.7g;%.7g,%.7g,%.7g",
                actor ? actor : "", shot ? shot : "", origin[0], origin[1], origin[2],
                axis[0], axis[1], axis[2], axis[3], axis[4], axis[5], axis[6], axis[7], axis[8]);
            if (len > 0) sh_diag_note(sh_script_hooks_mod_salt(mod), text, (size_t)len);
            free(shot);
            free(actor);
        }
#endif
    }
    ((launch_fn)g_ch[CH_LAUNCH].tramp)(projectile, owner, origin, axis, a5, a6, a7, a8);
    /* A scripted player launch is its caller's shot, including a native
     * decl. Do not route it as a second shot from the equipped weapon. */
    if (source != SH_LAUNCH_NATIVE && sh_script_api_kind(owner) == SH_SCRIPT_KIND_PLAYER) {
        sh_script_combat_launch(spawn_id_of(projectile), self, mod);
        return;
    }
    if (g_routing && owner && projectile && sh_script_hook_active(SH_SCRIPT_HOOK_WEAPON_PROJECTILE) &&
        sh_script_api_kind(owner) == SH_SCRIPT_KIND_PLAYER) {
        name = decl_name(read_ptr(projectile, SH_COMBAT_PROJ_DECL));
        if (name) {
            for (char *c = name; *c; ++c) if (*c == '\\') *c = '/';
            player_projectile(owner, projectile, name);
            free(name);
        }
        return;
    }
    if (!self || mod < 0) return;
    id = spawn_id_of(projectile);
    if (id == SH_SCRIPT_SPAWN_ID_NONE) return;
    memset(&ev, 0, sizeof ev);
    ev.kind = SH_SCRIPT_EV_PROJECTILE;
    ev.self = self;
    ev.other = sh_script_combat_launch(id, self, mod);   /* its handle and launch record, released together */
    name = decl_name(read_ptr(projectile, SH_COMBAT_PROJ_DECL));
    ev.text = relative_name(mod, name);
    __try {
        if (origin && axis) {
            memcpy(ev.vec, origin, 3 * sizeof(float));
            memcpy(ev.vec + 3, axis, 3 * sizeof(float));   /* the axis' first row: the launch direction */
            ev.flags |= SH_SCRIPT_EVF_VEC;
        }
    } __except (av_only(GetExceptionCode())) { ev.flags = 0; }
    if (ev.other) sh_script_queue_push(mod, &ev);
    free(name);
}

static int proj_collide_detour(void *projectile, int body_id_flags, const uint8_t *collision, const float *velocity)
{
    int ret;
    int want = g_routing && projectile && sh_script_hook_active(SH_SCRIPT_HOOK_PROJECTILE_IMPACT);
    sh_proj_collision_info col;
    sh_script_handle proj_h = 0, owner_h = 0, victim_h = 0;
    char *decl = NULL;
    char def_buf[256] = "";
    const char *decl_str = NULL;
    memset(&col, 0, sizeof col);
    if (want) {
        int col_ok = 1;
        if (collision) {
            __try {
                (void)sh_script_combat_parse_collision(collision, &col);
            } __except (av_only(GetExceptionCode())) {
                memset(&col, 0, sizeof col);
                col_ok = 0;
            }
        }
        if (col_ok && col.skip_noimpact) {
            want = 0;
        } else {
            const sh_script_engine *engine = sh_script_api_engine();
            void *owner_ptr = read_ptr(projectile, SH_COMBAT_PROJ_OWNER);
            proj_h = handle_for(projectile);
            owner_h = handle_for(owner_ptr);
            if (col.has_trace && col.victim_spawn_id &&
                col.victim_spawn_id != SH_SCRIPT_SPAWN_ID_NONE &&
                col.victim_spawn_id != SH_SCRIPT_SPAWN_ID_WORLD &&
                engine && engine->resolve) {
                void *victim_ptr = engine->resolve(col.victim_spawn_id);
                victim_h = handle_for(victim_ptr);
            }
            decl = decl_name(read_ptr(projectile, SH_COMBAT_PROJ_DECL));
            if (decl && decl[0]) {
                decl_str = decl;
            } else if (engine && engine->def_name && engine->def_name(projectile, def_buf, sizeof def_buf) && def_buf[0]) {
                decl_str = def_buf;
            }
        }
    }
    proj_collide_fn orig = (proj_collide_fn)sh_site_patch_original(&g_proj_collide_site, projectile);
    ret = orig ? orig(projectile, body_id_flags, collision, velocity) : 1;
    if (want && proj_h) {
        (void)sh_script_combat_post_proj_impact(proj_h, decl_str, owner_h, victim_h, &col);
    }
    free(decl);
    return ret;
}

static const char *proj_collide_place(int kind)
{
    const void *const *vt;
    (void)kind;
    if (g_proj_collide_site.placed) return NULL;
    if (!g_proj_module || !sh_rtti_build(g_proj_module, (uintptr_t)g_proj_module))
        return "the game's RTTI could not be read";
    vt = sh_rtti_vtable("idProjectile");
    if (!vt || !g_proj_collide_base || vt[113] != g_proj_collide_base)
        return "the projectile collision slot did not match this executable";
    if (!sh_site_patch_vslot(&g_proj_collide_site, "idProjectile", 113, 1, NULL, (void *)proj_collide_detour))
        return g_proj_collide_site.why;
    return NULL;
}

static void proj_collide_idle(void)
{
    if (g_proj_collide_site.placed && !sh_script_hook_active(SH_SCRIPT_HOOK_PROJECTILE_IMPACT))
        sh_site_patch_restore(&g_proj_collide_site);
}

/* Record a resolved target and its window bytes (install, main thread). */
static void combat_hook_set(int which, const char *what, uintptr_t addr, void *detour, size_t stolen)
{
    combat_hook *c = &g_ch[which];
    c->what = what;
    c->target = (void *)addr;
    c->detour = detour;
    c->stolen = stolen;
    c->rip_load = 0;
    if (addr) memcpy(c->bytes, (const void *)addr, stolen);
}

static void combat_hook_set_rip_load(int which, const char *what, uintptr_t addr, void *detour,
                                     size_t stolen, size_t rip_load)
{
    combat_hook_set(which, what, addr, detour, stolen);
    g_ch[which].rip_load = rip_load;
}

/* Commit every resolved combat hook (Play gate, main thread). A hook that cannot be committed leaves its event
 * unreported and logs one line. */
static void commit_combat_hooks(void)
{
    int i, failed = 0;
    char missing[160];
    size_t used = 0;
    if (g_ch_committed) return;
    g_ch_committed = 1;
    if (!player_vitals_layout()) g_ch[CH_PLAYER_DAMAGE].target = NULL;
    missing[0] = 0;
    for (i = 0; i < CH_COUNT; i++) {
        combat_hook *c = &g_ch[i];
        int same = 0;
        void *tramp;
        if (!c->target) { failed = 1; goto note; }
        __try { same = !memcmp(c->target, c->bytes, c->stolen); } __except (EXCEPTION_EXECUTE_HANDLER) { same = 0; }
        if (!same) { failed = 1; goto note; }
        tramp = c->rip_load
            ? hook_prepare_rip_load(c->target, c->detour, c->stolen, c->rip_load)
            : hook_prepare(c->target, c->detour, c->stolen);
        if (!tramp) { failed = 1; goto note; }
        c->tramp = tramp;
        if (hook_commit(tramp) != B2_PATCH_OK) {
            if (hook_unpatch(tramp)) c->tramp = NULL;
            failed = 1;
            goto note;
        }
        if (i == CH_AF_START) sh_script_api_body_set_gravity(af_gravity);
        continue;
note:
        {
            int w = _snprintf_s(missing + used, sizeof missing - used, _TRUNCATE, "%s%s", used ? ", " : "", c->what);
            if (w > 0) used += (size_t)w;
        }
    }
    if (failed) {
        char why[220];
        hooks_log("Mod scripts: these game events cannot reach scripts in this session: %s. Other script calls work.",
                  missing);
        _snprintf_s(why, sizeof why, _TRUNCATE, "the hooks for %s could not be installed", missing);
        sh_feature_off(SH_FEATURE_SCRIPT_EVENTS, why);
    }
    else
        hooks_log("SCRIPTS: damage, death, pain, animation and projectile hooks installed");
}

/* Install: resolve the combat hooks' targets (commits nothing). */
static void resolve_combat_hooks(const sig_result *r, const uint8_t *module_base)
{
    sig_result s;
    if (sh_sig_resolve_id(module_base, SH_SIG_ScriptAiRagdollEvent, &s) == SIG_OK) {
        const uint8_t *site = (const uint8_t *)s.addr;
        int32_t def_offset, call_offset;
        memcpy(&def_offset, site + 3, sizeof def_offset);
        memcpy(&call_offset, site + 11, sizeof call_offset);
        g_start_ragdoll = (void *)(site + 7 + def_offset);
        /* This actor event route uses the game's locked AI queue when processing worker jobs. */
        g_ai_self_event = (void (*)(void *, void *, void *))(site + 15 + call_offset);
    } else {
        hooks_log("Mod scripts: the actor's next-damage ragdoll event is unavailable on this build");
    }
    combat_hook_set(CH_AF_START,"ragdoll gravity",
                    sh_sig_resolve_id(module_base, SH_SIG_ScriptAfStart, &s) == SIG_OK ? s.addr : 0,
                    (void *)af_start_detour, SH_SIG_STEAL_ScriptAfStart);
    if (g_damage_tls == TLS_OUT_OF_INDEXES) g_damage_tls = TlsAlloc();
    combat_hook_set(CH_ON_DAMAGE, "damage", (uintptr_t)own(r, SH_SCRIPT_SIG_ON_DAMAGE), (void *)on_damage_detour,
                    SH_SCRIPT_ON_DAMAGE_STOLEN);
    combat_hook_set(CH_KILLED, "death", (uintptr_t)own(r, SH_SCRIPT_SIG_KILLED), (void *)killed_detour,
                    SH_SCRIPT_KILLED_STOLEN);
    s.addr = 0;
    combat_hook_set(CH_ANIM_NOTIFY, "animation notify",
                    sh_sig_resolve_id(module_base, SH_SIG_ScriptOnAnimNotify, &s) == SIG_OK ? s.addr : 0,
                    (void *)anim_notify_detour, SH_SCRIPT_ON_ANIM_STOLEN);
    s.addr = 0;
    combat_hook_set(CH_DAMAGE_APPLY, "damage details",
                    sh_sig_resolve_id(module_base, SH_SIG_CombatDamageApply, &s) == SIG_OK ? s.addr : 0,
                    (void *)damage_apply_detour, SH_COMBAT_DAMAGE_APPLY_STOLEN);
    s.addr = 0;
    combat_hook_set(CH_PLAYER_DAMAGE, "player damage",
                    sh_sig_resolve_id(module_base, SH_SIG_CombatPlayerDamage, &s) == SIG_OK ? s.addr : 0,
                    (void *)player_damage_detour, SH_COMBAT_PLAYER_DAMAGE_STOLEN);
    s.addr = 0;
    combat_hook_set(CH_DEMON_DAMAGE, "demon player damage",
                    sh_sig_resolve_id(module_base, SH_SIG_DemonPlayerDamage, &s) == SIG_OK ? s.addr : 0,
                    (void *)demon_damage_detour, SH_SIG_STEAL_DemonPlayerDamage);
    s.addr = 0;
    combat_hook_set(CH_PLAYER_DEATH, "player death",
                    sh_sig_resolve_id(module_base, SH_SIG_PlayerKilled, &s) == SIG_OK ? s.addr : 0,
                    (void *)player_killed_detour, SH_SIG_STEAL_PlayerKilled);
    s.addr = 0;
    combat_hook_set(CH_DEMON_DEATH, "demon player death",
                    sh_sig_resolve_id(module_base, SH_SIG_DemonPlayerKilled, &s) == SIG_OK ? s.addr : 0,
                    (void *)demon_killed_detour, SH_SIG_STEAL_DemonPlayerKilled);
    s.addr = 0;
    combat_hook_set(CH_LANDING, "player landing",
                    sh_sig_resolve_id(module_base, SH_SIG_PlayerLanding, &s) == SIG_OK ? s.addr : 0,
                    (void *)landing_detour, SH_SIG_STEAL_PlayerLanding);
    s.addr = 0;
    combat_hook_set(CH_AI_DAMAGE, "AI pre-damage",
                    sh_sig_resolve_id(module_base, SH_SIG_CombatAiDamageBody, &s) == SIG_OK ? s.addr : 0,
                    (void *)ai_damage_detour, SH_COMBAT_AI_DAMAGE_STOLEN);
    s.addr = 0;
    combat_hook_set(CH_SET_PAIN, "pain",
                    sh_sig_resolve_id(module_base, SH_SIG_CombatSetPain, &s) == SIG_OK ? s.addr : 0,
                    (void *)set_pain_detour, SH_COMBAT_SET_PAIN_STOLEN);
    s.addr = 0;
    combat_hook_set(CH_LAUNCH, "projectile launch",
                    sh_sig_resolve_id(module_base, SH_SIG_CombatProjLaunch, &s) == SIG_OK ? s.addr : 0,
                    (void *)launch_detour, SH_COMBAT_LAUNCH_STOLEN);
    s.addr = 0;
    g_proj_module = module_base;
    g_proj_collide_base = sh_sig_resolve_id(module_base, SH_SIG_CombatProjCollide, &s) == SIG_OK ? (void *)s.addr : NULL;
    if (!g_proj_collide_base) {
        sh_feature_off(SH_FEATURE_SCRIPT_EVENTS,
                       "the game functions for projectile impact were not found in this executable");
    }
    /* The boot check: a target missing by signature on this executable becomes a feature-registry row. */
    {
        char missing[160], why[220];
        size_t used = 0;
        int i;
        missing[0] = 0;
        for (i = 0; i < CH_COUNT; i++) {
            int w;
            if (g_ch[i].target) continue;
            w = _snprintf_s(missing + used, sizeof missing - used, _TRUNCATE, "%s%s", used ? ", " : "", g_ch[i].what);
            if (w > 0) used += (size_t)w;
        }
        if (used) {
            _snprintf_s(why, sizeof why, _TRUNCATE, "the game functions for %s were not found in this executable",
                        missing);
            sh_feature_off(SH_FEATURE_SCRIPT_EVENTS, why);
        }
    }
}


int sh_script_hooks_install(const sig_result *results, size_t count, const uint8_t *module_base)
{
    static const sh_sig_id k_sig[] = {
    SH_SIG_ScriptTick, SH_SIG_ScriptSpawnIdLookup, SH_SIG_ScriptIsClient,
    SH_SIG_ScriptOnDamage, SH_SIG_ScriptKilled, SH_SIG_ScriptRelayDoAction
    };
    typedef char k_sig_matches_enum[sizeof k_sig / sizeof k_sig[0] == SH_SCRIPT_SIG_COUNT ? 1 : -1];
    sig_result r[SH_SCRIPT_SIG_COUNT];
    int i;
    if (g_resolved) return 1;
    if (!module_base) return 0;
    for (i = 0; i < SH_SCRIPT_SIG_COUNT; i++) {
        if (sh_sig_resolve_id(module_base, k_sig[i], &r[i]) != SIG_OK && i <= SH_SCRIPT_SIG_IS_CLIENT) {
            char why[160];
            _snprintf_s(why, sizeof why, _TRUNCATE, "the game function they need (%s) was not found in this "
                        "executable", sh_sig_name(k_sig[i]));
            sh_feature_off(SH_FEATURE_MOD_SCRIPTS, why);
            return 0;
        }
    }
    g_tick_target = own(r, SH_SCRIPT_SIG_TICK);
    g_lookup = own(r, SH_SCRIPT_SIG_SPAWN_ID_LOOKUP);
    g_is_client = (is_client_fn)own(r, SH_SCRIPT_SIG_IS_CLIENT);
    g_main_tid = (const uint32_t *)glb_resolve(module_base, "main_thread_id", NULL);
    g_load_screen = (const uint8_t *)glb_resolve(module_base, "load_screen", NULL);
    g_editor = (const uint8_t *)glb_resolve(module_base, "editor_singleton", NULL);
    if (!g_main_tid || !g_load_screen || !g_editor) {
        sh_feature_off(SH_FEATURE_MOD_SCRIPTS, !g_main_tid ? "the game's main thread was not found in this executable"
                       : !g_load_screen ? "the game's loading screen was not found in this executable"
                       : "the editor was not found in this executable");
        return 0;
    }
    if (!prologue_ok()) {
        sh_feature_off(SH_FEATURE_MOD_SCRIPTS, "the game's frame function is not the expected one (another tool "
                       "may have changed it)");
        return 0;
    }
    sh_script_handles_set_resolver(resolve_spawn_id);
    (void)sh_script_api_install(results, count, module_base);   /* logs its own line when it cannot */
    (void)sh_script_combat_install(results, count, module_base);   /* a missing part is its own registry row */
    (void)sh_script_api_reflect_install();
    (void)sh_script_api_body_install(module_base);   /* logs its own line when it cannot */
    (void)sh_script_api_game_install(results, count, module_base);
    (void)sh_script_bind_install(module_base);
    (void)sh_script_player_install(module_base);
    sh_player_hud_install();
    if (!sh_skin_install(module_base)) hooks_log("Player Skin: model hooks unavailable.");
    (void)sh_script_camera_install(module_base);
    (void)sh_script_weapon_install(module_base);
    (void)sh_script_hud_install(module_base);
    (void)sh_script_audio_install(module_base);
    (void)sh_script_snapmap_install(module_base);
    (void)sh_script_event_bus_install(module_base);
    (void)sh_script_net_install(module_base);
    resolve_combat_hooks(r, module_base);
    /* The generated hook sites (script_api_sites.gen.c): each hook on a patched site asks for its placement at its
     * first registration. */
    sh_hook_sites_bind(module_base, sh_sig_results(), SH_SIG_COUNT);
    sh_api_sites_register();
    sh_script_set_hook_place(SH_SCRIPT_HOOK_PROJECTILE_IMPACT, proj_collide_place);
    sh_script_set_hook_idle(SH_SCRIPT_HOOK_PROJECTILE_IMPACT, proj_collide_idle);
    /* Spawns during Play reach scripts through the companions' CallSpawn
     * detour, resolved and checked at their install (before this one). */
    if (!sh_companions_spawn_ready())
        sh_feature_off(SH_FEATURE_SCRIPT_SPAWNS, "the game's spawn function is not the expected one in this executable, "
                       "so only entities placed in the map reach scripts");
    sh_script_source_install(sh_modscope_scripted_maps_allowed);
    sh_script_set_enemy_ops(sh_modserve_enemy_behavior, scan_placed_entities);
    sh_companions_set_spawn_subscriber(sh_script_hooks_after_spawn, sh_script_hooks_spawn_wanted);
    (void)sh_load_screen_stop_add_map_end(sh_script_hooks_map_cancel);
    g_resolved = 1;
    backend_log("SCRIPTS: engine side resolved; the frame hook is installed at the first map with scripts");
    return 1;
}

#endif /* SH_SCRIPT_PURE */

int sh_script_hooks_request_realm(int client)
{
    if (!sh_script_hooks_open()) return 0;
#ifndef SH_SCRIPT_PURE
    if (g_in_tick || on_main() != 1 || loading() != 0 || editor_inactive() != 1) return 0;
#endif
    g_request_client = client != 0;
    return 1;
}
