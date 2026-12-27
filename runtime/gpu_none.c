/* A PC without OpenGL: the game runs, and nothing is drawn. */
#include "gx.h"

int gpu_init(void) { rt_log("[gpu] built without OpenGL\n"); return 0; }
GpuTexture *gpu_texture(int f, uint32_t w, uint32_t h, uint32_t l) { (void)f; (void)w; (void)h; (void)l; return NULL; }
void gpu_texture_level(GpuTexture *t, uint32_t l, const void *d, uint32_t r) { (void)t; (void)l; (void)d; (void)r; }
void gpu_texture_free(GpuTexture *t) { (void)t; }
GpuProgram *gpu_program(const uint32_t *v, uint32_t vn, const uint32_t *p, uint32_t pn, const GpuAttr *a, uint32_t n, uint32_t s)
{
    (void)v; (void)vn; (void)p; (void)pn; (void)a; (void)n; (void)s;
    return NULL;
}
volatile uint32_t *gpu_room(uint32_t words) { (void)words; return NULL; }
void gpu_draw(const GpuDraw *d) { (void)d; }
GpuTexture *gpu_copy_texture(uint32_t rows) { (void)rows; return NULL; }
void gpu_copy(GpuTexture *t, int x, int y, int w, int h) { (void)t; (void)x; (void)y; (void)w; (void)h; }
void gpu_present(uint32_t c, float d, int a, int z) { (void)c; (void)d; (void)a; (void)z; }
