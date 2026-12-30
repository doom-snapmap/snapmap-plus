/* Check the generated table with the same parser and instruction decoder as
 * the image tests. Only sig_test can verify actual operands and callees. */
#include "detour_audit.h"

static int errors;
static void reject(sh_sig_id id, const char *why)
{
    fprintf(stderr, "%s (%s): %s\n", sh_sig_name(id), sh_sig_file(id), why);
    errors++;
}

static void window(const sh_sig_detour *d, const uint8_t *bytes, const uint8_t *mask, size_t n)
{
    uint8_t code[48] = {0};
    window_verdict v;
    if ((d->steal && (d->steal < 5 || d->steal > 32)) ||
        (d->policy == SH_SIG_STUB && (!d->reloc || d->reloc > d->steal)) ||
        (d->policy == SH_SIG_RELOCATES && d->reloc >= d->steal)) {
        reject(d->sig, "invalid detour window or operand offset");
        return;
    }
    if (d->call_at >= 0) {
        size_t call = (size_t)d->at + d->call_at;
        if (call < n && (!mask[call] || bytes[call] != 0xe8))
            reject(d->sig, "detour does not name a direct call");
        return; /* The callee's instructions are not in the caller's pattern. */
    }
    if (d->at >= n || !mask[d->at]) {
        reject(d->sig, "missing detour prologue");
        return;
    }
    n -= d->at;
    /* A representative encoding for masked operands and register choices.
     * A final displacement may extend past the pattern, but no instruction
     * can start in that missing suffix. */
    for (size_t i = 0; i < n && i < sizeof code; ++i)
        code[i] = mask[d->at + i] ? bytes[d->at + i] : 0x90;
    if (!d->steal) {
        unsigned flags = 0;
        if (!sh_x64_stolen_boundary(code, n < 32 ? n : 32, 14, 32, &flags) ||
            (d->policy != SH_SIG_NEVER_REPLAYED && (flags & (SH_X64_RIP_RELATIVE | SH_X64_BRANCH_REL))))
            reject(d->sig, "invalid decoded window");
        return;
    }
    if (d->policy == SH_SIG_STUB) {
        /* Only the image has the complete padding after the return. */
        audit_window(code, n < d->steal ? n : d->steal, d->policy, d->reloc, &v);
    } else {
        if (n < d->steal && (d->policy != SH_SIG_RELOCATES || d->reloc >= n ||
            d->reloc + sh_x64_insn_len(code + d->reloc, sizeof code - d->reloc, NULL) != d->steal)) {
            reject(d->sig, "pattern ends before the final instruction");
            return;
        }
        audit_window(code, d->steal, d->policy, d->reloc, &v);
        if (d->policy == SH_SIG_RELOCATES && !v.notes[0]) reject(d->sig, "no relative instruction to relocate");
    }
    if (!v.ok) reject(d->sig, v.advice);
}

static int vk_only_sig(sh_sig_id id)
{
    return id == SH_SIG_VfVkClusterInit ||
           id == SH_SIG_VfVkClusterUpload ||
           id == SH_SIG_VfVkDynUboAlloc ||
           id == SH_SIG_VfVkDynUboBind ||
           id == SH_SIG_VfVkPipelineRead ||
           id == SH_SIG_VfVkStagingFlush;
}

int main(void)
{
    size_t windows = 0;
    for (int i = 0; i < SH_SIG_COUNT; ++i) {
        const sig_entry *e = &SH_SIGNATURES[i];
        uint8_t bytes[256], mask[256];
        size_t n = sig_pattern_bytes(e->pattern, bytes, mask, sizeof bytes);
        if (!n || !mask[0] || strlen(e->pattern) != 3 * n - 1) {
            reject(i, "bad pattern or mask length");
            continue;
        }
        if (!e->name[0] || (i && strcmp(SH_SIGNATURES[i-1].name, e->name) >= 0))
            reject(i, "missing, unsorted or duplicate name");
        /* Only explicit renderer-specific functions lack a counterpart. */
        if (!!e->rva_vk != (i != SH_SIG_NavRenderTargetGL) ||
            !!e->rva_gl != !vk_only_sig((sh_sig_id)i))
            reject(i, "unexpected renderer coverage");
        for (size_t k = 0; k < SH_SIGNATURE_DETOUR_COUNT; ++k) {
            const sh_sig_detour *d = &SH_SIGNATURE_DETOURS[k];
            if (d->sig != i) continue;
            ++windows;
            window(d, bytes, mask, n);
        }
    }
    printf("signature metadata: %d signatures, %zu windows, %d errors\n", SH_SIG_COUNT, windows, errors);
    return errors || !SH_SIG_COUNT || !windows || windows != SH_SIGNATURE_DETOUR_COUNT;
}
