/* script_event_bus_sigs.c -- build 13954591 dual-renderer signature for
 * canonical idClass::ProcessEventArgPtr (VK 0x140B47250 / GL 0x140B46840).
 * Kept apart so script_platform_sigs_test links the table standalone. */
#include <stddef.h>
#include "script_event_bus.h"

/* First 50 bytes (+0x00..+0x31) are byte-identical on VK and GL, RIP-relative-free,
 * and unique across both executables. The first 14 bytes form a clean detour window:
 *   +0x00: 48 89 54 24 10   mov  [rsp+0x10], rdx
 *   +0x05: 57               push rdi
 *   +0x06: 41 56            push r14
 *   +0x08: 41 57            push r15
 *   +0x0A: 48 83 EC 30      sub  rsp, 0x30
 */
const sig_entry SH_EVENT_BUS_SIGNATURES[] = {
    { "ProcessEventArgPtr",
      "48 89 54 24 10 57 41 56 41 57 48 83 EC 30 "
      "48 C7 44 24 28 FE FF FF FF "
      "48 89 5C 24 50 48 89 6C 24 60 48 89 74 24 68 "
      "49 8B E9 4D 8B F0 48 8B F2 48 8B F9",
      0xB47250u, 0xB46840u },
    { NULL, NULL, 0, 0 }
};
