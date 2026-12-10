/* sig_test.c -- the signature check: every entry of the signature tables (src/sdk/sigs, generated into
 * signatures_table.gen.h) against one executable, mapped by RVA and bound to its SHA-256 identity. On a build
 * 13954591 executable each pattern must match exactly once in the code, at the entry's recorded RVA for that
 * renderer (a pattern that also matches elsewhere passes only when the entry's "checks" keep the recorded match
 * alone), the boot resolution must agree, and every detour window an entry declares must be safe. A failure names
 * the table file and the entry and says what to change. On another image ("portable") only uniqueness is checked.
 *
 *   sig_test <image.exe> [portable] [--synthetic N]
 *
 * One pass over the code checks every pattern at once (an index of one rare 4-byte run per pattern), so the check
 * stays fast at thousands of signatures; --synthetic N adds N patterns cut from the image's own functions and
 * times the pass and the boot resolution at that size. Run via run-tests.ps1 -Doom / -DoomAlt. */
#include <windows.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "signatures.h"
#include "host_image.h"
#include "x64_len.h"
#include "image_map.h"
#include "detour_audit.h"

#define PAT_MAX   256
#define MAX_HITS  8
#define BUCKETS   (1u << 16)

typedef struct pattern {
    uint8_t  bytes[PAT_MAX], mask[PAT_MAX];
    size_t   n;
    size_t   anchor;      /* offset of the 4 fixed bytes indexed for the pass; SIZE_MAX when none */
    uint32_t key;
    int      next;        /* the next pattern in the same bucket, or -1 */
    size_t   hits;
    uint32_t hit_rva[MAX_HITS];
} pattern;

typedef struct code_section { const uint8_t *p; uint32_t rva, size; } code_section;

static int g_bad = 0;
static code_section g_sec[64];
static int g_nsec = 0;
static int g_head[BUCKETS];

static double ms_since(LARGE_INTEGER a, LARGE_INTEGER b)
{
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)f.QuadPart;
}

static uint32_t bucket_of(uint32_t key) { return (key * 2654435761u) >> 16; }

static size_t code_sections(const uint8_t *base)
{
    const IMAGE_NT_HEADERS64 *nt = (const IMAGE_NT_HEADERS64 *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
    const IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    size_t total = 0;
    g_nsec = 0;
    for (int i = 0; i < nt->FileHeader.NumberOfSections && g_nsec < 64; i++) {
        uint32_t size = s[i].Misc.VirtualSize < s[i].SizeOfRawData ? s[i].Misc.VirtualSize : s[i].SizeOfRawData;
        if (!(s[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) || !size) continue;
        g_sec[g_nsec].p = base + s[i].VirtualAddress;
        g_sec[g_nsec].rva = s[i].VirtualAddress;
        g_sec[g_nsec].size = size;
        g_nsec++;
        total += size;
    }
    return total;
}

/* Index every pattern by its rarest run of 4 fixed bytes (rarity from the code's byte-pair counts). */
static void build_index(pattern *pats, size_t count, const uint32_t *pairs)
{
    for (size_t b = 0; b < BUCKETS; b++) g_head[b] = -1;
    for (size_t i = 0; i < count; i++) {
        pattern *p = &pats[i];
        double best = 0;
        p->anchor = SIZE_MAX;
        p->hits = 0;
        for (size_t k = 0; k + 4 <= p->n; k++) {
            double score;
            if (!p->mask[k] || !p->mask[k + 1] || !p->mask[k + 2] || !p->mask[k + 3]) continue;
            score = ((double)pairs[p->bytes[k] << 8 | p->bytes[k + 1]] + 1.0) *
                    ((double)pairs[p->bytes[k + 2] << 8 | p->bytes[k + 3]] + 1.0);
            if (p->anchor == SIZE_MAX || score < best) { best = score; p->anchor = k; }
        }
        if (p->anchor == SIZE_MAX) continue;
        memcpy(&p->key, p->bytes + p->anchor, 4);
        p->next = g_head[bucket_of(p->key)];
        g_head[bucket_of(p->key)] = (int)i;
    }
}

static void record_hit(pattern *p, uint32_t rva)
{
    if (p->hits < MAX_HITS) p->hit_rva[p->hits] = rva;
    p->hits++;
}

/* One pass over the code for every indexed pattern; a pattern without 4 fixed bytes in a row is scanned alone. */
static void scan_all(pattern *pats, size_t count)
{
    for (int s = 0; s < g_nsec; s++) {
        const uint8_t *code = g_sec[s].p;
        size_t size = g_sec[s].size;
        for (size_t k = 0; k + 4 <= size; k++) {
            uint32_t key;
            int j;
            memcpy(&key, code + k, 4);
            j = g_head[bucket_of(key)];
            for (; j >= 0; j = pats[j].next) {
                pattern *p = &pats[j];
                size_t start, i;
                if (p->key != key || k < p->anchor) continue;
                start = k - p->anchor;
                if (start + p->n > size) continue;
                for (i = 0; i < p->n; i++) if (p->mask[i] && code[start + i] != p->bytes[i]) break;
                if (i == p->n) record_hit(p, g_sec[s].rva + (uint32_t)start);
            }
        }
    }
    for (size_t j = 0; j < count; j++) {
        pattern *p = &pats[j];
        if (p->anchor != SIZE_MAX) continue;
        for (int s = 0; s < g_nsec; s++)
            for (size_t k = 0; k + p->n <= g_sec[s].size; k++) {
                size_t i;
                for (i = 0; i < p->n; i++) if (p->mask[i] && g_sec[s].p[k + i] != p->bytes[i]) break;
                if (i == p->n) record_hit(p, g_sec[s].rva + (uint32_t)k);
            }
    }
}

static void list_hits(const pattern *p, char *out, size_t cap)
{
    size_t used = 0;
    out[0] = '\0';
    for (size_t i = 0; i < p->hits && i < MAX_HITS; i++)
        used += _snprintf_s(out + used, cap - used, _TRUNCATE, "%s0x%X", i ? ", " : "", p->hit_rva[i]);
    if (p->hits > MAX_HITS) _snprintf_s(out + used, cap - used, _TRUNCATE, ", ...");
}

static void fail(sh_sig_id id, const char *fmt, ...)
{
    va_list ap;
    printf("FAIL %s \"%s\": ", sh_sig_file(id), sh_sig_name(id));
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    g_bad++;
}

/* Every entry against the image: its matches, its recorded RVA, its checks and the boot resolution. */
static void check_entries(const uint8_t *base, size_t image_sz, const sh_build_identity *identity, int pinned,
                          pattern *pats, const sig_result *results, size_t *at_rva, size_t *other_renderer,
                          size_t *by_checks)
{
    const char *field = identity && identity->vulkan ? "rva_vk" : "rva_gl";
    for (size_t i = 0; i < SH_SIG_COUNT; i++) {
        const sig_entry *e = &SH_SIGNATURES[i];
        const pattern *p = &pats[i];
        sh_sig_id id = (sh_sig_id)i;
        uint32_t recorded = identity ? (identity->vulkan ? e->rva_vk : e->rva_gl) : 0;
        uint32_t kept[MAX_HITS];
        size_t nkept = 0;
        char hits[160];
        list_hits(p, hits, sizeof hits);
        for (size_t h = 0; h < p->hits && h < MAX_HITS; h++)
            if (sh_sig_checks_hold(base, id, p->hit_rva[h])) kept[nkept++] = p->hit_rva[h];
        if (pinned && !recorded) {
            /* The other renderer's function; its pattern is not resolved on this one. */
            if (results[i].status != SIG_NOT_FOUND) fail(id, "has no %s but resolved here", field);
            else if (p->hits)
                fail(id, "has no %s, but its pattern matches in this executable (%s); record that address as %s if "
                     "it is the same function, or add bytes until the pattern matches nowhere here", field, hits,
                     field);
            else { printf("--   %-34s no %s: the other renderer's function\n", e->name, field); (*other_renderer)++; }
            continue;
        }
        if (!pinned) {
            if (p->hits > MAX_HITS || nkept != 1)
                fail(id, "the pattern matches %zu place(s) (%s)%s; it must match exactly one", p->hits, hits,
                     nkept != p->hits ? " before its checks" : "");
            else printf("OK   %-34s unique at 0x%X\n", e->name, kept[0]);
            continue;
        }
        if (p->hits == 0) {
            size_t k = 0;
            if ((size_t)recorded + p->n > image_sz) {
                fail(id, "the pattern matches nowhere in the code, and %s 0x%X is outside the image", field, recorded);
                continue;
            }
            while (k < p->n && (!p->mask[k] || base[recorded + k] == p->bytes[k])) k++;
            fail(id, "the pattern matches nowhere in the code; at %s 0x%X byte +0x%X is %02X, the pattern says %02X",
                 field, recorded, (unsigned)k, k < p->n ? base[recorded + k] : 0, k < p->n ? p->bytes[k] : 0);
        } else if (p->hits > MAX_HITS) {
            fail(id, "the pattern matches %zu places (%s); add bytes until it matches only at %s 0x%X", p->hits, hits,
                 field, recorded);
        } else if (nkept == 0) {
            int there = 0;
            for (size_t h = 0; h < p->hits; h++) there |= p->hit_rva[h] == recorded;
            if (there) fail(id, "its checks fail at %s 0x%X (the pattern matches there)", field, recorded);
            else fail(id, "recorded %s 0x%X, but the pattern matches only at %s; fix %s or the pattern", field,
                      recorded, hits, field);
        } else if (nkept > 1) {
            fail(id, "the pattern matches %zu places (%s); add bytes until it matches only at %s 0x%X%s", p->hits,
                 hits, field, recorded, nkept < p->hits ? ", or a check that tells them apart" : "");
        } else if (kept[0] != recorded) {
            fail(id, "recorded %s 0x%X, but the pattern matches at 0x%X; fix %s", field, recorded, kept[0], field);
        } else if (results[i].status != SIG_OK || results[i].rva != recorded) {
            fail(id, "the boot resolution disagrees: %s at 0x%X", sig_status_name(results[i].status), results[i].rva);
        } else {
            (*at_rva)++;
            if (p->hits > 1) {
                (*by_checks)++;
                printf("OK   %-34s %s 0x%X (%zu matches: %s; its checks keep only this one)\n", e->name, field,
                       recorded, p->hits, hits);
            } else {
                printf("OK   %-34s %s 0x%X\n", e->name, field, recorded);
            }
        }
    }
}

/* Every detour window the tables declare, at the boot-resolved address. */
static void check_windows(const uint8_t *base, size_t image_size, const sig_result *results, size_t *safe)
{
    for (size_t k = 0; k < SH_SIGNATURE_DETOUR_COUNT; k++) {
        const sh_sig_detour *d = &SH_SIGNATURE_DETOURS[k];
        const sig_result *r = &results[d->sig];
        const uint8_t *code;
        uint32_t rva;
        window_verdict v;
        if (r->status != SIG_OK) {
            if (sh_host_image_rva(base, SH_SIGNATURES[d->sig].rva_vk, SH_SIGNATURES[d->sig].rva_gl))
                fail(d->sig, "its detour window (in %s) cannot be audited: the signature did not resolve", d->in);
            continue;
        }
        rva = r->rva + d->at;
        if (d->call_at >= 0) {
            int32_t rel;
            if (base[rva + d->call_at] != 0xE8) {
                fail(d->sig, "its detour (in %s) is in the callee of the call at +0x%X, but no E8 is there", d->in,
                     (unsigned)(d->at + d->call_at));
                continue;
            }
            memcpy(&rel, base + rva + d->call_at + 1, 4);
            rva = (uint32_t)((int64_t)rva + d->call_at + 5 + rel);
        }
        if ((size_t)rva + 48 > image_size) { fail(d->sig, "its detour window (in %s) lies outside the image", d->in); continue; }
        code = base + rva;
        if (!d->steal) {
            unsigned flags = 0;
            size_t boundary = sh_x64_stolen_boundary(code, 32, 14, 32, &flags);
            int ok = boundary != 0 &&
                     (d->policy == SH_SIG_NEVER_REPLAYED || !(flags & (SH_X64_RIP_RELATIVE | SH_X64_BRANCH_REL)));
            if (!ok) fail(d->sig, "its window (in %s), decoded at install, %s", d->in,
                          boundary ? "holds a relative operand the trampoline would replay" : "cannot be decoded");
            else { printf("OK   window %-27s 0x%07X decoded at install, %zu bytes (%s)\n", sh_sig_name(d->sig), rva,
                          boundary, d->in); (*safe)++; }
            continue;
        }
        audit_window(code, d->steal, d->policy, d->reloc, &v);
        if (!v.ok) fail(d->sig, "its %u-byte detour window (in %s, at 0x%X) is unsafe: %s", d->steal, d->in, rva, v.advice);
        else { printf("OK   window %-27s 0x%07X %2u bytes  %-14s %s (%s)\n", sh_sig_name(d->sig), rva, d->steal,
                      v.notes, v.verdict, d->in); (*safe)++; }
    }
}

/* Engine facts a few features bind beyond their signatures. */
static void check_bindings(const uint8_t *base, size_t image_sz, const sh_build_identity *identity,
                           const sig_result *results)
{
    /* The decl registry: the anchor's MOV RCX,[rip] names the registry whose vtable +0x38/+0x58 are the resolved
     * DeclRegisterFile and DeclTypeByName. */
    {
        const sig_result *anchor = &results[SH_SIG_DeclRegistryAnchor];
        const sig_result *type_method = &results[SH_SIG_DeclTypeByName];
        const sig_result *register_method = &results[SH_SIG_DeclRegisterFile];
        const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
        uint64_t preferred = nt->OptionalHeader.ImageBase;
        if (anchor->status != SIG_OK || type_method->status != SIG_OK || register_method->status != SIG_OK) {
            printf("FAIL decl-registry ABI: prerequisite signature missing\n");
            g_bad++;
        } else {
            const uint8_t *mov = base + anchor->rva + 0x10;
            int32_t disp = 0;
            const uint8_t *slot;
            uint64_t registry_va = 0, vtable_va = 0, type_va = 0, register_va = 0;
            int abi_ok = mov[0] == 0x48 && mov[1] == 0x8B && mov[2] == 0x0D;
            memcpy(&disp, mov + 3, sizeof(disp));
            slot = mov + 7 + disp;
            if (abi_ok && slot >= base && slot + 8 <= base + image_sz) memcpy(&registry_va, slot, sizeof(registry_va));
            else abi_ok = 0;
            if (abi_ok && registry_va >= preferred && registry_va - preferred + 8 <= image_sz)
                memcpy(&vtable_va, base + (size_t)(registry_va - preferred), sizeof(vtable_va));
            else abi_ok = 0;
            if (abi_ok && vtable_va >= preferred && vtable_va - preferred + 0x60 <= image_sz) {
                const uint8_t *vtable = base + (size_t)(vtable_va - preferred);
                memcpy(&register_va, vtable + 0x38, sizeof(register_va));
                memcpy(&type_va, vtable + 0x58, sizeof(type_va));
            } else abi_ok = 0;
            if (!abi_ok || type_va != preferred + type_method->rva || register_va != preferred + register_method->rva) {
                printf("FAIL decl-registry ABI: registry=0x%llx vtable=0x%llx register=0x%llx type=0x%llx\n",
                       (unsigned long long)registry_va, (unsigned long long)vtable_va,
                       (unsigned long long)register_va, (unsigned long long)type_va);
                g_bad++;
            } else printf("OK   decl-registry ABI: anchor -> registry; vtable +0x38/+0x58 match the resolved methods\n");
        }
    }
    /* Grid-room tree cleanup: GridReapplyEntityTree calls the resolved GridEntityTree (+0x17) and
     * GridApplyEntityTree (+0x25) before its destructor (+0x38) and sized delete (+0x45) calls. */
    if (identity) {
        const sig_result *re = &results[SH_SIG_GridReapplyEntityTree], *tree = &results[SH_SIG_GridEntityTree],
                         *apply = &results[SH_SIG_GridApplyEntityTree];
        int ok_tree = 0;
        if (re->status == SIG_OK && tree->status == SIG_OK && apply->status == SIG_OK) {
            const uint8_t *p = base + re->rva;
            int32_t d1, d2;
            memcpy(&d1, p + 0x18, 4);
            memcpy(&d2, p + 0x26, 4);
            ok_tree = p[0x17] == 0xE8 && p[0x25] == 0xE8 && p[0x38] == 0xE8 && p[0x45] == 0xE8 &&
                      (uint32_t)(re->rva + 0x1c + d1) == tree->rva && (uint32_t)(re->rva + 0x2a + d2) == apply->rva;
        }
        if (!ok_tree) { printf("FAIL grid-room tree cleanup: GridReapplyEntityTree calls do not match\n"); g_bad++; }
        else printf("OK   grid-room tree cleanup decodes from GridReapplyEntityTree\n");
    }
}

/* N patterns of 32 bytes cut at function starts (after int3 padding) spread over the code, with the 4 bytes at
 * +20 wildcarded; their RVAs as both renderers' recorded RVA. */
static size_t synthetic(pattern *pats, sig_entry *entries, char *text, size_t want)
{
    size_t starts = 0, made = 0, step;
    for (int s = 0; s < g_nsec; s++)
        for (size_t k = 1; k + 32 <= g_sec[s].size; k++) starts += g_sec[s].p[k - 1] == 0xCC && g_sec[s].p[k] != 0xCC;
    step = starts / (want + 1);
    if (!step) step = 1;
    starts = 0;
    for (int s = 0; s < g_nsec && made < want; s++)
        for (size_t k = 1; k + 32 <= g_sec[s].size && made < want; k++) {
            pattern *p = &pats[made];
            char *t = text + made * 100;
            if (!(g_sec[s].p[k - 1] == 0xCC && g_sec[s].p[k] != 0xCC) || starts++ % step) continue;
            p->n = 32;
            for (size_t i = 0; i < 32; i++) {
                p->bytes[i] = g_sec[s].p[k + i];
                p->mask[i] = (i >= 20 && i < 24) ? 0 : 0xFF;
                if (p->mask[i]) sprintf(t + i * 3, "%02X ", p->bytes[i]); else memcpy(t + i * 3, "?? ", 4);
            }
            t[95] = '\0';
            entries[made].name = "synthetic";
            entries[made].pattern = t;
            entries[made].rva_vk = entries[made].rva_gl = g_sec[s].rva + (uint32_t)k;
            made++;
        }
    return made;
}

int main(int argc, char **argv)
{
    int pinned = 1;
    size_t want_synthetic = 0, image_sz = 0, code_size;
    uint8_t *base;
    const sh_build_identity *identity;
    wchar_t wide[MAX_PATH];
    pattern *pats;
    static uint32_t pairs[1u << 16];
    static sig_result results[SH_SIG_COUNT];
    LARGE_INTEGER t0, t1, t2, t3;
    size_t at_rva = 0, other_renderer = 0, by_checks = 0, safe = 0;

    if (argc < 2) { fprintf(stderr, "usage: sig_test <DOOMx64vk.exe|DOOMx64.exe> [portable] [--synthetic N]\n"); return 2; }
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "portable")) pinned = 0;
        else if (!strcmp(argv[i], "--synthetic") && i + 1 < argc) want_synthetic = (size_t)atoi(argv[++i]);
    }
    base = test_image_read(argv[1], &image_sz, NULL);
    if (!base) { fprintf(stderr, "sig_test: cannot map %s\n", argv[1]); return 2; }
    MultiByteToWideChar(CP_ACP, 0, argv[1], -1, wide, MAX_PATH);
    identity = sh_host_test_bind_image(base, wide);
    if (!identity) pinned = 0;
    printf("image %s: %s, %s mode\n", argv[1], identity ? identity->label : "not a supported executable (cross-check only)",
           pinned ? "recorded-RVA" : "portable");

    /* The patterns, the code's byte-pair counts and the index. */
    pats = (pattern *)calloc(SH_SIG_COUNT + 1, sizeof *pats);
    if (!pats) return 2;
    for (size_t i = 0; i < SH_SIG_COUNT; i++) {
        pats[i].n = sig_pattern_bytes(SH_SIGNATURES[i].pattern, pats[i].bytes, pats[i].mask, PAT_MAX);
        if (!pats[i].n) fail((sh_sig_id)i, "the pattern is malformed");
    }
    code_size = code_sections(base);
    QueryPerformanceCounter(&t0);
    for (int s = 0; s < g_nsec; s++)
        for (size_t k = 0; k + 1 < g_sec[s].size; k++) pairs[g_sec[s].p[k] << 8 | g_sec[s].p[k + 1]]++;
    build_index(pats, SH_SIG_COUNT, pairs);
    QueryPerformanceCounter(&t1);
    scan_all(pats, SH_SIG_COUNT);
    QueryPerformanceCounter(&t2);
    (void)sig_resolve_all(base, results, SH_SIG_COUNT);
    QueryPerformanceCounter(&t3);
    printf("timing: %zu signatures; index %.1f ms; one pass over %.1f MB of code %.1f ms; recorded-RVA resolution "
           "with checks %.3f ms\n", (size_t)SH_SIG_COUNT, ms_since(t0, t1), (double)code_size / 1048576.0,
           ms_since(t1, t2), ms_since(t2, t3));

    check_entries(base, image_sz, identity, pinned, pats, results, &at_rva, &other_renderer, &by_checks);
    if (pinned) {
        check_windows(base, image_sz, results, &safe);
        check_bindings(base, image_sz, identity, results);
    }

    if (want_synthetic) {
        pattern *many = (pattern *)calloc(want_synthetic + SH_SIG_COUNT, sizeof *many);
        sig_entry *entries = (sig_entry *)calloc(want_synthetic, sizeof *entries);
        char *text = (char *)calloc(want_synthetic, 100);
        sig_result one;
        size_t made, total, resolved = 0;
        if (!many || !entries || !text) return 2;
        made = synthetic(many, entries, text, want_synthetic);
        memcpy(many + made, pats, SH_SIG_COUNT * sizeof *many);
        total = made + SH_SIG_COUNT;
        QueryPerformanceCounter(&t0);
        build_index(many, total, pairs);
        QueryPerformanceCounter(&t1);
        scan_all(many, total);
        QueryPerformanceCounter(&t2);
        for (size_t i = 0; i < made; i++) resolved += sig_resolve_one(base, &entries[i], &one) == SIG_OK;
        (void)sig_resolve_all(base, results, SH_SIG_COUNT);
        QueryPerformanceCounter(&t3);
        printf("timing (synthetic): %zu signatures (%zu cut from the code + %zu real); index %.1f ms; one pass %.1f ms; "
               "recorded-RVA resolution %.3f ms (%zu of the cut ones resolved)\n", total, made, (size_t)SH_SIG_COUNT,
               ms_since(t0, t1), ms_since(t1, t2), ms_since(t2, t3), resolved);
        free(many); free(entries); free(text);
    }

    printf("======================================================================\n");
    printf("signatures [%s]: %zu entries; %zu at their recorded RVA (%zu kept unique by their checks), %zu the other "
           "renderer's; %zu detour windows safe of %zu; %d failed\n", pinned ? "recorded-RVA" : "portable",
           (size_t)SH_SIG_COUNT, at_rva, by_checks, other_renderer, safe, (size_t)SH_SIGNATURE_DETOUR_COUNT, g_bad);
    free(pats);
    free(base);
    return g_bad ? 1 : 0;
}
