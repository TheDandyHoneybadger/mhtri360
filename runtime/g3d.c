/* The game's model library, NintendoWare's g3d: what it does for every matrix of every model, each picture. Its own code
 * asks for each matrix's node through a dozen checked calls, to see whether a billboard is above it. Here a model without
 * billboards is known by its matrices' attributes alone, and the rest is a loop over them.
 * The first times, and now and then after, the game's own code runs too: if it ever gives something else, it takes over. */
#include "rt_rows.h"
#include <stdlib.h>

void orig_g3d_calc_view(Ctx *c);
void orig_g3d_calc_view_lc(Ctx *c);
void orig_g3d_calc_view_lc_dma(Ctx *c);
void orig_g3d_calc_skinning(Ctx *c);
void guest_mtx34_to_mtx33(Ctx *c);
void guest_mtx34_inverse_transpose(Ctx *c);
void guest_g3d_workmem_skinning_mtx(Ctx *c);

enum { MTX = 48, MTX33 = 36, UNIFORM = 0x20000000, BILLBOARD = 0xFF, CHECKED = 100, NOW_AND_THEN = 4096, CHECK_BYTES = 128 * 1024 };

static uint32_t word(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return RT_BE(32, v); }
static uint32_t half(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static int block(uint32_t a, uint32_t n) { return !(a & 3) && a >= 0x80000000u && (rt_range(a, n) || rt_cache_ptr(a, n)); }

/* ---- the comparison ---- */
typedef struct { const char *name; uint32_t calls; int off; } Check;
static uint8_t *kept;
static uint32_t kept_bytes;
static int due(Check *k)
{
    uint32_t n = k->calls++;
    if (n >= CHECKED && n % NOW_AND_THEN) return 0;
    return kept || (kept = malloc(CHECK_BYTES)) != NULL;
}
static int keep(uint32_t a, uint32_t n)
{
    if (kept_bytes + n > CHECK_BYTES) return 0;
    memcpy(kept + kept_bytes, rt_ptr(a), n);
    kept_bytes += n;
    return 1;
}
static void compare(Check *k, uint32_t *at, uint32_t a, uint32_t n, int floats)
{
    for (uint32_t i = 0; i < n && !k->off; i += 4) {
        uint32_t x = word(kept + *at + i), y = word(rt_ptr(a) + i);
        if (x == y) continue;
        double u = (double)rt_f32(x), v = (double)rt_f32(y);
        if (floats && fabs(u - v) <= 1e-5 * (fabs(u) + fabs(v)) + 1e-20) continue; /* the vector unit has no denormals */
        k->off = 1;
        rt_log("[g3d] %s isn't as the game's at %u of %u: %08X, not %08X; the game's from now on\n", k->name, i, n, y, x);
    }
    *at += n;
}

/* ---- to the camera's space ----
 * (positions out, normals out or 0, world matrices, their attributes, how many, camera, model, texture matrices out or 0) */
static void view(Ctx *c, uint32_t pos, uint32_t nrm, uint32_t world, uint32_t attr, uint32_t n, uint32_t camera, uint32_t tex)
{
    typedef int32_t Bits __attribute__((vector_size(16)));
    Rows cam = load(rt_ptr(camera));
    for (uint32_t i = 0; i < n; i++, pos += MTX, world += MTX, attr += 4) {
        Rows m = concat(&cam, load(rt_ptr(world)));
        __builtin_prefetch(rt_ptr(world) + 3 * MTX);
        store(rt_ptr(pos), m);
        if (!nrm) continue;
        if (word(rt_ptr(attr)) & UNIFORM) {
            store33(rt_ptr(nrm), m);
            if (tex) {
                for (int k = 0; k < 3; k++) m.v[k] = (Row)((Bits)m.v[k] & (Bits){-1, -1, -1, 0});
                store(rt_ptr(tex), m);
            }
        } else { /* the scales differ: few are */
            c->r[3] = tex ? tex : nrm;
            c->r[4] = pos;
            if (tex) { guest_mtx34_inverse_transpose(c); store33(rt_ptr(nrm), load(rt_ptr(tex))); }
            else guest_mtx34_to_mtx33(c);
        }
        nrm += MTX33;
        if (tex) tex += MTX;
    }
}
static void calc_view(Ctx *c, void (*orig)(Ctx *))
{
    static Check check = {"a view", 0, 0};
    uint32_t pos = c->r[3], nrm = c->r[4], world = c->r[5], attr = c->r[6], n = c->r[7], camera = c->r[8], tex = c->r[10], any = 0;
    if (!n) return;
    if (check.off || n > 2048 || !block(pos, n * MTX) || !block(world, n * MTX) || !block(attr, n * 4) || !block(camera, MTX) ||
        (nrm && !block(nrm, n * MTX33)) || (tex && !block(tex, n * MTX))) { orig(c); return; }
    const uint8_t *a = rt_ptr(attr);
    for (uint32_t i = 0; i < n; i++) any |= word(a + 4 * i);
    if (any & BILLBOARD) { orig(c); return; }
    if (!nrm) tex = 0;
    if (due(&check)) {
        uint32_t at = 0;
        Ctx was = *c;
        orig(c);
        *c = was;
        kept_bytes = 0;
        if (keep(pos, n * MTX) && (!nrm || keep(nrm, n * MTX33)) && (!tex || keep(tex, n * MTX))) {
            view(c, pos, nrm, world, attr, n, camera, tex);
            compare(&check, &at, pos, n * MTX, 1);
            if (nrm) compare(&check, &at, nrm, n * MTX33, 1);
            if (tex) compare(&check, &at, tex, n * MTX, 1);
            *c = was;
            if (check.off) orig(c);
        }
        return;
    }
    view(c, pos, nrm, world, attr, n, camera, tex);
}
void hle_g3d_calc_view(Ctx *c) { calc_view(c, orig_g3d_calc_view); }
void hle_g3d_calc_view_lc(Ctx *c) { calc_view(c, orig_g3d_calc_view_lc); }
void hle_g3d_calc_view_lc_dma(Ctx *c) { calc_view(c, orig_g3d_calc_view_lc_dma); }

/* ---- skins ----
 * (world matrices, their attributes, model, byte code or 0): each matrix of a skin is a sum of the bones' matrices, by
 * weights. In the byte code 5 takes a bone back to the model's own pose, and 3 adds some of them up. */
enum { DONE = 1, MIX = 3, BONE = 5, WORK = 2048, INFO = 0x4C, NODES = 0x14, INVERSE = 0xA0 };
typedef struct { uint32_t world, attr, code, work, matrices, bones; const uint8_t *nodes, *info; } Skin;

static int skin(const Skin *s) /* 0 if it meets something else: skin_of has looked at what it can */
{
    const uint8_t *p = rt_ptr(s->code);
    uint8_t *w = rt_ptr(s->world), *b = rt_ptr(s->work), *a = rt_ptr(s->attr);
    while (p[0] != DONE) {
        uint32_t to = half(p + 1);
        if (to >= s->matrices || to >= WORK) return 0;
        if (p[0] == BONE) {
            uint32_t node = half(p + 3);
            if (node >= s->bones) return 0;
            Rows x = load(w + to * MTX);
            store(b + to * MTX, concat(&x, load(s->nodes + (int32_t)word(s->nodes + 8 + 16 * (node + 1) + 12) + INVERSE)));
            p += 5;
        } else if (p[0] == MIX) {
            Rows sum = {{{0}, {0}, {0}}};
            uint32_t bits = 0xF0000000u, n = p[3];
            for (p += 4; n--; p += 6) {
                uint32_t from = half(p);
                if (from >= s->matrices || from >= WORK) return 0;
                Row by = everywhere(p + 2);
                Rows x = load(b + from * MTX);
                for (int i = 0; i < 3; i++) sum.v[i] = MADD(x.v[i], by, sum.v[i]);
                bits &= word(a + 4 * from);
            }
            store(w + to * MTX, sum);
            bits = RT_BE(32, bits);
            memcpy(a + 4 * to, &bits, 4);
        } else return 0;
    }
    uint32_t last = word(s->info + 0x1C), skins = s->matrices - s->bones, mode = s->info[0x23];
    for (uint32_t i = last - skins; mode && i < last; i++) {
        uint32_t v = word(a + 4 * i);
        v = RT_BE(32, mode == 1 ? v | 0x30000000u : v & ~(uint32_t)UNIFORM);
        memcpy(a + 4 * i, &v, 4);
    }
    return 1;
}
static int skin_of(Ctx *c, Skin *s) /* whether everything is where it is to be */
{
    static uint32_t work;                    /* a place that never changes */
    uint32_t model = c->r[5], at, off;
    if (!block(model, 4) || !block(at = rt_r32(model), INFO + 0x28)) return 0;
    model = at;
    s->world = c->r[3]; s->attr = c->r[4]; s->code = c->r[6];
    s->info = rt_ptr(model + INFO);
    s->nodes = rt_ptr(model + (off = word(rt_ptr(model + NODES))));
    if (!off || !block(model + off, 8) || !s->code || s->code < 0x80000000u || !rt_range(s->code, 1)) return 0;
    s->bones = word(s->nodes + 4);
    off = word(s->info + 0x24);
    if (!block(model + INFO + off, 4)) return 0;
    s->matrices = word(s->info + off);
    uint32_t last = word(s->info + 0x1C), most = last > s->matrices ? last : s->matrices;
    if (s->matrices > WORK || last > WORK || s->bones > s->matrices || s->matrices - s->bones > last || s->info[0x23] > 2) return 0;
    if (!block(s->world, s->matrices * MTX) || !block(s->attr, most * 4)) return 0;
    if (!work) { guest_g3d_workmem_skinning_mtx(c); work = c->r[3]; c->r[3] = s->world; }
    s->work = work;
    return block(work, WORK * MTX);
}
void hle_g3d_calc_skinning(Ctx *c)
{
    static Check check = {"a skin", 0, 0};
    Skin s;
    if (check.off || !skin_of(c, &s)) { orig_g3d_calc_skinning(c); return; }
    if (due(&check)) {
        uint32_t at = 0;
        Ctx was = *c;
        kept_bytes = 0;
        int room = keep(s.attr, s.matrices * 4); /* a bone's may be changed for good */
        orig_g3d_calc_skinning(c);
        *c = was;
        if (!room || !keep(s.world, s.matrices * MTX) || !keep(s.attr, s.matrices * 4)) return;
        at = s.matrices * 4;
        memcpy(rt_ptr(s.attr), kept, at);
        if (skin(&s)) {
            compare(&check, &at, s.world, s.matrices * MTX, 1);
            compare(&check, &at, s.attr, s.matrices * 4, 0);
            if (!check.off) return;
        }
        memcpy(rt_ptr(s.attr), kept, s.matrices * 4);
        orig_g3d_calc_skinning(c);
    } else if (!skin(&s)) orig_g3d_calc_skinning(c);
}
