/* IK rigs can outlive the clip world's last deferred deletion pass. */
#include "vanilla_world.h"
#include "vanilla_fixes.h"
#include <windows.h>
#ifndef SH_VANILLA_WORLD_TEST
#include "backend_log.h"
#include "hook.h"
#endif

typedef struct ik_slot {
    uint8_t *clip;
    uint8_t data[0x48];
} ik_slot;
typedef struct ik_table {
    void *world;
    ik_slot slots[8];
    uint64_t tail;
} ik_table;
C_ASSERT(sizeof(ik_table) == 0x290);

typedef struct ik_record {
    ik_table *table;
    void *world;
    struct ik_record *next;
} ik_record;
static struct {
    SRWLOCK lock;
    ik_record *tables;
    ik_table *(*create)(void *);
    void (*end)(ik_table *);
    void (*remove)(ik_table *, unsigned);
    void (*shutdown)(void *);
} ik;

static ik_table *ik_create(void *world)
{
    ik_table *table = ik.create(world);
    ik_record *record;
    if (!table || !world || table->world != world || !sh_vanilla_fixes_enabled()) return table;
    record = HeapAlloc(GetProcessHeap(), 0, sizeof *record);
    if (record) {
        record->table = table;
        record->world = world;
        AcquireSRWLockExclusive(&ik.lock);
        record->next = ik.tables;
        ik.tables = record;
        ReleaseSRWLockExclusive(&ik.lock);
    }
    return table;
}

static void ik_end(ik_table *table)
{
    ik_record **link, *record;
    AcquireSRWLockExclusive(&ik.lock);
    for (link = &ik.tables; *link && (*link)->table != table; link = &(*link)->next) {}
    record = *link;
    if (record) *link = record->next;
    ReleaseSRWLockExclusive(&ik.lock);
    if (record) HeapFree(GetProcessHeap(), 0, record);
    ik.end(table);
}

/* The native slot remover queues the model and zeros the slot. Keep the
 * table alive through that operation. The ordinary drain still owns every
 * deletion, including trace-cache references needed by the destructor. */
static void ik_shutdown(void *world)
{
    if (sh_vanilla_fixes_enabled()) {
        AcquireSRWLockShared(&ik.lock);
        __try {
            for (ik_record *r = ik.tables; r; r = r->next) {
                if (r->world != world || r->table->world != world) continue;
                for (unsigned i = 0; i < 8; ++i) {
                    uint8_t *clip = r->table->slots[i].clip;
                    if (clip && !clip[9] && *(void **)(clip + 0x70) == world)
                        ik.remove(r->table, i);
                }
            }
        } __finally {
            ReleaseSRWLockShared(&ik.lock);
        }
    }
    ik.shutdown(world);
}

static int vf_ik_bind(const sig_result *results, size_t count)
{
    const uint8_t *shutdown = sig_pointer(results, count, "VfClipShutdown");
    const uint8_t *drain = sig_pointer(results, count, "VfClipDrain");
    ik.remove = (void (*)(ik_table *, unsigned))sig_pointer(results, count, "VfIkRemove");
    return ik.remove && drain && vf_call(shutdown, 13) == drain &&
        sig_pointer(results, count, "VfIkCreate") && sig_pointer(results, count, "VfIkDestroy");
}

#ifndef SH_VANILLA_WORLD_TEST
void sh_vanilla_ik_install(const sig_result *results, size_t count)
{
    if (vf_ik_bind(results, count)) {
        void *end = sig_pointer(results, count, "VfIkDestroy");
        void *shutdown = sig_pointer(results, count, "VfClipShutdown");
        void *create = sig_pointer(results, count, "VfIkCreate");
        /* Begin collecting only once both exits have installed. */
        ik.end = (void (*)(ik_table *))hook_prepare(end, ik_end, 15);
        if (ik.end && hook_commit(ik.end) == B2_PATCH_OK) {
            ik.shutdown = (void (*)(void *))hook_prepare_relative_call(shutdown, ik_shutdown, 18, 13);
            if (ik.shutdown && hook_commit(ik.shutdown) == B2_PATCH_OK) {
                ik.create = (ik_table *(*)(void *))hook_prepare(create, ik_create, 18);
                if (ik.create && hook_commit(ik.create) == B2_PATCH_OK) return;
            }
        }
    }
    backend_log("VANILLA_FIXES: rig clip cleanup unavailable");
}
#endif
