/* The Xbox 360 pad's buttons, drawn here so that no picture has to come with the program. They look like gow360's. */
#include "gx.h"
#ifdef MHTRI360_ICONS
#include "icones.h" /* tools/icones.py: own[], the pictures that whoever builds this chose */
#else
static const uint8_t *const own[ICON_COUNT];
#endif

enum { SIDE = 64 };
typedef struct { float x0, y0, x1, y1; } Line;

static float distance(float x, float y, const Line *l)
{
    float dx = l->x1 - l->x0, dy = l->y1 - l->y0, t = ((x - l->x0) * dx + (y - l->y0) * dy) / (dx * dx + dy * dy);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return hypotf(x - l->x0 - t * dx, y - l->y0 - t * dy);
}
static float covered(float d) { return d < -.5f ? 1 : d > .5f ? 0 : .5f - d; } /* d: from the edge, in texels */
static float mix(float a, float b, float t) { return a + (b - a) * t; }

/* How far the strokes of a letter are; its lines are pairs of numbers, and a -1 lifts the pen */
static float letter(const float *p, float x, float y)
{
    float d = 99;
    for (; p[0] || p[1]; p += 2) {
        if (p[0] < 0 || p[2] < 0 || (!p[2] && !p[3])) continue;
        d = fminf(d, distance(x, y, &(Line){p[0], p[1], p[2], p[3]}));
    }
    return d;
}

#define UP -1, -1
#define SMALL_B 34, 22.5f, 34, 10, 38, 10, 40, 11, 40.5f, 13, 40, 15.5f, 38, 16, 34, 16, UP, 38, 16, 40.5f, 17.5f, 41, 19.5f, 40.5f, 21.5f, 38, 22.5f, 34, 22.5f
static const float letters[ICON_COUNT][64] = {
    [ICON_A] = {21.5f, 45, 32, 19, 42.5f, 45, UP, 25.5f, 36, 38.5f, 36},
    [ICON_B] = {24, 45, 24, 19, 34, 19, 37.5f, 20.5f, 39, 24, 38, 28.5f, 34, 31, 24, 31, UP, 34, 31, 38, 33, 40, 38, 38.5f, 42.5f, 35, 45, 24, 45},
    [ICON_X] = {22, 19, 42, 45, UP, 42, 19, 22, 45},
    [ICON_Y] = {21.5f, 19, 32, 32, 42.5f, 19, UP, 32, 32, 32, 45},
    [ICON_START] = {26, 22, 26, 42, 43, 32, 26, 22, UP, 29, 27, 29, 37, 36, 32, 29, 27},
    [ICON_BACK] = {38, 22, 38, 42, 21, 32, 38, 22, UP, 35, 27, 35, 37, 28, 32, 35, 27},
    [ICON_LB] = {22, 10, 22, 22.5f, 29, 22.5f, UP, SMALL_B},
    [ICON_RB] = {22, 22.5f, 22, 10, 26, 10, 28.5f, 11, 29.5f, 13, 28.5f, 15, 26, 16.5f, 22, 16.5f, UP, 26, 16.5f, 29.5f, 22.5f, UP, SMALL_B},
};

static void round_button(uint8_t t[SIDE][SIDE][4], const float *lines, const uint8_t color[3])
{
    for (int y = 0; y < SIDE; y++) for (int x = 0; x < SIDE; x++) {
        float fx = (float)x + .5f, fy = (float)y + .5f, r = hypotf(fx - 32, fy - 32);
        float ink = covered(letter(lines, fx, fy) - 3), shade = .52f * covered((letter(lines, fx - 1.5f, fy - 1.5f) - 3) * .7f);
        float light = 1.1f - .37f * fy / SIDE, a = (fx - 22) / 18, b = (fy - 18) / 11.5f, shine = fmaxf(0, 1 - a * a - b * b) * 95;
        float rim = covered(r - 24);         /* a dark edge around the colour */
        for (int k = 0; k < 3; k++) {
            float v = fminf(color[k] * light + shine, 255) * (1 - shade);
            t[y][x][k] = (uint8_t)(mix(mix(20, v, rim), 255, ink) + .5f);
        }
        t[y][x][3] = (uint8_t)(covered(r - 26) * 255 + .5f);
    }
}
static void shoulder(uint8_t t[SIDE][SIDE][4], const float *lines) /* 48 rows: about the shape of the game's */
{
    for (int y = 0; y < 48; y++) for (int x = 0; x < SIDE; x++) {
        float fx = (float)x + .5f, fy = (float)y - 7.3f, dx = fmaxf(fabsf(fx - 32) - 18, 0), dy = fmaxf(fabsf(fy - 16.2f) - .5f, 0);
        float r = hypotf(dx, dy) - 10.7f, ink = covered(letter(lines, fx, fy) - 1.35f), rim = covered(r + 1.2f);
        for (int k = 0; k < 3; k++) {
            float inside = 88 - 2.05f * fy + (k == 2 ? 4 : 0);
            t[y][x][k] = (uint8_t)(mix(mix(inside + (fy < 12 ? 70 : 20), inside, rim), 255, ink) + .5f);
        }
        t[y][x][3] = (uint8_t)(covered(r) * 255 + .5f);
    }
}

GpuTexture *gx_icon(int icon)
{
    static GpuTexture *made[ICON_COUNT];
    static const uint8_t colors[][3] = {[ICON_A] = {76, 170, 40}, [ICON_B] = {214, 40, 34}, [ICON_X] = {36, 104, 222}, [ICON_Y] = {236, 178, 22}, [ICON_START] = {92, 96, 104}, [ICON_BACK] = {92, 96, 104}};
    static uint8_t t[SIDE][SIDE][4];
    if (icon <= 0 || icon >= ICON_COUNT) return NULL;
    if (made[icon]) return made[icon];
    if (!own[icon] && icon > ICON_RB) return NULL; /* no drawing here: the game's stays */
    uint32_t rows = icon == ICON_LB || icon == ICON_RB ? 48 : SIDE;
    if (own[icon]) memcpy(t, own[icon], rows * SIDE * 4);
    else if (icon < ICON_LB) round_button(t, letters[icon], colors[icon]); else shoulder(t, letters[icon]);
    if ((made[icon] = gpu_texture(GPU_RGBA8, SIDE, rows, 1))) gpu_texture_level(made[icon], 0, t, SIDE * 4, rows * SIDE * 4);
    return made[icon];
}
