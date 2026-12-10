/* script_reflect_bits_test.c -- where a reflected bit field is (src/backend/script/script_reflect.c): the accessor model
 * over every accessor form build 13954591 compiles, the forms it refuses, and, given the executables, every bit-field
 * record of each renderer with idPlayer's flags by name. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "image_map.h"
#include "script/script_reflect.h"

static int g_failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_failures++; } } while (0)

/* The bytes as written, without spaces: "0fb681..." */
static size_t hex(const char *text, uint8_t *out, size_t cap)
{
    size_t n = 0;
    while (text[0] && text[1] && n < cap) {
        unsigned v;
        if (sscanf_s(text, "%2x", &v) != 1) break;
        out[n++] = (uint8_t)v;
        text += 2;
    }
    return n;
}

static int decode(const char *get, const char *set, uint32_t width, uint32_t result, sh_rf_bits *out)
{
    uint8_t g[64], s[64];
    size_t ng = hex(get, g, sizeof g), ns = hex(set, s, sizeof s);
    return sh_rf_bits_decode(g, ng, s, ns, width, result, out);
}

static int place(const char *get, const char *set, uint32_t width, uint32_t result,
                 uint32_t at, unsigned unit, unsigned shift, int is_signed)
{
    sh_rf_bits b;
    if (!decode(get, set, width, result, &b)) { printf("  undecoded: %s / %s\n", get, set); return 0; }
    if (b.at != at || b.unit != unit || b.shift != shift || b.width != width || b.is_signed != is_signed) {
        printf("  placed at 0x%x unit %u shift %u width %u signed %u\n", b.at, b.unit, b.shift, b.width, b.is_signed);
        return 0;
    }
    return 1;
}

/* One field of each accessor form in the executables (the census in work/f3/bitfield_census.json). */
static void test_forms(void)
{
    /* idPlayer.inhibitFireControl and zoomedIn: bool bits 0 and 1 of +0xCE46 */
    CHECK(place("0fb68146ce000083e001c3", "80a146ce0000fe85d20f95c0088146ce0000c3", 1, 1, 0xCE46, 1, 0, 0));
    CHECK(place("0fb68146ce0000d1e883e001c3", "80a146ce0000fdf7da1ac02402088146ce0000c3", 1, 1, 0xCE46, 1, 1, 0));
    /* idGameSpawnInfo.requestLayersFromWorldSpawn: bit 7 read by a shift alone */
    CHECK(place("0fb681f8700100c1e807c3", "80a1f87001007ff7da1ac0248008" "81f8700100c3", 1, 1, 0x170F8, 1, 7, 0));
    /* texturePage_t.mapped: [rcx] with no displacement */
    CHECK(place("0fb60183e001c3", "8021fe85d20f95c00801c3", 1, 1, 0, 1, 0, 0));
    /* idFXActionData.hidden and requestedToStart: signed one-bit ints in a dword */
    CHECK(place("8b01c1e01fc1f81fc3", "8321fe83e2010911c3", 1, 4, 0, 4, 0, 1));
    CHECK(place("8b01c1e01ec1f81fc3", "8321fd83e20103d20911c3", 1, 4, 0, 4, 1, 1));
    /* idRenderModelParms.traceGroup: a whole signed byte, stored by mov */
    CHECK(place("0fbe8190000000c3", "889190000000c3", 8, 4, 0x90, 1, 0, 1));
    /* idClip::idClipGatherQuery.gatherType and numResults: unsigned short, the clear through a loaded constant */
    CHECK(place("0fb7413a83e00fc3", "b8f0ff00006683e20f6621413a6609513ac3", 4, 2, 0x3A, 2, 0, 0));
    CHECK(place("0fb7413ac1e804c3", "6683613a0f66c1e2046609513ac3", 12, 2, 0x3A, 2, 4, 0));
    /* idDeclInventory.strongLoadedAliasesForItemModel: a signed char bit, add dl, dl */
    CHECK(place("0fb64170c0e0060fbec0c1f807c3", "806170fd80e20102d2085170c3", 1, 1, 0x70, 1, 1, 1));
    /* weaponStatsTag_t: unsigned 6, 4 and 22 bits of one dword */
    CHECK(place("8b0183e03fc3", "8321c083e23f0911c3", 6, 4, 0, 4, 0, 0));
    CHECK(place("8b01c1e80683e00fc3", "81213ffcffff83e20fc1e2060911c3", 4, 4, 0, 4, 6, 0));
    CHECK(place("8b01c1e80ac3", "8121ff030000c1e20a0911c3", 22, 4, 0, 4, 10, 0));
    /* idNavSplinePathMgr::navSplineFloodBits_t.mQueued: a signed two-bit field at bit 1 */
    CHECK(place("8b01c1e01dc1f81ec3", "8321f983e20303d20911c3", 2, 4, 0, 4, 1, 1));
}

/* What the model refuses: a field it cannot show, so nothing is read or written. */
static void test_refusals(void)
{
    sh_rf_bits b;
    /* the getter reads bit 1, the setter writes bit 2 */
    CHECK(!decode("0fb68146ce0000d1e883e001c3", "80a146ce0000fbf7da1ac02404088146ce0000c3", 1, 1, &b));
    /* the record's width disagrees with the code */
    CHECK(!decode("0fb68146ce000083e001c3", "80a146ce0000fe85d20f95c0088146ce0000c3", 2, 1, &b));
    /* the setter clears the whole byte: other fields would be lost */
    CHECK(!decode("0fb68146ce000083e001c3", "80a146ce000000" "85d20f95c0088146ce0000c3", 1, 1, &b));
    /* memory through another register (rdx), a call, a branch, a negative displacement */
    CHECK(!decode("0fb60283e001c3", "8022fe85d20f95c00802c3", 1, 1, &b));
    CHECK(!decode("e800000000c3", "8021fe85d20f95c00801c3", 1, 1, &b));
    CHECK(!decode("0fb60174020c01c3", "8021fe85d20f95c00801c3", 1, 1, &b));
    CHECK(!decode("0fb641f083e001c3", "8061f0fe85d20f95c00841f0c3", 1, 1, &b));
    /* the getter changes the object; no ret within the bytes */
    CHECK(!decode("8021fe0fb60183e001c3", "8021fe85d20f95c00801c3", 1, 1, &b));
    CHECK(!decode("0fb60183e001", "8021fe85d20f95c00801c3", 1, 1, &b));
    /* no code at all, an impossible width */
    CHECK(!sh_rf_bits_decode(NULL, 0, NULL, 0, 1, 1, &b));
    CHECK(!decode("0fb60183e001c3", "8021fe85d20f95c00801c3", 0, 1, &b));
    CHECK(!decode("0fb60183e001c3", "8021fe85d20f95c00801c3", 33, 4, &b));
}

/* Reading and writing a placed field's unit. */
static void test_values(void)
{
    sh_rf_loc l;
    memset(&l, 0, sizeof l);
    l.kind = SH_RF_INT; l.size = 1; l.bit_shift = 5; l.bit_width = 3;
    CHECK(sh_rf_bits_value(&l, 0xE0) == -1 && sh_rf_bits_value(&l, 0x60) == 3 && sh_rf_bits_value(&l, 0x80) == -4);
    CHECK(sh_rf_bits_with(&l, 0x1F, -4) == 0x9F && sh_rf_bits_with(&l, 0xFF, 0) == 0x1F);
    CHECK(sh_rf_bits_fits(&l, -4) && sh_rf_bits_fits(&l, 3) && !sh_rf_bits_fits(&l, 4) && !sh_rf_bits_fits(&l, -5));
    l.kind = SH_RF_UINT; l.size = 4; l.bit_shift = 10; l.bit_width = 22;
    CHECK(sh_rf_bits_value(&l, 0xFFFFFC00u) == 0x3FFFFF && sh_rf_bits_with(&l, 0x3FF, 1) == 0x7FF);
    CHECK(sh_rf_bits_fits(&l, 0x3FFFFF) && !sh_rf_bits_fits(&l, 0x400000) && !sh_rf_bits_fits(&l, -1));
    l.kind = SH_RF_BOOL; l.size = 1; l.bit_shift = 6; l.bit_width = 1;
    CHECK(sh_rf_bits_value(&l, 0x40) == 1 && sh_rf_bits_with(&l, 0xFF, 0) == 0xBF);
}

/* ----------------------------------------------------------------- the build 13954591 executables */

typedef struct pe { const uint8_t *img; uint64_t base; uint32_t size; IMAGE_SECTION_HEADER *sec; unsigned nsec; } pe;

static int pe_open(pe *p, const uint8_t *img, uint64_t base)
{
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)img;
    const IMAGE_NT_HEADERS64 *nt = (const IMAGE_NT_HEADERS64 *)(img + dos->e_lfanew);
    p->img = img;
    p->base = base;
    p->size = nt->OptionalHeader.SizeOfImage;
    p->sec = IMAGE_FIRST_SECTION(nt);
    p->nsec = nt->FileHeader.NumberOfSections;
    return 1;
}

/* The section holding rva, with the characteristic wanted (0: any). */
static int pe_in(const pe *p, uint64_t va, DWORD want)
{
    unsigned i;
    uint64_t rva;
    if (va < p->base || va - p->base >= p->size) return 0;
    rva = va - p->base;
    for (i = 0; i < p->nsec; i++)
        if (rva >= p->sec[i].VirtualAddress && rva < p->sec[i].VirtualAddress + p->sec[i].Misc.VirtualSize)
            return !want || (p->sec[i].Characteristics & want) == want;
    return 0;
}

static const char *pe_str(const pe *p, uint64_t va)
{
    const char *s;
    size_t n;
    if (!pe_in(p, va, IMAGE_SCN_MEM_READ)) return NULL;
    s = (const char *)(p->img + (va - p->base));
    for (n = 0; n < 256 && va - p->base + n < p->size; n++) if (!s[n]) return s;
    return NULL;
}

static uint64_t u64(const uint8_t *at) { uint64_t v; memcpy(&v, at, 8); return v; }
static uint32_t u32(const uint8_t *at) { uint32_t v; memcpy(&v, at, 4); return v; }

static const char *const k_player_flags[28] = {
    "inhibitFireControl", "zoomedIn", "noClip", "inhibited", "serverForceInhibit", "spectating", "incapacitated",
    "canRespawn", "showDeadBody", "isAFK", "forceSoftLanding", "forceIgnoreLanding", "incognitoMode", "hasAntiGravity",
    "chargedWeapon", "infiniteAmmo", "hasLethalWound", "hasHostileTarget", "photoMode", "hidden", "godMode",
    "infiniteHealth", "noPlayerDeath", "noPlayerKill", "noTarget", "transitioning", "readingLevelStateFromFile",
    "invulnerable",
};

/* The type's result bytes, as the walk passes them. */
static uint32_t result_of(const char *type)
{
    if (!strcmp(type, "bool") || !strcmp(type, "char") || !strcmp(type, "unsigned char")) return 1;
    if (!strcmp(type, "short") || !strcmp(type, "unsigned short")) return 2;
    return 4;
}

static void real_image(const char *path)
{
    uint64_t base = 0;
    size_t size = 0;
    uint8_t *img = test_image_read(path, &size, &base);
    pe p;
    size_t at;
    unsigned records = 0, placed = 0, player = 0, i;
    const uint8_t *first_flag = NULL;
    if (!img) { printf("FAIL cannot map %s\n", path); g_failures++; return; }
    pe_open(&p, img, base);
    /* every field record (0x48 bytes) with a negative size: type, qualifier and name strings, offset 0, accessors */
    for (at = 0; at + 0x48 <= size; at += 8) {
        const uint8_t *r = img + at;
        int32_t sz = (int32_t)u32(r + 0x1C);
        const char *type, *ops, *name;
        uint64_t get, set;
        sh_rf_bits b;
        if (sz >= 0 || sz < -32 || u32(r + 0x18)) continue;
        get = u64(r + 0x30);
        set = u64(r + 0x38);
        if (!pe_in(&p, get, IMAGE_SCN_MEM_EXECUTE) || !pe_in(&p, set, IMAGE_SCN_MEM_EXECUTE)) continue;
        if (!(type = pe_str(&p, u64(r))) || !(ops = pe_str(&p, u64(r + 8))) || !(name = pe_str(&p, u64(r + 0x10))) || !name[0])
            continue;
        records++;
        if (sh_rf_bits_decode(img + (get - base), 64, img + (set - base), 64, (uint32_t)-sz, result_of(type), &b)) placed++;
        else printf("  unplaced: %s %s (width %d)\n", type, name, -sz);
        if (!first_flag && !strcmp(name, "inhibitFireControl")) first_flag = r;
    }
    printf("image %s: %u bit-field records, %u placed\n", path, records, placed);
    CHECK(records == 722 && placed == 722);
    /* idPlayer's 28 flags by name, from its first flag to the end of its field array */
    CHECK(first_flag != NULL);
    for (i = 0; first_flag && i < 2000; i++) {
        const uint8_t *r = first_flag + (size_t)i * 0x48;
        const char *name = pe_str(&p, u64(r + 0x10));
        sh_rf_bits b;
        unsigned k, want;
        if (!name || !name[0]) break;
        for (k = 0; k < 28 && strcmp(name, k_player_flags[k]); k++) {}
        if (k == 28 || (int32_t)u32(r + 0x1C) != -1) continue;
        /* the first 19 pack from +0xCE46 and the last 9 from +0x45EA8, low bit first (both renderers) */
        want = k < 19 ? 0xCE46u + k / 8 : 0x45EA8u + (k - 19) / 8;
        if (!sh_rf_bits_decode(img + (u64(r + 0x30) - base), 64, img + (u64(r + 0x38) - base), 64, 1, 1, &b) ||
            b.unit != 1 || b.is_signed || b.at != want || b.shift != (k < 19 ? k : k - 19) % 8) {
            printf("  idPlayer.%s is not at +0x%x bit %u\n", name, want, (k < 19 ? k : k - 19) % 8);
            continue;
        }
        player++;
    }
    CHECK(player == 28);
    printf("  idPlayer: %u of 28 flags placed (godMode +0x45EA8 bit 1, noTarget bit 5, invulnerable +0x45EA9 bit 0)\n",
           player);
    free(img);
}

int main(int argc, char **argv)
{
    int i;
    test_forms();
    test_refusals();
    test_values();
    for (i = 1; i < argc; i++) real_image(argv[i]);
    printf(g_failures ? "script_reflect_bits_test: FAILED (%d)\n" : "script_reflect_bits_test: ok\n", g_failures);
    return g_failures != 0;
}
