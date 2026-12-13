/* script_event_bus.h -- every engine event a script observes or cancels (on.event, on.before_event), over two sites
 * of src/sdk/hooks/core.json, verified on both renderers of build 13954591:
 *
 *   process_event  idClass::ProcessEventArgPtr (VK 0x140B47250 / GL 0x140B46840): every event a receiver runs. When
 *                  the event's record names a notice (idEventDef +0x50; 12 game events do, all notice_EV_*), the
 *                  function hands that notice to the receiver's listeners after the handler, straight through
 *                  NotifyListeners, so the bus delivers it here too.
 *   post_notice    idEventReceiver::PostNotice (VK 0x140B45400 / GL 0x140B449F0): every other notice. Its varargs
 *                  are n idEventArg pointers; NotifyListeners prepends the receiver as an 'r' value, so a notice's
 *                  format begins with 'r' and the bus sees the same values its listeners do.
 *
 * Lua (src/sdk/api/core/event_bus.json):
 *          on.event(name, key, fn | nil [, opts])          observe: the handler's return is ignored
 *          on.before_event(name, key, fn | nil [, opts])   filter: false cancels the event and later handlers
 *          key is a name of the mod's choosing or an entity (that entity's events only); a second registration
 *          under one key replaces the first; nil removes it; opts are priority, class and def as for every hook.
 *          The event's policy (script_policy.h) must allow observe, and cancel for on.before_event.
 *          fn(subject, args, name): subject is the entity the event is about (the receiver; for a hands or horns
 *          receiver the player who owns it), a view of a receiver that is no entity, or nil.
 *
 * Order at one event: filters followed by observers,
 * each pass by priority (highest first), then the map's mod order, then registration order. All of them run
 * before the engine's handler. Zero cost while nothing listens: one global count, then one bit of a 512-byte mask
 * per event number.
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
#define SH_EVBUS_MAX_ARGS       8   /* the most values an idEventDef takes (1,611 records, both renderers) */

/* idEventDef, build 13954591, as its constructor fills it (VK 0x140B44840 / GL 0x140B43E30; 1,611 call sites on
 * each renderer). */
#define SH_EVDEF_NAME_OFF       0x00u
#define SH_EVDEF_FORMAT_OFF     0x08u
#define SH_EVDEF_TYPES_OFF      0x10u
#define SH_EVDEF_ARGNAMES_OFF   0x18u
#define SH_EVDEF_RETURNS_OFF    0x28u
#define SH_EVDEF_NUMARGS_OFF    0x2Cu
#define SH_EVDEF_NUM_OFF        0x34u
#define SH_EVDEF_FLAGS_OFF      0x38u
#define SH_EVDEF_TYPE_OFF       0x3Cu
#define SH_EVDEF_CATEGORY_OFF   0x40u
#define SH_EVDEF_HELP_OFF       0x48u
#define SH_EVDEF_NOTIFY_OFF     0x50u

/* idEventArg (0x18 bytes): its format char at +0, its value at +8 ('v' and 'a' three floats, 'c' four). */
#define SH_ENG_EVENT_ARG_SIZE   0x18u

typedef struct sh_evbus_arg {
    char     type;      /* +0x00: 'i','b','f','v','a','c','s','1','2','e','r','d','4','7' */
    char     pad[7];    /* +0x01..+0x07 */
    uint64_t value;     /* +0x08..+0x0F */
    uint64_t extra;     /* +0x10..+0x17 */
} sh_evbus_arg;

/* The idEventDef record, field for field (tests build their own). */
typedef struct sh_evbus_def {
    const char *name;          /* +0x00 */
    const char *format_spec;   /* +0x08: one char per value */
    const char *cpp_types;     /* +0x10: "idEntity*;float;", NULL for none */
    const char *arg_names;     /* +0x18: "activator;", NULL when the game names none */
    const char *defaults;      /* +0x20 */
    char        returns;       /* +0x28: the format char of the value it returns, 0 for none */
    char        pad0[3];
    int32_t     numargs;       /* +0x2C */
    uint32_t    pad1;          /* +0x30 */
    uint32_t    eventnum;      /* +0x34 */
    uint32_t    flags;         /* +0x38 */
    int32_t     event_type;    /* +0x3C: SH_EVTYPE_* */
    const char *category;      /* +0x40 */
    const char *help;          /* +0x48 */
    const struct sh_evbus_def *notify_def;   /* +0x50: the notice the event fans out to listeners, or NULL */
} sh_evbus_def;

enum sh_evtype { SH_EVTYPE_GAME, SH_EVTYPE_ACTION, SH_EVTYPE_ANIMEVENT, SH_EVTYPE_FSM, SH_EVTYPE_NOTICE,
                 SH_EVTYPE_SSACTION, SH_EVTYPE_COUNT };

/* ---------------------------------------------------------------- what each value is, by its C++ type */

/* The format char alone does not decide a value (R-architecture 4.1): an 'e' carries idEntity*, idAI2* or idPlayer*,
 * an 'r' an idEventReceiver* or a metrics record, a 'd' one of 33 decl classes, an 'i' an int or an enum. */
enum sh_evarg_kind {
    SH_EVARG_NONE,
    SH_EVARG_INT,        /* 'i' int */
    SH_EVARG_ENUM,       /* 'i' of an enum type: its member names; cls is the enum */
    SH_EVARG_BOOL,       /* 'b', or 'i' of type bool */
    SH_EVARG_FLOAT,      /* 'f' */
    SH_EVARG_VEC,        /* 'v' idVec3 */
    SH_EVARG_ANGLES,     /* 'a' idAngles */
    SH_EVARG_COLOR,      /* 'c' idColor */
    SH_EVARG_TEXT,       /* 's' */
    SH_EVARG_ANIM_PATH,  /* '1' idAnimWebPath, as text */
    SH_EVARG_JOINT,      /* '2' idJointName, as text */
    SH_EVARG_CLIP,       /* '4' idMD6Anim*: the clip's name, or nil */
    SH_EVARG_ENTITY,     /* 'e', or 'r' of an entity class: an entity handle of class cls */
    SH_EVARG_RECEIVER,   /* 'r' idEventReceiver*: any handle of an event receiver */
    SH_EVARG_HANDLE,     /* 'r' or 'd'-less pointer of a class a non-entity handle kind wraps (kind_of names it) */
    SH_EVARG_DECL,       /* 'd': a decl of class cls */
    SH_EVARG_VIEW,       /* a pointer no handle kind supplies (idPlayerMetrics*, idDamageParms*): observed as a
                          * view, never sent; an event that takes one cannot be run or queued by a script */
    SH_EVARG_UNKNOWN     /* a format char the bus does not know */
};

typedef struct sh_evarg_type {
    unsigned char kind;        /* SH_EVARG_* */
    char          fmt;         /* its format char */
    char          cls[96];     /* ENTITY, HANDLE, DECL, VIEW: the class; ENUM: the enum; "" otherwise */
    char          name[48];    /* the game's name for it, "" when it gives none */
} sh_evarg_type;

/* What the classifier may ask about classes; any member may be NULL (then: only idEntity is an entity class, and no
 * non-entity kind wraps a class). */
typedef struct sh_evarg_classes {
    int (*is_entity_class)(const char *cls);   /* 1 when cls is idEntity or descends from it */
    int (*handle_kind_of)(const char *cls);    /* a non-entity handle kind whose class is cls or descends from it, or
                                                * -1 */
} sh_evarg_classes;

/* Classify one value from its format char and its C++ type ("idEntity*", "const idVec3 &", "aiFoci_t"). Pure. */
void sh_evarg_classify(char fmt, const char *cpp_type, const sh_evarg_classes *classes, sh_evarg_type *out);

/* An event as a script sees it, read from its record. */
typedef struct sh_evdef_info {
    const void    *def;
    char           name[128];
    char           format[SH_EVBUS_MAX_ARGS + 1];
    int            numargs;
    char           returns;              /* format char of its value, 0 for none */
    int            type;                 /* SH_EVTYPE_* */
    uint32_t       eventnum;
    uint32_t       flags;
    char           category[64];
    char           help[512];
    const void    *notify;               /* its notice's record, or NULL */
    sh_evarg_type  args[SH_EVBUS_MAX_ARGS];
} sh_evdef_info;

/* Read a record (every read fenced in the engine build): 1, or 0 when it cannot be read or takes more than
 * SH_EVBUS_MAX_ARGS values. */
const sh_evarg_classes *sh_script_event_bus_classes(void);
int sh_evdef_read(const void *def, const sh_evarg_classes *classes, sh_evdef_info *out);
/* The word events.info gives a value's type: "integer", "enum:<Enum>", "boolean", "number", "vec3", "angles",
 * "color", "string", "anim_path", "joint", "clip", "entity", "handle", "decl", "view", "unknown". */
const char *sh_evarg_word(const sh_evarg_type *t);
const char *sh_evtype_name(int type);   /* "GAME", "ACTION", ... */

/* ---------------------------------------------------------------- engine operations */

typedef struct sh_script_event_bus_ops {
    /* An event name to its eventnum (< 4096) and canonical name: 1, or 0 when the game has none. */
    int         (*resolve_event)(const char *name, uint32_t *out_evnum, const char **out_canonical);
    /* An idDecl's name, or NULL. */
    const char *(*decl_name)(const void *decl);
    /* Place the process_event site (its first registration); 1 when placed. */
    int         (*ensure_hook)(void);
    /* --- each may be NULL --- */
    /* Place the post_notice site; 1 when placed. */
    int         (*ensure_notices)(void);
    /* The record of an event by name, or NULL. */
    const void *(*find_def)(const char *name);
    /* The most derived class of an engine object (its vtable's RTTI), or NULL. */
    const char *(*object_class)(const void *object);
    /* 1 when class cls is base or descends from it (RTTI). */
    int         (*class_is_a)(const char *cls, const char *base);
    /* 1 when the receiver's class answers the event (idEventReceiver vtable +0x30, RespondsTo). */
    int         (*responds_to)(const void *receiver, const void *def);
    /* A clip (idMD6Anim) by name, or NULL; and a clip's name (its idAtomicString at +8), or NULL. */
    const void *(*clip_find)(const char *name);
    const char *(*clip_name)(const void *clip);
    /* Read an engine object's memory, fenced: 1 when all n bytes were read. */
    int         (*read)(const void *addr, void *out, size_t n);
} sh_script_event_bus_ops;

typedef void *(*sh_evbus_orig_fn)(void *self, void *retbuf, const void *ev, const void *args);

void sh_script_event_bus_set_ops(const sh_script_event_bus_ops *ops);
const sh_script_event_bus_ops *sh_script_event_bus_ops_get(void);
void sh_script_event_bus_register(void);
void sh_script_event_bus_reset(void);

/* O(1) state inspection (for tests and diagnostics). */
int  sh_script_event_bus_active(void);
int  sh_script_event_bus_bit_set(uint32_t evnum);
const uint8_t *sh_script_event_bus_mask(void);

/* The process_event site's body (the engine detour runs it; tests and benchmarks call it with a fake original):
 * the listeners of the event, then its notice's observers when the record names one, then orig unless a handler
 * cancelled it (then retbuf is zeroed and returned). */
void *sh_script_event_bus_intercept(void *self, void *retbuf, const void *ev, const void *args,
                                    sh_evbus_orig_fn orig);
/* The post_notice site's body: the notice's observers, with args the n values the poster passed (the receiver is
 * prepended, as NotifyListeners does). Observe only; the caller always forwards. */
void sh_script_event_bus_notice(void *receiver, const void *notice_def, int n, const sh_evbus_arg *const *args);

/* The listeners of one event at one receiver (args: its numargs values): 1 to run the engine's handler, 0 when a
 * filter cancelled it. */
int  sh_script_event_bus_dispatch(void *self, uint32_t evnum, const void *ev, const void *args);

/* The entity an event at `receiver` is about: the receiver itself when it is an entity; for a hands receiver
 * (idHands +0x2B0, idPlayer*) or a demon player's hands or horns (idDemonPlayerHands +0x4B68, idDemonPlayerHorns
 * +0x30, each an idManagedClassPtr: spawn id at +0, object at +8) the player who owns it; else NULL. Offsets from
 * reference/idlib_schema.json, read on both renderers. */
void *sh_script_event_bus_subject(void *receiver, const char *receiver_class);
#define SH_EVBUS_HANDS_OWNER          0x2B0u
#define SH_EVBUS_DEMON_HANDS_OWNER    0x4B68u
#define SH_EVBUS_DEMON_HORNS_OWNER    0x30u

/* Every registration, for sh_scripts hooks: fn once each, event by event, in dispatch order. Returns the count. */
typedef struct sh_evbus_reg {
    const char *salt;
    const char *event;      /* the event's name */
    const char *mode;       /* "event" or "before_event" */
    const char *key;        /* the key: the name the mod gave, or "entity <handle>" */
    int         priority;
    int         position;   /* from 1, within the event and mode */
    const char *class_name; /* NULL for none */
    const char *def;        /* NULL for none */
} sh_evbus_reg;
int sh_script_event_bus_list(void (*fn)(void *context, const sh_evbus_reg *reg), void *context);

#ifndef SH_SCRIPT_PURE
int sh_script_event_bus_install(const uint8_t *module_base);
#endif

#ifdef __cplusplus
}
#endif

#endif /* SH_SCRIPT_EVENT_BUS_H */
