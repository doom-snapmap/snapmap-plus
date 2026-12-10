/* The detour-window audit shared by sig_test.c (the windows the signature tables declare, src/sdk/sigs) and
 * detour_windows_test.c (the windows no signature names): a fixed window must end on an instruction boundary, and a
 * window the trampoline replays must hold no relative operand except the one the hook relocates. */
#ifndef SH_TEST_DETOUR_AUDIT_H
#define SH_TEST_DETOUR_AUDIT_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "x64_len.h"
#include "signatures.h"

typedef struct window_verdict {
    int         ok;
    size_t      boundary;     /* the first instruction boundary at or past the window, 0 when undecodable */
    size_t      bad_at;       /* the offset of the first offending relative instruction */
    char        notes[96];    /* rip@+N / rel@+N for each relative instruction in the window */
    const char *verdict;      /* a short verdict for the table */
    char        advice[240];  /* for a failure: what is wrong and what to change, in plain words */
} window_verdict;

/* Walk instructions up to at least `stolen` bytes. Returns the first boundary at or past stolen (0 if
 * undecodable) and lists flagged instruction offsets. */
static size_t audit_walk(const uint8_t *code, size_t stolen, int replaced, char *notes, size_t cap,
                         size_t *bad_offsets, unsigned *bad_flags, size_t *nbad)
{
    size_t at = 0;
    uint64_t branch_entries = 0;
    *nbad = 0;
    notes[0] = '\0';
    while (at < stolen) {
        unsigned f = 0;
        size_t n = sh_x64_insn_len(code + at, 48 - at, &f);
        if (!n) return 0;
        if (f & (SH_X64_RIP_RELATIVE | SH_X64_BRANCH_REL)) {
            size_t used = strlen(notes);
            _snprintf_s(notes + used, cap - used, _TRUNCATE, "%s%s@+%u", used ? "," : "",
                        (f & SH_X64_RIP_RELATIVE) ? "rip" : "rel", (unsigned)at);
            if (*nbad < 8) { bad_offsets[*nbad] = at; bad_flags[*nbad] = f; (*nbad)++; }
        }
        if (replaced && n == 2 && code[at] >= 0x70 && code[at] <= 0x7f && code[at+1] < 0x80) {
            size_t target = at + n + code[at+1];
            if (target < stolen) branch_entries |= UINT64_C(1) << target;
        }
        /* A completely replaced leaf may have an early ret followed by the other arm of a checked branch. */
        if ((f & SH_X64_LEAVES) && at + n < stolen &&
            !(code[at] == 0xc3 && (branch_entries & (UINT64_C(1) << (at+n))))) return 0;
        at += n;
    }
    return at;
}

/* Audit one fixed window of `fixed` bytes at `code` under `policy` (sh_sig_policy). */
static void audit_window(const uint8_t *code, size_t fixed, int policy, size_t reloc, window_verdict *v)
{
    size_t bad_offsets[8], nbad = 0;
    unsigned bad_flags[8];
    memset(v, 0, sizeof *v);
    v->ok = 1;
    v->verdict = "boundary, position independent";
    if (policy == SH_SIG_STUB) {
        /* The stub's instructions end at reloc with a ret; the rest must be int3. */
        size_t k, at = 0;
        unsigned f = 0;
        while (at < reloc) {
            size_t n = sh_x64_insn_len(code + at, 48 - at, &f);
            if (!n) break;
            at += n;
        }
        for (k = at; k < fixed && code[k] == 0xCC; k++) {}
        v->ok = at == reloc && (f & SH_X64_LEAVES) && k == fixed;
        v->boundary = v->ok ? fixed : 0;
        v->verdict = v->ok ? "stub + int3 padding, trampoline never runs" : "STUB layout changed";
        if (!v->ok)
            _snprintf_s(v->advice, sizeof v->advice, _TRUNCATE,
                        "the stub no longer ends with a ret at +0x%X followed by int3 padding to %u bytes",
                        (unsigned)reloc, (unsigned)fixed);
        return;
    }
    v->boundary = audit_walk(code, fixed, policy == SH_SIG_NEVER_REPLAYED, v->notes, sizeof v->notes,
                             bad_offsets, bad_flags, &nbad);
    if (!v->boundary) {
        v->ok = 0;
        v->verdict = "UNDECODABLE window";
        _snprintf_s(v->advice, sizeof v->advice, _TRUNCATE,
                    "the decoder cannot walk the %u-byte window (an unknown instruction, or a return before its "
                    "end); move the window or shorten it", (unsigned)fixed);
    } else if (v->boundary != fixed) {
        v->ok = 0;
        v->verdict = "MID-INSTRUCTION cut";
        _snprintf_s(v->advice, sizeof v->advice, _TRUNCATE,
                    "the %u-byte window ends inside an instruction; the next instruction boundary is at %u bytes, so "
                    "set \"steal\" to %u", (unsigned)fixed, (unsigned)v->boundary, (unsigned)v->boundary);
    } else if (nbad) {
        v->bad_at = bad_offsets[0];
        if (policy == SH_SIG_NEVER_REPLAYED) v->verdict = "boundary; relative operand, trampoline never runs";
        else if (policy == SH_SIG_RELOCATES && nbad == 1 && bad_offsets[0] == reloc)
            v->verdict = "boundary; the one relative instruction is relocated";
        else {
            v->ok = 0;
            v->verdict = "RELATIVE operand in a replayed window";
            _snprintf_s(v->advice, sizeof v->advice, _TRUNCATE,
                        "the window holds a %s instruction at +0x%X (%s) that the trampoline would replay at the "
                        "wrong address: steal fewer bytes, or declare \"relocates\": \"0x%X\" when the hook "
                        "rewrites it, or \"replay\": \"never\" when the trampoline never runs",
                        (bad_flags[0] & SH_X64_RIP_RELATIVE) ? "RIP-relative" : "relative-branch",
                        (unsigned)bad_offsets[0], v->notes, (unsigned)bad_offsets[0]);
        }
    }
}

#endif /* SH_TEST_DETOUR_AUDIT_H */
