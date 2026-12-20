/* script_hook_sites_test.c - the hook-site runtime (src/backend/script/script_hook_sites.h): the RTTI index over a
 * synthetic image (primary and secondary locators, bases, subtree, names), the vslot patch over its vtables, an inline
 * patch and a callsite patch on real code with their refusals, and, given the build 13954591 executables, the index
 * over each: idAI2's vtable, slot count and Think slot, and its bases. The site table over them: bind, place with the
 * table's trampoline or a hand-written one, a refusal said once and never retried, the original and return-address
 * answers by site, and a vslot site standing down when none of its hooks has a handler. */
#include <windows.h>
#include <intrin.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/backend/hook.h"
#include "../src/backend/script/script_hook_sites.h"
#include "../src/backend/signatures.h"
#include "../src/backend/script/script_api_table.gen.h"
#include "image_map.h"

static char g_logged[512];
static int g_nlogged;
void backend_log(const char *line) { strncpy_s(g_logged, sizeof g_logged, line, _TRUNCATE); g_nlogged++; }

static int g_failures, g_checks;
#define CHECK(c) do { g_checks++; if (!(c)) { g_failures++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

/* ----------------------------------------------------------------- a synthetic image */

#define IMG_SIZE  0x10000u
#define IMG_BASE  0x140000000ull
#define TEXT_RVA  0x1000u
#define RDATA_RVA 0x2000u
#define SLOTS     6

static uint8_t g_img[IMG_SIZE];
static uint32_t g_cursor = RDATA_RVA;

static uint32_t take(uint32_t n, uint32_t align)
{
    uint32_t at = (g_cursor + align - 1) & ~(align - 1);
    g_cursor = at + n;
    return at;
}
static void put32(uint32_t rva, uint32_t v) { memcpy(g_img + rva, &v, 4); }
static void put64(uint32_t rva, uint64_t v) { memcpy(g_img + rva, &v, 8); }

static uint32_t type_descriptor(const char *decorated)
{
    uint32_t td = take(0x10 + (uint32_t)strlen(decorated) + 1, 8);
    put64(td, IMG_BASE + TEXT_RVA);   /* type_info's vtable: any pointer */
    memcpy(g_img + td + 0x10, decorated, strlen(decorated) + 1);
    return td;
}

/* A class: its TD, and a hierarchy listing itself then `nbases` base TDs. */
typedef struct fake { uint32_t td, chd, vt; } fake;

static fake make_class(const char *decorated, const uint32_t *bases, unsigned nbases, uint32_t offset)
{
    fake f;
    uint32_t bca, col, i;
    f.td = type_descriptor(decorated);
    f.chd = take(16, 4);
    bca = take(4 * (nbases + 1), 4);
    put32(f.chd + 0, 0);
    put32(f.chd + 4, 0);
    put32(f.chd + 8, nbases + 1);
    put32(f.chd + 12, bca);
    for (i = 0; i <= nbases; i++) {
        uint32_t bcd = take(28, 4);
        put32(bcd, i ? bases[i - 1] : f.td);
        put32(bca + 4 * i, bcd);
    }
    col = take(24, 8);
    put32(col + 0, 1);
    put32(col + 4, offset);
    put32(col + 12, f.td);
    put32(col + 16, f.chd);
    put32(col + 20, col);
    {
        uint32_t vt = take(8 * (SLOTS + 2), 8);
        put64(vt, IMG_BASE + col);
        for (i = 0; i < SLOTS; i++) put64(vt + 8 + 8 * i, IMG_BASE + TEXT_RVA + 16 * i + 16 * (f.td & 0xF));
        put64(vt + 8 + 8 * SLOTS, 0);
        f.vt = vt + 8;
    }
    return f;
}

static void make_headers(void)
{
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)g_img;
    IMAGE_NT_HEADERS64 *nt = (IMAGE_NT_HEADERS64 *)(g_img + 0x40);
    IMAGE_SECTION_HEADER *sec;
    dos->e_magic = IMAGE_DOS_SIGNATURE;
    dos->e_lfanew = 0x40;
    nt->Signature = IMAGE_NT_SIGNATURE;
    nt->FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
    nt->FileHeader.NumberOfSections = 2;
    nt->FileHeader.SizeOfOptionalHeader = sizeof nt->OptionalHeader;
    nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    nt->OptionalHeader.SizeOfImage = IMG_SIZE;
    nt->OptionalHeader.ImageBase = IMG_BASE;
    sec = IMAGE_FIRST_SECTION(nt);
    memcpy(sec[0].Name, ".text", 5);
    sec[0].VirtualAddress = TEXT_RVA;
    sec[0].Misc.VirtualSize = sec[0].SizeOfRawData = 0x1000;
    sec[0].Characteristics = IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ;
    memcpy(sec[1].Name, ".rdata", 6);
    sec[1].VirtualAddress = RDATA_RVA;
    sec[1].Misc.VirtualSize = sec[1].SizeOfRawData = IMG_SIZE - RDATA_RVA;
    sec[1].Characteristics = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ;
}

static void synthetic(void)
{
    fake entity, actor, ai, player, light, ai_second, foo, list;
    uint32_t b[3];
    const void *const *vts[8];
    sh_site_patch p;
    void *orig_ai, *orig_entity;
    uint8_t tramp_marker[16];
    const void *object;

    make_headers();
    entity = make_class(".?AVidEntity@@", NULL, 0, 0);
    b[0] = entity.td;
    actor = make_class(".?AVidActor@@", b, 1, 0);
    b[0] = actor.td; b[1] = entity.td;
    ai = make_class(".?AVidAI2@@", b, 2, 0);
    player = make_class(".?AVidPlayer@@", b, 2, 0);
    b[0] = entity.td;
    light = make_class(".?AVidLight@@", b, 1, 0);
    ai_second = make_class(".?AVidAI2@@", NULL, 0, 8);     /* a secondary vtable: counted, not indexed */
    foo = make_class(".?AVFoo@Bar@@", NULL, 0, 0);
    list = make_class(".?AV?$idList@H@@", NULL, 0, 0);
    (void)ai_second; (void)foo; (void)list;
    put64(take(8, 8), IMG_BASE + RDATA_RVA + 0x10);         /* a pointer into .rdata that is no locator */

    CHECK(sh_rtti_vtable("idAI2") == NULL);                 /* nothing before a build */
    CHECK(sh_rtti_build(g_img, IMG_BASE));
    CHECK(sh_rtti_build(g_img, IMG_BASE));                  /* built once */
    CHECK(sh_rtti_locators() == 8);
    CHECK(sh_rtti_classes() == 7);
    CHECK(sh_rtti_vtable("idAI2") == (const void *const *)(g_img + ai.vt));
    CHECK(sh_rtti_vtable("idPlayer") == (const void *const *)(g_img + player.vt));
    CHECK(sh_rtti_vtable("Bar::Foo") == (const void *const *)(g_img + foo.vt));
    CHECK(sh_rtti_vtable("?$idList@H") == (const void *const *)(g_img + list.vt));
    CHECK(sh_rtti_vtable("idNoSuch") == NULL);
    CHECK(sh_rtti_slots(sh_rtti_vtable("idAI2")) == SLOTS);
    CHECK(sh_rtti_slots((const void *const *)(g_img + 8)) == 0);
    CHECK(sh_rtti_class_of((const void *const *)(g_img + light.vt)) && !strcmp(sh_rtti_class_of((const void *const *)(g_img + light.vt)), "idLight"));
    CHECK(sh_rtti_class_of((const void *const *)(g_img + light.vt + 8)) == NULL);
    CHECK(sh_rtti_is_a("idAI2", "idEntity") && sh_rtti_is_a("idAI2", "idActor") && sh_rtti_is_a("idAI2", "idAI2"));
    CHECK(!sh_rtti_is_a("idPlayer", "idAI2") && !sh_rtti_is_a("idLight", "idActor") && !sh_rtti_is_a("idAI2", "idNoSuch"));
    CHECK(sh_rtti_vtables("idActor", 0, vts, 8) == 1 && vts[0] == (const void *const *)(g_img + actor.vt));
    CHECK(sh_rtti_vtables("idActor", 1, vts, 8) == 3);
    CHECK(sh_rtti_vtables("idEntity", 1, vts, 8) == 5);
    CHECK(sh_rtti_vtables("idEntity", 1, vts, 2) == 5);     /* the count, beyond the room */

    /* vslot: slot 2 of idActor and its subtree */
    memset(&p, 0, sizeof p);
    orig_ai = ((void *const *)(g_img + ai.vt))[2];
    orig_entity = ((void *const *)(g_img + entity.vt))[2];
    CHECK(sh_site_patch_vslot(&p, "idActor", 2, 1, NULL, tramp_marker));
    CHECK(p.placed == 1 && p.nvtables == 3);
    CHECK(((void *const *)(g_img + ai.vt))[2] == tramp_marker);
    CHECK(((void *const *)(g_img + player.vt))[2] == tramp_marker);
    CHECK(((void *const *)(g_img + actor.vt))[2] == tramp_marker);
    CHECK(((void *const *)(g_img + entity.vt))[2] == orig_entity);    /* outside the subtree */
    CHECK(((void *const *)(g_img + ai.vt))[1] != tramp_marker);       /* other slots */
    object = g_img + ai.vt;                                            /* an object: its first qword is the vtable */
    CHECK(sh_site_patch_original(&p, &object) == orig_ai);
    {
        const void *outside = g_img + entity.vt;
        CHECK(sh_site_patch_original(&p, &outside) == NULL);           /* unowned vtable returns NULL for multi-site probes */
    }
    CHECK(sh_site_patch_from(&p, (void *)0x1234));                     /* not a callsite: every caller */
    CHECK(sh_site_patch_vslot(&p, "idActor", 2, 1, NULL, tramp_marker));     /* placed already */
    sh_site_patch_restore(&p);
    CHECK(p.placed == 0 && ((void *const *)(g_img + ai.vt))[2] == orig_ai);
    CHECK(sh_site_patch_original(&p, &object) == orig_ai);             /* still answers a thread mid-call */
    CHECK(sh_site_patch_vslot(&p, "idActor", 2, 1, NULL, tramp_marker) && ((void *const *)(g_img + player.vt))[2] == tramp_marker);
    sh_site_patch_restore(&p);

    memset(&p, 0, sizeof p);
    CHECK(!sh_site_patch_vslot(&p, "idActor", SLOTS, 0, NULL, tramp_marker));
    CHECK(strstr(p.why, "slot 6 is outside the vtable of idActor (6 slots)") != NULL);
    memset(&p, 0, sizeof p);
    CHECK(!sh_site_patch_vslot(&p, "idNoSuch", 1, 0, NULL, tramp_marker));
    CHECK(strstr(p.why, "idNoSuch has no vtable") != NULL);

    /* One slot of a hierarchy split between sites, one per body: idEntity's site excepts idActor's subtree, which has
     * its own; a third site inside idActor's subtree is refused, so no trampoline is another's original. */
    {
        static const char *const except_actor[] = { "idActor", NULL };
        static const char *const except_light[] = { "idLight", NULL };
        static const char *const except_none[] = { "idNoSuch", NULL };
        sh_site_patch base, act, third, bad;
        uint8_t tramp_base[16], tramp_act[16];
        void *orig_light = ((void *const *)(g_img + light.vt))[3], *orig_ai3 = ((void *const *)(g_img + ai.vt))[3];
        const void *light_object = g_img + light.vt, *ai_object = g_img + ai.vt;
        memset(&base, 0, sizeof base); memset(&act, 0, sizeof act);
        memset(&third, 0, sizeof third); memset(&bad, 0, sizeof bad);
        CHECK(sh_rtti_vtables_except("idEntity", 1, except_actor, vts, 8, NULL) == 2);
        CHECK(sh_site_patch_vslot(&base, "idEntity", 3, 1, except_actor, tramp_base) && base.nvtables == 2);
        CHECK(((void *const *)(g_img + entity.vt))[3] == tramp_base && ((void *const *)(g_img + light.vt))[3] == tramp_base);
        CHECK(((void *const *)(g_img + ai.vt))[3] == orig_ai3);              /* the excepted subtree is left alone */
        CHECK(sh_site_patch_vslot(&act, "idActor", 3, 1, NULL, tramp_act) && act.nvtables == 3);
        CHECK(((void *const *)(g_img + ai.vt))[3] == tramp_act && ((void *const *)(g_img + player.vt))[3] == tramp_act);
        /* each continues to the body its own class held, never to the other site's trampoline */
        CHECK(sh_site_patch_original(&base, &light_object) == orig_light);
        CHECK(sh_site_patch_original(&act, &ai_object) == orig_ai3 && orig_ai3 != (void *)tramp_base);
        CHECK(!sh_site_patch_vslot(&third, "idAI2", 3, 0, NULL, tramp_base));
        CHECK(strstr(third.why, "slot 3 of idAI2 is already patched by another site") != NULL);
        CHECK(!sh_site_patch_vslot(&bad, "idActor", 4, 1, except_light, tramp_act));
        CHECK(strstr(bad.why, "idLight it excepts is not a class below idActor") != NULL);
        memset(&bad, 0, sizeof bad);
        CHECK(!sh_site_patch_vslot(&bad, "idActor", 4, 1, except_none, tramp_act));
        CHECK(strstr(bad.why, "idNoSuch it excepts") != NULL);
        sh_site_patch_restore(&base);
        sh_site_patch_restore(&act);
        CHECK(((void *const *)(g_img + light.vt))[3] == orig_light && ((void *const *)(g_img + ai.vt))[3] == orig_ai3);
        free(base.vtables); free(act.vtables);
    }
    sh_site_patch_forget_claims();
    free(p.vtables);
    sh_rtti_reset();
    CHECK(sh_rtti_classes() == 0 && sh_rtti_vtable("idAI2") == NULL);
}

/* ----------------------------------------------------------------- inline and callsite patches on real code */

typedef int (*scratch_fn)(int, volatile int *);
static const unsigned char CALLEE[] = {
    0xC7, 0x02, 0x01, 0, 0, 0,              /* mov dword [rdx], 1 */
    0x8B, 0xC1,                             /* mov eax, ecx */
    0x03, 0xC0,                             /* add eax, eax */
    0x48, 0x87, 0xC0, 0x48, 0x87, 0xC0,     /* two position-independent nops */
    0x90, 0x90, 0xC3
};
static sh_site_patch g_entry, g_call, g_other;
static int g_hits;

static int entry_detour(int v, volatile int *t)
{
    return ((scratch_fn)sh_site_patch_original(&g_entry, NULL))(v, t) + 1000;
}

static __declspec(noinline) int call_detour(int v, volatile int *t)
{
    int r = ((scratch_fn)sh_site_patch_original(&g_call, NULL))(v, t);
    if (sh_site_patch_from(&g_call, _ReturnAddress())) {
        g_hits++;
        r += 1000;
    }
    return r;
}

static void write_caller(uint8_t *at, const uint8_t *callee)
{
    static const uint8_t pre[] = { 0x48, 0x83, 0xEC, 0x28 }, post[] = { 0x48, 0x83, 0xC4, 0x28, 0xC3 };
    int32_t rel = (int32_t)(callee - (at + 4 + 5));
    memcpy(at, pre, 4);
    at[4] = 0xE8;
    memcpy(at + 5, &rel, 4);
    memcpy(at + 9, post, 5);
}

/* ----------------------------------------------------------------- the site table over fixture sites */

static int site_entry_detour(int v, volatile int *t);
static uint8_t g_vslot_marker[16];
/* The fixture's signatures, by id: the binder reads results[target] from an array in id order. */
#define T_BARE    ((sh_sig_id)0)
#define T_CALL    ((sh_sig_id)1)
#define T_ENTRY   ((sh_sig_id)2)
#define T_MISSING ((sh_sig_id)3)
static const char *const k_slot_except[] = { "idPlayer", NULL };
const sh_api_site_info SH_API_SITES[] = {
    { "core:a_call", SH_API_SITE_KIND_CALLSITE, 0, 0, 1, 16, SH_SITE_FIX_NONE, 0, -1, NULL, NULL, NULL, T_CALL, (void *)site_entry_detour },
    { "core:b_entry", SH_API_SITE_KIND_INLINE, 0, 0, 1, 16, SH_SITE_FIX_NONE, 0, -1, NULL, NULL, NULL, T_ENTRY, (void *)site_entry_detour },
    { "core:c_event", SH_API_SITE_KIND_EVENT, 0, 0, 1, 0, SH_SITE_FIX_NONE, 0, -1, "activate", NULL, NULL, SH_SIG_NONE, NULL },
    { "core:d_missing", SH_API_SITE_KIND_INLINE, 0, 0, 1, 16, SH_SITE_FIX_NONE, 0, -1, NULL, NULL, NULL, T_MISSING, (void *)site_entry_detour },
    { "core:e_bare", SH_API_SITE_KIND_INLINE, 0, 0, 1, 16, SH_SITE_FIX_NONE, 0, -1, NULL, NULL, NULL, T_BARE, NULL },
    { "core:f_slot", SH_API_SITE_KIND_VSLOT, 1, 0, 1, 0, SH_SITE_FIX_NONE, 0, 2, NULL, "idActor", k_slot_except, SH_SIG_NONE, g_vslot_marker },
    { NULL, 0, 0, 0, 0, 0, SH_SITE_FIX_NONE, 0, -1, NULL, NULL, NULL, SH_SIG_NONE, NULL }
};
enum { S_CALL, S_ENTRY, S_EVENT, S_MISSING, S_BARE, S_SLOT };
/* Hook 0 is delivered by the vslot site, hook 1 by the entry site; the rest by C. */
const sh_api_hook_info SH_SCRIPT_HOOKS[SH_SCRIPT_HOOK_COUNT] = {
    { "slot_hook", 0, 0, S_SLOT }, { "entry_hook", 0, 0, S_ENTRY } };
static int g_active[SH_SCRIPT_HOOK_COUNT];
int sh_script_hook_active(int kind) { return kind >= 0 && kind < SH_SCRIPT_HOOK_COUNT && g_active[kind]; }

static int site_entry_detour(int v, volatile int *t)
{
    return ((scratch_fn)sh_hook_site_original(S_ENTRY, NULL))(v, t) + 2000;
}
static int hand_detour(int v, volatile int *t)
{
    return ((scratch_fn)sh_hook_site_original(S_BARE, NULL))(v, t) + 3000;
}

static int g_listed, g_listed_placed;
static char g_listed_why[200];
static void list_one(void *context, const char *name, int kind, int placed, const char *why)
{
    (void)context; (void)kind;
    g_listed++;
    g_listed_placed += placed || kind == SH_API_SITE_KIND_EVENT;
    if (!strcmp(name, "core:d_missing")) strncpy_s(g_listed_why, sizeof g_listed_why, why, _TRUNCATE);
}

static void site_table(uint8_t *code)
{
    volatile int tag = 0;
    static sig_result results[SH_SIG_COUNT];
    memcpy(code + 0x400, CALLEE, sizeof CALLEE);   /* SigEntry */
    memcpy(code + 0x500, CALLEE, sizeof CALLEE);   /* SigBare */
    memset(results, 0, sizeof results);
    results[T_BARE].name = "SigBare";
    results[T_BARE].status = SIG_OK;
    results[T_BARE].addr = (uintptr_t)(code + 0x500);
    results[T_CALL].name = "SigCall";
    results[T_CALL].status = SIG_OK;
    results[T_CALL].addr = (uintptr_t)(code + 0x400);   /* no E8 there */
    results[T_ENTRY].name = "SigEntry";
    results[T_ENTRY].status = SIG_OK;
    results[T_ENTRY].addr = (uintptr_t)(code + 0x400);
    results[T_MISSING].name = "SigMissing";
    results[T_MISSING].status = SIG_CHANGED;

    CHECK(sh_hook_site_place(S_ENTRY) == 0);                    /* before bind: no table */
    CHECK(!strcmp(sh_hook_site_why(S_ENTRY), ""));
    CHECK(sh_hook_sites_bind(g_img, results, SH_SIG_COUNT) == 5);   /* every site but the missing signature */
    CHECK(!strcmp(sh_hook_site_why(S_ENTRY), "") && !sh_hook_site_placed(S_ENTRY));

    /* an inline site with the table's trampoline */
    CHECK(sh_hook_site_place(S_ENTRY) == 1 && sh_hook_site_placed(S_ENTRY));
    CHECK(((scratch_fn)(code + 0x400))(5, &tag) == 2010 && tag == 1);
    CHECK(sh_hook_site_place(S_ENTRY) == 1);
    CHECK(sh_hook_site_from(S_ENTRY, (void *)0x1234));          /* an inline site: every caller */

    /* a callsite whose signature lands on something that is no call: refused once, logged once, never retried */
    g_nlogged = 0;
    CHECK(sh_hook_site_place(S_CALL) == 0);
    CHECK(strstr(sh_hook_site_why(S_CALL), "not an E8 call") != NULL);
    CHECK(g_nlogged == 1 && strstr(g_logged, "hook site core:a_call: the call site is not an E8 call") == g_logged);
    CHECK(sh_hook_site_place(S_CALL) == 0 && g_nlogged == 1);
    CHECK(!sh_hook_site_from(S_CALL, (void *)0x1234) || !sh_hook_site_placed(S_CALL));

    /* a signature that did not resolve; a site that patches nothing; a site with no trampoline in this build */
    CHECK(sh_hook_site_place(S_MISSING) == 0);
    CHECK(!strcmp(sh_hook_site_why(S_MISSING), "its signature SigMissing did not resolve on this executable"));
    CHECK(sh_hook_site_place(S_EVENT) == 1);
    CHECK(sh_hook_site_place_with(S_BARE, NULL) == 0);
    CHECK(!strcmp(sh_hook_site_why(S_BARE), "this build has no trampoline for it"));
    CHECK(sh_hook_site_place_with(S_BARE, (void *)hand_detour) == 0);   /* refused once: never again */

    /* out of range */
    CHECK(sh_hook_site_place(99) == 0 && !strcmp(sh_hook_site_why(99), "") && sh_hook_site_original(99, NULL) == NULL);

    /* a vslot site over the synthetic image, its except list leaving idPlayer alone: placed, then stood down once its
     * hook has no handler */
    {
        const void *const *ai = sh_rtti_vtable("idAI2"), *const *pl = sh_rtti_vtable("idPlayer");
        void *orig = ai ? (void *)ai[2] : NULL, *pl_orig = pl ? (void *)pl[2] : NULL;
        const void *object = ai;
        CHECK(ai != NULL && pl != NULL);
        CHECK(sh_hook_site_place(S_SLOT) == 1 && ai && ai[2] == (const void *)g_vslot_marker);
        CHECK(pl && pl[2] == pl_orig && pl_orig != (void *)g_vslot_marker);
        CHECK(sh_hook_site_original(S_SLOT, &object) == orig);
        g_active[0] = 1;
        sh_hook_sites_idle();
        CHECK(ai && ai[2] == (const void *)g_vslot_marker);         /* its hook still has a handler */
        g_active[0] = 0;
        sh_hook_sites_idle();
        CHECK(ai && ai[2] == orig && !sh_hook_site_placed(S_SLOT));
        CHECK(sh_hook_site_place(S_SLOT) == 1 && ai && ai[2] == (const void *)g_vslot_marker);   /* placed again */
        /* shared/custom vslot tracking via sh_hook_site_use */
        sh_hook_site_use(S_SLOT, 2);
        g_active[2] = 1;
        sh_hook_sites_idle();
        CHECK(ai && ai[2] == (const void *)g_vslot_marker && sh_hook_site_placed(S_SLOT));
        g_active[2] = 0;
        sh_hook_sites_idle();
        CHECK(ai && ai[2] == orig);
        CHECK(sh_hook_site_placed(S_ENTRY));                         /* an inline site stays */

        /* The scripted pickup adapter owns four slots of an excluded leaf.
         * An earlier trampoline must not truncate the table. Exercise both
         * teardown orders, then reopen with the cached stock pointers. */
        {
            static sh_site_patch leaf[4];
            const void *saved[SLOTS], *item = pl;
            for (unsigned i = 0; i < SLOTS; ++i) saved[i] = pl[i];
            for (int map = 0; map < 2; ++map) {
                for (unsigned i = 0; i < 4; ++i) {
                    CHECK(sh_site_patch_vslot(&leaf[i], "idPlayer", i, 0, NULL, g_vslot_marker));
                    CHECK(sh_site_patch_original(&leaf[i], &item) == saved[i]);
                }
                CHECK(sh_rtti_slots(pl) == SLOTS);
                CHECK(sh_hook_site_place(S_SLOT) && sh_hook_site_original(S_SLOT, &object) == orig);
                CHECK(ai[2] == g_vslot_marker && pl[2] == g_vslot_marker);
                if (!map) sh_hook_sites_idle();
                CHECK(pl[2] == g_vslot_marker);
                for (unsigned i = 4; i; --i) sh_site_patch_restore(&leaf[i-1]);
                if (map) sh_hook_sites_idle();
                CHECK(!memcmp(saved, pl, sizeof saved) && ai[2] == orig);
            }
        }
    }

    /* the listing sh_scripts hooks prints */
    g_listed = g_listed_placed = 0;
    g_listed_why[0] = 0;
    CHECK(sh_hook_sites_list(list_one, NULL) == 6 && g_listed == 6 && g_listed_placed == 2);   /* the entry, the event */
    CHECK(!strcmp(g_listed_why, "its signature SigMissing did not resolve on this executable"));
}

static void real_code(void)
{
    volatile int tag = 0;
    uint8_t *code = (uint8_t *)VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    CHECK(code != NULL);
    if (!code) return;
    memset(code, 0xCC, 4096);

    /* inline: a refused window first, then the patch */
    memcpy(code, CALLEE, sizeof CALLEE);
    CHECK(!sh_site_patch_entry(&g_entry, code, 15, SH_SITE_FIX_NONE, 0, (void *)entry_detour));
    CHECK(strstr(g_entry.why, "the window ends at +16, not at +15") != NULL);
    CHECK(!sh_site_patch_entry(&g_entry, code, 10, SH_SITE_FIX_NONE, 0, (void *)entry_detour));
    CHECK(strstr(g_entry.why, "not 14 to 48") != NULL);
    CHECK(!sh_site_patch_entry(&g_entry, code, 16, SH_SITE_FIX_RIP_LEA, 6, (void *)entry_detour));
    CHECK(strstr(g_entry.why, "the declared fix at +6 is not in the window") != NULL);
    CHECK(sh_site_patch_entry(&g_entry, code, 16, SH_SITE_FIX_NONE, 0, (void *)entry_detour));
    CHECK(((scratch_fn)code)(9, &tag) == 1018 && tag == 1);
    CHECK(sh_site_patch_entry(&g_entry, code, 16, SH_SITE_FIX_NONE, 0, (void *)entry_detour));   /* placed */

    /* a relative operand that is not declared */
    {
        static const unsigned char LEA[] = {
            0x48, 0x8D, 0x05, 0x10, 0, 0, 0,    /* lea rax, [rip+0x10] */
            0x8B, 0xC1, 0x03, 0xC0, 0x48, 0x87, 0xC0, 0x48, 0x87, 0xC0, 0xC3
        };
        sh_site_patch q;
        memset(&q, 0, sizeof q);
        memcpy(code + 0x200, LEA, sizeof LEA);
        CHECK(!sh_site_patch_entry(&q, code + 0x200, 14, SH_SITE_FIX_NONE, 0, (void *)entry_detour));
        CHECK(strstr(q.why, "the instruction at +0 is relative and is not the declared fix") != NULL);
        memset(&q, 0, sizeof q);
        CHECK(!sh_site_patch_entry(&q, code + 0x200, 14, SH_SITE_FIX_RIP_LOAD, 0, (void *)entry_detour));
    }

    /* callsite: two callers of one callee, one observed */
    memcpy(code + 0x100, CALLEE, sizeof CALLEE);
    write_caller(code + 0x140, code + 0x100);
    write_caller(code + 0x180, code + 0x100);
    CHECK(!sh_site_patch_call(&g_call, code + 0x140, 16, SH_SITE_FIX_NONE, 0, (void *)call_detour));
    CHECK(strstr(g_call.why, "not an E8 call") != NULL);
    CHECK(sh_site_patch_call(&g_call, code + 0x144, 16, SH_SITE_FIX_NONE, 0, (void *)call_detour));
    CHECK(g_call.ret == code + 0x149);
    tag = 0;
    CHECK(((scratch_fn)(code + 0x140))(9, &tag) == 1018 && tag == 1);
    CHECK(((scratch_fn)(code + 0x180))(9, &tag) == 18);
    CHECK(((scratch_fn)(code + 0x100))(4, &tag) == 8);
    CHECK(g_hits == 1);
    CHECK(!sh_site_patch_call(&g_other, code + 0x184, 16, SH_SITE_FIX_NONE, 0, (void *)call_detour));
    CHECK(strstr(g_other.why, "already patched by another site") != NULL && g_other.ret == NULL);
    site_table(code);
    /* the patches stay for the process: no thread may be inside when they come out */
}

/* ----------------------------------------------------------------- the build 13954591 executables */

static void real_image(const char *path)
{
    uint64_t base = 0;
    uint8_t *img = test_image_read(path, NULL, &base);
    const void *const *vt;
    uint32_t vt_rva, think;
    int vk;
    if (!img) { printf("FAIL cannot map %s\n", path); g_failures++; return; }
    CHECK(sh_rtti_build(img, (uintptr_t)base));
    printf("image %s: %u locators, %u classes with a primary vtable\n", path, sh_rtti_locators(), sh_rtti_classes());
    vt = sh_rtti_vtable("idAI2");
    CHECK(vt != NULL);
    if (vt) {
        vt_rva = (uint32_t)((const uint8_t *)vt - img);
        vk = vt_rva == 0x2035B30u;
        CHECK(vk || vt_rva == 0x204F900u);
        CHECK(sh_rtti_slots(vt) == 397);
        think = (uint32_t)((uint64_t)vt[272] - base);
        CHECK(think == (vk ? 0x3E0FE0u : 0x3E04E0u));
        printf("  idAI2 vtable rva 0x%x (%s), %u slots, slot 272 rva 0x%x\n", vt_rva, vk ? "vk" : "gl", sh_rtti_slots(vt), think);
        CHECK(sh_rtti_locators() == (vk ? 7295u : 7293u));     /* R-architecture 4.2's yield */
        CHECK(sh_rtti_classes() == (vk ? 7223u : 7221u));
    }
    CHECK(sh_rtti_vtables("idEntity", 1, NULL, 0) == 893);      /* the entity classes, both renderers */
    CHECK(sh_rtti_vtables("idActor", 1, NULL, 0) == 12);
    CHECK(sh_rtti_is_a("idAI2", "idActor") && sh_rtti_is_a("idPlayer", "idActor") && sh_rtti_is_a("idAI2", "idEntity"));
    CHECK(!sh_rtti_is_a("idPlayer", "idAI2"));
    CHECK(sh_rtti_class_of(vt) && !strcmp(sh_rtti_class_of(vt), "idAI2"));
    printf("  subtrees: idActor %u, idEntity %u, idAnimatedEntity %u\n", sh_rtti_vtables("idActor", 1, NULL, 0),
           sh_rtti_vtables("idEntity", 1, NULL, 0), sh_rtti_vtables("idAnimatedEntity", 1, NULL, 0));
    sh_rtti_reset();
    free(img);
}

int main(int argc, char **argv)
{
    int i;
    synthetic();
    make_headers();
    CHECK(sh_rtti_build(g_img, IMG_BASE));    /* the index the vslot site of the site table patches */
    real_code();
    sh_rtti_reset();
    for (i = 1; i < argc; i++) real_image(argv[i]);
    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
