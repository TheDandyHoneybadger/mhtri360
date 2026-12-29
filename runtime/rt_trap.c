/* What the console's CPU refuses: an address with nothing there, a float at one that isn't a multiple of four. Without a
 * handler the console stops, and the log doesn't say why. Here the instruction is done by hand, or left out, the log
 * tells where it was, and the game goes on; what can't go on ends the title, and the console is back in its menu.
 *
 * How the kernel calls a handler, and where the registers are: xsdk's docs/HARDWARE.md, "How the kernel hands a title its
 * faults". Xenia doesn't do any of this, and doesn't check a float's address. */
#include "rt_trap.h"
#include <string.h>

static uint32_t get(const uint8_t *p, int n) { uint32_t v = 0; while (n--) v = v << 8 | *p++; return v; }
static void put(uint8_t *p, uint32_t v, int n) { while (n--) { p[n] = (uint8_t)v; v >>= 8; } }

/* A load or store: how it is written, by its opcode */
typedef struct { uint8_t bytes, store, fp, update, sign, turned, many; } Kind;
static int kind_of(uint32_t w, Kind *k)
{
    static const Kind d_form[24] = { /* from 32 */
        {.bytes = 4}, {.bytes = 4, .update = 1}, {.bytes = 1}, {.bytes = 1, .update = 1},
        {.bytes = 4, .store = 1}, {.bytes = 4, .store = 1, .update = 1}, {.bytes = 1, .store = 1}, {.bytes = 1, .store = 1, .update = 1},
        {.bytes = 2}, {.bytes = 2, .update = 1}, {.bytes = 2, .sign = 1}, {.bytes = 2, .sign = 1, .update = 1},
        {.bytes = 2, .store = 1}, {.bytes = 2, .store = 1, .update = 1}, {.bytes = 4, .many = 1}, {.bytes = 4, .store = 1, .many = 1},
        {.bytes = 4, .fp = 1}, {.bytes = 4, .fp = 1, .update = 1}, {.bytes = 8, .fp = 1}, {.bytes = 8, .fp = 1, .update = 1},
        {.bytes = 4, .store = 1, .fp = 1}, {.bytes = 4, .store = 1, .fp = 1, .update = 1}, {.bytes = 8, .store = 1, .fp = 1}, {.bytes = 8, .store = 1, .fp = 1, .update = 1}};
    static const struct { uint16_t op; Kind k; } x_form[] = {
        {23, {.bytes = 4}}, {55, {.bytes = 4, .update = 1}}, {87, {.bytes = 1}}, {119, {.bytes = 1, .update = 1}},
        {279, {.bytes = 2}}, {311, {.bytes = 2, .update = 1}}, {343, {.bytes = 2, .sign = 1}}, {375, {.bytes = 2, .sign = 1, .update = 1}},
        {151, {.bytes = 4, .store = 1}}, {183, {.bytes = 4, .store = 1, .update = 1}}, {215, {.bytes = 1, .store = 1}}, {247, {.bytes = 1, .store = 1, .update = 1}},
        {407, {.bytes = 2, .store = 1}}, {439, {.bytes = 2, .store = 1, .update = 1}},
        {534, {.bytes = 4, .turned = 1}}, {790, {.bytes = 2, .turned = 1}}, {662, {.bytes = 4, .store = 1, .turned = 1}}, {918, {.bytes = 2, .store = 1, .turned = 1}},
        {535, {.bytes = 4, .fp = 1}}, {567, {.bytes = 4, .fp = 1, .update = 1}}, {599, {.bytes = 8, .fp = 1}}, {631, {.bytes = 8, .fp = 1, .update = 1}},
        {663, {.bytes = 4, .store = 1, .fp = 1}}, {695, {.bytes = 4, .store = 1, .fp = 1, .update = 1}},
        {727, {.bytes = 8, .store = 1, .fp = 1}}, {759, {.bytes = 8, .store = 1, .fp = 1, .update = 1}}, {983, {.bytes = 4, .store = 1, .fp = 2}},
        {21, {.bytes = 8}}, {53, {.bytes = 8, .update = 1}}, {149, {.bytes = 8, .store = 1}}, {181, {.bytes = 8, .store = 1, .update = 1}}};
    uint32_t op = w >> 26;
    if (op >= 32 && op < 56) { *k = d_form[op - 32]; return 1; }
    if ((op == 58 && (w & 3) < 2) || (op == 62 && (w & 3) < 2)) { *k = (Kind){.bytes = 8, .store = op == 62, .update = w & 1}; return 1; }
    if (op == 31) for (unsigned i = 0; i < sizeof x_form / sizeof *x_form; i++) if (x_form[i].op == (w >> 1 & 1023)) { *k = x_form[i].k; return 1; }
    return 0;
}

int rt_trap_step(uint8_t *context, uint32_t w, uint32_t code)
{
#define GPR(n) (context + 0x18 + 8 * (n))
#define FPR(n) (context + 0x128 + 8 * (n))
    Kind k;
    uint32_t op = w >> 26, t = w >> 21 & 31, a = w >> 16 & 31, at;
    if (code != TRAP_ACCESS && code != TRAP_CROOKED) return 0;
    if (!kind_of(w, &k)) { /* a vector, or a cache line: left out, when there is nothing at the address */
        uint32_t x = w >> 1 & 1023;
        return code == TRAP_ACCESS && (op == 4 || (op == 31 && (x == 7 || x == 39 || x == 71 || x == 103 || x == 135 || x == 167 || x == 199 || x == 231 ||
               x == 359 || x == 487 || x == 519 || x == 551 || x == 647 || x == 679 || x == 86 || x == 54 || x == 982 || x == 1014 || x == 20 || x == 150)));
    }
    at = a ? get(GPR(a) + 4, 4) : 0;
    at += op == 31 ? get(GPR(w >> 11 & 31) + 4, 4) : (uint32_t)(int32_t)(int16_t)(op == 58 || op == 62 ? w & 0xFFFC : w & 0xFFFF);
    int none = code == TRAP_ACCESS;
    for (uint32_t r = t, p = at; r < 32; r++, p += 4) {
        uint8_t v[8] = {0}, *host = (uint8_t *)(uintptr_t)p;
        if (!k.store) {
            if (!none) memcpy(v, host, k.bytes);
            if (k.turned) for (int i = 0; i < k.bytes / 2; i++) { uint8_t b = v[i]; v[i] = v[k.bytes - 1 - i]; v[k.bytes - 1 - i] = b; }
            if (k.fp) {
                union { double d; uint64_t u; } d = {0};
                union { float f; uint32_t u; } f;
                f.u = get(v, 4);
                if (k.bytes == 4) d.d = f.f;
                else d.u = (uint64_t)f.u << 32 | get(v + 4, 4);
                put(FPR(r), (uint32_t)(d.u >> 32), 4);
                put(FPR(r) + 4, (uint32_t)d.u, 4);
            } else if (k.bytes == 8) memcpy(GPR(r), v, 8);
            else {
                uint32_t u = get(v, k.bytes);
                if (k.sign) u = (uint32_t)(int32_t)(int16_t)u;
                put(GPR(r), k.sign && u >> 31 ? 0xFFFFFFFFu : 0, 4);
                put(GPR(r) + 4, u, 4);
            }
        } else if (!none) {
            if (k.fp == 1 && k.bytes == 4) {
                union { double d; uint64_t u; } d;
                union { float f; uint32_t u; } f;
                d.u = (uint64_t)get(FPR(r), 4) << 32 | get(FPR(r) + 4, 4);
                f.f = (float)d.d;
                put(v, f.u, 4);
            } else memcpy(v, (k.fp ? FPR(r) : GPR(r)) + 8 - k.bytes, k.bytes);
            if (k.turned) for (int i = 0; i < k.bytes / 2; i++) { uint8_t b = v[i]; v[i] = v[k.bytes - 1 - i]; v[k.bytes - 1 - i] = b; }
            memcpy(host, v, k.bytes);
        }
        if (!k.many) break;
    }
    if (k.update && a) { put(GPR(a), 0, 4); put(GPR(a) + 4, at, 4); }
    return 1;
}

#ifdef MHTRI360_XENON
#include "gx.h"
#include <stdarg.h>
#include <stdio.h>
#include <xsdk/kernel.h>
#include <xsdk/log.h>

static uint32_t taken; /* the log's file is only one thread's at a time here; another that traps meanwhile isn't told of */
static uint32_t trapped, strange, told, from[32];

/* The recompiled function that has a host address, and how far in */
static const char *place(uint32_t host, char *text, size_t size)
{
    const RtFunc *best = NULL;
    for (uint32_t m = 0; m <= rt_module_count; m++) {
        const RtFunc *f = m ? rt_modules[m - 1].funcs : rt_funcs;
        uint32_t n = m ? rt_modules[m - 1].func_count : rt_func_count;
        for (uint32_t i = 0; i < n; i++)
            if ((uint32_t)(uintptr_t)f[i].fn <= host && (!best || f[i].fn > best->fn)) best = &f[i];
    }
    uint32_t in = best ? host - (uint32_t)(uintptr_t)best->fn : 0;
    if (best && in < 0x8000) snprintf(text, size, "%08X %s+0x%X", (unsigned)host, best->name, (unsigned)in);
    else snprintf(text, size, "%08X", (unsigned)host);
    return text;
}

static void tell(const uint8_t *context, uint32_t code, uint32_t pc, uint32_t w, uint32_t write, uint32_t at)
{
    char text[128];
    xsdk_log_write("[trap] %s %08X: instruction %08X in %s", code == TRAP_CROOKED ? "a float across words at" : code != TRAP_ACCESS ? "not an instruction," :
                   write ? "a write where nothing is," : "a read where nothing is,", (unsigned)at, (unsigned)w, place(pc, text, sizeof text));
    for (int i = 0; i < 32; i += 8)
        xsdk_log_write("    r%-2d %08X %08X %08X %08X %08X %08X %08X %08X", i, (unsigned)get(GPR(i) + 4, 4), (unsigned)get(GPR(i + 1) + 4, 4),
                       (unsigned)get(GPR(i + 2) + 4, 4), (unsigned)get(GPR(i + 3) + 4, 4), (unsigned)get(GPR(i + 4) + 4, 4),
                       (unsigned)get(GPR(i + 5) + 4, 4), (unsigned)get(GPR(i + 6) + 4, 4), (unsigned)get(GPR(i + 7) + 4, 4));
    xsdk_log_write("    lr %s; the game's memory is at %08X", place(get(context + 0xC, 4), text, sizeof text), (unsigned)(uintptr_t)rt_mem);
    uint32_t frame = get(GPR(1) + 4, 4);
    for (int i = 0; i < 16 && !(frame & 3) && MmIsAddressValid((void *)(uintptr_t)frame); i++) {
        uint32_t next = *(volatile uint32_t *)(uintptr_t)frame;
        if (next <= frame || next - frame > 0x100000 || (next & 3) || !MmIsAddressValid((void *)(uintptr_t)(next + 4))) break;
        frame = next;
        xsdk_log_write("    %s", place(*(volatile uint32_t *)(uintptr_t)(frame + 4), text, sizeof text));
    }
    if (rt_running) xsdk_log_write("    the game's last call: %s", rt_name(rt_running->lr));
}

static int is_code(uint32_t at) { return !(at & 3) && at >= 0x82000000u && at < 0x90000000u && MmIsAddressValid((void *)(uintptr_t)at); }

static int32_t handler(uint32_t *both)
{
    const uint32_t *record = (const uint32_t *)(uintptr_t)both[0];
    uint8_t *context = (uint8_t *)(uintptr_t)both[1];
    uint32_t code = record[0], pc = get(context + 8, 4), back = get(context + 0xC, 4), next = pc + 4, w = 0;
    uint32_t write = record[4] == 2 ? record[5] : 0, at = record[4] == 2 ? record[6] : record[4] ? record[5] : 0;
    if (code == 0x80000003) return 0; /* a breakpoint is a debugger's */
    int there = is_code(pc);
    if (there) w = *(const volatile uint32_t *)(uintptr_t)pc;
    int on = there && rt_trap_step(context, w, code);
    __atomic_add_fetch(&trapped, 1, __ATOMIC_RELAXED);
    if (!on && __atomic_add_fetch(&strange, 1, __ATOMIC_RELAXED) <= 1000) { /* anything else is left out too, unless it goes on and on */
        if (there) on = 1;
        else if (code == TRAP_ACCESS && is_code(back) && !MmIsAddressValid((void *)(uintptr_t)(pc & ~3u))) { /* a call to where nothing is: it answers 0 */
            put(GPR(3), 0, 4);
            put(GPR(3) + 4, 0, 4);
            next = back;
            on = 1;
        }
    }
    if (!__atomic_exchange_n(&taken, 1, __ATOMIC_ACQUIRE)) {
        int known = 0;
        for (uint32_t i = 0; i < told; i++) known |= from[i] == pc;
        if (!on || (!known && told < sizeof from / sizeof *from)) {
            if (on) from[told++] = pc;
            tell(context, code, pc, w, write, at);
        }
        if (!on) xsdk_log_write("[trap] code %08X: the title can't go on, and ends", (unsigned)code);
        __atomic_store_n(&taken, 0, __ATOMIC_RELEASE);
    }
    if (!on) { (void)gpu_stop(2000); XamLoaderTerminateTitle(); return 0; } /* no command is to be half written then: see rt_watch.c */
    put(context + 8, next, 4);
    return -1;
}

void rt_trap_start(void)
{
    enum { SET_HANDLER = 0x36D }; /* RtlSetVectoredExceptionHandler; xsdk's probe gave it the handler as both arguments */
    HANDLE kernel = 0;
    void *set = NULL;
    if (XexGetModuleHandle("xboxkrnl.exe", &kernel) || XexGetProcedureAddress(kernel, SET_HANDLER, &set) < 0 || !set) {
        xsdk_log_write("[trap] no handler: the kernel doesn't have the call");
        return;
    }
    uint32_t mine = (uint32_t)(uintptr_t)handler;
    ((uint32_t (*)(uint32_t, uint32_t))set)(mine, mine);
}
void rt_trap_report(void) { if (trapped) xsdk_log_write("[trap] %u so far", (unsigned)trapped); }
#else
void rt_trap_start(void) {}
void rt_trap_report(void) {}
#endif
