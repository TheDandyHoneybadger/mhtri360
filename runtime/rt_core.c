/* Guest memory, calls by address and the slow paths of ppc_rt.h. */
#include "ppc_rt.h"
#include "rt_memory.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

uint8_t *rt_mem;
int rt_poll_count = RT_POLL_EVERY;

double rt_io_float(uint32_t a, int size) { uint64_t v = rt_io_read(a, size); return size == 4 ? rt_f32((uint32_t)v) : rt_f64(v); }
void rt_io_write_float(uint32_t a, double v, int size)
{
    if (size == 4 && a - 0xCC008000u < 0x20) rt_fifo_float(v);
    else rt_io_write(a, size == 4 ? rt_u32(v) : rt_u64(v), size);
}

/* Without the system layer (the recompiler's tests) there is nothing to poll */
__attribute__((weak)) void rt_poll(Ctx *c) { (void)c; rt_poll_count = RT_POLL_EVERY; }
__attribute__((weak)) void rt_profile_report(void) {}
__attribute__((weak)) _Noreturn void rt_end(int status) { exit(status); }

void rt_log(const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    vprintf(format, ap);
    va_end(ap);
    fflush(stdout);
}

/* A sleep, however short, takes up to a millisecond on the console, and what threads here wait for is mostly closer */
void rt_rest(uint32_t *since)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    uint32_t now = ((uint32_t)t.tv_sec * 1000000u + (uint32_t)t.tv_nsec / 1000) | 1;
    if (!*since) *since = now;
    if (now - *since < 150) {
#if defined MHTRI360_XENON
        for (int i = 0; i < 8; i++) __asm__ volatile("or 31,31,31"); /* 16 cycles for the core's other thread */
#endif
        return;
    }
    t = (struct timespec){0, 100000};
    nanosleep(&t, NULL);
}

int rt_init(void)
{
    if (!rt_mem) rt_mem = rt_reserve();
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

char *rt_stack_end;
int rt_too_deep(Ctx *c)
{
    static unsigned times;
    if (times++ < 5) rt_log("[wrong] calls too deep: this one is left out. %s\n", rt_name(c->lr));
    return 1;
}

void rt_call(Ctx *c, uint32_t addr)
{
    if (RT_DEEP(c)) { c->r[3] = 0; return; }   /* past its stack the whole console would stop */
    unsigned k = (addr >> 2) % RECENT;
    if (__builtin_expect(recent[k].addr != addr || !addr, 0)) {
        uint32_t base;
        const RtFunc *f = find(addr, &base);
        if (!f || f->addr + base != addr) { rt_wrong_call(c, addr); return; }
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

Ctx *rt_running; /* the guest thread that has the CPU */

/* What the game does wrong, or what this port gets wrong for it: told once for each place, up to a point. The game goes
 * on, with 0 for what it reads: that shows more than stopping would, and often enough nothing depends on it. */
static int tell(const char *what, uint32_t addr)
{
    enum { PLACES = 40 };
    static uint32_t from[PLACES];
    static int places, inside;
    Ctx *c = rt_running;
    if (!c || inside) return 0;
    for (int i = 0; i < places; i++)
        if (from[i] == c->lr) return 0;
    if (places == PLACES) return 0;
    from[places++] = c->lr;
    inside = 1; /* the trace reads memory too */
    rt_log("[wrong] %s %08X; the game goes on. Last call: %s\n", what, addr, rt_name(c->lr));
    for (int i = 0; i < 32; i += 8)
        rt_log("    r%-2d %08X %08X %08X %08X %08X %08X %08X %08X\n", i, c->r[i], c->r[i + 1], c->r[i + 2], c->r[i + 3], c->r[i + 4], c->r[i + 5], c->r[i + 6], c->r[i + 7]);
    rt_backtrace(c->r[1]);
    inside = 0;
    return 1;
}
void rt_wrong_access(uint32_t addr, int write) { tell(write ? "a write at" : "a read at", addr); }

void rt_not_near(uint32_t addr) { tell("the hardware, where the recompiler didn't expect it:", addr); }
/* Writes that went past the hardware's registers; the console's accesses don't look (ppc_rt.h) */
void rt_stray(void)
{
#ifdef MHTRI360_XENON
    static unsigned told;
    for (uint32_t bank = 0; bank < 2; bank++) {
        uint32_t *p = (uint32_t *)(rt_mem + RT_STRAY_AT + bank * 0x01000000u);
        for (uint32_t i = 0; i < RT_SMALL_PART / 4; i++) {
            if (!p[i]) continue;
            if (told++ < 20) rt_log("[wrong] %08X was written to %08X unseen: a draw or a command is lost\n", (unsigned)p[i], (unsigned)(0xCC000000u + bank * 0x01000000u + i * 4));
            p[i] = 0;
        }
    }
#endif
}

void rt_wrong_call(Ctx *c, uint32_t addr)
{
    if (rt_running) tell("a call to", addr); else rt_fault(c, "call to an address without a function", addr);
    c->r[3] = 0;
}

void rt_fault(Ctx *c, const char *what, uint32_t addr)
{
    enum { PLACES = 40 };
    static struct { const char *what; uint32_t addr, lr; } told[PLACES];
    static unsigned n;
    for (unsigned i = 0; i < n; i++) if (told[i].what == what && told[i].addr == addr && told[i].lr == c->lr) return;
    if (n == PLACES) return;
    told[n].what = what; told[n].addr = addr; told[n++].lr = c->lr;
    rt_log("[fault] %s: %08X (lr %08X, r1 %08X, r3 %08X); the game goes on\n", what, addr, c->lr, c->r[1], c->r[3]);
    rt_log("    %s\n", rt_name(c->lr));
    rt_backtrace(c->r[1]);
}

void rt_unimplemented(Ctx *c, uint32_t pc, uint32_t word)
{
    (void)word;                              /* the recompiler's report has it */
    rt_fault(c, "an instruction that isn't translated is left out", pc);
}

void rt_syscall(Ctx *c) { (void)c; } /* the SDK's `sc` only orders memory */
/* Two to the power of a GQR's scale, which is a signed number of six bits, and one over it */
static const double scale_up[64] = {
    0x1p0, 0x1p1, 0x1p2, 0x1p3, 0x1p4, 0x1p5, 0x1p6, 0x1p7, 0x1p8, 0x1p9, 0x1p10, 0x1p11, 0x1p12, 0x1p13, 0x1p14,
    0x1p15, 0x1p16, 0x1p17, 0x1p18, 0x1p19, 0x1p20, 0x1p21, 0x1p22, 0x1p23, 0x1p24, 0x1p25, 0x1p26, 0x1p27, 0x1p28,
    0x1p29, 0x1p30, 0x1p31, 0x1p-32, 0x1p-31, 0x1p-30, 0x1p-29, 0x1p-28, 0x1p-27, 0x1p-26, 0x1p-25, 0x1p-24,
    0x1p-23, 0x1p-22, 0x1p-21, 0x1p-20, 0x1p-19, 0x1p-18, 0x1p-17, 0x1p-16, 0x1p-15, 0x1p-14, 0x1p-13, 0x1p-12,
    0x1p-11, 0x1p-10, 0x1p-9, 0x1p-8, 0x1p-7, 0x1p-6, 0x1p-5, 0x1p-4, 0x1p-3, 0x1p-2, 0x1p-1};
static const double scale_down[64] = {
    0x1p0, 0x1p-1, 0x1p-2, 0x1p-3, 0x1p-4, 0x1p-5, 0x1p-6, 0x1p-7, 0x1p-8, 0x1p-9, 0x1p-10, 0x1p-11, 0x1p-12,
    0x1p-13, 0x1p-14, 0x1p-15, 0x1p-16, 0x1p-17, 0x1p-18, 0x1p-19, 0x1p-20, 0x1p-21, 0x1p-22, 0x1p-23, 0x1p-24,
    0x1p-25, 0x1p-26, 0x1p-27, 0x1p-28, 0x1p-29, 0x1p-30, 0x1p-31, 0x1p32, 0x1p31, 0x1p30, 0x1p29, 0x1p28, 0x1p27,
    0x1p26, 0x1p25, 0x1p24, 0x1p23, 0x1p22, 0x1p21, 0x1p20, 0x1p19, 0x1p18, 0x1p17, 0x1p16, 0x1p15, 0x1p14, 0x1p13,
    0x1p12, 0x1p11, 0x1p10, 0x1p9, 0x1p8, 0x1p7, 0x1p6, 0x1p5, 0x1p4, 0x1p3, 0x1p2, 0x1p1};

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
    return v * scale_down[scale & 63];
}

void rt_quantize(uint32_t ea, double v, int type, int scale)
{
    static const double lo[4] = {0, 0, -128, -32768}, hi[4] = {255, 65535, 127, 32767};
    if (!(type & 4)) { rt_w32(ea, rt_u32(v)); return; }
    double q = v * scale_up[scale & 63];
    int k = type & 3;
    q = q > lo[k] ? q : lo[k];
    q = q < hi[k] ? q : hi[k];
    if (type & 1) rt_w16(ea, (uint16_t)(int32_t)q); else rt_w8(ea, (uint8_t)(int32_t)q);
}
