/* budget_virtualize.c -- see budget_virtualize.h. */
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "budget_virtualize.h"

/* Exact retail 13954591 constructor constants (VK 0x14117afd0 / GL 0x14117a040). */
static const int k_profile_vanilla[SH_BUDGET_VIRTUALIZE_FIELDS] = {
    768,      /* [0]  editorModels */
    14284,    /* [1]  entities */
    10384,    /* [2]  renderModels */
    2038,     /* [3]  lights */
    672,      /* [4]  network (768 - 96) */
    1000,     /* [5]  thinks */
    8192,     /* [6]  worldAreas */
    8192,     /* [7]  decals */
    0,        /* [8]  renderKB */
    0,        /* [9]  collisionKB */
    500000,   /* [10] generalKB */
    64        /* [11] numAI */
};

/* Snapmap+ PC Expanded profile (R-010 Section 2.4.A): raises soft policy caps while retaining
 * generous runtime spawn margins below hard Error6 engine pools (16,382 / 16,384 / 4,096). */
static const int k_profile_expanded[SH_BUDGET_VIRTUALIZE_FIELDS] = {
    768,      /* [0]  editorModels */
    14800,    /* [1]  entities (< 16,382 hard Error6, 1,582 runtime spawn margin) */
    13800,    /* [2]  renderModels (< 16,384 hard Error6, 2,584 runtime spawn margin) */
    3200,     /* [3]  lights (< 4,096 hard Error6, 896 dynamic light margin) */
    2048,     /* [4]  network */
    1000,     /* [5]  thinks */
    8192,     /* [6]  worldAreas (subdivision scaled by world_area_cell.c) */
    16384,    /* [7]  decals (matches 16384x16384 _decalsImageAtlas in vanilla_fixes.c) */
    0,        /* [8]  renderKB */
    0,        /* [9]  collisionKB */
    2500000,  /* [10] generalKB (~2.44 GiB PC budget) */
    256       /* [11] numAI (placed encounter tiles; active wave paced by idAIConductor_Coop) */
};

static volatile LONG g_mode = SH_BUDGET_MODE_AUTO;
static volatile LONG g_active_profile = SH_BUDGET_PROFILE_VANILLA;
static volatile LONG g_last_context = -1;

void sh_budget_virtualize_profile_limits(int profile, int out_limits[SH_BUDGET_VIRTUALIZE_FIELDS])
{
    const int *src = (profile == SH_BUDGET_PROFILE_EXPANDED) ? k_profile_expanded : k_profile_vanilla;
    if (!out_limits) return;
    memcpy(out_limits, src, sizeof(int) * SH_BUDGET_VIRTUALIZE_FIELDS);
}

const char *sh_budget_virtualize_profile_name(int profile)
{
    return (profile == SH_BUDGET_PROFILE_EXPANDED) ? "Snapmap+ PC Expanded" : "Vanilla 100%";
}

int sh_budget_virtualize_limits_safe(const int limits[SH_BUDGET_VIRTUALIZE_FIELDS])
{
    long long total_kb;
    if (!limits) return 0;
    if (limits[SH_BV_EDITOR_MODELS] <= 0) return 0;
    if (limits[SH_BV_ENTITIES] <= 0 || limits[SH_BV_ENTITIES] >= SH_BV_HARD_MAX_ENTITIES) return 0;
    if (limits[SH_BV_RENDER_MODELS] <= 0 || limits[SH_BV_RENDER_MODELS] >= SH_BV_HARD_MAX_RENDER_MODELS) return 0;
    if (limits[SH_BV_LIGHTS] <= 0 || limits[SH_BV_LIGHTS] >= SH_BV_HARD_MAX_LIGHTS) return 0;
    if (limits[SH_BV_NETWORK] <= 0) return 0;
    if (limits[SH_BV_THINKS] <= 0) return 0;
    if (limits[SH_BV_WORLD_AREAS] <= 0 || limits[SH_BV_WORLD_AREAS] > SH_BV_HARD_MAX_WORLD_AREAS) return 0;
    if (limits[SH_BV_DECALS] <= 0) return 0;
    if (limits[SH_BV_RENDER_KB] < 0 || limits[SH_BV_COLLISION_KB] < 0 || limits[SH_BV_GENERAL_KB] <= 0) return 0;
    total_kb = (long long)limits[SH_BV_RENDER_KB] +
               (long long)limits[SH_BV_COLLISION_KB] +
               (long long)limits[SH_BV_GENERAL_KB];
    if (total_kb <= 0) return 0;
    if (limits[SH_BV_NUM_AI] <= 0) return 0;
    return 1;
}

int sh_budget_virtualize_compute_reached(const int limits[SH_BUDGET_VIRTUALIZE_FIELDS],
                                         const int usage[SH_BUDGET_VIRTUALIZE_FIELDS],
                                         int use_sp_limits)
{
    long long used_kb, cap_kb;
    if (!limits || !usage) return 0;
    if (limits[SH_BV_ENTITIES] > 0 && usage[SH_BV_ENTITIES] >= limits[SH_BV_ENTITIES]) return 1;
    if (limits[SH_BV_RENDER_MODELS] > 0 && usage[SH_BV_RENDER_MODELS] >= limits[SH_BV_RENDER_MODELS]) return 1;
    if (limits[SH_BV_LIGHTS] > 0 && usage[SH_BV_LIGHTS] >= limits[SH_BV_LIGHTS]) return 1;
    if (!use_sp_limits && limits[SH_BV_NETWORK] > 0 && usage[SH_BV_NETWORK] >= limits[SH_BV_NETWORK]) return 1;
    if (limits[SH_BV_WORLD_AREAS] > 0 && usage[SH_BV_WORLD_AREAS] >= limits[SH_BV_WORLD_AREAS]) return 1;
    if (limits[SH_BV_DECALS] > 0 && usage[SH_BV_DECALS] >= limits[SH_BV_DECALS]) return 1;
    used_kb = (long long)usage[SH_BV_RENDER_KB] +
              (long long)usage[SH_BV_COLLISION_KB] +
              (long long)usage[SH_BV_GENERAL_KB];
    cap_kb = (long long)limits[SH_BV_RENDER_KB] +
             (long long)limits[SH_BV_COLLISION_KB] +
             (long long)limits[SH_BV_GENERAL_KB];
    if (cap_kb > 0 && used_kb >= cap_kb) return 1;
    /* Retail 13954591 trips DEMONS on strict > 1.0 (65th placed AI in vanilla, 257th in expanded). */
    if (limits[SH_BV_NUM_AI] > 0 && usage[SH_BV_NUM_AI] > limits[SH_BV_NUM_AI]) return 1;
    return 0;
}

void sh_budget_profile_set(int mode)
{
    if (mode != SH_BUDGET_MODE_VANILLA && mode != SH_BUDGET_MODE_EXPANDED)
        mode = SH_BUDGET_MODE_AUTO;
    InterlockedExchange(&g_mode, (LONG)mode);
}

int sh_budget_profile_get(void)
{
    return (int)InterlockedCompareExchange(&g_mode, 0, 0);
}

const char *sh_budget_profile_mode_name(int mode)
{
    if (mode == SH_BUDGET_MODE_VANILLA) return "vanilla";
    if (mode == SH_BUDGET_MODE_EXPANDED) return "expanded";
    return "auto";
}

int sh_budget_profile_parse(const char *arg, int *out_mode)
{
    if (!arg || !arg[0] || !out_mode) return 0;
    if (!_stricmp(arg, "auto") || !_stricmp(arg, "default")) {
        *out_mode = SH_BUDGET_MODE_AUTO;
        return 1;
    }
    if (!_stricmp(arg, "vanilla") || !_stricmp(arg, "lock") || !strcmp(arg, "0")) {
        *out_mode = SH_BUDGET_MODE_VANILLA;
        return 1;
    }
    if (!_stricmp(arg, "expanded") || !_stricmp(arg, "pc") || !strcmp(arg, "1")) {
        *out_mode = SH_BUDGET_MODE_EXPANDED;
        return 1;
    }
    return 0;
}

int sh_budget_virtualize_resolve(int mode, int map_uses_mods)
{
    if (mode == SH_BUDGET_MODE_VANILLA) return SH_BUDGET_PROFILE_VANILLA;
    if (mode == SH_BUDGET_MODE_EXPANDED) return SH_BUDGET_PROFILE_EXPANDED;
    return map_uses_mods ? SH_BUDGET_PROFILE_EXPANDED : SH_BUDGET_PROFILE_VANILLA;
}

int sh_budget_virtualize_active_profile(void)
{
    return (int)InterlockedCompareExchange(&g_active_profile, 0, 0);
}

void sh_budget_virtualize_on_map_change(int map_context)
{
    LONG prev = InterlockedExchange(&g_last_context, (LONG)map_context);
    if (prev != (LONG)map_context) {
        /* Map-scoped activation: an explicit EXPANDED opt-in applies only to the map that asked for it,
         * so opening a vanilla map immediately restores Profile 0 retail constants. */
        InterlockedCompareExchange(&g_mode, SH_BUDGET_MODE_AUTO, SH_BUDGET_MODE_EXPANDED);
    }
}

void sh_budget_virtualize_reset(void)
{
    InterlockedExchange(&g_mode, SH_BUDGET_MODE_AUTO);
    InterlockedExchange(&g_active_profile, SH_BUDGET_PROFILE_VANILLA);
    InterlockedExchange(&g_last_context, -1);
}

static int bv_rw_editor(unsigned char *ed, const int target[SH_BUDGET_VIRTUALIZE_FIELDS], int *out_changed)
{
    int cur[SH_BUDGET_VIRTUALIZE_FIELDS];
    int usage[SH_BUDGET_VIRTUALIZE_FIELDS];
    int changed = 0;
    __try {
        memcpy(cur, ed + SH_BUDGET_EDITOR_LIMITS_OFF, sizeof cur);
        if (memcmp(cur, target, sizeof cur) != 0) {
            memcpy(ed + SH_BUDGET_EDITOR_LIMITS_OFF, target, sizeof cur);
            memcpy(usage, ed + SH_BUDGET_EDITOR_USAGE_OFF, sizeof usage);
            ed[SH_BUDGET_EDITOR_REACHED_OFF] =
                (unsigned char)sh_budget_virtualize_compute_reached(target, usage, 0);
            changed = 1;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    if (out_changed) *out_changed = changed;
    return 1;
}

int sh_budget_virtualize_apply(void *editor, int map_uses_mods)
{
    int mode, profile, changed = 0;
    int target[SH_BUDGET_VIRTUALIZE_FIELDS];
    if (!editor) return -1;
    mode = sh_budget_profile_get();
    profile = sh_budget_virtualize_resolve(mode, map_uses_mods != 0);
    sh_budget_virtualize_profile_limits(profile, target);
    if (!sh_budget_virtualize_limits_safe(target)) return -1;
    if (!bv_rw_editor((unsigned char *)editor, target, &changed)) return -1;
    InterlockedExchange(&g_active_profile, (LONG)profile);
    return profile;
}

static void bv_say(sh_budget_line_fn line, void *ctx, const char *fmt, ...)
{
    char buf[320];
    va_list ap;
    if (!line) return;
    va_start(ap, fmt);
    _vsnprintf_s(buf, sizeof buf, _TRUNCATE, fmt, ap);
    va_end(ap);
    line(ctx, buf);
}

void sh_budget_profile_console(int argc, const char *const *argv, sh_budget_line_fn line, void *context)
{
    int mode;
    if (argc > 0 && argv && argv[0] && argv[0][0] && _stricmp(argv[0], "status") != 0) {
        if (!sh_budget_profile_parse(argv[0], &mode)) {
            bv_say(line, context,
                   "Use sh_budget_profile [auto|vanilla|expanded] (0 = Vanilla 100%% lock, 1 = Snapmap+ PC Expanded).");
            return;
        }
        sh_budget_profile_set(mode);
    }
    mode = sh_budget_profile_get();
    bv_say(line, context, "Budget profile mode: %s (active editor profile: %s).",
           sh_budget_profile_mode_name(mode),
           sh_budget_virtualize_profile_name(sh_budget_virtualize_active_profile()));
}

#ifndef SH_BUDGET_VIRTUALIZE_PURE
#include "backend_log.h"
#include "modserve.h"

static int g_last_logged_profile = -1;

void sh_budget_virtualize_editor_tick(void *editor, int map_context)
{
    int map_uses_mods, applied;
    if (!editor) return;
    sh_budget_virtualize_on_map_change(map_context);
    /* A vanilla map has zero declared mod builds in scope; placing any Rule-46 mod content
     * updates modserve's scope hashes live, and deleting the last modded asset drops it back to 0. */
    map_uses_mods = (map_context != 0) && (sh_modserve_scope_hashes(NULL, 0) > 0);
    applied = sh_budget_virtualize_apply(editor, map_uses_mods);
    if (applied >= 0 && applied != g_last_logged_profile) {
        char msg[160];
        g_last_logged_profile = applied;
        _snprintf_s(msg, sizeof msg, _TRUNCATE, "BUDGET: editor limits profile -> %s (mode=%s, modded=%d)",
                    sh_budget_virtualize_profile_name(applied),
                    sh_budget_profile_mode_name(sh_budget_profile_get()),
                    map_uses_mods);
        backend_log(msg);
    }
}
#endif /* SH_BUDGET_VIRTUALIZE_PURE */
