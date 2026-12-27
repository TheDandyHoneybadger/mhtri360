/* <image> <module's file, linked for an address> <that address> <r13> <offset of module_run> <offset of the output> */
#include "ppc_rt.h"
#include <stdio.h>
#include <stdlib.h>
static uint32_t hex(const char *s) { return (uint32_t)strtoul(s, NULL, 16); }
int main(int argc, char **argv)
{
    Ctx c = {0};
    if (argc < 7 || !rt_init() || !rt_load_image(argv[1])) return 1;
    uint32_t at = hex(argv[3]), out = hex(argv[6]);
    FILE *f = fopen(argv[2], "rb");
    if (!f || !fread(rt_ptr(at), 1, 0x100000, f)) return 1;
    fclose(f);
    rt_module_loaded(at);
    c.r[1] = 0x81700000u;
    c.r[13] = hex(argv[4]);
    c.r[3] = out;
    rt_call(&c, at + hex(argv[5]));
    for (uint32_t i = 0, n = c.r[3]; i < n; i++) printf("%08X\n", rt_r32(out + 4 * i));
    printf("%s\n", strchr(rt_name(at + hex(argv[5]) + 8), ' ') + 1);
    return 0;
}
