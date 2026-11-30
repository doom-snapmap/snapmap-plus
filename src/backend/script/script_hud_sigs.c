/* script_hud_sigs.c -- build 13954591 dual-renderer signatures for
 * renderer-agnostic 2D HUD overlays (RenderOverlays, idDebugHUDLocal::Render,
 * idRenderModelGui::DrawStretchPic [rect + 4-corner quad], AllocTris,
 * DrawSmallStringExt, DrawSmallChar, idFont::GetGlyphInfo), granular stock HUD
 * widget masks (idPlayerHud::InternalUpdate, RestoreState), and Play-mode
 * interactive cursor (idPlayer::IsInGameMenuActive, ShouldShowCursor). */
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
    { "GuiDrawStretchPicQuad",
      "40 55 53 56 41 54 41 56 41 57 48 8D 6C 24 98 48 81 EC 68 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4",
      0x158FF10u, 0x1590F60u },
    { "GuiAllocTris",
      "48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 30 4C 8B F1 41 8B D9 48 8B 89 E0 4E",
      0x158E6B0u, 0x158F710u },
    { "GuiDrawSmallChar",
      "48 8B C4 48 89 58 08 F3 0F 11 48 10 57 48 81 EC 00 01 00 00 0F 29 70 E8 48 8B D9 48 8B 0D ?? ?? ?? ??",
      0x158F800u, 0x1590850u },
    { "FontGetGlyphInfo",
      "89 54 24 10 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 58 48 8B D9 48 8B 49 38 48 85",
      0x17C40E0u, 0x17C51A0u },
    { "PlayerHudInternalUpdate",
      "48 89 5C 24 10 55 56 57 48 83 EC 20 48 8B F9 48 8B F2 48 8B 0D ?? ?? ?? ?? 48 8B 01 FF 90 28 03",
      0xDFF110u, 0xDFE5D0u },
    { "PlayerHudRestoreState",
      "48 89 5C 24 08 57 48 83 EC 20 48 8D 99 50 06 00 00 48 8B F9 8B 03 48 8D 53 04 3B 02 75 1B 3D FE",
      0xE01950u, 0xE00E10u },
    { "PlayerIsInGameMenuActive",
      "40 57 48 83 EC 20 48 83 B9 88 42 00 00 00 48 8B F9 74 29 48 8B 0D ?? ?? ?? ?? 48 8B 01 FF 90 40",
      0xE2E620u, 0xE2DB10u },
    { "PlayerShouldShowCursor",
      "40 53 48 83 EC 20 83 B9 9C EA 00 00 0E 48 8B D9 74 1B 48 8B 01 FF 90 70 01 00 00 83 F8 05 74 0D",
      0xE239A0u, 0xE22E80u },
    { NULL, NULL, 0, 0 }
};
