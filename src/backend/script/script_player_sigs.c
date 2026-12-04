/* script_player_sigs.c -- build 13954591 dual-renderer signatures for player
 * input interception, player physics evaluation, impulses, gravity, and
 * native 3P player clip playback + root-motion deltas. */
#include <stddef.h>
#include "script_api_player.h"

/* Build 13954591 verified portable signatures (VK / GL):
 *   PlayerFilterUserCmd      0x140E2C880 / 0x140E2BD70  idPlayer::FilterUserCmd(player, usercmd_t*); detoured, 15 bytes
 *   PhysicsPlayerEval        0x1416AE310 / 0x1416AF150  idPhysics_Player::Evaluate(phys, dtMs, endMs); detoured,
 *                                                       18 bytes with RIP security-cookie load at +11
 *   PhysicsSetLinVel         0x1416B2FD0 / 0x1416B3E10  idPhysics_Player::SetLinearVelocity(phys, vec3*, id)
 *   PhysicsSetGravity        0x1416B2970 / 0x1416B37B0  idPhysics_Player::SetGravity(phys, vec3*)
 *   PhysicsApplyImpulse      0x1416AAD00 / 0x1416ABB40  idPhysics_Player::ApplyImpulse(phys, id, point*, impulse*)
 *   PlayThirdPersonAnim      0x140D90570 / 0x140D8FC70  idPlayerMechanicManager::PlayThirdPersonAnim
 *   HandleThirdPersonAnim    0x140D8FED0 / 0x140D8F5D0  idPlayerMechanicManager::HandleThirdPersonAnim; detoured, 14 bytes
 *   Apply3PAnimDeltas        0x140D8F010 / 0x140D8E710  idPlayerMechanicManager::ApplyThirdPersonAnimDeltas; detoured,
 *                                                       16 bytes with RIP security-cookie load at +9
 *   Set3PAnimDeltaFlags      0x140D8F320 / 0x140D8EA20  idPlayerMechanicManager::SetThirdPersonAnimDeltaFlags
 *   AlignedEntityAlign       0x140756AB0 / 0x140756340  idAlignedEntity::Align(body, origin*, axis*, useAlignNode)
 *   AlignedEntityStopAnim    0x14075F9D0 / 0x14075F260  idAlignedEntity::StopAnim(body)
 *   Md6LookupAnimAlias       0x1416D7180 / 0x1416D7C90  idMD6Def alias-by-name lookup(md6Def, outAlias*, name)
 *   PlayerUpdateWeaponKick   0x140E47DE0 / 0x140E472C0  idPlayer::UpdateWeaponKick(player); detoured, 18 bytes */
const sig_entry SH_PLAYER_SIGNATURES[] = {
    { "PlayerFilterUserCmd",
      "48 8B C4 53 41 54 41 57 48 81 EC D0 00 00 00",
      0xE2C880u, 0xE2BD70u },
    { "PhysicsPlayerEval",
      "40 53 56 57 48 81 EC 90 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 78",
      0x16AE310u, 0x16AF150u },
    { "PhysicsSetLinVel",
      "48 89 5C 24 08 57 48 83 EC 40 8B 02 48 8D B9 C4 1A 00 00",
      0x16B2FD0u, 0x16B3E10u },
    { "PhysicsSetGravity",
      "48 8B C4 53 48 81 EC A0 00 00 00 0F 29 70 E8 48 8B D9",
      0x16B2970u, 0x16B37B0u },
    { "PhysicsApplyImpulse",
      "40 53 48 83 EC 30 83 B9 2C 1B 00 00 04",
      0x16AAD00u, 0x16ABB40u },
    { "PlayThirdPersonAnim",
      "40 53 56 41 56 48 81 EC 80 00 00 00 45 0F B6 F1 49 8B F0 48 8B DA 48 85 D2 75 21",
      0xD90570u, 0xD8FC70u },
    { "HandleThirdPersonAnim",
      "48 89 5C 24 08 57 48 83 EC 20 48 8B 59 28 48 8B F9 48 81 C3 78 D1 00 00 8B 03 48 8D 53 04 3B 02",
      0xD8FED0u, 0xD8F5D0u },
    { "Apply3PAnimDeltas",
      "40 57 48 81 EC 20 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 A0 00 00 00 4C 8B D1 C7 44 24 50 00 00 00 00 8B 8A 84 54 00 00",
      0xD8F010u, 0xD8E710u },
    { "Set3PAnimDeltaFlags",
      "44 8B 81 84 54 00 00 41 8B C0 D1 E8 A8 01 75 0B 41 83 C8 08 44 89 81 84 54 00 00",
      0xD8F320u, 0xD8EA20u },
    { "AlignedEntityAlign",
      "40 55 53 56 57 41 56 48 8D AC 24 20 FF FF FF 48 81 EC E0 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 38 83 3D ?? ?? ?? ?? 00 41 8B F1",
      0x756AB0u, 0x756340u },
    { "AlignedEntityStopAnim",
      "48 89 5C 24 20 56 48 83 EC 30 83 3D ?? ?? ?? ?? 00 48 8B F1 48 89 6C 24 48 BD FF FF 00 00 0F 84 A4 00 00 00 0F B7 81 38 50 00 00",
      0x75F9D0u, 0x75F260u },
    { "Md6LookupAnimAlias",
      "40 53 48 83 EC 20 48 8B 05 ?? ?? ?? 01 4D 8B C8 4C 8B C1 48 8B DA 48 8B C8 4C 8B 10 41 FF 92 80 00 00 00 48 8B C3 48 83 C4 20 5B C3",
      0x16D7180u, 0x16D7C90u },
    { "PlayerUpdateWeaponKick",
      "48 89 5C 24 20 56 48 83 EC 60 48 8B 01 BA 02 00 00 00",
      0xE47DE0u, 0xE472C0u },
    { NULL, NULL, 0, 0 }
};
