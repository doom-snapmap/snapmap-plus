/* The same pre-parse upgrade applies to idSnapMap (including module prefabs)
 * and the native idSnapEntityPrefab clipboard. No editor or filesystem. */
#include "modupgrade.h"
#include "mp_json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); failures++; } } while (0)

typedef struct stats { int objects, materials, rooms, renamed; } stats;

static int lookup(void *ctx, int kind, const char *path, char **replacement, char *err, size_t cap)
{
    stats *s = (stats *)ctx;
    if (kind == SH_UPGRADE_MODULE) {
        s->rooms++;
        if (!_stricmp(path, "maps/modules/mods/testpack/hall.decl")) {
            *replacement = _strdup("maps/modules/mods/testpack/court.decl");
            return SH_UPGRADE_RENAME;
        }
        if (!_stricmp(path, "maps/modules/mods/testpack/gone.decl")) {
            snprintf(err, cap, "Test Pack no longer includes the room gone.");
            return SH_UPGRADE_ERROR;
        }
    }
    if (!_stricmp(path, "mods/testpack/old")) {
        s->renamed++;
        *replacement = _strdup("mods/testpack/new");
        return SH_UPGRADE_RENAME;
    }
    if (!_stricmp(path, "mods/testpack/gone")) {
        if (kind == SH_UPGRADE_ENTITY) s->objects++;
        else if (kind == SH_UPGRADE_MATERIAL) s->materials++;
        else CHECK(0);
        return SH_UPGRADE_RETIRE;
    }
    if (!_stricmp(path, "mods/testpack/bad")) {
        *replacement = _strdup("mods/othermod/moved");
        return SH_UPGRADE_RENAME;
    }
    return SH_UPGRADE_KEEP;
}

static char *upgrade(const char *input, stats *s, int changed)
{
    char *out = NULL, err[128];
    size_t len;
    int ok = sh_modupgrade_json(input, strlen(input), lookup, s, &out, &len, err, sizeof err);
    if (!ok) printf("upgrade: %s\n", err);
    CHECK(ok && !err[0]);
    CHECK((out != NULL) == changed);
    CHECK(len == (out ? strlen(out) : 0));
    return out;
}

static void refused(const char *input, const char *message)
{
    stats s = {0};
    char *out = NULL, err[128];
    size_t len = 99;
    CHECK(!sh_modupgrade_json(input, strlen(input), lookup, &s, &out, &len, err, sizeof err));
    CHECK(!out && !len && err[0] && strstr(err, message));
    free(out);
}

#define ENT(id, inherit) "{\"uniqueId\":" #id ",\"entityDef\":{\"inherit\":\"" inherit "\"}}"
#define GONE(id) ENT(id, "mods/testpack/gone")
#define CSR(k, v) "{\"keyValues\":" k ",\"values\":" v ",\"~type\":\"idIndexMultimap\"}"

/* Out of order, two retirements, an absent mod and stale rows past the
 * highest occupied ID. The run from UID 0 includes two legal Hide wires.
 * UID 1's unsupported action should lose just its wires to UIDs 2 and 4. */
static const char scene[] =
    "{\"entities\":["
    ENT(3, "mods/testpack/old") ","
    ENT(0, "snapmaps/action/utils/hide") ","
    "{\"uniqueId\":2,\"displayName\":\"Keep me\",\"layerMask\":1,\"~type\":\"idSnapEntity\","
      "\"entityDef\":{\"inherit\":\"MoDs\\/TeStPaCk/GONE\",\"className\":\"idProp_Coop\","
      "\"~type\":\"idDeclEntityDef\",\"~version\":26,\"state\":{\"edit\":{"
      "\"spawnPosition\":{\"x\":-1.00400,\"z\":4.37e-08},\"spawnOrientation\":{\"mat\":{\"mat[0]\":{\"y\":1}}},"
      "\"clipModelInfo\":{\"size\":{\"z\":123},\"model\":\"mods/testpack/broken\"},"
      "\"renderModelInfo\":{\"color\":{\"r\":1.0},\"customMaterial\":\"mods/testpack/broken\"},"
      "\"beacon\":\"mods/testpack/retired\",\"displayName\":\"only on the wrapper\"}}}},"
    ENT(1, "snapmaps/action/audio/play") ","
    GONE(4) ","
    ENT(5, "mods/othermod/gone") ","
    ENT(6, "snapmaps/logic/relay") ","
    "{\"uniqueId\":7,\"entityDef\":{\"inherit\":\"snapmaps/volume/blocking\",\"state\":{\"edit\":{"
      "\"renderModelInfo\":{\"scale\":{\"x\":13},\"customMaterial\":\"mods/testpack/gone\"},"
      "\"flags\":{\"noFlood\":true}}}}}],"
    "\"references\":{\"entityEntRefs\":" CSR("[0,1,2,4,6,7,8,8,9,10]", "[7,-1,3,4,5,0,-1,6,1,0]") ","
      "\"entityVarRefs\":" CSR("[0,0,0,1,3,5,5,5,6,6]", "[16777217,33554432,16777215,16777215,5,123]") "},"
    "\"targets\":{\"connections\":[-1,2,3,4,-2,2,3,4,5,-3,0,1,3,-4,5,6,-5,6,-6,2,-7,0,-8,6,3],"
      "\"entityTargets\":" CSR("[0,3]", "[2,3,4]") ",\"entitySources\":" CSR("[]","[]") "},"
    "\"instanceEntities\":" CSR("[0,4,7,8]", "[1,2,0,4,7,3,5,6]") ","
    "\"instances\":[{\"moduleName\":\"maps/modules/mods/testpack/hall.decl\"}],"
    "\"snapmap-plus\":{\"format\":3,\"description\":\"mods/testpack/gone\",\"tags\":[]},\"~type\":\"idSnapMap\"}";

static void map_or_module(void)
{
    stats s = {0};
    char *out = upgrade(scene, &s, 1), *again;
    mpj *map, *entities, *def, *edit;
    if (!out) return;
    CHECK(s.objects == 2 && s.materials == 1 && s.renamed == 1 && s.rooms == 1);
    CHECK(strstr(out, "\"entityEntRefs\":" CSR("[0,1,2,2,4,4,5,5,6,7]", "[7,-1,5,0,6,1,0]")));
    CHECK(strstr(out, "\"entityVarRefs\":" CSR("[0,0,0,0,2,2,2,2,3,3]", "[33554432,16777215,123]")));
    CHECK(strstr(out, "\"connections\":[-1,2,3,4,-2,3,5,-4,5,6,-7,0,-8,6,3]"));
    CHECK(strstr(out, "\"entityTargets\":" CSR("[]", "[]")));
    CHECK(strstr(out, "\"instanceEntities\":" CSR("[0,4,7,8]", "[1,2,0,4,7,3,5,6]")));
    CHECK(strstr(out, "\"moduleName\":\"maps/modules/mods/testpack/court.decl\""));
    CHECK(strstr(out, "\"snapmap-plus\":{\"format\":3,\"description\":\"mods/testpack/gone\",\"tags\":[]}"));
    CHECK(strstr(out, "\"inherit\":\"mods/othermod/gone\""));
    CHECK(strstr(out, "\"inherit\":\"mods/testpack/new\""));
    CHECK(strstr(out, "\"scale\":{\"x\":13},\"customMaterial\":\"\""));
    CHECK(strstr(out, "\"flags\":{\"noFlood\":true}"));
    CHECK(strstr(out, "\"spawnPosition\":{\"x\":-1.00400,\"z\":4.37e-08}"));
    CHECK(strstr(out, "\"spawnOrientation\":{\"mat\":{\"mat[0]\":{\"y\":1}}}"));
    CHECK(strstr(out, "\"clipModelInfo\":{\"size\":{\"z\":123}}"));
    CHECK(strstr(out, "\"renderModelInfo\":{\"color\":{\"r\":1.0}}"));
    CHECK(!strstr(out, "retired") && !strstr(out, "broken") && !strstr(out, "idProp_Coop"));
    map = mpj_parse(out, strlen(out));
    entities = mpj_get(map, "entities");
    CHECK(entities && entities->n == 8);
    if (entities && entities->n == 8) {
        mpj *retired = entities->items[2];
        CHECK(mpj_int(mpj_get(retired, "uniqueId")) == 2 && mpj_int(mpj_get(retired, "layerMask")) == 1);
        CHECK(mpj_str_is(mpj_get(retired, "displayName"), "Keep me"));
        def = mpj_get(retired, "entityDef");
        CHECK(mpj_str_is(mpj_get(def, "inherit"), "snapmaps/unknown"));
        CHECK(mpj_str_is(mpj_get(def, "className"), "idEntity"));
        CHECK(mpj_int(mpj_get(def, "~version")) == 26);
        edit = mpj_get(mpj_get(def, "state"), "edit");
        CHECK(edit && edit->n == 4 && !mpj_get(edit, "displayName"));
    }
    mpj_free(map);
    again = upgrade(out, &s, 0);
    CHECK(!again && s.objects == 2 && s.materials == 1);
    free(again);
    free(out);
}

static void object_prefab(void)
{
    static const char input[] =
        "{\"~type\":\"idSnapEntityPrefab\",\"grabDistance\":85.5800,\"entities\":["
        GONE(0) "," ENT(1, "snapmaps/action/utils/show") "," ENT(2, "snapmaps/action/ai/heal") ","
        ENT(3, "snapmaps/action/echo/set_anim") "," ENT(4, "snapmaps/action/utils/remove") ","
        ENT(5, "snapmaps/action/utils/set_poi") "," ENT(6, "snapmaps/action/utils/remove_poi") ","
        ENT(7, "mods/othermod/action/utils/remove") "],"
        "\"targets\":{\"connections\":[-1,6,-2,0,-3,0,-4,0,-5,0,-6,0,-7,0,-8,0]},"
        "\"references\":{\"entityEntRefs\":" CSR("[0,1,1,1,1,1,1,1,2]", "[5,-1]") ","
        "\"entityVarRefs\":" CSR("[0,1,1,1,1,1,1,1,1]", "[5]") "}}";
    stats s = {0};
    char *out = upgrade(input, &s, 1);
    if (!out) return;
    CHECK(strstr(out, "\"~type\":\"idSnapEntityPrefab\",\"grabDistance\":85.5800"));
    CHECK(strstr(out, "\"connections\":[-2,0,-3,0,-4,0,-5,0,-6,0,-7,0]"));
    CHECK(strstr(out, "\"entityEntRefs\":" CSR("[0,0,0,0,0,0,0,0,1]", "[-1]")));
    CHECK(strstr(out, "\"entityVarRefs\":" CSR("[0,0,0,0,0,0,0,0,0]", "[]")));
    CHECK(s.objects == 1);
    free(out);
}

static void timeline(void)
{
    static const char input[] =
        "{\"entities\":[" GONE(1) "," ENT(3, "mods/testpack/old") ","
        "{\"uniqueId\":5,\"entityDef\":{\"inherit\":\"snapmaps/unknown\",\"className\":\"idTarget_Timeline\","
        "\"state\":{\"edit\":{\"targets\":{\"num\":2,\"item[0]\":\"0_room/mods/testpack/gone_1\","
        "\"item[1]\":\"0_room/mods/testpack/old_3\"},"
        "\"componentTimeLine\":{\"entityEvents\":{\"num\":4,"
          "\"item[0]\":{\"entity\":\"0_room/mods/testpack/gone_1\",\"events\":{\"num\":1,"
            "\"item[0]\":{\"eventCall\":{\"eventDef\":\"retiredAction\"}}}},"
          "\"item[1]\":{\"entity\":\"0_room/mods/testpack/old_3\",\"events\":{\"num\":1,"
            "\"item[0]\":{\"eventCall\":{\"eventDef\":\"activate\",\"args\":{\"\\nnum\":1,"
              "\"item[0]\":{\"entity\":\"0_room/mods/testpack/gone_1\"}}}}}},"
          "\"item[2]\":{\"entity\":\"0_room/mods/testpack/gone_11\"},"
          "\"item[3]\":{\"entity\":\"player1\"}}}}}}}]}";
    stats s = {0};
    char *out = upgrade(input, &s, 1);
    if (!out) return;
    CHECK(strstr(out, "\"targets\":{\"num\":1,\"item[0]\":\"0_room/mods/testpack/new_3\"}"));
    CHECK(strstr(out, "\"entityEvents\":{\"num\":3,\"item[0]\":{\"entity\":\"0_room/mods/testpack/new_3\""));
    CHECK(strstr(out, "\"item[1]\":{\"entity\":\"0_room/mods/testpack/gone_11\"}"));
    CHECK(strstr(out, "\"item[2]\":{\"entity\":\"player1\"}"));
    CHECK(strstr(out, "\"entity\":\"0_room/snapmaps/unknown_1\""));
    CHECK(!strstr(out, "retiredAction") && !strstr(out, "gone_1\"") && !strstr(out, "old_3"));
    free(out);
}

static void boundaries(void)
{
    stats s = {0};
    char *out;
    out = upgrade("{\"instances\":[{\"moduleName\":\"maps/modules/mods/testpack/hall.decl\"}],"
                  "\"entities\":[{\"uniqueId\":4,\"entityDef\":{\"inherit\":\"snapmaps/unknown\","
                    "\"state\":{\"edit\":{\"targets\":{\"num\":3,"
                    "\"item[0]\":\"0_hall/snapmaps/unknown_4\","
                    "\"item[1]\":\"0_hall/mods/testpack/old_7\","
                    "\"item[2]\":\"0_other/mods/testpack/old_7\"}}}}},"
                  ENT(7, "mods/testpack/old") "]}", &s, 1);
    CHECK(out && strstr(out, "\"0_court/snapmaps/unknown_4\""));
    CHECK(out && strstr(out, "\"0_court/mods/testpack/new_7\""));
    CHECK(out && strstr(out, "\"0_other/mods/testpack/new_7\""));
    free(out);
    out = upgrade("{\"entities\":[" ENT(1, "mods/othermod/gone") "," ENT(2, "snapmaps/unknown") "],"
                  "\"snapmap-plus\":{\"mod\":\"testpack\",\"inherit\":\"mods/testpack/gone\"}}", &s, 0);
    free(out);
    out = upgrade("{\"entities\":[{\"entityDef\":{\"state\":{\"edit\":{\"renderModelInfo\":{"
                  "\"customMaterial\":\"mods/testpack/old\"}}}}}]}", &s, 1);
    CHECK(out && strstr(out, "\"customMaterial\":\"mods/testpack/new\""));
    free(out);
    refused("{\"instances\":[{\"moduleName\":\"maps/modules/mods/testpack/gone.decl\"}]}", "Test Pack");
    refused("{\"entities\":[" ENT(0, "mods/testpack/bad") "]}", "could not update");
    refused("{\"entities\":[" GONE(2) "," ENT(2, "stock") "]}", "same ID");
    refused("{\"entities\":[{\"entityDef\":{\"inherit\":\"mods/testpack/gone\"}}],\"references\":{}}", "ID");
    refused("{\"entities\":[" GONE(0) "],\"targets\":{\"connections\":[0]}}", "connections");
    refused("{\"entities\":[" GONE(0) "],\"targets\":{\"connections\":[-1,0.5]}}", "connections");
    refused("{\"entities\":[" GONE(0) "],\"references\":{\"entityEntRefs\":" CSR("[0,2,1]","[1,1]") "}}", "connections");
    refused("{\"entities\":[" GONE(0) "],\"references\":{\"entityEntRefs\":" CSR("[0,2]","[1]") "}}", "connections");
    refused("{\"entities\":[" GONE(0) "],\"references\":{\"entityVarRefs\":" CSR("[0,0]","[1]") "}}", "connections");
    refused("{\"entities\":[" GONE(1) "],\"references\":{\"entityVarRefs\":" CSR("[0,0]","[]") "}}", "connections");
    refused("{\"entities\":[" GONE(1) "],\"references\":{\"entityVarRefs\":" CSR("[0,0,-1]","[]") "}}", "connections");
    refused("{\"entities\":[", "could not update");
}

int main(void)
{
    map_or_module();
    object_prefab();
    timeline();
    boundaries();
    printf("modupgrade_test: %s\n", failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
