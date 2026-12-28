/* The GPU's own thread. The renderer reads the game's memory and works out each draw; giving them to the GPU is as much
 * work again, and none of it needs that memory. So what the renderer asks for goes through a ring to a thread that
 * does it (gpu_xenos.c, gpu_gl.c), and the game, which waits at the end of a picture until its memory was read, waits
 * for the first half only. */
#include "gx.h"
#include <pthread.h>
#include <stdlib.h>
#include <time.h>
#ifdef MHTRI360_XENON
#include <xsdk/thread.h>
#endif

#define LOAD(v) __atomic_load_n(&(v), __ATOMIC_ACQUIRE)
#define STORE(v, x) __atomic_store_n(&(v), (x), __ATOMIC_RELEASE)
enum { RING = 4 << 20, BLOCKS = 6, BLOCK_BYTES = 4 << 20, HELD = 24 << 20, PICTURES = 1 };
enum { SKIP, TEXTURE, LEVEL, FREE, PROGRAM, COPY_TEXTURE, DRAW, COPY, PRESENT, BLOCK_END, BLOCK_NEEDED };

typedef struct {
    uint32_t op, bytes;                      /* of the whole command, a multiple of 16 */
    void *what, *data;
    uint32_t n[8];
    float f;
} Command;

volatile uint32_t gpu_textures_refused, gpu_texture_pages;
int gpu_direct;                              /* tests: without a thread */
static uint8_t *ring;
static uint32_t wr, held;                    /* the renderer's: written, and the bytes of textures sent */
static volatile uint32_t shown, done, held_done, pictures;
static uint32_t pictures_sent;
static volatile int state;                   /* 1 once the GPU is there, -1 without one */
static volatile uint32_t *memory;
static uint32_t block, block_at, fence[BLOCKS];
static volatile int ready[BLOCKS];
static volatile uint32_t busy_us, showing_us, failures;

static uint32_t now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint32_t)((uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000); }

static void execute(const Command *c)
{
    const uint8_t *more = (const uint8_t *)c + ((sizeof *c + 15) & ~15u);
    switch (c->op) {
    case TEXTURE: dev_texture(c->what, (int)c->n[0], c->n[1], c->n[2], c->n[3]); break;
    case LEVEL:
        dev_texture_level(c->what, c->n[0], c->data, c->n[1]);
        free(c->data);
        STORE(held_done, held_done + c->n[2]);
        break;
    case FREE: dev_texture_free(c->what); free(c->what); break;
    case PROGRAM: {
        const uint32_t *words = c->data;
        if (!dev_program(c->what, words, c->n[0], words + c->n[0], c->n[1], (const GpuAttr *)more, c->n[2], c->n[3])) STORE(failures, failures + 1);
        free(c->data);
        break;
    }
    case COPY_TEXTURE: dev_copy_texture(c->what, c->n[0]); break;
    case DRAW: {
        const GpuDraw *d = (const GpuDraw *)more;
        uint32_t since = 0;
        while (d->wait && (int32_t)(LOAD(*d->wait) - d->wait_for) < 0) rt_rest(&since);
        dev_draw(d);
        break;
    }
    case COPY: dev_copy(c->what, (int)c->n[0], (int)c->n[1], (int)c->n[2], (int)c->n[3]); break;
    case PRESENT: {
        uint32_t from = now_us();
        dev_present(c->n[0], c->f, (int)c->n[1], (int)c->n[2]);
        STORE(showing_us, showing_us + now_us() - from);
        STORE(pictures, pictures + 1);
        break;
    }
    case BLOCK_END: fence[c->n[0]] = dev_fence(); break;
    case BLOCK_NEEDED:
        if (fence[c->n[0]]) {
            uint32_t from = now_us();
            dev_wait(fence[c->n[0]]);
            STORE(showing_us, showing_us + now_us() - from);
        }
        STORE(ready[c->n[0]], 1);
        break;
    }
}

static void *thread(void *arg)
{
    uint32_t rd = 0, from;
    (void)arg;
#ifdef MHTRI360_XENON
    (void)xsdk_thread_move(4);               /* it has little to do, and before others: the GPU is not to wait */
    (void)xsdk_thread_set_priority(XSDK_CURRENT_THREAD, 1, NULL);
#endif
    STORE(state, dev_init() && (memory = dev_memory(BLOCKS * (uint32_t)BLOCK_BYTES)) ? 1 : -1);
    if (state < 0) return NULL;
    from = now_us();
    for (;;) {
        uint32_t to = LOAD(shown);
        if (to == rd) {
            for (uint32_t since = 0; LOAD(shown) == rd;) rt_rest(&since);
            from = now_us();
            continue;
        }
        while (rd != to) {
            const Command *c = (const Command *)(const void *)(ring + (rd & (RING - 1)));
            execute(c);
            rd += c->bytes;
            STORE(done, rd);
        }
        to = now_us();
        STORE(busy_us, busy_us + to - from);
        from = to;
    }
    return NULL;
}

static Command *command(uint32_t op, uint32_t more, uint8_t **to) /* with room for more bytes after it, at *to */
{
    uint32_t head = (sizeof(Command) + 15) & ~15u, bytes = head + ((more + 15) & ~15u), left = RING - (wr & (RING - 1));
    if (left < bytes) { /* commands are in one piece */
        for (uint32_t since = 0; wr + left - LOAD(done) > RING;) rt_rest(&since);
        Command *skip = (Command *)(void *)(ring + (wr & (RING - 1)));
        skip->op = SKIP;
        skip->bytes = left;
        wr += left;
        if (gpu_direct) done = wr; else STORE(shown, wr);
    }
    for (uint32_t since = 0; wr + bytes - LOAD(done) > RING;) rt_rest(&since);
    Command *c = (Command *)(void *)(ring + (wr & (RING - 1)));
    c->op = op;
    c->bytes = bytes;
    if (to) *to = (uint8_t *)c + head;
    return c;
}
static void send(const Command *c)
{
    wr += c->bytes;
    if (gpu_direct) { execute(c); done = wr; return; }
    __sync_synchronize();                    /* vertices too: their memory isn't cached, and a lighter barrier passes it by */
    STORE(shown, wr);
}

int gpu_init(void)
{
    pthread_attr_t a;
    pthread_t id;
    if (!(ring = aligned_alloc(128, RING))) return 0;
    for (int i = 0; i < BLOCKS; i++) ready[i] = 1;
    ready[0] = 0;
    if (gpu_direct) return dev_init() && (memory = dev_memory(BLOCKS * (uint32_t)BLOCK_BYTES)) != NULL;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 1 << 20);
    if (pthread_create(&id, &a, thread, NULL)) return 0;
    pthread_detach(id);
    for (uint32_t since = 0; !LOAD(state);) rt_rest(&since);
    return state > 0;
}

GpuTexture *gpu_texture(int format, uint32_t width, uint32_t height, uint32_t levels)
{
    GpuTexture *t = calloc(1, dev_texture_bytes);
    if (!t) return NULL;
    Command *c = command(TEXTURE, 0, NULL);
    c->what = t;
    c->n[0] = (uint32_t)format; c->n[1] = width; c->n[2] = height; c->n[3] = levels;
    send(c);
    return t;
}
void gpu_texture_level(GpuTexture *t, uint32_t level, const void *data, uint32_t row_bytes, uint32_t bytes)
{
    for (uint32_t since = 0; held + bytes - LOAD(held_done) > HELD && held != LOAD(held_done);) rt_rest(&since);
    void *copy = malloc(bytes);
    for (uint32_t since = 0; !copy && held != LOAD(held_done); copy = malloc(bytes)) rt_rest(&since); /* those sent before leave room */
    if (!copy) { __atomic_fetch_add(&gpu_textures_refused, 1, __ATOMIC_ACQ_REL); return; }
    memcpy(copy, data, bytes);
    held += bytes;
    Command *c = command(LEVEL, 0, NULL);
    c->what = t;
    c->data = copy;
    c->n[0] = level; c->n[1] = row_bytes; c->n[2] = bytes;
    send(c);
}
void gpu_texture_free(GpuTexture *t)
{
    Command *c = command(FREE, 0, NULL);
    c->what = t;
    send(c);
}
GpuTexture *gpu_copy_texture(uint32_t rows)
{
    GpuTexture *t = calloc(1, dev_texture_bytes);
    if (!t) return NULL;
    Command *c = command(COPY_TEXTURE, 0, NULL);
    c->what = t;
    c->n[0] = rows;
    send(c);
    return t;
}

GpuProgram *gpu_program(const uint32_t *vs, uint32_t vs_words, const uint32_t *ps, uint32_t ps_words, const GpuAttr *attrs, uint32_t count, uint32_t stride_words)
{
    GpuProgram *p = calloc(1, dev_program_bytes);
    uint32_t *words = malloc((vs_words + ps_words) * 4);
    uint8_t *to;
    if (!p || !words) { free(p); free(words); return NULL; }
    memcpy(words, vs, vs_words * 4);
    memcpy(words + vs_words, ps, ps_words * 4);
    Command *c = command(PROGRAM, count * sizeof *attrs, &to);
    c->what = p;
    c->data = words;
    c->n[0] = vs_words; c->n[1] = ps_words; c->n[2] = count; c->n[3] = stride_words;
    memcpy(to, attrs, count * sizeof *attrs);
    send(c);
    return p;
}

volatile uint32_t *gpu_room(uint32_t words)
{
    uint32_t bytes = (words * 4 + 255) & ~255u;  /* no two draws share a cache line */
    if (block_at + bytes > BLOCK_BYTES) {
        Command *c = command(BLOCK_END, 0, NULL);
        c->n[0] = block;
        send(c);
        block = (block + 1) % BLOCKS;
        block_at = 0;
        for (uint32_t since = 0; !LOAD(ready[block]);) rt_rest(&since);
        ready[block] = 0;
        c = command(BLOCK_NEEDED, 0, NULL);  /* the one after this, for when this is full */
        c->n[0] = (block + 1) % BLOCKS;
        send(c);
    }
    volatile uint32_t *p = memory + (block * (uint32_t)BLOCK_BYTES + block_at) / 4;
    block_at += bytes;
    return p;
}

void gpu_draw(const GpuDraw *d)
{
    uint32_t head = (sizeof *d + 15) & ~15u, vs = d->vs_count * 16, ps = d->ps_count * 16;
    uint8_t *to;
    Command *c = command(DRAW, head + vs + ps, &to);
    GpuDraw *q = (GpuDraw *)(void *)to;
    *q = *d;
    q->vs_const = (const float *)(const void *)(to + head);
    q->ps_const = (const float *)(const void *)(to + head + vs);
    memcpy(to + head, d->vs_const, vs);
    memcpy(to + head + vs, d->ps_const, ps);
    send(c);
}

void gpu_copy(GpuTexture *t, int x, int y, int width, int height)
{
    Command *c = command(COPY, 0, NULL);
    c->what = t;
    c->n[0] = (uint32_t)x; c->n[1] = (uint32_t)y; c->n[2] = (uint32_t)width; c->n[3] = (uint32_t)height;
    send(c);
}

void gpu_present(uint32_t clear_argb, float clear_depth, int clear_color, int clear_z)
{
    Command *c = command(PRESENT, 0, NULL);
    c->f = clear_depth;
    c->n[0] = clear_argb; c->n[1] = (uint32_t)clear_color; c->n[2] = (uint32_t)clear_z;
    send(c);
    pictures_sent++;
    for (uint32_t since = 0; pictures_sent - LOAD(pictures) > PICTURES;) rt_rest(&since); /* no further behind than this */
}

/* us of this thread but for its rests, and those of them that it waited for the GPU or showed a picture */
void gpu_times(uint32_t *busy, uint32_t *showing) { *busy = LOAD(busy_us); *showing = LOAD(showing_us); }
uint32_t gpu_failures(void) { return LOAD(failures); }
