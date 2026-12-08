/* The class/inherit pairs a prefab's entities declare (prefab_pairs.h): the first pair the caller's rule
 * refuses is found, with its entity's index, and every shape the engine's own reader judges is passed over. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../src/backend/prefab_pairs.h"

static int g_asked;
static char g_seen[512];

/* A demon's definition takes idAI2; anything else takes any class. */
static int rule(void *ctx, const char *cls, const char *inherit)
{
    (void)ctx;
    g_asked++;
    strcat_s(g_seen, sizeof g_seen, cls);
    strcat_s(g_seen, sizeof g_seen, "<");
    strcat_s(g_seen, sizeof g_seen, inherit);
    strcat_s(g_seen, sizeof g_seen, ";");
    return strncmp(inherit, "ai/demon/", 9) != 0 || !strcmp(cls, "idAI2");
}

static int first_bad(const char *json, char *cls, char *inh)
{
    g_asked = 0;
    g_seen[0] = '\0';
    return sh_prefab_first_bad_pair(json, strlen(json), rule, NULL, cls, 64, inh, 64);
}

#define E(cls, name) "{\"displayName\":\"x\",\"entityDef\":{\"className\":\"" cls "\",\"inherit\":\"" name "\"," \
                     "\"state\":{\"edit\":{\"className\":\"idHologram\",\"inherit\":\"ai/demon/imp\"}}},\"uniqueId\":0}"

int main(void)
{
    char cls[64], inh[64];

    /* Every pair is asked once, in order, and a prefab of valid pairs passes. Names inside an entity's state
     * are values, not its pair. */
    assert(first_bad("{\"cameraYaw\":0.0,\"entities\":[" E("idAI2", "ai/demon/imp") "," E("idEntity", "snapmaps/unknown")
                     "],\"~type\":\"idSnapEntityPrefab\"}", cls, inh) == -1);
    assert(g_asked == 2 && !strcmp(g_seen, "idAI2<ai/demon/imp;idEntity<snapmaps/unknown;"));
    assert(!cls[0] && !inh[0]);

    /* The first refused pair stops the walk and is reported with its entity's index. */
    assert(first_bad("{\"entities\":[" E("idAI2", "ai/demon/imp") "," E("idHologram", "ai/demon/baron") ","
                     E("idProp2", "ai/demon/imp") "]}", cls, inh) == 1);
    assert(g_asked == 2 && !strcmp(cls, "idHologram") && !strcmp(inh, "ai/demon/baron"));

    /* A byte-order mark, and the entity list after other members. */
    assert(first_bad("\xef\xbb\xbf{\"targets\":{\"entities\":[1,2]},\"entities\":[" E("idEntity", "ai/demon/imp") "]}",
                     cls, inh) == 0);

    /* An entity that does not name both, or names one that is not a string, is not this check's to refuse. */
    assert(first_bad("{\"entities\":[{\"entityDef\":{\"className\":\"idProp2\"}},"
                     "{\"entityDef\":{\"inherit\":\"ai/demon/imp\"}},"
                     "{\"entityDef\":{\"className\":7,\"inherit\":\"ai/demon/imp\"}},"
                     "{\"entityDef\":{\"className\":\"\",\"inherit\":\"ai/demon/imp\"}},"
                     "{\"displayName\":\"no def\"},7,null]}", cls, inh) == -1);
    assert(g_asked == 0);

    /* Text with no entity list, an empty one, and no text. */
    assert(first_bad("{\"entities\":[]}", cls, inh) == -1 && g_asked == 0);
    assert(first_bad("{\"entities\":{\"className\":\"idProp2\",\"inherit\":\"ai/demon/imp\"}}", cls, inh) == -1);
    assert(first_bad("{\"other\":[" E("idProp2", "ai/demon/imp") "]}", cls, inh) == -1 && g_asked == 0);
    assert(first_bad("[" E("idProp2", "ai/demon/imp") "]", cls, inh) == -1);
    assert(first_bad("not json", cls, inh) == -1);
    assert(sh_prefab_first_bad_pair(NULL, 0, rule, NULL, cls, 64, inh, 64) == -1);
    assert(sh_prefab_first_bad_pair("{}", 2, NULL, NULL, cls, 64, inh, 64) == -1);

    /* A name longer than its buffer is passed over, never cut to a different name. */
    g_asked = 0;
    assert(sh_prefab_first_bad_pair("{\"entities\":[" E("idProp2", "ai/demon/imp") "]}",
                                    strlen("{\"entities\":[" E("idProp2", "ai/demon/imp") "]}"), rule, NULL,
                                    cls, 64, inh, 8) == -1 && g_asked == 0);

    /* One entity's own pair: the names in its entityDef, never a name deeper in its state or its label. */
    {
        const char *both = "{\"displayName\":\"my inherit: \\\"x\\\" class\",\"entityDef\":{\"className\":\"idAI2\","
                           "\"inherit\":\"ai/demon/imp\",\"state\":{\"edit\":{\"inherit\":\"other\",\"className\":\"idProp2\"}}}}";
        const char *only_inherit = "{\"entityDef\":{\"inherit\":\"snapmaps/unknown\",\"state\":{\"className\":\"idProp2\"}}}";
        const char *only_class = "\xef\xbb\xbf{\"entityDef\":{\"className\":\"idProp2\",\"inherit\":\"\"}}";
        const char *neither = "{\"displayName\":\"x\",\"state\":{\"className\":\"idProp2\",\"inherit\":\"a\"}}";
        assert(sh_entity_json_pair(both, strlen(both), cls, 64, inh, 64) ==
               (SH_ENTITY_JSON_CLASS | SH_ENTITY_JSON_INHERIT));
        assert(!strcmp(cls, "idAI2") && !strcmp(inh, "ai/demon/imp"));
        assert(sh_entity_json_pair(only_inherit, strlen(only_inherit), cls, 64, inh, 64) == SH_ENTITY_JSON_INHERIT);
        assert(!cls[0] && !strcmp(inh, "snapmaps/unknown"));
        assert(sh_entity_json_pair(only_class, strlen(only_class), cls, 64, inh, 64) == SH_ENTITY_JSON_CLASS);
        assert(!strcmp(cls, "idProp2") && !inh[0]);
        assert(sh_entity_json_pair(neither, strlen(neither), cls, 64, inh, 64) == 0 && !cls[0] && !inh[0]);
        assert(sh_entity_json_pair(both, strlen(both), cls, 4, inh, 64) == SH_ENTITY_JSON_INHERIT && !cls[0]);
        assert(sh_entity_json_pair("not json", 8, cls, 64, inh, 64) == 0);
        assert(sh_entity_json_pair(NULL, 0, cls, 64, inh, 64) == 0);
    }

    printf("prefab_pairs_test: OK\n");
    return 0;
}
