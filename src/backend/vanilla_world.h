/* Native lifetime repairs for entities and resources owned by one SnapMap world. */
#pragma once
#include "signatures.h"

void sh_vanilla_world_install(const sig_result *results, size_t count, const uint8_t *base);

void sh_vanilla_widgets_install(const sig_result *results, size_t count);
void sh_vanilla_files_install(const sig_result *results, size_t count);
void sh_vanilla_audio_install(const sig_result *results, size_t count);
void sh_vanilla_flares_install(const sig_result *results, size_t count);
void sh_vanilla_hotbox_install(const sig_result *results, size_t count);
void sh_vanilla_vt_install(const sig_result *results, size_t count);
void sh_vanilla_suit_install(const sig_result *results, size_t count);
void sh_vanilla_collision_install(const sig_result *results, size_t count);
void sh_vanilla_spawn_install(const sig_result *results, size_t count);
void sh_vanilla_ik_install(const sig_result *results, size_t count);
void sh_vanilla_surface_install(const sig_result *results, size_t count);
void sh_vanilla_collision_built(void *output, int status);

/* Read the target of a verified constructor call or vtable reference in the
 * two hash-identified images. Never continue from an unexpected instruction. */
#include <string.h>
static __inline const uint8_t *vf_call(const uint8_t *fn, size_t at)
{
    int32_t delta;
    if (!fn || fn[at] != 0xe8) return NULL;
    memcpy(&delta, fn + at + 1, sizeof(delta));
    return fn + at + 5 + delta;
}

static __inline const void *vf_vtable(const uint8_t *fn, size_t at, int r15)
{
    int32_t delta;
    if (!fn || fn[at] != (r15 ? 0x4c : 0x48) || fn[at + 1] != 0x8d ||
        fn[at + 2] != (r15 ? 0x3d : 0x05)) return NULL;
    memcpy(&delta, fn + at + 3, sizeof(delta));
    return fn + at + 7 + delta;
}
