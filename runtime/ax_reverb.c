/* The SDK's two reverbs, for three and for four channels. The game's sound driver calls one from an interrupt for each
 * 3 ms of sound, and the result is for the next mix: so it's done on the mixer's thread, and not in the game's time.
 *
 * The SDK goes sample by sample through a dozen delay lines for each channel. No line gives back what was put in it
 * sooner than its length, so here a whole run of samples goes through one line, then through the next: the same sums,
 * which the compiler can do four at a time. */
#include "rt_audio.h"
#include <string.h>

enum { FULL = AX_FRAME, SPACE = FULL + 4 };
typedef float Run[SPACE] __attribute__((aligned(16)));

/* The effect's structure in the game's memory: its fields, for so many channels, follow one another */
typedef struct {
    uint32_t early, early_at, early_len, early_gain, wait, wait_at, wait_len, comb, comb_at, comb_len, comb_gain, all, all_at, all_len,
             last, last_at, last_len, all_gain, low, low_gain, flags, cross, dry, side_in, side_out, mix, side_gain;
} Fields;
static Fields fields(uint32_t p, uint32_t channels)
{
    Fields f;
#define FIELD(name, words) f.name = p; p += (words) * 4
#define SKIP(words) p += (words) * 4
    FIELD(early, channels); FIELD(early_at, 3); FIELD(early_len, 1); SKIP(1); FIELD(early_gain, 3);
    FIELD(wait, channels); FIELD(wait_at, 1); FIELD(wait_len, 1); SKIP(1);
    FIELD(comb, channels * 3); FIELD(comb_at, 3); FIELD(comb_len, 3); SKIP(3); FIELD(comb_gain, 3);
    FIELD(all, channels * 2); FIELD(all_at, 2); FIELD(all_len, 2); SKIP(2);
    FIELD(last, channels); FIELD(last_at, channels); FIELD(last_len, channels); SKIP(channels);
    FIELD(all_gain, 1); FIELD(low, channels); FIELD(low_gain, 1); FIELD(flags, 1); SKIP(7);
    FIELD(cross, 1); SKIP(1); FIELD(dry, 1); FIELD(side_in, 1); FIELD(side_out, 1); FIELD(mix, 1); FIELD(side_gain, 1);
    return f;
}

static float real(uint32_t a) { return (float)rt_rf32(a); }

static void get(float *to, uint32_t from, uint32_t n)
{
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    memcpy(to, rt_ptr(from), n * 4);
#else
    for (uint32_t i = 0; i < n; i++) to[i] = real(from + i * 4);
#endif
}
static void put(uint32_t to, const float *from, uint32_t n)
{
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    memcpy(rt_ptr(to), from, n * 4);
#else
    for (uint32_t i = 0; i < n; i++) rt_wf32(to + i * 4, from[i]);
#endif
}
/* n floats of a line, from the place at on and round its end; the last n of a line of n are all of it */
static void take(float *to, uint32_t line, uint32_t at, uint32_t len, uint32_t n)
{
    uint32_t one = len - at < n ? len - at : n;
    get(to, line + at * 4, one);
    if (n > one) get(to + one, line, n - one);
}
static void leave(uint32_t line, uint32_t at, uint32_t len, const float *from, uint32_t n)
{
    uint32_t one = len - at < n ? len - at : n;
    put(line + at * 4, from, one);
    if (n > one) put(line, from + one, n - one);
}
static uint32_t later(uint32_t at, uint32_t len, uint32_t n) { return at + n >= len ? at + n - len : at + n; }

static void take_whole(float *to, uint32_t from, uint32_t more, uint32_t n)
{
    int32_t v[SPACE] __attribute__((aligned(16)));
    for (uint32_t i = 0; i < n; i++) v[i] = (int32_t)rt_r32(from + i * 4);
    if (more) for (uint32_t i = 0; i < n; i++) v[i] = (int32_t)((uint32_t)v[i] + rt_r32(more + i * 4));
    for (uint32_t i = 0; i < n; i++) to[i] = (float)v[i];
}
static void leave_whole(uint32_t to, const float *from, float gain, uint32_t n)
{
    int32_t v[SPACE] __attribute__((aligned(16)));
    for (uint32_t i = 0; i < n; i++) {
        float f = from[i] * gain;
#ifdef RT_PPC
        v[i] = (int32_t)f; /* the nearest there is when it's too big, as the game's */
#else
        v[i] = f >= 2147483648.0f ? 0x7FFFFFFF : f > -2147483648.0f ? (int32_t)f : -0x7FFFFFFF - 1;
#endif
    }
    for (uint32_t i = 0; i < n; i++) rt_w32(to + i * 4, (uint32_t)v[i]);
}

/* What comes out of an all-pass filter; its line gets what goes in with a part of it */
static void all_pass(float *restrict io, uint32_t line, uint32_t at, uint32_t len, float gain, uint32_t n)
{
    Run old, new;
    take(old, line, at, len, n);
    for (uint32_t i = 0; i < n; i++) {
        new[i] = io[i] + old[i] * gain;
        io[i] = old[i] - new[i] * gain;
    }
    leave(line, at, len, new, n);
}

static void run(uint32_t buffers, uint32_t effect, uint32_t channels)
{
    Fields f = fields(effect, channels);
    uint32_t side_in = rt_r32(f.side_in), side_out = rt_r32(f.side_out);
    uint32_t early_at[3], early_len = rt_r32(f.early_len), wait_at = rt_r32(f.wait_at), wait_len = rt_r32(f.wait_len);
    uint32_t comb_at[3], comb_len[3], all_at[2], all_len[2], last_at[4], last_len[4];
    float comb_gain[3], early_gain[3], low[4];
    float all_gain = real(f.all_gain), low_gain = real(f.low_gain), low_rest = 1.0f - low_gain;
    float dry = 0.6f * real(f.dry), cross = (channels == 3 ? 0.5f : 0.333333f) * real(f.cross);
    float mix = real(f.mix), side_gain = real(f.side_gain);
    /* As many samples at a time as the shortest line has; its length is one or more, whatever the game says */
    uint32_t most = FULL;
#define LENGTH(l) do { if (!(l)) (l) = 1; if ((l) < most) most = (l); } while (0)
    LENGTH(early_len);
    if (wait_len) LENGTH(wait_len);
    for (uint32_t k = 0; k < 3; k++) {
        early_at[k] = rt_r32(f.early_at + k * 4) % early_len;
        early_gain[k] = real(f.early_gain + k * 4);
        comb_len[k] = rt_r32(f.comb_len + k * 4);
        LENGTH(comb_len[k]);
        comb_at[k] = rt_r32(f.comb_at + k * 4) % comb_len[k];
        comb_gain[k] = real(f.comb_gain + k * 4);
    }
    for (uint32_t k = 0; k < 2; k++) {
        uint32_t behind = (early_at[2] + early_len - early_at[k]) % early_len; /* the tap reads what was put in so long before */
        if (behind && behind < most) most = behind;
        all_len[k] = rt_r32(f.all_len + k * 4);
        LENGTH(all_len[k]);
        all_at[k] = rt_r32(f.all_at + k * 4) % all_len[k];
    }
    for (uint32_t j = 0; j < channels; j++) {
        last_len[j] = rt_r32(f.last_len + j * 4);
        LENGTH(last_len[j]);
        last_at[j] = rt_r32(f.last_at + j * 4) % last_len[j];
        low[j] = real(f.low + j * 4);
    }

    for (uint32_t done = 0, n; done < FULL; done += n) {
        Run out[4];
        n = FULL - done < most ? FULL - done : most;
        for (uint32_t j = 0; j < channels; j++) {
            Run in, tap[3], sum, old;
            float *o = out[j];
            uint32_t line = rt_r32(f.early + j * 4);
            take_whole(in, rt_r32(buffers + j * 4) + done * 4, side_in ? rt_r32(side_in + j * 4) + done * 4 : 0, n);
            for (uint32_t k = 0; k < 3; k++) take(tap[k], line, early_at[k], early_len, n);
            leave(line, early_at[2], early_len, in, n);
            if (wait_len) {
                line = rt_r32(f.wait + j * 4);
                take(old, line, wait_at, wait_len, n);
                leave(line, wait_at, wait_len, in, n);
                memcpy(in, old, sizeof in);
            }
            memset(sum, 0, sizeof sum);
            for (uint32_t k = 0; k < 3; k++) {
                Run new;
                float gain = comb_gain[k];
                line = rt_r32(f.comb + (j * 3 + k) * 4);
                take(old, line, comb_at[k], comb_len[k], n);
                for (uint32_t i = 0; i < n; i++) {
                    new[i] = in[i] + old[i] * gain;
                    sum[i] += old[i];
                }
                leave(line, comb_at[k], comb_len[k], new, n);
            }
            for (uint32_t k = 0; k < 2; k++) all_pass(sum, rt_r32(f.all + (j * 2 + k) * 4), all_at[k], all_len[k], all_gain, n);
            float l = low[j];
            for (uint32_t i = 0; i < n; i++) sum[i] = l = low_rest * sum[i] + low_gain * l;
            low[j] = l;
            all_pass(sum, rt_r32(f.last + j * 4), last_at[j], last_len[j], all_gain, n);
            last_at[j] = later(last_at[j], last_len[j], n);
            for (uint32_t i = 0; i < n; i++)
                o[i] = sum[i] * dry + (early_gain[0] * tap[0][i] + early_gain[1] * tap[1][i] + early_gain[2] * tap[2][i]);
        }
        for (uint32_t j = 0; j < channels; j++) {
            Run all;
            const float *a = out[j ? 0 : 1], *b = out[j > 1 ? 1 : 2], *c = out[j > 2 ? 2 : 3], *me = out[j];
            if (channels == 3) for (uint32_t i = 0; i < n; i++) all[i] = me[i] + (a[i] + b[i]) * cross;
            else for (uint32_t i = 0; i < n; i++) all[i] = me[i] + (a[i] + b[i] + c[i]) * cross;
            leave_whole(rt_r32(buffers + j * 4) + done * 4, all, mix, n);
            if (side_out) leave_whole(rt_r32(side_out + j * 4) + done * 4, all, side_gain, n);
        }
        for (uint32_t k = 0; k < 3; k++) early_at[k] = later(early_at[k], early_len, n), comb_at[k] = later(comb_at[k], comb_len[k], n);
        for (uint32_t k = 0; k < 2; k++) all_at[k] = later(all_at[k], all_len[k], n);
        if (wait_len) wait_at = later(wait_at, wait_len, n);
    }

    for (uint32_t k = 0; k < 3; k++) rt_w32(f.early_at + k * 4, early_at[k]), rt_w32(f.comb_at + k * 4, comb_at[k]);
    for (uint32_t k = 0; k < 2; k++) rt_w32(f.all_at + k * 4, all_at[k]);
    if (wait_len) rt_w32(f.wait_at, wait_at);
    for (uint32_t j = 0; j < channels; j++) rt_w32(f.last_at + j * 4, last_at[j]), rt_wf32(f.low + j * 4, low[j]);
}
static void run3(uint32_t buffers, uint32_t effect) { run(buffers, effect, 3); }
static void run4(uint32_t buffers, uint32_t effect) { run(buffers, effect, 4); }

/* The list of the buffers is on the caller's stack: it goes in a copy, of which there are as many as effects can wait */
static void begin(Ctx *c, uint32_t channels)
{
    enum { COPIES = 32 };
    static uint32_t next;
    uint32_t flags = fields(c->r[4], channels).flags, v = rt_r32(flags);
    if (v) { rt_w32(flags, v & ~2u); return; } /* off, or being set up; or it was just now, and starts with the next */
    uint32_t copy = 0x80000000u + 0x01800000u + (next++ % COPIES) * 16; /* after the end of the game's MEM1 */
    for (uint32_t j = 0; j < channels; j++) memcpy(rt_ptr(copy + j * 4), rt_ptr(c->r[3] + j * 4), 4);
    audio_effect(channels == 3 ? run3 : run4, copy, c->r[4]);
}
void hle_AXFXReverbHiExpCallback(Ctx *c) { begin(c, 3); }
void hle_AXFXReverbStdExpCallback(Ctx *c) { begin(c, 4); }

/* Before its lines are given back; the interrupts are off here, so none begins meanwhile */
void orig_AXFXReverbHiExpFreeLines(Ctx *c);
void orig_AXFXReverbStdExpFreeLines(Ctx *c);
void hle_AXFXReverbHiExpFreeLines(Ctx *c) { audio_effects_done(); orig_AXFXReverbHiExpFreeLines(c); }
void hle_AXFXReverbStdExpFreeLines(Ctx *c) { audio_effects_done(); orig_AXFXReverbStdExpFreeLines(c); }
