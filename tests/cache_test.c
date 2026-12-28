/* The file of compiled shaders: kept, added to, cut short, damaged, and of another compiler. Each run of it is a process
 * of its own: cache_test FILE VERSION FROM TO finds what it can of those numbers, adds the rest, and says how many. */
#include "../runtime/gpu_cache.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
void rt_log(const char *format, ...) { (void)format; }

static uint32_t shader(uint32_t i, uint32_t *words, uint8_t *data, uint32_t *bytes)
{
    uint32_t n = 20 + i % 7;
    for (uint32_t k = 0; k < n; k++) words[k] = k == 9 ? i : k * 7;
    *bytes = 100 + i * 13 % 900;
    for (uint32_t k = 0; k < *bytes; k++) data[k] = (uint8_t)(i * 31 + k);
    return n;
}
int main(int argc, char **argv)
{
    if (argc != 5) return 2;
    uint32_t read = gpu_cache_open(argv[1], argv[2]), found = 0, words[32], bytes, got;
    uint8_t data[1100];
    for (uint32_t i = (uint32_t)atoi(argv[3]); i < (uint32_t)atoi(argv[4]); i++) {
        uint32_t n = shader(i, words, data, &bytes);
        const void *p = gpu_cache_find(words, n, &got);
        if (p && (got != bytes || memcmp(p, data, bytes) || (uintptr_t)p % 4)) { printf("another's\n"); return 1; }
        if (p) found++;
        else gpu_cache_add(words, n, data, bytes, 0);
        if (i % 50 == 49 && !gpu_cache_flush()) return 1;
        if (!gpu_cache_find(words, n, &got) || got != bytes) { printf("lost\n"); return 1; }
    }
    if (!gpu_cache_flush()) return 1;
    printf("%u %u\n", read, found);
    return 0;
}
