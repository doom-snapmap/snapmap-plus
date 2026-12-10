#include <windows.h>
#include <malloc.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "../../script_handles.h"
#include "script_wound_spheres.h"

typedef struct wound_rule {
    struct wound_rule *next;
    void *wound;
    int active;
    char name[];
} wound_rule;

typedef struct actor_rules {
    struct actor_rules *next;
    void *owner;
    uint32_t id;
    wound_rule *rules;
    uint8_t *source, *filtered;
    size_t size;
    int active;
} actor_rules;

typedef struct sphere_bucket {
    SRWLOCK lock;
    actor_rules *actors;
    volatile LONG active;
} sphere_bucket;

static sphere_bucket buckets[64];

static sphere_bucket *bucket_for(uint32_t id) { return &buckets[id % 64]; }

static actor_rules *find_actor(sphere_bucket *bucket, uint32_t id)
{
    actor_rules *actor;
    for (actor = bucket->actors; actor; actor = actor->next)
        if (actor->id == id) return actor;
    return NULL;
}

int sh_wound_sphere_rule(void *owner, uint32_t id, void *wound, const char *group)
{
    sphere_bucket *bucket = bucket_for(id);
    actor_rules *actor;
    wound_rule *rule;
    size_t length;
    int stored = 0;
    if (!owner || !wound || !group || !*group || id == SH_SCRIPT_SPAWN_ID_NONE || id == SH_SCRIPT_SPAWN_ID_WORLD)
        return 0;
    length = strlen(group) + 1;
    AcquireSRWLockExclusive(&bucket->lock);
    actor = find_actor(bucket, id);
    if (!actor) {
        actor = calloc(1, sizeof *actor);
        if (!actor) goto done;
        actor->id = id;
        actor->owner = owner;
        actor->next = bucket->actors;
        bucket->actors = actor;
    }
    if (actor->owner != owner) goto done;
    for (rule = actor->rules; rule; rule = rule->next)
        if (rule->wound == wound && !strcmp(rule->name, group)) { stored = 1; goto done; }
    rule = malloc(sizeof *rule + length);
    if (!rule) goto done;
    rule->wound = wound;
    rule->active = 0;
    memcpy(rule->name, group, length);
    rule->next = actor->rules;
    actor->rules = rule;
    stored = 1;
done:
    ReleaseSRWLockExclusive(&bucket->lock);
    return stored;
}

void sh_wound_sphere_accept(void *owner, uint32_t id, void *wound)
{
    sphere_bucket *bucket = bucket_for(id);
    actor_rules *actor;
    wound_rule *rule;
    AcquireSRWLockExclusive(&bucket->lock);
    actor = find_actor(bucket, id);
    if (actor && actor->owner == owner) {
        for (rule = actor->rules; rule; rule = rule->next) {
            if (rule->wound != wound || rule->active) continue;
            rule->active = 1;
            actor->size = 0;
            if (!actor->active) {
                actor->active = 1;
                InterlockedIncrement(&bucket->active);
            }
        }
    }
    ReleaseSRWLockExclusive(&bucket->lock);
}

void sh_wound_sphere_remove(uint32_t id)
{
    size_t first = id == SH_SCRIPT_SPAWN_ID_NONE ? 0 : id % 64;
    size_t end = id == SH_SCRIPT_SPAWN_ID_NONE ? 64 : first + 1;
    for (size_t i = first; i < end; ++i) {
        sphere_bucket *bucket = &buckets[i];
        actor_rules **link, *actor;
        AcquireSRWLockExclusive(&bucket->lock);
        for (link = &bucket->actors; (actor = *link) != NULL; ) {
            if (id != SH_SCRIPT_SPAWN_ID_NONE && actor->id != id) { link = &actor->next; continue; }
            *link = actor->next;
            while (actor->rules) {
                wound_rule *rule = actor->rules;
                actor->rules = rule->next;
                free(rule);
            }
            if (actor->active) InterlockedDecrement(&bucket->active);
            free(actor->source);
            _aligned_free(actor->filtered);
            free(actor);
        }
        ReleaseSRWLockExclusive(&bucket->lock);
    }
}

void sh_wound_spheres_close(void) { sh_wound_sphere_remove(SH_SCRIPT_SPAWN_ID_NONE); }

static uint16_t read16(const uint8_t *p) { uint16_t n; memcpy(&n, p, sizeof n); return n; }
static uint32_t read32(const uint8_t *p) { uint32_t n; memcpy(&n, p, sizeof n); return n; }

static int build_view(actor_rules *actor, const uint8_t *shape, size_t size)
{
    size_t count, padded, contents, indices, strings, i;
    uint8_t *original, *filtered;
    if (size < 0x40) return 0;
    /* The native sphere resource stores padded contents and one group-name offset per real sphere. */
    count = read16(shape + 0x26);
    padded = (count + 3) & ~(size_t)3;
    contents = read16(shape + 0x34);
    indices = read16(shape + 0x36);
    strings = read16(shape + 0x38);
    if (!count || contents < 0x40 || contents + padded * 4 > indices ||
        indices + count * 4 > strings || strings >= size) return 0;
    original = malloc(size);
    filtered = _aligned_malloc(size, 16);
    if (!original || !filtered) { free(original); _aligned_free(filtered); return 0; }
    memcpy(original, shape, size);
    memcpy(filtered, shape, size);
    for (i = 0; i < count; ++i) {
        size_t name = read32(shape + indices + i * 4);
        wound_rule *rule;
        if (name >= size - strings || !memchr(shape + strings + name, 0, size - strings - name)) {
            free(original); _aligned_free(filtered); return 0;
        }
        for (rule = actor->rules; rule; rule = rule->next)
            if (rule->active && !strcmp((const char *)shape + strings + name, rule->name)) {
                size_t lanes = i + 1 == count ? padded - i : 1;
                memset(filtered + contents + i * 4, 0, lanes * 4);
                break;
            }
    }
    free(actor->source);
    _aligned_free(actor->filtered);
    actor->source = original;
    actor->filtered = filtered;
    actor->size = size;
    return 1;
}

const void *sh_wound_sphere_borrow(uint32_t id, const void *geometry, sh_wound_sphere_lease *lease)
{
    sphere_bucket *bucket = bucket_for(id);
    actor_rules *actor;
    size_t size;
    lease->bucket = NULL;
    lease->exclusive = 0;
    if (!geometry || !ReadAcquire(&bucket->active)) return geometry;
    AcquireSRWLockShared(&bucket->lock);
    actor = find_actor(bucket, id);
    if (!actor || !actor->active) { ReleaseSRWLockShared(&bucket->lock); return geometry; }
    size = read32(geometry);
    if (actor->size && actor->size == size && !memcmp(actor->source, geometry, size)) {
        lease->bucket = bucket;
        return actor->filtered;
    }
    ReleaseSRWLockShared(&bucket->lock);
    AcquireSRWLockExclusive(&bucket->lock);
    actor = find_actor(bucket, id);
    if (actor && actor->active && build_view(actor, geometry, size)) {
        lease->bucket = bucket;
        lease->exclusive = 1;
        return actor->filtered;
    }
    ReleaseSRWLockExclusive(&bucket->lock);
    return geometry;
}

void sh_wound_sphere_return(sh_wound_sphere_lease *lease)
{
    sphere_bucket *bucket = lease->bucket;
    if (!bucket) return;
    if (lease->exclusive) ReleaseSRWLockExclusive(&bucket->lock);
    else ReleaseSRWLockShared(&bucket->lock);
    lease->bucket = NULL;
}
