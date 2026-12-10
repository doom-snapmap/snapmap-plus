/* script_policy.h -- the lookups the generic routes make in the policy tables (docs/engine-api.md, "Generic routes").
 *
 * tools/gen_script_api.js writes one table per kind of engine item from the ledger's projections (script_api_table.gen.h,
 * "Policy tables"): events, reflected fields, decl fields, cvars, console commands, decl types and enums. Each table is
 * sorted by its key in byte order and each entry begins with its key, so one binary search serves every table. Pure:
 * no engine, no Lua.
 *
 * A route searches with the name the game registered, never with the script's spelling: it finds the cvar, command,
 * event or decl type in the engine first, so a cvar written in another case has the same policy.
 *
 * Field keys. In the fields table "<class>" is every field a class declares, "<class>.<path>" one field or one part of
 * a struct; in the decl_fields table the first name is a decl type ("damage.damageParms.maxDamage") or a class a decl
 * is an instance of. <path> is dotted field names without element brackets ("inventory.ammo" for every element's ammo).
 *
 * The field policy follows a path through the objects it crosses (sh_policy_field_entry): an entity's own storage, a
 * struct inside it, and each object reached through a pointer. A pointer to a live map entity or to a named resource
 * (a decl) starts a context of its own, and that object's keys apply there. A pointer to any other object leads where
 * the game keeps no name the write could be checked or put back by, so only a key of an earlier context, which names
 * the path through that pointer, can allow a write there. */
#ifndef SH_SCRIPT_POLICY_H
#define SH_SCRIPT_POLICY_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One sorted table: `count` entries of `stride` bytes from `first`, each beginning with its key (const char *).
 * `access_at` is the byte offset of the entry's unsigned char access (SH_API_ACCESS_*), for the field tables; any
 * other table leaves it 0. */
typedef struct sh_policy_table {
    const void *first;
    size_t      stride;
    size_t      count;
    size_t      access_at;
} sh_policy_table;

/* The entry whose key is `key`, or NULL. */
const void *sh_policy_find(const sh_policy_table *table, const char *key);

/* The access a field entry gives (SH_API_ACCESS_*), read at the table's access_at. */
unsigned sh_policy_access(const sh_policy_table *table, const void *entry);

/* SH_API_ACCESS_NONE: the one access value the field walk needs to know. */
#define SH_POLICY_ACCESS_NONE 0u

/* One object a reflected path passes through. */
typedef struct sh_policy_context {
    const sh_policy_table *table;   /* fields, or decl_fields for a decl */
    const char *const     *names;   /* the first names its keys may have, most specific first: a decl's type, then
                                     * its classes from the most derived to the root */
    unsigned               count;
    const char            *path;    /* the rest of the path from this object, dotted, without brackets; "" for the
                                     * object itself */
    unsigned char          named;   /* 1: the root, a live map entity or a named resource; 0: reached through a
                                     * pointer to an object the game does not name */
} sh_policy_context;

/* The entry that governs a path, or NULL for the built-in default (a value may be read and never written).
 * Walking the contexts from the root, in each context:
 *   - the key "<name>.<path prefix>" decides, longest prefix first, then names in order;
 *   - its class default "<name>" decides when that default denies (an excluded class is closed to every path
 *     through it).
 * When nothing decided, the innermost context's class default does. An unnamed context's own keys decide only when
 * they deny. `*context_out` (optional) gets the deciding context's index, or -1. Paths longer than 255 bytes and
 * names longer than 127 have no key. */
const void *sh_policy_field_entry(const sh_policy_context *contexts, unsigned count, int *context_out);

/* The word a policy uses in sentences and in fields(): "none", "read", "write" or "write_restore". */
const char *sh_policy_access_word(unsigned access);

/* The tables the routes consult: the generated ones (script_api_policy.gen.c), or a test's. */
enum sh_policy_kind {
    SH_POLICY_EVENT, SH_POLICY_FIELD, SH_POLICY_DECL_FIELD, SH_POLICY_CVAR, SH_POLICY_COMMAND, SH_POLICY_DECL,
    SH_POLICY_KINDS
};
/* The table of that kind. */
const sh_policy_table *sh_policy_table_of(int kind);
/* Use `count` entries from `first` (of the generated entry type of that kind, sorted by key) instead of the generated
 * table; NULL goes back to it. For tests. */
void sh_policy_override(int kind, const void *first, size_t count);

/* The entry of the generated type for one engine item, by the name the game registered; NULL when the table has none
 * (which refuses the item). The pointers are to the generated types of script_api_table.gen.h. */
struct sh_api_event_policy;
struct sh_api_cvar_policy;
struct sh_api_command_policy;
struct sh_api_decl_policy;
const struct sh_api_event_policy *sh_policy_event(const char *name);
const struct sh_api_cvar_policy *sh_policy_cvar(const char *name);
const struct sh_api_command_policy *sh_policy_command(const char *name);
const struct sh_api_decl_policy *sh_policy_decl(const char *type);

/* ---- decisions: what a route may do, by its entry and the calling script's api version ----
 *
 * Each answers 1 when allowed; else 0 and, in *why (when given, static text), the reason in words that follow
 * "cannot <verb> <item>: ". The reason is the ledger's own when it excluded the item. */

/* What an event route wants (several may be asked at once; all must be allowed). */
#define SH_POLICY_WANT_RUN     1u   /* run_event, and a bound row's call */
#define SH_POLICY_WANT_QUEUE   2u   /* queue_event */
#define SH_POLICY_WANT_OBSERVE 4u   /* on.event */
#define SH_POLICY_WANT_CANCEL  8u   /* an on.event handler returning false */

/* An event, by the name the game registered. Every entry is obeyed at every api version: an entry that does not give
 * what is wanted is the ledger's judgement that it is unsafe (an animation command reading a clip a script cannot pass,
 * a cvar set by name), and such a refusal applies to api 1 too (R-architecture section 2). An event the table does not
 * list is allowed at api 1, whose run_event and on.event are otherwise frozen, and refused from api 2. */
int sh_policy_event_allows(const char *name, unsigned want, int api, const char **why);

/* The teardown classes the event's entry declares (a mask of 1u << SH_API_TEARDOWN_*), or the entity class alone when
 * the table does not list it. */
unsigned sh_policy_event_teardown(const char *name);

/* A cvar: its access (SH_API_ACCESS_*). A cvar the table does not list has none, at every version: the core census
 * classes every cvar, and the classes it denies (files, the player's saved settings, the process, the account) are
 * unsafe for any mod. `*why` explains NONE and READ (for a write). */
unsigned sh_policy_cvar_access(const char *name, const char **why);

/* A console command for console.run: 1 when its entry says run. */
int sh_policy_command_runs(const char *name, const char **why);

/* A decl type: what a script may do with its decls. */
#define SH_POLICY_DECL_READ   1u
#define SH_POLICY_DECL_EDIT   2u
#define SH_POLICY_DECL_CREATE 4u
/* At api 1 a type the table does not list may be read and edited (decl() and d:set are frozen) and an entry that
 * denies refuses; from api 2 the entry must allow it. Create exists from api 2 only. */
int sh_policy_decl_allows(const char *type, unsigned want, int api, const char **why);

#ifdef __cplusplus
}
#endif
#endif
