/* Runs the recompiled test program and prints its results. */
#include "ppc_rt.h"
#include <stdio.h>
#include <stdlib.h>
int main(int argc, char **argv)
{
    Ctx c = {0};
    if (argc < 3 || !rt_init() || !rt_load_image(argv[1])) { fprintf(stderr, "no image\n"); return 1; }
    uint32_t results = (uint32_t)strtoul(argv[2], NULL, 16);
    c.r[1] = 0x81700000u;
    rt_call(&c, rt_entry);
    for (int i = 0; i < 64; i++) printf("%08X\n", rt_r32(results + 4 * i));
    return c.r[1] != 0x81700000u;
}
