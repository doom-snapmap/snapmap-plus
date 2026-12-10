/* Engine function signatures for build 13954591 (host_image.h). Every signature is an entry of a table in
 * src/sdk/sigs (one JSON file per script module, one per product feature under backend/), generated into
 * signatures.gen.h (the SH_SIG_<Name> ids) and signatures_table.gen.h (the tables) by
 * tools/signatures/gen_signatures.js. Each entry records its RVA in both executables and resolves at run time only
 * there, and only when its whole masked pattern and its identity checks hold. The boot resolves every entry once
 * (sh_sigs_resolve); a signature that fails disables only the code that needs it (sh_sig_available).
 * sig_scan_one (whole-image scan) derives and audits the RVAs offline. */
#ifndef BACKEND_SIGNATURES_H
#define BACKEND_SIGNATURES_H

#include <windows.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "signatures.gen.h"

/* IDA-style pattern with ?/?? wildcards. rva_vk / rva_gl are the function's
 * RVAs in the two build 13954591 executables; 0 = not on that renderer. The
 * globals table's code-site anchors (engine_globals.c) are checked the same way. */
typedef struct sig_entry {
    const char *name;
    const char *pattern;
    uint32_t    rva_vk;      /* DOOMx64vk.exe build 13954591 */
    uint32_t    rva_gl;      /* DOOMx64.exe build 13954591 */
} sig_entry;

typedef enum sig_status {
    SIG_OK = 0,
    SIG_NOT_FOUND,      /* no recorded RVA for this host, or (scan) zero matches */
    SIG_AMBIGUOUS,      /* (scan) more than one match -- not an identification */
    SIG_BAD_PATTERN,    /* empty / malformed pattern, or pattern longer than the scan buffer */
    SIG_BAD_MODULE,     /* the module base is not a parseable PE32+ image */
    SIG_CHANGED         /* the bytes at the recorded RVA differ from the pattern, or an identity check failed */
} sig_status;

typedef struct sig_result {
    const char *name;
    sig_status  status;
    uintptr_t   addr;   /* module_base + rva when SIG_OK, else 0 */
    uint32_t    rva;    /* the RVA resolved or checked, or 0 */
} sig_result;

/* ---------------------------------------------------------------- the generated tables */

/* Every signature, sorted by name and indexed by sh_sig_id; SH_SIGNATURES[SH_SIG_COUNT] is a NULL terminator. */
extern const sig_entry SH_SIGNATURES[];
/* The table file of each signature (SH_SIGNATURE_FILES[SH_SIGNATURE_FILE[id]], "src/sdk/sigs/<file>.json"). */
extern const char *const SH_SIGNATURE_FILES[];
extern const unsigned char SH_SIGNATURE_FILE[];

/* An identity check, beyond the pattern, that a signature's address must pass: the JSON entry's "checks". */
typedef enum sh_sig_check_kind {
    SH_SIG_CHECK_CALL = 1,          /* the E8 at +at calls signature `target` */
    SH_SIG_CHECK_LEA_STRING,        /* the lea r64,[rip+disp32] at +at names the NUL-terminated `text` */
    SH_SIG_CHECK_CALLEE_LEA_STRING  /* the E8 at +at calls a function whose first lea rdx,[rip+disp32] within
                                       0x40 bytes names `text` */
} sh_sig_check_kind;
typedef struct sh_sig_check {
    sh_sig_id   sig;
    int         kind;       /* sh_sig_check_kind */
    uint32_t    at;
    sh_sig_id   target;     /* SH_SIG_CHECK_CALL, else SH_SIG_NONE */
    const char *text;       /* the string checks, else NULL */
} sh_sig_check;
extern const sh_sig_check SH_SIGNATURE_CHECKS[];
extern const size_t SH_SIGNATURE_CHECK_COUNT;

/* A detour window the product writes in a signature's function: the JSON entry's "detours", audited on both
 * executables by tests/sig_test.c (ends on an instruction boundary; a replayed window is position independent
 * except where the hook relocates). */
typedef enum sh_sig_policy {
    SH_SIG_REPLAYS,          /* the trampoline replays the window: it must be position independent */
    SH_SIG_NEVER_REPLAYED,   /* the trampoline never runs */
    SH_SIG_RELOCATES,        /* the hook rewrites the one relative instruction at `reloc` */
    SH_SIG_STUB              /* a never-replayed stub: its ret at `reloc` is followed by int3 */
} sh_sig_policy;
typedef struct sh_sig_detour {
    sh_sig_id   sig;
    uint32_t    at;          /* offset from the signature's address */
    int32_t     call_at;     /* -1, or the offset (after `at`) of an E8 whose callee holds the window */
    uint8_t     steal;       /* the bytes the hook overwrites; 0 when decoded at install */
    uint8_t     policy;      /* sh_sig_policy */
    uint32_t    reloc;
    const char *in;          /* the source file that installs it */
} sh_sig_detour;
extern const sh_sig_detour SH_SIGNATURE_DETOURS[];
extern const size_t SH_SIGNATURE_DETOUR_COUNT;

/* ---------------------------------------------------------------- resolution and availability */

/* Resolve every signature against the host image, once, at boot: its pattern at its recorded RVA, then its
 * checks. Returns how many resolved. Before it runs, and in a build without the engine, every signature is
 * unavailable unless sh_sig_set_result set it. */
size_t sh_sigs_resolve(const uint8_t *module_base);

/* The boot results: SH_SIG_COUNT entries in sh_sig_id order. Also accepted by the name lookups below. */
const sig_result *sh_sig_results(void);

/* Whether signature `id` resolved at boot; the code that needs it stays off otherwise. */
int sh_sig_available(sh_sig_id id);
/* Its address when available, else 0. */
uintptr_t sh_sig_address(sh_sig_id id);
/* Its boot result (status, address, RVA); NULL for an id out of range. */
const sig_result *sh_sig_result(sh_sig_id id);
/* Its name, and its table file "src/sdk/sigs/<file>.json"; "?" for an id out of range. */
const char *sh_sig_name(sh_sig_id id);
const char *sh_sig_file(sh_sig_id id);
/* The id of the signature named `name` (a binary search), or SH_SIG_NONE. */
sh_sig_id sh_sig_find(const char *name);

/* Resolve one signature against any image: its pattern at its recorded RVA, then its checks (a call check's
 * target resolved against the same image). For code that is handed an image, and for tests. */
sig_status sh_sig_resolve_id(const uint8_t *module_base, sh_sig_id id, sig_result *out);
/* The same for any entry, with the identity checks of signature checks_of (tests of a lookalike). */
sig_status sh_sig_resolve_as(const uint8_t *module_base, const sig_entry *sig, sh_sig_id checks_of, sig_result *out);

/* Set the boot result of one signature: for tests and fake engines that stand in for the game. A status other
 * than SIG_OK clears the address. */
void sh_sig_set_result(sh_sig_id id, sig_status status, uintptr_t addr);

/* ---------------------------------------------------------------- one entry, and name lookups */

/* Check one signature at its recorded RVA for the host's renderer: SIG_OK,
 * SIG_CHANGED (bytes differ), or SIG_NOT_FOUND (no RVA for this host). No identity checks. */
sig_status sig_resolve_one(const uint8_t *module_base, const sig_entry *sig, sig_result *out);

/* Scan every executable section for the pattern: SIG_OK for exactly one
 * match, SIG_AMBIGUOUS, or SIG_NOT_FOUND. For deriving and auditing RVAs. */
#ifdef SH_SIGNATURE_SCAN_TESTING
sig_status sig_scan_one(const uint8_t *module_base, const sig_entry *sig, sig_result *out);
/* A pattern as bytes and a mask (0xFF fixed, 0 wildcard); 0 for a malformed one or one longer than cap. */
size_t sig_pattern_bytes(const char *pattern, uint8_t *bytes, uint8_t *mask, size_t cap);
/* Whether every identity check of signature id holds for a candidate at rva (offline audits of a match list). */
int sh_sig_checks_hold(const uint8_t *module_base, sh_sig_id id, uint32_t rva);
#endif

/* 1 when an entry recorded for one renderer only did not resolve here: it is the other renderer's function, not a
 * failure, and a count of this renderer's signatures leaves it out. */
static __inline int sh_sig_other_renderer(const sig_entry *e, const sig_result *r)
{
    return (!e->rva_vk || !e->rva_gl) && r->status == SIG_NOT_FOUND;
}

/* The result named name, or NULL. An array of SH_SIG_COUNT results (sh_sig_results(), or one sig_resolve_all filled)
 * is in id order, which is name order, so it is searched by halves; any other array, and a name the halves miss, by
 * a plain scan. Inline, so a test that links no signature table can use it. */
static __inline const sig_result *sig_lookup(const sig_result *results, size_t n, const char *name)
{
    size_t lo = 0, hi = n, i;
    if (!results || !name) return NULL;
    if (n == (size_t)SH_SIG_COUNT) {
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            int c;
            if (!results[mid].name) break;
            c = strcmp(results[mid].name, name);
            if (!c) return &results[mid];
            if (c < 0) lo = mid + 1; else hi = mid;
        }
    }
    for (i = 0; i < n; i++)
        if (results[i].name && !strcmp(results[i].name, name)) return &results[i];
    return NULL;
}

static __inline const sig_result *sig_ok(const sig_result *results, size_t n, const char *name)
{
    const sig_result *r = sig_lookup(results, n, name);
    return r && r->status == SIG_OK ? r : NULL;
}

static __inline void *sig_pointer(const sig_result *results, size_t n, const char *name)
{
    const sig_result *r = sig_ok(results, n, name);
    return r ? (void *)r->addr : NULL;
}

/* The address of the SIG_OK result named name, or 0. */
uintptr_t sig_addr_by_name(const sig_result *results, size_t n, const char *name);

/* Every signature resolved into results (cap >= SH_SIG_COUNT for all of them), in sh_sig_id order, with its
 * checks; returns the number with SIG_OK. Does not change the boot results. */
size_t sig_resolve_all(const uint8_t *module_base, sig_result *results, size_t cap);

/* The number of signatures (SH_SIG_COUNT). There is no cap: a results array of SIG_RESULTS_MAX holds them all. */
size_t sig_db_count(void);
#define SIG_RESULTS_MAX SH_SIG_COUNT

/* A short reason for a status, for logs and the feature-health table. */
const char *sig_status_reason(sig_status status);
const char *sig_status_name(sig_status status);

/* Transitional: the product's former main table, now every signature. */
#define BACKEND_ENGINE_SIGNATURES SH_SIGNATURES
extern const sig_entry NAV_RENDER_TARGET_GL_SIGNATURE;

#endif /* BACKEND_SIGNATURES_H */
