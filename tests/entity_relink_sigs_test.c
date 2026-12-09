/* entity_relink_sigs_test.c -- the entity relink's two binds (entity_relink_sigs.c, entity_relink.c) on each build
 * 13954591 executable named on the command line: the resource purge and the editor's activation resolve at their
 * recorded RVAs with unique patterns, and each detour window is whole instructions with no RIP-relative operand
 * or relative branch. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <process.h>
#include "signatures.h"
#include "host_image.h"
#include "x64_len.h"
#include "entity_relink.h"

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

/* How many places in the executable sections the pattern matches; the first in *first. */
static int scan(const uint8_t *base, const char *p, uint32_t *first)
{
    uint8_t bytes[256], mask[256];
    size_t n = 0, k;
    const IMAGE_NT_HEADERS64 *nt = (const IMAGE_NT_HEADERS64 *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
    const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    int i, found = 0;
    while (*p && n < sizeof bytes) {
        if (*p == ' ') { p++; continue; }
        if (*p == '?') { bytes[n] = 0; mask[n++] = 0; p += p[1] == '?' ? 2 : 1; continue; }
        bytes[n] = (uint8_t)(hexval(p[0]) * 16 + hexval(p[1]));
        mask[n++] = 1;
        p += 2;
    }
    for (i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        uint32_t va = sec[i].VirtualAddress, size = sec[i].Misc.VirtualSize;
        if (!(sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) || size < n) continue;
        for (k = 0; k + n <= size; k++) {
            const uint8_t *at = base + va + k;
            size_t j;
            if (at[0] != bytes[0]) continue;
            for (j = 0; j < n && (!mask[j] || at[j] == bytes[j]); j++) {}
            if (j < n) continue;
            if (!found) *first = (uint32_t)(va + k);
            found++;
        }
    }
    return found;
}

static void check_site(const uint8_t *base, const sh_build_identity *identity, const sig_entry *s,
                       uint32_t want_vk, uint32_t want_gl, uint32_t stolen)
{
    sig_result r;
    uint32_t rva = identity->vulkan ? s->rva_vk : s->rva_gl, hit = 0, w = 0;
    CHECK(rva == (identity->vulkan ? want_vk : want_gl));
    CHECK(sig_resolve_one(base, s, &r) == SIG_OK && r.rva == rva);
    CHECK(scan(base, s->pattern, &hit) == 1 && hit == rva);
    printf("  %-22s rva=0x%X\n", s->name, rva);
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
    uint8_t *base = test_image_read(path, NULL, NULL);
    const sh_build_identity *identity;
    if (!base) { printf("FAIL cannot map %s\n", path); g_fail = 1; return; }
    MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH);
    identity = sh_host_test_bind_image(base, wide);
    if (!identity) { printf("FAIL %s is not a supported executable\n", path); g_fail = 1; return; }
    printf("image %s: %s\n", path, identity->label);
    CHECK(!strcmp(SH_ENTITY_RELINK_SIGNATURES[0].name, "ResourcePurgeLevels"));
    CHECK(!strcmp(SH_ENTITY_RELINK_SIGNATURES[1].name, "SnapEditorOnActivate"));
    CHECK(SH_ENTITY_RELINK_SIGNATURES[2].name == NULL);
    check_site(base, identity, &SH_ENTITY_RELINK_SIGNATURES[0], 0x1572100u, 0x1573290u, SH_RELINK_PURGE_STOLEN);
    check_site(base, identity, &SH_ENTITY_RELINK_SIGNATURES[1], 0x1185B40u, 0x1184CA0u, SH_RELINK_ACTIVATE_STOLEN);
    free(base);
}

int main(int argc, char **argv)
{
    int i;
    if (argc == 3 && strcmp(argv[1], "--one") == 0) {
        check_image(argv[2]);
        return g_fail;
    }
    if (argc < 2) { printf("entity_relink_sigs_test: no images given; skipped\n"); return 0; }
    for (i = 1; i < argc; i++) {
        intptr_t rc;
        fflush(stdout);
        rc = _spawnl(_P_WAIT, argv[0], argv[0], "--one", argv[i], NULL);
        if (rc != 0) { printf("FAIL %s (exit %d)\n", argv[i], (int)rc); g_fail = 1; }
    }
    printf(g_fail ? "entity_relink_sigs_test: FAIL\n" : "entity_relink_sigs_test: PASS\n");
    return g_fail;
}
