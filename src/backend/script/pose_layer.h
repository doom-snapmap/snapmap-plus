#ifndef SH_POSE_LAYER_H
#define SH_POSE_LAYER_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>

#define SH_POSE_METRES_PER_UNIT 0.01905f

/* The animation graph's jointMod_t stores both components in one model-space record. */
typedef struct sh_pose_driver {
    float matrix[12], scale[3];
    int16_t joint;
    uint16_t flags;
} sh_pose_driver;

typedef struct sh_pose_sample {
    uint32_t owner;
    int tick;
    size_t count;
    const float *matrix;
    float anchor[3];
} sh_pose_sample;

typedef struct sh_pose_layer {
    uint32_t owner, receiver;
    int tick;
    size_t count, capacity;
    sh_pose_driver *drivers;
} sh_pose_layer;

static int sh_pose_driver_from_simulation(const float pose[12], const float anchor[3],
                                          const float receiver[12], int joint, sh_pose_driver *out)
{
    sh_pose_driver driver = {0};
    float offset[3];
    if (joint < 0 || joint >= 256) return 0;
    for (int i = 0; i < 3; i++)
        offset[i] = anchor[i] - receiver[4*i+3] + pose[4*i+3] / SH_POSE_METRES_PER_UNIT;
    for (int i = 0; i < 3; i++) {
        const float *axis = receiver + 4*i;
        for (int k = 0; k < 3; k++)
            driver.matrix[4*i+k] = axis[0]*pose[k] + axis[1]*pose[4+k] + axis[2]*pose[8+k];
        driver.matrix[4*i+3] = axis[0]*offset[0] + axis[1]*offset[1] + axis[2]*offset[2];
    }
    for (int k = 0; k < 12; k++) if (!isfinite(driver.matrix[k])) return 0;
    driver.joint = (int16_t)joint;
    driver.flags = 0x2b; /* Model-space rotation and translation override, as on the native AF leaf. */
    *out = driver;
    return 1;
}

/* Build in exclusive storage. A job retains the completed layer until it finishes. */
static inline int sh_pose_layer_build(sh_pose_layer *layer, const sh_pose_sample *sample,
                                      uint32_t owner, uint32_t receiver, int tick,
                                      const uint16_t *source_by_joint, size_t joints,
                                      const float receiver_frame[12])
{
    size_t used = 0;
    layer->count = 0;
    if (!sample || !sample->matrix || !source_by_joint || !receiver_frame ||
        sample->owner != owner || sample->tick != tick || tick < 0 || !joints || joints > 256) return 0;
    /* The parent has a smaller destination index and must be applied before its children. */
    for (size_t i = 0; i < joints; i++) {
        uint16_t source = source_by_joint[i];
        if (source == UINT16_MAX) continue;
        if (!layer->drivers || used >= layer->capacity || source >= sample->count ||
            !sh_pose_driver_from_simulation(sample->matrix + (size_t)source*12,
                sample->anchor, receiver_frame, (int)i, &layer->drivers[used])) return 0;
        used++;
    }
    layer->owner = owner;
    layer->receiver = receiver;
    layer->tick = tick;
    layer->count = used;
    return 1;
}

static inline const sh_pose_driver *sh_pose_layer_read(const sh_pose_layer *layer, uint32_t owner,
                                                       uint32_t receiver, int tick, size_t *count)
{
    *count = 0;
    if (!layer || !layer->count || layer->owner != owner || layer->receiver != receiver || layer->tick != tick)
        return NULL;
    *count = layer->count;
    return layer->drivers;
}

#endif
