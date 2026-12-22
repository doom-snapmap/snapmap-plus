/* Work on detached JSON. Only a plain, single room consisting exclusively of
 * generated, unconnected caps can be replaced by a new native fragment. */
#include "module_slots.h"
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#define AT(t, p, k) (*(t *)((unsigned char *)(p) + (k)))
int sh_module_slots_prefix(const int *counts, int n, int *keys)
{
    if (n < 0 || !keys || (!counts && n))
        return 0;
    keys[0] = 0;
    for (int i = 0; i < n; i++) {
        if (counts[i] < 0 || counts[i] > INT_MAX - keys[i])
            return 0;
        keys[i + 1] = keys[i] + counts[i];
    }
    return 1;
}
static int member(const void *pal, void *def)
{
    if (!def)
        return 0;
    if (!pal)
        return 1;
    int n = AT(int, pal, 0x18);
    unsigned char *rows = AT(unsigned char *, pal, 0x10);
    for (int i = 0; rows && n <= 100000 && i < n; i++)
        if (AT(void *, rows, i * 0x6f0) == def)
            return 1;
    return 0;
}
int sh_module_slots_caps(const void *record, const void *palette)
{
    __try {
        unsigned char *w = AT(unsigned char *, record, 0), *d = AT(unsigned char *, w, 0),
                      *info = AT(unsigned char *, w, 0x80);
        if (!info || !d)
            return 0;
        int n = AT(int, d, 0xf0), over = AT(int, info, 0x1e0);
        if (n < 0 || n > 65535 || over < 0)
            return 0;
        for (int i = 0; i < n; i++) {
            unsigned char *entry = i < over ? AT(unsigned char *, info, 0x1d8) + i * 32 : info + 0x1b8;
            unsigned char *caps = AT(unsigned char *, entry, 0x18);
            int count = AT(int, caps, 0x70);
            void **defs = AT(void **, caps, 0x68), **doors = AT(void **, caps, 0x80);
            if (count <= 0 || count > 65535 || !defs || !doors || AT(int, caps, 0x88) < 1 || !*doors)
                return 0;
            for (int j = 0; j < count; j++)
                if (!member(palette, defs[j]))
                    return 0;
        }
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}
static int number(const mpj *v)
{
    if (!mpj_is_num(v) || !mpj_is_plain_int(v->text, v->len))
        return -2;
    long long a = mpj_int(v);
    return a >= -1 && a < INT_MAX ? (int)a : -2;
}
static int array(const mpj *a) { return a && a->type == MPJ_ARR; }
static int can_replace(const mpj *map, const mpj *entities, const mpj *doors, const mpj *frames)
{
    if (entities->n != doors->n)
        return 0;
    for (int i = 0; i < doors->n; i++) {
        const mpj *def = mpj_get(entities->items[i], "entityDef");
        if (number(frames->items[i]) != -1 || !mpj_str_is(mpj_get(def, "className"), "idSnapMapCapEntity"))
            return 0;
    }
    const mpj *wires = mpj_get(mpj_get(map, "targets"), "connections");
    if (!array(wires) || wires->n)
        return 0;
    for (int i = 0; i < 2; i++) {
        const mpj *v = mpj_get(mpj_get(mpj_get(map, "references"), i ? "entityEntRefs" : "entityVarRefs"), "values");
        if (!array(v))
            return 0;
        for (int j = 0; j < v->n; j++)
            if (number(v->items[j]) != -1)
                return 0;
    }
    return 1;
}
typedef struct slot_id {
    int owner, used;
    const mpj *entity;
} slot_id;
int sh_module_slots_check(const mpj *map, sh_module_count_fn resolve, void *ctx, int *repair)
{
    mpj *instances = mpj_get(map, "instances"), *ents = mpj_get(map, "entities"), *dac = mpj_get(map, "doorsAndCaps");
    mpj *doors = mpj_get(dac, "portalDoors"), *frames = mpj_get(dac, "portalFrames"),
        *ie = mpj_get(map, "instanceEntities");
    mpj *keys = mpj_get(ie, "keyValues"), *vals = mpj_get(ie, "values");
    int ok = 0, hi = 0, owner = -1, mismatch = 0, *counts = NULL, *prefix = NULL;
    slot_id *ids = NULL;
    if (repair)
        *repair = 0;
    if (!array(instances) || !array(ents) || !array(doors) || !array(frames) || doors->n != frames->n || !array(keys) ||
        !array(vals) || instances->n > 65535 || keys->n != instances->n + 2 || number(keys->items[0]) ||
        number(keys->items[keys->n - 1]) != vals->n)
        return 0;
    int n = instances->n;
    prefix = calloc(n + 1, sizeof(int));
    counts = calloc(n + 1, sizeof(int));
    if (!prefix || !counts)
        goto done;
    for (int i = 0; i < n; i++) {
        mpj *record = instances->items[i], *name = mpj_get(record, "moduleName");
        if (!name || name->type != MPJ_STR || !name->len || name->len >= 512 || strlen(name->text) != name->len)
            goto done;
        for (int j = 0; j < 3; j++) {
            const mpj *v = mpj_get(mpj_get(record, "origin"), j == 0 ? "x" : j == 1 ? "y" : "z");
            if (v && (!mpj_is_num(v) || !isfinite((float)mpj_num(v))))
                goto done;
        }
        if (resolve && (counts[i] = resolve(name->text, ctx)) < 0)
            goto done;
    }
    if (!sh_module_slots_prefix(counts, n, prefix))
        goto done;
    for (int i = 0; i < ents->n; i++) {
        int id = number(mpj_get(ents->items[i], "uniqueId"));
        if (id < 0 || id >= 1048576)
            goto done;
        if (id >= hi)
            hi = id + 1;
    }
    ids = calloc(hi + 1, sizeof *ids);
    if (!ids)
        goto done;
    for (int i = 0; i < ents->n; i++) {
        int id = number(mpj_get(ents->items[i], "uniqueId"));
        if (ids[id].entity)
            goto done;
        ids[id].entity = ents->items[i];
        ids[id].owner = -1;
    }
    for (int i = 0; i <= n; i++) {
        int a = number(keys->items[i]), b = number(keys->items[i + 1]);
        if (a < 0 || a > b || b > vals->n)
            goto done;
        for (int k = a; k < b; k++) {
            int id = number(vals->items[k]);
            if (id < 0 || id >= hi || !ids[id].entity || ids[id].owner != -1)
                goto done;
            ids[id].owner = i;
        }
    }
    for (int i = 0; i < doors->n; i++) {
        int d = number(doors->items[i]), f = number(frames->items[i]);
        if (d < 0 || d >= hi || !ids[d].entity || ids[d].used++ || ids[d].owner < 0 || ids[d].owner >= n ||
            ids[d].owner < owner)
            goto done;
        owner = ids[d].owner;
        if (f != -1 && (f < 0 || f >= hi || !ids[f].entity || ids[f].used++ || ids[f].owner != owner))
            goto done;
        if (resolve && (i < prefix[owner] || i >= prefix[owner + 1]))
            mismatch = 1;
    }
    if (resolve && (mismatch || doors->n != prefix[n])) {
        if (repair && n == 1 && can_replace(map, ents, doors, frames))
            *repair = 1;
        goto done;
    }
    ok = 1;
done:
    free(prefix);
    free(counts);
    free(ids);
    return ok;
}
int sh_module_slots_prepare(const char *json, size_t len, sh_module_count_fn resolve, sh_module_generate_fn generate,
                            void *ctx, char **fixed)
{
    mpj *map = mpj_parse(json, len);
    int repair = 0;
    *fixed = NULL;
    int ok = sh_module_slots_check(map, resolve, ctx, &repair);
    if (!ok && repair && generate) {
        mpj *inst = mpj_get(map, "instances")->items[0];
        mpj *fresh = generate(inst, ctx), *list = mpj_get(fresh, "instances");
        if (array(list) && list->n == 1) {
            mpj_free(list->items[0]);
            list->items[0] = mpj_clone(inst);
            if (list->items[0] && sh_module_slots_check(fresh, resolve, ctx, NULL)) {
                const char *keep[] = {"entities", "doorsAndCaps", "instanceEntities", "references", "targets"};
                int i = 0;
                for (; i < 5; i++)
                    if (!mpj_set(map, keep[i], mpj_clone(mpj_get(fresh, keep[i]))))
                        break;
                if (i == 5 && sh_module_slots_check(map, resolve, ctx, NULL))
                    ok = (*fixed = mpj_dump(map, NULL)) != NULL;
            }
        }
        mpj_free(fresh);
    }
    mpj_free(map);
    return ok;
}
