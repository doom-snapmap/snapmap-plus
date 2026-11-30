/* script_player_sigs.c -- build 13954591 dual-renderer signatures for player
 * input interception, player physics evaluation, impulses, and gravity. */
#include <stddef.h>
#include "script_api_player.h"

/* Build 13954591 verified portable signatures (VK / GL):
 *   PlayerFilterUserCmd   0x140E2C880 / 0x140E2BD70  idPlayer::FilterUserCmd(player, usercmd_t*); detoured, 15 bytes
 *   PhysicsPlayerEval     0x1416AE310 / 0x1416AF150  idPhysics_Player::Evaluate(phys, dtMs, endMs); detoured,
 *                                                    18 bytes with RIP security-cookie load at +11
 *   PhysicsSetLinVel      0x1416B2FD0 / 0x1416B3E10  idPhysics_Player::SetLinearVelocity(phys, vec3*, id)
 *   PhysicsSetGravity     0x1416B2970 / 0x1416B37B0  idPhysics_Player::SetGravity(phys, vec3*)
 *   PhysicsApplyImpulse   0x1416AAD00 / 0x1416ABB40  idPhysics_Player::ApplyImpulse(phys, id, point*, impulse*) */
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
    { NULL, NULL, 0, 0 }
};
