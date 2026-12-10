/* weapon_family.c -- editor-only detours for extended custom snapWeaponFamily_t IDs.
 * See weapon_family.h for the design and verified build 13954591 offsets. */
#include <windows.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>

#include "weapon_family.h"
#include "modserve.h"
#include "backend_log.h"
#include "hook.h"
#include "patch.h"

typedef uint8_t (*wf_filter_fn)(const uint32_t *filter_pair, const void *palette_row);
typedef void    (*wf_loadout_fn)(void *self);

static wf_filter_fn  g_orig_filter;
static void         *g_tramp_filter;
static wf_loadout_fn g_orig_excl;
static void         *g_tramp_excl;
static wf_loadout_fn g_orig_evict;
static void         *g_tramp_evict;

typedef struct wf_loadout {
    sh_wf_slot *slots;
    int count;
    int current;
} wf_loadout;

static __declspec(thread) const wf_loadout *g_loadout;

static int wf_av_only(DWORD code)
{
    return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

/* Linear scan matching FUN_1411aa350 (VK) / FUN_1411a9440 (GL): palette+0x10 array of
 * stride 0x6F0 rows, count at palette+0x18, first qword of each row is editorDecl*. */
static const uint8_t *wf_palette_find(const void *palette, const void *editor_decl)
{
    const uint8_t *rows;
    int count, i;
    if (!palette || !editor_decl) return NULL;
    rows = *(const uint8_t *const *)((const uint8_t *)palette + SH_WF_PALETTE_LIST_OFF);
    count = *(const int *)((const uint8_t *)palette + SH_WF_PALETTE_COUNT_OFF);
    if (!rows || count <= 0 || count > 65536) return NULL;
    for (i = 0; i < count; ++i) {
        const uint8_t *row = rows + (size_t)i * SH_WF_PALETTE_ROW_STRIDE;
        if (*(const void *const *)row == editor_decl) return row;
    }
    return NULL;
}

static sh_wf_slot wf_slot(const uint8_t *row)
{
    sh_wf_slot slot = {0};
    if (row) {
        slot.row = *(void *const *)row;
        slot.weapon = *(const void *const *)(row + SH_WF_PALETTE_WEAPON_OFF);
        if (slot.weapon) slot.family = *(const uint32_t *)((const uint8_t *)slot.weapon + SH_WF_DECL_FAMILY_OFF);
    }
    return slot;
}

static wf_loadout wf_read_loadout(void *self)
{
    wf_loadout view = {0};
    if (!self) return view;
    __try {
        const uint8_t *controller = self;
        const void *palette = *(const void *const *)(controller + SH_WF_LOADOUT_PALETTE_OFF);
        void *const *slots = *(void *const *const *)(controller + SH_WF_LOADOUT_SLOTS_OFF);
        int count = *(const int *)(controller + SH_WF_LOADOUT_COUNT_OFF);
        int current = *(const int *)(controller + SH_WF_LOADOUT_CUR_OFF);
        if (palette && slots && current >= 0 && current < count) {
            view.slots = calloc((size_t)count, sizeof *view.slots);
            if (view.slots) {
                view.count = count;
                view.current = current;
                for (int i = 0; i < count; i++)
                    if (slots[i]) view.slots[i] = wf_slot(wf_palette_find(palette, slots[i]));
            }
        }
    } __except (wf_av_only(GetExceptionCode())) {
        free(view.slots);
        view.slots = NULL;
        view.count = 0;
    }
    return view;
}

/* Hook A: EntityPalette weapon-family filter predicate (VK 0x11a9a10 / GL 0x11a8b00). */
static uint8_t detour_palette_filter(const uint32_t *filter_pair, const void *palette_row)
{
    uint32_t mask;
    int exclude_mode;
    const uint8_t *weapon_decl = NULL;
    uint32_t fam = 0;
    int have_fam = 0;
    if (!filter_pair || !palette_row) return g_orig_filter(filter_pair, palette_row);
    mask = filter_pair[0];
    exclude_mode = ((uint8_t)filter_pair[1] != 0) ? 1 : 0;
    /* During loadout selection a family-less weapon's -1 cannot be part of an OR mask. */
    if (!exclude_mode && !sh_weapon_family_is_extended(mask) && !SH_MR_WPN_IS_FILTER(mask))
        return g_orig_filter(filter_pair, palette_row);
    __try {
        weapon_decl = *(const uint8_t *const *)((const uint8_t *)palette_row + SH_WF_PALETTE_WEAPON_OFF);
    } __except (wf_av_only(GetExceptionCode())) {
        weapon_decl = NULL;
    }
    if (!weapon_decl) return g_orig_filter(filter_pair, palette_row);
    /* Confirm via the native predicate with wildcard {0xFFFFFFFF, 0} that this row is in
     * #str_snapentity_category_weapons and resolves to a real weapon decl before reading
     * weapon_decl + 0x13D4 (non-weapon pickups can also populate palette_row + 0x578). */
    {
        uint32_t any_weapon[2] = { 0xFFFFFFFFu, 0u };
        if (!g_orig_filter(any_weapon, palette_row)) return g_orig_filter(filter_pair, palette_row);
    }
    __try {
        fam = *(const uint32_t *)(weapon_decl + SH_WF_DECL_FAMILY_OFF);
        have_fam = 1;
    } __except (wf_av_only(GetExceptionCode())) {
        have_fam = 0;
    }
    if (!have_fam) return g_orig_filter(filter_pair, palette_row);
    if (exclude_mode && g_loadout) {
        sh_wf_slot candidate = { NULL, weapon_decl, fam };
        for (int i = 0; i < g_loadout->count; i++)
            if (i != g_loadout->current && sh_weapon_family_conflict(&candidate, &g_loadout->slots[i])) return 0;
        return 1;
    }
    if (SH_MR_WPN_IS_FILTER(mask)) {
        int included = sh_modserve_weapon_filter_contains(mask, fam);
        return (uint8_t)(exclude_mode ? !included : included);
    }
    if (exclude_mode && !g_loadout && fam != UINT32_MAX)
        return g_orig_filter(filter_pair, palette_row);
    return (uint8_t)sh_weapon_family_filter_match(fam, mask, exclude_mode, NULL, 0);
}

/* Hook B: idWeaponContextListController loadout exclusion-mask builder (VK 0x11576d0 / GL 0x11568c0). */
static void detour_loadout_excl(void *self)
{
    wf_loadout view = wf_read_loadout(self);
    const wf_loadout *previous = g_loadout;
    g_loadout = view.slots ? &view : NULL;
    __try {
        g_orig_excl(self);
    } __finally {
        g_loadout = previous;
        free(view.slots);
    }
}

/* Hook C: restore valid slots removed by native bitwise duplicate detection. */
static void detour_loadout_evict(void *self)
{
    wf_loadout before = wf_read_loadout(self);
    __try {
        g_orig_evict(self);
        if (before.slots) {
            const uint8_t *controller = self;
            const void *palette = *(const void *const *)(controller + SH_WF_LOADOUT_PALETTE_OFF);
            void **slots = *(void ***)(controller + SH_WF_LOADOUT_SLOTS_OFF);
            int count = *(const int *)(controller + SH_WF_LOADOUT_COUNT_OFF);
            int current = *(const int *)(controller + SH_WF_LOADOUT_CUR_OFF);
            if (palette && slots && before.count == count && before.current == current) {
                sh_wf_slot picked = wf_slot(wf_palette_find(palette, slots[current]));
                if (picked.weapon)
                    sh_weapon_family_loadout_restore(&picked, current, slots, before.slots, count);
            }
        }
    } __finally {
        free(before.slots);
    }
}

int sh_weapon_family_install(const uint8_t *module_base)
{
    sig_result r_filter, r_excl, r_evict;
    if (g_tramp_filter && g_tramp_excl && g_tramp_evict) return 1;
    if (!module_base) return 0;
    if (sig_resolve_one(module_base, &SH_WEAPON_FAMILY_SIGNATURES[SH_WF_SIG_PALETTE_FILTER], &r_filter) != SIG_OK ||
        !r_filter.addr ||
        sig_resolve_one(module_base, &SH_WEAPON_FAMILY_SIGNATURES[SH_WF_SIG_LOADOUT_EXCL], &r_excl) != SIG_OK ||
        !r_excl.addr ||
        sig_resolve_one(module_base, &SH_WEAPON_FAMILY_SIGNATURES[SH_WF_SIG_LOADOUT_EVICT], &r_evict) != SIG_OK ||
        !r_evict.addr) {
        backend_log("MODS: extended weapon families unavailable: editor filter/loadout signatures did not resolve");
        return 0;
    }

    if (!g_tramp_filter) {
        g_tramp_filter = hook_prepare((void *)r_filter.addr, (void *)detour_palette_filter, SH_WF_FILTER_STOLEN);
        g_orig_filter = (wf_filter_fn)g_tramp_filter;
        if (!g_tramp_filter || hook_commit(g_tramp_filter) != B2_PATCH_OK) {
            if (g_tramp_filter) hook_unpatch(g_tramp_filter);
            g_tramp_filter = NULL;
            g_orig_filter = NULL;
            backend_log("MODS: extended weapon families: palette filter detour failed");
            return 0;
        }
    }
    if (!g_tramp_excl) {
        g_tramp_excl = hook_prepare((void *)r_excl.addr, (void *)detour_loadout_excl, SH_WF_EXCL_STOLEN);
        g_orig_excl = (wf_loadout_fn)g_tramp_excl;
        if (!g_tramp_excl || hook_commit(g_tramp_excl) != B2_PATCH_OK) {
            if (g_tramp_excl) hook_unpatch(g_tramp_excl);
            g_tramp_excl = NULL;
            g_orig_excl = NULL;
            backend_log("MODS: extended weapon families: loadout exclusion detour failed");
            return 0;
        }
    }
    if (!g_tramp_evict) {
        g_tramp_evict = hook_prepare_relative_call((void *)r_evict.addr, (void *)detour_loadout_evict,
                                                   SH_WF_EVICT_STOLEN, SH_WF_EVICT_CALL_OFF);
        g_orig_evict = (wf_loadout_fn)g_tramp_evict;
        if (!g_tramp_evict || hook_commit(g_tramp_evict) != B2_PATCH_OK) {
            if (g_tramp_evict) hook_unpatch(g_tramp_evict);
            g_tramp_evict = NULL;
            g_orig_evict = NULL;
            backend_log("MODS: extended weapon families: loadout eviction detour failed");
            return 0;
        }
    }

    backend_log("MODS: extended snapWeaponFamily editor detours installed (up to 16383 custom families)");
    return 1;
}
