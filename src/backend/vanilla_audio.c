/* Finish cancelled emitters while their world and completion lists still exist. */
#include "vanilla_world.h"
#include "vanilla_fixes.h"
#include <windows.h>
#include <intrin.h>
#include <stdio.h>
#ifndef SH_VANILLA_WORLD_TEST
#include "hook.h"
#include "backend_log.h"
#endif

typedef unsigned char *sound_ptr;
typedef struct sound_list {
    sound_ptr *items;
    int count, capacity;
} sound_list;
typedef void (*sound_op)(void *);
typedef unsigned char (*sound_held)(void *, unsigned char);
typedef void (*sound_free)(void *, size_t);
static struct {
    const void *type, *caller;
    const volatile DWORD *worker;
    sound_op cleanup, tick, destroy;
    sound_held held;
    sound_free release;
} sounds;
enum {
    SW_ACTIVE = 0x1f70, SW_PENDING = 0x1f88, SW_LOG = 0x1fc0,
    EM_COOKIE_BASE = 0x3a0, EM_COOKIE_SIZE = 0x40, EM_COOKIE_COUNT = 64,
    EM_OWNER = 0x15b0, EM_LIST_A = 0x15c0, EM_LIST_B = 0x17d8,
    EM_DONE = 0x1d00, EM_HEAD = 0x1f00, EM_TAIL = 0x1f80
};

static int vf_sound_list_ok(const sound_list *l)
{
    return l->count >= 0 && l->count <= l->capacity && (!l->count || l->items);
}

static uint64_t vf_cookie_bit(sound_ptr s, sound_ptr p)
{
    uintptr_t off = (uintptr_t)p - (uintptr_t)(s + EM_COOKIE_BASE);
    if (off >= EM_COOKIE_SIZE * EM_COOKIE_COUNT || off % EM_COOKIE_SIZE) return 0;
    return UINT64_C(1) << (off / EM_COOKIE_SIZE);
}

/* Native stop enqueues the outstanding cookies, then cancels callbacks.
 * Accept only a closed set of inline cookies without external callbacks.
 * Natural completion can have enqueued a cookie before stop did. Deliver
 * each exactly once, leaving the producer's cursor and all counts alone. */
static int vf_sound_complete(sound_ptr s)
{
    const sound_list *lists[2] = {
        (sound_list *)(s + EM_LIST_A), (sound_list *)(s + EM_LIST_B)
    };
    sound_ptr *ring = (sound_ptr *)(s + EM_DONE);
    sound_ptr unique[EM_COOKIE_COUNT];
    unsigned head = *(unsigned *)(s + EM_HEAD), tail = *(unsigned *)(s + EM_TAIL);
    uint64_t expected = 0, found = 0;
    unsigned i, n = 0;
    int k, j;
    if (head >= EM_COOKIE_COUNT || tail >= EM_COOKIE_COUNT ||
        *(unsigned *)(s + 0x200) || *(unsigned short *)(s + 0x2142) == 2 ||
        *(sound_ptr *)(s + EM_OWNER) != s) return 0;
    for (k = 0; k < 2; ++k) {
        const sound_list *l = lists[k];
        if (!vf_sound_list_ok(l) || l->capacity != EM_COOKIE_COUNT ||
            l->items != (sound_ptr *)((sound_ptr)l + 0x18)) return 0;
        for (j = 0; j < l->count; ++j) {
            sound_ptr p = l->items[j];
            uint64_t bit = vf_cookie_bit(s, p);
            if (!bit || (expected & bit) || *(void **)(p + 0x30)) return 0;
            expected |= bit;
        }
    }
    for (i = head; i != tail; i = (i + 1) % EM_COOKIE_COUNT) {
        uint64_t bit = vf_cookie_bit(s, ring[i]);
        if (!(expected & bit)) return 0;
        if (!(found & bit)) unique[n++] = ring[i];
        found |= bit;
    }
    if (found != expected) return 0;
    if (n) {
        unsigned start = (tail + EM_COOKIE_COUNT - n) % EM_COOKIE_COUNT;
        if (start != head) {
            for (i = 0; i < n; ++i) ring[(start+i) % EM_COOKIE_COUNT] = unique[i];
            *(unsigned *)(s + EM_HEAD) = start;
        }
        sounds.tick(s);
    }
    return *(unsigned *)(s + EM_HEAD) == tail && *(unsigned *)(s + EM_TAIL) == tail &&
           !*(unsigned *)(s + 0x200) && !lists[0]->count && !lists[1]->count &&
           !sounds.held(s, 1);
}

static int vf_sound_world(sound_ptr log, const void *caller)
{
    sound_ptr w;
    sound_list *active, *pending;
    int i, j, count = 0;
    if (!log || caller != sounds.caller || !sh_vanilla_fixes_enabled() ||
        !sounds.worker || GetCurrentThreadId() == *sounds.worker) return 0;
    w = log - SW_LOG;
    active = (sound_list *)(w + SW_ACTIVE);
    pending = (sound_list *)(w + SW_PENDING);
    if (*(void **)w != sounds.type || !vf_sound_list_ok(active) ||
        !vf_sound_list_ok(pending) || !pending->count || active->items == pending->items) return 0;
    for (i = 0; i < active->count; ++i) if (active->items[i]) return 0;
    for (i = 0; i < pending->count; ++i) {
        sound_ptr s = pending->items[i];
        if (!s || *(sound_ptr *)s != w) return 0;
        for (j = 0; j < i; ++j) if (pending->items[j] == s) return 0;
    }
    for (i = 0; i < pending->count; ++i) {
        sound_ptr s = pending->items[i];
        if (!vf_sound_complete(s)) continue;
        pending->items[i] = NULL;
        sounds.destroy(s);
        sounds.release(s, 0x2200);
        ++count;
    }
    return count;
}

static int vf_sound_bind(const sig_result *results, size_t count)
{
    const uint8_t *world = sig_pointer(results, count, "VfAudioDestroy");
    const uint8_t *end = sig_pointer(results, count, "VfAudioRetire");
    const uint8_t *update = sig_pointer(results, count, "VfAudioUpdate");
    const uint8_t *log = sig_pointer(results, count, "VfAudioLogCleanup");
    const uint8_t *cancel, *worker;
    int32_t delta;
    if (!world || !end || !update || !log || vf_call(world, 0xf8) != end ||
        vf_call(update, 0x263) != end || vf_call(world, 0x17e) != log ||
        vf_call(update, 0x605) != vf_call(end, 0xf2) ||
        vf_call(update, 0x618) != vf_call(end, 0x171) ||
        vf_call(update, 0x625) != vf_call(end, 0x17e) ||
        memcmp(update + 0x61d, "\xba\x00\x22\x00\x00", 5)) return 0;
    /* Cancellation waits for in-flight callbacks except on Wwise's own thread. */
    cancel = vf_call(end, 0x54);
    if (!cancel || cancel[12] != 0x0f || cancel[13] != 0x85) return 0;
    memcpy(&delta, cancel + 14, sizeof delta);
    worker = cancel + 18 + delta + 0x74;
    if (worker[0] != 0x8b || worker[1] != 0x1d) return 0;
    memcpy(&delta, worker + 2, sizeof delta);
    sounds.worker = (const volatile DWORD *)(worker + 6 + delta);
    sounds.type = vf_vtable(world, 0x21, 0);
    sounds.caller = world + 0x183;
    sounds.tick = (sound_op)vf_call(update, 0x611);
    sounds.held = (sound_held)vf_call(update, 0x605);
    sounds.destroy = (sound_op)vf_call(update, 0x618);
    sounds.release = (sound_free)vf_call(update, 0x625);
    return sounds.type && sounds.tick && sounds.held && sounds.destroy && sounds.release;
}

#ifndef SH_VANILLA_WORLD_TEST
static void vf_audio_log(void *log)
{
    int released = vf_sound_world(log, _ReturnAddress());
    if (released) {
        char line[92];
        _snprintf_s(line, sizeof line, _TRUNCATE, "VANILLA_FIXES: retired %d deferred sounds", released);
        backend_log(line);
    }
    sounds.cleanup(log);
}

void sh_vanilla_audio_install(const sig_result *results, size_t count)
{
    if (vf_sound_bind(results, count)) {
        void *target = sig_pointer(results, count, "VfAudioLogCleanup");
        sounds.cleanup = (sound_op)hook_prepare(target, vf_audio_log, 15);
        if (sounds.cleanup && hook_commit(sounds.cleanup) == B2_PATCH_OK) return;
    }
    backend_log("VANILLA_FIXES: deferred audio cleanup unavailable");
}
#endif
