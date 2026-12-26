/* script_api_hud.h -- Renderer-agnostic 2D HUD drawing (on.hud_paint via
 * idDebugHUDLocal::Render + idRenderModelGui), 2D vector geometry (AllocTris),
 * rotated quads, idFont glyph metrics, world-to-screen projection, granular
 * stock HUD widget hide masks (idPlayerHud::InternalUpdate / RestoreState),
 * Play-mode interactive cursor (idPlayer::IsInGameMenuActive / ShouldShowCursor
 * + idCursor), and 3D Play-mode drawing (draw3d.*). Identical on VK and GL.
 *
 * Thread safety: Lua fills a game-thread staging buffer during sh_script_tick
 * and swaps atomically under an SRWLOCK; the render overlay hook drains the
 * committed buffer into idRenderModelGui without ever touching Lua. */
#ifndef SH_SCRIPT_API_HUD_H
#define SH_SCRIPT_API_HUD_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "../../../signatures.h"
#include "script_hud_state.h"
#include "../../../player_hud.h"
#include "../player/script_api_camera.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SH_HUD_OP_MAX 2048

enum sh_hud_op_kind {
    SH_HUD_OP_RECT = 1,
    SH_HUD_OP_IMAGE,
    SH_HUD_OP_TEXT,
    SH_HUD_OP_IMAGE_ROT,
    SH_HUD_OP_LINE,
    SH_HUD_OP_CIRCLE,
    SH_HUD_OP_ARC,
    SH_HUD_OP_QUAD,
    SH_HUD_OP_MOVIE
};

#define SH_HUD_FLAG_FILLED       0x01u
#define SH_HUD_FLAG_PROPORTIONAL 0x02u

typedef struct sh_hud_op {
    int      kind;
    unsigned flags;
    float    x, y, w, h;          /* RECT/IMAGE/IMAGE_ROT/TEXT; LINE: (x,y)->(w,h); CIRCLE/ARC: cx=x, cy=y, r=w */
    float    s1, t1, s2, t2;      /* UV rect for IMAGE / IMAGE_ROT */
    float    rgba[4];
    float    scale;               /* TEXT scale; IMAGE_ROT angle_deg; LINE/CIRCLE/ARC thickness */
    float    start_deg;           /* ARC start angle in degrees */
    float    end_deg;             /* ARC end angle in degrees */
    int      segments;            /* CIRCLE / ARC tessellation segments */
    void    *font;                /* named idFont, or NULL for the console family */
    sh_custom_font *custom;
    float    shear_x, shear_y, tracking;
    float    quad[4][4];           /* perimeter order, each corner x,y,s,t */
    int      align;
    uint64_t movie;
    int      movie_ms;
    char     text[SH_HUD_KEY_CAP];           /* material name for IMAGE/IMAGE_ROT, text string for TEXT */
} sh_hud_op;

/* 48-byte idDrawVert matching idRenderModelGui::DrawStretchPic / AllocTris. */
typedef struct sh_hud_draw_vert {
    float    xyz[3];     /* +0x00 */
    float    st[2];      /* +0x0C */
    uint32_t normal;     /* +0x14 */
    uint32_t tangent;    /* +0x18 (0x7f7f7f7f) */
    uint32_t color;      /* +0x1C (packed RGBA) */
    float    vmtr_tc[2]; /* +0x20 */
    uint16_t vmtr_sb[4]; /* +0x28 */
} sh_hud_draw_vert;

/* 10-byte glyphInfo_t returned by idFont::GetGlyphInfo (VK 0x1417C40E0 / GL 0x1417C51A0). */
#pragma pack(push, 1)
typedef struct sh_hud_glyph_info {
    uint8_t  width;
    uint8_t  height;
    int8_t   top;
    int8_t   left;
    uint8_t  x_skip;
    uint8_t  pad;
    uint16_t s;
    uint16_t t;
} sh_hud_glyph_info;
#pragma pack(pop)

/* Optional pure-test glyph advance provider (returns xSkip in HUD pixels for a codepoint). */
typedef float (*sh_hud_glyph_advance_fn)(uint32_t ch);

void sh_script_hud_register(void);
void sh_script_hud_reset(void);
void sh_script_hud_tick(void); /* runs on.hud_paint hooks on game thread and commits frame queue */

/* Pure queue & geometry inspection (for unit tests and the overlay renderer). */
int  sh_script_hud_copy_ops(sh_hud_op *out, int cap);
int  sh_script_hud_op_count(void);
void sh_script_hud_set_screen_size(float w, float h);
int  sh_script_hud_read_gui_size(const void *gui, float *out_w, float *out_h);
int  sh_script_draw3d_line_count(void);
int  sh_script_draw3d_line_depth(int index);

/* Pure geometry helpers (rotated quad corners, 2D vector tessellation, projection, text metrics). */
void sh_script_hud_rotated_quad(float x, float y, float w, float h, float angle_deg,
                                float s1, float t1, float s2, float t2,
                                float v0[4], float v1[4], float v2[4], float v3[4]);
int  sh_script_hud_tessellate_line(float x1, float y1, float x2, float y2, float thickness,
                                   uint32_t color, sh_hud_draw_vert *verts, int max_verts,
                                   uint16_t *indices, int max_indices, int *out_nverts, int *out_nindices);
int  sh_script_hud_tessellate_circle(float cx, float cy, float radius, int filled, float thickness,
                                     int segments, uint32_t color,
                                     sh_hud_draw_vert *verts, int max_verts,
                                     uint16_t *indices, int max_indices, int *out_nverts, int *out_nindices);
int  sh_script_hud_tessellate_arc(float cx, float cy, float radius, float start_deg, float end_deg,
                                  float thickness, int segments, uint32_t color,
                                  sh_hud_draw_vert *verts, int max_verts,
                                  uint16_t *indices, int max_indices, int *out_nverts, int *out_nindices);
int  sh_script_hud_project_point(const sh_camera_snapshot *cam, float sw, float sh,
                                 const float world[3], float *out_sx, float *out_sy, int *out_visible);
void sh_script_hud_measure_text(const char *text, float scale, int proportional,
                                float *out_w, float *out_h);

/* Pure stock HUD mask & Play-mode cursor helpers (also used by unit tests). */
int  sh_script_hud_widget_bit(const char *name, uint32_t *out_mask, int *out_is_special);
void sh_script_hud_stock_masks(uint32_t *hide, uint32_t *show, uint32_t *sp_hide, uint32_t *sp_show);
void sh_script_hud_apply_stock_masks(uint32_t *hud_elements, uint32_t *special_elements);
void sh_script_hud_clear_owner(const char *salt);
int  sh_script_hud_cursor_enabled(void);
void sh_script_hud_set_cursor_pos(float x, float y);
void sh_script_hud_set_test_camera(const sh_camera_snapshot *cam);
void sh_script_hud_set_glyph_provider(sh_hud_glyph_advance_fn fn, float line_h);

/* UiFontList starts at the list LEA. Its E8 at +10 calls the resource
 * loader even when the loader's internal name lookup has been hooked. */
static inline const uint8_t *sh_hud_font_loader(const uint8_t *site)
{
    int32_t displacement;
    if (!site || site[10] != 0xe8) return NULL;
    memcpy(&displacement, site + 11, sizeof displacement);
    return site + 15 + displacement;
}

typedef void *(*sh_hud_load_font_fn)(void *, const char *, int, int);
#ifdef SH_SCRIPT_PURE
void sh_script_hud_register_test_custom_font(sh_custom_font *font);
void sh_script_hud_test_config(const sh_player_hud_config *cfg);
void sh_script_hud_test_glyph(const sh_hud_op *op, float origin, float baseline, float x, float y,
                              float w, float h, float out[4][4]);
void sh_script_hud_test_font(void *list, sh_hud_load_font_fn load);
void sh_script_hud_test_world(int error, int load, int recovery, int world, int session);
void sh_script_hud_test_update(void *hud, void (*restore)(void *), int suppressed);
void sh_script_hud_test_native_visor(int ready);
int  sh_script_hud_test_native_demon_state(float *out_health, float *out_health_frac, float *out_timer_rem,
                                           int *out_show_visor, char *out_title, size_t title_cap);
int  sh_script_hud_test_native_equipment_state(float *out_progress, int *out_ready, char *out_icon, size_t icon_cap);
int  sh_script_hud_test_native_prompt_state(char *out_text, size_t text_cap, char *out_bind, size_t bind_cap,
                                            float *out_progress);
int  sh_script_hud_test_native_transmission_state(char *out_speaker, size_t speaker_cap, char *out_text,
                                                  size_t text_cap, int *out_face, float *out_duration);
#else
int sh_script_hud_install(const uint8_t *module_base);
#endif

/* Offset in RenderOverlays of `mov rax, [rip+disp32]` loading g_debugHUD singleton. */
#define SH_HUD_OVERLAYS_DEBUG_HUD_OFF 0x12Au

/* Verified build 13954591 RIP-relative offsets inside DrawSmallChar (identical VK & GL). */
#define SH_HUD_SMALLCHAR_FONT_OFF     0x1Bu   /* 48 8B 0D disp32 -> idFont** */
#define SH_HUD_SMALLCHAR_W_OFF        0x7Bu   /* F3 0F 10 0D disp32 -> float SMALLCHAR_W */
#define SH_HUD_SMALLCHAR_H_OFF        0x94u   /* F3 44 0F 58 3D disp32 -> float SMALLCHAR_H */
#define SH_HUD_SMALLCHAR_SCALE_OFF    0xADu   /* F3 44 0F 10 0D disp32 -> float fontScale */

/* Verified build 13954591 detour windows (clean, RIP-relative-free, identical VK & GL). */
#define SH_HUD_INTERNAL_UPDATE_STOLEN 15u
#define SH_HUD_IN_GAME_MENU_STOLEN    14u
#define SH_HUD_SHOW_CURSOR_STOLEN     16u

/* Verified build 13954591 idRenderModelGui offsets (identical on Vulkan and OpenGL;
 * see SetScreenBounds VK 0x141590CE0 and GetScreenHeight VK 0x1415907B0 / GL 0x1415917E0). */
#define SH_HUD_GUI_BOUNDS_DIRTY_OFF   0xA8u   /* float minX, minZ, minY, maxX, maxZ, maxY */
#define SH_HUD_GUI_SCALE_OFF          0xF8u   /* float xScale (+0xF8), yScale (+0xFC) */
#define SH_HUD_GUI_BOUNDS_OFF         0x198u  /* int32 screenBounds[4] (x0, y0, x1, y1) */
#define SH_HUD_GUI_COLOR_OFF          0xE90u  /* uint32 packed RGBA */
#define SH_HUD_GUI_FLAGS_OFF          0x4EC8u /* uint8 flags (bit 0 = virtual scaled bounds) */
#define SH_HUD_GUI_VIRT_OFF           0x4ECCu /* float virtualW (+0x4ECC), virtualH (+0x4ED0) */

/* idPlayer embeds its HUD in both images (build 13954591). */
#define SH_HUD_PLAYER_HUD_OFF           0xE768u
#define SH_HUD_PLAYER_APPLIED_STATE_OFF 0x334u  /* int32 appliedHudState */
#define SH_HUD_PLAYER_ELEMENTS_OFF      0x340u  /* uint32 hudElements */
#define SH_HUD_PLAYER_SPECIAL_OFF       0x344u  /* uint32 specialHudElements */

/* Verified build 13954591 idCommonLocal -> idCursor offsets (identical VK & GL;
 * idCommonLocal::Frame passes common + 0x108D0 to idCursor::ProcessEvent / Render). */
#define SH_HUD_COMMON_CURSOR_OFF      0x108D0u
#define SH_HUD_CURSOR_X_OFF           0x0Cu   /* int32 mouseX */
#define SH_HUD_CURSOR_Y_OFF           0x10u   /* int32 mouseY */

/* Offset in idGameLocal of Play's idRenderWorldLocal* (identical VK & GL; sdk_runtime.c). */
#define SH_HUD_GAME_RENDER_WORLD_OFF  0x285BF0u
/* idGameLocal::GetLocalPlayer vtable offset (verified in idPlayerHud::InternalUpdate). */

#ifdef __cplusplus
}
#endif

#endif /* SH_SCRIPT_API_HUD_H */
