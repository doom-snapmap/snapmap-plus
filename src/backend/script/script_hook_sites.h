/* script_hook_sites.h -- how a script hook reaches the engine moment it observes (docs/engine-api.md, "Hook sites").
 *
 * A module declares each site in src/sdk/hooks/<module>.json and tools/gen_script_api.js writes the site table
 * (SH_API_SITES), each patched site's trampoline and the lazy install. This runtime places and removes the patches.
 * Three kinds patch the game; event, signal and phase sites patch nothing (the event bus, on.signal and the runtime's
 * own phases deliver them):
 *
 *   vslot     The trampoline is written into slot `slot` of the primary vtable of a class, and of every class
 *             descending from it when `subtree` is set. The vtables come from the game's own RTTI (below). Each vtable
 *             keeps the pointer its slot held, so the trampoline continues to the function of the object it was called
 *             on. The slots are put back when no handler is left. A slot write is one aligned 8-byte store, and the
 *             trampoline stays resident, so a thread mid-call keeps running the code it entered.
 *   inline    A 14-byte absolute jump at a function's entry (hook.h), over a window of `stolen` bytes that holds at
 *             most one relative instruction, the declared `fix` at `fix_at`, which the trampoline relocates. Placed on
 *             the first registration and kept while the game runs (hook_unpatch needs no thread inside); the
 *             trampoline passes straight through while its hooks have no handler.
 *   callsite  One E8 call instruction. Its callee's entry gets an inline patch as above, and the trampoline runs its
 *             hooks only when the return address is the one that call leaves: every other caller passes through.
 *             One callsite per callee.
 *
 * Before patching, everything is checked on the running executable: a vslot class must be in the RTTI index and its
 * slot inside each vtable it patches, an inline window must decode as whole instructions (x64_len.h) ending exactly at
 * `stolen` with no relative operand but the declared fix, and a callsite must be an E8 call. A site that fails a
 * check is refused with one sentence (why) and its hooks stay unavailable; nothing else changes. */
#ifndef SH_SCRIPT_HOOK_SITES_H
#define SH_SCRIPT_HOOK_SITES_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ----------------------------------------------------------------- the RTTI index */

/* The game's vtables by class, from the MSVC RTTI in its read-only data. Every qword pointing at a Complete Object
 * Locator (signature 1, its self-RVA its own RVA) is followed by a vtable; the locator's TypeDescriptor names the
 * class and its ClassHierarchyDescriptor lists the bases. A locator with offset 0 marks the class's primary vtable,
 * the one an object's first qword points at. `image` is the mapped module and `pointer_base` the address its absolute
 * pointers are relative to: the module's own address once loaded, the header's ImageBase for a file mapping that was
 * not relocated. Built once, on first use; 1 when built. */
int sh_rtti_build(const uint8_t *image, uintptr_t pointer_base);
void sh_rtti_reset(void);

unsigned sh_rtti_locators(void);   /* every locator a vtable follows, primary and secondary */
unsigned sh_rtti_classes(void);    /* classes with a primary vtable */

/* The primary vtable of a class ("idAI2"), or NULL. */
const void *const *sh_rtti_vtable(const char *cls);

/* How many slots a vtable holds: the function pointers before the next non-code qword. */
unsigned sh_rtti_slots(const void *const *vtable);

/* The primary vtables of `cls` and, with `subtree`, of every class that has it as a base: up to `cap` into `out`;
 * returns how many there are, which may exceed cap. */
unsigned sh_rtti_vtables(const char *cls, int subtree, const void *const **out, unsigned cap);
/* The same without the subtrees of the classes in `except` (NULL-terminated, at most 64; only with `subtree`): the
 * classes below `cls` that override the slot and have a site of their own. 0, with the offending name in *bad, when an
 * excepted class is not in the index or not below `cls`. */
unsigned sh_rtti_vtables_except(const char *cls, int subtree, const char *const *except, const void *const **out,
                                unsigned cap, const char **bad);

/* The class whose primary vtable this is, or NULL. */
const char *sh_rtti_class_of(const void *const *vtable);

/* 1 when `cls` is `base` or has it among its bases. */
int sh_rtti_is_a(const char *cls, const char *base);

/* ----------------------------------------------------------------- one site's patch */

/* The one instruction of an inline window the trampoline relocates (hook.h). */
enum sh_site_fix {
    SH_SITE_FIX_NONE,
    SH_SITE_FIX_RIP_LEA,
    SH_SITE_FIX_RIP_LOAD,
    SH_SITE_FIX_RELATIVE_CALL,
    SH_SITE_FIX_RELATIVE_JCC,
    SH_SITE_FIX_RIP_CMP32
};

typedef struct sh_site_vtable {
    const void *const *vtable;   /* a patched primary vtable */
    void              *original; /* the pointer its slot held */
} sh_site_vtable;

/* A patched site's state, zero before its first placement. Its vtable list is built once and kept, so a thread
 * still inside a trampoline after the slots are put back finds its function. */
typedef struct sh_site_patch {
    volatile long   placed;      /* 1 while the game holds the patch */
    void           *original;    /* inline, callsite: the trampoline into the stock function */
    const void     *ret;         /* callsite: the return address its call leaves */
    sh_site_vtable *vtables;     /* vslot: by vtable address */
    unsigned        nvtables;
    unsigned        slot;        /* vslot: the slot index */
    void           *trampoline;
    char            why[192];    /* why it was refused, or "" */
} sh_site_patch;

/* Writes `trampoline` into slot `slot` of the primary vtable of `cls` (and, with `subtree`, of every class below it
 * except the subtrees of `except`, NULL-terminated or NULL). 1 when the slots hold it.
 *
 * Several sites may cover one slot of a hierarchy, one per body, each excepting the subtrees the others cover. Each
 * vtable keeps the pointer its own slot held, so a site spanning classes with different bodies continues each call to
 * the body of the object's class. Exactly one trampoline fires per virtual call: only vtable slots change, never a
 * body, so an override that calls its parent's body directly (a super-call) does not pass through the parent site's
 * trampoline; and a (vtable, slot) is held by one site only, a second site that would patch it is refused, so no
 * trampoline is ever another's original. */
int sh_site_patch_vslot(sh_site_patch *p, const char *cls, unsigned slot, int subtree, const char *const *except,
                        void *trampoline);
/* Forget every vtable slot claimed by a vslot patch (tests). */
void sh_site_patch_forget_claims(void);

/* Places an inline patch at `entry`. 1 when placed, or already placed. */
int sh_site_patch_entry(sh_site_patch *p, uint8_t *entry, unsigned stolen, unsigned fix, unsigned fix_at,
                        void *trampoline);

/* Places an inline patch on the callee of the E8 call at `call`, observing that call only. */
int sh_site_patch_call(sh_site_patch *p, uint8_t *call, unsigned stolen, unsigned fix, unsigned fix_at,
                       void *trampoline);

/* Puts a vslot patch's slots back. Inline and callsite patches stay. */
void sh_site_patch_restore(sh_site_patch *p);

/* The function a trampoline continues to: for a vslot, the original of the object's vtable (or NULL when the object's
 * vtable is not in this site, e.g. when a trampoline shared across sites probes each one); otherwise the trampoline
 * into the stock function. */
void *sh_site_patch_original(const sh_site_patch *p, const void *object);

/* 1 when a trampoline called with this return address should run its hooks: always for vslot and inline patches,
 * and for a callsite only when the call came from its own instruction. */
static __inline int sh_site_patch_from(const sh_site_patch *p, const void *return_address)
{
    return !p->ret || p->ret == return_address;
}

/* ----------------------------------------------------------------- the site table */

struct sig_result;

/* The sites of the generated table (SH_API_SITES, script_api_sites.gen.c), each placed through the patches above. Bind
 * reads each inline and callsite site's signature (its sh_sig_id target) from the boot results, which are in id order:
 * sh_hook_sites_bind(module_base, sh_sig_results(), SH_SIG_COUNT). It keeps the module for the RTTI index and patches
 * nothing. Returns how many sites can be placed (event, signal and phase sites always can). Called once by the script
 * hooks' install, before sh_api_sites_register. */
int sh_hook_sites_bind(const uint8_t *module_base, const struct sig_result *results, size_t count);

/* Places a site's patch with the trampoline the table names: 1 when placed (or already placed, or a site that patches
 * nothing); 0 when refused, which is logged once ("hook site <module>:<site>: <why>") and never retried. */
int sh_hook_site_place(unsigned site);
/* The same with a hand-written trampoline: a site whose handlers a module dispatches itself (the event bus's notice
 * site), declared in src/sdk/hooks/<module>.json like any other. */
int sh_hook_site_place_with(unsigned site, void *trampoline);
/* Why a site was refused; "" while it is placed or was not tried. Never NULL. */
const char *sh_hook_site_why(unsigned site);
int sh_hook_site_placed(unsigned site);
/* The function a site's trampoline continues to (sh_site_patch_original). */
void *sh_hook_site_original(unsigned site, const void *object);
/* 1 when a trampoline called with this return address runs its hooks (sh_site_patch_from). */
int sh_hook_site_from(unsigned site, const void *return_address);
/* Record that hook `hook_kind` (SH_SCRIPT_HOOK_*) uses `site`, so shared/custom vslot sites stay placed while any
 * associated hook remains active and restore once all of them go idle. */
void sh_hook_site_use(unsigned site, int hook_kind);
/* Puts back the slots of every vslot site none of whose hooks has a handler (the runtime's hook-idle callback). */
void sh_hook_sites_idle(void);
/* Every site of the table with its state, for sh_scripts hooks; returns the count. */
unsigned sh_hook_sites_list(void (*fn)(void *context, const char *name, int kind, int placed, const char *why),
                            void *context);

#ifdef __cplusplus
}
#endif
#endif
