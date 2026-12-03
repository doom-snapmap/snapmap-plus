/* script_net_sigs.c -- build 13954591 dual-renderer (VK & GL) signatures for
 * co-op lobby transport, peer mask resolution, and reliable game messaging. */
#include <stddef.h>
#include "script_api_net.h"

const sig_entry SH_NET_SIGNATURES[] = {
    /* idLobby::SendToPeers (vtable +0x50): sends gameMsgId + 0x33 to connected peers in peerMask,
     * and when alsoLocal != 0 forwards locally to validator_manager->vtbl[+0x3D8]. */
    { "NetLobbySendToPeers",
      "40 55 57 41 55 41 56 41 57 48 83 EC 30 4D 8B F8 44 8B EA 48 8B F9 45 84 C9 74 14 48 8B 0D ?? ?? ?? ?? 41 83 C9 FF 48 8B 01 FF 90 D8 03 00 00",
      0x180CD60u, 0x180DB50u },
    /* idLobby::SendToUser (vtable +0x58): sends to one lobbyUserID or loops back locally if peer < 0. */
    { "NetLobbySendToUser",
      "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48 8B 01 49 8B D9 41 8B F8 48 8B F1 FF 90 70 02 00 00 85 C0 78 3A 48 63 53 1C 44 8D 47 33",
      0x180CEE0u, 0x180DCD0u },
    /* idLobby::QueueReliableMessage worker (peer reliable queue; 8000-byte drop boundary). */
    { "NetLobbyQueueReliable",
      "85 D2 0F 88 9A 06 00 00 55 53 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 A8 B9 FF FF B8 58 47 00 00 E8 ?? ?? ?? ?? 48 2B E0",
      0x18093E0u, 0x180A070u },
    /* idPlayer::GetPeerMask: loads publication_session_slot at +0x0D and game_manager_slot at +0x26,
     * calls session->GetActingGameStateLobby (+0x340) and returns 1 << peerIndex (0 for local host). */
    { "NetPlayerPeerMask",
      "48 89 5C 24 10 57 48 83 EC 20 48 8B D9 48 8B 0D ?? ?? ?? ?? 48 8B 01 FF 90 40 03 00 00 44 8B 43 08 48 8D 54 24 30 48 8B 0D ?? ?? ?? ?? 48 8B F8 E8 ?? ?? 5C FF 4C 8B 07 48 8B CF 48 8B 54 24 30 41 FF 90 70 02 00 00 8B C8 33 C0 85 C9 78 08 B8 01 00 00 00 66 D3 E0",
      0x0DD2180u, 0x0DD17C0u },
    /* idGameLocal::IsServer: authoritative server/host check matching SendReliable. */
    { "NetGameIsServer",
      "40 55 48 83 EC 40 83 3D ?? ?? ?? ?? 00 48 8B E9 0F 84 33 01 00 00 48 8B 0D ?? ?? ?? ?? 48 89 5C 24 50 48 89 74 24 58",
      0x0398AE0u, 0x03983F0u },
    /* idGameLocal::SendReliable: serializes an idClientGameMsg into reliableMsgBuffer and dispatches. */
    { "NetGameSendReliable",
      "48 89 5C 24 18 56 57 41 56 48 83 EC 70 83 3D ?? ?? ?? ?? 00 4C 8B F2 48 8B F1 74 36 48 8B 0D ?? ?? ?? ?? 48 8D 94 24 98 00 00 00 48 8B 01 FF 90",
      0x0B36280u, 0x0B35950u },
    /* idGameLocal::NetReceiveReliable (vtable +0x18): reliable game message dispatcher. */
    { "NetGameReceiveReliable",
      "40 55 53 56 57 41 56 41 57 48 8D 6C 24 D1 48 81 EC 98 00 00 00 48 C7 45 D7 FE FF FF FF 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 17 45 8B F9",
      0x0B367E0u, 0x0B35EB0u },
    /* idLobby::HandleReliableMsg: handles 0x00..0x31 and >0x32 (game_id = wire - 0x33);
     * wire byte 0x32 is unhandled and silently ignored by vanilla DOOM 2016 peers.
     * First 20 bytes are clean position-independent pushes + lea rbp,[rsp-0x8080]. */
    { "NetLobbyHandleReliable",
      "40 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 80 7F FF FF B8 80 81 00 00 E8 ?? ?? ?? ?? 48 2B E0 48 C7 44 24 48 FE FF FF FF 48 89 9C 24 D8 81 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 85 70 80 00 00 4D 8B F8 4C 63 E2 48 8B F9 49 69 DC B8 04 00 00 48 8B B1 28 B7 00 00",
      0x1803B20u, 0x1804720u },
    { "StartSteamVoiceCapture",
      "40 53 48 83 EC 20 48 8B D9 48 8B 0D ?? ?? ?? ?? 48 8B 01 FF 90 28 07 00 00 84 C0 0F 84 BA 00 00 00",
      0x1886230u, 0x1884360u },
    { NULL, NULL, 0, 0 }
};
