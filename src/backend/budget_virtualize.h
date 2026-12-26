/* budget_virtualize.h -- profiled SnapMap 5-meter budget virtualization on idSnapMapEditor + 0x23670.
 *
 * Profile 0 ("Vanilla 100%") preserves exact retail constructor constants so unmodded maps stay 100%
 * vanilla-compatible. Profile 1 ("Snapmap+ PC Expanded") raises soft console-era policy ceilings on maps
 * that use Snapmap+ Rule-46 mod content (or opt in for the active map via sh_budget_profile) while keeping
 * strict runtime margins below hard Error6 engine pools (16,382 entities, 16,384 renderModels, 4,096 lights). */
#ifndef SH_BUDGET_VIRTUALIZE_H
#define SH_BUDGET_VIRTUALIZE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SH_BUDGET_VIRTUALIZE_FIELDS      12
#define SH_BUDGET_EDITOR_LIMITS_OFF      0x23670u
#define SH_BUDGET_EDITOR_USAGE_OFF       0x236A0u
#define SH_BUDGET_EDITOR_REACHED_OFF     0x236D0u

/* Indices inside snapLimitAdjustments_t (12 x int32 = 48 bytes). */
#define SH_BV_EDITOR_MODELS  0
#define SH_BV_ENTITIES       1
#define SH_BV_RENDER_MODELS  2
#define SH_BV_LIGHTS         3
#define SH_BV_NETWORK        4
#define SH_BV_THINKS         5
#define SH_BV_WORLD_AREAS    6
#define SH_BV_DECALS         7
#define SH_BV_RENDER_KB      8
#define SH_BV_COLLISION_KB   9
#define SH_BV_GENERAL_KB     10
#define SH_BV_NUM_AI         11

/* Hard retail 13954591 Error6 engine pool ceilings (VK and GL). */
#define SH_BV_HARD_MAX_ENTITIES       16382
#define SH_BV_HARD_MAX_RENDER_MODELS  16384
#define SH_BV_HARD_MAX_LIGHTS         4096
#define SH_BV_HARD_MAX_WORLD_AREAS    8192

/* Effective budget profiles written into idSnapMapEditor + 0x23670. */
#define SH_BUDGET_PROFILE_VANILLA   0
#define SH_BUDGET_PROFILE_EXPANDED  1

/* Policy selection mode controlled by sh_budget_profile. */
#define SH_BUDGET_MODE_AUTO      0  /* Expanded iff open map uses Rule-46 mod content, else Vanilla 100% */
#define SH_BUDGET_MODE_VANILLA   1  /* Force Vanilla 100% lock even on modded maps */
#define SH_BUDGET_MODE_EXPANDED  2  /* Map-scoped opt-in to Expanded PC limits; resets on map switch */

/* Copy the 12-int32 limits array for SH_BUDGET_PROFILE_VANILLA or SH_BUDGET_PROFILE_EXPANDED. */
void        sh_budget_virtualize_profile_limits(int profile, int out_limits[SH_BUDGET_VIRTUALIZE_FIELDS]);
const char *sh_budget_virtualize_profile_name(int profile);

/* 1 when every counter stays strictly below hard Error6 engine pools and positive where required. */
int  sh_budget_virtualize_limits_safe(const int limits[SH_BUDGET_VIRTUALIZE_FIELDS]);

/* Exact retail 13954591 reached-byte evaluation across all 12 counters (numAI trips on strict >). */
int  sh_budget_virtualize_compute_reached(const int limits[SH_BUDGET_VIRTUALIZE_FIELDS],
                                          const int usage[SH_BUDGET_VIRTUALIZE_FIELDS],
                                          int use_sp_limits);

/* Policy mode configuration (sh_budget_profile). */
void        sh_budget_profile_set(int mode);
int         sh_budget_profile_get(void);
const char *sh_budget_profile_mode_name(int mode);
int         sh_budget_profile_parse(const char *arg, int *out_mode);

/* Resolve which profile applies for (mode, map_uses_mods). */
int  sh_budget_virtualize_resolve(int mode, int map_uses_mods);

/* Last profile applied to an editor buffer (SH_BUDGET_PROFILE_*). */
int  sh_budget_virtualize_active_profile(void);

/* Notify that the open editor map context changed; clears map-scoped EXPANDED opt-in back to AUTO. */
void sh_budget_virtualize_on_map_change(int map_context);
void sh_budget_virtualize_reset(void);

/* Apply the resolved profile's 12-int32 limits to editor + 0x23670 (and refresh reached at +0x236d0 when
 * limits changed). Immediately restores Profile 0 retail constants whenever a vanilla map is open under
 * AUTO mode. Returns the applied profile (SH_BUDGET_PROFILE_*), or -1 if editor is NULL/unwritable. */
int  sh_budget_virtualize_apply(void *editor, int map_uses_mods);

/* Console helper for 'sh_scripts budget [auto|vanilla|expanded]' / sh_budget_profile. */
typedef void (*sh_budget_line_fn)(void *context, const char *line);
void sh_budget_profile_console(int argc, const char *const *argv, sh_budget_line_fn line, void *context);

#ifndef SH_BUDGET_VIRTUALIZE_PURE
/* Per-frame sync called from editor_frame.c before sh_budget_table_tick(editor). Zero detours needed. */
void sh_budget_virtualize_editor_tick(void *editor, int map_context);
#endif

#ifdef __cplusplus
}
#endif

#endif /* SH_BUDGET_VIRTUALIZE_H */
