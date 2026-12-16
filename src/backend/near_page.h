/* One read-write page within rel32 reach of an instruction, for the product
 * data or relay code an engine instruction is repointed at (nav_play.c,
 * object_entry.c, world_area_cell.c). */
#ifndef SH_NEAR_PAGE_H
#define SH_NEAR_PAGE_H
#include <windows.h>
#include <stdint.h>

#define SH_NEAR_PAGE_BYTES 4096u

/* Whether every byte of [page, page + SH_NEAR_PAGE_BYTES) is a rel32 away from `from`. */
static int sh_near_page_reaches(uintptr_t from, uintptr_t page)
{
    intptr_t lo = (intptr_t)page - (intptr_t)from;
    intptr_t hi = (intptr_t)(page + SH_NEAR_PAGE_BYTES) - (intptr_t)from;
    return lo >= INT32_MIN && hi <= INT32_MAX;
}

/* Commits the nearest free read-write slot that `from` (the end of the rel32 instruction) reaches; release
 * with VirtualFree(page, 0, MEM_RELEASE). NULL when none within reach is free. */
static void *sh_near_page_alloc(uintptr_t from)
{
    SYSTEM_INFO info;
    uintptr_t step, center, delta;
    GetSystemInfo(&info);
    step = info.dwAllocationGranularity;
    center = from & ~(step - 1);
    for (delta = step; delta < 0x80000000u; delta += step) {
        uintptr_t candidates[2] = { center >= delta ? center - delta : 0, center + delta };
        int i;
        for (i = 0; i < 2; i++) {
            MEMORY_BASIC_INFORMATION mbi;
            uintptr_t a = candidates[i];
            void *page;
            if (!a || a < (uintptr_t)info.lpMinimumApplicationAddress ||
                a > (uintptr_t)info.lpMaximumApplicationAddress || !sh_near_page_reaches(from, a))
                continue;
            if (!VirtualQuery((void *)a, &mbi, sizeof mbi) || mbi.State != MEM_FREE) continue;
            page = VirtualAlloc((void *)a, SH_NEAR_PAGE_BYTES, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            if (page) return page;
        }
    }
    return NULL;
}

/* Leaf relays preserve the call frame. The find-site relay passes its live R14 instance record as the fourth
 * argument, the placement-name relay its R13 record; the load relay leaves all four arguments intact. */
static inline void *sh_near_call_relay(uintptr_t call,void *handler,int instance)
{
    /* The patched CALL's rel32 is relative to its end, call + 5. */
    unsigned char *relay=(unsigned char*)sh_near_page_alloc(call+5);DWORD old;int at=0;
    if(!relay)return NULL;
    if(instance==1){relay[at++]=0x4d;relay[at++]=0x8b;relay[at++]=0xce;}
    if(instance==2){relay[at++]=0x48;relay[at++]=0x8b;relay[at++]=0xcb;}
    if(instance==3){relay[at++]=0x4d;relay[at++]=0x8b;relay[at++]=0xcd;}
    relay[at++]=0xff;relay[at++]=0x25;
    memset(relay+at,0,4);at+=4;memcpy(relay+at,&handler,8);at+=8;
    if(!VirtualProtect(relay,SH_NEAR_PAGE_BYTES,PAGE_EXECUTE_READ,&old)){
        VirtualFree(relay,0,MEM_RELEASE);return NULL;}
    FlushInstructionCache(GetCurrentProcess(),relay,at);return relay;
}

#endif
