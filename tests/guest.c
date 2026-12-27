/* Test program: built for the guest, recompiled, and compared with the same file built natively. */
typedef unsigned u32; typedef int s32; typedef unsigned char u8; typedef short s16;
typedef unsigned long long u64;
u32 results[64];
static u8 bytes[256];
static s32 order[100];
static float mat[3][4][4];
volatile double vd = 1234.5678;
volatile float vf = -7.25f;

static __attribute__((noinline)) u32 rnd(u32 *s) { *s = *s * 1664525u + 1013904223u; return *s >> 7; }
static __attribute__((noinline)) u32 crc(const u8 *p, int n)
{
    u32 v = ~0u;
    while (n--) { v ^= *p++; for (int i = 0; i < 8; i++) v = v >> 1 ^ (0xEDB88320u & -(v & 1)); }
    return ~v;
}
static __attribute__((noinline)) void quicksort(s32 *a, int lo, int hi)
{
    if (lo >= hi) return;
    s32 p = a[(lo + hi) / 2]; int i = lo, j = hi;
    while (i <= j) {
        while (a[i] < p) i++;
        while (a[j] > p) j--;
        if (i <= j) { s32 t = a[i]; a[i++] = a[j]; a[j--] = t; }
    }
    quicksort(a, lo, j); quicksort(a, i, hi);
}
/* A jump table of absolute addresses, as the game's compiler makes for a switch (GCC's own hold offsets) */
static __attribute__((noinline)) s32 dispatch(int k, s32 a, s32 b)
{
    static const void *const jump[] = {&&add, &&sub, &&mul, &&div, &&xor, &&sar, &&shr, &&mod, &&andn, &&less};
    if ((u32)k > 9) return 77;
    goto *jump[k];
add: return a + b;
sub: return a - b;
mul: return (s32)((u32)a * (u32)b);
div: return b ? a / b : -1;
xor: return a ^ b;
sar: return a >> (b & 31);
shr: return (s32)((u32)a >> (b & 31));
mod: return a % (b | 1);
andn: return ~a & b;
less: return a < b;
}
static s32 twice(s32 x) { return x * 2; }
static s32 square(s32 x) { return x * x; }
static s32 (*const table[])(s32) = {twice, square};
static __attribute__((noinline)) u64 mix64(u64 a, u64 b) { return (a * b) ^ (a + b) ^ (a >> 13) ^ (b << 21) ^ (u64)-(long long)a; }
static __attribute__((noinline)) void mul(float o[4][4], float a[4][4], float b[4][4])
{
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) {
        float s = 0; for (int k = 0; k < 4; k++) s += a[i][k] * b[k][j];
        o[i][j] = s;
    }
}
void guest_main(void)
{
    u32 seed = 12345, n = 0;
    for (int i = 0; i < 256; i++) bytes[i] = (u8)rnd(&seed);
    results[n++] = crc(bytes, 256);
    for (int i = 0; i < 100; i++) order[i] = (s32)rnd(&seed) - 0x800000;
    quicksort(order, 0, 99);
    results[n++] = crc((u8 *)order, 0) ^ (u32)order[0] ^ (u32)order[50] * 3 ^ (u32)order[99] * 5;
    for (int k = 0; k < 11; k++) {
        s32 a = (s32)rnd(&seed) - 0x900000, b = (s32)rnd(&seed) - 0x700000;
        results[n++] = (u32)dispatch(k, a, b);
    }
    for (int i = 0; i < 6; i++) results[n++] = (u32)table[i & 1](i * 1000 + 3);
    u64 m = mix64(0x123456789ABCDEFull, 0xFEDCBA9876543210ull);
    results[n++] = (u32)(m >> 32); results[n++] = (u32)m;
    for (int i = 0; i < 16; i++) { mat[0][i / 4][i % 4] = (float)i * 0.37f - 2; mat[1][i / 4][i % 4] = 3 - (float)i * 0.11f; }
    mul(mat[2], mat[0], mat[1]);
    for (int i = 0; i < 16; i++) results[n++] = (u32)(s32)(mat[2][i / 4][i % 4] * 1024);
    results[n++] = (u32)(s32)(vd * 100 / 3 - vf);
    s16 h = (s16)(vd * vf); results[n++] = (u32)(s32)h;
    results[n++] = vd > vf ? 1 : 2;
    results[63] = n;
}
