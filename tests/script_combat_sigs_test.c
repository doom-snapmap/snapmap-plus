/* script_combat_sigs_test.c -- the engine sites of the mod-script combat calls and of the damage, pain and projectile
 * hooks (script_combat_sigs.c, script_api_render_combat.c, script_hooks.c), checked on each build 13954591 executable given
 * on the command line. Every private signature resolves to one match at its recorded RVA, each detour window is whole
 * position-independent instructions, and the call graph holds (idAI2::Damage -> Damage_Apply -> the OnDamage
 * dispatcher, SetPainReaction writes ai +0x5060, idProjectile's vtable holds Explode at +0xAA0). The FX manager's stop
 * and request read the fields the hard stop and sound request rules read, and the enum tables are found by name. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <process.h>
#include "signatures.h"
#include "host_image.h"
#include "x64_len.h"
#include "script/api/render/script_api_combat.h"
#include "script/script_fsm.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

#include "image_map.h"

static uint64_t qword_at(const uint8_t *base, uint32_t rva)
{
    uint64_t v;
    memcpy(&v, base + rva, 8);
    return v;
}

/* RVA of the E8 call to `callee` inside [from, from + len), or 0. */
static uint32_t call_in(const uint8_t *base, uint32_t from, uint32_t len, uint32_t callee)
{
    uint32_t i;
    for (i = from; i + 5 <= from + len; i++) {
        int32_t rel;
        if (base[i] != 0xE8) continue;
        memcpy(&rel, base + i + 1, 4);
        if ((uint32_t)(i + 5 + rel) == callee) return i;
    }
    return 0;
}

/* The vtable whose RTTI type name is `name`, or 0. */
static uint32_t vtable_of(const uint8_t *base, uint32_t size, uint64_t image_base, const char *name)
{
    size_t n = strlen(name);
    uint32_t td = 0, col = 0, i;
    for (i = 0x10; i + n + 1 < size; i++)
        if (!memcmp(base + i, name, n + 1) && base[i - 1] == 0) { td = i - 0x10; break; }
    if (!td) return 0;
    for (i = 0; i + 0x18 < size; i += 4) {
        uint32_t sig, off, t;
        memcpy(&sig, base + i, 4);
        memcpy(&off, base + i + 4, 4);
        memcpy(&t, base + i + 12, 4);
        if (sig == 1 && off == 0 && t == td) { col = i; break; }
    }
    if (!col) return 0;
    for (i = 0; i + 16 < size; i += 8)
        if (qword_at(base, i) == image_base + col) return i + 8;
    return 0;
}

static const char *name_at(const uint8_t *base, uint64_t image_base, uint32_t row)
{
    return (const char *)base + (qword_at(base, row) - image_base);
}

/* The signatures this test reads, in the order of its rva[] indexes. */
static const sh_sig_id k_combat[] = {
    SH_SIG_CombatDamageApply, SH_SIG_CombatSetPain, SH_SIG_CombatProjLaunch, SH_SIG_CombatRadiusDamage,
    SH_SIG_CombatEntStartFx, SH_SIG_CombatEntStopFx, SH_SIG_CombatPlayerDamage, SH_SIG_CombatFxActionStop,
    SH_SIG_CombatFxActionRequest, SH_SIG_CombatAiDamage, SH_SIG_ScriptAiRagdollEvent, SH_SIG_ModelSetParmVec4,
    SH_SIG_CombatAiDamageBody, SH_SIG_CombatResolveBaseDamageDecl, SH_SIG_CombatProjCollide,
    SH_SIG_CombatAiEmpStunEnter, SH_SIG_CombatAiEmpClearMem, SH_SIG_CombatAiEmpExit, SH_SIG_CombatDecalAdd,
    SH_SIG_CombatDeferredAddDecal, SH_SIG_CombatFireAddBurning, SH_SIG_CombatFireRemoveBurning
};
typedef char k_combat_matches_enum[sizeof k_combat / sizeof k_combat[0] == SH_COMBAT_SIG_COUNT ? 1 : -1];

static void check_image(const char *path)
{
    wchar_t wide[MAX_PATH];
    uint32_t size = 0, rva[SH_COMBAT_SIG_COUNT];
    uint8_t *base = test_image_read32(path, &size);
    const sh_build_identity *identity;
    IMAGE_NT_HEADERS *nt;
    uint64_t image_base;
    int vk, i, n;
    static const struct { int target; size_t length; } windows[] = {
        {SH_COMBAT_SIG_DAMAGE_APPLY, SH_COMBAT_DAMAGE_APPLY_STOLEN},
        {SH_COMBAT_SIG_SET_PAIN, SH_COMBAT_SET_PAIN_STOLEN},
        {SH_COMBAT_SIG_PROJECTILE_LAUNCH, SH_COMBAT_LAUNCH_STOLEN},
        {SH_COMBAT_SIG_PLAYER_DAMAGE, SH_COMBAT_PLAYER_DAMAGE_STOLEN},
        {SH_COMBAT_SIG_AI_DAMAGE_BODY, SH_COMBAT_AI_DAMAGE_STOLEN}
    };
    if (!base) { printf("FAIL cannot map %s\n", path); g_fail = 1; return; }
    MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH);
    identity = sh_host_test_bind_image(base, wide);
    if (!identity) { printf("FAIL %s is not a supported executable\n", path); g_fail = 1; return; }
    vk = identity->vulkan;
    printf("image %s: %s\n", path, identity->label);
    nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    image_base = nt->OptionalHeader.ImageBase;

    for (n = 0; n < (int)(sizeof k_combat / sizeof k_combat[0]); n++) {
        const sig_entry *e = &SH_SIGNATURES[k_combat[n]];
        sig_result r;
        rva[n] = 0;
        if (sig_resolve_one(base, e, &r) != SIG_OK || !r.addr) {
            printf("FAIL %s did not resolve to a unique match\n", e->name);
            g_fail = 1;
            continue;
        }
        CHECK(r.rva == (vk ? e->rva_vk : e->rva_gl));
        rva[n] = r.rva;
        printf("  %-22s rva=0x%X\n", e->name, r.rva);
    }
    CHECK(n == SH_COMBAT_SIG_COUNT);
    if (rva[SH_COMBAT_SIG_AI_RAGDOLL_EVENT]) {
        uint32_t site = rva[SH_COMBAT_SIG_AI_RAGDOLL_EVENT];
        int32_t rel;
        memcpy(&rel, base + site + 3, sizeof rel);
        CHECK(site + 7 + rel == (vk ? 0x5cb4980u : 0x45ba000u));
        CHECK(call_in(base, site + 10, 5, vk ? 0x412660u : 0x411a40u) == site + 10);
    }

    /* detour windows */
    for (i = 0; i < (int)(sizeof windows / sizeof *windows); i++) {
        unsigned flags = 0;
        uint32_t address = rva[windows[i].target];
        if (!address) continue;
        CHECK(sh_x64_stolen_boundary(base + address, 64, 14, 48, &flags) == windows[i].length);
        CHECK((flags & (SH_X64_RIP_RELATIVE | SH_X64_BRANCH_REL | SH_X64_LEAVES)) == 0);
    }
    if (rva[SH_COMBAT_SIG_PROJECTILE_COLLIDE]) {
        unsigned flags = 0;
        const uint8_t *p = base + rva[SH_COMBAT_SIG_PROJECTILE_COLLIDE];
        CHECK(sh_x64_stolen_boundary(p, 64, 14, 48, &flags) == SH_COMBAT_COLLIDE_STOLEN);
        CHECK((flags & (SH_X64_BRANCH_REL | SH_X64_LEAVES)) == 0);
        CHECK(p[SH_COMBAT_COLLIDE_RIP_LOAD] == 0x48 &&
              p[SH_COMBAT_COLLIDE_RIP_LOAD + 1] == 0x8B &&
              (p[SH_COMBAT_COLLIDE_RIP_LOAD + 2] & 0xC7) == 0x05);
    }
    if (rva[SH_COMBAT_SIG_AI_EMP_STUN_ENTER]) {
        const uint8_t *fn = base + rva[SH_COMBAT_SIG_AI_EMP_STUN_ENTER];
        int32_t disp = 0;
        uint32_t tgt;
        CHECK(fn[SH_COMBAT_EMP_MEM_KEY_LEA] == 0x48 &&
              fn[SH_COMBAT_EMP_MEM_KEY_LEA + 1] == 0x8D &&
              fn[SH_COMBAT_EMP_MEM_KEY_LEA + 2] == 0x15);
        memcpy(&disp, fn + SH_COMBAT_EMP_MEM_KEY_LEA + 3, sizeof disp);
        tgt = (uint32_t)(rva[SH_COMBAT_SIG_AI_EMP_STUN_ENTER] + SH_COMBAT_EMP_MEM_KEY_LEA + 7 + disp);
        CHECK(tgt == (vk ? 0x5B648E0u : 0x4469F60u));
    }

    /* the FX manager's stop of one action: its window, the fields it reads and its fade branch */
    if (rva[SH_COMBAT_SIG_FX_ACTION_STOP]) {
        const uint8_t *f = base + rva[SH_COMBAT_SIG_FX_ACTION_STOP];
        unsigned flags = 0;
        /* the fade branch: fadeOutTime above zero, not immediate, not fading (flags bit 0x10), stop time after
         * now or looping; then the fade-out start is pulled to now */
        static const uint8_t branch[] = {
            0xF3, 0x0F, 0x10, 0x45, 0x2C,       /* movss xmm0, [rbp+0x2C]   the item's fadeOutTime */
            0x0F, 0x57, 0xF6, 0x0F, 0x2F, 0xC6, /* xorps xmm6, xmm6 ; comiss xmm0, xmm6 */
            0x76, 0x43,                         /* jbe   end */
            0x45, 0x84, 0xFF, 0x75, 0x3E,       /* test r15b, r15b ; jne end     immediate */
            0x8B, 0x0B, 0xF6, 0xC1, 0x10,       /* mov ecx, [rbx] ; test cl, 0x10   the action's fading bit */
            0x75, 0x37,                         /* jne   end */
            0x8B, 0x43, 0x0C, 0x2B, 0xC6        /* mov eax, [rbx+0xC] ; sub eax, esi   stop time - now */
        };
        CHECK(sh_x64_stolen_boundary(f, 64, 14, 48, &flags) == SH_COMBAT_FX_STOP_STOLEN);
        CHECK((flags & (SH_X64_RIP_RELATIVE | SH_X64_BRANCH_REL | SH_X64_LEAVES)) == 0);
        CHECK(!memcmp(f, k_combat_fx_stop_prologue, SH_COMBAT_FX_STOP_STOLEN));
        CHECK(!memcmp(f + 0x10, "\x48\x8B\x41\x18", 4) && SH_FX_MGR_DECL == 0x18);           /* mov rax, [rcx+0x18] */
        CHECK(!memcmp(f + 0x1E, "\x48\x69\xDF\x28\x01\x00\x00", 7) && SH_FX_ACTION_SIZE == 0x128); /* imul rbx, rdi, 0x128 */
        CHECK(!memcmp(f + 0x25, "\x48\x69\xEF\x70\x05\x00\x00", 7) && SH_FX_ITEM_SIZE == 0x570);   /* imul rbp, rdi, 0x570 */
        CHECK(!memcmp(f + 0x34, "\x48\x03\x59\x58", 4) && SH_FX_MGR_ACTIONS == 0x58);        /* add rbx, [rcx+0x58] */
        CHECK(!memcmp(f + 0x3D, "\x48\x03\xA8\x80\x00\x00\x00", 7) && SH_FX_DECL_ITEMS == 0x80);   /* add rbp, [rax+0x80] */
        CHECK(!memcmp(f + 0x44, "\xF6\x03\x02", 3) && SH_FX_ACTION_REQUESTED == 2);          /* test byte [rbx], 2 */
        CHECK(!memcmp(f + 0x59, "\x83\x7D\x14", 3) && SH_FX_ITEM_TYPE == 0x14);              /* cmp dword [rbp+0x14], .. */
        CHECK(!memcmp(f + SH_FX_STOP_FADE_BRANCH, branch, sizeof branch) && SH_FX_ACTION_FADING == 0x10);
    }

    /* the FX manager's request of one action: its window, the fields it reads, its head and its re-arm; the update
     * that starts a sound item while the action's started bit is clear and stores the new handle over the old */
    if (rva[SH_COMBAT_SIG_FX_ACTION_REQUEST]) {
        const uint8_t *f = base + rva[SH_COMBAT_SIG_FX_ACTION_REQUEST];
        const uint8_t *u = base + (vk ? 0x16F0240u : 0x16F0BC0u);
        unsigned flags = 0;
        int32_t rel;
        /* the head: requested (bit 0x02), looping, no forced loop restart, not fading (bit 0x10): return */
        static const uint8_t head[] = {
            0x8B, 0x03, 0xA8, 0x02, 0x74, 0x14,       /* mov eax, [rbx] ; test al, 2 ; jz rearm */
            0x80, 0x7F, 0x25, 0x00, 0x74, 0x0E,       /* cmp byte [rdi+0x25], 0 ; jz rearm   looping */
            0x80, 0x7F, 0x26, 0x00, 0x75, 0x08,       /* cmp byte [rdi+0x26], 0 ; jnz rearm  forceLoopRestart */
            0xA8, 0x10, 0x0F, 0x84                    /* test al, 0x10 ; jz epilogue */
        };
        /* the sound case: the item's sound shader, and the action's started bit */
        static const uint8_t sound_case[] = {
            0x49, 0x8B, 0x8E, 0x58, 0x02, 0x00, 0x00, /* mov rcx, [r14+0x258]   soundParms.sound */
            0x48, 0x85, 0xC9, 0x0F, 0x84              /* test rcx, rcx ; jz */
        };
        static const uint8_t sound_started[] = {
            0x41, 0x8B, 0x04, 0x24, 0xA8, 0x04, 0x0F, 0x85 /* mov eax, [r12] ; test al, 4 ; jnz (already started) */
        };
        /* the start: the sound system's start of the shader, its handle stored at action +0xB0 */
        static const uint8_t sound_store[] = {
            0x4D, 0x8B, 0x8E, 0x58, 0x02, 0x00, 0x00, /* mov r9, [r14+0x258] */
            0x48, 0x8D, 0x95, 0x30, 0x02, 0x00, 0x00, /* lea rdx, [rbp+0x230] */
            0x48, 0x8B, 0xCE, 0x41, 0xFF, 0x52, 0x48, /* mov rcx, rsi ; call [r10+0x48] */
            0x48, 0x8B, 0x08,                         /* mov rcx, [rax] */
            0x49, 0x89, 0x8C, 0x24, 0xB0, 0x00, 0x00, 0x00 /* mov [r12+0xB0], rcx */
        };
        CHECK(sh_x64_stolen_boundary(f, 64, 14, 48, &flags) == SH_COMBAT_FX_REQUEST_STOLEN);
        CHECK((flags & (SH_X64_RIP_RELATIVE | SH_X64_BRANCH_REL | SH_X64_LEAVES)) == 0);
        CHECK(!memcmp(f, k_combat_fx_request_prologue, SH_COMBAT_FX_REQUEST_STOLEN));
        CHECK(!memcmp(f + 0x13, "\x48\x81\xEC\x90\x01\x00\x00\x48\x8B\x05", 10));  /* sub rsp ; the cookie, RIP-relative */
        CHECK(!memcmp(f + 0x38, "\x48\x69\xF8\x70\x05\x00\x00", 7) && SH_FX_ITEM_SIZE == 0x570);   /* imul rdi, rax, 0x570 */
        CHECK(!memcmp(f + 0x4C, "\x48\x8B\x41\x18", 4) && SH_FX_MGR_DECL == 0x18);           /* mov rax, [rcx+0x18] */
        CHECK(!memcmp(f + 0x50, "\x49\x69\xD8\x28\x01\x00\x00", 7) && SH_FX_ACTION_SIZE == 0x128); /* imul rbx, r8, 0x128 */
        CHECK(!memcmp(f + 0x57, "\x48\x03\xB8\x80\x00\x00\x00", 7) && SH_FX_DECL_ITEMS == 0x80);   /* add rdi, [rax+0x80] */
        CHECK(!memcmp(f + 0x5E, "\x48\x03\x59\x58", 4) && SH_FX_MGR_ACTIONS == 0x58);        /* add rbx, [rcx+0x58] */
        CHECK(!memcmp(f + 0x6C, head, sizeof head));
        CHECK(!memcmp(f + 0x1EB, "\x69\x46\x48\x0D\x66\x19\x00", 7) && SH_FX_MGR_RANDOM == 0x48);
        CHECK(!memcmp(f + 0xF18, "\x48\x89\x83\xA0\x00\x00\x00", 7) && SH_FX_ACTION_MODEL == 0xa0);
        CHECK(call_in(base, rva[SH_COMBAT_SIG_FX_ACTION_REQUEST] + 0xf7c, 5, rva[SH_COMBAT_SIG_MODEL_VECTOR])
              == rva[SH_COMBAT_SIG_FX_ACTION_REQUEST] + 0xf7c);
        CHECK(SH_FX_ACTION_REQUESTED == 0x02 && SH_FX_ITEM_LOOPING == 0x25 && SH_FX_ITEM_RESTART == 0x26
              && SH_FX_ACTION_FADING == 0x10);
        memcpy(&rel, f + 0x82, 4);   /* the head's return: the cookie check and the epilogue */
        CHECK(0x86 + rel == 0x1984);
        CHECK(!memcmp(f + 0x1984, "\x48\x8B\x4D\xD0\x48\x33\xCC\xE8", 8));
        CHECK(!memcmp(f + 0x1984 + 12, "\x48\x81\xC4\x90\x01\x00\x00\x41\x5F\x41\x5E\x41\x5D\x5F\x5E\x5B\x5D\xC3", 18));
        /* the re-arm in place: mov eax,[rbx] ... and eax, ~0x14 ... or eax, 8 ; mov [rbx], eax */
        CHECK(!memcmp(f + 0x1AC, "\x8B\x03", 2) && !memcmp(f + 0x1B5, "\x83\xE0\xEB", 3)
              && !memcmp(f + 0x1C0, "\x83\xC8\x08\x89\x03", 5));
        CHECK(SH_FX_ACTION_STARTED == 0x04 && SH_FX_ACTION_SOUND == 0xB0);
        /* the update (not detoured): the same prologue in both images, its sound case and the handle store */
        CHECK(!memcmp(u, "\x48\x8B\xC4\x55\x53\x56\x57\x41\x54\x41\x55\x41\x56\x41\x57\x48\x8D\xA8\x28\xF8\xFF\xFF", 22));
        CHECK(!memcmp(u + 0x1565, sound_case, sizeof sound_case));
        CHECK(!memcmp(u + 0x1565 + 0x1B, sound_started, sizeof sound_started));
        CHECK(!memcmp(u + 0x16FE, sound_store, sizeof sound_store));
    }

    /* the type lookup the state-machine class bridge detours */
    {
        sig_result r;
        unsigned flags = 0;
        if (sh_sig_resolve_id(base, SH_SIG_TypeInfoByName, &r) != SIG_OK || !r.addr) {
            printf("FAIL %s did not resolve to a unique match\n", SH_SIGNATURES[SH_SIG_TypeInfoByName].name);
            g_fail = 1;
        } else {
            CHECK(r.rva == (vk ? SH_SIGNATURES[SH_SIG_TypeInfoByName].rva_vk : SH_SIGNATURES[SH_SIG_TypeInfoByName].rva_gl));
            CHECK(sh_x64_stolen_boundary(base + r.rva, 64, 14, 48, &flags) == SH_FSM_LOOKUP_STOLEN);
            CHECK((flags & (SH_X64_RIP_RELATIVE | SH_X64_BRANCH_REL | SH_X64_LEAVES)) == 0);
            printf("  %-22s rva=0x%X\n", SH_SIGNATURES[SH_SIG_TypeInfoByName].name, r.rva);
        }
    }

    /* the call graph */
    {
        uint32_t damage = vk ? 0x3F8C40u : 0x3F8120u, on_damage = vk ? 0x8283A0u : 0x827560u;
        uint32_t launch_at = vk ? 0x76E780u : 0x76DFD0u, radius_handler = vk ? 0x3EBF60u : 0x3EB430u;
        if (rva[SH_COMBAT_SIG_DAMAGE_APPLY]) {
            CHECK(call_in(base, damage, 1180, rva[SH_COMBAT_SIG_DAMAGE_APPLY]) != 0);
            CHECK(call_in(base, rva[SH_COMBAT_SIG_DAMAGE_APPLY], 0x1600, on_damage) != 0);
        }
        if (rva[SH_COMBAT_SIG_PROJECTILE_LAUNCH])
            CHECK(call_in(base, launch_at, 0x400, rva[SH_COMBAT_SIG_PROJECTILE_LAUNCH]) == launch_at + 0x32C);
        /* idAI2's Damage is slot SH_COMBAT_DAMAGE_VSLOT of its vtable (by its RTTI name) and passes its arguments on to
         * the idAI2 body (which calls Damage_Apply above) */
        if (rva[SH_COMBAT_SIG_AI_DAMAGE]) {
            uint32_t vt = vtable_of(base, size, image_base, ".?AVidAI2@@");
            uint64_t slot = 0;
            CHECK(vt != 0);
            if (vt) memcpy(&slot, base + vt + SH_COMBAT_DAMAGE_VSLOT * 8, 8);
            CHECK(slot - image_base == rva[SH_COMBAT_SIG_AI_DAMAGE]);
            CHECK(call_in(base, rva[SH_COMBAT_SIG_AI_DAMAGE], 0x40, damage) != 0);
        }
        /* c_actor_damage passes no hit: the body takes the hit (7th argument) and the count (1) and copies only a
         * non-NULL hit, and Damage_Calculate counts no hit as one and gives the record the default location. */
        {
            uint32_t calc = vk ? 0x3FB1D0u : 0x3FA6B0u;
            const uint8_t *b = base + damage, *c = base + calc;
            CHECK(!memcmp(b + 0x55, "\x4C\x8B\xAD\x50\x1A\x00\x00", 7));        /* mov r13, [rbp+0x1A50]   the hit */
            CHECK(!memcmp(b + 0x20A, "\x48\x63\xB5\x58\x1A\x00\x00", 7));       /* movsxd rsi, [rbp+0x1A58] the count */
            CHECK(!memcmp(b + 0x211, "\x4D\x85\xED\x0F\x84", 5));               /* test r13, r13 ; jz past the copy */
            CHECK(!memcmp(b + 0x21A, "\x85\xF6\x0F\x8E", 4));                   /* test esi, esi ; jle */
            CHECK(call_in(base, damage, 1180, calc) == damage + 0x312);
            /* mov eax, [rsi+0x648] ; test eax, eax ; mov ecx, 1 ; cmovz eax, ecx   (record +0x648: the hits copied) */
            CHECK(!memcmp(c + 0x3BF, "\x8B\x86\x48\x06\x00\x00\x85\xC0\xB9\x01\x00\x00\x00\x0F\x44\xC1", 16));
            /* cmp [rsi+0x648], r15d (0) ; jle   to the default damage joint, or the bounds' centre */
            CHECK(!memcmp(c + 0x419, "\x44\x39\xBE\x48\x06\x00\x00\x0F\x8E", 9));
        }
        if (rva[SH_COMBAT_SIG_RADIUS_DAMAGE])
            CHECK(call_in(base, radius_handler, 0x200, rva[SH_COMBAT_SIG_RADIUS_DAMAGE]) != 0);
        /* idEntity StartFX / StopFX: each loads the entity's FX manager (lea rcx,[rbx+0x30]) and calls its start
         * (stop) by condition; StopFX passes "not immediate" (mov byte [rsp+0x20],0) */
        if (rva[SH_COMBAT_SIG_ENT_START_FX]) {
            uint32_t mgr_start = vk ? 0x16EED40u : 0x16EF6C0u;
            CHECK(!memcmp(base + rva[SH_COMBAT_SIG_ENT_START_FX] + 0x3F, "\x48\x8D\x4B\x30", 4));
            CHECK(call_in(base, rva[SH_COMBAT_SIG_ENT_START_FX], 0x68, mgr_start) != 0);
        }
        if (rva[SH_COMBAT_SIG_ENT_STOP_FX]) {
            uint32_t mgr_stop = vk ? 0x16EFE60u : 0x16F07E0u;
            CHECK(!memcmp(base + rva[SH_COMBAT_SIG_ENT_STOP_FX] + 0x32, "\x48\x8D\x4B\x30\xC6\x44\x24\x20\x00", 9));
            CHECK(call_in(base, rva[SH_COMBAT_SIG_ENT_STOP_FX], 0x58, mgr_stop) != 0);
        }
        /* SetPainReaction: mov [rdi+0x5060], esi */
        if (rva[SH_COMBAT_SIG_SET_PAIN])
            CHECK(!memcmp(base + rva[SH_COMBAT_SIG_SET_PAIN] + 0x126, "\x89\xB7\x60\x50\x00\x00", 6));
        /* ResolveBaseDamageDecl: reads aiThreatOverrideDamageDecl at decl + 0x670 (parms + 0x600) */
        if (rva[SH_COMBAT_SIG_RESOLVE_BASE_DAMAGE]) {
            CHECK(SH_COMBAT_DECL_PARMS + SH_COMBAT_PARMS_THREAT == 0x670u);
            CHECK(!memcmp(base + rva[SH_COMBAT_SIG_RESOLVE_BASE_DAMAGE] + 5, "\x48\x8B\x82\x70\x06\x00\x00", 7));
        }
    }

    /* idProjectile::Explode at vtable +0xAA0 */
    {
        uint32_t vt = vtable_of(base, size, image_base, ".?AVidProjectile@@");
        uint32_t explode = vk ? 0xF38240u : 0xF37700u;
        CHECK(vt == (vk ? 0x22DFFB0u : 0x22F9D00u));
        if (vt) CHECK(qword_at(base, vt + SH_COMBAT_PROJ_EXPLODE) == image_base + explode);
    }

    /* idRenderModelDecal vtable slot 8 (AddDecal) & slot 9 (RemoveDecal), idEntityFx slot 68/69 */
    {
        uint32_t dm_vt = vtable_of(base, size, image_base, ".?AVidRenderModelDecal@@");
        uint32_t fx_vt = vtable_of(base, size, image_base, ".?AVidEntityFx@@");
        CHECK(offsetof(sh_script_decal_params, decal_mat) == 0x48u);
        CHECK(offsetof(sh_script_decal_params, lifetime_ms) == 0x5Cu);
        CHECK(offsetof(sh_script_decal_params, depth) == 0x74u);
        CHECK(offsetof(sh_script_decal_params, bake_into_lightmap) == 0x81u);
        CHECK(dm_vt != 0);
        if (dm_vt) {
            CHECK(qword_at(base, dm_vt + 8u * 8u) == image_base + (vk ? 0x15F16C0u : 0x15F2950u));
            CHECK(qword_at(base, dm_vt + 9u * 8u) == image_base + (vk ? 0x15F2270u : 0x15F3620u));
        }
        CHECK(fx_vt != 0);
        if (fx_vt) {
            CHECK(qword_at(base, fx_vt + 68u * 8u) == image_base + (vk ? 0x8336C0u : 0x832830u));
            CHECK(qword_at(base, fx_vt + 69u * 8u) == image_base + (vk ? 0x834770u : 0x8338E0u));
        }
    }

    /* enum tables */
    {
        static const char *const pain[] = {
            "PAIN_NONE", "PAIN_TWITCH", "PAIN_TWITCH_HEAVY", "PAIN_FALTER_LIGHT", "PAIN_INTERRUPT", "PAIN_STUN_LOOP",
            "PAIN_FALTER", "PAIN_PUSHBACK", "PAIN_STUN", "PAIN_STAGGER", "PAIN_STAGGER_VULNERABLE", "PAIN_KNOCKDOWN",
            "PAIN_DEATH", "PAIN_FULL_GIB", "PAIN_MAX"
        };
        static const char *const channels[] = {
            "SND_CHANNEL_ANY", "SND_CHANNEL_VOICE", "SND_CHANNEL_VOICE2", "SND_CHANNEL_BODY", "SND_CHANNEL_BODY2",
            "SND_CHANNEL_BODY3", "SND_CHANNEL_BODY_LOOP", "SND_CHANNEL_WEAPON", "SND_CHANNEL_WEAPON_ALERT",
            "SND_CHANNEL_WEAPON_AMBIENT", "SND_CHANNEL_WEAPON_AMBIENT2", "SND_CHANNEL_WEAPON_LOOP",
            "SND_CHANNEL_WEAPON_CHARGE_LOOP", "SND_CHANNEL_SPECIAL_FIRE_LOOP", "SND_CHANNEL_ITEM", "SND_CHANNEL_ITEM2"
        };
        int count = 0, k, found_cinematic = 0;
        uint32_t t = sh_script_combat_enum_find(base, 0, "PAIN_NONE", "PAIN_TWITCH", "PAIN_", &count);
        CHECK(t == (vk ? 0x34D4C40u : 0x351CAE0u));
        CHECK(count == 15);
        for (k = 0; t && k < 15; k++) {
            char v[8];
            CHECK(!strcmp(name_at(base, image_base, t + k * 0x18), pain[k]));
            sprintf_s(v, sizeof v, "%d", k);
            CHECK(!strcmp(name_at(base, image_base, t + k * 0x18 + 8), v));
            if (k < SH_COMBAT_PAIN_COUNT) CHECK(!strcmp(sh_script_combat_pain_name(k), pain[k]));
        }
        t = sh_script_combat_enum_find(base, 0, "SND_CHANNEL_ANY", "SND_CHANNEL_VOICE", "SND_CHANNEL_", &count);
        CHECK(t != 0 && count >= 16);
        for (k = 0; t && k < 16; k++) {
            char v[8];
            CHECK(!strcmp(name_at(base, image_base, t + k * 0x18), channels[k]));
            sprintf_s(v, sizeof v, "%d", k);
            CHECK(!strcmp(name_at(base, image_base, t + k * 0x18 + 8), v));
            CHECK(sh_script_combat_channel(channels[k] + 12) == k);   /* the name after SND_CHANNEL_ */
        }
        t = sh_script_combat_enum_find(base, 0, "FX_NONE", "FX_EXPLOSIVE_ARMED", "FX_", &count);
        CHECK(t != 0 && count > 500);
        for (k = 0; t && k < count; k++) {
            if (k && !strcmp(name_at(base, image_base, t + k * 0x18 + 8), "0")) break;
            if (!strcmp(name_at(base, image_base, t + k * 0x18), "FX_CINEMATIC_8")) found_cinematic = 1;
        }
        printf("  fxCondition_t: %d conditions\n", k);
        CHECK(k == 577 && found_cinematic);
        /* fxActionType_t: the item types the hard stop rule names */
        t = sh_script_combat_enum_find(base, 0, "FX_LIGHT", "FX_PARTICLE", "FX_", &count);
        CHECK(t != 0 && count > SH_FX_TYPE_SCREEN_OVERLAY);
        if (t) {
            CHECK(!strcmp(name_at(base, image_base, t + SH_FX_TYPE_SOUND * 0x18), "FX_SOUND"));
            CHECK(!strcmp(name_at(base, image_base, t + SH_FX_TYPE_SOUND * 0x18 + 8), "5"));
            CHECK(!strcmp(name_at(base, image_base, t + SH_FX_TYPE_MODEL * 0x18), "FX_MODEL"));
            CHECK(!strcmp(name_at(base, image_base, t + SH_FX_TYPE_LIGHT * 0x18), "FX_LIGHT"));
        }
    }
}

int main(int argc, char **argv)
{
    int i;
    if (argc == 3 && strcmp(argv[1], "--one") == 0) {
        check_image(argv[2]);
        return g_fail;
    }
    if (argc < 2) { printf("script_combat_sigs_test: no images given; skipped\n"); return 0; }
    for (i = 1; i < argc; i++) {
        intptr_t rc;
        fflush(stdout);
        rc = _spawnl(_P_WAIT, argv[0], argv[0], "--one", argv[i], NULL);
        if (rc != 0) { printf("FAIL %s (exit %d)\n", argv[i], (int)rc); g_fail = 1; }
    }
    printf(g_fail ? "script_combat_sigs_test: FAIL\n" : "script_combat_sigs_test: PASS\n");
    return g_fail;
}
