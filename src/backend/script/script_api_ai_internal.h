/* script_api_ai_internal.h -- shared internals between script_ai_state.c
 * (pure AI tables, math, pain/wound/destructible registries and compositions),
 * script_api_ai.c (Lua bindings and per-demon state), and script_ai_hooks.c
 * (DOOM 2016 engine side and detours). Not for other modules: they use
 * script_api_ai.h. */
#ifndef SH_SCRIPT_API_AI_INTERNAL_H
#define SH_SCRIPT_API_AI_INTERNAL_H

#include <windows.h>
#include <stddef.h>
#include <stdint.h>
#include "script_api_ai.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AI_PI          3.14159265358979323846
#define FSM_STATES_MAX 256

/* Pure helpers provided by script_ai_state.c, shared with script_api_ai.c and script_ai_hooks.c. */
extern const char *const sh_ai_charge_fields[8];

int            sh_ai_av_only(DWORD code);
void          *sh_ai_vfn(void *self, size_t slot);
const char    *sh_ai_state_name_of(const uint8_t *state, uint32_t data_offset, uint32_t name_offset);
const uint8_t *sh_ai_named_fsm_state(const uint8_t *fsm, const char *name, const sh_ai_path_fields *fields);
int            sh_ai_state_is(const uint8_t *state, const char *name);
void          *sh_ai_record_entity(void *address, uint32_t id);
int            sh_ai_nav_line(const sh_script_ai_engine *e, void *ai, const float at[3], const float end[3]);
float          sh_ai_dd_len(const float v[3]);
void           sh_ai_dd_unit(float v[3]);

#ifndef SH_SCRIPT_PURE
/* Provided by script_ai_hooks.c, called on reset and actor teardown. */
void           sh_ai_wound_meshes_remove(uint32_t spawn_id);
#endif

#ifdef __cplusplus
}
#endif

#endif /* SH_SCRIPT_API_AI_INTERNAL_H */
