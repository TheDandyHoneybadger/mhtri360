#pragma once
#include <stdint.h>
enum { TRAP_ACCESS = 0xC0000005u, TRAP_CROOKED = 0x80000002u };
void rt_trap_start(void);  /* from here on a trap is told of in the log, and the game goes on when it can */
void rt_trap_report(void);
/* Does what the instruction w meant to, on the registers in context: byte by byte, or with nothing there. 0: it can't. */
int rt_trap_step(uint8_t *context, uint32_t w, uint32_t code);
