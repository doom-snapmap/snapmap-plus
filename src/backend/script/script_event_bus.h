/* script_event_bus.h -- Universal O(1) Event Receive Bus (on.event) over
 * idClass::ProcessEventArgPtr (VK 0x140B47250 / GL 0x140B46840, build 13954591).
 *
 * Pure half builds standalone under SH_SCRIPT_PURE for offline unit testing
 * and micro-benchmarking.
 *
 * Lua API (registered via src/sdk/api/core/event_bus.json):
 *   local h = on.event(target_or_nil, event_name, fn(entity_or_nil, args, event_name))
 *   h:remove()   -- or on.unhook(h) / on.unhook("event", h)
 *
 * Fast path:
 *   1. if (!g_evbus_any) return orig(self, retbuf, ev, args);
 *   2. evnum = *(uint32_t *)(ev + 0x34);
 *      if (evnum >= 4096 || !(g_evbus_mask[evnum >> 3] & (1u << (evnum & 7))))
 *          return orig(self, retbuf, ev, args);
 *   Zero locks, zero allocations, zero Lua calls on the unfiltered fast path.
 *
 * Filter semantics:
 *   If any matching handler returns boolean false, later handlers are skipped,
 *   orig() is suppressed, retbuf (0x18 bytes) is zeroed (type = 0), and retbuf
 *   is returned per idClass::ProcessEventArgPtr ABI.
 */
#ifndef SH_SCRIPT_EVENT_BUS_H
#define SH_SCRIPT_EVENT_BUS_H

#include <stddef.h>
#include <stdint.h>
#include "../signatures.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SH_EVBUS_MAX_EVENTS     4096u
#define SH_EVBUS_MASK_BYTES     (SH_EVBUS_MAX_EVENTS / 8u)  /* 512 bytes = 4096 bits */
#define SH_EVBUS_MAX_DEPTH      8
#define SH_EVBUS_PROCESS_STOLEN 14u

/* Exact DOOM 2016 build 13954591 idEventDef offsets (verified VK + GL). */
#define SH_EVDEF_NAME_OFF       0x00u
#define SH_EVDEF_FORMAT_OFF     0x08u
#define SH_EVDEF_NUMARGS_OFF    0x2Cu
#define SH_EVDEF_NUM_OFF        0x34u
#define SH_EVDEF_TYPE_OFF       0x3Cu
#define SH_EVDEF_NOTIFY_OFF     0x50u

/* Exact DOOM 2016 build 13954591 idEventArg layout (0x18 = 24 bytes). */
#define SH_ENG_EVENT_ARG_SIZE   0x18u

typedef struct sh_evbus_arg {
    char     type;      /* +0x00: 'i','b','f','v','a','c','s','1','2','e','r','d','4',... */
    char     pad[7];    /* +0x01..+0x07 */
    uint64_t value;     /* +0x08..+0x0F */
    uint64_t extra;     /* +0x10..+0x17 */
} sh_evbus_arg;

/* Pure-test compatible idEventDef layout matching DOOM's exact field offsets. */
typedef struct sh_evbus_def {
    const char *name;        /* +0x00 */
    const char *format_spec; /* +0x08 */
    uint8_t     pad1[0x1C];  /* +0x10..+0x2B */
    int32_t     numargs;     /* +0x2C */
    uint32_t    pad2;        /* +0x30 */
    uint32_t    eventnum;    /* +0x34 */
    uint32_t    flags;       /* +0x38 */
    int32_t     event_type;  /* +0x3C */
    uint8_t     pad3[0x10];  /* +0x40..+0x4F */
    void       *notify_def;  /* +0x50 */
} sh_evbus_def;

/* Engine operations required by the event bus (real engine or test fake). */
typedef struct sh_script_event_bus_ops {
    /* Resolve an event name to its eventnum (< 4096) and optional canonical name. Returns 1 on match, 0 if unknown. */
    int         (*resolve_event)(const char *name, uint32_t *out_evnum, const char **out_canonical);
    /* Read an idDecl's canonical name string, or NULL if unreadable. */
    const char *(*decl_name)(const void *decl);
    /* Ensure the ProcessEventArgPtr detour is installed (optional in pure tests). Returns 1 if ready, 0 on failure. */
    int         (*ensure_hook)(void);
} sh_script_event_bus_ops;

typedef void *(*sh_evbus_orig_fn)(void *self, void *retbuf, const void *ev, const void *args);

void sh_script_event_bus_set_ops(const sh_script_event_bus_ops *ops);
void sh_script_event_bus_register(void);
void sh_script_event_bus_reset(void);

/* O(1) state inspection (for tests and diagnostics). */
int  sh_script_event_bus_active(void);
int  sh_script_event_bus_bit_set(uint32_t evnum);
const uint8_t *sh_script_event_bus_mask(void);

/* Full fast-path + dispatch wrapper matching the live detour (usable in pure tests and benchmarks). */
void *sh_script_event_bus_intercept(void *self, void *retbuf, const void *ev, const void *args,
                                    sh_evbus_orig_fn orig);

/* Slow-path dispatch invoked after the O(1) bitmask hits. Returns 1 to run orig, 0 to suppress. */
int  sh_script_event_bus_dispatch(void *self, uint32_t evnum, const void *ev, const void *args);

enum sh_event_bus_sig {
    SH_EVBUS_SIG_PROCESS_EVENT_ARG_PTR,
    SH_EVBUS_SIG_COUNT
};

extern const sig_entry SH_EVENT_BUS_SIGNATURES[];

#ifndef SH_SCRIPT_PURE
int sh_script_event_bus_install(const uint8_t *module_base);
#endif

#ifdef __cplusplus
}
#endif

#endif /* SH_SCRIPT_EVENT_BUS_H */
