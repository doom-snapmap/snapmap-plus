/* pose_driver_sigs_test.c -- verifies all 5 pose_driver signatures uniquely on
 * each build 13954591 executable and checks the 3 position-independent detour windows. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "signatures.h"
#include "host_image.h"
#include "x64_len.h"
#include "pose_driver.h"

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

static void check_image(const char *path)
{
    static const uint32_t stolen[5] = {
        SH_POSE_DRIVER_EVALUATE_STOLEN,
        SH_POSE_DRIVER_FINALIZE_STOLEN,
        0,
        SH_POSE_DRIVER_COMPILE_STOLEN,
        0
    };
    wchar_t wide[MAX_PATH];
    uint32_t size = 0;
    uint8_t *base = test_image_read32(path, &size);
    const sh_build_identity *identity;
    int i;
    if (!base) { printf("FAIL cannot map %s\n", path); g_fail = 1; return; }
    MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH);
    identity = sh_host_test_bind_image(base, wide);
    if (!identity) { printf("FAIL %s is not a supported executable\n", path); g_fail = 1; free(base); return; }
    printf("image %s: %s\n", path, identity->label);
    for (i = 0; i < 5; i++) {
        static const sh_sig_id ids[5] = { SH_SIG_EvaluateJob, SH_SIG_FinalizePose, SH_SIG_ApplyJointMods,
                                          SH_SIG_CompileAnimGraph, SH_SIG_SetNormalizedPhase };
        const sig_entry *s = &SH_SIGNATURES[ids[i]];
        uint32_t rva = identity->vulkan ? s->rva_vk : s->rva_gl;
        uint32_t hits[4] = {0};
        sig_result r;
        CHECK(sig_resolve_one(base, s, &r) == SIG_OK && r.rva == rva);
        CHECK(scan(base, s->pattern, hits, 4) == 1 && hits[0] == rva);
        if (stolen[i]) {
            uint32_t w = 0;
            while (w < stolen[i]) {
                unsigned flags = 0;
                size_t len = sh_x64_insn_len(base + rva + w, 32, &flags);
                if (!len) break;
                CHECK(!(flags & (SH_X64_RIP_RELATIVE | SH_X64_BRANCH_REL | SH_X64_LEAVES)));
                w += (uint32_t)len;
            }
            CHECK(w == stolen[i]);
        }
    }
    free(base);
}

int main(int argc, char **argv)
{
    int i;
    if (argc < 2) {
        printf("pose_driver_sigs_test: SKIP (pass DOOMx64vk.exe / DOOMx64.exe)\n");
        return 0;
    }
    for (i = 1; i < argc; i++) check_image(argv[i]);
    if (!g_fail) printf("pose_driver_sigs_test: PASS\n");
    return g_fail ? 1 : 0;
}
