/* weapon_family.c -- editor-only detours for extended custom snapWeaponFamily_t IDs.
 * See weapon_family.h for the design and verified build 13954591 offsets. */
#include <windows.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "weapon_family.h"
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

static __declspec(thread) int      g_loadout_excl_active;
static __declspec(thread) int      g_loadout_excl_n;
static __declspec(thread) uint32_t g_loadout_excl_ids[SH_WF_LOADOUT_MAX_SLOTS];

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

static int wf_palette_row_family(const uint8_t *row, uint32_t *out_fam)
{
    const uint8_t *weapon_decl;
    if (!row || !out_fam) return 0;
    weapon_decl = *(const uint8_t *const *)(row + SH_WF_PALETTE_WEAPON_OFF);
    if (!weapon_decl) return 0;
    *out_fam = *(const uint32_t *)(weapon_decl + SH_WF_DECL_FAMILY_OFF);
    return 1;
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
    /* Fast path: wildcard or stock-only filter with no extended loadout exclusions active. */
    if (mask == 0xFFFFFFFFu || (!sh_weapon_family_is_extended(mask) && !g_loadout_excl_active))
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
        if (!g_orig_filter(any_weapon, palette_row)) return 0;
    }
    __try {
        fam = *(const uint32_t *)(weapon_decl + SH_WF_DECL_FAMILY_OFF);
        have_fam = 1;
    } __except (wf_av_only(GetExceptionCode())) {
        have_fam = 0;
    }
    if (!have_fam) return g_orig_filter(filter_pair, palette_row);
    return (uint8_t)sh_weapon_family_filter_match(fam, mask, exclude_mode,
                                                  g_loadout_excl_ids, g_loadout_excl_n);
}

/* Hook B: idWeaponContextListController loadout exclusion-mask builder (VK 0x11576d0 / GL 0x11568c0). */
static void detour_loadout_excl(void *self)
{
    int prev_active = g_loadout_excl_active;
    int prev_n = g_loadout_excl_n;
    uint32_t prev_ids[SH_WF_LOADOUT_MAX_SLOTS];
    uint32_t local_ids[SH_WF_LOADOUT_MAX_SLOTS];
    int local_n = 0;

    if (prev_active && prev_n > 0) {
        if (prev_n > SH_WF_LOADOUT_MAX_SLOTS) prev_n = SH_WF_LOADOUT_MAX_SLOTS;
        memcpy(prev_ids, g_loadout_excl_ids, (size_t)prev_n * sizeof prev_ids[0]);
    }

    if (self) {
        __try {
            const void *palette = *(const void *const *)((const uint8_t *)self + SH_WF_LOADOUT_PALETTE_OFF);
            void *const *slots = *(void *const *const *)((const uint8_t *)self + SH_WF_LOADOUT_SLOTS_OFF);
            int count = *(const int *)((const uint8_t *)self + SH_WF_LOADOUT_COUNT_OFF);
            int cur = *(const int *)((const uint8_t *)self + SH_WF_LOADOUT_CUR_OFF);
            int i;
            if (palette && slots && count > 0) {
                if (count > SH_WF_LOADOUT_MAX_SLOTS) count = SH_WF_LOADOUT_MAX_SLOTS;
                for (i = 0; i < count; ++i) {
                    const uint8_t *row;
                    uint32_t fam = 0;
                    if (i == cur || !slots[i]) continue;
                    row = wf_palette_find(palette, slots[i]);
                    if (wf_palette_row_family(row, &fam) && sh_weapon_family_is_extended(fam)) {
                        if (local_n < SH_WF_LOADOUT_MAX_SLOTS)
                            local_ids[local_n++] = fam;
                    }
                }
            }
        } __except (wf_av_only(GetExceptionCode())) {
            local_n = 0;
        }
    }

    if (local_n > 0) {
        memcpy(g_loadout_excl_ids, local_ids, (size_t)local_n * sizeof local_ids[0]);
        g_loadout_excl_n = local_n;
        g_loadout_excl_active = 1;
    } else {
        g_loadout_excl_n = 0;
        g_loadout_excl_active = 0;
    }

    g_orig_excl(self);

    g_loadout_excl_active = prev_active;
    g_loadout_excl_n = prev_n;
    if (prev_active && prev_n > 0)
        memcpy(g_loadout_excl_ids, prev_ids, (size_t)prev_n * sizeof prev_ids[0]);
}

/* Hook C: idWeaponContextListController slot 13 duplicate-family eviction (VK 0x1157480 / GL 0x1156670). */
static void detour_loadout_evict(void *self)
{
    void *saved_slots[SH_WF_LOADOUT_MAX_SLOTS];
    uint32_t saved_fams[SH_WF_LOADOUT_MAX_SLOTS];
    int saved_count = 0;

    if (self) {
        __try {
            const void *palette = *(const void *const *)((const uint8_t *)self + SH_WF_LOADOUT_PALETTE_OFF);
            void *const *slots = *(void *const *const *)((const uint8_t *)self + SH_WF_LOADOUT_SLOTS_OFF);
            int count = *(const int *)((const uint8_t *)self + SH_WF_LOADOUT_COUNT_OFF);
            int i;
            if (palette && slots && count > 0) {
                if (count > SH_WF_LOADOUT_MAX_SLOTS) count = SH_WF_LOADOUT_MAX_SLOTS;
                for (i = 0; i < count; ++i) {
                    const uint8_t *row;
                    uint32_t fam = 0;
                    saved_slots[i] = slots[i];
                    saved_fams[i] = 0;
                    if (slots[i]) {
                        row = wf_palette_find(palette, slots[i]);
                        if (wf_palette_row_family(row, &fam))
                            saved_fams[i] = fam;
                    }
                }
                saved_count = count;
            }
        } __except (wf_av_only(GetExceptionCode())) {
            saved_count = 0;
        }
    }

    g_orig_evict(self);

    if (self && saved_count > 0) {
        __try {
            const void *palette = *(const void *const *)((const uint8_t *)self + SH_WF_LOADOUT_PALETTE_OFF);
            void **slots = *(void ***const)((const uint8_t *)self + SH_WF_LOADOUT_SLOTS_OFF);
            int count = *(const int *)((const uint8_t *)self + SH_WF_LOADOUT_COUNT_OFF);
            int cur = *(const int *)((const uint8_t *)self + SH_WF_LOADOUT_CUR_OFF);
            if (palette && slots && cur >= 0 && cur < count && cur < saved_count && slots[cur]) {
                const uint8_t *cur_row = wf_palette_find(palette, slots[cur]);
                uint32_t cur_fam = 0;
                int n = count < saved_count ? count : saved_count;
                if (wf_palette_row_family(cur_row, &cur_fam)) {
                    (void)sh_weapon_family_loadout_restore(cur_fam, cur, slots, saved_slots, saved_fams, n);
                }
            }
        } __except (wf_av_only(GetExceptionCode())) {
        }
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
