/* SPDX-License-Identifier: GPL-3.0-only
 * The movies' pictures: THP frames, which are baseline JPEG without the zero after each FF, 4:2:0, into three planes
 * of 8x4 tiles. The SDK's decoder is paired-single assembly tuned to the Wii's CPU, and slow in translation; this one
 * does the same work with vectors of the host. */
#include "ppc_rt.h"

typedef float VecF __attribute__((vector_size(16)));
typedef int32_t VecI __attribute__((vector_size(16)));
typedef uint8_t VecB __attribute__((vector_size(16)));

enum { LOOK = 9 };
typedef struct {
    uint16_t look[1 << LOOK];   /* length << 8 | symbol for the codes of up to LOOK bits; 0 for the others */
    uint32_t end[17];           /* of each length, the code after the last one, left-aligned in 16 bits */
    int32_t first[17];          /* symbol index minus code */
    uint8_t symbols[256];
    int defined;
} Huffman;

static VecF scales[4][16];      /* two vectors a row */
static Huffman tables[2][2];    /* [AC][number] */
static const uint8_t order[64] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

static int build(Huffman *h, const uint8_t *counts, const uint8_t *symbols)
{
    uint32_t code = 0, n = 0;
    memset(h, 0, sizeof *h);
    for (int len = 1; len <= 16; len++, code <<= 1) {
        h->first[len] = (int32_t)n - (int32_t)code;
        for (int i = 0; i < counts[len - 1]; i++, n++, code++) {
            if (n > 255 || code >> len) return 0;
            h->symbols[n] = symbols[n];
            if (len <= LOOK)
                for (uint32_t k = 0; k < 1u << (LOOK - len); k++) h->look[code << (LOOK - len) | k] = (uint16_t)(len << 8 | symbols[n]);
        }
        h->end[len] = code << (16 - len);
    }
    return h->defined = 1;
}

/* The next 25 bits or more, at the top */
static inline uint32_t peek(const uint8_t *data, uint32_t bit)
{
    uint32_t v;
    memcpy(&v, data + (bit >> 3), 4);
    return RT_BE(32, v) << (bit & 7);
}
static inline uint32_t symbol(const Huffman *h, uint32_t bits, uint32_t *len)
{
    uint32_t v = h->look[bits >> (32 - LOOK)];
    if (__builtin_expect(v != 0, 1)) { *len = v >> 8; return v & 255; }
    uint32_t top = bits >> 16, n = LOOK + 1;
    while (n < 16 && top >= h->end[n]) n++;
    *len = n;
    return h->symbols[((int32_t)(top >> (16 - n)) + h->first[n]) & 255];
}
static inline int32_t extend(uint32_t bits, uint32_t size) /* size bits at the top: 0xxx is negative */
{
    int32_t v = (int32_t)(bits >> (32 - size));
    return bits >> 31 ? v : v - (1 << size) + 1;
}

/* One block; returns whether it has anything but its mean */
static int read_block(const uint8_t *data, uint32_t *at, const Huffman *dc, const Huffman *ac, int32_t *last, int32_t *block)
{
    uint32_t bit = *at, len, bits = peek(data, bit), s = symbol(dc, bits, &len) & 15;
    int any = 0;
    bit += len;
    if (s) { *last += extend(peek(data, bit), s); bit += s; }
    block[0] = *last = (int16_t)*last;
    for (int k = 1; k < 64; k++) {
        bits = peek(data, bit);
        s = symbol(ac, bits, &len);
        uint32_t size = s & 15;
        bit += len;
        if (!size) {
            if (s != 0xF0) break;
            k += 15;
            continue;
        }
        k += (int)(s >> 4);
        if (k > 63) break;
        bits = len + size <= 25 ? bits << len : peek(data, bit);
        block[order[k]] = extend(bits, size);
        bit += size;
        any = 1;
    }
    *at = bit;
    return any;
}

/* The inverse DCT of Arai, Agui and Nakajima in one direction, four columns at once; its factors are in the scales */
#define ALL(x) ((VecF){x, x, x, x})
static inline void transform(VecF *v)
{
    VecF a = v[0] + v[4], b = v[0] - v[4], c = v[2] + v[6], d = (v[2] - v[6]) * ALL(1.41421356f) - c;
    VecF e0 = a + c, e3 = a - c, e1 = b + d, e2 = b - d;
    VecF z13 = v[5] + v[3], z10 = v[5] - v[3], z11 = v[1] + v[7], z12 = v[1] - v[7];
    VecF o7 = z11 + z13, z5 = (z10 + z12) * ALL(1.84775907f);
    VecF o6 = z5 - z10 * ALL(2.61312593f) - o7, o5 = (z11 - z13) * ALL(1.41421356f) - o6, o4 = z5 - z12 * ALL(1.08239220f) - o5;
    v[0] = e0 + o7; v[7] = e0 - o7;
    v[1] = e1 + o6; v[6] = e1 - o6;
    v[2] = e2 + o5; v[5] = e2 - o5;
    v[3] = e3 + o4; v[4] = e3 - o4;
}
static inline void turn(VecF *v) /* a 4x4 square */
{
    const VecI lo = {0, 4, 1, 5}, hi = {2, 6, 3, 7};
    VecF a = __builtin_shuffle(v[0], v[2], lo), b = __builtin_shuffle(v[0], v[2], hi);
    VecF c = __builtin_shuffle(v[1], v[3], lo), d = __builtin_shuffle(v[1], v[3], hi);
    v[0] = __builtin_shuffle(a, c, lo); v[1] = __builtin_shuffle(a, c, hi);
    v[2] = __builtin_shuffle(b, d, lo); v[3] = __builtin_shuffle(b, d, hi);
}
static inline VecI pixels(VecF v)
{
    v = (v + ALL(1024.f)) * ALL(.125f);
    v = (VecF)((VecI)v & (v > ALL(0.f)));
    VecI over = v > ALL(255.f);
    return __builtin_convertvector((VecF)(((VecI)v & ~over) | ((VecI)ALL(255.f) & over)), VecI);
}
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define LOW 3
#else
#define LOW 0
#endif
/* to: the block's first tile; the next four rows are `below` bytes on */
static void write_block(const VecI *block, const VecF *scale, uint8_t *to, uint32_t below)
{
    const VecB low = {LOW, LOW + 4, LOW + 8, LOW + 12, LOW + 16, LOW + 20, LOW + 24, LOW + 28, LOW, LOW, LOW, LOW, LOW, LOW, LOW, LOW};
    const VecB both = {0, 1, 2, 3, 4, 5, 6, 7, 16, 17, 18, 19, 20, 21, 22, 23};
    VecF l[8], r[8];
    for (int i = 0; i < 8; i++) {
        l[i] = __builtin_convertvector(block[i * 2], VecF) * scale[i * 2];
        r[i] = __builtin_convertvector(block[i * 2 + 1], VecF) * scale[i * 2 + 1];
    }
    transform(l); transform(r);
    turn(l); turn(l + 4); turn(r); turn(r + 4);
    for (int i = 0; i < 4; i++) { VecF t = l[4 + i]; l[4 + i] = r[i]; r[i] = t; } /* l: the first four rows, turned */
    transform(l); transform(r);
    turn(l); turn(l + 4); turn(r); turn(r + 4);
    for (int half = 0; half < 2; half++, to += below) {
        const VecF *v = half ? r : l;
        for (int i = 0; i < 4; i += 2) {
            VecB a = __builtin_shuffle((VecB)pixels(v[i]), (VecB)pixels(v[i + 4]), low);
            VecB b = __builtin_shuffle((VecB)pixels(v[i + 1]), (VecB)pixels(v[i + 5]), low);
            a = __builtin_shuffle(a, b, both);
            *(VecB *)(void *)(to + i * 8) = a;
        }
    }
}
static void write_flat(int32_t dc, const VecF *scale, uint8_t *to, uint32_t below) /* a block of one colour */
{
    float v = ((float)dc * scale[0][0] + 1024.f) * .125f;
    int p = v <= 0 ? 0 : v >= 255 ? 255 : (int)v;
    memset(to, p, 32);
    memset(to + below, p, 32);
}

/* Returns 0, the SDK's error code, or -1 for what this decoder leaves to the SDK's. room: bytes there are at data */
int thp_decode(const uint8_t *data, uint32_t room, uint8_t *const plane[3], const uint32_t space[3])
{
    static const double aan[8] = {1, 1.387039845, 1.306562965, 1.175875602, 1, .785694958, .541196100, .275899379};
    uint32_t p = 0, width = 0, height = 0, restart = 0;
    uint8_t quant[3] = {0, 0, 0};
    const Huffman *dc[3], *ac[3];
    enum { MCU = 6 * 64 * 27 / 8 + 64 };                         /* no macroblock takes more bytes */
    tables[0][0].defined = tables[0][1].defined = tables[1][0].defined = tables[1][1].defined = 0;
    for (;;) {
        if (p + 4 > room) return -1;
        if (data[p++] != 0xFF) return 3;
        while (p + 4 < room && data[p] == 0xFF) p++;
        uint32_t marker = data[p++];
        if (marker == 0xD8) continue;
        if (marker != 0xC4 && marker != 0xC0 && marker != 0xDD && marker != 0xDB && marker != 0xDA && marker != 0xFE && marker >> 4 != 14) return 11;
        if (p + 2 > room) return -1;
        uint32_t end = p + (uint32_t)(data[p] << 8 | data[p + 1]);
        if (end > room || end < p + 2) return -1;
        p += 2;
        if (marker == 0xDB) {
            for (; p + 65 <= end; p += 65) {
                float s[64];
                if (data[p] > 3) return -1;
                for (int i = 0; i < 64; i++) s[order[i]] = (float)(data[p + 1 + i] * aan[order[i] >> 3] * aan[order[i] & 7]);
                memcpy(scales[data[p]], s, sizeof s);
            }
        } else if (marker == 0xC4) {
            while (p + 17 <= end) {
                uint32_t n = 0, id = data[p];
                for (int i = 1; i <= 16; i++) n += data[p + i];
                if ((id & 0xEE) || p + 17 + n > end || !build(&tables[id >> 4][id & 1], data + p + 1, data + p + 17)) return -1;
                p += 17 + n;
            }
        } else if (marker == 0xC0) {
            if (end - p < 15) return -1;
            if (data[p] != 8) return 10;
            height = (uint32_t)(data[p + 1] << 8 | data[p + 2]);
            width = (uint32_t)(data[p + 3] << 8 | data[p + 4]);
            if (data[p + 5] != 3) return 12;
            for (int i = 0; i < 3; i++) {
                if (data[p + 7 + i * 3] != (i ? 0x11 : 0x22)) return 19;
                quant[i] = data[p + 8 + i * 3];
                if (quant[i] > 3) return -1;
            }
        } else if (marker == 0xDD) {
            if (end - p < 2) return -1;
            restart = (uint32_t)(data[p] << 8 | data[p + 1]);
        } else if (marker == 0xDA) {
            if (end - p < 10) return -1;
            if (data[p] != 3) return 12;
            for (int i = 0; i < 3; i++) {
                uint32_t which = data[p + 2 + i * 2];
                if (which & 0xEE) return -1;
                dc[i] = &tables[0][which >> 4];
                ac[i] = &tables[1][which & 1];
                if (!dc[i]->defined || !ac[i]->defined) return 15;
            }
            p = end;
            break;
        }
        p = end;
    }
    if (!width || !height || (width & 15) || width > 4080) return -1;
    uint32_t step = width * 16, small = width * 4, rows = (height + 15) / 16;
    if (rows * step > space[0] || rows * small > space[1] || rows * small > space[2]) return -1;
    if (((uintptr_t)plane[0] | (uintptr_t)plane[1] | (uintptr_t)plane[2]) & 31) return -1;
    int32_t last[3] = {0, 0, 0};
    uint32_t bit = 0, left = restart;
    data += p;
    room -= p;
    for (uint32_t y = 0; y < rows; y++) {
        for (uint32_t x = 0; x < width / 16; x++) {
            if ((bit >> 3) + MCU > room) return -1;
            for (int i = 0; i < 6; i++) {
                VecI block[16];
                int c = i < 4 ? 0 : i - 3;
                memset(block, 0, sizeof block);
                uint8_t *to = i < 4 ? plane[0] + y * step + x * 64 + (i & 1) * 32 + (i >> 1) * width * 8 : plane[c] + y * small + x * 32;
                uint32_t below = i < 4 ? width * 4 : width * 2;
                if (read_block(data, &bit, dc[c], ac[c], &last[c], (int32_t *)block)) write_block(block, scales[quant[c]], to, below);
                else write_flat(last[c], scales[quant[c]], to, below);
            }
            if (restart && !--left) { /* the next one starts at a whole byte */
                left = restart;
                bit = (bit + 7) & ~7u;
                last[0] = last[1] = last[2] = 0;
            }
        }
    }
    return 0;
}

/* ---- in the game's place ---- */
#ifndef THP_ALONE
#include <time.h>
void orig_THPVideoDecode(Ctx *c);
static uint64_t now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}
static uint32_t room_at(uint32_t a) /* to the end of its memory */
{
    uint32_t top = a & 0x10000000u ? 0x04000000u : 0x01800000u, off = a & 0x0FFFFFFFu;
    return a && rt_is_ram(a) && off < top ? top - off : 0;
}
void hle_THPVideoDecode(Ctx *c) /* (frame, Y, U, V, work) */
{
    uint32_t space[3];
    uint8_t *plane[3];
    int good = rt_mfspr(c, 920) >> 28 & 1 && c->r[7] && room_at(c->r[3]);
    for (int i = 0; i < 3; i++) {
        space[i] = room_at(c->r[4 + i]);
        plane[i] = rt_ptr(c->r[4 + i]);
        good &= space[i] != 0;
    }
    static uint32_t pictures, us;
    uint64_t start = now_us();
    int result = good ? thp_decode(rt_ptr(c->r[3]), room_at(c->r[3]), plane, space) : -1;
    us += (uint32_t)(now_us() - start);
    if (++pictures == 300) {
        rt_log("[movie] 300 pictures, %u us each\n", (unsigned)(us / pictures));
        pictures = us = 0;
    }
    if (result >= 0) { c->r[3] = (uint32_t)result; return; }
    static int told;
    if (!told) rt_log("[movie] a picture for the SDK's own decoder\n");
    told = 1;
    orig_THPVideoDecode(c);
}
#endif
