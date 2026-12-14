/* Mod state machine registrations share the runtime's per-state registry. */
#include "../../script_runtime.h"

static int fsm_register(lua_State *L);
#include "script_api_ai_fsm.gen.h"

static int fsm_register(lua_State *L)
{
    int kind = (int)lua_tointeger(L, lua_upvalueindex(1));
    if (sh_script_realm() == SH_API_REALM_CLIENT) {
        for (size_t i = 0; i < K_API_AI_FSM_COUNT; ++i)
            if (k_api_ai_fsm[i].upvalue == kind)
                return sh_script_refuse(L, "\"fsm.%s\" runs on the host; this peer is a client", k_api_ai_fsm[i].name);
        return sh_script_refuse(L, "Unknown state machine registration");
    }
    sh_script_fsm_register(L, kind);
    lua_pushboolean(L, 1);
    return 1;
}

int sh_script_fsm_register_rows(void)
{
    return sh_script_api_add_rows(k_api_ai_fsm, K_API_AI_FSM_COUNT);
}
