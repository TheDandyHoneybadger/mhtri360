/* The renderer's vertices, four numbers at a time, against each number worked out by itself, in every format. */
#include "../runtime/gx_fifo.c"
#include <stdarg.h>
#include <stdio.h>
void audio_report(void) {}
void rt_profile_report(void) {}
#include "rt_memory.h"
uint8_t *rt_mem;
uint64_t rt_io_read(uint32_t a, int n) { (void)a; (void)n; abort(); }
void rt_io_write(uint32_t a, uint64_t v, int n) { (void)a; (void)v; (void)n; abort(); }
void rt_log(const char *f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); }

static uint32_t seed = 1;
static uint32_t rnd(void) { seed = seed * 1664525 + 1013904223; return seed >> 8; }
static float number(const uint8_t *p, uint32_t f)
{
    switch (f) {
    case 0: return p[0];
    case 1: return (int8_t)p[0];
    case 2: return (float)be(p, 2);
    case 3: return (int16_t)be(p, 2);
    default: return (be(p, 4) & 0x7F800000) == 0x7F800000 ? 0 : rt_f32(be(p, 4)); /* the GPU gets none that isn't one */
    }
}
static const uint8_t *at(const uint8_t **p, uint32_t mode, int array, uint32_t bytes)
{
    static const uint8_t none[48];
    const uint8_t *e = *p;
    if (mode == 1) { *p += bytes; return e; }
    uint32_t addr = 0x80000000u | (cp[0xA0 + array] + be(e, (int)mode - 1) * cp[0xB0 + array]);
    *p += mode - 1;
    return rt_range(addr, bytes) ? rt_ptr(addr) : none;
}

int main(void)
{
    static uint8_t stream[8192];
    int cases = 0;
    rt_mem = rt_reserve();
    static uint32_t out[4096];
    if (!start_jobs(0)) return 1;
    tables();
    for (uint32_t i = 0; i < 0x1800000; i++) rt_mem[i] = (uint8_t)rnd();
    for (int t = 0; t < 4000; t++) {
        uint32_t pf = rnd() % 5, nf = rnd() % 5, tf = rnd() % 5, p3 = rnd() & 1, t2 = rnd() & 1, n9 = !(rnd() % 4), ps = rnd() & 31, ts = rnd() & 31;
        uint32_t pm = 1 + rnd() % 3, nm = rnd() % 4, cm = rnd() % 4, tm = rnd() % 4, cf = rnd() % 6, mats = rnd() % 3 ? 0 : rnd() & 0x1FF, n = 1 + rnd() % (rnd() % 4 ? 9 : AHEAD), words = 0;
        if (nf == 0 || nf == 2) nf++;            /* normals have a sign */
        cp[0x50] = mats | pm << 9 | nm << 11 | cm << 13;
        cp[0x60] = tm << 2;                      /* the second coordinate */
        cp[0x70] = p3 | pf << 1 | ps << 4 | n9 << 9 | nf << 10 | cf << 14 | n9 << 31;
        cp[0x80] = t2 | tf << 1 | ts << 4;
        for (int i = 0; i < 12; i++) { cp[0xA0 + i] = rnd() % 5 ? rnd() & 0xFFFFFF : 0x17F0000 + (rnd() & 0x1FFFF); cp[0xB0 + i] = rnd() & 63; } /* some run off the end */
        cp[0x30] = rnd() & 63;
        for (uint32_t i = 0; i < sizeof stream; i++) stream[i] = (uint8_t)rnd();
        vertex_format(0);
        uint32_t *o = out + (rnd() & 3);         /* each alignment */
        const uint8_t *p = stream + (rnd() & 15);
        sources_used = 0;
        add_sources();
        static Places places;
        uint32_t part = rnd() % n;               /* as two draws may be */
        find(fmt, cp[0x30], sources[0], p, part, 0, &places);
        find(fmt, cp[0x30], sources[0], p + part * fmt->size, n - part, part, &places);
        uint32_t after = o[n * fmt->stride];
        convert(fmt, &places, n, o);
        for (uint32_t v = 0; v < n; v++) {
            uint8_t m[12] = {(uint8_t)cp[0x30]};
            for (int i = 0; i < 9; i++) if (mats >> i & 1) m[i] = *p++ & 63;
            uint32_t want[16], k = 0, c = component(pf);
            const uint8_t *e = at(&p, pm, 0, (2 + p3) * c);
            for (uint32_t i = 0; i < 3; i++) want[k++] = i < 2 + p3 ? rt_u32(number(e + i * c, pf) * (pf < 4 ? scales[ps] : 1)) : 0;
            if (nm) {
                c = component(nf);
                e = at(&p, nm, 1, (n9 ? 9 : 3) * c);
                if (n9 && nm > 1) p += 2 * (nm - 1);
                for (uint32_t i = 0; i < 3; i++) want[k++] = rt_u32(number(e + i * c, nf) / (nf == 1 ? 64 : nf == 3 ? 16384 : 1));
            }
            if (cm) want[k++] = color_word(at(&p, cm, 2, color_bytes(cf)), cf);
            if (tm) {
                c = component(tf);
                e = at(&p, tm, 5, (1 + t2) * c);
                for (uint32_t i = 0; i < 2; i++) want[k++] = i < 1 + t2 ? rt_u32(number(e + i * c, tf) * (tf < 4 ? scales[ts] : 1)) : 0;
            }
            for (int i = 0; i < 3; i++) if (!i || mats & (i == 1 ? 0xF0 : 0x100)) want[k++] = (uint32_t)m[4 * i + 3] << 24 | m[4 * i + 2] << 16 | m[4 * i + 1] << 8 | m[4 * i];
            for (uint32_t i = 0; i < k; i++, words++) {
                float a = rt_f32(o[words]), b = rt_f32(want[i]);
                if (o[words] != want[i] && a != b) { printf("case %d, vertex %u, word %u: %08X, not %08X\n", t, v, i, o[words], want[i]); return 1; }
            }
        }
        if (words != n * fmt->stride || o[words] != after) { printf("case %d: %u words\n", t, (unsigned)words); return 1; }
        cases++;
    }
    printf("%d vertex formats\n", cases);
    return 0;
}
