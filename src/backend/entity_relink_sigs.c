/* entity_relink_sigs.c -- the signatures of the level purge and of editor activation, kept apart from the engine
 * side so the image test binds them without it. */
#include <stddef.h>
#include "signatures.h"
#include "entity_relink.h"

const sig_entry SH_ENTITY_RELINK_SIGNATURES[] = {
    /* void(unsigned levelMask): takes the resource lock and, for every resource list of decl_resource_head,
     * removes and destroys each resource whose level (+0x28) has a bit of the mask. Its two calls are in
     * UnloadGameResources: mask 1 always, mask 2 on a full unload. */
    { "ResourcePurgeLevels",
      "40 57 48 83 EC 40 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 50 48 89 74 24 58 8B F9",
      0x1572100u, 0x1573290u },
    /* void(idSnapEditorLocal *): idSnapEditorLocal::OnActivate. Makes the editor's render world again
     * (editor+0x198) when Play tore it down; its one caller is the set-active slot of the editor's table. */
    { "SnapEditorOnActivate",
      "48 8B C4 55 41 54 41 55 41 56 41 57 48 8D A8 08 FF FF FF 48 81 EC D0 01 00 00 48 C7 44 24 50 FE FF FF FF "
      "48 89 58 10 48 89 70 18 48 89 78 20 0F 29 70 C8 0F 29 78 B8",
      0x1185B40u, 0x1184CA0u },
    { NULL, NULL, 0, 0 }
};
