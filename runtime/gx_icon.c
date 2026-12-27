/* The Xbox 360 pad's buttons, drawn here so that no picture has to come with the program. */
#include "gx.h"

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

GpuTexture *gx_icon(int icon)
{
    static GpuTexture *made[ICON_COUNT];
    static const struct { float color[3]; int lines; Line line[3]; } icons[ICON_COUNT] = {
        [ICON_A] = {{.30f, .72f, .16f}, 3, {{21, 45, 32, 18}, {32, 18, 43, 45}, {25.5f, 36, 38.5f, 36}}},
    };
    static uint8_t t[SIDE][SIDE][4];
    if (icon <= 0 || icon >= ICON_COUNT) return NULL;
    if (made[icon]) return made[icon];
    for (int y = 0; y < SIDE; y++) for (int x = 0; x < SIDE; x++) {
        float fx = (float)x + .5f, fy = (float)y + .5f, r = hypotf(fx - 32, fy - 32), letter = 99;
        for (int i = 0; i < icons[icon].lines; i++) letter = fminf(letter, distance(fx, fy, &icons[icon].line[i]));
        float rim = covered(r - 26.5f), ink = covered(letter - 3), light = 1.25f - .6f * fy / SIDE; /* lit from above */
        float shine = covered((hypotf((fx - 32) / 1.5f, fy - 17) - 12)) * .22f;
        for (int k = 0; k < 3; k++) {
            float v = mix(fminf(icons[icon].color[k] * light, 1), 1, shine);
            v = mix(.10f, v, rim);           /* a dark edge around the colour */
            t[y][x][k] = (uint8_t)(mix(v, 1, ink) * 255 + .5f);
        }
        t[y][x][3] = (uint8_t)(covered(r - 30) * 255 + .5f);
    }
    if ((made[icon] = gpu_texture(GPU_RGBA8, SIDE, SIDE, 1))) gpu_texture_level(made[icon], 0, t, SIDE * 4, sizeof t);
    return made[icon];
}
