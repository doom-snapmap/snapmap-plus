/* pose_driver.c -- native MD6 pose-driver injection and projected-role phase
 * synchronization (pose_driver.h). Committed lazily at the first Play that
 * serves a mod so vanilla Play carries no extra detour. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "pose_driver.h"
#include "modserve.h"
#include "backend_log.h"
#include "hook.h"
#include "patch.h"
#include "../common/text.h"

#define PD_MAX_JOINTS      256
#define PD_MAX_SYNC_LEAVES 32
#define PD_MAX_TREE_DEPTH  32

typedef void (*evaluate_job_fn)(void *job, void *local_pose);
typedef void (*finalize_pose_fn)(
    void *skeleton, void *scratch, uint32_t scratch_size,
    const void *mods, uint32_t mod_count, uint16_t stage_flag,
    float *origin_delta, uint8_t use_origin,
    float *quat, float *scale, float *trans, void *out_final_pose);
typedef void (*apply_joint_mods_fn)(
    void *skeleton, const sh_pose_driver *mods, uint32_t count,
    float *quat, float *scale, float *trans);
typedef int (*compile_anim_graph_fn)(
    void *p1, void *model, int prev_tick, int tick, int timebase,
    uint8_t *root_node, uint8_t *commands, int max_commands,
    void *bounds_out, void *p10, void *p11, void *outputs, uint16_t flags);
typedef void (*set_normalized_phase_fn)(
    void *leaf, int tick, int timebase, float normalized_frame);

typedef struct pd_role {
    sh_pose_group *group;
    size_t role_idx;
    void *job;
    void *commands;
    SRWLOCK buf_lock;
    uint32_t count;
    sh_pose_driver drivers[PD_MAX_JOINTS];
} pd_role;

struct sh_pose_group {
    struct sh_pose_group *next;
    uint64_t generation;
    size_t nroles;
    pd_role *roles;
    SRWLOCK phase_lock;
    int owner_leaf_count;
    int owner_tick;
    sh_pose_leaf_phase owner_leaves[PD_MAX_SYNC_LEAVES];
};

static SRWLOCK g_list_lock = SRWLOCK_INIT;
static sh_pose_group *g_groups;
static uint64_t g_generation; /* assigned under g_list_lock */
static volatile LONG g_active_groups;

static void *g_eval_tramp;
static void *g_fin_tramp;
static void *g_comp_tramp;
static evaluate_job_fn g_eval_orig;
static finalize_pose_fn g_fin_orig;
static compile_anim_graph_fn g_comp_orig;
static apply_joint_mods_fn g_apply_joint_mods;
static set_normalized_phase_fn g_set_normalized_phase;

static int g_ready;
static int g_committed;
static volatile LONG g_live;
static volatile LONG g_applied_count;
static volatile LONG g_phase_synced_count;

/* Per-worker-thread immutable driver snapshot for the in-flight EvaluateJob. */
static __declspec(thread) uint32_t tls_driver_count;
static __declspec(thread) sh_pose_driver tls_drivers[PD_MAX_JOINTS];

static void pd_log(const char *fmt, ...)
{
    char *line;
    va_list ap;
    va_start(ap, fmt);
    line = sh_vtextf(fmt, ap);
    va_end(ap);
    if (line) backend_log(line);
    free(line);
}

static int pd_av_only(DWORD code)
{
    return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

/* The pose binding pairs projected models across entities. Its play leaves
 * can use separate local clocks even when the native sync group is zero. */
static void sync_follower_tree(uint8_t *node, int tick, int timebase,
                               const sh_pose_leaf_phase *owner, int owner_count,
                               int *leaf_idx, int depth)
{
    uint8_t type;
    if (!node || depth >= PD_MAX_TREE_DEPTH || *leaf_idx >= PD_MAX_SYNC_LEAVES) return;
    type = node[8];
    if (type == 1) {
        const uint8_t *anim = *(const uint8_t *const *)(node + 0x10);
        if (anim && *(const uint8_t *const *)(anim + 0x58)) (*leaf_idx)++;
        return;
    }
    if (type == 2) {
        const uint8_t *anim = *(const uint8_t *const *)(node + 0x10);
        const uint8_t *clip = anim ? *(const uint8_t *const *)(anim + 0x58) : NULL;
        uint16_t frames;
        int idx;
        if (!clip) return;
        frames = *(const uint16_t *)(clip + 0x10);
        idx = (*leaf_idx)++;
        if (frames > 1) {
            float norm = sh_pose_driver_match_phase(owner, owner_count, idx, frames, node[0x40]);
            if (norm >= 0.0f) {
                g_set_normalized_phase(node, tick, timebase, norm);
                InterlockedIncrement(&g_phase_synced_count);
            }
        }
        return;
    }
    if (type == 5) {
        uint8_t **children = *(uint8_t **const *)(node + 0x10);
        int count = *(const int *)(node + 0x18);
        if (children && count > 0 && count <= 64) {
            uint16_t sel = *(const uint16_t *)(node + 0x94);
            if ((int)sel >= count) sel = 0;
            sync_follower_tree(children[sel], tick, timebase, owner, owner_count, leaf_idx, depth + 1);
        }
        return;
    }
    sync_follower_tree(*(uint8_t *const *)(node + 0x10), tick, timebase, owner, owner_count, leaf_idx, depth + 1);
    sync_follower_tree(*(uint8_t *const *)(node + 0x18), tick, timebase, owner, owner_count, leaf_idx, depth + 1);
}

/* ---- detours ----------------------------------------------------------- */

static void detour_evaluate_job(void *job, void *local_pose)
{
    uint32_t copied = 0;
    if (g_live && job && g_active_groups > 0 && tls_driver_count == 0) {
        sh_pose_group *g;
        AcquireSRWLockShared(&g_list_lock);
        for (g = g_groups; g && !copied; g = g->next) {
            size_t i;
            for (i = 0; i < g->nroles; i++) {
                pd_role *r = &g->roles[i];
                if (r->job != job) continue;
                AcquireSRWLockShared(&r->buf_lock);
                if (r->count > 0 && r->count <= PD_MAX_JOINTS) {
                    memcpy(tls_drivers, r->drivers, (size_t)r->count * sizeof(sh_pose_driver));
                    copied = r->count;
                }
                ReleaseSRWLockShared(&r->buf_lock);
                break;
            }
        }
        ReleaseSRWLockShared(&g_list_lock);
    }
    if (copied) {
        tls_driver_count = copied;
        g_eval_orig(job, local_pose);
        tls_driver_count = 0;
        return;
    }
    g_eval_orig(job, local_pose);
}

static void detour_finalize_pose(
    void *skeleton, void *scratch, uint32_t scratch_size,
    const void *mods, uint32_t mod_count, uint16_t stage_flag,
    float *origin_delta, uint8_t use_origin,
    float *quat, float *scale, float *trans, void *out_final_pose)
{
    if (stage_flag == 0x80 && tls_driver_count > 0 && g_apply_joint_mods &&
        skeleton && quat && scale && trans) {
        g_apply_joint_mods(skeleton, tls_drivers, tls_driver_count, quat, scale, trans);
        InterlockedIncrement(&g_applied_count);
    }
    g_fin_orig(skeleton, scratch, scratch_size, mods, mod_count, stage_flag,
               origin_delta, use_origin, quat, scale, trans, out_final_pose);
}

static int detour_compile_anim_graph(
    void *p1, void *model, int prev_tick, int tick, int timebase,
    uint8_t *root_node, uint8_t *commands, int max_commands,
    void *bounds_out, void *p10, void *p11, void *outputs, uint16_t flags)
{
    uint64_t owner_generation = 0;
    sh_pose_leaf_phase owner_copy[PD_MAX_SYNC_LEAVES];
    int owner_count = 0;
    int is_follower = 0;
    int count;

    if (g_live && commands && g_active_groups > 0) {
        sh_pose_group *g;
        AcquireSRWLockShared(&g_list_lock);
        for (g = g_groups; g; g = g->next) {
            size_t i;
            for (i = 0; i < g->nroles; i++) {
                if (g->roles[i].commands != commands) continue;
                if (i == 0) {
                    owner_generation = g->generation;
                } else {
                    is_follower = 1;
                    AcquireSRWLockShared(&g->phase_lock);
                    owner_count = g->owner_leaf_count;
                    if (owner_count > PD_MAX_SYNC_LEAVES) owner_count = PD_MAX_SYNC_LEAVES;
                    if (owner_count > 0) {
                        memcpy(owner_copy, g->owner_leaves, (size_t)owner_count * sizeof(sh_pose_leaf_phase));
                    }
                    ReleaseSRWLockShared(&g->phase_lock);
                }
                break;
            }
            if (owner_generation || is_follower) break;
        }
        ReleaseSRWLockShared(&g_list_lock);
    }

    if (is_follower && root_node && owner_count > 0 && timebase > 0 && g_set_normalized_phase) {
        int leaf_idx = 0;
        __try {
            sync_follower_tree(root_node, tick, timebase, owner_copy, owner_count, &leaf_idx, 0);
        } __except (pd_av_only(GetExceptionCode())) {
        }
    }

    count = g_comp_orig(p1, model, prev_tick, tick, timebase, root_node,
                        commands, max_commands, bounds_out, p10, p11, outputs, flags);

    if (owner_generation && count >= 2) {
        sh_pose_leaf_phase parsed[PD_MAX_SYNC_LEAVES];
        int nleaves = 0;
        sh_pose_group *g;
        __try {
            nleaves = sh_pose_driver_extract_leaves(commands, count, parsed, PD_MAX_SYNC_LEAVES);
        } __except (pd_av_only(GetExceptionCode())) {
            nleaves = 0;
        }
        AcquireSRWLockShared(&g_list_lock);
        for (g = g_groups; g; g = g->next) {
            /* The original group may have retired while the graph compiled.
             * A new group can occupy the same allocation. */
            if (g->generation != owner_generation) continue;
            AcquireSRWLockExclusive(&g->phase_lock);
            g->owner_leaf_count = nleaves;
            g->owner_tick = tick;
            if (nleaves > 0) {
                memcpy(g->owner_leaves, parsed, (size_t)nleaves * sizeof(sh_pose_leaf_phase));
            }
            ReleaseSRWLockExclusive(&g->phase_lock);
            break;
        }
        ReleaseSRWLockShared(&g_list_lock);
    }

    return count;
}

/* ---- lifecycle and public API ------------------------------------------ */

int sh_pose_driver_install(const uint8_t *module_base)
{
    static const sh_sig_id k_sig[5] = {
    SH_SIG_EvaluateJob, SH_SIG_FinalizePose, SH_SIG_ApplyJointMods,
    SH_SIG_CompileAnimGraph, SH_SIG_SetNormalizedPhase
    };
    sig_result res[5];
    int i;
    if (g_ready) return 1;
    for (i = 0; i < 5; i++) {
        if (sh_sig_resolve_id(module_base, k_sig[i], &res[i]) != SIG_OK || !res[i].addr) {
            pd_log("MODS: pose-driver: unavailable: %s was not found in this executable (%s)",
                   sh_sig_name(k_sig[i]), sig_status_reason(res[i].status));
            return 0;
        }
    }
    g_eval_tramp = hook_prepare((void *)res[0].addr, (void *)detour_evaluate_job, SH_POSE_DRIVER_EVALUATE_STOLEN);
    if (!g_eval_tramp) {
        pd_log("MODS: pose-driver: unavailable: EvaluateJob could not be detoured (%s)", hook_last_failure());
        return 0;
    }
    g_fin_tramp = hook_prepare((void *)res[1].addr, (void *)detour_finalize_pose, SH_POSE_DRIVER_FINALIZE_STOLEN);
    if (!g_fin_tramp) {
        pd_log("MODS: pose-driver: unavailable: FinalizePose could not be detoured (%s)", hook_last_failure());
        return 0;
    }
    g_comp_tramp = hook_prepare((void *)res[3].addr, (void *)detour_compile_anim_graph, SH_POSE_DRIVER_COMPILE_STOLEN);
    if (!g_comp_tramp) {
        pd_log("MODS: pose-driver: unavailable: CompileAnimGraph could not be detoured (%s)", hook_last_failure());
        return 0;
    }
    g_eval_orig = (evaluate_job_fn)g_eval_tramp;
    g_fin_orig = (finalize_pose_fn)g_fin_tramp;
    g_comp_orig = (compile_anim_graph_fn)g_comp_tramp;
    g_apply_joint_mods = (apply_joint_mods_fn)res[2].addr;
    g_set_normalized_phase = (set_normalized_phase_fn)res[4].addr;
    g_ready = 1;
    backend_log("MODS: pose-driver: 5/5 animation kernels resolved; detoured at the first Play that serves a mod");
    return 1;
}

typedef struct pd_served { int any; } pd_served;

static void pd_served_one(void *context, const char *id, const char *hash, const char *registries)
{
    sh_modserve_scope_info info;
    (void)id;
    (void)registries;
    if (hash && sh_modserve_bundle_scope(hash, &info) && info.names_live) ((pd_served *)context)->any = 1;
}

void sh_pose_driver_play_begin(void)
{
    pd_served s;
    InterlockedExchange(&g_live, 0);
    InterlockedExchange(&g_applied_count, 0);
    InterlockedExchange(&g_phase_synced_count, 0);
    if (!g_ready) return;
    s.any = 0;
    (void)sh_modserve_each_bundle_registries(pd_served_one, &s);
    if (!s.any) return;
    if (!g_committed) {
        if (hook_commit(g_fin_tramp) != B2_PATCH_OK ||
            hook_commit(g_eval_tramp) != B2_PATCH_OK ||
            hook_commit(g_comp_tramp) != B2_PATCH_OK) {
            backend_log("MODS: pose-driver: detours could not be committed (the patch was refused)");
            g_ready = 0;
            return;
        }
        g_committed = 1;
        backend_log("MODS: pose-driver: EvaluateJob, FinalizePose and CompileAnimGraph are detoured");
    }
    InterlockedExchange(&g_live, 1);
}

void sh_pose_driver_map_end(void)
{
    long applied = InterlockedExchange(&g_applied_count, 0);
    long synced = InterlockedExchange(&g_phase_synced_count, 0);
    InterlockedExchange(&g_live, 0);
    if (applied > 0 || synced > 0) {
        pd_log("MODS: pose-driver: Play ended (applied %ld pose frame(s), synced %ld phase leaf(s))",
               applied, synced);
    }
}

int sh_pose_driver_ready(void)
{
    return g_ready;
}

sh_pose_group *sh_pose_driver_bind(const sh_pose_role_keys *roles, size_t nroles)
{
    sh_pose_group *g;
    size_t i;
    if (!roles || !nroles || nroles > 16) return NULL;
    for (i = 0; i < nroles; i++) {
        if (!roles[i].job || !roles[i].commands) return NULL;
    }
    g = (sh_pose_group *)calloc(1, sizeof *g);
    if (!g) return NULL;
    g->roles = (pd_role *)calloc(nroles, sizeof(pd_role));
    if (!g->roles) {
        free(g);
        return NULL;
    }
    g->nroles = nroles;
    InitializeSRWLock(&g->phase_lock);
    for (i = 0; i < nroles; i++) {
        g->roles[i].group = g;
        g->roles[i].role_idx = i;
        g->roles[i].job = roles[i].job;
        g->roles[i].commands = roles[i].commands;
        InitializeSRWLock(&g->roles[i].buf_lock);
    }
    AcquireSRWLockExclusive(&g_list_lock);
    g->generation = ++g_generation;
    g->next = g_groups;
    g_groups = g;
    InterlockedIncrement(&g_active_groups);
    ReleaseSRWLockExclusive(&g_list_lock);
    return g;
}

int sh_pose_driver_publish(sh_pose_group *group, size_t role_idx,
                           const sh_pose_driver *drivers, size_t count)
{
    pd_role *r;
    if (!group || role_idx >= group->nroles || count > PD_MAX_JOINTS) return 0;
    if (count > 0 && !drivers) return 0;
    r = &group->roles[role_idx];
    AcquireSRWLockExclusive(&r->buf_lock);
    if (count > 0) {
        memcpy(r->drivers, drivers, count * sizeof(sh_pose_driver));
    }
    r->count = (uint32_t)count;
    ReleaseSRWLockExclusive(&r->buf_lock);
    return 1;
}

void sh_pose_driver_unbind(sh_pose_group *group)
{
    sh_pose_group **link;
    LONG remaining = -1;
    if (!group) return;
    AcquireSRWLockExclusive(&g_list_lock);
    link = &g_groups;
    while (*link) {
        if (*link == group) {
            *link = group->next;
            remaining = InterlockedDecrement(&g_active_groups);
            break;
        }
        link = &(*link)->next;
    }
    ReleaseSRWLockExclusive(&g_list_lock);
    if (remaining == 0) {
        long applied = InterlockedExchange(&g_applied_count, 0);
        long synced = InterlockedExchange(&g_phase_synced_count, 0);
        pd_log("MODS: pose-driver: unbound last group (applied %ld pose frame(s), synced %ld phase leaf(s))",
               applied, synced);
    }
    free(group->roles);
    free(group);
}

long sh_pose_driver_applied_count(void)
{
    return g_applied_count;
}

long sh_pose_driver_phase_synced_count(void)
{
    return g_phase_synced_count;
}
