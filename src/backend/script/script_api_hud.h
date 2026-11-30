/* script_api_hud.h -- Renderer-agnostic 2D HUD drawing (on.hud_paint via
 * idDebugHUDLocal::Render + idRenderModelGui) and 3D Play-mode drawing
 * (draw3d.*) for the DOOM 2016 Engine API. Identical on Vulkan and OpenGL.
 *
 * Thread safety: Lua fills a game-thread staging buffer during sh_script_tick
 * and swaps atomically under an SRWLOCK; the render overlay hook drains the
 * committed buffer into idRenderModelGui without ever touching Lua!
 *
 * Lua 2D HUD API (passed to on.hud_paint(key, fn(hud))):
 *   hud.width, hud.height
 *   hud.rect(x, y, w, h, rgba)
 *   hud.outline(x, y, w, h, thickness, rgba)
 *   hud.bar(x, y, w, h, frac, fg_rgba, bg_rgba)
 *   hud.image(x, y, w, h, material, [rgba], [uv])
 *   hud.text(x, y, str, [rgba], [scale])
 */
#ifndef SH_SCRIPT_API_HUD_H
#define SH_SCRIPT_API_HUD_H

#include <stddef.h>
#include <stdint.h>
#include "../signatures.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SH_HUD_OP_MAX 2048

enum sh_hud_op_kind {
    SH_HUD_OP_RECT = 1,
    SH_HUD_OP_IMAGE,
    SH_HUD_OP_TEXT
};

typedef struct sh_hud_op {
    int   kind;
    float x, y, w, h;
    float s1, t1, s2, t2;
    float rgba[4];
    float scale;
    char  text[160]; /* material name for IMAGE, text string for TEXT */
} sh_hud_op;

void sh_script_hud_register(void);
void sh_script_hud_reset(void);
void sh_script_hud_tick(void); /* runs on.hud_paint hooks on game thread and commits frame queue */

/* Pure queue inspection (for unit tests and the overlay renderer). */
int sh_script_hud_copy_ops(sh_hud_op *out, int cap);
int sh_script_hud_op_count(void);
void sh_script_hud_set_screen_size(float w, float h);
int sh_script_draw3d_line_count(void);

#ifndef SH_SCRIPT_PURE
int sh_script_hud_install(const uint8_t *module_base);
#endif

enum sh_hud_sig {
    SH_HUD_SIG_RENDER_OVERLAYS,
    SH_HUD_SIG_DEBUG_HUD_RENDER,
    SH_HUD_SIG_DRAW_STRETCH_PIC,
    SH_HUD_SIG_DRAW_SMALL_STRING,
    SH_HUD_SIG_COUNT
};
extern const sig_entry SH_HUD_SIGNATURES[];

/* Offset in RenderOverlays of `mov rax, [rip+disp32]` loading g_debugHUD singleton. */
#define SH_HUD_OVERLAYS_DEBUG_HUD_OFF 0x12Au
/* Offset in idRenderModelGui of packed RGBA uint32 color. */
#define SH_HUD_GUI_COLOR_OFF          0xE90u

#ifdef __cplusplus
}
#endif

#endif /* SH_SCRIPT_API_HUD_H */
