#pragma once
#include <stdint.h>
int gpu_restart(uint32_t *before, uint32_t *after); /* the GPU's status register, then and now; 0: it still doesn't answer */
int gpu_has_room(void);
