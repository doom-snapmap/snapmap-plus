/* Offline two-phase hook publication, execution, and failed-restoration checks. */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "hook.h"

void backend_log(const char *line) { (void)line; }

#define STOLEN 16
typedef int (*scratch_fn)(int, volatile int *);
static const unsigned char ORIG_CODE[] = {
    0xC7,0x02,0x01,0,0,0, /* mov dword [rdx], 1 */
    0x8B,0xC1,            /* mov eax, ecx */
    0x03,0xC0,            /* add eax, eax */
    0x48,0x87,0xC0,0x48,0x87,0xC0, /* two position-independent nops */
    0x90,0x90,0xC3
};
static int failures, observed_writes;
static scratch_fn published_original;

#define CHECK(expr) do { if (!(expr)) { \
    printf("line %d: %s\n", __LINE__, #expr); failures++; } } while (0)

static int detour(int value, volatile int *tag)
{
    return published_original(value, tag) + 1000;
}

static void before_target_write(void *target)
{
    volatile int tag = 0;
    (void)target;
    observed_writes++;
    CHECK(published_original != NULL);
    if (published_original) {
        CHECK(published_original(9, &tag) == 18 && tag == 1);
        CHECK(detour(9, &tag) == 1018);
    }
}

static uintptr_t (*lea_original)(void);
static uintptr_t lea_detour(void) { return lea_original() + 1; }

static void rip_lea_preserves_addresses(void)
{
    const unsigned registers[] = {0, 1, 2, 8, 9, 10, 11};
    unsigned char original[18], *code;
    size_t i;
    int sign, before = hook_owned_count();
    code = VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    CHECK(code != NULL); if (!code) return;
    for (i = 0; i < sizeof(registers) / sizeof(registers[0]); ++i) {
        unsigned reg = registers[i];
        for (sign = -1; sign <= 1; sign += 2) {
            int32_t displacement = sign * 8;
            uintptr_t expected = (uintptr_t)(code + 14) + displacement;
            memset(original, 0x90, sizeof(original));
            original[7] = (unsigned char)(reg >= 8 ? 0x4c : 0x48);
            original[8] = 0x8d; original[9] = (unsigned char)(5 | ((reg & 7) << 3));
            memcpy(original + 10, &displacement, 4);
            original[14] = original[7]; original[15] = 0x89;
            original[16] = (unsigned char)(0xc0 | ((reg & 7) << 3)); original[17] = 0xc3;
            memcpy(code, original, sizeof(original));
            FlushInstructionCache(GetCurrentProcess(), code, 64);
            CHECK(((uintptr_t (*)(void))code)() == expected);
            CHECK(!hook_prepare_rip_lea(code, lea_detour, 14, SIZE_MAX));
            CHECK(!hook_prepare_rip_lea(code, lea_detour, 14, 8));
            CHECK(!hook_prepare_rip_lea(code, lea_detour, 14, 0));
            lea_original = (uintptr_t (*)(void))hook_prepare_rip_lea(code, lea_detour, 14, 7);
            CHECK(lea_original != NULL);
            if (!lea_original) continue;
            CHECK(lea_original() == expected);
            CHECK(!memcmp(code, original, sizeof(original)));
            CHECK(hook_commit((void *)lea_original) == B2_PATCH_OK);
            CHECK(((uintptr_t (*)(void))code)() == expected + 1);
            CHECK(hook_unpatch((void *)lea_original)); lea_original = NULL;
            CHECK(!memcmp(code, original, sizeof(original)));
        }
    }
    CHECK(hook_owned_count() == before);
    VirtualFree(code, 0, MEM_RELEASE);
}

static uint64_t (*load_original)(void);
static uint64_t load_detour(void) { return load_original() + 1; }

/* A RIP-relative 64-bit load inside the window (the security-cookie read at
 * the head of many engine functions) reads the same qword from the trampoline;
 * destinations that cannot be rewritten without SIB or RIP forms are refused. */
static void rip_load_preserves_values(void)
{
    const unsigned registers[] = {0, 1, 2, 8, 9, 10, 11};   /* volatile: the scratch code clobbers them */
    const unsigned refused[] = {4, 5, 12, 13};
    unsigned char original[18], *code;
    size_t i;
    int sign, before = hook_owned_count();
    code = VirtualAlloc(NULL, 128, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    CHECK(code != NULL); if (!code) return;
    for (i = 0; i < sizeof(registers) / sizeof(registers[0]) + sizeof(refused) / sizeof(refused[0]); ++i) {
        int refuse = i >= sizeof(registers) / sizeof(registers[0]);
        unsigned reg = refuse ? refused[i - sizeof(registers) / sizeof(registers[0])] : registers[i];
        for (sign = -1; sign <= 1; sign += 2) {
            unsigned char *slot = sign < 0 ? code + 64 : code + 96;
            uint64_t value = 0x1122334455667700ull + reg * 2 + (sign > 0);
            int32_t displacement = (int32_t)(slot - (code + 14));
            if (sign < 0) {   /* a negative displacement: put the code after the slot */
                slot = code; value ^= 0xff; displacement = (int32_t)(slot - (code + 16 + 14));
            }
            memset(code, 0xcc, 128);
            memcpy(slot, &value, 8);
            memset(original, 0x90, sizeof(original));
            original[7] = (unsigned char)(reg >= 8 ? 0x4c : 0x48);
            original[8] = 0x8b; original[9] = (unsigned char)(5 | ((reg & 7) << 3));
            memcpy(original + 10, &displacement, 4);
            original[14] = (unsigned char)(reg >= 8 ? 0x4c : 0x48); original[15] = 0x89;
            original[16] = (unsigned char)(0xc0 | ((reg & 7) << 3)); original[17] = 0xc3;
            {
                unsigned char *fn = sign < 0 ? code + 16 : code;
                memcpy(fn, original, sizeof(original));
                FlushInstructionCache(GetCurrentProcess(), code, 128);
                if (refuse) {
                    CHECK(!hook_prepare_rip_load(fn, load_detour, 14, 7));
                    continue;
                }
                CHECK(((uint64_t (*)(void))fn)() == value);
                CHECK(!hook_prepare_rip_load(fn, load_detour, 14, SIZE_MAX));
                CHECK(!hook_prepare_rip_load(fn, load_detour, 14, 8));
                CHECK(!hook_prepare_rip_load(fn, load_detour, 14, 0));
                load_original = (uint64_t (*)(void))hook_prepare_rip_load(fn, load_detour, 14, 7);
                CHECK(load_original != NULL);
                if (!load_original) continue;
                CHECK(load_original() == value);
                CHECK(!memcmp(fn, original, sizeof(original)));
                CHECK(hook_commit((void *)load_original) == B2_PATCH_OK);
                CHECK(((uint64_t (*)(void))fn)() == value + 1);
                CHECK(hook_unpatch((void *)load_original)); load_original = NULL;
                CHECK(!memcmp(fn, original, sizeof(original)));
            }
        }
    }
    /* An LEA is not a load. */
    memset(original, 0x90, sizeof(original));
    memcpy(original + 7, "\x48\x8d\x05\x00\x00\x00\x00\xc3", 8);
    memcpy(code, original, sizeof(original));
    CHECK(!hook_prepare_rip_load(code, load_detour, 14, 7));
    CHECK(hook_owned_count() == before);
    VirtualFree(code, 0, MEM_RELEASE);
}

static void relative_call_preserves_execution(void)
{
    unsigned char *page = VirtualAlloc(NULL, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    unsigned char original[32];
    int baseline = hook_owned_count();
    CHECK(page != NULL); if (!page) return;
    /* Caller has an aligned stack and normal shadow space. The callee observes
     * the incoming volatile registers, writes through RDX, and returns in RAX. */
    for (int direction = -1; direction <= 1; direction += 2) {
        unsigned char *code = page + (direction < 0 ? 128 : 0);
        unsigned char *callee = page + (direction < 0 ? 0 : 128);
        int32_t displacement = (int32_t)(callee - (code + 12));
        volatile int tag = 0;
        memset(original, 0x90, sizeof(original));
        memcpy(original, "\x48\x83\xec\x28\x8b\xc1\x90\xe8", 8);
        memcpy(original + 8, &displacement, 4);
        memcpy(original + 16, "\x48\x83\xc4\x28\xc3", 5);
        memcpy(callee, "\x89\x0a\x03\xc1\xc3", 5);
        memcpy(code, original, sizeof(original));
        FlushInstructionCache(GetCurrentProcess(), page, 256);
        CHECK(((scratch_fn)code)(21, &tag) == 42 && tag == 21);
        CHECK(!hook_prepare_relative_call(code, detour, 16, SIZE_MAX));
        CHECK(!hook_prepare_relative_call(code, detour, 16, 12));
        CHECK(!hook_prepare_relative_call(code, detour, 16, 6));
        published_original = (scratch_fn)hook_prepare_relative_call(code, detour, 16, 7);
        CHECK(published_original != NULL);
        if (published_original) {
            CHECK(!memcmp(code, original, sizeof(original)));
            CHECK(published_original(37, &tag) == 74 && tag == 37);
            CHECK(hook_commit((void *)published_original) == B2_PATCH_OK);
            CHECK(((scratch_fn)code)(21, &tag) == 1042 && tag == 21);
            CHECK(hook_unpatch((void *)published_original)); published_original = NULL;
            CHECK(!memcmp(code, original, sizeof(original)));
        }
        displacement = -5; memcpy(code + 8, &displacement, 4);
        CHECK(!hook_prepare_relative_call(code, detour, 16, 7));
    }
    CHECK(hook_owned_count() == baseline);
    VirtualFree(page, 0, MEM_RELEASE);
}

/* A prologue that opens with a null test (test ecx,ecx; jz rel32) keeps both of its paths through the trampoline:
 * the taken jump reaches the original target and the fall-through runs the rest of the window. */
static void relative_jcc_preserves_both_paths(void)
{
    unsigned char *page = VirtualAlloc(NULL, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    unsigned char original[24];
    int baseline = hook_owned_count();
    CHECK(page != NULL); if (!page) return;
    for (int direction = -1; direction <= 1; direction += 2) {
        unsigned char *code = page + (direction < 0 ? 128 : 0);
        unsigned char *taken = page + (direction < 0 ? 0 : 128);
        int32_t displacement = (int32_t)(taken - (code + 8));
        volatile int tag = 0;
        memset(original, 0x90, sizeof(original));
        memcpy(original, "\x85\xc9\x0f\x84", 4);               /* test ecx,ecx; jz rel32 */
        memcpy(original + 4, &displacement, 4);
        memcpy(original + 8, "\x8b\xc1\x03\xc0\x48\x87\xc0\x90\xc3", 9);   /* mov eax,ecx; add eax,eax; nop; nop; ret */
        memcpy(taken, "\xb8\xf9\xff\xff\xff\xc3", 6);         /* mov eax,-7; ret */
        memcpy(code, original, sizeof(original));
        FlushInstructionCache(GetCurrentProcess(), page, 256);
        CHECK(((scratch_fn)code)(21, &tag) == 42 && ((scratch_fn)code)(0, &tag) == -7);
        CHECK(!hook_prepare_relative_jcc(code, detour, 16, SIZE_MAX));
        CHECK(!hook_prepare_relative_jcc(code, detour, 16, 0));    /* not a conditional jump */
        CHECK(!hook_prepare_relative_jcc(code, detour, 16, 12));   /* past the window */
        published_original = (scratch_fn)hook_prepare_relative_jcc(code, detour, 16, 2);
        CHECK(published_original != NULL);
        if (published_original) {
            CHECK(!memcmp(code, original, sizeof(original)));
            CHECK(published_original(37, &tag) == 74 && published_original(0, &tag) == -7);
            CHECK(hook_commit((void *)published_original) == B2_PATCH_OK);
            CHECK(((scratch_fn)code)(21, &tag) == 1042 && ((scratch_fn)code)(0, &tag) == 993);
            CHECK(hook_unpatch((void *)published_original)); published_original = NULL;
            CHECK(!memcmp(code, original, sizeof(original)));
        }
        displacement = 4; memcpy(code + 4, &displacement, 4);       /* a jump into the window */
        CHECK(!hook_prepare_relative_jcc(code, detour, 16, 2));
    }
    CHECK(hook_owned_count() == baseline);
    VirtualFree(page, 0, MEM_RELEASE);
}

/* The short form (test ecx,ecx; jz rel8), as a prologue that opens with a bit test and a short branch: both
 * paths survive the trampoline, whichever side of the window the branch lands on. */
static void relative_short_jcc_preserves_both_paths(void)
{
    unsigned char *page = VirtualAlloc(NULL, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    unsigned char original[24];
    int baseline = hook_owned_count();
    CHECK(page != NULL); if (!page) return;
    for (int direction = -1; direction <= 1; direction += 2) {
        unsigned char *code = page + (direction < 0 ? 128 : 32);
        unsigned char *taken = direction < 0 ? page + 64 : page + 96;
        volatile int tag = 0;
        memset(original, 0x90, sizeof(original));
        memcpy(original, "\x85\xc9\x74", 3);                   /* test ecx,ecx; jz rel8 */
        original[3] = (unsigned char)(int8_t)(taken - (code + 4));
        memcpy(original + 4, "\x8b\xc1\x03\xc0\x48\x87\xc0\x90\xc3", 9);   /* mov eax,ecx; add eax,eax; nop; nop; ret */
        memcpy(taken, "\xb8\xf9\xff\xff\xff\xc3", 6);         /* mov eax,-7; ret */
        memcpy(code, original, sizeof(original));
        FlushInstructionCache(GetCurrentProcess(), page, 256);
        CHECK(((scratch_fn)code)(21, &tag) == 42 && ((scratch_fn)code)(0, &tag) == -7);
        CHECK(!hook_prepare_relative_jcc(code, detour, 16, 0));    /* not a conditional jump */
        published_original = (scratch_fn)hook_prepare_relative_jcc(code, detour, 16, 2);
        CHECK(published_original != NULL);
        if (published_original) {
            CHECK(!memcmp(code, original, sizeof(original)));
            CHECK(published_original(37, &tag) == 74 && published_original(0, &tag) == -7);
            CHECK(hook_commit((void *)published_original) == B2_PATCH_OK);
            CHECK(((scratch_fn)code)(21, &tag) == 1042 && ((scratch_fn)code)(0, &tag) == 993);
            CHECK(hook_unpatch((void *)published_original)); published_original = NULL;
            CHECK(!memcmp(code, original, sizeof(original)));
        }
        code[3] = 2;                                           /* a jump into the window */
        CHECK(!hook_prepare_relative_jcc(code, detour, 16, 2));
    }
    CHECK(hook_owned_count() == baseline);
    VirtualFree(page, 0, MEM_RELEASE);
}

/* RIP-relative 32-bit immediate compare (83 3D disp32 00: cmp dword ptr [rip+disp32], 0), as in
 * idHands::ShouldPlayIntroBringup: both ZF==1 and ZF==0 paths must survive the trampoline with all
 * registers and RFLAGS preserved. */
static void rip_cmp32_preserves_flags_and_registers(void)
{
    unsigned char *page = VirtualAlloc(NULL, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    unsigned char *code = page + 32;
    int32_t *flag = (int32_t *)(page + 192);
    unsigned char original[32];
    int baseline = hook_owned_count();
    volatile int tag = 0;
    CHECK(page != NULL); if (!page) return;
    /* Prologue: 48 89 74 24 10 (5) + 57 (1) + 48 83 EC 20 (4) + 83 3D disp32 00 (7) = 17 bytes.
     * Followed by: 74 06 (jz +6) + B8 63 00 00 00 (mov eax,99) + EB 04 (jmp +4) + 8B C1 (mov eax,ecx) + 03 C0 (add eax,eax)
     * + 48 83 C4 20 (4) + 5F (1) + C3 (1). */
    memcpy(original, "\x48\x89\x74\x24\x10\x57\x48\x83\xec\x20\x83\x3d", 12);
    {
        int32_t disp = (int32_t)((unsigned char *)flag - (code + 17));
        memcpy(original + 12, &disp, 4);
    }
    original[16] = 0x00;
    memcpy(original + 17, "\x74\x07\xb8\x63\x00\x00\x00\xeb\x04\x8b\xc1\x03\xc0\x48\x83\xc4\x20\x5f\xc3", 19);
    memcpy(code, original, 36);
    FlushInstructionCache(GetCurrentProcess(), page, 256);

    *flag = 0;
    CHECK(((scratch_fn)code)(21, &tag) == 42);
    *flag = 1;
    CHECK(((scratch_fn)code)(21, &tag) == 99);

    CHECK(!hook_prepare_rip_cmp32(code, detour, 17, 0)); /* not 83 3D */
    published_original = (scratch_fn)hook_prepare_rip_cmp32(code, detour, 17, 10);
    CHECK(published_original != NULL);
    if (published_original) {
        CHECK(!memcmp(code, original, 36));
        *flag = 0;
        CHECK(published_original(21, &tag) == 42);
        *flag = 1;
        CHECK(published_original(21, &tag) == 99);
        CHECK(hook_commit((void *)published_original) == B2_PATCH_OK);
        *flag = 0;
        CHECK(((scratch_fn)code)(21, &tag) == 1042);
        *flag = 1;
        CHECK(((scratch_fn)code)(21, &tag) == 1099);
        CHECK(hook_unpatch((void *)published_original)); published_original = NULL;
        CHECK(!memcmp(code, original, 36));
    }
    CHECK(hook_owned_count() == baseline);
    VirtualFree(page, 0, MEM_RELEASE);
}

static void record_growth(void)
{
    enum { count = 260 };
    unsigned char targets[count][STOLEN] = {0};
    void *owned[count] = {0};
    int baseline = hook_owned_count();

    for (int i = 0; i < count; ++i) {
        owned[i] = hook_prepare(targets[i], detour, STOLEN);
        if (!owned[i]) {
            CHECK(owned[i] != NULL);
            break;
        }
    }
    CHECK(hook_owned_count() == baseline + count);
    CHECK(hook_prepare(targets[0], detour, STOLEN) == NULL);
    CHECK(hook_owned_count() == baseline + count);
    for (int i = 0; i < count; i += 2)
        if (owned[i]) CHECK(hook_unpatch(owned[i]));
    for (int i = 0; i < count; i += 2)
        owned[i] = hook_prepare(targets[i], detour, STOLEN);
    CHECK(hook_owned_count() == baseline + count);
    for (int i = 0; i < count; ++i)
        if (owned[i]) CHECK(hook_unpatch(owned[i]));
    CHECK(hook_owned_count() == baseline);
}

int main(void)
{
    rip_lea_preserves_addresses();
    rip_load_preserves_values();
    relative_call_preserves_execution();
    relative_jcc_preserves_both_paths();
    relative_short_jcc_preserves_both_paths();
    rip_cmp32_preserves_flags_and_registers();
    unsigned char *code = VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    scratch_fn target = (scratch_fn)code;
    volatile int tag = 0;
    int baseline = hook_owned_count();
    if (!code) return 1;
    memcpy(code, ORIG_CODE, sizeof ORIG_CODE);
    FlushInstructionCache(GetCurrentProcess(), code, 64);
    CHECK(target(21, &tag) == 42 && tag == 1);
    CHECK(hook_commit(NULL) == B2_PATCH_REFUSED_BADARG);

    /* Preparation leaves the target untouched; the callback is published before commit. */
    published_original = (scratch_fn)hook_prepare(code, detour, STOLEN);
    CHECK(published_original && hook_owned_count() == baseline + 1);
    CHECK(!hook_is_installed((void *)published_original));
    CHECK(!memcmp(code, ORIG_CODE, sizeof ORIG_CODE));
    CHECK(target(7, &tag) == 14);
    CHECK(hook_prepare(code, detour, STOLEN) == NULL);
    sh_patch_test_observe_write(before_target_write);
    CHECK(hook_commit((void *)published_original) == B2_PATCH_OK);
    CHECK(observed_writes == 1 && hook_is_installed((void *)published_original));
    record_growth();
    CHECK(hook_is_installed((void *)published_original));
    CHECK(target(7, &tag) == 1014);

    /* Failed removal is not an installed state. Its live detour can still call through. */
    sh_patch_test_faults(1, 0, 0);
    CHECK(!hook_unpatch((void *)published_original));
    CHECK(!hook_is_installed((void *)published_original));
    CHECK(hook_owned_count() == baseline + 1 && target(7, &tag) == 1014);
    CHECK(hook_commit((void *)published_original) == B2_PATCH_FAIL_ROLLBACK);
    sh_patch_test_faults(2, 0, 0);
    CHECK(!hook_unpatch((void *)published_original));
    CHECK(hook_owned_count() == baseline + 1 && target(7, &tag) == 14);
    CHECK(published_original(9, &tag) == 18);
    sh_patch_test_faults(0, 0, 0);
    CHECK(hook_unpatch((void *)published_original));
    published_original = NULL;
    CHECK(hook_owned_count() == baseline && hook_installed_count() == 0);

    /* Commit refusal retains the prepared callback and permits a safe retry. */
    published_original = (scratch_fn)hook_prepare(code, detour, STOLEN);
    sh_patch_test_faults(1, 0, 0);
    CHECK(hook_commit((void *)published_original) == B2_PATCH_FAIL_PROTECT);
    CHECK(published_original(9, &tag) == 18 && target(7, &tag) == 14);
    CHECK(hook_owned_count() == baseline + 1 && !hook_is_installed((void *)published_original));
    sh_patch_test_faults(0, 0, 0);
    CHECK(hook_commit((void *)published_original) == B2_PATCH_OK);
    CHECK(target(7, &tag) == 1014);
    CHECK(hook_unpatch((void *)published_original));
    published_original = NULL;

    /* A partial write can roll back completely without discarding caller ownership. */
    published_original = (scratch_fn)hook_prepare(code, detour, STOLEN);
    sh_patch_test_faults(0, 1, 8);
    CHECK(hook_commit((void *)published_original) == B2_PATCH_FAIL_SEH);
    CHECK(!memcmp(code, ORIG_CODE, sizeof ORIG_CODE));
    CHECK(hook_owned_count() == baseline + 1 && !hook_is_installed((void *)published_original));
    CHECK(hook_unpatch((void *)published_original));
    published_original = NULL;

    /* Failed commit plus failed rollback leaves a reachable detour with a callable original. */
    published_original = (scratch_fn)hook_prepare(code, detour, STOLEN);
    sh_patch_test_faults(2 | 4, 0, 0);
    CHECK(hook_commit((void *)published_original) == B2_PATCH_FAIL_ROLLBACK);
    CHECK(!hook_is_installed((void *)published_original));
    CHECK(hook_owned_count() == baseline + 1 && target(7, &tag) == 1014);
    CHECK(published_original(9, &tag) == 18);
    CHECK(hook_commit((void *)published_original) == B2_PATCH_FAIL_ROLLBACK);
    CHECK(hook_prepare(code, detour, STOLEN) == NULL);
    sh_patch_test_faults(0, 0, 0);
    CHECK(hook_unpatch((void *)published_original));
    published_original = NULL;
    CHECK(hook_owned_count() == baseline && !memcmp(code, ORIG_CODE, sizeof ORIG_CODE));

    /* Recheck the prepared bytes at commit, then reuse the released slot. */
    published_original = (scratch_fn)hook_prepare(code, detour, STOLEN);
    code[0] ^= 1;
    CHECK(hook_commit((void *)published_original) == B2_PATCH_REFUSED_VERIFY);
    CHECK(code[0] == (ORIG_CODE[0] ^ 1));
    CHECK(hook_unpatch((void *)published_original));
    published_original = NULL;
    code[0] = ORIG_CODE[0];
    for (int i = 0; i < 80; i++) {
        void *prepared = hook_prepare(code, detour, STOLEN);
        CHECK(prepared != NULL);
        CHECK(hook_unpatch(prepared));
    }
    CHECK(hook_owned_count() == baseline && hook_unpatch_all() == 0);
    sh_patch_test_observe_write(NULL);
    VirtualFree(code, 0, MEM_RELEASE);
    printf("hook_test: %d failures\n", failures);
    return failures ? 1 : 0;
}
