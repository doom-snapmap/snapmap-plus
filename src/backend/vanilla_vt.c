/* Physical texture cache reset replaces its two per-queue sort jobs. */
#include "vanilla_world.h"
#include "vanilla_fixes.h"
#include <windows.h>
#ifndef SH_VANILLA_WORLD_TEST
#include <intrin.h>
#include "backend_log.h"
#include "hook.h"
#endif

typedef struct vf_page_queue {
    int first, last, mask, padding;
    void *pages;
    volatile LONG complete;
    int reserved;
    uint8_t *job;
} vf_page_queue;
C_ASSERT(sizeof(vf_page_queue) == 0x28);
C_ASSERT(offsetof(vf_page_queue, job) == 0x20);
typedef void (*vf_queue_init_fn)(vf_page_queue *, int);
typedef void (*vf_vt_free_fn)(void *, void *, int);
static struct {
    vf_queue_init_fn init;
    const void *caller[2];
    void **allocator;
} vt_jobs;

/* Only a completed job owned by this exact queue can reach this test.
 * Match the allocator's tag, normal heap, offset, size and both guards. */
static int vf_vt_job(const uint8_t *job)
{
    uint32_t tag, header, footer;
    uint64_t size;
    if (!job || ((uintptr_t)job & 15)) return 0;
    memcpy(&tag, job - 16, 4);
    memcpy(&size, job - 8, 8);
    if (tag != 0x00100027 || size != 72) return 0;
    memcpy(&header, job - 12, 4);
    memcpy(&footer, job + 72, 4);
    return header == footer;
}

static void vf_vt_reset(vf_page_queue *q, int capacity, const void *caller)
{
    uint8_t *old = NULL;
    void *allocator = NULL;
    if (sh_vanilla_fixes_enabled() && capacity > 0 &&
        (caller == vt_jobs.caller[0] || caller == vt_jobs.caller[1]) &&
        q->pages && q->job && q->pages != q->job && q->complete == 1) {
        /* The feedback worker writes complete as its last operation. Copy
         * that observation before native reset initializes the next job. */
        vf_page_queue *other = caller == vt_jobs.caller[0] ? q + 1 : q - 1;
        if (q->job != other->job && vf_vt_job(q->job)) {
            old = q->job;
            allocator = *vt_jobs.allocator;
        }
    }
    vt_jobs.init(q, capacity);
    if (old && allocator && allocator == *vt_jobs.allocator && q->mask == capacity - 1 &&
        q->complete == 1 && q->pages && q->pages != old && q->job != old && vf_vt_job(q->job)) {
        /* Mirror the pool destructor. The new job stays with DOOM. */
        vf_vt_free_fn release = (*(vf_vt_free_fn **)allocator)[2];
        if (release) release(allocator, old, 16);
    }
}

static void **vf_vt_manager(const uint8_t *at)
{
    int32_t delta;
    if (memcmp(at, "\x48\x8b\x0d", 3)) return NULL;
    memcpy(&delta, at + 3, 4);
    return (void **)(at + 7 + delta);
}

static int vf_vt_bind(const sig_result *results, size_t count)
{
    const uint8_t *pool = sig_pointer(results, count, "VfVtPoolInit");
    const uint8_t *init = sig_pointer(results, count, "VfVtQueueInit");
    if (!init || !pool || vf_call(pool, 0x24d) != init || vf_call(pool, 0x25c) != init ||
        memcmp(init + 0x29, "\xff\x50\x10", 3) ||
        memcmp(init + 0x75, "\x41\xb9\x27\x00\x00\x00", 6) ||
        memcmp(init + 0xb0, "\xff\x50\x08\x48\x89\x43\x20", 7)) return 0;
    vt_jobs.allocator = vf_vt_manager(init + 0x19);
    vt_jobs.caller[0] = pool + 0x252;
    vt_jobs.caller[1] = pool + 0x261;
    return vt_jobs.allocator && vf_vt_manager(init + 0x49) == vt_jobs.allocator &&
           vf_vt_manager(init + 0x95) == vt_jobs.allocator;
}

#ifndef SH_VANILLA_WORLD_TEST
static void vf_vt_init(vf_page_queue *q, int capacity)
{
    vf_vt_reset(q, capacity, _ReturnAddress());
}

void sh_vanilla_vt_install(const sig_result *results, size_t count)
{
    if (vf_vt_bind(results, count)) {
        void *target = sig_pointer(results, count, "VfVtQueueInit");
        vt_jobs.init = (vf_queue_init_fn)hook_prepare(target, vf_vt_init, 16);
        if (vt_jobs.init && hook_commit(vt_jobs.init) == B2_PATCH_OK) return;
    }
    backend_log("VANILLA_FIXES: texture queue cleanup unavailable");
}
#endif
