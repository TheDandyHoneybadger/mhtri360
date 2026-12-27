/* The Wii's textures for the GPU: decoded once, kept until the game's bytes change, and those that the game copied
 * from its frame buffer, which stay on the GPU. */
#include "gx.h"
#include <stdlib.h>

static const struct { uint8_t bits, w, h; } formats[16] = { /* bits a texel, and a tile's size */
    {4, 8, 8}, {8, 8, 4}, {8, 8, 4}, {16, 4, 4}, {16, 4, 4}, {16, 4, 4}, {32, 4, 4}, {0, 0, 0},
    {4, 8, 8}, {8, 8, 4}, {16, 4, 4}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {4, 8, 8}, {0, 0, 0}};

uint32_t gx_texture_bytes(uint32_t f, uint32_t w, uint32_t h)
{
    if (f > 15 || !formats[f].bits) return 0;
    uint32_t tw = formats[f].w, th = formats[f].h;
    return (w + tw - 1) / tw * ((h + th - 1) / th) * (tw * th * formats[f].bits / 8);
}

static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static void put(uint8_t *o, uint32_t r, uint32_t g, uint32_t bl, uint32_t a) { o[0] = (uint8_t)r; o[1] = (uint8_t)g; o[2] = (uint8_t)bl; o[3] = (uint8_t)a; }
static uint32_t up5(uint32_t v) { v &= 31; return v << 3 | v >> 2; }
static uint32_t up6(uint32_t v) { v &= 63; return v << 2 | v >> 4; }
static void texel16(uint8_t *o, uint32_t v, uint32_t kind) /* 0 IA8, 1 RGB565, 2 RGB5A3, as palettes number them */
{
    if (kind == 0) put(o, v & 255, v & 255, v & 255, v >> 8);
    else if (kind == 1) put(o, up5(v >> 11), up6(v >> 5), up5(v), 255);
    else if (v & 0x8000) put(o, up5(v >> 10), up5(v >> 5), up5(v), 255);
    else {
        uint32_t a = v >> 12 & 7;
        put(o, (v >> 8 & 15) * 17, (v >> 4 & 15) * 17, (v & 15) * 17, a << 5 | a << 2 | a >> 1);
    }
}

int gx_texture_decode(uint32_t f, uint32_t w, uint32_t h, const uint8_t *from, const uint8_t *palette, uint32_t pf, uint8_t *to)
{
    uint32_t tw = formats[f].w, th = formats[f].h, tile = tw * th * formats[f].bits / 8;
    if (f == 14) { /* CMPR: 8x8 tiles of four DXT1 blocks, big-endian, the leftmost texel in the top bits */
        uint32_t across = (w + 3) / 4, down = (h + 3) / 4;
        for (uint32_t y = 0; y < (down + 1) / 2; y++)
            for (uint32_t x = 0; x < (across + 1) / 2; x++)
                for (uint32_t s = 0; s < 4; s++, from += 8) {
                    uint32_t bx = 2 * x + (s & 1), by = 2 * y + (s >> 1);
                    if (bx >= across || by >= down) continue;
                    uint8_t *o = to + (by * across + bx) * 8;
                    /* 16-bit words in the host's order, as a .dds file's read on a little-endian machine */
                    uint16_t word[4] = {(uint16_t)be16(from), (uint16_t)be16(from + 2), 0, 0};
                    uint8_t r[4];
                    for (int i = 0; i < 4; i++) {
                        uint8_t v = from[4 + i];
                        r[i] = (uint8_t)(v << 6 | (v & 0x0C) << 2 | (v >> 2 & 0x0C) | v >> 6);
                    }
                    word[2] = (uint16_t)(r[0] | r[1] << 8);
                    word[3] = (uint16_t)(r[2] | r[3] << 8);
                    memcpy(o, word, 8);
                }
        return GPU_DXT1;
    }
    int one = f <= 1;
    for (uint32_t ty = 0; ty < h; ty += th)
        for (uint32_t tx = 0; tx < w; tx += tw, from += tile)
            for (uint32_t y = 0; y < th && ty + y < h; y++) {
                uint8_t *o = to + ((ty + y) * w + tx) * (one ? 1 : 4);
                uint32_t n = w - tx < tw ? w - tx : tw;
                const uint8_t *p = from + y * tw * (f == 6 ? 16 : formats[f].bits) / 8;
                for (uint32_t x = 0; x < n; x++, o += one ? 1 : 4)
                    switch (f) {
                    case 0: *o = (uint8_t)((x & 1 ? p[x / 2] & 15 : p[x / 2] >> 4) * 17); break;
                    case 1: *o = p[x]; break;
                    case 2: put(o, (p[x] & 15) * 17u, (p[x] & 15) * 17u, (p[x] & 15) * 17u, (p[x] >> 4) * 17u); break;
                    case 3: case 4: case 5: texel16(o, be16(p + 2 * x), f - 3); break;
                    case 6: put(o, p[2 * x + 1], p[32 + 2 * x], p[33 + 2 * x], p[2 * x]); break; /* half a tile AR, half GB */
                    case 8: texel16(o, be16(palette + 2 * (x & 1 ? p[x / 2] & 15 : p[x / 2] >> 4)), pf); break;
                    case 9: texel16(o, be16(palette + 2 * p[x]), pf); break;
                    case 10: texel16(o, be16(palette + 2 * (be16(p + 2 * x) & 0x3FFF)), pf); break;
                    }
            }
    return one ? GPU_R8 : GPU_RGBA8;
}

/* ---- the cache ---- */
enum { SLOTS = 4096, COPIES = 16, MAX_SIDE = 1024 };
typedef struct Entry {
    struct Entry *next;
    GxTexture key;
    uint32_t palette_hash, hash, checked, used, bytes;
    GpuTexture *texture;
} Entry;
static Entry *table[SLOTS];
static struct { uint32_t addr, bytes, hash, used, rows; GpuTexture *texture; uint8_t kind; float rect[4]; } copies[COPIES];
static uint32_t frame = 1, epoch = 1, held; /* epoch: until when the game's bytes are taken to be the same */
static uint8_t scratch[MAX_SIDE * MAX_SIDE * 4];
#define BUDGET (56u << 20) /* of textures on the GPU */

/* Enough of the bytes to see a change: all of a small texture, and 1 word in some of a big one */
static uint32_t hash_of(const uint8_t *p, uint32_t bytes)
{
    uint32_t h = bytes * 0x9E3779B1u, words = bytes / 4, step = words > 2048 ? words / 1024 | 1 : 1;
    for (uint32_t i = 0; i < words; i += step) {
        uint32_t v;
        memcpy(&v, p + 4 * i, 4);
        h = (h ^ v) * 0x01000193u;
        h ^= h >> 15;
    }
    return h;
}

static uint32_t total(const GxTexture *t)
{
    uint32_t n = 0;
    for (uint32_t l = 0; l < t->levels; l++) n += gx_texture_bytes(t->format, t->width >> l ? t->width >> l : 1, t->height >> l ? t->height >> l : 1);
    return n;
}

static void evict(void) /* what no recent frame used */
{
    for (uint32_t age = 120; held > BUDGET && age >= 4; age /= 2)
        for (uint32_t i = 0; i < SLOTS; i++)
            for (Entry **p = &table[i]; *p;) {
                Entry *e = *p;
                if (frame - e->used < age) { p = &e->next; continue; }
                *p = e->next;
                held -= e->bytes;
                gpu_texture_free(e->texture);
                free(e);
            }
}

int gx_texture(const GxTexture *t, GxTextureUse *use)
{
    uint32_t bytes = total(t), pal = 0;
    if (!bytes || t->width > MAX_SIDE || t->height > MAX_SIDE || !rt_is_ram(0x80000000u | t->addr) || !rt_range(0x80000000u | t->addr, bytes)) return 0;
    const uint8_t *from = rt_ptr(0x80000000u | t->addr);
    *use = (GxTextureUse){NULL, COPY_NONE, {1, 1}, {0, 0}};
    for (int i = 0; i < COPIES; i++)
        if (copies[i].texture && copies[i].addr == t->addr) {
            if (hash_of(from, copies[i].bytes) != copies[i].hash) break; /* the game has written there since */
            copies[i].used = frame;
            *use = (GxTextureUse){copies[i].texture, copies[i].kind, {copies[i].rect[0], copies[i].rect[1]}, {copies[i].rect[2], copies[i].rect[3]}};
            return 1;
        }
    if (t->palette) pal = hash_of(t->palette, t->format == 8 ? 32 : t->format == 9 ? 512 : 32768) ^ t->palette_format;
    uint32_t slot = (t->addr >> 5 ^ t->addr >> 17 ^ t->width * 7 ^ pal) & (SLOTS - 1);
    Entry *e = table[slot];
    while (e && (e->key.addr != t->addr || e->key.width != t->width || e->key.height != t->height || e->key.format != t->format ||
                 e->key.levels != t->levels || e->palette_hash != pal)) e = e->next;
    if (!e) {
        if (!(e = calloc(1, sizeof *e))) return 0;
        e->key = *t;
        e->palette_hash = pal;
        e->next = table[slot];
        table[slot] = e;
    }
    e->used = frame;
    if (e->checked != epoch) {
        uint32_t h = hash_of(from, bytes);
        e->checked = epoch;
        if (h != e->hash || !e->texture) {
            if (e->texture) { gpu_texture_free(e->texture); held -= e->bytes; }
            e->hash = h;
            e->bytes = 0;
            e->texture = NULL;
            for (uint32_t l = 0; l < t->levels; l++) {
                uint32_t w = t->width >> l ? t->width >> l : 1, ht = t->height >> l ? t->height >> l : 1;
                int kind = gx_texture_decode(t->format, w, ht, from, t->palette, t->palette_format, scratch);
                uint32_t row = kind == GPU_DXT1 ? (w + 3) / 4 * 8 : kind == GPU_R8 ? w : 4 * w;
                if (!e->texture && !(e->texture = gpu_texture(kind, t->width, t->height, t->levels))) return 0;
                gpu_texture_level(e->texture, l, scratch, row);
                e->bytes += row * (kind == GPU_DXT1 ? (ht + 3) / 4 : ht);
                from += gx_texture_bytes(t->format, w, ht);
            }
            held += e->bytes;
            if (held > BUDGET) evict();
        }
    }
    use->texture = e->texture;
    return use->texture != NULL;
}

GpuTexture *gx_texture_copy_target(uint32_t addr, uint32_t rows)
{
    int at = 0;
    for (int i = 0; i < COPIES; i++) {
        if (copies[i].texture && copies[i].addr == addr) { at = i; break; }
        if (copies[i].used < copies[at].used) at = i;
    }
    rows = (rows + 31) & ~31u;
    if (copies[at].texture && copies[at].rows != rows) { gpu_texture_free(copies[at].texture); copies[at].texture = NULL; }
    if (!copies[at].texture) copies[at].texture = gpu_copy_texture(rows);
    copies[at].rows = rows;
    copies[at].addr = addr;
    copies[at].used = frame;
    return copies[at].texture;
}

void gx_texture_copied(uint32_t addr, uint32_t bytes, GpuTexture *t, uint8_t kind, const float rect[4])
{
    for (int i = 0; i < COPIES; i++)
        if (copies[i].texture == t && copies[i].addr == addr) {
            copies[i].bytes = bytes;
            copies[i].kind = kind;
            memcpy(copies[i].rect, rect, sizeof copies[i].rect);
            copies[i].hash = hash_of(rt_ptr(0x80000000u | addr), bytes);
        }
}

void gx_texture_frame(void) { frame++; epoch++; }
void gx_texture_changed(void) { epoch++; }
