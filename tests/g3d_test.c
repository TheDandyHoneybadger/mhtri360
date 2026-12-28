/* What g3d.c does for the game's models, against the same a number at a time, on models made up here. */
#include "../runtime/rt_sys.h"
#include "../runtime/rt_memory.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

uint8_t *rt_mem;
uint64_t rt_io_read(uint32_t a, int n) { (void)n; printf("read of %08X\n", a); exit(1); }
void rt_io_write(uint32_t a, uint64_t v, int n) { (void)n; (void)v; printf("write to %08X\n", a); exit(1); }
static int told;
void rt_log(const char *f, ...) { (void)f; told++; }
double rt_io_float(uint32_t a, int n) { return (double)rt_io_read(a, n); }
void rt_io_write_float(uint32_t a, double v, int n) { (void)v; rt_io_write(a, 0, n); }
void rt_wrong_access(uint32_t a, int w) { printf("wrong %08X %d\n", a, w); exit(1); }
void rt_not_near(uint32_t a) { rt_wrong_access(a, 2); }
void rt_fifo8(uint32_t v) { (void)v; }
void rt_fifo16(uint32_t v) { (void)v; }
void rt_fifo32(uint32_t v) { (void)v; }
void rt_fifo_float(double v) { (void)v; }
uint8_t *rt_cache_ptr(uint32_t a, uint32_t n) { uint32_t o = a - 0xE0000000u; return n <= 0x4000 && o <= 0x4000 - n ? rt_ptr(a) : NULL; }
void hle_g3d_calc_view(Ctx *c);
void hle_g3d_calc_view_lc(Ctx *c);
void hle_g3d_calc_view_lc_dma(Ctx *c);
void hle_g3d_calc_skinning(Ctx *c);

static uint32_t seed = 1, originals, broken;
static uint32_t rnd(uint32_t n) { seed = seed * 1103515245u + 12345; return (seed >> 12) % n; }
static float part(void) { return (float)((int)rnd(2001) - 1000) / 250.0f; }
static float get(uint32_t a) { return (float)rt_f32(rt_r32(a)); }
static void put(uint32_t a, float f) { rt_w32(a, rt_u32((double)f)); }

enum { WORLD = 0x80100000, ATTR = 0x80140000, CAMERA = 0x80150004, POS = 0x80160000, NRM = 0x801A0000, TEX = 0x801E0000, MODEL = 0x80200000, CODE = 0x80300001, WORK = 0x80400000, HANDLE = 0x80500000 };

static void times(uint32_t to, uint32_t a, uint32_t b)
{
    float m[12];
    for (uint32_t i = 0; i < 3; i++) for (uint32_t j = 0; j < 4; j++) {
        float s = get(b + 4 * j) * get(a + 16 * i);
        s = fmaf(get(b + 16 + 4 * j), get(a + 16 * i + 4), s);
        s = fmaf(get(b + 32 + 4 * j), get(a + 16 * i + 8), s);
        m[4 * i + j] = j == 3 ? s + get(a + 16 * i + 12) : s;
    }
    for (uint32_t i = 0; i < 12; i++) put(to + 4 * i, broken ? m[i] + 1 : m[i]);
}
/* Stand-ins for the two that take the scales out: only that they are called, and with what, matters here */
void guest_mtx34_to_mtx33(Ctx *c) { for (uint32_t i = 0; i < 9; i++) put(c->r[3] + 4 * i, 2 * get(c->r[4] + 16 * (i / 3) + 4 * (i % 3))); c->r[3] = 1; }
void guest_mtx34_inverse_transpose(Ctx *c) { for (uint32_t i = 0; i < 12; i++) put(c->r[3] + 4 * i, i % 4 == 3 ? 0 : 3 * get(c->r[4] + 4 * i)); c->r[3] = 1; }
void guest_g3d_workmem_skinning_mtx(Ctx *c) { c->r[3] = WORK; }

static void view(Ctx *c)
{
    originals++;
    for (uint32_t i = 0; i < c->r[7]; i++) {
        uint32_t pos = c->r[3] + 48 * i, nrm = c->r[4] ? c->r[4] + 36 * i : 0, tex = c->r[10] && nrm ? c->r[10] + 48 * i : 0;
        Ctx k = *c;
        times(pos, c->r[8], c->r[5] + 48 * i);
        if (rt_r32(c->r[6] + 4 * i) & 0xFF) put(pos, 99);
        if (!nrm) continue;
        k.r[4] = pos;
        if (!(rt_r32(c->r[6] + 4 * i) & 0x20000000)) {
            k.r[3] = tex ? tex : nrm;
            if (tex) guest_mtx34_inverse_transpose(&k); else { guest_mtx34_to_mtx33(&k); continue; }
        } else if (tex) for (uint32_t j = 0; j < 12; j++) put(tex + 4 * j, j % 4 == 3 ? 0 : get(pos + 4 * j));
        for (uint32_t j = 0; j < 9; j++) put(nrm + 4 * j, get((tex ? tex : pos) + 16 * (j / 3) + 4 * (j % 3)));
    }
    c->r[3] = 0xDEAD;                        /* it may leave anything there */
}
void orig_g3d_calc_view(Ctx *c) { view(c); }
void orig_g3d_calc_view_lc(Ctx *c) { view(c); }
void orig_g3d_calc_view_lc_dma(Ctx *c) { view(c); }

void orig_g3d_calc_skinning(Ctx *c)
{
    uint32_t world = c->r[3], attr = c->r[4], model = rt_r32(c->r[5]), p = c->r[6], nodes = model + rt_r32(model + 0x14), info = model + 0x4C;
    originals++;
    while (rt_r8(p) != 1) {
        uint32_t to = rt_r8(p + 1) * 256u + rt_r8(p + 2), n = rt_r8(p + 3);
        if (rt_r8(p) == 5) {
            uint32_t node = rt_r8(p + 3) * 256u + rt_r8(p + 4);
            times(WORK + 48 * to, world + 48 * to, nodes + rt_r32(nodes + 8 + 16 * (node + 1) + 12) + 0xA0);
            p += 5;
            continue;
        }
        float s[12] = {0};
        rt_w32(attr + 4 * to, 0xF0000000u);
        for (p += 4; n--; p += 6) {
            uint32_t from = rt_r8(p) * 256u + rt_r8(p + 1);
            float w = (float)rt_f32((uint32_t)rt_r8(p + 2) << 24 | (uint32_t)rt_r8(p + 3) << 16 | (uint32_t)rt_r8(p + 4) << 8 | rt_r8(p + 5));
            for (uint32_t i = 0; i < 12; i++) s[i] = fmaf(get(WORK + 48 * from + 4 * i), w, s[i]);
            rt_w32(attr + 4 * to, rt_r32(attr + 4 * to) & rt_r32(attr + 4 * from));
        }
        for (uint32_t i = 0; i < 12; i++) put(world + 48 * to + 4 * i, s[i]);
    }
    uint32_t last = rt_r32(info + 0x1C), skins = rt_r32(info + rt_r32(info + 0x24)) - rt_r32(nodes + 4);
    for (uint32_t i = last - skins; i < last; i++) {
        if (rt_r8(info + 0x23) == 1) rt_w32(attr + 4 * i, rt_r32(attr + 4 * i) | 0x30000000u);
        if (rt_r8(info + 0x23) == 2) rt_w32(attr + 4 * i, rt_r32(attr + 4 * i) & ~0x20000000u);
    }
}

static uint32_t sum(uint32_t a, uint32_t n) { uint32_t h = 1; for (uint32_t i = 0; i < n; i++) h = (h ^ rt_r8(a + i)) * 0x01000193u; return h; }
static void matrices(uint32_t a, uint32_t n) { for (uint32_t i = 0; i < 12 * n; i++) put(a + 4 * i, part()); }

static void one_view(uint32_t times_)
{
    static void (*const ways[3])(Ctx *) = {hle_g3d_calc_view, hle_g3d_calc_view_lc, hle_g3d_calc_view_lc_dma};
    for (uint32_t t = 0; t < times_; t++) {
        uint32_t n = rnd(4) ? rnd(60) : rnd(600), world = rnd(2) ? WORLD : 0xE0000000u, at = 4 * rnd(4);
        if (world != WORLD && n > 340) n = 340;
        Ctx c = {0}, k;
        matrices(world, n);
        matrices(CAMERA, 1);
        for (uint32_t i = 0; i < n; i++) rt_w32(ATTR + 4 * i, (rnd(8) ? 0xF0000000u : 0x40000000u) | (!rnd(3000) ? 3 : 0));
        c.r[3] = POS + at; c.r[4] = rnd(4) ? NRM + at : 0; c.r[5] = world; c.r[6] = ATTR; c.r[7] = n; c.r[8] = CAMERA; c.r[10] = rnd(2) ? TEX + at : 0;
        k = c;
        view(&k);
        uint32_t want[3] = {sum(POS, 48 * 700), sum(NRM, 36 * 700), sum(TEX, 48 * 700)};
        for (uint32_t i = 0; i < 12 * n; i++) { put(POS + at + 4 * i, 7); if (c.r[4] && c.r[10]) put(TEX + at + 4 * i, 7); if (c.r[4] && i < 9 * n) put(NRM + at + 4 * i, 7); }
        ways[t % 3](&c);
        if (sum(POS, 48 * 700) != want[0] || sum(NRM, 36 * 700) != want[1] || sum(TEX, 48 * 700) != want[2]) { printf("view %u differs: %u matrices\n", t, n); exit(1); }
    }
}
static void one_skin(uint32_t times_)
{
    for (uint32_t t = 0; t < times_; t++) {
        uint32_t bones = 1 + rnd(60), skins = rnd(40), n = bones + skins, p = CODE, world = rnd(2) ? WORLD : 0xE0000000u, nodes = 0x100;
        Ctx c = {0};
        rt_w32(HANDLE, MODEL);
        rt_w32(MODEL + 0x14, nodes);
        rt_w32(MODEL + nodes + 4, bones);
        rt_w32(MODEL + 0x4C + 0x1C, n - rnd(bones));       /* as many as are drawn */
        rt_w32(MODEL + 0x4C + 0x20, rnd(3));
        rt_w32(MODEL + 0x4C + 0x24, 0x40);
        rt_w32(MODEL + 0x4C + 0x40, n);
        for (uint32_t i = 0; i < bones; i++) {
            rt_w32(MODEL + nodes + 8 + 16 * (i + 1) + 12, 0x4000 + 0xD0 * i);
            matrices(MODEL + nodes + 0x4000 + 0xD0 * i + 0xA0, 1);
        }
        matrices(world, n);
        for (uint32_t i = 0; i < n; i++) rt_w32(ATTR + 4 * i, rnd(3) << 28);
#define BYTES(v, k) for (uint32_t s_ = 8 * (k); s_;) { s_ -= 8; rt_w8(p++, (uint8_t)((uint32_t)(v) >> s_)); }
        for (uint32_t i = 0; i < bones; i++) { BYTES(5, 1) BYTES(i, 2) BYTES(rnd(bones), 2) }
        for (uint32_t i = bones; i < n; i++) {
            uint32_t k = rnd(6);
            BYTES(3, 1) BYTES(i, 2) BYTES(k, 1)
            while (k--) { BYTES(rnd(bones), 2) BYTES(rt_u32((double)rnd(100) / 100), 4) }
        }
        BYTES(1, 1)
        static uint8_t was[96 * 1024];
        memcpy(was, rt_ptr(world), 48 * n);
        memcpy(was + 48 * n, rt_ptr(ATTR), 4 * n);
        c.r[3] = world; c.r[4] = ATTR; c.r[5] = HANDLE; c.r[6] = CODE;
        orig_g3d_calc_skinning(&c);
        uint32_t want[2] = {sum(world, 48 * n), sum(ATTR, 4 * n)};
        memcpy(rt_ptr(world), was, 48 * n);
        memcpy(rt_ptr(ATTR), was + 48 * n, 4 * n);
        hle_g3d_calc_skinning(&c);
        if (sum(world, 48 * n) != want[0] || sum(ATTR, 4 * n) != want[1]) { printf("skin %u differs: %u bones, %u matrices\n", t, bones, n); exit(1); }
    }
}

int main(int argc, char **argv)
{
    (void)argv;
    broken = argc > 1;                       /* a game whose code gives something else: it is to be believed */
    if (!(rt_mem = rt_reserve())) return 1;
    one_view(600);
    one_skin(600);
    uint32_t asked = originals - 1200;       /* by g3d.c itself: to compare, or for a billboard */
    if (broken ? told != 2 || asked < 1190 : told || asked < 200 || asked > 400) { printf("the game's own code ran %u times, %d told\n", asked, told); return 1; }
    printf("%s\n", broken ? "and one that isn't, by the game's own code" : "600 views and 600 skins of models, as one number at a time");
    return 0;
}
