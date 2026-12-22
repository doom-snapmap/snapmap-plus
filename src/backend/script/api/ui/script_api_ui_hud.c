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
#include "../../../backend_log.h"
#include "../../../engine_globals.h"
#include "../../../entity.h"
#include "../../../hook.h"
#include "../../../modserve.h"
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

/* Only the game thread touches the applied override. Keep the original
 * values for both forced-on and forced-off bits, scoped to one spawn. */
static struct {
    uint32_t spawn, elements, special, mask, special_mask;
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
    if (!hud_error || sh_modserve_engine_in_play() != 1) return 0;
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

static void apply_live_masks(void *hud)
{
    uint32_t hide, show, sp_hide, sp_show, spawn;
    sh_script_hud_stock_masks(&hide, &show, &sp_hide, &sp_show);
    if (!(hide | show | sp_hide | sp_show)) return;
    __try {
        if (!hud || hud != local_hud(&spawn)) return;
        uint32_t *el = &UI_FIELD(hud, SH_HUD_PLAYER_ELEMENTS_OFF, uint32_t);
        uint32_t *sp = &UI_FIELD(hud, SH_HUD_PLAYER_SPECIAL_OFF, uint32_t);
        if (spawn != g_applied.spawn) memset(&g_applied, 0, sizeof g_applied);
        g_applied.spawn = spawn;
        g_applied.elements = (g_applied.elements & g_applied.mask) | (*el & ~g_applied.mask);
        g_applied.special = (g_applied.special & g_applied.special_mask) | (*sp & ~g_applied.special_mask);
        g_applied.mask |= hide | show;
        g_applied.special_mask |= sp_hide | sp_show;
        *el = (*el & ~hide) | show;
        *sp = (*sp & ~sp_hide) | sp_show;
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
        if (spawn == g_applied.spawn) {
            uint32_t *el = &UI_FIELD(hud, SH_HUD_PLAYER_ELEMENTS_OFF, uint32_t);
            uint32_t *sp = &UI_FIELD(hud, SH_HUD_PLAYER_SPECIAL_OFF, uint32_t);
#ifdef SH_SCRIPT_PURE
            if (g_fn_hud_restore_state) g_fn_hud_restore_state(hud);
#else
            if (g_fn_hud_restore_state && hud_game && *hud_game) g_fn_hud_restore_state(hud);
#endif
            *el = (*el & ~g_applied.mask) | (g_applied.elements & g_applied.mask);
            *sp = (*sp & ~g_applied.special_mask) | (g_applied.special & g_applied.special_mask);
        }
        memset(&g_applied, 0, sizeof g_applied);
        /* No update follows a synchronous owner removal. Other mods keep their masks. */
        if (!updating) apply_live_masks(hud);
    } __except (UI_FAULT) {
        InterlockedExchange(&g_stock_restore_pending, 1);
    }
}

#ifdef SH_SCRIPT_PURE
void sh_script_hud_test_update(void *hud, void (*restore)(void *), int suppressed)
{
    g_fn_hud_restore_state = restore;
    restore_live_masks(hud, suppressed);
    if (!suppressed) apply_live_masks(hud);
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
    g_nstage = 0;
    g_nd3d_stage = 0;
    InterlockedExchange(&g_cursor_enabled, 0);
    AcquireSRWLockExclusive(&g_hud_lock);
    g_nfront = 0;
    g_nd3d_front = 0;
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

static void measure_family(void *family, const char *text, float scale, int proportional,
                                float *out_w, float *out_h)
{
    float char_w = 8.0f, char_h = 16.0f;
    float max_w = 0.0f, cur_w = 0.0f;
    int lines = 1;
    const unsigned char *p = (const unsigned char *)text;
    if (out_w) *out_w = 0.0f;
    if (out_h) *out_h = 0.0f;
    if (!text || !text[0]) return;
    if (scale < 0.25f) scale = 0.25f;
    if (scale > 8.0f) scale = 8.0f;
#ifndef SH_SCRIPT_PURE
    engine_font_char_size(&char_w, &char_h);
#else
    if (g_test_glyph_fn) char_h = g_test_glyph_line_h;
#endif
    while (*p) {
        if (p[0] == '^' && p[1] != '\0' && (unsigned char)(p[1] - '0') < 0x41u) {
            p += 2;
            continue;
        }
        if (*p == '\n') {
            if (cur_w > max_w) max_w = cur_w;
            cur_w = 0.0f;
            lines++;
            p++;
            continue;
        }
        if (proportional) {
            float adv = char_w;
            if (g_test_glyph_fn) {
                adv = g_test_glyph_fn((uint32_t)*p);
            }
#ifndef SH_SCRIPT_PURE
            else {
                float eadv = 0.0f;
                if (engine_font_measure_glyph(family, (uint32_t)*p, &eadv)) adv = eadv;
            }
#endif
            cur_w += adv * scale;
        } else {
            cur_w += char_w * scale;
        }
        p++;
    }
    if (cur_w > max_w) max_w = cur_w;
    if (out_w) *out_w = max_w;
    if (out_h) *out_h = (float)lines * char_h * scale;
}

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
    measure_family(NULL, text, scale, proportional, w, h);
}

static void parse_rgba(lua_State *L, int idx, float out[4])
{
    int i;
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

static int text_options(lua_State *L, int i, sh_hud_op *op)
{
    static const char *const families[] = {
        "idakagi_semibold",
        "korataki_rg",
        "microgrammadbolext",
        "uniwars_rg",
        "zero_threes",
        "dflihei_bd",
        "v7gothic_medium_p",
        "vd_logog_medium_p",
        "eurostileconreg",
        "pragmatica_book",
        "square721_cn_tl",
        "square721_ex_tl",
        "tt_supermolot",
        "venacti_rg"
    };
    ui_opts(L, i, SH_API_PART_UI_HUD, i == 2 ? "measure_text" : "text");
    const char *family = ui_str(L, i, "font", NULL);
    op->scale = (float)ui_num(L, i, "scale", 1);
    if (op->scale < 0.25f) op->scale = 0.25f;
    if (op->scale > 8) op->scale = 8;
    op->align = ui_align(L, ui_str(L, i, "align", "left"));
    opt_color(L, i, op->rgba);
    if (ui_flag(L, i, "proportional", family != NULL)) op->flags |= SH_HUD_FLAG_PROPORTIONAL;
    if (!family) return 1;
    size_t n = 0;
    while (n < _countof(families) && _stricmp(family, families[n])) ++n;
    if (n == _countof(families)) return sh_script_refuse(L, "Unknown font %s, use a shipped family", family);
#ifdef SH_SCRIPT_PURE
    if (!g_load_font) { op->font = (void *)families[n]; return 1; }
#endif
    if (!g_font_list || !g_load_font) return 0;
    __try {
        op->font = g_load_font(g_font_list, families[n], 1, 0);
    } __except (UI_FAULT) { return 0; }
    return op->font != NULL;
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
    g_stage[g_nstage++] = op;
    return ui_bool(L, 1);
}

static int l_hud_measure_text(lua_State *L)
{
    sh_hud_op op = {0};
    const char *s = ui_string(L, 1);
    float w, h;
    if (!text_options(L, 2, &op)) return ui_nil(L);
    measure_family(op.font, s, op.scale, op.flags & SH_HUD_FLAG_PROPORTIONAL, &w, &h);
    lua_pushnumber(L, w);
    lua_pushnumber(L, h);
    return 2;
}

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

void sh_script_hud_tick(void)
{
#ifndef SH_SCRIPT_PURE
    InterlockedExchange64(&g_last_hud_tick_ms, (LONG64)GetTickCount64());
#endif
    if (sh_script_hook_active(SH_SCRIPT_HOOK_HUD_PAINT)) {
        g_nstage = 0;
        g_nd3d_stage = 0;
        g_painting = 1;
        sh_script_hook_dispatch(SH_SCRIPT_HOOK_HUD_PAINT, push_hud_ctx, NULL, NULL);
        g_painting = 0;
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
    if (h->active && e->resolve && e->hud_text)
        e->hud_text(e->resolve(h->player), h->name, h->slot, "", NULL);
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
    if (!player || !e->spawn_id || (id = e->spawn_id(player)) == SH_SCRIPT_SPAWN_ID_NONE) {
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

static debug_hud_render_fn      g_orig_hud_render;
static draw_stretch_pic_fn      g_fn_stretch_pic;
static draw_stretch_pic_quad_fn g_fn_stretch_pic_quad;
static alloc_tris_fn            g_fn_alloc_tris;
static draw_small_str_fn        g_fn_small_str;
static font_get_glyph_fn        g_fn_get_glyph;
static player_hud_update_fn     g_fn_hud_internal_update;
static player_bool_fn           g_fn_is_in_game_menu;
static player_bool_fn           g_fn_should_show_cursor;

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

static void draw_font_line(void *gui, void *family, int prop, float x, float y, const char *line,
                                        const float rgba[4], float scale)
{
    void *font, *mat = NULL;
    float inv_w = 0.0f, inv_h = 0.0f, char_w = 8.0f, char_h = 16.0f;
    float s, baseline, cur_x = x;
    const unsigned char *p = (const unsigned char *)line;
    if (!g_fn_get_glyph || (!family && !g_default_font_addr) || !g_fn_stretch_pic) {
        g_fn_small_str(gui, x, y, line, rgba, 1, scale);
        return;
    }
    font = family ? family : *g_default_font_addr;
    if (!font || !resolve_font_info(font, &mat, &inv_w, &inv_h)) {
        g_fn_small_str(gui, x, y, line, rgba, 1, scale);
        return;
    }
    engine_font_char_size(&char_w, &char_h);
    s = engine_font_scale() * scale;
    baseline = y + char_h * scale;
    *(uint32_t *)((uint8_t *)gui + SH_HUD_GUI_COLOR_OFF) = pack_rgba(rgba);
    while (*p) {
        const sh_hud_glyph_info *g;
        if (p[0] == '^' && p[1] != '\0' && (unsigned char)(p[1] - '0') < 0x41u) {
            p += 2;
            continue;
        }
        g = g_fn_get_glyph(font, (uint32_t)*p);
        if (g) {
            if (g->width > 0 && g->height > 0) {
                float s1 = ((float)g->s - 0.5f) * inv_w;
                float t1 = ((float)g->t - 0.5f) * inv_h;
                float s2 = ((float)((uint32_t)g->s + (uint32_t)g->width) + 0.5f) * inv_w;
                float t2 = ((float)((uint32_t)g->t + (uint32_t)g->height) + 0.5f) * inv_h;
                float gx = cur_x + (float)g->left * s;
                float gy = baseline - (float)g->top * s;
                float gw = ((float)g->width + 1.0f) * s;
                float gh = ((float)g->height + 1.0f) * s;
                g_fn_stretch_pic(gui, gx, gy, 0.0f, gw, gh, s1, t1, s2, t2, mat);
            }
            cur_x += prop ? (float)g->x_skip * s : char_w * scale;
        } else {
            cur_x += char_w * scale;
        }
        p++;
    }
}

static void draw_text_multiline(void *gui, const sh_hud_op *op)
{
    float char_w = 8.0f, char_h = 16.0f, cur_y = op->y;
    const char *p = op->text;
    int prop = (op->flags & SH_HUD_FLAG_PROPORTIONAL) != 0;
    engine_font_char_size(&char_w, &char_h);
    while (*p) {
        const char *nl = strchr(p, '\n');
        char buf[sizeof op->text];
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        memcpy(buf, p, len);
        buf[len] = '\0';
        if (len) {
            float x = op->x;
            if (op->align) {
                float width;
                measure_family(op->font, buf, op->scale, prop, &width, NULL);
                x -= op->align == 1 ? width : width * 0.5f;
            }
            if (prop || op->font) draw_font_line(gui, op->font, prop, x, cur_y, buf, op->rgba, op->scale);
            else g_fn_small_str(gui, x, cur_y, buf, op->rgba, 1, op->scale);
        }
        if (!nl) break;
        cur_y += char_h * op->scale;
        p = nl + 1;
    }
}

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
                if (fn(lp) != 0) return 1;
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

static void detour_player_hud_internal_update(void *hud, void *render_state)
{
    int suppress = hud_suppressed_by_menu_or_pause() ||
                   (sh_script_hud_op_count() == 0 && hud_local_player_dead_or_incap());
    if (hud) restore_live_masks(hud, suppress);
    if (hud && !suppress) apply_live_masks(hud);
    ((player_hud_update_fn)g_tramp_hud_update)(hud, render_state);
    if (hud && !suppress) apply_live_masks(hud);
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
    return (g_fn_stretch_pic && g_fn_small_str && g_debug_hud_ptr_addr) ? 1 : 0;
}

#endif /* SH_SCRIPT_PURE */
