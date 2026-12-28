/* Room for the guest's memory: 64 MB at 0 for MEM1, of which the game has 24, and MEM2's 64 MB at 0x10000000, so that
 * an address needs one mask. What rt_is_ram lets through is in one of them, whatever the game does. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#define RT_MEM_PART 0x04000000u
#define RT_MEM2_AT 0x10000000u
#ifdef MHTRI360_XENON
#include <xsdk/kernel.h>
/* Pages of 64 KB, which the console has from 0x40000000 to 0x7FFFFFFF: with those of 4 KB the CPU would look up a page's
 * place at every other access. */
static inline uint8_t *rt_reserve(void)
{
    for (uint32_t at = 0x50000000u; at >= 0x40000000u; at -= 0x02000000u) {
        void *one = (void *)at, *two = (void *)(at + RT_MEM2_AT);
        uint32_t size = RT_MEM_PART, size2 = RT_MEM_PART;
        if (NtAllocateVirtualMemory(&one, &size, MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES, PAGE_READWRITE, 0) < 0) continue;
        if (NtAllocateVirtualMemory(&two, &size2, MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES, PAGE_READWRITE, 0) >= 0) return one;
        size = 0;
        NtFreeVirtualMemory(&one, &size, MEM_RELEASE, 0);
    }
    return NULL;
}
#else
#include <sys/mman.h>
static inline uint8_t *rt_reserve(void)
{
    void *m = mmap(NULL, RT_MEM2_AT + RT_MEM_PART, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return m == MAP_FAILED ? NULL : m;
}
#endif
