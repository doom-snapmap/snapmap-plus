// run-tests: ..\src\backend\script\api\render\script_api_render_combat.c ..\src\backend\script\api\ai\script_api_ai_summon.c
// run-tests: ..\src\backend\script\script_api_reflect.c ..\src\backend\script\script_reflect.c
/* Exercise real policy lookup, staging and commit independently of a game. */
#include <stdio.h>
#include <string.h>
#include "../src/backend/script/script_api_common.h"
#include "../src/backend/script/script_internal.h"
#include "../src/backend/script/api/entity/script_api_entity_edits.h"

static int size_of_class(void *ctx, const char *cls, uint32_t *out)
{
    *out = 64;
    return !strcmp(cls, "idEntity") || !strcmp(cls, "idProp");
}

static const char *parent_of(void *ctx, const char *cls)
{
    return !strcmp(cls, "idProp") ? "idEntity" : NULL;
}

static int field(void *ctx, const char *cls, uint32_t index, sh_rf_field *out)
{
    static const sh_rf_field fields[] = {
        { "int", "", "usableState", 16, 4 },
        { "float", "", "weight", 20, 4 },
        { "bool", "", "toggle", 24, 1 },
        { "idEntity", "*", "ref", 32, 8 }
    };
    if (strcmp(cls, "idEntity") || index >= sizeof fields / sizeof *fields) return 0;
    *out = fields[index];
    return 1;
}

static int store(void *ctx, void *dst, const void *src, size_t size)
{
    memcpy(dst, src, size);
    return 1;
}

int main(void)
{
    static const sh_rf_host host = { NULL, size_of_class, parent_of, field };
    static const sh_api_field_policy policies[] = {
        { "idEntity.ref", SH_API_ACCESS_WRITE },
        { "idEntity.toggle", SH_API_ACCESS_WRITE },
        { "idEntity.usableState", SH_API_ACCESS_WRITE_RESTORE },
        { "idEntity.weight", SH_API_ACCESS_WRITE, SH_API_REALM_SERVER, 1, 0, 5 }
    };
    sh_script_reflect_ops ops = { 0 };
    lua_State *L = luaL_newstate();
    uint8_t data[64], staged[64] = {0};
    char message[128] = {0};
    spawn_value *edits, bits = { 25, 1, 0x0c, 0x04 };
    size_t count = 0;
    int value;
    float weight;
    ops.write = store;
    sh_script_api_reflect_set(&host, &ops);
    sh_policy_override(SH_POLICY_FIELD, policies, sizeof policies / sizeof *policies);
    memset(data, 0xff, sizeof data);
    lua_newtable(L);
    lua_pushinteger(L, 3); lua_setfield(L, 1, "usableState");
    lua_pushnumber(L, 2.5); lua_setfield(L, 1, "weight");
    lua_pushboolean(L, 0); lua_setfield(L, 1, "toggle");
    edits = spawn_properties(L, 1, "idProp", &count);
    if (count != 3 || data[16] != 0xff) return 1;
    spawn_apply(data, edits, count);
    spawn_apply(data, &bits, 1);
    memcpy(&value, data + 16, sizeof value);
    memcpy(&weight, data + 20, sizeof weight);
    if (value != 3 || weight != 2.5f || data[24] || data[25] != 0xf7 || data[26] != 0xff) return 1;
    lua_pushinteger(L, 6);
    if (spawn_property(L, &host, "idEntity", staged, sizeof staged, "weight", &bits, message, sizeof message)) return 1;
    if (spawn_property(L, &host, "idEntity", staged, sizeof staged, "ref", &bits, message, sizeof message)) return 1;
    if (spawn_property(L, &host, "idEntity", staged, sizeof staged, "unknown", &bits, message, sizeof message)) return 1;
    if (spawn_property(L, &host, "idEntity", staged, sizeof staged, "toggle", &bits, message, sizeof message)) return 1;
    lua_close(L);
    puts("entity edit properties passed");
    return 0;
}
