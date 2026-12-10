/* script_ai_data.c -- the AI module's engine vocabularies (monster types, fire modes, idle turns) and the code it
 * builds or reads in the engine (the pain stub, the off-limits getter), kept apart so tests link them without the
 * engine side. Its signatures are in src/sdk/sigs/ai.json. */
#include <stddef.h>
#include <string.h>
#include "script_api_ai.h"

/* aiMonsterType_t (the engine's {name, value} table, VK 0x143557480 / GL
 * 0x14358E090: one bit per type, NONE 0). */
const char *const SH_AI_MONSTER_NAMES[SH_AI_MONSTER_TYPES] = {
    "AI_MONSTER_NONE", "AI_MONSTER_GENERIC", "AI_MONSTER_ZOMBIE", "AI_MONSTER_IMP", "AI_MONSTER_HELLIFIED_SOLDIER",
    "AI_MONSTER_LASER_SOLDIER", "AI_MONSTER_HELLIFIED_SHOTGUNNER", "AI_MONSTER_LOSTSOUL", "AI_MONSTER_MAX_COMMON",
    "AI_MONSTER_ARCHVILE", "AI_MONSTER_HELLKNIGHT", "AI_MONSTER_MANCUBUS", "AI_MONSTER_PINKY",
    "AI_MONSTER_PINKY_SPECTRE", "AI_MONSTER_NPC", "AI_MONSTER_CACODEMON", "AI_MONSTER_REVENANT", "AI_MONSTER_BARON",
    "AI_MONSTER_MAX_HEAVY", "AI_MONSTER_CYBERDEMON", "AI_MONSTER_OLIVIASGUARD", "AI_MONSTER_TALISMANGUARD",
    "AI_MONSTER_CYBERDEMON_HELL", "AI_MONSTER_SPIDER_MASTERMIND"
};

/* aiFireMode_t and aiIdleTurn_t names in the engine's order; the sigs test compares them with the executables'
 * enum tables. */
const char *const SH_AI_FIREMODE_NAMES[SH_AI_FIREMODE_MAX + 1] = {
    "AIFIREMODE_HOLDFIRE", "AIFIREMODE_WEAPON_EXPLICIT_RELEASE", "AIFIREMODE_WEAPON", "AIFIREMODE_FIREWHENREADY",
    "AIFIREMODE_SPRAYWHENREADY", "AIFIREMODE_MAX"
};
const char *const SH_AI_IDLETURN_NAMES[SH_AI_IDLETURN_MAX + 1] = {
    "AIIDLETURN_RELAXED", "AIIDLETURN_COMBAT", "AIIDLETURN_INCOVER", "AIIDLETURN_MAX"
};

/* The pain-string stub (script_api_ai.h), entered by the 14-byte jump over the two loads at the site (rbx the
 * demon, rbp the request frame): saves the volatile state, stores fetch(demon)'s string at [rbp+0x88] when it is
 * non-NULL, runs the two loads and jumps to resume. Flags are not live there. */
size_t sh_ai_pain_stub_build(uint8_t *code, size_t cap, const void *fetch, const void *resume)
{
    static const uint8_t head[] = {
        0x50, 0x51, 0x52, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53,
        0x4C, 0x8B, 0xDC,                                     /* mov r11,rsp */
        0x48, 0x83, 0xE4, 0xF0,                               /* and rsp,-16 */
        0x48, 0x81, 0xEC, 0x90, 0x00, 0x00, 0x00,             /* sub rsp,0x90 */
        0x4C, 0x89, 0x9C, 0x24, 0x88, 0x00, 0x00, 0x00,       /* mov [rsp+0x88],r11 */
        0xF3, 0x0F, 0x7F, 0x44, 0x24, 0x20,                   /* movdqu [rsp+0x20],xmm0 */
        0xF3, 0x0F, 0x7F, 0x4C, 0x24, 0x30,
        0xF3, 0x0F, 0x7F, 0x54, 0x24, 0x40,
        0xF3, 0x0F, 0x7F, 0x5C, 0x24, 0x50,
        0xF3, 0x0F, 0x7F, 0x64, 0x24, 0x60,
        0xF3, 0x0F, 0x7F, 0x6C, 0x24, 0x70,                   /* movdqu [rsp+0x70],xmm5 */
        0x48, 0x8B, 0xCB,                                     /* mov rcx,rbx */
        0x48, 0xB8                                            /* mov rax, imm64 (fetch) */
    };
    static const uint8_t mid[] = {
        0xFF, 0xD0,                                           /* call rax */
        0xF3, 0x0F, 0x6F, 0x44, 0x24, 0x20,                   /* movdqu xmm0,[rsp+0x20] */
        0xF3, 0x0F, 0x6F, 0x4C, 0x24, 0x30,
        0xF3, 0x0F, 0x6F, 0x54, 0x24, 0x40,
        0xF3, 0x0F, 0x6F, 0x5C, 0x24, 0x50,
        0xF3, 0x0F, 0x6F, 0x64, 0x24, 0x60,
        0xF3, 0x0F, 0x6F, 0x6C, 0x24, 0x70,
        0x48, 0x8B, 0xA4, 0x24, 0x88, 0x00, 0x00, 0x00,       /* mov rsp,[rsp+0x88] */
        0x48, 0x85, 0xC0,                                     /* test rax,rax */
        0x74, 0x07,                                           /* jz +7 */
        0x48, 0x89, 0x85, 0x88, 0x00, 0x00, 0x00,             /* mov [rbp+0x88],rax */
        0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58, 0x5A, 0x59, 0x58,
        0xFF, 0x25, 0x00, 0x00, 0x00, 0x00                    /* jmp [rip+0] */
    };
    size_t n = 0;
    uint64_t f = (uint64_t)(uintptr_t)fetch, r = (uint64_t)(uintptr_t)resume;
    if (!code || cap < sizeof head + 8 + sizeof mid + 8 || !fetch || !resume) return 0;
    memcpy(code + n, head, sizeof head); n += sizeof head;
    memcpy(code + n, &f, 8); n += 8;
    memcpy(code + n, mid, sizeof mid); n += sizeof mid;
    memcpy(code + n, &r, 8); n += 8;
    return n;
}

/* The off-limits getter (script_api_ai.h): movzx eax, byte [rcx + SH_AI_OFF_OFF_LIMITS]; ret. */
int sh_ai_off_limits_getter(const uint8_t code[8])
{
    uint32_t disp;
    if (!code || code[0] != 0x0F || code[1] != 0xB6 || code[2] != 0x81 || code[7] != 0xC3) return 0;
    memcpy(&disp, code + 3, 4);
    return disp == SH_AI_OFF_OFF_LIMITS;
}
