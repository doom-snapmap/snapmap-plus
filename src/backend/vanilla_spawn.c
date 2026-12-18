/* Spawn scoring commands own a hash and a dense array of sources. */
#include "vanilla_world.h"
#include "vanilla_fixes.h"
#ifndef SH_VANILLA_WORLD_TEST
#include "backend_log.h"
#include "hook.h"
#endif

typedef struct spawn_sources {
    uint8_t **items;
    int count, capacity;
} spawn_sources;
typedef void (*spawn_remove_fn)(void *, unsigned);
static struct {
    const void *type;
    spawn_remove_fn remove;
    void (*end)(void *);
} scoring;

/* The command destructor drops both containers without retiring the entries.
 * Use its own remove-by-id method while both containers are intact. It also
 * detaches the source's weak entity link and deletes its child influences. */
static void vf_spawn_end(void *command)
{
    uint8_t *self = command;
    spawn_sources *list = (spawn_sources *)(self + 0x90);
    if (sh_vanilla_fixes_enabled() && *(void **)self == scoring.type &&
        (*(spawn_remove_fn **)self)[15] == scoring.remove &&
        *(void **)(self + 0xa8) && *(void **)(self + 0xb0)) {
        while (list->items && list->count > 0 && list->count <= list->capacity) {
            int last = list->count - 1;
            uint8_t *source = list->items[last];
            if (!source || *(unsigned *)(source + 8) == UINT32_MAX) break;
            scoring.remove(command, *(unsigned *)(source + 8));
            if (list->count != last) break;
        }
    }
    scoring.end(command);
}

static int vf_spawn_bind(const sig_result *results, size_t count)
{
    const uint8_t *end = sig_pointer(results, count, "VfSpawnCommandDestroy");
    scoring.type = vf_vtable(end, 0x17, 0);
    scoring.remove = (spawn_remove_fn)sig_pointer(results, count, "VfSpawnRemoveSource");
    return scoring.type && scoring.remove;
}

#ifndef SH_VANILLA_WORLD_TEST
void sh_vanilla_spawn_install(const sig_result *results, size_t count)
{
    if (vf_spawn_bind(results, count)) {
        void *end = sig_pointer(results, count, "VfSpawnCommandDestroy");
        scoring.end = (void (*)(void *))hook_prepare(end, vf_spawn_end, 15);
        if (scoring.end && hook_commit(scoring.end) == B2_PATCH_OK) return;
    }
    backend_log("VANILLA_FIXES: spawn source cleanup unavailable");
}
#endif
