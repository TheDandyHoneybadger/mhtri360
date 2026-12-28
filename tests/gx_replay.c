/* Draws a picture that runtime/gx_record.c kept: gx_replay <quadro.bin> <folder> [x y]...
 * Leaves the pictures in the folder. With places, in pixels of 1280x720, each draw goes by itself, and those that change
 * the colour of one of them are told, with their state: which draw is what one sees there, and why.
 *   gcc -std=gnu17 -O1 -Wno-psabi -Iruntime -o gx_replay tests/gx_replay.c tests/alone.c \
 *       runtime/{gx_shader,gx_texture,gx_record,gx_icon,gpu_queue,gpu_gl}.c -lEGL -lGL -lm */
#define gpu_draw gpu_draw_seen
#define gpu_present gpu_present_seen
#include "../runtime/gx_fifo.c"
#undef gpu_draw
#undef gpu_present
#include "replay.h"
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glext.h>
#include <stdarg.h>
void audio_report(void) {}
void rt_profile_report(void) {}
#include "rt_memory.h"
uint8_t *rt_mem;
uint64_t rt_io_read(uint32_t a, int n) { (void)a; (void)n; abort(); }
void rt_io_write(uint32_t a, uint64_t v, int n) { (void)a; (void)v; (void)n; abort(); }
void rt_wrong_access(uint32_t a, int w) { (void)a; (void)w; abort(); }
void rt_log(const char *f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); }

static const char *folder;
static int places[16][2], place_count, picture;
static uint32_t number;
void gpu_draw(const GpuDraw *);
void gpu_present(uint32_t, float, int, int);
static uint32_t at(int i) { uint32_t p; glReadPixels(places[i][0], places[i][1], 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &p); return __builtin_bswap32(p); }

static void tell(const GpuDraw *q)
{
    printf("    %u indices, blend %u (%u, %u)%s, z %u func %u write %u, cull %u, writes %s%s; alpha test %u %u op %u, references %g %g; fog %u\n", q->index_count,
           q->blend, q->blend_src, q->blend_dst, q->subtract ? " subtracted" : "", q->z_test, q->z_func, q->z_write, q->cull, q->color_write ? "colour " : "",
           q->alpha_write ? "alpha" : "", pk.alpha_comp0, pk.alpha_comp1, pk.alpha_op, psc[PC_ALPHA][0], psc[PC_ALPHA][1], pk.fog);
    for (int i = 0; i < pk.stages; i++)
        printf("    stage %d: colour %06X alpha %06X, %s map %u coordinate %u, channel %u, constants %u %u, swaps %02X %02X\n", i, pk.stage[i].color, pk.stage[i].alpha,
               pk.stage[i].textured ? "with" : "without", pk.stage[i].map, pk.stage[i].coord, pk.stage[i].channel, pk.stage[i].konst_color, pk.stage[i].konst_alpha,
               pk.stage[i].ras_swap, pk.stage[i].tex_swap);
    for (int i = 0; i < 4; i++) printf("    register %d: %d %d %d %d, constant %d %d %d %d\n", i, tev_reg[i][0], tev_reg[i][1], tev_reg[i][2], tev_reg[i][3], tev_konst[i][0], tev_konst[i][1], tev_konst[i][2], tev_konst[i][3]);
    printf("    %u channels, control %04X %04X %04X %04X, ambient %08X %08X, material %08X %08X; attributes %X, outputs %X\n", xf[0x1009], xf[0x100E], xf[0x100F], xf[0x1010], xf[0x1011],
           xf[0x100A], xf[0x100B], xf[0x100C], xf[0x100D], vk.attributes, vk.outputs);
    for (int i = 0; i < 8; i++) if (q->tex_mask >> i & 1)
        printf("    map %d: %08X, %ux%u, format %u, mode %08X, copy kind %u\n", i, 0x80000000u | (map_reg(i, 0x14) & 0xFFFFFF) << 5, (map_reg(i, 8) & 0x3FF) + 1, (map_reg(i, 8) >> 10 & 0x3FF) + 1,
               map_reg(i, 8) >> 20 & 15, map_reg(i, 0), pk.map_kind[i]);
}
void gpu_draw_seen(const GpuDraw *q)
{
    uint32_t was[16];
    float depth[16], now;
    for (int i = 0; i < place_count; i++) { was[i] = at(i); glReadPixels(places[i][0], places[i][1], 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &depth[i]); }
    gpu_draw(q);
    for (int i = 0; i < place_count; i++) {
        uint32_t is = at(i);
        glReadPixels(places[i][0], places[i][1], 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &now);
        if (is == was[i] && now == depth[i]) continue;
        printf("picture %d, draw %u, at %d,%d: %08X to %08X, depth %g to %g\n", picture, number, places[i][0], places[i][1], was[i], is, depth[i], now);
        tell(q);
    }
    number++;
}
void gpu_present_seen(uint32_t argb, float z, int color, int depth)
{
    static uint8_t p[GPU_HEIGHT][GPU_WIDTH][4];
    char path[512];
    snprintf(path, sizeof path, "%s/quadro_%d.ppm", folder, picture++);
    glReadPixels(0, 0, GPU_WIDTH, GPU_HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, p);
    FILE *f = fopen(path, "wb");
    if (f) {
        fprintf(f, "P6 %d %d 255\n", GPU_WIDTH, GPU_HEIGHT);
        for (int y = 0; y < GPU_HEIGHT; y++) for (int x = 0; x < GPU_WIDTH; x++) fwrite(p[y][x], 1, 3, f);
        fclose(f);
    }
    printf("%s: %u draws\n", path, number);
    number = 0;
    gpu_present(argb, z, color, depth);
}

int main(int argc, char **argv)
{
    if (argc < 3) { printf("gx_replay <quadro.bin> <folder> [x y]...\n"); return 2; }
    folder = argv[2];
    for (int i = 3; i + 1 < argc && place_count < 16; i += 2, place_count++) { places[place_count][0] = atoi(argv[i]); places[place_count][1] = atoi(argv[i + 1]); }
    rt_mem = rt_reserve();
    tables();
    gpu_direct = 1;
    never_together = place_count != 0;
    if (!rt_mem || !start_jobs(0) || !gpu_init()) { printf("no OpenGL here\n"); return 77; }
    return !replay(argv[1]);
}
