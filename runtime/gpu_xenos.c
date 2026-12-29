/* The console's GPU, through xsdk. The target is in eDRAM; the picture and the game's copies of its frame buffer are
 * resolves from it. Shaders are compiled here, on the console, as the game first needs them, and kept (gpu_cache.c). */
#include "gx.h"
#include "gpu_cache.h"
#include "rt_sys.h"
#include "gpu_private.h" /* xsdk's own: xsdk_gpu_swap */
#include "gpu_restart.h"
#include <math.h>
#include <stdlib.h>
#include <xsdk/gpu.h>
#include <xsdk/present.h>
#include <xsdk/shader.h>
#include <xsdk/texture.h>
#include <xsdk/thread.h>
#include <xsdk/xsc.h>

struct GpuTexture { XsdkTexture t; uint32_t page, pages, serial; }; /* serial: a pointer may come back for another texture */
static uint32_t serials;
struct GpuProgram {
    XsdkShader vs, ps;
    int8_t slot[8];                          /* a texture map's fetch constant */
    const struct Literal *literals[2];
    uint32_t literal_count[2], stride;
    uint32_t stopped, left_out;              /* seconds: when the GPU last stopped at it, and until when it isn't drawn */
};

/* ---- memory ----
 * Textures are in 4 KB pages of one pool: xsdk's own allocations come in 64 KB ones, and most textures are small. */
enum { POOL_PAGES = 18432, PENDING = 4096 };
const uint32_t dev_texture_bytes = sizeof(GpuTexture), dev_program_bytes = sizeof(GpuProgram);
static volatile uint32_t *pool;
static uint8_t taken[POOL_PAGES];
static uint32_t next_page, pool_pages = POOL_PAGES;
static struct { uint32_t page, pages, fence; } pending[PENDING];
static uint32_t pending_head, pending_tail, unfenced;   /* those from unfenced on wait for the next fence */
static int fresh = 1;                                   /* after a resolve every state is to be set again */

/* Where the display's registers aren't there, as in Xenia, pictures are shown by the kernel's swap alone */
enum { FRONTS = 3, ASIDE_WIDTH = 80, ASIDE_ROWS = 16 };
static volatile uint32_t *fronts[FRONTS];
static uint32_t front_fence[FRONTS], front_at;
static int open_fronts(void)
{
    gpu_emulated = 1;
    for (int i = 0; i < FRONTS; i++) {
        if (!(fronts[i] = xsdk_gpu_alloc(xsdk_gpu_resolve_bytes(GPU_WIDTH, GPU_HEIGHT)))) return 0;
        front_fence[i] = xsdk_gpu_fence();
    }
    return 1;
}

/* A GPU that has stopped for good is started anew, by itself: the game goes on with the next picture. It has stopped when
 * a second went by STOPPED times without its reaching another draw. */
enum { STOPPED = 2 };
static volatile uint32_t *reached;                      /* the GPU writes how far it is */
static uint32_t late_since, late_at, late_for;          /* seconds, where it was then, and the fence that it was late for */
static void recover(void);
static void in_time(void) { late_since = 0; }
static void is_late(void) /* by a second more */
{
    uint32_t at = reached ? *reached : 0;
    if (at != late_at) { late_at = at; late_since = 0; }
    rt_log("[gpu] the GPU is %u seconds behind\n", (unsigned)++late_since);
    if (late_since >= STOPPED && !gpu_emulated) recover();
}
static int gpu_wait(uint32_t f) /* a second at the most, but for one that has stopped */
{
    if (xsdk_gpu_wait(f, 1000) >= 0) {
        if ((int32_t)(f - late_for) >= 0) in_time(); /* one from before says nothing */
        return 1;
    }
    late_for = f;
    is_late();
    return xsdk_gpu_fence_done(f);
}
static void release_done(int wait)
{
    while (pending_head != unfenced) {
        uint32_t i = pending_head % PENDING;
        if (!xsdk_gpu_fence_done(pending[i].fence)) {
            if (!wait) return;
            (void)gpu_wait(pending[i].fence);
            wait = 0;
        }
        memset(taken + pending[i].page, 0, pending[i].pages);
        gpu_texture_pages -= pending[i].pages;
        pending_head++;
    }
}
static uint32_t mark(void) /* a fence, which what was freed so far waits for */
{
    uint32_t f = xsdk_gpu_fence();
    for (; unfenced != pending_tail; unfenced++) pending[unfenced % PENDING].fence = f;
    return f;
}

static int find_pages(uint32_t n, uint32_t *at)
{
    for (int pass = 0; pass < 2; pass++) {
        uint32_t from = pass ? 0 : next_page, run = 0;
        for (uint32_t i = from; i < pool_pages; i++) {
            run = taken[i] ? 0 : run + 1;
            if (run == n) { *at = i + 1 - n; next_page = i + 1 < pool_pages ? i + 1 : 0; return 1; }
        }
    }
    return 0;
}

volatile uint32_t *dev_memory(uint32_t bytes) { return xsdk_gpu_alloc(bytes); }
uint32_t dev_fence(void) { return mark(); }
void dev_wait(uint32_t f) { while (!gpu_wait(f) && !__atomic_load_n(&gpu_stopping, __ATOMIC_ACQUIRE)) {} }

/* ---- what was drawn last ----
 * The GPU writes here how far it is, every few draws. When it stops for good, the log has what came after that. */
enum { TRAIL = 1024, EVERY = 8, AT_ONCE = 2, SOON = 20, LEFT_OUT = 60 }; /* the last two: seconds */
static uint32_t every = EVERY;              /* 1 once the GPU has stopped: the next time it is known where */
static uint32_t seconds(void) { return (uint32_t)(rt_time_base() / TB_HZ) + 1; }
typedef struct { GpuProgram *program; uint32_t indices, bytes, state, maps; int16_t at[8]; } Trail;
static Trail trail[TRAIL];
static uint32_t trail_at;
static void leave_trail(const GpuDraw *d)
{
    Trail *t = &trail[trail_at++ % TRAIL];
    t->program = d->program;
    t->indices = d->index_count;
    t->bytes = d->vertex_bytes;
    t->state = d->primitive | d->z_test << 2 | d->z_write << 3 | d->z_func << 4 | d->blend << 7 | d->blend_src << 8 | d->blend_dst << 11 | d->subtract << 14 |
               d->color_write << 15 | d->alpha_write << 16 | d->dst_alpha_one << 17 | d->cull << 18;
    t->maps = d->tex_mask;
    for (int i = 0; i < 4; i++) { t->at[i] = (int16_t)d->viewport[i]; t->at[4 + i] = (int16_t)d->scissor[i]; }
    if (reached && trail_at % every == 0) xsdk_gpu_write_word(xsdk_gpu_address(reached), trail_at);
    if (trail_at % EVERY) return;
    for (uint32_t waited = 0; !gpu_has_room() && !__atomic_load_n(&gpu_stopping, __ATOMIC_ACQUIRE);) {
        (void)xsdk_thread_sleep(1);
        if (++waited % 1000 == 0) is_late();
    }
}
void dev_report(void)
{
    uint32_t from = reached ? *reached : 0, n = trail_at - from, now = gpu_registers[0x1740 / 4]; /* RBBM_STATUS */
    rt_log("[gpu] status %08X; it reached draw %u of %u; %u textures wait to go; %u MB of textures\n", (unsigned)now, (unsigned)from, (unsigned)trail_at,
           (unsigned)(pending_tail - pending_head), (unsigned)(gpu_texture_pages / 256));
    if (n > TRAIL) { from = trail_at - TRAIL; n = TRAIL; }
    if (n > 2 * EVERY) n = 2 * EVERY; /* the GPU has a few at once */
    for (; n--; from++) {
        const Trail *t = &trail[from % TRAIL];
        rt_log("[gpu]   draw %u: program %08X, %u indices, %u bytes, state %05X, maps %02X, view %d %d %d %d, cut %d %d %d %d\n", (unsigned)from, (unsigned)(uintptr_t)t->program,
               (unsigned)t->indices, (unsigned)t->bytes, (unsigned)t->state, (unsigned)t->maps, t->at[0], t->at[1], t->at[2], t->at[3], t->at[4], t->at[5], t->at[6], t->at[7]);
    }
}

static uint32_t shadow[2][256][4];                         /* the constants the GPU has */
static uint8_t shadow_set[2][256];
static void recover(void)
{
    static uint32_t times;
    uint32_t before = 0, after = 0, tries = 0, from = reached ? *reached : trail_at;
    if (++times <= 20) { rt_log("[gpu] the GPU has stopped; it is started anew (%u)\n", (unsigned)times); dev_report(); }
    /* What it was at isn't drawn again now, but it will be in the next picture. If it stops there again, soon, what has
     * that program isn't drawn for a while: something that can't be seen is better than a game that stops all the time. */
    uint32_t now = seconds();
    for (uint32_t i = 0; every == 1 && i < AT_ONCE && from + i < trail_at && trail_at - from <= TRAIL; i++) {
        GpuProgram *p = trail[(from + i) % TRAIL].program;
        if (p->stopped && now - p->stopped < SOON && p->stopped != now) {
            p->left_out = now + LEFT_OUT;
            rt_log("[gpu] program %08X isn't drawn for %u seconds\n", (unsigned)(uintptr_t)p, (unsigned)LEFT_OUT);
        }
        p->stopped = now;
    }
    every = 1;
    while (!gpu_restart(&before, &after)) {
        if (tries++ < 5) rt_log("[gpu] it doesn't answer yet: %08X, then %08X\n", (unsigned)before, (unsigned)after);
        if (__atomic_load_n(&gpu_stopping, __ATOMIC_ACQUIRE)) break;
        (void)xsdk_thread_sleep(2000);
    }
    if (times <= 20) rt_log("[gpu] status %08X, then %08X; the game goes on\n", (unsigned)before, (unsigned)after);
    if (reached) *reached = trail_at;
    memset(shadow_set, 0, sizeof shadow_set);               /* it has forgotten all that it was told */
    fresh = 1;
    in_time();
}

/* ---- the GPU's own time ----
 * It writes its clock as it begins a picture and once it has drawn all of it; the CPU notes the same clock as it gives
 * the last command. An emulator's clock may stand still: then nothing is counted. */
enum { TIMED = 8, APART = 8 }; /* words */
static volatile uint32_t *clocks;
static struct { uint64_t given; uint32_t fence; int begun; } timing[TIMED];
static uint32_t timing_at;
static void time_begin(void)
{
    if (!clocks || timing[timing_at % TIMED].begun) return;
    timing[timing_at % TIMED].begun = 1;
    xsdk_gpu_write_clock(xsdk_gpu_address(clocks + 2 * APART * (timing_at % TIMED)), false);
}
static void time_end(void)
{
    if (!clocks || !timing[timing_at % TIMED].begun) return;
    xsdk_gpu_write_clock(xsdk_gpu_address(clocks + 2 * APART * (timing_at % TIMED) + APART), true);
    timing[timing_at % TIMED].given = xsdk_gpu_clock();
}
static void time_fence(uint32_t f) /* after the picture; the oldest, which is long done, is read */
{
    if (!clocks) return;
    timing[timing_at++ % TIMED].fence = f;
    uint32_t i = timing_at % TIMED;
    if (timing[i].begun && xsdk_gpu_fence_done(timing[i].fence)) {
        uint64_t from = xsdk_gpu_clock_value(clocks + 2 * APART * i), to = xsdk_gpu_clock_value(clocks + 2 * APART * i + APART), given = timing[i].given;
        if (to > from && to - from < 500000000u) {
            gpu_spent.gpu += (uint32_t)((to - from) / 499);
            gpu_spent.late += to > given ? (uint32_t)((to - given) / 499) : 0;
            gpu_spent.timed++;
        }
    }
    timing[i].begun = 0;
}

int dev_init(void)
{
    uint32_t w = 0, h = 0;
    NTSTATUS s = xsdk_gpu_open();
    if (s < 0) { rt_log("[gpu] can't open the GPU: %08X\n", (unsigned)s); return 0; }
    xsdk_gpu_set_wait_spin(200);
    s = xsdk_present_open(XSDK_DISPLAY_720P, 3, 1, &w, &h);
    if (s < 0) {
        rt_log("[gpu] can't open the display: %08X; an emulator? Pictures go through the kernel\n", (unsigned)s);
        if (!open_fronts()) { rt_log("[gpu] no memory for the pictures\n"); return 0; }
        w = GPU_WIDTH;
        h = GPU_HEIGHT;
    }
    while (!(pool = xsdk_gpu_alloc(pool_pages * 4096u)) && pool_pages > 4096) pool_pages -= 2048; /* it has to be in one piece */
    if (!pool) { rt_log("[gpu] no memory for textures\n"); return 0; }
    xsdk_gpu_set_resolve_clears(false, false);
    clocks = xsdk_gpu_alloc(2 * APART * TIMED * 4); /* not cached: a word at a time, not by memset */
    for (int i = 0; clocks && i < 2 * APART * TIMED; i++) clocks[i] = 0;
    if ((reached = xsdk_gpu_alloc(4))) *reached = 0;
    rt_log("[gpu] Xenos, %ux%u, %u MB for textures\n", (unsigned)w, (unsigned)h, (unsigned)(pool_pages / 256));
    return 1;
}

/* ---- textures ---- */
void dev_texture(GpuTexture *t, int format, uint32_t width, uint32_t height, uint32_t levels)
{
    static const uint32_t formats[] = {XSDK_FORMAT_R8G8B8A8, XSDK_FORMAT_R8, XSDK_FORMAT_DXT1};
    static const uint32_t red[4] = {XSDK_CHANNEL_RED, XSDK_CHANNEL_RED, XSDK_CHANNEL_RED, XSDK_CHANNEL_RED};
    if (xsdk_texture_init(&t->t, formats[format], width, height, levels, true) < 0) return;
    t->pages = (t->t.size_bytes + 4095) / 4096;
    release_done(0);
    for (int tries = 0; !find_pages(t->pages, &t->page); tries++) {
        if (tries == 3) { static int said; if (!said++) rt_log("[gpu] no room left for textures\n"); t->pages = 0; __atomic_fetch_add(&gpu_textures_refused, 1, __ATOMIC_ACQ_REL); return; }
        mark();
        release_done(1);
    }
    memset(taken + t->page, 1, t->pages);
    gpu_texture_pages += t->pages;
    xsdk_texture_attach(&t->t, pool + t->page * 1024);
    t->serial = ++serials;
    if (format == GPU_R8) xsdk_texture_swizzle(&t->t, red);
}
void dev_texture_level(GpuTexture *t, uint32_t level, const void *data, uint32_t row_bytes)
{
    if (!t->serial) return;
    xsdk_texture_upload(&t->t, level, data, row_bytes);
    if (level + 1 == t->t.levels) xsdk_gpu_invalidate(t->t.address, t->t.size_bytes);
}
static GpuTexture *blank(void) /* white, from the first draws on: there is room for it then */
{
    static GpuTexture white;
    static int made;
    if (!made) {
        static uint32_t texels[4 * 4];
        for (int i = 0; i < 16; i++) texels[i] = 0xFFFFFFFFu;
        made = 1;
        dev_texture(&white, GPU_RGBA8, 4, 4, 1);
        dev_texture_level(&white, 0, texels, 16);
    }
    return &white;
}
void dev_texture_free(GpuTexture *t)
{
    if (!t->serial) return;
    if (!t->pages) { mark(); dev_wait(xsdk_gpu_fence()); xsdk_texture_free(&t->t); return; }
    if (pending_tail - pending_head == PENDING) { mark(); release_done(1); }
    if (pending_tail - pending_head < PENDING) {
        pending[pending_tail % PENDING].page = t->page;
        pending[pending_tail++ % PENDING].pages = t->pages;
    }
}
void dev_copy_texture(GpuTexture *t, uint32_t rows)
{
    if (xsdk_texture_create(&t->t, XSDK_FORMAT_A8R8G8B8, GPU_WIDTH, rows, 1, true) < 0) { rt_log("[gpu] no memory for a copy\n"); return; }
    t->serial = ++serials;
    xsdk_texture_base_at_corner(&t->t);
}

/* ---- shaders ---- */
void gpu_cache_thread(void)
{
    (void)xsdk_thread_move(1);               /* nobody else's; behind others it would keep locks that they need */
}
/* A shader as the file keeps it: this, its literals, and then its container */
typedef struct { uint32_t literals, container_bytes; int8_t slot[8]; } Kept;
typedef struct Literal { uint32_t reg; float value[4]; } Literal;

static Kept *make(const uint32_t *words, uint32_t count, int pixel, uint32_t *bytes)
{
    XsdkXscOptions o;
    XsdkXscShader x;
    xsdk_xsc_default_options(&o);
    o.optimize = true;
    XsdkXscStatus s = xsdk_xsc_compile(words, count, &o, &x);
    if (s != XSDK_XSC_OK) { rt_log("[gpu] a %s shader wasn't compiled (%d): %s\n", pixel ? "pixel" : "vertex", (int)s, x.message); return NULL; }
    *bytes = (uint32_t)(sizeof(Kept) + x.need_count * sizeof(Literal) + ((x.container_bytes + 3) & ~(size_t)3));
    Kept *k = calloc(1, *bytes);
    int ok = k != NULL;
    if (ok) {
        Literal *l = (Literal *)(k + 1);
        k->literals = (uint32_t)x.need_count;
        k->container_bytes = (uint32_t)x.container_bytes;
        memset(k->slot, -1, sizeof k->slot);
        for (size_t i = 0; i < x.need_count; i++, l++) {
            if (x.needs[i].kind != XSDK_XSC_LITERAL) { rt_log("[gpu] a shader needs a loop or an array\n"); ok = 0; break; }
            l->reg = x.needs[i].reg;
            for (int j = 0; j < 4; j++) l->value[j] = (float)x.needs[i].value[j];
        }
        if (ok) memcpy(l, x.container, x.container_bytes);
    }
    for (size_t i = 0; ok && i < x.resource_count; i++) {
        const XsdkXscResource *r = &x.resources[i];
        if (r->kind == XSDK_XSC_SAMPLER && r->binding >= 2 && r->binding < 10) k->slot[r->binding - 2] = (int8_t)r->reg;
        else if (r->kind == XSDK_XSC_UNIFORM_BUFFER && r->reg) { rt_log("[gpu] a shader's constants start at %u\n", (unsigned)r->reg); ok = 0; }
    }
    xsdk_xsc_free(&x);
    if (!ok) { free(k); return NULL; }
    return k;
}
static int compile(const uint32_t *words, uint32_t count, XsdkShader *shader, GpuProgram *p, int pixel)
{
    static int open;
    if (!open++) {
        char path[400];
        if (rt_kept_file("shaders.bin", path, sizeof path)) rt_log("[gpu] %u shaders from earlier runs\n", (unsigned)gpu_cache_open(path, xsdk_xsc_version()));
    }
    uint32_t bytes = 0;
    const Kept *k = gpu_cache_find(words, count, &bytes);
    if (!k) {                                /* what it is made of outlives the shader, here and there */
        if (!(k = make(words, count, pixel, &bytes))) return 0;
        gpu_cache_add(words, count, k, bytes, 1);
    }
    const Literal *l = (const Literal *)(k + 1);
    p->literal_count[pixel] = k->literals;
    p->literals[pixel] = l;
    if (pixel) memcpy(p->slot, k->slot, sizeof p->slot);
    return xsdk_shader_load(shader, (const uint32_t *)(const void *)(l + k->literals), k->container_bytes) >= 0;
}

int dev_program(GpuProgram *p, const uint32_t *vs, uint32_t vs_words, const uint32_t *ps, uint32_t ps_words, const GpuAttr *attrs, uint32_t count, uint32_t stride_words)
{
    static const uint32_t formats[] = {XSDK_VERTEX_FLOAT2, XSDK_VERTEX_FLOAT3, XSDK_VERTEX_UBYTE4N, XSDK_VERTEX_UBYTE4};
    XsdkVertexElement e[15] = {0};
    uint32_t stride = stride_words * 4;
    if (!compile(vs, vs_words, &p->vs, p, 0) || !compile(ps, ps_words, &p->ps, p, 1)) return 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t l = attrs[i].location;
        e[i].usage = l == 0 ? XSDK_USAGE_POSITION : l == 1 ? XSDK_USAGE_COLOR : XSDK_USAGE_TEXCOORD;
        e[i].usage_index = l < 2 ? 0 : l - 2;
        e[i].format = formats[attrs[i].format];
        e[i].offset_bytes = attrs[i].offset_words * 4u;
    }
    NTSTATUS s = xsdk_shader_set_vertex_layout(&p->vs, e, count, &stride);
    if (s < 0) { rt_log("[gpu] a vertex layout was refused: %08X\n", (unsigned)s); return 0; }
    p->stride = stride;                      /* it is whole */
    return 1;
}

/* ---- draws ---- */
static inline __attribute__((optimize("no-strict-aliasing"))) int same(const uint32_t *a, const float *f)
{
    const uint32_t *b = (const uint32_t *)(const void *)f; /* as they are: whole registers, without a call for each */
    return !((a[0] ^ b[0]) | (a[1] ^ b[1]) | (a[2] ^ b[2]) | (a[3] ^ b[3]));
}
static __attribute__((optimize("no-strict-aliasing"))) void constants(int pixel, uint32_t first, const float (*v)[4], uint32_t count)
{
    for (uint32_t i = 0; i < count;) { /* the runs that changed */
        while (i < count && shadow_set[pixel][first + i] && same(shadow[pixel][first + i], v[i])) i++;
        uint32_t from = i;
        while (i < count && !(shadow_set[pixel][first + i] && same(shadow[pixel][first + i], v[i]))) {
            memcpy(shadow[pixel][first + i], v[i], 16);
            shadow_set[pixel][first + i++] = 1;
        }
        if (i == from) break;
        if (pixel) xsdk_gpu_set_pixel_constants(first + from, v[from], i - from);
        else xsdk_gpu_set_vertex_constants(first + from, v[from], i - from);
    }
}

static uint32_t factor(uint32_t f, int source, int alpha, int opaque)
{
    switch (f) {
    case 0: return XSDK_BLEND_ZERO;
    case 1: return XSDK_BLEND_ONE;
    case 2: return source ? (alpha ? opaque ? XSDK_BLEND_ONE : XSDK_BLEND_DST_ALPHA : XSDK_BLEND_DST_COLOR) : alpha ? XSDK_BLEND_SRC_ALPHA : XSDK_BLEND_SRC_COLOR;
    case 3: return source ? (alpha ? opaque ? XSDK_BLEND_ZERO : XSDK_BLEND_ONE_MINUS_DST_ALPHA : XSDK_BLEND_ONE_MINUS_DST_COLOR)
                          : alpha ? XSDK_BLEND_ONE_MINUS_SRC_ALPHA : XSDK_BLEND_ONE_MINUS_SRC_COLOR;
    case 4: return XSDK_BLEND_SRC_ALPHA;
    case 5: return XSDK_BLEND_ONE_MINUS_SRC_ALPHA;
    case 6: return opaque ? XSDK_BLEND_ONE : XSDK_BLEND_DST_ALPHA;
    default: return opaque ? XSDK_BLEND_ZERO : XSDK_BLEND_ONE_MINUS_DST_ALPHA;
    }
}

static void draw(const GpuDraw *d, int aside)           /* aside: where no picture is */
{
    static GpuDraw old;                                 /* what the GPU was last told */
    static struct { uint32_t serial, key; } slots[8];
    static const uint32_t primitives[] = {XSDK_PRIMITIVE_TRIANGLE_LIST, XSDK_PRIMITIVE_LINE_LIST, XSDK_PRIMITIVE_POINT_LIST};
    int all = fresh;
    if (all) {
        uint32_t tiles = xsdk_gpu_target_tiles(GPU_WIDTH, GPU_ROWS);
        if (aside) xsdk_gpu_set_target_at(ASIDE_WIDTH, ASIDE_ROWS, 2 * tiles, 2 * tiles + xsdk_gpu_target_tiles(ASIDE_WIDTH, ASIDE_ROWS));
        else xsdk_gpu_set_target_at(GPU_WIDTH, GPU_ROWS, 0, tiles);
        memset(slots, 0, sizeof slots);
        fresh = 0;
    }
    if (all || d->program != old.program) {
        xsdk_gpu_set_shaders(&d->program->vs, &d->program->ps);
        for (int k = 0; k < 2; k++)
            for (uint32_t i = 0; i < d->program->literal_count[k]; i++) constants(k, d->program->literals[k][i].reg, (const float (*)[4])&d->program->literals[k][i].value, 1);
    }
    const float (*v)[4] = (const float (*)[4])d->vs_const;
    for (uint32_t i = 0; i < d->run_count; v += d->runs[i++].n) constants(0, d->runs[i].at, v, d->runs[i].n);
    constants(1, 0, (const float (*)[4])d->ps_const, d->ps_count);
    if (all || d->z_test != old.z_test || d->z_write != old.z_write || d->z_func != old.z_func) {
        XsdkDepthStencilState s;
        const XsdkDepthStencil v = {.depth_test = d->z_test, .depth_write = d->z_write, .depth_compare = d->z_func};
        xsdk_gpu_depth_stencil_state(&s, &v);
        xsdk_gpu_set_depth_stencil(&s);
    }
    if (all || d->blend != old.blend || d->blend_src != old.blend_src || d->blend_dst != old.blend_dst || d->subtract != old.subtract ||
        d->color_write != old.color_write || d->alpha_write != old.alpha_write || d->dst_alpha_one != old.dst_alpha_one) {
        XsdkBlendState s;
        XsdkBlend v = {.color_source = XSDK_BLEND_ONE, .color_dest = XSDK_BLEND_ZERO, .color_op = XSDK_BLEND_OP_ADD, .alpha_source = XSDK_BLEND_ONE,
                       .alpha_dest = XSDK_BLEND_ZERO, .alpha_op = XSDK_BLEND_OP_ADD, .write_mask = (d->color_write ? 7u : 0u) | (d->alpha_write ? 8u : 0u)};
        if (d->subtract) { v.color_dest = v.alpha_dest = XSDK_BLEND_ONE; v.color_op = v.alpha_op = XSDK_BLEND_OP_REVERSE_SUBTRACT; }
        else if (d->blend) {
            v.color_source = factor(d->blend_src, 1, 0, d->dst_alpha_one);
            v.color_dest = factor(d->blend_dst, 0, 0, d->dst_alpha_one);
            v.alpha_source = factor(d->blend_src, 1, 1, d->dst_alpha_one);
            v.alpha_dest = factor(d->blend_dst, 0, 1, d->dst_alpha_one);
        }
        xsdk_gpu_blend_state(&s, &v);
        xsdk_gpu_set_blend(&s);
    }
    if (all || d->cull != old.cull) {
        static const uint32_t culls[] = {XSDK_CULL_NONE, XSDK_CULL_BACK, XSDK_CULL_FRONT, XSDK_CULL_NONE};
        XsdkRasterState s;
        const XsdkRaster v = {.cull = culls[d->cull], .front_clockwise = true, .fill = XSDK_FILL_SOLID};
        xsdk_gpu_raster_state(&s, &v);
        xsdk_gpu_set_raster(&s);
    }
    if (all || memcmp(d->viewport, old.viewport, sizeof d->viewport))
        xsdk_gpu_set_viewport(d->viewport[0], d->viewport[1], d->viewport[2], d->viewport[3], d->viewport[4], d->viewport[5]);
    if (all || memcmp(d->scissor, old.scissor, sizeof d->scissor))
        xsdk_gpu_set_scissor((uint32_t)d->scissor[0], (uint32_t)d->scissor[1], (uint32_t)d->scissor[2], (uint32_t)d->scissor[3]);
    (void)blank();
    for (int i = 0; i < 8; i++) {
        int slot = d->program->slot[i];
        if (slot < 0 || slot >= 8) continue;
        int there = d->tex_mask >> i & 1;    /* else white too: a program is never to read a slot that nobody set */
        uint32_t key = 1u | d->tex[i].wrap_s << 1 | d->tex[i].wrap_t << 3 | d->tex[i].linear << 5 | d->tex[i].mip << 6;
        GpuTexture *t = there ? d->tex[i].texture : NULL;
        if (!t || !t->serial) t = blank(); /* there was no room for it: not what the slot had, which is another's */
        if (!t->serial) continue;
        if (slots[slot].serial == t->serial && slots[slot].key == key) continue;
        static XsdkSamplerState samplers[256];
        static uint8_t made[256];
        if (!made[key]) {
            static const uint32_t wraps[] = {XSDK_ADDRESS_CLAMP, XSDK_ADDRESS_WRAP, XSDK_ADDRESS_MIRROR, XSDK_ADDRESS_CLAMP};
            XsdkSampler s = {.mag_filter = d->tex[i].linear, .min_filter = d->tex[i].linear, .mip_filter = d->tex[i].mip == 2,
                             .address_u = wraps[d->tex[i].wrap_s], .address_v = wraps[d->tex[i].wrap_t], .level_count = d->tex[i].mip ? 0 : 1,
                             .max_anisotropy = d->tex[i].mip && d->tex[i].linear ? 8 : 0}; /* the ground, sharp as it goes away */
            xsdk_texture_sampler_state(&samplers[key], &s);
            made[key] = 1;
        }
        xsdk_gpu_set_texture((uint32_t)slot, &t->t, &samplers[key]);
        slots[slot].serial = t->serial;
        slots[slot].key = key;
    }
    uint32_t at = xsdk_gpu_address(d->vertices), i = xsdk_gpu_address(d->indices);
    xsdk_gpu_invalidate(at, i + ((d->index_count * 2 + 3) & ~3u) - at);
    xsdk_gpu_set_vertices(0, at, d->vertex_bytes);
    xsdk_gpu_draw_indexed(primitives[d->primitive], i, d->index_count, false);
    leave_trail(d);
    old = *d;
}

/* Xenia makes a pipeline of its own for each pair of shaders and state, on other threads, and until it is there it leaves
 * out what is drawn with it, or gives it a depth and no colour: hair and clothes that can be seen through. It only waits
 * for a target of up to 160 pixels across, whose drawing may never be done again (draw_util.h,
 * IsAsyncPipelineWaitNeededForDraw). So there, and not on a console, the first triangle of what is new is drawn in such
 * a one before the picture, one at a time: two threads at the same shaders can also spoil a pipeline for good. A Xenia
 * from before that wait, November 2026, gets some time instead. */
static int is_new(const GpuDraw *d)
{
    enum { ROOM = 4096 };
    static uint64_t known[ROOM];
    static uint32_t count;
    uint32_t state = 1u | d->primitive << 1 | d->z_test << 3 | d->z_write << 4 | d->z_func << 5 | d->blend << 8 | d->blend_src << 9 |
                     d->blend_dst << 12 | d->subtract << 15 | d->color_write << 16 | d->alpha_write << 17 | d->dst_alpha_one << 18 | d->cull << 19;
    uint64_t key = (uint64_t)(uintptr_t)d->program << 32 | state;
    uint32_t i = (uint32_t)((key ^ key >> 29) * 0x9E3779B97F4A7C15u >> 52);
    for (; known[i]; i = (i + 1) % ROOM) if (known[i] == key) return 0;
    if (count == ROOM - 1) return 0;
    known[i] = key;
    count++;
    return 1;
}
static void make_pipeline(const GpuDraw *d)
{
    static const uint8_t corners[] = {3, 2, 1};
    GpuDraw first = *d;
    uint64_t from = rt_time_base();
    if (first.index_count > corners[d->primitive]) first.index_count = corners[d->primitive];
    first.scissor[0] = first.scissor[1] = 0;
    first.scissor[2] = first.scissor[3] = 1;
    fresh = 1;
    draw(&first, 1);
    fresh = 1;                                          /* back to the picture, with every state set again */
    dev_wait(mark());
    while (rt_time_base() - from < TB_HZ / 50) (void)xsdk_thread_sleep(1);
}

/* What the GPU isn't to be given: it may stop at what no game would draw */
static int fit(const GpuDraw *d)
{
    static const uint8_t corners[] = {3, 2, 1};
    if (!d->program->stride) return 0;
    if (d->primitive > 2 || !d->index_count || d->index_count > 65535 || d->index_count % corners[d->primitive] || d->vertex_bytes < d->program->stride) return 0;
    if (d->scissor[0] < 0 || d->scissor[1] < 0 || d->scissor[2] <= 0 || d->scissor[3] <= 0 || d->scissor[0] + d->scissor[2] > GPU_WIDTH ||
        d->scissor[1] + d->scissor[3] > GPU_ROWS) return 0;
    for (int i = 0; i < 6; i++) if (!(fabsf(d->viewport[i]) < 32768)) return 0; /* nor what isn't a number */
    return d->viewport[2] > 0 && d->viewport[3] > 0;
}

void dev_draw(const GpuDraw *d)
{
    if (d->program->left_out) {
        if (seconds() < d->program->left_out) return;
        d->program->left_out = 0;
    }
    if (!fit(d)) {
        static uint32_t times;
        if (d->program->stride && times++ < 10)
            rt_log("[gpu] a draw was left out: %u, %u indices, %u bytes, view %g %g %g %g, cut %d %d %d %d\n", (unsigned)d->primitive, (unsigned)d->index_count,
                   (unsigned)d->vertex_bytes, (double)d->viewport[0], (double)d->viewport[1], (double)d->viewport[2], (double)d->viewport[3], d->scissor[0], d->scissor[1], d->scissor[2], d->scissor[3]);
        return;
    }
    time_begin();
    if (fronts[0] && is_new(d)) make_pipeline(d);
    draw(d, 0);
}

void dev_copy(GpuTexture *to, int x, int y, int width, int height)
{
    if (!to->serial) return;
    if (fresh) xsdk_gpu_set_target_at(GPU_WIDTH, GPU_ROWS, 0, xsdk_gpu_target_tiles(GPU_WIDTH, GPU_ROWS));
    xsdk_gpu_set_resolve_clears(false, false);
    xsdk_gpu_resolve_texture_rect(&to->t, (uint32_t)x, (uint32_t)y, (uint32_t)width, (uint32_t)height, 0);
    fresh = 1;
}

void dev_present(uint32_t clear_argb, float clear_depth, int clear_color, int clear_z)
{
    uint32_t address, n = front_at % FRONTS;
    if (fresh) xsdk_gpu_set_target_at(GPU_WIDTH, GPU_ROWS, 0, xsdk_gpu_target_tiles(GPU_WIDTH, GPU_ROWS));
    if (fronts[0]) {
        (void)gpu_wait(front_fence[n]);
        address = xsdk_gpu_address(fronts[n]);
    } else if (xsdk_present_begin(&address, 1000) < 0) {
        is_late();                                      /* this one is left out */
        fresh = 1;
        return;
    } else in_time();
    xsdk_gpu_set_depth_clear(clear_depth, 0);
    xsdk_gpu_set_resolve_clears(clear_color, clear_z);
    xsdk_gpu_resolve(address, GPU_WIDTH, GPU_HEIGHT, clear_argb);
    time_end();
    if (fronts[0]) {
        GpuSurface shown;
        (void)xsdk_gpu_swap(fronts[n], GPU_WIDTH, GPU_HEIGHT, &shown);
        front_fence[n] = xsdk_gpu_fence();
        front_at++;
    } else xsdk_present_end();
    /* Over the Guide, a notice or a capture the console draws the picture by itself, between two of ours, and leaves the
     * GPU with constants of its own: all are to be sent again. */
    static uint32_t drawn;
    XsdkGpuStats stats;
    xsdk_gpu_stats(&stats);
    gpu_spent.words = (uint32_t)stats.dwords;
    if (stats.system_draws != drawn) {
        if (!drawn) rt_log("[gpu] the console draws over the picture\n");
        drawn = stats.system_draws;
        memset(shadow_set, 0, sizeof shadow_set);
    }
    time_fence(mark());
    release_done(0);
    fresh = 1;
}
