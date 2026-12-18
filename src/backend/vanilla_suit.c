/* The suit owns its state machine, callbacks and transition list separately. */
#include "vanilla_world.h"
#include "vanilla_fixes.h"
#ifndef SH_VANILLA_WORLD_TEST
#include "backend_log.h"
#include "hook.h"
#endif

enum { SUIT_MACHINE = 0x1f8, SUIT_STATES = 5 };
typedef struct suit_callbacks {
    const void *enter, *update, *leave;
} suit_callbacks;
typedef struct suit_machine {
    uint8_t state[24];
    suit_callbacks *callbacks[SUIT_STATES];
    uint32_t *transitions;
    int count, capacity;
    uint32_t flags;
    uint32_t padding;
    void *owner;
} suit_machine;
typedef void (*suit_destroy_fn)(void *, uintptr_t, uintptr_t, uintptr_t);
typedef unsigned char (*suit_resize_fn)(void *, int);
typedef void (*suit_free_fn)(void *, size_t);
static struct {
    const void *type, *caller;
    suit_callbacks expected[SUIT_STATES];
    suit_destroy_fn destroy;
    suit_resize_fn resize;
    suit_free_fn release;
} suits;

static void vf_suit_end(void *self, uintptr_t a, uintptr_t b, uintptr_t c, const void *caller)
{
    suit_machine **slot = (suit_machine **)((uint8_t *)self + SUIT_MACHINE);
    suit_machine *s = NULL;
    int i, j;
    if (sh_vanilla_fixes_enabled() && caller == suits.caller && *(void **)self == suits.type)
        s = *slot;
    /* Let DOOM run all suit and inventory cleanup, while the callbacks still
     * exist. The caller holds the allocation until this function returns. */
    suits.destroy(self, a, b, c);
    if (!s || *slot != s || s->owner != self || !s->transitions ||
        s->count < 0 || s->capacity < s->count || s->flags != 0x50000) return;
    for (i = 0; i < SUIT_STATES; ++i) {
        suit_callbacks *row = s->callbacks[i];
        if (!row || memcmp(row, &suits.expected[i], sizeof(*row))) return;
        for (j = 0; j < i; ++j) if (s->callbacks[j] == row) return;
    }
    /* The list uses the engine allocator. Only the five callback records
     * and their enclosing state machine came from operator new. */
    if (!suits.resize(&s->transitions, 0) || s->transitions || s->count || s->capacity) return;
    *slot = NULL;
    for (i = SUIT_STATES; i; --i)
        suits.release(s->callbacks[i - 1], sizeof(suit_callbacks));
    suits.release(s, sizeof(*s));
}

static const uint8_t *vf_suit_jump(const uint8_t *at)
{
    int32_t delta;
    if (*at != 0xe9) return NULL;
    memcpy(&delta, at + 1, sizeof(delta));
    return at + 5 + delta;
}

static const void *vf_suit_callback(const uint8_t *at, uint8_t reg)
{
    int32_t delta;
    if (at[0] != 0x48 || at[1] != 0x8d || at[2] != reg) return NULL;
    memcpy(&delta, at + 3, sizeof(delta));
    return at + 7 + delta;
}

static int vf_suit_bind(const sig_result *results, size_t count)
{
    static const unsigned enter[SUIT_STATES] = {0x324, 0x372, 0x3c7, 0x41c, 0x471};
    const uint8_t *ctor = sig_pointer(results, count, "VfSuitBuild");
    const uint8_t *wrapper = sig_pointer(results, count, "VfSuitDelete");
    const uint8_t *body = sig_pointer(results, count, "VfSuitDestroy");
    const uint8_t *grow = vf_call(ctor, 0x4da);
    int i;
    if (!ctor || !wrapper || !body || !grow || vf_call(wrapper, 0xf) != body ||
        vf_call(ctor, 0x55e) != grow || vf_suit_jump(grow + 0x16) != vf_suit_jump(grow + 0x39))
        return 0;
    suits.type = vf_vtable(ctor, 0x29, 0);
    if (!suits.type || vf_vtable(body, 0x1c, 0) != suits.type) return 0;
    for (i = 0; i < SUIT_STATES; ++i) {
        const uint8_t *at = ctor + enter[i];
        suits.expected[i].enter = vf_suit_callback(at, 0x0d);
        if (!suits.expected[i].enter) return 0;
        if (i) {
            suits.expected[i].update = vf_suit_callback(at + 10, i == 3 ? 0x15 : 0x0d);
            if (!suits.expected[i].update) return 0;
        }
    }
    suits.caller = wrapper + 0x14;
    suits.resize = (suit_resize_fn)vf_suit_jump(grow + 0x16);
    suits.release = (suit_free_fn)vf_call(wrapper, 0x21);
    return suits.resize && suits.release;
}

#ifndef SH_VANILLA_WORLD_TEST
#include <intrin.h>
static void vf_suit_destroy(void *self, uintptr_t a, uintptr_t b, uintptr_t c)
{
    vf_suit_end(self, a, b, c, _ReturnAddress());
}

void sh_vanilla_suit_install(const sig_result *results, size_t count)
{
    if (vf_suit_bind(results, count)) {
        void *target = sig_pointer(results, count, "VfSuitDestroy");
        suits.destroy = (suit_destroy_fn)hook_prepare(target, vf_suit_destroy, 15);
        if (suits.destroy && hook_commit(suits.destroy) == B2_PATCH_OK) return;
    }
    backend_log("VANILLA_FIXES: suit cleanup unavailable");
}
#endif
