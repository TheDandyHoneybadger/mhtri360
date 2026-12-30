/* Functions of the game itself that need the host's help. */
#include "gx.h"
#include <setjmp.h>
#include <stdio.h>

void orig_glare_filter_draw(Ctx *c);
void orig_glare_filter_capture(Ctx *c);
void orig_GXDrawDone(Ctx *c);
void orig_get_option_cfg__FUc(Ctx *c);
void orig_get_arena_cfg__FUcUc(Ctx *c);
void orig_ck_option_cfg__FUc(Ctx *c);
void orig_ck_arena_cfg(Ctx *c);
void orig_option_cfg_eq_ck(Ctx *c);
void orig_strap_task(Ctx *c);
void orig_save_msg_window_draw(Ctx *c);
void orig_subTransSet__FUllPUl(Ctx *c);
void orig_face_draw(Ctx *c);
void orig_yure_step(Ctx *c);
void orig_face_tex_load(Ctx *c);
void orig_put_button_icon_tex__FsssUlUcUcUs(Ctx *c);
void orig_draw_sprite__FRC10_SPR_DATA_PC10_mh_ivec2_(Ctx *c);
void guest_GXSetTexCopySrc(Ctx *c);
void guest_GXSetTexCopyDst(Ctx *c);
void guest_GXCopyTex(Ctx *c);
void guest_GXInvalidateTexAll(Ctx *c);

/* ---- what takes the game's time ----
 * The parts of its picture, so that the log can tell them apart. */
#define STAGE(name, stage) void orig_##name(Ctx *c); void hle_##name(Ctx *c) { int was = rt_stage(stage); orig_##name(c); (void)rt_stage(was); }
void orig_task_slot_table_run(Ctx *c);
void hle_task_slot_table_run(Ctx *c)
{
    int was = rt_stage(STAGE_LOGIC);
    orig_task_slot_table_run(c);
    achieve_frame(c);
    (void)rt_stage(was);
}
STAGE(frame_draw, STAGE_DRAW)
STAGE(G3dProcCalcWorld__Q34nw4r3g3d12ScnMdlSimpleFUlPCQ34nw4r4math5MTX34, STAGE_WORLD)
STAGE(G3dProcCalcMat__Q34nw4r3g3d12ScnMdlSimpleFUlPv, STAGE_MATERIAL)
STAGE(G3dProcCalcView__Q34nw4r3g3d12ScnMdlSimpleFUlPCQ34nw4r4math5MTX34, STAGE_VIEW)
STAGE(DrawOpa__Q34nw4r3g3d12ScnObjGatherFPUl, STAGE_MODELS)
STAGE(DrawXlu__Q34nw4r3g3d12ScnObjGatherFPUl, STAGE_MODELS)

static void bp(uint32_t r, uint32_t v) { gx_write(0x61, 1); gx_write(r << 24 | (v & 0xFFFFFF), 4); }

/* ---- the glow over a scene ----
 * The game lays a small copy of the picture, stretched, over the whole of it. On a Wii's 456 rows that is a soft light;
 * on 720 it is a blur that doubles every edge. So it is drawn only with a file brilho.txt in the game's folder. */
void hle_glare_filter_draw(Ctx *c)
{
    static int wanted = -1;
    uint32_t p = c->r[3], on = rt_r8(p);
    if (wanted < 0) wanted = rt_option("brilho");
    if (!wanted) rt_w8(p, 0);
    orig_glare_filter_draw(c);               /* it also keeps the picture that the pause shows */
    if (!wanted) rt_w8(p, (uint8_t)on);
}
/* With it, this:
 * glare_filter_capture shrinks the picture, waits for the GPU, turns every pixel of the small one into its darkened
 * brightness with reads and writes of the frame buffer, and copies the result. Here the frame buffer is the GPU's, which
 * does that step instead: commands 0x70 to 0x73 of gx_fifo.c. So the original is left where it would wait, which also
 * lets the game go on while the renderer draws. */
static jmp_buf glare_out;
static int glare_on;

static uint32_t fixed(float f) { return f <= 0 ? 0 : f >= 255 ? 255u << 16 : (uint32_t)(f * 65536 + .5f); }
static uint32_t level(uint32_t v) { return v > 255 ? 255 : v; }

void hle_glare_filter_capture(Ctx *c)
{
    static Ctx saved;                        /* only the game's main thread draws */
    uint32_t p = c->r[3], times = rt_r32(p + 0x10) & 15;
    uint32_t w = (rt_r16(p + 0x1C) * 2u & 0xFFFF) >> times, h = (rt_r16(p + 0x1E) * 2u & 0xFFFF) >> times;
    if (!w || !h || w > 640 || h > 528) { orig_glare_filter_capture(c); return; }
    saved = *c;
    glare_on = 1;
    if (!setjmp(glare_out)) orig_glare_filter_capture(c);
    glare_on = 0;
    c = rt_running;                          /* the same, but a register may not have kept it */
    *c = saved;
    p = c->r[3];
    times = rt_r32(p + 0x10) & 15;
    w = (rt_r16(p + 0x1C) * 2u & 0xFFFF) >> times;
    h = (rt_r16(p + 0x1E) * 2u & 0xFFFF) >> times;
    bp(0x70, level(rt_r32(p + 0x28)) | level(rt_r32(p + 0x2C)) << 8 | (rt_r32(p + 0x18) & 7) << 16);
    bp(0x71, fixed(rt_f32(rt_r32(p + 0x30))));
    bp(0x72, fixed(rt_f32(rt_r32(p + 0x34))));
    bp(0x73, (w - 1) | (h - 1) << 10);
#define CALL(name, a, b, d, e) (c->r[3] = (a), c->r[4] = (b), c->r[5] = (d), c->r[6] = (e), guest_##name(c))
    CALL(GXSetTexCopySrc, 0, 0, w, h);
    CALL(GXSetTexCopyDst, w, h, 6, 0);
    CALL(GXCopyTex, rt_r32(p + 8), 0, 0, 0);
    CALL(GXInvalidateTexAll, 0, 0, 0, 0);
    rt_w16(p + 0x14, (uint16_t)w);           /* the copy filter that it would set back isn't used here */
    rt_w16(p + 0x16, (uint16_t)h);
}
void hle_GXDrawDone(Ctx *c)
{
    if (glare_on) longjmp(glare_out, 1);
    orig_GXDrawDone(c);
}

/* ---- a wide screen ----
 * The console's setting, which the game has a view and a layout of its own for: 1 is 16:9. */
void hle_SCGetAspectRatio(Ctx *c) { c->r[3] = 1; }

/* ---- the start ----
 * The console's notice about the Wii Remote's strap comes first, for ten seconds or until a button. The task that shows it
 * also loads and checks the save: its steps 2, to fade it in, and 3, to wait, are left out, and step 4, the way out,
 * starts at its last picture, when the notice is already clear.
 * Step 5 is the save: "Checking Wii System Memory.", one request to the NAND a picture for seven files, or the making of
 * them. Its window isn't shown while all goes well, which are its parts 0, 1 and 3 to 5, and it goes as far as it gets
 * in most of a picture's time. Part 2 is an error and 6 the answer to it: those stay as they are. */
enum { SAVE_TEXT = 0x8005A648, STEP = 8, PART = 9, WAIT = 12 };
static int quiet;
static int save_check(uint32_t task) { uint32_t part = rt_r8(task + PART); return rt_r8(task + STEP) == 5 && part < 6 && part != 2; }
void hle_strap_task(Ctx *c)
{
    if (achieve_undecided()) return;         /* the console is asking the player about them: the game begins after that */
    uint32_t task = c->r[3], step = rt_r8(task + STEP), since = 0;
    if (step == 2 || step == 3) { rt_w8(task + STEP, 4); rt_w16(task + WAIT, 20); }
    if (!save_check(task)) { orig_strap_task(c); return; }
    for (uint64_t start = rt_time_base(); save_check(task) && rt_time_base() - start < TB_HZ / 40;) {
        if (rt_r8(task + PART) == 3 && rt_r8(task + 10) == 10) rt_w16(task + WAIT, 0); /* a second of "File created." */
        quiet = 1;
        c->r[3] = task;
        orig_strap_task(c);
        quiet = 0;
        if (rt_r8(task + STEP) != 5) break;
        rt_poll(c);                          /* the answer to its request comes as an interrupt */
        if (rt_ios_busy()) rt_rest(&since); else since = 0;
    }
}
void hle_save_msg_window_draw(Ctx *c) { if (!quiet) orig_save_msg_window_draw(c); }
void hle_subTransSet__FUllPUl(Ctx *c) { if (!quiet || c->r[3] != SAVE_TEXT) orig_subTransSet__FUllPUl(c); }

/* ---- a hunter's skin and face ----
 * face_draw paints them over two small textures, only when something in them changes, and copies them from the frame
 * buffer. If that one time a draw is lost the hunter stays black: Xenia leaves out what its shaders aren't ready for. So
 * the same is painted some more times in the next pictures, but no longer once other files take the place of its own. */
enum { FACES = 0x806694E8, FACE_ON = 0x13, FACE_CHANGED = 0x4B0, FACE_COUNT = 10, AGAIN = 120 };
static uint8_t again[FACE_COUNT];
void hle_face_draw(Ctx *c)
{
    for (uint32_t i = 0; i < FACE_COUNT; i++) {
        if (rt_r8(FACES) != 1 || !rt_r8(FACES + FACE_ON + i)) again[i] = 0; /* its files aren't there, or it isn't shown */
        else if (rt_r8(FACES + FACE_CHANGED + i)) again[i] = AGAIN;
        else if (again[i] && --again[i] % 8 == 0) rt_w8(FACES + FACE_CHANGED + i, 1);
    }
    orig_face_draw(c);
}
void hle_face_tex_load(Ctx *c) { memset(again, 0, sizeof again); orig_face_tex_load(c); }

/* ---- the hair's sway ----
 * Hair hangs from springs whose points and speeds go from one picture to the next. One number that isn't finite would
 * stay in them, and the hair gone with it: then the chain starts again from its joints, as when it is first shown. */
void hle_yure_step(Ctx *c)
{
    enum { FIRST = 0x18, END = 0x54, SIZE = 0x90, SEATED = 3 };
    static uint32_t times;
    uint32_t chain = c->r[3] + ((c->r[4] & 255) ? 0x674 : 0x590) + c->r[5] * SIZE;
    orig_yure_step(c);
    for (uint32_t i = FIRST; i < END; i += 4)
        if ((rt_r32(chain + i) & 0x7FFFFFFF) > 0x4B000000) { /* 8 million: far from any place, or no number */
            for (uint32_t k = FIRST; k < END; k += 4) rt_w32(chain + k, 0);
            rt_w8(chain + SEATED, 0);
            if (times++ < 5) rt_log("[game] a chain of hair went astray; it starts again\n");
            return;
        }
}

/* ---- the buttons that the game shows ----
 * Option 7 is the controller: 0 the Wii Remote, 1 the Classic Controller's style 1, and 2 its style 2, where the right
 * stick strikes instead of turning the camera. The game shows the buttons of what it says, and it starts at 0 whatever
 * is connected; a Classic Controller then plays by style 2. The pad is always one here, so for 0 the game hears 1, the
 * one that its manual explains, and the options show that too. Whether it is 0 is only asked to let the controller
 * rumble, which this one always can: the option for that is another.
 * Option 4 is how the pointer of the lists moves: 0 by aiming the Remote, 1 by its directional pad. There is nothing to
 * aim here, so the pointer hears 1; rt_pad.c gives it the Remote's buttons. */
void hle_get_option_cfg__FUc(Ctx *c)
{
    uint32_t option = c->r[3] & 255, from = c->lr;
    orig_get_option_cfg__FUc(c);
    if (option == 7 && !c->r[3]) c->r[3] = 1;
    if (option == 4 && strstr(rt_name(from), "ainpc_page")) c->r[3] = 1;
}

void hle_get_arena_cfg__FUcUc(Ctx *c) /* (player, option): the same in the arena */
{
    uint32_t option = c->r[4] & 255;
    orig_get_arena_cfg__FUcUc(c);
    if (option == 7 && !c->r[3]) c->r[3] = 1;
}
void hle_ck_option_cfg__FUc(Ctx *c)
{
    uint32_t option = c->r[3] & 255;
    orig_ck_option_cfg__FUc(c);
    if (option == 7 && !c->r[3]) c->r[3] = 1;
}
void hle_ck_arena_cfg(Ctx *c)
{
    uint32_t option = c->r[4] & 255;
    orig_ck_arena_cfg(c);
    if (option == 7 && !c->r[3]) c->r[3] = 1;
}
void hle_option_cfg_eq_ck(Ctx *c) /* (player, option, value) */
{
    int rumble = (c->r[4] & 255) == 7 && !(c->r[5] & 255);
    orig_option_cfg_eq_ck(c);
    if (rumble) c->r[3] = 1;
}

enum { SPRITES = 0x80794B80, SPRITE_BYTES = 0x24 }; /* a pointer to the game's table of sprites */

/* The drawings of those buttons are parts of sheets that the game draws its sprites from, by a slot and two corners.
 * Those known here are drawn with one of gx_icon.c's instead: commands 0x74 to 0x76 of gx_fifo.c. */
static const struct { uint8_t icon; int16_t u0, v0, u1, v1; } drawings[] = {
    /* By place, as rt_pad.c has them: A is the 360's B, B its A, Y its X, and X its Y */
    {ICON_B, 163, 52, 189, 78}, {ICON_B, 86, 152, 108, 174}, /* the Remote's A */
    {ICON_B, 189, 52, 215, 78}, {ICON_B, 207, 207, 228, 229}, /* and the Classic Controller's */
    {ICON_A, 228, 207, 249, 229},            /* b */
    {ICON_X, 225, 27, 251, 53}, {ICON_X, 228, 229, 250, 251}, /* y */
    {ICON_LB, 199, 32, 225, 52}, {ICON_LB, 207, 169, 236, 188}, {ICON_RB, 207, 188, 236, 207},
    {ICON_CLICK, 31, 46, 52, 67},            /* the Remote's B, which opens the pointer */
    {ICON_DPAD, 138, 108, 162, 133},
    {ICON_START, 30, 23, 52, 45}, {ICON_BACK, 8, 23, 30, 45},
};
static int near(int a, int b) { return a - b <= 1 && b - a <= 1; } /* the game itself has some a texel apart */
static uint32_t button_sheet(void) /* the slot of the sheet with the guides' buttons, by the game's sprite 0x33, its y */
{
    uint32_t table = rt_r32(SPRITES), p = table + 0x33 * SPRITE_BYTES;
    return rt_is_ram(table) && rt_r16(p + 0x14) == 228 && rt_r16(p + 0x16) == 229 ? rt_r8(p + 0x12) : 8;
}
static int button(uint32_t slot, const int16_t uv[4])
{
    if (slot != 8 && slot != button_sheet()) return 0;
    for (uint32_t i = 0; i < sizeof drawings / sizeof *drawings; i++)
        if (near(drawings[i].u0, uv[0]) && near(drawings[i].v0, uv[1]) && near(drawings[i].u1, uv[2]) && near(drawings[i].v1, uv[3])) return drawings[i].icon;
    return 0;
}

/* To find out the others, the sheets and the parts drawn are kept beside a test's pictures */
enum { PARTS = 2048 };
static struct { uint16_t slot; int16_t uv[4], w, h; } parts[PARTS];
static uint32_t part_count, parts_told;
static void show(const int16_t uv[4], uint32_t id) /* puts a part of the next draw's sheet in the log */
{
    static int shown;
    if (shown++ >= 200) return;
    bp(0x75, (uint32_t)uv[0] | (uint32_t)uv[1] << 12);
    bp(0x76, (uint32_t)uv[2] | (uint32_t)uv[3] << 12);
    bp(0x78, id);
}
/* The guides' buttons, by their numbers in the game's table of sprites: whatever sheet they are in is worth a look */
static int guides(uint32_t slot, int first)
{
    static const uint16_t ids[] = {0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x38, 0x4A, 0x4B, 0x4C, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 418, 419};
    uint32_t table = rt_r32(SPRITES);
    int found = 0;
    if (!rt_is_ram(table)) return 0;
    if (first && slot == button_sheet()) bp(0x79, slot);
    for (uint32_t i = 0; i < sizeof ids / sizeof *ids; i++) {
        uint32_t p = table + ids[i] * (uint32_t)SPRITE_BYTES;
        if (rt_r8(p + 0x12) != slot) continue;
        int16_t uv[4];
        for (uint32_t k = 0; k < 4; k++) uv[k] = (int16_t)rt_r16(p + 0x14 + 2 * k);
        found = 1;
        if (first) show(uv, ids[i]);
    }
    return found;
}
static void note(uint32_t slot, const int16_t uv[4], int w, int h)
{
    static uint16_t table[2 * PARTS];        /* 1 + an index */
    static uint8_t seen[32];
    if (!rt_extras()) return;
    if (!(seen[slot >> 3 & 31] >> (slot & 7) & 1)) { seen[slot >> 3 & 31] |= (uint8_t)(1 << (slot & 7)); bp(0x77, slot); }
    uint32_t i = slot * 31;
    for (int k = 0; k < 4; k++) i = i * 263 + (uint16_t)uv[k];
    for (i ^= i >> 12;; i++) {
        uint32_t at = table[i % (2 * PARTS)];
        if (!at) break;
        if (parts[at - 1].slot == slot && !memcmp(parts[at - 1].uv, uv, 8)) return;
    }
    if (part_count == PARTS) return;
    parts[part_count].slot = (uint16_t)slot;
    memcpy(parts[part_count].uv, uv, 8);
    parts[part_count].w = (int16_t)w;
    parts[part_count].h = (int16_t)h;
    table[i % (2 * PARTS)] = (uint16_t)(part_count + 1);
    static uint8_t looked[256];
    int first = slot < 256 && !looked[slot];
    if (slot < 256) looked[slot] = 1;
    if (guides(slot, first) && w >= 12 && w <= 64 && h >= 12 && h <= 64) show(uv, 0);
    __atomic_store_n(&part_count, part_count + 1, __ATOMIC_RELEASE);
}
void game_report(void)
{
    uint32_t n = __atomic_load_n(&part_count, __ATOMIC_ACQUIRE);
    char path[512];
    if (n == parts_told || !rt_extras()) return;
    snprintf(path, sizeof path, "%s/folhas.txt", rt_extras());
    FILE *f = fopen(path, "w");
    if (!f) return;
    for (uint32_t i = 0; i < n; i++)
        fprintf(f, "%u: %d,%d %d,%d as %dx%d\n", parts[i].slot, parts[i].uv[0], parts[i].uv[1], parts[i].uv[2], parts[i].uv[3], parts[i].w, parts[i].h);
    fclose(f);
    parts_told = n;
}

static void with_button(Ctx *c, uint32_t slot, const int16_t uv[4], int w, int h, void (*draw)(Ctx *))
{
    int icon = button(slot, uv);
    note(slot, uv, w, h);
    if (icon) {
        bp(0x75, (uint32_t)uv[0] | (uint32_t)uv[1] << 12);
        bp(0x76, (uint32_t)uv[2] | (uint32_t)uv[3] << 12);
        bp(0x74, (uint32_t)icon);
    }
    draw(c);
    if (icon) bp(0x74, 0);
}
void hle_draw_sprite__FRC10_SPR_DATA_PC10_mh_ivec2_(Ctx *c)
{
    uint32_t p = c->r[3];
    int16_t uv[4];
    for (uint32_t i = 0; i < 4; i++) uv[i] = (int16_t)rt_r16(p + 0x14 + 2 * i);
    with_button(c, rt_r8(p + 0x12), uv, (int16_t)rt_r16(p + 8), (int16_t)rt_r16(p + 10), orig_draw_sprite__FRC10_SPR_DATA_PC10_mh_ivec2_);
}
void hle_put_button_icon_tex__FsssUlUcUcUs(Ctx *c) /* (x, y, size, colour, which, widened, slot) */
{
    static const int16_t of[4][4] = {{163, 52, 189, 78}, {31, 46, 52, 67}, {189, 52, 215, 78}, {228, 208, 249, 229}};
    uint32_t which = c->r[7] & 255;
    if (which > 3) { orig_put_button_icon_tex__FsssUlUcUcUs(c); return; }
    with_button(c, c->r[9] & 0xFFFF, of[which], (int16_t)c->r[5], (int16_t)c->r[5], orig_put_button_icon_tex__FsssUlUcUcUs);
}
