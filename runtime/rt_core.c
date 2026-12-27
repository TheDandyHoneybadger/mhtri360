/* Guest memory, calls by address and the slow paths of ppc_rt.h. */
#include "ppc_rt.h"
#include <stdio.h>
#include <stdlib.h>

uint8_t *rt_mem;
static uint8_t locked_cache[0x4000]; /* 0xE0000000 */
static uint32_t sprs[1024];

int rt_init(void)
{
    if (!rt_mem) rt_mem = calloc(1, RT_MEM_SIZE);
    return rt_mem != NULL;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

int rt_load_image(const char *path)
{
    FILE *f = fopen(path, "rb");
    uint8_t h[8];
    int ok = 0;
    if (!f) return 0;
    while (fread(h, 1, 8, f) == 8) {
        uint32_t addr = be32(h), size = be32(h + 4);
        if (!size) { ok = 1; break; }
        uint32_t limit = (addr & 0x10000000u) ? 0x04000000u : 0x01800000u, off = addr & 0x03FFFFFFu;
        if (!rt_is_ram(addr) || off >= limit || size > limit - off || fread(rt_ptr(addr), 1, size, f) != size) break;
    }
    fclose(f);
    return ok;
}

void rt_call(Ctx *c, uint32_t addr)
{
    uint32_t lo = 0, hi = rt_func_count;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (rt_funcs[mid].addr < addr) lo = mid + 1; else hi = mid;
    }
    if (lo == rt_func_count || rt_funcs[lo].addr != addr) rt_fault(c, "call to an address without a function", addr);
    rt_funcs[lo].fn(c);
}

void rt_fault(Ctx *c, const char *what, uint32_t addr)
{
    fprintf(stderr, "[fault] %s: %08X (lr %08X, r1 %08X, r3 %08X)\n", what, addr, c->lr, c->r[1], c->r[3]);
    exit(70);
}

void rt_unimplemented(Ctx *c, uint32_t pc, uint32_t word)
{
    fprintf(stderr, "[fault] instruction %08X is not translated\n", word);
    rt_fault(c, "not translated", pc);
}

void rt_syscall(Ctx *c) { (void)c; } /* the SDK's `sc` only orders memory */
uint32_t rt_mfspr(Ctx *c, int n) { (void)c; return sprs[n & 1023]; }
void rt_mtspr(Ctx *c, int n, uint32_t v) { (void)c; sprs[n & 1023] = v; }

/* Hardware registers have no implementation yet: the first use of each kind should stop, not go on with zeros. */
static uint8_t *io_ptr(uint32_t addr, int size)
{
    uint32_t off = addr - 0xE0000000u;
    if (off <= sizeof locked_cache - (uint32_t)size) return locked_cache + off;
    fprintf(stderr, "[fault] hardware access at %08X\n", addr);
    exit(71);
}
uint64_t rt_io_read(uint32_t addr, int size)
{
    const uint8_t *p = io_ptr(addr, size);
    uint64_t v = 0;
    while (size--) v = v << 8 | *p++;
    return v;
}
void rt_io_write(uint32_t addr, uint64_t v, int size)
{
    uint8_t *p = io_ptr(addr, size);
    while (size--) { p[size] = (uint8_t)v; v >>= 8; }
}

static int scale_exp(int s) { return s >= 32 ? s - 64 : s; }

double rt_dequantize(uint32_t ea, int type, int scale)
{
    double v;
    switch (type) {
    case 4: v = rt_r8(ea); break;
    case 5: v = rt_r16(ea); break;
    case 6: v = (int8_t)rt_r8(ea); break;
    case 7: v = (int16_t)rt_r16(ea); break;
    default: return rt_f32(rt_r32(ea));
    }
    return ldexp(v, -scale_exp(scale));
}

void rt_quantize(uint32_t ea, double v, int type, int scale)
{
    static const double lo[4] = {0, 0, -128, -32768}, hi[4] = {255, 65535, 127, 32767};
    if (!(type & 4)) { rt_w32(ea, rt_u32(v)); return; }
    double q = ldexp(v, scale_exp(scale));
    int k = type & 3;
    q = q > lo[k] ? q : lo[k];
    q = q < hi[k] ? q : hi[k];
    if (type & 1) rt_w16(ea, (uint16_t)(int32_t)q); else rt_w8(ea, (uint8_t)(int32_t)q);
}
