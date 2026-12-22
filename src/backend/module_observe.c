/* Copy receipts while Play still holds the wrappers. A reader never touches
 * an engine address. A render request alone does not establish visibility. */
#include "module_observe.h"
#include "module_hooks.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct receipt {
    int view, stock, custom, groups, build, instances, active, collision, floor, problems, models;
    char last[512], render[640];
} receipt;
static receipt current;
static SRWLOCK lock = SRWLOCK_INIT;
static void *original[2];
void sh_module_observe_picker(int view, int stock, int custom, int groups)
{
    AcquireSRWLockExclusive(&lock);
    current.view = view;
    current.stock = stock;
    current.custom = custom;
    current.groups = groups;
    ReleaseSRWLockExclusive(&lock);
}
static void copy_name(char *out, size_t cap, const char *s)
{
    size_t i = 0;
    for (; s && s[i] && i + 1 < cap; i++)
        out[i] = strchr("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789./_-", s[i]) ? s[i] : '_';
    out[i] = 0;
}
static void observe(module_ptr map, module_ptr problems, int render)
{
    receipt local = {0};
    __try {
        module_ptr records = MD(module_ptr, map, 0x750);
        int n = MD(int, map, 0x758);
        if (!records || n < 0 || n > 65535)
            return;
        if (problems)
            local.problems = MD(int, problems, 8);
        for (int i = 0; i < n; i++) {
            module_ptr rec = records + i * 0x98, w = MD(module_ptr, rec, 0), decl = w ? MD(module_ptr, w, 0) : NULL;
            const char *name = decl ? MD(char *, decl, 8) : NULL;
            if (!name || _strnicmp(name, "maps/modules/mods/", 18))
                continue;
            local.instances++;
            copy_name(local.last, sizeof local.last, name);
            if (!rec[0x30])
                continue;
            local.active++;
            if (MD(void *, w, 0x68))
                local.collision++;
            if (MD(void *, w, 0x70))
                local.floor++;
            const char *model = MD(char *, w, 0x18);
            if (model && *model) {
                local.models++;
                copy_name(local.render, sizeof local.render, model);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    AcquireSRWLockExclusive(&lock);
    if (!render) {
        current.build++;
        current.instances = local.instances;
        current.active = local.active;
        current.collision = local.collision;
        current.floor = local.floor;
        current.problems = local.problems;
        memcpy(current.last, local.last, sizeof current.last);
        current.models = 0;
        current.render[0] = 0;
    } else {
        current.models = local.models;
        memcpy(current.render, local.render, sizeof current.render);
    }
    ReleaseSRWLockExclusive(&lock);
}
typedef void *(*observe_fn)(module_ptr, module_ptr, void *, void *);
static void *precache(module_ptr map, module_ptr problems, void *a, void *b)
{
    void *result = ((observe_fn)original[0])(map, problems, a, b);
    observe(map, problems, 0);
    return result;
}
static void *render(module_ptr map, module_ptr data, void *a, void *b)
{
    void *result = ((observe_fn)original[1])(map, data, a, b);
    observe(map, NULL, 1);
    return result;
}
char *sh_module_observe_snapshot(void)
{
    receipt s;
    char *out = malloc(2048);
    if (!out)
        return NULL;
    AcquireSRWLockShared(&lock);
    s = current;
    ReleaseSRWLockShared(&lock);
    snprintf(out, 2048,
             "{\"view\":%d,\"stock\":%d,\"custom\":%d,\"groups\":%d,\"build\":%d,\"instances\":%d,"
             "\"active\":%d,\"worldCollision\":%d,\"floorCollision\":%d,\"problems\":%d,\"renderRequests\":%d,"
             "\"lastModule\":\"%s\",\"lastModel\":\"%s\"}",
             s.view, s.stock, s.custom, s.groups, s.build, s.instances, s.active, s.collision, s.floor, s.problems,
             s.models, s.last, s.render);
    return out;
}
static void *prepare_site(void *entry, void *fn, size_t length) { return hook_prepare(entry, fn, length); }
int sh_module_observe_install(const sig_result *r, size_t n)
{
    const module_hook spec[] = {{"ModuleBlueprintInspectCollision", precache, 20},
                                {"ModuleBlueprintInspectRender", render, 14}};
    return module_hook_group(prepare_site, r, n, spec, original, 2);
}
