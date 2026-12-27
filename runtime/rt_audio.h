/* Sound: the mixer (ax_mix.c), and its thread and the way out to the speakers (rt_audio.c). */
#pragma once
#include "rt_sys.h"
#include <stddef.h>
#include <stdlib.h>

enum { AX_FRAME = 96 }; /* samples in a mix: 3 ms at 32 kHz */

/* Runs a command list, in the host's byte order; how many voices played, or a negative number at a command it doesn't know */
int ax_run(const uint16_t *list, uint32_t words);

void audio_mix(uint32_t list, uint32_t words);     /* takes a list from the game's memory and has it run on a thread */
int audio_mixed(void);                             /* the last list is done: what it wrote may be read */
void audio_play(uint32_t samples, uint32_t bytes); /* right and left in turn, 16 bits, 32 kHz: the output's DMA */
void audio_report(void);
