/* What the console's trap handler does by hand (runtime/rt_trap.c), against the instructions themselves, which qemu runs
 * at any address. Each stub takes the registers from a context laid out as the console's kernel does. */
#include "../runtime/rt_trap.h"
#include <stdio.h>
#include <string.h>

typedef void Stub(uint8_t *context);
extern const struct { uint32_t word; Stub *run; } insns[]; /* from run_tests.py */
extern const unsigned insn_count;

static uint32_t rnd(void) { static uint32_t s = 2463534242u; s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
static uint8_t memory[2][256] __attribute__((aligned(16)));

int main(void)
{
    int bad = 0;
    for (unsigned i = 0; i < insn_count; i++)
        for (int turn = 0; turn < 64; turn++) {
            static uint32_t c[2][(0x128 + 256) / 4] __attribute__((aligned(8)));
            uint32_t w = insns[i].word, off = 100 + rnd() % 8;
            for (unsigned k = 0; k < sizeof c[0] / 4; k++) c[0][k] = rnd();
            for (int k = 0; k < 32; k++) c[0][0x18 / 4 + k * 2] = 0;                  /* this CPU has 32 bits */
            for (int k = 0; k < 32; k++) { double d = (double)(float)((int32_t)rnd() * 1e-3); memcpy(&c[0][(0x128 + 8 * k) / 4], &d, 8); }
            for (int k = 0; k < 256; k++) memory[0][k] = memory[1][k] = (uint8_t)rnd();
            if (rnd() & 1) for (int k = 64; k < 192; k += 4) memory[0][k + (off & 3)] = memory[1][k + (off & 3)] = 0x42;
            c[0][(0x18 + 8 * 5 + 4) / 4] = off - 60;
            memcpy(c[1], c[0], sizeof c[0]);
            for (int k = 0; k < 2; k++) c[k][(0x18 + 8 * 4 + 4) / 4] = (uint32_t)memory[k] + 60 + (w >> 26 == 31 ? 0 : off - 100);
            insns[i].run((uint8_t *)c[0]);
            if (!rt_trap_step((uint8_t *)c[1], w, TRAP_CROOKED)) { printf("%08X isn't known\n", w); bad++; break; }
            uint32_t *r4 = &c[1][(0x18 + 8 * 4 + 4) / 4];
            *r4 += (uint32_t)(memory[0] - memory[1]);
            c[1][(0x18 + 8 * 7) / 4] = 0; /* a half's sign goes on to 64 bits, which this CPU doesn't have */
            if (memcmp(c[0], c[1], sizeof c[0]) || memcmp(memory[0], memory[1], 256)) { printf("%08X differs\n", w); bad++; break; }
            /* with nothing at the address a load gives 0, and a store does nothing */
            *r4 = 0x4BFFFF00;
            if (!rt_trap_step((uint8_t *)c[1], w, TRAP_ACCESS)) { printf("%08X isn't known\n", w); bad++; break; }
        }
    static uint32_t c[(0x128 + 256) / 4];
    memset(c, 0x55, sizeof c);
    if (!rt_trap_step((uint8_t *)c, 0x80640008, TRAP_ACCESS) || c[(0x18 + 8 * 3 + 4) / 4]) { printf("a load from nowhere isn't 0\n"); bad++; }
    if (rt_trap_step((uint8_t *)c, 0x7C632214, TRAP_ACCESS) || rt_trap_step((uint8_t *)c, 0, 0xC000001Du)) { printf("an addition was taken for a load\n"); bad++; }
    printf("trap: %u instructions, %d wrong\n", insn_count, bad);
    return bad != 0;
}
