/* phase_sync_sigs_test.c -- verifies AnimAddSyncLeaf (src/backend/phase_sync_sigs.c) on each
 * build 13954591 executable: unique 48-byte pattern at the recorded RVA, clean 15-byte
 * position-independent detour window, and both callers inside CollectSyncLeaves. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "signatures.h"
#include "host_image.h"
#include "x64_len.h"
#include "phase_sync.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

#include "image_map.h"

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

static void check_image(const char *path)
{
    wchar_t wide[MAX_PATH];
    uint32_t size = 0, hits[4], from[8], rva, collect_fn, w = 0;
    uint8_t *base = test_image_read32(path, &size);
    const sh_build_identity *identity;
    const sig_entry *s = &SH_PHASE_SYNC_SIGNATURES[0];
    sig_result r;
    int n, i;
    if (!base) { printf("FAIL cannot map %s\n", path); g_fail = 1; return; }
    MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH);
    identity = sh_host_test_bind_image(base, wide);
    if (!identity) { printf("FAIL %s is not a supported executable\n", path); g_fail = 1; return; }
    printf("image %s: %s\n", path, identity->label);
    CHECK(SH_PHASE_SYNC_SIGNATURES[1].name == NULL);
    rva = identity->vulkan ? s->rva_vk : s->rva_gl;
    collect_fn = identity->vulkan ? 0x165EEA0u : 0x165FA20u;
    CHECK(rva == (identity->vulkan ? 0x165D170u : 0x165DCF0u));
    CHECK(sig_resolve_one(base, s, &r) == SIG_OK && r.rva == rva);
    CHECK(scan(base, s->pattern, hits, 4) == 1 && hits[0] == rva);
    while (w < SH_PS_STOLEN) {
        unsigned flags = 0;
        size_t len = sh_x64_insn_len(base + rva + w, 32, &flags);
        if (!len) break;
        CHECK(!(flags & (SH_X64_RIP_RELATIVE | SH_X64_BRANCH_REL | SH_X64_LEAVES)));
        w += (uint32_t)len;
    }
    CHECK(w == SH_PS_STOLEN);
    n = callers(base, rva, from, 8);
    CHECK(n == 2);
    for (i = 0; i < n; i++) CHECK(from[i] > collect_fn && from[i] < collect_fn + 0x200u);
    free(base);
}

int main(int argc, char **argv)
{
    int i;
    if (argc < 2) {
        printf("phase_sync_sigs_test: SKIP (pass DOOMx64vk.exe / DOOMx64.exe)\n");
        return 0;
    }
    for (i = 1; i < argc; i++) check_image(argv[i]);
    if (!g_fail) printf("phase_sync_sigs_test: PASS\n");
    return g_fail ? 1 : 0;
}
