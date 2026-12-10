#ifndef DF_CLOTH_H
#define DF_CLOTH_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct df_cloth_program df_cloth_program;
typedef struct df_cloth_state df_cloth_state;

/* The program owns its copy of the cooked data. Instances borrow the program. */
df_cloth_program *df_cloth_load(const void *data, size_t length);
void df_cloth_unload(df_cloth_program *program);
size_t df_cloth_joint_count(const df_cloth_program *program);
size_t df_cloth_particle_count(const df_cloth_program *program);
size_t df_cloth_stage_count(const df_cloth_program *program);
size_t df_cloth_network_count(const df_cloth_program *program);
enum { DF_CLOTH_INPUT = 1, DF_CLOTH_OUTPUT = 2 };
const unsigned char *df_cloth_joint_usage(const df_cloth_program *program);

/* All matrices are row-major 3x4 in a common simulation frame, with translations in metres. */
df_cloth_state *df_cloth_create(const df_cloth_program *program, const float rest_to_simulation[12]);
void df_cloth_destroy(df_cloth_state *state);

typedef struct {
    float velocity[3]; /* World wind in metres per second. */
    float drag_scale, lift_scale;
} df_cloth_air;

/* Optional forces, strengths and gravity are in cooked particle, stage and network order. */
/* A step consumes the animated/physical pose and overwrites the simulated bones in that same pose. */
int df_cloth_step(df_cloth_state *state, float seconds, float *joint_matrices,
                  const float *particle_forces_xyz, const float *stage_strengths, const float *network_gravity_xyz,
                  const df_cloth_air *air);
void df_cloth_copy_particles(const df_cloth_state *state, float *dest_xyz);

#ifdef __cplusplus
}
#endif
#endif
