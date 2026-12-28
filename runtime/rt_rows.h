/* The Wii SDK's Mtx, three rows of four floats, a row at a time: what rt_math.c and g3d.c share. */
#pragma once
#include "rt_sys.h"

typedef float Row __attribute__((vector_size(16)));

#ifdef __ALTIVEC__
typedef __vector unsigned char Bytes;
typedef struct { Row v[3]; } Rows;

static inline Rows load(const uint8_t *p) /* a matrix may be at any multiple of four */
{
    Bytes turn = __builtin_vec_lvsl(0, p);
    __vector float a = __builtin_vec_ld(0, (const float *)p), b = __builtin_vec_ld(16, (const float *)p),
                   c = __builtin_vec_ld(32, (const float *)p), d = (__vector float)__builtin_vec_ld(47, (const signed char *)p);
    return (Rows){{(Row)__builtin_vec_perm(a, b, turn), (Row)__builtin_vec_perm(b, c, turn), (Row)__builtin_vec_perm(c, d, turn)}};
}
static inline void store(uint8_t *p, Rows m)
{
    if (!((uintptr_t)p & 15)) {
        for (int i = 0; i < 3; i++) __builtin_vec_st((__vector float)m.v[i], i * 16, (float *)p);
        return;
    }
    Bytes turn = __builtin_vec_lvsr(0, p); /* each word goes to the lane that its address picks */
    for (int i = 0; i < 3; i++) {
        __vector float r = __builtin_vec_perm((__vector float)m.v[i], (__vector float)m.v[i], turn);
        for (int k = 0; k < 4; k++) __builtin_vec_ste(r, i * 16 + k * 4, (float *)p);
    }
}
static inline void store33(uint8_t *p, Rows m) /* the SDK's 3x3 matrix, without the fourth column */
{
    for (int i = 0; i < 3; i++, p += 12) {
        __vector float r = __builtin_vec_perm((__vector float)m.v[i], (__vector float)m.v[i], __builtin_vec_lvsr(0, p));
        for (int k = 0; k < 3; k++) __builtin_vec_ste(r, k * 4, (float *)p);
    }
}
static inline Row everywhere(const uint8_t *p) /* one float, at any byte, in all four places */
{
    __vector float a = (__vector float)__builtin_vec_ld(0, (const signed char *)p), b = (__vector float)__builtin_vec_ld(3, (const signed char *)p);
    return (Row)__builtin_vec_splat(__builtin_vec_perm(a, b, __builtin_vec_lvsl(0, p)), 0);
}
#define LANE(v, n) ((Row)__builtin_vec_splat((__vector float)(v), n))
#define MADD(a, b, c) ((Row)__builtin_vec_madd((__vector float)(a), (__vector float)(b), (__vector float)(c)))
#define TIMES(a, b) MADD(a, b, ((Row){-0.0f, -0.0f, -0.0f, -0.0f}))
#else
typedef struct { Row v[3]; } Rows;
static inline Rows load(const uint8_t *p)
{
    Rows m;
    for (int i = 0; i < 12; i++) m.v[i / 4][i % 4] = (float)rt_load32(p + i * 4);
    return m;
}
static inline void store(uint8_t *p, Rows m) { for (int i = 0; i < 12; i++) rt_store32(p + i * 4, m.v[i / 4][i % 4]); }
static inline void store33(uint8_t *p, Rows m) { for (int i = 0; i < 9; i++) rt_store32(p + i * 4, m.v[i / 3][i % 3]); }
static inline Row everywhere(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); float f = (float)rt_f32(RT_BE(32, v)); return (Row){f, f, f, f}; }
static inline Row lane(Row v, int n) { return (Row){v[n], v[n], v[n], v[n]}; }
static inline Row madd(Row a, Row b, Row c)
{
    for (int i = 0; i < 4; i++) c[i] = (float)fma(a[i], b[i], c[i]);
    return c;
}
#define LANE(v, n) lane(v, n)
#define MADD(a, b, c) madd(a, b, c)
#define TIMES(a, b) ((a) * (b))
#endif

static inline Rows concat(const Rows *a, Rows b)
{
    static const Row last = {0, 0, 0, 1};
    Rows m;
    for (int i = 0; i < 3; i++) {
        Row r = TIMES(b.v[0], LANE(a->v[i], 0));
        r = MADD(b.v[1], LANE(a->v[i], 1), r);
        r = MADD(b.v[2], LANE(a->v[i], 2), r);
        m.v[i] = MADD(last, LANE(a->v[i], 3), r);
    }
    return m;
}
