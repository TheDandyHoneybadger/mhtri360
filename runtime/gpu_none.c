/* A PC without OpenGL: the game runs, and nothing is drawn. */
#include "gx.h"

const uint32_t dev_texture_bytes = 1, dev_program_bytes = 1;
int dev_init(void) { rt_log("[gpu] built without OpenGL\n"); return 0; }
volatile uint32_t *dev_memory(uint32_t bytes) { (void)bytes; return NULL; }
uint32_t dev_fence(void) { return 0; }
void dev_wait(uint32_t f) { (void)f; }
void dev_texture(GpuTexture *t, int f, uint32_t w, uint32_t h, uint32_t l) { (void)t; (void)f; (void)w; (void)h; (void)l; }
void dev_texture_level(GpuTexture *t, uint32_t l, const void *d, uint32_t r) { (void)t; (void)l; (void)d; (void)r; }
void dev_texture_free(GpuTexture *t) { (void)t; }
int dev_program(GpuProgram *g, const uint32_t *v, uint32_t vn, const uint32_t *p, uint32_t pn, const GpuAttr *a, uint32_t n, uint32_t s)
{
    (void)g; (void)v; (void)vn; (void)p; (void)pn; (void)a; (void)n; (void)s;
    return 0;
}
void dev_copy_texture(GpuTexture *t, uint32_t rows) { (void)t; (void)rows; }
void dev_draw(const GpuDraw *d) { (void)d; }
void dev_copy(GpuTexture *t, int x, int y, int w, int h) { (void)t; (void)x; (void)y; (void)w; (void)h; }
void dev_present(uint32_t c, float d, int a, int z) { (void)c; (void)d; (void)a; (void)z; }
void dev_report(void) {}
