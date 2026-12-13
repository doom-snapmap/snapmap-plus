/* Script access to an entity's sync partners, wounds and articulated figure. */
#ifndef SH_SCRIPT_API_BODY_H
#define SH_SCRIPT_API_BODY_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The figure's constraint removal: (physics, the constraint's own name
 * field). 1 when it ran. Set by the engine half, or a test. */
typedef int (*sh_body_delete_fn)(void *physics, void *name_field);
void sh_script_api_body_set_delete(sh_body_delete_fn fn);

/* Read or set gravity on the articulated figure's dedicated physics object. */
typedef int (*sh_body_gravity_fn)(void *physics, float vector[3], int write);
void sh_script_api_body_set_gravity(sh_body_gravity_fn fn);
void sh_script_body_af_started(void *figure);

/* Register the body methods. */
void sh_script_api_body_register(void);
/* The handle sweeper has one slot per domain. */
void sh_script_body_set_model_cleanup(void (*fn)(uint32_t));

/* 1 when the entity has a gore component the game's types describe. */
int sh_script_body_has_gore(void *ent);

#ifndef SH_SCRIPT_PURE
/* Resolve the engine call, register, and let wound_hides take a gore entity. */
int sh_script_api_body_install(const uint8_t *module_base);
#endif

#ifdef __cplusplus
}
#endif
#endif
