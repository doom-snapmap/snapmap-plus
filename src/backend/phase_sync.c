/* phase_sync.c -- detour for idAnimStack::AddSyncLeaf (phase_sync.h). Committed at the first
 * Play that serves a mod so vanilla Play carries no extra detour. */
#include <windows.h>
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdlib.h>

#include "phase_sync.h"
#include "modserve.h"
#include "backend_log.h"
#include "hook.h"
#include "patch.h"
#include "../common/text.h"

static void ps_log(const char *fmt, ...)
{
    char *line;
    va_list ap;
    va_start(ap, fmt);
    line = sh_vtextf(fmt, ap);
    va_end(ap);
    if (line) backend_log(line);
    free(line);
}

typedef void (*add_sync_leaf_fn)(uint8_t *anim_stack, void *groups, uint8_t *leaf,
                                 float weight, int p5, int p6);

static void *g_tramp;
static add_sync_leaf_fn g_orig_add;
static int g_ready;
static int g_committed;
static volatile LONG g_live;
static volatile LONG g_guarded;

static int ps_av_only(DWORD code)
{
    return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

static int ps_read_state(const uint8_t *anim_stack, const uint8_t *leaf,
                         const void **list_out, int *num_out, int *idx_out)
{
    __try {
        *list_out = *(const void *const *)(anim_stack + SH_PS_SYNC_LIST_OFF);
        *num_out = *(const int *)(anim_stack + SH_PS_SYNC_NUM_OFF);
        *idx_out = *(const int *)(leaf + SH_PS_LEAF_INDEX_OFF);
    } __except (ps_av_only(GetExceptionCode())) {
        return 0;
    }
    return 1;
}

static void ps_clear_leaf_index(uint8_t *leaf)
{
    __try {
        *(int *)(leaf + SH_PS_LEAF_INDEX_OFF) = -1;
    } __except (ps_av_only(GetExceptionCode())) {
    }
}

/* The original runs outside __try so engine C++ throws still unwind normally. */
static void add_sync_leaf_detour(uint8_t *anim_stack, void *groups, uint8_t *leaf,
                                 float weight, int p5, int p6)
{
    if (g_live && anim_stack && leaf) {
        const void *list = NULL;
        int num = 0, idx = -1;
        if (!ps_read_state(anim_stack, leaf, &list, &num, &idx) ||
            !sh_ps_leaf_valid(list, num, idx)) {
            ps_clear_leaf_index(leaf);
            InterlockedIncrement(&g_guarded);
            return;
        }
    }
    g_orig_add(anim_stack, groups, leaf, weight, p5, p6);
}

int sh_phase_sync_install(const uint8_t *module_base)
{
    sig_result own;
    if (g_ready) return 1;
    if (sh_sig_resolve_id(module_base, SH_SIG_AnimAddSyncLeaf, &own) != SIG_OK || !own.addr) {
        ps_log("MODS: phase-sync: unavailable: %s was not found in this executable (%s)",
               sh_sig_name(SH_SIG_AnimAddSyncLeaf), sig_status_reason(own.status));
        return 0;
    }
    g_tramp = hook_prepare((void *)own.addr, (void *)add_sync_leaf_detour, SH_PS_STOLEN);
    if (!g_tramp) {
        ps_log("MODS: phase-sync: unavailable: %s could not be detoured (%s)",
               sh_sig_name(SH_SIG_AnimAddSyncLeaf), hook_last_failure());
        return 0;
    }
    g_orig_add = (add_sync_leaf_fn)g_tramp;
    g_ready = 1;
    backend_log("MODS: phase-sync: AnimAddSyncLeaf resolved; detoured at the first Play that serves a mod");
    return 1;
}

typedef struct ps_served { int any; } ps_served;

static void ps_served_one(void *context, const char *id, const char *hash, const char *registries)
{
    sh_modserve_scope_info info;
    (void)id;
    (void)registries;
    if (hash && sh_modserve_bundle_scope(hash, &info) && info.names_live) ((ps_served *)context)->any = 1;
}

void sh_phase_sync_play_begin(void)
{
    ps_served s;
    InterlockedExchange(&g_live, 0);
    InterlockedExchange(&g_guarded, 0);
    if (!g_ready) return;
    s.any = 0;
    (void)sh_modserve_each_bundle_registries(ps_served_one, &s);
    if (!s.any) return;
    if (!g_committed) {
        if (hook_commit(g_tramp) != B2_PATCH_OK) {
            backend_log("MODS: phase-sync: AnimAddSyncLeaf could not be detoured (the patch was refused)");
            g_ready = 0;
            return;
        }
        g_committed = 1;
        backend_log("MODS: phase-sync: AnimAddSyncLeaf guard is detoured");
    }
    InterlockedExchange(&g_live, 1);
}

void sh_phase_sync_map_end(void)
{
    long guarded = InterlockedExchange(&g_guarded, 0);
    InterlockedExchange(&g_live, 0);
    if (guarded > 0) {
        ps_log("MODS: phase-sync: Play ended (guarded %ld invalid sync leaf registration(s))", guarded);
    }
}

long sh_phase_sync_guarded_count(void)
{
    return g_guarded;
}
