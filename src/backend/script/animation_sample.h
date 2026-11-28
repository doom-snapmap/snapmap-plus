/* Copy the committed MD6 command stream without retaining engine storage. */
#ifndef SH_ANIMATION_SAMPLE_H
#define SH_ANIMATION_SAMPLE_H

#include <math.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

typedef struct sh_animation_command {
    size_t name;
    float weight, fraction, origin_fraction;
    unsigned short frames, rate, flags, weight_group, joint_mod_bytes;
    short frame, origin_frame;
    unsigned char op, blend, filter, origin;
} sh_animation_command;

typedef struct sh_animation_sample {
    int tick, delta, count, completed_tick;
    int current_uses_completed, history_uses_completed;
    sh_animation_command commands[];
} sh_animation_sample;

/* Build 13954591 passes 128 command slots to the MD6 graph compiler. */
enum { SH_MD6_COMMANDS = 128, SH_MD6_END = 1, SH_MD6_LEAF = 2, SH_MD6_BLEND = 3 };

static inline size_t sh_animation_copy(const uint8_t *commands, int count, int tick, int delta,
                                      sh_animation_sample *out, size_t capacity)
{
    if (!commands || tick < 0 || count < 2 || count > SH_MD6_COMMANDS) return 0;
    size_t size = offsetof(sh_animation_sample, commands) + (size_t)(count - 1) * sizeof(sh_animation_command);
    if (out && size > capacity) return 0;
    int depth = 0;
    for (int i = 0; i < count; i++) {
        const uint8_t *cmd = commands + i * 0x68;
        int op = *(const int *)cmd;
        if (i == count - 1) {
            if (op != SH_MD6_END || depth != 1) return 0;
            break;
        }
        sh_animation_command row = {0};
        row.op = (unsigned char)op;
        if (op == SH_MD6_LEAF) {
            depth++;
            const uint8_t *clip = *(const uint8_t *const *)(cmd + 8);
            const char *name = *(const char *const *)(cmd + 0x60);
            row.weight = *(const float *)(cmd + 0x48);
            row.flags = *(const uint16_t *)(cmd + 0x20);
            row.weight_group = *(const uint16_t *)(cmd + 0x22);
            row.joint_mod_bytes = *(const uint16_t *)(cmd + 0x28);
            if (clip) {
                row.frame = *(const int16_t *)(cmd + 0x2a);
                row.fraction = *(const float *)(cmd + 0x2c);
                row.origin_frame = *(const int16_t *)(cmd + 0x32);
                row.origin_fraction = *(const float *)(cmd + 0x34);
                row.frames = *(const uint16_t *)(clip + 0x10);
                row.rate = *(const uint16_t *)(clip + 0x12);
                if (!isfinite(row.fraction) || !isfinite(row.origin_fraction)) return 0;
            }
            if (clip && name && *name) {
                size_t len = strlen(name) + 1;
                if (len > SIZE_MAX - size || (out && len > capacity - size)) return 0;
                row.name = size;
                if (out) memcpy((uint8_t *)out + size, name, len);
                size += len;
            }
        } else if (op == SH_MD6_BLEND && depth >= 2) {
            depth--;
            row.blend = cmd[0x50];
            row.filter = cmd[0x51];
            row.origin = cmd[0x52];
            row.weight = *(const float *)(cmd + 0x54);
        } else return 0;
        if (!isfinite(row.weight)) return 0;
        if (out) out->commands[i] = row;
    }
    if (out) {
        out->tick = tick;
        out->delta = delta;
        out->count = count - 1;
        out->completed_tick = -1;
        out->current_uses_completed = 0;
        out->history_uses_completed = 0;
    }
    return size;
}

/* The renderer-specific uniform buffers precede these common idJointAnimator fields. */
typedef int (*sh_animation_live_asset)(void *context, const uint8_t *clip, const char *name);

static inline size_t sh_animation_from_animator(const uint8_t *fields, sh_animation_sample *out, size_t capacity,
                                                sh_animation_live_asset live, void *context)
{
    if (!fields) return 0;
    const uint8_t *commands = *(const uint8_t *const *)fields;
    const uint8_t *job = *(const uint8_t *const *)(fields + 0x18);
    if (!commands || !job || commands != *(const uint8_t *const *)(job + 0x18)) return 0;
    const uint8_t *outputs = *(const uint8_t *const *)(job + 0xb8);
    int pending = fields[0x1a5] & 1;
    if (!outputs || outputs != *(const uint8_t *const *)(fields + (pending ? 0x40 : 0x48)) ||
        (!pending && !outputs[0xb54])) return 0;
    const int count = *(const int *)(job + 0x7c);
    if (count < 2 || count > SH_MD6_COMMANDS) return 0;
    /* After retirement, names and clip data must still be held by the active model. */
    if (!pending) for (int i = 0; i < count; i++) {
        const uint8_t *cmd = commands + i * 0x68;
        if (*(const int *)cmd != SH_MD6_LEAF) continue;
        const uint8_t *clip = *(const uint8_t *const *)(cmd + 8);
        if (clip && (!live || !live(context, clip, *(const char *const *)(cmd + 0x60)))) return 0;
    }
    size_t bytes = sh_animation_copy(commands, count, *(const int *)(outputs + 0xb58),
                                     *(const int *)(outputs + 0xb5c), out, capacity);
    const uint8_t *presented = *(const uint8_t *const *)(fields + 0x48);
    if (bytes && out && presented && presented[0xb54]) {
        out->completed_tick = *(const int *)(presented + 0xb58);
        int next = *(const int *)(fields + 0x19c);
        if (out->completed_tick >= 0 && (unsigned)next < 10) {
            out->current_uses_completed = *(const int *)(fields + 0x198) == next;
            out->history_uses_completed = *(const int *)(fields + 0x194) == next;
        }
    }
    return bytes;
}

#endif
