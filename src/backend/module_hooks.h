#pragma once
#include <windows.h>
#include "hook.h"
#include "signatures.h"
typedef unsigned char *module_ptr;
#define MD(type, base, off) (*(type *)((module_ptr)(base) + (off)))
typedef struct module_hook {
    const char *name;
    void *handler;
    size_t bytes;
} module_hook;
typedef void *(*module_prepare_fn)(void *, void *, size_t);
static int module_hook_group(module_prepare_fn prepare, const sig_result *r, size_t n, const module_hook *spec,
                             void **saved, int count)
{
    int i;
    for (i = 0; i < count; i++) {
        void *entry = sig_pointer(r, n, spec[i].name);
        if (!entry || !(saved[i] = prepare(entry, spec[i].handler, spec[i].bytes)))
            goto rollback;
    }
    for (i = 0; i < count; i++)
        if (hook_commit(saved[i]) != B2_PATCH_OK)
            goto rollback;
    return 1;
rollback:
    for (i = count - 1; i >= 0; i--)
        if (saved[i] && hook_unpatch(saved[i]))
            saved[i] = NULL;
    return 0;
}
