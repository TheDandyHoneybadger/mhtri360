/* The Wii's graphics command stream. The game's thread writes it through a ring; the renderer's thread reads it as the
 * Wii's command processor does: registers (CP: vertices, XF: transform and light, BP: everything else), matrices,
 * display lists and draws. What a command points to is read from the game's memory when its turn comes, as on the
 * Wii, which waits for the same tokens and end-of-frame marks before reusing it. */
#include "gx.h"
#include <pthread.h>
#include <stdlib.h>
#include <time.h>
#ifdef MHTRI360_XENON
#include <xsdk/thread.h>
#endif

/* ---- the ring ---- */
#define RING ((uint32_t)RT_RING)
uint8_t rt_ring_bytes[RT_RING];
RtRing rt_ring;                              /* the game's thread's, and so is what follows */
struct RtFloatAt rt_ring_floats[RT_FLOATS] __attribute__((aligned(128)));
#define ring rt_ring_bytes
#define wr rt_ring.at
#define last_bytes rt_ring.last
#define float_count rt_ring.floats
static uint32_t wr_shown, rd_seen;           /* shown to the reader, and freed as last seen */
static volatile uint32_t shown, freed;
static int running;
#define LOAD(v) __atomic_load_n(&(v), __ATOMIC_ACQUIRE)
#define STORE(v, x) __atomic_store_n(&(v), (x), __ATOMIC_RELEASE)

static void settle(void)
{
    for (uint32_t i = 0; i < float_count; i++) memcpy(ring + rt_ring_floats[i].at, rt_ring_floats[i].v, 4);
    float_count = 0;
}
/* How far the game's code goes by itself (ppc_rt.h): while there is room, in one piece, and not yet enough to show */
static void set_end(void)
{
    uint32_t left = 0;
    if (running && wr - wr_shown < 4096 - 8 && wr + 8 - rd_seen <= RING) {
        uint32_t room = RING - 7 - (wr - rd_seen), whole = RING - (wr & (RING - 1));
        left = 4096 - 8 - (wr - wr_shown);
        if (left > room) left = room;
        whole = whole > 7 ? whole - 7 : 0;
        if (left > whole) left = whole;
    }
    rt_ring.end = wr + left;
}

void gx_publish(void)
{
    if (wr == wr_shown) return;
    settle();
    wr_shown = wr;
    STORE(shown, wr);
    set_end();
}

void gx_write(uint64_t v, int size)
{
    if (!running) return;
    if (wr + 8 - rd_seen > RING) {
        gx_publish();
        while (wr + 8 - (rd_seen = LOAD(freed)) > RING) { struct timespec t = {0, 50000}; nanosleep(&t, NULL); }
    }
    for (int i = size - 1; i >= 0; i--) ring[wr++ & (RING - 1)] = (uint8_t)(v >> 8 * i);
    /* an end-of-frame mark or a token: someone will wait for it */
    if (size == 4 && last_bytes == 0x61 && ((v >> 24 & 0xFF) == 0x45 || (v >> 24 & 0xFE) == 0x48 || (v >> 24 & 0xFF) == 0x47)) gx_publish();
    else if (wr - wr_shown >= 4096 - 8) gx_publish();
    last_bytes = size == 1 ? (uint32_t)v & 0xFF : 0;
    set_end();
}
/* For the game's code when it can't do it by itself */
void rt_fifo8(uint32_t v) { gx_write(v & 0xFF, 1); }
void rt_fifo16(uint32_t v) { gx_write(v & 0xFFFF, 2); }
void rt_fifo32(uint32_t v) { gx_write(v, 4); }
void rt_fifo_float(double v) { if (float_count == RT_FLOATS - 1) settle(); gx_write(rt_u32(v), 4); }

static volatile int finishes, tokens;
static volatile uint32_t token_value;
static volatile int working;
int gx_busy(void) { return working || LOAD(shown) != LOAD(freed); }
int gx_finished(void) { return __atomic_exchange_n(&finishes, 0, __ATOMIC_ACQ_REL); }
int gx_token(uint16_t *token)
{
    if (!__atomic_exchange_n(&tokens, 0, __ATOMIC_ACQ_REL)) return 0;
    *token = (uint16_t)LOAD(token_value);
    return 1;
}

/* ---- registers ---- */
static uint32_t cp[256], bp[256], bp_mask = 0xFFFFFF;
static uint32_t xf[0x1100];                  /* memory to 0x6FF, registers from 0x1000 */
static int32_t tev_reg[4][4], tev_konst[4][4];
static uint8_t tmem[1 << 19];                /* palettes only */
/* Why a draw can't go with the one before it */
enum { CUT_PASS, CUT_PROGRAM, CUT_TEXTURE, CUT_STATE, CUT_COLORS, CUT_MATRICES, CUT_FULL, CUTS };
static struct { uint32_t frames, draws, parts, batches, vertices, copies, programs, refused_textures, broken, cut[CUTS]; } count, before;
static uint64_t now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000; }
static uint64_t frame_start;
static uint64_t rested;                      /* us without work */

static float xff(uint32_t i) { return *(const RtFloat *)&xf[i]; }
static uint32_t be(const uint8_t *p, int n) { uint32_t v = 0; while (n--) v = v << 8 | *p++; return v; }
static inline uint32_t be2(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return RT_BE(16, v); }
static inline uint32_t be4(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return RT_BE(32, v); }
#define RT_LE32(v) (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__ ? __builtin_bswap32(v) : (v))
static int32_t s11(uint32_t v) { return (int32_t)(v << 21) >> 21; }

/* What a draw needs is worked out again only when a register it comes from has changed */
enum { D_PIXEL = 1, D_VERTEX = 2, D_TEXTURE = 4, D_CONST_VS = 8, D_CONST_PS = 16, D_STATE = 32, D_ROWS = 64, D_FORMAT = 128, D_LIGHTS = 256, D_ALL = 511 };
static uint32_t dirty = D_ALL;
static void hold(void), flush(void);
static void changed(uint32_t what) { hold(); dirty |= what; }

/* ---- vertices ---- */
typedef struct { uint8_t mode, format, count, shift; } Attr; /* mode: 0 none, 1 in the stream, 2 and 3 an 8 or 16-bit index */
typedef uint8_t VecB __attribute__((vector_size(16)));
typedef int32_t VecI __attribute__((vector_size(16)));
typedef uint32_t VecU __attribute__((vector_size(16)));
typedef float VecF __attribute__((vector_size(16)));
/* Each attribute but the matrices' numbers is a step. Numbers are turned into floats four at a time: their bytes are
 * put in the lanes, at the top to be shifted down, and what isn't there is made 0. A scenery is made of
 * tens of thousands of vertices a picture, and on the console a number that goes from integer to float by itself waits
 * for the memory in between. */
enum { FLOATS, SIGNED, UNSIGNED, COLORS };
typedef struct {
    VecB lanes;
    VecI shift, there;                       /* there: all ones in the lanes that the attribute has */
    VecF scale;
    uint8_t kind, mode, words, format;       /* mode: bytes of the index, 0 in the stream; words: written */
    uint32_t in_stream, bytes, at, to;       /* at: its first byte in a vertex of the stream; to: its first word out */
} Step;
/* The formats met so far: a game uses few, and goes back and forth between them. What the GPU is given depends on the
 * attributes alone, so that draws of several formats can still be one. */
enum { FORMATS = 256 };
typedef struct {
    Step steps[12];
    uint32_t key[5];                         /* the registers it comes from */
    uint32_t attributes, size, stride;       /* bytes in the stream, words out */
    uint32_t numbers_at;                     /* the matrices' numbers, among those words */
    uint32_t matrix_mask;
    int matrices, normals3, step_count, array_of[12];
    Attr position, normal, color[2], coord[8];
} Format;
static Format formats[FORMATS], *fmt = formats;
static uint32_t format_count;
static int fmt_vat = -1, sources_old = 1;
static uint32_t frame_draws;

static uint32_t component(uint32_t f) { return f < 2 ? 1 : f < 4 ? 2 : 4; }
static uint32_t color_bytes(uint32_t f) { static const uint8_t n[8] = {2, 3, 4, 2, 3, 4, 4, 4}; return n[f]; }

static void plan(void);
static void finish_jobs(void);
static void vertex_format(int vat)
{
    uint32_t lo = cp[0x50], hi = cp[0x60], a = cp[0x70 + vat], b = cp[0x80 + vat], c = cp[0x90 + vat], n = 0;
    const uint32_t key[5] = {lo, hi, a, b, c};
    fmt_vat = vat;
    sources_old = 1;
    for (uint32_t i = 0; i < format_count; i++) if (!memcmp(formats[i].key, key, sizeof key)) { fmt = &formats[i]; return; }
    if (format_count == FORMATS) { flush(); finish_jobs(); format_count = 0; } /* those before are not to be used any more */
    fmt = &formats[format_count++];
    memset(fmt, 0, sizeof *fmt);
    memcpy(fmt->key, key, sizeof key);
    fmt->matrix_mask = lo & 0x1FF;
    fmt->matrices = __builtin_popcount(fmt->matrix_mask);
    n = (uint32_t)fmt->matrices;
    fmt->position = (Attr){lo >> 9 & 3, a >> 1 & 7, a & 1 ? 3 : 2, a >> 4 & 31};
    fmt->normal = (Attr){lo >> 11 & 3, a >> 10 & 7, a >> 9 & 1 ? 9 : 3, 0};
    fmt->normals3 = a >> 31 && a >> 9 & 1;
    fmt->color[0] = (Attr){lo >> 13 & 3, a >> 14 & 7, 1, 0};
    fmt->color[1] = (Attr){lo >> 15 & 3, a >> 18 & 7, 1, 0};
    const uint32_t bits[8] = {a >> 21, b, b >> 9, b >> 18, (b >> 27 & 15) | (c & 31) << 4, c >> 5, c >> 14, c >> 23};
    for (int i = 0; i < 8; i++) fmt->coord[i] = (Attr){hi >> 2 * i & 3, bits[i] >> 1 & 7, bits[i] & 1 ? 2 : 1, bits[i] >> 4 & 31};
#define SIZE(at, direct) (at.mode == 0 ? 0u : at.mode == 1 ? (direct) : at.mode - 1u)
    n += SIZE(fmt->position, fmt->position.count * component(fmt->position.format));
    n += SIZE(fmt->normal, fmt->normal.count * component(fmt->normal.format)) * (fmt->normal.mode > 1 && fmt->normals3 ? 3 : 1);
    for (int i = 0; i < 2; i++) n += SIZE(fmt->color[i], color_bytes(fmt->color[i].format));
    for (int i = 0; i < 8; i++) n += SIZE(fmt->coord[i], fmt->coord[i].count * component(fmt->coord[i].format));
    fmt->size = n;
    fmt->attributes = (fmt->normal.mode ? HAS_NORMAL : 0) | (fmt->color[0].mode ? HAS_COLOR0 : 0) | (fmt->color[1].mode ? HAS_COLOR1 : 0);
    for (int i = 0; i < 8; i++) if (fmt->coord[i].mode) fmt->attributes |= (uint32_t)HAS_COORD0 << i;
    fmt->attributes |= HAS_INDEX0;           /* without one in the stream, the vertex's matrix is numbered here: see hold */
    if (fmt->matrix_mask & 0xF0) fmt->attributes |= HAS_INDEX1;
    if (fmt->matrix_mask & 0x100) fmt->attributes |= HAS_INDEX2;
    GpuAttr attrs[15];
    uint32_t count_;
    fmt->stride = gx_vertex_layout(fmt->attributes, attrs, &count_);
    plan();
}

static float scales[32];

static uint32_t color_word(const uint8_t *p, uint32_t f) /* red in the low byte */
{
    uint32_t v, r, g, b_, a = 255;
    switch (f) {
    case 0: v = be(p, 2); r = v >> 11; g = v >> 5 & 63; b_ = v & 31; r = r << 3 | r >> 2; g = g << 2 | g >> 4; b_ = b_ << 3 | b_ >> 2; break;
    case 3: v = be(p, 2); r = (v >> 12) * 17; g = (v >> 8 & 15) * 17; b_ = (v >> 4 & 15) * 17; a = (v & 15) * 17; break;
    case 4: v = be(p, 3); r = v >> 18; g = v >> 12 & 63; b_ = v >> 6 & 63; a = v & 63;
            r = r << 2 | r >> 4; g = g << 2 | g >> 4; b_ = b_ << 2 | b_ >> 4; a = a << 2 | a >> 4; break;
    default: r = p[0]; g = p[1]; b_ = p[2]; if (f == 5) a = p[3]; break;
    }
    return a << 24 | b_ << 16 | g << 8 | r;
}

/* ---- batches: draws that the GPU can do as one go to it as one ---- */
enum { MAX_VERTICES = 60000, MAX_INDICES = 65535, MAX_WORDS = 800000 }; /* 21845 of the biggest vertices fit */
typedef struct { uint32_t vertices, indices, words, pieces; int primitive; } Batch;
static Batch batch;                          /* the draws since a register last changed */

typedef struct { const uint8_t *base; uint32_t step, last; } Source; /* a step's array: from an element to the next, the last inside the memory */

static inline VecB gather(const uint8_t *p, const VecB *lanes) /* the bytes from p that lanes numbers */
{
#ifdef __ALTIVEC__
    __vector unsigned char start = __builtin_vec_splat(__builtin_vec_lvsl(0, p), 0); /* one permutation for the alignment too */
    return (VecB)__builtin_vec_perm(__builtin_vec_ld(0, p), __builtin_vec_ld(15, p), (__vector unsigned char)*lanes + start);
#else
    VecB v;
    memcpy(&v, p, 16);
    return __builtin_shuffle(v, *lanes);
#endif
}
static inline void store_words(uint32_t *o, VecF v, uint32_t n) /* 2 or 3 of them */
{
#ifdef __ALTIVEC__
    __vector signed int r = (__vector signed int)v; /* stvewx stores the word that the address picks: all of them are it */
    __builtin_vec_ste(__builtin_vec_splat(r, 0), 0, (int *)o);
    __builtin_vec_ste(__builtin_vec_splat(r, 1), 4, (int *)o);
    if (n > 2) __builtin_vec_ste(__builtin_vec_splat(r, 2), 8, (int *)o);
#else
    memcpy(o, &v, 4 * n);
#endif
}

static void add_step(const Attr *a, int array, uint32_t count, int normal, int color)
{
    if (!a->mode) return;
    uint32_t c = color ? 1 : component(a->format), shift = 0;
    Step *t = &fmt->steps[fmt->step_count];
    memset(t, 0, sizeof *t);
    fmt->array_of[fmt->step_count++] = array;
    t->kind = color ? COLORS : a->format >= 4 ? FLOATS : a->format & 1 ? SIGNED : UNSIGNED;
    t->mode = a->mode - 1;
    t->format = a->format;
    t->bytes = color ? color_bytes(a->format) : count * c;
    t->words = color ? 1 : normal || array == 0 ? 3 : 2;
    t->in_stream = a->mode == 1 ? t->bytes * 1u : (uint32_t)(a->mode - 1);
    if (normal && fmt->normals3 && a->mode > 1) t->in_stream *= 3; /* one index each for the normal and its two companions */
    if (color) return;
    if (a->format < 4) shift = 32 - 8 * c;
    for (uint32_t i = 0; i < count && i < 3; i++) {
        t->there[i] = -1;
        for (uint32_t k = 0; k < c; k++) {                        /* k: from the most significant */
            uint32_t at = 3 - k;                                  /* the byte's place in the lane, from the least */
            if (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__) at = 3 - at;
            t->lanes[4 * i + at] = (uint8_t)(i * c + k);
        }
    }
    float s = a->format >= 4 ? 1 : normal ? (a->format == 1 ? 1.f / 64 : a->format == 3 ? 1.f / 16384 : 1) : scales[a->shift];
    t->shift = (VecI){(int)shift, (int)shift, (int)shift, (int)shift};
    t->scale = (VecF){s, s, s, s};
}

static void plan(void) /* the steps of the current format */
{
    add_step(&fmt->position, 0, fmt->position.count, 0, 0);
    add_step(&fmt->normal, 1, fmt->normal.count, 1, 0);
    for (int i = 0; i < 2; i++) add_step(&fmt->color[i], 2 + i, 0, 0, 1);
    for (int i = 0; i < 8; i++) add_step(&fmt->coord[i], 4 + i, fmt->coord[i].count, 0, 0);
    uint32_t at = (uint32_t)fmt->matrices, to = 0;
    for (int i = 0; i < fmt->step_count; i++) {
        fmt->steps[i].at = at;
        fmt->steps[i].to = to;
        at += fmt->steps[i].in_stream;
        to += fmt->steps[i].words;
    }
    fmt->numbers_at = to;
}

/* The vertices themselves are left to whichever thread is free: a job is a batch, and its pieces are the draws. What a
 * job points to in the game's memory stays as it is until the renderer says that it finished, which waits for them. */
enum { JOBS = 1024, PIECES = 40000, SOURCES = 4096, INLINE = 2 << 20, CHUNK = 4096 };
typedef struct { const uint8_t *p; uint16_t n, source; uint8_t kind, format, row; } Piece; /* row: its matrix's, unless its vertices have theirs */
typedef struct {
    volatile uint32_t done;                  /* 1 + the number of the last job here that ended */
    uint32_t stride, words, indices, pieces;
    const Piece *piece;
    volatile uint32_t *out;
} Job;
static Job *jobs;
static Piece *pieces;
static Source (*sources)[12];
static uint8_t *copied;                      /* vertices that came in the stream itself, which doesn't stay */
static uint32_t pieces_used, sources_used, copied_used, posted_before;
static volatile uint32_t posted, next_job, ended;
static int workers;

enum { AHEAD = 64 };
typedef struct { const uint8_t *from[12][AHEAD]; uint32_t matrix[3][AHEAD]; } Places; /* see find */
typedef struct { VecU words[CHUNK / 4 + 32]; uint16_t indices[MAX_INDICES + 3]; Places places; } Scratch;
static Scratch *own;                         /* the renderer's */

static void add_sources(void) /* where the steps' arrays are now */
{
    static const uint8_t none[48];
    Source *at = sources[sources_used++];
    for (int i = 0; i < fmt->step_count; i++) {
        const Step *t = &fmt->steps[i];
        if (!t->mode) continue;
        uint32_t addr = 0x80000000u | cp[0xA0 + fmt->array_of[i]], top = addr & 0x10000000u ? 0x04000000u : 0x01800000u, off = addr & 0x0FFFFFFFu;
        at[i].step = cp[0xB0 + fmt->array_of[i]] & 0xFF;
        if (!rt_range(addr, t->bytes)) { at[i] = (Source){none, 0, ~0u}; continue; }
        at[i].base = rt_ptr(addr);
        at[i].last = at[i].step ? (top - t->bytes - off) / at[i].step : ~0u;
    }
    sources_old = 0;
}
/* AHEAD vertices at a time, of as many draws as they are: first where each number of theirs is, asking for it, and then
 * the numbers, an attribute after another. They are all over the memory, which is some 500 cycles away, and this CPU does
 * nothing while it waits for what it didn't ask for before. */
static void find(const Format *f, uint32_t row, const Source *from, const uint8_t *p, uint32_t n, uint32_t at, Places *to)
{
    static const uint8_t none[48];
    uint32_t mask = f->matrix_mask, size = f->size;
    if (!mask) for (uint32_t i = 0; i < n; i++) to->matrix[0][at + i] = row;
    else {
        const uint8_t *q = p;
        for (uint32_t i = 0; i < n; i++, q += size) {
            const uint8_t *b = q;
            uint32_t m[3] = {row, 0, 0};
            for (uint32_t k = 0; k < 9; k++) if (mask >> k & 1) {
                uint32_t v = *b++ & 63u;
                if (k) m[k / 4] |= v << 8 * (k & 3); else m[0] = v;
            }
            for (int k = 0; k < 3; k++) to->matrix[k][at + i] = m[k];
        }
    }
    const Step *t = f->steps;
    for (int s = 0; s < f->step_count; s++, t++, from++) {
        const uint8_t *q = p + t->at, **o = &to->from[s][at], *base = from->base;
        uint32_t step = from->step, last = from->last;
        if (!t->mode) for (uint32_t i = 0; i < n; i++, q += size) o[i] = q;
        else if (t->mode == 1) for (uint32_t i = 0; i < n; i++, q += size) {
            uint32_t v = q[0];
            o[i] = v <= last ? base + v * step : none;
            __builtin_prefetch(o[i]);
        } else for (uint32_t i = 0; i < n; i++, q += size) {
            uint32_t v = be2(q);
            o[i] = v <= last ? base + v * step : none;
            __builtin_prefetch(o[i]);
        }
    }
}
/* One attribute of n vertices, to every stride-th word. Four at a time: a number takes some 40 cycles from its bytes to
 * its place, and others can follow it a few behind. */
static inline __attribute__((always_inline)) void numbers(const Step *t, const uint8_t *const *from, uint32_t n, uint32_t *o, uint32_t stride, int kind, uint32_t words)
{
    const VecB lanes = t->lanes;
    const VecI there = t->there;
    const VecF scale = t->scale;
#ifdef __ALTIVEC__
    const VecI by = t->shift;
#else
    const int by = t->shift[0];              /* there is one count for all in SSE2 */
#endif
    /* An infinity, or what isn't a number, would come from memory that has no vertices: the GPU gets a zero for it */
    const VecI most = {0x7F800000, 0x7F800000, 0x7F800000, 0x7F800000};
#define NUMBER(k) VecI v##k = (VecI)gather(from[k], &lanes) & there; if (kind == FLOATS) v##k &= (v##k & most) != most
#define FLOAT(k) VecF f##k = kind == FLOATS ? (VecF)v##k : __builtin_convertvector(kind == SIGNED ? v##k >> by : (VecI)((VecU)v##k >> by), VecF) * scale
    for (; n >= 4; n -= 4, from += 4, o += 4 * stride) {
        NUMBER(0); NUMBER(1); NUMBER(2); NUMBER(3);
        FLOAT(0); FLOAT(1); FLOAT(2); FLOAT(3);
        store_words(o, f0, words);
        store_words(o + stride, f1, words);
        store_words(o + 2 * stride, f2, words);
        store_words(o + 3 * stride, f3, words);
    }
    for (; n; n--, from++, o += stride) { NUMBER(0); FLOAT(0); store_words(o, f0, words); }
#undef NUMBER
#undef FLOAT
}
static void convert(const Format *f, const Places *at, uint32_t n, uint32_t *o)
{
    uint32_t stride = f->stride;
    const Step *t = f->steps;
    for (int s = 0; s < f->step_count; s++, t++) {
        const uint8_t *const *from = at->from[s];
        uint32_t *to = o + t->to;
        if (t->kind == COLORS) {
            if (t->format == 5) for (uint32_t i = 0; i < n; i++, to += stride) { uint32_t v; memcpy(&v, from[i], 4); *to = RT_LE32(v); }
            else for (uint32_t i = 0; i < n; i++, to += stride) *to = color_word(from[i], t->format);
        } else switch (t->kind * 2 + (t->words == 3)) {
        case 2 * FLOATS: numbers(t, from, n, to, stride, FLOATS, 2); break;
        case 2 * FLOATS + 1: numbers(t, from, n, to, stride, FLOATS, 3); break;
        case 2 * SIGNED: numbers(t, from, n, to, stride, SIGNED, 2); break;
        case 2 * SIGNED + 1: numbers(t, from, n, to, stride, SIGNED, 3); break;
        case 2 * UNSIGNED: numbers(t, from, n, to, stride, UNSIGNED, 2); break;
        default: numbers(t, from, n, to, stride, UNSIGNED, 3); break;
        }
    }
    uint32_t *to = o + f->numbers_at;
    for (int k = 0; k < 3; k++) if (f->attributes & (uint32_t)HAS_INDEX0 << k) {
        for (uint32_t i = 0; i < n; i++) to[i * stride] = at->matrix[k][i];
        to++;
    }
}

static uint32_t index_count(uint32_t kind, uint32_t n)
{
    switch (kind) {
    case 0: case 1: return n / 4 * 6 + ((n & 3) == 3 ? 3 : 0);
    case 2: return n / 3 * 3;
    case 3: case 4: return n > 2 ? 3 * (n - 2) : 0;
    case 5: return n & ~1u;
    case 6: return 2 * (n - 1);
    default: return n;
    }
}
static uint16_t *indices(uint16_t *o, uint32_t kind, uint32_t first, uint32_t n)
{
#define I(v) *o++ = (uint16_t)(first + (v))
    switch (kind) {
    case 0: case 1:
        for (uint32_t i = 0; i + 3 < n; i += 4) { I(i); I(i + 1); I(i + 2); I(i); I(i + 2); I(i + 3); }
        if ((n & 3) == 3) { I(n - 3); I(n - 2); I(n - 1); }
        break;
    case 2: for (uint32_t i = 0; i + 2 < n; i += 3) { I(i); I(i + 1); I(i + 2); } break;
    case 3: for (uint32_t i = 0; i + 2 < n; i++) { I(i); I(i + 1 + (i & 1)); I(i + 2 - (i & 1)); } break;
    case 4: for (uint32_t i = 1; i + 1 < n; i++) { I(0); I(i); I(i + 1); } break;
    case 5: for (uint32_t i = 0; i + 1 < n; i += 2) { I(i); I(i + 1); } break;
    case 6: for (uint32_t i = 0; i + 1 < n; i++) { I(i); I(i + 1); } break;
    default: for (uint32_t i = 0; i < n; i++) I(i);
    }
#undef I
    return o;
}

/* The GPU's memory isn't cached: it is written in order, 16 bytes at a time */
static uint32_t pour(Scratch *s, uint32_t n, volatile uint32_t **to, int all)
{
    volatile VecU *o = (volatile VecU *)(volatile void *)*to;
    uint32_t whole = n / 4;
    for (uint32_t i = 0; i < whole; i++) o[i] = s->words[i];
    *to += 4 * whole;
    uint32_t left = n & 3;
    const uint32_t *w = (const uint32_t *)(const void *)&s->words[whole];
    if (all) for (uint32_t i = 0; i < left; i++) (*to)[i] = w[i];
    else memcpy(s->words, w, left * 4);
    return left;
}
static void work(const Job *j, Scratch *s)
{
    uint32_t *buffer = (uint32_t *)(void *)s->words, at = 0, first = 0;
    volatile uint32_t *to = j->out;
    const Format *of = NULL;
    uint16_t *index = s->indices;
    uint32_t found = 0;                      /* vertices in places, all of one format */
    for (uint32_t i = 0; i < j->pieces; i++) {
        const Piece *q = &j->piece[i], *soon = q + 3 < j->piece + j->pieces ? q + 3 : q;
        const Format *f = &formats[q->format];
        const uint8_t *p = q->p;
        __builtin_prefetch(soon->p);
        __builtin_prefetch(soon->p + 128);
        if (f != of && found) {
            convert(of, &s->places, found, buffer + at);
            at += found * j->stride;
            found = 0;
        }
        of = f;
        for (uint32_t left = q->n; left;) {
            if (!found && at + AHEAD * j->stride > CHUNK) at = pour(s, at, &to, 0);
            uint32_t n = AHEAD - found < left ? AHEAD - found : left;
            find(f, q->row, sources[q->source], p, n, found, &s->places);
            found += n;
            p += n * f->size;
            left -= n;
            if (found == AHEAD) {
                convert(f, &s->places, AHEAD, buffer + at);
                at += AHEAD * j->stride;
                found = 0;
            }
        }
        index = indices(index, q->kind, first, q->n);
        first += q->n;
    }
    if (found) {
        convert(of, &s->places, found, buffer + at);
        at += found * j->stride;
    }
    if (j->indices & 1) index[0] = index[-1];
    for (uint32_t i = 0, n = (j->indices + 1) / 2; i < n;) {
        if (at == CHUNK) at = pour(s, at, &to, 0);
        uint32_t k = n - i < CHUNK - at ? n - i : CHUNK - at;
        memcpy(buffer + at, s->indices + 2 * i, 4 * k);
        at += k;
        i += k;
    }
    pour(s, at, &to, 1);
    __sync_synchronize();                    /* before anyone hears that it is done; see gpu_queue.c */
}
static volatile uint32_t worked;              /* us of the threads for vertices */
static uint32_t helped;                      /* and of the renderer doing the same */
static int work_on_one(Scratch *s)
{
    uint32_t n = LOAD(next_job);
    do if (n == LOAD(posted)) return 0;
    while (!__atomic_compare_exchange_n(&next_job, &n, n + 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    Job *j = &jobs[n % JOBS];
    uint32_t from = (uint32_t)now_us();
    work(j, s);
    from = (uint32_t)now_us() - from;
    if (s == own) helped += from; else __atomic_fetch_add(&worked, from, __ATOMIC_RELAXED);
    STORE(j->done, n + 1);
    __atomic_fetch_add(&ended, 1, __ATOMIC_ACQ_REL);
    return 1;
}
static void finish_jobs(void) /* with the renderer's help; after this what they used is free */
{
    uint32_t since = 0;
    while (LOAD(ended) != posted) if (work_on_one(own)) since = 0; else rt_rest(&since);
    posted_before = posted;
    pieces_used = sources_used = copied_used = 0;
    sources_old = 1;
}
static void *worker(void *arg)
{
    Scratch *s = arg;
    uint32_t since = 0;
#ifdef MHTRI360_XENON
    static volatile int number;
    (void)xsdk_thread_move(__atomic_fetch_add(&number, 1, __ATOMIC_RELAXED) ? 5 : 3); /* beside the renderer; on the sound's core */
#endif
    for (;;) if (work_on_one(s)) since = 0; else rt_rest(&since);
    return NULL;
}
static int start_jobs(int threads)
{
    jobs = calloc(JOBS, sizeof *jobs);
    pieces = malloc(PIECES * sizeof *pieces);
    sources = malloc(SOURCES * sizeof *sources);
    copied = malloc(INLINE);
    own = aligned_alloc(16, (sizeof *own + 15) & ~15u);
    if (!jobs || !pieces || !sources || !copied || !own) return 0;
    for (int i = 0; i < threads; i++) {
        pthread_attr_t a;
        pthread_t id;
        Scratch *s = aligned_alloc(16, (sizeof *s + 15) & ~15u);
        pthread_attr_init(&a);
        pthread_attr_setstacksize(&a, 256 * 1024);
        if (s && !pthread_create(&id, &a, worker, s)) { pthread_detach(id); workers++; }
    }
    return 1;
}

static uint32_t map_reg(int map, uint32_t r);
static int title_sheet(void) { return (map_reg(0, 8) & 0xFFFFFF) == (5 << 20 | 255 << 10 | 767); }

/* The title's "PRESS A" isn't one of the game's sprites, whose buttons runtime/game.c knows: a module draws it. So it is
 * known by its part of its sheet, 768x256 in RGB5A3. */
static int title_button(uint32_t kind, const uint8_t *p, uint32_t n)
{
    static const uint32_t part[4] = {524, 187, 555, 219};
    static int told, found;
    if (n != 4 || kind > 4 || !title_sheet() || !(xf[0x1026] & 1)) return 0;
    if (fmt->coord[0].mode != 1 || fmt->coord[0].format != 4 || fmt->coord[0].count != 2 || fmt->matrices || fmt->position.mode != 1 || fmt->normal.mode ||
        (fmt->position.format != 3 && fmt->position.format != 4)) {
        if (told < 12) { told++; rt_log("[title] vertices of another kind: %X %X %X\n", cp[0x50], cp[0x60], fmt->attributes); }
        return 0;
    }
    uint32_t coord = fmt->position.count * (fmt->position.format == 4 ? 4 : 2);
    for (int i = 0; i < 2; i++) coord += SIZE(fmt->color[i], color_bytes(fmt->color[i].format));
    float lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f};
    for (uint32_t i = 0; i < n; i++, p += fmt->size)
        for (uint32_t k = 0; k < 2; k++) {
            float at = rt_f32(be(p + coord + 4 * k, 4));
            if (at < lo[k]) lo[k] = at;
            if (at > hi[k]) hi[k] = at;
        }
    float texels = hi[0] > 4 || hi[1] > 4;   /* or parts of the whole */
    for (int k = 0; k < 2; k++) {
        float side = texels ? 1 : k ? 256 : 768;
        if (fabsf(lo[k] * side - (float)part[k]) > 2.5f || fabsf(hi[k] * side - (float)part[2 + k]) > 2.5f) {
            if (told < 12) { told++; rt_log("[title] another part: %g,%g to %g,%g\n", (double)lo[0], (double)lo[1], (double)hi[0], (double)hi[1]); }
            return 0;
        }
    }
    if (!found++) rt_log("[title] its button is drawn as the pad's\n");
    bp[0x75] = part[0] | part[1] << 12;
    bp[0x76] = part[2] | part[3] << 12;
    return ICON_B;                           /* the Classic Controller's A, by its place */
}

/* The draws that follow one, by the same format and with nothing between them: a model's list is hundreds of small
 * strips. p is after the first, which was taken; returns where they end. They stay where they are. */
static const uint8_t *draws(const uint8_t *p, const uint8_t *end, uint32_t vat)
{
    uint32_t size = fmt->size, stride = fmt->stride, words = batch.words, vertices = batch.vertices, all = batch.indices;
    int primitive = batch.primitive;
    Piece *first = &pieces[pieces_used + batch.pieces], *q = first, *last = pieces + PIECES - 1;
    const uint16_t source = (uint16_t)(sources_used - 1);
    const uint8_t format = (uint8_t)(fmt - formats);
    while (end - p >= 3 && q < last) {
        uint32_t op = p[0];
        if (op < 0x80 || op >= 0xC0 || (op & 7) != vat) break;
        uint32_t kind = op >> 3 & 7, n = be2(p + 1), more = index_count(kind, n);
        const uint8_t *next = p + 3 + n * size;
        if (!n || (kind >= 7 ? 2 : kind >= 5 ? 1 : 0) != primitive || next > end || vertices + n > MAX_VERTICES || n * 3 > MAX_INDICES ||
            all + more > MAX_INDICES || words + n * stride > MAX_WORDS) break;
        __builtin_prefetch(next + 256);
        *q++ = (Piece){p + 3, (uint16_t)n, source, (uint8_t)kind, format, 0};
        words += n * stride;
        vertices += n;
        all += more;
        p = next;
    }
    batch.words = words;
    batch.vertices = vertices;
    batch.indices = all;
    batch.pieces += (uint32_t)(q - first);
    count.draws += (uint32_t)(q - first);
    return p;
}

static int draw(uint32_t kind, const uint8_t *p, uint32_t n, int stays) /* whether p is in the game's memory; 1 if it was taken */
{
    static uint32_t warned;
    int primitive = kind >= 7 ? 2 : kind >= 5 ? 1 : 0;
    if (!fmt->position.mode || !n) return 0;
    if ((bp[0] >> 14 & 3) == 3 && !primitive) return 0;     /* both faces culled */
    if (!bp[0x74] && title_button(kind, p, n)) {
        changed(D_TEXTURE);
        bp[0x74] = ICON_B;
        draw(kind, p, n, stays);
        changed(D_TEXTURE);
        bp[0x74] = 0;
        return 0;
    }
    count.draws++;
    if (n * 3 > MAX_INDICES || n > MAX_VERTICES) { if (!warned++) rt_log("[gx] a draw of %u vertices is too big\n", n); return 0; }
    uint32_t bytes = n * fmt->size + 16, more = index_count(kind, n); /* a vertex's numbers are read 16 bytes at a time */
    if (batch.words + n * fmt->stride > MAX_WORDS || batch.vertices + n > MAX_VERTICES || batch.indices + more > MAX_INDICES || primitive != batch.primitive) hold();
    if (pieces_used + batch.pieces == PIECES || sources_used == SOURCES || (!stays && copied_used + bytes > INLINE)) { flush(); finish_jobs(); }
    if (!stays && bytes <= INLINE) {
        memcpy(copied + copied_used, p, bytes - 16);
        p = copied + copied_used;
        copied_used += bytes;
        stays = 1;
    }
    if (sources_old) add_sources();
    batch.primitive = primitive;
    pieces[pieces_used + batch.pieces++] = (Piece){p, (uint16_t)n, (uint16_t)(sources_used - 1), (uint8_t)kind, (uint8_t)(fmt - formats), 0};
    batch.words += n * fmt->stride;
    batch.indices += more;
    batch.vertices += n;
    if (!stays) { flush(); finish_jobs(); }  /* a huge one */
    return stays;
}

/* ---- the state of a draw ---- */
static GxPixelKey pk;
static GxVertexKey vk;
static GpuDraw d;
static float vsc[VC_COUNT][4], psc[PC_COUNT][4];
static float scale_x = 2, scale_y = (float)GPU_HEIGHT / 456;
static uint32_t used_maps, used_regs;        /* the TEV's registers that are read as they were set, and from bit 4 its constants */
typedef struct Program { struct Program *next; GxPixelKey pk; GxVertexKey vk; GpuProgram *program; } Program;
static Program *programs[1024], *last_program;

static uint32_t hash(const void *p, uint32_t n)
{
    const uint8_t *c = p;
    uint32_t h = 0x811C9DC5u;
    while (n--) h = (h ^ *c++) * 0x01000193u;
    return h ^ h >> 13;
}

static void pixel_key(void)
{
    uint32_t gen = bp[0], ac = bp[0xF3];
    memset(&pk, 0, sizeof pk);
    used_maps = 0;
    pk.stages = (uint8_t)((gen >> 10 & 15) + 1);
    pk.ind_stages = gen >> 16 & 7;
    if (pk.ind_stages > 4) pk.ind_stages = 4;
    pk.alpha_comp0 = ac >> 16 & 7;
    pk.alpha_comp1 = ac >> 19 & 7;
    pk.alpha_op = ac >> 22 & 3;
    uint32_t used_ind = 0, need_divide = 0, written = 0; /* written: by a stage, colours and from bit 4 alphas */
    used_regs = 0;
    for (int i = 0; i < pk.stages; i++) {
        uint32_t ref = bp[0x28 + i / 2] >> (i & 1 ? 12 : 0), sel = bp[0xF6 + i / 2] >> (i & 1 ? 14 : 4), env = bp[0xC0 + 2 * i], aenv = bp[0xC1 + 2 * i];
        uint32_t rs = aenv & 3, ts = aenv >> 2 & 3;
        pk.stage[i].color = env & 0xFFFFFF;
        pk.stage[i].alpha = aenv & 0xFFFFF0;
#define SWAP(t) (uint8_t)((bp[0xF6 + 2 * (t)] & 15) | (bp[0xF7 + 2 * (t)] & 15) << 4)
        pk.stage[i].ras_swap = SWAP(rs);
        pk.stage[i].tex_swap = SWAP(ts);
        for (uint32_t k = 0; k < 16; k += 4) {
            uint32_t in = env >> k & 15, reg = in >> 1;
            if (in < 8 && !(written >> (in & 1 ? reg + 4 : reg) & 1)) used_regs |= 1u << reg;
            if (in == 14) pk.stage[i].konst_color = sel & 31;
        }
        for (uint32_t k = 4; k < 16; k += 3) {
            uint32_t in = aenv >> k & 7;
            if (in < 4 && !(written >> (in + 4) & 1)) used_regs |= 1u << in;
            if (in == 6) pk.stage[i].konst_alpha = sel >> 5 & 31;
        }
        written |= 1u << (env >> 22 & 3) | 16u << (aenv >> 22 & 3);
        if (pk.stage[i].konst_color >= 12) used_regs |= 16u << (pk.stage[i].konst_color & 3);
        if (pk.stage[i].konst_alpha >= 16) used_regs |= 16u << (pk.stage[i].konst_alpha & 3);
        pk.stage[i].channel = ref >> 7 & 7;
        if (ref >> 6 & 1) {
            pk.stage[i].textured = 1;
            pk.stage[i].map = ref & 7;
            pk.stage[i].coord = ref >> 3 & 7;
            used_maps |= 1u << (ref & 7);
            need_divide |= 1u << (ref >> 3 & 7);
        }
        if (pk.ind_stages && bp[0x10 + i] & 0x1FFFF0 && (bp[0x10 + i] & 3) < pk.ind_stages) {
            pk.stage[i].indirect = bp[0x10 + i] & 0x1FFFFF;
            used_ind |= 1u << (bp[0x10 + i] & 3);
        }
    }
    for (int i = 0; i < 4; i++) if (used_ind >> i & 1) {
        pk.ind_map[i] = bp[0x27] >> 6 * i & 7;
        pk.ind_coord[i] = bp[0x27] >> (6 * i + 3) & 7;
        used_maps |= 1u << pk.ind_map[i];
        need_divide |= 1u << pk.ind_coord[i];
    }
    if (!used_ind) pk.ind_stages = 0;
    for (int i = 0; i < 8; i++)
        if (need_divide >> i & 1 && ((xf[0x1040 + i] >> 1 & 1 && (xf[0x1040 + i] >> 4 & 7) == 0) || (xf[0x1012] & 1))) pk.divide |= (uint8_t)(1u << i);
    for (int i = 0; i < 4; i++) if (used_regs >> i & 1) for (int j = 0; j < 4; j++) if (tev_reg[i][j] < 0 || tev_reg[i][j] > 255) pk.wide |= (uint8_t)(1u << i);
    pk.fog = bp[0xF1] >> 21 & 7;
    if (pk.fog == 1 || pk.fog == 3) pk.fog = 0;
    pk.fog_ortho = pk.fog && bp[0xF1] >> 20 & 1;
    pk.dst_alpha = bp[0x42] >> 8 & 1 && !(bp[0x41] & 1);
}

/* The vertex shader's constants that this key reads, but for the rows of draw's own matrices. */
static struct { uint8_t at, n; } runs[24];
static uint32_t run_count;
static int lit;
static void one_run(uint32_t at, uint32_t n)
{
    if (run_count && runs[run_count - 1].at + runs[run_count - 1].n == at) { runs[run_count - 1].n = (uint8_t)(runs[run_count - 1].n + n); return; }
    runs[run_count].at = (uint8_t)at;
    runs[run_count++].n = (uint8_t)n;
}
static void vertex_runs(void)
{
    uint32_t lights = 0, rows = fmt->matrix_mask & 1;
    run_count = 0;
    lit = 0;
    for (int i = 0; i < 4; i++) if (vk.channel[i] & 2) { lit = 1; lights |= (vk.channel[i] >> 2 & 15) | (vk.channel[i] >> 11 & 15u) << 4; }
    one_run(VC_PROJECTION, 4);
    if (!vk.position_index) { one_run(VC_POSITION, 3); if (lit) one_run(VC_NORMAL, 3); }
    for (uint32_t t = 0; t < 8; t++) if (vk.outputs & (uint32_t)OUT_COORD0 << t && vk.gen[t].type < 2) {
        if (vk.gen[t].index) rows = 1; else one_run(VC_TEXTURE + 3 * t, 3);
    }
    if (vk.dual) for (uint32_t t = 0; t < 8; t++) if (vk.outputs & (uint32_t)OUT_COORD0 << t && vk.gen[t].type < 2) one_run(VC_POST + 3 * t, 3);
    if (vk.channels) one_run(VC_AMBIENT, 4);
    for (uint32_t i = 0; i < 8; i++) if (lights >> i & 1) one_run(VC_LIGHTS + 5 * i, 5);
    if (rows) one_run(VC_ROWS, 64);
    if (rows && lit && vk.position_index) one_run(VC_NORMAL_ROWS, 32);
}

static void vertex_key(uint32_t reads)
{
    memset(&vk, 0, sizeof vk);
    vk.outputs = reads;
    vk.attributes = fmt->attributes;
    vk.channels = xf[0x1009] & 3;
    if (vk.channels > 2) vk.channels = 2;
    vk.dual = xf[0x1012] & 1;
    vk.position_index = !fmt->matrix_mask || fmt->matrix_mask & 1;
    for (int i = 0; i < 8; i++) if (reads & (uint32_t)OUT_COORD0 << i) {
        uint32_t t = xf[0x1040 + i], type = t >> 4 & 7;
        vk.gen[i].type = type;
        vk.gen[i].source = t >> 7 & 31;
        if (type == 1) { /* emboss: the coordinate it starts from, without the shift */
            vk.gen[i].type = 0;
            vk.gen[i].source = 5 + (t >> 12 & 7);
        }
        vk.gen[i].projective = !type && t >> 1 & 1;
        vk.gen[i].stq = 0;
        vk.gen[i].normalize = vk.dual && xf[0x1050 + i] >> 8 & 1;
        vk.gen[i].index = fmt->matrix_mask >> (i + 1) & 1;
    }
    uint32_t colors = reads & (OUT_COLOR0 | OUT_COLOR1); /* what isn't read makes no shader of its own */
    for (int i = 0; i < 8; i++) if (vk.gen[i].type >= 2) colors |= 1u << (vk.gen[i].type & 1);
    if (!colors) vk.channels = 0;
    for (int i = 0; i < 4; i++) if ((i & 1) < vk.channels && colors >> (i & 1) & 1) vk.channel[i] = xf[0x100E + i] & 0x7FFF;
    vertex_runs();
}

static GpuProgram *program(void)
{
    if (last_program && !memcmp(&last_program->pk, &pk, sizeof pk) && !memcmp(&last_program->vk, &vk, sizeof vk)) return last_program->program;
    uint32_t h = (hash(&pk, sizeof pk) ^ hash(&vk, sizeof vk) * 31) & 1023;
    Program *p = programs[h];
    while (p && (memcmp(&p->pk, &pk, sizeof pk) || memcmp(&p->vk, &vk, sizeof vk))) p = p->next;
    if (!p) {
        static GxSpirv ps, vs;
        GpuAttr attrs[15];
        uint32_t n, stride = gx_vertex_layout(vk.attributes, attrs, &n);
        if (!(p = calloc(1, sizeof *p))) return NULL;
        p->pk = pk;
        p->vk = vk;
        p->next = programs[h];
        programs[h] = p;
        gx_pixel_shader(&pk, &ps);
        gx_vertex_shader(&vk, &vs);
        if (!ps.overflow && !vs.overflow) p->program = gpu_program(vs.words, vs.count, ps.words, ps.count, attrs, n, stride);
        count.programs++;
    }
    last_program = p;
    return p->program;
}

static GxTextureUse uses[8];
static uint32_t map_reg(int map, uint32_t r)
{
    return bp[(map < 4 ? 0x80 : 0xA0) + r + (map & 3)];
}

static int sheet; /* 1 + the slot whose texture is to be kept as a picture */
static int whole; /* the next texture goes to the log, all of it */
static uint32_t cuts[32][3], cut_count; /* parts of the next texture that the log is to show: corners, and a number */

static void tell_bias(uint8_t bias, int cut, uint32_t range) /* each once: what the game's textures ask for */
{
    static uint32_t told[2][8];
    if (told[cut][bias / 32] >> (bias & 31) & 1) return;
    told[cut][bias / 32] |= 1u << (bias & 31);
    rt_log("[gx] a texture's levels%s are moved by %d/32, from %u/16 to %u/16\n", cut ? ", with holes," : "", (int8_t)bias, (unsigned)(range & 255), (unsigned)(range >> 8));
}

/* What is drawn has holes: only an alpha that is rather high passes. The smaller levels of thin leaves and stems have
 * less alpha than that, and only specks were left of a plant some way off. So these are taken a level finer at least. */
static int cut_out(void)
{
    uint32_t v = bp[0xF3], op = v >> 22 & 3, f[2] = {v >> 16 & 7, v >> 19 & 7}, at[2] = {v & 255, v >> 8 & 255};
    for (int i = 0; i < 2; i++)
        if ((f[i] == 4 || f[i] == 6) && at[i] >= 64 && (op == 0 || (op == 1 && !f[1 - i]))) return 1;
    return 0;
}

static void textures(void)
{
    int cut = cut_out();
    d.tex_mask = 0;
    memset(d.tex, 0, sizeof d.tex);          /* what isn't there is the same for all */
    for (int i = 0; i < 8; i++) {
        uint8_t kind = 0;
        if (used_maps >> i & 1) {
            uint32_t mode = map_reg(i, 0), lod = map_reg(i, 4), image = map_reg(i, 8), tlut = map_reg(i, 0x18);
            GxTexture t = {.addr = (map_reg(i, 0x14) & 0xFFFFFF) << 5, .width = (image & 0x3FF) + 1, .height = (image >> 10 & 0x3FF) + 1, .format = image >> 20 & 15, .levels = 1};
            if (mode >> 5 & 3) { /* mipmaps, as many as the level of detail may reach */
                uint32_t side = t.width > t.height ? t.width : t.height, top = ((lod >> 8 & 0xFF) + 15) / 16;
                while (t.levels <= top && side >> t.levels) t.levels++;
            }
            if (t.format >= 8 && t.format <= 10) { t.palette = tmem + ((tlut & 0x3FF) << 9); t.palette_format = tlut >> 10 & 3; }
            if (!i && sheet) { gx_texture_sheet(&t, (uint32_t)sheet - 1); sheet = 0; }
            if (!i) { for (uint32_t k = 0; k < cut_count; k++) gx_texture_part(&t, cuts[k]); cut_count = 0; }
            if (!i && whole) { /* in bands, as a line of the log has its limits */
                uint32_t w = t.width < 256 ? t.width : 256;
                for (uint32_t y = 0; y < t.height; y += 16) gx_texture_part(&t, (const uint32_t[]){y << 12, w | (y + 16 < t.height ? y + 16 : t.height) << 12, 999});
                whole = 0;
            }
            GpuTexture *icon = i ? NULL : gx_icon((int)(bp[0x74] & 255));
            if (icon) { /* in place of a part of the texture: the coordinates go from 0 to 1 over it */
                float u0 = (float)(bp[0x75] & 0xFFF), v0 = (float)(bp[0x75] >> 12 & 0xFFF), w = (float)(bp[0x76] & 0xFFF) - u0, h = (float)(bp[0x76] >> 12 & 0xFFF) - v0;
                uses[i] = (GxTextureUse){icon, COPY_RGBA, {(float)t.width / w, (float)t.height / h}, {-u0 / w, -v0 / h}};
            }
            if (icon || gx_texture(&t, &uses[i])) {
                kind = uses[i].kind;
                d.tex_mask |= 1u << i;
                d.tex[i].texture = uses[i].texture;
                d.tex[i].wrap_s = mode & 3;
                d.tex[i].wrap_t = mode >> 2 & 3;
                d.tex[i].linear = mode >> 4 & 1;
                d.tex[i].min_linear = mode >> 7 & 1;
                if (t.levels > 1) {
                    d.tex[i].mip = mode >> 5 & 3;
                    int bias = (int8_t)(mode >> 9);
                    d.tex[i].bias = (int8_t)(cut && bias > -32 ? -32 : bias);
                    d.tex[i].least = (uint8_t)((lod & 0xFF) / 16 < t.levels ? (lod & 0xFF) / 16 : t.levels - 1);
                    tell_bias((uint8_t)bias, cut, lod & 0xFFFF);
                }
            } else {
                uses[i] = (GxTextureUse){NULL, 0, {1, 1}, {0, 0}};
                if (count.refused_textures++ < 10) rt_log("[gx] no texture: %08X, %ux%u, format %u\n", t.addr, t.width, t.height, t.format);
            }
        }
        if (pk.map_kind[i] != kind) pk.map_kind[i] = kind;
    }
}

static void row(float *to, uint32_t from, uint32_t n) { memcpy(to, xf + from, 4 * n); } /* their bytes are a float's */
static float of_255[2048];     /* a colour's part, from -1024 to 1023, over 255: looked up, as a number that goes from integer to float is slow */
static void rgba(float *o, uint32_t v) { for (int i = 0; i < 4; i++) o[i] = of_255[1024 + (v >> (24 - 8 * i) & 255)]; }

static void vertex_constants(void)
{
    float (*c)[4] = vsc;
    int ortho = xf[0x1026] & 1;
    memset(c, 0, 4 * sizeof *c);
    /* clip x and y as the game's; z from the Wii's -w to 0 (near to far) moved to 0 to w */
    c[0][0] = xff(0x1020);
    c[1][1] = xff(0x1022);
    c[0][ortho ? 3 : 2] = xff(0x1021);
    c[1][ortho ? 3 : 2] = xff(0x1023);
    c[2][2] = xff(0x1024);
    c[2][3] = xff(0x1025);
    if (ortho) { c[2][3] += 1; c[3][3] = 1; }
    else { c[2][2] -= 1; c[3][2] = -1; }
    if (xff(0x101A) < 0) c[0][0] = -c[0][0], c[0][2] = -c[0][2], c[0][3] = -c[0][3];
    if (xff(0x101B) > 0) c[1][1] = -c[1][1], c[1][2] = -c[1][2], c[1][3] = -c[1][3];
    uint32_t pm = cp[0x30] & 63;
    for (uint32_t i = 0; i < 3; i++) {
        row(c[VC_POSITION + i], 4 * (pm + i), 4);
        row(c[VC_NORMAL + i], 0x400 + 3 * ((pm & 31) + i), 3);
    }
    for (uint32_t t = 0; t < 8; t++) if (vk.outputs & (uint32_t)OUT_COORD0 << t) {
        uint32_t m = t < 4 ? cp[0x30] >> (6 + 6 * t) & 63 : cp[0x40] >> 6 * (t - 4) & 63, post = xf[0x1050 + t] & 63;
        for (uint32_t i = 0; i < 3; i++) {
            row(c[VC_TEXTURE + 3 * t + i], 4 * ((m + i) & 63), 4);
            if (vk.dual) row(c[VC_POST + 3 * t + i], 0x500 + 4 * ((post + i) & 63), 4);
        }
    }
    for (uint32_t i = 0; i < 2; i++) { rgba(c[VC_AMBIENT + i], xf[0x100A + i]); rgba(c[VC_MATERIAL + i], xf[0x100C + i]); }
    if (dirty & D_LIGHTS) for (uint32_t i = 0; i < 8; i++) {
        rgba(c[VC_LIGHTS + 5 * i], xf[0x603 + 16 * i]);
        for (uint32_t j = 0; j < 4; j++) row(c[VC_LIGHTS + 5 * i + 1 + j], 0x604 + 16 * i + 3 * j, 3);
    }
}

static float mantissa_float(uint32_t v) { return rt_f32((v & 0x7FF) << 12 | (v >> 11 & 0x1FF) << 23); } /* sign, exponent and 11 bits */

static void pixel_constants(void)
{
    float (*c)[4] = psc;
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) { /* what isn't read stays as it was, so that it keeps no two draws apart */
        if (used_regs >> i & 1) c[PC_REGISTERS + i][j] = of_255[1024 + tev_reg[i][j]];
        if (used_regs >> i & 16) c[PC_KONST + i][j] = of_255[1024 + tev_konst[i][j]];
    }
    if (pk.alpha_comp0 != 7) c[PC_ALPHA][0] = (float)(bp[0xF3] & 255);
    if (pk.alpha_comp1 != 7) c[PC_ALPHA][1] = (float)(bp[0xF3] >> 8 & 255);
    if (pk.dst_alpha) c[PC_ALPHA][2] = (float)(bp[0x42] & 255) / 255;
    if (pk.fog) {
        c[PC_FOG][0] = mantissa_float(bp[0xEE]);
        c[PC_FOG][1] = (float)(bp[0xEF] & 0xFFFFFF) / 16777216;
        c[PC_FOG][2] = mantissa_float(bp[0xF1]);
        c[PC_FOG][3] = 1.f / (float)(1u << (bp[0xF0] & 31));
        for (int i = 0; i < 3; i++) c[PC_FOG_COLOR][i] = (float)(bp[0xF2] >> (16 - 8 * i) & 255) / 255;
        c[PC_DEPTH][0] = (xff(0x101F) - xff(0x101C)) / 16777216; /* the depth where z / w is 0, and what 1 adds */
        c[PC_DEPTH][1] = xff(0x101C) / 16777216;
    }
#define SU(coord, t) (float)((bp[0x30 + 2 * (coord) + (t)] & 0xFFFF) + 1)
    for (int i = 0; i < pk.stages; i++) if (pk.stage[i].textured) {
        int m = pk.stage[i].map, k = pk.stage[i].coord;
        uint32_t image = map_reg(m, 8);
        float w = (float)((image & 0x3FF) + 1), h = (float)((image >> 10 & 0x3FF) + 1);
        const GxTextureUse *u = &uses[m];
        float *s = c[PC_STAGE + i], *z = c[PC_SIZE + i];
        int copy = pk.map_kind[m] != 0;
        s[0] = (pk.stage[i].indirect ? 1 : SU(k, 0) / w) * (copy ? u->scale[0] : 1);
        s[1] = (pk.stage[i].indirect ? 1 : SU(k, 1) / h) * (copy ? u->scale[1] : 1);
        s[2] = copy ? u->offset[0] : 0;
        s[3] = copy ? u->offset[1] : 0;
        if (pk.stage[i].indirect) z[0] = 1 / w, z[1] = 1 / h, z[2] = SU(k, 0), z[3] = SU(k, 1);
    }
    for (int m = 0; m < 3 && pk.ind_stages; m++) {
        uint32_t a = bp[6 + 3 * m], b = bp[7 + 3 * m], e = bp[8 + 3 * m];
        int scale = (int)((a >> 22 & 3) | (b >> 22 & 3) << 2 | (e >> 22 & 3) << 4) - 17;
        float (*r)[4] = &c[PC_INDIRECT + 2 * m];
        r[0][0] = (float)s11(a) / 1024; r[1][0] = (float)s11(a >> 11) / 1024;
        r[0][1] = (float)s11(b) / 1024; r[1][1] = (float)s11(b >> 11) / 1024;
        r[0][2] = (float)s11(e) / 1024; r[1][2] = (float)s11(e >> 11) / 1024;
        r[0][3] = r[1][3] = ldexpf(1, scale);
    }
    for (int i = 0; i < pk.ind_stages; i++) {
        int m = pk.ind_map[i], k = pk.ind_coord[i];
        uint32_t image = map_reg(m, 8), ss = bp[0x25 + i / 2] >> (i & 1 ? 8 : 0);
        const GxTextureUse *u = &uses[m];
        int copy = pk.map_kind[m] != 0;
        float *s = c[PC_IND_STAGE + i];
        s[0] = SU(k, 0) / (float)((image & 0x3FF) + 1) / (float)(1u << (ss & 15)) * (copy ? u->scale[0] : 1);
        s[1] = SU(k, 1) / (float)((image >> 10 & 0x3FF) + 1) / (float)(1u << (ss >> 4 & 15)) * (copy ? u->scale[1] : 1);
        s[2] = copy ? u->offset[0] : 0;
        s[3] = copy ? u->offset[1] : 0;
    }
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static void state(void)
{
    uint32_t z = bp[0x40], cm = bp[0x41], pe = bp[0x43] & 7;
    d.z_test = z & 1;
    d.z_func = z >> 1 & 7;
    d.z_write = d.z_test && z >> 4 & 1;
    d.blend = cm & 1;
    d.blend_src = cm >> 8 & 7;
    d.blend_dst = cm >> 5 & 7;
    d.subtract = d.blend && cm >> 11 & 1;
    d.color_write = cm >> 3 & 1;
    d.alpha_write = cm >> 4 & 1 && pe != 0 && pe != 2;
    d.dst_alpha_one = pe != 1;
    if (!d.blend && cm & 2) { /* logic operations: those that blending can do */
        uint32_t lop = cm >> 12 & 15;
        if (lop == 5) d.color_write = d.alpha_write = 0;
        else if (lop == 0) { d.blend = 1; d.blend_src = d.blend_dst = 0; d.subtract = 0; }
    }
    if (!d.blend) d.blend_src = d.blend_dst = d.dst_alpha_one = 0; /* what isn't used is the same for all */
    if (!d.z_test) d.z_func = 7;
    d.cull = bp[0] >> 14 & 3;
    float ox = (float)(bp[0x59] & 0x3FF) * 2, oy = (float)(bp[0x59] >> 10 & 0x3FF) * 2;
    float w = fabsf(xff(0x101A)), h = fabsf(xff(0x101B)), range = xff(0x101C), far_ = xff(0x101F), sx = scale_x, sy = scale_y;
    d.viewport[0] = (xff(0x101D) - w - ox) * sx;
    d.viewport[1] = (xff(0x101E) - h - oy) * sy;
    d.viewport[2] = 2 * w * sx;
    d.viewport[3] = 2 * h * sy;
    d.viewport[4] = fminf(fmaxf((far_ - range) / 16777215, 0), 1);
    d.viewport[5] = fminf(fmaxf(far_ / 16777215, 0), 1);
    int x0 = (int)(bp[0x20] >> 12 & 0x7FF) - (int)ox, y0 = (int)(bp[0x20] & 0x7FF) - (int)oy;
    int x1 = (int)(bp[0x21] >> 12 & 0x7FF) + 1 - (int)ox, y1 = (int)(bp[0x21] & 0x7FF) + 1 - (int)oy;
    x0 = clampi((int)((float)x0 * sx + .5f), 0, GPU_WIDTH); x1 = clampi((int)((float)x1 * sx + .5f), 0, GPU_WIDTH);
    y0 = clampi((int)((float)y0 * sy + .5f), 0, GPU_ROWS); y1 = clampi((int)((float)y1 * sy + .5f), 0, GPU_ROWS);
    d.scissor[0] = x0; d.scissor[1] = y0; d.scissor[2] = x1 - x0; d.scissor[3] = y1 - y0;
}

/* ---- one draw of many ----
 * A game changes registers between two draws that turn out to be alike: it sets one to what it was, or one that nothing
 * reads, or only the matrix that places the next object. So when a register changes, what the draws before it
 * need is worked out, and they are held: if the next ones need the same, they go with them. For the matrices to
 * differ, each vertex has its matrix's number: MATRICES of them have room among the constants, fewer with normals. */
enum { MATRICES = 21, LIT_MATRICES = 10 };
static struct {
    Batch b;                                 /* no indices: nothing is held */
    GpuDraw d;
    float vs[VC_COUNT][4], ps[PC_COUNT][4];
    uint32_t matrices, piece;                /* its first */
    int lit, own;                            /* own: each vertex tells its matrix, among the rows as the Wii has them */
} held;

static void post(void) /* what is held goes to the GPU */
{
    if (!held.b.indices) return;
    if (posted - posted_before == JOBS) {    /* what this batch needs is kept */
        uint32_t since = 0;
        while (LOAD(ended) != posted) if (work_on_one(own)) since = 0; else rt_rest(&since);
        posted_before = posted;
    }
    uint32_t n = held.b.indices;
    GpuDraw *q = &held.d;
    volatile uint32_t *v = gpu_room(held.b.words + (n + 1) / 2), *i = v + held.b.words;
    Job *j = &jobs[posted % JOBS];
    j->out = v;
    j->stride = q->vertex_bytes / 4;
    j->words = held.b.words;
    j->indices = n;
    j->piece = pieces + held.piece;
    j->pieces = held.b.pieces;
    q->wait = &j->done;
    q->wait_for = posted + 1;
    STORE(posted, posted + 1);
    if (!workers) while (work_on_one(own)) {}
    if (held.matrices) {
        q->runs[q->run_count].at = VC_ROWS;
        q->runs[q->run_count++].n = (uint8_t)(3 * held.matrices);
        if (held.lit) { q->runs[q->run_count].at = VC_NORMAL_ROWS; q->runs[q->run_count++].n = (uint8_t)(3 * held.matrices); }
    }
    q->vs_const = held.vs[0];
    q->ps_const = held.ps[0];
    q->vertices = (const void *)v;
    q->indices = (const void *)i;
    q->vertex_bytes = held.b.words * 4;
    q->index_count = n;
    gpu_draw(q);
    count.batches++;
    count.vertices += held.b.vertices;
    frame_draws++;
    held.b.indices = 0;
}
void gx_send(void) { post(); }

/* The number of the current matrix among those held; -1 if there is no room */
static int matrix(void)
{
    uint32_t most = lit ? LIT_MATRICES : MATRICES, i = held.matrices;
    while (i--) if (!memcmp(held.vs[VC_ROWS + 3 * i], vsc[VC_POSITION], 48) && (!lit || !memcmp(held.vs[VC_NORMAL_ROWS + 3 * i], vsc[VC_NORMAL], 48))) return (int)i;
    if (held.matrices == most) return -1;
    i = held.matrices++;
    memcpy(held.vs[VC_ROWS + 3 * i], vsc[VC_POSITION], 48);
    if (lit) memcpy(held.vs[VC_NORMAL_ROWS + 3 * i], vsc[VC_NORMAL], 48);
    return (int)i;
}
static int apart(void) /* why the current draws can't go with those held; -1 if they can */
{
    if (d.program != held.d.program || batch.primitive != held.b.primitive) return CUT_PROGRAM;
    /* A stiff part's matrix would be put over the first of a skin's, whose vertices are already made: they went away from
     * the others, to where that part is */
    if (held.own != (fmt->matrix_mask != 0)) return CUT_MATRICES;
    if (d.tex_mask != held.d.tex_mask || memcmp(d.tex, held.d.tex, sizeof d.tex)) return CUT_TEXTURE;
    if (memcmp(&d.z_test, &held.d.z_test, (size_t)(&d.cull + 1 - &d.z_test)) || memcmp(d.viewport, held.d.viewport, sizeof d.viewport) ||
        memcmp(d.scissor, held.d.scissor, sizeof d.scissor)) return CUT_STATE;
    if (memcmp(psc, held.ps, d.ps_count * sizeof *psc)) return CUT_COLORS;
    for (uint32_t i = 0; i < run_count; i++) if (memcmp(vsc[runs[i].at], held.vs[runs[i].at], runs[i].n * sizeof *vsc)) return CUT_MATRICES;
    if (held.b.vertices + batch.vertices > MAX_VERTICES || held.b.indices + batch.indices > MAX_INDICES || held.b.words + batch.words > MAX_WORDS) return CUT_FULL;
    return -1;
}

static int never_together;                   /* tests: each by itself */
static void record_batch(void) /* the memory that its vertices come from */
{
    static Places at;
    for (const Piece *q = pieces + pieces_used, *end = q + batch.pieces; q < end; q++) {
        const Format *f = &formats[q->format];
        gx_record_memory(0x80000000u + (uint32_t)(q->p - rt_ptr(0x80000000u)), q->p >= copied && q->p < copied + INLINE ? 0 : q->n * f->size);
        for (uint32_t i = 0, n; i < q->n; i += n) {
            n = q->n - i < AHEAD ? q->n - i : AHEAD;
            find(f, 0, sources[q->source], q->p + i * f->size, n, 0, &at);
            for (int s = 0; s < f->step_count; s++)
                if (f->steps[s].mode) for (uint32_t k = 0; k < n; k++) {
                    uintptr_t off = (uintptr_t)at.from[s][k] - (uintptr_t)rt_ptr(0x80000000u);
                    if (off < 0x20000000) gx_record_memory(0x80000000u + (uint32_t)off, f->steps[s].bytes);
                }
        }
    }
}
static void hold(void)
{
    if (!batch.indices) { batch.vertices = batch.words = batch.pieces = 0; return; }
    if (gx_recording) record_batch();
    if (dirty & D_PIXEL) { pixel_key(); dirty |= D_TEXTURE | D_CONST_PS | D_VERTEX; }
    if (dirty & D_TEXTURE) { textures(); dirty |= D_CONST_PS | D_VERTEX; }
    if (dirty & (D_VERTEX | D_FORMAT)) {
        uint32_t outputs = vk.outputs, dual = vk.dual;
        vertex_key(gx_pixel_reads(&pk));
        if (vk.outputs != outputs || vk.dual != dual) dirty |= D_CONST_VS;
        d.program = program();
    }
    if (dirty & D_CONST_VS) vertex_constants();
    if (dirty & D_CONST_PS) pixel_constants();
    if (dirty & D_STATE) state();
    if (fmt->matrix_mask && dirty & D_ROWS) {
        memcpy(vsc[VC_ROWS], xf, 64 * sizeof *vsc);
        for (uint32_t i = 0; i < 32; i++) row(vsc[VC_NORMAL_ROWS + i], 0x400 + 3 * i, 3);
    }
    dirty = dirty & D_ROWS && !fmt->matrix_mask ? D_ROWS : 0;
    d.ps_count = pk.ind_stages ? PC_COUNT : PC_STAGE + pk.stages;
    if (d.program && d.scissor[2] > 0 && d.scissor[3] > 0 && d.viewport[2] > 0 && d.viewport[3] > 0) {
        int why = !held.b.indices ? CUT_PASS : never_together ? CUT_FULL : apart(), row_ = 0;
        count.parts++;
        if (why < 0 && !fmt->matrix_mask && (row_ = matrix()) < 0) why = CUT_FULL;
        if (why < 0) {
            held.b.vertices += batch.vertices;
            held.b.indices += batch.indices;
            held.b.words += batch.words;
            held.b.pieces += batch.pieces;
        } else {
            count.cut[why]++;
            post();
            held.d = d;
            held.b = batch;
            held.d.primitive = (uint8_t)batch.primitive;
            held.d.vertex_bytes = fmt->stride * 4;
            held.d.run_count = run_count;
            for (uint32_t i = 0; i < run_count; i++) {
                held.d.runs[i].at = runs[i].at;
                held.d.runs[i].n = runs[i].n;
                memcpy(held.vs[runs[i].at], vsc[runs[i].at], runs[i].n * sizeof *vsc);
            }
            memcpy(held.ps, psc, d.ps_count * sizeof *psc);
            held.lit = lit;
            held.own = fmt->matrix_mask != 0;
            held.piece = pieces_used;
            held.matrices = 0;
            row_ = fmt->matrix_mask ? 0 : matrix();
        }
        for (Piece *q = pieces + pieces_used, *end = q + batch.pieces; q < end; q++) q->row = (uint8_t)(3 * row_);
        pieces_used += batch.pieces;
        if (never_together) post();          /* while the registers are still the draw's: tests/gx_replay.c tells them */
    }
    batch.vertices = batch.indices = batch.words = batch.pieces = 0;
}
static void flush(void) { hold(); post(); }

/* ---- copies from the frame buffer ---- */
static void clear_rectangle(int x, int y, int w, int h) /* as a draw, so that only this much is cleared */
{
    static GxPixelKey ck;
    static GxVertexKey cv;
    static GpuProgram *cp_;
    static const float identity[8][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}, {1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 0}};
    float c[1][4];
    GpuDraw q = {0};
    if (!cp_) {
        static GxSpirv ps, vs;
        GpuAttr attrs[15];
        uint32_t n, stride = gx_vertex_layout(0, attrs, &n);
        ck.stages = 1;
        ck.alpha_comp0 = ck.alpha_comp1 = 7;
        ck.stage[0].color = 0x08FFF0;        /* the previous register, clamped */
        ck.stage[0].alpha = 0x08FF80;
        gx_pixel_shader(&ck, &ps);
        gx_vertex_shader(&cv, &vs);
        cp_ = gpu_program(vs.words, vs.count, ps.words, ps.count, attrs, n, stride);
        if (!cp_) return;
    }
    c[0][0] = (float)(bp[0x4F] & 255) / 255;
    c[0][3] = (float)(bp[0x4F] >> 8 & 255) / 255;
    c[0][2] = (float)(bp[0x50] & 255) / 255;
    c[0][1] = (float)(bp[0x50] >> 8 & 255) / 255;
    float z = (float)(bp[0x51] & 0xFFFFFF) / 16777215;
    q.program = cp_;
    q.vs_const = identity[0]; q.runs[0].n = 8; q.run_count = 1;
    q.ps_const = c[0]; q.ps_count = 1;
    q.z_test = q.z_write = bp[0x40] >> 4 & 1;
    q.z_func = 7;
    q.color_write = bp[0x41] >> 3 & 1;
    q.alpha_write = bp[0x41] >> 4 & 1;
    q.viewport[2] = GPU_WIDTH; q.viewport[3] = GPU_ROWS; q.viewport[5] = 1;
    q.scissor[0] = x; q.scissor[1] = y; q.scissor[2] = w; q.scissor[3] = h;
    volatile uint32_t *v = gpu_room(12);
    const float corners[9] = {-1, 1, z, 3, 1, z, -1, -3, z};
    const uint16_t order[4] = {0, 1, 2, 2};
    uint32_t words[2];
    for (int i = 0; i < 9; i++) v[i] = rt_u32(corners[i]);
    memcpy(words, order, 8);
    v[9] = words[0]; v[10] = words[1]; v[11] = 0;
    q.vertices = (const void *)v; q.vertex_bytes = 36;
    q.indices = (const void *)(v + 9); q.index_count = 3;
    gpu_draw(&q);
}

/* Commands 0x70 to 0x73, which no game writes: runtime/game.c does. The frame buffer's top left corner becomes its own
 * brightness, by the numbers of the game's glow. */
static void glare(void)
{
    static GpuProgram *program;
    static GpuTexture *from;
    static int rows, failed;
    static const uint16_t order[4] = {0, 1, 2, 2};
    float vs[VC_TEXTURE + 3][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}, {1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    float ps[PC_STAGE + 1][4] = {{0}};
    GpuDraw q = {0};
    int w = clampi((int)((float)((bp[0x73] & 0x3FF) + 1) * scale_x + .5f), 1, GPU_WIDTH), h = clampi((int)((float)((bp[0x73] >> 10 & 0x3FF) + 1) * scale_y + .5f), 1, GPU_ROWS);
    if (!program && !failed) {
        static GxSpirv p, v;
        GxPixelKey pixel = {.stages = 1, .alpha_comp0 = 7, .alpha_comp1 = 7, .map_kind = {COPY_GLARE}};
        GxVertexKey vertex = {0};                       /* the coordinate comes from the position */
        GpuAttr attrs[15];
        uint32_t n, stride = gx_vertex_layout(0, attrs, &n);
        pixel.stage[0].color = 0x08FFF8;                /* the texture */
        pixel.stage[0].alpha = 0x08FFC0;
        pixel.stage[0].textured = 1;
        pixel.stage[0].ras_swap = pixel.stage[0].tex_swap = 0xE4;
        vertex.outputs = gx_pixel_reads(&pixel);
        gx_pixel_shader(&pixel, &p);
        gx_vertex_shader(&vertex, &v);
        program = gpu_program(v.words, v.count, p.words, p.count, attrs, n, stride);
        failed = !program;
    }
    if (from && rows < h) { gpu_texture_free(from); from = NULL; }
    if (!from) { rows = (h + 31) & ~31; from = gpu_copy_texture((uint32_t)rows); }
    if (!program || !from) return;
    gpu_copy(from, 0, 0, (w + 7) & ~7, (h + 7) & ~7);
    vs[VC_TEXTURE][0] = vs[VC_TEXTURE][3] = .5f;
    vs[VC_TEXTURE + 1][1] = -.5f * GPU_ROWS / (float)rows;
    vs[VC_TEXTURE + 1][3] = .5f * GPU_ROWS / (float)rows;
    ps[PC_STAGE][0] = ps[PC_STAGE][1] = 1;
    ps[PC_KONST][0] = (float)(bp[0x70] & 255);
    ps[PC_KONST][1] = (float)(bp[0x70] >> 8 & 255);
    ps[PC_KONST][2] = (float)(bp[0x71] & 0xFFFFFF) / 65536;
    ps[PC_KONST][3] = (float)(bp[0x72] & 0xFFFFFF) / 65536;
    ps[PC_KONST + 1][0] = 1.f / (float)(1u << (bp[0x70] >> 16 & 7));
    q.program = program;
    q.vs_const = vs[0]; q.runs[0].n = VC_TEXTURE + 3; q.run_count = 1;
    q.ps_const = ps[0]; q.ps_count = PC_STAGE + 1;
    q.tex[0].texture = from;
    q.tex_mask = 1;
    q.z_func = 7;
    q.color_write = q.alpha_write = 1;
    q.viewport[2] = GPU_WIDTH; q.viewport[3] = GPU_ROWS; q.viewport[5] = 1;
    q.scissor[2] = w; q.scissor[3] = h;
    volatile uint32_t *v = gpu_room(11);
    const float corners[9] = {-1, 1, 0, 3, 1, 0, -1, -3, 0};
    uint32_t words[2];
    for (int i = 0; i < 9; i++) v[i] = rt_u32(corners[i]);
    memcpy(words, order, 8);
    v[9] = words[0]; v[10] = words[1];
    q.vertices = (const void *)v; q.vertex_bytes = 36;
    q.indices = (const void *)(v + 9); q.index_count = 3;
    gpu_draw(&q);
}

static void copy(uint32_t trigger)
{
    int x = bp[0x49] & 0x3FF, y = bp[0x49] >> 10 & 0x3FF, w = (int)(bp[0x4A] & 0x3FF) + 1, h = (int)(bp[0x4A] >> 10 & 0x3FF) + 1;
    int clear = trigger >> 11 & 1;
    flush();
    dirty = D_ALL;
    if (trigger >> 14 & 1 && clear && !(bp[0x41] >> 3 & 1)) {
        /* Not the picture yet, whose copy clears the colours too: the keyboard on the screen makes one of its own before
         * it is drawn, for the depth to be cleared. The Wii writes the whole picture over it later. */
        clear_rectangle(0, 0, GPU_WIDTH, GPU_ROWS);
        return;
    }
    if (trigger >> 14 & 1) { /* the picture */
        float nx = (float)GPU_WIDTH / (float)w, ny = (float)GPU_HEIGHT / (float)h;
        uint32_t argb = (bp[0x4F] >> 8 & 255) << 24 | (bp[0x4F] & 255) << 16 | (bp[0x50] >> 8 & 255) << 8 | (bp[0x50] & 255);
        gpu_present(argb, (float)(bp[0x51] & 0xFFFFFF) / 16777215, clear && bp[0x41] >> 3 & 1, clear && bp[0x40] >> 4 & 1);
        if (clear) clear_rectangle(0, GPU_HEIGHT, GPU_WIDTH, GPU_ROWS - GPU_HEIGHT); /* what isn't in the picture */
        if (w >= 320 && h >= 200 && (float)528 * ny <= GPU_ROWS + 8) { scale_x = nx; scale_y = ny; } /* the next one fills the screen */
        gx_texture_frame();
        count.frames++;
        if (gx_recording) gx_record_again();
        uint64_t t = now_us();
        if (count.frames <= 5 || count.frames == 60) rt_log("[gx] picture %u: %u draws, %u shaders so far\n", count.frames, frame_draws, count.programs);
        frame_draws = 0;
        if (!frame_start) frame_start = t;
        if (t - frame_start >= 10000000) { gx_report(); audio_report(); rt_profile_report(); frame_start = t; }
        return;
    }
    uint32_t addr = (bp[0x4B] & 0xFFFFFF) << 5, format = (trigger >> 4 & 7) | (trigger >> 3 & 1) << 3, luma = (trigger >> 15 & 3) == 3, half = trigger >> 9 & 1;
    int tw = half ? w / 2 : w, th = half ? h / 2 : h;
    static const uint8_t kinds[16] = {COPY_RED, COPY_RED, COPY_RED_ALPHA, COPY_RED_ALPHA, COPY_RGB, COPY_RGBA, COPY_RGBA, COPY_ALPHA,
                                      COPY_RED, COPY_GREEN, COPY_BLUE, COPY_RED_GREEN, COPY_GREEN_BLUE, 0, 0, 0};
    static const uint8_t as[16] = {0, 1, 2, 3, 4, 5, 6, 1, 1, 1, 1, 3, 3, 1, 1, 1}; /* the texture format it is read as */
    uint8_t kind = luma && format < 4 ? (format < 2 ? COPY_LUMA : COPY_LUMA_ALPHA) : kinds[format];
    uint32_t bytes = gx_texture_bytes(as[format], (uint32_t)tw, (uint32_t)th);
    int x0 = (int)((float)x * scale_x) & ~7, y0 = (int)((float)y * scale_y) & ~7;
    int x1 = ((int)ceilf((float)(x + w) * scale_x) + 7) & ~7, y1 = ((int)ceilf((float)(y + h) * scale_y) + 7) & ~7;
    if (x1 > GPU_WIDTH) x1 = GPU_WIDTH;
    if (y1 > GPU_ROWS) y1 = GPU_ROWS;
    count.copies++;
    if ((bp[0x43] & 7) == 3) { static int once; if (!once++) rt_log("[gx] a copy of the depth buffer, not done yet\n"); }
    else if (kind && x1 > x0 && y1 > y0 && rt_range(0x80000000u | addr, bytes)) {
        GpuTexture *t = gx_texture_copy_target(addr, (uint32_t)y1);
        if (t) {
            float rows = (float)((y1 + 31) & ~31);
            const float rect[4] = {(float)w * scale_x / GPU_WIDTH, (float)h * scale_y / rows, (float)x * scale_x / GPU_WIDTH, (float)y * scale_y / rows};
            gpu_copy(t, x0, y0, x1 - x0, y1 - y0);
            gx_texture_copied(addr, bytes, t, kind, rect);
        }
    }
    if (clear) {
        int cx = (int)((float)x * scale_x + .5f), cy = (int)((float)y * scale_y + .5f);
        clear_rectangle(cx, cy, clampi((int)((float)(x + w) * scale_x + .5f), 0, GPU_WIDTH) - cx, clampi((int)((float)(y + h) * scale_y + .5f), 0, GPU_ROWS) - cy);
    }
}

/* ---- commands ---- */
static void write_bp(uint32_t v)
{
    uint32_t r = v >> 24, old = bp[r], n = (old & ~bp_mask) | (v & bp_mask);
    if (r == 0xFE) { bp_mask = v & 0xFFFFFF; return; }
    bp_mask = 0xFFFFFF;
    if (r >= 0xE0 && r < 0xE8) { /* a TEV register or constant, by halves */
        int i = (int)(r - 0xE0) >> 1, hi = r & 1, konst = n >> 23 & 1;
        int32_t a = konst ? (int32_t)(n & 255) : s11(n), b = konst ? (int32_t)(n >> 12 & 255) : s11(n >> 12);
        int32_t *to = konst ? tev_konst[i] : tev_reg[i];
        int ia = hi ? 2 : 0, ib = hi ? 1 : 3;
        if (to[ia] == a && to[ib] == b) return;
        int wide = !konst && (((a | b | to[ia] | to[ib]) & ~255) != 0);
        changed(D_CONST_PS | (wide ? D_PIXEL : 0));
        to[ia] = a;
        to[ib] = b;
        return;
    }
    switch (r) { /* those that do something */
    case 0x45: flush(); finish_jobs(); bp[r] = n; if (n & 2) STORE(finishes, 1); return;
    case 0x47: flush(); finish_jobs(); STORE(token_value, n & 0xFFFF); return;
    case 0x48: flush(); finish_jobs(); STORE(token_value, n & 0xFFFF); STORE(tokens, 1); return;
    case 0x52: copy(n); return;
    case 0x64: bp[r] = n; return;
    case 0x73: flush(); bp[r] = n; glare(); return;
    case 0x74: if (n != old) changed(D_TEXTURE); bp[r] = n; return; /* the next draws show a button of gx_icon.c */
    case 0x77: changed(D_TEXTURE); sheet = (int)(n & 255) + 1; return;
    case 0x79: changed(D_TEXTURE); whole = 1; return;
    case 0x78:
        changed(D_TEXTURE);
        if (cut_count < 32) { cuts[cut_count][0] = bp[0x75]; cuts[cut_count][1] = bp[0x76]; cuts[cut_count++][2] = n & 0xFFFFFF; }
        return;
    case 0x66: changed(D_TEXTURE); gx_texture_changed(); return;
    case 0x65: {
        uint32_t addr = 0x80000000u | (bp[0x64] & 0xFFFFFF) << 5, to = (n & 0x3FF) << 9, size = (n >> 10 & 0x7FF) << 5;
        if (size > sizeof tmem - to) size = sizeof tmem - to;
        if (gx_recording) gx_record_memory(addr, size);
        if (rt_range(addr, size) && memcmp(tmem + to, rt_ptr(addr), size)) { changed(D_TEXTURE); memcpy(tmem + to, rt_ptr(addr), size); gx_palettes_changed(); }
        return;
    }
    }
    if (n == old) return;
    uint32_t what = 0;
    if (r == 0) what = D_PIXEL | D_STATE;
    else if (r >= 0x06 && r <= 0x0E) what = D_CONST_PS;
    else if (r >= 0x10 && r < 0x30) what = r == 0x20 || r == 0x21 ? D_STATE : r == 0x25 || r == 0x26 ? D_CONST_PS : r < 0x20 || r >= 0x27 ? D_PIXEL : 0;
    else if (r >= 0x30 && r < 0x40) what = D_CONST_PS;
    else if (r == 0x40 || r == 0x43 || r == 0x59) what = D_STATE;
    else if (r == 0x41) what = D_STATE | (bp[0x42] & 0x100 ? D_PIXEL : 0);
    else if (r == 0x42) what = D_CONST_PS | D_PIXEL;
    else if (r >= 0x80 && r < 0xC0) what = D_TEXTURE;
    else if (r >= 0xC0 && r < 0xE0) what = D_PIXEL;
    else if (r >= 0xEE && r <= 0xF2) what = D_CONST_PS | (r == 0xF1 ? D_PIXEL : 0);
    else if (r == 0xF3) what = D_CONST_PS | D_PIXEL;
    else if (r >= 0xF6 && r < 0xFE) what = D_PIXEL;
    if (what) changed(what);
    bp[r] = n;
}

static void write_cp(uint32_t r, uint32_t v)
{
    r &= 255;
    if (cp[r] == v) return;
    if (r == 0x30 || r == 0x40) changed(D_CONST_VS);
    else if (r >= 0x50 && r < 0xA0) { changed(D_FORMAT); fmt_vat = -1; }
    else if (r >= 0xA0 && r < 0xC0) sources_old = 1;
    cp[r] = v;
}

static void write_xf(uint32_t addr, uint32_t v)
{
    if (addr >= 0x1100 || xf[addr] == v) return;
    uint32_t what = 0;
    if (addr < 0x700) what = D_CONST_VS | (addr < 0x460 ? D_ROWS : addr >= 0x600 ? D_LIGHTS : 0);
    else if (addr == 0x1009 || (addr >= 0x100E && addr <= 0x1011)) what = D_VERTEX;
    else if (addr == 0x1012 || (addr >= 0x1040 && addr < 0x1048)) what = D_PIXEL | D_VERTEX;
    else if (addr >= 0x1050 && addr < 0x1058) what = D_VERTEX | D_CONST_VS;
    else if (addr >= 0x100A && addr <= 0x100D) what = D_CONST_VS;
    else if (addr >= 0x101A && addr <= 0x101F) what = D_STATE | D_CONST_VS | D_CONST_PS;
    else if (addr >= 0x1020 && addr <= 0x1026) what = D_CONST_VS;
    if (what) changed(what);
    xf[addr] = v;
    if (addr < 0x100 && (v & 0x7F800000) == 0x7F800000 && count.broken++ < 5) rt_log("[gx] a matrix with a number that isn't one: row %u\n", addr / 4);
    if (addr == 0x1018) write_cp(0x30, v);       /* the default matrices, which the CP has too */
    if (addr == 0x1019) write_cp(0x40, v);
}

/* Runs whole commands from p; returns the bytes left over */
static uint32_t run(const uint8_t *p, uint32_t size, int depth)
{
    static uint32_t warned;
    const uint8_t *end = p + size;
    while (p < end) {
        uint32_t left = (uint32_t)(end - p), op = p[0];
        if (op == 0 || op == 0x48 || op == 0x44) { p++; continue; }
        if (op == 0x61) {
            if (left < 5) break;
            write_bp(be4(p + 1));
            p += 5;
        } else if (op == 0x08) {
            if (left < 6) break;
            write_cp(p[1], be4(p + 2));
            p += 6;
        } else if (op == 0x10) {
            if (left < 5) break;
            uint32_t n = be2(p + 1) % 16 + 1, a = be2(p + 3);
            if (left < 5 + 4 * n) break;
            for (uint32_t i = 0; i < n; i++) write_xf(a + i, be4(p + 5 + 4 * i));
            p += 5 + 4 * n;
        } else if (op == 0x20 || op == 0x28 || op == 0x30 || op == 0x38) {
            if (left < 5) break;
            uint32_t array = 12 + ((op - 0x20) >> 3), i = be2(p + 1), v = be2(p + 3), n = (v >> 12) + 1;
            uint32_t addr = 0x80000000u | (cp[0xA0 + array] + i * (cp[0xB0 + array] & 0xFF));
            if (rt_range(addr, 4 * n)) {
                if (gx_recording) gx_record_memory(addr, 4 * n);
                for (uint32_t k = 0; k < n; k++) write_xf((v & 0xFFF) + k, be4(rt_ptr(addr) + 4 * k));
            }
            p += 5;
        } else if (op == 0x40) {
            if (left < 9) break;
            uint32_t addr = 0x80000000u | (be4(p + 1) & 0x1FFFFFE0), n = be4(p + 5);
            if (gx_recording) gx_record_memory(addr, n);
            if (depth < 1 && rt_range(addr, n)) run(rt_ptr(addr), n, depth + 1);
            p += 9;
        } else if (op >= 0x80 && op < 0xC0) {
            if (left < 3) break;
            uint32_t n = be2(p + 1);
            if (fmt_vat != (int)(op & 7)) { changed(D_FORMAT); vertex_format(op & 7); }
            if (left < 3 + n * fmt->size) break;
            int taken = draw((op >> 3) & 7, p + 3, n, depth);
            p += 3 + n * fmt->size;
            if (taken && depth && batch.pieces && !title_sheet()) p = draws(p, end, op & 7);
        } else {
            if (warned++ < 10) rt_log("[gx] %02X isn't a command (%s, %u bytes left)\n", op, depth ? "in a display list" : "in the stream", left);
            p++;
            if (depth) return 0;
        }
    }
    return (uint32_t)(end - p);
}

/* ---- a picture in a file: see gx_record.c ---- */
static uint32_t record_from;                 /* the picture during which it began */
static void record_words(int kind, const void *words, uint32_t n)
{
    const uint8_t *p = words;
    for (uint32_t i = 0, k; i < n; i += k) {
        uint32_t be_[256];
        k = n - i < 256 ? n - i : 256;
        for (uint32_t j = 0; j < k; j++) { memcpy(&be_[j], p + 4 * (i + j), 4); be_[j] = RT_BE(32, be_[j]); }
        gx_record_part(kind, i, be_, 4 * k);
    }
}
static void record_start(void)
{
    flush();
    if (!gx_record_begin()) return;
    const float scale[2] = {scale_x, scale_y};
    dirty = D_ALL;                           /* all that is used is looked at again, and so found */
    record_from = count.frames;
    record_words('C', cp, 256);
    record_words('B', bp, 256);
    record_words('b', &bp_mask, 1);
    record_words('X', xf, 0x1100);
    record_words('R', tev_reg, 16);
    record_words('K', tev_konst, 16);
    record_words('S', scale, 2);
    gx_record_part('T', 0, tmem, sizeof tmem);
}

/* ---- the renderer's thread ---- */
static void *renderer(void *arg)
{
    uint32_t rd = 0, have = 0, room = 1u << 22, since = 0;
    uint8_t *data = malloc(room);
    (void)arg;
#ifdef MHTRI360_XENON
    (void)xsdk_thread_move(2);               /* the game's code runs on the first core */
#endif
    int ok = data && start_jobs(2) && gpu_init();
    if (!ok) rt_log("[gx] no renderer: the game runs without a picture\n");
    for (;;) {
        uint32_t n = LOAD(shown) - rd;
        if (!n) {
            uint64_t from = now_us();
            working = 0;
            rt_rest(&since);
            rested += now_us() - from;
            continue;
        }
        working = 1;
        since = 0;
        if (!ok) { /* only the marks, so that nobody waits for ever */
            static uint32_t w;
            static uint8_t kind;
            for (; n; n--, rd++) {
                w = w << 8 | ring[rd & (RING - 1)];
                if (kind == 0x61 && w == 0x45000002) STORE(finishes, 1);
                if (kind == 0x61 && w >> 16 == 0x4800) { STORE(token_value, w & 0xFFFF); STORE(tokens, 1); }
                kind = (uint8_t)(w >> 24);
            }
            STORE(freed, rd);
            continue;
        }
        if (have + n > room) {
            uint8_t *more = realloc(data, room * 2);
            if (!more) { rt_log("[gx] no memory for a command of %u bytes\n", have); have = 0; } else { data = more; room *= 2; }
            continue;
        }
        uint32_t at = rd & (RING - 1), first = n < RING - at ? n : RING - at;
        memcpy(data + have, ring + at, first);
        memcpy(data + have + first, ring, n - first);
        rd += n;
        STORE(freed, rd);
        have += n;
        if (!gx_recording && gx_record_wanted()) record_start();
        uint32_t left = run(data, have, 0);
        if (gx_recording) { /* the rest of this picture, and all of the next */
            gx_record_part('G', 0, data, have - left);
            if (count.frames - record_from >= 2) { flush(); gx_record_end(); }
        }
        memmove(data, data + have - left, left);
        have = left;
    }
    return NULL;
}

void gx_report(void)
{
    static uint64_t then, rested_then;
    static uint32_t idle_then, wait_then, work_then, help_then;
    static GpuTimes g0;
    GpuTimes g;
    uint64_t t = now_us();
    uint32_t n = count.frames - before.frames, per = n ? n : 1, idle = rt_idle_us, waits = rt_renderer_wait_us, work_ = LOAD(worked), help = helped;
#define EACH(field) ((count.field - before.field) / per)
    gpu_times(&g);
    rt_log("[gx] %.1f pictures/s; each: %u draws in %u batches, %u vertices, %u copies; %u shaders, %u failed; %u MB of textures, %u refused; %u broken matrices\n",
           then ? n * 1e6 / (double)(t - then) : 0, EACH(draws), EACH(batches), EACH(vertices), EACH(copies), count.programs, gpu_failures(),
           gpu_texture_pages / 256, gpu_textures_refused, count.broken);
    rt_log("[gx] a picture's %u groups of draws became %u; what kept the rest apart: %u shaders, %u textures, %u blending and depth, %u colours, %u matrices and lights, %u no room, %u the start or a copy\n",
           EACH(parts), EACH(batches), EACH(cut[CUT_PROGRAM]), EACH(cut[CUT_TEXTURE]), EACH(cut[CUT_STATE]), EACH(cut[CUT_COLORS]), EACH(cut[CUT_MATRICES]), EACH(cut[CUT_FULL]), EACH(cut[CUT_PASS]));
    if (then && n) { /* what each takes: the game and what it waits have 33.3 ms for 30 a second, and so has each of the others */
        rt_log("[time] a picture, the CPU: the game %u us, and %u more waiting for the renderer; the renderer %u us, %u of them on vertices; %u us of vertices on the other threads; the GPU's thread %u us: %u waiting for the GPU, %u for vertices, %u making textures and shaders\n",
               (uint32_t)((t - then) / n) - (idle - idle_then) / n, (waits - wait_then) / n, (uint32_t)((t - then - (rested - rested_then)) / n), (help - help_then) / n,
               (work_ - work_then) / n, (g.busy - g0.busy) / n, (g.showing - g0.showing) / n, (g.vertices - g0.vertices) / n, (g.making - g0.making) / n);
        uint32_t timed = g.timed - g0.timed;
        if (timed) rt_log("[time] a picture, the GPU: %u us from its first command to its last pixel, which was %u us after the CPU's last command; %u words of commands\n",
                          (g.gpu - g0.gpu) / timed, (g.late - g0.late) / timed, (g.words - g0.words) / n);
        else rt_log("[time] a picture, the GPU: not measured here\n");
    }
    rt_stage_report(then ? n : 0);
    rested_then = rested;
    g0 = g;
    idle_then = idle;
    wait_then = waits;
    work_then = work_;
    help_then = help;
    before = count;
    then = t;
    game_report();
}

static void tables(void)
{
    for (int i = 0; i < 32; i++) scales[i] = 1.f / (float)(1u << i);
    for (int i = 0; i < 2048; i++) of_255[i] = (float)(i - 1024) / 255;
}

void gx_start(void)
{
    pthread_attr_t a;
    pthread_t id;
    tables();
    bp[0x59] = 171 | 171 << 10;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 1 << 20);
    running = !pthread_create(&id, &a, renderer, NULL);
    if (running) pthread_detach(id);
}
