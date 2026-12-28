/* The reverbs of ax_reverb.c against the SDK's way, a sample at a time; the matrices of rt_math.c against plain sums. */
#include "../runtime/rt_audio.h"
#include "../runtime/rt_memory.h"
#include <stdio.h>
#include <string.h>

uint8_t *rt_mem;
uint64_t rt_io_read(uint32_t a, int n) { (void)n; printf("read of %08X\n", a); exit(1); }
void rt_io_write(uint32_t a, uint64_t v, int n) { (void)n; (void)v; printf("write to %08X\n", a); exit(1); }
double rt_io_float(uint32_t a, int n) { return (double)rt_io_read(a, n); }
void rt_io_write_float(uint32_t a, double v, int n) { (void)v; rt_io_write(a, 0, n); }
void rt_wrong_access(uint32_t a, int w) { printf("wrong %08X %d\n", a, w); exit(1); }
void rt_not_near(uint32_t a) { rt_wrong_access(a, 2); }
void rt_fifo8(uint32_t v) { (void)v; }
void rt_fifo16(uint32_t v) { (void)v; }
void rt_fifo32(uint32_t v) { (void)v; }
void rt_fifo_float(double v) { (void)v; }
void audio_effect(AxEffect *run, uint32_t a, uint32_t b) { run(a, b); }
void audio_effects_done(void) {}
void orig_AXFXReverbHiExpFreeLines(Ctx *c) { (void)c; }
void orig_AXFXReverbStdExpFreeLines(Ctx *c) { (void)c; }
void hle_AXFXReverbHiExpCallback(Ctx *c);
void hle_AXFXReverbStdExpCallback(Ctx *c);

static uint32_t seed = 1;
static uint32_t rnd(uint32_t n) { seed = seed * 1103515245u + 12345; return (seed >> 12) % n; }
static float part(void) { return (float)rnd(1000) / 1000.0f; }

/* The same effect with its lines here */
enum { LONG = 4000 };
typedef struct {
    uint32_t channels, early[3], early_len, wait, wait_len, len[4][6], at[4][6];
    float tap_gain[3], comb_gain[3], all_gain, low[4], low_gain, cross, dry, mix, side;
    float line[4][8][LONG];
} Plain;
static Plain plain;
static int32_t whole(float f) { return f >= 2147483648.0f ? 0x7FFFFFFF : f > -2147483648.0f ? (int32_t)f : -0x7FFFFFFF - 1; }
static void step(Plain *p, int32_t *io[4], int32_t *in2[4], int32_t *out2[4], int i)
{
    float out[4], low_rest = 1.0f - p->low_gain, dry = 0.6f * p->dry, cross = (p->channels == 3 ? 0.5f : 0.333333f) * p->cross;
    for (uint32_t j = 0; j < p->channels; j++) {
        float in = (float)(io[j][i] + (in2[0] ? in2[j][i] : 0)), *e = p->line[j][6], sum = 0, first, delayed = in;
        first = p->tap_gain[0] * e[p->early[0]] + p->tap_gain[1] * e[p->early[1]] + p->tap_gain[2] * e[p->early[2]];
        e[p->early[2]] = in;
        if (p->wait_len) { delayed = p->line[j][7][p->wait]; p->line[j][7][p->wait] = in; }
        for (int k = 0; k < 6; k++) {
            float *place = &p->line[j][k][p->at[j][k]], old = *place;
            if (k < 3) { *place = delayed + old * p->comb_gain[k]; sum += old; }
            else {
                if (k == 5) sum = p->low[j] = low_rest * sum + p->low_gain * p->low[j];
                *place = sum + old * p->all_gain;
                sum = old - *place * p->all_gain;
            }
            if (++p->at[j][k] >= p->len[j][k]) p->at[j][k] = 0;
        }
        out[j] = sum * dry + first;
    }
    for (uint32_t j = 0; j < p->channels; j++) {
        float others = 0, all;
        for (uint32_t k = 0; k < p->channels; k++) if (k != j) others += out[k];
        all = out[j] + others * cross;
        io[j][i] = whole(all * p->mix);
        if (out2[0]) out2[j][i] = whole(all * p->side);
    }
    for (int k = 0; k < 3; k++) if (++p->early[k] >= p->early_len) p->early[k] = 0;
    if (p->wait_len && ++p->wait >= p->wait_len) p->wait = 0;
}

static uint32_t top, spot;
static uint32_t room(uint32_t words) { uint32_t a = top; top += words * 4; return a; }
static void w(uint32_t v) { rt_w32(spot, v); spot += 4; }
static void wf(float v) { rt_wf32(spot, v); spot += 4; }

static void reverb(uint32_t channels, int shortest, int sides, uint32_t *sum)
{
    enum { AT = 0x80001000u, BUFFERS = 0x80000100u };
    Plain *p = &plain;
    uint32_t lines[4][8], len[6], n = channels, in = 0, out = 0;
    memset(p, 0, sizeof *p);
    top = 0x80100000u;
    p->channels = n;
    for (int k = 0; k < 6; k++) len[k] = (uint32_t)shortest + rnd(1500);
    p->early_len = (uint32_t)shortest + 20 + rnd(1500);
    p->wait_len = rnd(3) ? (uint32_t)shortest + rnd(1500) : 0;
    for (uint32_t j = 0; j < n; j++) {
        for (int k = 0; k < 6; k++) p->len[j][k] = k == 5 ? len[k] + j * 7 : len[k];
        for (int k = 0; k < 8; k++) lines[j][k] = room(LONG);
        for (int k = 0; k < 8; k++) for (uint32_t i = 0; i < LONG; i++) rt_w32(lines[j][k] + i * 4, 0);
    }
    uint32_t tap[3] = {rnd(p->early_len), rnd(p->early_len), rnd(p->early_len)};
    if (rnd(2)) tap[0] = (tap[2] + 1) % p->early_len;
    spot = AT;
#define EACH(...) for (uint32_t j = 0; j < n; j++) { __VA_ARGS__; }
#define THREE(...) for (int k = 0; k < 3; k++) { __VA_ARGS__; }
    EACH(w(lines[j][6])) THREE(w(p->early[k] = tap[k])) w(p->early_len); w(0); THREE(wf(p->tap_gain[k] = part()))
    EACH(w(lines[j][7])) w(0); w(p->wait_len); w(0);
    EACH(THREE(w(lines[j][k]))) THREE(w(0)) THREE(w(len[k])) THREE(w(0)) THREE(wf(p->comb_gain[k] = part() * 0.9f))
    EACH(w(lines[j][3]); w(lines[j][4])) w(0); w(0); w(len[3]); w(len[4]); w(0); w(0);
    EACH(w(lines[j][5])) EACH(w(0)) EACH(w(p->len[j][5])) EACH(w(0))
    wf(p->all_gain = part() * 0.7f); EACH(wf(0)) wf(p->low_gain = part()); w(2); for (int k = 0; k < 7; k++) w(0);
    wf(p->cross = part()); wf(0); wf(p->dry = 1.0f);
    if (sides) { in = room(4); out = room(4); EACH(rt_w32(in + j * 4, room(96)); rt_w32(out + j * 4, room(96))) }
    w(in); w(out); wf(p->mix = part()); wf(p->side = part());
    Ctx c = {0};
    c.r[3] = BUFFERS; c.r[4] = AT;
    EACH(rt_w32(BUFFERS + j * 4, room(96)))
    void (*go)(Ctx *) = n == 3 ? hle_AXFXReverbHiExpCallback : hle_AXFXReverbStdExpCallback;
    go(&c); /* the settings are new: this one only takes note */
    for (int frame = 0; frame < 60; frame++) {
        static int32_t a[4][96], b[4][96], d[4][96];
        int32_t *io[4], *i2[4], *o2[4];
        EACH(io[j] = a[j]; i2[j] = b[j]; o2[j] = d[j])
        if (!sides) i2[0] = o2[0] = NULL;
        EACH(for (uint32_t i = 0; i < 96; i++) {
            uint32_t loud = frame == 30 ? 0xFFFFFFFFu : 60000;
            rt_w32(rt_r32(BUFFERS + j * 4) + i * 4, (uint32_t)(a[j][i] = (int32_t)(rnd(loud >> 8) * 256u - loud / 2)));
            if (sides) rt_w32(rt_r32(in + j * 4) + i * 4, (uint32_t)(b[j][i] = (int32_t)rnd(5000) - 2500));
        })
        for (int i = 0; i < 96; i++) step(p, io, i2, o2, i);
        c.r[3] = BUFFERS;
        go(&c);
        EACH(for (uint32_t i = 0; i < 96; i++) {
            int32_t got = (int32_t)rt_r32(rt_r32(BUFFERS + j * 4) + i * 4), got2 = sides ? (int32_t)rt_r32(rt_r32(out + j * 4) + i * 4) : 0;
            if (got != a[j][i] || (sides && got2 != d[j][i])) {
                printf("%u channels, frame %d, sample %u of %u: %d and not %d (%d, %d)\n", n, frame, i, j, got, a[j][i], got2, sides ? d[j][i] : 0);
                exit(1);
            }
            *sum = *sum * 33 + (uint32_t)got;
        })
    }
}

static float at(uint32_t m, int i, int k) { return (float)rt_rf32(m + (uint32_t)(i * 16 + k * 4)); }
static void matrices(void)
{
    for (int t = 0; t < 3000; t++) {
        uint32_t a = 0x80002000u + rnd(8) * 4, b = 0xE0000100u + rnd(8) * 4, o = 0x90003000u + rnd(8) * 4, n = 1 + rnd(5);
        for (uint32_t i = 0; i < 12; i++) rt_wf32(a + i * 4, part() * 8 - 4);
        for (uint32_t i = 0; i < 12 * n; i++) rt_wf32(b + i * 4, part() * 90 - 45);
        for (uint32_t i = 0; i < 80; i++) rt_w32(0x90002FE0u + i * 4, 0x12345678);
        if (t & 1) rt_mtx_concat_array(a, b, o, n);
        else if (t & 2) { n = 1; rt_mtx_concat(a, b, o); }
        else { n = 1; rt_mtx_copy(b, o); }
        for (uint32_t m = 0; m < n; m++) for (int i = 0; i < 3; i++) for (int k = 0; k < 4; k++) {
            uint32_t from = b + m * 48;
            float v = at(a, i, 0) * at(from, 0, k);
            v = fmaf(at(from, 1, k), at(a, i, 1), v);
            v = fmaf(at(from, 2, k), at(a, i, 2), v);
            if (k == 3) v += at(a, i, 3);
            if (t % 4 == 0) v = at(b, i, k);
            if (at(o + m * 48, i, k) != v) { printf("matrix %d: %g and not %g\n", t, at(o + m * 48, i, k), v); exit(1); }
        }
        if (rt_r32(o - 4) != 0x12345678 || rt_r32(o + n * 48) != 0x12345678) { printf("matrix %d: written beside it\n", t); exit(1); }
    }
}

int main(void)
{
    uint32_t sum = 0;
    rt_mem = rt_reserve();
    for (int t = 0; t < 24; t++) reverb(3 + (t & 1), t < 12 ? 100 : 1 + t, t % 3 == 0, &sum);
    matrices();
    printf("the same as a sample at a time (%08X), and as plain sums\n", sum);
}
