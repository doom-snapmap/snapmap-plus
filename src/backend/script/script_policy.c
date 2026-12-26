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

/* Normalize runtime C++ template/scoped class names (e.g. "idHealthT < T , N >::component_t")
 * to the ledger's identifier spelling ("idHealthT_T_N__component_t"). */
static size_t norm_class_name(const char *raw, char *out, size_t cap)
{
    size_t w = 0;
    const char *p = raw;
    if (!raw || !cap) return 0;
    while (*p) {
        unsigned char c = (unsigned char)*p;
        if (c == ' ' || c == '\t') {
            p++;
            continue;
        }
        if (c == ':' && p[1] == ':') {
            if (w + 1 >= cap) return 0;
            out[w++] = '_';
            p += 2;
            continue;
        }
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) {
            if (w + 1 >= cap) return 0;
            out[w++] = '_';
            p++;
            continue;
        }
        if (w + 1 >= cap) return 0;
        out[w++] = (char)c;
        p++;
    }
    out[w] = '\0';
    return w;
}

/* "<name>.<first n bytes of path>" into buf, or 0 when it does not fit. */
static int key_of(char *buf, size_t cap, const char *name, const char *path, size_t n)
{
    char norm[160];
    size_t a = norm_class_name(name, norm, sizeof norm);
    if (!a || a > 127 || a + 1 + n + 1 > cap) return 0;
    memcpy(buf, norm, a);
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
        char norm[160];
        size_t a;
        const void *e;
        if (c->names[i] && (a = norm_class_name(c->names[i], norm, sizeof norm)) > 0 && a <= 127 &&
            (e = sh_policy_find(c->table, norm)) != NULL)
            return e;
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
    { SH_API_SIGNAL_POLICY, sizeof(sh_api_event_policy), SH_API_SIGNAL_POLICY_COUNT, 0 },
    { SH_API_NODE_POLICY, sizeof(sh_api_event_policy), SH_API_NODE_POLICY_COUNT, 0 },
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

/* ---- decisions ---- */

static int said(const char **why, const char *text)
{
    if (why) *why = text;
    return 0;
}

int sh_policy_signal_allows(const char *name, unsigned want, const char **why)
{
    const sh_api_event_policy *p = (const sh_api_event_policy *)sh_policy_find(sh_policy_table_of(SH_POLICY_SIGNAL), name);
    if (why) *why = NULL;
    if (!p) return said(why, "the signal list does not offer it to scripts");
    if (((want & SH_POLICY_WANT_OBSERVE) && !p->observe) || ((want & SH_POLICY_WANT_RUN) && !(p->call & SH_API_CALL_RUN)))
        return said(why, p->reason ? p->reason : "the signal list does not allow this operation");
    return 1;
}

int sh_policy_event_allows(const char *name, unsigned want, const char **why)
{
    const sh_api_event_policy *e = sh_policy_event(name);
    unsigned call;
    if (why) *why = NULL;
    if (!e) return said(why, "the event list does not offer it to scripts");
    call = e->call;
    if ((want & SH_POLICY_WANT_RUN) && !(call & SH_API_CALL_RUN))
        return said(why, e->reason ? e->reason : (call & SH_API_CALL_QUEUE)
            ? "the event list lets a script queue it with queue_event but not run it at once"
            : "the event list does not let a script send it");
    if ((want & SH_POLICY_WANT_QUEUE) && !(call & SH_API_CALL_QUEUE))
        return said(why, e->reason ? e->reason : (call & SH_API_CALL_RUN)
            ? "the event list lets a script run it at once with run_event but not queue it"
            : "the event list does not let a script send it");
    if ((want & SH_POLICY_WANT_OBSERVE) && !e->observe)
        return said(why, e->reason ? e->reason : "the event list does not let a script observe it");
    if ((want & SH_POLICY_WANT_CANCEL) && !e->cancel)
        return said(why, e->reason ? e->reason : "the event list lets a script observe it but not cancel it");
    return 1;
}

unsigned sh_policy_event_teardown(const char *name)
{
    const sh_api_event_policy *e = sh_policy_event(name);
    return e ? e->teardown : (1u << SH_API_TEARDOWN_ENTITY);
}

unsigned sh_policy_cvar_access(const char *name, const char **why)
{
    const sh_api_cvar_policy *c = sh_policy_cvar(name);
    if (why) *why = NULL;
    if (!c) {
        if (why) *why = "the cvar list does not offer it to scripts";
        return SH_API_ACCESS_NONE;
    }
    if (why && c->access != SH_API_ACCESS_WRITE_RESTORE)
        *why = c->reason ? c->reason : c->access == SH_API_ACCESS_READ
            ? "the cvar list lets a script read it but not change it"
            : "the cvar list does not offer it to scripts";
    return c->access;
}

int sh_policy_command_runs(const char *name, const char **why)
{
    const sh_api_command_policy *c = sh_policy_command(name);
    if (why) *why = NULL;
    if (c && c->run) return 1;
    return said(why, c && c->reason ? c->reason : "it is not one of the console commands mods may run");
}

int sh_policy_decl_allows(const char *type, unsigned want, const char **why)
{
    const sh_api_decl_policy *d = sh_policy_decl(type);
    if (why) *why = NULL;
    if (!d) {
        return said(why, "the decl list does not offer that type to scripts");
    }
    if ((want & SH_POLICY_DECL_READ) && !d->read)
        return said(why, d->reason ? d->reason : "the decl list does not let a script read decls of that type");
    if ((want & SH_POLICY_DECL_EDIT) && !d->edit)
        return said(why, d->reason ? d->reason : "the decl list lets a script read decls of that type but not change them");
    if ((want & SH_POLICY_DECL_CREATE) && !d->create)
        return said(why, d->reason ? d->reason : "the decl list does not let a script create decls of that type");
    return 1;
}
