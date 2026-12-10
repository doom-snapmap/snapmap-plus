/* entity_relink.c -- the engine side of entity_relink.h: the purge detour notes the entity blocks of the map and
 * of its undo history that point at what the purge frees, and the activation detour has them read their
 * definitions again before the editor rebuilds its render world. Both run on the main thread; every engine read is
 * bounded and fault-protected, and a fault leaves the engine's own call untouched. */
#include <windows.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "signatures.h"
#include "entity_relink.h"
#include "apply_engine.h"
#include "engine_globals.h"
#include "backend_log.h"
#include "hook.h"
#include "patch.h"

/* The engine passes the mask in ECX and the editor in RCX; the other argument registers go through untouched. */
typedef void (*purge_fn)(unsigned mask, void *b, void *c, void *d);
typedef void (*activate_fn)(void *editor, void *b, void *c, void *d);

static purge_fn g_purge;
static activate_fn g_activate;
static const void *g_res_head;      /* decl_resource_head: the address of the first list's pointer */
static void *g_res_lock;            /* resource_lock: its first qword is the CRITICAL_SECTION every list change takes */
static sh_relink_pending g_pending;
static volatile LONG g_first_logged;

static void rl_log(const char *fmt, ...)
{
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(line, sizeof line, _TRUNCATE, fmt, ap);
    va_end(ap);
    backend_log(line);
}

static void rl_table(void *const *blocks, uint32_t count, int live, void *context)
{
    (void)live;
    (void)sh_relink_blocks_add((sh_relink_set *)context, blocks, count);
}

/* Every entity block the editor holds now, sealed. 0 with no map in the editor (the set is empty). */
static int rl_blocks(sh_relink_set *blocks)
{
    int tables;
    memset(blocks, 0, sizeof *blocks);
    tables = sh_apply_engine_entity_tables(rl_table, blocks);
    sh_relink_set_seal(blocks);
    return tables;
}

static void rl_note_purge(unsigned mask)
{
    sh_relink_set blocks, freed;
    unsigned noted;
    int tables = rl_blocks(&blocks);
    if (!tables || !blocks.n) {
        sh_relink_set_free(&blocks);
        return;
    }
    memset(&freed, 0, sizeof freed);
    if (!sh_relink_collect(g_res_head, g_res_lock, mask, &freed))
        rl_log("RELINK: the resource lists could not be walked to the end before a purge (level mask %u); "
               "entities are checked against the %u resource(s) read", mask, (unsigned)freed.n);
    noted = sh_relink_note_blocks(&g_pending, &freed, &blocks);
    if (noted && !InterlockedExchange(&g_first_logged, 1))
        rl_log("RELINK: a purge (level mask %u, %u resource(s)) frees what %u of the %u entity block(s) of the "
               "map and its %d undo step(s) point at; they read their definitions again when the editor is "
               "active", mask, (unsigned)freed.n, noted, (unsigned)blocks.n, tables - 1);
    sh_relink_set_free(&freed);
    sh_relink_set_free(&blocks);
}

static void rl_relink_one(void *block, int custom_freed, void *context)
{
    (void)context;
    sh_apply_engine_relink_block(block, custom_freed);
}

static void rl_relink(void)
{
    sh_relink_set blocks;
    unsigned done, gone = 0;
    if (!g_pending.n) return;
    /* With no map in the editor the blocks went with it, and every row is dropped. */
    if (!rl_blocks(&blocks) || !blocks.n) {
        sh_relink_set_free(&blocks);
        sh_relink_pending_clear(&g_pending);
        return;
    }
    done = sh_relink_drain(&g_pending, &blocks, rl_relink_one, NULL, &gone);
    sh_relink_set_free(&blocks);
    if (done)
        rl_log("RELINK: %u entity block%s of the map and its undo history read %s again after a purge freed "
               "what %s pointed at%s", done, done == 1 ? "" : "s", done == 1 ? "its definition" : "their definitions",
               done == 1 ? "it" : "they", gone ? " (others went with a deleted entity, a dropped undo step or a "
               "closed map)" : "");
}

static void purge_detour(unsigned mask, void *b, void *c, void *d)
{
    __try { rl_note_purge(mask); }
    __except (EXCEPTION_EXECUTE_HANDLER) { }
    g_purge(mask, b, c, d);
}

static void activate_detour(void *editor, void *b, void *c, void *d)
{
    __try { rl_relink(); }
    __except (EXCEPTION_EXECUTE_HANDLER) { sh_relink_pending_clear(&g_pending); }
    g_activate(editor, b, c, d);
}

static void *rl_detour(const uint8_t *module_base, const sig_entry *sig, void *detour, size_t stolen)
{
    sig_result own;
    void *tramp;
    if (sig_resolve_one(module_base, sig, &own) != SIG_OK || !own.addr) {
        rl_log("RELINK: %s did not resolve on this executable", sig->name);
        return NULL;
    }
    tramp = hook_prepare((void *)own.addr, detour, stolen);
    if (!tramp) rl_log("RELINK: %s could not be detoured (%s)", sig->name, hook_last_failure());
    return tramp;
}

int sh_entity_relink_install(const uint8_t *module_base)
{
    static const char OFF[] = "an entity that names a campaign resource inline can lose it after Play until the map "
                              "is loaded again";
    void *purge, *activate;
    if (g_purge && g_activate) return 1;
    g_res_head = (const void *)glb_resolve(module_base, "decl_resource_head", NULL);
    g_res_lock = (void *)glb_resolve(module_base, "resource_lock", NULL);
    if (!g_res_head) {
        rl_log("RELINK: decl_resource_head unresolved; %s", OFF);
        return 0;
    }
    purge = rl_detour(module_base, &SH_SIGNATURES[SH_SIG_ResourcePurgeLevels], (void *)purge_detour, SH_RELINK_PURGE_STOLEN);
    activate = purge ? rl_detour(module_base, &SH_SIGNATURES[SH_SIG_SnapEditorOnActivate], (void *)activate_detour,
                                 SH_RELINK_ACTIVATE_STOLEN) : NULL;
    if (!purge || !activate) {
        if (purge) (void)hook_unpatch(purge);
        rl_log("RELINK: not installed; %s", OFF);
        return 0;
    }
    /* Both trampolines are set before either detour is live: a purge noted with no activation to answer it
     * would only hold rows, and an activation with no purge has nothing to do. */
    g_purge = (purge_fn)purge;
    g_activate = (activate_fn)activate;
    if (hook_commit(activate) != B2_PATCH_OK || hook_commit(purge) != B2_PATCH_OK) {
        int a = hook_unpatch(activate), p = hook_unpatch(purge);
        if (a) g_activate = NULL;
        if (p) g_purge = NULL;
        rl_log("RELINK: the detours could not be committed; %s", OFF);
        return 0;
    }
    rl_log("RELINK: the entities of the map and of its undo history read their definitions again after a purge "
           "frees what they point at");
    return 1;
}
