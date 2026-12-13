/* ai_gore.c -- detours for null-goreGraph queries and AI_MONSTER_GENERIC gore initialization
 * (ai_gore.h). Committed lazily at the first Play that serves a mod so vanilla Play carries no
 * extra detours. */
#include <windows.h>
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "ai_gore.h"
#include "modserve.h"
#include "backend_log.h"
#include "hook.h"
#include "patch.h"
#include "../common/text.h"

static void ag_log(const char *fmt, ...)
{
    char *line;
    va_list ap;
    va_start(ap, fmt);
    line = sh_vtextf(fmt, ap);
    va_end(ap);
    if (line) backend_log(line);
    free(line);
}

typedef int   (*subgraph_index_fn)(const void *gore_graph, const void *sub_graph);
typedef void *(*find_node_fn)(const void *gore_graph, const void *node_name);
typedef void  (*blood_pool_fn)(uint8_t *gore, const void *joint_name);
typedef void  (*ai_spawn_fn)(uint8_t *ai);
typedef void  (*gore_init_fn)(void *gore, void *owner, void *damage,
                              void *p4, const void *gore_graph, void *p6, void *p7);

static void             *g_tramp_subgraph;
static void             *g_tramp_find_node;
static void             *g_tramp_blood_pool;
static void             *g_tramp_ai_spawn;
static subgraph_index_fn g_orig_subgraph;
static find_node_fn      g_orig_find_node;
static blood_pool_fn     g_orig_blood_pool;
static ai_spawn_fn       g_orig_ai_spawn;
static gore_init_fn      g_gore_init;
static const int32_t    *g_gore_cvar;
static uint32_t          g_gore_comp;
static uint32_t          g_gore_damage;

static int           g_ready;
static int           g_committed;
static volatile LONG g_live;
static volatile LONG g_guarded;
static volatile LONG g_inited;

static int32_t ag_rel32(const uint8_t *p)
{
    int32_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static int ag_av_only(DWORD code)
{
    return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

static int ag_read_ptr(const uint8_t *addr, const void **out)
{
    __try {
        *out = *(const void *const *)addr;
    } __except (ag_av_only(GetExceptionCode())) {
        return 0;
    }
    return 1;
}

static int ag_read_spawn_state(const uint8_t *ai, const void **beh_out, int *mtype_out,
                               const void **graph_out, const void **owner_out, int *cvar_out)
{
    __try {
        const uint8_t *beh = *(const uint8_t *const *)(ai + SH_AG_AI_BEHAVIOR_OFF);
        const uint8_t *gore = ai + g_gore_comp;
        *beh_out = beh;
        *mtype_out = beh ? *(const int32_t *)(beh + SH_AG_BEHAVIOR_MONSTER_OFF) : 0;
        *graph_out = *(const void *const *)(gore + SH_AG_GORE_GRAPH_OFF);
        *owner_out = *(const void *const *)(gore + SH_AG_GORE_OWNER_OFF);
        *cvar_out = g_gore_cvar ? (int)*g_gore_cvar : 0;
    } __except (ag_av_only(GetExceptionCode())) {
        return 0;
    }
    return 1;
}

/* Originals run outside __try so engine C++ throws unwind normally.
 * Once committed, the three null-goreGraph guards protect in-flight Co-op serialization and teardown
 * unconditionally because stock code unconditionally faults on a NULL idDeclGoreContainer pointer. */
static int subgraph_index_detour(const void *gore_graph, const void *sub_graph)
{
    if (!sh_ai_gore_has_graph(gore_graph)) {
        InterlockedIncrement(&g_guarded);
        return sh_ai_gore_subgraph_fallback();
    }
    return g_orig_subgraph(gore_graph, sub_graph);
}

static void *find_node_detour(const void *gore_graph, const void *node_name)
{
    if (!sh_ai_gore_has_graph(gore_graph)) {
        InterlockedIncrement(&g_guarded);
        return NULL;
    }
    return g_orig_find_node(gore_graph, node_name);
}

static void spawn_blood_pool_detour(uint8_t *gore, const void *joint_name)
{
    const void *gore_graph = NULL;
    if (!gore || !ag_read_ptr(gore + SH_AG_GORE_GRAPH_OFF, &gore_graph) ||
        !sh_ai_gore_has_graph(gore_graph)) {
        InterlockedIncrement(&g_guarded);
        return;
    }
    g_orig_blood_pool(gore, joint_name);
}

static void ai_spawn_detour(uint8_t *ai)
{
    g_orig_ai_spawn(ai);
    if (g_live && ai && g_gore_init) {
        const void *beh = NULL, *graph = NULL, *owner = NULL;
        int mtype = 0, cvar = 0;
        if (ag_read_spawn_state(ai, &beh, &mtype, &graph, &owner, &cvar) &&
            sh_ai_gore_should_init(beh, mtype, graph, owner, cvar)) {
            g_gore_init(ai + g_gore_comp, ai, ai + g_gore_damage, NULL, graph, NULL, NULL);
            InterlockedIncrement(&g_inited);
        }
    }
}

int sh_ai_gore_install(void)
{
    static const sh_sig_id required[] = {
        SH_SIG_GoreSubGraphIndex, SH_SIG_GoreFindNode, SH_SIG_GoreSpawnBloodPool,
        SH_SIG_AiSpawn, SH_SIG_AiGoreInitSite
    };
    const uint8_t *site;
    if (g_ready) return 1;
    for (size_t i = 0; i < sizeof required / sizeof required[0]; i++) {
        if (!sh_sig_available(required[i])) {
            ag_log("MODS: ai-gore: unavailable: %s was not found in this executable (%s)",
                   sh_sig_name(required[i]), sig_status_reason(sh_sig_result(required[i])->status));
            return 0;
        }
    }
    site = (const uint8_t *)sh_sig_address(SH_SIG_AiGoreInitSite);
    if (site[SH_AG_SITE_CVAR] != 0x83 || site[SH_AG_SITE_CVAR + 1] != 0x3D ||
        site[SH_AG_SITE_CALL] != 0xE8) {
        backend_log("MODS: ai-gore: unavailable: AiGoreInitSite instructions did not match expected layout");
        return 0;
    }
    g_gore_cvar = (const int32_t *)(site + SH_AG_SITE_CVAR + 7 + ag_rel32(site + SH_AG_SITE_CVAR + 2));
    g_gore_damage = (uint32_t)ag_rel32(site + SH_AG_SITE_DAMAGE + 3);
    g_gore_comp = (uint32_t)ag_rel32(site + SH_AG_SITE_COMP + 3);
    g_gore_init = (gore_init_fn)(site + SH_AG_SITE_CALL + 5 + ag_rel32(site + SH_AG_SITE_CALL + 1));
    if (g_gore_damage != SH_AG_AI_DAMAGE_OFF || g_gore_comp != SH_AG_AI_GORE_OFF) {
        ag_log("MODS: ai-gore: unavailable: AiGoreInitSite offsets (damage=0x%X, gore=0x%X) unexpected",
               (unsigned)g_gore_damage, (unsigned)g_gore_comp);
        return 0;
    }

    g_tramp_subgraph = hook_prepare_relative_jcc((void *)sh_sig_address(SH_SIG_GoreSubGraphIndex),
                                                 (void *)subgraph_index_detour,
                                                 SH_AG_SUBGRAPH_STOLEN, SH_AG_SUBGRAPH_JCC_OFF);
    if (!g_tramp_subgraph) {
        ag_log("MODS: ai-gore: unavailable: %s could not be detoured (%s)",
               sh_sig_name(SH_SIG_GoreSubGraphIndex), hook_last_failure());
        return 0;
    }
    g_tramp_find_node = hook_prepare((void *)sh_sig_address(SH_SIG_GoreFindNode),
                                     (void *)find_node_detour, SH_AG_FIND_NODE_STOLEN);
    if (!g_tramp_find_node) {
        ag_log("MODS: ai-gore: unavailable: %s could not be detoured (%s)",
               sh_sig_name(SH_SIG_GoreFindNode), hook_last_failure());
        return 0;
    }
    g_tramp_blood_pool = hook_prepare((void *)sh_sig_address(SH_SIG_GoreSpawnBloodPool),
                                      (void *)spawn_blood_pool_detour, SH_AG_BLOOD_POOL_STOLEN);
    if (!g_tramp_blood_pool) {
        ag_log("MODS: ai-gore: unavailable: %s could not be detoured (%s)",
               sh_sig_name(SH_SIG_GoreSpawnBloodPool), hook_last_failure());
        return 0;
    }
    g_tramp_ai_spawn = hook_prepare((void *)sh_sig_address(SH_SIG_AiSpawn),
                                    (void *)ai_spawn_detour, SH_AG_AI_SPAWN_STOLEN);
    if (!g_tramp_ai_spawn) {
        ag_log("MODS: ai-gore: unavailable: %s could not be detoured (%s)",
               sh_sig_name(SH_SIG_AiSpawn), hook_last_failure());
        return 0;
    }

    g_orig_subgraph = (subgraph_index_fn)g_tramp_subgraph;
    g_orig_find_node = (find_node_fn)g_tramp_find_node;
    g_orig_blood_pool = (blood_pool_fn)g_tramp_blood_pool;
    g_orig_ai_spawn = (ai_spawn_fn)g_tramp_ai_spawn;
    g_ready = 1;
    backend_log("MODS: ai-gore: gore-graph guards and generic-demon gore init resolved; detoured at first modded Play");
    return 1;
}

typedef struct ag_served { int any; } ag_served;

static void ag_served_one(void *context, const char *id, const char *hash, const char *registries)
{
    sh_modserve_scope_info info;
    (void)id;
    (void)registries;
    if (hash && sh_modserve_bundle_scope(hash, &info) && info.names_live) ((ag_served *)context)->any = 1;
}

static int ag_commit_one(void *tramp, const char *name)
{
    if (hook_is_installed(tramp)) return 1;
    if (hook_commit(tramp) != B2_PATCH_OK) {
        ag_log("MODS: ai-gore: %s could not be detoured (the patch was refused)", name);
        return 0;
    }
    return 1;
}

void sh_ai_gore_play_begin(void)
{
    ag_served s;
    InterlockedExchange(&g_live, 0);
    InterlockedExchange(&g_guarded, 0);
    InterlockedExchange(&g_inited, 0);
    if (!g_ready) return;
    s.any = 0;
    (void)sh_modserve_each_bundle_registries(ag_served_one, &s);
    if (!s.any) return;
    if (!g_committed) {
        if (!ag_commit_one(g_tramp_subgraph, "GoreSubGraphIndex") ||
            !ag_commit_one(g_tramp_find_node, "GoreFindNode") ||
            !ag_commit_one(g_tramp_blood_pool, "GoreSpawnBloodPool") ||
            !ag_commit_one(g_tramp_ai_spawn, "AiSpawn")) {
            if (hook_is_installed(g_tramp_ai_spawn)) (void)hook_unpatch(g_tramp_ai_spawn);
            if (hook_is_installed(g_tramp_blood_pool)) (void)hook_unpatch(g_tramp_blood_pool);
            if (hook_is_installed(g_tramp_find_node)) (void)hook_unpatch(g_tramp_find_node);
            if (hook_is_installed(g_tramp_subgraph)) (void)hook_unpatch(g_tramp_subgraph);
            g_ready = 0;
            return;
        }
        g_committed = 1;
        backend_log("MODS: ai-gore: null-goreGraph guards and generic-demon spawn gore init are detoured");
    }
    InterlockedExchange(&g_live, 1);
}

void sh_ai_gore_map_end(void)
{
    long guarded = InterlockedExchange(&g_guarded, 0);
    long inited = InterlockedExchange(&g_inited, 0);
    InterlockedExchange(&g_live, 0);
    if (guarded > 0 || inited > 0) {
        ag_log("MODS: ai-gore: Play ended (initialized %ld generic demon gore component(s), "
               "guarded %ld null gore-graph query(s))", inited, guarded);
    }
}

long sh_ai_gore_guarded_count(void)
{
    return g_guarded;
}

long sh_ai_gore_inited_count(void)
{
    return g_inited;
}
