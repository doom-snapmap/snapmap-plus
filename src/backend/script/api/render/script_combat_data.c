/* script_combat_data.c -- the combat calls' vocabularies (pain reactions, channels, archetype and gore presets) and
 * the enum-table finder, kept apart so tests/script_combat_sigs_test.c links them without the engine side. Its
 * signatures are in src/sdk/sigs/render.json. */
#include <stddef.h>
#include <string.h>
#include <windows.h>
#include "script_api_combat.h"

/* painType_t names (identical on both renderers; tests/script_combat_sigs_test.c compares them). */
static const char *const k_pain[SH_COMBAT_PAIN_COUNT] = {
    "PAIN_NONE", "PAIN_TWITCH", "PAIN_TWITCH_HEAVY", "PAIN_FALTER_LIGHT", "PAIN_INTERRUPT", "PAIN_STUN_LOOP",
    "PAIN_FALTER", "PAIN_PUSHBACK", "PAIN_STUN", "PAIN_STAGGER", "PAIN_STAGGER_VULNERABLE", "PAIN_KNOCKDOWN",
    "PAIN_DEATH", "PAIN_FULL_GIB"
};

const char *sh_script_combat_pain_name(int reaction)
{
    return reaction >= 0 && reaction < SH_COMBAT_PAIN_COUNT ? k_pain[reaction] : NULL;
}

/* soundChannel_t names (identical on both renderers). */
static const char *const k_channels[] = {
    "any", "voice", "voice2", "body", "body2", "body3", "body_loop", "weapon", "weapon_alert", "weapon_ambient",
    "weapon_ambient2", "weapon_loop", "weapon_charge_loop", "special_fire_loop", "item", "item2"
};

int sh_script_combat_channel(const char *name)
{
    int i;
    if (!name) return -1;
    for (i = 0; i < (int)(sizeof k_channels / sizeof k_channels[0]); i++)
        if (!_stricmp(name, k_channels[i])) return i;
    return -1;
}

typedef struct preset_pair { const char *key; const char *decl; } preset_pair;

/* Stock SnapMap damage archetypes (each carries aiThreatOverrideDamageDecl +0x670 and/or declGoreBehavior +0x540). */
static const preset_pair k_archetypes[] = {
    { "melee",         "damage/player/coop/loadout/fists" },
    { "heavy_melee",   "damage/player/coop/loadout/fists_berserk" },
    { "shotgun",       "damage/player/coop/loadout/combat_shotgun_mp_base" },
    { "super_shotgun", "damage/player/coop/loadout/super_shotgun_mp_base" },
    { "plasma",        "damage/player/coop/loadout/plasma_rifle_mp_base" },
    { "plasma_stun",   "damage/player/coop/loadout/plasma_rifle_sp_stun" },
    { "rocket",        "damage/player/coop/loadout/rocket_launcher_mp_base" },
    { "gauss",         "damage/player/coop/loadout/gauss_rifle_mp_base" },
    { "chainsaw",      "damage/player/coop/loadout/chainsaw_sp_slash" },
    { "explosive",     "damage/mapobjects/explosive/coop_propane_tank" },
    { "fire",          "damage/player/coop/loadout/flare_rifle_mp_burn" },
    { "bfg",           "damage/player/coop/loadout/bfg_mp_base" },
    { "rifle",         "damage/player/coop/loadout/heavy_assault_rifle_mp_base" },
    { "har",           "damage/player/coop/loadout/heavy_assault_rifle_mp_base" },
    { "chaingun",      "damage/player/coop/loadout/chaingun_mp_base" },
    { "pistol",        "damage/player/coop/loadout/pistol_mp_base" },
};

const char *sh_script_combat_archetype_decl(const char *preset)
{
    size_t i;
    if (!preset || !preset[0]) return NULL;
    for (i = 0; i < sizeof k_archetypes / sizeof k_archetypes[0]; i++)
        if (!_stricmp(preset, k_archetypes[i].key)) return k_archetypes[i].decl;
    return NULL;
}

static const preset_pair k_gore_presets[] = {
    { "none",          "" },
    { "default",       "gorebehavior/default" },
    { "melee",         "gorebehavior/ai/melee_default" },
    { "heavy_melee",   "gorebehavior/fists_berserk" },
    { "shotgun",       "gorebehavior/firearm/12_gauge" },
    { "super_shotgun", "gorebehavior/firearm/12_gauge_mp" },
    { "plasma",        "gorebehavior/mp/firearm/plasma_rifle" },
    { "rocket",        "gorebehavior/firearm/rocket_launcher" },
    { "gauss",         "gorebehavior/firearm/gauss_cannon" },
    { "chainsaw",      "gorebehavior/firearm/chainsaw" },
    { "explosive",     "gorebehavior/mapobjects/explosive/sp_barrel" },
    { "bfg",           "gorebehavior/firearm/bfg" },
};

const char *sh_script_combat_gore_decl(const char *preset)
{
    size_t i;
    if (!preset || !preset[0]) return NULL;
    for (i = 0; i < sizeof k_gore_presets / sizeof k_gore_presets[0]; i++)
        if (!_stricmp(preset, k_gore_presets[i].key)) return k_gore_presets[i].decl;
    return NULL;
}

#define ENUM_STRIDE 0x18u

static int image_bounds(const uint8_t *base, size_t *image_size, const IMAGE_SECTION_HEADER **sec, int *nsec)
{
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)base;
    const IMAGE_NT_HEADERS64 *nt;
    if (!base || dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    nt = (const IMAGE_NT_HEADERS64 *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return 0;
    *image_size = nt->OptionalHeader.SizeOfImage;
    *sec = IMAGE_FIRST_SECTION(nt);
    *nsec = nt->FileHeader.NumberOfSections;
    return 1;
}

/* The string a pointer field names, when it lies in the image; else NULL. */
static const char *name_at(const uint8_t *base, size_t size, uint64_t image_base, uint64_t ptr)
{
    uint64_t rva;
    size_t k;
    if (ptr < image_base) return NULL;
    rva = ptr - image_base;
    if (rva >= size) return NULL;
    for (k = rva; k < size && k < rva + 128; k++) if (!base[k]) return (const char *)base + rva;
    return NULL;
}

uint32_t sh_script_combat_enum_find(const uint8_t *base, uint64_t pointer_base, const char *first, const char *second,
                                    const char *prefix, int *count)
{
    const IMAGE_SECTION_HEADER *sec;
    const IMAGE_NT_HEADERS64 *nt;
    size_t size, flen;
    int nsec, i;
    uint64_t image_base;
    if (count) *count = 0;
    if (!first || !second || !prefix || !image_bounds(base, &size, &sec, &nsec)) return 0;
    nt = (const IMAGE_NT_HEADERS64 *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
    image_base = pointer_base ? pointer_base : nt->OptionalHeader.ImageBase;
    flen = strlen(first);
    /* Scan each initialized, non-executable section for qword-aligned pointers to `first` followed, one entry
     * later, by a pointer to `second`. */
    for (i = 0; i < nsec; i++) {
        size_t va = sec[i].VirtualAddress, sz = sec[i].Misc.VirtualSize, k;
        if (sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) continue;
        if (!(sec[i].Characteristics & IMAGE_SCN_CNT_INITIALIZED_DATA) || va + sz > size) continue;
        for (k = va; k + 2 * ENUM_STRIDE <= va + sz; k += 8) {
            uint64_t p0, p1;
            const char *n0, *n1;
            memcpy(&p0, base + k, 8);
            if (p0 < image_base || p0 - image_base >= size) continue;
            n0 = name_at(base, size, image_base, p0);
            if (!n0 || strncmp(n0, first, flen + 1)) continue;
            memcpy(&p1, base + k + ENUM_STRIDE, 8);
            n1 = name_at(base, size, image_base, p1);
            if (!n1 || strcmp(n1, second)) continue;
            if (count) {
                size_t e = k, plen = strlen(prefix);
                int n = 0;
                for (;;) {
                    uint64_t pe;
                    const char *ne;
                    if (e + 8 > va + sz) break;
                    memcpy(&pe, base + e, 8);
                    ne = name_at(base, size, image_base, pe);
                    if (!ne || strncmp(ne, prefix, plen)) break;
                    n++;
                    e += ENUM_STRIDE;
                }
                *count = n;
            }
            return (uint32_t)k;
        }
    }
    return 0;
}
