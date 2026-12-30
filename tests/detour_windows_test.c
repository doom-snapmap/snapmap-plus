/* The detour windows no signature table names, audited against a supported executable, and the source census.
 *
 * Every detour on a signature is declared in that signature's "detours" (src/sdk/sigs) and audited by sig_test.c.
 * This test audits the two windows that have no signature: the post-process head nav_preview.c steals through a
 * data slot (its two accepted heads), and the recovery frame at RVA_FRAME. The census counts the detour preparation
 * calls in every source file under src/backend and src/fault_shield, so a detour added or removed fails until the
 * census agrees, and every file a signature names in "in" must prepare a detour. Run via run-tests.ps1 with
 * -Doom / -DoomAlt. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "x64_len.h"
#include "signatures.h"
#include "campaign_boss_compat.h"
#include "host_image.h"
#include "nav_preview_sites.h"   /* the two post-process heads nav_preview.c steals, one home */
#include "../src/fault_shield/engine_layout.h"
#include "detour_audit.h"

/* RVA_FRAME is an SH_RVA pair; evaluate it for the image under test rather than for this test process. */
static const uint8_t *g_image;
#undef SH_RVA
#define SH_RVA(vk, gl) sh_host_image_rva(g_image, (uint32_t)(vk), (uint32_t)(gl))

static int g_fail = 0;

#include "image_map.h"

static void report(const char *label, const char *owner, const char *name, uint32_t rva, size_t fixed,
                   const window_verdict *v)
{
    printf("%s %-6s | %-30s | %-28s | 0x%07x | %2u | %2u | %-14s | %s\n", v->ok ? "OK  " : "FAIL", label, owner, name,
           rva, (unsigned)fixed, (unsigned)v->boundary, v->notes[0] ? v->notes : "-", v->verdict);
    if (!v->ok) { printf("     %s\n", v->advice); g_fail = 1; }
}

static void check_image(const char *path)
{
    wchar_t wide[MAX_PATH];
    size_t image_size = 0;
    uint8_t *base = test_image_read(path, &image_size, NULL);
    const sh_build_identity *identity;
    const char *label;
    window_verdict v;
    uint32_t frame;
    if (!base) { printf("FAIL cannot map %s\n", path); g_fail = 1; return; }
    g_image = base;
    MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH);
    identity = sh_host_test_bind_image(base, wide);
    if (!identity) { printf("FAIL %s is not a supported executable\n", path); g_fail = 1; free(base); return; }
    label = identity->vulkan ? "vk" : "gl";
    printf("image %s: %s\n", path, identity->label);

    /* Check the actual Campaign comparison and its argument loads, which
     * lie beyond the entry windows checked by sig_test. */
    {
        static const sh_sig_id damage[] = {
            SH_SIG_CyberdemonDamage, SH_SIG_OliviasGuardDamage, SH_SIG_SpiderMastermindDamage
        };
        sig_result equal, hit, site;
        size_t length;
        for (size_t i = 0; i < _countof(boss_sites); ++i) {
            const boss_site *x = &boss_sites[i];
            if (sh_sig_resolve_id(base, x->id, &hit) != SIG_OK ||
                !boss_getter_window(x, &hit, &site, &length)) {
                printf("FAIL %s | %s +%x target getter\n", label, sh_sig_name(x->id), x->offset);
                g_fail = 1;
            } else printf("OK   %s | %s target getter at 0x%x\n", label, hit.name, site.rva);
        }
        for (size_t i = 0; i < _countof(boss_refs); ++i) {
            const boss_reference *x = &boss_refs[i];
            if (sh_sig_resolve_id(base, x->id, &hit) != SIG_OK ||
                sh_sig_resolve_id(base, SH_SIG_AiEntityPtrGet, &equal) != SIG_OK ||
                !boss_reference_site(x, &hit, &equal, &site)) {
                printf("FAIL %s | %s opponent handle\n", label, sh_sig_name(x->id));
                g_fail = 1;
            }
        }
        if (sh_sig_resolve_id(base, SH_SIG_BossSocial, &hit) != SIG_OK ||
            !boss_direct_site(&hit, 0, &site, &equal) ||
            sh_sig_resolve_id(base, SH_SIG_CyberMissileThink, &hit) != SIG_OK ||
            sh_sig_resolve_id(base, SH_SIG_CyberMissileAim, &equal) != SIG_OK ||
            !boss_direct_site(&hit, 1, &site, &equal)) {
            printf("FAIL %s | Campaign relation or missile call\n", label);
            g_fail = 1;
        }
        if (sh_sig_resolve_id(base, SH_SIG_AiSpawn, &hit) != SIG_OK ||
            sh_sig_resolve_id(base, SH_SIG_CampaignBossSpawnFactor, &equal) != SIG_OK ||
            !sh_campaign_boss_call_site(SH_SIG_AiSpawn, &hit, &equal, &site)) {
            printf("FAIL %s | AiSpawn health factor\n", label);
            g_fail = 1;
        } else printf("OK   %s | AiSpawn health factor at 0x%x\n", label, site.rva);
        for (size_t i = 0; i < _countof(damage); ++i) {
            if (sh_sig_resolve_id(base, SH_SIG_DamageNameEqual, &equal) != SIG_OK ||
                sh_sig_resolve_id(base, damage[i], &hit) != SIG_OK ||
                !sh_campaign_boss_call_site(damage[i], &hit, &equal, &site)) {
                printf("FAIL %s | %s arc comparison\n", label, sh_sig_name(damage[i]));
                g_fail = 1;
            } else printf("OK   %s | %s arc comparison at 0x%x\n", label, hit.name, site.rva);
        }
    }

    /* Generated script detours live in the module site table. Check the
     * entry windows (src/sdk/hooks/ai.json) against both mapped images. */
    {
        static const struct { sh_sig_id sig; size_t stolen; } sites[] = {
            { SH_SIG_AiEnemy, 14 }, { SH_SIG_AiAlert, 16 },
            { SH_SIG_AiStimulus, 14 }, { SH_SIG_AiTransition, 18 }
        };
        for (size_t i = 0; i < sizeof sites / sizeof sites[0]; ++i) {
            sig_result r;
            if (sh_sig_resolve_id(base, sites[i].sig, &r) != SIG_OK || (size_t)r.rva + 48 > image_size) {
                printf("FAIL %s | script AI | %s could not be resolved\n", label, sh_sig_name(sites[i].sig));
                g_fail = 1;
                continue;
            }
            audit_window(base + r.rva, sites[i].stolen, SH_SIG_REPLAYS, 0, &v);
            report(label, "script AI", r.name, r.rva, sites[i].stolen, &v);
        }
    }

    /* nav_preview.c: mov rdx,[rip+disp] names a data slot whose function pointer is set at run time, so the audit
     * is of the two heads nav_preview accepts. */
    audit_window(SH_NAV_POST_VK_HEAD, sizeof SH_NAV_POST_VK_HEAD, SH_SIG_REPLAYS, 0, &v);
    report(label, "nav_preview.c", "NavPostProcess (VK head)", 0, sizeof SH_NAV_POST_VK_HEAD, &v);
    audit_window(SH_NAV_POST_GL_HEAD, sizeof SH_NAV_POST_GL_HEAD, SH_SIG_REPLAYS, 0, &v);
    report(label, "nav_preview.c", "NavPostProcess (GL head)", 0, sizeof SH_NAV_POST_GL_HEAD, &v);

    /* fault_shield/recovery.c: the frame at RVA_FRAME, 15 bytes replayed. */
    frame = RVA_FRAME;
    if (!frame || (size_t)frame + 48 > image_size) {
        printf("FAIL %-6s | fault_shield/recovery.c | Frame (RVA_FRAME) is outside the image\n", label);
        g_fail = 1;
    } else {
        audit_window(base + frame, 15, SH_SIG_REPLAYS, 0, &v);
        report(label, "fault_shield/recovery.c", "Frame (RVA_FRAME)", frame, 15, &v);
    }
    free(base);
}

/* Source census: every file that prepares a detour and its call count, so a detour added or removed fails until
 * this table agrees (declare the detour on its signature in src/sdk/sigs as well). */
static const char *const dirs[] = { "backend", "fault_shield", "backend\\script\\api\\weapon", "backend\\script\\api\\ui" };
static const struct { const char *file; int calls; } CENSUS[] = {
    { "backend\\module_picker.c", 1 }, { "backend\\module_height.c", 1 }, { "backend\\module_observe.c", 1 },
    { "backend\\script\\api\\ui\\script_api_ui_hud.c", 3 },
    { "backend\\script\\api\\ui\\script_api_ui_movie.c", 1 },
    { "backend\\script\\api\\ui\\script_hud_events.c", 4 },
    { "backend\\ai_gore.c", 4 }, { "backend\\script\\api\\weapon\\script_weapon_hooks.c", 21 },
    { "backend\\algo.c", 1 }, { "backend\\apply_engine.c", 1 }, { "backend\\commands.c", 5 },
    { "backend\\actor_cleanup.c", 3 },
    { "backend\\editor_frame.c", 2 }, { "backend\\engine_dialog.c", 1 },
    { "backend\\grid_room_editor.c", 5 }, { "backend\\grid_room_native.c", 4 },
    { "backend\\grid_room_snap.c", 4 }, { "backend\\hook.c", 6 },
    { "backend\\nav_menu.c", 4 }, { "backend\\saved_views.c", 1 }, { "backend\\cursor_pick.c", 1 },
    { "backend\\nav_play.c", 2 }, { "backend\\nav_preview.c", 2 },
    { "backend\\patch.c", 2 }, { "backend\\rawmap.c", 3 },
    { "backend\\smoke.c", 1 }, { "backend\\strids.c", 1 }, { "backend\\swf_textedit.c", 1 },
    { "backend\\timeline_tile.c", 5 }, { "backend\\modserve_engine.c", 5 },
    { "backend\\modpublished.c", 9 }, { "backend\\modlobby.c", 6 }, { "backend\\modpublish.c", 1 },
    { "backend\\companion_engine.c", 1 }, { "backend\\modhud_scene.c", 1 }, { "backend\\modscene_place.c", 1 },
    { "backend\\modtypeinfo.c", 2 }, { "backend\\modvt.c", 5 }, { "backend\\modvt_resident.c", 1 },
    { "backend\\modvideo.c", 1 },
    { "backend\\vanilla_fixes.c", 6 },
    { "backend\\vanilla_vk.c", 4 },
    { "backend\\vanilla_files.c", 5 },
    { "backend\\vanilla_widgets.c", 4 },
    { "backend\\vanilla_world.c", 7 },
    { "backend\\vanilla_audio.c", 1 },
    { "backend\\vanilla_flares.c", 2 },
    { "backend\\vanilla_hotbox.c", 2 },
    { "backend\\vanilla_vt.c", 1 },
    { "backend\\vanilla_suit.c", 1 },
    { "backend\\vanilla_collision.c", 1 },
    { "backend\\vanilla_spawn.c", 1 },
    { "backend\\vanilla_ik.c", 3 },
    { "backend\\vanilla_surface.c", 2 },
    { "backend\\wiring_cleandirect.c", 2 }, { "fault_shield\\mapload_guards.c", 2 },
    { "fault_shield\\static_model_guard.c", 2 },
    { "fault_shield\\recovery.c", 1 }, { "backend\\settings_tab.c", 3 }, { "backend\\entity_properties.c", 4 },
    { "fault_shield\\load_screen_stop.c", 1 }, { "fault_shield\\saved_map_guard.c", 1 },
    { "backend\\parmslots.c", 1 }, { "backend\\clip_events.c", 1 },
    { "backend\\attach_tags.c", 1 }, { "backend\\sync_clock.c", 1 }, { "backend\\phase_sync.c", 1 },
    { "backend\\pose_driver.c", 3 }, { "backend\\level_templates.c", 2 }, { "backend\\kill_score.c", 2 },
    { "backend\\player_skin.c", 5 },
    { "backend\\weapon_family.c", 3 }, { "backend\\encounter_spawn.c", 2 },
    { "backend\\campaign_boss_compat.c", 1 }, /* one preparation per entry in the component tables */
    { "backend\\coop_model_sync.c", 2 },
    { "backend\\particlemotion.c", 2 }, { "backend\\ribbonmotion.c", 2 }, { "backend\\cachewrites.c", 1 },
    { "backend\\entity_relink.c", 1 },   /* one preparation, called for the purge and for the activation */
};

static int count_calls(const char *text)
{
    static const char *const tokens[] = { "hook_prepare(", "hook_prepare_rip_lea(", "hook_prepare_rip_load(",
                                          "hook_prepare_relative_call(", "hook_prepare_relative_jcc(", "hook_prepare_rip_cmp32(",
                                          "sh_prepare_detour_sig(" };
    int n = 0;
    for (size_t t = 0; t < sizeof tokens / sizeof tokens[0]; t++)
        for (const char *p = strstr(text, tokens[t]); p; p = strstr(p + 1, tokens[t])) n++;
    return n;
}

static char *read_text(const char *path)
{
    FILE *f = fopen(path, "rb");
    long n;
    char *buf;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    buf = (char *)malloc((size_t)n + 1);
    if (buf && fread(buf, 1, (size_t)n, f) == (size_t)n) buf[n] = '\0';
    else { free(buf); buf = NULL; }
    fclose(f);
    return buf;
}

/* The census entry for a signature's "in" (relative to src/, forward slashes), or -1 when the census does not scan
 * its directory. */
static int census_calls_for(const char *in)
{
    char rel[MAX_PATH];
    size_t i;
    int scanned = 0;
    for (i = 0; in[i] && i + 1 < sizeof rel; i++) rel[i] = in[i] == '/' ? '\\' : in[i];
    rel[i] = '\0';
    for (i = 0; i < sizeof dirs / sizeof dirs[0]; i++) {
        size_t n = strlen(dirs[i]);
        if (!_strnicmp(rel, dirs[i], n) && rel[n] == '\\' && !strchr(rel + n + 1, '\\')) scanned = 1;
    }
    if (!scanned) return -1;
    for (i = 0; i < sizeof CENSUS / sizeof CENSUS[0]; i++)
        if (!_stricmp(CENSUS[i].file, rel)) return CENSUS[i].calls;
    return 0;
}

static void census(const char *repo)
{
    int files = 0;
    for (size_t d = 0; d < sizeof dirs / sizeof dirs[0]; d++) {
        char pattern[MAX_PATH];
        WIN32_FIND_DATAA fd;
        HANDLE h;
        _snprintf_s(pattern, sizeof pattern, _TRUNCATE, "%s\\src\\%s\\*.c", repo, dirs[d]);
        h = FindFirstFileA(pattern, &fd);
        if (h == INVALID_HANDLE_VALUE) { printf("FAIL census: no sources under %s\n", pattern); g_fail = 1; continue; }
        do {
            char path[MAX_PATH], rel[MAX_PATH];
            char *text;
            int calls, expected = 0;
            _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\src\\%s\\%s", repo, dirs[d], fd.cFileName);
            _snprintf_s(rel, sizeof rel, _TRUNCATE, "%s\\%s", dirs[d], fd.cFileName);
            text = read_text(path);
            if (!text) { printf("FAIL census: cannot read %s\n", path); g_fail = 1; continue; }
            calls = count_calls(text);
            free(text);
            for (size_t i = 0; i < sizeof CENSUS / sizeof CENSUS[0]; i++)
                if (!_stricmp(CENSUS[i].file, rel)) expected = CENSUS[i].calls;
            if (calls != expected) {
                printf("FAIL census: %s has %d detour preparation call(s), the census expects %d -- declare the "
                       "detour on its signature (\"detours\" in src/sdk/sigs) and update CENSUS\n", rel, calls,
                       expected);
                g_fail = 1;
            }
            if (calls) files++;
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    printf("census: %d source files prepare detours\n", files);
    if (files != (int)(sizeof CENSUS / sizeof CENSUS[0])) {
        printf("FAIL census: expected %u files\n", (unsigned)(sizeof CENSUS / sizeof CENSUS[0]));
        g_fail = 1;
    }
    /* Every file a signature's detour names prepares one. */
    for (size_t k = 0; k < SH_SIGNATURE_DETOUR_COUNT; k++) {
        const sh_sig_detour *det = &SH_SIGNATURE_DETOURS[k];
        if (census_calls_for(det->in) == 0) {
            printf("FAIL census: %s \"%s\" names %s as the file that installs its detour, but that file prepares "
                   "none\n", sh_sig_file(det->sig), sh_sig_name(det->sig), det->in);
            g_fail = 1;
        }
    }
}

int main(int argc, char **argv)
{
    int images = 0;
    printf("     build  | file                           | site                         | rva       | fixed | boundary | relative       | verdict\n");
    for (int i = 1; i < argc; i++) {
        DWORD attr = GetFileAttributesA(argv[i]);
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) census(argv[i]);
        else { check_image(argv[i]); images++; }
    }
    if (!images) printf("detour_windows_test: no images given (the window audit needs -Doom/-DoomAlt)\n");
    printf(g_fail ? "detour_windows_test: FAIL\n" : "detour_windows_test: PASS\n");
    return g_fail;
}
