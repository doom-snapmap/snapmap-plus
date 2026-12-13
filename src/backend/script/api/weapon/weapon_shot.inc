/* idFireParms, build 13954591. Stage a handler's edits until all its
 * values have passed validation. Preserve the other two axes on a no-op. */
typedef struct weapon_shot {
    void *attacker;
    const char *weapon, *projectile;
    float start[3], axis[9], range, scale, spread;
    int count, mode, seed, cancel;
} weapon_shot;

static int shot_push(lua_State *L, void *raw)
{
    weapon_shot *s = raw;
    sh_script_api_push_engine_entity(L, s->attacker);
    lua_pushstring(L, s->weapon);
    lua_pushstring(L, s->projectile ? s->projectile : "");
    lua_newtable(L);
    sh_script_api_push_vec(L, s->start); lua_setfield(L, -2, "start");
    sh_script_api_push_vec(L, s->axis); lua_setfield(L, -2, "direction");
    lua_pushnumber(L, s->range); lua_setfield(L, -2, "range");
    lua_pushnumber(L, s->scale); lua_setfield(L, -2, "scale");
    lua_pushnumber(L, s->spread); lua_setfield(L, -2, "spread");
    lua_pushinteger(L, s->mode); lua_setfield(L, -2, "mode");
    lua_pushinteger(L, s->seed); lua_setfield(L, -2, "seed");
    if (s->count >= 0) { lua_pushinteger(L, s->count); lua_setfield(L, -2, "count"); }
    return 4;
}

static void shot_axis(lua_State *L, float *a)
{
    double xy = hypot((double)a[0], a[1]);
    double len = hypot(xy, a[2]);
    if (!_finite(len) || len < 1e-8) sh_script_refuse(L, "before_hitscan needs a nonzero direction");
    a[3] = xy > 0 ? (float)(-a[1] / xy) : 0;
    a[4] = xy > 0 ? (float)(a[0] / xy) : 1;
    a[5] = 0;
    for (int i = 0; i < 3; ++i) a[i] = (float)(a[i] / len);
    a[6] = -a[2] * a[4];
    a[7] = a[2] * a[3];
    a[8] = a[0] * a[4] - a[1] * a[3];
}

static int shot_consume(lua_State *L, int first, int n, void *raw)
{
    weapon_shot *s = raw;
    if (n < 1) return 0;
    if (lua_isboolean(L, first) && !lua_toboolean(L, first)) return s->cancel = 1;
    if (!lua_istable(L, first)) return 0;
    weapon_shot next = *s;
    const char *keys[] = { "range", "scale", "spread" };
    float *values[] = { &next.range, &next.scale, &next.spread };
    for (int i = 0; i < 3; ++i) {
        lua_getfield(L, first, keys[i]);
        if (!lua_isnil(L, -1)) {
            double v = sh_script_api_check_number(L, -1, "before_hitscan", keys[i]);
            if (v < 0 || v > FLT_MAX) sh_script_refuse(L, "before_hitscan needs a nonnegative %s", keys[i]);
            *values[i] = (float)v;
        }
        lua_pop(L, 1);
    }
    lua_getfield(L, first, "start");
    if (!lua_isnil(L, -1)) sh_script_api_check_vec(L, -1, "before_hitscan", "start", next.start);
    lua_pop(L, 1);
    lua_getfield(L, first, "direction");
    if (!lua_isnil(L, -1)) {
        sh_script_api_check_vec(L, -1, "before_hitscan", "direction", next.axis);
        shot_axis(L, next.axis);
    }
    lua_pop(L, 1);
    *s = next;
    return 0;
}

int sh_weapon_shot(void *attacker, const char *weapon, const char *projectile, void *fp, int count)
{
    int hook = count < 0 ? SH_SCRIPT_HOOK_BEFORE_HITSCAN : SH_SCRIPT_HOOK_HITSCAN_SHOT;
    uint8_t *p = fp;
    if (!p || !sh_script_hook_active(hook) || !sh_script_on_owner_thread()) return 1;
    weapon_shot s = {attacker, weapon, projectile};
    memcpy(s.start, p + 0xd8, sizeof s.start);
    memcpy(s.axis, p + 0x114, sizeof s.axis);
    s.range = *(float *)(p + 0x20c);
    s.scale = *(float *)(p + 0x1e4);
    s.spread = *(float *)(p + 0x204);
    s.mode = *(int *)(p + 0x238);
    s.seed = *(int *)(p + 0x240);
    s.count = count;
    sh_script_hook_dispatch_on(hook, attacker, shot_push, count < 0 ? shot_consume : NULL, &s);
    if (s.cancel) return 0;
    if (count < 0) {
        memcpy(p + 0xd8, s.start, sizeof s.start);
        memcpy(p + 0x114, s.axis, sizeof s.axis);
        *(float *)(p + 0x20c) = s.range;
        *(float *)(p + 0x1e4) = s.scale;
        *(float *)(p + 0x204) = s.spread;
    }
    return 1;
}
