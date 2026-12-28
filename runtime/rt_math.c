/* The game's most used matrix routines, a row at a time: three rows of four floats, as the SDK's Mtx. The recompiled ones
 * give the same bits, but each of the console's vector instructions does what takes them four. */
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

void rt_mtx_concat(uint32_t a, uint32_t b, uint32_t ab)
{
    Rows m = load(rt_ptr(a));
    store(rt_ptr(ab), concat(&m, load(rt_ptr(b))));
}

void rt_mtx_concat_array(uint32_t a, uint32_t from, uint32_t to, uint32_t n)
{
    Rows m = load(rt_ptr(a));
    for (; n--; from += 48, to += 48) store(rt_ptr(to), concat(&m, load(rt_ptr(from))));
}

void rt_mtx_copy(uint32_t from, uint32_t to) { store(rt_ptr(to), load(rt_ptr(from))); }
