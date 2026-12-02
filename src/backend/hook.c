/* Reversible 14-byte absolute detours; callers choose the instruction boundaries. Explicit preparation variants
 * relocate one verified RIP-relative LEA, one RIP-relative 64-bit load, one relative call or one conditional jump. */
#include <windows.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "hook.h"
#include "patch.h"

static void write_absjmp(uint8_t *p, void *dest)
{
    p[0] = 0xFF; p[1] = 0x25;                  /* jmp qword ptr [rip+0] */
    p[2] = p[3] = p[4] = p[5] = 0x00;
    *(uint64_t *)(p + 6) = (uint64_t)dest;     /* the absolute 8-byte target follows inline */
}

/* Records keep the original bytes and callback ownership until unpatch. */
typedef struct patch_record {
    void   *target;            /* engine fn whose prologue we overwrote */
    void   *tramp;             /* the trampoline (also this record's identity key) */
    void   *detour;
    size_t stolen;
    uint8_t original[48];      /* Expected target bytes, separate from relocated code. */
    int    installed;
    sh_patch_handle patch;    /* Includes partial writes and pending protection restoration. */
} patch_record;

/* The table is shared by the bootstrap and the main thread (runtime installs); every public entry point holds
 * g_hook_lock. */
static SRWLOCK      g_hook_lock = SRWLOCK_INIT;
static patch_record *g_patches;
static int          g_patch_capacity;
static int          g_patch_count = 0;   /* high-water count of slots ever used */
static const char  *g_last_failure = "none";

const char *hook_last_failure(void) { return g_last_failure; }

static void trim_records(void)
{
    while (g_patch_count && !g_patches[g_patch_count - 1].tramp && !g_patches[g_patch_count - 1].patch.live)
        --g_patch_count;
    if (!g_patch_count) {
        free(g_patches);
        g_patches = NULL;
        g_patch_capacity = 0;
    }
}

static void *prepare_locked(void *target, void *detour, size_t stolen, size_t offset, int relocation)
{
    uint8_t original[48];
    size_t emitted = stolen;
    size_t jcc_len = 0;         /* a relocated conditional jump's length: 6 near, 2 short */
    uintptr_t rel_target = 0;   /* the absolute target of a relocated call or conditional jump */
    if (!target || !detour || stolen < 14 || stolen > 48) {
        g_last_failure = "bad argument or stolen length outside 14..48";
        return NULL;
    }
    __try { memcpy(original, target, stolen); }
    __except (EXCEPTION_EXECUTE_HANDLER) { g_last_failure = "target unreadable"; return NULL; }
    g_last_failure = "relocation form refused";
    if (relocation == 1) {
        const uint8_t *lea;
        if (offset > stolen - 7) return NULL;
        lea = original + offset;
        if ((lea[0] != 0x48 && lea[0] != 0x4c) || lea[1] != 0x8d ||
            (lea[2] & 0xc7) != 0x05) return NULL;
        emitted += 3;
    } else if (relocation == 3) {
        /* REX.W 8B /r with mod 00, rm 101: mov reg,[rip+disp32]. RSP, RBP, R12 and R13 would need a SIB byte or name
         * RIP again in the rewrite. */
        const uint8_t *load;
        if (offset > stolen - 7) return NULL;
        load = original + offset;
        if ((load[0] != 0x48 && load[0] != 0x4c) || load[1] != 0x8b ||
            (load[2] & 0xc7) != 0x05 || ((load[2] >> 3) & 7) == 4 ||
            ((load[2] >> 3) & 7) == 5) return NULL;
        emitted += 6;
    } else if (relocation == 2) {
        int32_t displacement;
        if (offset > stolen - 5 || original[offset] != 0xe8) return NULL;
        memcpy(&displacement, original + offset + 1, sizeof(displacement));
        rel_target = (uintptr_t)target + offset + 5 + (intptr_t)displacement;
        if (rel_target >= (uintptr_t)target && rel_target < (uintptr_t)target + stolen) return NULL;
        emitted += 11;
    } else if (relocation == 4) {
        /* 0F 8x rel32 (near) or 7x rel8 (short): a conditional jump; its target must lie outside the window */
        if (offset <= stolen - 6 && original[offset] == 0x0f && (original[offset + 1] & 0xf0) == 0x80) {
            int32_t displacement;
            memcpy(&displacement, original + offset + 2, sizeof(displacement));
            rel_target = (uintptr_t)target + offset + 6 + (intptr_t)displacement;
            jcc_len = 6;
        } else if (offset <= stolen - 2 && (original[offset] & 0xf0) == 0x70) {
            rel_target = (uintptr_t)target + offset + 2 + (intptr_t)(int8_t)original[offset + 1];
            jcc_len = 2;
        } else return NULL;
        if (rel_target >= (uintptr_t)target && rel_target < (uintptr_t)target + stolen) return NULL;
        emitted += 16 - jcc_len;
    } else if (relocation == 5) {
        /* 83 3D disp32 imm8: cmp dword ptr [rip+disp32], imm8 (7 bytes -> 15 bytes, preserves all regs & RFLAGS). */
        if (offset > stolen - 7 || original[offset] != 0x83 || original[offset + 1] != 0x3d) return NULL;
        emitted += 8;
    }

    patch_record *rec = NULL;
    for (int i = 0; i < g_patch_count; i++) {
        if (g_patches[i].tramp && g_patches[i].target == target) {
            g_last_failure = "target already owns a trampoline";
            return NULL;
        }
        if (!g_patches[i].patch.live && !g_patches[i].tramp) rec = &g_patches[i];
    }
    if (!rec) {
        if (g_patch_count == g_patch_capacity) {
            size_t capacity = g_patch_capacity ? (size_t)g_patch_capacity * 2 : 32;
            patch_record *grown = capacity <= INT_MAX && capacity <= SIZE_MAX / sizeof *grown
                                ? realloc(g_patches, capacity * sizeof *grown) : NULL;
            if (!grown) {
                g_last_failure = "could not allocate a registration record";
                return NULL;
            }
            g_patches = grown;
            g_patch_capacity = (int)capacity;
        }
        rec = &g_patches[g_patch_count++];
        memset(rec, 0, sizeof *rec);
    }

    uint8_t *tramp = (uint8_t *)VirtualAlloc(NULL, emitted + 14, MEM_COMMIT | MEM_RESERVE,
                                             PAGE_EXECUTE_READWRITE);
    if (!tramp) {
        trim_records();
        g_last_failure = "trampoline allocation failed";
        return NULL;
    }
    if (relocation == 1) {
        const uint8_t *lea = original + offset;
        int32_t displacement;
        uintptr_t address;
        memcpy(&displacement, lea + 3, sizeof(displacement));
        address = (uintptr_t)target + offset + 7 + (intptr_t)displacement;
        memcpy(tramp, original, offset);
        tramp[offset] = (uint8_t)(0x48 | ((lea[0] & 4) ? 1 : 0));
        tramp[offset + 1] = (uint8_t)(0xb8 | ((lea[2] >> 3) & 7));
        memcpy(tramp + offset + 2, &address, sizeof(address));
        memcpy(tramp + offset + 10, original + offset + 7, stolen - offset - 7);
    } else if (relocation == 3) {
        /* mov reg,imm64 (the absolute address), then mov reg,[reg]: same register and value, no scratch register, no
         * flags touched. */
        const uint8_t *load = original + offset;
        int32_t displacement;
        uintptr_t address;
        uint8_t reg = (uint8_t)((load[2] >> 3) & 7), high = (uint8_t)((load[0] & 4) ? 1 : 0);
        memcpy(&displacement, load + 3, sizeof(displacement));
        address = (uintptr_t)target + offset + 7 + (intptr_t)displacement;
        memcpy(tramp, original, offset);
        tramp[offset] = (uint8_t)(0x48 | high);
        tramp[offset + 1] = (uint8_t)(0xb8 | reg);
        memcpy(tramp + offset + 2, &address, sizeof(address));
        tramp[offset + 10] = (uint8_t)(0x48 | (high ? 5 : 0));
        tramp[offset + 11] = 0x8b;
        tramp[offset + 12] = (uint8_t)((reg << 3) | reg);
        memcpy(tramp + offset + 13, original + offset + 7, stolen - offset - 7);
    } else if (relocation == 2) {
        memcpy(tramp, original, offset);
        memcpy(tramp + offset, "\xff\x15\x02\x00\x00\x00\xeb\x08", 8);
        memcpy(tramp + offset + 8, &rel_target, sizeof(rel_target));
        memcpy(tramp + offset + 16, original + offset + 5, stolen - offset - 5);
    } else if (relocation == 4) {
        /* the inverse condition as a short jump over an absolute jump to the target: no register, flags read only */
        uint8_t cond = (uint8_t)(jcc_len == 6 ? original[offset + 1] : original[offset]) & 0x0f;
        memcpy(tramp, original, offset);
        tramp[offset] = (uint8_t)(0x70 | (cond ^ 1));
        tramp[offset + 1] = 14;
        write_absjmp(tramp + offset + 2, (void *)rel_target);
        memcpy(tramp + offset + 16, original + offset + jcc_len, stolen - offset - jcc_len);
    } else if (relocation == 5) {
        /* push rax; mov rax, imm64; cmp dword ptr [rax], imm8; pop rax (pop never touches RFLAGS). */
        const uint8_t *cmp = original + offset;
        int32_t displacement;
        uintptr_t address;
        memcpy(&displacement, cmp + 2, sizeof(displacement));
        address = (uintptr_t)target + offset + 7 + (intptr_t)displacement;
        memcpy(tramp, original, offset);
        tramp[offset + 0] = 0x50; /* push rax */
        tramp[offset + 1] = 0x48; /* mov rax, imm64 */
        tramp[offset + 2] = 0xb8;
        memcpy(tramp + offset + 3, &address, sizeof(address));
        tramp[offset + 11] = 0x83; /* cmp dword ptr [rax], imm8 */
        tramp[offset + 12] = 0x38;
        tramp[offset + 13] = cmp[6];
        tramp[offset + 14] = 0x58; /* pop rax */
        memcpy(tramp + offset + 15, original + offset + 7, stolen - offset - 7);
    } else {
        memcpy(tramp, original, stolen);
    }
    write_absjmp(tramp + emitted, (uint8_t *)target + stolen);
    FlushInstructionCache(GetCurrentProcess(), tramp, emitted + 14);
    rec->target = target;
    rec->tramp  = tramp;
    rec->detour = detour;
    rec->stolen = stolen;
    memcpy(rec->original, original, stolen);
    rec->installed = 0;
    memset(&rec->patch, 0, sizeof rec->patch);
    g_last_failure = "none";
    return tramp;
}

static void *prepare(void *target, void *detour, size_t stolen, size_t offset, int relocation)
{
    void *tramp;
    AcquireSRWLockExclusive(&g_hook_lock);
    tramp = prepare_locked(target, detour, stolen, offset, relocation);
    ReleaseSRWLockExclusive(&g_hook_lock);
    return tramp;
}

void *hook_prepare(void *target, void *detour, size_t stolen)
{
    return prepare(target, detour, stolen, 0, 0);
}

void *hook_prepare_rip_lea(void *target, void *detour, size_t stolen, size_t lea_offset)
{
    if (lea_offset == SIZE_MAX) return NULL;
    return prepare(target, detour, stolen, lea_offset, 1);
}

void *hook_prepare_rip_load(void *target, void *detour, size_t stolen, size_t load_offset)
{
    if (load_offset == SIZE_MAX) return NULL;
    return prepare(target, detour, stolen, load_offset, 3);
}

void *hook_prepare_relative_call(void *target, void *detour, size_t stolen, size_t call_offset)
{
    return prepare(target, detour, stolen, call_offset, 2);
}

void *hook_prepare_relative_jcc(void *target, void *detour, size_t stolen, size_t jcc_offset)
{
    if (jcc_offset == SIZE_MAX) return NULL;
    return prepare(target, detour, stolen, jcc_offset, 4);
}

void *hook_prepare_rip_cmp32(void *target, void *detour, size_t stolen, size_t cmp_offset)
{
    if (cmp_offset == SIZE_MAX) return NULL;
    return prepare(target, detour, stolen, cmp_offset, 5);
}

static patch_record *find_record(void *tramp)
{
    if (!tramp) return NULL;
    for (int i = 0; i < g_patch_count; i++)
        if (g_patches[i].tramp == tramp) return &g_patches[i];
    return NULL;
}

sh_patch_status hook_commit(void *tramp)
{
    sh_patch_status result;
    uint8_t patch[48];
    patch_record *rec;
    AcquireSRWLockExclusive(&g_hook_lock);
    rec = find_record(tramp);
    if (!rec) result = B2_PATCH_REFUSED_BADARG;
    else if (rec->installed) result = B2_PATCH_OK;
    else if (rec->patch.live) result = B2_PATCH_FAIL_ROLLBACK;
    else {
        write_absjmp(patch, rec->detour);
        if (rec->stolen > 14) memset(patch + 14, 0x90, rec->stolen - 14);
        MemoryBarrier(); /* The original callback and detour dependencies precede the target writes. */
        result = code_patch(rec->target, rec->original, patch, rec->stolen, &rec->patch);
        if (result == B2_PATCH_OK) rec->installed = 1;
    }
    ReleaseSRWLockExclusive(&g_hook_lock);
    return result;
}

int hook_is_installed(void *tramp)
{
    patch_record *rec;
    int installed;
    AcquireSRWLockShared(&g_hook_lock);
    rec = find_record(tramp);
    installed = rec && rec->installed;
    ReleaseSRWLockShared(&g_hook_lock);
    return installed;
}

static int revert_record(patch_record *rec)
{
    if (!rec->tramp) return 0;
    rec->installed = 0;
    if (rec->patch.live && code_unpatch(&rec->patch) != B2_PATCH_OK) return 0;
    if (!VirtualFree(rec->tramp, 0, MEM_RELEASE)) return 0;
    rec->tramp = NULL;
    return 1;
}

int hook_unpatch(void *tramp)
{
    int reverted = 0;
    AcquireSRWLockExclusive(&g_hook_lock);
    for (int i = 0; i < g_patch_count; i++) {
        if (g_patches[i].tramp && g_patches[i].tramp == tramp) {
            reverted = revert_record(&g_patches[i]);
            if (reverted) trim_records();
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_hook_lock);
    return reverted;
}

int hook_installed_count(void)
{
    int n = 0;
    AcquireSRWLockShared(&g_hook_lock);
    for (int i = 0; i < g_patch_count; i++) if (g_patches[i].installed) n++;
    ReleaseSRWLockShared(&g_hook_lock);
    return n;
}

#ifdef SH_PATCH_TESTING
int hook_unpatch_all(void)
{
    int n = 0;
    AcquireSRWLockExclusive(&g_hook_lock);
    for (int i = g_patch_count - 1; i >= 0; i--)   /* Walk records in reverse slot order. */
        if (g_patches[i].tramp) n += revert_record(&g_patches[i]);
    trim_records();
    ReleaseSRWLockExclusive(&g_hook_lock);
    return n;
}

int hook_owned_count(void)
{
    int n = 0;
    AcquireSRWLockShared(&g_hook_lock);
    for (int i = 0; i < g_patch_count; i++) if (g_patches[i].tramp) n++;
    ReleaseSRWLockShared(&g_hook_lock);
    return n;
}
#endif
