/* ai_gore_sigs_test.c -- verifies SH_AI_GORE_SIGNATURES (src/backend/ai_gore_sigs.c) on each
 * build 13954591 executable:
 *   1. All 5 patterns are unique across executable sections and resolve at their recorded RVAs.
 *   2. GoreSubGraphIndex has a clean 14-byte window with its single relocated short JLE at +12,
 *      and its only callers in the executable are idGoreComponent::Serialize and
 *      idClientGameMsg_AIKilled::Serialize.
 *   3. GoreFindNode (15 bytes), GoreSpawnBloodPool (19 bytes), and AiSpawn (19 bytes) have
 *      clean position-independent detour windows.
 *   4. AiGoreInitSite lies inside AiSpawn and decodes damage (+0x4E08), gore (+0x2B3D8),
 *      g_EnableGore RIP-cmp32, and idGoreComponent::Init (VK 0x8FF0B0 / GL 0x8FE0E0). */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <process.h>
#include "signatures.h"
#include "host_image.h"
#include "x64_len.h"
#include "ai_gore.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

#include "image_map.h"

static int32_t rel32_at(const uint8_t *p)
{
    int32_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static size_t parse(const char *p, uint8_t *bytes, uint8_t *mask, size_t cap)
{
    size_t n = 0;
    while (*p) {
        if (*p == ' ') { p++; continue; }
        if (n >= cap) return 0;
        if (*p == '?') { bytes[n] = 0; mask[n++] = 0; p += p[1] == '?' ? 2 : 1; continue; }
        bytes[n] = (uint8_t)(hexval(p[0]) * 16 + hexval(p[1]));
        mask[n++] = 1;
        p += 2;
    }
    return n;
}

static int scan(const uint8_t *base, const char *pattern, uint32_t *hits, int cap)
{
    uint8_t bytes[256], mask[256];
    size_t n = parse(pattern, bytes, mask, sizeof bytes), k;
    const IMAGE_NT_HEADERS64 *nt = (const IMAGE_NT_HEADERS64 *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
    const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    int i, found = 0;
    if (!n) return -1;
    for (i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        uint32_t va = sec[i].VirtualAddress, size = sec[i].Misc.VirtualSize;
        if (!(sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) || size < n) continue;
        for (k = 0; k + n <= size; k++) {
            const uint8_t *at = base + va + k;
            size_t j;
            if (at[0] != bytes[0]) continue;
            for (j = 0; j < n && (!mask[j] || at[j] == bytes[j]); j++) {}
            if (j < n) continue;
            if (found < cap) hits[found] = (uint32_t)(va + k);
            found++;
        }
    }
    return found;
}

static int callers(const uint8_t *base, uint32_t rva, uint32_t *from, int cap)
{
    const IMAGE_NT_HEADERS64 *nt = (const IMAGE_NT_HEADERS64 *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
    const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    int i, found = 0;
    for (i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        uint32_t va = sec[i].VirtualAddress, size = sec[i].Misc.VirtualSize, k;
        if (!(sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) || size < 5) continue;
        for (k = 0; k + 5 <= size; k++) {
            int32_t rel;
            if (base[va + k] != 0xE8) continue;
            memcpy(&rel, base + va + k + 1, 4);
            if ((uint32_t)(va + k + 5 + rel) != rva) continue;
            if (found < cap) from[found] = va + k;
            found++;
        }
    }
    return found;
}

static void check_plain_window(const uint8_t *base, uint32_t rva, uint32_t stolen)
{
    uint32_t w = 0;
    while (w < stolen) {
        unsigned flags = 0;
        size_t len = sh_x64_insn_len(base + rva + w, 32, &flags);
        if (!len) break;
        CHECK(!(flags & (SH_X64_RIP_RELATIVE | SH_X64_BRANCH_REL | SH_X64_LEAVES)));
        w += (uint32_t)len;
    }
    CHECK(w == stolen);
}

static void check_image(const char *path)
{
    wchar_t wide[MAX_PATH];
    uint32_t size = 0, hits[4], from[8], rvas[SH_AG_SIG_COUNT];
    uint32_t gore_ser_fn, aikilled_ser_fn, gore_init_fn, w = 0;
    uint8_t *base = test_image_read32(path, &size);
    const sh_build_identity *identity;
    const uint8_t *site;
    int i, n, rel = 0, saw_gore_ser = 0, saw_aikilled_ser = 0;

    if (!base) { printf("FAIL cannot map %s\n", path); g_fail = 1; return; }
    MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH);
    identity = sh_host_test_bind_image(base, wide);
    if (!identity) { printf("FAIL %s is not a supported executable\n", path); g_fail = 1; return; }
    printf("image %s: %s\n", path, identity->label);
    CHECK(SH_AI_GORE_SIGNATURES[SH_AG_SIG_COUNT].name == NULL);

    for (i = 0; i < SH_AG_SIG_COUNT; i++) {
        const sig_entry *s = &SH_AI_GORE_SIGNATURES[i];
        sig_result r;
        rvas[i] = identity->vulkan ? s->rva_vk : s->rva_gl;
        CHECK(sig_resolve_one(base, s, &r) == SIG_OK && r.rva == rvas[i]);
        CHECK(scan(base, s->pattern, hits, 4) == 1 && hits[0] == rvas[i]);
    }

    /* GoreSubGraphIndex: 14-byte window with short JLE (7E 2E) at +12 jumping past the window. */
    CHECK(base[rvas[SH_AG_SIG_SUBGRAPH_INDEX] + SH_AG_SUBGRAPH_JCC_OFF] == 0x7E);
    CHECK(base[rvas[SH_AG_SIG_SUBGRAPH_INDEX] + SH_AG_SUBGRAPH_JCC_OFF + 1] == 0x2E);
    while (w < SH_AG_SUBGRAPH_STOLEN) {
        unsigned flags = 0;
        size_t len = sh_x64_insn_len(base + rvas[SH_AG_SIG_SUBGRAPH_INDEX] + w, 32, &flags);
        if (!len) break;
        CHECK(!(flags & (SH_X64_RIP_RELATIVE | SH_X64_LEAVES)));
        if (flags & SH_X64_BRANCH_REL) { CHECK(w == SH_AG_SUBGRAPH_JCC_OFF); rel++; }
        w += (uint32_t)len;
    }
    CHECK(w == SH_AG_SUBGRAPH_STOLEN && rel == 1);

    /* GoreSubGraphIndex has exactly two callers: idGoreComponent::Serialize and idClientGameMsg_AIKilled::Serialize. */
    gore_ser_fn = identity->vulkan ? 0x901660u : 0x900690u;
    aikilled_ser_fn = identity->vulkan ? 0xB3C210u : 0xB3B820u;
    n = callers(base, rvas[SH_AG_SIG_SUBGRAPH_INDEX], from, 8);
    CHECK(n == 2);
    for (i = 0; i < n && i < 8; i++) {
        if (from[i] > gore_ser_fn && from[i] < gore_ser_fn + 0x350u) saw_gore_ser = 1;
        if (from[i] > aikilled_ser_fn && from[i] < aikilled_ser_fn + 0x850u) saw_aikilled_ser = 1;
    }
    CHECK(saw_gore_ser && saw_aikilled_ser);

    /* Position-independent windows for GoreFindNode, GoreSpawnBloodPool, and AiSpawn. */
    check_plain_window(base, rvas[SH_AG_SIG_FIND_NODE], SH_AG_FIND_NODE_STOLEN);
    check_plain_window(base, rvas[SH_AG_SIG_BLOOD_POOL], SH_AG_BLOOD_POOL_STOLEN);
    check_plain_window(base, rvas[SH_AG_SIG_AI_SPAWN], SH_AG_AI_SPAWN_STOLEN);

    /* AiGoreInitSite lies inside AiSpawn (+0x70A) and decodes damage, gore, and idGoreComponent::Init. */
    CHECK(rvas[SH_AG_SIG_GORE_INIT_SITE] == rvas[SH_AG_SIG_AI_SPAWN] + 0x70Au);
    site = base + rvas[SH_AG_SIG_GORE_INIT_SITE];
    CHECK(site[SH_AG_SITE_CVAR] == 0x83 && site[SH_AG_SITE_CVAR + 1] == 0x3D);
    CHECK((uint32_t)rel32_at(site + SH_AG_SITE_DAMAGE + 3) == SH_AG_AI_DAMAGE_OFF);
    CHECK((uint32_t)rel32_at(site + SH_AG_SITE_COMP + 3) == SH_AG_AI_GORE_OFF);
    CHECK(site[SH_AG_SITE_CALL] == 0xE8);
    gore_init_fn = identity->vulkan ? 0x8FF0B0u : 0x8FE0E0u;
    CHECK((uint32_t)(rvas[SH_AG_SIG_GORE_INIT_SITE] + SH_AG_SITE_CALL + 5 +
                     rel32_at(site + SH_AG_SITE_CALL + 1)) == gore_init_fn);

    free(base);
}

int main(int argc, char **argv)
{
    int i;
    if (argc == 3 && strcmp(argv[1], "--one") == 0) {
        check_image(argv[2]);
        return g_fail;
    }
    if (argc < 2) { printf("ai_gore_sigs_test: no images given; skipped\n"); return 0; }
    for (i = 1; i < argc; i++) {
        intptr_t rc;
        fflush(stdout);
        rc = _spawnl(_P_WAIT, argv[0], argv[0], "--one", argv[i], NULL);
        if (rc != 0) { printf("FAIL %s (exit %d)\n", argv[i], (int)rc); g_fail = 1; }
    }
    printf(g_fail ? "ai_gore_sigs_test: FAIL\n" : "ai_gore_sigs_test: PASS\n");
    return g_fail;
}
