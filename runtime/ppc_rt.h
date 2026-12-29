/* State and instruction semantics of the guest CPU (Broadway) for the recompiled code. */
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

/* The host is a PowerPC too. The console's compiler has only the first of these names, Linux's has both. */
#if defined __PPC__ || defined __powerpc__
#define RT_PPC 1
#elif defined MHTRI360_XENON
#error "the console's compiler doesn't say that it is for a PowerPC"
#endif

typedef union { double d; uint64_t u; } Fpr;

typedef struct Ctx {
    uint32_t r[32];
    Fpr f[32];       /* FPRs, and ps0 of the paired singles */
    Fpr ps1[32];
    uint32_t lr, ctr, msr, fpscr;
    uint32_t gqr[8];
    uint8_t cr[8];   /* LT 8, GT 4, EQ 2, SO 1 */
    uint8_t ca, so, ov, xer_count;
} Ctx;

typedef struct { uint32_t addr; void (*fn)(Ctx *); const char *name; } RtFunc;
extern const RtFunc rt_funcs[];
extern const uint32_t rt_func_count, rt_entry;

/* The parts of the game that it loads from the disc: addresses in funcs are offsets, base is 0 until one is loaded */
typedef struct { const char *name; const RtFunc *funcs; uint32_t func_count, code_end, base; } RtModule;
extern RtModule rt_modules[];
extern const uint32_t rt_module_count;
void rt_module_loaded(uint32_t at); /* the game placed a module there, its header's offsets already addresses */

#define RT_SIGN 0x8000000000000000ull
/* On every backward branch and write to the MSR: every so often, a look at the clock and at pending interrupts */
extern int rt_poll_count;
void rt_poll(Ctx *c);
#define RT_POLL_EVERY 256
/* In the game's code the count is in a local, polls, of the functions that have loops */
#define RT_LOOP(c) do { if (__builtin_expect(--polls < 0, 0)) { rt_poll(c); polls = rt_poll_count; } } while (0)
#define RT_LOOPS_END() do { if (polls < rt_poll_count) rt_poll_count = polls; } while (0)
/* Registers of the guest live in a function's own copy, l; these few stay in c, but for the instructions about them */
static inline void rt_in(Ctx *l, const Ctx *c) { l->so = c->so; l->ov = c->ov; l->xer_count = c->xer_count; l->fpscr = c->fpscr; }
static inline void rt_out(const Ctx *l, Ctx *c) { c->so = l->so; c->ov = l->ov; c->xer_count = l->xer_count; c->fpscr = l->fpscr; }

int rt_init(void);
const char *rt_name(uint32_t addr); /* "function+0x10", in a buffer reused every eighth call */
void rt_backtrace(uint32_t sp);
void rt_profile_report(void);
void rt_stray(void);
/* The game's matrix routines, on addresses (rt_math.c) */
void rt_mtx_concat(uint32_t a, uint32_t b, uint32_t ab);
void rt_mtx_concat_array(uint32_t a, uint32_t from, uint32_t to, uint32_t n);
void rt_mtx_copy(uint32_t from, uint32_t to);
/* The C library's square root: as exact as the game's own, which works out a bit at a time */
static inline double rt_sqrt(double x)
{
    if (x < 0) return __builtin_nan("");
#ifdef MHTRI360_XENON
    __asm__("fsqrt %0,%1" : "=d"(x) : "d"(x));
    return x;
#else
    return __builtin_sqrt(x);
#endif
}
static inline double rt_sqrtf(double x) { return (double)(float)rt_sqrt(x); }
int rt_load_image(const char *path);
void rt_log(const char *format, ...) __attribute__((format(printf, 1, 2)));
void rt_call(Ctx *c, uint32_t addr);
void rt_fault(Ctx *c, const char *what, uint32_t addr);  /* logs it; the game goes on */
extern char *rt_stack_end;                  /* where the running guest thread's host stack is nearly at its end */
int rt_too_deep(Ctx *c);                    /* logs it; 1 */
#define RT_DEEP(c) (__builtin_expect((char *)__builtin_frame_address(0) < rt_stack_end, 0) && rt_too_deep(c))
void rt_wrong_call(Ctx *c, uint32_t addr);  /* logs it, and answers 0 */
extern Ctx *rt_running;
void rt_unimplemented(Ctx *c, uint32_t pc, uint32_t word);
void rt_syscall(Ctx *c);
uint32_t rt_mfspr(Ctx *c, int n);
void rt_mtspr(Ctx *c, int n, uint32_t v);

/* ---- memory ----
 * MEM1 (24 MB, 0x80000000) and MEM2 (64 MB, 0x90000000), cached or not, as far from each other as on the Wii (rt_memory.h).
 * The locked cache (16 KB, 0xE0000000) is memory too. The hardware's registers, at 0xCC/0xCD, have a bit of 0x0C000000 set
 * and go to rt_io_*. */
#ifdef RT_GENERATED /* the game's code: set before it starts, so one look is enough for a function */
extern uint8_t *const rt_mem;
#else
extern uint8_t *rt_mem;
#endif
uint64_t rt_io_read(uint32_t addr, int size);
void rt_io_write(uint32_t addr, uint64_t v, int size);

static inline int rt_is_ram(uint32_t a) { return !(a & 0x2C000000u); }
static inline int rt_is_io(uint32_t a) { return (a & 0x0C000000u) != 0; }
/* Whether size bytes from a are all in MEM1 or all in MEM2 */
static inline int rt_range(uint32_t a, uint32_t size)
{
    uint32_t top = a & 0x10000000u ? 0x04000000u : 0x01800000u, off = a & 0x0FFFFFFFu;
    return rt_is_ram(a) && off < top && size <= top - off;
}
static inline uint8_t *rt_ptr(uint32_t a) { return rt_mem + (a & 0x3FFFFFFFu); }
/* The same d bytes from b: accesses through one register share all but the last addition, which the instruction does */
static inline uint8_t *rt_at(uint32_t b, uint32_t d) { return rt_mem + (b & 0x3FFFFFFFu) + (int32_t)d; }

static inline uint16_t rt_swap16(uint16_t v) { return __builtin_bswap16(v); }
static inline uint32_t rt_swap32(uint32_t v) { return __builtin_bswap32(v); }
static inline uint64_t rt_swap64(uint64_t v) { return __builtin_bswap64(v); }
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define RT_BE(n, v) (v)
#else
#define RT_BE(n, v) rt_swap##n(v)
#endif
/* The game never means an address under 0x80000000: it is a null pointer's, which would stop a Wii. Not checked on the
 * console, where every access counts. */
void rt_wrong_access(uint32_t addr, int write);
#ifdef MHTRI360_XENON
#define RT_CHECK(a, write) ((void)0)
#else
#define RT_CHECK(a, write) do { if (__builtin_expect(!((a) >> 31), 0)) rt_wrong_access(a, write); } while (0)
#endif
/* An access that the recompiler takes to be to memory, as nothing in its function speaks of the hardware: so it is made at
 * once on the console, and looked at here. */
#if defined MHTRI360_XENON || defined RT_PLAIN
#define RT_NEAR(a, write) ((void)0)
#else
void rt_not_near(uint32_t addr);
#define RT_NEAR(a, write) do { if (__builtin_expect(rt_is_io(a), 0)) rt_not_near(a); RT_CHECK(a, write); } while (0)
#endif
/* The graphics FIFO, when the compiler sees that the address is its */
void rt_fifo8(uint32_t v);
void rt_fifo16(uint32_t v);
void rt_fifo32(uint32_t v);
void rt_fifo_float(double v);
#define RT_IS_FIFO(a) (__builtin_constant_p(a) && (a) == 0xCC008000u)
/* Its ring in the host's memory (gx_fifo.c). at: where the next byte goes; until end nothing but the store is to do;
 * last: the last byte, if that was all that was written, as a word after 0x61 can be a mark that someone waits for. */
enum { RT_RING = 1 << 20, RT_FLOATS = 32 };
typedef struct { uint32_t at, end, last, floats; } RtRing;
extern RtRing rt_ring;
extern uint8_t rt_ring_bytes[RT_RING];
/* Floats wait here for their place in the ring, which is at any byte: the console's CPU stores a float at a multiple of
 * four only, or stops, and to go through an integer it would have to wait for what it has just stored. */
extern struct RtFloatAt { uint8_t v[4]; uint32_t at; } rt_ring_floats[RT_FLOATS];
/* In the game's code itself, where the ring's state stays in registers from one store to the next: read back from where
 * it was just written, it would stop the console's CPU each time. */
static inline int rt_ring_free(uint32_t at) { return __builtin_expect((int32_t)(rt_ring.end - at) > 0, 1); }
static inline void rt_ring_put8(uint32_t v)
{
    uint32_t at = rt_ring.at;
    if (!rt_ring_free(at)) { rt_fifo8(v); return; }
    rt_ring_bytes[at & (RT_RING - 1)] = (uint8_t)v;
    rt_ring.at = at + 1;
    rt_ring.last = v & 0xFF;
}
static inline void rt_ring_put16(uint32_t v)
{
    uint32_t at = rt_ring.at;
    uint16_t x = RT_BE(16, (uint16_t)v);
    if (!rt_ring_free(at)) { rt_fifo16(v); return; }
    memcpy(rt_ring_bytes + (at & (RT_RING - 1)), &x, 2);
    rt_ring.at = at + 2;
    rt_ring.last = 0;
}
static inline void rt_ring_put32(uint32_t v)
{
    uint32_t at = rt_ring.at, x = RT_BE(32, v);
    if (!rt_ring_free(at) || (rt_ring.last == 0x61 && (v >> 24) - 0x45 <= 4)) { rt_fifo32(v); return; }
    memcpy(rt_ring_bytes + (at & (RT_RING - 1)), &x, 4);
    rt_ring.at = at + 4;
    rt_ring.last = 0;
}
#ifdef RT_GENERATED
#define rt_fifo8 rt_ring_put8
#define rt_fifo16 rt_ring_put16
#define rt_fifo32 rt_ring_put32
#endif
static inline void rt_fifo64(uint64_t v) { rt_fifo32((uint32_t)(v >> 32)); rt_fifo32((uint32_t)v); }
#define RT_ACCESS(n) \
    static inline uint##n##_t rt_r##n(uint32_t a) { \
        if (__builtin_expect(rt_is_io(a), 0)) return (uint##n##_t)rt_io_read(a, n / 8); \
        RT_CHECK(a, 0); uint##n##_t v; memcpy(&v, rt_ptr(a), sizeof v); return RT_BE(n, v); } \
    static inline void rt_w##n(uint32_t a, uint##n##_t v) { \
        if (RT_IS_FIFO(a)) { rt_fifo##n(v); return; } \
        if (__builtin_expect(rt_is_io(a), 0)) { rt_io_write(a, v, n / 8); return; } \
        RT_CHECK(a, 1); v = RT_BE(n, v); memcpy(rt_ptr(a), &v, sizeof v); } \
    static inline uint##n##_t rt_rn##n(uint32_t b, uint32_t d) { RT_NEAR(b + d, 0); uint##n##_t v; memcpy(&v, rt_at(b, d), sizeof v); return RT_BE(n, v); } \
    static inline void rt_wn##n(uint32_t b, uint32_t d, uint##n##_t v) { RT_NEAR(b + d, 1); v = RT_BE(n, v); memcpy(rt_at(b, d), &v, sizeof v); }
static inline uint8_t rt_swap8(uint8_t v) { return v; }
RT_ACCESS(8) RT_ACCESS(16) RT_ACCESS(32) RT_ACCESS(64)

/* What the game's linker wrote into a module's instruction */
static inline uint32_t rt_mem_word(uint32_t a) { uint32_t v; memcpy(&v, rt_ptr(a), 4); return RT_BE(32, v); }
static inline uint32_t rt_linked(uint32_t w) { return (uint32_t)(int32_t)(int16_t)w; }
static inline uint32_t rt_small_data(const Ctx *c, uint32_t w) { uint32_t a = w >> 16 & 31; return (a ? c->r[a] : 0) + rt_linked(w); }
static inline uint32_t rt_branch_target(uint32_t w, uint32_t pc)
{
    uint32_t d = (uint32_t)((int32_t)((w & 0x03FFFFFCu) << 6) >> 6);
    return w & 2 ? d : pc + d;
}

static inline void rt_dcbz(uint32_t a)
{
    a &= ~31u;
    if (!rt_is_io(a)) memset(rt_ptr(a), 0, 32);
    else for (int i = 0; i < 32; i += 8) rt_io_write(a + i, 0, 8);
}

/* ---- integers ---- */
static inline uint32_t rt_rotl(uint32_t v, uint32_t n) { return v << n | v >> (-n & 31); }
static inline uint32_t rt_slw(uint32_t v, uint32_t n) { return n & 32 ? 0 : v << (n & 31); }
static inline uint32_t rt_srw(uint32_t v, uint32_t n) { return n & 32 ? 0 : v >> (n & 31); }
static inline uint32_t rt_cntlzw(uint32_t v) { return v ? (uint32_t)__builtin_clz(v) : 32; }
static inline uint32_t rt_sraw(Ctx *c, uint32_t v, uint32_t n)
{
    int32_t s = (int32_t)v;
    if (n & 32) { c->ca = s < 0; return (uint32_t)(s >> 31); }
    n &= 31;
    c->ca = s < 0 && (v & ((1u << n) - 1));
    return (uint32_t)(s >> n);
}
static inline uint32_t rt_adc(Ctx *c, uint32_t a, uint32_t b, uint32_t carry)
{
    uint64_t v = (uint64_t)a + b + carry;
    c->ca = (uint8_t)(v >> 32);
    return (uint32_t)v;
}
static inline void rt_overflow(Ctx *c, int v) { c->ov = v != 0; c->so |= c->ov; }
static inline int rt_add_overflows(uint32_t a, uint32_t b, uint32_t sum) { return (int32_t)((a ^ sum) & (b ^ sum)) < 0; }
/* Division by zero, and 0x80000000 / -1, leave the sign's fill in the register on this CPU family */
static inline uint32_t rt_divw(uint32_t a, uint32_t b)
{
    if (!b || (a == 0x80000000u && b == 0xFFFFFFFFu)) return (uint32_t)((int32_t)a >> 31);
    return (uint32_t)((int32_t)a / (int32_t)b);
}
static inline uint32_t rt_divwu(uint32_t a, uint32_t b) { return b ? a / b : 0; }

static inline void rt_cmp(Ctx *c, int n, int32_t a, int32_t b) { c->cr[n] = (uint8_t)((a < b ? 8 : a > b ? 4 : 2) | c->so); }
static inline void rt_cmpl(Ctx *c, int n, uint32_t a, uint32_t b) { c->cr[n] = (uint8_t)((a < b ? 8 : a > b ? 4 : 2) | c->so); }
static inline void rt_cr0(Ctx *c, uint32_t v) { rt_cmp(c, 0, (int32_t)v, 0); }
static inline int rt_crbit(Ctx *c, int n) { return c->cr[n >> 2] >> (3 - (n & 3)) & 1; }
static inline void rt_setcrbit(Ctx *c, int n, int v)
{
    int m = 8 >> (n & 3);
    c->cr[n >> 2] = (uint8_t)(v ? c->cr[n >> 2] | m : c->cr[n >> 2] & ~m);
}
static inline uint32_t rt_mfcr(Ctx *c)
{
    uint32_t v = 0;
    for (int i = 0; i < 8; i++) v = v << 4 | c->cr[i];
    return v;
}
static inline void rt_mtcrf(Ctx *c, int fields, uint32_t v)
{
    for (int i = 0; i < 8; i++)
        if (fields & (0x80 >> i)) c->cr[i] = v >> (28 - 4 * i) & 15;
}
static inline uint32_t rt_mfxer(Ctx *c)
{
    return (uint32_t)c->so << 31 | (uint32_t)c->ov << 30 | (uint32_t)c->ca << 29 | c->xer_count;
}
static inline void rt_mtxer(Ctx *c, uint32_t v)
{
    c->so = v >> 31; c->ov = v >> 30 & 1; c->ca = v >> 29 & 1; c->xer_count = v & 127;
}
static inline void rt_mcrxr(Ctx *c, int n)
{
    c->cr[n] = (uint8_t)(c->so << 3 | c->ov << 2 | c->ca << 1);
    c->so = c->ov = c->ca = 0;
}
static inline int rt_trap(int to, uint32_t a, uint32_t b)
{
    return (to & 16 && (int32_t)a < (int32_t)b) || (to & 8 && (int32_t)a > (int32_t)b) || (to & 4 && a == b)
        || (to & 2 && a < b) || (to & 1 && a > b);
}
static inline void rt_lswi(Ctx *c, int t, uint32_t ea, int n)
{
    for (int i = 0; i < n; i++) {
        uint32_t *r = &c->r[(t + i / 4) & 31];
        if (!(i & 3)) *r = 0;
        *r |= (uint32_t)rt_r8(ea + i) << (24 - 8 * (i & 3));
    }
}
static inline void rt_stswi(Ctx *c, int t, uint32_t ea, int n)
{
    for (int i = 0; i < n; i++) rt_w8(ea + i, (uint8_t)(c->r[(t + i / 4) & 31] >> (24 - 8 * (i & 3))));
}

/* ---- floating point ----
 * A single-precision result goes to both halves of the register, as with HID2[PSE] set. */
static inline void rt_fill(Ctx *c, int d, double v) { c->f[d].d = c->ps1[d].d = v; }

#ifdef RT_PPC /* the host's own instructions: one rounding, and the guest's NaNs */
#define RT_FMA(name, insn) \
    static inline double name(double a, double k, double b) { double v; __asm__(insn " %0,%1,%2,%3" : "=d"(v) : "d"(a), "d"(k), "d"(b)); return v; }
RT_FMA(rt_madd, "fmadd") RT_FMA(rt_msub, "fmsub") RT_FMA(rt_nmadd, "fnmadd") RT_FMA(rt_nmsub, "fnmsub")
#define RT_TWO(name, insn) static inline double name(double a, double k, double b) { double v; (void)k; __asm__(insn " %0,%1,%2" : "=d"(v) : "d"(a), "d"(b)); return v; }
RT_TWO(rt_add1, "fadds") RT_TWO(rt_sub1, "fsubs") RT_TWO(rt_div1, "fdivs")
static inline double rt_mul1(double a, double k, double b) { double v; (void)b; __asm__("fmuls %0,%1,%2" : "=d"(v) : "d"(a), "d"(k)); return v; }
RT_FMA(rt_madd1, "fmadds") RT_FMA(rt_msub1, "fmsubs") RT_FMA(rt_nmadd1, "fnmadds") RT_FMA(rt_nmsub1, "fnmsubs")
#else /* for tests on a PC: singles round twice, so the last bit can differ in rare cases */
static inline double rt_madd(double a, double k, double b) { return fma(a, k, b); }
static inline double rt_msub(double a, double k, double b) { return fma(a, k, -b); }
static inline double rt_nmadd(double a, double k, double b) { return -fma(a, k, b); }
static inline double rt_nmsub(double a, double k, double b) { return -fma(a, k, -b); }
static inline double rt_madd1(double a, double k, double b) { return (float)rt_madd(a, k, b); }
static inline double rt_msub1(double a, double k, double b) { return (float)rt_msub(a, k, b); }
static inline double rt_nmadd1(double a, double k, double b) { return (float)rt_nmadd(a, k, b); }
static inline double rt_nmsub1(double a, double k, double b) { return (float)rt_nmsub(a, k, b); }
static inline double rt_add1(double a, double k, double b) { (void)k; return (float)(a + b); }
static inline double rt_sub1(double a, double k, double b) { (void)k; return (float)(a - b); }
static inline double rt_div1(double a, double k, double b) { (void)k; return (float)(a / b); }
static inline double rt_mul1(double a, double k, double b) { (void)b; return (float)(a * k); }
#endif
static inline double rt_add(double a, double k, double b) { (void)k; return a + b; }
static inline double rt_sub(double a, double k, double b) { (void)k; return a - b; }
static inline double rt_div(double a, double k, double b) { (void)k; return a / b; }
static inline double rt_mul(double a, double k, double b) { (void)b; return a * k; }
/* Both halves are computed before either is written: d may be a source */
#define RT_FP(op) \
    static inline void rt_f##op(Ctx *c, int d, int a, int b, int k) { c->f[d].d = rt_##op(c->f[a].d, c->f[k].d, c->f[b].d); } \
    static inline void rt_f##op##s(Ctx *c, int d, int a, int b, int k) { rt_fill(c, d, rt_##op##1(c->f[a].d, c->f[k].d, c->f[b].d)); } \
    static inline void rt_ps_##op(Ctx *c, int d, int a, int b, int k) { \
        double x = rt_##op##1(c->f[a].d, c->f[k].d, c->f[b].d), y = rt_##op##1(c->ps1[a].d, c->ps1[k].d, c->ps1[b].d); \
        c->f[d].d = x; c->ps1[d].d = y; }
RT_FP(add) RT_FP(sub) RT_FP(mul) RT_FP(div) RT_FP(madd) RT_FP(msub) RT_FP(nmadd) RT_FP(nmsub)

static inline void rt_fcmp(Ctx *c, int n, double a, double b) { c->cr[n] = a < b ? 8 : a > b ? 4 : a == b ? 2 : 1; }
static inline void rt_frsp(Ctx *c, int d, int b) { rt_fill(c, d, (float)c->f[b].d); }
/* The estimates are given exactly: the guest's are good to 12 bits, and its code refines them */
static inline void rt_fres(Ctx *c, int d, int b) { rt_fill(c, d, (float)(1.0 / c->f[b].d)); }
static inline void rt_frsqrte(Ctx *c, int d, int b) { c->f[d].d = 1.0 / sqrt(c->f[b].d); }
static inline void rt_fctiw(Ctx *c, int d, int b, int trunc_)
{
    double v = c->f[b].d;
    uint32_t i;
#ifdef RT_PPC
    if (trunc_) { double w; __asm__("fctiwz %0,%1" : "=d"(w) : "d"(v)); c->f[d].d = w; return; }
    if (!(c->fpscr & 3)) { double w; __asm__("fctiw %0,%1" : "=d"(w) : "d"(v)); c->f[d].d = w; return; }
#endif
    if (!(v > -2147483649.0)) i = 0x80000000u; /* NaN too */
    else {
        if (trunc_ || (c->fpscr & 3) == 1) v = trunc(v);
        else if ((c->fpscr & 3) == 2) v = ceil(v);
        else if ((c->fpscr & 3) == 3) v = floor(v);
        else v = nearbyint(v);
        i = v >= 2147483647.0 ? 0x7FFFFFFFu : v <= -2147483648.0 ? 0x80000000u : (uint32_t)(int32_t)v;
    }
    c->f[d].u = 0xFFF8000000000000ull | i;
}
static inline void rt_mtfsf(Ctx *c, int fields, uint32_t v)
{
    for (int i = 0; i < 8; i++)
        if (fields & (0x80 >> i)) c->fpscr = (c->fpscr & ~(0xF0000000u >> 4 * i)) | (v & (0xF0000000u >> 4 * i));
}
typedef float RtFloat __attribute__((may_alias)); /* read so: with memcpy it sometimes still goes through an integer */
static inline float rt_f32(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static inline uint32_t rt_u32(double d) { float f = (float)d; uint32_t u; memcpy(&u, &f, 4); return u; }
static inline double rt_f64(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }
static inline uint64_t rt_u64(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
/* Loads and stores of floats. Through an integer register they would go over the host's stack: written, and read back at
 * once, which stops the console's CPU for some 40 cycles each time. */
/* The console's CPU stops at a float that isn't at a multiple of four, as the Wii's does. A PC's doesn't, nor does Xenia:
 * so it's looked at in every build that isn't for the console. */
#if defined MHTRI360_XENON || defined RT_CROOKED /* a test with random words */
#define RT_LEVEL(p) ((void)0)
#else
#define RT_LEVEL(p) do { if (__builtin_expect((uintptr_t)(p) & 3, 0)) __builtin_trap(); } while (0)
#endif
#ifdef RT_PPC
typedef double RtDouble __attribute__((may_alias));
static inline double rt_load32(const uint8_t *p) { RT_LEVEL(p); return *(const RtFloat *)p; }
/* A double is at a multiple of four in the game now and then, which the console wants to be one of eight */
static inline double rt_load64(const uint8_t *p)
{
    RT_LEVEL(p);
    if (__builtin_expect(!((uintptr_t)p & 7), 1)) return *(const RtDouble *)p;
    uint32_t w[2] __attribute__((aligned(8)));
    double v;
    memcpy(w, p, 8);
    memcpy(&v, w, 8);
    return v;
}
static inline void rt_store32(uint8_t *p, double v) { RT_LEVEL(p); __asm__("stfs%X0 %1,%0" : "=m"(*(uint8_t (*)[4])p) : "d"(v)); }
static inline void rt_store64(uint8_t *p, double v)
{
    RT_LEVEL(p);
    if (__builtin_expect(!((uintptr_t)p & 7), 1)) *(RtDouble *)p = v;
    else memcpy(p, &v, 8);
}
static inline void rt_storei(uint8_t *p, double v) { RT_LEVEL(p); __asm__("stfiwx %1,%y0" : "=Z"(*(uint8_t (*)[4])p) : "d"(v)); }
#else
static inline double rt_load32(const uint8_t *p) { RT_LEVEL(p); uint32_t v; memcpy(&v, p, 4); return rt_f32(RT_BE(32, v)); }
static inline double rt_load64(const uint8_t *p) { RT_LEVEL(p); uint64_t v; memcpy(&v, p, 8); return rt_f64(RT_BE(64, v)); }
static inline void rt_store32(uint8_t *p, double d) { RT_LEVEL(p); uint32_t v = RT_BE(32, rt_u32(d)); memcpy(p, &v, 4); }
static inline void rt_store64(uint8_t *p, double d) { RT_LEVEL(p); uint64_t v = RT_BE(64, rt_u64(d)); memcpy(p, &v, 8); }
static inline void rt_storei(uint8_t *p, double d) { RT_LEVEL(p); uint32_t v = RT_BE(32, (uint32_t)rt_u64(d)); memcpy(p, &v, 4); }
#endif
static inline void rt_wfi(uint32_t a, double v)
{
    if (__builtin_expect(rt_is_io(a), 0)) { rt_io_write(a, (uint32_t)rt_u64(v), 4); return; }
    RT_CHECK(a, 1);
    rt_storei(rt_ptr(a), v);
}
static inline void rt_wfin(uint32_t b, uint32_t d, double v) { RT_NEAR(b + d, 1); rt_storei(rt_at(b, d), v); }
double rt_io_float(uint32_t a, int size);
void rt_io_write_float(uint32_t a, double v, int size);
static inline void rt_ring_put_float(double v)
{
    uint32_t at = rt_ring.at, n = rt_ring.floats;
    if (!rt_ring_free(at) || __builtin_expect(n >= RT_FLOATS - 1, 0)) { rt_fifo_float(v); return; }
    rt_store32(rt_ring_floats[n].v, v);
    rt_ring_floats[n].at = at & (RT_RING - 1);
    rt_ring.floats = n + 1;
    rt_ring.at = at + 4;
    rt_ring.last = 0;
}
#ifdef RT_GENERATED
#define rt_fifo_float rt_ring_put_float
#endif
#define RT_FLOAT(n) \
    static inline double rt_rf##n(uint32_t a) { \
        if (__builtin_expect(rt_is_io(a), 0)) return rt_io_float(a, n / 8); \
        RT_CHECK(a, 0); return rt_load##n(rt_ptr(a)); } \
    static inline void rt_wf##n(uint32_t a, double v) { \
        if (n == 32 && RT_IS_FIFO(a)) { rt_fifo_float(v); return; } \
        if (__builtin_expect(rt_is_io(a), 0)) { rt_io_write_float(a, v, n / 8); return; } \
        RT_CHECK(a, 1); rt_store##n(rt_ptr(a), v); } \
    static inline double rt_rfn##n(uint32_t b, uint32_t d) { RT_NEAR(b + d, 0); return rt_load##n(rt_at(b, d)); } \
    static inline void rt_wfn##n(uint32_t b, uint32_t d, double v) { RT_NEAR(b + d, 1); rt_store##n(rt_at(b, d), v); }
RT_FLOAT(32) RT_FLOAT(64)

/* ---- paired singles ---- */
#define RT_PS(name, x_, y_) \
    static inline void rt_ps_##name(Ctx *c, int d, int a, int b, int k) { \
        double a0 = c->f[a].d, a1 = c->ps1[a].d, b0 = c->f[b].d, b1 = c->ps1[b].d, k0 = c->f[k].d, k1 = c->ps1[k].d; \
        (void)a0; (void)a1; (void)b0; (void)b1; (void)k0; (void)k1; \
        c->f[d].d = (x_); c->ps1[d].d = (y_); }
RT_PS(sum0, (float)(a0 + b1), k1)
RT_PS(sum1, k0, (float)(a0 + b1))
RT_PS(muls0, (float)(a0 * k0), (float)(a1 * k0))
RT_PS(muls1, (float)(a0 * k1), (float)(a1 * k1))
RT_PS(madds0, rt_madd1(a0, k0, b0), rt_madd1(a1, k0, b1))
RT_PS(madds1, rt_madd1(a0, k1, b0), rt_madd1(a1, k1, b1))
RT_PS(sel, a0 >= 0.0 ? k0 : b0, a1 >= 0.0 ? k1 : b1)
RT_PS(res, (float)(1.0 / b0), (float)(1.0 / b1))
RT_PS(rsqrte, (float)(1.0 / sqrt(b0)), (float)(1.0 / sqrt(b1)))
#define RT_PSU(name, x_, y_) \
    static inline void rt_ps_##name(Ctx *c, int d, int a, int b) { \
        double a0 = c->f[a].d, a1 = c->ps1[a].d, b0 = c->f[b].d, b1 = c->ps1[b].d; \
        (void)a0; (void)a1; (void)b0; (void)b1; c->f[d].d = (x_); c->ps1[d].d = (y_); }
RT_PSU(neg, -b0, -b1) RT_PSU(mr, b0, b1)
RT_PSU(nabs, -fabs(b0), -fabs(b1)) RT_PSU(abs, fabs(b0), fabs(b1))
RT_PSU(merge00, a0, b0) RT_PSU(merge01, a0, b1) RT_PSU(merge10, a1, b0) RT_PSU(merge11, a1, b1)

/* Quantized loads and stores: a GQR gives the type (0 float, 4 u8, 5 u16, 6 s8, 7 s16) and a scale of 2^-n */
double rt_dequantize(uint32_t ea, int type, int scale);
void rt_quantize(uint32_t ea, double v, int type, int scale);
static inline int rt_qsize(int type) { return !(type & 4) ? 4 : type & 1 ? 2 : 1; }

/* The address in two parts, and whether it is surely in memory */
static inline void rt_psq_l(Ctx *c, int t, uint32_t b, uint32_t d, int near_, int one, uint32_t gqr)
{
    int type = gqr >> 16 & 7;
    if (__builtin_expect(!type, 1)) {
        c->f[t].d = near_ ? rt_rfn32(b, d) : rt_rf32(b + d);
        c->ps1[t].d = one ? 1.0 : near_ ? rt_rfn32(b, d + 4) : rt_rf32(b + d + 4);
    } else {
        int scale = gqr >> 24 & 63;
        c->f[t].d = rt_dequantize(b + d, type, scale);
        c->ps1[t].d = one ? 1.0 : rt_dequantize(b + d + rt_qsize(type), type, scale);
    }
}
static inline void rt_psq_st(Ctx *c, int t, uint32_t b, uint32_t d, int near_, int one, uint32_t gqr)
{
    int type = gqr & 7;
    if (__builtin_expect(!type, 1)) {
        if (near_) rt_wfn32(b, d, c->f[t].d); else rt_wf32(b + d, c->f[t].d);
        if (one) return;
        if (near_) rt_wfn32(b, d + 4, c->ps1[t].d); else rt_wf32(b + d + 4, c->ps1[t].d);
    } else {
        int scale = gqr >> 8 & 63;
        rt_quantize(b + d, c->f[t].d, type, scale);
        if (!one) rt_quantize(b + d + rt_qsize(type), c->ps1[t].d, type, scale);
    }
}
