/* SPDX-License-Identifier: GPL-3.0-only
 * Runs random command lists through the mixer and prints a hash of all it wrote. The mixer gave the same as the C++ one
 * it was ported from on 4000 lists of this kind; the hash in run_tests.py keeps it so, in both byte orders. */
#include "rt_audio.h"
#include <stdio.h>

#include "rt_memory.h"
uint8_t *rt_mem;
static uint32_t seed = 1;
static uint32_t any(uint32_t n) { seed = seed * 1664525 + 1013904223; return (seed >> 9) % n; }
static void w16(uint32_t a, uint32_t v) { uint8_t *p = rt_ptr(a); p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void w32(uint32_t a, uint32_t v) { w16(a, v >> 16); w16(a + 2, v); }

int main(void)
{
    enum { SAMPLES = 0x10100000, VOICES = 0x80200000, BUFFERS = 0x90300000, TABLE = 0x80300000, VOICE = 0x140 };
    static const uint8_t formats[4] = {0, 0, 0x0A, 0x19};
    uint32_t hash = 2166136261u, played = 0;
    rt_mem = rt_reserve();
    if (!rt_mem) return 1;
    for (uint32_t i = 0; i < 0x40000; i++) w16(SAMPLES + i * 2, any(65536));
    for (uint32_t i = 0; i < 0x1000; i++) w16(TABLE + i * 2, any(65536));
    for (int round = 0; round < 1000; round++) {
        uint32_t n = any(9), buffer = BUFFERS + 0x1000;
        for (uint32_t i = 0; round % 4 == 0 && i < n; i++) {
            uint32_t p = VOICES + i * VOICE, format = formats[any(4)], start = (SAMPLES + any(0x2000)) * (format == 0 ? 2 : 1);
            if (format == 0x0A) start /= 2;
            uint32_t end = start + 40 + any(3000);
            if (!format) end = any(2) ? end & ~15u : (end & ~15u) + 1 + any(15);
            for (uint32_t k = 0; k < 0x128; k += 2) w16(p + k, any(65536));
            w16(p + 0x08, any(3)); w16(p + 0x0A, any(4)); w16(p + 0x10, any(5) != 0); w16(p + 0x12, any(2));
            w16(p + 0x6E, any(2)); w16(p + 0x70, format);
            w32(p + 0x72, start + 2); w32(p + 0x76, end); w32(p + 0x7A, start + 2 + any(16));
            for (uint32_t k = 0; k < 16; k++) w16(p + 0x7E + k * 2, format ? 0 : any(4096) - 2048);
            w32(p + 0xA6, 0x8000 + any(0x18000));
            w16(p + 0xBA, any(2)); w16(p + 0xC2, any(2)); w16(p + 0xD6, any(2)); w16(p + 0x114, any(3));
            for (uint32_t k = 0; k < 5; k++) { w16(p + 0xCC + k * 2, any(0x2000) - 0x1000); w16(p + 0x11E + k * 2, any(0x2000) - 0x1000); }
        }
        for (uint32_t i = 0; i < n; i++) w32(VOICES + i * VOICE, i + 1 < n ? VOICES + (i + 1) * VOICE : 0);
        for (uint32_t i = 0; i < 20; i++) { w32(BUFFERS + i * 6, any(3) ? 0 : any(200000) - 100000); w16(BUFFERS + i * 6 + 4, any(400) - 200); }
        for (uint32_t i = 0; round % 16 == 0 && i < 0x8000; i += 4) w32(buffer + i, any(1000000) - 500000);
        uint16_t list[128];
        uint32_t l = 0;
#define ADDRESS(a) (list[l++] = (uint16_t)((a) >> 16), list[l++] = (uint16_t)(a))
        list[l++] = 0; ADDRESS(BUFFERS);
        list[l++] = (uint16_t)(1 + any(3)); ADDRESS(buffer);
        if (n) { list[l++] = 4; ADDRESS(VOICES); }
        int four = any(2) != 0;
        if (four) for (uint32_t k = 0; k < 2; k++) { list[l++] = (uint16_t)(8 + k); list[l++] = (uint16_t)any(0x8001); for (uint32_t j = 0; j < 6; j++) ADDRESS(buffer + 0x1000 + k * 0x2000 + j * 0x480); }
        else for (uint32_t k = 0; k < 3; k++) { list[l++] = (uint16_t)(5 + k); list[l++] = (uint16_t)any(0x8001); ADDRESS(buffer + 0x1000 + k * 0x1000); ADDRESS(buffer + 0x1800 + k * 0x1000); }
        if (any(3)) { list[l++] = 10; list[l++] = 0x8000; list[l++] = 10; ADDRESS(TABLE); }
        list[l++] = 13; for (uint32_t j = 0; j < 4; j++) ADDRESS(buffer + 0x7000 + j * 0x40);
        list[l++] = four ? 12 : 11; list[l++] = (uint16_t)any(0x8001); ADDRESS(buffer); ADDRESS(buffer + 0x7800);
        list[l++] = 14;
        int r = ax_run(list, l);
        if (r < 0) { printf("command %d isn't known\n", -1 - r); return 1; }
        played += (uint32_t)r;
        for (uint32_t i = 0; i < 9 * VOICE; i++) hash = (hash ^ rt_ptr(VOICES)[i]) * 16777619;
        for (uint32_t i = 0; i < 0x8000; i++) hash = (hash ^ rt_ptr(buffer)[i]) * 16777619;
    }
    uint16_t bad[2] = {99, 0};
    if (ax_run(bad, 2) != -100) return 1;
    printf("%u voices, %08X\n", (unsigned)played, (unsigned)hash);
    return 0;
}
