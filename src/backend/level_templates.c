/* level_templates.c -- see level_templates.h. The engine side: the detour of
 * the resource list copy and its filter for the template walk's two calls. */
#include <windows.h>
#include <intrin.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "level_templates.h"
#include "modserve.h"
#include "backend_log.h"
#include "hook.h"
#include "patch.h"
#include "../common/text.h"

#pragma intrinsic(_ReturnAddress)

/* idList<idResource *>: the array, then the count (left as it is: a cleared
 * entry is skipped by both walk loops). A resource's name is the
 * C string at +0x08 (the walk's own "Adding entityDef %s" line reads it). */
#define LIST_COUNT_OFF   0x08
#define RESOURCE_NAME_OFF 0x08

typedef void (*copy_fn)(void *manager, void *list, char sort);

static copy_fn g_copy;           /* the trampoline */
typedef void (*add_templates_fn)(void *base, void *next, uintptr_t mask, void *session);
static add_templates_fn g_add_templates;
static void *g_tramp;
static const void *g_walk_ret, *g_rewalk_ret;   /* return addresses of the walk's two calls */

static void lt_log(const char *fmt, ...)
{
    char *line;
    va_list ap;
    va_start(ap, fmt);
    line = sh_vtextf(fmt, ap);
    va_end(ap);
    if (line) backend_log(line);
    free(line);
}

static const char *lt_name(const void *item)
{
    const char *name = NULL;
    __try {
        name = *(const char *const *)((const uint8_t *)item + RESOURCE_NAME_OFF);
        if (name && !name[0]) name = NULL;
    } __except (EXCEPTION_EXECUTE_HANDLER) { name = NULL; }
    return name;
}

static void lt_filter(void *list, int again)
{
    void **items = NULL;
    int count = 0, hidden;
    const char *first = NULL;
    __try {
        items = *(void ***)list;
        count = *(int *)((uint8_t *)list + LIST_COUNT_OFF);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    if (!items || count <= 0) return;
    hidden = sh_level_templates_filter(items, count, lt_name, sh_modserve_level_hides, &first);
    if (hidden && !again)
        lt_log("MODS: scope: the level load builds no entity template for %d unavailable or undeclared mod entityDef(s) "
               "(first: %s); %d of %d kept", hidden, first ? first : "?", count - hidden, count);
}

static void copy_detour(void *manager, void *list, char sort)
{
    const void *ret = _ReturnAddress();
    g_copy(manager, list, sort);
    if (ret == g_walk_ret) lt_filter(list, 0);
    else if (ret == g_rewalk_ret) lt_filter(list, 1);
}

/* The sender has already copied the peer's acknowledged snapshot. Leave
 * missing objects missing in that copy. SubmitObjectJob then sends template
 * id zero and the full object, including the original 32-bit spawn id.
 * This also covers stock entities whose template depends on a modded load. */
static void add_templates_detour(void *base, void *next, uintptr_t mask, void *session)
{
    int play = sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_PLAY;
    if (sh_level_templates_use_local(play, play && sh_modserve_scope_hashes(NULL, 0) > 0))
        g_add_templates(base, next, mask, session);
}

static int install_sender(const uint8_t *base)
{
    sig_result site = {0};
    void *tramp;
    if (g_add_templates) return 1;
    if (sh_sig_resolve_id(base, SH_SIG_AddTemplatesForNewObjects, &site) != SIG_OK || !site.addr)
        return 0;
    tramp = hook_prepare((void *)site.addr, (void *)add_templates_detour, SH_LT_ADD_STOLEN);
    if (!tramp) return 0;
    g_add_templates = (add_templates_fn)tramp;
    if (hook_commit(tramp) != B2_PATCH_OK) {
        (void)hook_unpatch(tramp);
        g_add_templates = NULL;
        return 0;
    }
    lt_log("MODS: co-op: new objects in modded Play use full snapshot state (sender %p)", (void *)site.addr);
    return 1;
}

int sh_level_templates_install(const uint8_t *module_base)
{
    sig_result walk = {0}, rewalk = {0};
    uintptr_t copy, again;
    int sender = install_sender(module_base);
    if (!sender) lt_log("MODS: co-op: snapshot sender hook unavailable; engine templates are still in use");
    if (g_tramp) return sender;
    if (sh_sig_resolve_id(module_base, SH_SIG_SnapshotTemplateWalk, &walk) != SIG_OK || !walk.addr ||
        sh_sig_resolve_id(module_base, SH_SIG_SnapshotTemplateReWalk, &rewalk) != SIG_OK || !rewalk.addr) {
        lt_log("MODS: scope: level templates: unavailable: the template walk was not found in this executable (%s, "
               "%s); a level load builds templates for every installed mod's entityDefs",
               sig_status_reason(walk.status), sig_status_reason(rewalk.status));
        return 0;
    }
    copy = sh_level_templates_call_target((const uint8_t *)walk.addr + SH_LT_WALK_CALL);
    again = sh_level_templates_call_target((const uint8_t *)rewalk.addr + SH_LT_REWALK_CALL);
    if (!copy || copy != again) {
        lt_log("MODS: scope: level templates: unavailable: the walk's two list copies do not call one function");
        return 0;
    }
    g_walk_ret = (const void *)(walk.addr + SH_LT_WALK_CALL + 5);
    g_rewalk_ret = (const void *)(rewalk.addr + SH_LT_REWALK_CALL + 5);
    g_tramp = hook_prepare((void *)copy, (void *)copy_detour, SH_LT_STOLEN);
    if (!g_tramp) {
        lt_log("MODS: scope: level templates: unavailable: the list copy could not be detoured (%s)",
               hook_last_failure());
        return 0;
    }
    g_copy = (copy_fn)g_tramp;
    if (hook_commit(g_tramp) != B2_PATCH_OK) {
        lt_log("MODS: scope: level templates: unavailable: the list copy's detour was refused");
        (void)hook_unpatch(g_tramp);
        g_tramp = NULL;
        g_copy = NULL;
        return 0;
    }
    lt_log("MODS: scope: level templates: a level load builds entity templates only for the mods its map declares "
           "(list copy detoured; walk calls at %p and %p)", (void *)(walk.addr + SH_LT_WALK_CALL),
           (void *)(rewalk.addr + SH_LT_REWALK_CALL));
    return sender;
}
