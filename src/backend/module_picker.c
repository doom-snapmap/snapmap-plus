/* Blueprint owns P and all stock wrappers. Only lend copied descriptors to
 * the widget between rebuild and reset. No map roots are registered here. */
#include "module_picker.h"
#include "module_hooks.h"
#include "module_catalog.h"
#include "module_slots.h"
#include "module_observe.h"
#include "module_height.h"
#include "grid_room_native.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
typedef void (*mode_fn)(module_ptr, module_ptr, module_ptr);
typedef void (*rebuild_fn)(module_ptr, module_ptr, int);
typedef void (*palette_fn)(module_ptr);
typedef struct choice {
    sh_module_row item;
    module_ptr record;
    int key;
} choice;
typedef struct projection {
    module_ptr palette, records, labels, *bounds;
    unsigned char saved[0x60];
    DWORD owner;
    int labels_used, first, total;
    choice *choices;
} projection;
static projection shown;
/* Native palette rebuilds also run outside Blueprint Add. Only the
 * active Add widget borrows a projection containing all custom rooms. */
static module_ptr add_mode;
/* The active widget outlives an empty projection (last mod disabled).
 * Keep enough context to lend it new descriptors after a later enable. */
static struct {
    module_ptr editor, mode;
    int view;
    uint64_t publication;
} picker;
static void *original[6];
static __declspec(thread) int busy;
static int *restricted;
static void release(projection *p)
{
    for (int i = 0; i < p->labels_used; i++)
        free(MD(char *, p->labels + i * 48, 16));
    free(p->bounds);
    free(p->records);
    free(p->labels);
    free(p->choices);
    memset(p, 0, sizeof *p);
}
void sh_module_picker_detach(void)
{
    memset(&picker, 0, sizeof picker);
    if (!shown.palette)
        return;
    memcpy(shown.palette + 8, shown.saved, sizeof shown.saved);
    sh_grid_native_stock(NULL, NULL, 0);
    release(&shown);
    sh_module_observe_picker(-1, 0, 0, 0);
}
/* A direct map or prefab load can enter the converter without going
 * through Leave. Restore its full stock array before any native sort. */
int sh_module_picker_before_conversion(void)
{
    if (shown.palette && shown.owner != GetCurrentThreadId())
        return 0;
    sh_module_picker_detach();
    return 1;
}
static int compare(const void *a, const void *b)
{
    const choice *x = a, *y = b;
    int d = _stricmp(x->item.group, y->item.group);
    if (d)
        return d;
    if (x->key != y->key)
        return x->key < y->key ? -1 : 1;
    if (x->item.order != y->item.order)
        return x->item.order < y->item.order ? -1 : 1;
    d = _stricmp(x->item.title, y->item.title);
    return d ? d : _stricmp(x->item.name, y->item.name);
}
static int label(projection *p, module_ptr src, const char *name)
{
    module_ptr dst = p->labels + p->labels_used * 48;
    if (!name || strnlen(name, 4096) == 4096)
        return 0;
    if (src)
        memcpy(dst, src, 48);
    else if (p->labels_used)
        memcpy(dst, p->labels, 48);
    char *copy = _strdup(name);
    if (!copy)
        return 0;
    MD(char *, dst, 16) = copy;
    MD(int, dst, 8) = (int)strlen(copy);
    MD(int, dst, 12) = MD(int, dst, 8) + 1;
    p->labels_used++;
    return 1;
}
static int type_at(module_ptr w, int i)
{
    module_ptr card = MD(module_ptr, w, 0x80);
    module_ptr entries = MD(module_ptr, card, 0x1d8);
    if (i < MD(int, card, 0x1e0))
        return MD(int, entries, i * 32);
    return MD(int, card, 0x1b8);
}
static int compatible(module_ptr mode, module_ptr e, module_ptr w)
{
    int target = MD(int, mode, 0x14), local = MD(int, mode, 0x18);
    if (target == -1 || local == -1)
        return 1;
    module_ptr m = MD(module_ptr, e, 0x204c8);
    if (!m || target < 0 || target >= MD(int, m, 0x758))
        return 0;
    module_ptr dest = MD(module_ptr, MD(module_ptr, m, 0x750), target * 0x98);
    module_ptr a = MD(module_ptr, dest, 0), b = MD(module_ptr, w, 0);
    if (local < 0 || local >= MD(int, a, 0xf0))
        return 0;
    float *box = (float *)(MD(module_ptr, a, 0xe8) + local * 28);
    for (int j = 0; j < MD(int, b, 0xf0); j++) {
        float *other = (float *)(MD(module_ptr, b, 0xe8) + j * 28);
        if (type_at(dest, local) == type_at(w, j) && box[5] - box[2] == other[5] - other[2] &&
            box[3] - box[0] + box[4] - box[1] == other[3] - other[0] + other[4] - other[1])
            return 1;
    }
    return 0;
}
static int view_key(module_ptr w, int view)
{
    const int fields[] = {0x84, 0x80, 0, 0x8c, 0, 0x88, 0, 0x68, 0x230, 0x190};
    module_ptr d = MD(module_ptr, w, 0), card = MD(module_ptr, w, 0x80);
    if (view == 2)
        return MD(int, d, 0xf0);
    if (view == 4)
        return MD(int, d, 0x120);
    if (view == 6)
        return 0;
    return MD(int, card, fields[view]);
}
static void project(module_ptr mode, module_ptr e, int view, const char *remember)
{
    module_ptr p = e + 0x206c0, base = MD(module_ptr, p, 0x10), end = MD(module_ptr, p, 0x48),
               labels = MD(module_ptr, p, 0x50);
    module_ptr *bounds = MD(module_ptr *, p, 0x28);
    int n = MD(int, p, 0x18), groups = MD(int, p, 0x30) - 1, custom = 0, runs = 0;
    if (view < 0 || view >= 10 || *restricted || !base || n < 1 || n > 100000 || MD(module_ptr, p, 0x40) != base ||
        end != base + n * 0x98 || !bounds || groups < 1 || groups > n || !labels || MD(int, p, 0x58) != groups ||
        bounds[0] != base || bounds[groups] != end)
        return;
    for (int i = 0; i < groups; i++)
        if (bounds[i] >= bounds[i + 1] || bounds[i + 1] > end || (bounds[i] - base) % 0x98)
            return;
    projection tmp = {0};
    sh_module_row *rows = NULL;
    size_t count = sh_module_catalog(&rows);
    if (!count || count > 100000) {
        free(rows);
        return;
    }
    tmp.choices = calloc(count, sizeof *tmp.choices);
    if (!tmp.choices) {
        free(rows);
        return;
    }
    __try {
        for (size_t i = 0; i < count; i++) {
            if (*rows[i].reason)
                continue;
            module_ptr rec = sh_grid_native_find_module(rows[i].name);
            if (!rec || !sh_module_slots_caps(rec, e + 0x20660) || !sh_module_height_valid(rec))
                continue;
            module_ptr w = MD(module_ptr, rec, 0);
            if (!compatible(mode, e, w))
                continue;
            tmp.choices[custom++] = (choice){rows[i], rec, view_key(w, view)};
        }
        if (!custom)
            __leave;
        qsort(tmp.choices, custom, sizeof(choice), compare);
        for (int i = 0; i < custom; i++)
            if (!i || _stricmp(tmp.choices[i - 1].item.group, tmp.choices[i].item.group))
                runs++;
        if (groups + runs > 24) {
            for (int i = 0; i < custom; i++)
                strcpy_s(tmp.choices[i].item.group, 128, "*Custom");
            runs = 1;
            qsort(tmp.choices, custom, sizeof(choice), compare);
        }
        tmp.records = malloc((size_t)(n + custom) * 0x98);
        tmp.bounds = calloc(groups + runs + 1, sizeof(module_ptr));
        tmp.labels = calloc(groups + runs, 48);
        if (!tmp.records || !tmp.bounds || !tmp.labels)
            __leave;
        memcpy(tmp.records, base, n * 0x98);
        for (int i = 0; i < groups; i++) {
            tmp.bounds[i] = tmp.records + (bounds[i] - base);
            if (!label(&tmp, labels + i * 48, MD(char *, labels + i * 48, 16)))
                __leave;
        }
        int selected = MD(int, p, 8);
        if (selected < 0 || selected >= n)
            selected = 0;
        for (int i = 0; i < custom; i++) {
            choice *c = tmp.choices + i;
            module_ptr at = tmp.records + (n + i) * 0x98;
            memcpy(at, c->record, 0x98);
            if (!i || _stricmp(c[-1].item.group, c->item.group)) {
                tmp.bounds[tmp.labels_used] = at;
                if (!label(&tmp, NULL, c->item.group))
                    __leave;
            }
            if (remember && !_stricmp(remember, c->item.name))
                selected = n + i;
        }
        tmp.bounds[groups + runs] = tmp.records + (n + custom) * 0x98;
        tmp.palette = p;
        tmp.owner = GetCurrentThreadId();
        tmp.first = n;
        tmp.total = n + custom;
        memcpy(tmp.saved, p + 8, sizeof tmp.saved);
        sh_grid_native_stock(p, base, n);
        MD(int, p, 8) = selected;
        MD(module_ptr, p, 0x10) = MD(module_ptr, p, 0x40) = tmp.records;
        MD(int, p, 0x18) = MD(int, p, 0x1c) = tmp.total;
        MD(module_ptr *, p, 0x28) = tmp.bounds;
        MD(int, p, 0x30) = MD(int, p, 0x34) = groups + runs + 1;
        MD(module_ptr, p, 0x48) = tmp.bounds[groups + runs];
        MD(module_ptr, p, 0x50) = tmp.labels;
        MD(int, p, 0x58) = MD(int, p, 0x5c) = groups + runs;
        shown = tmp;
        memset(&tmp, 0, sizeof tmp);
        sh_module_observe_picker(view, n, custom, groups + runs);
    } __finally {
        free(rows);
        release(&tmp);
    }
}
static void enter(module_ptr mode, module_ptr b, module_ptr e)
{
    sh_module_picker_detach();
    add_mode = NULL;
    if (!e || MD(int, e, 0x206d8) <= 0)
        return;
    add_mode = mode;
    ((mode_fn)original[0])(mode, b, e);
}
static void present(module_ptr mode, module_ptr e, int view, int native_rebuild)
{
    char remember[512] = {0};
    if (shown.palette) {
        int i = MD(int, shown.palette, 8);
        if (i >= shown.first && i < shown.total)
            strcpy_s(remember, sizeof remember, shown.choices[i - shown.first].item.name);
        else if (!native_rebuild && i >= 0 && i < shown.first)
            memcpy(shown.saved, &i, sizeof i);
        sh_module_picker_detach();
    }
    if (native_rebuild)
        ((rebuild_fn)original[1])(mode, e, view);
    if (busy || mode != add_mode)
        return;
    busy++;
    picker.mode = mode;
    picker.editor = e;
    picker.view = view;
    picker.publication = sh_module_publication();
    __try {
        project(mode, e, view, remember);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        sh_module_picker_detach();
    }
    busy--;
}
static void rebuild(module_ptr mode, module_ptr e, int view)
{
    present(mode, e, view, 1);
}
static void leave(module_ptr mode, module_ptr b, module_ptr e)
{
    add_mode = NULL;
    sh_module_picker_detach();
    ((mode_fn)original[2])(mode, b, e);
}
static void reset(module_ptr p)
{
    if (p == shown.palette || (picker.editor && p == picker.editor + 0x206c0))
        sh_module_picker_detach();
    ((palette_fn)original[3])(p);
}
static void clear(module_ptr p)
{
    if (p == shown.palette || (picker.editor && p == picker.editor + 0x206c0))
        sh_module_picker_detach();
    ((palette_fn)original[4])(p);
}
static void update(module_ptr mode, module_ptr b, module_ptr e)
{
    /* Native selection is base + index * 0x98. Replace the borrowed array
     * before it can be read, even when the changed row wasn't selected.
     * Stock is already sorted and grouped for this view. */
    if (!busy && e && picker.editor == e && picker.mode == mode &&
        picker.publication != sh_module_publication())
        present(mode, e, picker.view, 0);
    if (shown.palette) {
        int i = MD(int, shown.palette, 8);
        if (i < 0 || i >= shown.total)
            MD(int, shown.palette, 8) = 0;
        else if (i >= shown.first) {
            const choice *c = shown.choices + i - shown.first;
            char hash[65];
            if (!sh_module_revision(c->item.name, hash) || strcmp(hash, c->item.revision))
                MD(int, shown.palette, 8) = 0;
        }
    }
    ((mode_fn)original[5])(mode, b, e);
}
static void *prepare_site(void *entry, void *fn, size_t length) { return hook_prepare(entry, fn, length); }
int sh_module_picker_install(const sig_result *r, size_t n)
{
    const module_hook hooks[] = {{"ModuleBlueprintEnter", enter, 14}, {"ModuleBlueprintRebuild", rebuild, 15},
                                 {"ModuleBlueprintLeave", leave, 15}, {"ModuleBlueprintReset", reset, 19},
                                 {"ModuleBlueprintClear", clear, 15}, {"ModuleBlueprintUpdate", update, 14}};
    module_ptr entry = sig_pointer(r, n, hooks[0].name);
    if (!entry || memcmp(entry + 0x38, "\x8b\x05", 2))
        return 0;
    restricted = (int *)(entry + 0x3e + MD(int, entry, 0x3a));
    return module_hook_group(prepare_site, r, n, hooks, original, 6);
}
