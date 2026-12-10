/* script_api_bind.h -- entity binding, bone/tag parenting, generic render-parm
 * control, and automatic multipart render-parm mirroring for the DOOM 2016
 * Engine API (build 13954591, Vulkan and OpenGL).
 *
 * Lua entity methods:
 *   e:bind(master, [oriented])                   -> bool
 *   e:bind_to_joint(master, joint_or_name, [oriented]) -> bool
 *   e:bind_to_tag(master, tag_name, [oriented])  -> bool
 *   e:unbind()                                   -> bool
 *   e:parent()                                   -> entity | nil
 *   e:children()                                 -> entity[]
 *   e:set_opacity(alpha)                         -> bool
 *   e:set_render_parm(name, r, g, b, a | {r,g,b,a}) -> bool
 *   e:mirror_parent_looks(enable)                -> bool
 */
#ifndef SH_SCRIPT_API_BIND_H
#define SH_SCRIPT_API_BIND_H

#include <stddef.h>
#include <stdint.h>
#include "../../../signatures.h"
#include "../../script_handles.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sh_script_bind_engine {
    int   (*bind)(void *child, void *master, int oriented);
    int   (*bind_to_joint)(void *child, void *master, int joint, int oriented);
    int   (*bind_to_tag)(void *child, void *master, const char *tag_name, int oriented);
    int   (*unbind)(void *child);
    void *(*parent)(void *child);
    int   (*children)(void *parent, void **out, int cap);
    int   (*set_opacity)(void *ent, float alpha);
    int   (*set_render_parm)(void *ent, const char *parm_name, const float v[4]);
    void *(*render_model)(void *ent);
    int   (*ensure_mirror_hooks)(void);
} sh_script_bind_engine;

void sh_script_bind_set_engine(const sh_script_bind_engine *engine);
void sh_script_bind_register(void);
void sh_script_bind_reset(void);

/* Pure mirror registry queries (testable under SH_SCRIPT_PURE). */
int  sh_script_bind_mirror_set(uint32_t child_id, uint32_t parent_id, void *parent_model, int enable);
int  sh_script_bind_mirror_count(void);
int  sh_script_bind_mirror_children_of_model(void *parent_model, uint32_t *out_ids, int cap);
int  sh_script_bind_mirror_children_of_parent(uint32_t parent_id, uint32_t *out_ids, int cap);

#ifndef SH_SCRIPT_PURE
int  sh_script_bind_install(const uint8_t *module_base);
int  sh_script_bind_set_model_parm(void *model, const char *parm_name, const float v[4]);
#endif

enum sh_bind_sig {
    SH_BIND_SIG_BIND,
    SH_BIND_SIG_BIND_JOINT,
    SH_BIND_SIG_BIND_TAG,
    SH_BIND_SIG_UNBIND,
    SH_BIND_SIG_SET_OPACITY,
    SH_BIND_SIG_MODEL_SET_VEC4,
    SH_BIND_SIG_MODEL_MARK_DIRTY,
    SH_BIND_SIG_COUNT
};
extern const sig_entry SH_BIND_SIGNATURES[];

/* Verified build 13954591 detour windows (both renderers). */
#define SH_BIND_SET_OPACITY_STOLEN    17
#define SH_BIND_MODEL_VEC4_STOLEN     14
#define SH_BIND_MODEL_VEC4_RIP_LOAD   4

/* Verified build 13954591 idEntity binding offsets (both renderers). */
#define SH_BIND_ENT_MASTER_OFF        0x610u
#define SH_BIND_ENT_TEAM_CHAIN_OFF    0x650u
#define SH_BIND_ENT_GET_MODEL_VOFF    0xE0u

#ifdef __cplusplus
}
#endif

#endif /* SH_SCRIPT_API_BIND_H */
