/* A module that the main program loads: built for the guest, linked as the game's own code does, and also natively. */
typedef unsigned u32; typedef int s32; typedef unsigned char u8;
extern u32 main_mix(u32 a, u32 b);   /* the main program's */
extern u32 main_value, main_table[4];
#ifdef NATIVE
#define SMALL_READ() main_value
#else
static u32 SMALL_READ(void) { u32 v; __asm__("lwz %0, main_value@sda21(0)" : "=r"(v)); return v; }
#endif
static u32 counter, cells[40];
#ifdef NATIVE
static u32 saved(u32 a, u32 b) { return main_mix(a, b) + a * 7 + b; }
static u32 passed(u32 a, u32 b) { return main_mix(a, b); }
#else
__asm__(".section .text\n.type saved,@function\nsaved:\n" /* with the main program's save helpers, as the game's modules */
    "stwu 1,-0x40(1)\n mflr 0\n stw 0,0x44(1)\n addi 11,1,0x40\n bl _savegpr_28\n mr 28,3\n mr 29,4\n bl main_mix\n mulli 31,28,7\n"
    "add 3,3,31\n add 3,3,29\n li 30,0\n addi 11,1,0x40\n bl _restgpr_28\n lwz 0,0x44(1)\n mtlr 0\n addi 1,1,0x40\n blr\n.size saved,.-saved\n");
u32 saved(u32 a, u32 b);
__asm__(".section .text\n.type passed,@function\npassed:\n" /* hands on arguments and result without a look at them */
    "stwu 1,-0x10(1)\n mflr 0\n stw 0,0x14(1)\n bl main_mix\n lwz 0,0x14(1)\n mtlr 0\n addi 1,1,0x10\n blr\n.size passed,.-passed\n");
u32 passed(u32 a, u32 b);
#endif
u32 seeds[6] = {3, 1, 4, 1, 5, 9};

static __attribute__((noinline)) s32 pick(s32 k, s32 a, s32 b)
{
    static const void *const jump[] = {&&l0, &&l1, &&l2, &&l3, &&l4, &&l5, &&l6};
    s32 v = 0;
    for (int n = 0; n < 3; n++) {
        if ((u32)k > 6) return v + 99;
        goto *jump[k];
l0:     v += a + b; k = 3; continue;
l1:     v ^= a * b; k = 5; continue;
l2:     v -= a; k = 0; continue;
l3:     v += (s32)main_mix((u32)v, (u32)b); k = 6; continue;
l4:     v = ~v; k = 1; continue;
l5:     v += b >> 3; k = 7; continue;
l6:     v <<= 1; k = 2;
    }
    return v;
}
/* reached only through the table */
static u32 op_add(u32 x) { return x + seeds[x % 6]; }
static u32 op_count(u32 x) { while (x > 7) { x -= 5; counter++; } return counter + x; }
static u32 op_cells(u32 x) { cells[x % 40] += x; return cells[(x * 7) % 40]; }
static u32 op_main(u32 x) { return main_mix(x, main_table[x & 3]) + SMALL_READ(); }
static u32 (*const ops[])(u32) = {op_add, op_count, op_cells, op_main};

u32 module_run(u32 *out)
{
    u32 n = 0;
    for (s32 k = -1; k < 8; k++) out[n++] = (u32)pick(k, k * 1000 - 77, 12345 - k);
    for (u32 i = 0; i < 24; i++) out[n++] = ops[i & 3](i * 13 + 5);
    for (u32 i = 1; i < 4; i++) { u32 a = i * 5, b = n * i, x = saved(i, n); out[n] = x + a * b; n++; }
    for (u32 i = 1; i < 4; i++) { u32 x = passed(i * 3, n); out[n] = x; n++; }
    main_value += n;
    out[n++] = counter;
    return n;
}
