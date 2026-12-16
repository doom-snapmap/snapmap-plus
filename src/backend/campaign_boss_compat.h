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

int sh_campaign_boss_targets_install(const sig_result *results, size_t count);

/* Build 13954591. Relative to a unique function in both images, verify
 * the nonvolatile owner load, getter and the entire replacement window.
 * Param is the source register (RCX component, RDX or R8 idAI2). */
enum boss_read {
    BOSS_ACTOR, BOSS_COMPONENT, BOSS_SPAWN, BOSS_OPTIONAL, BOSS_ORIGIN, BOSS_AXIS,
    BOSS_RADIUS, BOSS_BEAM, BOSS_IMPACT
};
typedef struct boss_site {
    sh_sig_id id;
    unsigned offset, save, reg, param;
    enum boss_read kind;
    unsigned convert, via_dx, skip;
} boss_site;

static const boss_site boss_sites[] = {
    { SH_SIG_CyberdemonSetupBreakpoints, 0x154, 0x2b, 15, 1, BOSS_SPAWN, 0, 0, 0 },
    { SH_SIG_SpiderMastermindSpawn, 0xa03, 0x5e, 13, 1, BOSS_SPAWN, 0, 0, 0 },
    { SH_SIG_CyberCharged, 0xa7d, 0x5f, 14, 2, BOSS_ACTOR, 0, 0, 0 },
    { SH_SIG_CyberAdvance, 0x830, 0x62, 14, 2, BOSS_ACTOR, 0, 0, 0 },
    { SH_SIG_CyberPath, 0xec, 0x33, 7, 8, BOSS_ACTOR, 0, 0, 0 },
    { SH_SIG_CyberSight, 0x148, 0x18, 7, 8, BOSS_ACTOR, 0, 0, 0 },
    { SH_SIG_GuardShield, 0x3a1, 0x6, 5, 1, BOSS_RADIUS, 0, 0, 0 },
    { SH_SIG_GuardThink, 0x563, 0xe, 6, 1, BOSS_RADIUS, 0, 0, 0 },
    { SH_SIG_SpiderMastermindUpdate, 0x524, 0x25, 6, 1, BOSS_RADIUS, 0, 0, 0 },
    { SH_SIG_SpiderMastermindUpdate, 0x91b, 0x25, 6, 1, BOSS_COMPONENT, 0, 0, 0 },
    { SH_SIG_SpiderPillars, 0x23f, 0x79, 14, 1, BOSS_OPTIONAL, 0, 0, 0 },
    { SH_SIG_SpiderPillars, 0x28c, 0x79, 14, 1, BOSS_COMPONENT, 0, 0, 0 },
    { SH_SIG_SpiderPillars, 0x656, 0x79, 14, 1, BOSS_ORIGIN, 0, 0, 0 },
    { SH_SIG_SpiderPillars, 0x675, 0x79, 14, 1, BOSS_AXIS, 0, 1, 0 },
    { SH_SIG_SpiderPosition, 0xfc, 0x3f, 15, 1, BOSS_COMPONENT, 0, 0, 0 },
    { SH_SIG_SpiderChoice, 0x52f, 0x11, 6, 1, BOSS_COMPONENT, 0, 0, 0 },
    { SH_SIG_SpiderChoice, 0x7e2, 0x11, 6, 1, BOSS_COMPONENT, 0, 0, 0 },
    { SH_SIG_SpiderCloud, 0x12d2, 0x40, 13, 1, BOSS_BEAM, 0, 0, 0x41 },
    { SH_SIG_SpiderCloud, 0x178f, 0x40, 13, 1, BOSS_BEAM, 0, 0, 0x41 },
    { SH_SIG_SpiderCloud, 0x1c53, 0x40, 13, 1, BOSS_BEAM, 0, 0, 0x41 },
    { SH_SIG_SpiderCloud, 0x1ffb, 0x40, 13, 1, BOSS_BEAM, 0, 0, 0x41 },
    { SH_SIG_SpiderCloud, 0x2386, 0x40, 13, 1, BOSS_BEAM, 0, 0, 0x41 },
    { SH_SIG_SpiderImpact, 0x167, 0x2a, 7, 1, BOSS_IMPACT, 0, 0, 0x6c },
    { SH_SIG_SpiderImpact, 0x18f, 0x2a, 7, 1, BOSS_IMPACT, 0, 0, 0x44 },
    { SH_SIG_SpiderMines, 0x72, 0x2e, 7, 2, BOSS_ACTOR, 0, 0, 0 },
    { SH_SIG_SpiderRapid, 0x32f, 0x99, 6, 2, BOSS_ACTOR, 0, 0, 0 },
    { SH_SIG_SpiderWoundedRapid, 0x171, 0x46, 15, 2, BOSS_ACTOR, 0, 0, 0 },
    { SH_SIG_SpiderBeam, 0x96, 0x5e, 6, 2, BOSS_ACTOR, 0, 1, 0 },
    { SH_SIG_SpiderThrow, 0x47c, 0x2d, 14, 2, BOSS_ACTOR, 4, 0, 0 },
    { SH_SIG_SpiderThrow, 0x9f4, 0x2d, 14, 2, BOSS_ACTOR, 0, 0, 0 },
    { SH_SIG_SpiderWoundedThrow, 0x3c2, 0x2b, 7, 2, BOSS_ACTOR, 4, 0, 0 },
    { SH_SIG_SpiderWoundedThrow, 0x937, 0x2b, 7, 2, BOSS_ACTOR, 0, 0, 0 },
};

static inline int boss_getter_window(const boss_site *x, const sig_result *fn, sig_result *site, size_t *length)
{
    static const unsigned char getter[] = {0x48,0x8b,1,0xff,0x90,0x28,3,0,0};
    static const unsigned char alternate[] = {0x48,0x8b,0x11,0xff,0x92,0x28,3,0,0};
    static const unsigned char damage[] = {0x41,0xff,0x92,0x10,4,0,0};
    const unsigned char *p, *saved;
    unsigned prefix = x->kind >= BOSS_RADIUS ? 10 : 3 + x->convert;
    if (!fn || fn->status != SIG_OK || !fn->addr) return 0;
    p = (const unsigned char *)(fn->addr + x->offset);
    saved = (const unsigned char *)(fn->addr + x->save);
    if (saved[0] != (0x48 | (x->reg >= 8 ? 4 : 0) | (x->param == 8)) ||
        saved[1] != 0x8b || saved[2] != (0xc0 | ((x->reg & 7) << 3) | (x->param & 7))) return 0;
    if (x->convert) {
        if (memcmp(p - 7, "\x48\x8b\x01\x45\x0f\x5b\xc0", 7) || memcmp(p, getter + 3, 6)) return 0;
    } else if (memcmp(p - 3, x->via_dx ? alternate : getter, 9)) return 0;
    if (x->kind >= BOSS_RADIUS && memcmp(p - 10, "\x48\x8b\x0d", 3)) return 0;
    if (x->kind == BOSS_RADIUS && memcmp(p - 16, "\x0f\x84", 2)) return 0;
    if (x->kind == BOSS_BEAM &&
        (memcmp(p + x->skip - 7, damage, 7) ||
         (memcmp(p - 24, "\x44\x0f\x2f\x8d\xf0\0\0\0", 8) &&
          memcmp(p - 20, "\x44\x0f\x2f\x8d\xf0\0\0\0", 8)))) return 0;
    if (x->kind == BOSS_IMPACT && memcmp(p + x->skip - 7, damage, 7)) return 0;
    *length = prefix + 6;
    if (x->kind == BOSS_ORIGIN || x->kind == BOSS_AXIS) {
        if (memcmp(p + 6, "\x48\x8b\x10\x48\x8b\xc8\xff\x92", 8) ||
            p[14] != (x->kind == BOSS_ORIGIN ? 0x70 : 0x68) || memcmp(p + 15, "\x03\0\0", 3)) return 0;
        *length += 12;
    }
    *site = *fn;
    site->addr += x->offset - prefix;
    site->rva += x->offset - prefix;
    return 1;
}

/* The two telekinesis states read physics without a null guard. The
 * Guard reloads the handle after its check. Advance reads a state-local
 * handle saved when it entered, with the actor still in R14. */
typedef struct boss_reference {
    sh_sig_id id;
    unsigned offset;
    const char *setup;
    size_t size;
} boss_reference;

static const boss_reference boss_refs[] = {
    { SH_SIG_SpiderThrow, 0x5e7, "\x49\x8d\x8e\x50\x50\x02\0", 7 },
    { SH_SIG_SpiderWoundedThrow, 0x549, "\x48\x8d\x8f\x50\x50\x02\0", 7 },
    { SH_SIG_GuardThrow, 0x4a1, "\x48\x8b\xcb\x48\x8b\xf8", 6 },
    { SH_SIG_CyberAdvance, 0x8d, "\x48\x81\xc1\x08\x01\0\0", 7 }
};

static inline int boss_reference_site(const boss_reference *x, const sig_result *fn,
                                      const sig_result *get, sig_result *site)
{
    int32_t rel;
    const unsigned char *p;
    if (!fn || !get || fn->status != SIG_OK || get->status != SIG_OK || !fn->addr || !get->addr) return 0;
    *site = *fn;
    site->addr += x->offset;
    site->rva += x->offset;
    p = (const unsigned char *)site->addr;
    if (*p != 0xe8 || memcmp(p - x->size, x->setup, x->size)) return 0;
    memcpy(&rel, p + 1, 4);
    return site->addr + 5 + rel == get->addr;
}

/* GetRelations shares its prologue with other overloads. Bind this exact
 * call in Shared_SocialRelationAvailable and check its direct destination. */
static inline int boss_direct_site(const sig_result *fn, int missile, sig_result *site, sig_result *target)
{
    unsigned offset = missile ? 0x4bd : 0x11f;
    int32_t rel;
    const unsigned char *p;
    if (!fn || fn->status != SIG_OK || !fn->addr) return 0;
    *site = *fn;
    site->addr += offset;
    site->rva += offset;
    p = (const unsigned char *)site->addr;
    if (*p != 0xe8 || (missile ? memcmp(p - 6, "\x48\x8b\xd0\x48\x8b\xce", 6)
                              : memcmp(p - 3, "\x49\x8b\xce", 3))) return 0;
    memcpy(&rel, p + 1, 4);
    if (missile) return target->status == SIG_OK && target->addr == site->addr + 5 + rel;
    *target = *site;
    target->addr += 5 + (intptr_t)rel;
    target->rva += 5 + rel;
    return (fn->rva == 0x5f4930 && target->rva == 0x4aaa30) ||
           (fn->rva == 0x5f3b50 && target->rva == 0x4a91b0);
}

#endif
