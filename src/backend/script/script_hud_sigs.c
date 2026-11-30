/* script_hud_sigs.c -- build 13954591 dual-renderer signatures for
 * renderer-agnostic 2D HUD overlays (RenderOverlays, idDebugHUDLocal::Render,
 * idRenderModelGui::DrawStretchPic, DrawSmallStringExt). */
#include <stddef.h>
#include "script_api_hud.h"

const sig_entry SH_HUD_SIGNATURES[] = {
    { "RenderOverlays",
      "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 30 8B F2",
      0x1679350u, 0x167A4A0u },
    { "DebugHudRender",
      "40 55 57 48 81 EC C8 00 00 00",
      0x1684C00u, 0x1685D20u },
    { "GuiDrawStretchPic",
      "48 8B C4 48 81 EC A8 00 00 00 F3 0F 10 AC 24 F8 00 00 00",
      0x448390u, 0x447270u },
    { "GuiDrawSmallStringExt",
      "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 70 48 8B B4 24 A0 00 00 00",
      0x1590430u, 0x1591480u },
    { NULL, NULL, 0, 0 }
};
