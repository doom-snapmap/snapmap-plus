/* SnapMap builds a private collision tree. The world copies its pointer into
 * three start records and the clip borrows it. None of them owns the delete. */
#include "vanilla_world.h"
#include "vanilla_fixes.h"
#include <windows.h>
#include <stdint.h>
#ifndef SH_VANILLA_WORLD_TEST
#include "hook.h"
#include "backend_log.h"
#endif

typedef unsigned char *cm_ptr;
typedef void (*cm_end_fn)(void *, uintptr_t, uintptr_t, uintptr_t);
typedef void *(*cm_delete_fn)(void *, unsigned);

enum {
    CM_OUTPUT = 0x18, CM_REJECTED = 4,
    CM_FIRST = 0x10, CM_NEXT = 0x17120, CM_INITIAL = 0x2e230,
    CM_CLIP = 0xe0878, CM_BORROWED = 0x60, CM_CLIP_OWNER = 0x70,
    CM_MANAGER = 0x10, CM_LINK = 0x20, CM_ROWS = 0x90, CM_SHARED = 0xb0
};

typedef struct cm_build {
    cm_ptr model, rows;
    struct cm_build *next;
} cm_build;

static struct {
    const void *game_type, *model_type;
    cm_end_fn end;
    cm_delete_fn release;
    SRWLOCK lock;
    cm_build *builds;
} collision;

static cm_ptr cm_at(cm_ptr p, unsigned offset)
{
    return *(cm_ptr *)(p + offset);
}

static int cm_private(cm_ptr model)
{
    return model && *(void **)model == collision.model_type &&
           **(cm_delete_fn **)model == collision.release &&
           !cm_at(model, CM_MANAGER) && !*(unsigned *)(model + CM_LINK) &&
           !cm_at(model, CM_SHARED);
}

/* Observe the exact build output, independent of model/asset names. Keep one
 * small receipt per successful build. Never hold the lock across engine calls. */
void sh_vanilla_collision_built(void *output, int status)
{
    cm_ptr model;
    cm_build *item, *it;
    if (!output || !collision.end || !sh_vanilla_fixes_enabled() ||
        (status != 0 && status != CM_REJECTED)) return;
    model = cm_at(output, CM_OUTPUT);
    if (!cm_private(model)) return;
    if (status == CM_REJECTED) {
        /* The contents check failed before the world received this tree. */
        *(cm_ptr *)((cm_ptr)output + CM_OUTPUT) = NULL;
        collision.release(model, 1);
        return;
    }
    item = HeapAlloc(GetProcessHeap(), 0, sizeof *item);
    if (!item) return;
    item->model = model;
    item->rows = cm_at(model, CM_ROWS);
    AcquireSRWLockExclusive(&collision.lock);
    for (it = collision.builds; it; it = it->next)
        if (it->model == model) break;
    if (!it) {
        item->next = collision.builds;
        collision.builds = item;
    }
    ReleaseSRWLockExclusive(&collision.lock);
    if (it) HeapFree(GetProcessHeap(), 0, item);
}

static cm_build *cm_take(cm_ptr model)
{
    cm_build **link, *item;
    if (!model) return NULL;
    AcquireSRWLockExclusive(&collision.lock);
    for (link = &collision.builds; *link && (*link)->model != model; link = &(*link)->next) {}
    item = *link;
    if (item) *link = item->next;
    ReleaseSRWLockExclusive(&collision.lock);
    return item;
}

static int cm_matches(cm_ptr game, const cm_build *built)
{
    cm_ptr model = built->model;
    return cm_at(game, CM_INITIAL) == model && cm_at(game, CM_FIRST) == model &&
           cm_at(game, CM_NEXT) == model && cm_private(model) &&
           cm_at(model, CM_ROWS) == built->rows;
}

static int cm_end(cm_ptr game, uintptr_t a, uintptr_t b, uintptr_t c)
{
    cm_build *item = NULL;
    int owned = 0;
    if (*(void **)game == collision.game_type)
        item = cm_take(cm_at(game, CM_INITIAL));
    if (item && sh_vanilla_fixes_enabled() && cm_matches(game, item)) {
        cm_ptr clip = cm_at(game, CM_CLIP);
        owned = !clip || (cm_at(clip, CM_CLIP_OWNER) == game + CM_CLIP &&
                          cm_at(clip, CM_BORROWED) == item->model);
    }
    /* The outer deleting wrapper still owns the world allocation here. The
     * body shuts down physics and all three start records before returning. */
    __try {
        collision.end(game, a, b, c);
        if (owned && !cm_at(game, CM_CLIP) && cm_matches(game, item)) {
            collision.release(item->model, 1);
            return 1;
        }
    } __finally {
        if (item) HeapFree(GetProcessHeap(), 0, item);
    }
    return 0;
}

static int cm_bind(const sig_result *results, size_t count)
{
    const uint8_t *world = sig_pointer(results, count, "VfWorldDestroy");
    const uint8_t *del = sig_pointer(results, count, "VfChunkDelete");
    const void *const *type = vf_vtable(del, 0x19, 0);
    const void *game = vf_vtable(world, 0x29, 0);
    if (!game || !type) return 0;
    collision.game_type = game;
    collision.model_type = type;
    collision.release = (cm_delete_fn)del;
    return 1;
}

#ifndef SH_VANILLA_WORLD_TEST
static void cm_world_hook(void *world, uintptr_t a, uintptr_t b, uintptr_t c)
{
    if (cm_end(world, a, b, c)) backend_log("VANILLA_FIXES: retired Play collision model");
}

void sh_vanilla_collision_install(const sig_result *results, size_t count)
{
    if (cm_bind(results, count)) {
        void *world = sig_pointer(results, count, "VfWorldDestroy");
        collision.end = (cm_end_fn)hook_prepare(world, cm_world_hook, 14);
        if (collision.end && hook_commit(collision.end) == B2_PATCH_OK) return;
        collision.end = NULL;
    }
    backend_log("VANILLA_FIXES: Play collision cleanup unavailable");
}
#endif
