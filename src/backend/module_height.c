/* Empty portal ranges have no native extremum. Use the instance origin for
 * floor controls and the transformed bounds for the placement limits. */
#include "module_hooks.h"
#include "module_height.h"
#include "map_bounds.h"
#include <math.h>
#include <limits.h>
#include <string.h>

typedef void (*editor_fn)(module_ptr);
typedef int (*floor_fn)(module_ptr);
typedef void (*mode_fn)(module_ptr, module_ptr);
typedef int (*extreme_fn)(module_ptr, int);
typedef float (*z_fn)(module_ptr, int);
typedef void (*change_fn)(module_ptr, int);
static void *original[5];
static extreme_fn lowest, highest;
static z_fn portal_z;
static change_fn change_floor, show;
static editor_fn hide;
static float *step;
static int *lower, *upper, installed;
int sh_module_height_ready(void) { return installed; }
typedef struct span {
    float lo, hi, base, top;
    module_ptr record;
    int empty;
} span;
static int module_floor_span(module_ptr map, int index, span *range)
{
    if (!map || index < 0 || index >= MD(int, map, 0x758) || index >= 65535 || index + 1 >= MD(int, map, 0x7e0))
        return 0;
    int *keys = MD(int *, map, 0x7d8);
    module_ptr records = MD(module_ptr, map, 0x750);
    if (!keys || !records || keys[index] < 0 || keys[index + 1] < keys[index] || keys[index + 1] > MD(int, map, 0x7c8))
        return 0;
    module_ptr rec = records + index * 0x98, w = MD(module_ptr, rec, 0), d = w ? MD(module_ptr, w, 0) : NULL;
    if (!d || MD(int, d, 0xf0) != keys[index + 1] - keys[index])
        return 0;
    range->record = rec;
    range->empty = keys[index] == keys[index + 1];
    if (range->empty) {
        range->lo = range->hi = MD(float, rec, 0x14);
        range->base = range->lo + MD(float, d, 0xa8);
        range->top = range->lo + MD(float, d, 0xb4);
    } else {
        int a = lowest(map, index), b = highest(map, index), n = MD(int, d, 0xf0);
        if (a < 0 || a >= n || b < 0 || b >= n)
            return 0;
        range->base = range->lo = portal_z(map, keys[index] + a);
        range->top = range->hi = portal_z(map, keys[index] + b);
    }
    return isfinite(range->base) && isfinite(range->top) && range->base <= range->top && isfinite(range->lo) &&
           isfinite(range->hi);
}
static int valid_step(void) { return step && isfinite(*step) && *step > 0 && *lower <= *upper; }
static int fits_floors(float a, float b)
{
    return valid_step() && isfinite(a) && isfinite(b) && a <= b && truncf(a * (1.f / *step)) >= *lower &&
           truncf(b * (1.f / *step)) <= *upper;
}
static int fits_span(const span *f)
{
    if (!fits_floors(f->lo, f->hi))
        return 0;
    if (!f->empty)
        return 1;
    float limit = sh_map_bounds_active();
    return isfinite(f->base) && isfinite(f->top) && f->base <= f->top && f->base >= -limit && f->top <= limit;
}
int sh_module_height_valid(const void *record)
{
    module_ptr w = record ? MD(module_ptr, record, 0) : NULL, d = w ? MD(module_ptr, w, 0) : NULL;
    if (!d)
        return 0;
    if (MD(int, d, 0xf0) > 0)
        return 1;
    float a = MD(float, d, 0xa8), b = MD(float, d, 0xb4);
    return installed && MD(int, d, 0xf0) == 0 && valid_step() && isfinite(a) && isfinite(b) && a <= b &&
           a >= -SH_BOUNDS_CEILING && b <= SH_BOUNDS_CEILING;
}
typedef struct selection {
    int low, high, empty;
    module_ptr outside;
} selection;
static int collect(module_ptr e, int hover, selection *out)
{
    module_ptr s = MD(module_ptr, e, 0x204d0), map = MD(module_ptr, e, 0x204c8);
    if (!s || !valid_step())
        return 0;
    int n = MD(int, s, 0x70), *ids = MD(int *, s, 0x68), h = hover ? MD(int, s, 0x20) : -1;
    if (n < 0 || n > 65535 || (n && !ids))
        return 0;
    out->low = INT_MAX;
    out->high = INT_MIN;
    out->empty = 0;
    out->outside = NULL;
    for (int i = 0; i < n + (h != -1); i++) {
        span f;
        if (!module_floor_span(map, i < n ? ids[i] : h, &f))
            return 0;
        if (f.empty)
            out->empty = 1;
        if (!out->outside && !fits_span(&f))
            out->outside = f.record;
        if (fabsf(f.lo / *step) >= 2147483648.f || fabsf(f.hi / *step) >= 2147483648.f)
            return 0;
        int a = (int)(f.lo / *step), b = (int)(f.hi / *step);
        if (a < out->low)
            out->low = a;
        if (b > out->high)
            out->high = b;
    }
    return 1;
}
static void check_floors(module_ptr e)
{
    selection sel;
    if (!collect(e, 0, &sel))
        return;
    if (!sel.empty)
        ((editor_fn)original[0])(e);
    else if (sel.outside)
        sel.outside[0x30] = 0;
}
static int selected(module_ptr e, int max_floor)
{
    selection sel;
    if (!collect(e, 0, &sel))
        return MD(int, e, 0x23620);
    if (!sel.empty)
        return ((floor_fn)original[1 + max_floor])(e);
    return max_floor ? sel.high : sel.low;
}
static int minimum(module_ptr e) { return selected(e, 0); }
static int maximum(module_ptr e) { return selected(e, 1); }
static void show_floor(module_ptr e)
{
    selection sel;
    module_ptr hud = MD(module_ptr, e, 0x21088);
    if (!hud)
        return;
    if (!collect(e, 1, &sel)) {
        hide(hud);
        return;
    }
    if (!sel.empty)
        ((editor_fn)original[3])(e);
    else
        show(hud, sel.low);
}
static void set_floor(module_ptr mode, module_ptr e)
{
    int index = MD(int, mode, 8);
    span f;
    if (index == -1) {
        ((mode_fn)original[4])(mode, e);
        return;
    }
    if (!module_floor_span(MD(module_ptr, e, 0x204c8), index, &f) || !valid_step())
        return;
    if (!f.empty) {
        ((mode_fn)original[4])(mode, e);
        return;
    }
    MD(int, mode, 0x40) = MD(int, e, 0x23620);
    if (fabsf(f.lo / *step) < 2147483648.f)
        change_floor(e, (int)(f.lo / *step));
}
static module_ptr relative(module_ptr after) { return after + MD(int, after, -4); }
static void *hud_thunk(module_ptr jump)
{
    if (*jump != 0xe9)
        return NULL;
    module_ptr thunk = relative(jump + 5);
    return memcmp(thunk, "\x48\x8b\x89\x48\x09\x00\x00\xe9", 8) ? NULL : thunk;
}
static void *prepare_site(void *entry, void *fn, size_t length) { return hook_prepare(entry, fn, length); }
int sh_module_height_install(const sig_result *r, size_t n)
{
    static const module_hook hooks[] = {{"ModuleBlueprintCheckFloors", check_floors, 17},
                                        {"ModuleBlueprintMinFloor", minimum, 15},
                                        {"ModuleBlueprintMaxFloor", maximum, 15},
                                        {"ModuleBlueprintShowFloor", show_floor, 15},
                                        {"ModuleBlueprintSetFloor", set_floor, 16}};
    module_ptr a = sig_pointer(r, n, hooks[0].name), b = sig_pointer(r, n, hooks[3].name);
    if (!a || !b || memcmp(a + 0x1a, "\x44\x8b\x25", 3) || memcmp(a + 0x24, "\x44\x8b\x2d", 3) ||
        memcmp(a + 0x3c, "\xf3\x0f\x5e\x35", 4) || relative(a + 0x44) != relative(b + 0x84))
        return 0;
    upper = (int *)relative(a + 0x21);
    lower = (int *)relative(a + 0x2b);
    step = (float *)relative(a + 0x44);
    show = (change_fn)hud_thunk(b + 0xaf);
    hide = (editor_fn)hud_thunk(b + 0xc3);
    lowest = (extreme_fn)sig_pointer(r, n, "ModuleBlueprintLowest");
    highest = (extreme_fn)sig_pointer(r, n, "ModuleBlueprintHighest");
    portal_z = (z_fn)sig_pointer(r, n, "ModuleBlueprintPortalZ");
    change_floor = (change_fn)sig_pointer(r, n, "ModuleBlueprintChangeFloor");
    installed = show && hide && lowest && highest && portal_z && change_floor &&
                module_hook_group(prepare_site, r, n, hooks, original, 5);
    return installed;
}
