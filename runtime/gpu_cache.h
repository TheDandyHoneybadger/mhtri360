/* gpu_cache.c: the compiled shaders of earlier runs. All but the writing is for one thread. */
#pragma once
#include <stdint.h>

uint32_t gpu_cache_open(const char *path, const char *version); /* how many there are */
const void *gpu_cache_find(const uint32_t *words, uint32_t n, uint32_t *bytes); /* aligned as words; stays */
void gpu_cache_add(const uint32_t *words, uint32_t n, const void *data, uint32_t bytes, int later); /* later: a thread writes it */
int gpu_cache_flush(void);                   /* what the thread does every 2 s */
void gpu_cache_thread(void);                 /* the GPU's: gives the writer its place among the console's threads */
