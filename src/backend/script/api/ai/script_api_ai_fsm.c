/* Mod state machine registrations share the runtime's per-state registry. */
#include "../../script_runtime.h"

static int fsm_register(lua_State *L)
{
    sh_script_fsm_register(L, (int)lua_tointeger(L, lua_upvalueindex(1)));
    lua_pushboolean(L, sh_script_realm() != SH_API_REALM_CLIENT);
    return 1;
}

#include "script_api_ai_fsm.gen.h"

int sh_script_fsm_register_rows(void)
{
    return sh_script_api_add_rows(k_api_ai_fsm, K_API_AI_FSM_COUNT);
}
