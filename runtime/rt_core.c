/* Guest memory, calls by address and the slow paths of ppc_rt.h. */
#include "ppc_rt.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

uint8_t *rt_mem;
int rt_poll_count = RT_POLL_EVERY;

/* Without the system layer (the recompiler's tests) there is nothing to poll */
__attribute__((weak)) void rt_poll(Ctx *c) { (void)c; rt_poll_count = RT_POLL_EVERY; }

void rt_log(const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    vprintf(format, ap);
    va_end(ap);
    fflush(stdout);
}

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

/* The last function that starts at or before addr; its table and the table's base in *base */
static const RtFunc *find(uint32_t addr, uint32_t *base)
{
    const RtFunc *t = rt_funcs;
    uint32_t lo = 0, hi = rt_func_count;
    *base = 0;
    for (uint32_t i = 0; i < rt_module_count; i++) {
        const RtModule *m = &rt_modules[i];
        if (m->base && addr - m->base < m->code_end) { t = m->funcs; hi = m->func_count; *base = m->base; break; }
    }
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (t[mid].addr <= addr - *base) lo = mid + 1; else hi = mid;
    }
    return lo ? &t[lo - 1] : NULL;
}

/* Guest threads take turns, so these aren't written by two at once */
enum { RECENT = 2048 };
static struct { uint32_t addr; void (*fn)(Ctx *); } recent[RECENT];

void rt_call(Ctx *c, uint32_t addr)
{
    unsigned k = (addr >> 2) % RECENT;
    if (__builtin_expect(recent[k].addr != addr || !addr, 0)) {
        uint32_t base;
        const RtFunc *f = find(addr, &base);
        if (!f || f->addr + base != addr) rt_fault(c, "call to an address without a function", addr);
        recent[k].addr = addr;
        recent[k].fn = f->fn;
    }
    recent[k].fn(c);
}

void rt_module_loaded(uint32_t at)
{
    char name[64];
    uint32_t p = rt_r32(at + 0x10), size = rt_r32(at + 0x14), n = 0;
    for (uint32_t i = 0; i < size && rt_r8(p + i); i++) { /* what follows the last separator */
        char ch = (char)rt_r8(p + i);
        if (ch == '\\' || ch == '/') n = 0;
        else if (n < sizeof name - 1) name[n++] = ch;
    }
    name[n] = 0;
    RtModule *m = NULL;
    for (uint32_t i = 0; i < rt_module_count; i++)
        if (!strcmp(rt_modules[i].name, name)) m = &rt_modules[i];
    memset(recent, 0, sizeof recent);
    rt_log("[module] %s at %08X%s\n", name, at, m ? "" : ": it was not recompiled");
    if (!m) return;
    for (uint32_t i = 0; i < rt_module_count; i++) { /* what was there is gone */
        RtModule *o = &rt_modules[i];
        if (o->base && o->base < at + m->code_end && at < o->base + o->code_end) o->base = 0;
    }
    m->base = at;
}

const char *rt_name(uint32_t addr)
{
    static char text[8][96];
    static unsigned turn;
    char *s = text[turn++ & 7];
    uint32_t base;
    const RtFunc *f = find(addr, &base);
    if (f) snprintf(s, sizeof text[0], "%08X %s+0x%X", addr, f->name, addr - base - f->addr);
    else snprintf(s, sizeof text[0], "%08X", addr);
    return s;
}

void rt_backtrace(uint32_t sp) /* each frame starts with the caller's r1, whose frame keeps the return address */
{
    for (int i = 0; i < 24 && rt_is_ram(sp) && sp >= 0x80000000u && !(sp & 3); i++) {
        sp = rt_r32(sp);
        if (sp < 0x80000000u || !rt_is_ram(sp) || (sp & 3)) break;
        rt_log("    %s\n", rt_name(rt_r32(sp + 4)));
    }
}

void rt_fault(Ctx *c, const char *what, uint32_t addr)
{
    rt_log("[fault] %s: %08X (lr %08X, r1 %08X, r3 %08X)\n", what, addr, c->lr, c->r[1], c->r[3]);
    rt_log("    %s\n", rt_name(c->lr));
    rt_backtrace(c->r[1]);
    exit(70);
}

void rt_unimplemented(Ctx *c, uint32_t pc, uint32_t word)
{
    rt_log("[fault] instruction %08X is not translated\n", word);
    rt_fault(c, "not translated", pc);
}

void rt_syscall(Ctx *c) { (void)c; } /* the SDK's `sc` only orders memory */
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
