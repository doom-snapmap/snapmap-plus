/* script_platform_sigs_test.c -- verifies EVERY build 13954591 dual-renderer
 * signature, detour prologue boundary, RIP-load/callsite opcode, and layout
 * assumption across Phases 3-5 (player, camera, weapon, hud, audio, snapmap)
 * against both DOOMx64vk.exe and DOOMx64.exe. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "signatures.h"
#include "engine_globals.h"
#include "host_image.h"
#include "x64_len.h"
#include "script/script_api_player.h"
#include "script/script_api_camera.h"
#include "script/script_api_weapon.h"
#include "script/script_api_hud.h"
#include "script/script_api_audio.h"
#include "script/script_api_snapmap.h"
#include "script/script_event_bus.h"
#include "script/script_api_net.h"
#include "script/script_api_common.h"
#include "script/script_api_combat.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

#include "image_map.h"

static void check_table(const uint8_t *base, int vk, const char *group,
                        const sig_entry *tbl, int expected_count, uint32_t *out_rva)
{
    int n;
    for (n = 0; tbl[n].name; n++) {
        sig_result r;
        out_rva[n] = 0;
        if (sig_resolve_one(base, &tbl[n], &r) != SIG_OK || !r.addr) {
            printf("FAIL [%s] %s did not resolve uniquely\n", group, tbl[n].name);
            g_fail = 1;
            continue;
        }
        CHECK(r.rva == (vk ? tbl[n].rva_vk : tbl[n].rva_gl));
        out_rva[n] = r.rva;
        printf("  [%-7s] %-26s rva=0x%X\n", group, tbl[n].name, r.rva);
    }
    CHECK(n == expected_count);
}

static void check_clean_detour(const uint8_t *base, uint32_t rva, size_t expected_stolen, const char *name)
{
    unsigned flags = 0;
    size_t got;
    if (!rva) return;
    got = sh_x64_stolen_boundary(base + rva, 64, 14, 48, &flags);
    if (got != expected_stolen || (flags & (SH_X64_RIP_RELATIVE | SH_X64_BRANCH_REL | SH_X64_LEAVES)) != 0) {
        printf("FAIL detour %s: got=%zu expected=%zu flags=0x%X\n", name, got, expected_stolen, flags);
        g_fail = 1;
    }
}

static void check_rip_load_detour(const uint8_t *base, uint32_t rva, size_t expected_stolen,
                                  size_t rip_off, const char *name)
{
    unsigned flags = 0;
    size_t got;
    const uint8_t *p;
    if (!rva) return;
    p = base + rva;
    got = sh_x64_stolen_boundary(p, 64, 14, 48, &flags);
    if (got != expected_stolen || (flags & (SH_X64_BRANCH_REL | SH_X64_LEAVES)) != 0 ||
        p[rip_off] != 0x48 || p[rip_off + 1] != 0x8B || (p[rip_off + 2] & 0xC7) != 0x05) {
        printf("FAIL rip-load detour %s: got=%zu expected=%zu flags=0x%X op=%02X %02X %02X\n",
               name, got, expected_stolen, flags, p[rip_off], p[rip_off + 1], p[rip_off + 2]);
        g_fail = 1;
    }
}

static void check_image(const char *path)
{
    wchar_t wide[MAX_PATH];
    uint32_t size = 0;
    uint8_t *base = test_image_read32(path, &size);
    const sh_build_identity *identity;
    uint32_t r_player[SH_PLAYER_SIG_COUNT];
    uint32_t r_cam[SH_CAM_SIG_COUNT];
    uint32_t r_weap[SH_WEAP_SIG_COUNT];
    uint32_t r_hud[SH_HUD_SIG_COUNT];
    uint32_t r_audio[SH_AUDIO_SIG_COUNT];
    uint32_t r_sm[SH_SM_SIG_COUNT];
    uint32_t r_evbus[SH_EVBUS_SIG_COUNT];
    uint32_t r_net[SH_NET_SIG_COUNT];
    int vk;

    if (!base) { printf("FAIL cannot map %s\n", path); g_fail = 1; return; }
    MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH);
    identity = sh_host_test_bind_image(base, wide);
    if (!identity) { printf("FAIL %s is not a supported executable\n", path); g_fail = 1; free(base); return; }
    vk = identity->vulkan;
    printf("image %s: %s\n", path, identity->label);

    check_table(base, vk, "player",  SH_PLAYER_SIGNATURES,  SH_PLAYER_SIG_COUNT, r_player);
    check_table(base, vk, "camera",  SH_CAMERA_SIGNATURES,  SH_CAM_SIG_COUNT,    r_cam);
    check_table(base, vk, "weapon",  SH_WEAPON_SIGNATURES,  SH_WEAP_SIG_COUNT,   r_weap);
    check_table(base, vk, "hud",     SH_HUD_SIGNATURES,     SH_HUD_SIG_COUNT,    r_hud);
    check_table(base, vk, "audio",   SH_AUDIO_SIGNATURES,   SH_AUDIO_SIG_COUNT,  r_audio);
    check_table(base, vk, "snapmap", SH_SNAPMAP_SIGNATURES, SH_SM_SIG_COUNT,     r_sm);
    check_table(base, vk, "evbus",   SH_EVENT_BUS_SIGNATURES, SH_EVBUS_SIG_COUNT, r_evbus);
    check_table(base, vk, "net",     SH_NET_SIGNATURES,     SH_NET_SIG_COUNT,    r_net);

    /* Detour prologue boundary checks */
    check_clean_detour(base, r_player[SH_PLAYER_SIG_FILTER_USERCMD],   SH_PLAYER_FILTER_CMD_STOLEN, "FilterUserCmd");
    check_rip_load_detour(base, r_player[SH_PLAYER_SIG_PHYSICS_EVALUATE], SH_PLAYER_EVAL_STOLEN, SH_PLAYER_EVAL_RIP_LOAD, "PlayerPhysEvaluate");
    check_clean_detour(base, r_player[SH_PLAYER_SIG_HANDLE_3P_ANIM],   SH_PLAYER_HANDLE_3P_STOLEN,  "HandleThirdPersonAnim");
    check_rip_load_detour(base, r_player[SH_PLAYER_SIG_APPLY_3P_DELTAS], SH_PLAYER_APPLY_3P_DELTAS_STOLEN, SH_PLAYER_APPLY_3P_DELTAS_RIP_LOAD, "ApplyThirdPersonAnimDeltas");

    /* P1: verify HandleThirdPersonAnim reads body->thirdPersonFlags (+0x5484) into r8d before Apply3PAnimDeltas,
     * and AlignedEntityStopAnim checks body->baseAnimInfo.curAliasHandle (+0x5038) */
    if (r_player[SH_PLAYER_SIG_HANDLE_3P_ANIM]) {
        const uint8_t *h3p = base + r_player[SH_PLAYER_SIG_HANDLE_3P_ANIM];
        CHECK(h3p[0x1A1] == 0x44 && h3p[0x1A2] == 0x8B && h3p[0x1A3] == 0x83 &&
              *(const uint32_t *)(h3p + 0x1A4) == SH_ALIGNED_3P_FLAGS_OFF);
    }
    if (r_player[SH_PLAYER_SIG_ALIGNED_STOP_ANIM]) {
        const uint8_t *st = base + r_player[SH_PLAYER_SIG_ALIGNED_STOP_ANIM];
        CHECK(st[0x24] == 0x0F && st[0x25] == 0xB7 && st[0x26] == 0x81 &&
              *(const uint32_t *)(st + 0x27) == SH_ALIGNED_BASE_ANIM_OFF);
    }
    check_rip_load_detour(base, r_cam[SH_CAM_SIG_CALC_RENDER_VIEW],    SH_CAM_CALC_RV_STOLEN, SH_CAM_CALC_RV_RIP_LOAD, "CalculateRenderView");
    check_clean_detour(base, r_cam[SH_CAM_SIG_PRESENT_3P_BODY],        SH_CAM_PRESENT_3P_STOLEN,    "PresentThirdPersonBody");
    check_clean_detour(base, r_cam[SH_CAM_SIG_UPDATE_3P_ANIM],         SH_CAM_UPDATE_3P_STOLEN,     "UpdateThirdPersonAnim");
    check_clean_detour(base, r_weap[SH_WEAP_SIG_SELECT_WEAPON],        SH_WEAP_SELECT_STOLEN,       "SelectWeapon");
    check_clean_detour(base, r_weap[SH_WEAP_SIG_INIT_FOR_FIRE],        SH_WEAP_INIT_FOR_FIRE_STOLEN,"WeaponInitForFire");
    if (r_weap[SH_WEAP_SIG_HANDS_COOK_CALL] && r_weap[SH_WEAP_SIG_COOK_NODE_LENGTH]) {
        const uint8_t *call = base + r_weap[SH_WEAP_SIG_HANDS_COOK_CALL];
        int32_t delta;
        memcpy(&delta, call + 1, sizeof delta);
        CHECK(call[0] == 0xe8 && call + 5 + delta == base + r_weap[SH_WEAP_SIG_COOK_NODE_LENGTH]);
        check_clean_detour(base, r_weap[SH_WEAP_SIG_COOK_NODE_LENGTH], 16, "Hands cook duration");
    }
    if (r_weap[SH_WEAP_SIG_UPDATE_RESERVE_CALL]) {
        const uint8_t *call = base + r_weap[SH_WEAP_SIG_UPDATE_RESERVE_CALL];
        int32_t delta;
        memcpy(&delta, call + 1, sizeof delta);
        CHECK(call[0] == 0xe8 && call + 5 + delta == base + r_weap[SH_WEAP_SIG_WEAPON_GET_AMMO_ITEM]);
    }
    check_clean_detour(base, r_weap[SH_WEAP_SIG_WEAPON_GET_AMMO_ITEM],
                       SH_WEAP_GET_AMMO_ITEM_STOLEN, "WeaponGetAmmoItem");
    if (r_weap[SH_WEAP_SIG_HANDS_SWITCH_ON_EMPTY]) {
        const uint8_t *entry = base + r_weap[SH_WEAP_SIG_HANDS_SWITCH_ON_EMPTY];
        unsigned flags = 0;
        CHECK(sh_x64_stolen_boundary(entry, 64, 14, 48, &flags) == SH_WEAP_SWITCH_EMPTY_STOLEN);
        CHECK(entry[SH_WEAP_SWITCH_EMPTY_CALL_OFF] == 0xe8 && (flags & SH_X64_BRANCH_REL));
    }
    check_clean_detour(base, r_weap[SH_WEAP_SIG_RELOAD_FOR_MODE], SH_WEAP_RELOAD_STOLEN, "WeaponReloadForFireMode");
    check_clean_detour(base, r_weap[SH_WEAP_SIG_PLAYER_HUD_UPDATE_INFO], SH_WEAP_HUD_UPDATE_STOLEN, "PlayerHudUpdateHudInfo");
    check_clean_detour(base, r_weap[SH_WEAP_SIG_WEAPON_SELECT_QUICK_FLIP], SH_WEAP_QUICK_FLIP_STOLEN, "WeaponSelectQuickFlip");
    if (r_weap[SH_WEAP_SIG_WEAPON_SELECT_QUICK_FLIP]) {
        const uint8_t *qf = base + r_weap[SH_WEAP_SIG_WEAPON_SELECT_QUICK_FLIP];
        int32_t d_sel = 0;
        uint32_t sel_rva;
        CHECK(qf[SH_WEAP_QF_GET_HANDLER_CALL_OFF] == 0xE8);
        CHECK(qf[SH_WEAP_QF_GET_PLAYER_CALL_OFF] == 0xE8);
        CHECK(qf[SH_WEAP_QF_DEADZONE_LOAD_OFF] == 0xF3 && qf[SH_WEAP_QF_DEADZONE_LOAD_OFF + 1] == 0x0F &&
              qf[SH_WEAP_QF_DEADZONE_LOAD_OFF + 2] == 0x10 && qf[SH_WEAP_QF_DEADZONE_LOAD_OFF + 3] == 0x1D);
        CHECK(qf[SH_WEAP_QF_GET_WEDGE_CALL_OFF] == 0xE8);
        CHECK(qf[SH_WEAP_QF_SELECT_DECL_CALL_OFF] == 0xE8);
        memcpy(&d_sel, qf + SH_WEAP_QF_SELECT_DECL_CALL_OFF + 1, sizeof d_sel);
        sel_rva = (uint32_t)(r_weap[SH_WEAP_SIG_WEAPON_SELECT_QUICK_FLIP] + SH_WEAP_QF_SELECT_DECL_CALL_OFF + 5 + d_sel);
        CHECK(sel_rva == (vk ? 0xE446A0u : 0xE43B80u));
    }
    if (r_weap[SH_WEAP_SIG_AMMO_GET_MAX_COUNT]) {
        const uint8_t *entry = base + r_weap[SH_WEAP_SIG_AMMO_GET_MAX_COUNT];
        unsigned flags = 0;
        int32_t d_call = 0;
        uint32_t tgt_rva;
        CHECK(sh_x64_stolen_boundary(entry, 64, 14, 48, &flags) == SH_WEAP_AMMO_MAX_STOLEN);
        CHECK(entry[SH_WEAP_AMMO_MAX_CALL_OFF] == 0xE8 && (flags & SH_X64_BRANCH_REL));
        CHECK((flags & (SH_X64_RIP_RELATIVE | SH_X64_LEAVES)) == 0);
        memcpy(&d_call, entry + SH_WEAP_AMMO_MAX_CALL_OFF + 1, sizeof d_call);
        tgt_rva = (uint32_t)(r_weap[SH_WEAP_SIG_AMMO_GET_MAX_COUNT] + SH_WEAP_AMMO_MAX_CALL_OFF + 5 + d_call);
        CHECK(tgt_rva == (vk ? 0xEF3F60u : 0xEF33E0u));
    }
    check_clean_detour(base, r_weap[SH_WEAP_SIG_LEVEL_STATS_FIND_OR_ADD], SH_WEAP_LEVEL_STATS_STOLEN, "LevelStatsFindOrAddWeapon");
    if (r_weap[SH_WEAP_SIG_LEVEL_STATS_FIND_OR_ADD]) {
        const uint8_t *entry = base + r_weap[SH_WEAP_SIG_LEVEL_STATS_FIND_OR_ADD];
        int32_t d_call = 0;
        uint32_t tgt_rva;
        CHECK(entry[SH_WEAP_LEVEL_STATS_RESIZE_OFF] == 0xE8u);
        memcpy(&d_call, entry + SH_WEAP_LEVEL_STATS_RESIZE_OFF + 1, sizeof d_call);
        tgt_rva = (uint32_t)(r_weap[SH_WEAP_SIG_LEVEL_STATS_FIND_OR_ADD] + SH_WEAP_LEVEL_STATS_RESIZE_OFF + 5 + d_call);
        CHECK(tgt_rva == (vk ? 0xCA7890u : 0xCA6F80u));
    }
    check_clean_detour(base, r_weap[SH_WEAP_SIG_SELECT_WEAPON_BY_DECL], SH_WEAP_SELECT_DECL_STOLEN, "PlayerSelectWeaponByDeclExplicit");
    if (r_weap[SH_WEAP_SIG_SELECT_WEAPON_BY_DECL]) {
        const uint8_t *entry = base + r_weap[SH_WEAP_SIG_SELECT_WEAPON_BY_DECL];
        const uint8_t *cast_fn = NULL;
        CHECK(sh_weapon_decode_select_decl_cast(entry, &cast_fn) == 1 && cast_fn != NULL);
        if (cast_fn) {
            uint32_t cast_rva = (uint32_t)(cast_fn - base);
            CHECK(cast_rva == (vk ? 0x142C870u : 0x142C7D0u));
        }
    }
    check_clean_detour(base, r_hud[SH_HUD_SIG_PLAYER_HUD_INTERNAL_UPDATE], SH_HUD_INTERNAL_UPDATE_STOLEN, "PlayerHudInternalUpdate");
    check_clean_detour(base, r_hud[SH_HUD_SIG_PLAYER_IS_IN_GAME_MENU], SH_HUD_IN_GAME_MENU_STOLEN,  "PlayerIsInGameMenuActive");
    check_clean_detour(base, r_hud[SH_HUD_SIG_PLAYER_SHOULD_SHOW_CURSOR], SH_HUD_SHOW_CURSOR_STOLEN, "PlayerShouldShowCursor");
    check_clean_detour(base, r_sm[SH_SM_SIG_RUN_ACTION],               SH_SM_RUN_ACTION_STOLEN,     "SnapMapRunAction");
    check_clean_detour(base, r_sm[SH_SM_SIG_LOGIC_FIRE_DOACTION],      SH_SM_LOGIC_FIRE_STOLEN,     "LogicFireDoAction");
    check_clean_detour(base, r_sm[SH_SM_SIG_TL_UPDATE],                SH_SM_TL_UPDATE_STOLEN,      "TimelineUpdate");
    check_clean_detour(base, r_evbus[SH_EVBUS_SIG_PROCESS_EVENT_ARG_PTR], SH_EVBUS_PROCESS_STOLEN,  "ProcessEventArgPtr");
    check_clean_detour(base, r_net[SH_NET_SIG_LOBBY_HANDLE_RELIABLE],  SH_NET_HANDLE_RELIABLE_STOLEN, "NetLobbyHandleReliable");
    check_rip_load_detour(base, r_net[SH_NET_SIG_START_VOICE_CAPTURE], 16, 9, "StartSteamVoiceCapture");

    /* RenderOverlays + 0x12A must be mov rax, [rip+disp32] loading g_debugHUD */
    if (r_hud[SH_HUD_SIG_RENDER_OVERLAYS]) {
        const uint8_t *site = base + r_hud[SH_HUD_SIG_RENDER_OVERLAYS] + SH_HUD_OVERLAYS_DEBUG_HUD_OFF;
        CHECK(site[0] == 0x48 && site[1] == 0x8B && site[2] == 0x05);
    }

    /* GuiDrawSmallChar RIP-relative globals: g_default_font, SMALLCHAR_W, SMALLCHAR_H, g_font_scale */
    if (r_hud[SH_HUD_SIG_DRAW_SMALL_CHAR]) {
        uint32_t fn_rva = r_hud[SH_HUD_SIG_DRAW_SMALL_CHAR];
        const uint8_t *sc = base + fn_rva;
        int32_t disp = 0;
        uint32_t tgt;
        CHECK(sc[SH_HUD_SMALLCHAR_FONT_OFF] == 0x48 && sc[SH_HUD_SMALLCHAR_FONT_OFF + 1] == 0x8B &&
              sc[SH_HUD_SMALLCHAR_FONT_OFF + 2] == 0x0D);
        memcpy(&disp, sc + SH_HUD_SMALLCHAR_FONT_OFF + 3, 4);
        tgt = (uint32_t)(fn_rva + SH_HUD_SMALLCHAR_FONT_OFF + 7 + disp);
        CHECK(tgt == (vk ? 0x35EC978u : 0x3634798u));

        CHECK(sc[SH_HUD_SMALLCHAR_W_OFF] == 0xF3 && sc[SH_HUD_SMALLCHAR_W_OFF + 1] == 0x0F &&
              sc[SH_HUD_SMALLCHAR_W_OFF + 2] == 0x10 && sc[SH_HUD_SMALLCHAR_W_OFF + 3] == 0x0D);
        memcpy(&disp, sc + SH_HUD_SMALLCHAR_W_OFF + 4, 4);
        tgt = (uint32_t)(fn_rva + SH_HUD_SMALLCHAR_W_OFF + 8 + disp);
        CHECK(tgt == (vk ? 0x5DA45A4u : 0x46A9BF4u));

        CHECK(sc[SH_HUD_SMALLCHAR_H_OFF] == 0xF3 && sc[SH_HUD_SMALLCHAR_H_OFF + 1] == 0x44 &&
              sc[SH_HUD_SMALLCHAR_H_OFF + 2] == 0x0F && sc[SH_HUD_SMALLCHAR_H_OFF + 3] == 0x58 &&
              sc[SH_HUD_SMALLCHAR_H_OFF + 4] == 0x3D);
        memcpy(&disp, sc + SH_HUD_SMALLCHAR_H_OFF + 5, 4);
        tgt = (uint32_t)(fn_rva + SH_HUD_SMALLCHAR_H_OFF + 9 + disp);
        CHECK(tgt == (vk ? 0x5DA45A8u : 0x46A9BF8u));

        CHECK(sc[SH_HUD_SMALLCHAR_SCALE_OFF] == 0xF3 && sc[SH_HUD_SMALLCHAR_SCALE_OFF + 1] == 0x44 &&
              sc[SH_HUD_SMALLCHAR_SCALE_OFF + 2] == 0x0F && sc[SH_HUD_SMALLCHAR_SCALE_OFF + 3] == 0x10 &&
              sc[SH_HUD_SMALLCHAR_SCALE_OFF + 4] == 0x0D);
        memcpy(&disp, sc + SH_HUD_SMALLCHAR_SCALE_OFF + 5, 4);
        tgt = (uint32_t)(fn_rva + SH_HUD_SMALLCHAR_SCALE_OFF + 9 + disp);
        CHECK(tgt == (vk ? 0x35EB8F4u : 0x3633710u));
    }

    /* idCommon singleton (validator_manager) for idCursor at common + 0x108D0 + 0x0C / +0x10.
     * Resolve anchor directly (stateless) because glb_resolve caches across images in one process. */
    {
        const global_entry *ge;
        uint32_t cursor_pe_rva = vk ? 0x17F3510u : 0x17F4110u;
        const uint8_t *cpe = base + cursor_pe_rva;
        for (ge = BACKEND_ENGINE_GLOBALS; ge->name; ge++)
            if (strcmp(ge->name, "validator_manager") == 0) break;
        CHECK(ge->name != NULL);
        if (ge->name) {
            sig_entry asig = { ge->name, ge->anchor, ge->site_vk, ge->site_gl };
            sig_result ar;
            int32_t disp = 0;
            uint32_t resolved_rva = 0;
            CHECK(sig_resolve_one(base, &asig, &ar) == SIG_OK && ar.addr != 0);
            if (ar.addr) {
                memcpy(&disp, (const uint8_t *)ar.addr + ge->disp_slot, 4);
                resolved_rva = (uint32_t)(ar.rva + ge->disp_slot + 4 + ge->disp_tail + disp + ge->delta);
                CHECK(resolved_rva == (vk ? 0x35EB618u : 0x3633430u));
            }
        }
        /* Verify idCursor::ProcessEvent updates [rcx+0x0C] and [rcx+0x10] (add [rcx+0x0C], eax; add [rcx+0x10], eax) */
        CHECK(cpe[0x11] == 0x01 && cpe[0x12] == 0x41 && cpe[0x13] == SH_HUD_CURSOR_X_OFF);
        CHECK(cpe[0x17] == 0x01 && cpe[0x18] == 0x41 && cpe[0x19] == SH_HUD_CURSOR_Y_OFF);
    }

    /* AkAudioInputExecCall + 3 must be call qword ptr [rip+disp32] targeting the PCM Execute slot */
    if (r_audio[SH_AUDIO_SIG_PCM_EXEC_CALLSITE]) {
        const uint8_t *site = base + r_audio[SH_AUDIO_SIG_PCM_EXEC_CALLSITE] + 3;
        int32_t disp = 0;
        uint32_t target_rva;
        CHECK(site[0] == 0xFF && site[1] == 0x15);
        memcpy(&disp, site + 2, 4);
        target_rva = (uint32_t)((r_audio[SH_AUDIO_SIG_PCM_EXEC_CALLSITE] + 3 + 6) + disp);
        CHECK(target_rva == (vk ? 0x7277150u : 0x5B86680u));
    }

    /* AkLoadBankSync: +0x1E (48 8B 0D) -> g_pBankMgr, +0x41 (48 8B 05) -> g_pDefaultBankCallback */
    if (r_audio[SH_AUDIO_SIG_LOAD_BANK_SYNC]) {
        uint32_t fn_rva = r_audio[SH_AUDIO_SIG_LOAD_BANK_SYNC];
        const uint8_t *fn = base + fn_rva;
        int32_t disp = 0;
        uint32_t target_rva;
        CHECK(fn[SH_AUDIO_LOADBANK_MGR_OFF] == 0x48 &&
              fn[SH_AUDIO_LOADBANK_MGR_OFF + 1] == 0x8B &&
              fn[SH_AUDIO_LOADBANK_MGR_OFF + 2] == 0x0D);
        memcpy(&disp, fn + SH_AUDIO_LOADBANK_MGR_OFF + 3, 4);
        target_rva = (uint32_t)(fn_rva + SH_AUDIO_LOADBANK_MGR_OFF + 7 + disp);
        CHECK(target_rva == (vk ? 0x7277340u : 0x5B86870u));

        CHECK(fn[SH_AUDIO_LOADBANK_CB_OFF] == 0x48 &&
              fn[SH_AUDIO_LOADBANK_CB_OFF + 1] == 0x8B &&
              fn[SH_AUDIO_LOADBANK_CB_OFF + 2] == 0x05);
        memcpy(&disp, fn + SH_AUDIO_LOADBANK_CB_OFF + 3, 4);
        target_rva = (uint32_t)(fn_rva + SH_AUDIO_LOADBANK_CB_OFF + 7 + disp);
        CHECK(target_rva == (vk ? 0x7277318u : 0x5B86848u));
    }

    /* K3: idClip::ClipModelsTouchingBounds and ResolveBaseDamageDecl on both VK and GL */
    {
        const sig_entry *clip_sig = NULL;
        sig_result r_clip, r_base;
        int i;
        for (i = 0; SH_SCRIPT_API_SIGNATURES[i].name; i++) {
            if (!strcmp(SH_SCRIPT_API_SIGNATURES[i].name, "ScriptClipTouchingBounds")) {
                clip_sig = &SH_SCRIPT_API_SIGNATURES[i];
                break;
            }
        }
        CHECK(clip_sig != NULL);
        if (clip_sig) {
            CHECK(sig_resolve_one(base, clip_sig, &r_clip) == SIG_OK && r_clip.addr != 0);
            CHECK(r_clip.rva == (vk ? clip_sig->rva_vk : clip_sig->rva_gl));
            printf("  [%-7s] %-26s rva=0x%X\n", "world", clip_sig->name, r_clip.rva);
        }
        CHECK(sig_resolve_one(base, &SH_COMBAT_SIGNATURES[SH_COMBAT_SIG_RESOLVE_BASE_DAMAGE], &r_base) == SIG_OK
              && r_base.addr != 0);
        CHECK(r_base.rva == (vk ? SH_COMBAT_SIGNATURES[SH_COMBAT_SIG_RESOLVE_BASE_DAMAGE].rva_vk
                                : SH_COMBAT_SIGNATURES[SH_COMBAT_SIG_RESOLVE_BASE_DAMAGE].rva_gl));
        CHECK(!memcmp(base + r_base.rva + 5, "\x48\x8B\x82\x70\x06\x00\x00", 7));
        printf("  [%-7s] %-26s rva=0x%X\n", "combat",
               SH_COMBAT_SIGNATURES[SH_COMBAT_SIG_RESOLVE_BASE_DAMAGE].name, r_base.rva);
    }

    /* K1: idGameTimeManagerLocal (Reset, SetTimeScale, GetTimeScale, StartSlowMotion, ExitSlowMotion)
     * plus idGameLocal::GetTimeManager (+0x1F0 -> game + 0x49D210) and vtable slot verification on VK & GL */
    {
        static const struct { const char *name; uint32_t vslot; } k_time_checks[] = {
            { "ScriptTimeReset",           0x008u },
            { "ScriptTimeSetScale",        0x050u },
            { "ScriptTimeGetScale",        0x130u },
            { "ScriptTimeStartSlowMotion", 0x178u },
            { "ScriptTimeExitSlowMotion",  0x180u },
        };
        IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
        uint64_t image_base = nt->OptionalHeader.ImageBase;
        uint32_t game_vt = vk ? 0x201E3D8u : 0x20381A8u;
        uint32_t time_vt = vk ? 0x2014CF8u : 0x202EAC8u;
        uint64_t get_tm_va = 0, get_tm_rva = 0;
        size_t ti;

        memcpy(&get_tm_va, base + game_vt + 0x1F0u, 8);
        get_tm_rva = get_tm_va - image_base;
        CHECK(get_tm_rva < size && !memcmp(base + get_tm_rva, "\x48\x8D\x81\x10\xD2\x49\x00\xC3", 8));

        for (ti = 0; ti < sizeof(k_time_checks) / sizeof(k_time_checks[0]); ti++) {
            const sig_entry *sig = NULL;
            sig_result r;
            uint64_t vt_va = 0;
            int j;
            for (j = 0; SH_SCRIPT_API_SIGNATURES[j].name; j++) {
                if (!strcmp(SH_SCRIPT_API_SIGNATURES[j].name, k_time_checks[ti].name)) {
                    sig = &SH_SCRIPT_API_SIGNATURES[j];
                    break;
                }
            }
            CHECK(sig != NULL);
            if (!sig) continue;
            CHECK(sig_resolve_one(base, sig, &r) == SIG_OK && r.addr != 0);
            CHECK(r.rva == (vk ? sig->rva_vk : sig->rva_gl));
            memcpy(&vt_va, base + time_vt + k_time_checks[ti].vslot, 8);
            CHECK(vt_va == image_base + r.rva);
            printf("  [%-7s] %-26s rva=0x%X (vt+0x%03X)\n", "time", sig->name, r.rva, k_time_checks[ti].vslot);
        }
    }

    /* M1: Host co-op transport RIP-relative globals (publication_session_slot, game_manager_slot,
     * validator_manager) decoded from NetPlayerPeerMask and NetLobbySendToPeers on VK and GL. */
    if (r_net[SH_NET_SIG_PLAYER_PEER_MASK] && r_net[SH_NET_SIG_LOBBY_SEND_TO_PEERS]) {
        uint32_t pm_rva = r_net[SH_NET_SIG_PLAYER_PEER_MASK];
        uint32_t sp_rva = r_net[SH_NET_SIG_LOBBY_SEND_TO_PEERS];
        const uint8_t *pm = base + pm_rva;
        const uint8_t *sp = base + sp_rva;
        int32_t disp = 0;
        uint32_t tgt;

        CHECK(pm[SH_NET_PEERMASK_SESSION_OFF] == 0x48 &&
              pm[SH_NET_PEERMASK_SESSION_OFF + 1] == 0x8B &&
              pm[SH_NET_PEERMASK_SESSION_OFF + 2] == 0x0D);
        memcpy(&disp, pm + SH_NET_PEERMASK_SESSION_OFF + 3, 4);
        tgt = (uint32_t)(pm_rva + SH_NET_PEERMASK_SESSION_OFF + 7 + disp);
        CHECK(tgt == (vk ? 0x5DA48D0u : 0x46A9E98u));

        CHECK(pm[SH_NET_PEERMASK_GAME_OFF] == 0x48 &&
              pm[SH_NET_PEERMASK_GAME_OFF + 1] == 0x8B &&
              pm[SH_NET_PEERMASK_GAME_OFF + 2] == 0x0D);
        memcpy(&disp, pm + SH_NET_PEERMASK_GAME_OFF + 3, 4);
        tgt = (uint32_t)(pm_rva + SH_NET_PEERMASK_GAME_OFF + 7 + disp);
        CHECK(tgt == (vk ? 0x5B0F6D0u : 0x4414D50u));

        CHECK(sp[SH_NET_SENDPEERS_COMMON_OFF] == 0x48 &&
              sp[SH_NET_SENDPEERS_COMMON_OFF + 1] == 0x8B &&
              sp[SH_NET_SENDPEERS_COMMON_OFF + 2] == 0x0D);
        memcpy(&disp, sp + SH_NET_SENDPEERS_COMMON_OFF + 3, 4);
        tgt = (uint32_t)(sp_rva + SH_NET_SENDPEERS_COMMON_OFF + 7 + disp);
        CHECK(tgt == (vk ? 0x35EB618u : 0x3633430u));

        /* M3: Verify idLobby::SendToHost reads hostPeer from lobby + 0x1E90 (mov edx, [rcx+0x1E90]) */
        {
            uint32_t sth_rva = vk ? 0x180CEA0u : 0x180DC90u;
            const uint8_t *sth = base + sth_rva;
            uint32_t off = 0;
            CHECK(sth[0x21] == 0x8B && sth[0x22] == 0x91);
            memcpy(&off, sth + 0x23, 4);
            CHECK(off == SH_NET_LOBBY_HOST_PEER_OFF);
        }
    }

    /* P2: 1P idHands offsets & submesh visibility struct layout on VK & GL */
    if (r_weap[SH_WEAP_SIG_PICKUP_VTABLE]) {
        const uint8_t *site = base + r_weap[SH_WEAP_SIG_PICKUP_VTABLE];
        const uint8_t *vt = site + 7 + *(const int32_t *)(site + 3);
        const uint32_t expected = vk ? 0x217F828u : 0x2199578u;
        const uint64_t *slots = (const uint64_t *)vt;
        CHECK(vt == base + expected);
        if (vt == base + expected) {
            CHECK(slots[14] == (vk ? 0x1409B2E20ull : 0x1409B20D0ull));
            CHECK(slots[15] == (vk ? 0x1409B22E0ull : 0x1409B1590ull));
            CHECK(slots[17] == (vk ? 0x1409BF9D0ull : 0x1409BEC50ull));
            CHECK(slots[19] == (vk ? 0x1409B4560ull : 0x1409B3820ull));
        }
    }
    if (r_weap[SH_WEAP_SIG_HANDS_SET_PENDING_ACTION]) {
        const uint8_t *fn = base + r_weap[SH_WEAP_SIG_HANDS_SET_PENDING_ACTION];
        uint32_t off = 0;
        memcpy(&off, fn + 0x28, 4);
        CHECK(off == SH_HANDS_PENDING_ACTION_OFF);
    }
    if (r_weap[SH_WEAP_SIG_HANDS_GET_STATE]) {
        const uint8_t *fn = base + r_weap[SH_WEAP_SIG_HANDS_GET_STATE];
        uint32_t off = 0;
        memcpy(&off, fn + 0x12, 4);
        CHECK(off == SH_HANDS_WEB_NODE_OFF);
    }
    if (r_weap[SH_WEAP_SIG_HANDS_SHOW_HIDE_ITEM_MESH]) {
        const uint8_t *fn = base + r_weap[SH_WEAP_SIG_HANDS_SHOW_HIDE_ITEM_MESH];
        uint32_t head_off = 0, right_off = 0, left_off = 0;
        memcpy(&head_off, fn + 0x2C, 4);
        memcpy(&right_off, fn + 0x35, 4);
        memcpy(&left_off, fn + 0x3E, 4);
        CHECK(head_off == SH_HANDS_HEAD_ITEM_OFF);
        CHECK(right_off == SH_HANDS_RIGHT_ITEM_OFF);
        CHECK(left_off == SH_HANDS_LEFT_ITEM_OFF);
    }
    if (r_weap[SH_WEAP_SIG_HANDS_WEB_CHANGE_STATE]) {
        const uint8_t *fn = base + r_weap[SH_WEAP_SIG_HANDS_WEB_CHANGE_STATE];
        uint32_t web_off = 0;
        memcpy(&web_off, fn + 0x1D, 4);
        CHECK(SH_HANDS_WEB_OFF + web_off == SH_HANDS_WEB_DECL_OFF);
    }
    if (r_weap[SH_WEAP_SIG_PLAYER_GET_ZOOM_FRACTION]) {
        const uint8_t *fn = base + r_weap[SH_WEAP_SIG_PLAYER_GET_ZOOM_FRACTION];
        uint32_t zfov_off = 0;
        CHECK(fn[0x8E] == 0x48 && fn[0x8F] == 0x8D && fn[0x90] == 0x8F);
        memcpy(&zfov_off, fn + 0x91, 4);
        CHECK(zfov_off == 0xCE74u);
    }
    if (r_weap[SH_WEAP_SIG_PLAYER_CLEAR_ZOOM]) {
        const uint8_t *fn = base + r_weap[SH_WEAP_SIG_PLAYER_CLEAR_ZOOM];
        uint32_t flags_off = 0;
        CHECK(fn[0x12] == 0x80 && fn[0x13] == 0xA3 && fn[0x18] == 0xFD);
        memcpy(&flags_off, fn + 0x14, 4);
        CHECK(flags_off == SH_PLAYER_ZOOM_FLAGS_OFF);
    }
    /* Verify idPlayer IsIncapacitated (+0x178) & IsDead (+0x6C8) and idWeapon's ammo item, zoom and select slots */
    {
        IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
        uint64_t image_base = nt->OptionalHeader.ImageBase;
        uint32_t ply_vt = vk ? 0x22A1298u : 0x22BAFC8u;
        uint32_t wep_vt = vk ? 0x22DB050u : 0x22F4DA0u;
        uint64_t incap_va = 0, dead_va = 0, ammo0_va = 0, ammo1_va = 0;
        memcpy(&incap_va, base + ply_vt + SH_PLAYER_VT_IS_INCAP, 8);
        memcpy(&dead_va,  base + ply_vt + SH_PLAYER_VT_IS_DEAD,  8);
        memcpy(&ammo0_va, base + wep_vt + SH_WEAPON_VT_AMMO_ITEM, 8);
        memcpy(&ammo1_va, base + wep_vt + SH_WEAPON_VT_AMMO_ITEM + 8u, 8);
        CHECK(incap_va == image_base + (vk ? 0xDD7B80u : 0xDD7150u));
        CHECK(dead_va  == image_base + (vk ? 0xDD7790u : 0xDD6D40u));
        CHECK(ammo0_va == ammo1_va && ammo0_va == image_base + (vk ? 0xF11720u : 0xF10BD0u));
        /* The zoom slot writes its argument to bit 0 of the zoomed byte; the select slot puts the weapon in fire
         * mode 0. */
        {
            uint64_t zoom_va = 0, select_va = 0;
            const uint8_t *zoom, *sel;
            uint32_t off = 0, value = 1;
            int k, found = 0;
            memcpy(&zoom_va, base + wep_vt + SH_WEAPON_VT_SET_ZOOMED, 8);
            memcpy(&select_va, base + wep_vt + SH_WEAPON_VT_ON_SELECT, 8);
            zoom = base + (zoom_va - image_base);
            sel = base + (select_va - image_base);
            CHECK(zoom[0] == 0x80 && zoom[1] == 0xA1 && zoom[6] == 0xFE);
            memcpy(&off, zoom + 2, 4);
            CHECK(off == SH_WEAPON_ZOOMED_OFF);
            for (k = 0; k < 0x60 && !found; k++) {
                if (sel[k] != 0xC7 || sel[k + 1] != 0x83) continue;
                memcpy(&off, sel + k + 2, 4);
                memcpy(&value, sel + k + 6, 4);
                found = off == SH_WEAPON_FIRE_MODE_OFF && value == 0;
            }
            CHECK(found);
        }
    }

    free(base);
}

int main(int argc, char **argv)
{
    int i;
    if (argc < 2) { printf("script_platform_sigs_test: no images given; skipped\n"); return 0; }
    for (i = 1; i < argc; i++) check_image(argv[i]);
    if (g_fail) return 1;
    printf("script_platform_sigs_test: ok\n");
    return 0;
}
