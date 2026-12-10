/* script_api_core_policy_test.c - the lookups over the ledger's policy tables (src/backend/script/script_policy.h):
 * exact keys by byte order over any table whose entries begin with their key, and the field walk: longest path
 * first, class defaults, an excluded class closing every path through it, and the pointer guard that lets only an
 * earlier context's key allow a write behind a pointer to an object the game does not name. The routed cases are
 * named: hydra_overrideHydraAPIKey refused, r_fullscreen and com_exitProcessOnError readable only, a cvar the table
 * does not name not found. */
// run-tests: ..\src\backend\script\script_policy.c
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "../src/backend/script/script_policy.h"
#include "../src/backend/script/script_api_table.gen.h"

static int g_failures, g_checks;
#define CHECK(c) do { g_checks++; if (!(c)) { g_failures++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

enum { NONE, READ, WRITE, WRITE_RESTORE };

/* The generated entries' shapes (script_api_table.gen.h): the key first. */
typedef struct field { const char *key; unsigned char access, realm, ranged; double min, max; const char *reason; } field;
typedef struct cvar { const char *name; unsigned char access, realm; const char *reason; } cvar;
typedef struct event { const char *name; unsigned char call, observe, cancel, realm; unsigned teardown; const char *reason; } event;

static const char k_online[] = "online services, endpoints and service keys";

static const event k_events[] = {      /* byte order: upper case sorts before lower */
    { "Remove", 0, 1, 0, 0, 0, NULL },
    { "activate", 3, 1, 1, 0, 2u, NULL },
    { "getHealth", 1, 1, 0, 0, 0, NULL },
    { "setColor", 3, 1, 1, 1, 2u, NULL },
};
static const cvar k_cvars[] = {
    { "com_exitProcessOnError", READ, 0, NULL },
    { "g_gravity", WRITE_RESTORE, 0, NULL },
    { "hydra_overrideHydraAPIKey", NONE, 0, k_online },
    { "r_fullscreen", READ, 0, NULL },
};
static const field k_fields[] = {
    { "idAI2", READ, 0, 0, 0, 0, NULL },
    { "idAI2.aiEditable.death.explosionDecl", WRITE, 0, 0, 0, 0, NULL },
    { "idAI2.health", WRITE, 0, 1, 1.0, 5000.0, NULL },
    { "idActor.team", WRITE, 0, 0, 0, 0, NULL },
    { "idEntity.renderEntity", READ, 0, 0, 0, 0, NULL },
    { "idEntity.renderEntity.shaderParms", WRITE, 0, 0, 0, 0, NULL },
    { "idPlayerMetrics", NONE, 0, 0, 0, 0, "metrics are the platform's" },
    { "idSecretThing", NONE, 0, 0, 0, 0, "closed" },
    { "idWound.depth", WRITE, 0, 0, 0, 0, NULL },
};
static const field k_decl_fields[] = {
    { "damage", WRITE_RESTORE, 0, 0, 0, 0, NULL },
    { "damage.damageParms.maxDamage", WRITE_RESTORE, 0, 1, 0.0, 100000.0, NULL },
    { "idDeclEntityDef", READ, 0, 0, 0, 0, NULL },
};

static const sh_policy_table T_EVENTS = { k_events, sizeof k_events[0], 4, 0 };
static const sh_policy_table T_CVARS = { k_cvars, sizeof k_cvars[0], 4, offsetof(cvar, access) };
static const sh_policy_table T_FIELDS = { k_fields, sizeof k_fields[0], 9, offsetof(field, access) };
static const sh_policy_table T_DECL = { k_decl_fields, sizeof k_decl_fields[0], 3, offsetof(field, access) };
static const sh_policy_table T_EMPTY = { k_fields, sizeof k_fields[0], 0, offsetof(field, access) };

static const char *const k_ai2[] = { "idAI2", "idActor", "idAnimatedEntity", "idEntity" };
static const char *const k_player[] = { "idPlayer", "idActor", "idAnimatedEntity", "idEntity" };
static const char *const k_damage[] = { "damage", "idDeclDamage", "idDecl" };
static const char *const k_entitydef[] = { "entityDef", "idDeclEntityDef", "idDecl" };
static const char *const k_metrics[] = { "idPlayerMetrics" };
static const char *const k_wound[] = { "idWound" };
static const char *const k_secret[] = { "idSecretThing" };

static const field *walk(const sh_policy_context *c, unsigned n, int *at)
{
    return (const field *)sh_policy_field_entry(c, n, at);
}

int main(void)
{
    const cvar *c;
    const field *f;
    int at;

    /* events: exact, case matters */
    CHECK(sh_policy_find(&T_EVENTS, "setColor") == &k_events[3]);
    CHECK(sh_policy_find(&T_EVENTS, "Remove") == &k_events[0]);
    CHECK(sh_policy_find(&T_EVENTS, "remove") == NULL);
    CHECK(sh_policy_find(&T_EVENTS, "getHealth") == &k_events[2]);
    CHECK(sh_policy_find(&T_EVENTS, "nosuchEvent") == NULL);
    CHECK(sh_policy_find(&T_EVENTS, NULL) == NULL);
    CHECK(sh_policy_find(NULL, "activate") == NULL);
    CHECK(sh_policy_find(&T_EMPTY, "idAI2") == NULL);

    /* cvars: the routed cases */
    c = (const cvar *)sh_policy_find(&T_CVARS, "hydra_overrideHydraAPIKey");
    CHECK(c && c->access == NONE && c->reason == k_online);
    CHECK(sh_policy_access(&T_CVARS, c) == NONE);
    c = (const cvar *)sh_policy_find(&T_CVARS, "r_fullscreen");
    CHECK(c && sh_policy_access(&T_CVARS, c) == READ);
    c = (const cvar *)sh_policy_find(&T_CVARS, "com_exitProcessOnError");
    CHECK(c && sh_policy_access(&T_CVARS, c) == READ);
    CHECK(sh_policy_find(&T_CVARS, "g_nosuchcvar") == NULL);   /* absent: the route refuses */
    CHECK(sh_policy_access(&T_EVENTS, &k_events[1]) == NONE);    /* a table without access_at */

    /* one context: the longest path wins, then the class default */
    {
        sh_policy_context one = { &T_FIELDS, k_ai2, 4, "health", 1 };
        f = walk(&one, 1, &at);
        CHECK(f == &k_fields[2] && at == 0 && f->ranged && f->min == 1.0 && f->max == 5000.0);
        one.path = "team";
        CHECK(walk(&one, 1, NULL) == &k_fields[3]);                     /* declared on a base */
        one.path = "renderEntity.shaderParms.x";
        CHECK(walk(&one, 1, NULL) == &k_fields[5]);                     /* longest prefix */
        one.path = "renderEntity.origin";
        CHECK(walk(&one, 1, NULL) == &k_fields[4]);
        one.path = "aiEditable.death.explosionDecl";
        CHECK(walk(&one, 1, NULL) == &k_fields[1]);
        one.path = "aiEditable.death";
        CHECK(walk(&one, 1, &at) == &k_fields[0] && at == 0);           /* the class default */
        one.path = "";
        CHECK(walk(&one, 1, NULL) == &k_fields[0]);
    }
    {
        sh_policy_context one = { &T_FIELDS, k_player, 4, "noSuchField", 1 };
        CHECK(walk(&one, 1, &at) == NULL && at == -1);                  /* the built-in default */
        one.path = "renderEntity.shaderParms";
        CHECK(walk(&one, 1, NULL) == &k_fields[5]);
    }

    /* into a decl: the entity's key naming the path through the pointer decides first; else the decl's own */
    {
        sh_policy_context two[2] = {
            { &T_FIELDS, k_ai2, 4, "aiEditable.death.explosionDecl.damageParms.maxDamage", 1 },
            { &T_DECL, k_damage, 3, "damageParms.maxDamage", 1 },
        };
        f = walk(two, 2, &at);
        CHECK(f == &k_fields[1] && at == 0);
        two[0].path = "aiEditable.painDecl.damageParms.maxDamage";
        f = walk(two, 2, &at);
        CHECK(f == &k_decl_fields[1] && at == 1 && f->access == WRITE_RESTORE);
        two[1].path = "damageParms.minDamage";
        f = walk(two, 2, &at);
        CHECK(f == &k_decl_fields[0] && at == 1);                       /* the decl type's default */
        two[1].names = k_entitydef;
        two[1].path = "spawnArgs";
        f = walk(two, 2, &at);
        CHECK(f == &k_decl_fields[2] && at == 1 && f->access == READ);  /* the decl's class default */
    }

    /* the pointer guard: behind an unnamed pointer only an earlier key decides, or a denial */
    {
        sh_policy_context two[2] = {
            { &T_FIELDS, k_ai2, 4, "woundState.depth", 1 },
            { &T_FIELDS, k_wound, 1, "depth", 0 },
        };
        CHECK(walk(two, 2, &at) == NULL && at == -1);   /* idWound.depth (write) does not apply: built-in, read only */
        two[1].named = 1;                           /* the same object were it named */
        CHECK(walk(two, 2, &at) == &k_fields[8] && at == 1);
        two[0].names = k_player;
        two[1].named = 0;
        CHECK(walk(two, 2, &at) == NULL && at == -1);   /* nothing earlier names it: built-in, never a write */
    }
    {
        sh_policy_context two[2] = {
            { &T_FIELDS, k_player, 4, "metrics.kills", 1 },
            { &T_FIELDS, k_metrics, 1, "kills", 0 },
        };
        f = walk(two, 2, &at);
        CHECK(f == &k_fields[6] && at == 1 && f->access == NONE);   /* an unnamed object's denial still applies */
    }

    /* an excluded class closes every path through it, even when a later context would allow */
    {
        sh_policy_context three[3] = {
            { &T_FIELDS, k_secret, 1, "decl.damageParms.maxDamage", 1 },
            { &T_DECL, k_damage, 3, "damageParms.maxDamage", 1 },
            { &T_FIELDS, k_wound, 1, "", 1 },
        };
        f = walk(three, 2, &at);
        CHECK(f == &k_fields[7] && at == 0 && f->access == NONE);
        CHECK(walk(three + 1, 1, &at) == &k_decl_fields[1] && at == 0);
    }

    /* limits */
    {
        char longpath[300];
        sh_policy_context one = { &T_FIELDS, k_ai2, 4, longpath, 1 };
        memset(longpath, 'a', sizeof longpath - 1);
        longpath[sizeof longpath - 1] = '\0';
        CHECK(walk(&one, 1, NULL) == &k_fields[0]);   /* no key fits: the class default */
        CHECK(walk(NULL, 0, &at) == NULL && at == -1);
    }

    /* the typed lookups the routes make: the generated tables, or a test's in their place */
    {
        static const sh_api_event_policy ev[] = {
            { "activate", SH_API_CALL_BOTH, 1, 0, 0, 0, NULL },
            { "postRunSequence", SH_API_CALL_NONE, 0, 0, 0, 0, "it ends the map's sequence for every player" },
            { NULL, 0, 0, 0, 0, 0, NULL } };
        static const sh_api_cvar_policy cv[] = {
            { "g_gravity", SH_API_ACCESS_WRITE_RESTORE, 0, NULL },
            { "hydra_overrideHydraAPIKey", SH_API_ACCESS_NONE, 0, "online services" },
            { NULL, 0, 0, NULL } };
        static const sh_api_command_policy cm[] = { { "noclip", 1, NULL }, { "quit", 0, "it ends the game" }, { NULL, 0, NULL } };
        static const sh_api_decl_policy dc[] = { { "damage", 1, 1, 1, NULL }, { "entityDef", 1, 0, 1, NULL }, { NULL, 0, 0, 0, NULL } };
        const sh_api_event_policy *e;
        CHECK(sh_policy_table_of(SH_POLICY_EVENT) && sh_policy_table_of(SH_POLICY_EVENT)->count == SH_API_EVENT_POLICY_COUNT);
        CHECK(sh_policy_table_of(SH_POLICY_KINDS) == NULL && sh_policy_table_of(-1) == NULL);
        CHECK(sh_policy_table_of(SH_POLICY_CVAR)->access_at == offsetof(sh_api_cvar_policy, access));
        CHECK(sh_policy_table_of(SH_POLICY_FIELD)->access_at == offsetof(sh_api_field_policy, access));
        sh_policy_override(SH_POLICY_EVENT, ev, 2);
        sh_policy_override(SH_POLICY_CVAR, cv, 2);
        sh_policy_override(SH_POLICY_COMMAND, cm, 2);
        sh_policy_override(SH_POLICY_DECL, dc, 2);
        e = sh_policy_event("postRunSequence");
        CHECK(e == &ev[1] && e->call == SH_API_CALL_NONE && !strcmp(e->reason, "it ends the map's sequence for every player"));
        CHECK(sh_policy_event("activate") == &ev[0]);
        CHECK(sh_policy_event("Activate") == NULL);                       /* the engine's spelling only */
        CHECK(sh_policy_cvar("hydra_overrideHydraAPIKey") == &cv[1]);
        CHECK(sh_policy_cvar("r_fullscreen") == NULL);                    /* absent: refused by the route */
        CHECK(sh_policy_command("quit") == &cm[1] && !cm[1].run);
        CHECK(sh_policy_decl("entityDef") == &dc[1] && !dc[1].edit && dc[1].create);
        CHECK(sh_policy_access(sh_policy_table_of(SH_POLICY_CVAR), sh_policy_cvar("g_gravity")) == SH_API_ACCESS_WRITE_RESTORE);
        sh_policy_override(SH_POLICY_EVENT, NULL, 0);                     /* back to the generated table */
        CHECK(sh_policy_table_of(SH_POLICY_EVENT)->first == (const void *)SH_API_EVENT_POLICY);
        CHECK(sh_policy_event("postRunSequence") == NULL || SH_API_EVENT_POLICY_COUNT > 0);
        sh_policy_override(SH_POLICY_CVAR, NULL, 0);
        sh_policy_override(SH_POLICY_COMMAND, NULL, 0);
        sh_policy_override(SH_POLICY_DECL, NULL, 0);
        sh_policy_override(SH_POLICY_KINDS, ev, 2);                       /* ignored */
    }

    CHECK(!strcmp(sh_policy_access_word(WRITE_RESTORE), "write_restore"));
    CHECK(!strcmp(sh_policy_access_word(READ), "read"));
    CHECK(!strcmp(sh_policy_access_word(NONE), "none"));
    CHECK(!strcmp(sh_policy_access_word(77), "none"));

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
