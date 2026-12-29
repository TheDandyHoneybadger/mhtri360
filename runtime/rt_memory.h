/* Room for the guest's memory: 64 MB at 0 for MEM1, of which the game has 24, and MEM2's 64 MB at 0x10000000, so that
 * an address needs one mask; and 64 KB at 0x20000000, with the locked cache. Where the hardware's registers would be there
 * are 64 KB too: a write there that the recompiler didn't see coming does no harm, and rt_stray finds it. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#define RT_MEM_PART 0x04000000u
#define RT_MEM2_AT 0x10000000u
#define RT_LOCKED_AT 0x20000000u
#define RT_STRAY_AT 0x0C000000u    /* 0xCC000000, and 0xCD000000 after 16 MB */
#define RT_SMALL_PART 0x10000u
#ifdef MHTRI360_XENON
#include <xsdk/kernel.h>
/* Pages of 64 KB, which the console has from 0x40000000 to 0x7FFFFFFF: with those of 4 KB the CPU would look up a page's
 * place at every other access.
 * An address of the game's reaches 1 GB from here. From 0x40000000 that ends at 0x80000000, where the kernel's and the
 * title's own memory begins, which a title can write to: a pointer gone wrong there may stop the whole console. So the
 * lowest place that can be had is the best. Most of what is in between is nothing, and an access there is left out
 * (rt_trap.c); but the threads' stacks, from 0x70000000, and the GPU's registers, at 0x7FC80000, are still in reach. */
static inline uint8_t *rt_reserve(void)
{
    for (uint32_t at = 0x40000000u; at <= 0x50000000u; at += 0x02000000u) {
        static const struct { uint32_t at, size; } parts[] = {{0, RT_MEM_PART}, {RT_MEM2_AT, RT_MEM_PART}, {RT_LOCKED_AT, RT_SMALL_PART},
                                                              {RT_STRAY_AT, RT_SMALL_PART}, {RT_STRAY_AT + 0x01000000u, RT_SMALL_PART}};
        unsigned n = 0, all = sizeof parts / sizeof *parts;
        for (; n < all; n++) {
            void *p = (void *)(at + parts[n].at);
            uint32_t size = parts[n].size;
            if (NtAllocateVirtualMemory(&p, &size, MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES, PAGE_READWRITE, 0) < 0) break;
        }
        if (n == all) return (uint8_t *)at;
        while (n--) {
            void *p = (void *)(at + parts[n].at);
            uint32_t size = 0;
            NtFreeVirtualMemory(&p, &size, MEM_RELEASE, 0);
        }
    }
    return NULL;
}
#else
#include <sys/mman.h>
static inline uint8_t *rt_reserve(void)
{
    void *m = mmap(NULL, RT_LOCKED_AT + RT_SMALL_PART, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return m == MAP_FAILED ? NULL : m;
}
#endif
