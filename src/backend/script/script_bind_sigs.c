/* script_bind_sigs.c -- private build 13954591 dual-renderer signatures for
 * entity binding, opacity, and render-model parameter mirroring. Kept apart so
 * tests/script_bind_sigs_test.c verifies every pattern on both executables
 * without linking the full backend. */
#include <stddef.h>
#include "script_api_bind.h"

/* Build 13954591 verified portable signatures (VK / GL):
 *   BindEntity         0x140818D60 / 0x140817EB0  idEntity::Bind(child, master, flags)
 *   BindToJointShort   0x140819590 / 0x1408186E0  idEntity::BindToJoint(child, master, short joint, flags)
 *   BindToTag          0x140819760 / 0x1408188B0  idEntity::BindToTag(child, master, tagData_t*, flags)
 *   UnbindEntity       0x14082DB50 / 0x14082CD10  idEntity::Unbind(child)
 *   EntitySetOpacity   0x14082A6E0 / 0x1408298A0  idEntity::SetOpacity(ent, float); detoured, 17-byte window
 *   ModelSetParmVec4   0x1415DAEB0 / 0x1415DBF60  idRenderModel::SetParmVec4(model, parm, vec4*); detoured,
 *                                                 14-byte window with RIP security-cookie load at +4
 *   ModelMarkDirty     0x1415D8020 / 0x1415D92A0  idRenderModel::MarkDirty(model) */
const sig_entry SH_BIND_SIGNATURES[] = {
    { "BindEntity",
      "40 53 55 56 48 83 EC 70 48 8B 05 ?? ?? ?? ??",
      0x818D60u, 0x817EB0u },
    { "BindToJointShort",
      "66 44 89 44 24 18 53 55 56",
      0x819590u, 0x8186E0u },
    { "BindToTag",
      "48 89 5C 24 18 55 56 57 48 83 EC 70 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 68",
      0x819760u, 0x8188B0u },
    { "UnbindEntity",
      "41 55 41 57 48 83 EC 48 4C 8D B9 08 06 00 00",
      0x82DB50u, 0x82CD10u },
    { "EntitySetOpacity",
      "40 53 48 83 EC 30 48 8B 01 48 8B D9 0F 29 74 24 20 0F 28 F1 FF 90 E0 00 00 00 "
      "48 83 38 00 74 17 48 8B 03 48 8B CB FF 90 E0 00 00 00 0F 28 CE",
      0x82A6E0u, 0x8298A0u },
    { "ModelSetParmVec4",
      "48 83 EC 48 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 30 41 0F 10 00 48 81 C1 B0 01 00 00",
      0x15DAEB0u, 0x15DBF60u },
    { "ModelMarkDirty",
      "40 53 48 83 EC 20 48 8B 91 C0 00 00 00 48 8B D9 C6 41 30 00",
      0x15D8020u, 0x15D92A0u },
    { NULL, NULL, 0, 0 }
};
