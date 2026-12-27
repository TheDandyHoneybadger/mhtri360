/* Time and hardware registers.
 * Registers are plain storage, apart from the few that code waits on. The first use of each is in the log. */
#include "rt_sys.h"
#include <stdlib.h>
#include <time.h>

#define UNIX_TO_2000 946684800ull
#define RETRACE_TICKS (TB_HZ * 1001 / 60000)

static uint8_t locked_cache[0x4000];  /* 0xE0000000 */
static uint8_t regs[2][0x10000];      /* 0xCC000000 and 0xCD000000 (or its mirror at 0xCD800000) */
static uint8_t seen[2][0x10000 / 32];
static uint32_t sprs[1024];
static uint64_t dec_at = ~0ull, next_retrace;
static int pe_pending;
static uint8_t fifo_last;
uint32_t rt_retraces;

uint64_t rt_time_base(void) /* ticks since 2000: the game's clock gives the real date */
{
    static uint64_t start, base;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    uint64_t now = (uint64_t)t.tv_sec * TB_HZ + (uint64_t)t.tv_nsec * (TB_HZ / 10000) / 100000;
    if (!base) {
        uint64_t unix_now = (uint64_t)time(NULL);
        start = now;
        base = (unix_now > UNIX_TO_2000 ? unix_now - UNIX_TO_2000 : 1) * TB_HZ;
    }
    return base + (now - start);
}

uint32_t rt_mfspr(Ctx *c, int n)
{
    (void)c;
    switch (n) {
    case 268: return (uint32_t)rt_time_base();
    case 269: return (uint32_t)(rt_time_base() >> 32);
    case 22: return dec_at == ~0ull ? 0x7FFFFFFFu : (uint32_t)(dec_at - rt_time_base());
    case 287: return 0x00087102u; /* PVR: Broadway */
    default: return sprs[n & 1023];
    }
}

void rt_mtspr(Ctx *c, int n, uint32_t v)
{
    (void)c;
    sprs[n & 1023] = v;
    if (n == 22) dec_at = rt_time_base() + v;
}

int rt_dec_due(void)
{
    if (rt_time_base() < dec_at) return 0;
    dec_at = ~0ull;
    return 1;
}

static uint32_t get(int bank, uint32_t off, int size)
{
    uint32_t v = 0;
    while (size--) v = v << 8 | regs[bank][off++ & 0xFFFF];
    return v;
}
static void put(int bank, uint32_t off, uint64_t v, int size)
{
    while (size--) { regs[bank][(off + size) & 0xFFFF] = (uint8_t)v; v >>= 8; }
}

int rt_vi_due(void)
{
    uint64_t now = rt_time_base();
    if (!next_retrace) next_retrace = now + RETRACE_TICKS;
    if (now < next_retrace) return 0;
    next_retrace += RETRACE_TICKS;
    if (next_retrace < now) next_retrace = now + RETRACE_TICKS; /* the host fell behind: no burst of retraces */
    rt_retraces++;
    int any = 0;
    for (uint32_t r = 0x2030; r <= 0x203C; r += 4) /* four display interrupts: bit 12 enables, bit 15 says it fired */
        if (get(0, r, 2) & 0x1000) { put(0, r, get(0, r, 2) | 0x8000, 2); any = 1; }
    return any;
}

int rt_pe_due(void) { int p = pe_pending; pe_pending = 0; return p; }

static uint8_t *cache_ptr(uint32_t addr, int size)
{
    uint32_t off = addr - 0xE0000000u;
    return off <= sizeof locked_cache - (uint32_t)size ? locked_cache + off : NULL;
}

static int bank_of(uint32_t addr, int write)
{
    uint32_t top = addr >> 16;
    int bank = top == 0xCC00 ? 0 : top == 0xCD00 || top == 0xCD80 ? 1 : -1;
    if (bank < 0) {
        rt_log("[fault] %s at %08X, which is neither memory nor a known register\n", write ? "write" : "read", addr);
        exit(71);
    }
    uint32_t w = (addr & 0xFFFF) >> 2;
    if (!(seen[bank][w >> 3] & (1 << (w & 7)))) {
        seen[bank][w >> 3] |= (uint8_t)(1 << (w & 7));
        rt_log("[hw] first %s of %08X\n", write ? "write" : "read", addr);
    }
    return bank;
}

uint64_t rt_io_read(uint32_t addr, int size)
{
    uint8_t *p = cache_ptr(addr, size);
    uint64_t v = 0;
    if (p) {
        while (size--) v = v << 8 | *p++;
        return v;
    }
    int bank = bank_of(addr, 0);
    uint32_t off = addr & 0xFFFF;
    if (size == 8) return (uint64_t)get(bank, off, 4) << 32 | get(bank, off + 4, 4);
    if (!bank && off == 0x202C) { /* the line being drawn */
        uint64_t left = next_retrace - rt_time_base();
        return left > RETRACE_TICKS ? 1 : 1 + (RETRACE_TICKS - left) * 524 / RETRACE_TICKS;
    }
    if (!bank && off == 0x3000) return get(bank, off, size) | 0x10000u; /* the reset button isn't held */
    if (!bank && off == 0x5000) return 0;                               /* the DSP has taken the last mail */
    if (bank && off == 0x6C08) return (uint32_t)(rt_time_base() * 48000 / TB_HZ); /* audio samples played */
    return get(bank, off, size);
}

void rt_io_write(uint32_t addr, uint64_t v, int size)
{
    uint8_t *p = cache_ptr(addr, size);
    if (p) {
        while (size--) { p[size] = (uint8_t)v; v >>= 8; }
        return;
    }
    int bank = bank_of(addr, 1);
    uint32_t off = addr & 0xFFFF;
    if (!bank && off == 0x8000) {
        /* The graphics FIFO. Until there is a GPU, only the end of the frame is noticed (BP register 0x45, bit 1),
         * so that a wait for it ends. */
        if (size == 4 && fifo_last == 0x61 && (v & 0xFF000002u) == 0x45000002u) pe_pending = 1;
        fifo_last = size == 1 ? (uint8_t)v : 0;
        return;
    }
    if (!bank && off == 0x500A) /* DSP control: writing 1 clears an interrupt; reset ends at once */
        v = (v & ~0xA9ull & 0xFFFF) | (get(0, off, 2) & ~v & 0xA8);
    if (bank && off >= 0x6800 && off < 0x683C && (off - 0x6800) % 0x14 == 0x0C) v &= ~1ull; /* EXI transfers end at once */
    if (bank && off == 0x6434) v &= ~1ull;                                                 /* and serial ones */
    put(bank, off, v, size);
}
