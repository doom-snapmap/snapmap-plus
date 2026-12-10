/* The lookups over the ledger's policy tables (script_policy.h). Pure: no engine, no Lua. */
#include <string.h>
#include "script_policy.h"

const void *sh_policy_find(const sh_policy_table *t, const char *key)
{
    size_t lo = 0, hi;
    if (!t || !t->first || !t->stride || !key) return NULL;
    hi = t->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const void *rec = (const char *)t->first + mid * t->stride;
        const char *k = *(const char *const *)rec;
        int c = k ? strcmp(key, k) : -1;
        if (!c) return rec;
        if (c < 0) hi = mid;
        else lo = mid + 1;
    }
    return NULL;
}

unsigned sh_policy_access(const sh_policy_table *t, const void *entry)
{
    if (!t || !entry || !t->access_at) return SH_POLICY_ACCESS_NONE;
    return *((const unsigned char *)entry + t->access_at);
}

/* "<name>.<first n bytes of path>" into buf, or 0 when it does not fit. */
static int key_of(char *buf, size_t cap, const char *name, const char *path, size_t n)
{
    size_t a = strlen(name);
    if (!a || a > 127 || a + 1 + n + 1 > cap) return 0;
    memcpy(buf, name, a);
    if (n) {
        buf[a] = '.';
        memcpy(buf + a + 1, path, n);
        buf[a + 1 + n] = '\0';
    } else {
        buf[a] = '\0';
    }
    return 1;
}

/* The context's key with the longest path prefix, names in order within one prefix length. */
static const void *path_entry(const sh_policy_context *c)
{
    char key[384];
    size_t len = c->path ? strlen(c->path) : 0;
    if (!len || len > 255) return NULL;
    for (;;) {
        unsigned i;
        for (i = 0; i < c->count; i++) {
            const void *e;
            if (c->names[i] && key_of(key, sizeof key, c->names[i], c->path, len) &&
                (e = sh_policy_find(c->table, key)) != NULL)
                return e;
        }
        while (len && c->path[len - 1] != '.') len--;   /* drop the last name */
        if (!len) return NULL;
        len--;                                          /* and its dot */
    }
}

static const void *class_default(const sh_policy_context *c)
{
    unsigned i;
    for (i = 0; i < c->count; i++) {
        const void *e;
        if (c->names[i] && strlen(c->names[i]) <= 127 && (e = sh_policy_find(c->table, c->names[i])) != NULL) return e;
    }
    return NULL;
}

const void *sh_policy_field_entry(const sh_policy_context *ctx, unsigned count, int *context_out)
{
    unsigned i;
    if (context_out) *context_out = -1;
    if (!ctx || !count) return NULL;
    for (i = 0; i < count; i++) {
        const sh_policy_context *c = &ctx[i];
        const void *e = path_entry(c);
        if (e && (c->named || sh_policy_access(c->table, e) == SH_POLICY_ACCESS_NONE)) {
            if (context_out) *context_out = (int)i;
            return e;
        }
        e = class_default(c);
        if (e && sh_policy_access(c->table, e) == SH_POLICY_ACCESS_NONE) {
            if (context_out) *context_out = (int)i;
            return e;
        }
    }
    if (ctx[count - 1].named) {
        const void *e = class_default(&ctx[count - 1]);
        if (e) {
            if (context_out) *context_out = (int)(count - 1);
            return e;
        }
    }
    return NULL;
}

const char *sh_policy_access_word(unsigned access)
{
    switch (access) {
    case 1: return "read";
    case 2: return "write";
    case 3: return "write_restore";
    default: return "none";
    }
}

/* ---- the tables ---- */
#include "script_api_table.gen.h"

static const sh_policy_table k_generated[SH_POLICY_KINDS] = {
    { SH_API_EVENT_POLICY, sizeof(sh_api_event_policy), SH_API_EVENT_POLICY_COUNT, 0 },
    { SH_API_FIELD_POLICY, sizeof(sh_api_field_policy), SH_API_FIELD_POLICY_COUNT, offsetof(sh_api_field_policy, access) },
    { SH_API_DECL_FIELD_POLICY, sizeof(sh_api_field_policy), SH_API_DECL_FIELD_POLICY_COUNT,
      offsetof(sh_api_field_policy, access) },
    { SH_API_CVAR_POLICY, sizeof(sh_api_cvar_policy), SH_API_CVAR_POLICY_COUNT, offsetof(sh_api_cvar_policy, access) },
    { SH_API_COMMAND_POLICY, sizeof(sh_api_command_policy), SH_API_COMMAND_POLICY_COUNT, 0 },
    { SH_API_DECL_POLICY, sizeof(sh_api_decl_policy), SH_API_DECL_POLICY_COUNT, 0 },
};
static sh_policy_table g_override[SH_POLICY_KINDS];
static unsigned char g_overridden[SH_POLICY_KINDS];

const sh_policy_table *sh_policy_table_of(int kind)
{
    if (kind < 0 || kind >= SH_POLICY_KINDS) return NULL;
    return g_overridden[kind] ? &g_override[kind] : &k_generated[kind];
}

void sh_policy_override(int kind, const void *first, size_t count)
{
    if (kind < 0 || kind >= SH_POLICY_KINDS) return;
    g_overridden[kind] = first != NULL;
    g_override[kind] = k_generated[kind];
    g_override[kind].first = first;
    g_override[kind].count = first ? count : 0;
}

const sh_api_event_policy *sh_policy_event(const char *name)
{
    return (const sh_api_event_policy *)sh_policy_find(sh_policy_table_of(SH_POLICY_EVENT), name);
}

const sh_api_cvar_policy *sh_policy_cvar(const char *name)
{
    return (const sh_api_cvar_policy *)sh_policy_find(sh_policy_table_of(SH_POLICY_CVAR), name);
}

const sh_api_command_policy *sh_policy_command(const char *name)
{
    return (const sh_api_command_policy *)sh_policy_find(sh_policy_table_of(SH_POLICY_COMMAND), name);
}

const sh_api_decl_policy *sh_policy_decl(const char *type)
{
    return (const sh_api_decl_policy *)sh_policy_find(sh_policy_table_of(SH_POLICY_DECL), type);
}
