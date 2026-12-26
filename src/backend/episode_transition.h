/* episode_transition.h -- multi-map episode chapter handoff and pending spawn-anchor resolution.
 *
 * Bridges Lua require("campaign") (campaign.transition / campaign.pending_spawn) to local .rawmap
 * project chapters and Workshop Episode Packs while flushing dirty script_store files before handoff. */
#ifndef SH_EPISODE_TRANSITION_H
#define SH_EPISODE_TRANSITION_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SH_EPISODE_SALT_MAX     32
#define SH_EPISODE_ID_MAX       96
#define SH_EPISODE_CHAPTER_MAX  96
#define SH_EPISODE_SPAWN_MAX    96
#define SH_EPISODE_MAP_MAX      260

#define SH_EPISODE_SLOT_MIN     1
#define SH_EPISODE_SLOT_MAX     3

typedef struct sh_episode_handoff {
    int  active;          /* 1 while a chapter transition launch is staged and unconsumed */
    int  spawn_pending;   /* 1 until the destination chapter resolves campaign.pending_spawn() */
    int  save_slot;       /* 1..3 */
    int  checkpoint;      /* 1 when auto-checkpoint was requested at transition */
    char salt[SH_EPISODE_SALT_MAX];
    char episode_id[SH_EPISODE_ID_MAX];
    char target_chapter_id[SH_EPISODE_CHAPTER_MAX];
    char spawn_tag[SH_EPISODE_SPAWN_MAX];
    char map_target[SH_EPISODE_MAP_MAX];
} sh_episode_handoff;

/* Optional store-flush hook (bound to sh_script_store_flush in runtime builds; overridable in tests). */
typedef int (*sh_episode_flush_fn)(unsigned wait_ms);
void sh_episode_transition_set_flush(sh_episode_flush_fn fn);
unsigned sh_episode_transition_flush_count(void);

/* Optional local Episode workspace folder for offline local .rawmap chapter chaining. */
int  sh_episode_transition_set_workspace(const char *workspace_dir_utf8);

/* Validate inputs, flush dirty script stores, and stage a chapter transition handoff.
 * Returns 1 on success, 0 with plain-English reason in err_out on invalid arguments. */
int  sh_episode_transition_stage(const char *salt, const char *episode_id, const char *target_chapter_id,
                                 const char *spawn_tag, int save_slot, const char *map_target,
                                 int checkpoint, char *err_out, size_t err_cap);

/* Inspect the current staged handoff (matching `salt` when non-empty, or any mod when NULL/empty). */
int  sh_episode_transition_peek(const char *salt, sh_episode_handoff *out);

/* Consume the launch trigger (`active` -> 0) while leaving `spawn_pending` intact for the next map's load. */
int  sh_episode_transition_consume_launch(sh_episode_handoff *out);

/* Resolve the pending spawn anchor on the destination chapter load. When `consume` != 0, clears
 * `spawn_pending` so later reloads do not replay an earlier chapter transition's spawn tag. */
int  sh_episode_transition_pending_spawn(const char *salt, sh_episode_handoff *out, int consume);

/* Clear all staged transition state (tests, session teardown). */
void sh_episode_transition_reset(void);

/* Register the internal "episode-bridge" module opener with script_runtime (idempotent). */
void sh_episode_transition_register(void);

#ifndef SH_EPISODE_TRANSITION_PURE
/* Service a staged local .rawmap chapter reload once the editor frame is ready. */
void sh_episode_transition_editor_tick(void *editor);
#endif

#ifdef __cplusplus
}
#endif

#endif /* SH_EPISODE_TRANSITION_H */
