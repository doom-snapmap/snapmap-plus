/* Lifetime of detached controls owned by the SnapMap in-game menus. */
#include "vanilla_world.h"
#include "vanilla_fixes.h"
#include <windows.h>
#include <stdint.h>
#ifndef SH_VANILLA_WORLD_TEST
#include "backend_log.h"
#include "hook.h"
#endif

/* Dossier and ArcadeStart build controls before deciding which ones to
 * attach. A child list owns a reference only while the child is present.
 * Hold one reference per detached slot across optional show/hide cycles. */
typedef unsigned char *widget;
typedef void (*screen_fn)(widget);
typedef int (*widget_release_fn)(widget);
typedef struct screen_controls {
    const void *type, *child_type;
    unsigned first, count;
    screen_fn init, destroy;
    int active;
    int transfer; /* SetRows drops the vector without releasing its initial child */
} screen_controls;

typedef struct held_controls {
    struct held_controls *next;
    screen_controls *kind;
    widget owner, children[3];
} held_controls;

static widget_release_fn release_widget;
static SRWLOCK controls_lock = SRWLOCK_INIT;
static held_controls *held;

static int vf_indicator(widget owner, widget child, int before_rows)
{
    widget *children = *(widget **)(owner + 0x78);
    int i, count = *(int *)(owner + 0x80), capacity = *(int *)(owner + 0x84);
    if (*(widget *)(owner + 0x230) != child || *(widget *)(child + 0x20) != owner ||
        *(int *)(child + 0x1ac) != 1 || count < 0 || count > capacity || (count && !children)) return 0;
    if (before_rows) return count == 1 && children[0] == child;
    for (i = 0; i < count; ++i) if (children[i] == child) return 0;
    return 1;
}

static int vf_hold_controls(screen_controls *kind, widget owner)
{
    held_controls *p, *item;
    widget *slots;
    unsigned i, j;
    if (!kind->active || !sh_vanilla_fixes_enabled() || !owner ||
        *(void **)owner != kind->type) return 0;
    slots = (widget *)(owner + kind->first);
    for (i = 0; i < kind->count; ++i) {
        widget w = slots[i];
        if (!w || *(void **)w != kind->child_type) return 0;
        if (kind->transfer) {
            if (!vf_indicator(owner, w, 1)) return 0;
        } else if (*(void **)(w + 0x20) || *(int *)(w + 0x1ac) != 0) return 0;
        for (j = 0; j < i; ++j) if (slots[j] == w) return 0;
    }
    item = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*item));
    if (!item) return 0;
    item->owner = owner;
    item->kind = kind;
    AcquireSRWLockExclusive(&controls_lock);
    for (p = held; p; p = p->next) {
        if (p->owner == owner) {
            ReleaseSRWLockExclusive(&controls_lock);
            HeapFree(GetProcessHeap(), 0, item);
            return 0;
        }
    }
    /* Native initialization and destruction are serialized by the UI.
     * Different screens can be live at once. Only protect the registry. */
    for (i = 0; i < kind->count; ++i) {
        item->children[i] = slots[i];
        if (!kind->transfer) ++*(int *)(slots[i] + 0x1ac);
    }
    item->next = held;
    held = item;
    ReleaseSRWLockExclusive(&controls_lock);
    return 1;
}

static int vf_release_controls(screen_controls *kind, widget owner)
{
    held_controls **link, *item;
    unsigned i;
    int released = 0;
    AcquireSRWLockExclusive(&controls_lock);
    for (link = &held; *link; link = &(*link)->next)
        if ((*link)->owner == owner && (*link)->kind == kind) break;
    item = *link;
    if (item) *link = item->next;
    ReleaseSRWLockExclusive(&controls_lock);
    if (!item) return 0;

    /* Removal from the registry precedes every callback. Balance our own
     * references even if the module was disabled after initialization.
     * An attached child remains alive through the parent reference. */
    for (i = 0; i < kind->count; ++i) {
        widget w = item->children[i];
        if (kind->transfer) {
            /* The indicator is used for loading progress even after SetRows.
             * Only now detach it as the native child loop would have done. */
            if (*(void **)owner != kind->type || *(void **)w != kind->child_type ||
                !vf_indicator(owner, w, 0)) continue;
            *(widget *)(owner + kind->first) = NULL;
            *(widget *)(w + 0x20) = NULL;
            *(void **)(w + 8) = NULL;
        }
        if (*(void **)w == kind->child_type && *(int *)(w + 0x1ac) > 0) {
            release_widget(w);
            ++released;
        }
    }
    HeapFree(GetProcessHeap(), 0, item);
    return released;
}

#ifndef SH_VANILLA_WORLD_TEST
static screen_controls dossier, arcade, leaderboard;
typedef void (*rows_fn)(widget, unsigned);
static rows_fn set_rows;

static void vf_rows(widget self, unsigned rows)
{
    vf_hold_controls(&leaderboard, self);
    set_rows(self, rows);
}

static void vf_leaderboard_destroy(widget self)
{
    vf_release_controls(&leaderboard, self);
    leaderboard.destroy(self);
}

static void vf_dossier_init(widget self)
{
    dossier.init(self);
    vf_hold_controls(&dossier, self);
}

static void vf_arcade_init(widget self)
{
    arcade.init(self);
    vf_hold_controls(&arcade, self);
}

static void vf_dossier_destroy(widget self)
{
    vf_release_controls(&dossier, self);
    dossier.destroy(self);
}

static void vf_arcade_destroy(widget self)
{
    vf_release_controls(&arcade, self);
    arcade.destroy(self);
}

static void vf_install_screen(screen_controls *kind, uint8_t *init, uint8_t *destroy,
                              screen_fn on_init, screen_fn on_destroy)
{
    if (!init || !destroy || !kind->type || !kind->child_type || !release_widget) return;
    /* No ownership changes unless the matching destructor is already live. */
    kind->destroy = (screen_fn)hook_prepare(destroy, on_destroy, 15);
    if (!kind->destroy || hook_commit(kind->destroy) != B2_PATCH_OK) return;
    kind->init = (screen_fn)hook_prepare(init, on_init, 19);
    if (kind->init && hook_commit(kind->init) == B2_PATCH_OK) kind->active = 1;
}

void sh_vanilla_widgets_install(const sig_result *results, size_t count)
{
    uint8_t *init = sig_pointer(results, count, "VfEndLevelInit");
    uint8_t *end = sig_pointer(results, count, "VfEndLevelDestroy");
    uint8_t *list = sig_pointer(results, count, "VfWidgetListCtor");
    release_widget = (widget_release_fn)sig_pointer(results, count, "VfWidgetRelease");
    dossier.type = vf_vtable(end, 0x17, 0);
    dossier.child_type = vf_vtable(list, 0x18, 0);
    dossier.first = 0x1e0;
    dossier.count = 1;
    vf_install_screen(&dossier, init, end, vf_dossier_init, vf_dossier_destroy);
    init = sig_pointer(results, count, "VfArcadeInit");
    end = sig_pointer(results, count, "VfArcadeDestroy");
    arcade.type = vf_vtable(end, 0x12, 0);
    arcade.child_type = vf_vtable(init, 0x1a3, 1);
    arcade.first = 0x1d8;
    arcade.count = 3;
    vf_install_screen(&arcade, init, end, vf_arcade_init, vf_arcade_destroy);
    init = sig_pointer(results, count, "VfLeaderboardRows");
    end = sig_pointer(results, count, "VfLeaderboardDestroy");
    leaderboard.type = vf_vtable(end, 0x17, 0);
    leaderboard.child_type = vf_vtable(sig_pointer(results, count, "VfBaseWidget"), 0x1b, 0);
    leaderboard.first = 0x230;
    leaderboard.count = leaderboard.transfer = 1;
    if (init && end && leaderboard.type && leaderboard.child_type && release_widget) {
        leaderboard.destroy = (screen_fn)hook_prepare(end, vf_leaderboard_destroy, 15);
        if (leaderboard.destroy && hook_commit(leaderboard.destroy) == B2_PATCH_OK) {
            set_rows = (rows_fn)hook_prepare(init, vf_rows, 16);
            if (set_rows && hook_commit(set_rows) == B2_PATCH_OK) leaderboard.active = 1;
        }
    }
    if (!dossier.active || !arcade.active || !leaderboard.active)
        backend_log("VANILLA_FIXES: some optional menu control repairs unavailable");
}
#endif
