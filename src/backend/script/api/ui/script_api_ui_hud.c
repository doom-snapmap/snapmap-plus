/* script_api_ui_hud.c -- Renderer-agnostic 2D HUD overlay API (on.hud_paint),
 * rotated quads (DrawStretchPic 4-corner), 2D vector geometry (AllocTris),
 * idFont proportional/monospace text metrics & drawing (GetGlyphInfo),
 * world-to-screen projection, granular stock HUD widget hide masks
 * (idPlayerHud::InternalUpdate / RestoreState), Play-mode interactive cursor
 * (idPlayer::IsInGameMenuActive / ShouldShowCursor + idCursor), and 3D
 * Play-mode drawing (draw3d.*).
 * Double-buffered command queue filled on the game thread and drained inside
 * idDebugHUDLocal::Render on Vulkan and OpenGL identically.
 * Pure half builds standalone under SH_SCRIPT_PURE. */
#include <windows.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "script_api_hud.h"
#include "script_ui.h"
#include "../../script_internal.h"
#include "../render/render_colour.h"

#ifndef SH_SCRIPT_PURE
#include "script_hud_live.h"
#include "../../../backend_log.h"
#include "../../../engine_globals.h"
#include "../../../entity.h"
#include "../../../hook.h"
#include "../../script_hooks.h"
#include "../../../nav_preview.h"
#include "../../../safe_read.h"
#include "../../../../fault_shield/recovery.h"
#endif

typedef char sh_hud_check_vert_size[sizeof(sh_hud_draw_vert) == 48 ? 1 : -1];
typedef char sh_hud_check_glyph_size[sizeof(sh_hud_glyph_info) == 10 ? 1 : -1];

#define SH_DRAW3D_MAX  2048
#define SH_HUD_PI      3.14159265358979323846
#define SH_HUD_PI_F    3.14159265358979323846f
#define SH_HUD_DEG2RAD (SH_HUD_PI_F / 180.0f)

typedef struct sh_draw3d_line {
    float a[3];
    float b[3];
    float rgba[4];
    int   depth_test;
} sh_draw3d_line;

static sh_hud_op      g_stage[SH_HUD_OP_MAX];
static int            g_nstage;
static int            g_painting;
static void *g_font_list;
static sh_hud_load_font_fn g_load_font;
typedef void (*player_hud_restore_fn)(void *hud);
static player_hud_restore_fn g_fn_hud_restore_state;
static sh_hud_op      g_front[SH_HUD_OP_MAX];
static int            g_nfront;
static sh_draw3d_line g_d3d_stage[SH_DRAW3D_MAX];
static int            g_nd3d_stage;
static sh_draw3d_line g_d3d_front[SH_DRAW3D_MAX];
static int            g_nd3d_front;
static SRWLOCK        g_hud_lock = SRWLOCK_INIT;
static float          g_screen_w = 1920.0f;
static float          g_screen_h = 1080.0f;
static float          g_render_w = 1920.0f;
static float          g_render_h = 1080.0f;
static int            g_hud_registered;
static sh_hud_keys    previous_keys = { { "default", "default", "default" } };
#ifdef SH_SCRIPT_PURE
static sh_custom_font *test_font;
static const sh_player_hud_config test_defaults = { { { "default", "default", "default" } }, "", 0 };
static const sh_player_hud_config *test_config = &test_defaults;
void sh_script_hud_register_test_custom_font(sh_custom_font *font) { test_font = font; }
void sh_script_hud_test_config(const sh_player_hud_config *cfg) { test_config = cfg ? cfg : &test_defaults; }
static const sh_player_hud_config *local_config(void) { return test_config; }
#else
static const sh_player_hud_config *local_config(void) { return sh_player_hud_local(); }
#endif
static volatile LONG64 g_last_hud_tick_ms;

/* Stock HUD widget override masks (applied at end of idPlayerHud::InternalUpdate).
 * Tracked per script/mod owner so concurrent mods cannot unhide each other's widgets. */
typedef struct sh_hud_mask_owner {
    int      in_use;
    char     salt[SH_SCRIPT_SALT_CAP];
    uint32_t hide;
    uint32_t show;
    uint32_t sp_hide;
    uint32_t sp_show;
} sh_hud_mask_owner;

static sh_hud_mask_owner *g_stock_owners;
static size_t g_stock_capacity;
static uint32_t       g_stock_hide_mask;
static uint32_t       g_stock_show_mask;
static uint32_t       g_stock_special_hide;
static uint32_t       g_stock_special_show;
static volatile LONG  g_stock_restore_pending;

typedef struct sh_hud_native_weapon {
    int  active;
    char owner[SH_SCRIPT_SALT_CAP];
    char title[128];
    char primary_text[64];
    char icon[SH_HUD_KEY_CAP];
    int  bar_pct;
    int  uses_ammo;
    int  low;
    int  empty;
    int  infinite;
} sh_hud_native_weapon;

typedef struct sh_hud_native_demon {
    int   active;
    char  owner[SH_SCRIPT_SALT_CAP];
    char  title[128];
    char  primary_text[64];
    char  icon[SH_HUD_KEY_CAP];
    float health;
    float health_frac;
    float armor_frac;
    int   has_timer;
    float timer_remaining;
    float timer_duration;
    int   has_meter;
    float meter_frac;
    int   show_visor;
    int   bar_pct;
    int   low;
    int   empty;
} sh_hud_native_demon;

typedef struct sh_hud_native_equipment {
    int   active;
    char  owner[SH_SCRIPT_SALT_CAP];
    char  label[128];
    char  icon[SH_HUD_KEY_CAP];
    float progress;
    int   charges;
    int   max_charges;
    int   ready;
} sh_hud_native_equipment;

typedef struct sh_hud_native_prompt {
    int   active;
    char  owner[SH_SCRIPT_SALT_CAP];
    char  text[256];
    char  bind_text[32];
    int   has_progress;
    float progress;
} sh_hud_native_prompt;

static sh_hud_native_weapon    g_native_weapon;
static sh_hud_native_demon     g_native_demon;
static sh_hud_native_equipment g_native_equipment;
static sh_hud_native_prompt    g_native_prompt;
#ifdef SH_SCRIPT_PURE
static int g_test_native_visor_ready;
static int g_test_transmission_count;
static int g_test_transmission_face;
static float g_test_transmission_duration;
static char g_test_transmission_speaker[128];
static char g_test_transmission_text[256];
void sh_script_hud_test_native_visor(int ready) { g_test_native_visor_ready = ready; }
int sh_script_hud_test_native_demon_state(float *out_health, float *out_health_frac, float *out_timer_rem,
                                          int *out_show_visor, char *out_title, size_t title_cap)
{
    int active;
    AcquireSRWLockShared(&g_hud_lock);
    active = g_native_demon.active;
    if (out_health) *out_health = g_native_demon.health;
    if (out_health_frac) *out_health_frac = g_native_demon.health_frac;
    if (out_timer_rem) *out_timer_rem = g_native_demon.has_timer ? g_native_demon.timer_remaining : -1.0f;
    if (out_show_visor) *out_show_visor = g_native_demon.show_visor;
    if (out_title && title_cap > 0) strncpy_s(out_title, title_cap, g_native_demon.title, _TRUNCATE);
    ReleaseSRWLockShared(&g_hud_lock);
    return active;
}
int sh_script_hud_test_native_equipment_state(float *out_progress, int *out_ready, char *out_icon, size_t icon_cap)
{
    int active;
    AcquireSRWLockShared(&g_hud_lock);
    active = g_native_equipment.active;
    if (out_progress) *out_progress = g_native_equipment.progress;
    if (out_ready) *out_ready = g_native_equipment.ready;
    if (out_icon && icon_cap > 0) strncpy_s(out_icon, icon_cap, g_native_equipment.icon, _TRUNCATE);
    ReleaseSRWLockShared(&g_hud_lock);
    return active;
}
int sh_script_hud_test_native_prompt_state(char *out_text, size_t text_cap, char *out_bind, size_t bind_cap,
                                           float *out_progress)
{
    int active;
    AcquireSRWLockShared(&g_hud_lock);
    active = g_native_prompt.active;
    if (out_text && text_cap > 0) strncpy_s(out_text, text_cap, g_native_prompt.text, _TRUNCATE);
    if (out_bind && bind_cap > 0) strncpy_s(out_bind, bind_cap, g_native_prompt.bind_text, _TRUNCATE);
    if (out_progress) *out_progress = g_native_prompt.has_progress ? g_native_prompt.progress : -1.0f;
    ReleaseSRWLockShared(&g_hud_lock);
    return active;
}
int sh_script_hud_test_native_transmission_state(char *out_speaker, size_t speaker_cap, char *out_text,
                                                 size_t text_cap, int *out_face, float *out_duration)
{
    int count;
    AcquireSRWLockShared(&g_hud_lock);
    count = g_test_transmission_count;
    if (out_speaker && speaker_cap > 0) strncpy_s(out_speaker, speaker_cap, g_test_transmission_speaker, _TRUNCATE);
    if (out_text && text_cap > 0) strncpy_s(out_text, text_cap, g_test_transmission_text, _TRUNCATE);
    if (out_face) *out_face = g_test_transmission_face;
    if (out_duration) *out_duration = g_test_transmission_duration;
    ReleaseSRWLockShared(&g_hud_lock);
    return count;
}
#else
static uint8_t g_coop_forced_mask;
static uint8_t g_coop_left_forced_mask;
static uint8_t g_bottom_left_forced_mask;
static int     g_native_was_active;
static int     g_native_quick_was_active;
static int     g_swf_visor_ready;
static int     g_swf_quick_ready;
static int     g_swf_demon_ready;
static int     g_swf_coop_ready;
#endif

/* Only the game thread touches the applied override. Keep the original
 * values for both forced-on and forced-off bits, scoped to one spawn. */
static struct {
    uint32_t spawn, elements, special, mask, special_mask;
    int32_t hud_state;
} g_applied;

/* RestoreState dereferences gameLocal->currGameSpawnInfo even when the
 * embedded player HUD still resolves. Error(6) can clear the world first. */
#ifdef SH_SCRIPT_PURE
static int test_error, test_load = 3, test_recovery, test_world = 1, test_session = 1;
void sh_script_hud_test_world(int error, int load, int recovery, int world, int session)
{
    test_error = error;
    test_load = load;
    test_recovery = recovery;
    test_world = world;
    test_session = session;
}
#else
static const volatile uint8_t *hud_error;
static uint8_t *volatile *hud_game;
#endif

static int playable(int error, int game_state, int redirect)
{
    return !error && game_state == 3 && redirect != 1;
}

static int hud_world_live(void)
{
#ifdef SH_SCRIPT_PURE
    return playable(test_error, test_load, test_recovery) && test_world && test_session;
#else
    /* SnapMap Play enters via idSnapMapManager without running LoadNamedResourceBlock,
     * leaving idLib load_state at 2 for the entire Play session while Editor sits at 3.
     * Check SnapMap Play session + idGameLocal::gamestate (+0x29A1CC == 3, GAMESTATE_ACTIVE)
     * + idGameLocal::HasSpawnInfo (+0x45338 -> +0x18 != 0, matching RestoreState). */
    uint8_t *game;
    void *spawn_info = NULL;
    int game_state = 0, spawn_mode = 0;
    /* A published or My Maps launch never deactivates the editor for
     * Save and Play. Use the same Play signal as the script frame. */
    if (!hud_error || sh_script_hooks_in_play() != 1) return 0;
    game = (hud_game && *hud_game) ? *hud_game : (uint8_t *)sh_entity_gamemgr();
    if (!game || !sh_read_i32(game + 0x29A1CCu, &game_state)) return 0;
    if (!playable(*hud_error, game_state, recovery_redirected_this_frame())) return 0;
    return sh_read_ptr(game + 0x45338u, &spawn_info) && spawn_info != NULL &&
           sh_read_i32((const uint8_t *)spawn_info + 0x18u, &spawn_mode) && spawn_mode != 0;
#endif
}

static void *local_hud(uint32_t *spawn)
{
    if (!hud_world_live()) return NULL;
    const sh_script_engine *e = sh_script_api_engine();
    void *player = sh_script_api_local_player();
    if (!player || !e || !e->spawn_id) return NULL;
    *spawn = e->spawn_id(player);
    return *spawn == SH_SCRIPT_SPAWN_ID_NONE ? NULL : (uint8_t *)player + SH_HUD_PLAYER_HUD_OFF;
}

#ifndef SH_SCRIPT_PURE
static int hud_suppressed_by_menu_or_pause(void);
static void *local_rendered_hud(uint32_t *out_spawn, void **out_mgr, int *out_is_demon);
static volatile LONG sample_requested;
int sh_hud_observing(void) { return InterlockedCompareExchange(&sample_requested,0,0) != 0; }
#endif

static int is_local_target_hud(void *hud, uint32_t *out_spawn)
{
    if (!hud) return 0;
    if (hud == local_hud(out_spawn)) return 1;
#ifndef SH_SCRIPT_PURE
    if (hud == local_rendered_hud(out_spawn, NULL, NULL)) return 1;
#endif
    return 0;
}

int sh_hud_local_spawn(uint32_t *spawn)
{
    __try {
#ifndef SH_SCRIPT_PURE
        if (hud_suppressed_by_menu_or_pause()) return 0;
#endif
        return local_hud(spawn) != NULL;
    } __except (UI_FAULT) { return 0; }
}

/* Only undo our bits. RestoreState also resets native timers, so reserve
 * that call for owner release and teardown. */
static void restore_producer_bits(void *hud)
{
    if (!g_applied.mask && !g_applied.special_mask) return;
    __try {
        uint32_t spawn;
        if (!is_local_target_hud(hud, &spawn)) return;
        int32_t state = UI_FIELD(hud, SH_HUD_PLAYER_APPLIED_STATE_OFF, int32_t);
        if (spawn == g_applied.spawn && state == g_applied.hud_state) {
            uint32_t *el = &UI_FIELD(hud, SH_HUD_PLAYER_ELEMENTS_OFF, uint32_t);
            uint32_t *sp = &UI_FIELD(hud, SH_HUD_PLAYER_SPECIAL_OFF, uint32_t);
            *el = (*el & ~g_applied.mask) | (g_applied.elements & g_applied.mask);
            *sp = (*sp & ~g_applied.special_mask) | (g_applied.special & g_applied.special_mask);
        }
        memset(&g_applied, 0, sizeof g_applied);
    } __except (UI_FAULT) { }
}

/* Restoring producer bits also restores the corresponding presentation
 * flags. Clear only the copied show bytes in this update, after sampling.
 * Never touch the active selector screen, modal GUIs or world text. */
static void hide_work_widgets(uint8_t *work, uint32_t hide, uint32_t special)
{
    static const struct { unsigned bit, offset; } flags[] = {
        {1,0x1b0}, {1,0x1b1}, {2,0x2c8}, {2,0x2c9}, {4,0x544}, {4,0x545},
        {8,0x100}, {0x800,0xe6c}, {0x1000,0x600}, {0x2000,0x107c},
        {0x4000,0xda0}, {0x4000,0xda1}, {0x4000,0xde8},
        {0x8000,0x4d8}, {0x10000,0x718}, {0x80000,0x1090}, {0x80000,0x1091},
        {0x400000,0x10dc}, {0x800000,0x10e9}, {0x4000000,0xe88}, {0x8000000,0x5f0}
    };
    if (!work) return;
    for (int i=0; i<_countof(flags); ++i)
        if (hide & flags[i].bit) work[flags[i].offset] = 0;
    if ((special & 0xfe) == 0xfe) work[0x630] = 0;
    if (special & 0x100) work[0x6a0] = 0;
}

static void apply_update_masks(void *hud, void *work)
{
    uint32_t hide, show, sp_hide, sp_show, spawn, demon_show = 0;
    sh_script_hud_stock_masks(&hide, &show, &sp_hide, &sp_show);
    AcquireSRWLockShared(&g_hud_lock);
    if (g_native_demon.active && hide != 0x7fffffffu) {
        if (!(hide & 0x4000u)) demon_show |= 0x4000u;
        if (!(hide & 0x8u))    demon_show |= 0x8u;
        if (g_native_demon.show_visor && !(hide & 0x2u)) demon_show |= 0x2u;
    }
    ReleaseSRWLockShared(&g_hud_lock);
    show |= demon_show;
    if (!(hide | show | sp_hide | sp_show)) return;
    __try {
        if (!is_local_target_hud(hud, &spawn)) return;
        int32_t state = UI_FIELD(hud, SH_HUD_PLAYER_APPLIED_STATE_OFF, int32_t);
        uint32_t *el = &UI_FIELD(hud, SH_HUD_PLAYER_ELEMENTS_OFF, uint32_t);
        uint32_t *sp = &UI_FIELD(hud, SH_HUD_PLAYER_SPECIAL_OFF, uint32_t);
        if (spawn != g_applied.spawn || state != g_applied.hud_state)
            memset(&g_applied, 0, sizeof g_applied);
        g_applied.spawn = spawn;
        g_applied.hud_state = state;
        g_applied.elements = (g_applied.elements & g_applied.mask) | (*el & ~g_applied.mask);
        g_applied.special = (g_applied.special & g_applied.special_mask) | (*sp & ~g_applied.special_mask);
        g_applied.mask |= hide | show;
        g_applied.special_mask |= sp_hide | sp_show;
        *el = (*el & ~hide) | show;
        *sp = (*sp & ~sp_hide) | sp_show;
        hide_work_widgets(work,hide,sp_hide);
        if (hide & 0x20000u) {
            ((uint8_t *)hud)[0x738u + 0x1708u] = 0;
            UI_FIELD(hud, 0x738u + 0x170cu, int32_t) = 0;
        }
    } __except (UI_FAULT) { }
}

/* Reacquire the embedded HUD on teardown. Never carry a pointer across
 * Play sessions or restore a previous player's bits into a new spawn. */
static void restore_live_masks(void *updating, int suppressed)
{
    uint32_t spawn;
    if (!InterlockedExchange(&g_stock_restore_pending, 0) && !suppressed) return;
    if (!(g_applied.mask | g_applied.special_mask)) return;
    __try {
        if (!hud_world_live()) {
            /* This world is gone. A subsequent map can reuse the spawn id. */
            memset(&g_applied, 0, sizeof g_applied);
            return;
        }
        void *hud = local_hud(&spawn);
        if (!hud || (updating && hud != updating)) {
            InterlockedExchange(&g_stock_restore_pending, 1);
            return;
        }
        int32_t state = UI_FIELD(hud, SH_HUD_PLAYER_APPLIED_STATE_OFF, int32_t);
        if (spawn == g_applied.spawn && state == g_applied.hud_state) {
            uint32_t *el = &UI_FIELD(hud, SH_HUD_PLAYER_ELEMENTS_OFF, uint32_t);
            uint32_t *sp = &UI_FIELD(hud, SH_HUD_PLAYER_SPECIAL_OFF, uint32_t);
#ifdef SH_SCRIPT_PURE
            if (g_fn_hud_restore_state) g_fn_hud_restore_state(hud);
#else
            if (g_fn_hud_restore_state && hud_game && *hud_game)
                g_fn_hud_restore_state(hud);
#endif
            *el = (*el & ~g_applied.mask) | (g_applied.elements & g_applied.mask);
            *sp = (*sp & ~g_applied.special_mask) | (g_applied.special & g_applied.special_mask);
        }
        memset(&g_applied, 0, sizeof g_applied);
        /* No update follows a synchronous owner removal. Other mods keep their masks. */
        if (!updating) apply_update_masks(hud,NULL);
    } __except (UI_FAULT) {
        InterlockedExchange(&g_stock_restore_pending, 1);
    }
}

#ifdef SH_SCRIPT_PURE
void sh_script_hud_test_update(void *hud, void (*restore)(void *), int suppressed)
{
    g_fn_hud_restore_state = restore;
    restore_live_masks(hud, suppressed);
    if (!suppressed) {
        restore_producer_bits(hud);
        apply_update_masks(hud,NULL);
    }
}

void sh_script_hud_test_font(void *list, sh_hud_load_font_fn load)
{
    g_font_list = list;
    g_load_font = load;
}
#endif

static const char *hud_owner_key(lua_State *L)
{
    const char *s = L ? sh_script_salt(L) : NULL;
    return (s && s[0]) ? s : "";
}

static sh_hud_mask_owner *hud_find_owner_locked(const char *salt, int create)
{
    size_t i, free_idx = g_stock_capacity;
    const char *key = salt ? salt : "";
    for (i = 0; i < g_stock_capacity; i++) {
        if (g_stock_owners[i].in_use) {
            if (!_stricmp(g_stock_owners[i].salt, key)) return &g_stock_owners[i];
        } else if (free_idx == g_stock_capacity) {
            free_idx = i;
        }
    }
    if (!create) return NULL;
    if (free_idx == g_stock_capacity) {
        size_t cap = g_stock_capacity ? 2 * g_stock_capacity : 8;
        sh_hud_mask_owner *grown;
        if (cap < g_stock_capacity || cap > SIZE_MAX / sizeof *grown) return NULL;
        grown = realloc(g_stock_owners, cap * sizeof *grown);
        if (!grown) return NULL;
        memset(grown + g_stock_capacity, 0, (cap - g_stock_capacity) * sizeof *grown);
        g_stock_owners = grown;
        g_stock_capacity = cap;
    }
    memset(&g_stock_owners[free_idx], 0, sizeof g_stock_owners[free_idx]);
    g_stock_owners[free_idx].in_use = 1;
    strncpy_s(g_stock_owners[free_idx].salt, sizeof g_stock_owners[0].salt, key, _TRUNCATE);
    return &g_stock_owners[free_idx];
}

static int hud_recompute_stock_masks_locked(void)
{
    uint32_t prev_hide = g_stock_hide_mask;
    uint32_t prev_show = g_stock_show_mask;
    uint32_t prev_sp_hide = g_stock_special_hide;
    uint32_t prev_sp_show = g_stock_special_show;
    uint32_t hide = 0, show = 0, sp_hide = 0, sp_show = 0;
    int cleared;
    for (size_t i = 0; i < g_stock_capacity; i++) {
        if (!g_stock_owners[i].in_use) continue;
        hide    |= g_stock_owners[i].hide;
        show    |= g_stock_owners[i].show;
        sp_hide |= g_stock_owners[i].sp_hide;
        sp_show |= g_stock_owners[i].sp_show;
    }
    /* Hide takes precedence if any active owner hides a widget. */
    show &= ~hide;
    sp_show &= ~sp_hide;
    cleared = ((prev_hide & ~hide) != 0) ||
              ((prev_show & ~show) != 0) ||
              ((prev_sp_hide & ~sp_hide) != 0) ||
              ((prev_sp_show & ~sp_show) != 0);
    g_stock_hide_mask = hide;
    g_stock_show_mask = show;
    g_stock_special_hide = sp_hide;
    g_stock_special_show = sp_show;
    if (cleared) InterlockedExchange(&g_stock_restore_pending, 1);
    return cleared;
}

void sh_script_hud_clear_owner(const char *salt)
{
    int cleared = 0;
    AcquireSRWLockExclusive(&g_hud_lock);
    {
        sh_hud_mask_owner *ow = hud_find_owner_locked(salt, 0);
        if (ow) {
            memset(ow, 0, sizeof *ow);
            cleared = hud_recompute_stock_masks_locked();
        }
        if (g_native_weapon.active && salt && !_stricmp(g_native_weapon.owner, salt))
            memset(&g_native_weapon, 0, sizeof g_native_weapon);
        if (g_native_demon.active && salt && !_stricmp(g_native_demon.owner, salt)) {
            memset(&g_native_demon, 0, sizeof g_native_demon);
            InterlockedExchange(&g_stock_restore_pending, 1);
            cleared = 1;
        }
        if (g_native_equipment.active && salt && !_stricmp(g_native_equipment.owner, salt))
            memset(&g_native_equipment, 0, sizeof g_native_equipment);
        if (g_native_prompt.active && salt && !_stricmp(g_native_prompt.owner, salt))
            memset(&g_native_prompt, 0, sizeof g_native_prompt);
    }
    ReleaseSRWLockExclusive(&g_hud_lock);
    if (cleared) restore_live_masks(NULL, 0);
}

/* Play-mode interactive cursor state (zero DirectInput mutation; reset on map_end). */
static volatile LONG  g_cursor_enabled;
static float          g_test_cursor_x;
static float          g_test_cursor_y;

/* Pure-test hooks for offline verification of camera projection and idFont metrics. */
static sh_camera_snapshot       g_test_cam;
static sh_hud_glyph_advance_fn  g_test_glyph_fn;
static float                    g_test_glyph_line_h = 16.0f;

#ifndef SH_SCRIPT_PURE
static int   g_stock_hud_hooked;
static int   g_cursor_hooked;
static void  want_hud_hook(void);
static void  want_stock_hud_hook(void);
static void  want_cursor_hooks(void);
static void *play_render_world(void);
static int   engine_read_cursor(float *out_x, float *out_y);
static void  engine_font_char_size(float *out_w, float *out_h);
static int   engine_font_measure_glyph(void *family, uint32_t ch, float *out_advance);
#endif

static uint32_t pack_rgba(const float c[4])
{
    uint32_t r = (uint32_t)(c[0] * 255.0f + 0.5f);
    uint32_t g = (uint32_t)(c[1] * 255.0f + 0.5f);
    uint32_t b = (uint32_t)(c[2] * 255.0f + 0.5f);
    uint32_t a = (uint32_t)(c[3] * 255.0f + 0.5f);
    if (r > 255) r = 255;
    if (g > 255) g = 255;
    if (b > 255) b = 255;
    if (a > 255) a = 255;
    return r | (g << 8) | (b << 16) | (a << 24);
}

void sh_script_hud_set_screen_size(float w, float h)
{
    if (!(w > 1.0f && w < 32768.0f && h > 1.0f && h < 32768.0f)) return;
    AcquireSRWLockExclusive(&g_hud_lock);
    g_screen_w = w;
    g_screen_h = h;
    ReleaseSRWLockExclusive(&g_hud_lock);
}

int sh_script_hud_read_gui_size(const void *gui, float *out_w, float *out_h)
{
    const uint8_t *g = (const uint8_t *)gui;
    float w = 0.0f, h = 0.0f;
    if (!g || !out_w || !out_h) return 0;
    if ((g[SH_HUD_GUI_FLAGS_OFF] & 1u) != 0) {
        float sx = *(const float *)(g + SH_HUD_GUI_SCALE_OFF);
        float sy = *(const float *)(g + SH_HUD_GUI_SCALE_OFF + 4u);
        if (sx > 1e-6f && sy > 1e-6f) {
            w = *(const float *)(g + SH_HUD_GUI_VIRT_OFF) / sx;
            h = *(const float *)(g + SH_HUD_GUI_VIRT_OFF + 4u) / sy;
        }
    }
    if (!(w > 1.0f && w < 32768.0f && h > 1.0f && h < 32768.0f)) {
        const int32_t *b = (const int32_t *)(g + SH_HUD_GUI_BOUNDS_OFF);
        w = (float)(b[2] - b[0]);
        h = (float)(b[3] - b[1]);
    }
    if (!(w > 1.0f && w < 32768.0f && h > 1.0f && h < 32768.0f)) return 0;
    *out_w = w;
    *out_h = h;
    return 1;
}

void sh_script_hud_reset(void)
{
    sh_hud_state_reset();
#ifndef SH_SCRIPT_PURE
    InterlockedExchange(&sample_requested,0);
#endif
    previous_keys = (sh_hud_keys){ { "default", "default", "default" } };
    g_nstage = 0;
    g_nd3d_stage = 0;
    InterlockedExchange(&g_cursor_enabled, 0);
    AcquireSRWLockExclusive(&g_hud_lock);
    g_nfront = 0;
    g_nd3d_front = 0;
    memset(&g_native_weapon, 0, sizeof g_native_weapon);
    memset(&g_native_demon, 0, sizeof g_native_demon);
    memset(&g_native_equipment, 0, sizeof g_native_equipment);
    memset(&g_native_prompt, 0, sizeof g_native_prompt);
#ifdef SH_SCRIPT_PURE
    g_test_transmission_count = 0;
    g_test_transmission_face = 0;
    g_test_transmission_duration = 0.0f;
    g_test_transmission_speaker[0] = '\0';
    g_test_transmission_text[0] = '\0';
#endif
    free(g_stock_owners);
    g_stock_owners = NULL;
    g_stock_capacity = 0;
    (void)hud_recompute_stock_masks_locked();
    ReleaseSRWLockExclusive(&g_hud_lock);
    restore_live_masks(NULL, 0);
    /* If the player already left there is no live HUD to restore. */
    memset(&g_applied, 0, sizeof g_applied);
    InterlockedExchange(&g_stock_restore_pending, 0);
#ifndef SH_SCRIPT_PURE
    g_coop_forced_mask = 0;
    g_coop_left_forced_mask = 0;
    g_bottom_left_forced_mask = 0;
    g_native_was_active = 0;
    g_native_quick_was_active = 0;
    sh_nav_preview_play_clear();
#endif
}

int sh_script_draw3d_line_count(void) { return g_nd3d_stage; }

int sh_script_draw3d_line_depth(int index)
{
    if (index < 0 || index >= g_nd3d_stage) return -1;
    return g_d3d_stage[index].depth_test;
}

int sh_script_hud_op_count(void)
{
    int n;
    AcquireSRWLockShared(&g_hud_lock);
    n = g_nfront;
    ReleaseSRWLockShared(&g_hud_lock);
    return n;
}

int sh_script_hud_copy_ops(sh_hud_op *out, int cap)
{
    int n;
    if (!out || cap <= 0) return 0;
    AcquireSRWLockShared(&g_hud_lock);
    n = g_nfront < cap ? g_nfront : cap;
    if (n > 0) memcpy(out, g_front, (size_t)n * sizeof(sh_hud_op));
    ReleaseSRWLockShared(&g_hud_lock);
    return n;
}

/* ============================================================ pure geometry */

static void fill_vert(sh_hud_draw_vert *v, float x, float y, uint32_t color)
{
    memset(v, 0, sizeof *v);
    v->xyz[0] = x;
    v->xyz[1] = y;
    v->xyz[2] = 0.0f;
    v->st[0] = 0.5f;
    v->st[1] = 0.5f;
    v->normal = 0u;
    v->tangent = 0x7F7F7F7Fu;
    v->color = color;
}

void sh_script_hud_rotated_quad(float x, float y, float w, float h, float angle_deg,
                                float s1, float t1, float s2, float t2,
                                float v0[4], float v1[4], float v2[4], float v3[4])
{
    float cx = x + w * 0.5f;
    float cy = y + h * 0.5f;
    float hw = w * 0.5f;
    float hh = h * 0.5f;
    float rad = angle_deg * SH_HUD_DEG2RAD;
    float cs = cosf(rad);
    float sn = sinf(rad);
    float dx[4], dy[4];
    float *out[4];
    float us[4], vt[4];
    int i;
    dx[0] = -hw; dy[0] = -hh; us[0] = s1; vt[0] = t1; out[0] = v0;
    dx[1] =  hw; dy[1] = -hh; us[1] = s2; vt[1] = t1; out[1] = v1;
    dx[2] =  hw; dy[2] =  hh; us[2] = s2; vt[2] = t2; out[2] = v2;
    dx[3] = -hw; dy[3] =  hh; us[3] = s1; vt[3] = t2; out[3] = v3;
    for (i = 0; i < 4; i++) {
        out[i][0] = cx + dx[i] * cs - dy[i] * sn;
        out[i][1] = cy + dx[i] * sn + dy[i] * cs;
        out[i][2] = us[i];
        out[i][3] = vt[i];
    }
}

int sh_script_hud_tessellate_line(float x1, float y1, float x2, float y2, float thickness,
                                  uint32_t color, sh_hud_draw_vert *verts, int max_verts,
                                  uint16_t *indices, int max_indices, int *out_nverts, int *out_nindices)
{
    float dx = x2 - x1;
    float dy = y2 - y1;
    float len = sqrtf(dx * dx + dy * dy);
    float nx, ny, half_t;
    if (out_nverts) *out_nverts = 0;
    if (out_nindices) *out_nindices = 0;
    if (!verts || !indices || max_verts < 4 || max_indices < 6 || len < 1e-4f) return 0;
    if (thickness < 1.0f) thickness = 1.0f;
    half_t = thickness * 0.5f;
    nx = (-dy / len) * half_t;
    ny = ( dx / len) * half_t;
    fill_vert(&verts[0], x1 + nx, y1 + ny, color);
    fill_vert(&verts[1], x2 + nx, y2 + ny, color);
    fill_vert(&verts[2], x2 - nx, y2 - ny, color);
    fill_vert(&verts[3], x1 - nx, y1 - ny, color);
    indices[0] = 3; indices[1] = 0; indices[2] = 2;
    indices[3] = 2; indices[4] = 0; indices[5] = 1;
    if (out_nverts) *out_nverts = 4;
    if (out_nindices) *out_nindices = 6;
    return 1;
}

int sh_script_hud_tessellate_circle(float cx, float cy, float radius, int filled, float thickness,
                                    int segments, uint32_t color,
                                    sh_hud_draw_vert *verts, int max_verts,
                                    uint16_t *indices, int max_indices, int *out_nverts, int *out_nindices)
{
    int i;
    if (out_nverts) *out_nverts = 0;
    if (out_nindices) *out_nindices = 0;
    if (!verts || !indices || !(radius > 0.0f)) return 0;
    if (segments < 8) segments = 8;
    if (segments > 96) segments = 96;
    if (!filled && thickness < 1.0f) thickness = 1.0f;
    if (filled || thickness >= radius * 2.0f) {
        int nv = segments + 1;
        int ni = segments * 3;
        if (nv > max_verts || ni > max_indices) return 0;
        fill_vert(&verts[0], cx, cy, color);
        for (i = 0; i < segments; i++) {
            double a = (2.0 * SH_HUD_PI * (double)i) / (double)segments;
            fill_vert(&verts[1 + i], cx + (float)cos(a) * radius, cy + (float)sin(a) * radius, color);
            indices[i * 3 + 0] = 0;
            indices[i * 3 + 1] = (uint16_t)(1 + i);
            indices[i * 3 + 2] = (uint16_t)(1 + ((i + 1) % segments));
        }
        if (out_nverts) *out_nverts = nv;
        if (out_nindices) *out_nindices = ni;
        return 1;
    } else {
        float half_t = thickness * 0.5f;
        float r_in = radius - half_t;
        float r_out = radius + half_t;
        int nv = segments * 2;
        int ni = segments * 6;
        if (r_in < 0.0f) r_in = 0.0f;
        if (nv > max_verts || ni > max_indices) return 0;
        for (i = 0; i < segments; i++) {
            double a = (2.0 * SH_HUD_PI * (double)i) / (double)segments;
            float cs = (float)cos(a), sn = (float)sin(a);
            int next = (i + 1) % segments;
            uint16_t in0 = (uint16_t)(i * 2);
            uint16_t out0 = (uint16_t)(i * 2 + 1);
            uint16_t in1 = (uint16_t)(next * 2);
            uint16_t out1 = (uint16_t)(next * 2 + 1);
            fill_vert(&verts[in0],  cx + cs * r_in,  cy + sn * r_in,  color);
            fill_vert(&verts[out0], cx + cs * r_out, cy + sn * r_out, color);
            indices[i * 6 + 0] = in0;  indices[i * 6 + 1] = out0; indices[i * 6 + 2] = out1;
            indices[i * 6 + 3] = in0;  indices[i * 6 + 4] = out1; indices[i * 6 + 5] = in1;
        }
        if (out_nverts) *out_nverts = nv;
        if (out_nindices) *out_nindices = ni;
        return 1;
    }
}

int sh_script_hud_tessellate_arc(float cx, float cy, float radius, float start_deg, float end_deg,
                                 float thickness, int segments, uint32_t color,
                                 sh_hud_draw_vert *verts, int max_verts,
                                 uint16_t *indices, int max_indices, int *out_nverts, int *out_nindices)
{
    float sweep = end_deg - start_deg;
    int i;
    if (out_nverts) *out_nverts = 0;
    if (out_nindices) *out_nindices = 0;
    if (!verts || !indices || !(radius > 0.0f) || fabsf(sweep) < 1e-3f) return 0;
    if (sweep > 360.0f) sweep = 360.0f;
    if (sweep < -360.0f) sweep = -360.0f;
    if (segments < 4) segments = 4;
    if (segments > 96) segments = 96;
    if (thickness < 1.0f) thickness = 1.0f;
    if (thickness >= radius) {
        int nv = segments + 2;
        int ni = segments * 3;
        if (nv > max_verts || ni > max_indices) return 0;
        fill_vert(&verts[0], cx, cy, color);
        for (i = 0; i <= segments; i++) {
            float deg = start_deg + sweep * ((float)i / (float)segments);
            float rad = deg * SH_HUD_DEG2RAD;
            fill_vert(&verts[1 + i], cx + cosf(rad) * radius, cy + sinf(rad) * radius, color);
        }
        for (i = 0; i < segments; i++) {
            indices[i * 3 + 0] = 0;
            indices[i * 3 + 1] = (uint16_t)(1 + i);
            indices[i * 3 + 2] = (uint16_t)(2 + i);
        }
        if (out_nverts) *out_nverts = nv;
        if (out_nindices) *out_nindices = ni;
        return 1;
    } else {
        float half_t = thickness * 0.5f;
        float r_in = radius - half_t;
        float r_out = radius + half_t;
        int nv = (segments + 1) * 2;
        int ni = segments * 6;
        if (r_in < 0.0f) r_in = 0.0f;
        if (nv > max_verts || ni > max_indices) return 0;
        for (i = 0; i <= segments; i++) {
            float deg = start_deg + sweep * ((float)i / (float)segments);
            float rad = deg * SH_HUD_DEG2RAD;
            float cs = cosf(rad), sn = sinf(rad);
            fill_vert(&verts[i * 2],     cx + cs * r_in,  cy + sn * r_in,  color);
            fill_vert(&verts[i * 2 + 1], cx + cs * r_out, cy + sn * r_out, color);
        }
        for (i = 0; i < segments; i++) {
            uint16_t in0 = (uint16_t)(i * 2);
            uint16_t out0 = (uint16_t)(i * 2 + 1);
            uint16_t in1 = (uint16_t)((i + 1) * 2);
            uint16_t out1 = (uint16_t)((i + 1) * 2 + 1);
            indices[i * 6 + 0] = in0;  indices[i * 6 + 1] = out0; indices[i * 6 + 2] = out1;
            indices[i * 6 + 3] = in0;  indices[i * 6 + 4] = out1; indices[i * 6 + 5] = in1;
        }
        if (out_nverts) *out_nverts = nv;
        if (out_nindices) *out_nindices = ni;
        return 1;
    }
}

int sh_script_hud_project_point(const sh_camera_snapshot *cam, float sw, float sh,
                                const float world[3], float *out_sx, float *out_sy, int *out_visible)
{
    float d[3], depth, right, up, hx, hy, sx, sy;
    const float deg2half = SH_HUD_PI_F / 360.0f;
    if (!cam || !cam->valid || !world || !(sw > 1.0f) || !(sh > 1.0f)) return 0;
    d[0] = world[0] - cam->origin[0];
    d[1] = world[1] - cam->origin[1];
    d[2] = world[2] - cam->origin[2];
    depth =   d[0] * cam->axis[0] + d[1] * cam->axis[1] + d[2] * cam->axis[2];
    right = -(d[0] * cam->axis[3] + d[1] * cam->axis[4] + d[2] * cam->axis[5]);
    up    =   d[0] * cam->axis[6] + d[1] * cam->axis[7] + d[2] * cam->axis[8];
    if (depth <= 0.001f) return 0;
    hx = tanf(cam->fov_x * deg2half);
    hy = tanf(cam->fov_y * deg2half);
    if (!(hx > 1e-4f && hy > 1e-4f)) return 0;
    sx = (0.5f + 0.5f * (right / (depth * hx))) * sw;
    sy = (0.5f - 0.5f * (up    / (depth * hy))) * sh;
    if (out_sx) *out_sx = sx;
    if (out_sy) *out_sy = sy;
    if (out_visible) *out_visible = (sx >= 0.0f && sx <= sw && sy >= 0.0f && sy <= sh) ? 1 : 0;
    return 1;
}

void sh_script_hud_set_test_camera(const sh_camera_snapshot *cam)
{
    AcquireSRWLockExclusive(&g_hud_lock);
    if (cam) g_test_cam = *cam;
    else memset(&g_test_cam, 0, sizeof g_test_cam);
    ReleaseSRWLockExclusive(&g_hud_lock);
}

void sh_script_hud_set_glyph_provider(sh_hud_glyph_advance_fn fn, float line_h)
{
    g_test_glyph_fn = fn;
    g_test_glyph_line_h = (line_h > 0.0f) ? line_h : 16.0f;
}

/* Both passes advance over Unicode codepoints. A malformed byte falls back
 * to its Latin-1 value, retaining older byte strings without reading past NUL. */
static uint32_t next_glyph(const unsigned char **text)
{
    const unsigned char *p = *text;
    unsigned lead = *p++;
    *text = p;
    if (lead < 0xc2 || lead > 0xf4) return lead;
    int n = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
    unsigned cp = lead & (0x7f >> (n+1));
    for (int j = 0; j < n; j++) {
        if ((*p & 0xc0) != 0x80) return lead;
        cp = cp*64 + (*p++ & 63);
    }
    if ((n == 2 && cp < 0x800) || (n == 3 && cp < 0x10000) ||
        cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) return lead;
    *text = p;
    return cp;
}

static const sh_font_glyph *custom_glyph(const sh_custom_font *f, uint32_t cp)
{
    const sh_font_glyph *g = sh_font_lookup(f,cp);
    return g || cp == ' ' ? g : sh_font_lookup(f,'?');
}

static float custom_advance(const sh_hud_op *op, const sh_font_glyph *g)
{
    if (!(op->flags & SH_HUD_FLAG_PROPORTIONAL)) g = sh_font_lookup(op->custom,'M');
    return g ? g->advance : op->custom->line_height*0.5f;
}

static void measure_family(const sh_hud_op *op, const char *text, float *out_w, float *out_h)
{
    float char_w = 8.0f, char_h = 16.0f, scale = op->scale;
    float max_w = 0.0f, cur_w = 0.0f;
    int lines = 1, proportional = (op->flags & SH_HUD_FLAG_PROPORTIONAL) != 0;
    uint32_t prev = 0;
    const unsigned char *p = (const unsigned char *)text;
    if (out_w) *out_w = 0.0f;
    if (out_h) *out_h = 0.0f;
    if (!text || !text[0]) return;
    if (scale < 0.25f) scale = 0.25f;
    if (scale > 8.0f) scale = 8.0f;
    if (op->custom) char_h = op->custom->line_height;
#ifndef SH_SCRIPT_PURE
    else engine_font_char_size(&char_w, &char_h);
#else
    else if (g_test_glyph_fn) char_h = g_test_glyph_line_h;
#endif
    while (*p) {
        if (p[0] == '^' && p[1] && (unsigned char)(p[1]-'0') < 0x41u) { p += 2; continue; }
        uint32_t ch = next_glyph(&p);
        if (ch == '\n') {
            if (cur_w > max_w) max_w = cur_w;
            cur_w = 0.0f;
            lines++;
            prev = 0;
            continue;
        }
        float adv = char_w;
        if (op->custom) {
            const sh_font_glyph *g = custom_glyph(op->custom,ch);
            adv = custom_advance(op,g);
            if (g && proportional) adv += sh_font_kern(op->custom,prev,g->code);
            prev = g ? g->code : 0;
        } else if (proportional) {
            if (g_test_glyph_fn) adv = g_test_glyph_fn(ch);
#ifndef SH_SCRIPT_PURE
            else engine_font_measure_glyph(op->font,ch,&adv);
#endif
        }
        cur_w += (adv + op->tracking)*scale;
    }
    if (cur_w > max_w) max_w = cur_w;
    if (out_w) *out_w = max_w;
    if (out_h) *out_h = (float)lines * char_h * scale;
}

static void glyph_corners(const sh_hud_op *op, float origin, float baseline, float x, float y,
                          float w, float h, float s1, float t1, float s2, float t2, float out[4][4])
{
    for (int i = 0; i < 4; i++) {
        int right = i == 1 || i == 2, bottom = i >= 2;
        float gx = right ? x+w : x, gy = bottom ? y+h : y;
        out[i][0] = gx + op->shear_x*(baseline-gy);
        out[i][1] = gy + op->shear_y*(gx-origin);
        out[i][2] = right ? s2 : s1;
        out[i][3] = bottom ? t2 : t1;
    }
}

#ifdef SH_SCRIPT_PURE
void sh_script_hud_test_glyph(const sh_hud_op *op, float origin, float baseline, float x, float y,
                              float w, float h, float out[4][4])
{
    glyph_corners(op,origin,baseline,x,y,w,h,0,0,1,1,out);
}
#endif

/* ============================================================ stock HUD masks */

static const struct {
    const char *name;
    uint32_t    mask;
    int         is_special;
} k_hud_widgets[] = {
    { "health",           0x00000001u, 0 },
    { "weaponinfo",       0x00000002u, 0 },
    { "ammo",             0x00000002u, 0 },
    { "quickinfo",        0x00000004u, 0 },
    { "reticle",          0x00000008u, 0 },
    { "crosshair",        0x00000008u, 0 },
    { "perks",            0x00000010u, 0 },
    { "ticker",           0x00000020u, 0 },
    { "ooa",              0x00000040u, 0 },
    { "kill",             0x00000080u, 0 },
    { "callouts",         0x00000100u, 0 },
    { "challenges",       0x00000200u, 0 },
    { "score",            0x00000400u, 0 },
    { "countdown",        0x00000800u, 0 },
    { "damage",           0x00001000u, 0 },
    { "enviro_dmg",       0x00002000u, 0 },
    { "demon_info",       0x00004000u, 0 },
    { "weapon_sel",       0x00008000u, 0 },
    { "threats",          0x00010000u, 0 },
    { "poi",              0x00020000u, 0 },
    { "turret",           0x00040000u, 0 },
    { "objectives",       0x00080000u, 0 },
    { "sp_challenge",     0x00100000u, 0 },
    { "par_info",         0x00200000u, 0 },
    { "progress",         0x00400000u, 0 },
    { "security",         0x00800000u, 0 },
    { "mp_progress",      0x01000000u, 0 },
    { "scoreboard",       0x02000000u, 0 },
    { "progress_bar",     0x04000000u, 0 },
    { "map_notification", 0x08000000u, 0 },
    { "modifiers",        0x10000000u, 0 },
    { "match_rank",       0x20000000u, 0 },
    { "equipment",        0x40000000u, 0 },
    { "all",              0x7FFFFFFFu, 0 },
    /* specialHudElements (+0x344) */
    { "cinematic",        0x00000001u, 1 },
    { "ar_shot",          0x00000002u, 1 },
    { "repeater_ammo",    0x00000004u, 1 },
    { "plasma",           0x00000008u, 1 },
    { "plasma_mod",       0x00000010u, 1 },
    { "rocket",           0x00000020u, 1 },
    { "rocket_ammo",      0x00000040u, 1 },
    { "gauss_ammo",       0x00000080u, 1 },
    { "vega_vo",          0x00000100u, 1 },
    { "swarm_warning",    0x00000200u, 1 },
    { "demon_perch",      0x00000400u, 1 },
};

int sh_script_hud_widget_bit(const char *name, uint32_t *out_mask, int *out_is_special)
{
    size_t i;
    if (!name || !name[0]) return 0;
    if (!_strnicmp(name, "HUD_ELEMENTS_", 13)) name += 13;
    for (i = 0; i < sizeof k_hud_widgets / sizeof k_hud_widgets[0]; i++) {
        if (!_stricmp(name, k_hud_widgets[i].name)) {
            if (out_mask) *out_mask = k_hud_widgets[i].mask;
            if (out_is_special) *out_is_special = k_hud_widgets[i].is_special;
            return 1;
        }
    }
    return 0;
}

void sh_script_hud_stock_masks(uint32_t *hide, uint32_t *show, uint32_t *sp_hide, uint32_t *sp_show)
{
    AcquireSRWLockShared(&g_hud_lock);
    if (hide)    *hide    = g_stock_hide_mask;
    if (show)    *show    = g_stock_show_mask;
    if (sp_hide) *sp_hide = g_stock_special_hide;
    if (sp_show) *sp_show = g_stock_special_show;
    ReleaseSRWLockShared(&g_hud_lock);
}

void sh_script_hud_apply_stock_masks(uint32_t *hud_elements, uint32_t *special_elements)
{
    uint32_t hide, show, sp_hide, sp_show;
    sh_script_hud_stock_masks(&hide, &show, &sp_hide, &sp_show);
    if (hud_elements && (hide || show))
        *hud_elements = (*hud_elements & ~hide) | show;
    if (special_elements && (sp_hide || sp_show))
        *special_elements = (*special_elements & ~sp_hide) | sp_show;
}

int sh_script_hud_cursor_enabled(void)
{
    return InterlockedCompareExchange(&g_cursor_enabled, 0, 0) != 0 ? 1 : 0;
}

void sh_script_hud_set_cursor_pos(float x, float y)
{
    AcquireSRWLockExclusive(&g_hud_lock);
    g_test_cursor_x = x;
    g_test_cursor_y = y;
    ReleaseSRWLockExclusive(&g_hud_lock);
}

/* ============================================================ Lua bindings */

void sh_script_hud_measure_text(const char *text, float scale, int proportional, float *w, float *h)
{
    sh_hud_op op = {0};
    op.scale = scale;
    if (proportional) op.flags = SH_HUD_FLAG_PROPORTIONAL;
    measure_family(&op, text, w, h);
}

static void parse_rgba(lua_State *L, int idx, float out[4])
{
    int i;
    idx = lua_absindex(L,idx);
    out[0] = out[1] = out[2] = out[3] = 1.0f;
    if (lua_type(L, idx) != LUA_TTABLE) return;
    for (i = 0; i < 4; i++) {
        lua_rawgeti(L, idx, i + 1);
        if (lua_isnil(L, -1)) {
            static const char *keys[] = {"r","g","b","a"};
            lua_pop(L, 1);
            lua_getfield(L, idx, keys[i]);
        }
        if (lua_type(L, -1) == LUA_TNUMBER) {
            double v = lua_tonumber(L, -1);
            if (v == v) {
                if (v < 0.0) v = 0.0;
                if (v > 1.0) v = 1.0;
                out[i] = (float)v;
            }
        }
        lua_pop(L, 1);
    }
}

static void opt_color(lua_State *L, int idx, float rgba[4])
{
    int has = ui_field(L, idx, "color");
    if (has) luaL_checktype(L, -1, LUA_TTABLE);
    parse_rgba(L, has ? -1 : lua_gettop(L) + 1, rgba);
    if (has) lua_pop(L, 1);
}

static void parse_uv(lua_State *L, int idx, sh_hud_op *op)
{
    op->s1 = 0.0f; op->t1 = 0.0f; op->s2 = 1.0f; op->t2 = 1.0f;
    if (lua_type(L, idx) != LUA_TTABLE) return;
    lua_rawgeti(L, idx, 1); if (lua_isnumber(L, -1)) op->s1 = (float)lua_tonumber(L, -1); lua_pop(L, 1);
    lua_rawgeti(L, idx, 2); if (lua_isnumber(L, -1)) op->t1 = (float)lua_tonumber(L, -1); lua_pop(L, 1);
    lua_rawgeti(L, idx, 3); if (lua_isnumber(L, -1)) op->s2 = (float)lua_tonumber(L, -1); lua_pop(L, 1);
    lua_rawgeti(L, idx, 4); if (lua_isnumber(L, -1)) op->t2 = (float)lua_tonumber(L, -1); lua_pop(L, 1);
}

static void push_rect_op(float x, float y, float w, float h, const float rgba[4])
{
    sh_hud_op *op;
    if (g_nstage >= SH_HUD_OP_MAX || w <= 0.0f || h <= 0.0f) return;
    op = &g_stage[g_nstage++];
    memset(op, 0, sizeof *op);
    op->kind = SH_HUD_OP_RECT;
    op->x = x; op->y = y; op->w = w; op->h = h;
    op->s2 = 1.0f; op->t2 = 1.0f;
    memcpy(op->rgba, rgba, sizeof op->rgba);
}

static int l_hud_rect(lua_State *L)
{
    int before = g_nstage;
    if (!g_painting || before > SH_HUD_OP_MAX - 1) return ui_bool(L, 0);
    float x = (float)luaL_checknumber(L, 1);
    float y = (float)luaL_checknumber(L, 2);
    float w = (float)luaL_checknumber(L, 3);
    float h = (float)luaL_checknumber(L, 4);
    float c[4];
    parse_rgba(L, 5, c);
    push_rect_op(x, y, w, h, c);
    return ui_bool(L, g_nstage > before);
}

static int l_hud_outline(lua_State *L)
{
    int before = g_nstage;
    if (!g_painting || before > SH_HUD_OP_MAX - 4) return ui_bool(L, 0);
    float x = (float)luaL_checknumber(L, 1);
    float y = (float)luaL_checknumber(L, 2);
    float w = (float)luaL_checknumber(L, 3);
    float h = (float)luaL_checknumber(L, 4);
    float t = (float)luaL_optnumber(L, 5, 2.0);
    float c[4];
    if (!(w > 0 && h > 0)) return ui_bool(L, 0);
    if (t < 1.0f) t = 1.0f;
    parse_rgba(L, 6, c);
    push_rect_op(x, y, w, t, c);
    push_rect_op(x, y + h - t, w, t, c);
    push_rect_op(x, y + t, t, h - 2.0f * t, c);
    push_rect_op(x + w - t, y + t, t, h - 2.0f * t, c);
    return ui_bool(L, g_nstage > before);
}

static int l_hud_bar(lua_State *L)
{
    int before = g_nstage;
    if (!g_painting || before > SH_HUD_OP_MAX - 2) return ui_bool(L, 0);
    float x = (float)luaL_checknumber(L, 1);
    float y = (float)luaL_checknumber(L, 2);
    float w = (float)luaL_checknumber(L, 3);
    float h = (float)luaL_checknumber(L, 4);
    float frac = (float)luaL_checknumber(L, 5);
    float fg[4], bg[4];
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    parse_rgba(L, 6, fg);
    if (lua_type(L, 7) == LUA_TTABLE) parse_rgba(L, 7, bg);
    else { bg[0] = 0.0f; bg[1] = 0.0f; bg[2] = 0.0f; bg[3] = 0.55f; }
    push_rect_op(x, y, w, h, bg);
    if (frac > 0.0f) push_rect_op(x, y, w * frac, h, fg);
    return ui_bool(L, g_nstage > before);
}

/* The material an image call names, as every script call names content: a plain name is this mod's own
 * (materials/<name>.decl), native("...") one of the game's. NULL for an empty name, which draws nothing. */
static const char *image_material(lua_State *L, int arg, const char *call)
{
    if (lua_type(L, arg) == LUA_TSTRING && lua_rawlen(L, arg) == 0) return NULL;
    return sh_script_check_name(L, arg, call, 1, NULL);
}

static int l_hud_image(lua_State *L)
{
    int before = g_nstage;
    if (!g_painting || before > SH_HUD_OP_MAX - 1) return ui_bool(L, 0);
    float x = (float)luaL_checknumber(L, 1);
    float y = (float)luaL_checknumber(L, 2);
    float w = (float)luaL_checknumber(L, 3);
    float h = (float)luaL_checknumber(L, 4);
    const char *mat = image_material(L, 5, "hud.image");
    float c[4];
    sh_hud_op *op;
    if (g_nstage >= SH_HUD_OP_MAX || w <= 0.0f || h <= 0.0f || !mat || !mat[0]) return ui_bool(L, 0);
    parse_rgba(L, 6, c);
    op = &g_stage[g_nstage++];
    memset(op, 0, sizeof *op);
    op->kind = SH_HUD_OP_IMAGE;
    op->x = x; op->y = y; op->w = w; op->h = h;
    parse_uv(L, 7, op);
    memcpy(op->rgba, c, sizeof op->rgba);
    strncpy_s(op->text, sizeof op->text, mat, _TRUNCATE);
    return ui_bool(L, g_nstage > before);
}

static int l_hud_image_rot(lua_State *L)
{
    int before = g_nstage;
    if (!g_painting || before > SH_HUD_OP_MAX - 1) return ui_bool(L, 0);
    float x = (float)luaL_checknumber(L, 1);
    float y = (float)luaL_checknumber(L, 2);
    float w = (float)luaL_checknumber(L, 3);
    float h = (float)luaL_checknumber(L, 4);
    float angle_deg = (float)luaL_checknumber(L, 5);
    const char *mat = image_material(L, 6, "hud.image_rot");
    float c[4];
    sh_hud_op *op;
    if (g_nstage >= SH_HUD_OP_MAX || w <= 0.0f || h <= 0.0f || !mat || !mat[0]) return ui_bool(L, 0);
    parse_rgba(L, 7, c);
    op = &g_stage[g_nstage++];
    memset(op, 0, sizeof *op);
    op->kind = SH_HUD_OP_IMAGE_ROT;
    op->x = x; op->y = y; op->w = w; op->h = h;
    op->scale = angle_deg;
    parse_uv(L, 8, op);
    memcpy(op->rgba, c, sizeof op->rgba);
    strncpy_s(op->text, sizeof op->text, mat, _TRUNCATE);
    return ui_bool(L, g_nstage > before);
}

static float quad_number(lua_State *L, int index, int n)
{
    lua_rawgeti(L,index,n+1);
    float v = (float)sh_script_api_check_number(L,-1,"hud.quad","coordinate");
    lua_pop(L,1);
    if (!isfinite(v)) sh_script_refuse(L,"hud.quad needs finite coordinates");
    return v;
}

static int l_hud_quad(lua_State *L)
{
    if (!g_painting || g_nstage >= SH_HUD_OP_MAX) return ui_bool(L,0);
    ui_opts(L,3,SH_API_PART_UI_HUD,"quad");
    luaL_checktype(L,1,LUA_TTABLE);
    if (lua_rawlen(L,1) != 8) return sh_script_refuse(L,"hud.quad needs four x,y pairs");
    sh_hud_op op = {0};
    op.kind = SH_HUD_OP_QUAD;
    parse_rgba(L,2,op.rgba);
    if (ui_field(L,3,"material")) {
        const char *mat = image_material(L,-1,"hud.quad");
        if (!mat || !mat[0] || strlen(mat) >= sizeof op.text) return ui_bool(L,0);
        strcpy_s(op.text,sizeof op.text,mat);
        lua_pop(L,1);
    }
    float uv[8] = {0,0,1,1};
    int count = 4;
    if (ui_field(L,3,"uv")) {
        luaL_checktype(L,-1,LUA_TTABLE);
        count = (int)lua_rawlen(L,-1);
        if (count != 4 && count != 8) return sh_script_refuse(L,"Use a UV rectangle or four s,t pairs");
        for (int i = 0; i < count; i++) uv[i] = quad_number(L,-1,i);
        lua_pop(L,1);
    }
    static const int rect[] = {0,1,2,1,2,3,0,3};
    for (int i = 0; i < 8; i++) {
        op.quad[i/2][i%2] = quad_number(L,1,i);
        op.quad[i/2][2+i%2] = uv[count == 4 ? rect[i] : i];
    }
    g_stage[g_nstage++] = op;
    return ui_bool(L,1);
}

static int l_hud_line(lua_State *L)
{
    int before = g_nstage;
    if (!g_painting || before > SH_HUD_OP_MAX - 1) return ui_bool(L, 0);
    float x1 = (float)luaL_checknumber(L, 1);
    float y1 = (float)luaL_checknumber(L, 2);
    float x2 = (float)luaL_checknumber(L, 3);
    float y2 = (float)luaL_checknumber(L, 4);
    float thickness = (float)luaL_optnumber(L, 5, 2.0);
    float c[4];
    sh_hud_op *op;
    if (x1 == x2 && y1 == y2) return ui_bool(L, 0);
    if (thickness < 1.0f) thickness = 1.0f;
    parse_rgba(L, 6, c);
    op = &g_stage[g_nstage++];
    memset(op, 0, sizeof *op);
    op->kind = SH_HUD_OP_LINE;
    op->x = x1; op->y = y1; op->w = x2; op->h = y2;
    op->scale = thickness;
    memcpy(op->rgba, c, sizeof op->rgba);
    return ui_bool(L, g_nstage > before);
}

static int l_hud_circle(lua_State *L)
{
    int before = g_nstage;
    if (!g_painting || before > SH_HUD_OP_MAX - 1) return ui_bool(L, 0);
    ui_opts(L, 4, SH_API_PART_UI_HUD, "circle");
    float cx = (float)luaL_checknumber(L, 1);
    float cy = (float)luaL_checknumber(L, 2);
    float radius = (float)luaL_checknumber(L, 3);
    float c[4];
    int filled = ui_flag(L, 4, "filled", 0);
    float thickness = (float)ui_num(L, 4, "thickness", 2.0);
    int segments = (int)ui_int(L, 4, "segments", 32);
    sh_hud_op *op;
    if (g_nstage >= SH_HUD_OP_MAX || !(radius > 0.0f)) return ui_bool(L, 0);
    if (thickness < 1.0f) thickness = 1.0f;
    if (segments < 8) segments = 8;
    if (segments > 96) segments = 96;
    opt_color(L, 4, c);
    op = &g_stage[g_nstage++];
    memset(op, 0, sizeof *op);
    op->kind = SH_HUD_OP_CIRCLE;
    op->flags = filled ? SH_HUD_FLAG_FILLED : 0u;
    op->x = cx; op->y = cy; op->w = radius;
    op->scale = thickness;
    op->segments = segments;
    memcpy(op->rgba, c, sizeof op->rgba);
    return ui_bool(L, g_nstage > before);
}

static int l_hud_arc(lua_State *L)
{
    int before = g_nstage;
    if (!g_painting || before > SH_HUD_OP_MAX - 1) return ui_bool(L, 0);
    ui_opts(L, 6, SH_API_PART_UI_HUD, "arc");
    float cx = (float)luaL_checknumber(L, 1);
    float cy = (float)luaL_checknumber(L, 2);
    float radius = (float)luaL_checknumber(L, 3);
    float start_deg = (float)luaL_checknumber(L, 4);
    float end_deg = (float)luaL_checknumber(L, 5);
    float thickness = (float)ui_num(L, 6, "thickness", 2.0);
    float c[4];
    int segments = (int)ui_int(L, 6, "segments", 24);
    sh_hud_op *op;
    if (g_nstage >= SH_HUD_OP_MAX || !(radius > 0.0f) || fabsf(end_deg - start_deg) < 1e-3f) return ui_bool(L, 0);
    if (thickness < 1.0f) thickness = 1.0f;
    if (segments < 4) segments = 4;
    if (segments > 96) segments = 96;
    opt_color(L, 6, c);
    op = &g_stage[g_nstage++];
    memset(op, 0, sizeof *op);
    op->kind = SH_HUD_OP_ARC;
    op->x = cx; op->y = cy; op->w = radius;
    op->start_deg = start_deg;
    op->end_deg = end_deg;
    op->scale = thickness;
    op->segments = segments;
    memcpy(op->rgba, c, sizeof op->rgba);
    return ui_bool(L, g_nstage > before);
}

static sh_custom_font *resolve_custom(lua_State *L, const char *family)
{
    char key[SH_HUD_KEY_CAP];
    if (strncmp(family,"mods/",5)) {
        const char *id = !strncmp(family,"fonts/",6) ? family+6 : family;
        if (snprintf(key,sizeof key,"mods/%s/fonts/%s",hud_owner_key(L),id) >= (int)sizeof key) return NULL;
        family = key;
    }
#ifdef SH_SCRIPT_PURE
    return test_font && !strcmp(family,test_font->key) ? test_font : NULL;
#else
    return sh_player_hud_font(family);
#endif
}

#ifndef SH_SCRIPT_PURE
static void *resolve_font_info(void *font, void **out_mat, float *out_inv_w, float *out_inv_h);
#endif

static const char *stock_font_resource(const char *family)
{
    static const struct { const char *key, *res; } map[] = {
        { "tt_supermolot",           "tt supermolot" },
        { "tt_supermolot_bold",      "tt supermolot bold" },
        { "tt_supermolot_light",     "tt supermolot light" },
        { "tt_supermolot_thin",      "tt supermolot thin" },
        { "tt_supermolot_thin_mono", "tt supermolot thin mono" },
        { "eurostileconreg",         "eurostileconreg" },
        { "square721_cn_tl",         "square721 cn tl" },
        { "square721_ex_tl",         "square721 ex tl" },
        { "pragmatica_book",         "pragmatica book" },
        { "venacti_rg",              "venacti rg" },
        { "idakagi_semibold",        "tt supermolot" },
        { "korataki_rg",             "tt supermolot bold" },
        { "microgrammadbolext",      "square721 ex tl" },
        { "uniwars_rg",              "tt supermolot bold" },
        { "zero_threes",             "tt supermolot thin mono" },
        { "dflihei_bd",              "dflihei-bd" },
        { "v7gothic_medium_p",       "v7gothic-medium-p" },
        { "vd_logog_medium_p",       "vd-logog-medium-p" },
        { "tt supermolot",           "tt supermolot" },
        { "tt supermolot bold",      "tt supermolot bold" },
        { "tt supermolot light",     "tt supermolot light" },
        { "tt supermolot thin",      "tt supermolot thin" },
        { "tt supermolot thin mono", "tt supermolot thin mono" },
        { "square721 cn tl",         "square721 cn tl" },
        { "square721 ex tl",         "square721 ex tl" },
        { "pragmatica book",         "pragmatica book" },
        { "venacti rg",              "venacti rg" },
    };
    if (!family || !family[0]) return NULL;
    for (size_t n = 0; n < _countof(map); n++)
        if (!_stricmp(family, map[n].key)) return map[n].res;
    return NULL;
}

static int text_options(lua_State *L, int i, sh_hud_op *op)
{
    ui_opts(L,i,SH_API_PART_UI_HUD,i == 2 ? "measure_text" : "text");
    const char *family = ui_str(L,i,"font",NULL);
    const char *override = local_config()->keys.value[HUD_FONT];
    int forced = ui_flag(L,i,"allow_override",1) && strcmp(override,"default");
    if (forced) family = override;
    op->scale = (float)ui_num(L,i,"scale",1);
    if (op->scale < 0.25f) op->scale = 0.25f;
    if (op->scale > 8) op->scale = 8;
    op->align = ui_align(L,ui_str(L,i,"align","left"));
    op->tracking = (float)ui_num(L,i,"tracking",0);
    op->shear_x = (float)ui_num(L,i,"shear_x",0);
    op->shear_y = (float)ui_num(L,i,"shear_y",0);
    opt_color(L,i,op->rgba);
    const char *stock = NULL;
    if (family) {
        if (!forced || !strncmp(family,"mods/",5)) op->custom = resolve_custom(L,family);
        if (!op->custom) stock = stock_font_resource(family);
    }
    if (ui_flag(L,i,"proportional",stock || op->custom)) op->flags |= SH_HUD_FLAG_PROPORTIONAL;
    if (!stock) return 1;
#ifdef SH_SCRIPT_PURE
    if (!g_load_font) { op->font = (void *)stock; return 1; }
    if (g_font_list && g_load_font) op->font = g_load_font(g_font_list,stock,1,0);
#else
    if (g_font_list && g_load_font) {
        __try {
            void *f = g_load_font(g_font_list,stock,1,0);
            if (!f || !resolve_font_info(f,NULL,NULL,NULL))
                f = g_load_font(g_font_list,"eurostileconreg",1,0);
            op->font = f;
        } __except (UI_FAULT) { op->font = NULL; }
    }
#endif
    return 1;
}

static int l_hud_text(lua_State *L)
{
    sh_hud_op op = {0};
    if (!g_painting || g_nstage >= SH_HUD_OP_MAX) return ui_bool(L, 0);
    op.kind = SH_HUD_OP_TEXT;
    op.x = (float)luaL_checknumber(L, 1);
    op.y = (float)luaL_checknumber(L, 2);
    const char *s = ui_string(L, 3);
    if (!*s || strlen(s) >= sizeof op.text || !text_options(L, 4, &op)) return ui_bool(L, 0);
    strcpy_s(op.text, sizeof op.text, s);
    if (ui_field(L,4,"shadow")) {
        int idx = lua_gettop(L);
        if (!lua_isboolean(L,idx) && !lua_istable(L,idx)) return sh_script_refuse(L,"Use a boolean or table for shadow");
        if (lua_toboolean(L,idx)) {
            if (g_nstage > SH_HUD_OP_MAX-2) return ui_bool(L,0);
            sh_hud_op shadow = op;
            shadow.x += (float)ui_num(L,idx,"x",1.5);
            shadow.y += (float)ui_num(L,idx,"y",1.5);
            if (ui_field(L,idx,"color")) {
                luaL_checktype(L,-1,LUA_TTABLE);
                parse_rgba(L,-1,shadow.rgba);
                lua_pop(L,1);
            } else {
                memset(shadow.rgba,0,sizeof shadow.rgba);
                shadow.rgba[3] = 0.65f;
            }
            g_stage[g_nstage++] = shadow;
        }
        lua_pop(L,1);
    }
    g_stage[g_nstage++] = op;
    return ui_bool(L, 1);
}

static int l_hud_measure_text(lua_State *L)
{
    sh_hud_op op = {0};
    const char *s = ui_string(L, 1);
    float w, h;
    if (!text_options(L, 2, &op)) return ui_nil(L);
    measure_family(&op,s,&w,&h);
    lua_pushnumber(L, w);
    lua_pushnumber(L, h);
    return 2;
}

static int push_player_hud(lua_State *L, void *ctx)
{
    const sh_player_hud_config *cfg = ctx ? ctx : local_config();
    static const char *const fields[] = { "theme", "crosshair", "font" };
    lua_createtable(L,0,11);
    for (int k = 0; k < HUD_KINDS; k++) {
        const char *key = cfg->keys.value[k];
        const char *id = strrchr(key,'/');
        const char *end = !strncmp(key,"mods/",5) ? strchr(key+5,'/') : NULL;
        char name[32];
        lua_pushstring(L,id ? id+1 : key); lua_setfield(L,-2,fields[k]);
        snprintf(name,sizeof name,"%s_key",fields[k]);
        lua_pushstring(L,key); lua_setfield(L,-2,name);
        snprintf(name,sizeof name,"%s_salt",fields[k]);
        if (end) lua_pushlstring(L,key+5,(size_t)(end-key-5));
        else lua_pushliteral(L,"");
        lua_setfield(L,-2,name);
    }
    lua_pushstring(L,cfg->material ? cfg->material : ""); lua_setfield(L,-2,"crosshair_material");
    lua_pushnumber(L,cfg->size); lua_setfield(L,-2,"crosshair_size");
    return 1;
}

void sh_hud_push_config(lua_State *L) { push_player_hud(L, NULL); }

static int l_ui_hud_state(lua_State *L)
{
#ifndef SH_SCRIPT_PURE
    if (!InterlockedExchange(&sample_requested,1)) {
        want_stock_hud_hook();
        sh_hud_observe_start();
    }
#endif
    return sh_hud_push_state(L);
}

static int l_hud_material(lua_State *L)
{
    lua_pushstring(L, sh_script_check_name(L, 1, "ui.hud_material", 1, NULL));
    return 1;
}

static int l_player_hud(lua_State *L) { return push_player_hud(L,NULL); }
static int l_active_player_hud(lua_State *L) { return push_player_hud(L,NULL); }

int sh_ui_queue_movie(uint64_t id, int time, int flag)
{
    if (!g_painting || g_nstage >= SH_HUD_OP_MAX) return 0;
    sh_hud_op *op = &g_stage[g_nstage++];
    memset(op, 0, sizeof *op);
    op->kind = SH_HUD_OP_MOVIE;
    op->movie = id;
    op->movie_ms = time;
    op->flags = flag;
    return 1;
}

static int l_hud_world_to_screen(lua_State *L)
{
    float world[3], sw, sh, sx = 0.0f, sy = 0.0f;
    int visible = 0, have_cam = 0;
    sh_camera_snapshot cam;
    if (lua_type(L, 1) == LUA_TTABLE) {
        sh_script_api_check_vec(L, 1, "world_to_screen", "pos", world);
    } else {
        world[0] = (float)sh_script_api_check_number(L, 1, "world_to_screen", "x");
        world[1] = (float)sh_script_api_check_number(L, 2, "world_to_screen", "y");
        world[2] = (float)sh_script_api_check_number(L, 3, "world_to_screen", "z");
    }
#ifndef SH_SCRIPT_PURE
    sh_script_camera_want_view();
#endif
    AcquireSRWLockShared(&g_hud_lock);
    sw = g_screen_w;
    sh = g_screen_h;
    if (g_test_cam.valid) {
        cam = g_test_cam;
        have_cam = 1;
    }
    ReleaseSRWLockShared(&g_hud_lock);
    if (!have_cam) have_cam = sh_script_camera_snapshot(&cam);
    if (!have_cam || !sh_script_hud_project_point(&cam, sw, sh, world, &sx, &sy, &visible)) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushnumber(L, sx);
    lua_pushnumber(L, sy);
    lua_pushboolean(L, visible);
    return 3;
}

static int l_hud_set_stock_mask(lua_State *L)
{
    ui_opts(L, 1, SH_API_PART_UI_HUD, "set_stock_mask");
    uint32_t hide = (uint32_t)ui_int(L, 1, "hide_mask", 0);
    uint32_t show = (uint32_t)ui_int(L, 1, "show_mask", 0);
    uint32_t sp_hide = (uint32_t)ui_int(L, 1, "special_hide", 0);
    uint32_t sp_show = (uint32_t)ui_int(L, 1, "special_show", 0);
    const char *owner = hud_owner_key(L);
#ifndef SH_SCRIPT_PURE
    if (hide || show || sp_hide || sp_show) {
        want_stock_hud_hook();
        if (!g_stock_hud_hooked) return ui_bool(L, 0);
    }
#endif
    AcquireSRWLockExclusive(&g_hud_lock);
    {
        sh_hud_mask_owner *ow = hud_find_owner_locked(owner, (hide || show || sp_hide || sp_show) ? 1 : 0);
        if (!ow && (hide || show || sp_hide || sp_show)) {
            ReleaseSRWLockExclusive(&g_hud_lock);
            return ui_bool(L, 0);
        }
        if (ow) {
            ow->hide = hide;
            ow->show = show;
            ow->sp_hide = sp_hide;
            ow->sp_show = sp_show;
            if (!ow->hide && !ow->show && !ow->sp_hide && !ow->sp_show) memset(ow, 0, sizeof *ow);
        }
        (void)hud_recompute_stock_masks_locked();
    }
    ReleaseSRWLockExclusive(&g_hud_lock);
    return ui_bool(L, 1);
}

static int l_hud_hide_widget(lua_State *L)
{
    const char *name = luaL_checkstring(L, 1);
    int hidden = lua_isnoneornil(L, 2) ? 1 : lua_toboolean(L, 2);
    const char *owner = hud_owner_key(L);
    uint32_t mask = 0;
    int is_special = 0;
    if (!sh_script_hud_widget_bit(name, &mask, &is_special)) {
        lua_pushboolean(L, 0);
        return 1;
    }
#ifndef SH_SCRIPT_PURE
    if (hidden) {
        want_stock_hud_hook();
        if (!g_stock_hud_hooked) return ui_bool(L, 0);
    }
#endif
    AcquireSRWLockExclusive(&g_hud_lock);
    {
        sh_hud_mask_owner *ow = hud_find_owner_locked(owner, hidden ? 1 : 0);
        if (!ow && hidden) {
            ReleaseSRWLockExclusive(&g_hud_lock);
            lua_pushboolean(L, 0);
            return 1;
        }
        if (ow) {
            if (is_special) {
                if (hidden) {
                    ow->sp_hide |= mask;
                    ow->sp_show &= ~mask;
                } else {
                    ow->sp_hide &= ~mask;
                }
            } else {
                if (hidden) {
                    ow->hide |= mask;
                    ow->show &= ~mask;
                } else {
                    ow->hide &= ~mask;
                }
            }
            if (!ow->hide && !ow->show && !ow->sp_hide && !ow->sp_show) memset(ow, 0, sizeof *ow);
        }
        (void)hud_recompute_stock_masks_locked();
    }
    ReleaseSRWLockExclusive(&g_hud_lock);
    lua_pushboolean(L, 1);
    return 1;
}

static int l_hud_stock_mask(lua_State *L)
{
    uint32_t hide = 0, show = 0, sp_hide = 0, sp_show = 0;
    sh_script_hud_stock_masks(&hide, &show, &sp_hide, &sp_show);
    lua_pushinteger(L, (lua_Integer)hide);
    lua_pushinteger(L, (lua_Integer)show);
    lua_pushinteger(L, (lua_Integer)sp_hide);
    lua_pushinteger(L, (lua_Integer)sp_show);
    return 4;
}

static int l_hud_set_native_weapon(lua_State *L)
{
    const char *owner = hud_owner_key(L);
    if (lua_isnoneornil(L, 1)) {
        AcquireSRWLockExclusive(&g_hud_lock);
        if (!g_native_weapon.owner[0] || !_stricmp(g_native_weapon.owner, owner))
            memset(&g_native_weapon, 0, sizeof g_native_weapon);
        ReleaseSRWLockExclusive(&g_hud_lock);
        return ui_bool(L, 1);
    }
    ui_opts(L, 1, SH_API_PART_UI_HUD, "set_native_weapon_hud");
    sh_hud_native_weapon nw = {0};
    nw.active = 1;
    strncpy_s(nw.owner, sizeof nw.owner, owner, _TRUNCATE);
    const char *title = ui_str(L, 1, "title", "");
    const char *primary = ui_str(L, 1, "primary_text", "");
    strncpy_s(nw.title, sizeof nw.title, title ? title : "", _TRUNCATE);
    strncpy_s(nw.primary_text, sizeof nw.primary_text, primary ? primary : "", _TRUNCATE);
    if (ui_field(L, 1, "icon")) {
        const char *mat = image_material(L, -1, "ui.set_native_weapon_hud");
        if (mat && mat[0]) strncpy_s(nw.icon, sizeof nw.icon, mat, _TRUNCATE);
        lua_pop(L, 1);
    }
    int pct = (int)(ui_num(L, 1, "bar_pct", 100.0) + 0.5);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    nw.bar_pct = pct;
    nw.uses_ammo = ui_flag(L, 1, "uses_ammo", 1);
    nw.low = ui_flag(L, 1, "low", 0);
    nw.empty = ui_flag(L, 1, "empty", 0);
    nw.infinite = ui_flag(L, 1, "infinite", 0);
#ifdef SH_SCRIPT_PURE
    if (!g_test_native_visor_ready) return ui_bool(L, 0);
#else
    want_stock_hud_hook();
    if (!g_stock_hud_hooked || !g_swf_visor_ready) return ui_bool(L, 0);
#endif
    AcquireSRWLockExclusive(&g_hud_lock);
    g_native_weapon = nw;
    ReleaseSRWLockExclusive(&g_hud_lock);
    return ui_bool(L, 1);
}

static float clamp_unit_f(double v)
{
    if (!(v == v) || v < 0.0) return 0.0f;
    if (v > 1.0) return 1.0f;
    return (float)v;
}

static int l_hud_set_native_demon(lua_State *L)
{
    const char *owner = hud_owner_key(L);
    if (lua_isnoneornil(L, 1)) {
        int was_active = 0;
        AcquireSRWLockExclusive(&g_hud_lock);
        if (!g_native_demon.owner[0] || !_stricmp(g_native_demon.owner, owner)) {
            was_active = g_native_demon.active;
            memset(&g_native_demon, 0, sizeof g_native_demon);
        }
        ReleaseSRWLockExclusive(&g_hud_lock);
        if (was_active) InterlockedExchange(&g_stock_restore_pending, 1);
        return ui_bool(L, 1);
    }
    ui_opts(L, 1, SH_API_PART_UI_HUD, "set_native_demon_hud");
    sh_hud_native_demon nd = {0};
    nd.active = 1;
    strncpy_s(nd.owner, sizeof nd.owner, owner, _TRUNCATE);
    const char *title = ui_str(L, 1, "title", "");
    const char *primary = ui_str(L, 1, "primary_text", "");
    strncpy_s(nd.title, sizeof nd.title, title ? title : "", _TRUNCATE);
    strncpy_s(nd.primary_text, sizeof nd.primary_text, primary ? primary : "", _TRUNCATE);
    if (ui_field(L, 1, "icon")) {
        const char *mat = image_material(L, -1, "ui.set_native_demon_hud");
        if (mat && mat[0]) strncpy_s(nd.icon, sizeof nd.icon, mat, _TRUNCATE);
        lua_pop(L, 1);
    }
    double hp = ui_num(L, 1, "health", 100.0);
    double max_hp = ui_num(L, 1, "max_health", hp > 1.0 ? hp : 100.0);
    if (!(hp == hp) || hp < 0.0) hp = 0.0;
    if (!(max_hp == max_hp) || max_hp < 1.0) max_hp = 1.0;
    nd.health = (float)hp;
    nd.health_frac = clamp_unit_f(hp / max_hp);
    double armor = ui_num(L, 1, "armor", 0.0);
    double max_armor = ui_num(L, 1, "max_armor", armor > 0.0 ? armor : 0.0);
    nd.armor_frac = (max_armor > 0.0) ? clamp_unit_f(armor / max_armor) : 0.0f;
    double timer_rem = ui_num(L, 1, "timer_remaining", -1.0);
    double timer_dur = ui_num(L, 1, "timer_duration", -1.0);
    if (timer_rem >= 0.0 && timer_dur > 0.0) {
        nd.has_timer = 1;
        nd.timer_remaining = (float)timer_rem;
        nd.timer_duration = (float)timer_dur;
    }
    if (ui_field(L, 1, "meter")) {
        if (lua_isnumber(L, -1)) {
            nd.has_meter = 1;
            nd.meter_frac = clamp_unit_f(lua_tonumber(L, -1));
        }
        lua_pop(L, 1);
    }
    int pct = (int)(ui_num(L, 1, "bar_pct", 100.0) + 0.5);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    nd.bar_pct = pct;
    nd.show_visor = ui_flag(L, 1, "show_visor", (nd.primary_text[0] != '\0') ? 1 : 0);
    nd.low = ui_flag(L, 1, "low", 0);
    nd.empty = ui_flag(L, 1, "empty", 0);
#ifdef SH_SCRIPT_PURE
    if (!g_test_native_visor_ready) return ui_bool(L, 0);
#else
    want_stock_hud_hook();
    if (!g_stock_hud_hooked || !g_swf_demon_ready || (nd.show_visor && !g_swf_visor_ready))
        return ui_bool(L, 0);
#endif
    AcquireSRWLockExclusive(&g_hud_lock);
    g_native_demon = nd;
    ReleaseSRWLockExclusive(&g_hud_lock);
    return ui_bool(L, 1);
}

static int l_hud_set_native_equipment(lua_State *L)
{
    const char *owner = hud_owner_key(L);
    if (lua_isnoneornil(L, 1)) {
        AcquireSRWLockExclusive(&g_hud_lock);
        if (!g_native_equipment.owner[0] || !_stricmp(g_native_equipment.owner, owner))
            memset(&g_native_equipment, 0, sizeof g_native_equipment);
        ReleaseSRWLockExclusive(&g_hud_lock);
        return ui_bool(L, 1);
    }
    ui_opts(L, 1, SH_API_PART_UI_HUD, "set_native_equipment_hud");
    sh_hud_native_equipment ne = {0};
    ne.active = 1;
    strncpy_s(ne.owner, sizeof ne.owner, owner, _TRUNCATE);
    const char *label = ui_str(L, 1, "label", "");
    strncpy_s(ne.label, sizeof ne.label, label ? label : "", _TRUNCATE);
    if (ui_field(L, 1, "icon")) {
        const char *mat = image_material(L, -1, "ui.set_native_equipment_hud");
        if (mat && mat[0]) strncpy_s(ne.icon, sizeof ne.icon, mat, _TRUNCATE);
        lua_pop(L, 1);
    }
    ne.progress = clamp_unit_f(ui_num(L, 1, "progress", 1.0));
    ne.charges = (int)ui_int(L, 1, "charges", ne.progress >= 1.0f ? 1 : 0);
    ne.max_charges = (int)ui_int(L, 1, "max_charges", 1);
    if (ne.max_charges < 1) ne.max_charges = 1;
    ne.ready = ui_flag(L, 1, "ready", ne.progress >= 0.999f || ne.charges > 0);
#ifdef SH_SCRIPT_PURE
    if (!g_test_native_visor_ready) return ui_bool(L, 0);
#else
    want_stock_hud_hook();
    if (!g_stock_hud_hooked || !g_swf_quick_ready) return ui_bool(L, 0);
#endif
    AcquireSRWLockExclusive(&g_hud_lock);
    g_native_equipment = ne;
    ReleaseSRWLockExclusive(&g_hud_lock);
    return ui_bool(L, 1);
}

static int infer_transmission_face(const char *face_opt, const char *speaker)
{
    if (face_opt && face_opt[0]) {
        if (!_stricmp(face_opt, "none")) return 0;
        if (!_stricmp(face_opt, "samuel")) return 1;
        if (!_stricmp(face_opt, "vega")) return 2;
        if (!_stricmp(face_opt, "olivia")) return 3;
        if (!_stricmp(face_opt, "doomguy")) return 4;
        if (!_stricmp(face_opt, "scientist")) return 5;
        return -1;
    }
    if (speaker && speaker[0]) {
        char low[128];
        size_t i;
        strncpy_s(low, sizeof low, speaker, _TRUNCATE);
        for (i = 0; low[i]; i++) if (low[i] >= 'A' && low[i] <= 'Z') low[i] = (char)(low[i] - 'A' + 'a');
        if (strstr(low, "vega")) return 2;
        if (strstr(low, "samuel") || strstr(low, "hayden")) return 1;
        if (strstr(low, "olivia") || strstr(low, "pierce")) return 3;
        if (strstr(low, "doomguy") || strstr(low, "slayer") || strstr(low, "marine")) return 4;
        if (strstr(low, "scientist") || strstr(low, "uac") || strstr(low, "log") || strstr(low, "chronicler")) return 5;
    }
    return 0;
}

static int count_nonspace_words(const char *s)
{
    int words = 0, in_word = 0;
    if (!s) return 0;
    for (; *s; s++) {
        if (*s == ' ') {
            in_word = 0;
        } else if (!in_word) {
            in_word = 1;
            words++;
        }
    }
    return words;
}

#ifndef SH_SCRIPT_PURE
static int enqueue_live_coop_transmission(const char *speaker, const char *text, double duration_s,
                                          int face, int dec_mode, int intro, int encrypted, int replace);
#endif

static int l_hud_set_native_prompt(lua_State *L)
{
    const char *owner = hud_owner_key(L);
    if (lua_isnoneornil(L, 1)) {
        AcquireSRWLockExclusive(&g_hud_lock);
        if (!g_native_prompt.owner[0] || !_stricmp(g_native_prompt.owner, owner))
            memset(&g_native_prompt, 0, sizeof g_native_prompt);
        ReleaseSRWLockExclusive(&g_hud_lock);
        return ui_bool(L, 1);
    }
    ui_opts(L, 1, SH_API_PART_UI_HUD, "set_native_prompt_hud");
    const char *text = ui_str(L, 1, "text", "");
    if (!text || !text[0]) {
        AcquireSRWLockExclusive(&g_hud_lock);
        if (!g_native_prompt.owner[0] || !_stricmp(g_native_prompt.owner, owner))
            memset(&g_native_prompt, 0, sizeof g_native_prompt);
        ReleaseSRWLockExclusive(&g_hud_lock);
        return ui_bool(L, 1);
    }
    sh_hud_native_prompt np = {0};
    np.active = 1;
    strncpy_s(np.owner, sizeof np.owner, owner, _TRUNCATE);
    strncpy_s(np.text, sizeof np.text, text, _TRUNCATE);
    const char *bind_txt = ui_str(L, 1, "bind_text", "[USE]");
    strncpy_s(np.bind_text, sizeof np.bind_text, bind_txt ? bind_txt : "[USE]", _TRUNCATE);
    if (ui_field(L, 1, "progress")) {
        if (lua_isnumber(L, -1)) {
            double pv = lua_tonumber(L, -1);
            if (pv > 0.0) {
                np.has_progress = 1;
                np.progress = clamp_unit_f(pv);
            }
        }
        lua_pop(L, 1);
    }
#ifdef SH_SCRIPT_PURE
    if (!g_test_native_visor_ready) return ui_bool(L, 0);
#else
    want_stock_hud_hook();
    if (!g_stock_hud_hooked || !g_swf_coop_ready) return ui_bool(L, 0);
#endif
    AcquireSRWLockExclusive(&g_hud_lock);
    g_native_prompt = np;
    ReleaseSRWLockExclusive(&g_hud_lock);
    return ui_bool(L, 1);
}

static int l_hud_queue_native_transmission(lua_State *L)
{
    if (lua_isnoneornil(L, 1)) return ui_bool(L, 0);
    luaL_checktype(L, 1, LUA_TTABLE);
    ui_opts(L, 1, SH_API_PART_UI_HUD, "queue_native_transmission");
    const char *text = ui_str(L, 1, "text", "");
    const char *speaker = ui_str(L, 1, "speaker", "");
    const char *face_str = ui_str(L, 1, "face", NULL);
    const char *mode_str = ui_str(L, 1, "decryption_mode", "word");
    double dur = ui_num(L, 1, "duration", 4.5);
    int intro = ui_flag(L, 1, "intro", 0);
    int encrypted = ui_flag(L, 1, "encrypted", 0);
    int replace = ui_flag(L, 1, "replace", 1);
    int face, dec_mode = 1;
    if (!text || !text[0]) return ui_bool(L, 0);
    if (!(dur == dur) || dur < 0.25 || dur > 120.0)
        return sh_script_refuse(L, "queue_native_transmission needs a duration between 0.25 and 120 seconds");
    face = infer_transmission_face(face_str, speaker);
    if (face < 0)
        return sh_script_refuse(L, "Choose face none, samuel, vega, olivia, doomguy or scientist");
    if (mode_str && mode_str[0]) {
        if (!_stricmp(mode_str, "letter")) dec_mode = 0;
        else if (!_stricmp(mode_str, "word")) dec_mode = 1;
        else if (!_stricmp(mode_str, "sentence")) dec_mode = 2;
        else return sh_script_refuse(L, "Choose decryption_mode letter, word or sentence");
    }
#ifdef SH_SCRIPT_PURE
    (void)dec_mode; (void)intro; (void)encrypted; (void)replace;
    if (!g_test_native_visor_ready) return ui_bool(L, 0);
    AcquireSRWLockExclusive(&g_hud_lock);
    g_test_transmission_count++;
    g_test_transmission_face = face;
    g_test_transmission_duration = (float)dur;
    strncpy_s(g_test_transmission_speaker, sizeof g_test_transmission_speaker, speaker ? speaker : "", _TRUNCATE);
    strncpy_s(g_test_transmission_text, sizeof g_test_transmission_text, text, _TRUNCATE);
    ReleaseSRWLockExclusive(&g_hud_lock);
    return ui_bool(L, 1);
#else
    want_stock_hud_hook();
    return ui_bool(L, enqueue_live_coop_transmission(speaker ? speaker : "", text, dur,
                                                     face, dec_mode, intro, encrypted, replace));
#endif
}

static int l_hud_set_cursor(lua_State *L)
{
    int enabled;
    if (!lua_isboolean(L, 1))
        sh_script_refuse(L, "\"set_cursor\" needs true or false");
    enabled = lua_toboolean(L, 1);
    InterlockedExchange(&g_cursor_enabled, enabled ? 1 : 0);
#ifndef SH_SCRIPT_PURE
    if (enabled) want_cursor_hooks();
    if (enabled && !g_cursor_hooked) {
        InterlockedExchange(&g_cursor_enabled, 0);
        return ui_bool(L, 0);
    }
#endif
    return ui_bool(L, 1);
}

static int l_hud_cursor(lua_State *L)
{
    float x = 0.0f, y = 0.0f;
    int active = sh_script_hud_cursor_enabled();
#ifndef SH_SCRIPT_PURE
    if (!engine_read_cursor(&x, &y)) {
        AcquireSRWLockShared(&g_hud_lock);
        x = g_test_cursor_x;
        y = g_test_cursor_y;
        ReleaseSRWLockShared(&g_hud_lock);
    }
#else
    AcquireSRWLockShared(&g_hud_lock);
    x = g_test_cursor_x;
    y = g_test_cursor_y;
    ReleaseSRWLockShared(&g_hud_lock);
#endif
    lua_pushnumber(L, x);
    lua_pushnumber(L, y);
    lua_pushboolean(L, active);
    return 3;
}

static int push_hud_ctx(lua_State *L, void *ctx)
{
    float sw, sh;
    (void)ctx;
    AcquireSRWLockShared(&g_hud_lock);
    sw = g_screen_w;
    sh = g_screen_h;
    ReleaseSRWLockShared(&g_hud_lock);
    lua_newtable(L);
    lua_pushnumber(L, sw); lua_setfield(L, -2, "width");
    lua_pushnumber(L, sh); lua_setfield(L, -2, "height");
    sh_script_api_fill(L, SH_API_NS_HUD);
    sh_hud_push_layers(L);
    return 1;
}

static void push_d3d_line(const float a[3], const float b[3], const float rgba[4], int depth_test)
{
    sh_draw3d_line *l;
    if (g_nd3d_stage >= SH_DRAW3D_MAX) return;
    l = &g_d3d_stage[g_nd3d_stage++];
    memcpy(l->a, a, sizeof l->a);
    memcpy(l->b, b, sizeof l->b);
    memcpy(l->rgba, rgba, sizeof l->rgba);
    l->depth_test = depth_test;
}

static int l_draw3d_line(lua_State *L)
{
    if (!g_painting || g_nd3d_stage > SH_DRAW3D_MAX - 1) return ui_bool(L, 0);
    float a[3], b[3], c[4];
    int depth;
    sh_script_api_check_vec(L, 1, "draw3d.line", "from", a);
    sh_script_api_check_vec(L, 2, "draw3d.line", "to", b);
    parse_rgba(L, 3, c);
    depth = lua_isnoneornil(L, 4) ? 1 : lua_toboolean(L, 4);
    push_d3d_line(a, b, c, depth);
    return ui_bool(L, 1);
}

static int l_draw3d_box(lua_State *L)
{
    if (!g_painting || g_nd3d_stage > SH_DRAW3D_MAX - 12) return ui_bool(L, 0);
    float center[3], half[3], c[4];
    float v[8][3];
    static const int edges[12][2] = {
        {0,1},{1,3},{3,2},{2,0}, {4,5},{5,7},{7,6},{6,4}, {0,4},{1,5},{2,6},{3,7}
    };
    int i, depth;
    sh_script_api_check_vec(L, 1, "draw3d.box", "center", center);
    sh_script_api_check_vec(L, 2, "draw3d.box", "half_extents", half);
    parse_rgba(L, 3, c);
    depth = lua_isnoneornil(L, 4) ? 1 : lua_toboolean(L, 4);
    for (i = 0; i < 8; i++) {
        v[i][0] = center[0] + ((i & 1) ? half[0] : -half[0]);
        v[i][1] = center[1] + ((i & 2) ? half[1] : -half[1]);
        v[i][2] = center[2] + ((i & 4) ? half[2] : -half[2]);
    }
    for (i = 0; i < 12; i++) push_d3d_line(v[edges[i][0]], v[edges[i][1]], c, depth);
    return ui_bool(L, 1);
}

static int l_draw3d_sphere(lua_State *L)
{
    if (!g_painting || g_nd3d_stage >= SH_DRAW3D_MAX) return ui_bool(L, 0);
    float center[3], c[4];
    float r = (float)luaL_checknumber(L, 2);
    ui_opts(L, 3, SH_API_PART_RENDER_HUD, "sphere");
    int segs = (int)ui_int(L, 3, "segments", 16);
    int i, depth;
    const double two_pi = 6.28318530717958647692;
    sh_script_api_check_vec(L, 1, "draw3d.sphere", "center", center);
    opt_color(L, 3, c);
    depth = ui_flag(L, 3, "depth_test", 1);
    if (!(r > 0)) return ui_bool(L, 0);
    if (segs < 6) segs = 6;
    if (segs > 48) segs = 48;
    if (g_nd3d_stage > SH_DRAW3D_MAX - 3 * segs) return ui_bool(L, 0);
    for (i = 0; i < segs; i++) {
        double a0 = two_pi * (double)i / (double)segs;
        double a1 = two_pi * (double)(i + 1) / (double)segs;
        float c0 = (float)cos(a0) * r, s0 = (float)sin(a0) * r;
        float c1 = (float)cos(a1) * r, s1 = (float)sin(a1) * r;
        float p0[3], p1[3];
        /* XY ring */
        p0[0] = center[0] + c0; p0[1] = center[1] + s0; p0[2] = center[2];
        p1[0] = center[0] + c1; p1[1] = center[1] + s1; p1[2] = center[2];
        push_d3d_line(p0, p1, c, depth);
        /* XZ ring */
        p0[0] = center[0] + c0; p0[1] = center[1]; p0[2] = center[2] + s0;
        p1[0] = center[0] + c1; p1[1] = center[1]; p1[2] = center[2] + s1;
        push_d3d_line(p0, p1, c, depth);
        /* YZ ring */
        p0[0] = center[0]; p0[1] = center[1] + c0; p0[2] = center[2] + s0;
        p1[0] = center[0]; p1[1] = center[1] + c1; p1[2] = center[2] + s1;
        push_d3d_line(p0, p1, c, depth);
    }
    return ui_bool(L, 1);
}

static int l_draw3d_arrow(lua_State *L)
{
    if (!g_painting || g_nd3d_stage > SH_DRAW3D_MAX - 3) return ui_bool(L, 0);
    float a[3], b[3], c[4], dir[3], side[3], up[3], head[3], len;
    int depth;
    sh_script_api_check_vec(L, 1, "draw3d.arrow", "from", a);
    sh_script_api_check_vec(L, 2, "draw3d.arrow", "to", b);
    parse_rgba(L, 3, c);
    depth = lua_isnoneornil(L, 4) ? 1 : lua_toboolean(L, 4);
    push_d3d_line(a, b, c, depth);
    dir[0] = b[0] - a[0]; dir[1] = b[1] - a[1]; dir[2] = b[2] - a[2];
    len = sqrtf(dir[0]*dir[0] + dir[1]*dir[1] + dir[2]*dir[2]);
    if (len > 1e-4f) {
        float h = len * 0.2f;
        if (h > 0.35f) h = 0.35f;
        dir[0] /= len; dir[1] /= len; dir[2] /= len;
        up[0] = 0.0f; up[1] = 0.0f; up[2] = (fabsf(dir[2]) < 0.9f) ? 1.0f : 0.0f;
        if (up[2] == 0.0f) up[0] = 1.0f;
        side[0] = dir[1]*up[2] - dir[2]*up[1];
        side[1] = dir[2]*up[0] - dir[0]*up[2];
        side[2] = dir[0]*up[1] - dir[1]*up[0];
        head[0] = b[0] - dir[0]*h + side[0]*h*0.5f;
        head[1] = b[1] - dir[1]*h + side[1]*h*0.5f;
        head[2] = b[2] - dir[2]*h + side[2]*h*0.5f;
        push_d3d_line(b, head, c, depth);
        head[0] = b[0] - dir[0]*h - side[0]*h*0.5f;
        head[1] = b[1] - dir[1]*h - side[1]*h*0.5f;
        head[2] = b[2] - dir[2]*h - side[2]*h*0.5f;
        push_d3d_line(b, head, c, depth);
    }
    return ui_bool(L, 1);
}

/* The built-in relay owns a separate mask claim. Clearing it leaves every
 * script's widget claims intact. Minimal falls back to native vitals
 * and ammo until a local sample is available. */
static void player_hud_changed(const sh_player_hud_config *cfg)
{
    const char *theme = cfg->keys.value[HUD_THEME], *cross = cfg->keys.value[HUD_CROSS];
    int hidden = !strcmp(theme,"hidden"), minimal = !strcmp(theme,"minimal");
    uint32_t mask = hidden ? 0x7fffffffu : minimal ? 0x7ff77ff4u : 0;
    if (strcmp(cross,"default")) mask |= 8;
#ifndef SH_SCRIPT_PURE
    if (mask) want_stock_hud_hook();
#endif
    AcquireSRWLockExclusive(&g_hud_lock);
    sh_hud_mask_owner *owner = hud_find_owner_locked("@hud", mask != 0);
    if (owner) {
        owner->hide = mask;
        owner->sp_hide = hidden || minimal ? 0x7ffu : 0;
        if (!mask) memset(owner,0,sizeof *owner);
        hud_recompute_stock_masks_locked();
    }
    ReleaseSRWLockExclusive(&g_hud_lock);
    previous_keys = cfg->keys;
    if (sh_script_hook_active(SH_SCRIPT_HOOK_PLAYER_HUD_CHANGED))
        sh_script_hook_dispatch(SH_SCRIPT_HOOK_PLAYER_HUD_CHANGED,push_player_hud,NULL,(void *)cfg);
}

static void player_reticle(const sh_player_hud_config *cfg)
{
    const char *key = cfg->keys.value[HUD_CROSS];
    if (!strcmp(key,"default") || !strcmp(key,"hidden") || g_nstage >= SH_HUD_OP_MAX) return;
    float x, y;
    AcquireSRWLockShared(&g_hud_lock);
    x = g_screen_w*0.5f; y = g_screen_h*0.5f;
    ReleaseSRWLockShared(&g_hud_lock);
    const float white[4] = {1,1,1,1};
    if (!strcmp(key,"dot")) push_rect_op(x-2,y-2,4,4,white);
    else if (!strcmp(key,"cross")) {
        push_rect_op(x-8,y-1,16,2,white);
        push_rect_op(x-1,y-8,2,16,white);
    } else if (!strcmp(key,"chevron")) {
        for (int side = -1; side <= 1 && g_nstage < SH_HUD_OP_MAX; side += 2) {
            sh_hud_op op = {0};
            op.kind = SH_HUD_OP_LINE; op.scale = 2;
            op.x = x; op.y = y-4; op.w = x+side*8; op.h = y+4;
            memcpy(op.rgba,white,sizeof white);
            g_stage[g_nstage++] = op;
        }
    } else {
        sh_hud_op op = {0};
        memcpy(op.rgba,white,sizeof white);
        if (!strcmp(key,"circle")) {
            op.kind = SH_HUD_OP_CIRCLE; op.x = x; op.y = y;
            op.w = 8; op.scale = 2; op.segments = 24;
        } else {
            if (!cfg->material || !*cfg->material || strlen(cfg->material) >= sizeof op.text) return;
            op.kind = SH_HUD_OP_IMAGE; op.s2 = op.t2 = 1;
            op.w = op.h = cfg->size;
            op.x = x-op.w*0.5f; op.y = y-op.h*0.5f;
            strcpy_s(op.text,sizeof op.text,cfg->material);
        }
        g_stage[g_nstage++] = op;
    }
}

/* Without a kit publisher the built-in node can run on an empty map. */
static void compact_numbers(const sh_hud_state *s)
{
    float w, h;
    AcquireSRWLockShared(&g_hud_lock);
    w = g_screen_w; h = g_screen_h;
    ReleaseSRWLockShared(&g_hud_lock);
    float scale = fminf(w/1280,h/720);
    for (int ammo=0; ammo<=1 && g_nstage<SH_HUD_OP_MAX; ammo++) {
        if (ammo && !s->stock_weapon.uses_ammo) break;
        sh_hud_op op = {0};
        op.kind = SH_HUD_OP_TEXT;
        op.scale = 1.5f * scale;
        op.align = ammo;
        op.x = w/2 + (ammo ? 610 : -610)*scale;
        op.y = h-55*scale;
        op.rgba[0]=.34f; op.rgba[1]=.84f; op.rgba[2]=.98f; op.rgba[3]=1;
        if (!ammo) snprintf(op.text,sizeof op.text,"%.0f  %.0f",s->vitals.health,s->vitals.armor);
        else if (s->stock_weapon.infinite) strcpy_s(op.text,sizeof op.text,"INF");
        else snprintf(op.text,sizeof op.text,"%d",s->stock_weapon.count);
        g_stage[g_nstage++] = op;
    }
}

void sh_script_hud_tick(void)
{
    const sh_player_hud_config *cfg = local_config();
    int minimal = !strcmp(cfg->keys.value[HUD_THEME],"minimal");
#ifndef SH_SCRIPT_PURE
    InterlockedExchange64(&g_last_hud_tick_ms, (LONG64)GetTickCount64());
    if (minimal || !strcmp(cfg->keys.value[HUD_THEME],"hidden") ||
        sh_script_hook_active(SH_SCRIPT_HOOK_HUD_EVENT) || sh_script_hook_active(SH_SCRIPT_HOOK_HUD_COLLECT)) {
        InterlockedExchange(&sample_requested,1);
        want_stock_hud_hook();
        sh_hud_observe_start();
    }
#endif
    if (memcmp(&previous_keys,&cfg->keys,sizeof previous_keys)) player_hud_changed(cfg);
    sh_hud_begin_paint();
    const sh_hud_state *compact = minimal ? sh_hud_current() : NULL;
    if (minimal) {
        AcquireSRWLockExclusive(&g_hud_lock);
        sh_hud_mask_owner *owner = hud_find_owner_locked("@hud",0);
        if (owner && (owner->hide & 3) != (compact ? 3u : 0u)) {
            owner->hide = (owner->hide & ~3u) | (compact ? 3u : 0u);
            hud_recompute_stock_masks_locked();
        }
        ReleaseSRWLockExclusive(&g_hud_lock);
    }
    int paint = sh_script_hook_active(SH_SCRIPT_HOOK_HUD_PAINT);
    const char *key = cfg->keys.value[HUD_CROSS];
    int hidden = !strcmp(cfg->keys.value[HUD_THEME], "hidden");
    int reticle = !hidden && strcmp(key,"default") && strcmp(key,"hidden");
    if (paint || reticle || compact) {
#ifndef SH_SCRIPT_PURE
        if (reticle || compact) want_hud_hook();
#endif
        g_nstage = 0;
        g_nd3d_stage = 0;
        if (paint) {
            g_painting = 1;
            sh_script_hook_dispatch(SH_SCRIPT_HOOK_HUD_PAINT, push_hud_ctx, NULL, NULL);
            g_painting = 0;
        }
        if (hidden) g_nstage = 0;
        if (compact && !sh_hud_kit_present()) compact_numbers(compact);
        if (reticle) player_reticle(cfg);
        AcquireSRWLockExclusive(&g_hud_lock);
        g_nfront = g_nstage;
        if (g_nfront > 0) memcpy(g_front, g_stage, (size_t)g_nfront * sizeof(sh_hud_op));
        ReleaseSRWLockExclusive(&g_hud_lock);
    } else if (g_nfront) {
        AcquireSRWLockExclusive(&g_hud_lock);
        g_nfront = 0;
        ReleaseSRWLockExclusive(&g_hud_lock);
    }
#ifndef SH_SCRIPT_PURE
    if (g_nd3d_stage > 0) {
        void *pw = sh_nav_preview_ready() ? play_render_world() : NULL;
        if (pw) {
            int i;
            sh_nav_preview_play_begin(pw);
            for (i = 0; i < g_nd3d_stage; i++) {
                sh_nav_preview_play_add_line(g_d3d_stage[i].a, g_d3d_stage[i].b,
                                             g_d3d_stage[i].rgba, g_d3d_stage[i].depth_test);
            }
            sh_nav_preview_play_publish();
            if (g_nd3d_front) {
                AcquireSRWLockExclusive(&g_hud_lock);
                g_nd3d_front = 0;
                ReleaseSRWLockExclusive(&g_hud_lock);
            }
        } else {
            want_hud_hook();
            sh_script_camera_want_view();
            AcquireSRWLockExclusive(&g_hud_lock);
            g_nd3d_front = g_nd3d_stage;
            memcpy(g_d3d_front, g_d3d_stage, (size_t)g_nd3d_front * sizeof(sh_draw3d_line));
            ReleaseSRWLockExclusive(&g_hud_lock);
        }
        g_nd3d_stage = 0;
    } else {
        sh_nav_preview_play_clear();
        if (g_nd3d_front) {
            AcquireSRWLockExclusive(&g_hud_lock);
            g_nd3d_front = 0;
            ReleaseSRWLockExclusive(&g_hud_lock);
        }
    }
#endif
}

typedef struct {
    uint32_t player;
    char name[48];
    int active, timer, slot;
} hud_text;

static void hud_remove(hud_text *h)
{
    const sh_script_engine *e = sh_script_api_engine();
    if (h->active && e->resolve && e->hud_text) {
        void *player = e->resolve(h->player);
        if (player && player == sh_script_api_local_player())
            e->hud_text(player, h->name, h->slot, "", NULL);
    }
    h->active = 0;
}

static int hud_close(lua_State *L)
{
    hud_remove((hud_text *)lua_touserdata(L, 1));
    return 0;
}

static int hud_expire(lua_State *L)
{
    hud_text *h = (hud_text *)lua_touserdata(L, lua_upvalueindex(1));
    h->timer = 0;
    hud_remove(h);
    lua_pushnil(L);
    lua_seti(L, lua_upvalueindex(2), lua_tointeger(L, lua_upvalueindex(3)));
    return 0;
}

static int l_show_text(lua_State *L)
{
    const char *call = "ui.show_text";
    const sh_script_engine *e = sh_script_api_engine();
    void *player = sh_script_api_entity(L, 1, call, NULL);
    const char *place = sh_script_api_check_text(L, 2, call, "the place on screen", SH_SCRIPT_TEXT_ANY);
    const char *text = lua_type(L, 3) == LUA_TSTRING && lua_rawlen(L, 3) == 0 ? "" :
                       sh_script_api_check_text(L, 3, call, "the text to show", SH_SCRIPT_TEXT_ANY);
    int slot = !strcmp(place, "top left") ? 0 : !strcmp(place, "top right") ? 1 : !strcmp(place, "bottom") ? 2 : -1;
    int table, entry, ok;
    lua_Integer key;
    uint32_t id;
    double seconds = 0;
    float rgba[4] = { 1, 1, 1, 1 };
    hud_text *h;

    if (slot < 0) return sh_script_refuse(L, "\"%s\" takes \"top left\", \"top right\" or \"bottom\" as its place", call);
    if (!lua_isnoneornil(L, 4)) read_colour(L, 4, call, "the text colour", rgba, 0);
    if (sh_script_api_opt_number(L, 5, call, "the seconds to show the text", &seconds) &&
        !(seconds >= 0 && seconds <= 1e9)) return sh_script_refuse(L, "\"%s\" needs a time of 0 to 1000000000 seconds", call);
    if (player && sh_script_api_kind(player) != SH_SCRIPT_KIND_PLAYER)
        return sh_script_refuse(L, "\"%s\" needs a player as its first value", call);
    if (!player || player != sh_script_api_local_player() || !e->spawn_id ||
        (id = e->spawn_id(player)) == SH_SCRIPT_SPAWN_ID_NONE) {
        lua_pushboolean(L, 0);
        return 1;
    }
    key = (lua_Integer)id * 3 + slot;
    luaL_getsubtable(L, LUA_REGISTRYINDEX, "sh.sdk.playerText");
    table = lua_gettop(L);
    lua_geti(L, table, key);
    h = (hud_text *)lua_touserdata(L, -1);
    if (!text[0]) {
        if (h) {
            shs_cancel_timer(L, h->timer);
            hud_remove(h);
            lua_pushnil(L);
            lua_seti(L, table, key);
        }
        lua_pushboolean(L, 1);
        return 1;
    }
    if (!h) {
        lua_pop(L, 1);
        h = (hud_text *)lua_newuserdatauv(L, sizeof *h, 0);
        memset(h, 0, sizeof *h);
        h->player = id;
        h->slot = slot;
        snprintf(h->name, sizeof h->name, "smp_%s_text_%d", sh_script_salt(L), slot);
        if (luaL_newmetatable(L, "sh.sdk.hudText")) {
            lua_pushcfunction(L, hud_close);
            lua_setfield(L, -2, "__gc");
        }
        lua_setmetatable(L, -2);
        lua_pushvalue(L, -1);
        lua_seti(L, table, key);
    }
    entry = lua_gettop(L);
    ok = e->hud_text && e->hud_text(player, h->name, slot, text, rgba);
    if (ok) h->active = 1;
    shs_cancel_timer(L, h->timer);
    h->timer = 0;
    if (!ok) {
        hud_remove(h);
        lua_pushnil(L);
        lua_seti(L, table, key);
    } else if (seconds > 0) {
        lua_pushvalue(L, entry);
        lua_pushvalue(L, table);
        lua_pushinteger(L, key);
        lua_pushcclosure(L, hud_expire, 3);
        h->timer = shs_after(L, seconds, lua_gettop(L));
    }
    lua_pushboolean(L, ok);
    return 1;
}

#include "script_api_ui_hud.gen.h"
#include "script_api_render_hud.gen.h"

void sh_script_hud_register(void)
{
    if (g_hud_registered) return;
    g_hud_registered = 1;
    sh_script_api_add_rows(k_api_render_hud, K_API_RENDER_HUD_COUNT);
    sh_script_api_add_rows(k_api_ui_hud, K_API_UI_HUD_COUNT);
    sh_script_api_add_closer(sh_script_hud_reset);
    sh_script_api_add_mod_closer(sh_script_hud_clear_owner);
    sh_script_api_add_ticker(sh_script_hud_tick);
}

/* ============================================================ engine side */
#ifndef SH_SCRIPT_PURE

typedef void (*debug_hud_render_fn)(void *debug_hud, void *gui);
typedef void (*draw_stretch_pic_fn)(void *gui, float x, float y, float z, float w, float h,
                                    float s1, float t1, float s2, float t2, void *mat);
typedef void (*draw_stretch_pic_quad_fn)(void *gui, const float v0[4], const float v1[4],
                                         const float v2[4], const float v3[4], void *mat, float z);
typedef sh_hud_draw_vert *(*alloc_tris_fn)(void *gui, int num_verts, const uint16_t *indices,
                                           int num_indices, void *mat);
typedef void (*draw_small_str_fn)(void *gui, float x, float y, const char *text,
                                  const float rgba[4], unsigned char force_color, float scale);
typedef const sh_hud_glyph_info *(*font_get_glyph_fn)(void *font, uint32_t ch);
typedef void (*player_hud_update_fn)(void *hud, void *render_state);
typedef unsigned char (*player_bool_fn)(void *player);
typedef void *(*menu_screen_by_index_fn)(void *mgr, int index);
typedef void *(*swf_nested_fn)(void *sprite, void *out_val, const char *c1, const char *c2,
                               const char *c3, const char *c4, const char *c5, const char *c6);
typedef void *(*swf_inst_fn)(void *swf_val);
typedef void (*swf_set_text_fn)(void *text_inst, const char *str);
typedef void (*swf_dtor_fn)(void *swf_val);
typedef void (*swf_vis_fn)(void *sprite, char visible, char update);
typedef unsigned char (*swf_resolve_fn)(void *widget);
typedef void (*coop_add_trans_fn)(void *screen, const void *msg);
typedef void (*idstr_ctor_fn)(void *str, const char *cstr);
typedef void (*idstr_dtor_fn)(void *str);
typedef void (*swf_observe_fn)(void *obj);

static debug_hud_render_fn      g_orig_hud_render;
static draw_stretch_pic_fn      g_fn_stretch_pic;
static draw_stretch_pic_quad_fn g_fn_stretch_pic_quad;
static alloc_tris_fn            g_fn_alloc_tris;
static draw_small_str_fn        g_fn_small_str;
static font_get_glyph_fn        g_fn_get_glyph;
static player_hud_update_fn     g_fn_hud_internal_update;
static player_bool_fn           g_fn_is_in_game_menu;
static player_bool_fn           g_fn_should_show_cursor;
static menu_screen_by_index_fn  g_fn_menu_screen_by_index;
static swf_nested_fn            g_fn_swf_nested;
static swf_inst_fn              g_fn_swf_text_inst;
static swf_set_text_fn          g_fn_swf_set_text;
static swf_dtor_fn              g_fn_swf_val_dtor;
static swf_vis_fn               g_fn_swf_set_vis;
static swf_resolve_fn           g_fn_swf_widget_resolve;
static coop_add_trans_fn        g_fn_coop_add_transmission;
static idstr_ctor_fn            g_fn_idstr_ctor;
static idstr_dtor_fn            g_fn_idstr_dtor;
static const uint8_t           *g_hud_module_base;
static sh_site_patch            g_patch_weapon_widget;
static sh_site_patch            g_patch_mp_quick_widget;
static sh_site_patch            g_patch_bottom_left_screen;
static sh_site_patch            g_patch_coop_screen;
static sh_site_patch            g_patch_coop_left_screen;
static sh_site_patch            g_patch_hud_screen;
static sh_site_patch            g_patch_player_view_pos;
static __declspec(thread) int   t_in_hud_screen_update;
typedef void (*player_get_view_pos_fn)(void *player, float *out_origin, float *out_axis);

static void **g_debug_hud_ptr_addr;
static void  *g_expected_hud_render;
static void **g_common_ptr_addr;
static void **g_default_font_addr;
static float *g_small_char_w_addr;
static float *g_small_char_h_addr;
static float *g_font_scale_addr;

static void *g_tramp_hud_update;
static void *g_tramp_in_game_menu;
static void *g_tramp_show_cursor;
static void **g_shell_ptr_slot;
static int   g_hud_vtable_hooked;



/* Render-thread scratch buffers (single consumer inside detour_debug_hud_render). */
static sh_hud_op      g_render_ops[SH_HUD_OP_MAX];
static sh_draw3d_line g_render_d3d[SH_DRAW3D_MAX];

static int av_only(unsigned long code)
{
    return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

static void *play_render_world(void)
{
    const uint8_t *game = (const uint8_t *)sh_entity_gamemgr();
    void *rw = NULL;
    if (!game) return NULL;
    __try {
        rw = *(void *const *)(game + SH_HUD_GAME_RENDER_WORLD_OFF);
    } __except (av_only(GetExceptionCode())) {
        rw = NULL;
    }
    return rw;
}

static int engine_read_cursor(float *out_x, float *out_y)
{
    int32_t cx = 0, cy = 0;
    float sw, sh, rw, rh;
    if (!g_common_ptr_addr || !out_x || !out_y) return 0;
    __try {
        void *common = *g_common_ptr_addr;
        const uint8_t *cur;
        if (!common) return 0;
        cur = (const uint8_t *)common + SH_HUD_COMMON_CURSOR_OFF;
        cx = *(const int32_t *)(cur + SH_HUD_CURSOR_X_OFF);
        cy = *(const int32_t *)(cur + SH_HUD_CURSOR_Y_OFF);
    } __except (av_only(GetExceptionCode())) {
        return 0;
    }
    AcquireSRWLockShared(&g_hud_lock);
    sw = g_screen_w;
    sh = g_screen_h;
    rw = g_render_w;
    rh = g_render_h;
    ReleaseSRWLockShared(&g_hud_lock);
    if (rw > 1.0f && rh > 1.0f) {
        *out_x = (float)cx * (sw / rw);
        *out_y = (float)cy * (sh / rh);
    } else {
        *out_x = (float)cx;
        *out_y = (float)cy;
    }
    return 1;
}

static void engine_font_char_size(float *out_w, float *out_h)
{
    float w = 8.0f, h = 16.0f;
    __try {
        if (g_small_char_w_addr && *g_small_char_w_addr > 0.5f && *g_small_char_w_addr < 256.0f)
            w = *g_small_char_w_addr;
        if (g_small_char_h_addr && *g_small_char_h_addr > 0.5f && *g_small_char_h_addr < 256.0f)
            h = *g_small_char_h_addr;
    } __except (av_only(GetExceptionCode())) {
        w = 8.0f; h = 16.0f;
    }
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
}

static void *resolve_font_info(void *font, void **out_mat, float *out_inv_w, float *out_inv_h)
{
    const uint8_t *f = (const uint8_t *)font;
    const uint8_t *fi;
    int depth;
    for (depth = 0; depth < 8 && f; depth++) {
        void *alias = *(void *const *)(f + 0x38u);
        if (!alias) break;
        f = (const uint8_t *)alias;
    }
    if (!f) return NULL;
    fi = *(const uint8_t *const *)(f + 0x40u);
    if (!fi) return NULL;
    {
        void *mat = *(void *const *)(fi + 0x00u);
        int16_t iw = *(const int16_t *)(fi + 0x18u);
        int16_t ih = *(const int16_t *)(fi + 0x1Au);
        if (!mat || iw <= 0 || ih <= 0) return NULL;
        if (out_mat) *out_mat = mat;
        if (out_inv_w) *out_inv_w = 1.0f / (float)iw;
        if (out_inv_h) *out_inv_h = 1.0f / (float)ih;
    }
    return (void *)fi;
}

static float engine_font_scale(void)
{
    float fs = 0.0f;
    if (g_font_scale_addr) {
        fs = *g_font_scale_addr;
        if (fs > 1e-4f && fs < 16.0f) return fs;
    }
    return 0.5f;
}

static int engine_font_measure_glyph(void *family, uint32_t ch, float *out_advance)
{
    if (!g_fn_get_glyph || (!family && !g_default_font_addr) || !out_advance) return 0;
    __try {
        void *font = family ? family : *g_default_font_addr;
        const sh_hud_glyph_info *g;
        if (!font) return 0;
        g = g_fn_get_glyph(font, ch);
        if (!g) return 0;
        *out_advance = (float)g->x_skip * engine_font_scale();
        return 1;
    } __except (av_only(GetExceptionCode())) {
        return 0;
    }
}

static void gui_expand_bounds(void *gui, const sh_hud_draw_vert *verts, int nverts)
{
    float *b = (float *)((uint8_t *)gui + SH_HUD_GUI_BOUNDS_DIRTY_OFF);
    int i;
    for (i = 0; i < nverts; i++) {
        float vx = verts[i].xyz[0];
        float vy = verts[i].xyz[1];
        float vz = verts[i].xyz[2];
        if (vx < b[0]) b[0] = vx;
        if (vz < b[1]) b[1] = vz;
        if (vy < b[2]) b[2] = vy;
        if (vx > b[3]) b[3] = vx;
        if (vz > b[4]) b[4] = vz;
        if (vy > b[5]) b[5] = vy;
    }
}

static void emit_gui_tris(void *gui, void *mat, const sh_hud_draw_vert *verts, int nverts,
                          const uint16_t *indices, int nindices)
{
    sh_hud_draw_vert *dst;
    if (!g_fn_alloc_tris || !gui || !mat || nverts <= 0 || nindices <= 0) return;
    dst = g_fn_alloc_tris(gui, nverts, indices, nindices, mat);
    if (!dst) return;
    memcpy(dst, verts, (size_t)nverts * sizeof(sh_hud_draw_vert));
    gui_expand_bounds(gui, verts, nverts);
}

static void draw_quad(void *gui, void *mat, const float q[4][4], uint32_t color)
{
    if (!mat) return;
    if (g_fn_stretch_pic_quad) {
        UI_FIELD(gui,SH_HUD_GUI_COLOR_OFF,uint32_t) = color;
        g_fn_stretch_pic_quad(gui,q[0],q[1],q[2],q[3],mat,0.0f);
    } else {
        static const uint16_t indices[] = {0,1,2,0,2,3};
        sh_hud_draw_vert v[4];
        for (int i = 0; i < 4; i++) {
            fill_vert(v+i,q[i][0],q[i][1],color);
            v[i].st[0] = q[i][2]; v[i].st[1] = q[i][3];
        }
        emit_gui_tris(gui,mat,v,4,indices,6);
    }
}

static void draw_font_line(void *gui, const sh_hud_op *op, float x, float y, const char *line, void *atlas)
{
    int prop = (op->flags & SH_HUD_FLAG_PROPORTIONAL) != 0;
    void *font = NULL, *mat = atlas;
    float inv_w = 0, inv_h = 0, char_w = 8, char_h = 16, scale = op->scale, s = scale;
    float baseline, cursor = x;
    uint32_t prev = 0, color = pack_rgba(op->rgba);
    if (op->custom) {
        baseline = y + op->custom->ascent*scale;
    } else {
        font = op->font ? op->font : g_default_font_addr ? *g_default_font_addr : NULL;
        if (!font || !g_fn_get_glyph || !resolve_font_info(font,&mat,&inv_w,&inv_h)) {
            g_fn_small_str(gui,x,y,line,op->rgba,1,scale);
            return;
        }
        engine_font_char_size(&char_w,&char_h);
        s *= engine_font_scale();
        baseline = y + char_h*scale;
    }
    UI_FIELD(gui,SH_HUD_GUI_COLOR_OFF,uint32_t) = color;
    const unsigned char *p = (const unsigned char *)line;
    while (*p) {
        if (p[0] == '^' && p[1] && (unsigned char)(p[1]-'0') < 0x41u) { p += 2; continue; }
        uint32_t ch = next_glyph(&p);
        float gx, gy, gw, gh, s1, t1, s2, t2;
        if (op->custom) {
            const sh_font_glyph *g = custom_glyph(op->custom,ch);
            if (g && prop) cursor += sh_font_kern(op->custom,prev,g->code)*scale;
            prev = g ? g->code : 0;
            gx = cursor;
            cursor += (custom_advance(op,g)+op->tracking)*scale;
            if (!g || !g->w || !g->h) continue;
            gx += g->x_off*s; gy = y + g->y_off*s;
            gw = g->w*s; gh = g->h*s;
            s1 = g->s1; t1 = g->t1; s2 = g->s2; t2 = g->t2;
        } else {
            const sh_hud_glyph_info *g = g_fn_get_glyph(font,ch);
            gx = cursor;
            cursor += (prop && g ? g->x_skip*s : char_w*scale) + op->tracking*scale;
            if (!g || !g->width || !g->height) continue;
            s1 = (g->s-0.5f)*inv_w; t1 = (g->t-0.5f)*inv_h;
            s2 = (g->s+g->width+0.5f)*inv_w; t2 = (g->t+g->height+0.5f)*inv_h;
            gx += g->left*s; gy = baseline-g->top*s;
            gw = (g->width+1.0f)*s; gh = (g->height+1.0f)*s;
        }
        if (op->shear_x || op->shear_y) {
            float q[4][4];
            glyph_corners(op,x,baseline,gx,gy,gw,gh,s1,t1,s2,t2,q);
            draw_quad(gui,mat,q,color);
        } else g_fn_stretch_pic(gui,gx,gy,0,gw,gh,s1,t1,s2,t2,mat);
    }
}

static void draw_text_multiline(void *gui, const sh_hud_op *op)
{
    float char_h = 16, cur_y = op->y;
    const char *p = op->text;
    void *atlas = NULL;
    sh_hud_op fallback;
    if (op->custom) {
        const sh_script_engine *e = sh_script_api_engine();
        atlas = e && e->decl ? e->decl("material",op->custom->material) : NULL;
        if (!atlas) {
            fallback = *op;
            fallback.custom = NULL;
            op = &fallback;
        }
    }
    if (op->custom) char_h = op->custom->line_height;
    else engine_font_char_size(NULL,&char_h);
    while (*p) {
        const char *nl = strchr(p,'\n');
        char buf[sizeof op->text];
        size_t len = nl ? (size_t)(nl-p) : strlen(p);
        memcpy(buf,p,len);
        buf[len] = '\0';
        if (len) {
            float x = op->x;
            if (op->align) {
                float width;
                measure_family(op,buf,&width,NULL);
                x -= op->align == 1 ? width : width*0.5f;
            }
            if (op->custom || op->font || op->tracking || op->shear_x || op->shear_y ||
                (op->flags & SH_HUD_FLAG_PROPORTIONAL))
                draw_font_line(gui,op,x,cur_y,buf,atlas);
            else g_fn_small_str(gui,x,cur_y,buf,op->rgba,1,op->scale);
        }
        if (!nl) break;
        cur_y += char_h*op->scale;
        p = nl+1;
    }
}

/* Clip a projected line to the viewport. */
static int clip_2d_segment(float *x0, float *y0, float *x1, float *y1, float w, float h)
{
    float dx = *x1 - *x0, dy = *y1 - *y0;
    float p[4], q[4], u0 = 0.0f, u1 = 1.0f;
    int i;
    p[0] = -dx; q[0] = *x0;
    p[1] =  dx; q[1] = w - *x0;
    p[2] = -dy; q[2] = *y0;
    p[3] =  dy; q[3] = h - *y0;
    for (i = 0; i < 4; i++) {
        if (fabsf(p[i]) < 1e-6f) {
            if (q[i] < 0.0f) return 0;
        } else {
            float t = q[i] / p[i];
            if (p[i] < 0.0f) { if (t > u0) u0 = t; }
            else             { if (t < u1) u1 = t; }
            if (u0 > u1) return 0;
        }
    }
    *x1 = *x0 + u1 * dx; *y1 = *y0 + u1 * dy;
    *x0 = *x0 + u0 * dx; *y0 = *y0 + u0 * dy;
    return 1;
}

static void draw_projected_line(void *gui, void *white_mat, const sh_camera_snapshot *cam,
                                float hx, float hy, const sh_draw3d_line *ln)
{
    const float near_z = 2.0f;
    float a[3], b[3], ca[3], cb[3];
    float sx0, sy0, sx1, sy1;
    uint32_t col;
    int i;
    for (i = 0; i < 3; i++) { a[i] = ln->a[i] - cam->origin[i]; b[i] = ln->b[i] - cam->origin[i]; }
    ca[2] = a[0]*cam->axis[0] + a[1]*cam->axis[1] + a[2]*cam->axis[2];
    ca[0] = -(a[0]*cam->axis[3] + a[1]*cam->axis[4] + a[2]*cam->axis[5]);
    ca[1] = a[0]*cam->axis[6] + a[1]*cam->axis[7] + a[2]*cam->axis[8];
    cb[2] = b[0]*cam->axis[0] + b[1]*cam->axis[1] + b[2]*cam->axis[2];
    cb[0] = -(b[0]*cam->axis[3] + b[1]*cam->axis[4] + b[2]*cam->axis[5]);
    cb[1] = b[0]*cam->axis[6] + b[1]*cam->axis[7] + b[2]*cam->axis[8];
    if (ca[2] < near_z && cb[2] < near_z) return;
    if (ca[2] < near_z) {
        float t = (near_z - ca[2]) / (cb[2] - ca[2]);
        ca[0] += t * (cb[0] - ca[0]); ca[1] += t * (cb[1] - ca[1]); ca[2] = near_z;
    } else if (cb[2] < near_z) {
        float t = (near_z - cb[2]) / (ca[2] - cb[2]);
        cb[0] += t * (ca[0] - cb[0]); cb[1] += t * (ca[1] - cb[1]); cb[2] = near_z;
    }
    sx0 = (0.5f + 0.5f * (ca[0] / (ca[2] * hx))) * g_screen_w;
    sy0 = (0.5f - 0.5f * (ca[1] / (ca[2] * hy))) * g_screen_h;
    sx1 = (0.5f + 0.5f * (cb[0] / (cb[2] * hx))) * g_screen_w;
    sy1 = (0.5f - 0.5f * (cb[1] / (cb[2] * hy))) * g_screen_h;
    if (!clip_2d_segment(&sx0, &sy0, &sx1, &sy1, g_screen_w, g_screen_h)) return;
    col = pack_rgba(ln->rgba);
    if (g_fn_alloc_tris) {
        sh_hud_draw_vert verts[4];
        uint16_t indices[6];
        int nv = 0, ni = 0;
        if (sh_script_hud_tessellate_line(sx0, sy0, sx1, sy1, 2.5f, col, verts, 4, indices, 6, &nv, &ni)) {
            emit_gui_tris(gui, white_mat, verts, nv, indices, ni);
            return;
        }
    }
    *(uint32_t *)((uint8_t *)gui + SH_HUD_GUI_COLOR_OFF) = col;
    {
        float dx = sx1 - sx0, dy = sy1 - sy0;
        if (fabsf(dx) < 1.5f) {
            float y = sy0 < sy1 ? sy0 : sy1;
            g_fn_stretch_pic(gui, sx0 - 1.25f, y, 0.0f, 2.5f, fabsf(dy) + 2.5f, 0.0f, 0.0f, 1.0f, 1.0f, white_mat);
        } else if (fabsf(dy) < 1.5f) {
            float x = sx0 < sx1 ? sx0 : sx1;
            g_fn_stretch_pic(gui, x, sy0 - 1.25f, 0.0f, fabsf(dx) + 2.5f, 2.5f, 0.0f, 0.0f, 1.0f, 1.0f, white_mat);
        } else {
            int steps, k;
            float span = fabsf(dx) > fabsf(dy) ? fabsf(dx) : fabsf(dy);
            steps = (int)(span / 2.5f) + 1;
            if (steps < 2) steps = 2;
            if (steps > 180) steps = 180;
            for (k = 0; k <= steps; k++) {
                float t = (float)k / (float)steps;
                float px = sx0 + dx * t - 1.5f;
                float py = sy0 + dy * t - 1.5f;
                g_fn_stretch_pic(gui, px, py, 0.0f, 3.0f, 3.0f, 0.0f, 0.0f, 1.0f, 1.0f, white_mat);
            }
        }
    }
}

static int hud_suppressed_by_menu_or_pause(void)
{
    ULONGLONG last_ms = (ULONGLONG)InterlockedCompareExchange64(&g_last_hud_tick_ms, 0, 0);
    if (last_ms == 0 || (GetTickCount64() - last_ms) > 180ULL)
        return 1;
    if (g_shell_ptr_slot) {
        __try {
            void *shell = *g_shell_ptr_slot;
            void *mgr = shell ? *(void **)((const uint8_t *)shell + 0x18u) : NULL;
            if (mgr && *(const int32_t *)((const uint8_t *)mgr + 0x08u) >= 0)
                return 1;
        } __except (av_only(GetExceptionCode())) {
            /* ignore */
        }
    }
    if (InterlockedCompareExchange(&g_cursor_enabled, 0, 0) == 0) {
        player_bool_fn fn = g_tramp_in_game_menu ? (player_bool_fn)g_tramp_in_game_menu : g_fn_is_in_game_menu;
        void *lp = fn ? sh_entity_local_player() : NULL;
        if (fn && lp) {
            __try {
                if (fn(lp) != 0) {
                    void *modal = UI_FIELD(lp,0xe620+8*26,void *);
                    if (!modal || UI_FIELD(modal,8,int)<0 || !UI_FIELD(lp,0xc45a,uint8_t)) return 1;
                }
            } __except (av_only(GetExceptionCode())) {
                /* ignore */
            }
        }
    }
    return 0;
}

static void detour_debug_hud_render(void *debug_hud, void *gui)
{
    int n_ops = 0, n_d3d = 0;
    if (g_orig_hud_render) g_orig_hud_render(debug_hud, gui);
    if (!gui) return;
    if (hud_suppressed_by_menu_or_pause()) return;
    __try {
        float gw = 0.0f, gh = 0.0f;
        const int32_t *b = (const int32_t *)((const uint8_t *)gui + SH_HUD_GUI_BOUNDS_OFF);
        float rw = (float)(b[2] - b[0]);
        float rh = (float)(b[3] - b[1]);
        if (sh_script_hud_read_gui_size(gui, &gw, &gh)) {
            AcquireSRWLockExclusive(&g_hud_lock);
            g_screen_w = gw;
            g_screen_h = gh;
            if (rw > 1.0f && rw < 32768.0f && rh > 1.0f && rh < 32768.0f) {
                g_render_w = rw;
                g_render_h = rh;
            }
            ReleaseSRWLockExclusive(&g_hud_lock);
        }
    } __except (av_only(GetExceptionCode())) {
        /* keep previous viewport size */
    }
    if (!g_fn_stretch_pic || !g_fn_small_str) return;
    AcquireSRWLockShared(&g_hud_lock);
    n_ops = g_nfront;
    n_d3d = g_nd3d_front;
    if (n_ops > SH_HUD_OP_MAX) n_ops = SH_HUD_OP_MAX;
    if (n_d3d > SH_DRAW3D_MAX) n_d3d = SH_DRAW3D_MAX;
    if (n_ops > 0) memcpy(g_render_ops, g_front, (size_t)n_ops * sizeof(sh_hud_op));
    /* A map can close after this copy and before the renderer drains it. */
    for (int j = 0; j < n_ops; j++)
        if (g_render_ops[j].custom) InterlockedIncrement(&g_render_ops[j].custom->refs);
    if (n_d3d > 0) memcpy(g_render_d3d, g_d3d_front, (size_t)n_d3d * sizeof(sh_draw3d_line));
    ReleaseSRWLockShared(&g_hud_lock);
    if (n_ops <= 0 && n_d3d <= 0) return;
    {
        int i;
        const sh_script_engine *e = sh_script_api_engine();
        void *white_mat = (e && e->decl) ? e->decl("material", "_white") : NULL;
        sh_hud_draw_vert verts[196];
        uint16_t indices[576];
        __try {
            if (n_d3d > 0 && white_mat) {
                sh_camera_snapshot cam;
                if (sh_script_camera_snapshot(&cam)) {
                    const float deg2half = SH_HUD_PI_F / 360.0f;
                    float hx = tanf(cam.fov_x * deg2half);
                    float hy = tanf(cam.fov_y * deg2half);
                    if (hx > 1e-4f && hy > 1e-4f) {
                        for (i = 0; i < n_d3d; i++)
                            draw_projected_line(gui, white_mat, &cam, hx, hy, &g_render_d3d[i]);
                    }
                }
            }
            for (i = 0; i < n_ops; i++) {
                const sh_hud_op *op = &g_render_ops[i];
                if (op->kind == SH_HUD_OP_MOVIE) {
                    sh_ui_draw_movie(op->movie, gui, op->movie_ms, op->flags);
                } else if (op->kind == SH_HUD_OP_RECT && white_mat) {
                    *(uint32_t *)((uint8_t *)gui + SH_HUD_GUI_COLOR_OFF) = pack_rgba(op->rgba);
                    g_fn_stretch_pic(gui, op->x, op->y, 0.0f, op->w, op->h, 0.0f, 0.0f, 1.0f, 1.0f, white_mat);
                } else if (op->kind == SH_HUD_OP_QUAD) {
                    void *mat = !op->text[0] ? white_mat : e && e->decl ? e->decl("material", op->text) : NULL;
                    draw_quad(gui,mat,op->quad,pack_rgba(op->rgba));
                } else if (op->kind == SH_HUD_OP_IMAGE && e && e->decl) {
                    void *mat = e->decl("material", op->text);
                    if (mat) {
                        *(uint32_t *)((uint8_t *)gui + SH_HUD_GUI_COLOR_OFF) = pack_rgba(op->rgba);
                        g_fn_stretch_pic(gui, op->x, op->y, 0.0f, op->w, op->h,
                                         op->s1, op->t1, op->s2, op->t2, mat);
                    }
                } else if (op->kind == SH_HUD_OP_IMAGE_ROT && e && e->decl) {
                    void *mat = e->decl("material", op->text);
                    if (mat) {
                        *(uint32_t *)((uint8_t *)gui + SH_HUD_GUI_COLOR_OFF) = pack_rgba(op->rgba);
                        if (g_fn_stretch_pic_quad) {
                            float v0[4], v1[4], v2[4], v3[4];
                            sh_script_hud_rotated_quad(op->x, op->y, op->w, op->h, op->scale,
                                                       op->s1, op->t1, op->s2, op->t2, v0, v1, v2, v3);
                            g_fn_stretch_pic_quad(gui, v0, v1, v2, v3, mat, 0.0f);
                        } else {
                            g_fn_stretch_pic(gui, op->x, op->y, 0.0f, op->w, op->h,
                                             op->s1, op->t1, op->s2, op->t2, mat);
                        }
                    }
                } else if (op->kind == SH_HUD_OP_LINE && white_mat) {
                    int nv = 0, ni = 0;
                    if (sh_script_hud_tessellate_line(op->x, op->y, op->w, op->h, op->scale,
                                                      pack_rgba(op->rgba), verts, 196, indices, 576, &nv, &ni)) {
                        emit_gui_tris(gui, white_mat, verts, nv, indices, ni);
                    }
                } else if (op->kind == SH_HUD_OP_CIRCLE && white_mat) {
                    int nv = 0, ni = 0;
                    int filled = (op->flags & SH_HUD_FLAG_FILLED) != 0;
                    if (sh_script_hud_tessellate_circle(op->x, op->y, op->w, filled, op->scale, op->segments,
                                                        pack_rgba(op->rgba), verts, 196, indices, 576, &nv, &ni)) {
                        emit_gui_tris(gui, white_mat, verts, nv, indices, ni);
                    }
                } else if (op->kind == SH_HUD_OP_ARC && white_mat) {
                    int nv = 0, ni = 0;
                    if (sh_script_hud_tessellate_arc(op->x, op->y, op->w, op->start_deg, op->end_deg,
                                                     op->scale, op->segments, pack_rgba(op->rgba),
                                                     verts, 196, indices, 576, &nv, &ni)) {
                        emit_gui_tris(gui, white_mat, verts, nv, indices, ni);
                    }
                } else if (op->kind == SH_HUD_OP_TEXT) {
                    draw_text_multiline(gui, op);
                }
            }
        } __except (av_only(GetExceptionCode())) {
            /* keep renderer safe */
        }
    }
    for (int j = 0; j < n_ops; j++) sh_font_release(g_render_ops[j].custom);
}

static int hud_local_player_dead_or_incap(void)
{
    void *lp = sh_entity_local_player();
    int dead = 0;
    if (!lp) return 0;
    __try {
        void **vt = *(void ***)lp;
        if (vt) {
            player_bool_fn is_dead  = (player_bool_fn)vt[0x06C8u / sizeof(void *)];
            player_bool_fn is_incap = (player_bool_fn)vt[0x0178u / sizeof(void *)];
            if ((is_dead && is_dead(lp) != 0) || (is_incap && is_incap(lp) != 0))
                dead = 1;
        }
    } __except (av_only(GetExceptionCode())) {
        dead = 0;
    }
    return dead;
}

static void *local_rendered_hud(uint32_t *out_spawn, void **out_mgr, int *out_is_demon)
{
    uint32_t sp = SH_SCRIPT_SPAWN_ID_NONE;
    if (out_spawn) *out_spawn = SH_SCRIPT_SPAWN_ID_NONE;
    if (out_mgr) *out_mgr = NULL;
    if (out_is_demon) *out_is_demon = 0;
    void *base_hud = local_hud(&sp);
    if (!base_hud) return NULL;
    uint8_t *lp = (uint8_t *)base_hud - SH_HUD_PLAYER_HUD_OFF;
    void *m_hud = UI_FIELD(lp, 0x14058u, void *);
    if (!m_hud && hud_is(lp, "idDemonPlayer")) {
        void *owner = VFN(lp, 0x560u, void *(*)(void *))(lp);
        if (owner) m_hud = UI_FIELD(owner, 0x14058u, void *);
    }
    uint8_t *target = m_hud ? (uint8_t *)hud_ref((hud_ptr)m_hud + 0x8e0u, "idPlayer") : NULL;
    if (!target) {
        target = lp;
    } else {
        const sh_script_engine *e = sh_script_api_engine();
        uint32_t tsp = (e && e->spawn_id) ? e->spawn_id(target) : SH_SCRIPT_SPAWN_ID_NONE;
        if (tsp != SH_SCRIPT_SPAWN_ID_NONE) sp = tsp;
    }
    if (out_spawn) *out_spawn = sp;
    if (out_mgr) *out_mgr = m_hud;
    if (out_is_demon) *out_is_demon = hud_is(target, "idDemonPlayer") ? 1 : 0;
    return target + SH_HUD_PLAYER_HUD_OFF;
}

static void detour_player_hud_internal_update(void *hud, void *render_state)
{
    uint32_t hide;
    sh_script_hud_stock_masks(&hide,NULL,NULL,NULL);
    int suppress = hud_suppressed_by_menu_or_pause() ||
                   (hide != 0x7fffffff && !sh_script_hud_op_count() && hud_local_player_dead_or_incap());
    if (hud) restore_live_masks(hud, suppress);
    if (!suppress) restore_producer_bits(hud);
    ((player_hud_update_fn)g_tramp_hud_update)(hud, render_state);
    __try {
        uint32_t spawn;
        if (sh_hud_observing() && hud && render_state && hud == local_hud(&spawn))
            sh_hud_sample(hud, render_state, spawn, UI_FIELD(hud, 0x340, uint32_t), UI_FIELD(hud, 0x344, uint32_t));
    } __except (UI_FAULT) { }
    if (hud && !suppress) {
        apply_update_masks(hud,render_state);
        if (render_state) {
            sh_hud_native_weapon nw;
            sh_hud_native_demon nd;
            sh_hud_native_equipment ne;
            sh_hud_native_prompt np;
            AcquireSRWLockShared(&g_hud_lock);
            nw = g_native_weapon;
            nd = g_native_demon;
            ne = g_native_equipment;
            np = g_native_prompt;
            ReleaseSRWLockShared(&g_hud_lock);
            if (nw.active || nd.active || ne.active || (np.active && np.has_progress)) {
                __try {
                    uint32_t spawn;
                    int is_demon_ent = 0;
                    void *active_hud = local_rendered_hud(&spawn, NULL, &is_demon_ent);
                    uint32_t elems = UI_FIELD(hud, SH_HUD_PLAYER_ELEMENTS_OFF, uint32_t);
                    uint32_t sp_elems = UI_FIELD(hud, SH_HUD_PLAYER_SPECIAL_OFF, uint32_t);
                    if (hud == active_hud && !(sp_elems & 1u) && (elems & (1u | 2u | 0x4000u)) != 0) {
                        uint8_t *rs = (uint8_t *)render_state;
                        const sh_script_engine *e = sh_script_api_engine();

                        if (np.active && np.has_progress && !(hide & 0x4000000u) &&
                            !rs[0xe88u] && !rs[0xe9cu] && !rs[0xec4u]) {
                            rs[0xe88u] = 1;
                            rs[0xe89u] = 0;
                            UI_FIELD(rs, 0xe8cu, float) = np.progress;
                        }

                        if (nd.active && !(hide & 0x4000u) && !(hide & 1u)) {
                            rs[0x1b0u] = 1;
                            rs[0x1b1u] = 1;
                            rs[0xda0u] = 1;
                            UI_FIELD(rs, 0x1b4u, float) = nd.health_frac;
                            UI_FIELD(rs, 0x1b8u, float) = 0.0f;
                            UI_FIELD(rs, 0x1bcu, float) = nd.health;
                            UI_FIELD(rs, 0x1c0u, float) = 0.0f;
                            UI_FIELD(rs, 0x1c4u, float) = nd.armor_frac;
                            if (nd.has_timer) {
                                uint8_t *game = (hud_game && *hud_game) ? *hud_game : (uint8_t *)sh_entity_gamemgr();
                                int32_t now_ticks = 0;
                                if (game) VFN(game, 0x828u, void (*)(void *, int32_t *))(game, &now_ticks);
                                int32_t rem_ticks = (int32_t)(nd.timer_remaining * 960.0f + 0.5f);
                                int32_t dur_ticks = (int32_t)(nd.timer_duration * 960.0f + 0.5f);
                                if (dur_ticks < 1) dur_ticks = 960;
                                if (rem_ticks < 0) rem_ticks = 0;
                                if (rem_ticks > dur_ticks) dur_ticks = rem_ticks;
                                rs[0xda1u] = 1;
                                UI_FIELD(rs, 0xdc8u, int32_t) = now_ticks + rem_ticks - dur_ticks;
                                UI_FIELD(rs, 0xdccu, int32_t) = now_ticks + rem_ticks;
                                UI_FIELD(rs, 0xdd0u, int32_t) = dur_ticks;
                            } else if (!is_demon_ent) {
                                rs[0xda1u] = 0;
                            }
                            if (nd.has_meter) {
                                rs[0xde8u] = 1;
                                UI_FIELD(rs, 0xdecu, float) = nd.meter_frac;
                            }
                        }
                        if (nd.active && !(hide & 0x8u) && UI_FIELD(rs, 0x140u, void *) != NULL) {
                            rs[0x100u] = 1;
                        }

                        if (!(hide & 2u)) {
                            if (nd.active && nd.show_visor) {
                                uint8_t *row = rs + 0x278u;
                                rs[0x2c8u] = 1;
                                rs[0x2c9u] = 1;
                                UI_FIELD(rs, 0xe48u, void *) = NULL;
                                UI_FIELD(row, 0x04u, int32_t) = nd.empty ? 0 : (nd.bar_pct > 0 ? nd.bar_pct : 1);
                                UI_FIELD(row, 0x08u, int32_t) = 100;
                                UI_FIELD(row, 0x0cu, int32_t) = 0;
                                row[0x10u] = nd.low ? 1 : 0;
                                row[0x11u] = 1;
                                row[0x12u] = 0;
                                row[0x13u] = nd.empty ? 1 : 0;
                                row[0x14u] = 0;
                                if (nd.icon[0] && e && e->decl) {
                                    void *mat = e->decl("material", nd.icon);
                                    if (mat) UI_FIELD(row, 0x20u, void *) = mat;
                                }
                            } else if (!nd.active && nw.active && (elems & 2u) != 0) {
                                uint8_t *row = rs + 0x278u;
                                rs[0x2c8u] = 1;
                                rs[0x2c9u] = 1;
                                UI_FIELD(rs, 0xe48u, void *) = NULL;
                                UI_FIELD(row, 0x04u, int32_t) = nw.empty ? 0 : (nw.bar_pct > 0 ? nw.bar_pct : 1);
                                UI_FIELD(row, 0x08u, int32_t) = 100;
                                UI_FIELD(row, 0x0cu, int32_t) = 0;
                                row[0x10u] = nw.low ? 1 : 0;
                                row[0x11u] = nw.uses_ammo ? 1 : 0;
                                row[0x12u] = 0;
                                row[0x13u] = nw.empty ? 1 : 0;
                                row[0x14u] = 0;
                                if (nw.icon[0] && e && e->decl) {
                                    void *mat = e->decl("material", nw.icon);
                                    if (mat) UI_FIELD(row, 0x20u, void *) = mat;
                                }
                            } else if (nd.active && !nd.show_visor && !is_demon_ent) {
                                rs[0x2c9u] = 0;
                                if (!ne.active || (hide & 4u) || (hide & 0x40000000u))
                                    rs[0x2c8u] = 0;
                            }
                        }

                        if (ne.active && !(hide & 4u) && !(hide & 0x40000000u)) {
                            rs[0x2c8u] = 1;
                            rs[0x545u] = 1;
                            UI_FIELD(rs, 0x4ecu, float) = ne.ready ? 1.0f : ne.progress;
                        }
                    }
                } __except (UI_FAULT) { }
            }
        }
    }
}

static int swf_write_nested_text(void *sprite, const char *c1, const char *c2,
                                 const char *c3, const char *c4, const char *text)
{
    union { uint64_t align; unsigned char bytes[16]; } val;
    void *inst;
    if (!sprite || !text || !g_fn_swf_nested || !g_fn_swf_text_inst || !g_fn_swf_set_text || !g_fn_swf_val_dtor)
        return 0;
    memset(&val, 0, sizeof val);
    inst = g_fn_swf_text_inst(g_fn_swf_nested(sprite, &val, c1, c2, c3, c4, NULL, NULL));
    g_fn_swf_val_dtor(&val);
    if (!inst) return 0;
    g_fn_swf_set_text(inst, text);
    ((uint8_t *)inst)[0x118u] = 1;
    return 1;
}

static void *local_weapon_info_screen(void)
{
    void *m_hud = NULL;
    if (!g_fn_menu_screen_by_index || !local_rendered_hud(NULL, &m_hud, NULL) || !m_hud) return NULL;
    void *m_weap = UI_FIELD(m_hud, 0x930u, void *);
    return m_weap ? g_fn_menu_screen_by_index(m_weap, 0) : NULL;
}

static void detour_weapon_info_widget_observe(void *widget)
{
    swf_observe_fn orig = (swf_observe_fn)sh_site_patch_original(&g_patch_weapon_widget, widget);
    void *w_scr = NULL;
    sh_hud_native_weapon nw = {0};
    sh_hud_native_demon nd = {0};
    const char *title = "";
    const char *primary = "";
    int is_equipped = 0, active = 0;
    __try {
        if (widget && !hud_suppressed_by_menu_or_pause()) {
            w_scr = local_weapon_info_screen();
            if (w_scr && widget == UI_FIELD(w_scr, 0x230u, void *)) {
                uint32_t hide = 0;
                sh_script_hud_stock_masks(&hide, NULL, NULL, NULL);
                AcquireSRWLockShared(&g_hud_lock);
                nw = g_native_weapon;
                nd = g_native_demon;
                ReleaseSRWLockShared(&g_hud_lock);
                is_equipped = 1;
                if (!(hide & 2u) && nd.active && nd.show_visor) {
                    active = 1;
                    title = nd.title;
                    primary = nd.primary_text;
                } else if (!(hide & 2u) && !nd.active && nw.active) {
                    active = 1;
                    title = nw.title;
                    primary = nw.primary_text;
                }
                if (active || g_native_was_active)
                    ((uint8_t *)widget)[0x1b0u] = 1;
            }
        }
    } __except (UI_FAULT) { is_equipped = 0; active = 0; }
    if (orig) orig(widget);
    if (!is_equipped || !w_scr) return;
    __try {
        if (active) {
            void *wsprite = UI_FIELD(widget, 0x08u, void *);
            if (wsprite) {
                if (!swf_write_nested_text(wsprite, "display", "ammo", "info", "txtVal", primary))
                    swf_write_nested_text(wsprite, "display", "ammo", "txtVal", NULL, primary);
                if (!swf_write_nested_text(wsprite, "displayGhost", "ammo", "info", "txtVal", primary))
                    swf_write_nested_text(wsprite, "displayGhost", "ammo", "txtVal", NULL, primary);
            }
            for (int g = 0; g < 2; g++) {
                void *slot_w = UI_FIELD(w_scr, g ? 0x228u : 0x218u, void *);
                void *ssprite = slot_w ? UI_FIELD(slot_w, 0x08u, void *) : NULL;
                if (ssprite) {
                    if (!swf_write_nested_text(ssprite, "txtVal", "text", NULL, NULL, title))
                        swf_write_nested_text(ssprite, "txtVal", NULL, NULL, NULL, title);
                    if (!swf_write_nested_text(ssprite, "txtValShadow", "text", NULL, NULL, title))
                        swf_write_nested_text(ssprite, "txtValShadow", NULL, NULL, NULL, title);
                }
            }
            g_native_was_active = 1;
        } else if (g_native_was_active) {
            g_native_was_active = 0;
            for (int g = 0; g < 2; g++) {
                void *slot_w = UI_FIELD(w_scr, g ? 0x228u : 0x218u, void *);
                void **vt = slot_w ? *(void ***)slot_w : NULL;
                if (vt && vt[3]) ((swf_observe_fn)vt[3])(slot_w);
            }
        }
    } __except (UI_FAULT) { }
}

static void *resolve_fallback_quick_icon(const sh_script_engine *e)
{
    static const char *const k_fallbacks[] = {
        "textures/guis/icons/equipment/frag_grenade",
        "textures/guis/icons/perks/equipment_system",
        "textures/guis/hud/icons/item_grenade",
        "textures/guis/snapmaps/entity_icons/logic/input",
        "_white"
    };
    if (!e || !e->decl) return NULL;
    for (size_t i = 0; i < _countof(k_fallbacks); i++) {
        void *m = e->decl("material", k_fallbacks[i]);
        if (m) return m;
    }
    return NULL;
}

static void detour_mp_quick_use_widget_observe(void *widget)
{
    swf_observe_fn orig = (swf_observe_fn)sh_site_patch_original(&g_patch_mp_quick_widget, widget);
    __try {
        if (widget && !hud_suppressed_by_menu_or_pause()) {
            void *w_scr = local_weapon_info_screen();
            if (w_scr && widget == UI_FIELD(w_scr, 0x240u, void *)) {
                uint32_t hide = 0;
                sh_hud_native_equipment ne = {0};
                sh_script_hud_stock_masks(&hide, NULL, NULL, NULL);
                AcquireSRWLockShared(&g_hud_lock);
                ne = g_native_equipment;
                ReleaseSRWLockShared(&g_hud_lock);
                if (ne.active && !(hide & 4u) && !(hide & 0x40000000u)) {
                    const sh_script_engine *e = sh_script_api_engine();
                    void *mat = (ne.icon[0] && e && e->decl) ? e->decl("material", ne.icon) : NULL;
                    if (!mat) mat = UI_FIELD(widget, 0x1d0u, void *);
                    if (!mat) mat = resolve_fallback_quick_icon(e);
                    if (mat) {
                        void *prev = UI_FIELD(widget, 0x1d8u, void *);
                        UI_FIELD(widget, 0x1d0u, void *) = mat;
                        ((uint8_t *)widget)[0x1c8u] = (mat != prev) ? 1 : 0;
                    }
                    g_native_quick_was_active = 1;
                } else if (g_native_quick_was_active) {
                    g_native_quick_was_active = 0;
                    ((uint8_t *)widget)[0x1c8u] = 1;
                }
            }
        }
    } __except (UI_FAULT) { }
    if (orig) orig(widget);
}

static void sync_swf_widget_hide(void *screen, unsigned off, int should_hide, int allow_restore,
                                 uint8_t *forced_mask, uint8_t bit)
{
    void *w = UI_FIELD(screen, off, void *);
    void *sp = w ? UI_FIELD(w, 0x08u, void *) : NULL;
    if (!sp || !g_fn_swf_set_vis) return;
    if (should_hide) {
        if (((uint8_t *)sp)[0x41u] != 0) {
            *forced_mask |= bit;
            g_fn_swf_set_vis(sp, 0, 1);
        }
    } else if ((*forced_mask & bit) != 0) {
        *forced_mask &= (uint8_t)~bit;
        if (allow_restore) g_fn_swf_set_vis(sp, 1, 1);
    }
}

static int enqueue_live_coop_transmission(const char *speaker, const char *text, double duration_s,
                                          int face, int dec_mode, int intro, int encrypted, int replace)
{
    typedef struct {
        unsigned char message[0x30];
        unsigned char speaker_name[0x30];
        int32_t message_duration;
        int32_t total_duration;
        int32_t face;
        uint32_t pad_6c;
        void *play_sound;
        void *stop_sound;
        uint64_t sound_handle;
        int32_t decryption_mode;
        uint8_t incoming_intro;
        uint8_t encrypted;
        uint8_t pad_8e[2];
    } snap_transmission_msg;
    typedef char check_snap_trans_size[sizeof(snap_transmission_msg) == 0x90 ? 1 : -1];

    uint32_t spawn = 0, hide = 0, sp_hide = 0;
    void *hud;
    uint8_t *p;
    void *m_coop, *screen;
    snap_transmission_msg msg;
    int32_t base_ticks, extra_ms = 0;
    int ok = 0;
    (void)sizeof(check_snap_trans_size);
    if (!g_fn_coop_add_transmission || !g_fn_idstr_ctor || !g_fn_idstr_dtor) return 0;
    __try {
        hud = local_hud(&spawn);
        if (!hud) return 0;
        p = (uint8_t *)hud - SH_HUD_PLAYER_HUD_OFF;
        m_coop = UI_FIELD(p, 0x14060u, void *);
        screen = m_coop ? UI_FIELD(m_coop, 0x908u, void *) : NULL;
        if (!screen) return 0;
        sh_script_hud_stock_masks(&hide, NULL, &sp_hide, NULL);
        if (hide == 0x7fffffffu || (hide & 0x100u) || (sp_hide & 0x100u)) return 0;

        memset(&msg, 0, sizeof msg);
        g_fn_idstr_ctor(msg.message, text);
        g_fn_idstr_ctor(msg.speaker_name, speaker);
        base_ticks = (int32_t)(duration_s * 960.0 + 0.5);
        if (base_ticks < 240) base_ticks = 240;
        if (intro) extra_ms += 3250;
        if (encrypted) {
            if (dec_mode == 0) extra_ms += (int32_t)strlen(text) * 30;
            else if (dec_mode == 1) extra_ms += count_nonspace_words(text) * 350;
            else extra_ms += 1000;
        }
        msg.message_duration = base_ticks;
        msg.total_duration = base_ticks + (int32_t)(((int64_t)extra_ms * 960LL) / 1000LL);
        msg.face = face;
        msg.decryption_mode = dec_mode;
        msg.incoming_intro = (uint8_t)(intro ? 1 : 0);
        msg.encrypted = (uint8_t)(encrypted ? 1 : 0);

        if (replace) {
            if (UI_FIELD(screen, 0x250u, int32_t) > 0)
                UI_FIELD(screen, 0x250u, int32_t) = 1;
            UI_FIELD(screen, 0x254u, int32_t) = 0;
        }
        g_fn_coop_add_transmission(screen, &msg);
        g_fn_idstr_dtor(msg.speaker_name);
        g_fn_idstr_dtor(msg.message);
        ok = 1;
    } __except (UI_FAULT) {
        ok = 0;
    }
    return ok;
}

static void swf_write_coop_interact_prompt(void *screen, const sh_hud_native_prompt *np)
{
    union { uint64_t align; unsigned char bytes[16]; } val;
    void *iw, *isp, *lbl, *info;
    if (!screen || !np || !np->active || !g_fn_swf_widget_resolve ||
        !g_fn_swf_nested || !g_fn_swf_text_inst || !g_fn_swf_set_text || !g_fn_swf_val_dtor)
        return;
    iw = UI_FIELD(screen, 0x1c8u, void *);
    if (!iw || !g_fn_swf_widget_resolve(iw)) return;
    isp = UI_FIELD(iw, 0x08u, void *);
    if (!isp) return;
    memset(&val, 0, sizeof val);
    lbl = g_fn_swf_text_inst(g_fn_swf_nested(isp, &val, "txtLabel", "label_value", NULL, NULL, NULL, NULL));
    g_fn_swf_val_dtor(&val);
    if (lbl) {
        g_fn_swf_set_text(lbl, np->bind_text);
        ((uint8_t *)lbl)[0x118u] = 1;
        ((uint8_t *)lbl)[0x141u] = 1;
    }
    memset(&val, 0, sizeof val);
    info = g_fn_swf_text_inst(g_fn_swf_nested(isp, &val, "txtInfo", "txtInfo", NULL, NULL, NULL, NULL));
    g_fn_swf_val_dtor(&val);
    if (!info) return;
    ((uint8_t *)info)[0x118u] = 1;
    ((uint8_t *)info)[0x119u] = 1;
    ((uint8_t *)info)[0x141u] = 1;
    g_fn_swf_set_text(info, np->text);
    VFN(iw, 0x28u, void (*)(void *))(iw);
}

static void detour_coop_screen_observe(void *screen)
{
    swf_observe_fn orig = (swf_observe_fn)sh_site_patch_original(&g_patch_coop_screen, screen);
    if (orig) orig(screen);
    if (!screen || !g_fn_swf_set_vis || hud_suppressed_by_menu_or_pause()) return;
    __try {
        uint32_t spawn, hide = 0, sp_hide = 0;
        void *hud = local_hud(&spawn);
        if (!hud) return;
        uint8_t *p = (uint8_t *)hud - SH_HUD_PLAYER_HUD_OFF;
        void *m_coop = UI_FIELD(p, 0x14060u, void *);
        if (!m_coop || screen != UI_FIELD(m_coop, 0x908u, void *)) return;
        sh_script_hud_stock_masks(&hide, NULL, &sp_hide, NULL);
        const sh_hud_state *s = sh_hud_current();
        int all = (hide == 0x7fffffffu);
        int hide_obj = all || ((hide & (0x80000u | 0x4000000u)) != 0);
        int hide_comms = all || ((hide & 0x100u) != 0) || ((sp_hide & 0x100u) != 0);
        int has_obj = !s || s->objectives.n_items > 0 || s->objectives.main.active ||
                      s->objectives.n_subs > 0 || s->objectives.capture.active;
        if (!all && (uint32_t)(UI_FIELD(p, 0x12eb8u + 0x108u, int32_t) + 1) < 2u) {
            sh_hud_native_prompt np = {0};
            AcquireSRWLockShared(&g_hud_lock);
            np = g_native_prompt;
            ReleaseSRWLockShared(&g_hud_lock);
            if (np.active) swf_write_coop_interact_prompt(screen, &np);
        }
        sync_swf_widget_hide(screen, 0x1c8u, all, 1, &g_coop_forced_mask, 0x01u);
        sync_swf_widget_hide(screen, 0x1d0u, hide_obj, has_obj, &g_coop_forced_mask, 0x02u);
        sync_swf_widget_hide(screen, 0x1d8u, hide_comms, s && s->comms.popup.active, &g_coop_forced_mask, 0x04u);
        sync_swf_widget_hide(screen, 0x1e0u, all, 1, &g_coop_forced_mask, 0x08u);
        sync_swf_widget_hide(screen, 0x1e8u, hide_obj, has_obj, &g_coop_forced_mask, 0x10u);
        sync_swf_widget_hide(screen, 0x200u, hide_comms, s && s->comms.transmission.active, &g_coop_forced_mask, 0x20u);
        sync_swf_widget_hide(screen, 0x208u, hide_comms, s && s->comms.codex_banner.active, &g_coop_forced_mask, 0x40u);
    } __except (UI_FAULT) { }
}

static void detour_coop_left_screen_observe(void *screen)
{
    swf_observe_fn orig = (swf_observe_fn)sh_site_patch_original(&g_patch_coop_left_screen, screen);
    if (orig) orig(screen);
    if (!screen || !g_fn_swf_set_vis || !g_fn_menu_screen_by_index || hud_suppressed_by_menu_or_pause()) return;
    __try {
        uint32_t spawn, hide = 0;
        void *hud = local_hud(&spawn);
        if (!hud) return;
        uint8_t *p = (uint8_t *)hud - SH_HUD_PLAYER_HUD_OFF;
        void *m_coop = UI_FIELD(p, 0x14060u, void *);
        void *m_left = m_coop ? UI_FIELD(m_coop, 0x910u, void *) : NULL;
        if (!m_left || screen != g_fn_menu_screen_by_index(m_left, 0)) return;
        sh_script_hud_stock_masks(&hide, NULL, NULL, NULL);
        const sh_hud_state *s = sh_hud_current();
        int all = (hide == 0x7fffffffu);
        int has_match = !s || s->match.countdown.active || s->match.corners.top_left.active ||
                        s->match.corners.top_right.active || s->match.corners.bottom.active;
        int has_obj = !s || s->objectives.n_items > 0 || s->objectives.main.active ||
                      s->objectives.n_subs > 0 || s->objectives.capture.active;
        int has_sec = !s || s->vitals.keys.security.show;
        sync_swf_widget_hide(screen, 0x1b8u, all || ((hide & (0x400u | 0x800u)) != 0), has_match, &g_coop_left_forced_mask, 0x01u);
        sync_swf_widget_hide(screen, 0x1c0u, all || ((hide & 0x80000u) != 0), has_obj, &g_coop_left_forced_mask, 0x02u);
        sync_swf_widget_hide(screen, 0x1c8u, all || ((hide & 0x80000u) != 0), has_obj, &g_coop_left_forced_mask, 0x04u);
        sync_swf_widget_hide(screen, 0x1d0u, all || ((hide & 0x800000u) != 0), has_sec, &g_coop_left_forced_mask, 0x08u);
    } __except (UI_FAULT) { }
}

static void detour_bottom_left_screen_observe(void *screen)
{
    swf_observe_fn orig = (swf_observe_fn)sh_site_patch_original(&g_patch_bottom_left_screen, screen);
    if (orig) orig(screen);
    if (!screen || !g_fn_swf_set_vis || !g_fn_menu_screen_by_index || hud_suppressed_by_menu_or_pause()) return;
    __try {
        void *m_hud = NULL;
        int is_demon_ent = 0;
        uint32_t hide = 0;
        if (!local_rendered_hud(NULL, &m_hud, &is_demon_ent) || !m_hud) return;
        void *m_bl = UI_FIELD(m_hud, 0x938u, void *);
        if (!m_bl || screen != g_fn_menu_screen_by_index(m_bl, 0)) return;
        sh_script_hud_stock_masks(&hide, NULL, NULL, NULL);
        sh_hud_native_demon nd = {0};
        AcquireSRWLockShared(&g_hud_lock);
        nd = g_native_demon;
        ReleaseSRWLockShared(&g_hud_lock);
        int hide_human = !is_demon_ent && nd.active && !(hide & 0x4000u) && !(hide & 1u);
        int allow_restore = !is_demon_ent && !(hide & 1u) && (hide != 0x7fffffffu);
        sync_swf_widget_hide(screen, 0x1e8u, hide_human, allow_restore, &g_bottom_left_forced_mask, 0x01u);
        sync_swf_widget_hide(screen, 0x1f0u, hide_human, allow_restore, &g_bottom_left_forced_mask, 0x02u);
    } __except (UI_FAULT) { }
}

static void detour_hud_screen_update(void *screen)
{
    swf_observe_fn orig = (swf_observe_fn)sh_site_patch_original(&g_patch_hud_screen, screen);
    t_in_hud_screen_update++;
    if (orig) orig(screen);
    t_in_hud_screen_update--;
}

static void detour_player_get_view_pos(void *player, float *out_origin, float *out_axis)
{
    player_get_view_pos_fn orig = (player_get_view_pos_fn)sh_site_patch_original(&g_patch_player_view_pos, player);
    if (orig) orig(player, out_origin, out_axis);
    if (t_in_hud_screen_update <= 0 || !player || !out_origin || !out_axis) return;
    __try {
        int demon_active = 0;
        AcquireSRWLockShared(&g_hud_lock);
        demon_active = g_native_demon.active;
        ReleaseSRWLockShared(&g_hud_lock);
        if (demon_active && !hud_is((hud_ptr)player, "idDemonPlayer")) {
            float cam_org[3], cam_ax[9];
            if (sh_script_camera_hud_view_pose(player, cam_org, cam_ax)) {
                memcpy(out_origin, cam_org, sizeof cam_org);
                memcpy(out_axis, cam_ax, sizeof cam_ax);
            }
        }
    } __except (UI_FAULT) { }
}

static void want_swf_hud_hooks(void)
{
    static int attempted;
    if (attempted || !g_hud_module_base) return;
    attempted = 1;
    sh_rtti_build(g_hud_module_base, (uintptr_t)g_hud_module_base);
    if (sh_site_patch_vslot(&g_patch_weapon_widget, "idMenuWidget_Hud_WeaponInfo", 7, 0, NULL,
                            (void *)detour_weapon_info_widget_observe) &&
        g_fn_menu_screen_by_index && g_fn_swf_nested && g_fn_swf_text_inst &&
        g_fn_swf_set_text && g_fn_swf_val_dtor) {
        g_swf_visor_ready = 1;
    }
    if (sh_site_patch_vslot(&g_patch_mp_quick_widget, "idMenuWidget_Hud_MpQuickUse", 7, 0, NULL,
                            (void *)detour_mp_quick_use_widget_observe) &&
        g_fn_menu_screen_by_index) {
        g_swf_quick_ready = 1;
    }
    if (sh_site_patch_vslot(&g_patch_bottom_left_screen, "idMenuScreen_Hud_BottomLeft", 7, 0, NULL,
                            (void *)detour_bottom_left_screen_observe) &&
        g_fn_menu_screen_by_index && g_fn_swf_set_vis) {
        g_swf_demon_ready = 1;
    }
    if (sh_site_patch_vslot(&g_patch_coop_screen, "idMenuScreen_Hud_Coop", 7, 0, NULL,
                            (void *)detour_coop_screen_observe) &&
        g_fn_swf_widget_resolve && g_fn_swf_nested && g_fn_swf_text_inst &&
        g_fn_swf_set_text && g_fn_swf_val_dtor && g_fn_swf_set_vis) {
        g_swf_coop_ready = 1;
    }
    (void)sh_site_patch_vslot(&g_patch_coop_left_screen, "idMenuScreen_Hud_Coop_Left", 7, 0, NULL,
                              (void *)detour_coop_left_screen_observe);
    (void)sh_site_patch_vslot(&g_patch_hud_screen, "idMenuScreen_Hud", 7, 0, NULL,
                              (void *)detour_hud_screen_update);
    (void)sh_site_patch_vslot(&g_patch_player_view_pos, "idPlayer", 347, 0, NULL,
                              (void *)detour_player_get_view_pos);
}

static unsigned char detour_player_is_in_game_menu(void *player)
{
    if (player && InterlockedCompareExchange(&g_cursor_enabled, 0, 0) != 0) {
        void *lp = sh_entity_local_player();
        if (!lp || lp == player) return 1;
    }
    return ((player_bool_fn)g_tramp_in_game_menu)(player);
}

static unsigned char detour_player_should_show_cursor(void *player)
{
    if (player && InterlockedCompareExchange(&g_cursor_enabled, 0, 0) != 0) {
        void *lp = sh_entity_local_player();
        if (!lp || lp == player) return 1;
    }
    return ((player_bool_fn)g_tramp_show_cursor)(player);
}

static void want_hud_hook(void)
{
    void *inst, **vt;
    DWORD old_prot = 0;
    if (g_hud_vtable_hooked || !g_debug_hud_ptr_addr || !g_expected_hud_render) return;
    __try {
        inst = *g_debug_hud_ptr_addr;
        if (!inst) return;
        vt = *(void ***)inst;
        if (!vt || vt[1] != g_expected_hud_render) return;
        if (!VirtualProtect(&vt[1], sizeof(void *), PAGE_READWRITE, &old_prot)) return;
        g_orig_hud_render = (debug_hud_render_fn)vt[1];
        InterlockedExchangePointer(&vt[1], (void *)detour_debug_hud_render);
        VirtualProtect(&vt[1], sizeof(void *), old_prot, &old_prot);
        g_hud_vtable_hooked = 1;
        backend_log("SCRIPTS: renderer-agnostic 2D HUD overlay hook (idDebugHUDLocal::Render) installed");
    } __except (av_only(GetExceptionCode())) {
        /* ignore */
    }
}

static void want_stock_hud_hook(void)
{
    want_swf_hud_hooks();
    if (g_stock_hud_hooked || !g_fn_hud_internal_update) return;
    g_tramp_hud_update = hook_prepare((void *)g_fn_hud_internal_update,
                                      (void *)detour_player_hud_internal_update,
                                      SH_HUD_INTERNAL_UPDATE_STOLEN);
    if (g_tramp_hud_update && hook_commit(g_tramp_hud_update) == B2_PATCH_OK) {
        g_stock_hud_hooked = 1;
        backend_log("SCRIPTS: stock HUD mask hook (idPlayerHud::InternalUpdate) installed");
    } else if (g_tramp_hud_update) {
        hook_unpatch(g_tramp_hud_update);
        g_tramp_hud_update = NULL;
    }
}

static void want_cursor_hooks(void)
{
    if (g_cursor_hooked || !g_fn_is_in_game_menu || !g_fn_should_show_cursor) return;
    g_tramp_in_game_menu = hook_prepare((void *)g_fn_is_in_game_menu,
                                        (void *)detour_player_is_in_game_menu,
                                        SH_HUD_IN_GAME_MENU_STOLEN);
    if (!g_tramp_in_game_menu || hook_commit(g_tramp_in_game_menu) != B2_PATCH_OK) {
        if (g_tramp_in_game_menu) { hook_unpatch(g_tramp_in_game_menu); g_tramp_in_game_menu = NULL; }
        return;
    }
    g_tramp_show_cursor = hook_prepare((void *)g_fn_should_show_cursor,
                                       (void *)detour_player_should_show_cursor,
                                       SH_HUD_SHOW_CURSOR_STOLEN);
    if (!g_tramp_show_cursor || hook_commit(g_tramp_show_cursor) != B2_PATCH_OK) {
        if (g_tramp_show_cursor) { hook_unpatch(g_tramp_show_cursor); g_tramp_show_cursor = NULL; }
        hook_unpatch(g_tramp_in_game_menu);
        g_tramp_in_game_menu = NULL;
        return;
    }
    g_cursor_hooked = 1;
    backend_log("SCRIPTS: Play-mode interactive cursor hooks (IsInGameMenuActive + ShouldShowCursor) installed");
}

static uintptr_t decode_rip32(const uint8_t *ins, size_t disp_off, size_t ins_len)
{
    int32_t disp = 0;
    memcpy(&disp, ins + disp_off, 4);
    return (uintptr_t)(ins + ins_len + disp);
}

int sh_script_hud_install(const uint8_t *module_base)
{
    sig_result r_ov, r_dr, r_sp, r_ss, r;
    if (!module_base) return 0;
    g_hud_module_base = module_base;
    g_fn_menu_screen_by_index = (menu_screen_by_index_fn)ui_sig(module_base, SH_SIG_MenuScreenByIndex);
    g_fn_swf_nested = (swf_nested_fn)ui_sig(module_base, SH_SIG_SwfNestedValue);
    g_fn_swf_text_inst = (swf_inst_fn)ui_sig(module_base, SH_SIG_SwfTextInstance);
    g_fn_swf_set_text = (swf_set_text_fn)ui_sig(module_base, SH_SIG_SwfSetText);
    g_fn_swf_val_dtor = (swf_dtor_fn)ui_sig(module_base, SH_SIG_SwfValueDestroy);
    g_fn_swf_set_vis = (swf_vis_fn)ui_sig(module_base, SH_SIG_SwfSpriteSetVisible);
    g_fn_swf_widget_resolve = (swf_resolve_fn)ui_sig(module_base, SH_SIG_SwfWidgetResolve);
    g_fn_coop_add_transmission = (coop_add_trans_fn)ui_sig(module_base, SH_SIG_CoopAddTransmission);
    g_fn_idstr_ctor = (idstr_ctor_fn)ui_sig(module_base, SH_SIG_IdStrCtor);
    g_fn_idstr_dtor = (idstr_dtor_fn)ui_sig(module_base, SH_SIG_IdStrDtor);
    if (sh_sig_resolve_id(module_base, SH_SIG_GuiDrawStretchPic, &r_sp) == SIG_OK)
        g_fn_stretch_pic = (draw_stretch_pic_fn)r_sp.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_GuiDrawSmallStringExt, &r_ss) == SIG_OK)
        g_fn_small_str = (draw_small_str_fn)r_ss.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_GuiDrawStretchPicQuad, &r) == SIG_OK)
        g_fn_stretch_pic_quad = (draw_stretch_pic_quad_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_GuiAllocTris, &r) == SIG_OK)
        g_fn_alloc_tris = (alloc_tris_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_FontGetGlyphInfo, &r) == SIG_OK)
        g_fn_get_glyph = (font_get_glyph_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_GuiDrawSmallChar, &r) == SIG_OK) {
        const uint8_t *sc = (const uint8_t *)r.addr;
        if (sc[SH_HUD_SMALLCHAR_FONT_OFF] == 0x48 && sc[SH_HUD_SMALLCHAR_FONT_OFF + 1] == 0x8B &&
            sc[SH_HUD_SMALLCHAR_FONT_OFF + 2] == 0x0D)
            g_default_font_addr = (void **)decode_rip32(sc + SH_HUD_SMALLCHAR_FONT_OFF, 3, 7);
        if (sc[SH_HUD_SMALLCHAR_W_OFF] == 0xF3 && sc[SH_HUD_SMALLCHAR_W_OFF + 1] == 0x0F &&
            sc[SH_HUD_SMALLCHAR_W_OFF + 2] == 0x10 && sc[SH_HUD_SMALLCHAR_W_OFF + 3] == 0x0D)
            g_small_char_w_addr = (float *)decode_rip32(sc + SH_HUD_SMALLCHAR_W_OFF, 4, 8);
        if (sc[SH_HUD_SMALLCHAR_H_OFF] == 0xF3 && sc[SH_HUD_SMALLCHAR_H_OFF + 1] == 0x44 &&
            sc[SH_HUD_SMALLCHAR_H_OFF + 2] == 0x0F && sc[SH_HUD_SMALLCHAR_H_OFF + 3] == 0x58 &&
            sc[SH_HUD_SMALLCHAR_H_OFF + 4] == 0x3D)
            g_small_char_h_addr = (float *)decode_rip32(sc + SH_HUD_SMALLCHAR_H_OFF, 5, 9);
        if (sc[SH_HUD_SMALLCHAR_SCALE_OFF] == 0xF3 && sc[SH_HUD_SMALLCHAR_SCALE_OFF + 1] == 0x44 &&
            sc[SH_HUD_SMALLCHAR_SCALE_OFF + 2] == 0x0F && sc[SH_HUD_SMALLCHAR_SCALE_OFF + 3] == 0x10 &&
            sc[SH_HUD_SMALLCHAR_SCALE_OFF + 4] == 0x0D)
            g_font_scale_addr = (float *)decode_rip32(sc + SH_HUD_SMALLCHAR_SCALE_OFF, 5, 9);
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_PlayerHudInternalUpdate, &r) == SIG_OK)
        g_fn_hud_internal_update = (player_hud_update_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_PlayerHudRestoreState, &r) == SIG_OK)
        g_fn_hud_restore_state = (player_hud_restore_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_PlayerIsInGameMenuActive, &r) == SIG_OK)
        g_fn_is_in_game_menu = (player_bool_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_PlayerShouldShowCursor, &r) == SIG_OK)
        g_fn_should_show_cursor = (player_bool_fn)r.addr;
    hud_error = (const volatile uint8_t *)glb_resolve(module_base, "error_state", NULL);
    hud_game = (uint8_t *volatile *)glb_resolve(module_base, "game_manager_slot", NULL);
    g_common_ptr_addr = (void **)glb_resolve(module_base, "validator_manager", NULL);
    g_shell_ptr_slot = (void **)glb_resolve(module_base, "shell_ptr_slot", NULL);

    if (sh_sig_resolve_id(module_base, SH_SIG_RenderOverlays, &r_ov) == SIG_OK &&
        sh_sig_resolve_id(module_base, SH_SIG_DebugHudRender, &r_dr) == SIG_OK) {
        const uint8_t *site = (const uint8_t *)r_ov.addr + SH_HUD_OVERLAYS_DEBUG_HUD_OFF;
        if (site[0] == 0x48 && site[1] == 0x8B && site[2] == 0x05) {
            int32_t disp = 0;
            memcpy(&disp, site + 3, 4);
            g_debug_hud_ptr_addr = (void **)(site + 7 + disp);
            g_expected_hud_render = (void *)r_dr.addr;
        }
    }
    const uint8_t *font = ui_sig(module_base, SH_SIG_UiFontList);
    g_font_list = font ? ui_relative(font + 7) : NULL;
    const uint8_t *loader = sh_hud_font_loader(font);
    g_load_font = loader && loader == ui_sig(module_base, SH_SIG_ResourceMaterialize)
                ? (sh_hud_load_font_fn)loader : NULL;
    sh_script_hud_register();
    sh_ui_player_register(module_base);
    sh_ui_input_register(module_base);
    sh_ui_movie_register(module_base);
    sh_script_set_hook_wanted(SH_SCRIPT_HOOK_HUD_PAINT, want_hud_hook);
    sh_script_set_hook_wanted(SH_SCRIPT_HOOK_HUD_EVENT, want_stock_hud_hook);
    sh_script_set_hook_wanted(SH_SCRIPT_HOOK_HUD_COLLECT, want_stock_hud_hook);
    sh_hud_observe(module_base);
    return (g_fn_stretch_pic && g_fn_small_str && g_debug_hud_ptr_addr) ? 1 : 0;
}

#endif /* SH_SCRIPT_PURE */
