/* The Wii's audio mixer: what Nintendo's AX program does on the DSP, a command list at a time.
 * SPDX-License-Identifier: GPL-3.0-only
 * Ported to C from runtime/src/hle/audio (ax_mix.cpp, ax_internal.h, ax_mix_kernels.h) of
 *   https://github.com/Matherzinho/NSMBW---Xbox-360-Port, by Matherzin / Lil Matt, itself built on
 *   https://github.com/ral1009/NSMBWiicompiled and https://github.com/patchzyy/Wiicompiled (GPL-3.0),
 *   whose mixer follows Dolphin's AXWii (GPL-2.0-or-later).
 * Changed in 2026: C instead of C++, the one voice layout and command set of Monster Hunter Tri's AX library, and no
 * shadow copies: the game hears that a list is done only once it is, as from the DSP. */
#include "rt_audio.h"

enum { FRAME = AX_FRAME, WM_FRAME = 18 };
enum { MAIN_L, MAIN_R, MAIN_S, AUXA_L, AUXA_R, AUXA_S, AUXB_L, AUXB_R, AUXB_S, AUXC_L, AUXC_R, AUXC_S, WM0, BUSES = WM0 + 8 };

typedef struct { uint16_t volume, delta; } Volume;
typedef struct { uint16_t on; int16_t yn1; uint16_t a0; int16_t b0; } Lpf;
typedef struct { uint16_t on; int16_t xn1, xn2, yn1, yn2, b0, b1, b2, a1, a2; } Biquad;
typedef struct {
    uint16_t next_hi, next_lo, this_hi, this_lo, src_type, coef_select, control_hi, control_lo, running, is_stream;
    Volume mix[12];          /* main L R, aux A L R, aux B L R, aux C L R, then the four surrounds */
    uint16_t delay[7];       /* the time delay between the ears: not mixed in */
    int16_t depop[12];       /* the lefts, the rights, the surrounds */
    uint16_t envelope, envelope_delta;
    uint16_t looping, format, loop_hi, loop_lo, end_hi, end_lo, cur_hi, cur_lo;
    int16_t coefs[16];
    uint16_t gain, pred_scale;
    int16_t yn1, yn2;
    uint16_t ratio_hi, ratio_lo, frac;
    int16_t last[4];
    uint16_t loop_pred_scale;
    int16_t loop_yn1, loop_yn2;
    Lpf lpf;
    Biquad biquad;
    uint16_t remote, remote_control;
    Volume remote_mix[8];    /* main and aux of each remote in turn */
    int16_t remote_depop[8]; /* the four mains, then the four auxes */
    uint16_t remote_frac;
    int16_t remote_last[4];
    union { uint16_t on; Lpf lpf; Biquad biquad; } remote_iir;
} Voice;
_Static_assert(offsetof(Voice, format) == 0x70 && offsetof(Voice, ratio_hi) == 0xA6 && offsetof(Voice, lpf) == 0xBA
               && offsetof(Voice, biquad) == 0xC2 && offsetof(Voice, remote_mix) == 0xDA && sizeof(Voice) == 0x128, "the DSP's layout");

static const uint8_t coef_bytes[4096] = {
#include "dsp_coef.inc"
};
static int16_t coefs[2048];
static int have_coefs;
static int32_t bus[BUSES][FRAME];
static uint16_t last_main = 0x8000, last_aux[3] = {0x8000, 0x8000, 0x8000};
static uint32_t squeeze;                     /* the compressor's place in its table */

static inline int32_t clamp16(int64_t v) { return v < -0x8000 ? -0x8000 : v > 0x7FFF ? 0x7FFF : (int32_t)v; }
static inline uint32_t hilo(uint32_t hi, uint32_t lo) { return hi << 16 | lo; }

/* ---- memory ---- */
static uint8_t *at(uint32_t a, uint32_t size)
{
    a &= 0x3FFFFFFF;                         /* the DSP's addresses are physical */
    return a && rt_range(a, size) ? rt_ptr(a) : NULL;
}
static void copy16(void *to, const void *from, uint32_t bytes) /* between the game's order and the host's */
{
    uint16_t *t = to;
    const uint16_t *f = from;
    for (uint32_t i = 0; i < bytes / 2; i++) t[i] = RT_BE(16, f[i]);
}
static void load32(int32_t *to, uint32_t a)
{
    const uint32_t *p = (const uint32_t *)at(a, FRAME * 4);
    for (int i = 0; i < FRAME; i++) to[i] = p ? (int32_t)RT_BE(32, p[i]) : 0;
}
static void store32(uint32_t a, const int32_t *from)
{
    uint32_t *p = (uint32_t *)at(a, FRAME * 4);
    if (p) for (int i = 0; i < FRAME; i++) p[i] = RT_BE(32, (uint32_t)from[i]);
}

/* ---- a voice ---- */
typedef struct { uint32_t begin; const uint8_t *host; } Window; /* a page of samples */
static inline uint32_t sample_byte(Window *w, uint32_t a)
{
    static const uint8_t silence[4096];
    if ((a & ~4095u) != w->begin || !w->host) {
        w->begin = a & ~4095u;
        if (!(w->host = at(w->begin, 4096))) w->host = w->begin ? silence : rt_mem;
    }
    return w->host[a & 4095];
}

/* Reads, decodes and resamples; everything that changes at each sample stays in locals: on Xenon a store that is read
 * back at once costs some 40 cycles. */
static void resample(Voice *v, int16_t *out, uint32_t count)
{
    const int16_t *bank = v->coef_select < 4 ? coefs + v->coef_select * 0x200 : NULL;
    const int poly = v->src_type == 0 && bank, direct = v->src_type > 1;
    const uint32_t start = hilo(v->loop_hi, v->loop_lo) & 0x3FFFFFFF, end = hilo(v->end_hi, v->end_lo) & 0x3FFFFFFF;
    const uint32_t size = v->format & 3, decode = v->format >> 2 & 3, scaling = v->format >> 4 & 3;
    const uint32_t shift = scaling == 1 ? 0 : scaling == 2 ? 16 : 11, ratio = direct ? 0x10000 : hilo(v->ratio_hi, v->ratio_lo);
    const int32_t gain = (int16_t)v->gain;
    uint32_t cur = hilo(v->cur_hi, v->cur_lo) & 0xBFFFFFFF, ps = v->pred_scale & 0x7F, pos = direct ? 0 : v->frac;
    int32_t yn1 = v->yn1, yn2 = v->yn2, c1 = v->coefs[(ps >> 4) * 2], c2 = v->coefs[(ps >> 4) * 2 + 1];
    int32_t s0 = v->last[0], s1 = v->last[1], s2 = v->last[2], s3 = v->last[3];
    int stopped = 0;
    Window w = {0, NULL};
    for (uint32_t i = 0; i < count; i++) {
        for (pos += ratio; pos >= 0x10000; pos -= 0x10000) {
            int32_t value = 0;
            s0 = s1; s1 = s2; s2 = s3;
            if (!stopped) {
                uint32_t raw = 0, step = 2;
                if (size == 0) { raw = sample_byte(&w, cur >> 1); raw = cur & 1 ? raw & 15 : raw >> 4; }
                else if (size == 1) raw = sample_byte(&w, cur);
                else if (size == 2) raw = sample_byte(&w, cur * 2) << 8 | sample_byte(&w, cur * 2 + 1);
                if (decode == 0) { /* ADPCM: eight bytes of a header and fourteen samples */
                    int32_t nibble = (int32_t)((raw & 15) ^ 8) - 8;
                    value = (1 << (ps & 15)) * nibble + (int32_t)((0x400 + (int64_t)c1 * yn1 + (int64_t)c2 * yn2) >> 11);
                    value = value < -0x7FFF ? -0x7FFF : value > 0x7FFF ? 0x7FFF : value;
                    cur++;
                    if ((end & 15) == 0 && cur == end) cur = start + 1;
                    else if ((end & 15) == 1 && cur == end - 1) cur = start;
                    else if ((cur & 15) == 0) {
                        ps = sample_byte(&w, cur >> 1) & 0x7F;
                        c1 = v->coefs[(ps >> 4) * 2];
                        c2 = v->coefs[(ps >> 4) * 2 + 1];
                        cur += 2;
                        step += 2;
                    }
                } else {
                    value = (int16_t)(((gain * (int16_t)raw) >> shift) + ((c1 * yn1) >> shift) + ((c2 * yn2) >> shift));
                    if (decode != 1) cur++;
                }
                yn2 = yn1;
                yn1 = value;
                if (cur == end + step - 1) {
                    cur = start;
                    if (v->looping) {
                        ps = v->loop_pred_scale & 0x7F;
                        c1 = v->coefs[(ps >> 4) * 2];
                        c2 = v->coefs[(ps >> 4) * 2 + 1];
                        if (v->is_stream != 1) { yn1 = v->loop_yn1; yn2 = v->loop_yn2; }
                    } else { stopped = 1; v->running = 0; }
                }
                cur &= 0xBFFFFFFF;
            }
            s3 = value;
        }
        if (direct) out[i] = (int16_t)s3;
        else if (poly) {
            const int16_t *c = bank + (pos >> 9) * 4;
            out[i] = (int16_t)clamp16(((int64_t)s0 * c[0] + (int64_t)s1 * c[1] + (int64_t)s2 * c[2] + (int64_t)s3 * c[3]) >> 15);
        } else out[i] = (int16_t)(((int64_t)s0 * (0x10000 - pos) + (int64_t)s1 * pos) >> 16);
    }
    v->last[0] = (int16_t)s0; v->last[1] = (int16_t)s1; v->last[2] = (int16_t)s2; v->last[3] = (int16_t)s3;
    if (!direct) v->frac = (uint16_t)pos;
    v->cur_hi = (uint16_t)(cur >> 16); v->cur_lo = (uint16_t)cur;
    v->yn1 = (int16_t)yn1; v->yn2 = (int16_t)yn2;
    v->pred_scale = (uint16_t)ps;
}

static void low_pass(int16_t *s, uint32_t count, Lpf *f)
{
    int32_t y = f->yn1;
    for (uint32_t i = 0; i < count; i++) s[i] = (int16_t)(y = clamp16(((int64_t)f->a0 * s[i] + (int64_t)f->b0 * y) >> 15));
    f->yn1 = (int16_t)y;
}
static void biquad(int16_t *s, uint32_t count, Biquad *f)
{
    int32_t x1 = f->xn1, x2 = f->xn2, y1 = f->yn1, y2 = f->yn2;
    for (uint32_t i = 0; i < count; i++) {
        int32_t x = s[i];
        int64_t v = (int64_t)f->b0 * x + (int64_t)f->b1 * x1 + (int64_t)f->b2 * x2 + (int64_t)f->a1 * y1 + (int64_t)f->a2 * y2;
        v *= 4;
        v += v & 0x10000 ? 0x8000 : 0x7FFF;
        x2 = x1; x1 = x;
        y2 = y1; y1 = clamp16(v >> 16);
        s[i] = (int16_t)y1;
    }
    f->xn1 = (int16_t)x1; f->xn2 = (int16_t)x2; f->yn1 = (int16_t)y1; f->yn2 = (int16_t)y2;
}
static void mix_add(int32_t *to, const int16_t *s, uint32_t count, Volume *v, int16_t *depop, int ramp)
{
    uint32_t volume = v->volume, delta = ramp ? v->delta : 0;
    int32_t last = *depop;
    for (uint32_t i = 0; i < count; i++) {
        last = clamp16((s[i] * (int64_t)volume) >> 15);
        to[i] += last;
        volume = (volume + delta) & 0xFFFF;
    }
    v->volume = (uint16_t)volume;
    *depop = (int16_t)last;
}

static void voice(Voice *v)
{
    int16_t s[FRAME];
    resample(v, s, FRAME);
    uint32_t volume = v->envelope;
    for (int i = 0; i < FRAME; i++) {
        s[i] = (int16_t)clamp16((s[i] * (int64_t)volume) >> 15);
        volume = (volume + v->envelope_delta) & 0xFFFF;
    }
    v->envelope = (uint16_t)volume;
    if (v->lpf.on) low_pass(s, FRAME, &v->lpf);
    if (v->biquad.on) biquad(s, FRAME, &v->biquad);

    /* Five bits for the main mix and each aux: left, right, both with their ramps, surround, surround with its ramp */
    uint32_t control = hilo(v->control_hi, v->control_lo);
    static const uint8_t first_bit[4] = {0, 16, 21, 26};
    for (int m = 0; m < 4; m++) {
        uint32_t b = control >> first_bit[m];
        int both = b >> 2 & 1;
        if (b & 5) mix_add(bus[m * 3], s, FRAME, &v->mix[m * 2], &v->depop[m], both);
        if (b & 6) mix_add(bus[m * 3 + 1], s, FRAME, &v->mix[m * 2 + 1], &v->depop[4 + m], both);
        if (b & 0x18) mix_add(bus[m * 3 + 2], s, FRAME, &v->mix[8 + m], &v->depop[8 + m], b >> 4 & 1);
    }
    if (!v->remote) return;
    if (v->remote_iir.on == 2) biquad(s, FRAME, &v->remote_iir.biquad);
    else if (v->remote_iir.on) low_pass(s, FRAME, &v->remote_iir.lpf);
    int16_t wm[WM_FRAME];
    int32_t s0 = v->remote_last[0], s1 = v->remote_last[1], s2 = v->remote_last[2], s3 = v->remote_last[3];
    uint32_t pos = v->remote_frac, next = 0;
    for (int i = 0; i < WM_FRAME; i++) {
        for (pos += 0x55555; pos >= 0x10000; pos -= 0x10000) { s0 = s1; s1 = s2; s2 = s3; s3 = s[next < FRAME ? next : FRAME - 1]; next++; }
        const int16_t *c = coefs + (pos >> 9) * 4;
        wm[i] = (int16_t)clamp16(((int64_t)s0 * c[0] + (int64_t)s1 * c[1] + (int64_t)s2 * c[2] + (int64_t)s3 * c[3]) >> 15);
    }
    v->remote_last[0] = (int16_t)s0; v->remote_last[1] = (int16_t)s1; v->remote_last[2] = (int16_t)s2; v->remote_last[3] = (int16_t)s3;
    v->remote_frac = (uint16_t)pos;
    for (int i = 0; i < 8; i++) {
        uint32_t mode = v->remote_control >> (i * 2) & 3;
        if (mode) mix_add(bus[WM0 + i], wm, WM_FRAME, &v->remote_mix[i], &v->remote_depop[(i & 1) * 4 + i / 2], mode >> 1);
    }
}

static uint32_t voices(uint32_t a)
{
    uint32_t n = 0;
    for (int guard = 0; guard < 256; guard++) {
        uint8_t *p = at(a, sizeof(Voice));
        if (!p) break;
        const uint16_t *h = (const uint16_t *)p;
        a = hilo(RT_BE(16, h[0]), RT_BE(16, h[1]));
        if (RT_BE(16, h[8]) != 1) continue; /* not running */
        Voice v;
        copy16(&v, p, sizeof v);
        voice(&v);
        copy16(p, &v, sizeof v);
        n++;
    }
    return n;
}

/* ---- the other commands ---- */
static void set_up(uint32_t a) /* what is left of voices that stopped fades out on each bus */
{
    const uint8_t *p = at(a, BUSES * 6);
    for (int b = 0; b < BUSES; b++) {
        uint16_t w[3] = {0, 0, 0};
        if (p) copy16(w, p + b * 6, 6);
        int32_t from = (int32_t)hilo(w[0], w[1]), n = b < WM0 ? FRAME : WM_FRAME;
        for (int i = 0; i < n; i++) bus[b][i] = from ? from + i * (int16_t)w[2] : 0;
    }
}
static void ramp_to(uint16_t *out, uint16_t *last, uint16_t to)
{
    float v = *last, d = ((float)to - (float)*last) / FRAME;
    for (int i = 0; i < FRAME; i++) { v += d; out[i] = (uint16_t)v; }
    *last = to;
}
static void mix_in(int32_t *to, uint32_t from, const uint16_t *ramp)
{
    int32_t t[FRAME];
    load32(t, from);
    for (int i = 0; i < FRAME; i++) to[i] += (int32_t)(((int64_t)t[i] * ramp[i]) >> 15);
}
static void compress(uint32_t threshold, uint32_t release, uint32_t table)
{
    int loud = 0;
    uint32_t at_frame;
    for (int i = 0; i < FRAME && !loud; i++)
        loud = llabs((long long)bus[MAIN_L][i]) > threshold || llabs((long long)bus[MAIN_R][i]) > threshold;
    if (loud) { at_frame = squeeze; squeeze = release; }
    else if (squeeze) at_frame = 11 + --squeeze;
    else return;
    const uint16_t *p = (const uint16_t *)at(table + at_frame * FRAME * 2, FRAME * 2);
    if (!p) return;
    for (int i = 0; i < FRAME; i++) {
        uint16_t c = RT_BE(16, p[i]);
        bus[MAIN_L][i] = (int32_t)(((int64_t)bus[MAIN_L][i] * c) >> 15);
        bus[MAIN_R][i] = (int32_t)(((int64_t)bus[MAIN_R][i] * c) >> 15);
    }
}
static void put_out(uint32_t samples, uint32_t surround, uint16_t volume, int dpl2)
{
    uint16_t ramp[FRAME];
    ramp_to(ramp, &last_main, volume);
    store32(surround, bus[MAIN_S]);
    if (dpl2) store32(surround + FRAME * 4, bus[AUXC_L]);
    uint16_t *p = (uint16_t *)at(samples, FRAME * 4);
    for (int i = 0; i < FRAME; i++) {
        int32_t l = clamp16(((int64_t)bus[MAIN_L][i] * ramp[i]) >> 15), r = clamp16(((int64_t)bus[MAIN_R][i] * ramp[i]) >> 15);
        bus[MAIN_L][i] = l;
        bus[MAIN_R][i] = r;
        if (p) { p[i * 2] = RT_BE(16, (uint16_t)r); p[i * 2 + 1] = RT_BE(16, (uint16_t)l); }
    }
}

int ax_run(const uint16_t *list, uint32_t words)
{
    static const uint8_t operands[15] = {2, 2, 2, 2, 2, 5, 5, 5, 13, 13, 4, 5, 5, 8, 0};
    uint32_t i = 0, playing = 0;
    int32_t t[FRAME];
    uint16_t ramp[FRAME];
    if (!have_coefs) {
        copy16(coefs, coef_bytes, sizeof coefs);
        have_coefs = 1;
    }
    while (i < words) {
        uint32_t cmd = list[i++];
        if (cmd > 14 || operands[cmd] > words - i) return -1 - (int)cmd;
        const uint16_t *o = list + i;
        i += operands[cmd];
#define ADDRESS(n) hilo(o[n], o[(n) + 1])
        switch (cmd) {
        case 0: set_up(ADDRESS(0)); break;
        case 1: case 2: /* last frame's surround into both sides */
            load32(t, ADDRESS(0));
            for (int k = 0; k < FRAME; k++) { int32_t s = cmd == 2 ? -t[k] : t[k]; bus[MAIN_L][k] += s; bus[MAIN_R][k] += s; }
            break;
        case 3:
            load32(t, ADDRESS(0));
            for (int k = 0; k < FRAME; k++) bus[MAIN_L][k] += t[k];
            load32(t, ADDRESS(0) + FRAME * 4);
            for (int k = 0; k < FRAME; k++) bus[MAIN_R][k] -= t[k];
            break;
        case 4: playing += voices(ADDRESS(0)); break;
        case 5: case 6: case 7: { /* an aux out to the game's effects, and what they made of the last one in */
            uint32_t aux = cmd - 5;
            ramp_to(ramp, &last_aux[aux], o[0]);
            for (uint32_t k = 0; k < 3; k++) if (ADDRESS(1)) store32(ADDRESS(1) + k * FRAME * 4, bus[AUXA_L + aux * 3 + k]);
            for (uint32_t k = 0; k < 3; k++) mix_in(bus[MAIN_L + k], ADDRESS(3) + k * FRAME * 4, ramp);
            break;
        }
        case 8: case 9: { /* the same with four channels */
            uint32_t aux = cmd - 8;
            static const uint8_t to[4] = {MAIN_L, MAIN_R, MAIN_S, AUXC_L};
            for (uint32_t k = 0; k < 3; k++) store32(ADDRESS(1) + k * FRAME * 4, bus[AUXA_L + aux * 3 + k]);
            store32(ADDRESS(3), bus[AUXC_R + aux]);
            ramp_to(ramp, &last_aux[aux], o[0]);
            for (uint32_t k = 0; k < 4; k++) mix_in(bus[to[k]], ADDRESS(5 + k * 2), ramp);
            break;
        }
        case 10: compress(o[0], o[1], ADDRESS(2)); break;
        case 11: case 12: put_out(ADDRESS(3), ADDRESS(1), o[0], cmd == 12); break;
        case 13: /* the remotes' speakers */
            for (uint32_t k = 0; k < 4; k++) {
                uint16_t *p = (uint16_t *)at(ADDRESS(k * 2), WM_FRAME * 2);
                for (int j = 0; p && j < WM_FRAME; j++) p[j] = RT_BE(16, (uint16_t)clamp16(bus[WM0 + k * 2][j]));
            }
            break;
        default: return (int)playing;
        }
    }
    return (int)playing;
}
