#ifndef SNAPMAP_PLUS_CAMPAIGN_BOSS_COMPAT_H
#define SNAPMAP_PLUS_CAMPAIGN_BOSS_COMPAT_H

#include "signatures.h"

int sh_campaign_boss_capture_install(const sig_result *results, size_t count);
int sh_campaign_boss_health_install(const sig_result *results, size_t count);
int sh_campaign_boss_cyber_install(const sig_result *results, size_t count);
int sh_campaign_boss_guard_install(const sig_result *results, size_t count);
int sh_campaign_boss_spider_install(const sig_result *results, size_t count);

/* Both the installer and the two-image test check the argument setup
 * immediately before the call, and the resolved call target. */
static inline int sh_campaign_boss_call_site(sh_sig_id id, const sig_result *caller,
                                           const sig_result *target, sig_result *site)
{
    static const unsigned char spawn[] = { 0x41,0xff,0x90,0x98,0,0,0,0x0f,0x28,0xf0,0x49,0x8b,0xce };
    static const unsigned char shared[] = { 0x48,0x8b,0x8f,0x18,0x06,0,0,0x48,0x8b,0xd0,0x48,0x8b,0x49,8 };
    static const unsigned char guard[] = { 0x48,0x8b,0x4d,0x9f,0x48,0x8b,0x89,0x18,0x06,0,0,0x48,0x8b,0xd0,0x48,0x8b,0x49,8 };
    const unsigned char *args = shared;
    size_t bytes = sizeof shared;
    uint32_t offset;
    int32_t distance;
    if (!caller || !target || caller->status != SIG_OK || target->status != SIG_OK ||
        !caller->addr || !target->addr) return 0;
    switch (id) {
    case SH_SIG_AiSpawn: offset = 0x365; args = spawn; bytes = sizeof spawn; break;
    case SH_SIG_CyberdemonDamage: offset = 0xb8; break;
    case SH_SIG_OliviasGuardDamage: offset = 0xae5; args = guard; bytes = sizeof guard; break;
    case SH_SIG_SpiderMastermindDamage: offset = 0x62a; break;
    default: return 0;
    }
    *site = *caller;
    site->addr += offset;
    site->rva += offset;
    if (memcmp((const void *)(site->addr - bytes), args, bytes) ||
        *(const unsigned char *)site->addr != 0xe8) return 0;
    memcpy(&distance, (const void *)(site->addr + 1), sizeof distance);
    return site->addr + 5 + (intptr_t)distance == target->addr;
}

#endif
