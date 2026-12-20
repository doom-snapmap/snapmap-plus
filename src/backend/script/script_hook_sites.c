/* The hook-site runtime (script_hook_sites.h): the RTTI index and the vslot, inline and callsite patches. */
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script_hook_sites.h"
#include "../hook.h"
#include "../image_view.h"
#include "../x64_len.h"
#include "../backend_log.h"
#include "../signatures.h"
#include "script_api_table.gen.h"
#include "script_runtime.h"

/* ----------------------------------------------------------------- the RTTI index */

/* MSVC x64 RTTI records, by the offsets of their 32-bit fields. */
#define COL_SIGNATURE 0x00   /* 1 on x64 */
#define COL_OFFSET    0x04   /* the vtable's offset in the complete object: 0 for the primary */
#define COL_TD        0x0C
#define COL_CHD       0x10
#define COL_SELF      0x14
#define COL_SIZE      0x18
#define TD_NAME       0x10   /* ".?AVidAI2@@" */
#define CHD_COUNT     0x08
#define CHD_BASES     0x0C
#define BCD_TD        0x00

typedef struct rtti_class {
    uint32_t    vt;          /* the primary vtable's RVA */
    uint32_t    td, chd;
    const char *name;        /* demangled, in g_names */
} rtti_class;

static struct {
    const uint8_t *image;
    uintptr_t      base;
    uint32_t       size;
    int            built;
    unsigned       locators;
    rtti_class    *by_name;  /* sorted by name */
    rtti_class    *by_vt;    /* the same, sorted by vtable */
    unsigned       count;
    char          *names;
    struct { uint32_t lo, hi; } code[16];   /* executable sections */
    unsigned       ncode;
} g_rtti;

static int in_image(uint32_t rva, uint32_t len)
{
    return rva < g_rtti.size && len <= g_rtti.size - rva;
}

static uint32_t rd32(uint32_t rva)
{
    uint32_t v;
    memcpy(&v, g_rtti.image + rva, 4);
    return v;
}

/* The RVA a stored absolute pointer names, or 0 when it points outside the image. */
static uint32_t rva_of(uint64_t pointer)
{
    if (pointer < g_rtti.base || pointer - g_rtti.base >= g_rtti.size) return 0;
    return (uint32_t)(pointer - g_rtti.base);
}

static int is_code(uint64_t pointer)
{
    uint32_t r = rva_of(pointer);
    unsigned i;
    if (!r) return 0;
    for (i = 0; i < g_rtti.ncode; i++)
        if (r >= g_rtti.code[i].lo && r < g_rtti.code[i].hi) return 1;
    return 0;
}

/* The locator a qword points at, when it is one: its RVA, or 0. */
static uint32_t locator_at(uint64_t pointer)
{
    uint32_t col = rva_of(pointer), td, chd;
    if (!col || (col & 3) || !in_image(col, COL_SIZE)) return 0;
    if (rd32(col + COL_SIGNATURE) != 1 || rd32(col + COL_SELF) != col) return 0;
    td = rd32(col + COL_TD);
    chd = rd32(col + COL_CHD);
    if (!in_image(td, TD_NAME + 8) || !in_image(chd, 16)) return 0;
    if (memcmp(g_rtti.image + td + TD_NAME, ".?A", 3)) return 0;
    return col;
}

/* The class name of a TypeDescriptor: ".?AVidAI2@@" is "idAI2", ".?AVb@a@@" is "a::b"; a template or other special
 * name keeps its decorated body. Into out; the length written, or 0. */
static size_t demangle(uint32_t td, char *out, size_t cap)
{
    const char *s = (const char *)g_rtti.image + td + TD_NAME + 4;
    size_t n = 0, avail = g_rtti.size - (td + TD_NAME + 4);
    size_t len = 0;
    while (len < avail && len < 512 && s[len]) len++;
    if (len == avail || len < 3 || s[len - 1] != '@' || s[len - 2] != '@') return 0;
    len -= 2;
    if (len + 1 > cap) return 0;
    if (memchr(s, '?', len) || memchr(s, '$', len)) {
        memcpy(out, s, len);
        out[len] = '\0';
        return len;
    }
    /* components are innermost first: write them outermost first, joined by "::" */
    {
        size_t end = len;
        while (end) {
            size_t start = end;
            while (start && s[start - 1] != '@') start--;
            if (n && n + 2 + (end - start) + 1 > cap) return 0;
            if (n) { out[n++] = ':'; out[n++] = ':'; }
            memcpy(out + n, s + start, end - start);
            n += end - start;
            end = start ? start - 1 : 0;
        }
    }
    out[n] = '\0';
    return n;
}

static int by_name_cmp(const void *a, const void *b)
{
    int c = strcmp(((const rtti_class *)a)->name, ((const rtti_class *)b)->name);
    if (c) return c;
    return ((const rtti_class *)a)->vt < ((const rtti_class *)b)->vt ? -1 : 1;
}

static int by_vt_cmp(const void *a, const void *b)
{
    uint32_t x = ((const rtti_class *)a)->vt, y = ((const rtti_class *)b)->vt;
    return x < y ? -1 : x > y;
}

void sh_rtti_reset(void)
{
    free(g_rtti.by_name);
    free(g_rtti.by_vt);
    free(g_rtti.names);
    memset(&g_rtti, 0, sizeof g_rtti);
}

static int rtti_scan(void)
{
    const IMAGE_NT_HEADERS64 *nt = sh_pe_headers(g_rtti.image);
    const IMAGE_SECTION_HEADER *sec;
    unsigned i, cap = 0;
    size_t names_cap = 0, names_len = 0;
    if (!nt) return 0;
    g_rtti.size = nt->OptionalHeader.SizeOfImage;
    sec = IMAGE_FIRST_SECTION(nt);
    for (i = 0; i < nt->FileHeader.NumberOfSections; i++)
        if ((sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) && g_rtti.ncode < 16) {
            g_rtti.code[g_rtti.ncode].lo = sec[i].VirtualAddress;
            g_rtti.code[g_rtti.ncode].hi = sec[i].VirtualAddress + sh_pe_section_span(&sec[i]);
            g_rtti.ncode++;
        }
    for (i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        uint32_t span = sh_pe_section_span(&sec[i]), r, end;
        if (!(sec[i].Characteristics & IMAGE_SCN_MEM_READ) ||
            (sec[i].Characteristics & (IMAGE_SCN_MEM_WRITE | IMAGE_SCN_MEM_EXECUTE))) continue;
        if (sec[i].SizeOfRawData < span) span = sec[i].SizeOfRawData;   /* initialized bytes only */
        r = (sec[i].VirtualAddress + 7u) & ~7u;
        end = sec[i].VirtualAddress + (span & ~7u);
        if (!in_image(sec[i].VirtualAddress, span)) continue;
        for (; r + 16 <= end; r += 8) {
            uint64_t q;
            uint32_t col;
            char name[512];
            size_t n;
            memcpy(&q, g_rtti.image + r, 8);
            if (!(col = locator_at(q))) continue;
            g_rtti.locators++;
            if (rd32(col + COL_OFFSET) != 0) continue;
            {
                uint64_t first;
                memcpy(&first, g_rtti.image + r + 8, 8);
                if (!is_code(first)) continue;            /* not a vtable after all */
            }
            if (!(n = demangle(rd32(col + COL_TD), name, sizeof name))) continue;
            if (g_rtti.count == cap) {
                rtti_class *grown = (rtti_class *)realloc(g_rtti.by_name, (cap ? cap * 2 : 4096) * sizeof *grown);
                if (!grown) return 0;
                g_rtti.by_name = grown;
                cap = cap ? cap * 2 : 4096;
            }
            if (names_len + n + 1 > names_cap) {
                size_t want = names_cap ? names_cap * 2 : 131072;
                char *grown;
                while (want < names_len + n + 1) want *= 2;
                if (!(grown = (char *)realloc(g_rtti.names, want))) return 0;
                g_rtti.names = grown;
                names_cap = want;
            }
            memcpy(g_rtti.names + names_len, name, n + 1);
            g_rtti.by_name[g_rtti.count].vt = r + 8;
            g_rtti.by_name[g_rtti.count].td = rd32(col + COL_TD);
            g_rtti.by_name[g_rtti.count].chd = rd32(col + COL_CHD);
            g_rtti.by_name[g_rtti.count].name = (const char *)(uintptr_t)names_len;   /* an offset until the pool settles */
            g_rtti.count++;
            names_len += n + 1;
        }
    }
    for (i = 0; i < g_rtti.count; i++) g_rtti.by_name[i].name = g_rtti.names + (uintptr_t)g_rtti.by_name[i].name;
    if (!g_rtti.count) return 0;
    if (!(g_rtti.by_vt = (rtti_class *)malloc(g_rtti.count * sizeof *g_rtti.by_vt))) return 0;
    qsort(g_rtti.by_name, g_rtti.count, sizeof *g_rtti.by_name, by_name_cmp);
    memcpy(g_rtti.by_vt, g_rtti.by_name, g_rtti.count * sizeof *g_rtti.by_vt);
    qsort(g_rtti.by_vt, g_rtti.count, sizeof *g_rtti.by_vt, by_vt_cmp);
    return 1;
}

int sh_rtti_build(const uint8_t *image, uintptr_t pointer_base)
{
    int ok;
    if (g_rtti.built) return g_rtti.image == image;
    if (!image) return 0;
    g_rtti.image = image;
    g_rtti.base = pointer_base;
    __try {
        ok = rtti_scan();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = 0;
    }
    if (!ok) {
        sh_rtti_reset();
        return 0;
    }
    g_rtti.built = 1;
    return 1;
}

unsigned sh_rtti_locators(void) { return g_rtti.built ? g_rtti.locators : 0; }
unsigned sh_rtti_classes(void) { return g_rtti.built ? g_rtti.count : 0; }

static const rtti_class *find_class(const char *cls)
{
    size_t lo = 0, hi = g_rtti.count;
    if (!g_rtti.built || !cls) return NULL;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = strcmp(cls, g_rtti.by_name[mid].name);
        if (!c) {
            while (mid && !strcmp(cls, g_rtti.by_name[mid - 1].name)) mid--;   /* the first of a name */
            return &g_rtti.by_name[mid];
        }
        if (c < 0) hi = mid;
        else lo = mid + 1;
    }
    return NULL;
}

static const rtti_class *find_vtable(const void *const *vtable)
{
    size_t lo = 0, hi = g_rtti.count;
    uint32_t vt;
    if (!g_rtti.built || (const uint8_t *)vtable < g_rtti.image) return NULL;
    if ((uintptr_t)((const uint8_t *)vtable - g_rtti.image) >= g_rtti.size) return NULL;
    vt = (uint32_t)((const uint8_t *)vtable - g_rtti.image);
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (g_rtti.by_vt[mid].vt == vt) return &g_rtti.by_vt[mid];
        if (vt < g_rtti.by_vt[mid].vt) hi = mid;
        else lo = mid + 1;
    }
    return NULL;
}

const void *const *sh_rtti_vtable(const char *cls)
{
    const rtti_class *c = find_class(cls);
    return c ? (const void *const *)(g_rtti.image + c->vt) : NULL;
}

static int slot_patched(const void *const *vtable, unsigned slot);

/* A slot a vslot site has patched holds a trampoline outside the image; it still counts, or a second site on a later
 * slot of the same vtable would read the vtable as ending at the first patch. */
unsigned sh_rtti_slots(const void *const *vtable)
{
    unsigned n = 0;
    const rtti_class *c = find_vtable(vtable);
    if (!c) return 0;
    __try {
        while (n < 4096 && in_image(c->vt + n * 8u, 8)) {
            uint64_t q;
            memcpy(&q, g_rtti.image + c->vt + n * 8u, 8);
            if (!is_code(q) && !slot_patched(vtable, n)) break;
            n++;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return n;
}

/* 1 when the class of `c` has the TypeDescriptor `td` among its bases (itself included). */
static int has_base(const rtti_class *c, uint32_t td)
{
    uint32_t count, bases, i;
    if (c->td == td) return 1;
    if (!in_image(c->chd, 16)) return 0;
    count = rd32(c->chd + CHD_COUNT);
    bases = rd32(c->chd + CHD_BASES);
    if (count > 4096 || !in_image(bases, count * 4u)) return 0;
    for (i = 0; i < count; i++) {
        uint32_t bcd = rd32(bases + i * 4u);
        if (in_image(bcd, 4) && rd32(bcd + BCD_TD) == td) return 1;
    }
    return 0;
}

static uint32_t find_base_td(const char *cls)
{
    unsigned i;
    char name[512];
    if (!g_rtti.built || !cls || !*cls) return 0;
    __try {
        for (i = 0; i < g_rtti.count; i++) {
            const rtti_class *c = &g_rtti.by_vt[i];
            uint32_t count, bases, k;
            if (!in_image(c->chd, 16)) continue;
            count = rd32(c->chd + CHD_COUNT);
            bases = rd32(c->chd + CHD_BASES);
            if (count > 4096 || !in_image(bases, count * 4u)) continue;
            for (k = 0; k < count; k++) {
                uint32_t bcd = rd32(bases + k * 4u), td;
                if (!in_image(bcd, 4)) continue;
                td = rd32(bcd + BCD_TD);
                if (demangle(td, name, sizeof name) && !strcmp(name, cls)) return td;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return 0;
}

unsigned sh_rtti_vtables(const char *cls, int subtree, const void *const **out, unsigned cap)
{
    return sh_rtti_vtables_except(cls, subtree, NULL, out, cap, NULL);
}

#define EXCEPT_MAX 64

unsigned sh_rtti_vtables_except(const char *cls, int subtree, const char *const *except, const void *const **out,
                                unsigned cap, const char **bad)
{
    const rtti_class *root = find_class(cls);
    uint32_t root_td = root ? root->td : (subtree ? find_base_td(cls) : 0);
    uint32_t skip[EXCEPT_MAX];
    unsigned n = 0, i, nskip = 0;
    if (bad) *bad = NULL;
    if (!root_td) return 0;
    for (; subtree && except && except[nskip]; nskip++) {
        const rtti_class *e = nskip < EXCEPT_MAX ? find_class(except[nskip]) : NULL;
        int below = 0;
        if (e && e->td != root_td) {
            __try { below = has_base(e, root_td); } __except (EXCEPTION_EXECUTE_HANDLER) { below = 0; }
        }
        if (!below) {
            if (bad) *bad = except[nskip];
            return 0;
        }
        skip[nskip] = e->td;
    }
    if (!subtree) {
        if (!root) return 0;
        if (out && cap) out[0] = (const void *const *)(g_rtti.image + root->vt);
        return 1;
    }
    __try {
        for (i = 0; i < g_rtti.count; i++) {
            const rtti_class *c = &g_rtti.by_vt[i];
            unsigned k;
            int skipped = 0;
            if (!has_base(c, root_td)) continue;
            for (k = 0; k < nskip && !skipped; k++) skipped = has_base(c, skip[k]);
            if (skipped) continue;
            if (out && n < cap) out[n] = (const void *const *)(g_rtti.image + c->vt);
            n++;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return n;
}

const char *sh_rtti_class_of(const void *const *vtable)
{
    const rtti_class *c = find_vtable(vtable);
    return c ? c->name : NULL;
}

int sh_rtti_is_a(const char *cls, const char *base)
{
    const rtti_class *c = find_class(cls), *b = find_class(base);
    uint32_t btd = b ? b->td : find_base_td(base);
    int yes = 0;
    if (!c || !btd) return 0;
    __try {
        yes = has_base(c, btd);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        yes = 0;
    }
    return yes;
}

/* ----------------------------------------------------------------- patches */

static void refuse(sh_site_patch *p, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(p->why, sizeof p->why, _TRUNCATE, fmt, ap);
    va_end(ap);
}

static int write_slot(void **slot, void *value)
{
    DWORD old;
    if (!VirtualProtect(slot, sizeof *slot, PAGE_READWRITE, &old)) return 0;
    InterlockedExchangePointer(slot, value);
    VirtualProtect(slot, sizeof *slot, old, &old);
    FlushInstructionCache(GetCurrentProcess(), slot, sizeof *slot);
    return 1;
}

static int by_vtable(const void *a, const void *b)
{
    uintptr_t x = (uintptr_t)((const sh_site_vtable *)a)->vtable, y = (uintptr_t)((const sh_site_vtable *)b)->vtable;
    return x < y ? -1 : x > y;
}

/* Every (vtable, slot) a vslot patch holds, so two sites never patch one slot: the second would keep the first's
 * trampoline as its original and a call would fire both. A patch keeps its list for the process, so a claim stays. */
static struct vslot_claim { const void *const *vtable; unsigned slot; const sh_site_patch *owner; } *g_claims;
static unsigned g_nclaims, g_cclaims;

static const sh_site_patch *claimed_by(const void *const *vtable, unsigned slot, const sh_site_patch *self)
{
    unsigned i;
    for (i = 0; i < g_nclaims; i++)
        if (g_claims[i].vtable == vtable && g_claims[i].slot == slot && g_claims[i].owner != self) return g_claims[i].owner;
    return NULL;
}

static int claim(const sh_site_vtable *list, unsigned n, unsigned slot, const sh_site_patch *owner)
{
    unsigned i;
    if (g_nclaims + n > g_cclaims) {
        unsigned cap = g_cclaims ? g_cclaims : 256;
        struct vslot_claim *grown;
        while (cap < g_nclaims + n) cap *= 2;
        grown = (struct vslot_claim *)realloc(g_claims, cap * sizeof *grown);
        if (!grown) return 0;
        g_claims = grown;
        g_cclaims = cap;
    }
    for (i = 0; i < n; i++) {
        g_claims[g_nclaims].vtable = list[i].vtable;
        g_claims[g_nclaims].slot = slot;
        g_claims[g_nclaims].owner = owner;
        g_nclaims++;
    }
    return 1;
}

static int slot_patched(const void *const *vtable, unsigned slot)
{
    return claimed_by(vtable, slot, NULL) != NULL;
}

void sh_site_patch_forget_claims(void)
{
    free(g_claims);
    g_claims = NULL;
    g_nclaims = g_cclaims = 0;
}

int sh_site_patch_vslot(sh_site_patch *p, const char *cls, unsigned slot, int subtree, const char *const *except,
                        void *trampoline)
{
    unsigned i;
    if (!p || !trampoline) return 0;
    if (p->placed) return 1;
    p->why[0] = '\0';
    if (!p->vtables) {
        const void *const **list;
        const char *bad = NULL;
        unsigned n = sh_rtti_vtables_except(cls, subtree, except, NULL, 0, &bad);
        if (bad) {
            refuse(p, "the class %s it excepts is not a class below %s in the game's RTTI", bad, cls ? cls : "(none)");
            return 0;
        }
        if (!n) {
            refuse(p, "the class %s has no vtable in the game's RTTI", cls ? cls : "(none)");
            return 0;
        }
        list = (const void *const **)malloc(n * sizeof *list);
        p->vtables = (sh_site_vtable *)calloc(n, sizeof *p->vtables);
        if (!list || !p->vtables) {
            free(list);
            free(p->vtables);
            p->vtables = NULL;
            refuse(p, "out of memory listing the vtables of %s", cls);
            return 0;
        }
        sh_rtti_vtables_except(cls, subtree, except, list, n, NULL);
        for (i = 0; i < n; i++) {
            unsigned slots = sh_rtti_slots(list[i]);
            const char *why = NULL;
            if (slot >= slots) why = "outside";
            else if (claimed_by(list[i], slot, p)) why = "claimed";
            if (why) {
                if (*why == 'o')
                    refuse(p, "slot %u is outside the vtable of %s (%u slots)", slot, sh_rtti_class_of(list[i]), slots);
                else
                    refuse(p, "slot %u of %s is already patched by another site; that subtree belongs in this site's "
                              "except_subtrees", slot, sh_rtti_class_of(list[i]));
                free(list);
                free(p->vtables);
                p->vtables = NULL;
                return 0;
            }
            p->vtables[i].vtable = list[i];
            p->vtables[i].original = (void *)list[i][slot];
        }
        free(list);
        qsort(p->vtables, n, sizeof *p->vtables, by_vtable);
        if (!claim(p->vtables, n, slot, p)) {
            free(p->vtables);
            p->vtables = NULL;
            refuse(p, "out of memory recording the vtables of %s", cls);
            return 0;
        }
        p->nvtables = n;
        p->slot = slot;
        p->trampoline = trampoline;
    }
    for (i = 0; i < p->nvtables; i++) {
        void **at = (void **)&p->vtables[i].vtable[p->slot];
        if (*at == p->trampoline) continue;
        if (!write_slot(at, p->trampoline)) {
            unsigned j;
            for (j = 0; j < i; j++) write_slot((void **)&p->vtables[j].vtable[p->slot], p->vtables[j].original);
            refuse(p, "the vtable of %s could not be made writable", sh_rtti_class_of(p->vtables[i].vtable));
            return 0;
        }
    }
    InterlockedExchange(&p->placed, 1);
    return 1;
}

void sh_site_patch_restore(sh_site_patch *p)
{
    unsigned i;
    if (!p || !p->vtables || !p->placed) return;
    for (i = 0; i < p->nvtables; i++) {
        void **at = (void **)&p->vtables[i].vtable[p->slot];
        if (*at == p->trampoline) write_slot(at, p->vtables[i].original);
    }
    InterlockedExchange(&p->placed, 0);
}

void *sh_site_patch_original(const sh_site_patch *p, const void *object)
{
    size_t lo, hi;
    const void *vt;
    if (!p) return NULL;
    if (!p->vtables) return p->original;
    if (!object) return p->vtables[0].original;
    vt = *(const void *const *)object;
    lo = 0;
    hi = p->nvtables;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if ((const void *)p->vtables[mid].vtable == vt) return p->vtables[mid].original;
        if ((uintptr_t)vt < (uintptr_t)p->vtables[mid].vtable) hi = mid;
        else lo = mid + 1;
    }
    return NULL;   /* shared trampolines probe several vslot sites until one owns object's vtable */
}

/* The entries patched so far, so a callee is patched once. */
static struct { const uint8_t *entry; sh_site_patch *patch; } g_entries[64];
static unsigned g_nentries;

/* Checks that the window decodes to whole instructions ending at `stolen`, with no relative operand other than the
 * declared fix. 1 when it does. */
static int window_ok(sh_site_patch *p, const uint8_t *entry, unsigned stolen, unsigned fix, unsigned fix_at)
{
    unsigned at = 0, relatives = 0;
    if (stolen < 14 || stolen > 48) {
        refuse(p, "the window of %u bytes is not 14 to 48", stolen);
        return 0;
    }
    while (at < stolen) {
        unsigned flags = 0;
        size_t len = sh_x64_insn_len(entry + at, 64 - at, &flags);
        if (!len) {
            refuse(p, "the instruction at +%u does not decode", at);
            return 0;
        }
        if ((flags & SH_X64_LEAVES) && at + len < stolen) {
            refuse(p, "control leaves the window at +%u", at);
            return 0;
        }
        if (flags & (SH_X64_RIP_RELATIVE | SH_X64_BRANCH_REL)) {
            int kind_ok = 0;
            const uint8_t *in = entry + at;
            unsigned skip = (in[0] >= 0x40 && in[0] <= 0x4F) ? 1u : 0u;
            relatives++;
            if (fix != SH_SITE_FIX_NONE && at == fix_at) {
                switch (fix) {
                case SH_SITE_FIX_RIP_LEA: kind_ok = (flags & SH_X64_RIP_RELATIVE) && in[skip] == 0x8D; break;
                case SH_SITE_FIX_RIP_LOAD: kind_ok = (flags & SH_X64_RIP_RELATIVE) && in[skip] == 0x8B; break;
                case SH_SITE_FIX_RELATIVE_CALL: kind_ok = in[0] == 0xE8; break;
                case SH_SITE_FIX_RELATIVE_JCC:
                    kind_ok = (in[0] >= 0x70 && in[0] <= 0x7F) || (in[0] == 0x0F && in[1] >= 0x80 && in[1] <= 0x8F);
                    break;
                case SH_SITE_FIX_RIP_CMP32: kind_ok = in[0] == 0x83 && in[1] == 0x3D; break;
                default: break;
                }
            }
            if (!kind_ok) {
                refuse(p, "the instruction at +%u is relative and is not the declared fix", at);
                return 0;
            }
        }
        at += (unsigned)len;
    }
    if (at != stolen) {
        refuse(p, "the window ends at +%u, not at +%u", at, stolen);
        return 0;
    }
    if (fix != SH_SITE_FIX_NONE && relatives != 1) {
        refuse(p, "the declared fix at +%u is not in the window", fix_at);
        return 0;
    }
    return 1;
}

int sh_site_patch_entry(sh_site_patch *p, uint8_t *entry, unsigned stolen, unsigned fix, unsigned fix_at,
                        void *trampoline)
{
    void *tramp = NULL;
    unsigned i;
    int ok;
    if (!p || !entry || !trampoline) return 0;
    if (p->placed) return 1;
    p->why[0] = '\0';
    for (i = 0; i < g_nentries; i++)
        if (g_entries[i].entry == entry && g_entries[i].patch != p) {
            refuse(p, "the function is already patched by another site");
            return 0;
        }
    if (g_nentries == sizeof g_entries / sizeof g_entries[0]) {
        refuse(p, "more than %u functions are patched", (unsigned)(sizeof g_entries / sizeof g_entries[0]));
        return 0;
    }
    __try {
        ok = window_ok(p, entry, stolen, fix, fix_at);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        refuse(p, "the function's entry cannot be read");
        ok = 0;
    }
    if (!ok) return 0;
    switch (fix) {
    case SH_SITE_FIX_NONE: tramp = hook_prepare(entry, trampoline, stolen); break;
    case SH_SITE_FIX_RIP_LEA: tramp = hook_prepare_rip_lea(entry, trampoline, stolen, fix_at); break;
    case SH_SITE_FIX_RIP_LOAD: tramp = hook_prepare_rip_load(entry, trampoline, stolen, fix_at); break;
    case SH_SITE_FIX_RELATIVE_CALL: tramp = hook_prepare_relative_call(entry, trampoline, stolen, fix_at); break;
    case SH_SITE_FIX_RELATIVE_JCC: tramp = hook_prepare_relative_jcc(entry, trampoline, stolen, fix_at); break;
    case SH_SITE_FIX_RIP_CMP32: tramp = hook_prepare_rip_cmp32(entry, trampoline, stolen, fix_at); break;
    default: break;
    }
    if (!tramp) {
        refuse(p, "the detour could not be prepared (%s)", hook_last_failure());
        return 0;
    }
    p->original = tramp;           /* published before the jump is written */
    p->trampoline = trampoline;
    if (hook_commit(tramp) != B2_PATCH_OK) {
        hook_unpatch(tramp);
        p->original = NULL;
        refuse(p, "the detour could not be written");
        return 0;
    }
    g_entries[g_nentries].entry = entry;
    g_entries[g_nentries].patch = p;
    g_nentries++;
    InterlockedExchange(&p->placed, 1);
    return 1;
}

int sh_site_patch_call(sh_site_patch *p, uint8_t *call, unsigned stolen, unsigned fix, unsigned fix_at,
                       void *trampoline)
{
    int32_t rel;
    if (!p || !call) return 0;
    if (p->placed) return 1;
    __try {
        if (call[0] != 0xE8) {
            refuse(p, "the call site is not an E8 call");
            return 0;
        }
        memcpy(&rel, call + 1, 4);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        refuse(p, "the call site cannot be read");
        return 0;
    }
    p->ret = call + 5;
    if (!sh_site_patch_entry(p, call + 5 + rel, stolen, fix, fix_at, trampoline)) {
        p->ret = NULL;
        return 0;
    }
    return 1;
}

/* ----------------------------------------------------------------- the site table */

typedef struct site_state {
    sh_site_patch  patch;
    uint8_t       *address;    /* inline: the function entry; callsite: the call instruction; NULL until bound */
    const char    *sig;        /* the target signature's name, from its boot result */
    unsigned char  tried;      /* placement was attempted and refused: never again */
    unsigned char  used_by[SH_SCRIPT_HOOK_COUNT]; /* hooks that placed this site (shared/custom vslots) */
    char           why[256];   /* the refusal sentence, "<module>:<site>: ..." without the prefix */
} site_state;

static site_state      *g_site;          /* one per SH_API_SITES entry */
static unsigned         g_nsite;
static const uint8_t   *g_module;
static SRWLOCK          g_site_lock = SRWLOCK_INIT;

static const sh_api_site_info *site_info(unsigned site)
{
    return site < g_nsite ? &SH_API_SITES[site] : NULL;
}

/* The boot result of a site's target: results are in sh_sig_id order. */
static const sig_result *site_result(const sig_result *results, size_t count, sh_sig_id id)
{
    if (!results || id == SH_SIG_NONE || (int)id < 0 || (size_t)id >= count) return NULL;
    return &results[id];
}

int sh_hook_sites_bind(const uint8_t *module_base, const sig_result *results, size_t count)
{
    unsigned n = 0, i;
    int resolved = 0;
    while (SH_API_SITES[n].name) n++;
    AcquireSRWLockExclusive(&g_site_lock);
    if (!g_site && n) g_site = (site_state *)calloc(n, sizeof *g_site);
    g_nsite = g_site ? n : 0;
    g_module = module_base;
    for (i = 0; i < g_nsite; i++) {
        const sh_api_site_info *s = &SH_API_SITES[i];
        site_state *st = &g_site[i];
        if (st->patch.placed) { resolved++; continue; }
        if (s->kind == SH_API_SITE_KIND_INLINE || s->kind == SH_API_SITE_KIND_CALLSITE) {
            const sig_result *r = site_result(results, count, s->target);
            st->sig = r && r->name ? r->name : NULL;
            st->address = r && r->status == SIG_OK ? (uint8_t *)r->addr : NULL;
            if (st->address) resolved++;
        } else if (s->kind == SH_API_SITE_KIND_VSLOT) {
            if (module_base) resolved++;
        } else {
            resolved++;   /* event, signal and phase sites patch nothing */
        }
    }
    ReleaseSRWLockExclusive(&g_site_lock);
    return resolved;
}

static int refused(site_state *st, const sh_api_site_info *s, const char *why)
{
    char line[400];
    if (why != st->why) _snprintf_s(st->why, sizeof st->why, _TRUNCATE, "%s", why);
    if (!st->tried) {
        st->tried = 1;
        _snprintf_s(line, sizeof line, _TRUNCATE, "hook site %s: %s", s->name, st->why);
        backend_log(line);
    }
    return 0;
}

int sh_hook_site_place_with(unsigned site, void *trampoline)
{
    const sh_api_site_info *s = site_info(site);
    site_state *st;
    int ok = 0;
    if (!s) return 0;
    st = &g_site[site];
    if (st->patch.placed) return 1;
    if (s->kind != SH_API_SITE_KIND_VSLOT && s->kind != SH_API_SITE_KIND_INLINE && s->kind != SH_API_SITE_KIND_CALLSITE)
        return 1;
    AcquireSRWLockExclusive(&g_site_lock);
    if (st->patch.placed) ok = 1;
    else if (st->tried) ok = 0;
    else if (!trampoline && !(trampoline = s->trampoline))
        ok = refused(st, s, "this build has no trampoline for it");
    else if (s->kind == SH_API_SITE_KIND_VSLOT) {
        if (!g_module || !sh_rtti_build(g_module, (uintptr_t)g_module))
            ok = refused(st, s, "the game's RTTI could not be read");
        else if (s->slot < 0)
            ok = refused(st, s, "it names no vtable slot");
        else if (!(ok = sh_site_patch_vslot(&st->patch, s->engine_class, (unsigned)s->slot, s->subtree, s->except_subtrees,
                                            trampoline)))
            refused(st, s, st->patch.why);
    } else if (!st->address) {
        char why[200];
        if (s->target == SH_SIG_NONE)
            _snprintf_s(why, sizeof why, _TRUNCATE, "it names no signature for its function");
        else
            _snprintf_s(why, sizeof why, _TRUNCATE, "its signature %s did not resolve on this executable",
                        st->sig ? st->sig : "(unnamed)");
        ok = refused(st, s, why);
    } else {
        ok = s->kind == SH_API_SITE_KIND_INLINE
            ? sh_site_patch_entry(&st->patch, st->address, s->stolen, s->fix, s->fix_at, trampoline)
            : sh_site_patch_call(&st->patch, st->address, s->stolen, s->fix, s->fix_at, trampoline);
        if (!ok) refused(st, s, st->patch.why);
    }
    if (ok) st->why[0] = '\0';
    ReleaseSRWLockExclusive(&g_site_lock);
    return ok;
}

int sh_hook_site_place(unsigned site)
{
    return sh_hook_site_place_with(site, NULL);
}

const char *sh_hook_site_why(unsigned site)
{
    return site < g_nsite && !g_site[site].patch.placed ? g_site[site].why : "";
}

int sh_hook_site_placed(unsigned site)
{
    return site < g_nsite && g_site[site].patch.placed;
}

void *sh_hook_site_original(unsigned site, const void *object)
{
    return site < g_nsite ? sh_site_patch_original(&g_site[site].patch, object) : NULL;
}

int sh_hook_site_from(unsigned site, const void *return_address)
{
    return site < g_nsite && sh_site_patch_from(&g_site[site].patch, return_address);
}

void sh_hook_site_use(unsigned site, int hook_kind)
{
    if (hook_kind < 0 || hook_kind >= SH_SCRIPT_HOOK_COUNT) return;
    AcquireSRWLockExclusive(&g_site_lock);
    if (site < g_nsite) g_site[site].used_by[hook_kind] = 1;
    ReleaseSRWLockExclusive(&g_site_lock);
}

/* A vslot site's slots go back once none of the hooks it delivers has a handler. */
void sh_hook_sites_idle(void)
{
    unsigned i, k;
    AcquireSRWLockExclusive(&g_site_lock);
    for (i = 0; i < g_nsite; i++) {
        int busy = 0;
        if (SH_API_SITES[i].kind != SH_API_SITE_KIND_VSLOT || !g_site[i].patch.placed) continue;
        for (k = 0; k < SH_SCRIPT_HOOK_COUNT && !busy; k++)
            if ((SH_SCRIPT_HOOKS[k].site == (short)i || g_site[i].used_by[k]) && sh_script_hook_active((int)k))
                busy = 1;
        if (!busy) sh_site_patch_restore(&g_site[i].patch);
    }
    ReleaseSRWLockExclusive(&g_site_lock);
}

unsigned sh_hook_sites_list(void (*fn)(void *context, const char *name, int kind, int placed, const char *why),
                            void *context)
{
    unsigned i;
    for (i = 0; i < g_nsite; i++)
        if (fn) fn(context, SH_API_SITES[i].name, SH_API_SITES[i].kind, (int)g_site[i].patch.placed, sh_hook_site_why(i));
    return g_nsite;
}
