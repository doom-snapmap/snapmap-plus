/* Shared by the common vector pusher and builds without the physics module. */
#ifndef SH_API_VEC3_H
#define SH_API_VEC3_H

#define PH_VEC_MT "snapmap.Vec3"

static int vec_binary(lua_State *L)
{
    float a[3], b[3], v[3];
    const char *op = lua_tostring(L, lua_upvalueindex(1));
    int i, swap = op[0] == '*' && lua_type(L, 1) == LUA_TNUMBER;
    sh_script_api_check_vec(L, swap ? 2 : 1, op, "a vector", a);
    if (*op == '*' || *op == '/') {
        double s = sh_script_api_check_number(L, swap ? 1 : 2, op, "a scalar");
        if (*op == '/' && !s) return sh_script_refuse(L, "Divide a vector by a nonzero number");
        for (i = 0; i < 3; i++) v[i] = (float)(*op == '*' ? a[i] * s : a[i] / s);
    } else if (*op == 'u') {
        for (i = 0; i < 3; i++) v[i] = -a[i];
    } else if (*op == 'l' || *op == 'n') {
        double len = sqrt((double)a[0]*a[0] + (double)a[1]*a[1] + (double)a[2]*a[2]);
        if (*op == 'l') { lua_pushnumber(L, len); return 1; }
        for (i = 0; i < 3; i++) v[i] = len ? (float)(a[i] / len) : 0;
    } else {
        if (*op == '=') {
            if (!lua_istable(L, 2) || !vec_part(L, 2, "x", 1, b) ||
                !vec_part(L, 2, "y", 2, b+1) || !vec_part(L, 2, "z", 3, b+2)) {
                lua_pushboolean(L, 0);
                return 1;
            }
            lua_pushboolean(L, a[0] == b[0] && a[1] == b[1] && a[2] == b[2]);
            return 1;
        }
        sh_script_api_check_vec(L, 2, op, "a vector", b);
        if (*op == 'd') {
            double sum = 0;
            for (i = 0; i < 3; i++) {
                double d = (double)a[i] - b[i];
                sum += op[1] == 'o' ? (double)a[i] * b[i] : d * d;
            }
            lua_pushnumber(L, op[1] == 'o' ? sum : sqrt(sum));
            return 1;
        }
        for (i = 0; i < 3; i++) {
            int j = (i+1)%3, k = (i+2)%3;
            v[i] = *op == 'c' ? a[j]*b[k] - a[k]*b[j] : *op == '+' ? a[i]+b[i] : a[i]-b[i];
        }
    }
    for (i = 0; i < 3; i++) if (!isfinite(v[i])) return sh_script_refuse(L, "Vector result is out of range");
    sh_script_api_push_vec(L, v);
    return 1;
}

static void vec_metatable(lua_State *L)
{
    static const struct { const char *key, *op; } methods[] = {
        {"__add","+"}, {"__sub","-"}, {"__mul","*"}, {"__div","/"}, {"__unm","unary -"}, {"__eq","=="},
        {"length","length"}, {"normalized","normalized"}, {"dot","dot"}, {"cross","cross"}, {"distance","distance"}
    };
    if (luaL_newmetatable(L, PH_VEC_MT)) {
        size_t i;
        lua_pushboolean(L, 0);
        lua_setfield(L, -2, "__metatable");
        lua_newtable(L);
        for (i = 0; i < sizeof methods / sizeof *methods; i++) {
            lua_pushstring(L, methods[i].op);
            lua_pushcclosure(L, vec_binary, 1);
            lua_setfield(L, methods[i].key[0] == '_' ? -3 : -2, methods[i].key);
        }
        lua_setfield(L, -2, "__index");
    }
    lua_setmetatable(L, -2);
}
#endif
