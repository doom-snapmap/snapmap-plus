#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "script/api/ai/script_wound_spheres.h"

static int failed;
#define CHECK(test) do { if (!(test)) { printf("FAIL line %d: %s\n", __LINE__, #test); failed = 1; } } while (0)

static void put16(uint8_t *p, uint16_t n) { memcpy(p, &n, sizeof n); }
static void put32(uint8_t *p, uint32_t n) { memcpy(p, &n, sizeof n); }

static void contacts(const uint8_t *shape, uint32_t id, int front, int back)
{
    sh_wound_sphere_lease lease;
    const uint8_t *p = sh_wound_sphere_borrow(id, shape, &lease);
    CHECK((uintptr_t)p % 16 == 0);
    CHECK(!memcmp(p + 0xa0, (uint32_t[]){front,back,back,back}, 16));
    CHECK(!memcmp(shape + 0xa0, (uint32_t[]){128,128,128,128}, 16));
    sh_wound_sphere_return(&lease);
}

static HANDLE entered;
static DWORD WINAPI close_actor(LPVOID argument)
{
    SetEvent(entered);
    sh_wound_sphere_remove((uint32_t)(uintptr_t)argument);
    return 0;
}

int main(void)
{
    __declspec(align(16)) uint8_t shape[224] = {0};
    int owner, other, front, rear;
    HANDLE worker;
    sh_wound_sphere_lease lease;
    const uint8_t *borrowed;
    put32(shape, sizeof shape);
    put16(shape + 0x26, 2);
    put16(shape + 0x34, 0xa0);
    put16(shape + 0x36, 0xb0);
    put16(shape + 0x38, 0xc0);
    for (int i = 0; i < 4; ++i) put32(shape + 0xa0 + 4 * i, 128);
    put32(shape + 0xb4, 6);
    memcpy(shape + 0xc0, "front\0rear", 11);
    CHECK(sh_wound_sphere_rule(&owner, 42, &front, "front"));
    CHECK(sh_wound_sphere_rule(&owner, 42, &front, "front"));
    CHECK(sh_wound_sphere_rule(&owner, 42, &rear, "rear"));
    CHECK(sh_wound_sphere_rule(&other, 106, &front, "front"));
    sh_wound_sphere_accept(&other, 42, &front);
    contacts(shape, 42, 128, 128);
    sh_wound_sphere_accept(&owner, 42, &front);
    contacts(shape, 42, 0, 128);
    contacts(shape, 106, 128, 128);
    contacts(shape, 170, 128, 128);
    /* The same address can receive another model. Resolve names from the current geometry. */
    put32(shape + 0xb0, 6);
    put32(shape + 0xb4, 0);
    contacts(shape, 42, 128, 0);
    sh_wound_sphere_accept(&owner, 42, &rear);
    contacts(shape, 42, 0, 0);
    borrowed = sh_wound_sphere_borrow(42, shape, &lease);
    entered = CreateEvent(NULL, TRUE, FALSE, NULL);
    worker = CreateThread(NULL, 0, close_actor, (LPVOID)(uintptr_t)42, 0, NULL);
    CHECK(worker && WaitForSingleObject(entered, 2000) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(worker, 30) == WAIT_TIMEOUT && borrowed[0xa0] == 0);
    sh_wound_sphere_return(&lease);
    CHECK(WaitForSingleObject(worker, 2000) == WAIT_OBJECT_0);
    CloseHandle(worker);
    CloseHandle(entered);
    contacts(shape, 42, 128, 128);
    sh_wound_sphere_accept(&other, 106, &front);
    contacts(shape, 106, 128, 0);
    sh_wound_spheres_close();
    contacts(shape, 106, 128, 128);
    return failed;
}
