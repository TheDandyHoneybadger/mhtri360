/* The Wii's fixed-function state as SPIR-V, one shader for each combination the game uses: what the TEV, the lights
 * and the coordinate generators do is written out, with nothing decided at run time. Values are straight-line SSA;
 * the only branch is the alpha test's discard. Colours run from 0 to 1 where the Wii has 0 to 255. */
#include "gx.h"

enum { OP_EXTINST = 12, OP_CONSTANT = 43, OP_CONST_COMPOSITE = 44, OP_VARIABLE = 59, OP_LOAD = 61, OP_STORE = 62, OP_CHAIN = 65,
       OP_DECORATE = 71, OP_MEMBER_DECORATE = 72, OP_SHUFFLE = 79, OP_CONSTRUCT = 80, OP_EXTRACT = 81, OP_SAMPLE = 87,
       OP_FTOS = 110, OP_IADD = 128, OP_FADD = 129, OP_FSUB = 131, OP_FMUL = 133, OP_FDIV = 136, OP_DOT = 148, OP_LESS = 184 };
enum { GL_ABS = 4, GL_FLOOR = 8, GL_EXP2 = 29, GL_SQRT = 31, GL_INVSQRT = 32, GL_MIN = 37, GL_MAX = 40, GL_CLAMP = 43, GL_MIX = 46, GL_STEP = 48 };
enum { INPUT = 1, UNIFORM = 2, OUTPUT = 3, UNIFORM_CONSTANT = 0 };

typedef struct { uint32_t id; int n; uint32_t of[4]; } V; /* a float, or a vector of n; what it was made of, if known */
enum { PART_WORDS = 12000 };
typedef struct { uint32_t words[PART_WORDS], count; } Part;
typedef struct {
    Part decor, global, body;
    uint32_t next, ext, t_void, t_bool, t_int, t_float[5], t_fn, t_sampled, t_block, block, interface[48], interfaces;
    uint32_t pointers[4][8];                     /* by storage class and type: 1-4 floats, 5 sampler, 6 block */
    struct { uint32_t id, bits; } consts[160]; uint32_t nconst;
    struct { uint32_t id, value; } ints[64]; uint32_t nint;
    int overflow;
} B;
static B b; /* only the renderer's thread makes shaders */

static void word(Part *p, uint32_t w) { if (p->count < PART_WORDS) p->words[p->count++] = w; else b.overflow = 1; }
static void op(Part *p, uint32_t code, uint32_t n, const uint32_t *w)
{
    word(p, (n + 1) << 16 | code);
    for (uint32_t i = 0; i < n; i++) word(p, w[i]);
}
#define OP(part, code, ...) op(part, code, sizeof((uint32_t[]){__VA_ARGS__}) / 4, (uint32_t[]){__VA_ARGS__})
static uint32_t id(void) { return b.next++; }

static uint32_t pointer(int storage, int type)
{
    uint32_t *p = &b.pointers[storage][type];
    if (!*p) { *p = id(); OP(&b.global, 32, *p, (uint32_t)storage, type == 5 ? b.t_sampled : type == 6 ? b.t_block : b.t_float[type]); }
    return *p;
}
static uint32_t integer(uint32_t v)
{
    for (uint32_t i = 0; i < b.nint; i++) if (b.ints[i].value == v) return b.ints[i].id;
    uint32_t r = id();
    OP(&b.global, OP_CONSTANT, b.t_int, r, v);
    if (b.nint < 64) { b.ints[b.nint].id = r; b.ints[b.nint++].value = v; }
    return r;
}
static V num(float f)
{
    uint32_t bits;
    memcpy(&bits, &f, 4);
    for (uint32_t i = 0; i < b.nconst; i++) if (b.consts[i].bits == bits) return (V){b.consts[i].id, 1, {0}};
    uint32_t r = id();
    OP(&b.global, OP_CONSTANT, b.t_float[1], r, bits);
    if (b.nconst < 160) { b.consts[b.nconst].id = r; b.consts[b.nconst++].bits = bits; }
    return (V){r, 1, {0}};
}
static V construct(const uint32_t *scalars, int n)
{
    uint32_t w[6] = {b.t_float[n], id()};
    V r = {w[1], n, {0}};
    for (int i = 0; i < n; i++) r.of[i] = w[2 + i] = scalars[i];
    op(&b.body, OP_CONSTRUCT, 2 + (uint32_t)n, w);
    return r;
}
static V splat(V v, int n)
{
    return v.n == n ? v : construct((uint32_t[]){v.id, v.id, v.id, v.id}, n);
}
static V two(uint32_t code, V x, V y)
{
    int n = x.n > y.n ? x.n : y.n;
    x = splat(x, n); y = splat(y, n);
    V r = {id(), n, {0}};
    OP(&b.body, code, b.t_float[n], r.id, x.id, y.id);
    return r;
}
static V add(V x, V y) { return two(OP_FADD, x, y); }
static V sub(V x, V y) { return two(OP_FSUB, x, y); }
static V mul(V x, V y) { return two(OP_FMUL, x, y); }
static V over(V x, V y) { return two(OP_FDIV, x, y); }
static V dot(V x, V y) { V r = {id(), 1, {0}}; OP(&b.body, OP_DOT, b.t_float[1], r.id, x.id, y.id); return r; }
static V ext1(uint32_t f, V x) { V r = {id(), x.n, {0}}; OP(&b.body, OP_EXTINST, b.t_float[x.n], r.id, b.ext, f, x.id); return r; }
static V ext2(uint32_t f, V x, V y)
{
    int n = x.n > y.n ? x.n : y.n;
    x = splat(x, n); y = splat(y, n);
    V r = {id(), n, {0}};
    OP(&b.body, OP_EXTINST, b.t_float[n], r.id, b.ext, f, x.id, y.id);
    return r;
}
static V ext3(uint32_t f, V x, V y, V z)
{
    y = splat(y, x.n); z = splat(z, x.n);
    V r = {id(), x.n, {0}};
    OP(&b.body, OP_EXTINST, b.t_float[x.n], r.id, b.ext, f, x.id, y.id, z.id);
    return r;
}
static V clamp(V x, float lo, float hi) { return ext3(GL_CLAMP, x, num(lo), num(hi)); }
static V step(V edge, V x) { return ext2(GL_STEP, edge, x); }          /* 1 where x >= edge */
static V round8(V x) { return ext1(GL_FLOOR, add(mul(x, num(255)), num(.5f))); } /* the integer the Wii holds */
static V part(V v, int i)
{
    if (v.n == 1) return v;
    if (v.of[i]) return (V){v.of[i], 1, {0}};
    V r = {id(), 1, {0}};
    OP(&b.body, OP_EXTRACT, b.t_float[1], r.id, v.id, (uint32_t)i);
    return r;
}
static V pick(V v, int n, int x, int y, int z, int w)
{
    if (n == 1) return part(v, x);
    uint32_t k[8] = {b.t_float[n], id(), v.id, v.id, (uint32_t)x, (uint32_t)y, (uint32_t)z, (uint32_t)w};
    op(&b.body, OP_SHUFFLE, 4 + (uint32_t)n, k);
    return (V){k[1], n, {0}};
}
static V rgb(V v) { return pick(v, 3, 0, 1, 2, 0); }
static V xy(V v) { return pick(v, 2, 0, 1, 0, 0); }
static V join(V x, V y) /* the components of both; from scalars, as the console's compiler wants it */
{
    uint32_t of[4];
    for (int i = 0; i < x.n + y.n; i++) of[i] = i < x.n ? part(x, i).id : part(y, i - x.n).id;
    return construct(of, x.n + y.n);
}

static V load(uint32_t var, int n) { V r = {id(), n, {0}}; OP(&b.body, OP_LOAD, b.t_float[n], r.id, var); return r; }
static uint32_t variable(int storage, int type, int decoration, uint32_t value)
{
    uint32_t p = pointer(storage, type), v = id();
    OP(&b.global, OP_VARIABLE, p, v, (uint32_t)storage);
    if (decoration >= 0) OP(&b.decor, OP_DECORATE, v, (uint32_t)decoration, value);
    if (storage == INPUT || storage == OUTPUT) b.interface[b.interfaces++] = v;
    return v;
}
static V input(int location, int n) { return load(variable(INPUT, n, 30, (uint32_t)location), n); }
static V constant(uint32_t i)
{
    uint32_t p = pointer(UNIFORM, 4), at = id();
    OP(&b.body, OP_CHAIN, p, at, b.block, integer(0), integer(i));
    return load(at, 4);
}
static V constant_at(uint32_t base, uint32_t index) /* index: an int */
{
    uint32_t p = pointer(UNIFORM, 4), at = id(), sum = id(), k = integer(base);
    OP(&b.body, OP_IADD, b.t_int, sum, index, k);
    OP(&b.body, OP_CHAIN, p, at, b.block, integer(0), sum);
    return load(at, 4);
}

static void start(uint32_t constants, uint32_t binding)
{
    memset(&b, 0, sizeof b);
    b.next = 2; /* 1 is the function */
    b.ext = id();
    b.t_void = id(); OP(&b.global, 19, b.t_void);
    b.t_bool = id(); OP(&b.global, 20, b.t_bool);
    b.t_int = id(); OP(&b.global, 21, b.t_int, 32, 1);
    b.t_float[1] = id(); OP(&b.global, 22, b.t_float[1], 32);
    for (uint32_t i = 2; i < 5; i++) { b.t_float[i] = id(); OP(&b.global, 23, b.t_float[i], b.t_float[1], i); }
    b.t_fn = id(); OP(&b.global, 33, b.t_fn, b.t_void);
    uint32_t image = id();
    b.t_sampled = id();
    OP(&b.global, 25, image, b.t_float[1], 1, 0, 0, 0, 1, 0);
    OP(&b.global, 27, b.t_sampled, image);
    uint32_t array = id(), n = integer(constants);
    b.t_block = id();
    OP(&b.global, 28, array, b.t_float[4], n);
    OP(&b.global, 30, b.t_block, array);
    OP(&b.decor, OP_DECORATE, array, 6, 16);          /* ArrayStride */
    OP(&b.decor, OP_DECORATE, b.t_block, 2);          /* Block */
    OP(&b.decor, OP_MEMBER_DECORATE, b.t_block, 0, 35, 0); /* Offset */
    b.block = variable(UNIFORM, 6, 34, 0);            /* DescriptorSet */
    OP(&b.decor, OP_DECORATE, b.block, 33, binding);  /* Binding */
}

static void finish(GxSpirv *out, int pixel)
{
    static Part head;
    uint32_t entry[64] = {pixel ? 4u : 0u, 1, 0x6E69616D, 0}; /* "main" */
    head.count = 0;
    OP(&head, 17, 1);                                 /* Capability Shader */
    OP(&head, 11, b.ext, 0x4C534C47, 0x6474732E, 0x3035342E, 0); /* "GLSL.std.450" */
    OP(&head, 14, 0, 1);                              /* logical addressing, GLSL450 */
    for (uint32_t i = 0; i < b.interfaces; i++) entry[4 + i] = b.interface[i];
    op(&head, 15, 4 + b.interfaces, entry);
    if (pixel) OP(&head, 16, 1, 7);                   /* OriginUpperLeft */
    OP(&b.body, 253);
    OP(&b.body, 56);
    uint32_t begin[2] = {id(), 0};
    const uint32_t module[5] = {0x07230203, 0x00010000, 0, b.next, 0};
    const uint32_t function[] = {5u << 16 | 54, b.t_void, 1, 0, b.t_fn, 2u << 16 | 248, begin[0]};
    const struct { const uint32_t *w; uint32_t n; } parts[] = {{module, 5}, {head.words, head.count}, {b.decor.words, b.decor.count},
        {b.global.words, b.global.count}, {function, 7}, {b.body.words, b.body.count}};
    out->count = 0;
    out->overflow = b.overflow;
    for (int i = 0; i < 6; i++) {
        if (out->count + parts[i].n > sizeof out->words / 4) { out->overflow = 1; return; }
        memcpy(out->words + out->count, parts[i].w, parts[i].n * 4);
        out->count += parts[i].n;
    }
}

/* ---- pixels ---- */
typedef struct {
    const GxPixelKey *k;
    uint32_t samplers[8];
    V ras[2], coord[8], fog;
    V color[4], alpha[4];                             /* previous, 0, 1, 2 */
    float low[2][4], high[2][4];                      /* what each may be, colours then alphas: 0 to 1 leaves out much code */
} P;

static int location(uint32_t reads, uint32_t bit) { return __builtin_popcount(reads & (bit - 1)); }

/* 1 or 0 */
static V compare(int func, V x, V y)
{
    switch (func) {
    case 1: return sub(num(1), step(y, x));
    case 2: return mul(step(y, x), step(x, y));
    case 3: return step(x, y);
    case 4: return sub(num(1), step(x, y));
    case 5: return sub(num(1), mul(step(y, x), step(x, y)));
    case 6: return step(y, x);
    default: return num(func ? 1 : 0);
    }
}

static V sample(P *p, int map, V uv)
{
    if (!p->samplers[map]) {
        p->samplers[map] = variable(UNIFORM_CONSTANT, 5, 34, 0);
        OP(&b.decor, OP_DECORATE, p->samplers[map], 33, 2 + (uint32_t)map);
    }
    uint32_t s = id();
    V r = {id(), 4, {0}};
    OP(&b.body, OP_LOAD, b.t_sampled, s, p->samplers[map]);
    OP(&b.body, OP_SAMPLE, b.t_float[4], r.id, s, uv.id);
    switch (p->k->map_kind[map]) {
    case COPY_RGB: return join(rgb(r), num(1));
    case COPY_LUMA: case COPY_LUMA_ALPHA: {
        V y = add(add(mul(part(r, 0), num(.257f)), mul(part(r, 1), num(.504f))), add(mul(part(r, 2), num(.098f)), num(16.f / 255)));
        return p->k->map_kind[map] == COPY_LUMA ? splat(y, 4) : join(splat(y, 3), part(r, 3));
    }
    case COPY_GLARE: { /* the brightness in whole numbers, less when dark and more when bright, then halved some times */
        V k = constant(PC_KONST), y, off, in;
        in = round8(rgb(r));
        y = ext1(GL_FLOOR, add(add(mul(part(in, 0), num(77.f / 256)), mul(part(in, 1), num(150.f / 256))), mul(part(in, 2), num(29.f / 256))));
        off = mul(sub(num(1), step(part(k, 0), y)), ext1(GL_FLOOR, mul(y, part(k, 2))));
        y = sub(y, off);
        off = mul(sub(num(1), step(y, part(k, 1))), ext1(GL_FLOOR, mul(y, part(k, 3))));
        y = ext2(GL_MIN, add(y, off), num(255));
        y = ext1(GL_FLOOR, mul(y, part(constant(PC_KONST + 1), 0)));
        return join(splat(mul(y, num(1.f / 255)), 3), num(1));
    }
    case COPY_RED: return splat(part(r, 0), 4);
    case COPY_GREEN: return splat(part(r, 1), 4);
    case COPY_BLUE: return splat(part(r, 2), 4);
    case COPY_ALPHA: return splat(part(r, 3), 4);
    /* two channels read as intensity and alpha, the first of the pair in the alpha's byte */
    case COPY_RED_ALPHA: return pick(r, 4, 0, 0, 0, 3);
    case COPY_RED_GREEN: return pick(r, 4, 1, 1, 1, 0);
    case COPY_GREEN_BLUE: return pick(r, 4, 2, 2, 2, 1);
    default: return r;
    }
}

static V swapped(V v, int swap)
{
    return swap == 0xE4 ? v : pick(v, 4, swap & 3, swap >> 2 & 3, swap >> 4 & 3, swap >> 6 & 3);
}
/* The low 8 bits of a value that may not fit in them */
static V wrap8(V x) { return sub(x, mul(ext1(GL_FLOOR, mul(add(x, num(.5f / 255)), num(255.f / 256))), num(256.f / 255))); }

static V konst(P *p, int sel, int alpha)
{
    (void)p;
    if (sel < 8) return num((float)(8 - sel) / 8);
    if (sel < 12) return num(0);
    if (sel < 16) return alpha ? num(0) : rgb(constant(PC_KONST + (uint32_t)sel - 12));
    return part(constant(PC_KONST + (uint32_t)(sel & 3)), (sel - 16) >> 2);
}

typedef struct { V tex, ras, kc, ka; } In;
static int wide(const P *p, uint32_t alpha, int r) { return p->low[alpha][r] < 0 || p->high[alpha][r] > 1; }
static V color_input(P *p, const In *in, uint32_t sel, int narrow)
{
    if (sel < 8) {
        int r = (int)sel >> 1;
        V v = sel & 1 ? p->alpha[r] : p->color[r];
        if (narrow && wide(p, sel & 1, r)) v = wrap8(v);
        return splat(v, 3);
    }
    switch (sel) {
    case 8: return rgb(in->tex);
    case 9: return splat(part(in->tex, 3), 3);
    case 10: return rgb(in->ras);
    case 11: return splat(part(in->ras, 3), 3);
    case 12: return splat(num(1), 3);
    case 13: return splat(num(128.f / 255), 3);
    case 14: return splat(in->kc, 3);
    default: return splat(num(0), 3);
    }
}
static V alpha_input(P *p, const In *in, uint32_t sel, int narrow)
{
    if (sel < 4) return narrow && wide(p, 1, (int)sel) ? wrap8(p->alpha[sel]) : p->alpha[sel];
    return sel == 4 ? part(in->tex, 3) : sel == 5 ? part(in->ras, 3) : sel == 6 ? in->ka : num(0);
}

/* d + (1 - c) a + c b with the stage's bias and scale; the inputs that are zero or one leave no code */
static V combine(uint32_t env, V a, V b_, V c, V d, int za, int zb, int zc, int oc, int zd)
{
    static const float biases[] = {0, 128.f / 255, -128.f / 255, 0}, scales[] = {1, 2, 4, .5f};
    uint32_t bias = env >> 16 & 3, scale = env >> 20 & 3;
    int have = 1;
    V r;
    if (zc) { r = a; have = !za; }
    else if (oc) { r = b_; have = !zb; }
    else if (za && zb) { r = a; have = 0; }
    else if (za) r = mul(b_, c);
    else if (zb) r = mul(a, sub(num(1), c));
    else r = ext3(GL_MIX, a, b_, c);
    if (!have) r = d;
    else if (env >> 18 & 1) r = sub(d, r);
    else if (!zd) r = add(d, r);
    if (bias) r = add(r, num(biases[bias]));
    if (scale) r = mul(r, num(scales[scale]));
    return r;
}
/* The compare modes: c where the comparison holds, on red, green and red, all three, or each component */
static V compared(uint32_t env, V ca, V cb, V a, V b_)
{
    uint32_t mode = env >> 20 & 3;
    V x, y;
    if (mode == 3) { x = round8(a); y = round8(b_); }
    else {
        V k = splat(num(1), 3);
        x = round8(ca); y = round8(cb);
        if (mode == 0) { x = part(x, 0); y = part(y, 0); }
        else {
            k = join(num(1), mode == 1 ? join(num(256), num(0)) : join(num(256), num(65536)));
            x = dot(x, k); y = dot(y, k);
        }
    }
    return compare(env >> 18 & 1 ? 2 : 4, x, y);
}

/* A stage's result, v, limited to what a register holds: 0 to 1 or 11 bits. The inputs but d are from 0 to 1, so how far it
 * may go is known, and most stages can't go out of it. d_low and d_high: d's; moves: whether anything is added to it */
static V limit(P *p, uint32_t alpha, uint32_t env, V v, int moves, float d_low, float d_high)
{
    static const float biases[] = {0, 128.f / 255, -128.f / 255, 0}, scales[] = {1, 2, 4, .5f};
    float low = d_low, high = d_high, least = env >> 19 & 1 ? 0 : -1024.f / 255, most = env >> 19 & 1 ? 1 : 1023.f / 255;
    uint32_t to = env >> 22 & 3, bias = env >> 16 & 3;
    if (bias == 3) high += 1;                         /* a comparison */
    else {
        if (moves) { if (env >> 18 & 1) low -= 1; else high += 1; }
        low = (low + biases[bias]) * scales[env >> 20 & 3];
        high = (high + biases[bias]) * scales[env >> 20 & 3];
    }
    if (low < least || high > most) { v = clamp(v, least, most); low = low < least ? least : low; high = high > most ? most : high; }
    p->low[alpha][to] = low;
    p->high[alpha][to] = high;
    return v;
}
static float d_range(const P *p, uint32_t alpha, uint32_t sel, int high) /* of the input d */
{
    if (!alpha && sel < 8) { alpha = sel & 1; sel >>= 1; }
    else if (alpha ? sel >= 4 : 1) return high && sel != (alpha ? 7u : 15u);
    return high ? p->high[alpha][sel] : p->low[alpha][sel];
}

static uint32_t color_reads(uint32_t env) { return 1u << (env & 15) | 1u << (env >> 4 & 15) | 1u << (env >> 8 & 15) | 1u << (env >> 12 & 15); }
static uint32_t alpha_reads(uint32_t env) { return 1u << (env >> 4 & 7) | 1u << (env >> 7 & 7) | 1u << (env >> 10 & 7) | 1u << (env >> 13 & 7); }

uint32_t gx_pixel_reads(const GxPixelKey *k)
{
    uint32_t reads = k->fog ? OUT_FOG : 0;
    for (int i = 0; i < k->stages; i++) {
        uint32_t c = color_reads(k->stage[i].color), a = alpha_reads(k->stage[i].alpha);
        if ((c & 0xC00 || a & 0x20) && k->stage[i].channel < 2) reads |= OUT_COLOR0 << k->stage[i].channel;
        if (k->stage[i].textured) reads |= (uint32_t)OUT_COORD0 << k->stage[i].coord;
        if (k->stage[i].indirect && (k->stage[i].indirect & 3) < k->ind_stages) reads |= (uint32_t)OUT_COORD0 << k->ind_coord[k->stage[i].indirect & 3];
    }
    return reads;
}

void gx_pixel_shader(const GxPixelKey *k, GxSpirv *out)
{
    P p = {.k = k};
    V white = {0, 0, {0}};
    uint32_t reads = gx_pixel_reads(k);
    start(PC_COUNT, 1);
    for (int i = 0; i < 2; i++)
        if (reads & (uint32_t)OUT_COLOR0 << i) p.ras[i] = input(location(reads, OUT_COLOR0 << i), 4);
    for (int i = 0; i < 8; i++)
        if (reads & (uint32_t)OUT_COORD0 << i) {
            int three = k->divide >> i & 1;
            V v = input(location(reads, (uint32_t)OUT_COORD0 << i), three ? 3 : 2);
            if (three) v = over(xy(v), part(v, 2));
            p.coord[i] = v;
        }
    if (k->fog) p.fog = input(location(reads, OUT_FOG), 2);
    for (uint32_t i = 0; i < 4; i++) {
        V r = constant(PC_REGISTERS + i);
        p.color[i] = rgb(r);
        p.alpha[i] = part(r, 3);
        p.low[0][i] = p.low[1][i] = k->wide >> i & 1 ? -1024.f / 255 : 0;
        p.high[0][i] = p.high[1][i] = k->wide >> i & 1 ? 1023.f / 255 : 1;
    }
    V ind[4];
    for (uint32_t i = 0; i < k->ind_stages; i++) {
        ind[i].id = 0;
        for (int s = 0; s < k->stages; s++) if (k->stage[s].indirect && (k->stage[s].indirect & 3) == i && !ind[i].id) {
            V at = constant(PC_IND_STAGE + i);
            V t = sample(&p, k->ind_map[i], add(mul(p.coord[k->ind_coord[i]], xy(at)), pick(at, 2, 2, 3, 0, 0)));
            ind[i] = ext1(GL_FLOOR, add(mul(pick(t, 3, 3, 2, 1, 0), num(255)), num(.5f)));
        }
    }
    V previous = splat(num(0), 2); /* the texture coordinate offset of the stage before */
    int last_color = 0, last_alpha = 0;
    for (int i = 0; i < k->stages; i++) {
        uint32_t ce = k->stage[i].color, ae = k->stage[i].alpha, cr = color_reads(ce), ar = alpha_reads(ae), ie = k->stage[i].indirect;
        In in = {.kc = num(0), .ka = num(0)};
        V bump = num(0);
        int textured = k->stage[i].textured;
        V uv = {0, 0, {0}};
        if (ie && (ie & 3) < k->ind_stages) {
            static const float masks[] = {256, 32, 16, 8};
            uint32_t format = ie >> 2 & 3, bias = ie >> 4 & 7, bs = ie >> 7 & 3, mid = ie >> 9 & 15;
            V t = ind[ie & 3], size = constant(PC_SIZE + (uint32_t)i), at = {0, 0};
            if (bs) {
                V a = part(t, (int)bs - 1);
                float low = format == 0 ? 8.f : format == 1 ? 32.f : format == 2 ? 16.f : 8.f;
                bump = mul(ext1(GL_FLOOR, over(a, num(low))), num(low / 255));
            }
            if (format) t = sub(t, mul(ext1(GL_FLOOR, over(t, num(masks[format]))), num(masks[format])));
            if (bias) {
                float add_ = format ? 1 : -128;
                t = add(t, join(num(bias & 1 ? add_ : 0), join(num(bias & 2 ? add_ : 0), num(bias & 4 ? add_ : 0))));
            }
            if (textured) at = mul(p.coord[k->stage[i].coord], pick(size, 2, 2, 3, 0, 0)); /* in texels */
            V move = splat(num(0), 2);
            if (mid & 3) {
                uint32_t m = PC_INDIRECT + 2 * ((mid & 3) - 1);
                V row0 = constant(m), scale = part(row0, 3);
                if (mid < 4) { V row1 = constant(m + 1); move = mul(join(dot(rgb(row0), t), dot(rgb(row1), t)), scale); }
                else if (textured) move = mul(mul(at, part(t, mid & 8 ? 1 : 0)), mul(scale, num(1.f / 256)));
            }
            if (ie >> 20 & 1) move = add(move, previous);
            previous = move;
            if (textured) {
                static const float wraps[] = {0, 256, 128, 64, 32, 16};
                uint32_t sw = ie >> 13 & 7, tw = ie >> 16 & 7;
                V c[2];
                for (int j = 0; j < 2; j++) {
                    uint32_t w = j ? tw : sw;
                    c[j] = part(at, j);
                    if (w > 5) c[j] = num(0);
                    else if (w) c[j] = sub(c[j], mul(ext1(GL_FLOOR, over(c[j], num(wraps[w]))), num(wraps[w])));
                }
                uv = mul(add(join(c[0], c[1]), move), xy(size));
                if (k->map_kind[k->stage[i].map]) { V s = constant(PC_STAGE + (uint32_t)i); uv = add(mul(uv, xy(s)), pick(s, 2, 2, 3, 0, 0)); }
            }
        } else if (textured) {
            V s = constant(PC_STAGE + (uint32_t)i);
            uv = mul(p.coord[k->stage[i].coord], xy(s));
            if (k->map_kind[k->stage[i].map]) uv = add(uv, pick(s, 2, 2, 3, 0, 0));
        }
        if (cr & 0x300 || ar & 0x10) {
            if (!white.id) white = splat(num(1), 4);
            in.tex = textured ? swapped(sample(&p, k->stage[i].map, uv), k->stage[i].tex_swap) : white;
        }
        if (cr & 0xC00 || ar & 0x20) {
            int ch = k->stage[i].channel;
            in.ras = ch < 2 ? swapped(p.ras[ch], k->stage[i].ras_swap) : splat(ch == 5 || ch == 6 ? bump : num(0), 4);
        }
        if (cr & 0x4000) in.kc = konst(&p, k->stage[i].konst_color, 0);
        if (ar & 0x40) in.ka = konst(&p, k->stage[i].konst_alpha, 1);

        uint32_t cs[4] = {ce >> 12 & 15, ce >> 8 & 15, ce >> 4 & 15, ce & 15}, as[4] = {ae >> 13 & 7, ae >> 10 & 7, ae >> 7 & 7, ae >> 4 & 7};
        int color_compare = (ce >> 16 & 3) == 3, alpha_compare = (ae >> 16 & 3) == 3;
        V c, a, ca = color_input(&p, &in, cs[0], 1), cb = color_input(&p, &in, cs[1], 1);
        V cc = color_input(&p, &in, cs[2], 1), cd = color_input(&p, &in, cs[3], 0);
        if (color_compare) c = add(cd, mul(cc, compared(ce, ca, cb, ca, cb)));
        else c = combine(ce, ca, cb, cc, cd, cs[0] == 15, cs[1] == 15, cs[2] == 15, cs[2] == 12, cs[3] == 15);
        V aa = alpha_input(&p, &in, as[0], 1), ab = alpha_input(&p, &in, as[1], 1), ac = alpha_input(&p, &in, as[2], 1), ad = alpha_input(&p, &in, as[3], 0);
        if (alpha_compare) a = add(ad, mul(ac, compared(ae, ca, cb, aa, ab)));
        else a = combine(ae, aa, ab, ac, ad, as[0] == 7, as[1] == 7, as[2] == 7, 0, as[3] == 7);
        last_color = (int)(ce >> 22 & 3);
        last_alpha = (int)(ae >> 22 & 3);
        /* both read what the registers were before either is written */
        float low = d_range(&p, 1, as[3], 0), high = d_range(&p, 1, as[3], 1);
        p.color[last_color] = limit(&p, 0, ce, c, cs[0] != 15 || cs[1] != 15, d_range(&p, 0, cs[3], 0), d_range(&p, 0, cs[3], 1));
        p.alpha[last_alpha] = limit(&p, 1, ae, a, as[0] != 7 || as[1] != 7, low, high);
    }
    V c = p.color[last_color], a = p.alpha[last_alpha];
    if (wide(&p, 0, last_color)) c = wrap8(c);
    if (wide(&p, 1, last_alpha)) a = wrap8(a);

    /* the alpha test: comparisons that always or never hold are settled here */
    int f0 = k->alpha_comp0, f1 = k->alpha_comp1, always = 0;
    if (f0 == 7 && f1 == 7) always = k->alpha_op != 2;
    else if (k->alpha_op == 0 && (f0 == 7 || f1 == 7)) { if (f0 == 7) f0 = f1; f1 = -1; }
    else if (k->alpha_op == 1 && (f0 == 7 || f1 == 7)) always = 1;
    if (!always) {
        V a8 = round8(a), refs = constant(PC_ALPHA), t = f1 == -1 && k->alpha_comp0 == 7 ? compare(f0, a8, part(refs, 1)) : compare(f0, a8, part(refs, 0));
        if (f1 != -1) {
            V u = compare(f1, a8, part(refs, 1));
            if (k->alpha_op == 0) t = mul(t, u);
            else if (k->alpha_op == 1) t = ext2(GL_MAX, t, u);
            else { t = ext1(GL_ABS, sub(t, u)); if (k->alpha_op == 3) t = sub(num(1), t); }
        }
        uint32_t fails = id(), kill = id(), on = id(), half = num(.5f).id;
        OP(&b.body, OP_LESS, b.t_bool, fails, t.id, half);
        OP(&b.body, 247, on, 0);
        OP(&b.body, 250, fails, kill, on);
        OP(&b.body, 248, kill);
        OP(&b.body, 252);
        OP(&b.body, 248, on);
    }
    if (k->fog) {
        V f = constant(PC_FOG), z = constant(PC_DEPTH), at, e;
        at = clamp(add(part(z, 0), mul(over(part(p.fog, 0), part(p.fog, 1)), part(z, 1))), 0, 1);
        e = k->fog_ortho ? mul(part(f, 0), at) : over(part(f, 0), sub(part(f, 1), mul(at, part(f, 3))));
        e = clamp(sub(e, part(f, 2)), 0, 1);
        if (k->fog >= 6) e = sub(num(1), e);
        if (k->fog == 5 || k->fog == 7) e = mul(e, e);
        if (k->fog >= 4) e = ext1(GL_EXP2, mul(e, num(-8)));
        if (k->fog == 4 || k->fog == 5) e = sub(num(1), e);
        c = ext3(GL_MIX, c, rgb(constant(PC_FOG_COLOR)), e);
    }
    if (k->dst_alpha) a = part(constant(PC_ALPHA), 2);
    uint32_t o = variable(OUTPUT, 4, 30, 0);
    V color = join(c, a);
    OP(&b.body, OP_STORE, o, color.id);
    finish(out, 1);
}

/* ---- vertices ---- */
uint32_t gx_vertex_layout(uint32_t attributes, GpuAttr attrs[15], uint32_t *count)
{
    uint32_t n = 0, at = 3;
    attrs[n++] = (GpuAttr){0, ATTR_FLOAT3, 0};
#define ATTR(bit, loc, fmt, words) if (attributes & (bit)) { attrs[n++] = (GpuAttr){(uint8_t)(loc), fmt, (uint8_t)at}; at += words; }
    ATTR(HAS_NORMAL, 2, ATTR_FLOAT3, 3)
    ATTR(HAS_COLOR0, 1, ATTR_COLOR, 1)
    ATTR(HAS_COLOR1, 3, ATTR_COLOR, 1)
    for (int i = 0; i < 8; i++) ATTR(HAS_COORD0 << i, 4 + i, ATTR_FLOAT2, 2)
    for (int i = 0; i < 3; i++) ATTR(HAS_INDEX0 << i, 12 + i, ATTR_BYTES, 1)
#undef ATTR
    *count = n;
    return at;
}

static V light(uint32_t i, uint32_t what) { return constant(VC_LIGHTS + 5 * i + what); }
static V normalized(V v, V *squared) { *squared = ext2(GL_MAX, dot(v, v), num(1e-20f)); return mul(v, ext1(GL_INVSQRT, *squared)); }

/* A channel's light on this vertex, times its material. alpha: the alpha channel, else the colour */
static V lit(const GxVertexKey *k, uint32_t ch, V position, V normal, V vertex, int alpha)
{
    uint32_t ctl = k->channel[ch], i = ch & 1;
    V material = ctl & 1 ? vertex : constant(VC_MATERIAL + i);
    material = alpha ? part(material, 3) : rgb(material);
    if (!(ctl & 2)) return material;
    V sum = ctl & 0x40 ? vertex : constant(VC_AMBIENT + i);
    sum = alpha ? part(sum, 3) : rgb(sum);
    uint32_t mask = (ctl >> 2 & 15) | (ctl >> 11 & 15) << 4, diffuse = ctl >> 7 & 3, attenuation = ctl >> 9 & 3;
    for (uint32_t l = 0; l < 8; l++) {
        if (!(mask >> l & 1)) continue;
        V color = light(l, 0), at = rgb(light(l, 3)), dir, d2, amount = num(1);
        if (attenuation == 1) { /* specular: the direction is the half-angle */
            dir = normalized(at, &d2);
            V facing = step(num(0), dot(normal, dir));
            V s = mul(facing, ext2(GL_MAX, dot(normal, rgb(light(l, 4))), num(0)));
            V powers = join(num(1), join(s, mul(s, s))), da = rgb(light(l, 2)), dd;
            if (diffuse) da = normalized(da, &dd);
            amount = over(ext2(GL_MAX, dot(rgb(light(l, 1)), powers), num(0)), dot(da, powers));
        } else {
            dir = normalized(sub(at, position), &d2);
            if (attenuation == 3) { /* a spotlight */
                V s = ext2(GL_MAX, dot(dir, rgb(light(l, 4))), num(0));
                V angle = ext2(GL_MAX, dot(rgb(light(l, 1)), join(num(1), join(s, mul(s, s)))), num(0));
                amount = over(angle, dot(rgb(light(l, 2)), join(num(1), join(ext1(GL_SQRT, d2), d2))));
            }
        }
        if (diffuse) {
            V n = dot(normal, dir);
            amount = mul(amount, diffuse == 1 ? n : ext2(GL_MAX, n, num(0)));
        }
        sum = add(sum, mul(alpha ? part(color, 3) : rgb(color), amount));
    }
    return mul(material, clamp(sum, 0, 1));
}

static uint32_t to_int(V f) { uint32_t r = id(); OP(&b.body, OP_FTOS, b.t_int, r, f.id); return r; }

void gx_vertex_shader(const GxVertexKey *k, GxSpirv *out)
{
    V one, position, color[2], coord[8], normal = {0, 0}, index[3], rows[3], p1, view;
    int lighting = 0;
    start(VC_COUNT, 0);
    one = num(1);
    position = input(0, 3);
    if (k->attributes & HAS_NORMAL) normal = input(2, 3);
    V white = splat(one, 4);
    color[0] = k->attributes & HAS_COLOR0 ? input(1, 4) : white;
    color[1] = k->attributes & HAS_COLOR1 ? input(3, 4) : color[0];
    for (int i = 0; i < 8; i++) if (k->attributes & (uint32_t)HAS_COORD0 << i) coord[i] = input(4 + i, 2); else coord[i].id = 0;
    for (int i = 0; i < 3; i++) if (k->attributes & (uint32_t)HAS_INDEX0 << i) index[i] = input(12 + i, 4); else index[i].id = 0;

    p1 = join(position, one);
    uint32_t pi = k->position_index ? to_int(part(index[0], 0)) : 0;
    for (uint32_t i = 0; i < 3; i++) rows[i] = k->position_index ? constant_at(VC_ROWS + i, pi) : constant(VC_POSITION + i);
    view = join(join(dot(rows[0], p1), dot(rows[1], p1)), dot(rows[2], p1));
    V v1 = join(view, one), clip[4];
    for (uint32_t i = 0; i < 4; i++) clip[i] = dot(constant(VC_PROJECTION + i), v1);

    uint32_t lit_outputs = k->outputs & (OUT_COLOR0 | OUT_COLOR1);
    for (int i = 0; i < 8; i++) if (k->outputs & (uint32_t)OUT_COORD0 << i && k->gen[i].type >= 2) lit_outputs |= (uint32_t)OUT_COLOR0 << (k->gen[i].type - 2);
    for (int i = 0; i < k->channels; i++)
        lighting |= (k->channel[i] | k->channel[i + 2]) & 2 && lit_outputs & (uint32_t)OUT_COLOR0 << i;
    V n = {0, 0, {0}};
    if (lighting) {
        V nn = normal.id ? normal : join(num(0), join(num(0), one)), d2;
        for (uint32_t i = 0; i < 3; i++) rows[i] = rgb(k->position_index ? constant_at(VC_NORMAL_ROWS + i, pi) : constant(VC_NORMAL + i));
        n = normalized(join(join(dot(rows[0], nn), dot(rows[1], nn)), dot(rows[2], nn)), &d2);
    }
    for (uint32_t i = 0; i < 2; i++) {
        if (!(k->outputs & (uint32_t)OUT_COLOR0 << i)) continue;
        V c = color[i];
        if (i < k->channels) c = join(lit(k, i, view, n, color[i], 0), lit(k, i + 2, view, n, color[i], 1));
        uint32_t o = variable(OUTPUT, 4, 30, (uint32_t)location(k->outputs, OUT_COLOR0 << i));
        OP(&b.body, OP_STORE, o, c.id);
    }
    for (uint32_t i = 0; i < 8; i++) {
        if (!(k->outputs & (uint32_t)OUT_COORD0 << i)) continue;
        V from, to;
        int three = k->gen[i].projective || k->dual, source = k->gen[i].source;
        if (k->gen[i].type >= 2) { /* a colour channel's red and green */
            V c = color[k->gen[i].type - 2];
            if (k->gen[i].type - 2 < k->channels) c = lit(k, k->gen[i].type - 2u, view, n, c, 0);
            to = xy(c);
            if (three) to = join(to, one);
        } else {
            if (source == 0) from = p1;
            else if (source == 1 && normal.id) from = join(normal, one);
            else if (source == 2) from = join(rgb(color[0]), one);
            else if (source >= 5 && source < 13 && coord[source - 5].id) from = join(join(coord[source - 5], one), one);
            else from = join(join(num(0), num(0)), join(one, one));
            uint32_t slot = i + 1, m = 0;
            if (k->gen[i].index) m = to_int(part(index[slot / 4], (int)slot & 3));
            for (uint32_t j = 0; j < 3; j++)
                if (j < 2 || k->gen[i].projective)
                    rows[j] = k->gen[i].index ? constant_at(VC_ROWS + j, m) : constant(VC_TEXTURE + 3 * i + j);
            to = join(dot(rows[0], from), dot(rows[1], from));
            if (three) to = join(to, k->gen[i].projective ? dot(rows[2], from) : one);
            if (k->dual) {
                V d2;
                if (k->gen[i].normalize) to = normalized(to, &d2);
                to = join(to, one);
                V x = dot(constant(VC_POST + 3 * i), to), y = dot(constant(VC_POST + 3 * i + 1), to), z = dot(constant(VC_POST + 3 * i + 2), to);
                to = join(join(x, y), z);
            }
        }
        uint32_t o = variable(OUTPUT, to.n, 30, (uint32_t)location(k->outputs, (uint32_t)OUT_COORD0 << i));
        OP(&b.body, OP_STORE, o, to.id);
    }
    if (k->outputs & OUT_FOG) {
        uint32_t o = variable(OUTPUT, 2, 30, (uint32_t)location(k->outputs, OUT_FOG));
        V zw = join(clip[2], clip[3]);
        OP(&b.body, OP_STORE, o, zw.id);
    }
    /* gl_Position, in its block as GLSL has it */
    uint32_t block = id(), pp = id(), var = id(), at = id(), po = pointer(OUTPUT, 4), zero = integer(0);
    OP(&b.global, 30, block, b.t_float[4]);
    OP(&b.global, 32, pp, OUTPUT, block);
    OP(&b.global, OP_VARIABLE, pp, var, OUTPUT);
    OP(&b.decor, OP_DECORATE, block, 2);
    OP(&b.decor, OP_MEMBER_DECORATE, block, 0, 11, 0);
    b.interface[b.interfaces++] = var;
    V pos = join(join(clip[0], clip[1]), join(clip[2], clip[3]));
    OP(&b.body, OP_CHAIN, po, at, var, zero);
    OP(&b.body, OP_STORE, at, pos.id);
    finish(out, 0);
}
