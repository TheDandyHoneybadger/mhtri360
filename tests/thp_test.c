/* SPDX-License-Identifier: GPL-3.0-only
 * thp_test <picture without FF stuffing> <width> <height> [times]: decodes it and writes the three planes, line by line */
#include "ppc_rt.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "rt_memory.h"
uint8_t *rt_mem;
int thp_decode(const uint8_t *data, uint32_t room, uint8_t *const plane[3], const uint32_t space[3]);

int main(int argc, char **argv)
{
    static uint8_t data[1 << 21], out[3][1 << 20] __attribute__((aligned(32)));
    uint8_t *plane[3] = {out[0], out[1], out[2]};
    uint32_t space[3] = {sizeof out[0], sizeof out[1], sizeof out[2]};
    FILE *f = fopen(argv[1], "rb");
    if (!f || argc < 4) return 2;
    uint32_t n = (uint32_t)fread(data, 1, 1 << 20, f), w = (uint32_t)atoi(argv[2]), h = (uint32_t)atoi(argv[3]);
    fclose(f);
    int times = argc > 4 ? atoi(argv[4]) : 1, r = 0;
    clock_t start = clock();
    for (int i = 0; i < times; i++) r = thp_decode(data, sizeof data, plane, space);
    if (times > 1) fprintf(stderr, "%.2f ms each\n", (double)(clock() - start) * 1000 / CLOCKS_PER_SEC / times);
    if (r) { printf("error %d", r); return 0; }
    for (uint32_t cut = 0; cut < n; cut += 97) { /* a picture that ends early, or is wrong, mustn't crash */
        uint8_t was = data[cut];
        static uint8_t rest[3][1 << 20] __attribute__((aligned(32)));
        uint8_t *there[3] = {rest[0], rest[1], rest[2]};
        thp_decode(data, cut, there, space);
        data[cut] ^= (uint8_t)(cut * 7 | 1);
        thp_decode(data, sizeof data, there, space);
        data[cut] = was;
        if (cut > 97 * 40) break;
    }
    for (int p = 0; p < 3; p++, w = p == 1 ? w / 2 : w, h = p == 1 ? h / 2 : h)
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) putchar(out[p][(y / 4 * 4) * w + x / 8 * 32 + y % 4 * 8 + x % 8]);
    return 0;
}
