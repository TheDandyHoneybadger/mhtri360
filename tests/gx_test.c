/* The renderer against what the Wii would draw. Command streams as a game writes them go through the whole of it, on
 * this PC's OpenGL, and the pixels are compared with integer arithmetic done here. With a folder as its argument,
 * every shader made is left there, for spirv-val and the console's compiler. */
#define gpu_program gpu_program_kept /* see below */
#define gpu_present gpu_present_seen
#include "../runtime/gx_fifo.c"
#undef gpu_program
#undef gpu_present
#include "replay.h"
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glext.h>
#include <stdarg.h>
#include <stdio.h>
#include <unistd.h>
void audio_report(void) {}
void rt_profile_report(void) {}

#include "rt_memory.h"
uint8_t *rt_mem;
uint64_t rt_io_read(uint32_t a, int n) { (void)a; (void)n; abort(); }
void rt_io_write(uint32_t a, uint64_t v, int n) { (void)a; (void)v; (void)n; abort(); }
void rt_wrong_access(uint32_t a, int w) { (void)a; (void)w; abort(); }
void rt_log(const char *f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); fflush(stdout); }

static const char *keep;
static int made;
GpuProgram *gpu_program(const uint32_t *, uint32_t, const uint32_t *, uint32_t, const GpuAttr *, uint32_t, uint32_t);
GpuProgram *gpu_program_kept(const uint32_t *vs, uint32_t vn, const uint32_t *ps, uint32_t pn, const GpuAttr *a, uint32_t n, uint32_t stride)
{
    for (int k = 0; keep && k < 2; k++) {
        char path[512];
        snprintf(path, sizeof path, "%s/%04d.%s.spv", keep, made, k ? "frag" : "vert");
        FILE *f = fopen(path, "wb");
        if (f) { fwrite(k ? ps : vs, 4, k ? pn : vn, f); fclose(f); }
    }
    made++;
    return gpu_program(vs, vn, ps, pn, a, n, stride);
}

static uint8_t shown_[4][GPU_HEIGHT][GPU_WIDTH][4]; /* the last pictures */
static uint32_t shows;
void gpu_present(uint32_t, float, int, int);
void gpu_present_seen(uint32_t argb, float z, int color, int depth)
{
    glReadPixels(0, 0, GPU_WIDTH, GPU_HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, shown_[shows++ & 3]);
    gpu_present(argb, z, color, depth);
}
int rt_kept_file(const char *name, char *out, size_t room) { (void)name; return snprintf(out, room, "/tmp/gx_test_%d.bin", (int)getpid()) < (int)room; }

static uint8_t stream[1 << 20];
static uint32_t len;
static int failures;
static void w8(uint32_t v) { stream[len++] = (uint8_t)v; }
static void w16(uint32_t v) { w8(v >> 8); w8(v); }
static void w32(uint32_t v) { w16(v >> 16); w16(v); }
static void wf(float f) { w32(rt_u32(f)); }
static void BP(uint32_t r, uint32_t v) { w8(0x61); w32(r << 24 | (v & 0xFFFFFF)); }
static void CP(uint32_t r, uint32_t v) { w8(8); w8(r); w32(v); }
static void XF(uint32_t a, uint32_t v) { w8(0x10); w16(0); w16(a); w32(v); }
static void XFF(uint32_t a, float v) { XF(a, rt_u32(v)); }
static void go(void) { uint32_t left = run(stream, len, 0); if (left) { printf("%u bytes left over\n", left); failures++; } len = 0; flush(); }
static uint32_t rnd(void) { static uint32_t s = 12345; s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }

/* What the game's code writes, floats and the rest in any order, against the bytes one after another */
static uint32_t seed_;
static uint32_t any(void) { seed_ = seed_ * 1664525u + 1013904223u; return seed_ >> 7 ^ seed_ << 9; } /* leaves rnd() as it was */
static void ring_order(void)
{
    static uint8_t want[RING];
    uint32_t n = 0, wrong = 0, seen = 0, was = 0;
    running = 1;
    for (int i = 0; i < 400000; i++) {
        uint32_t kind = any() % 8, v = kind == 4 && any() & 1 ? 0x61 : kind == 6 && any() & 1 ? 0x45000002 : any();
        float f = (float)(int32_t)v / 777;
        if (n + 16 > RING / 2) { gx_publish(); n = 0; STORE(freed, shown); rd_seen = freed; }
        uint32_t size = kind < 4 ? 4 : kind < 5 ? 1 : kind < 6 ? 2 : 4, x = kind < 4 ? rt_u32(f) : v;
        for (uint32_t k = 0; k < size; k++) want[(wr + k) & (RING - 1)] = (uint8_t)(x >> 8 * (size - 1 - k));
        n += size;
        if (kind < 4) (any() % 9 ? rt_ring_put_float : rt_fifo_float)(f);
        else if (kind < 5) (any() % 9 ? rt_ring_put8 : rt_fifo8)(v);
        else if (kind < 6) rt_ring_put16(v);
        else if (kind < 7) rt_ring_put32(v);
        else gx_write(v, 4);
        if (!(any() % 50)) gx_publish();
        if (last_bytes == 0 && kind == 6 && v == 0x45000002 && was == 0x61 && shown != wr) wrong++; /* a mark is shown at once */
        was = kind == 4 ? v & 0xFF : 0;
        for (; seen != shown; seen++) wrong += ring[seen & (RING - 1)] != want[seen & (RING - 1)];
    }
    if (wrong) { printf("FAIL %u bytes in the ring\n", wrong); failures++; }
    running = 0;
    wr = wr_shown = rd_seen = shown = freed = float_count = 0;
    set_end();
}

static void check(const char *what, int ok) { if (!ok) { printf("FAIL %s\n", what); failures++; } }
static void pixel(int x, int y, uint8_t p[4]) /* in the Wii's coordinates */
{
    glReadPixels((int)(((float)x + .5f) * scale_x), (int)(((float)y + .5f) * scale_y), 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
}
static int near_(const uint8_t p[4], int r, int g, int b, int a, int tol)
{
    return abs(p[0] - r) <= tol && abs(p[1] - g) <= tol && abs(p[2] - b) <= tol && (a < 0 || abs(p[3] - a) <= tol);
}
static void expect(const char *what, int x, int y, int r, int g, int b, int a, int tol)
{
    uint8_t p[4];
    pixel(x, y, p);
    if (!near_(p, r, g, b, a, tol)) { printf("FAIL %s at %d,%d: %d %d %d %d, not %d %d %d %d\n", what, x, y, p[0], p[1], p[2], p[3], r, g, b, a); failures++; }
}

/* A state like the SDK's after GXInit: an orthographic 640x456 screen, one stage passing the vertex colour */
static void setup(void)
{
    static const float identity[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    for (int i = 0; i < 12; i++) { XFF((uint32_t)i, identity[i]); XFF(0xF0 + (uint32_t)i, identity[i]); XFF(0x5F4 + (uint32_t)i, identity[i]); }
    for (int i = 0; i < 9; i++) XFF(0x400 + (uint32_t)i, i % 4 == 0);
    XFF(0x101A, 320); XFF(0x101B, -228); XFF(0x101C, 16777215); XFF(0x101D, 320 + 342); XFF(0x101E, 228 + 342); XFF(0x101F, 16777215);
    XFF(0x1020, 2.f / 640); XFF(0x1021, -1); XFF(0x1022, -2.f / 456); XFF(0x1023, 1); XFF(0x1024, -1.f / 100); XFF(0x1025, -1); XF(0x1026, 1);
    XF(0x1018, 0x3CF3CF00u); XF(0x1019, 0xF3CF3Cu); /* all coordinates by the identity at row 60 */
    XF(0x1009, 1); XF(0x100E, 0x401); XF(0x1010, 0x401); XF(0x100C, 0xFFFFFFFF); XF(0x100D, 0xFFFFFFFF);
    XF(0x1012, 0);
    for (int i = 0; i < 8; i++) { XF(0x1040 + (uint32_t)i, 5 << 7 | (uint32_t)i << 7); XF(0x1050 + (uint32_t)i, 61); }
    XF(0x103F, 0);
    BP(0x59, 171 | 171 << 10);
    BP(0x20, 342 << 12 | 342); BP(0x21, (342 + 639) << 12 | (342 + 455));
    BP(0x00, 1 << 4);
    BP(0x40, 0x07 << 1); BP(0x41, 0x18); BP(0x42, 0); BP(0x43, 1);
    BP(0xF3, 7 << 16 | 7 << 19);
    BP(0xF6, 4); BP(0xF7, 0xE); BP(0xF8, 4); BP(0xF9, 0xE); BP(0xFA, 4); BP(0xFB, 0xE); BP(0xFC, 4); BP(0xFD, 0xE);
    BP(0x28, 0); BP(0xC0, 0x08FFFA); BP(0xC1, 0x08FFD0);
    BP(0xEE, 0); BP(0xEF, 0); BP(0xF0, 0); BP(0xF1, 0);
    for (uint32_t i = 0; i < 16; i++) BP(0x10 + i, 0);
    /* position xyz float, colour rgba8, one coordinate st float */
    CP(0x50, 1 << 9 | 1 << 13); CP(0x60, 1);
    CP(0x70, 1 | 4 << 1 | 1 << 13 | 5 << 14 | 1 << 21 | 4 << 22 | 1 << 30);
    CP(0x80, 0); CP(0x90, 0);
}
static void vertex(float x, float y, float z, uint32_t c, float s, float t) { wf(x); wf(y); wf(z); w32(c); wf(s); wf(t); }
static void quad(float x, float y, float w, float h, float z, uint32_t c)
{
    w8(0x80); w16(4);
    vertex(x, y, z, c, 0, 0); vertex(x + w, y, z, c, 1, 0); vertex(x + w, y + h, z, c, 1, 1); vertex(x, y + h, z, c, 0, 1);
}
static void tev_reg_(int i, int konst, const int v[4])
{
    BP(0xE0 + 2 * (uint32_t)i, ((uint32_t)v[0] & 0x7FF) | ((uint32_t)v[3] & 0x7FF) << 12 | (konst ? 0x800000 : 0));
    BP(0xE1 + 2 * (uint32_t)i, ((uint32_t)v[2] & 0x7FF) | ((uint32_t)v[1] & 0x7FF) << 12 | (konst ? 0x800000 : 0));
}

/* ---- the TEV in integers ---- */
static int cl(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
typedef struct { int reg[4][4], konst[4][4], ras[4], tex[4]; } Tev;
static int blend_(int a, int b, int c, int d, uint32_t env)
{
    static const int biases[] = {0, 128, -128};
    int shift = (env >> 20 & 3) == 1 ? 1 : (env >> 20 & 3) == 2 ? 2 : 0, half = (env >> 20 & 3) == 3, sub_ = env >> 18 & 1;
    c += c >> 7;
    int l = (a * 256 + (b - a) * c) * (1 << shift);
    l = (l + (half ? 0 : sub_ ? 127 : 128)) >> 8;
    int r = (d + biases[env >> 16 & 3]) * (1 << shift) + (sub_ ? -l : l);
    return half ? r >> 1 : r;
}
static void tev_stage(Tev *t, uint32_t ce, uint32_t ae, int kc, int ka)
{
    int in[4][4], ain[4], out[4], ks[4], kas;
    for (int j = 0; j < 3; j++) ks[j] = kc < 8 ? (8 - kc) * 255 / 8 : kc < 16 ? t->konst[kc - 12][j] : t->konst[kc & 3][(kc - 16) >> 2];
    kas = ka < 8 ? (8 - ka) * 255 / 8 : t->konst[ka & 3][(ka - 16) >> 2];
    for (int i = 0; i < 4; i++) {
        uint32_t s = ce >> (12 - 4 * i) & 15;
        for (int j = 0; j < 3; j++) {
            int v = s < 8 ? t->reg[s >> 1][s & 1 ? 3 : j] : s == 8 ? t->tex[j] : s == 9 ? t->tex[3] : s == 10 ? t->ras[j] : s == 11 ? t->ras[3] : s == 12 ? 255 : s == 13 ? 128 : s == 14 ? ks[j] : 0;
            in[i][j] = i < 3 ? v & 255 : v;
        }
        s = ae >> (13 - 3 * i) & 7;
        ain[i] = s < 4 ? t->reg[s][3] : s == 4 ? t->tex[3] : s == 5 ? t->ras[3] : s == 6 ? kas : 0;
        if (i < 3) ain[i] &= 255;
    }
    int packed[2][3];
    for (int i = 0; i < 2; i++) { packed[i][0] = in[i][0]; packed[i][1] = in[i][0] | in[i][1] << 8; packed[i][2] = packed[i][1] | in[i][2] << 16; }
#define CMP(env, a, b) ((env) >> 18 & 1 ? (a) == (b) : (a) > (b))
    for (int j = 0; j < 4; j++) {
        uint32_t e = j < 3 ? ce : ae;
        int a = j < 3 ? in[0][j] : ain[0], b = j < 3 ? in[1][j] : ain[1], c = j < 3 ? in[2][j] : ain[2], d_ = j < 3 ? in[3][j] : ain[3];
        if ((e >> 16 & 3) != 3) out[j] = blend_(a, b, c, d_, e);
        else {
            uint32_t m = e >> 20 & 3;
            out[j] = d_ + ((m == 3 ? CMP(e, a, b) : CMP(e, packed[0][m], packed[1][m])) ? c : 0);
        }
        out[j] = e >> 19 & 1 ? cl(out[j], 0, 255) : cl(out[j], -1024, 1023);
    }
    for (int j = 0; j < 3; j++) t->reg[ce >> 22 & 3][j] = out[j];
    t->reg[ae >> 22 & 3][3] = out[3];
}

static void texture_map(int map, uint32_t addr, uint32_t w, uint32_t h, uint32_t format, uint32_t mode)
{
    uint32_t b = map < 4 ? 0x80 : 0xA0, m = (uint32_t)map & 3;
    BP(b + m, mode); BP(b + 4 + m, 0); BP(b + 8 + m, (w - 1) | (h - 1) << 10 | format << 20); BP(b + 0x14 + m, addr >> 5);
    BP(0x30 + 2 * (uint32_t)map, w - 1); BP(0x31 + 2 * (uint32_t)map, h - 1);
}

static void random_tev(void)
{
    enum { SIDE = 20 };
    int worst = 0, bad = 0;
    for (int n = 0; n < 640; n++) {
        Tev t;
        int x = n % 32 * SIDE, y = n / 32 * SIDE, stages = 1 + (int)(rnd() % 3);
        uint8_t p[4];
        uint32_t env[3][2], ks[3][2];
        for (int i = 0; i < 4; i++) {
            t.ras[i] = (int)(rnd() & 255);
            t.tex[i] = (int)(rnd() & 255);
            for (int j = 0; j < 4; j++) { t.reg[i][j] = (int)(rnd() & 255); t.konst[i][j] = (int)(rnd() & 255); }
        }
        if (n % 4 == 0) for (int j = 0; j < 4; j++) t.reg[1 + n / 4 % 3][j] = (int)(rnd() & 2047) - 1024;
        setup();
        uint32_t at = 0x100000 + (uint32_t)n * 64; /* a flat RGBA8 tile */
        for (int i = 0; i < 16; i++) {
            uint8_t *m = rt_ptr(0x80000000u | at);
            m[2 * i] = (uint8_t)t.tex[3]; m[2 * i + 1] = (uint8_t)t.tex[0]; m[32 + 2 * i] = (uint8_t)t.tex[1]; m[33 + 2 * i] = (uint8_t)t.tex[2];
        }
        texture_map(0, at, 4, 4, 6, 0);
        for (int i = 0; i < 4; i++) { tev_reg_(i, 0, t.reg[i]); tev_reg_(i, 1, t.konst[i]); }
        BP(0, 1 | 1 << 4 | (uint32_t)(stages - 1) << 10);
        uint32_t sel[2] = {4, 4};
        for (int s = 0; s < stages; s++) {
            uint32_t c = rnd() & 0xFFFF, a = (rnd() & 0xFFF) << 4;
            uint32_t cb = rnd() % 4, ab = rnd() % 4;
            c |= cb << 16 | (rnd() & 1) << 18 | (rnd() % 4 != 0) << 19 | rnd() % 4 << 20 | rnd() % 4 << 22;
            a |= ab << 16 | (rnd() & 1) << 18 | (rnd() % 4 != 0) << 19 | rnd() % 4 << 20 | rnd() % 4 << 22;
            if (s == stages - 1) { c |= 1 << 19; a |= 1 << 19; }
            env[s][0] = c; env[s][1] = a;
            do ks[s][0] = rnd() & 31; while (ks[s][0] >= 8 && ks[s][0] < 12);
            do ks[s][1] = rnd() & 31; while (ks[s][1] >= 8 && ks[s][1] < 16);
            BP(0xC0 + 2 * (uint32_t)s, c); BP(0xC1 + 2 * (uint32_t)s, a);
            if (s < 2) sel[0] |= ks[s][0] << (s ? 14 : 4) | ks[s][1] << (s ? 19 : 9); else sel[1] = 0xE | ks[s][0] << 4 | ks[s][1] << 9;
        }
        BP(0xF6, sel[0]); BP(0xF7, stages == 3 ? sel[1] : 0xE);
        BP(0x28, 0x40 | 0x40 << 12); BP(0x29, 0x40);
        quad((float)x, (float)y, SIDE, SIDE, -1, (uint32_t)t.ras[0] << 24 | (uint32_t)t.ras[1] << 16 | (uint32_t)t.ras[2] << 8 | (uint32_t)t.ras[3]);
        go();
        for (int s = 0; s < stages; s++) tev_stage(&t, env[s][0], env[s][1], (int)ks[s][0], (int)ks[s][1]);
        const int *rc = t.reg[env[stages - 1][0] >> 22 & 3], *ra = t.reg[env[stages - 1][1] >> 22 & 3];
        pixel(x + SIDE / 2, y + SIDE / 2, p);
        int err = 0, e;
        for (int j = 0; j < 4; j++) { e = abs(p[j] - (j < 3 ? rc[j] : ra[3])); if (e > err) err = e; }
        if (err > worst) worst = err;
        /* rounding may tip a comparison or a wrap of a later stage, so a few may be far off; a single stage never */
        if (err > (stages == 1 ? 3 : 12)) {
            bad++;
            if (stages == 1) {
                printf("FAIL one stage %06X %06X, konst %u %u: %d %d %d %d, not %d %d %d %d\n", env[0][0], env[0][1], ks[0][0], ks[0][1], p[0], p[1], p[2], p[3], rc[0], rc[1], rc[2], ra[3]);
                failures++;
            }
        }
    }
    printf("640 random TEV set-ups: %d far off, all of more than one stage\n", bad);
    check("few TEV set-ups differ", bad <= 12);
}

static void drawing(void)
{
    /* position, depth, culling, blending, scissor, alpha test */
    setup();
    BP(0x40, 0x17 | 0 << 1); BP(0x40, 1 | 3 << 1 | 1 << 4);
    BP(0x4F, 0xFF00); BP(0x50, 0); BP(0x51, 0xFFFFFF);
    BP(0x49, 0); BP(0x4A, 639 | 455 << 10); BP(0x52, 1 << 14 | 1 << 11);
    quad(0, 0, 100, 100, -50, 0x204060FF);
    quad(50, 50, 100, 100, -20, 0x80A0C0FF); /* nearer */
    quad(60, 60, 100, 100, -90, 0xFFFFFFFF); /* farther: hidden where the others are */
    go();
    expect("a quad", 25, 25, 0x20, 0x40, 0x60, 255, 0);
    expect("a nearer quad", 75, 75, 0x80, 0xA0, 0xC0, 255, 0);
    expect("a farther quad", 155, 155, 255, 255, 255, 255, 0);
    expect("nothing", 300, 300, 0, 0, 0, 255, 0);
    BP(0x40, 7 << 1); BP(0x00, 1 << 4 | 1 << 14); /* cull back faces */
    quad(200, 0, 50, 50, -1, 0xFF0000FF);        /* clockwise on the screen */
    w8(0x80); w16(4);
    vertex(300, 0, -1, 0x00FF00FF, 0, 0); vertex(300, 50, -1, 0x00FF00FF, 0, 0); vertex(350, 50, -1, 0x00FF00FF, 0, 0); vertex(350, 0, -1, 0x00FF00FF, 0, 0);
    go();
    expect("a front face", 225, 25, 255, 0, 0, 255, 0);
    expect("a back face", 325, 25, 0, 0, 0, 255, 0);
    BP(0, 1 << 4); BP(0x41, 0x18 | 1 | 4 << 8 | 5 << 5);
    quad(200, 0, 50, 50, -1, 0x0000FF80);
    BP(0x41, 0x18 | 1 | 1 << 11);
    quad(0, 0, 40, 40, -1, 0x101010FF);
    BP(0x41, 0x18); BP(0x20, (342 + 400) << 12 | (342 + 100)); BP(0x21, (342 + 409) << 12 | (342 + 109));
    quad(380, 80, 60, 60, -1, 0xFFFF00FF);
    go();
    expect("blended", 225, 25, 127, 0, 128, -1, 1);
    expect("subtracted", 20, 20, 0x10, 0x30, 0x50, 0, 1);
    expect("inside the scissor", 405, 105, 255, 255, 0, 255, 0);
    expect("outside the scissor", 395, 105, 0, 0, 0, 255, 0);
    setup();
    BP(0xF3, 100 | 200 << 8 | 4 << 16 | 1 << 19); /* 100 < alpha < 200 */
    quad(400, 200, 20, 20, -1, 0xFFFFFF64); quad(420, 200, 20, 20, -1, 0xFFFFFF65); quad(440, 200, 20, 20, -1, 0xFFFFFFC8);
    go();
    expect("alpha at the bound", 410, 210, 0, 0, 0, 255, 0);
    expect("alpha between", 430, 210, 255, 255, 255, 0x65, 0);
    expect("alpha past it", 450, 210, 0, 0, 0, 255, 0);
    /* the other primitives, by indexed 16-bit positions in a display list */
    setup();
    static const int16_t pos[8][2] = {{0, 300}, {0, 340}, {40, 300}, {40, 340}, {80, 300}, {80, 340}, {120, 300}, {120, 340}};
    for (int i = 0; i < 8; i++) for (int j = 0; j < 2; j++) rt_w16(0x80200000u + 4 * (uint32_t)i + 2 * (uint32_t)j, (uint32_t)(pos[i][j] * 4) & 0xFFFF);
    CP(0xA0, 0x200000); CP(0xB0, 4); CP(0x51, 0); CP(0x71, 0 | 3 << 1 | 2 << 4 | 1 << 13 | 0 << 14);
    CP(0x50, 2 << 9 | 1 << 13); CP(0x60, 0);
    uint8_t *l = rt_ptr(0x80210000u);
    memset(l, 0, 64);
    l[0] = 0x99; l[2] = 8;
    for (int i = 0; i < 8; i++) { l[3 + 3 * i] = (uint8_t)i; l[4 + 3 * i] = 0x07; l[5 + 3 * i] = 0xE0; }
    w8(0x40); w32(0x00210000); w32(32);
    go();
    expect("a strip from a display list", 20, 320, 0, 255, 0, 255, 0);
    expect("its last triangles", 100, 320, 0, 255, 0, 255, 0);
    expect("beside it", 130, 320, 0, 0, 0, 255, 0);
}

static void textures_(void)
{
    /* every format, 8x8, checked at four texels; then a copy of the frame buffer read back as a texture */
    static const uint8_t formats_[] = {0, 1, 2, 3, 4, 5, 6, 8, 9, 14};
    uint8_t out[64 * 4];
    for (unsigned k = 0; k < sizeof formats_; k++) {
        uint32_t f = formats_[k], at = 0x300000 + k * 0x1000, bytes = gx_texture_bytes(f, 8, 8);
        for (uint32_t i = 0; i < bytes; i++) rt_ptr(0x80000000u | at)[i] = (uint8_t)rnd();
        for (uint32_t i = 0; i < 512; i++) rt_ptr(0x80320000u)[i] = (uint8_t)rnd();
        setup();
        BP(0x64, 0x320000 >> 5); BP(0x65, 0x100 | 16 << 10);
        texture_map(0, at, 8, 8, f, 0);
        BP(0x98, 0x100 | 2 << 10);
        BP(0, 1 | 1 << 4); BP(0x28, 0x40); BP(0xC0, 0x08FFF8); BP(0xC1, 0x08FFC0);
        quad(500, 100, 80, 80, -1, 0xFFFFFFFF);
        go();
        int kind = gx_texture_decode(f, 8, 8, rt_ptr(0x80000000u | at), rt_ptr(0x80320000u), 2, out);
        for (int n = 0; n < 4; n++) {
            int x = (int)(rnd() & 7), y = (int)(rnd() & 7), c[4];
            if (kind == GPU_DXT1) { /* from the game's own bytes */
                const uint8_t *b = rt_ptr(0x80000000u | at) + (y / 4 * 2 + x / 4) * 8;
                int c0 = b[0] << 8 | b[1], c1 = b[2] << 8 | b[3], i = b[4 + y % 4] >> (6 - 2 * (x % 4)) & 3;
                for (int j = 0; j < 3; j++) {
                    int s = j == 0 ? 11 : j == 1 ? 5 : 0, m = j == 1 ? 63 : 31, a = (c0 >> s & m) * 255 / m, z = (c1 >> s & m) * 255 / m;
                    c[j] = i == 0 ? a : i == 1 ? z : c0 > c1 ? (i == 2 ? (2 * a + z) / 3 : (a + 2 * z) / 3) : (a + z) / 2; /* a hole's too */
                }
                c[3] = c0 <= c1 && i == 3 ? 0 : 255;
            } else for (int j = 0; j < 4; j++) c[j] = kind == GPU_R8 ? out[y * 8 + x] : out[(y * 8 + x) * 4 + j];
            char name[32];
            snprintf(name, sizeof name, "format %u, texel %d,%d", f, x, y);
            expect(name, 500 + 10 * x + 5, 100 + 10 * y + 5, c[0], c[1], c[2], c[3], 3);
        }
    }
    setup();
    quad(0, 0, 64, 64, -1, 0xFF8040FF); quad(64, 0, 64, 64, -1, 0x4080FFFF);
    BP(0x49, 0); BP(0x4A, 127 | 63 << 10); BP(0x4B, 0x340000 >> 5); BP(0x52, 6 << 4); /* RGBA8 */
    texture_map(1, 0x340000, 128, 64, 6, 1 << 4);
    BP(0x30, 127); BP(0x31, 63);
    BP(0, 1 | 1 << 4); BP(0x28, 0x41); BP(0xC0, 0x08FFF8); BP(0xC1, 0x08FFC0);
    quad(300, 350, 100, 100, -1, 0xFFFFFFFF);
    go();
    expect("the left of a copy", 325, 400, 0xFF, 0x80, 0x40, 255, 1);
    expect("the right of a copy", 375, 400, 0x40, 0x80, 0xFF, 255, 1);
}

static int glow(int r, int g, int b, int dark, int bright, float ds, float bs, int shift) /* as the game does it */
{
    int y = (r * 77 + g * 150 + b * 29) >> 8;
    if (y < dark) y -= (int)((float)y * ds);
    if (y > bright) y += (int)((float)y * bs);
    return (y > 255 ? 255 : y) >> shift;
}
static void glares(void)
{
    static const struct { int dark, bright, shift; float ds, bs; } sets[] = {{100, 180, 1, .5f, .25f}, {0, 255, 0, 0, 0}, {200, 210, 2, .75f, 1}, {255, 0, 1, .3f, .7f}};
    for (int k = 0; k < 4; k++) {
        uint32_t colors[20];
        setup();
        for (int i = 0; i < 20; i++) { colors[i] = rnd() | 255; quad(16.f * (float)(i % 5), 16.f * (float)(i / 5), 16, 16, -1, colors[i]); }
        quad(80, 0, 16, 64, -1, 0x123456FF);
        BP(0x70, (uint32_t)(sets[k].dark | sets[k].bright << 8 | sets[k].shift << 16));
        BP(0x71, (uint32_t)(sets[k].ds * 65536)); BP(0x72, (uint32_t)(sets[k].bs * 65536)); BP(0x73, 79 | 63 << 10);
        go();
        for (int i = 0; i < 20; i++) {
            int y = glow((int)(colors[i] >> 24), (int)(colors[i] >> 16 & 255), (int)(colors[i] >> 8 & 255), sets[k].dark, sets[k].bright, sets[k].ds, sets[k].bs, sets[k].shift);
            expect("the game's glow", 16 * (i % 5) + 8, 16 * (i / 5) + 8, y, y, y, 255, 1);
        }
        expect("beside the glow", 88, 30, 0x12, 0x34, 0x56, 255, 0);
    }
}

static void lights(void)
{
    /* one white diffuse light over a face turned 60 degrees from it, on a perspective screen; then a spotlight's falloff */
    setup();
    XF(0x1026, 0); XFF(0x1020, 1); XFF(0x1021, 0); XFF(0x1022, 1); XFF(0x1023, 0); XFF(0x1024, -.1f / 99.9f); XFF(0x1025, -10 / 99.9f);
    XF(0x100E, 0 | 2 | 1 << 2 | 2 << 7 | 0 << 9); XF(0x1010, 0x400);
    XF(0x100A, 0x20202000); XF(0x100C, 0xFF8040FF);
    XF(0x603, 0xFFFFFFFF); XFF(0x60A, 0); XFF(0x60B, 0); XFF(0x60C, 1000); /* its position */
    CP(0x50, 1 << 9 | 1 << 11); CP(0x60, 0);
    CP(0x70, 1 | 4 << 1 | 4 << 10);
    BP(0x40, 7 << 1);
    float n[3] = {.8660254f, 0, .5f}, corner[4][2] = {{-1, 1}, {1, 1}, {1, -1}, {-1, -1}};
    w8(0x80); w16(4);
    for (int i = 0; i < 4; i++) { wf(corner[i][0]); wf(corner[i][1]); wf(-1); for (int j = 0; j < 3; j++) wf(n[j]); }
    go();
    float lit_ = .5f + 32.f / 255;
    expect("a lit face", 320, 228, (int)(255 * lit_), (int)(128 * lit_), (int)(64 * lit_), 255, 2);
    XF(0x100E, 0 | 2 | 1 << 2 | 2 << 7 | 3 << 9);
    XFF(0x604, 1); XFF(0x605, 0); XFF(0x606, 0); XFF(0x607, 1); XFF(0x608, 0); XFF(0x609, 1); /* 1 / (1 + d^2) */
    XFF(0x60C, 0); XFF(0x60D, 0); XFF(0x60E, 0); XFF(0x60F, 1);
    XF(0x100A, 0);
    w8(0x80); w16(4);
    for (int i = 0; i < 4; i++) { wf(corner[i][0] * .01f); wf(corner[i][1] * .01f); wf(-1); wf(0); wf(0); wf(1); }
    go();
    expect("light by distance", 320, 228, 127, 64, 32, 255, 2);
    /* fog: linear, half way */
    setup();
    XF(0x1026, 0); XFF(0x1020, 1); XFF(0x1021, 0); XFF(0x1022, 1); XFF(0x1023, 0); XFF(0x1024, -10 / 90.f); XFF(0x1025, -10 * 100 / 90.f); /* near 10, far 100 */
    /* eye z = A / (B - depth); fog = z - C, from 10 to 100: as the SDK works them out */
    float A = 100 * 10 / ((100 - 10) * (100 - 10.f)), B = 100 / (100 - 10.f), C = 10 / (100 - 10.f);
    uint32_t e = 0;
    float mant = B;
    while (mant > 1) { mant /= 2; e++; }
    while (mant > 0 && mant < .5f) { mant *= 2; e--; }
    float a_ = A / (float)(1u << (e + 1));
    BP(0xEE, rt_u32(a_) >> 12); BP(0xEF, (uint32_t)(mant * 8388638)); BP(0xF0, e + 1); BP(0xF1, rt_u32(C) >> 12 | 2 << 21); BP(0xF2, 0x0000FF);
    w8(0x80); w16(4);
    for (int i = 0; i < 4; i++) vertex(corner[i][0] * 55, corner[i][1] * 55, -55, 0xFF0000FF, 0, 0);
    go();
    expect("fog half way", 320, 228, 127, 0, 127, 255, 2);
}

static void indirect(void)
{
    /* an indirect texture that moves the coordinate by whole texels: 8x8 map of numbers, offsets of 2 texels in s */
    setup();
    for (int i = 0; i < 64; i++) rt_ptr(0x80350000u)[i] = (uint8_t)((i & 7) * 32);     /* I8: by column */
    for (int i = 0; i < 128; i++) rt_ptr(0x80351000u)[i] = i & 1 ? 130 : 0;            /* IA8: alpha 0, intensity 130 */
    texture_map(0, 0x350000, 8, 8, 1, 1 | 1 << 2);
    texture_map(1, 0x351000, 8, 8, 3, 0);
    BP(0x30, 7); BP(0x31, 7);
    BP(0, 1 | 1 << 4 | 1 << 16); BP(0x27, 1); BP(0x25, 0);
    BP(0x28, 0x40); BP(0xC0, 0x08FFF8); BP(0xC1, 0x08FFC0);
    /* matrix 0: s += .5 * t, scale 2^1, so 130 - 128 = 2 moves by 2; exponent 18 = 1 + 17 */
    BP(6, 0 | 2 << 22); BP(7, 512 | 0 << 22); BP(8, 0 | 1 << 22);
    BP(0x10, 0 | 7 << 4 | 1 << 9);
    quad(500, 300, 80, 80, -1, 0xFFFFFFFF);
    go();
    /* the map's green and red are both 130 and its alpha 0: s, t and u come from alpha, blue and green */
    expect("an indirect offset", 505, 305, 64, 64, 64, 64, 2);
    expect("an indirect offset that wraps", 575, 305, 32, 32, 32, 32, 2);
}

static void title(float x, float y, float u, float w, float h) /* 64x64, with a part of 31x32 of its sheet */
{
    float u0 = u / w, u1 = (u + 31) / w, v0 = 187.f / h, v1 = 219.f / h;
    w8(0x80); w16(4);
    vertex(x, y, -1, 0xFFFFFFFF, u0, v0); vertex(x + 64, y, -1, 0xFFFFFFFF, u1, v0);
    vertex(x + 64, y + 64, -1, 0xFFFFFFFF, u1, v1); vertex(x, y + 64, -1, 0xFFFFFFFF, u0, v1);
}
static void buttons(void)
{
    /* a sheet of 64x64 with a part from 8,16 to 40,48, drawn with a button in its place and then without */
    setup();
    memset(rt_ptr(0x80350000u), 0x40, 64 * 64);
    texture_map(0, 0x350000, 64, 64, 1, 0);
    BP(0x30, 63); BP(0x31, 63);
    BP(0, 1 | 1 << 4); BP(0x28, 0x40); BP(0xC0, 0x08FFF8); BP(0xC1, 0x08FFC0);
    quad(300, 200, 64, 64, -1, 0xFFFFFFFF);
    BP(0x75, 8 | 16 << 12); BP(0x76, 40 | 48 << 12); BP(0x74, ICON_A);
    quad(100, 200, 64, 64, -1, 0xFFFFFFFF);  /* all of the sheet: the button is where the part was */
    BP(0x74, 0);
    quad(200, 200, 64, 64, -1, 0xFFFFFFFF);
    memset(rt_ptr(0x80400000u), 0xFF, 768 * 256 * 2);
    texture_map(0, 0x400000, 768, 256, 5, 0);
    BP(0x30, 767); BP(0x31, 255);
    title(400, 200, 524, 768, 256);                    /* the title's A, and the part beside it */
    title(464, 200, 400, 768, 256);
    XFF(4 * 60, 1.f / 768); XFF(4 * 61 + 1, 1.f / 256);
    title(400, 100, 524, 1, 1);              /* and by texels, with a matrix that makes them parts */
    title(464, 100, 400, 1, 1);
    go();
    uint8_t p[4];
    pixel(115, 232, p);
    for (int i = ICON_A; i <= ICON_RB; i++) check("every button is drawn", gx_icon(i) != NULL);
    check("the button is green", p[1] > 120 && p[1] > p[0] + 60 && p[1] > p[2] + 60);
    expect("its letter is white", 124, 235, 255, 255, 255, 255, 2);
    expect("a button only where it is asked for", 232, 232, 64, 64, 64, 64, 1);
    expect("what came before it", 332, 232, 64, 64, 64, 64, 1);
    pixel(415, 232, p);
    check("the title's button is red", p[0] > 120 && p[0] > p[1] + 60 && p[0] > p[2] + 60);
    expect("the rest of its sheet", 496, 232, 255, 255, 255, 255, 1);
    pixel(415, 132, p);
    check("the title's button by texels is red", p[0] > 120 && p[0] > p[1] + 60 && p[0] > p[2] + 60);
    expect("the rest of its sheet by texels", 496, 132, 255, 255, 255, 255, 1);
    gpu_textures_refused++;                  /* all are sent again */
    dirty = D_ALL;                           /* as after each picture */
    gx_texture_frame();
    quad(200, 200, 64, 64, -1, 0xFFFFFFFF);
    go();
    expect("a texture sent again", 232, 232, 255, 255, 255, 255, 1);
}

static void middle_copy(void) /* the keyboard's: it clears the depth, and no picture is shown for it */
{
    setup();
    BP(0x40, 1 | 3 << 1 | 1 << 4);
    quad(300, 300, 60, 60, -20, 0x804020FF);
    go();
    uint32_t frames = count.frames;
    BP(0x41, 0); BP(0x40, 1 | 7 << 1 | 1 << 4);
    BP(0x49, 0); BP(0x4A, 639 | 455 << 10); BP(0x51, 0xFFFFFF); BP(0x52, 1 << 14 | 1 << 11);
    BP(0x41, 0x18); BP(0x40, 1 | 3 << 1 | 1 << 4);
    quad(330, 300, 60, 60, -80, 0x20C040FF); /* farther than the first, whose depth is gone */
    go();
    check("no picture for the keyboard's copy", count.frames == frames);
    expect("the colours stay", 310, 330, 0x80, 0x40, 0x20, 255, 1);
    expect("the depth is cleared", 345, 330, 0x20, 0xC0, 0x40, 255, 1);
}

/* Draws that differ in what may go together and in what may not, one after another and over each other, held to be one
 * and then each by itself: the pictures are to be the same, with fewer draws. */
static void random_scene(uint32_t n)
{
    static const float identity[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    int on = 1, own = 0;
    setup();
    BP(0x40, 1 | 3 << 1 | 1 << 4);
    BP(0, 1 | 1 << 4); BP(0x28, 0x40); BP(0xC0, 0x08F8AF); BP(0xC1, 0x08F2F0);
    texture_map(0, 0x350000, 64, 64, 1, 0);
    BP(0x30, 63); BP(0x31, 63);
    for (int i = 0; i < 9; i++) XFF(0x400 + (uint32_t)i, i % 4 == 0);
    XF(0x100A, 0x404040FF); XF(0x100E, 0x401); XF(0x603, 0xFFFFFFFF);
    for (uint32_t i = 0; i < 3; i++) XFF(0x60A + i, i == 2 ? 100 : 30);
    CP(0x71, cp[0x70]);
    for (uint32_t at = 0; at < 30; at += 3) { /* every matrix that a vertex may ask for: none is left from the scene before */
        for (uint32_t k = 0; k < 12; k++) XFF(4 * at + k, identity[k] + (k == 3 ? (float)(at * 5) : 0));
        for (uint32_t k = 0; k < 9; k++) XFF(0x400 + 3 * at + k, k % 4 ? 0 : 1);
    }
    while (n--) {
        int v[4] = {(int)(rnd() & 255), (int)(rnd() & 255), 90, 255};
        switch (rnd() % 14) {
        case 0: case 1: case 2: case 3: { /* the next object's matrix, now and then one of before */
            uint32_t i = rnd() % 40, at = 3 * (rnd() % 10);
            for (uint32_t k = 0; k < 12; k++) XFF(4 * at + k, identity[k] * (k == 0 ? 1 + (float)i / 40 : 1) + (k == 3 ? (float)(i * 7) : k == 7 ? (float)(i * 3) : 0));
            for (uint32_t k = 0; k < 9; k++) XFF(0x400 + 3 * at + k, k % 4 ? (float)i / 50 : 1);
            XF(0x1018, 0x3CF3CF00u | at);
            break;
        }
        case 4: BP(0x40, 1 | 7 << 1 | 1 << 4); BP(0x40, 1 | 3 << 1 | 1 << 4); break; /* set, and set back */
        case 5: tev_reg_(2, 0, v); tev_reg_(3, 1, v); break;                        /* nothing reads them */
        case 6: if (!(rnd() % 3)) { v[3] = 128; tev_reg_(1, 0, v); BP(0xC0, rnd() & 1 ? 0x08F82F : 0x08F8AF); } break;
        case 7: BP(0x41, rnd() & 1 ? 0x18 : 0x18 | 1 | 4 << 8 | 5 << 5); break;
        case 8: on = (int)(rnd() & 1); XF(0x100E, on ? 0x401 | 2 | 1 << 2 | 2 << 7 : 0x401); break;
        case 9: texture_map(0, rnd() & 1 ? 0x350000 : 0x350400, 64, 64, 1, 0); break;
        case 10: BP(0x21, (342 + (rnd() & 1 ? 639 : 400)) << 12 | (342 + 455)); break;
        default: break;
        }
        uint32_t w = 20 + rnd() % 60, c = rnd() | 0xFF, x = rnd() % 300, y = rnd() % 200;
        float z = -1 - (float)(rnd() % 90);
        if (!(rnd() % 12)) own = !own;           /* a few where each vertex tells its matrix, as a skin's do, between stiff ones */
        CP(0x50, 1 << 9 | 1 << 13 | (uint32_t)own);
        w8(0x80 | (rnd() & 1)); w16(4);          /* two formats that are the same */
        for (uint32_t i = 0; i < 4; i++) {
            if (own) w8(rnd() % 3 ? 0 : 3 * (rnd() % 10));
            vertex((float)(x + (i == 1 || i == 2 ? w : 0)), (float)(y + (i > 1 ? w : 0)), z, c, i == 1 || i == 2, i > 1);
        }
    }
}
static void together(void)
{
    static uint8_t scene[2][GPU_HEIGHT][GPU_WIDTH][4];
    static uint8_t commands[sizeof stream];
    uint32_t parts = 0, sent[2] = {0, 0};
    for (uint32_t i = 0; i < 0x1000; i++) rt_mem[0x350000 + i] = (uint8_t)rnd();
    for (int k = 0; k < 40; k++) {
        len = 0;
        random_scene(20 + rnd() % 200);
        uint32_t n = len;
        memcpy(commands, stream, n);
        for (never_together = 0; never_together < 2; never_together++) {
            uint32_t was = count.batches, had = count.parts;
            memcpy(stream, commands, n);
            len = 0;
            setup();
            BP(0x4F, 0); BP(0x50, 0x40); BP(0x51, 0xFFFFFF); BP(0x40, 1 | 7 << 1 | 1 << 4);
            go();
            clear_rectangle(0, 0, GPU_WIDTH, GPU_ROWS);
            memcpy(stream, commands, n);
            len = n;
            go();
            sent[never_together] += count.batches - was;
            if (!never_together) parts += count.parts - had;
            glReadPixels(0, 0, GPU_WIDTH, GPU_HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, scene[never_together]);
        }
        never_together = 0;
        if (memcmp(scene[0], scene[1], sizeof *scene)) {
            uint32_t bad = 0;
            for (uint32_t i = 0; i < sizeof *scene; i++) bad += ((uint8_t *)scene[0])[i] != ((uint8_t *)scene[1])[i];
            printf("FAIL scene %d: %u bytes differ between draws together and apart\n", k, bad);
            failures++;
        }
    }
    check("draws go together", sent[0] * 2 < sent[1]);
    printf("draws together: %u parts in %u, the same picture as in %u\n", parts, sent[0], sent[1]);
}

static void loaded_again(void) /* a texture, a copy over it, and the same texture loaded there once more */
{
    static const int orange[4] = {240, 120, 10, 255};
    enum { AT = 0x344000, BYTES = 64 * 64 * 4 };
    static uint8_t texture[BYTES];
    for (uint32_t i = 0; i < BYTES; i++) texture[i] = i % 64 < 32 ? (i & 1 ? (uint8_t)orange[0] : 255) : (uint8_t)orange[i & 1 ? 2 : 1];
    for (int k = 0; k < 3; k++) {            /* 1: the copy; 0 and 2: the texture */
        if (k != 1) memcpy(rt_mem + AT, texture, BYTES);
        setup();
        if (k == 1) { BP(0x49, 0); BP(0x4A, 63 | 63 << 10); BP(0x4B, AT >> 5); BP(0x52, 6 << 4); BP(0x66, 0); }
        BP(0x66, 0);
        texture_map(0, AT, 64, 64, 6, 0);
        BP(0, 1 | 1 << 4); BP(0x28, 0x40); BP(0xC0, 0x08FFF8); BP(0xC1, 0x08FFC0);
        quad(400, 300, 64, 64, -1, 0xFFFFFFFF);
        go();
        if (k != 1) expect("a texture that comes back", 430, 330, orange[0], orange[1], orange[2], 255, 2);
    }
}

static void levels(void) /* a colour for each level, 64 texels over 16 pixels: the third, unless the game asks for another */
{
    static const uint8_t of[7][3] = {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 0}, {0, 255, 255}, {255, 0, 255}, {255, 255, 255}};
    static const struct { int bias; uint32_t from, to; int level; uint32_t test; } asked[] = {{0, 0, 96, 2}, {-32, 0, 96, 1}, {-64, 0, 96, 0}, {32, 0, 96, 3}, {127, 0, 96, 6}, {-128, 0, 96, 0},
                                                                               {0, 48, 96, 3}, {-64, 16, 96, 1}, {0, 0, 16, 1}, {0, 0, 0, 0}, {-32, 160, 96, 6},
                                                                               {0, 0, 96, 1, 128 | 6 << 16 | 7 << 19}, {0, 0, 96, 1, 200 << 8 | 7 << 16 | 4 << 19}, {-64, 0, 96, 0, 128 | 6 << 16 | 7 << 19}, {32, 0, 96, 1, 64 | 6 << 16 | 1 << 22},
                                                                               {0, 0, 96, 2, 1 | 6 << 16 | 7 << 19}, {0, 0, 96, 2, 128 | 6 << 16 | 7 << 19 | 1 << 22}, {0, 0, 96, 2, 255 | 3 << 16 | 7 << 19}}; /* with holes: a level finer */
    enum { AT = 0x350000 };
    uint8_t *p = rt_mem + AT;
    for (int l = 0; l < 7; l++) {
        uint32_t side = 64u >> l, tiles = side > 4 ? side / 4 * (side / 4) : 1;
        for (uint32_t i = 0; i < tiles * 64; i++) *p++ = i % 64 < 32 ? (i & 1 ? of[l][0] : 255) : of[l][i & 1 ? 2 : 1];
    }
    for (uint32_t i = 0; i < sizeof asked / sizeof *asked; i++) {
        const uint8_t *c = of[asked[i].level];
        setup();
        BP(0x66, 0);
        texture_map(0, AT, 64, 64, 6, 1 << 5 | ((uint32_t)asked[i].bias & 255) << 9);
        BP(0x84, asked[i].from | asked[i].to << 8);
        if (asked[i].test) BP(0xF3, asked[i].test);
        BP(0, 1 | 1 << 4); BP(0x28, 0x40); BP(0xC0, 0x08FFF8); BP(0xC1, 0x08FFC0);
        quad(400, 300, 8, 16 * 456.f / 720, -1, 0xFFFFFFFF);
        go();
        char what[80];
        snprintf(what, sizeof what, "a texture's level, by %d from %u to %u, %06X", asked[i].bias, asked[i].from, asked[i].to, (unsigned)asked[i].test);
        expect(what, 404, 305, c[0], c[1], c[2], 255, 1);
    }
}

/* A picture kept in a file and drawn again from it, the memory it came from cleared meanwhile: gx_record.c */
static void recorded(void)
{
    static uint8_t want[GPU_HEIGHT][GPU_WIDTH][4];
    char path[64];
    enum { TEXELS = 0x350000, PLACES = 0x361000, LIST = 0x370FE0 };
    for (uint32_t i = 0; i < 0x1000; i++) rt_mem[TEXELS + i] = (uint8_t)rnd();
    gx_texture_changed();
    for (int k = 0; k < 4; k++) {
        random_scene(150);
        for (uint32_t i = 0; i < 256; i++) for (uint32_t j = 0; j < 3; j++) { /* and a list of indices, both in the memory */
            uint32_t v = RT_BE(32, rt_u32(j == 2 ? -1.f : (float)(rnd() % 400)));
            memcpy(rt_mem + PLACES + 12 * i + 4 * j, &v, 4);
        }
        uint8_t *list = rt_mem + LIST;
        for (uint32_t i = 0; i < 64; i++) list[i] = 0;
        list[0] = 0x92; list[2] = 30;
        for (uint32_t i = 0; i < 30; i++) list[3 + i] = (uint8_t)rnd();
        CP(0x50, 2 << 9); CP(0x60, 0); CP(0x72, 1 | 4 << 1); CP(0xA0, PLACES); CP(0xB0, 12);
        BP(0x28, 0); BP(0xC0, 0x08FFF2); tev_reg_(1, 0, (const int[4]){200, 90, 20, 255});
        w8(0x40); w32(LIST); w32(64);
        BP(0x4F, 0); BP(0x50, 0x60); BP(0x51, 0xFFFFFF); BP(0x40, 1 | 7 << 1 | 1 << 4); BP(0x41, 0x18); BP(0x49, 0); BP(0x4A, 639 | 455 << 10);
        BP(0x52, 1 << 14 | 1 << 11);
        BP(0x4F, 0);
        /* as the renderer's thread does */
        if (!k) gx_record_ask();
        if (!gx_recording && gx_record_wanted()) record_start();
        uint32_t left = run(stream, len, 0);
        if (gx_recording) {
            gx_record_part('G', 0, stream, len - left);
            if (count.frames - record_from >= 2) { flush(); gx_record_end(); memcpy(want, shown_[(shows - 1) & 3], sizeof want); }
        }
        len = 0;
    }
    check("the record ended", !gx_recording);
    memset(rt_mem + TEXELS, 0, LIST + 64 - TEXELS);
    memset(xf, 0, sizeof xf);
    memset(cp, 0, sizeof cp);
    memset(bp, 0, sizeof bp);
    fmt_vat = -1;
    rt_kept_file("", path, sizeof path);
    shows = 0;
    check("the record is whole", replay(path));
    remove(path);
    check("two pictures in the record", shows == 2);
    check("the same picture from the record", !memcmp(want, shown_[1], sizeof want));
}

static void many_shaders(void) /* the features that random colours don't reach, for the compilers */
{
    for (int n = 0; n < 60; n++) {
        setup();
        uint32_t stages = 1 + rnd() % 6, ind = rnd() % 3, gens = 1 + rnd() % 4;
        BP(0, gens | 2 << 4 | (stages - 1) << 10 | ind << 16);
        for (int m = 0; m < 4; m++) texture_map(m, 0x350000, 8, 8, 1, rnd() & 0x1F);
        for (uint32_t s = 0; s < stages; s++) {
            BP(0xC0 + 2 * s, (rnd() & 0xF7FFFF) | 1 << 19); BP(0xC1 + 2 * s, (rnd() & 0xF7FFFF) | 1 << 19);
            BP(0x10 + s, ind ? rnd() & 0x1FFFFF : 0);
        }
        for (uint32_t s = 0; s < 3; s++) BP(0x28 + s, (rnd() & 0x3) | rnd() % gens << 3 | 0x40 | (rnd() & 1) << 7 | (rnd() & 3) << 12 | rnd() % gens << 15 | 0x40 << 12 | (rnd() % 7) << 19);
        BP(0x27, (rnd() & 3) | rnd() % gens << 3 | (rnd() & 3) << 6 | rnd() % gens << 9);
        BP(0xF1, (rnd() & 0xFFFFF) | (rnd() & 7) << 21 | (rnd() & 1) << 20);
        BP(0xF3, rnd() & 0xFFFFFF);
        XF(0x1009, 2); XF(0x1012, rnd() & 1);
        for (uint32_t i = 0; i < 4; i++) XF(0x100E + i, rnd() & 0x7FFF);
        for (uint32_t i = 0; i < 4; i++) { XF(0x1040 + i, (rnd() & 1) << 1 | (rnd() % 4 ? 0 : 2) << 4 | rnd() % 7 << 7); XF(0x1050 + i, 61 | (rnd() & 1) << 8); }
        CP(0x50, (rnd() & 0x1FF) | 1 << 9 | 1 << 11 | 1 << 13 | 1 << 15); CP(0x60, 1 | 1 << 2);
        CP(0x70, 1 | 4 << 1 | 4 << 10 | 1 << 13 | 5 << 14 | 1 << 17 | 5 << 18 | 1 << 21 | 4 << 22); CP(0x80, 1 | 4 << 1);
        int m;
        go();
        vertex_format(0);
        m = fmt->matrices;
        w8(0x80); w16(4);
        for (int i = 0; i < 4; i++) { for (int j = 0; j < m; j++) w8(0); for (uint32_t j = 0; j < fmt->size - (uint32_t)m; j++) w8(rnd() & 0x3F); }
        go();
    }
}

int main(int argc, char **argv)
{
    keep = argc > 1 && strcmp(argv[1], "-") ? argv[1] : NULL; /* a second argument: with threads for the vertices */
    rt_mem = rt_reserve();
    tables();
    ring_order();
    gpu_direct = 1;                          /* the pixels are read back between draws */
    if (!rt_mem || !start_jobs(argc > 2 ? 2 : 0) || !gpu_init()) { printf("no OpenGL here: skipped\n"); return 77; }
    scale_y = (float)GPU_HEIGHT / 456;
    random_tev();
    drawing();
    textures_();
    glares();
    lights();
    indirect();
    buttons();
    middle_copy();
    together();
    loaded_again();
    levels();
    recorded();
    many_shaders();
    check("every shader was made", !gpu_failures());
    check("OpenGL has no errors", glGetError() == GL_NO_ERROR);
    printf("%d shader pairs, %d failures\n", made, failures);
    return failures != 0;
}
