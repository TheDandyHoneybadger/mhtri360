/* Code as the game's compiler writes it and GCC doesn't: its save helpers, pairs of floats in registers that are saved
 * with both halves, tail calls through a table with the arguments left as they are, a call on a condition. */
typedef unsigned u32;
u32 results[64];
#include "helpers.h"
#define FN(name) ".globl " name "\n.type " name ",@function\n" name ":\n"
#define END(name) ".size " name ",.-" name "\n"
__asm__(
/* u32 inner(u32 a, u32 b): spoils r28-r31 and both halves of f30 and f31, and puts them back */
FN("inner")
"stwu 1,-0x60(1)\n mflr 0\n stw 0,0x64(1)\n addi 11,1,0x60\n bl _savefpr_30\n psq_st 30,0x40(1),0,0\n psq_st 31,0x38(1),0,0\n"
"addi 11,1,0x30\n bl _savegpr_28\n"
"mr 31,3\n mr 30,4\n mullw 29,31,30\n addi 28,29,7\n stw 28,8(1)\n stw 29,12(1)\n lfs 30,8(1)\n lfs 31,12(1)\n ps_merge00 31,31,30\n"
"cmpwi 31,100\n bltl leaf\n add 3,28,29\n xor 3,3,31\n"
"addi 11,1,0x30\n bl _restgpr_28\n psq_l 31,0x38(1),0,0\n psq_l 30,0x40(1),0,0\n addi 11,1,0x60\n bl _restfpr_30\n"
"lwz 0,0x64(1)\n mtlr 0\n addi 1,1,0x60\n blr\n" END("inner")
FN("leaf") "addi 28,28,1000\n blr\n" END("leaf")          /* one of the caller's own, on purpose */
/* u32 thunk(u32 which, u32 a, u32 b): goes on in a function from a table */
FN("first") "sub 3,4,5\n blr\n" END("first")
FN("second") "add 3,4,5\n slwi 3,3,2\n blr\n" END("second")
FN("thunk") "lis 12,table@ha\n addi 12,12,table@l\n slwi 0,3,2\n lwzx 12,12,0\n mtctr 12\n bctr\n" END("thunk")
/* the result of a call through a pointer, handed on by one that never names it */
FN("relay") "stwu 1,-0x10(1)\n mflr 0\n stw 0,0x14(1)\n lis 12,table@ha\n lwz 12,table@l(12)\n mtctr 12\n bctrl\n"
"lwz 0,0x14(1)\n mtlr 0\n addi 1,1,0x10\n blr\n" END("relay")
/* more arguments than go as C's; the one between sets the first alone */
FN("eight") "add 3,3,4\n add 3,3,5\n add 3,3,6\n add 3,3,7\n add 3,3,8\n slwi 9,9,4\n add 3,3,9\n slwi 10,10,8\n add 3,3,10\n blr\n" END("eight")
FN("seven") "li 3,1\n b eight\n" END("seven")
/* void half(float *p): saves one half of the registers and uses both, as the SDK's PSMTXConcat */
FN("half")
"stwu 1,-0x40(1)\n psq_l 0,0(3),0,0\n stfd 14,8(1)\n stfd 31,0x28(1)\n psq_l 31,8(3),0,0\n ps_add 14,0,31\n ps_mul 31,14,14\n"
"psq_st 31,0(3),0,0\n psq_st 14,8(3),0,0\n lfd 14,8(1)\n lfd 31,0x28(1)\n addi 1,1,0x40\n blr\n" END("half")
/* u32 wide(float *p, u32 a): a frame that psq_st doesn't reach over; keeps r30, r31 and f31 over the one above */
FN("wide")
"stwu 1,-0x1040(1)\n mflr 0\n stw 0,0x1044(1)\n stfd 31,0x1030(1)\n li 0,0x1038\n psq_stx 31,1,0,0,0\n stw 31,0x102C(1)\n stw 30,0x1028(1)\n"
"mr 31,3\n mr 30,4\n psq_l 31,0(3),0,0\n bl half\n psq_l 0,0(31),0,0\n ps_sub 31,0,31\n psq_st 31,0(31),0,0\n addi 3,30,5\n"
"li 0,0x1038\n psq_lx 31,1,0,0,0\n lfd 31,0x1030(1)\n lwz 31,0x102C(1)\n lwz 30,0x1028(1)\n lwz 0,0x1044(1)\n mtlr 0\n addi 1,1,0x1040\n blr\n" END("wide")
/* u32 outer(u32 a, u32 b, float *out): keeps pairs over a call */
FN("outer")
"stwu 1,-0x70(1)\n mflr 0\n stw 0,0x74(1)\n stfd 31,0x60(1)\n psq_st 31,0x68(1),0,0\n stmw 26,0x40(1)\n"
"mr 26,3\n mr 27,4\n mr 28,5\n psq_l 31,0(5),0,0\n li 29,0\n li 31,3\n"
"1: add 3,26,31\n mr 4,27\n bl inner\n add 29,29,3\n addic. 31,31,-1\n bne 1b\n"
"ps_add 31,31,31\n psq_st 31,8(28),0,0\n li 3,1\n mr 4,29\n mr 5,26\n bl thunk\n"
"lmw 26,0x40(1)\n psq_l 31,0x68(1),0,0\n lfd 31,0x60(1)\n lwz 0,0x74(1)\n mtlr 0\n addi 1,1,0x70\n blr\n" END("outer")
".section .rodata\n.align 2\ntable: .long first, second\n.section .text\n");
u32 inner(u32 a, u32 b); u32 outer(u32 a, u32 b, float *out); u32 thunk(u32 which, u32 a, u32 b);
u32 relay(u32 none, u32 a, u32 b); u32 seven(u32 none, u32 a, u32 b, u32 c, u32 d, u32 e, u32 f, u32 g);
u32 wide(float *p, u32 a);

static u32 plain(u32 a, u32 b)                /* what inner comes to */
{
    u32 m = a * b, n = m + 7 + ((int)a < 100 ? 1000 : 0);
    return (n + m) ^ a;
}
static __attribute__((noinline)) u32 keep(u32 a, u32 b, float x)
{
    u32 p = a * 3, q = b * 5, s = a ^ b, t = a + b, v = a - b;
    float y = x * 1.5f, z = x + 2.f;
    u32 got = inner(a, b) == plain(a, b);
    return got && p == a * 3 && q == b * 5 && s == (a ^ b) && t == a + b && v == a - b && y == x * 1.5f && z == x + 2.f;
}
void guest_main(void)
{
    static float pair[4];
    u32 n = 0, want = 0;
    for (u32 i = 0; i < 20; i++) results[n++] = keep(i * 11, i + 3, (float)i);
    for (u32 i = 0; i < 10; i++) {
        volatile float *p = pair;
        p[0] = (float)i; p[1] = (float)i - .5f; p[2] = p[3] = 99.f;
        want = 0;
        for (u32 k = 1; k <= 3; k++) want += plain(i * 40 + k, 9);
        results[n++] = outer(i * 40, 9, pair) == (want + i * 40) << 2 && p[2] == (float)(2 * i) && p[3] == (float)(2 * i) - 1.f;
    }
    results[n++] = relay(0, 70, 8) == 62;
    {
        volatile float *p = pair;
        p[0] = 1.f; p[1] = 2.f; p[2] = 3.f; p[3] = 5.f;
        results[n++] = wide(pair, 37) == 42 && p[0] == 15.f && p[1] == 47.f && p[2] == 4.f && p[3] == 7.f;
    }
    results[n++] = seven(0, 2, 3, 4, 5, 6, 7, 8) == 21 + (7 << 4) + (8 << 8);
    results[n++] = thunk(0, 50, 8) == 42 && thunk(1, 50, 8) == 232;
}
