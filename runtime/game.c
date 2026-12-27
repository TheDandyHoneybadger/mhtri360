/* Functions of the game itself that need the host's help. */
#include "gx.h"

void orig_glare_filter_capture(Ctx *c);
void orig_GXPeekARGB(Ctx *c);
void orig_GXPokeARGB(Ctx *c);
void orig_get_option_cfg__FUc(Ctx *c);

/* ---- the glow over a scene ----
 * glare_filter_capture shrinks the picture, then reads every pixel of the small one from the frame buffer and writes its
 * brightness back, darkened. Here the frame buffer is the GPU's, which does that step instead: command 0x70-0x73 of
 * gx_fifo.c, put where the first pixel is read. What the loop reads is a grey that asks for the least work. */
static struct { int on; uint32_t dark, bright, shift, width, height, grey; float dark_scale, bright_scale; } glare;

static void bp(uint32_t r, uint32_t v) { gx_write(0x61, 1); gx_write(r << 24 | (v & 0xFFFFFF), 4); }
static uint32_t fixed(float f) { return f <= 0 ? 0 : f >= 255 ? 255u << 16 : (uint32_t)(f * 65536 + .5f); }

void hle_glare_filter_capture(Ctx *c)
{
    uint32_t p = c->r[3], times = rt_r32(p + 0x10);
    glare.dark = rt_r32(p + 0x28);
    glare.bright = rt_r32(p + 0x2C);
    if (glare.dark > 255) glare.dark = 255;
    if (glare.bright > 255) glare.bright = 255;
    glare.shift = rt_r32(p + 0x18) & 7;
    glare.dark_scale = rt_f32(rt_r32(p + 0x30));
    glare.bright_scale = rt_f32(rt_r32(p + 0x34));
    glare.width = (rt_r16(p + 0x1C) * 2u & 0xFFFF) >> (times & 15);
    glare.height = (rt_r16(p + 0x1E) * 2u & 0xFFFF) >> (times & 15);
    glare.grey = 0xFF000000u | glare.dark * 0x010101u;
    glare.on = glare.width && glare.height && glare.width <= 640 && glare.height <= 528;
    orig_glare_filter_capture(c);
    glare.on = 0;
}
void hle_GXPeekARGB(Ctx *c) /* (x, y, to) */
{
    if (!glare.on) { orig_GXPeekARGB(c); return; }
    if (!(c->r[3] | c->r[4])) {
        bp(0x70, glare.dark | glare.bright << 8 | glare.shift << 16);
        bp(0x71, fixed(glare.dark_scale));
        bp(0x72, fixed(glare.bright_scale));
        bp(0x73, (glare.width - 1) | (glare.height - 1) << 10);
    }
    rt_w32(c->r[5], glare.grey);
}
void hle_GXPokeARGB(Ctx *c) { if (!glare.on) orig_GXPokeARGB(c); }

/* ---- the buttons that the game shows ----
 * Option 7 is the controller: 0 the Wii Remote, 1 and 2 the Classic Controller's two kinds. The game shows the buttons
 * of what it says, and it starts at 0 whatever is connected. The pad is always a Classic Controller here, whose letters
 * are the Xbox's, so for 0 the game hears 2, which plays the same. Not from option_cfg_eq_ck: there 0 lets the pad
 * rumble. */
void hle_get_option_cfg__FUc(Ctx *c)
{
    uint32_t option = c->r[3] & 255, from = c->lr;
    orig_get_option_cfg__FUc(c);
    if (option == 7 && !c->r[3] && !strstr(rt_name(from), "option_cfg_eq_ck")) c->r[3] = 2;
}
