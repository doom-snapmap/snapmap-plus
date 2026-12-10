/* Signature resolution (signatures.h): a signature resolves at its recorded RVA for the host's renderer, and
 * only when the whole pattern holds. sig_scan_one is the masked whole-image scan that derives and audits those
 * RVAs. */
#include "image_view.h"
#include "safe_read.h"
#include "signatures.h"
#include "host_image.h"
#include <string.h>


/* Pattern compilation and matching. */

#define SIG_MAX_PATTERN 256   /* Maximum supported pattern length. */

static int parse_token(const char *tok, size_t len, uint8_t *b, uint8_t *m)
{
    if (len == 1 && tok[0] == '?') { *b = 0; *m = 0; return 1; }
    if (len == 2 && tok[0] == '?' && tok[1] == '?') { *b = 0; *m = 0; return 1; }
    if (len != 2) return 0;
    int hi = -1, lo = -1;
    for (int i = 0; i < 2; i++) {
        char c = tok[i];
        int v;
        if (c >= '0' && c <= '9') v = c - '0';
        else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
        else return 0;
        if (i == 0) hi = v; else lo = v;
    }
    *b = (uint8_t)((hi << 4) | lo);
    *m = 0xFF;
    return 1;
}

static size_t compile_pattern(const char *pattern, uint8_t *pat, uint8_t *mask, size_t cap)
{
    size_t n = 0;
    const char *p = pattern;
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        const char *tok = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        size_t len = (size_t)(p - tok);
        if (n >= cap) return 0;
        if (!parse_token(tok, len, &pat[n], &mask[n])) return 0;
        n++;
    }
    return n;
}

#ifdef SH_SIGNATURE_SCAN_TESTING
static void longest_fixed_run(const uint8_t *mask, size_t n, size_t *off, size_t *len)
{
    size_t best_off = 0, best_len = 0, cur_off = 0, run = 0;
    for (size_t i = 0; i < n; i++) {
        if (mask[i]) {
            if (run == 0) cur_off = i;
            run++;
            if (run > best_len) { best_len = run; best_off = cur_off; }
        } else {
            run = 0;
        }
    }
    *off = best_off; *len = best_len;
}

static int matches_at(const uint8_t *blob, const uint8_t *pat, const uint8_t *mask, size_t n, size_t i)
{
    for (size_t k = 0; k < n; k++)
        if (mask[k] && blob[i + k] != pat[k]) return 0;
    return 1;
}

static long find_bytes(const uint8_t *blob, size_t end, const uint8_t *needle, size_t nn, size_t start)
{
    if (nn == 0 || nn > end) return -1;
    size_t last = end - nn;
    for (size_t i = start; i <= last; i++) {
        if (blob[i] == needle[0] && memcmp(blob + i, needle, nn) == 0)
            return (long)i;
    }
    return -1;
}
#endif

/* Mapped executable sections. */

typedef struct exec_section {
    const uint8_t *base;   /* module_base + VirtualAddress (mapped) */
    uint32_t       vaddr;  /* RVA of the section */
    uint32_t       vsize;  /* mapped size to scan */
} exec_section;

#define MAX_SECTIONS 64

static int collect_exec_sections(const uint8_t *module_base, exec_section *out, int cap)
{
    const IMAGE_NT_HEADERS64 *nt = sh_pe_headers(module_base);
    if (!nt) return -1;

    const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    int n = nt->FileHeader.NumberOfSections;
    int count = 0;
    for (int i = 0; i < n && count < cap; i++) {
        if (!(sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        uint32_t vsize = sh_pe_section_span(&sec[i]);
        if (vsize == 0) continue;
        out[count].base  = module_base + sec[i].VirtualAddress;
        out[count].vaddr = sec[i].VirtualAddress;
        out[count].vsize = vsize;
        count++;
    }
    return count;
}

static void reset(const sig_entry *sig, sig_result *out)
{
    out->name = sig->name;
    out->status = SIG_NOT_FOUND;
    out->addr = 0;
    out->rva = 0;
}

#ifdef SH_SIGNATURE_SCAN_TESTING
/* Scanning (the developer tool that derives and audits recorded RVAs). */

sig_status sig_scan_one(const uint8_t *module_base, const sig_entry *sig, sig_result *out)
{
    uint8_t pat[SIG_MAX_PATTERN], mask[SIG_MAX_PATTERN];
    exec_section secs[MAX_SECTIONS];
    size_t n, a_off, a_len;
    int nsec, hits = 0;
    uintptr_t found_addr = 0;
    uint32_t found_rva = 0;
    reset(sig, out);

    n = compile_pattern(sig->pattern, pat, mask, SIG_MAX_PATTERN);
    if (n == 0) { out->status = SIG_BAD_PATTERN; return out->status; }
    nsec = collect_exec_sections(module_base, secs, MAX_SECTIONS);
    if (nsec < 0) { out->status = SIG_BAD_MODULE; return out->status; }
    longest_fixed_run(mask, n, &a_off, &a_len);
    if (a_len == 0) { out->status = SIG_BAD_PATTERN; return out->status; }  /* all-wildcard: not a real sig */
    const uint8_t *anchor = pat + a_off;

    for (int s = 0; s < nsec && hits < 2; s++) {
        const uint8_t *blob = secs[s].base;
        uint32_t       size = secs[s].vsize;
        if (size < n) continue;
        size_t scan_end = size;
        size_t pos = a_off;
        __try {
            for (;;) {
                long apos = find_bytes(blob, scan_end, anchor, a_len, pos);
                if (apos < 0) break;
                long start = apos - (long)a_off;
                if (start < 0) { pos = (size_t)apos + 1; continue; }
                if ((size_t)start + n > scan_end) break;
                if (matches_at(blob, pat, mask, n, (size_t)start)) {
                    hits++;
                    if (hits == 1) {
                        found_rva  = secs[s].vaddr + (uint32_t)start;
                        found_addr = (uintptr_t)(blob + start);
                    } else {
                        break;
                    }
                }
                pos = (size_t)apos + 1;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            /* Stops this section at an unreadable page, keeping the matches found so far. */
        }
    }

    if (hits == 0) return out->status;
    if (hits > 1) { out->status = SIG_AMBIGUOUS; return out->status; }
    out->status = SIG_OK;
    out->addr = found_addr;
    out->rva = found_rva;
    return SIG_OK;
}
#endif

/* Resolution. */

sig_status sig_resolve_one(const uint8_t *module_base, const sig_entry *sig, sig_result *out)
{
    uint8_t pat[SIG_MAX_PATTERN], mask[SIG_MAX_PATTERN], live[SIG_MAX_PATTERN];
    exec_section secs[MAX_SECTIONS];
    size_t n, i;
    uint32_t rva;
    int nsec, s;
    reset(sig, out);

    n = compile_pattern(sig->pattern, pat, mask, SIG_MAX_PATTERN);
    if (n == 0) { out->status = SIG_BAD_PATTERN; return out->status; }
    nsec = collect_exec_sections(module_base, secs, MAX_SECTIONS);
    if (nsec < 0) { out->status = SIG_BAD_MODULE; return out->status; }
    rva = sh_host_image_rva(module_base, sig->rva_vk, sig->rva_gl);
    if (rva == 0) return out->status;   /* not the supported build, or none for this renderer */
    for (s = 0; s < nsec; s++)
        if (rva >= secs[s].vaddr && rva - secs[s].vaddr <= secs[s].vsize &&
            n <= secs[s].vsize - (rva - secs[s].vaddr)) break;
    if (s == nsec || !sh_safe_read(module_base + rva, live, n)) return out->status;
    out->rva = rva;
    for (i = 0; i < n; i++)
        if (mask[i] && live[i] != pat[i]) { out->status = SIG_CHANGED; return out->status; }
    out->status = SIG_OK;
    out->addr = (uintptr_t)(module_base + rva);
    return SIG_OK;
}

/* The generated tables, and the boot results. */

static sig_result g_results[SH_SIG_COUNT];

static int valid_id(sh_sig_id id) { return (int)id >= 0 && (int)id < SH_SIG_COUNT; }

/* The four bytes at p as a signed 32-bit displacement, or 0 when unreadable. */
static int read_rel32(const uint8_t *p, int32_t *out)
{
    return sh_safe_read(p, out, sizeof *out);
}

/* 1 when the NUL-terminated `text` lies at module_base + rva, inside the image. */
static int image_string_is(const uint8_t *module_base, int64_t rva, const char *text)
{
    const IMAGE_NT_HEADERS64 *nt = sh_pe_headers(module_base);
    char live[128];
    size_t len = strlen(text);
    if (!nt || rva < 0 || len + 1 > sizeof live || (uint64_t)rva + len + 1 > nt->OptionalHeader.SizeOfImage) return 0;
    if (!sh_safe_read(module_base + rva, live, len + 1)) return 0;
    return !memcmp(live, text, len) && live[len] == '\0';
}

/* The callee of the E8 at `at`, as an RVA, or -1. */
static int64_t call_target(const uint8_t *module_base, uint32_t rva, uint32_t at)
{
    uint8_t op;
    int32_t rel;
    if (!sh_safe_read(module_base + rva + at, &op, 1) || op != 0xE8 || !read_rel32(module_base + rva + at + 1, &rel))
        return -1;
    return (int64_t)rva + at + 5 + rel;
}

/* The RVA a lea r64,[rip+disp32] at `rva` names, or -1. */
static int64_t lea_target(const uint8_t *module_base, int64_t rva, int rdx_only)
{
    uint8_t op[3];
    int32_t disp;
    if (rva < 0 || !sh_safe_read(module_base + rva, op, sizeof op)) return -1;
    if ((op[0] & 0xFB) != 0x48 || op[1] != 0x8D || (op[2] & 0xC7) != 0x05) return -1;
    if (rdx_only && (op[0] != 0x48 || op[2] != 0x15)) return -1;
    if (!read_rel32(module_base + rva + 3, &disp)) return -1;
    return rva + 7 + disp;
}

/* Whether a resolved signature passes one identity check; `target` is the call check's resolved target. */
static int check_holds(const uint8_t *module_base, const sh_sig_check *c, uint32_t rva, const sig_result *target)
{
    int64_t callee;
    switch (c->kind) {
    case SH_SIG_CHECK_CALL:
        callee = call_target(module_base, rva, c->at);
        return target && target->status == SIG_OK && callee >= 0 && (uint64_t)callee == target->rva;
    case SH_SIG_CHECK_LEA_STRING:
        return image_string_is(module_base, lea_target(module_base, (int64_t)rva + c->at, 0), c->text);
    case SH_SIG_CHECK_CALLEE_LEA_STRING:
        callee = call_target(module_base, rva, c->at);
        if (callee < 0) return 0;
        for (int i = 0; i < 0x40; i++) {
            int64_t named = lea_target(module_base, callee + i, 1);
            if (named >= 0) return image_string_is(module_base, named, c->text);
        }
        return 0;
    default:
        return 0;
    }
}

static void fail_check(sig_result *r)
{
    r->status = SIG_CHANGED;
    r->addr = 0;
}

sig_status sh_sig_resolve_as(const uint8_t *module_base, const sig_entry *sig, sh_sig_id checks_of, sig_result *out)
{
    if (!out) return SIG_BAD_PATTERN;
    memset(out, 0, sizeof *out);
    if (!sig || !sig->pattern) { out->status = SIG_BAD_PATTERN; return SIG_BAD_PATTERN; }
    if (sig_resolve_one(module_base, sig, out) != SIG_OK) return out->status;
    for (size_t k = 0; k < SH_SIGNATURE_CHECK_COUNT; k++) {
        const sh_sig_check *c = &SH_SIGNATURE_CHECKS[k];
        sig_result target;
        if (c->sig != checks_of) continue;
        if (c->kind == SH_SIG_CHECK_CALL) sig_resolve_one(module_base, &SH_SIGNATURES[c->target], &target);
        if (!check_holds(module_base, c, out->rva, c->kind == SH_SIG_CHECK_CALL ? &target : NULL)) {
            fail_check(out);
            break;
        }
    }
    return out->status;
}

sig_status sh_sig_resolve_id(const uint8_t *module_base, sh_sig_id id, sig_result *out)
{
    if (!valid_id(id)) {
        if (out) { memset(out, 0, sizeof *out); out->status = SIG_BAD_PATTERN; }
        return SIG_BAD_PATTERN;
    }
    return sh_sig_resolve_as(module_base, &SH_SIGNATURES[id], id, out);
}

/* Every signature into results[0..SH_SIG_COUNT), then the checks against those results. */
static size_t resolve_into(const uint8_t *module_base, sig_result *results)
{
    size_t ok = 0;
    for (size_t i = 0; i < SH_SIG_COUNT; i++) sig_resolve_one(module_base, &SH_SIGNATURES[i], &results[i]);
    for (size_t k = 0; k < SH_SIGNATURE_CHECK_COUNT; k++) {
        const sh_sig_check *c = &SH_SIGNATURE_CHECKS[k];
        sig_result *r = &results[c->sig];
        if (r->status == SIG_OK &&
            !check_holds(module_base, c, r->rva, c->kind == SH_SIG_CHECK_CALL ? &results[c->target] : NULL))
            fail_check(r);
    }
    for (size_t i = 0; i < SH_SIG_COUNT; i++) ok += results[i].status == SIG_OK;
    return ok;
}

size_t sh_sigs_resolve(const uint8_t *module_base)
{
    return resolve_into(module_base, g_results);
}

size_t sig_resolve_all(const uint8_t *module_base, sig_result *results, size_t cap)
{
    if (!results) return 0;
    if (cap >= SH_SIG_COUNT) return resolve_into(module_base, results);
    {
        size_t ok = 0;
        for (size_t i = 0; i < cap; i++) ok += sh_sig_resolve_id(module_base, (sh_sig_id)i, &results[i]) == SIG_OK;
        return ok;
    }
}

const sig_result *sh_sig_results(void) { return g_results; }

int sh_sig_available(sh_sig_id id)
{
    return valid_id(id) && g_results[id].status == SIG_OK && g_results[id].addr != 0;
}

uintptr_t sh_sig_address(sh_sig_id id)
{
    return sh_sig_available(id) ? g_results[id].addr : 0;
}

const sig_result *sh_sig_result(sh_sig_id id)
{
    if (!valid_id(id)) return NULL;
    if (!g_results[id].name) g_results[id].name = SH_SIGNATURES[id].name;
    return &g_results[id];
}

const char *sh_sig_name(sh_sig_id id) { return valid_id(id) ? SH_SIGNATURES[id].name : "?"; }

const char *sh_sig_file(sh_sig_id id) { return valid_id(id) ? SH_SIGNATURE_FILES[SH_SIGNATURE_FILE[id]] : "?"; }

sh_sig_id sh_sig_find(const char *name)
{
    size_t lo = 0, hi = SH_SIG_COUNT;
    if (!name) return SH_SIG_NONE;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = strcmp(SH_SIGNATURES[mid].name, name);
        if (c == 0) return (sh_sig_id)mid;
        if (c < 0) lo = mid + 1; else hi = mid;
    }
    return SH_SIG_NONE;
}

void sh_sig_set_result(sh_sig_id id, sig_status status, uintptr_t addr)
{
    if (!valid_id(id)) return;
    g_results[id].name = SH_SIGNATURES[id].name;
    g_results[id].status = status;
    g_results[id].addr = status == SIG_OK ? addr : 0;
    g_results[id].rva = 0;
}

uintptr_t sig_addr_by_name(const sig_result *results, size_t n, const char *name)
{
    return (uintptr_t)sig_pointer(results, n, name);
}

size_t sig_db_count(void) { return SH_SIG_COUNT; }

#ifdef SH_SIGNATURE_SCAN_TESTING
size_t sig_pattern_bytes(const char *pattern, uint8_t *bytes, uint8_t *mask, size_t cap)
{
    return pattern ? compile_pattern(pattern, bytes, mask, cap) : 0;
}

int sh_sig_checks_hold(const uint8_t *module_base, sh_sig_id id, uint32_t rva)
{
    for (size_t k = 0; k < SH_SIGNATURE_CHECK_COUNT; k++) {
        const sh_sig_check *c = &SH_SIGNATURE_CHECKS[k];
        sig_result target;
        if (c->sig != id) continue;
        if (c->kind == SH_SIG_CHECK_CALL) sig_resolve_one(module_base, &SH_SIGNATURES[c->target], &target);
        if (!check_holds(module_base, c, rva, c->kind == SH_SIG_CHECK_CALL ? &target : NULL)) return 0;
    }
    return 1;
}
#endif

static const struct { const char *name, *reason; } sig_status_text[] = {
    {"OK", "found"},
    {"NOT_FOUND", "not found at its recorded address"},
    {"AMBIGUOUS", "the pattern matches more than once"},
    {"BAD_PATTERN", "the signature is malformed"},
    {"BAD_MODULE", "the game image is unreadable"},
    {"CHANGED", "the game's code there has been changed in memory, probably by another program"}
};

const char *sig_status_reason(sig_status status)
{
    if ((unsigned)status > SIG_CHANGED) status = SIG_NOT_FOUND;
    return sig_status_text[status].reason;
}

const char *sig_status_name(sig_status status)
{
    return (unsigned)status <= SIG_CHANGED ? sig_status_text[status].name : "?";
}

#include "signatures_table.gen.h"
