#ifndef SH_SCRIPT_ENTITY_EDITS_H
#define SH_SCRIPT_ENTITY_EDITS_H

#include <math.h>
#include "../../script_api_reflect.h"
#include "../../script_policy.h"

/* All value storage is Lua-owned, including on a validation error. Each
 * bitfield edit preserves the other bits from the definition. */
typedef struct spawn_value {
    uint32_t offset, size;
    uint64_t mask, value;
} spawn_value;

static int spawn_property(lua_State *L, const sh_rf_host *host, const char *cls, uint8_t *scratch,
                          uint32_t size, const char *key, spawn_value *v, char *why, size_t cap)
{
    const char *names[128];
    sh_policy_context ctx = { 0 };
    const sh_api_field_policy *policy;
    sh_rf_loc loc = { 0 };
    int ok = 0;
    ctx.table = sh_policy_table_of(SH_POLICY_FIELD);
    ctx.names = names;
    ctx.path = key;
    ctx.named = 1;
    for (const char *at = cls; at && *at && ctx.count < 128; at = host->class_super(host->ctx, at)) {
        names[ctx.count++] = at;
        if (!host->class_super) break;
    }
    policy = sh_policy_field_entry(&ctx, 1, NULL);
    if (!policy || policy->access < SH_API_ACCESS_WRITE) return 0;
    if (lua_type(L, -1) == LUA_TNUMBER && !isfinite(lua_tonumber(L, -1))) return 0;
    if (policy->ranged && (lua_type(L, -1) != LUA_TNUMBER || !isfinite(lua_tonumber(L, -1)) ||
        lua_tonumber(L, -1) < policy->min || lua_tonumber(L, -1) > policy->max)) {
        strcpy_s(why, cap, "outside the permitted range");
        return 0;
    }
    if (!sh_rf_resolve(host, scratch, cls, key, &loc, why, cap)) return 0;
    if (loc.kind >= SH_RF_BOOL && loc.kind <= SH_RF_ENUM && loc.size && loc.size <= 8 &&
        loc.size <= size && (uintptr_t)loc.addr - (uintptr_t)scratch <= size - loc.size &&
        (uint32_t)loc.bit_width + loc.bit_shift <= loc.size * 8 && sh_script_reflect_store(L, &loc, -1, why, cap)) {
        v->offset = (uint32_t)(loc.addr - scratch);
        v->size = loc.size;
        v->mask = loc.bit_width && loc.bit_width < 64 ?
            ((UINT64_C(1) << loc.bit_width) - 1) << loc.bit_shift : UINT64_MAX;
        v->value = 0;
        memcpy(&v->value, loc.addr, loc.size);
        ok = 1;
    }
    sh_rf_loc_free(&loc);
    return ok;
}

static spawn_value *spawn_properties(lua_State *L, int args, const char *cls, size_t *count)
{
    const sh_rf_host *host = sh_script_reflect_host();
    uint32_t size = 0;
    uint8_t *scratch;
    spawn_value *values;
    size_t n = 0;
    if (!host || !host->class_size || !cls || !sh_script_reflect_is_a(cls, "idEntity") ||
        !host->class_size(host->ctx, cls, &size) || !size)
        sh_script_refuse(L, "entity.spawn could not resolve the entity class for args");
    lua_pushnil(L);
    while (lua_next(L, args)) { ++n; lua_pop(L, 1); }
    scratch = lua_newuserdatauv(L, size, 0);
    memset(scratch, 0, size);
    values = lua_newuserdatauv(L, n * sizeof *values, 0);
    lua_pushnil(L);
    while (lua_next(L, args)) {
        char why[256] = "expected a writable inline scalar property";
        const char *key = sh_script_api_check_text(L, -2, "entity.spawn", "a property name", SH_SCRIPT_TEXT_ANY);
        if (!spawn_property(L, host, cls, scratch, size, key, &values[*count], why, sizeof why))
            sh_script_refuse(L, "entity.spawn cannot set %s on %s (%s)", key, cls, why);
        ++*count;
        lua_pop(L, 1);
    }
    return values;
}

static void spawn_apply(uint8_t *obj, const spawn_value *values, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        const spawn_value *v = &values[i];
        uint64_t bits = 0;
        memcpy(&bits, obj + v->offset, v->size);
        bits = (bits & ~v->mask) | (v->value & v->mask);
        memcpy(obj + v->offset, &bits, v->size);
    }
}

#endif
