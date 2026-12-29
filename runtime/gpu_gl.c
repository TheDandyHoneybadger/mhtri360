/* The same renderer on a PC, off screen, through OpenGL 4.5: to test it, and to see what the game draws. With
 * MHTRI360_SHOTS=<folder>, pictures go there as .bmp files: the first, then one every few seconds. */
#define GL_GLEXT_PROTOTYPES
#include "gx.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#ifndef EGL_PLATFORM_SURFACELESS_MESA
#define EGL_PLATFORM_SURFACELESS_MESA 0x31DD
#endif

struct GpuTexture { GLuint id; int format; uint32_t width, height; };
struct GpuProgram { GLuint id, vao; uint32_t stride; };
const uint32_t dev_texture_bytes = sizeof(GpuTexture), dev_program_bytes = sizeof(GpuProgram);
static GLuint fbo, color, depth, blocks[2], buffer;

int dev_init(void)
{
    EGLDisplay dpy = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
    const EGLint want[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_SURFACE_TYPE, 0, EGL_NONE};
    const EGLint version[] = {EGL_CONTEXT_MAJOR_VERSION, 4, EGL_CONTEXT_MINOR_VERSION, 5, EGL_NONE};
    EGLConfig config;
    EGLint n = 0;
    EGLContext c = EGL_NO_CONTEXT;
    if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, NULL, NULL) || !eglBindAPI(EGL_OPENGL_API) || !eglChooseConfig(dpy, want, &config, 1, &n) || !n ||
        (c = eglCreateContext(dpy, config, EGL_NO_CONTEXT, version)) == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, c)) {
        rt_log("[gpu] no OpenGL 4.5 here (%04X)\n", (unsigned)eglGetError());
        return 0;
    }
    rt_log("[gpu] %s, OpenGL %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    glCreateTextures(GL_TEXTURE_2D, 1, &color);
    glTextureStorage2D(color, 1, GL_RGBA8, GPU_WIDTH, GPU_ROWS);
    glCreateTextures(GL_TEXTURE_2D, 1, &depth);
    glTextureStorage2D(depth, 1, GL_DEPTH_COMPONENT24, GPU_WIDTH, GPU_ROWS);
    glCreateFramebuffers(1, &fbo);
    glNamedFramebufferTexture(fbo, GL_COLOR_ATTACHMENT0, color, 0);
    glNamedFramebufferTexture(fbo, GL_DEPTH_ATTACHMENT, depth, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glCreateBuffers(2, blocks);
    glCreateBuffers(1, &buffer);
    glNamedBufferData(blocks[0], VC_COUNT * 16, NULL, GL_STREAM_DRAW);
    glNamedBufferData(blocks[1], PC_COUNT * 16, NULL, GL_STREAM_DRAW);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, blocks[0]);
    glBindBufferBase(GL_UNIFORM_BUFFER, 1, blocks[1]);
    glClipControl(GL_UPPER_LEFT, GL_ZERO_TO_ONE); /* row 0 is the top, as on the console */
    glEnable(GL_SCISSOR_TEST);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    return 1;
}
volatile uint32_t *dev_memory(uint32_t bytes) { return malloc(bytes); }
uint32_t dev_fence(void) { return 0; } /* OpenGL copies what it is given */
void dev_wait(uint32_t f) { (void)f; }

void dev_texture(GpuTexture *t, int format, uint32_t width, uint32_t height, uint32_t levels)
{
    static const GLenum formats[] = {GL_RGBA8, GL_R8, GL_COMPRESSED_RGBA_S3TC_DXT1_EXT};
    t->format = format;
    t->width = width;
    t->height = height;
    glCreateTextures(GL_TEXTURE_2D, 1, &t->id);
    glTextureStorage2D(t->id, (GLsizei)levels, formats[format], (GLsizei)width, (GLsizei)height);
    if (format == GPU_R8) { const GLint r[4] = {GL_RED, GL_RED, GL_RED, GL_RED}; glTextureParameteriv(t->id, GL_TEXTURE_SWIZZLE_RGBA, r); }
}
void dev_texture_level(GpuTexture *t, uint32_t level, const void *data, uint32_t row_bytes)
{
    GLsizei w = t->width >> level ? (GLsizei)(t->width >> level) : 1, h = t->height >> level ? (GLsizei)(t->height >> level) : 1;
    if (t->format == GPU_DXT1)
        glCompressedTextureSubImage2D(t->id, (GLint)level, 0, 0, w, h, GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, (GLsizei)row_bytes * ((h + 3) / 4), data);
    else glTextureSubImage2D(t->id, (GLint)level, 0, 0, w, h, t->format == GPU_R8 ? GL_RED : GL_RGBA, GL_UNSIGNED_BYTE, data);
}
void dev_texture_free(GpuTexture *t) { glDeleteTextures(1, &t->id); }
void dev_copy_texture(GpuTexture *t, uint32_t rows) { dev_texture(t, GPU_RGBA8, GPU_WIDTH, rows, 1); }

static GLuint shader(GLenum kind, const uint32_t *words, uint32_t n)
{
    GLuint s = glCreateShader(kind);
    GLint ok = 0;
    char log[1024] = "";
    glShaderBinary(1, &s, GL_SHADER_BINARY_FORMAT_SPIR_V, words, (GLsizei)(n * 4));
    glSpecializeShader(s, "main", 0, NULL, NULL);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { glGetShaderInfoLog(s, sizeof log, NULL, log); rt_log("[gpu] a shader wasn't compiled: %s\n", log); }
    return ok ? s : 0;
}
int dev_program(GpuProgram *p, const uint32_t *vs, uint32_t vs_words, const uint32_t *ps, uint32_t ps_words, const GpuAttr *attrs, uint32_t count, uint32_t stride_words)
{
    GLuint v = shader(GL_VERTEX_SHADER, vs, vs_words), f = shader(GL_FRAGMENT_SHADER, ps, ps_words);
    GLint ok = 0;
    if (!v || !f) return 0;
    p->id = glCreateProgram();
    glAttachShader(p->id, v);
    glAttachShader(p->id, f);
    glLinkProgram(p->id);
    glGetProgramiv(p->id, GL_LINK_STATUS, &ok);
    if (!ok) { char log[1024] = ""; glGetProgramInfoLog(p->id, sizeof log, NULL, log); rt_log("[gpu] shaders weren't linked: %s\n", log); return 0; }
    glCreateVertexArrays(1, &p->vao);
    for (uint32_t i = 0; i < count; i++) {
        int f_ = attrs[i].format;
        glEnableVertexArrayAttrib(p->vao, attrs[i].location);
        glVertexArrayAttribFormat(p->vao, attrs[i].location, f_ == ATTR_FLOAT2 ? 2 : f_ == ATTR_FLOAT3 ? 3 : 4, f_ >= ATTR_COLOR ? GL_UNSIGNED_BYTE : GL_FLOAT,
                                  f_ == ATTR_COLOR, attrs[i].offset_words * 4u);
        glVertexArrayAttribBinding(p->vao, attrs[i].location, 0);
    }
    p->stride = stride_words * 4;            /* it is whole */
    return 1;
}

static GLenum factor(uint32_t f, int source, int opaque)
{
    static const GLenum of_source[] = {GL_ZERO, GL_ONE, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA};
    static const GLenum of_dest[] = {GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA};
    if (opaque && f >= 6) return f == 6 ? GL_ONE : GL_ZERO;
    return source ? of_source[f] : of_dest[f];
}
static void enable(GLenum what, int on) { if (on) glEnable(what); else glDisable(what); }

void dev_draw(const GpuDraw *d)
{
    static const GLenum funcs[] = {GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS};
    static const GLenum wraps[] = {GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT, GL_CLAMP_TO_EDGE};
    uint32_t bytes = (uint32_t)((const char *)d->indices - (const char *)d->vertices);
    if (!d->program->stride) return;
    glUseProgram(d->program->id);
    for (uint32_t i = 0, at = 0; i < d->run_count; at += d->runs[i++].n * 4u)
        glNamedBufferSubData(blocks[0], d->runs[i].at * 16, d->runs[i].n * 16, d->vs_const + at);
    glNamedBufferSubData(blocks[1], 0, d->ps_count * 16, d->ps_const);
    glNamedBufferData(buffer, bytes + d->index_count * 2, d->vertices, GL_STREAM_DRAW);
    glVertexArrayVertexBuffer(d->program->vao, 0, buffer, 0, (GLsizei)d->program->stride);
    glVertexArrayElementBuffer(d->program->vao, buffer);
    glBindVertexArray(d->program->vao);
    for (uint32_t i = 0; i < 8; i++) if (d->tex_mask >> i & 1) {
        GLuint t = d->tex[i].texture->id;
        GLint mag = d->tex[i].linear ? GL_LINEAR : GL_NEAREST;
        GLint min = !d->tex[i].mip ? (d->tex[i].min_linear ? GL_LINEAR : GL_NEAREST) : d->tex[i].mip == 2 ? (d->tex[i].min_linear ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_LINEAR)
                                                             : (d->tex[i].min_linear ? GL_LINEAR_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_NEAREST);
        glTextureParameteri(t, GL_TEXTURE_MAG_FILTER, mag);
        glTextureParameteri(t, GL_TEXTURE_MIN_FILTER, min);
        glTextureParameterf(t, GL_TEXTURE_MAX_ANISOTROPY, d->tex[i].mip && d->tex[i].min_linear ? 8 : 1);
        glTextureParameterf(t, GL_TEXTURE_LOD_BIAS, (float)d->tex[i].bias / 32);
        glTextureParameteri(t, GL_TEXTURE_BASE_LEVEL, d->tex[i].least); /* whole levels, as on the console */
        glTextureParameteri(t, GL_TEXTURE_WRAP_S, (GLint)wraps[d->tex[i].wrap_s]);
        glTextureParameteri(t, GL_TEXTURE_WRAP_T, (GLint)wraps[d->tex[i].wrap_t]);
        glBindTextureUnit(2 + i, t);
    }
    enable(GL_DEPTH_TEST, d->z_test);
    glDepthMask(d->z_write);
    glDepthFunc(funcs[d->z_func]);
    enable(GL_BLEND, d->blend);
    glBlendEquation(d->subtract ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD);
    if (d->subtract) glBlendFunc(GL_ONE, GL_ONE);
    else if (d->blend) glBlendFunc(factor(d->blend_src, 1, d->dst_alpha_one), factor(d->blend_dst, 0, d->dst_alpha_one));
    glColorMask(d->color_write, d->color_write, d->color_write, d->alpha_write);
    enable(GL_CULL_FACE, d->cull != 0);
    glFrontFace(GL_CW);
    glCullFace(d->cull == 2 ? GL_FRONT : GL_BACK);
    glViewportIndexedf(0, d->viewport[0], d->viewport[1], d->viewport[2], d->viewport[3]);
    glDepthRangef(d->viewport[4], d->viewport[5]);
    glScissor(d->scissor[0], d->scissor[1], d->scissor[2], d->scissor[3]);
    glDrawElements(d->primitive == 0 ? GL_TRIANGLES : d->primitive == 1 ? GL_LINES : GL_POINTS, (GLsizei)d->index_count, GL_UNSIGNED_SHORT, (const char *)0 + bytes);
}

void dev_copy(GpuTexture *to, int x, int y, int width, int height)
{
    glCopyImageSubData(color, GL_TEXTURE_2D, 0, x, y, 0, to->id, GL_TEXTURE_2D, 0, x, y, 0, width, height, 1);
}

static void save(const char *path) /* at half size */
{
    enum { W = GPU_WIDTH / 2, H = GPU_HEIGHT / 2 };
    static uint8_t from[GPU_HEIGHT][GPU_WIDTH][4], to[H][W][3];
    uint8_t head[54] = {'B', 'M', 0, 0, 0, 0, 0, 0, 0, 0, 54, 0, 0, 0, 40, 0, 0, 0, W & 255, W >> 8, 0, 0, H & 255, H >> 8, 0, 0, 1, 0, 24};
    FILE *f = fopen(path, "wb");
    if (!f) return;
    glReadPixels(0, 0, GPU_WIDTH, GPU_HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, from);
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) for (int k = 0; k < 3; k++)
        to[H - 1 - y][x][k] = (uint8_t)((from[2 * y][2 * x][2 - k] + from[2 * y][2 * x + 1][2 - k] + from[2 * y + 1][2 * x][2 - k] + from[2 * y + 1][2 * x + 1][2 - k] + 2) / 4);
    fwrite(head, 1, sizeof head, f);
    fwrite(to, 1, sizeof to, f);
    fclose(f);
}

void dev_present(uint32_t argb, float clear_depth, int clear_color, int clear_z)
{
    static uint32_t pictures;
    static time_t last;
    const char *dir = getenv("MHTRI360_SHOTS");
    pictures++;
    if (dir && (pictures == 1 || time(NULL) >= last + 3)) {
        char path[512];
        last = time(NULL);
        snprintf(path, sizeof path, "%s/quadro_%06u.bmp", dir, pictures);
        save(path);
    }
    const float c[4] = {(float)(argb >> 16 & 255) / 255, (float)(argb >> 8 & 255) / 255, (float)(argb & 255) / 255, (float)(argb >> 24) / 255};
    glColorMask(1, 1, 1, 1);
    glDepthMask(1);
    glScissor(0, 0, GPU_WIDTH, GPU_HEIGHT);
    if (clear_color) glClearNamedFramebufferfv(fbo, GL_COLOR, 0, c);
    if (clear_z) glClearNamedFramebufferfv(fbo, GL_DEPTH, 0, &clear_depth);
    GLenum e = glGetError();
    if (e) { static int said; if (said++ < 5) rt_log("[gpu] OpenGL error %04X\n", e); }
}
void dev_report(void) {}
