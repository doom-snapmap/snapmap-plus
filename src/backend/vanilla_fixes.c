/* Built-in isolated stock DOOM 2016 repairs (vanilla_fixes.h).
 *
 * Fixes at the root (no blind warning suppression):
 *   1. _decalsImageAtlas capacity: expands the 8192x8192 (16,384 tiles) GPU decal atlas to 16384x16384
 *      (65,536 tiles) so all 1,673 stock decals (45,860 tiles) plus mod decals allocate and render instead of
 *      overflowing 581+ times during boot, while clearing mips 0..4 in 2048x2048 (4 MB) tiles to avoid the
 *      stock int32 overflow and 80 MB Vulkan staging buffer cap.
 *   2. GameModeBuildChallengeTable: skips the spurious duplicate challenge-mode warning when non-challenge
 *      (mode 0) or variant (elimination_v2/v3) decls share an already-populated slot.
 *   3. Surgical in-memory stock resource repairs (zero stock decl text embedded):
 *        - 7 articulatedFigure decls (pinky_auto empty model + 6 gore joint-name typos)
 *        - 3 broken stock material decls + maps/dev/snap_box/mega.decl missing .pages reference
 *        - 1 broken revenant gore skin decl (_emptyname remap)
 *        - 6 broken md6Def decls (duplicate aliases, missing mesh/joint/anim event typos)
 *        - 2 array out-of-range decls (footsteps/mp_mancubus missing num=1, mp_commandeer item[11]->item[10])
 *        - 28 removed enum value decls (codex, gameEventCallout, unlockable, gameMode)
 *        - 2 un-rebaked stock binaries (mp_slicer _default.bmd6anim v37->v38, zero threes font idf*->idf+)
 *        - vulkan_pipelines.bin cache filter (drops entries for 31 campaign/MP shaders absent from SnapMap
 *          unless supplied by an installed mod)
 *   4. Missing stock resource synthesis (only when engine open returns NULL or 0 bytes):
 *        - remaplist.md6remap (empty valid remap list)
 *        - 3 empty stock decal .bimage entries (valid 4x4 transparent BC7 .bimage)
 *        - Stock palette/dev/shell empty .baas_* entries (valid minimal empty AAS2 v3.29 binary)
 *   5. Lowest-priority fallback strings for 34 missing stock string IDs (never overrides stock/product/mod). */
#include "vanilla_fixes.h"
#include "vanilla_vk.h"
#ifndef SH_VANILLA_FIXES_PURE
#include "vanilla_world.h"
#include "backend_log.h"
#include "hook.h"
#include "near_page.h"
#include "overrides.h"
#include "patch.h"
#endif
#include "safe_read.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Enable gate ---- */

static volatile LONG g_vf_state = -1; /* -1 = uninitialized, 0 = disabled, 1 = enabled */

int sh_vanilla_fixes_enabled(void)
{
    LONG cur = InterlockedCompareExchange(&g_vf_state, -1, -1);
    if (cur < 0) {
        char buf[16];
        DWORD n = GetEnvironmentVariableA("SNAPMAP_PLUS_NO_VANILLA_FIXES", buf, sizeof buf);
        LONG init = (n > 0 && n < sizeof buf && strcmp(buf, "0") != 0) ? 0 : 1;
        InterlockedCompareExchange(&g_vf_state, init, -1);
        cur = InterlockedCompareExchange(&g_vf_state, -1, -1);
    }
    return cur != 0;
}

void sh_vanilla_fixes_set_enabled(int enabled)
{
    InterlockedExchange(&g_vf_state, enabled ? 1 : 0);
}

/* ---- Path normalization helper ---- */

static size_t vf_norm_path(const char *in, char *out, size_t cap)
{
    size_t i = 0;
    if (!in || !out || cap == 0) return 0;
    while (in[i] && i + 1 < cap) {
        char c = in[i];
        if (c == '\\') c = '/';
        else if (c >= 'A' && c <= 'Z') c = (char)(c + ('a' - 'A'));
        out[i++] = c;
    }
    out[i] = '\0';
    return i;
}

static int vf_starts_with(const char *s, const char *prefix)
{
    size_t n = strlen(prefix);
    return strncmp(s, prefix, n) == 0;
}

static int vf_ends_with(const char *s, const char *suffix)
{
    size_t ls = strlen(s), lf = strlen(suffix);
    return ls >= lf && strcmp(s + ls - lf, suffix) == 0;
}

/* ---- Heap buffer helpers ---- */

static unsigned char *vf_heap_dup(const void *src, size_t len)
{
    unsigned char *dst = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, len ? len : 1u);
    if (!dst) return NULL;
    if (len && src) memcpy(dst, src, len);
    return dst;
}

/* Replace all occurrences of `find` with `repl` in a byte buffer. Returns 1 if at least one replacement occurred. */
static int vf_buf_replace(unsigned char **buf_io, size_t *len_io, const char *find, const char *repl, int max_count)
{
    const unsigned char *src = *buf_io;
    size_t src_len = *len_io;
    size_t flen = strlen(find);
    size_t rlen = strlen(repl);
    size_t count = 0;
    size_t pos = 0;
    if (!src || flen == 0 || src_len < flen) return 0;

    while (pos + flen <= src_len) {
        if (memcmp(src + pos, find, flen) == 0) {
            count++;
            pos += flen;
            if (max_count > 0 && (int)count >= max_count) break;
        } else {
            pos++;
        }
    }
    if (count == 0) return 0;

    if (rlen > flen && (rlen - flen) > (SIZE_MAX - src_len) / count) return 0;
    size_t dst_len = src_len + count * rlen - count * flen;
    unsigned char *dst = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, dst_len ? dst_len : 1u);
    if (!dst) return 0;

    size_t in_p = 0, out_p = 0, done = 0;
    while (in_p < src_len) {
        if ((max_count <= 0 || (int)done < max_count) &&
            in_p + flen <= src_len && memcmp(src + in_p, find, flen) == 0) {
            if (rlen) memcpy(dst + out_p, repl, rlen);
            out_p += rlen;
            in_p += flen;
            done++;
        } else {
            dst[out_p++] = src[in_p++];
        }
    }
    HeapFree(GetProcessHeap(), 0, *buf_io);
    *buf_io = dst;
    *len_io = dst_len;
    return 1;
}

/* Remove a balanced `{ ... }` block whose header starts with `block_hdr` occurring after `anchor` (if non-NULL).
 * Also trims a single preceding tab/whitespace indentation run and trailing CR/LF so surrounding syntax stays tidy. */
static int vf_buf_remove_block_after(unsigned char **buf_io, size_t *len_io,
                                     const char *anchor, const char *block_hdr)
{
    unsigned char *src = *buf_io;
    size_t src_len = *len_io;
    size_t start_search = 0;
    size_t hdr_len = strlen(block_hdr);
    size_t pos;

    if (!src || hdr_len == 0 || src_len < hdr_len) return 0;
    if (anchor && *anchor) {
        size_t alen = strlen(anchor);
        size_t a;
        int found = 0;
        for (a = 0; a + alen <= src_len; a++) {
            if (memcmp(src + a, anchor, alen) == 0) {
                start_search = a + alen;
                found = 1;
                break;
            }
        }
        if (!found) return 0;
    }

    int found_hdr = 0;
    for (pos = start_search; pos + hdr_len <= src_len; pos++) {
        if (memcmp(src + pos, block_hdr, hdr_len) == 0) {
            found_hdr = 1;
            break;
        }
    }
    if (!found_hdr) return 0;

    /* Find opening '{' and matching closing '}'. */
    size_t p = pos + hdr_len;
    while (p < src_len && src[p] != '{') p++;
    if (p >= src_len) return 0;
    int depth = 0;
    for (; p < src_len; p++) {
        if (src[p] == '{') depth++;
        else if (src[p] == '}') {
            depth--;
            if (depth == 0) { p++; break; }
        }
    }
    if (depth != 0) return 0;

    /* Include trailing CR/LF and leading indentation on the header line. */
    while (p < src_len && (src[p] == '\r' || src[p] == '\n')) p++;
    while (pos > 0 && (src[pos - 1] == '\t' || src[pos - 1] == ' ')) pos--;

    size_t cut = p - pos;
    size_t dst_len = src_len - cut;
    unsigned char *dst = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, dst_len ? dst_len : 1u);
    if (!dst) return 0;
    if (pos) memcpy(dst, src, pos);
    if (src_len > p) memcpy(dst + pos, src + p, src_len - p);
    HeapFree(GetProcessHeap(), 0, *buf_io);
    *buf_io = dst;
    *len_io = dst_len;
    return 1;
}

/* Remove the second (duplicate) `alias { ... }` block containing `needle`. */
static int vf_buf_remove_second_alias(unsigned char **buf_io, size_t *len_io, const char *needle)
{
    unsigned char *src = *buf_io;
    size_t src_len = *len_io;
    size_t nlen = strlen(needle);
    size_t hits = 0, pos = 0, second = 0;
    if (!src || nlen == 0 || src_len < nlen) return 0;

    for (pos = 0; pos + nlen <= src_len; pos++) {
        if (memcmp(src + pos, needle, nlen) == 0) {
            hits++;
            if (hits == 2) { second = pos; break; }
            pos += nlen - 1;
        }
    }
    if (hits < 2) return 0;

    /* Walk backward to enclosing `alias {`. */
    size_t bstart = second;
    while (bstart > 0 && src[bstart] != '{') bstart--;
    if (src[bstart] != '{') return 0;
    /* Back up over `alias` keyword and whitespace. */
    size_t k = bstart;
    while (k > 0 && (src[k - 1] == ' ' || src[k - 1] == '\t')) k--;
    if (k < 5 || memcmp(src + k - 5, "alias", 5) != 0) return 0;
    k -= 5;
    while (k > 0 && (src[k - 1] == ' ' || src[k - 1] == '\t')) k--;

    /* Walk forward from '{' to matching '}'. */
    size_t p = bstart;
    int depth = 0;
    for (; p < src_len; p++) {
        if (src[p] == '{') depth++;
        else if (src[p] == '}') {
            depth--;
            if (depth == 0) { p++; break; }
        }
    }
    if (depth != 0) return 0;
    while (p < src_len && (src[p] == '\r' || src[p] == '\n')) p++;

    size_t dst_len = src_len - (p - k);
    unsigned char *dst = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, dst_len ? dst_len : 1u);
    if (!dst) return 0;
    if (k) memcpy(dst, src, k);
    if (src_len > p) memcpy(dst + k, src + p, src_len - p);
    HeapFree(GetProcessHeap(), 0, *buf_io);
    *buf_io = dst;
    *len_io = dst_len;
    return 1;
}

/* ---- Surgical decl text patch rules (zero copyrighted stock decl bodies embedded) ---- */

typedef struct vf_text_rule {
    const char *path;
    const char *find;
    const char *repl;
    int         max_count; /* 0 = all occurrences */
} vf_text_rule;

static const vf_text_rule g_vf_text_rules[] = {
    /* 7 articulatedFigure decls (92 unknown-joint warnings -> 0). */
    { "generated/decls/articulatedfigure/zion/characters/monsters/pinky_auto.decl",
      "\tmodel \"\"", "\tmodel \"zion/characters/monsters/pinky/base/pinky.md6\"", 1 },
    { "generated/decls/articulatedfigure/zion/gore/cacodemon/death1_bodyuppergore3.decl",
      "containedJoints \"*origin bodyuppergore_1\"", "containedJoints \"*origin bodyuppergore3_1\"", 1 },
    { "generated/decls/articulatedfigure/zion/gore/cacodemon/death1_upperbody.decl",
      "containedJoints \"*bodyupperlower\"", "containedJoints \"*bodyupperlower_3\"", 1 },
    { "generated/decls/articulatedfigure/zion/gore/hellknight/chainsaw/chainsaw1_handleft.decl",
      "containedJoints \"leftfoream\"", "containedJoints \"leftforearm\"", 1 },
    { "generated/decls/articulatedfigure/zion/gore/hellknight/death2_armright.decl",
      "+arm_right_2_forearmroll", "+arm_right_2_rightforearmroll", 1 },
    { "generated/decls/articulatedfigure/zion/gore/hellknight/death2_chest.decl",
      "containedJoints \"chest_chunk_3\"", "containedJoints \"chest_chunk_3_joint\"", 1 },
    { "generated/decls/articulatedfigure/zion/gore/zombie/death3_uac_security_gibs.decl",
      "containedJoints \"backchunk2\"", "containedJoints \"backcunk2\"", 1 },

    /* 3 broken stock materials + maps/dev/snap_box/mega.decl (16 warnings -> 0). */
    { "generated/decls/material/textures/effects/hud/magic_glass_broken_1.decl",
      "stageProgram\t\thud_magic_glass_broken", "// stageProgram\t\thud_magic_glass_broken", 1 },
    { "generated/decls/material/textures/effects/hud/magic_glass_broken_1.decl",
      "blendProgram\t\thud_magic_blend_broken", "// blendProgram\t\thud_magic_blend_broken", 1 },
    { "generated/decls/material/textures/effects/hud/magic_glass_broken_2.decl",
      "stageProgram\t\thud_magic_glass_off", "// stageProgram\t\thud_magic_glass_off", 1 },
    { "generated/decls/material/textures/effects/hud/magic_glass_broken_2.decl",
      "blendProgram\t\thud_magic_blend_broken", "// blendProgram\t\thud_magic_blend_broken", 1 },
    { "generated/decls/material/models/characters/eyes/eyelip.decl",
      "stageProgram\t\t\teyeLip", "// stageProgram\t\t\teyeLip", 1 },
    { "maps/dev/snap_box/mega.decl",
      "landPageFile \"maps/dev/snap_box\"", "// landPageFile \"maps/dev/snap_box\"", 1 },

    /* Revenant gore skin remapping non-virtual _emptyname to virtual rev_head (1 warning -> 0). */
    { "generated/decls/skins/md6/characters/monsters/revenant/gore/assets/mesh/death4_upperbody.decl",
      "\"_emptyname\" \"models/monsters/revenant/rev_head\"", "// \"_emptyname\" removed", 1 },

    /* md6Def typos (4 warnings -> 0; player/tp_body and syncentity11 handled with block rules below). */
    { "generated/decls/md6def/zion/objects/props_set/doors/wc_glassdoor_double02.md6.decl",
      "\"door_Left door_right\"", "\"door_left door_right\"", 1 },
    { "generated/decls/md6def/zion/characters/humans/male/base/uac_elite_guard.md6.decl",
      "\"player_heart\" = \"player_heart\"", "", 1 },
    { "generated/decls/md6def/zion/player/human/base/tp_body_praetor.md6.decl",
      "string \"attach00\"", "string \"origin\"", 0 },
    { "generated/decls/md6def/zion/characters/humans/mp_male/mp_uac_striker.md6.decl",
      "string \"camera\"", "string \"head\"", 0 },

    /* Array out-of-range decls (2 warnings -> 0). */
    { "generated/decls/projectileimpacteffect/footsteps/mp_mancubus.decl",
      "ricketyMetal = {\r\n\t\t\tdecalMaterial = {\r\n\t\t\t\titem[0]",
      "ricketyMetal = {\r\n\t\t\tdecalMaterial = {\r\n\t\t\t\tnum = 1;\r\n\t\t\t\titem[0]", 1 },
    { "generated/decls/projectileimpacteffect/footsteps/mp_mancubus.decl",
      "ricketyMetal = {\n\t\t\tdecalMaterial = {\n\t\t\t\titem[0]",
      "ricketyMetal = {\n\t\t\tdecalMaterial = {\n\t\t\t\tnum = 1;\n\t\t\t\titem[0]", 1 },
    { "generated/decls/pvpmap/online/pvp/mp_commandeer.decl",
      "item[11] = {", "item[10] = {", 1 },

    /* Removed enum values in codex (4), gameEventCallout (2), unlockable (8), gameMode (14). */
    { "generated/decls/codex/codex/logs/base.decl",
      "CODEX_CATAGORY_LOGS", "CODEX_CATAGORY_UAC", 1 },
    { "generated/decls/codex/codex/logs/dev_story/part1.decl",
      "CODEX_CATAGORY_LOGS", "CODEX_CATAGORY_UAC", 1 },
    { "generated/decls/codex/codex/logs/dev_story/part2.decl",
      "CODEX_CATAGORY_LOGS", "CODEX_CATAGORY_UAC", 1 },
    { "generated/decls/codex/codex/logs/dev_story/part3.decl",
      "CODEX_CATAGORY_LOGS", "CODEX_CATAGORY_UAC", 1 },

    { "generated/decls/gameeventcallout/possession/pending_possession_others_countdown.decl",
      "POSSESSION_COUNTDOWN_TIME", "SERVER_INT", 1 },
    { "generated/decls/gameeventcallout/possession/pending_possession_you_countdown.decl",
      "POSSESSION_COUNTDOWN_TIME", "SERVER_INT", 1 },

    { "generated/decls/unlockable/challenges/mapspecific/electro_tower_challenge_2.decl",
      "STAT_POWERUP_KILL", "STAT_POWERUPS", 1 },
    { "generated/decls/unlockable/challenges/powerup_kills_1.decl",
      "STAT_POWERUP_KILL", "STAT_POWERUPS", 1 },
    { "generated/decls/unlockable/challenges/powerup_kills_2.decl",
      "STAT_POWERUP_KILL", "STAT_POWERUPS", 1 },
    { "generated/decls/unlockable/challenges/powerup_kills_3.decl",
      "STAT_POWERUP_KILL", "STAT_POWERUPS", 1 },
    { "generated/decls/unlockable/challenges/powerup_kills_4.decl",
      "STAT_POWERUP_KILL", "STAT_POWERUPS", 1 },
    { "generated/decls/unlockable/challenges/powerup_kills_5.decl",
      "STAT_POWERUP_KILL", "STAT_POWERUPS", 1 },
    { "generated/decls/unlockable/researchprojects/powerup_kills_2.decl",
      "STAT_POWERUP_KILL", "STAT_POWERUPS", 1 },
    { "generated/decls/unlockable/researchprojects/powerup_kills_3.decl",
      "STAT_POWERUP_KILL", "STAT_POWERUPS", 1 },

    { "generated/decls/gamemode/online/pvp/arms_race.decl",
      "challengeMode = \"CHALLENGE_MODE_ARMS_RACE\";", "", 1 },
    { "generated/decls/gamemode/online/pvp/artifact.decl",
      "challengeMode = \"CHALLENGE_MODE_ARTIFACT\";", "", 1 },
    { "generated/decls/gamemode/online/pvp/artifact_variant.decl",
      "challengeMode = \"CHALLENGE_MODE_ARTIFACT_VARIANT\";", "", 1 },
    { "generated/decls/gamemode/online/pvp/attackdefend.decl",
      "challengeMode = \"CHALLENGE_MODE_ATTACKDEFEND\";", "", 1 },
    { "generated/decls/gamemode/online/pvp/colossus.decl",
      "challengeMode = \"CHALLENGE_MODE_COLOSSUS\";", "", 1 },
    { "generated/decls/gamemode/online/pvp/ctf.decl",
      "challengeMode = \"CHALLENGE_MODE_CTF\";", "", 1 },
    { "generated/decls/gamemode/online/pvp/escort.decl",
      "challengeMode = \"CHALLENGE_MODE_ESCORT\";", "", 1 },
    { "generated/decls/gamemode/online/pvp/head_case.decl",
      "challengeMode = \"CHALLENGE_MODE_HEADCASE\";", "", 1 },
    { "generated/decls/gamemode/online/pvp/hellescape.decl",
      "challengeMode = \"CHALLENGE_MODE_HELLESCAPE\";", "", 1 },
    { "generated/decls/gamemode/online/pvp/hellgate.decl",
      "challengeMode = \"CHALLENGE_MODE_HELLGATE\";", "", 1 },
    { "generated/decls/gamemode/online/pvp/hunted.decl",
      "challengeMode = \"CHALLENGE_MODE_HUNTED\";", "", 1 },
    { "generated/decls/gamemode/online/pvp/mission_command.decl",
      "challengeMode = \"CHALLENGE_MODE_MISSION_COMMAND\";", "", 1 },
    { "generated/decls/gamemode/online/pvp/soul_collector.decl",
      "challengeMode = \"CHALLENGE_MODE_SOULCOLLECTOR\";", "", 1 },
    { "generated/decls/gamemode/online/pvp/struggle.decl",
      "challengeMode = \"CHALLENGE_MODE_STRUGGLE\";", "", 1 },

    /* Removed enum value CHALLENGE_MODE_HUNTED in stock demon player entityDefs (8 warnings on Play/exit). */
    { "generated/decls/entitydef/player/mp/demonplayer_baron.decl",
      "mode = \"CHALLENGE_MODE_HUNTED\";", "", 1 },
    { "generated/decls/entitydef/player/mp/demonplayer_prowler.decl",
      "mode = \"CHALLENGE_MODE_HUNTED\";", "", 1 },
};

/* ---- Vulkan precompiled pipeline cache filter ---- */

static sh_vf_has_renderprog_fn g_has_mod_renderprog = NULL;

/* The 31 campaign/MP-only renderProgs listed in vulkan_pipelines.bin that are absent from snap_gameresources. */
static const char *const g_vf_missing_vk_progs[] = {
    "advancedclouds",
    "ambbloodpour",
    "autosprite1softadditiveblendemit",
    "autosprite2softadditiveblend",
    "ca_alphamaskedemissive",
    "ca_ambmoltansteel",
    "ca_bloodfalls",
    "ca_concisepowerrods",
    "ca_demontraversal",
    "ca_glasssimple",
    "ca_prowlerboundary",
    "ca_scrollingbackground",
    "ca_skinnedcaptureboundaryarrows",
    "ca_skinnedcaptureboundarymodelspacetexxray",
    "ca_zprepassmoltensteelpour",
    "cyberdemon_fire_claw_extend",
    "cyberdemonshockwave",
    "dynamicsky_atmosphere",
    "dynamicsky_stars",
    "effects/models/missions/hell_start/building_fog",
    "floorrune",
    "minimap_surface_edge",
    "outsidefastmap",
    "outsideuniquetransfoliage",
    "prezbloodpour",
    "scrolling_fog_surface",
    "skinvmtrtemplar",
    "skydrawandscroll",
    "skydrawandscrollhq",
    "waterdistort",
    "waterunlit",
};

static int vf_is_stock_absent_vk_prog(const char *name, size_t len)
{
    char lower[128];
    size_t i;
    if (!name || len == 0 || len >= sizeof lower) return 0;
    for (i = 0; i < len; i++) {
        char c = name[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + ('a' - 'A'));
        lower[i] = c;
    }
    lower[len] = '\0';
    for (i = 0; i < sizeof g_vf_missing_vk_progs / sizeof g_vf_missing_vk_progs[0]; i++) {
        if (strcmp(lower, g_vf_missing_vk_progs[i]) == 0) {
            if (g_has_mod_renderprog && g_has_mod_renderprog(lower)) return 0;
            return 1;
        }
    }
    return 0;
}

static uint32_t vf_rd_le32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void vf_wr_le32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v & 0xffu);
    p[1] = (unsigned char)((v >> 8) & 0xffu);
    p[2] = (unsigned char)((v >> 16) & 0xffu);
    p[3] = (unsigned char)((v >> 24) & 0xffu);
}

/* Filter v2 vulkan_pipelines.bin entries whose renderProg does not exist in SnapMap or installed mods. */
static int vf_filter_vulkan_pipelines(const unsigned char *orig, size_t orig_len,
                                      unsigned char **out, size_t *out_len)
{
    uint32_t ver, cnt, kept = 0, i;
    size_t pos = 8, dst_pos = 8;
    unsigned char *dst;
    if (!orig || orig_len < 8) return 0;
    ver = vf_rd_le32(orig);
    cnt = vf_rd_le32(orig + 4);
    if (ver != 2u || cnt == 0 || cnt > 65536u) return 0;

    dst = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, orig_len);
    if (!dst) return 0;
    vf_wr_le32(dst, ver);

    for (i = 0; i < cnt; i++) {
        size_t entry_start = pos;
        uint32_t slen, extra_cnt;
        size_t entry_size;
        const char *sname;
        if (pos + 4 > orig_len) goto fail;
        slen = vf_rd_le32(orig + pos);
        pos += 4;
        if (slen > orig_len - pos) goto fail;
        sname = (const char *)(orig + pos);
        pos += slen;
        /* Fixed body: 8 bytes stateBits + 7 uint32 fields (extra count is 4th uint32 = offset +20). */
        if (36u > orig_len - pos) goto fail;
        extra_cnt = vf_rd_le32(orig + pos + 20);
        pos += 36u;
        if (extra_cnt > 1024u || (size_t)extra_cnt * 4u > orig_len - pos) goto fail;
        pos += (size_t)extra_cnt * 4u;
        entry_size = pos - entry_start;

        if (!vf_is_stock_absent_vk_prog(sname, slen)) {
            memcpy(dst + dst_pos, orig + entry_start, entry_size);
            dst_pos += entry_size;
            kept++;
        }
    }
    if (pos != orig_len || kept == cnt) {
        HeapFree(GetProcessHeap(), 0, dst);
        return 0;
    }
    vf_wr_le32(dst + 4, kept);
    *out = dst;
    *out_len = dst_pos;
    return 1;

fail:
    HeapFree(GetProcessHeap(), 0, dst);
    return 0;
}

/* ---- Missing stock resource synthesis ---- */

static const char *const g_vf_missing_decal_bimages[] = {
    "generated/decalatlas/decals/ground/snow_1.bimage",
    "generated/decalatlas/decals/ground/snow_2.bimage",
    "generated/decalatlas/textures/decals/pbr_blood_splatter/blood_splatter_cacodemon_drool.bimage",
};

/* Valid 78-byte 4x4 1-mip transparent BC7 (format 0x17) .bimage parsed by idBinaryImage::LoadFromGeneratedFile. */
static const unsigned char g_vf_empty_bc7_bimage[78] = {
    /* +0x00 be32 sourceFileTime, +0x04 be32 magic (0x074D4942 "BIM\x07") */
    0x5A, 0x5D, 0x0B, 0x12,  0x07, 0x4D, 0x49, 0x42,
    /* +0x08 be32 type=0(2D), +0x0C be32 w=4, +0x10 be32 h=4, +0x14 be32 depth=0, +0x18 be32 mips=1 */
    0x00, 0x00, 0x00, 0x00,  0x00, 0x00, 0x00, 0x04,
    0x00, 0x00, 0x00, 0x04,  0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x01,
    /* +0x1C u8 unk65=0, +0x1D be32 fmt=0x17(BC7), +0x21 be32 cfmt=5, +0x25 be32 u78=0, +0x29 u8 res8=0 */
    0x00,  0x00, 0x00, 0x00, 0x17,  0x00, 0x00, 0x00, 0x05,
    0x00, 0x00, 0x00, 0x00,  0x00,
    /* +0x2A mip 0 header: be32 level=0, be32 destZ=0, be32 w=4, be32 h=4, be32 dataSize=16 */
    0x00, 0x00, 0x00, 0x00,  0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x04,  0x00, 0x00, 0x00, 0x04,
    0x00, 0x00, 0x00, 0x10,
    /* +0x3E 16-byte BC7 Mode 6 block: RGBA=(0,0,0,0) across all 4x4 texels */
    0x40, 0x00, 0x00, 0x00,  0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,  0x00, 0x00, 0x00, 0x00,
};

/* Stock palette, dev, and shell map prefixes whose snap_gameresources .baas_* entries are 0 bytes. */
static const char *const g_vf_empty_baas_prefixes[] = {
    "generated/maps/classic_palette_",
    "generated/maps/hell_palette_",
    "generated/maps/whitecollar_palette_",
    "generated/maps/wc_arena_palette_",
    "generated/maps/ind_connections_blessed/",
    "generated/maps/ind_dlc/",
    "generated/maps/ind_large_blessed/",
    "generated/maps/ind_medium_blessed/",
    "generated/maps/industrial_ms",
    "generated/maps/transitions_",
    "generated/maps/dev/snap_box/",
    "generated/maps/game/shell_map/",
};

static int vf_is_stock_empty_baas(const char *norm)
{
    size_t i;
    if (!strstr(norm, ".baas_")) return 0;
    for (i = 0; i < sizeof g_vf_empty_baas_prefixes / sizeof g_vf_empty_baas_prefixes[0]; i++)
        if (vf_starts_with(norm, g_vf_empty_baas_prefixes[i])) return 1;
    return 0;
}

/* Build a valid 482-byte minimal empty AAS2 v3.29 binary (0 areas, 0 trees). */
static unsigned char *vf_build_empty_baas(size_t *out_len)
{
    /* 30B header + 4B settings ver + 3*(4B len + 64B str) + 156B settings floats/ints + 22*4B zero array counts. */
    const size_t total = 30u + 4u + 3u * 68u + 156u + 22u * 4u;
    unsigned char *b = (unsigned char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, total);
    if (!b) return NULL;
    /* Magic 0x32534141 ("AAS2" big-endian), major=3, minor=29 (0x1D). */
    b[0] = 0x32; b[1] = 0x53; b[2] = 0x41; b[3] = 0x41;
    b[4] = 0x03; b[5] = 0x1D;
    /* Settings version = 1 (be32 at +30), three 64-byte string lengths = 64 (be32 at +34, +102, +170). */
    b[33] = 1;
    b[37] = 64;
    b[105] = 64;
    b[173] = 64;
    *out_len = total;
    return b;
}

/* ---- Resource fallback entry points (wired into overrides.c) ---- */

int sh_vanilla_fixes_wants_resource(const char *name)
{
    char norm[320];
    size_t i;
    if (!sh_vanilla_fixes_enabled() || !name || !*name) return 0;
    vf_norm_path(name, norm, sizeof norm);

    if (strcmp(norm, "remaplist.md6remap") == 0) return 1;
    if (strcmp(norm, "vulkan_pipelines.bin") == 0) return 1;
    if (vf_starts_with(norm, "generated/spirv/")) return 1;
    if (strcmp(norm, "fonts/zero_threes/64_df.dat") == 0) return 1;
    if (strcmp(norm, "cooked/anim/md6/objects/weapons/explosives/mp_slicer/assets/mesh/mp_slicer.md6skl/_default.bmd6anim") == 0) return 1;
    if (strcmp(norm, "generated/decls/md6def/player/tp_body.md6.decl") == 0) return 1;
    if (strcmp(norm, "generated/decls/md6def/zion/objects/syncentities/syncentity11.md6.decl") == 0) return 1;

    for (i = 0; i < sizeof g_vf_missing_decal_bimages / sizeof g_vf_missing_decal_bimages[0]; i++)
        if (strcmp(norm, g_vf_missing_decal_bimages[i]) == 0) return 1;

    if (vf_is_stock_empty_baas(norm)) return 1;

    for (i = 0; i < sizeof g_vf_text_rules / sizeof g_vf_text_rules[0]; i++)
        if (strcmp(norm, g_vf_text_rules[i].path) == 0) return 1;

    return 0;
}

int sh_vanilla_fixes_patch_resource(const char *name, const unsigned char *orig, size_t orig_len,
                                    unsigned char **out, size_t *out_len)
{
    char norm[320];
    size_t i;
    if (!out || !out_len) return 0;
    *out = NULL;
    *out_len = 0;
    if (!sh_vanilla_fixes_enabled() || !name || !orig || orig_len == 0) return 0;
    vf_norm_path(name, norm, sizeof norm);

    /* 1. Vulkan pipeline cache filter and .bspirv IEEE float-!= / NaN-safe FMin/FMax repair. */
    if (strcmp(norm, "vulkan_pipelines.bin") == 0)
        return vf_filter_vulkan_pipelines(orig, orig_len, out, out_len);
    if (vf_starts_with(norm, "generated/spirv/"))
        return sh_vanilla_vk_patch_bspirv(orig, orig_len, out, out_len);

    /* 2. Un-rebaked stock anim version bump (0x25 -> 0x26; remaining 216 bytes are identical to v38 _default). */
    if (strcmp(norm, "cooked/anim/md6/objects/weapons/explosives/mp_slicer/assets/mesh/mp_slicer.md6skl/_default.bmd6anim") == 0) {
        if (orig_len >= 4 && orig[0] == 0x25 && orig[1] == 0x02 && orig[2] == 0x41 && orig[3] == 0x4D) {
            unsigned char *copy = vf_heap_dup(orig, orig_len);
            if (!copy) return 0;
            copy[0] = 0x26;
            *out = copy;
            *out_len = orig_len;
            return 1;
        }
        return 0;
    }

    /* 3. Un-rebaked stock font zero threes: idf* (v42) -> idf+ (v43) inserts a 2-byte SDF spread field at +10. */
    if (strcmp(norm, "fonts/zero_threes/64_df.dat") == 0) {
        if (orig_len >= 12 && orig[0] == 'i' && orig[1] == 'd' && orig[2] == 'f' && orig[3] == 0x2A) {
            unsigned char *dst = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, orig_len + 2u);
            if (!dst) return 0;
            memcpy(dst, orig, 10);
            dst[3] = 0x2B;
            dst[10] = 0x00;
            dst[11] = 0x08;
            memcpy(dst + 12, orig + 10, orig_len - 10u);
            *out = dst;
            *out_len = orig_len + 2u;
            return 1;
        }
        return 0;
    }

    /* 4. Large md6Def block repairs (player/tp_body.md6 and syncentity11.md6). */
    if (strcmp(norm, "generated/decls/md6def/player/tp_body.md6.decl") == 0) {
        unsigned char *buf = vf_heap_dup(orig, orig_len);
        size_t len = orig_len;
        int changed = 0;
        if (!buf) return 0;
        changed |= vf_buf_remove_block_after(&buf, &len, "scan_techbody_player.md6anim", "event \"ae_attachCamera\"");
        changed |= vf_buf_remove_second_alias(&buf, &len, "name \"bodyReactions/blast/blastlargemidair_fwd\"");
        changed |= vf_buf_remove_second_alias(&buf, &len, "name \"interactions/zombie_hell/death/death_front_grab\"");
        changed |= vf_buf_remove_second_alias(&buf, &len, "name \"cineractive/lazarus_labs/checkpoint_intro_player\"");
        if (!changed) { HeapFree(GetProcessHeap(), 0, buf); return 0; }
        *out = buf;
        *out_len = len;
        return 1;
    }
    if (strcmp(norm, "generated/decls/md6def/zion/objects/syncentities/syncentity11.md6.decl") == 0) {
        unsigned char *buf = vf_heap_dup(orig, orig_len);
        size_t len = orig_len;
        int changed = 0;
        if (!buf) return 0;
        changed |= vf_buf_remove_block_after(&buf, &len, "argent_tower/mancubus_intro/mancubus_intro_sync11.md6anim",
                                             "event \"ae_animSyncDeltaCorrectionEndPos\"");
        changed |= vf_buf_remove_block_after(&buf, &len, "argent_tower/mancubus_intro/mancubus_intro_sync11.md6anim",
                                             "event \"ae_animSyncStartDeltaCorrection\"");
        changed |= vf_buf_remove_block_after(&buf, &len, "revenant_outro_part1/revenant_outro_part1_sync11.md6anim",
                                             "event \"ae_animSyncDeltaCorrectionEndPos\"");
        changed |= vf_buf_remove_block_after(&buf, &len, "revenant_outro_part1/revenant_outro_part1_sync11.md6anim",
                                             "event \"ae_animSyncStartDeltaCorrection\"");
        if (!changed) { HeapFree(GetProcessHeap(), 0, buf); return 0; }
        *out = buf;
        *out_len = len;
        return 1;
    }
    if (strcmp(norm, "generated/decls/md6def/zion/characters/humans/mp_male/mp_uac_striker.md6.decl") == 0) {
        unsigned char *buf = vf_heap_dup(orig, orig_len);
        size_t len = orig_len;
        int changed = 0;
        if (!buf) return 0;
        changed |= vf_buf_remove_block_after(&buf, &len,
                                             "kill__mp_pinky/chainsaw/cut_front_kill.md6anim",
                                             "event \"ae_attachCamera\"");
        changed |= vf_buf_replace(&buf, &len, "string \"camera\"", "string \"head\"", 0);
        if (!changed) { HeapFree(GetProcessHeap(), 0, buf); return 0; }
        *out = buf;
        *out_len = len;
        return 1;
    }

    /* 5. General surgical text rule table. */
    {
        unsigned char *buf = NULL;
        size_t len = orig_len;
        int changed = 0;
        for (i = 0; i < sizeof g_vf_text_rules / sizeof g_vf_text_rules[0]; i++) {
            if (strcmp(norm, g_vf_text_rules[i].path) != 0) continue;
            if (!buf) {
                buf = vf_heap_dup(orig, orig_len);
                if (!buf) return 0;
            }
            changed |= vf_buf_replace(&buf, &len, g_vf_text_rules[i].find, g_vf_text_rules[i].repl,
                                      g_vf_text_rules[i].max_count);
        }
        if (!buf) return 0;
        if (!changed) { HeapFree(GetProcessHeap(), 0, buf); return 0; }
        *out = buf;
        *out_len = len;
        return 1;
    }
}

int sh_vanilla_fixes_synth_resource(const char *name, unsigned char **out, size_t *out_len, int *owns_buf)
{
    char norm[320];
    size_t i;
    if (!out || !out_len || !owns_buf) return 0;
    *out = NULL;
    *out_len = 0;
    *owns_buf = 0;
    if (!sh_vanilla_fixes_enabled() || !name || !*name) return 0;
    vf_norm_path(name, norm, sizeof norm);

    if (strcmp(norm, "remaplist.md6remap") == 0) {
        static const unsigned char empty_remap[] = "\n";
        *out = (unsigned char *)empty_remap;
        *out_len = 1u;
        *owns_buf = 0;
        return 1;
    }
    for (i = 0; i < sizeof g_vf_missing_decal_bimages / sizeof g_vf_missing_decal_bimages[0]; i++) {
        if (strcmp(norm, g_vf_missing_decal_bimages[i]) == 0) {
            *out = (unsigned char *)g_vf_empty_bc7_bimage;
            *out_len = sizeof g_vf_empty_bc7_bimage;
            *owns_buf = 0;
            return 1;
        }
    }
    if (vf_is_stock_empty_baas(norm)) {
        size_t blen = 0;
        unsigned char *baas = vf_build_empty_baas(&blen);
        if (!baas) return 0;
        *out = baas;
        *out_len = blen;
        *owns_buf = 1;
        return 1;
    }
    return 0;
}

/* ---- Missing vanilla string IDs (lowest-priority fallback in strids.c) ---- */

typedef struct vf_str_entry {
    const char *id;
    const char *text;
    int         raw_key; /* 0 = "#str_<id>", 1 = exact dictionary key */
} vf_str_entry;

static const vf_str_entry g_vf_missing_strings[] = {
    { "#dlc_str_ammo_hellRazerGun", "Hellshot Cells", 1 },
    { "#dlc_weapon_boomerang", "Kinetic Mine", 1 },
    { "#dlc_weapon_boomerang_desc", "Deployable proximity mine.", 1 },
    { "audio_log_1", "Audio Log 1", 0 },
    { "audio_log_1_desc", "UAC facility audio log.", 0 },
    { "audio_log_generic", "Audio Log", 0 },
    { "audio_log_generic_desc", "UAC facility audio log.", 0 },
    { "challenge_glory_kills_desc_2", "Perform Glory Kills from further away.", 0 },
    { "challenge_glory_kills_desc_3", "Perform Glory Kills from maximum range.", 0 },
    { "challenge_kill_n_zombies_with_one_barrel_desc", "Kill multiple Possessed with a single explosive barrel.", 0 },
    { "obj_test_leave_hangar", "Leave the Hangar", 0 },
    { "online_lotw_callout_revenge", "Revenge", 0 },
    { "online_mp_derelict_clone", "Derelict", 0 },
    { "online_mp_derelict_clone_desc", "Abandoned UAC facility.", 0 },
    { "snapentity_category_industrial_large_kit", "Industrial Large", 0 },
    { "vegasim_01_sub", "VEGA Training Simulation", 0 },
    { "zion_game_event_allied_baron_spawned_desc", "Allied Baron of Hell spawned.", 0 },
    { "zion_game_event_allied_harvester_spawned_desc", "Allied Harvester spawned.", 0 },
    { "zion_game_event_allied_mancubus_spawned_desc", "Allied Mancubus spawned.", 0 },
    { "zion_game_event_allied_prowler_spawned_desc", "Allied Prowler spawned.", 0 },
    { "zion_game_event_allied_revenant_spawned_desc", "Allied Revenant spawned.", 0 },
    { "zion_game_event_enemy_baron_spawned_desc", "Enemy Baron of Hell spawned.", 0 },
    { "zion_game_event_enemy_harvester_spawned_desc", "Enemy Harvester spawned.", 0 },
    { "zion_game_event_enemy_mancubus_spawned_desc", "Enemy Mancubus spawned.", 0 },
    { "zion_game_event_enemy_prowler_spawned_desc", "Enemy Prowler spawned.", 0 },
    { "zion_game_event_enemy_revenant_spawned_desc", "Enemy Revenant spawned.", 0 },
    { "zion_game_event_hh_desc", "Turn in collected skulls.", 0 },
    { "LARGE ROOMS", "Large Rooms", 1 },
    { "frameless_door_test", "Frameless Door Test", 1 },
    { "frameless_door_test2", "Frameless Door Test 2", 1 },
    { "frameless_door_test3", "Frameless Door Test 3", 1 },
    { "str_snap_module_displayname_aa_ind_heatwave_2", "Heatwave 2", 1 },
    { "x DEPRECATED x", "Deprecated", 1 },
    { "x HEATWAVE x", "Heatwave", 1 },
};

void sh_vanilla_fixes_emit_strings(sh_strids_vanilla_emit_cb emit, void *ctx)
{
    size_t i;
    if (!sh_vanilla_fixes_enabled() || !emit) return;
    for (i = 0; i < sizeof g_vf_missing_strings / sizeof g_vf_missing_strings[0]; i++)
        emit(g_vf_missing_strings[i].id, g_vf_missing_strings[i].text, g_vf_missing_strings[i].raw_key, ctx);
}

/* ---- Engine fix 1: _decalsImageAtlas 8192x8192 -> 16384x16384 direct creation ---- */

#define VF_ATLAS_CTOR_STOLEN  16u
#define VF_ATLAS_CLEAR_STOLEN 16u
#define VF_DECAL_POW2         14u
#define VF_DECAL_DIM          (1u << VF_DECAL_POW2)       /* 16384 */
#define VF_DECAL_TILES_SIDE   (1u << (VF_DECAL_POW2 - 6u)) /* 256 */
#define VF_DECAL_TILES_TOTAL  (VF_DECAL_TILES_SIDE * VF_DECAL_TILES_SIDE) /* 65536 */

/* Decode ScratchImage, imageMgr slot, and lodBias global directly from ImageAtlasCtor's own instructions.
 * Constructing _decalsImageAtlas directly at 16384x16384 avoids the stock 8192x8192 allocation and
 * avoids purging a Vulkan VkImage while its initial staging copies are still pending on the GPU queue. */
int sh_vanilla_fixes_resolve_atlas_helpers(const uint8_t *atlas_ctor, int is_vulkan,
                                           void **scratch_out, void ***mgr_slot_out, const float **lod_bias_out)
{
    const size_t lod_off     = is_vulkan ? 0x187u : 0x193u;
    const size_t mgr_off     = is_vulkan ? 0x19Bu : 0x1A7u;
    const size_t scratch_off = is_vulkan ? 0x1A2u : 0x1AEu;
    uint8_t b_lod[8], b_mgr[7], b_call[9];
    int32_t d_lod = 0, d_mgr = 0, d_call = 0;

    if (scratch_out) *scratch_out = NULL;
    if (mgr_slot_out) *mgr_slot_out = NULL;
    if (lod_bias_out) *lod_bias_out = NULL;
    if (!atlas_ctor) return 0;

    if (!sh_safe_read(atlas_ctor + lod_off, b_lod, sizeof b_lod)) return 0;
    if (!sh_safe_read(atlas_ctor + mgr_off, b_mgr, sizeof b_mgr)) return 0;
    if (!sh_safe_read(atlas_ctor + scratch_off, b_call, sizeof b_call)) return 0;

    if (b_lod[0] != 0xF3 || b_lod[1] != 0x0F || b_lod[2] != 0x10 || b_lod[3] != 0x0D) return 0;
    if (b_mgr[0] != 0x48 || b_mgr[1] != 0x8B || b_mgr[2] != 0x0D) return 0;
    if (b_call[0] != 0xE8 || b_call[5] != 0x48 || b_call[6] != 0x89 || b_call[7] != 0x47 || b_call[8] != 0x78)
        return 0;

    memcpy(&d_lod, b_lod + 4, 4);
    memcpy(&d_mgr, b_mgr + 3, 4);
    memcpy(&d_call, b_call + 1, 4);

    if (lod_bias_out) *lod_bias_out = (const float *)(atlas_ctor + lod_off + 8u + (ptrdiff_t)d_lod);
    if (mgr_slot_out) *mgr_slot_out = (void **)(atlas_ctor + mgr_off + 7u + (ptrdiff_t)d_mgr);
    if (scratch_out)  *scratch_out  = (void *)(atlas_ctor + scratch_off + 5u + (ptrdiff_t)d_call);
    return 1;
}

#ifndef SH_VANILLA_FIXES_PURE
typedef uint32_t *(*vf_atlas_ctor_fn)(uint32_t *self, const char *name, uint32_t w_pow2, uint32_t h_pow2,
                                      uint32_t fmt, uint32_t flags, char p7);
typedef void      (*vf_atlas_clear_fn)(uint32_t *self);
typedef char      (*vf_list_byte_resize_fn)(void *list, int new_size);
typedef void     *(*vf_scratch_image_fn)(void *image_mgr, const char *name, const void *opts);

static vf_atlas_ctor_fn       g_atlas_ctor_orig  = NULL;
static vf_atlas_clear_fn      g_atlas_clear_orig = NULL;
static vf_list_byte_resize_fn g_list_byte_resize = NULL;
static vf_scratch_image_fn    g_scratch_image    = NULL;
static void                 **g_image_mgr_slot   = NULL;
static const float           *g_lod_bias_ptr     = NULL;
static int                    g_atlas_is_vulkan  = 0;

/* idImageAtlas::Clear zeros the tile occupancy map and then stages a full-atlas zero upload for all
 * mips. At 16384x16384 BC7, mip 0 is 256 MB, which exceeds Vulkan's 80 MB staging buffer and throws
 * FatalError7. Resetting the tile map alone is sufficient because newly allocated decals overwrite
 * their own tile rects via SubImageUpload before sampling. */
static void vf_atlas_clear_detour(uint32_t *self)
{
    if (self && sh_vanilla_fixes_enabled() && (self[5] > 8192u || self[6] > 8192u)) {
        uint8_t *tiles = *(uint8_t **)(self + 0x0c);
        int count = (int)self[0x0b];
        if (tiles && count > 0) memset(tiles, 0, (size_t)count);
        return;
    }
    if (g_atlas_clear_orig) g_atlas_clear_orig(self);
}

static uint32_t *vf_atlas_ctor_detour(uint32_t *self, const char *name, uint32_t w_pow2, uint32_t h_pow2,
                                      uint32_t fmt, uint32_t flags, char p7)
{
    if (!self || !sh_vanilla_fixes_enabled() || !name || strcmp(name, "_decalsImageAtlas") != 0 ||
        w_pow2 != 13u || h_pow2 != 13u || fmt != 0x17u ||
        !g_list_byte_resize || !g_scratch_image || !g_image_mgr_slot || !*g_image_mgr_slot) {
        return g_atlas_ctor_orig(self, name, w_pow2, h_pow2, fmt, flags, p7);
    }

    __try {
        uint8_t opts[0x68];
        void *img;
        uint8_t *tiles;
        int cap;

        /* Initialize idImageAtlas fields identically to ImageAtlasCtor, with 16384x16384 (65536 tiles). */
        self[0x10] = 0x250000u;
        *(uint64_t *)(self + 0x0c) = 0;
        *(uint64_t *)(self + 0x0e) = 0;
        self[0x16] = 0x250000u;
        *(uint64_t *)(self + 0x12) = 0;
        *(uint64_t *)(self + 0x14) = 0;
        self[0x1c] = 0x250000u;
        *(uint64_t *)(self + 0x18) = 0;
        *(uint64_t *)(self + 0x1a) = 0;

        self[0]  = VF_DECAL_POW2;
        self[1]  = VF_DECAL_POW2;
        self[2]  = 5u;
        self[3]  = 6u;
        self[4]  = 6u;
        self[5]  = VF_DECAL_DIM;
        self[6]  = VF_DECAL_DIM;
        self[7]  = 0x40u;
        self[8]  = 0x40u;
        self[9]  = VF_DECAL_TILES_SIDE;
        self[10] = VF_DECAL_TILES_SIDE;
        self[11] = VF_DECAL_TILES_TOTAL;

        if (!g_list_byte_resize(self + 0x0c, (int)VF_DECAL_TILES_TOTAL)) {
            backend_log("VANILLA_FIXES: failed to allocate 65536-tile map; falling back to 8192x8192");
            return g_atlas_ctor_orig(self, name, w_pow2, h_pow2, fmt, flags, p7);
        }
        tiles = *(uint8_t **)(self + 0x0c);
        cap = (int)self[0x0f];
        if (!tiles || cap < (int)VF_DECAL_TILES_TOTAL) {
            backend_log("VANILLA_FIXES: unexpected _decalsImageAtlas tile capacity; falling back to 8192x8192");
            return g_atlas_ctor_orig(self, name, w_pow2, h_pow2, fmt, flags, p7);
        }
        memset(tiles, 0, VF_DECAL_TILES_TOTAL);
        self[0x0e] = VF_DECAL_TILES_TOTAL;

        /* Populate renderer-specific idImageOpts identically to ImageAtlasCtor (Vulkan 0x68B, OpenGL 0x64B). */
        memset(opts, 0, sizeof opts);
        *(uint32_t *)(opts + 0x04) = fmt;
        *(uint32_t *)(opts + 0x0c) = VF_DECAL_DIM;
        *(uint32_t *)(opts + 0x10) = VF_DECAL_DIM;
        *(uint32_t *)(opts + 0x1c) = 5u;
        if (g_atlas_is_vulkan) {
            *(uint32_t *)(opts + 0x38) = 8u;
            *(uint32_t *)(opts + 0x3c) = flags;
            *(uint32_t *)(opts + 0x5c) = 0x41500000u; /* 13.0f maxLod */
            if (p7 && g_lod_bias_ptr) *(float *)(opts + 0x60) = *g_lod_bias_ptr;
        } else {
            *(uint32_t *)(opts + 0x34) = 8u;
            *(uint32_t *)(opts + 0x38) = flags;
            *(uint32_t *)(opts + 0x58) = 0x41500000u; /* 13.0f */
            if (p7 && g_lod_bias_ptr) *(float *)(opts + 0x5c) = *g_lod_bias_ptr;
        }

        img = g_scratch_image(*g_image_mgr_slot, name, opts);
        *(void **)(self + 0x1e) = img;
        *(uint8_t *)(self + 0x20) = 0;
        backend_log("VANILLA_FIXES: created _decalsImageAtlas directly at 16384x16384 (65536 tiles)");
        return self;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        backend_log("VANILLA_FIXES: exception creating 16K _decalsImageAtlas; falling back to 8192x8192");
    }
    return g_atlas_ctor_orig(self, name, w_pow2, h_pow2, fmt, flags, p7);
}
#endif

/* ---- Engine fix 2..8: Verified stock engine bug patches ---- */

#define VF_GM_CHECK_OFF  0x104u
#define VF_GM_CALL_OFF   0x118u
#define VF_GM_JMP_OFF    0x11Du

int sh_vanilla_fixes_check_gamemode_site(const uint8_t *fn)
{
    uint8_t b_chk[5], b_call[5], b_jmp[2];
    static const uint8_t exp_chk[5] = { 0x4D, 0x85, 0xC9, 0x74, 0x16 }; /* TEST R9,R9; JZ +0x16 */
    static const uint8_t exp_mov[4] = { 0x48, 0x8B, 0x50, 0x08 };       /* MOV RDX,[RAX+8] */
    static const uint8_t exp_jmp[2] = { 0xEB, 0x03 };                   /* JMP +3 */
    if (!fn) return 0;
    if (!sh_safe_read(fn + VF_GM_CHECK_OFF, b_chk, sizeof b_chk)) return 0;
    if (!sh_safe_read(fn + VF_GM_CALL_OFF - 4u, b_call, sizeof b_call)) return 0;
    if (!sh_safe_read(fn + VF_GM_JMP_OFF, b_jmp, sizeof b_jmp)) return 0;
    return memcmp(b_chk, exp_chk, sizeof exp_chk) == 0 &&
           memcmp(b_call, exp_mov, sizeof exp_mov) == 0 &&
           b_call[4] == 0xE8 &&
           memcmp(b_jmp, exp_jmp, sizeof exp_jmp) == 0;
}

/* Vulkan-only: vulkan_pipelines.bin entry loader (FUN_141897bc0). Keeps *(entry+8)=0 so the caller skips
 * absent campaign/MP renderProgs while suppressing the 31 stale cache-entry warnings. */
#define VF_SIG_VK_PIPELINE_READ SH_SIGNATURES[SH_SIG_VfVkPipelineRead]   /* src/sdk/sigs/backend/vanilla_fixes.json */
#define VF_VK_PIPE_CHK_OFF  0x76u
#define VF_VK_PIPE_CALL_OFF 0x86u
#define VF_VK_PIPE_JMP_OFF  0x8Bu

static int vf_check_vk_pipeline_site(const uint8_t *fn)
{
    uint8_t pre[12], callb[1], jmpb[2];
    static const uint8_t exp_pre[12] = {
        0x48, 0x89, 0x4E, 0x08, /* MOV [RSI+8], RCX */
        0x48, 0x85, 0xC9,       /* TEST RCX, RCX */
        0x75, 0x0E,             /* JNZ +0x0E */
        0x48, 0x8D, 0x0D        /* LEA RCX, [...] */
    };
    static const uint8_t exp_jmp[2] = { 0xEB, 0x27 };
    if (!fn) return 0;
    return sh_safe_read(fn + VF_VK_PIPE_CHK_OFF, pre, sizeof pre) &&
           sh_safe_read(fn + VF_VK_PIPE_CALL_OFF, callb, sizeof callb) &&
           sh_safe_read(fn + VF_VK_PIPE_JMP_OFF, jmpb, sizeof jmpb) &&
           memcmp(pre, exp_pre, sizeof exp_pre) == 0 &&
           callb[0] == 0xE8 &&
           memcmp(jmpb, exp_jmp, sizeof exp_jmp) == 0;
}

/* idDeclUpgrade::Touch and ::Release iterate all upgrade modifiers and call GetModifiedDecl(op, &val)
 * without checking op == 4 (MOD_OP_SET_DECL), logging "Invalid Op Type!" for numeric modifiers. */
#define VF_SIG_UPGRADE_TOUCH SH_SIGNATURES[SH_SIG_VfUpgradeTouch]   /* src/sdk/sigs/backend/vanilla_fixes.json */
#define VF_UPG_TOUCH_OFF 0xF8u

#define VF_SIG_UPGRADE_RELEASE SH_SIGNATURES[SH_SIG_VfUpgradeRelease]   /* src/sdk/sigs/backend/vanilla_fixes.json */
#define VF_UPG_REL_OFF 0x87u

static int vf_check_upgrade_touch_site(const uint8_t *fn)
{
    uint8_t b[24];
    static const uint8_t exp_pre[12] = {
        0x8B, 0x4C, 0x37, 0x08, /* MOV ECX, [RDI+RSI+8] */
        0x48, 0x8D, 0x57, 0x10, /* LEA RDX, [RDI+0x10] */
        0x48, 0x03, 0xD6,       /* ADD RDX, RSI */
        0xE8                    /* CALL GetModifiedDecl */
    };
    static const uint8_t exp_post[8] = {
        0x48, 0x8B, 0xF8,       /* MOV RDI, RAX */
        0x48, 0x85, 0xC0,       /* TEST RAX, RAX */
        0x74, 0x39              /* JZ +0x39 */
    };
    if (!fn || !sh_safe_read(fn + VF_UPG_TOUCH_OFF, b, sizeof b)) return 0;
    return memcmp(b, exp_pre, sizeof exp_pre) == 0 &&
           memcmp(b + 16, exp_post, sizeof exp_post) == 0;
}

static int vf_check_upgrade_release_site(const uint8_t *fn)
{
    uint8_t b[24];
    static const uint8_t exp_pre[12] = {
        0x8B, 0x4C, 0x07, 0x08, /* MOV ECX, [RDI+RAX+8] */
        0x48, 0x8D, 0x50, 0x10, /* LEA RDX, [RAX+0x10] */
        0x48, 0x03, 0xD7,       /* ADD RDX, RDI */
        0xE8                    /* CALL GetModifiedDecl */
    };
    static const uint8_t exp_post[8] = {
        0x48, 0x8B, 0xD8,       /* MOV RBX, RAX */
        0x48, 0x85, 0xC0,       /* TEST RAX, RAX */
        0x74, 0x39              /* JZ +0x39 */
    };
    if (!fn || !sh_safe_read(fn + VF_UPG_REL_OFF, b, sizeof b)) return 0;
    return memcmp(b, exp_pre, sizeof exp_pre) == 0 &&
           memcmp(b + 16, exp_post, sizeof exp_post) == 0;
}

/* idGameLocal::LoadMap leftover dev cmdSystem->AppendCommandText("sys_dumpMemory"). */
#define VF_SIG_LOADMAP_DUMPMEM SH_SIGNATURES[SH_SIG_VfLoadMapDumpMem]   /* src/sdk/sigs/backend/vanilla_fixes.json */
#define VF_DUMPMEM_CALL_OFF 0x11u

static int vf_check_loadmap_dumpmem_site(const uint8_t *site)
{
    uint8_t b[20];
    int32_t disp = 0;
    char str[16];
    static const uint8_t exp_call[3] = { 0xFF, 0x50, 0x48 }; /* CALL qword ptr [RAX+0x48] */
    if (!site || !sh_safe_read(site, b, sizeof b)) return 0;
    if (b[10] != 0x48 || b[11] != 0x8D || b[12] != 0x15) return 0;
    if (memcmp(b + VF_DUMPMEM_CALL_OFF, exp_call, sizeof exp_call) != 0) return 0;
    memcpy(&disp, b + 13, 4);
    if (!sh_safe_read(site + 17 + (ptrdiff_t)disp, str, 15)) return 0;
    return memcmp(str, "sys_dumpMemory", 15) == 0;
}

/* SnapMap editor SWF preloader unconditionally requests deleted snapmaps/radial_menu and radial_menu_old. */
#define VF_SIG_EDITOR_SWF_PRELOAD SH_SIGNATURES[SH_SIG_VfEditorSwfPreload]   /* src/sdk/sigs/backend/vanilla_fixes.json */
#define VF_SWF_PRELOAD_RADIAL1_OFF 0x23u
#define VF_SWF_PRELOAD_RADIAL2_OFF 0x2Fu

static int vf_check_editor_swf_preload_site(const uint8_t *fn)
{
    uint8_t b[0x58];
    static const uint8_t exp_tail[5] = { 0x48, 0x83, 0xC4, 0x28, 0xE9 };
    if (!fn || !sh_safe_read(fn, b, sizeof b)) return 0;
    return b[0x1C] == 0x48 && b[0x1D] == 0x8B && b[0x1E] == 0x0D &&
           b[VF_SWF_PRELOAD_RADIAL1_OFF] == 0xE8 &&
           b[0x28] == 0x48 && b[0x29] == 0x8B && b[0x2A] == 0x0D &&
           b[VF_SWF_PRELOAD_RADIAL2_OFF] == 0xE8 &&
           memcmp(b + 0x53, exp_tail, sizeof exp_tail) == 0;
}

/* idThreatSensorVisualComponent::Initialize warns when threatSensorVisualEntityDef == NULL on non-MP
 * players (such as shell_map's player_0), even though those player entityDefs intentionally have none. */
#define VF_SIG_THREAT_SENSOR_INIT SH_SIGNATURES[SH_SIG_VfThreatSensorInit]   /* src/sdk/sigs/backend/vanilla_fixes.json */
#define VF_THREAT_CHK_OFF  0x64u
#define VF_THREAT_CALL_OFF 0x79u

static int vf_check_threat_sensor_site(const uint8_t *fn)
{
    uint8_t b[0x20];
    static const uint8_t exp_pre[17] = {
        0x48, 0x83, 0x79, 0x08, 0x00,       /* CMP qword [RCX+8], 0 */
        0x75, 0x18,                         /* JNZ +0x18 */
        0x49, 0x8B, 0x90, 0x88, 0x03, 0x00, 0x00, /* MOV RDX, [R8+0x388] */
        0x48, 0x8D, 0x0D                    /* LEA RCX, [...] */
    };
    static const uint8_t exp_jmp[5] = { 0xE9, 0x14, 0x01, 0x00, 0x00 };
    if (!fn || !sh_safe_read(fn + VF_THREAT_CHK_OFF, b, sizeof b)) return 0;
    return memcmp(b, exp_pre, sizeof exp_pre) == 0 &&
           b[0x15] == 0xE8 &&
           memcmp(b + 0x1A, exp_jmp, sizeof exp_jmp) == 0;
}

/* idSWFTextInstance font lookup logs 20 warnings per Play for 3 legacy font names in stock MP HUD SWFs
 * ('venacti rg', 'zero threes', 'uniwars rg') absent from the engine's hardcoded 13-font table. */
#define VF_SIG_SWF_FONT_LOOKUP SH_SIGNATURES[SH_SIG_VfSwfFontLookup]   /* src/sdk/sigs/backend/vanilla_fixes.json */
#define VF_SWF_FONT_CHK_OFF 0x83u
#define VF_SWF_FONT_JNZ_OFF 0x8Au

static int vf_check_swf_font_site(const uint8_t *fn)
{
    uint8_t b[0x32];
    static const uint8_t exp_cmp[9] = { 0x83, 0xBB, 0x44, 0x01, 0x00, 0x00, 0xFF, 0x75, 0x23 };
    static const uint8_t exp_epi[6] = { 0x48, 0x83, 0xC4, 0x20, 0x5B, 0xC3 };
    if (!fn || !sh_safe_read(fn + VF_SWF_FONT_CHK_OFF, b, sizeof b)) return 0;
    return memcmp(b, exp_cmp, sizeof exp_cmp) == 0 &&
           b[0x27] == 0xE9 &&
           memcmp(b + 0x2C, exp_epi, sizeof exp_epi) == 0;
}

/* ---- Clean-console stock noise fixes (pure stock sites + allowlist-guarded relays) ---- */

static int vf_ends_with_ci(const char *s, const char *suffix)
{
    size_t sl, fl;
    if (!s || !suffix) return 0;
    sl = strlen(s);
    fl = strlen(suffix);
    if (sl < fl) return 0;
    return _stricmp(s + sl - fl, suffix) == 0;
}

/* 13 removed stock cvar/command names still referenced by size-verified candidate.cfg and encrypted stock MP cfgs. */
static const char *const g_vf_dead_stock_cmds[] = {
    "build_packageParent",
    "build_packageBranch",
    "build_candidateURL",
    "build_candidateRecipeDescription",
    "build_binaryBranch",
    "build_binaryChange",
    "p_lowDamageValue",
    "hackModuleSpeedDemonIncreasePercent",
    "joy_newCode",
    "view_screenDamageLowHealthThreshold",
    "gc_resultsTimeMS",
    "gc_ignoreNoTeamPlayers",
    "dp_showOutlineMaxDistance",
};

int sh_vanilla_fixes_is_dead_stock_cmd(const char *cmd)
{
    size_t i;
    if (!cmd || !*cmd) return 0;
    for (i = 0; i < sizeof g_vf_dead_stock_cmds / sizeof g_vf_dead_stock_cmds[0]; i++)
        if (_stricmp(cmd, g_vf_dead_stock_cmds[i]) == 0) return 1;
    return 0;
}

int sh_vanilla_fixes_is_dead_stock_swf(const char *swf)
{
    if (!swf || !*swf) return 0;
    return _stricmp(swf, "swf/snapmaps/radial_menu.swf") == 0 ||
           _stricmp(swf, "swf/snapmaps/radial_menu_old.swf") == 0;
}

int sh_vanilla_fixes_is_stock_base_editor_def(const char *name)
{
    if (!name || !*name) return 0;
    /* Never silence mod-owned snapEditorEntityDef decls. */
    if (_strnicmp(name, "mods/", 5) == 0) return 0;
    return vf_ends_with_ci(name, "_base") || _stricmp(name, "demons/imp") == 0;
}

int sh_vanilla_fixes_is_stock_missing_foliage(const char *path)
{
    if (!path || !*path) return 0;
    return _stricmp(path, "maps/game/shell_map/shell_map.bfoliage") == 0 ||
           _stricmp(path, "DynamicSnapMap/DynamicSnapMap.bfoliage") == 0;
}

typedef struct vf_lea_call_site {
    sh_sig_id sig;     /* src/sdk/sigs/backend/vanilla_fixes.json */
    uint32_t  lea_off; /* offset of 7-byte LEA RCX,[rip+disp32] immediately before 5-byte E8 rel32 */
} vf_lea_call_site;

/* Pure stock dev/noise print calls: verified on both DOOMx64vk.exe and DOOMx64.exe. */
static const vf_lea_call_site g_vf_nop_call_sites[] = {
    /* Razer Chroma SDK success message printed via Warning() ("Found DLL methods!"). */
    { SH_SIG_VfChromaDllFound, 0x92Bu },
    /* idResource::~idResource staticResource warning fired 16x when boot intro Bink videos unload. */
    { SH_SIG_VfStaticResDtor1, 0x26u },
    { SH_SIG_VfStaticResDtor2, 0x2Du },
    /* FXManager "Client got ahead of FX serialization" printed 17x for stock demons on SnapMap Play. */
    { SH_SIG_VfFxClientAhead, 0x44Fu },
    /* idEnvironmentSuit no-health-decl warning on shell_map player_0 (preserves health=0 init). */
    { SH_SIG_VfEnvSuitNoHealth, 0x7Bu },
    /* CAN'T FIND idInfluenceSpawnSettings warning on SnapMap / shell_map (preserves default spawn). */
    { SH_SIG_VfInfluenceMissing, 0x3Bu },
    /* idAmbientLighting::LoadAmbientLighting missing monolithic DynamicSnapMap.ambientsh warning. */
    { SH_SIG_VfAmbientShMissing, 0x12Fu },
    /* PVS loader "failed to open maps/game/shell_map/shell_map.pvs" (preserves bad-version error). */
    { SH_SIG_VfPvsOpenFailed, 0x1D9u },
    /* Missing idBecomeDemonPropSpawner warning on SnapMap maps without a placed Demon Rune spawner. */
    { SH_SIG_VfBecomeDemonSpawner, 0x325u },
    /* idHands::Reset "hands webAnimator decl null" printed on shell_map and initial Play spawn. */
    { SH_SIG_VfHandsResetNull, 0x741u },
    /* SWF PlaySound "No sound world" printed when snap_scoreboard initializes before sound world. */
    { SH_SIG_VfSwfNoSound1, 0x1Bu },
    { SH_SIG_VfSwfNoSound2, 0x49u },
    /* Empty-name " is an invalid traversal entity for late addition" during palette scan. */
    { SH_SIG_VfTraversalInvalid, 0x0u },
};

/* RestartRenderThread early-return dev message: tail-jump E9 Printf at +0x22 -> RET. */
#define VF_SIG_RESTART_RENDER SH_SIGNATURES[SH_SIG_VfRestartRenderUnsync]   /* src/sdk/sigs/backend/vanilla_fixes.json */
#define VF_RESTART_RENDER_LEA_OFF 0x15u
#define VF_RESTART_RENDER_JMP_OFF 0x22u

/* _vmtr_dlc1..5.vmtr loader loop probes unshipped _vmtr_dlc5.vmtr (iVar3 < 6 -> iVar3 < 5). */
#define VF_SIG_VMTR_LOAD_LOOP SH_SIGNATURES[SH_SIG_VfVmtrLoadLoop]   /* src/sdk/sigs/backend/vanilla_fixes.json */
#define VF_VMTR_LOOP_CMP_OFF 0x119u
#define VF_VMTR_LOOP_IMM_OFF 0x11Bu

/* idSnapRenderWorld entity render-slot builder checks slot->renderModel (+0x70) != NULL with JZ +0x2A (to +0x33),
 * landing on the unguarded allowsDecals flag write (`OR byte ptr [RAX+0x150], 2`) instead of +0x4A. */
#define VF_SIG_SNAP_RENDER_SLOT_DECALS SH_SIGNATURES[SH_SIG_VfSnapRenderSlotDecals]   /* src/sdk/sigs/backend/vanilla_fixes.json */
#define VF_SNAP_DECALS_JZ_IMM_OFF 0x08u

/* idMD6Anim R1 frame decoder writes padding slots [skel->numJoints .. (skel->numJoints+7)&~7) without
 * clamping to maxJoints, overflowing the 9-slot prev_origin buffers when called with maxJoints=8 on >8-joint
 * skeletons (for example 9-joint rigs overwrite prev_origin_trans with scale=(1,1,1), causing (-1,-1,-1)/tick drift). */
#define VF_SIG_MD6_DECODE_ANIM          SH_SIGNATURES[SH_SIG_VfMd6DecodeAnim]          /* src/sdk/sigs/backend/vanilla_fixes.json */
#define VF_SIG_RENDERPARM_PARSE_VALUE   SH_SIGNATURES[SH_SIG_VfRenderParmParseValue]   /* src/sdk/sigs/backend/vanilla_fixes.json */
#define VF_SIG_PARMBLOCK_SET_PARM       SH_SIGNATURES[SH_SIG_VfParmBlockSetParm]       /* src/sdk/sigs/backend/vanilla_fixes.json */
#define VF_SIG_INSTANTIATE_RENDER_MODEL SH_SIGNATURES[SH_SIG_VfInstantiateRenderModel] /* src/sdk/sigs/backend/vanilla_fixes.json */

typedef void (*vf_md6_decode_fn)(const void *skel, uint64_t max_joints, const void *anim, const void *frameset,
                                 int frame_offset, float frame_lerp,
                                 void *out_quat, void *out_scale, void *out_trans, void *out_user);
static vf_md6_decode_fn g_vf_md6_decode_orig;

static void vf_md6_decode_detour(const void *skel, uint64_t max_joints, const void *anim, const void *frameset,
                                 int frame_offset, float frame_lerp,
                                 void *out_quat, void *out_scale, void *out_trans, void *out_user)
{
    uint16_t lim = (uint16_t)max_joints;
    uint16_t nj = skel ? *(const uint16_t *)((const uint8_t *)skel + 2) : 0;
    uint16_t pj = (uint16_t)((nj + 7u) & ~7u);
    if (!skel || pj <= lim || pj > 256u || !out_quat || !out_scale || !out_trans || !sh_vanilla_fixes_enabled()) {
        g_vf_md6_decode_orig(skel, max_joints, anim, frameset, frame_offset, frame_lerp,
                             out_quat, out_scale, out_trans, out_user);
        return;
    }
    {
        __declspec(align(16)) uint8_t scratch[3u * 257u * 16u];
        void *tq = scratch;
        void *ts = scratch + 257u * 16u;
        void *tt = scratch + 2u * 257u * 16u;
        size_t copy_bytes = (size_t)lim * 16u;
        g_vf_md6_decode_orig(skel, max_joints, anim, frameset, frame_offset, frame_lerp,
                             tq, ts, tt, out_user);
        if (copy_bytes) {
            memcpy(out_quat, tq, copy_bytes);
            memcpy(out_scale, ts, copy_bytes);
            memcpy(out_trans, tt, copy_bytes);
        }
    }
}

#ifndef SH_VANILLA_FIXES_PURE
typedef void (*vf_rp_parse_val_fn)(const void *parm, void *lexer, uint64_t *out_val);
typedef void (*vf_pb_set_parm_fn)(void *block, const void *parm, const void *val);
typedef void (*vf_instantiate_rm_fn)(void *info, const void *scale, const void *axis,
                                     const char *ent_name, void *world);

static vf_rp_parse_val_fn   g_vf_rp_parse_val_orig;
static vf_pb_set_parm_fn    g_vf_pb_set_parm_orig;
static vf_instantiate_rm_fn g_vf_instantiate_rm_orig;
static volatile LONG        g_vf_null_rp_logged = 0;

static void vf_rp_parse_val_detour(const void *parm, void *lexer, uint64_t *out_val)
{
    if (!parm && sh_vanilla_fixes_enabled()) {
        if (out_val) {
            out_val[0] = 0;
            out_val[1] = 0;
        }
        return;
    }
    g_vf_rp_parse_val_orig(parm, lexer, out_val);
}

static void vf_pb_set_parm_detour(void *block, const void *parm, const void *val)
{
    if (!parm && sh_vanilla_fixes_enabled()) return;
    g_vf_pb_set_parm_orig(block, parm, val);
}

static void vf_scan_null_renderparms_seh(const void *info, int *out_count, int *out_first)
{
    int count = 0, first = -1;
    __try {
        if (info && *(const void *const *)info != NULL) {
            const uint8_t *list = *(const uint8_t *const *)((const uint8_t *)info + 0x50u);
            int num = *(const int *)((const uint8_t *)info + 0x58u);
            if (list && num > 0 && num <= 4096) {
                int i;
                for (i = 0; i < num; i++) {
                    const void *p = *(const void *const *)(list + (size_t)i * 0x38u);
                    if (!p) {
                        if (first < 0) first = i;
                        count++;
                    }
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        count = 0;
        first = -1;
    }
    *out_count = count;
    *out_first = first;
}

static void vf_instantiate_rm_detour(void *info, const void *scale, const void *axis,
                                     const char *ent_name, void *world)
{
    if (info && sh_vanilla_fixes_enabled()) {
        int null_count = 0, first_idx = -1;
        vf_scan_null_renderparms_seh(info, &null_count, &first_idx);
        if (null_count > 0 && InterlockedIncrement(&g_vf_null_rp_logged) <= 32) {
            char msg[256];
            const char *who = "<unnamed>";
            __try {
                if (ent_name && ent_name[0]) who = ent_name;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                who = "<unnamed>";
            }
            _snprintf_s(msg, sizeof msg, _TRUNCATE,
                        "RENDERPARM: skipped %d NULL renderParm slot(s) (first item[%d]) on entity '%s'",
                        null_count, first_idx, who);
            backend_log(msg);
        }
    }
    g_vf_instantiate_rm_orig(info, scale, axis, ent_name, world);
}
#endif

/* Allowlist-guarded near-relay print call sites (silences only exact stock entries, never mod/user errors). */
enum {
    VF_RELAY_UNKNOWN_CMD = 0,
    VF_RELAY_SWF_NOT_FOUND,
    VF_RELAY_GIVE_ITEM_DUP,
    VF_RELAY_DUP_ENT_PALETTE,
    VF_RELAY_FOLIAGE_OPEN,
    VF_RELAY_NULL_ENTDEF,
    VF_RELAY_COUNT
};

static const vf_lea_call_site g_vf_relay_sites[VF_RELAY_COUNT] = {
    { SH_SIG_VfCmdExecToken, 0x14Fu },
    { SH_SIG_VfSwfFileNotFound, 0x6Bu },
    { SH_SIG_VfGiveItemDup, 0x41Du },
    { SH_SIG_VfDupEntPalette, 0xACu },
    { SH_SIG_VfFoliageOpen, 0x80u },
    { SH_SIG_VfEditorNullEntDef, 0x15u },
};

static int vf_check_lea_call_site(const uint8_t *fn, uint32_t lea_off)
{
    uint8_t b[12];
    if (!fn || !sh_safe_read(fn + lea_off, b, sizeof b)) return 0;
    return b[0] == 0x48 && b[1] == 0x8D && b[2] == 0x0D && b[7] == 0xE8;
}

static int vf_check_restart_render_site(const uint8_t *fn)
{
    uint8_t b[18];
    static const uint8_t exp_epi[6] = { 0x48, 0x83, 0xC4, 0x38, 0x5E, 0x5D };
    if (!fn || !sh_safe_read(fn + VF_RESTART_RENDER_LEA_OFF, b, sizeof b)) return 0;
    return b[0] == 0x48 && b[1] == 0x8D && b[2] == 0x0D &&
           memcmp(b + 7, exp_epi, sizeof exp_epi) == 0 &&
           b[13] == 0xE9;
}

static int vf_check_vmtr_loop_site(const uint8_t *fn)
{
    uint8_t b[5];
    static const uint8_t exp[5] = { 0x83, 0xFB, 0x06, 0x7C, 0x92 }; /* CMP EBX, 6; JL -0x6E */
    if (!fn || !sh_safe_read(fn + VF_VMTR_LOOP_CMP_OFF, b, sizeof b)) return 0;
    return memcmp(b, exp, sizeof exp) == 0;
}

static int vf_check_snap_render_slot_decals_site(const uint8_t *site)
{
    uint8_t head[9], decals[23], next[10];
    static const uint8_t exp_head[9] = {
        0x48, 0x8B, 0x4F, 0x70, /* MOV RCX, [RDI+0x70] */
        0x48, 0x85, 0xC9,       /* TEST RCX, RCX */
        0x74, 0x2A              /* JZ +0x2A (-> +0x33) */
    };
    static const uint8_t exp_decals[23] = {
        0x48, 0x8B, 0x03,                         /* MOV RAX, [RBX] */
        0xF6, 0x80, 0xD0, 0x03, 0x00, 0x00, 0x08, /* TEST byte [RAX+0x3D0], 8 */
        0x74, 0x0B,                               /* JZ +0x0B (-> +0x4A) */
        0x48, 0x8B, 0x47, 0x70,                   /* MOV RAX, [RDI+0x70] */
        0x80, 0x88, 0x50, 0x01, 0x00, 0x00, 0x02  /* OR byte [RAX+0x150], 2 */
    };
    static const uint8_t exp_next[10] = {
        0x48, 0x8B, 0x03,                         /* MOV RAX, [RBX] */
        0x83, 0xB8, 0xC8, 0x03, 0x00, 0x00, 0x03  /* CMP dword [RAX+0x3C8], 3 */
    };
    if (!site) return 0;
    return sh_safe_read(site, head, sizeof head) &&
           sh_safe_read(site + 0x33u, decals, sizeof decals) &&
           sh_safe_read(site + 0x4Au, next, sizeof next) &&
           memcmp(head, exp_head, sizeof exp_head) == 0 &&
           memcmp(decals, exp_decals, sizeof exp_decals) == 0 &&
           memcmp(next, exp_next, sizeof exp_next) == 0;
}

int sh_vanilla_fixes_check_code_sites(const uint8_t *module_base, int *is_vulkan_out)
{
    sig_result r;
    size_t i;
    int is_vk = 0;
    if (is_vulkan_out) *is_vulkan_out = 0;
    if (!module_base) return 0;

    if (sig_resolve_one(module_base, &VF_SIG_VK_PIPELINE_READ, &r) == SIG_OK) {
        is_vk = 1;
        if (!vf_check_vk_pipeline_site((const uint8_t *)r.addr)) return 0;
    }
    if (is_vulkan_out) *is_vulkan_out = is_vk;

    if (sig_resolve_one(module_base, &VF_SIG_UPGRADE_TOUCH, &r) != SIG_OK ||
        !vf_check_upgrade_touch_site((const uint8_t *)r.addr)) return 0;
    if (sig_resolve_one(module_base, &VF_SIG_UPGRADE_RELEASE, &r) != SIG_OK ||
        !vf_check_upgrade_release_site((const uint8_t *)r.addr)) return 0;
    if (sig_resolve_one(module_base, &VF_SIG_LOADMAP_DUMPMEM, &r) != SIG_OK ||
        !vf_check_loadmap_dumpmem_site((const uint8_t *)r.addr)) return 0;
    if (sig_resolve_one(module_base, &VF_SIG_EDITOR_SWF_PRELOAD, &r) != SIG_OK ||
        !vf_check_editor_swf_preload_site((const uint8_t *)r.addr)) return 0;
    if (sig_resolve_one(module_base, &VF_SIG_THREAT_SENSOR_INIT, &r) != SIG_OK ||
        !vf_check_threat_sensor_site((const uint8_t *)r.addr)) return 0;
    if (sig_resolve_one(module_base, &VF_SIG_SWF_FONT_LOOKUP, &r) != SIG_OK ||
        !vf_check_swf_font_site((const uint8_t *)r.addr)) return 0;

    if (sig_resolve_one(module_base, &VF_SIG_RESTART_RENDER, &r) != SIG_OK ||
        !vf_check_restart_render_site((const uint8_t *)r.addr)) return 0;
    if (sig_resolve_one(module_base, &VF_SIG_VMTR_LOAD_LOOP, &r) != SIG_OK ||
        !vf_check_vmtr_loop_site((const uint8_t *)r.addr)) return 0;
    if (sig_resolve_one(module_base, &VF_SIG_SNAP_RENDER_SLOT_DECALS, &r) != SIG_OK ||
        !vf_check_snap_render_slot_decals_site((const uint8_t *)r.addr)) return 0;
    if (sig_resolve_one(module_base, &VF_SIG_RENDERPARM_PARSE_VALUE, &r) != SIG_OK) return 0;
    if (sig_resolve_one(module_base, &VF_SIG_PARMBLOCK_SET_PARM, &r) != SIG_OK) return 0;
    if (sig_resolve_one(module_base, &VF_SIG_INSTANTIATE_RENDER_MODEL, &r) != SIG_OK) return 0;

    for (i = 0; i < sizeof g_vf_nop_call_sites / sizeof g_vf_nop_call_sites[0]; i++) {
        if (sig_resolve_one(module_base, &SH_SIGNATURES[g_vf_nop_call_sites[i].sig], &r) != SIG_OK ||
            !vf_check_lea_call_site((const uint8_t *)r.addr, g_vf_nop_call_sites[i].lea_off))
            return 0;
    }
    for (i = 0; i < VF_RELAY_COUNT; i++) {
        if (sig_resolve_one(module_base, &SH_SIGNATURES[g_vf_relay_sites[i].sig], &r) != SIG_OK ||
            !vf_check_lea_call_site((const uint8_t *)r.addr, g_vf_relay_sites[i].lea_off))
            return 0;
    }
    if (!sh_vanilla_vk_check_sites(module_base, is_vk)) return 0;
    return 1;
}

#ifndef SH_VANILLA_FIXES_PURE
typedef void (*vf_print2_fn)(const char *fmt, const char *a1);
typedef void (*vf_print3_fn)(const char *fmt, const char *a1, const char *a2);

static int g_vf_early_installed = 0;
static int g_vf_installed = 0;
static sh_patch_handle g_vf_gm_patch;
static sh_patch_handle g_vf_vk_pipe_patch;
static sh_patch_handle g_vf_upg_touch_patch;
static sh_patch_handle g_vf_upg_rel_patch;
static sh_patch_handle g_vf_dumpmem_patch;
static sh_patch_handle g_vf_swf_pre1_patch;
static sh_patch_handle g_vf_swf_pre2_patch;
static sh_patch_handle g_vf_threat_patch;
static sh_patch_handle g_vf_swffont_patch;
static sh_patch_handle g_vf_restart_render_patch;
static sh_patch_handle g_vf_vmtr_loop_patch;
static sh_patch_handle g_vf_snap_decals_patch;
static sh_patch_handle g_vf_nop_call_patches[sizeof g_vf_nop_call_sites / sizeof g_vf_nop_call_sites[0]];
static sh_patch_handle g_vf_relay_patches[VF_RELAY_COUNT];
static uint8_t        *g_vf_relay_page = NULL;
static void           *g_vf_relay_orig[VF_RELAY_COUNT];

static void vf_relay_unknown_cmd(const char *fmt, const char *cmd)
{
    if (sh_vanilla_fixes_enabled() && sh_vanilla_fixes_is_dead_stock_cmd(cmd)) return;
    if (g_vf_relay_orig[VF_RELAY_UNKNOWN_CMD])
        ((vf_print2_fn)g_vf_relay_orig[VF_RELAY_UNKNOWN_CMD])(fmt, cmd);
}

static void vf_relay_swf_not_found(const char *fmt, const char *swf)
{
    if (sh_vanilla_fixes_enabled() && sh_vanilla_fixes_is_dead_stock_swf(swf)) return;
    if (g_vf_relay_orig[VF_RELAY_SWF_NOT_FOUND])
        ((vf_print2_fn)g_vf_relay_orig[VF_RELAY_SWF_NOT_FOUND])(fmt, swf);
}

static void vf_relay_give_item_dup(const char *fmt, const char *item, const char *ent)
{
    if (sh_vanilla_fixes_enabled() && item && ent &&
        _stricmp(item, "weapon/zion/player/sp/fists") == 0 &&
        _stricmp(ent, "player_0") == 0) {
        return;
    }
    if (g_vf_relay_orig[VF_RELAY_GIVE_ITEM_DUP])
        ((vf_print3_fn)g_vf_relay_orig[VF_RELAY_GIVE_ITEM_DUP])(fmt, item, ent);
}

static void vf_relay_dup_ent_palette(const char *fmt, const char *ent)
{
    if (sh_vanilla_fixes_enabled() && ent && _stricmp(ent, "snapmaps/unknown") == 0) return;
    if (g_vf_relay_orig[VF_RELAY_DUP_ENT_PALETTE])
        ((vf_print2_fn)g_vf_relay_orig[VF_RELAY_DUP_ENT_PALETTE])(fmt, ent);
}

static void vf_relay_foliage_open(const char *fmt, const char *path)
{
    if (sh_vanilla_fixes_enabled() && sh_vanilla_fixes_is_stock_missing_foliage(path)) return;
    if (g_vf_relay_orig[VF_RELAY_FOLIAGE_OPEN])
        ((vf_print2_fn)g_vf_relay_orig[VF_RELAY_FOLIAGE_OPEN])(fmt, path);
}

static void vf_relay_null_entdef(const char *fmt, const char *name)
{
    if (sh_vanilla_fixes_enabled() && sh_vanilla_fixes_is_stock_base_editor_def(name)) return;
    if (g_vf_relay_orig[VF_RELAY_NULL_ENTDEF])
        ((vf_print2_fn)g_vf_relay_orig[VF_RELAY_NULL_ENTDEF])(fmt, name);
}

static int vf_install_relays(const uint8_t *module_base)
{
    static void *const handlers[VF_RELAY_COUNT] = {
        (void *)vf_relay_unknown_cmd,
        (void *)vf_relay_swf_not_found,
        (void *)vf_relay_give_item_dup,
        (void *)vf_relay_dup_ent_palette,
        (void *)vf_relay_foliage_open,
        (void *)vf_relay_null_entdef,
    };
    uint8_t *call_addrs[VF_RELAY_COUNT];
    uint8_t  orig_calls[VF_RELAY_COUNT][5];
    size_t i;
    int installed = 0;
    DWORD old_prot = 0;

    memset(call_addrs, 0, sizeof call_addrs);
    for (i = 0; i < VF_RELAY_COUNT; i++) {
        sig_result r;
        uint8_t *call_p;
        int32_t disp = 0;
        if (sig_resolve_one(module_base, &SH_SIGNATURES[g_vf_relay_sites[i].sig], &r) != SIG_OK) continue;
        if (!vf_check_lea_call_site((const uint8_t *)r.addr, g_vf_relay_sites[i].lea_off)) continue;
        call_p = (uint8_t *)r.addr + g_vf_relay_sites[i].lea_off + 7u;
        if (!sh_safe_read(call_p, orig_calls[i], 5u) || orig_calls[i][0] != 0xE8) continue;
        memcpy(&disp, orig_calls[i] + 1, 4);
        g_vf_relay_orig[i] = (void *)(call_p + 5 + (ptrdiff_t)disp);
        call_addrs[i] = call_p;
    }

    g_vf_relay_page = (uint8_t *)sh_near_page_alloc((uintptr_t)module_base + 0x1000000u);
    if (!g_vf_relay_page) return 0;

    for (i = 0; i < VF_RELAY_COUNT; i++) {
        uint8_t *stub = g_vf_relay_page + i * 16u;
        void *h = handlers[i];
        stub[0] = 0xFF; stub[1] = 0x25; stub[2] = 0x00; stub[3] = 0x00; stub[4] = 0x00; stub[5] = 0x00;
        memcpy(stub + 6, &h, 8);
    }
    if (!VirtualProtect(g_vf_relay_page, SH_NEAR_PAGE_BYTES, PAGE_EXECUTE_READ, &old_prot)) {
        VirtualFree(g_vf_relay_page, 0, MEM_RELEASE);
        g_vf_relay_page = NULL;
        return 0;
    }
    FlushInstructionCache(GetCurrentProcess(), g_vf_relay_page, VF_RELAY_COUNT * 16u);

    for (i = 0; i < VF_RELAY_COUNT; i++) {
        uint8_t *stub = g_vf_relay_page + i * 16u;
        intptr_t dist;
        int32_t rel;
        uint8_t patch[5];
        if (!call_addrs[i]) continue;
        dist = (intptr_t)stub - (intptr_t)(call_addrs[i] + 5);
        if (dist < INT32_MIN || dist > INT32_MAX) continue;
        rel = (int32_t)dist;
        patch[0] = 0xE8;
        memcpy(patch + 1, &rel, 4);
        if (code_patch(call_addrs[i], orig_calls[i], patch, 5u, &g_vf_relay_patches[i]) == B2_PATCH_OK)
            installed++;
    }
    return installed;
}

static int vf_nop_site(uint8_t *addr, size_t n, sh_patch_handle *h)
{
    uint8_t orig[8], nops[8];
    if (!addr || n == 0 || n > sizeof orig) return 0;
    if (!sh_safe_read(addr, orig, n)) return 0;
    memset(nops, 0x90, n);
    return code_patch(addr, orig, nops, n, h) == B2_PATCH_OK;
}

int sh_vanilla_fixes_install_early(const sig_result *results, size_t db, const uint8_t *module_base)
{
    int atlas_ok = 0, gm_ok = 0, vk_pipe_ok = 0, upg_ok = 0, dump_ok = 0, swf_ok = 0, threat_ok = 0, font_ok = 0;
    int clean_nops = 0, clean_relays = 0, vmtr_ok = 0, restart_ok = 0, decals_null_ok = 0, md6_decode_ok = 0;
    int rp_null_ok = 0;
    char line[320];
    sig_result r;
    size_t i;

    if (g_vf_early_installed) return 1;
    if (!sh_vanilla_fixes_enabled()) return 0;

    /* 1. Hook idImageAtlas::Clear and idImageAtlas::idImageAtlas before idRenderSystemLocal::Init
     *    creates _decalsImageAtlas. Only upgrade the atlas to 16K if Clear is safely hooked first. */
    {
        void *atlas_ctor = sig_pointer(results, db, "ImageAtlasCtor");
        void *atlas_clear = sig_pointer(results, db, "ImageAtlasClear");
        void *list_resize = sig_pointer(results, db, "IdListByteResize");
        void *scratch_fn = NULL;
        void **mgr_slot = NULL;
        const float *lod_bias = NULL;
        int is_vk = (sig_resolve_one(module_base, &VF_SIG_VK_PIPELINE_READ, &r) == SIG_OK);
        if (atlas_ctor && atlas_clear && list_resize &&
            sh_vanilla_fixes_resolve_atlas_helpers((const uint8_t *)atlas_ctor, is_vk,
                                                   &scratch_fn, &mgr_slot, &lod_bias)) {
            void *clear_tramp = hook_prepare(atlas_clear, (void *)vf_atlas_clear_detour, VF_ATLAS_CLEAR_STOLEN);
            if (clear_tramp) {
                g_atlas_clear_orig = (vf_atlas_clear_fn)clear_tramp;
                if (hook_commit(clear_tramp) == B2_PATCH_OK) {
                    void *tramp;
                    g_list_byte_resize = (vf_list_byte_resize_fn)list_resize;
                    g_scratch_image = (vf_scratch_image_fn)scratch_fn;
                    g_image_mgr_slot = mgr_slot;
                    g_lod_bias_ptr = lod_bias;
                    g_atlas_is_vulkan = is_vk;
                    tramp = hook_prepare(atlas_ctor, (void *)vf_atlas_ctor_detour, VF_ATLAS_CTOR_STOLEN);
                    if (tramp) {
                        g_atlas_ctor_orig = (vf_atlas_ctor_fn)tramp;
                        if (hook_commit(tramp) == B2_PATCH_OK) {
                            atlas_ok = 1;
                        } else {
                            g_atlas_ctor_orig = NULL;
                        }
                    }
                } else {
                    g_atlas_clear_orig = NULL;
                }
            }
        }
    }

    /* 2. Vulkan-only: suppress 31 stale campaign/MP renderProg warnings from vulkan_pipelines.bin. */
    if (sig_resolve_one(module_base, &VF_SIG_VK_PIPELINE_READ, &r) == SIG_OK &&
        vf_check_vk_pipeline_site((const uint8_t *)r.addr)) {
        vk_pipe_ok = vf_nop_site((uint8_t *)r.addr + VF_VK_PIPE_CALL_OFF, 5u, &g_vf_vk_pipe_patch);
    }

    /* 3. GameModeBuildChallengeTable spurious duplicate-slot warning. */
    {
        uint8_t *gm_fn = (uint8_t *)sig_pointer(results, db, "GameModeBuildChallengeTable");
        if (gm_fn && sh_vanilla_fixes_check_gamemode_site(gm_fn))
            gm_ok = vf_nop_site(gm_fn + VF_GM_CALL_OFF, 5u, &g_vf_gm_patch);
    }

    /* 4. idDeclUpgrade::Touch / ::Release guard op == 4 instead of calling GetModifiedDecl on numeric ops. */
    {
        int t_ok = 0, r_ok = 0;
        if (sig_resolve_one(module_base, &VF_SIG_UPGRADE_TOUCH, &r) == SIG_OK &&
            vf_check_upgrade_touch_site((const uint8_t *)r.addr)) {
            uint8_t orig16[16];
            static const uint8_t fix16[16] = {
                0x31, 0xC0,                         /* XOR EAX, EAX */
                0x83, 0x7C, 0x37, 0x08, 0x04,       /* CMP dword [RDI+RSI+8], 4 */
                0x75, 0x05,                         /* JNZ +5 */
                0x48, 0x8B, 0x44, 0x37, 0x38,       /* MOV RAX, [RDI+RSI+0x38] */
                0x90, 0x90                          /* NOP; NOP */
            };
            if (sh_safe_read((uint8_t *)r.addr + VF_UPG_TOUCH_OFF, orig16, sizeof orig16) &&
                code_patch((uint8_t *)r.addr + VF_UPG_TOUCH_OFF, orig16, fix16, sizeof fix16,
                           &g_vf_upg_touch_patch) == B2_PATCH_OK) {
                t_ok = 1;
            }
        }
        if (sig_resolve_one(module_base, &VF_SIG_UPGRADE_RELEASE, &r) == SIG_OK &&
            vf_check_upgrade_release_site((const uint8_t *)r.addr)) {
            uint8_t orig16[16];
            static const uint8_t fix16[16] = {
                0x83, 0x7C, 0x07, 0x08, 0x04,       /* CMP dword [RDI+RAX+8], 4 */
                0x75, 0x07,                         /* JNZ +7 */
                0x48, 0x8B, 0x44, 0x07, 0x38,       /* MOV RAX, [RDI+RAX+0x38] */
                0xEB, 0x02,                         /* JMP +2 */
                0x31, 0xC0                          /* XOR EAX, EAX */
            };
            if (sh_safe_read((uint8_t *)r.addr + VF_UPG_REL_OFF, orig16, sizeof orig16) &&
                code_patch((uint8_t *)r.addr + VF_UPG_REL_OFF, orig16, fix16, sizeof fix16,
                           &g_vf_upg_rel_patch) == B2_PATCH_OK) {
                r_ok = 1;
            }
        }
        upg_ok = (t_ok && r_ok);
    }

    /* 5. idGameLocal::LoadMap leftover dev sys_dumpMemory call. */
    if (sig_resolve_one(module_base, &VF_SIG_LOADMAP_DUMPMEM, &r) == SIG_OK &&
        vf_check_loadmap_dumpmem_site((const uint8_t *)r.addr)) {
        dump_ok = vf_nop_site((uint8_t *)r.addr + VF_DUMPMEM_CALL_OFF, 3u, &g_vf_dumpmem_patch);
    }

    /* 6. SnapMap editor SWF preloader: skip deleted radial_menu and radial_menu_old. */
    if (sig_resolve_one(module_base, &VF_SIG_EDITOR_SWF_PRELOAD, &r) == SIG_OK &&
        vf_check_editor_swf_preload_site((const uint8_t *)r.addr)) {
        int p1 = vf_nop_site((uint8_t *)r.addr + VF_SWF_PRELOAD_RADIAL1_OFF, 5u, &g_vf_swf_pre1_patch);
        int p2 = vf_nop_site((uint8_t *)r.addr + VF_SWF_PRELOAD_RADIAL2_OFF, 5u, &g_vf_swf_pre2_patch);
        swf_ok = (p1 && p2);
    }

    /* 7. idThreatSensorVisualComponent::Initialize: return quietly when threatSensorVisualEntityDef == NULL. */
    if (sig_resolve_one(module_base, &VF_SIG_THREAT_SENSOR_INIT, &r) == SIG_OK &&
        vf_check_threat_sensor_site((const uint8_t *)r.addr)) {
        threat_ok = vf_nop_site((uint8_t *)r.addr + VF_THREAT_CALL_OFF, 5u, &g_vf_threat_patch);
    }

    /* 8. idSWFTextInstance font lookup: skip warning for legacy unmapped fonts in stock MP HUD SWFs. */
    if (sig_resolve_one(module_base, &VF_SIG_SWF_FONT_LOOKUP, &r) == SIG_OK &&
        vf_check_swf_font_site((const uint8_t *)r.addr)) {
        static const uint8_t orig1[1] = { 0x75 };
        static const uint8_t jmp1[1]  = { 0xEB };
        font_ok = (code_patch((uint8_t *)r.addr + VF_SWF_FONT_JNZ_OFF, orig1, jmp1, 1u,
                              &g_vf_swffont_patch) == B2_PATCH_OK);
    }

    /* 9. RestartRenderThread early-return dev message: replace tail-jump E9 Printf with RET. */
    if (sig_resolve_one(module_base, &VF_SIG_RESTART_RENDER, &r) == SIG_OK &&
        vf_check_restart_render_site((const uint8_t *)r.addr)) {
        uint8_t orig5[5];
        static const uint8_t ret5[5] = { 0xC3, 0x90, 0x90, 0x90, 0x90 };
        if (sh_safe_read((uint8_t *)r.addr + VF_RESTART_RENDER_JMP_OFF, orig5, 5u) && orig5[0] == 0xE9 &&
            code_patch((uint8_t *)r.addr + VF_RESTART_RENDER_JMP_OFF, orig5, ret5, 5u,
                       &g_vf_restart_render_patch) == B2_PATCH_OK) {
            restart_ok = 1;
        }
    }

    /* 10. _vmtr loader loop: stop at DLC4 (iVar3 < 5) instead of probing unshipped _vmtr_dlc5.vmtr. */
    if (sig_resolve_one(module_base, &VF_SIG_VMTR_LOAD_LOOP, &r) == SIG_OK &&
        vf_check_vmtr_loop_site((const uint8_t *)r.addr)) {
        static const uint8_t orig1[1] = { 0x06 };
        static const uint8_t fix1[1]  = { 0x05 };
        vmtr_ok = (code_patch((uint8_t *)r.addr + VF_VMTR_LOOP_IMM_OFF, orig1, fix1, 1u,
                              &g_vf_vmtr_loop_patch) == B2_PATCH_OK);
    }

    /* 10b. idSnapRenderWorld render-slot builder: include allowsDecals ([RAX+0x150] |= 2) inside the
     *      slot->renderModel != NULL guard (JZ +0x2A -> JZ +0x41 to +0x4A) so _empty/missing models never crash. */
    if (sig_resolve_one(module_base, &VF_SIG_SNAP_RENDER_SLOT_DECALS, &r) == SIG_OK &&
        vf_check_snap_render_slot_decals_site((const uint8_t *)r.addr)) {
        static const uint8_t orig1[1] = { 0x2A };
        static const uint8_t fix1[1]  = { 0x41 };
        decals_null_ok = (code_patch((uint8_t *)r.addr + VF_SNAP_DECALS_JZ_IMM_OFF, orig1, fix1, 1u,
                                     &g_vf_snap_decals_patch) == B2_PATCH_OK);
    }

    /* 10c. idMD6Anim R1 frame decoder: clamp tail-padding writes to maxJoints on partial origin-delta decodes. */
    if (sig_resolve_one(module_base, &VF_SIG_MD6_DECODE_ANIM, &r) == SIG_OK) {
        void *tramp = hook_prepare((void *)r.addr, (void *)vf_md6_decode_detour, SH_SIG_STEAL_VfMd6DecodeAnim);
        if (tramp) {
            g_vf_md6_decode_orig = (vf_md6_decode_fn)tramp;
            if (hook_commit(tramp) == B2_PATCH_OK) {
                md6_decode_ok = 1;
            } else {
                g_vf_md6_decode_orig = NULL;
            }
        }
    }

    /* 10d. Sparse / unresolved entity renderParms NULL-dereference guard (ParseValue + SetParm + entity log). */
    {
        int pv_ok = 0, sp_ok = 0, irm_ok = 0;
        if (sig_resolve_one(module_base, &VF_SIG_RENDERPARM_PARSE_VALUE, &r) == SIG_OK) {
            void *tramp = hook_prepare((void *)r.addr, (void *)vf_rp_parse_val_detour,
                                       SH_SIG_STEAL_VfRenderParmParseValue);
            if (tramp) {
                g_vf_rp_parse_val_orig = (vf_rp_parse_val_fn)tramp;
                if (hook_commit(tramp) == B2_PATCH_OK) pv_ok = 1;
                else g_vf_rp_parse_val_orig = NULL;
            }
        }
        if (sig_resolve_one(module_base, &VF_SIG_PARMBLOCK_SET_PARM, &r) == SIG_OK) {
            void *tramp = hook_prepare((void *)r.addr, (void *)vf_pb_set_parm_detour,
                                       SH_SIG_STEAL_VfParmBlockSetParm);
            if (tramp) {
                g_vf_pb_set_parm_orig = (vf_pb_set_parm_fn)tramp;
                if (hook_commit(tramp) == B2_PATCH_OK) sp_ok = 1;
                else g_vf_pb_set_parm_orig = NULL;
            }
        }
        if (pv_ok && sp_ok && sig_resolve_one(module_base, &VF_SIG_INSTANTIATE_RENDER_MODEL, &r) == SIG_OK) {
            void *tramp = hook_prepare((void *)r.addr, (void *)vf_instantiate_rm_detour,
                                       SH_SIG_STEAL_VfInstantiateRenderModel);
            if (tramp) {
                g_vf_instantiate_rm_orig = (vf_instantiate_rm_fn)tramp;
                if (hook_commit(tramp) == B2_PATCH_OK) irm_ok = 1;
                else g_vf_instantiate_rm_orig = NULL;
            }
        }
        rp_null_ok = (pv_ok && sp_ok && irm_ok);
    }

    /* 11. Pure stock dev/noise single-call NOPs (Chroma "Found DLL methods!", Bink staticResource
     *     dtor, FX client ahead, shell_map envSuit/PVS, SnapMap ambientsh/influence/demonSpawner,
     *     hands reset null, scoreboard SWF no sound world, empty traversal entity). */
    for (i = 0; i < sizeof g_vf_nop_call_sites / sizeof g_vf_nop_call_sites[0]; i++) {
        if (sig_resolve_one(module_base, &SH_SIGNATURES[g_vf_nop_call_sites[i].sig], &r) == SIG_OK &&
            vf_check_lea_call_site((const uint8_t *)r.addr, g_vf_nop_call_sites[i].lea_off) &&
            vf_nop_site((uint8_t *)r.addr + g_vf_nop_call_sites[i].lea_off + 7u, 5u,
                        &g_vf_nop_call_patches[i])) {
            clean_nops++;
        }
    }

    /* 12. Allowlist-guarded relays (dead stock cfg commands, deleted radial_menu SWFs, shell_map
     *     player_0 duplicate fists, stock unknown palette dup, stock missing bfoliage, stock *_base
     *     editor defs -- all real mod and user errors remain intact). */
    clean_relays = vf_install_relays(module_base);

    /* 13. Vulkan dynamic UBO 32 MB ring expansion, staging barrier, and clustered-lighting bounds. */
    (void)sh_vanilla_vk_install_early(module_base);

    g_vf_early_installed = 1;
    _snprintf_s(line, sizeof line, _TRUNCATE,
                "VANILLA_FIXES: early armed (atlas16k=%d, vk_pipe=%d, gm=%d, upg=%d, dumpmem=%d, swf=%d, threat=%d, font=%d, restart=%d, vmtr=%d, decals_null=%d, md6_decode=%d, rp_null=%d, clean_nops=%d/%u, relays=%d/%u)",
                atlas_ok, vk_pipe_ok, gm_ok, upg_ok, dump_ok, swf_ok, threat_ok, font_ok,
                restart_ok, vmtr_ok, decals_null_ok, md6_decode_ok, rp_null_ok, clean_nops,
                (unsigned)(sizeof g_vf_nop_call_sites / sizeof g_vf_nop_call_sites[0]),
                clean_relays, (unsigned)VF_RELAY_COUNT);
    backend_log(line);
    return 1;
}

int sh_vanilla_fixes_install(const sig_result *results, size_t db, const uint8_t *module_base,
                             sh_vf_has_renderprog_fn has_mod_renderprog)
{
    char line[192];

    if (g_vf_installed) return 1;
    if (!sh_vanilla_fixes_enabled()) {
        backend_log("VANILLA_FIXES: disabled via SNAPMAP_PLUS_NO_VANILLA_FIXES");
        return 0;
    }

    g_has_mod_renderprog = has_mod_renderprog;
    (void)sh_vanilla_fixes_install_early(results, db, module_base);
    sh_vanilla_world_install(results, db, module_base);
    sh_vanilla_widgets_install(results, db);
    sh_vanilla_files_install(results, db);
    sh_vanilla_audio_install(results, db);
    sh_vanilla_flares_install(results, db);
    sh_vanilla_hotbox_install(results, db);
    sh_vanilla_vt_install(results, db);
    sh_vanilla_suit_install(results, db);
    sh_vanilla_collision_install(results, db);
    sh_vanilla_spawn_install(results, db);
    sh_vanilla_ik_install(results, db);
    sh_vanilla_surface_install(results, db);

    /* Register lowest-priority resource and string fallback callbacks. */
    sh_overrides_set_vanilla_fallback(sh_vanilla_fixes_wants_resource,
                                      sh_vanilla_fixes_patch_resource,
                                      sh_vanilla_fixes_synth_resource);
    sh_strids_set_vanilla_fallback(sh_vanilla_fixes_emit_strings);

    g_vf_installed = 1;
    _snprintf_s(line, sizeof line, _TRUNCATE,
                "VANILLA_FIXES: fallbacks armed (text_rules=%u, strings=%u)",
                (unsigned)(sizeof g_vf_text_rules / sizeof g_vf_text_rules[0]),
                (unsigned)(sizeof g_vf_missing_strings / sizeof g_vf_missing_strings[0]));
    backend_log(line);
    return 1;
}
#endif
