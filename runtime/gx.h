/* The Wii's graphics: the command stream (gx_fifo.c), its state turned into shaders (gx_shader.c) and textures
 * (gx_texture.c), and draws given to a GPU (gpu_xenos.c on the console, gpu_gl.c on a PC, gpu_none.c without one). */
#pragma once
#include "rt_sys.h"

/* ---- the GPU ----
 * One colour target of GPU_WIDTH by GPU_ROWS with 24-bit depth, which the Wii's 640x528 frame buffer is stretched over;
 * its top GPU_HEIGHT rows are the picture. */
enum { GPU_WIDTH = 1280, GPU_HEIGHT = 720, GPU_ROWS = 864 };

typedef struct GpuTexture GpuTexture;
typedef struct GpuProgram GpuProgram;
enum { GPU_RGBA8, GPU_R8, GPU_DXT1 };   /* bytes R, G, B, A; one byte, read as all four; the Wii's CMPR as DXT1 */

/* Attributes by shader location: see gx_shader.c */
enum { ATTR_FLOAT2, ATTR_FLOAT3, ATTR_COLOR, ATTR_BYTES }; /* ATTR_COLOR: 0 to 1, ATTR_BYTES: 0 to 255; first the low byte */
typedef struct { uint8_t location, format, offset_words; } GpuAttr;

enum { GPU_BLEND_OFF = 0xFF };
typedef struct {
    GpuProgram *program;
    const float *vs_const, *ps_const;               /* vec4s: all of them for gpu_draw, the runs one after another for dev_draw */
    uint32_t run_count, ps_count;
    struct { uint8_t at, n; } runs[24];             /* the vertex shader's that it reads; the pixel shader's are the first */
    struct {
        GpuTexture *texture;
        uint8_t wrap_s, wrap_t, linear, mip;        /* wrap: 0 clamp, 1 repeat, 2 mirror; linear: near by; mip: 2 between two levels */
        uint8_t min_linear, least;                  /* as it gets smaller; the finest level there may be */
        int8_t bias;                                /* added to the level, in 1/32 */
    } tex[8];
    uint32_t tex_mask;
    uint8_t z_test, z_write, z_func;                /* 0 never, 1 <, 2 ==, 3 <=, 4 >, 5 !=, 6 >=, 7 always */
    uint8_t blend, blend_src, blend_dst, subtract;  /* the GX factors, 0 to 7; destination alpha is what was written */
    uint8_t color_write, alpha_write, dst_alpha_one;
    uint8_t cull;                                   /* 1 back faces, 2 front ones; clockwise on the screen is front */
    float viewport[6];                              /* x, y, width, height in target pixels; nearest and farthest depth */
    int scissor[4];                                 /* x, y, width, height */
    uint8_t primitive;                              /* 0 triangles, 1 lines, 2 points */
    const void *vertices, *indices;                 /* from gpu_room */
    const volatile uint32_t *wait;                  /* unless NULL, they are written once this is wait_for or more */
    uint32_t wait_for;
    uint32_t vertex_bytes, index_count;
} GpuDraw;

/* What the renderer calls; gpu_queue.c does it all later, in order, on the GPU's thread */
int gpu_init(void);
GpuTexture *gpu_texture(int format, uint32_t width, uint32_t height, uint32_t levels);
void gpu_texture_level(GpuTexture *t, uint32_t level, const void *data, uint32_t row_bytes, uint32_t bytes); /* rows of texels or blocks */
void gpu_texture_free(GpuTexture *t);               /* once the GPU is done with it */
GpuProgram *gpu_program(const uint32_t *vs, uint32_t vs_words, const uint32_t *ps, uint32_t ps_words,
                        const GpuAttr *attrs, uint32_t count, uint32_t stride_words);
/* Room for a draw's 32-bit words, written once each and in order; good until the draw */
volatile uint32_t *gpu_room(uint32_t words);
void gpu_draw(const GpuDraw *d);
GpuTexture *gpu_copy_texture(uint32_t rows);        /* GPU_WIDTH wide, for gpu_copy */
void gpu_copy(GpuTexture *to, int x, int y, int width, int height); /* the target's rectangle to the same texels */
void gpu_present(uint32_t clear_argb, float clear_depth, int clear_color, int clear_z); /* shows the picture */
/* Since the start, each in us but the last three. The GPU's own time is measured by its own clock, where there is one:
 * a picture's is from its first command to its last pixel, and late is how long after the last command was given that was.
 * With a GPU that waits for the CPU late is next to nothing; with one that is behind it is most of a picture. */
typedef struct {
    uint32_t busy, showing, vertices, making;        /* the GPU's thread but for its rests; of it waiting for the GPU, for vertices, and making textures and shaders */
    uint32_t gpu, late, timed, words;                /* timed: in how many pictures; words: of commands to the GPU */
} GpuTimes;
void gpu_times(GpuTimes *t);
extern GpuTimes gpu_spent;                          /* the GPU's thread's */
uint32_t gpu_failures(void);                        /* shaders that couldn't be made */
extern volatile uint32_t gpu_textures_refused;      /* there was no room for them */
extern volatile uint32_t gpu_texture_pages;         /* of 4 KB, in use */
extern int gpu_direct;
/* For rt_watch.c. The commands done so far and the pictures shown; whether more are waiting */
int gpu_steps(uint32_t *steps, uint32_t *shown);
extern volatile int gpu_emulated;                   /* an emulator: its GPU may well be late, making its own shaders */
extern volatile int gpu_stopping;                   /* the GPU's thread is to leave whatever it waits for */
int gpu_stop(uint32_t ms);                          /* no command goes to the GPU after this, unless it returns 0 */
void gpu_report(void);                              /* what the GPU was doing */

/* What each GPU does. The structures are the queue's to make, all zeroes; one that couldn't be filled draws nothing */
extern const uint32_t dev_texture_bytes, dev_program_bytes;
int dev_init(void);
volatile uint32_t *dev_memory(uint32_t bytes);      /* for gpu_room */
uint32_t dev_fence(void);
void dev_wait(uint32_t fence);                      /* until the GPU is done with what came before it */
void dev_texture(GpuTexture *t, int format, uint32_t width, uint32_t height, uint32_t levels);
void dev_texture_level(GpuTexture *t, uint32_t level, const void *data, uint32_t row_bytes);
void dev_texture_free(GpuTexture *t);
int dev_program(GpuProgram *p, const uint32_t *vs, uint32_t vs_words, const uint32_t *ps, uint32_t ps_words,
                 const GpuAttr *attrs, uint32_t count, uint32_t stride_words);
void dev_copy_texture(GpuTexture *t, uint32_t rows);
void dev_draw(const GpuDraw *d);
void dev_copy(GpuTexture *to, int x, int y, int width, int height);
void dev_present(uint32_t clear_argb, float clear_depth, int clear_color, int clear_z);
void dev_report(void);

/* ---- shaders from the Wii's state ----
 * Equal keys give equal shaders; whoever fills one starts from zeroes and leaves what doesn't matter at zero. */
typedef struct {
    uint8_t stages, ind_stages;
    uint8_t alpha_comp0, alpha_comp1, alpha_op;      /* comparisons as in GpuDraw; 0 and, 1 or, 2 xor, 3 xnor */
    uint8_t fog, fog_ortho;                          /* the GX fog function, 0 for none */
    uint8_t dst_alpha;                               /* write the constant alpha */
    uint8_t wide;                                    /* TEV registers that start outside 0 to 255, a bit each */
    uint8_t divide;                                  /* texture coordinates with a third component, a bit each */
    uint8_t map_kind[8];                             /* COPY_* for a texture copied from the frame buffer */
    uint8_t ind_map[4], ind_coord[4];
    struct {
        uint32_t color, alpha;                       /* BP 0xC0 + 2n and 0xC1 + 2n, their low 24 bits */
        uint32_t indirect;                           /* BP 0x10 + n */
        uint8_t map, coord, textured, channel;
        uint8_t konst_color, konst_alpha, ras_swap, tex_swap; /* a swap: two bits a component, red lowest */
    } stage[16];
} GxPixelKey;
/* What reading such a texture gives, from the copy's red, green, blue and alpha */
enum { COPY_NONE, COPY_RGBA, COPY_RGB, COPY_LUMA, COPY_LUMA_ALPHA, COPY_RED, COPY_ALPHA, COPY_GREEN, COPY_BLUE, COPY_RED_ALPHA, COPY_RED_GREEN, COPY_GREEN_BLUE,
       COPY_GLARE /* the game's glow: see gx_fifo.c */ };

enum { /* outputs of the vertex shader that the pixel shader reads, by location */
    OUT_COLOR0 = 1, OUT_COLOR1 = 2, OUT_COORD0 = 4, OUT_FOG = 1 << 10
};
enum { /* attributes of a vertex, in their order in memory; the position is always first */
    HAS_NORMAL = 1, HAS_COLOR0 = 2, HAS_COLOR1 = 4, HAS_COORD0 = 8, /* to coordinate 7 */
    HAS_INDEX0 = 1 << 11,                           /* matrix rows: position, coordinates 0-2; then 3-6; then 7 */
    HAS_INDEX1 = 1 << 12, HAS_INDEX2 = 1 << 13
};
typedef struct {
    uint32_t outputs, attributes;
    uint16_t channel[4];                             /* XF 0x100E-0x1011: colours 0 and 1, alphas 0 and 1 */
    uint8_t channels, dual;                          /* how many; whether post-transform matrices are on */
    uint8_t position_index;                          /* the position's matrix is the vertex's */
    struct { uint8_t type, source, projective, stq, normalize, index; } gen[8];
} GxVertexKey;

enum { /* the vertex shader's constants, in vec4s */
    VC_PROJECTION = 0, VC_POSITION = 4, VC_NORMAL = 7, VC_TEXTURE = 10, VC_POST = 34, VC_AMBIENT = 58, VC_MATERIAL = 60,
    VC_LIGHTS = 62, VC_UNLIT = VC_LIGHTS, VC_ROWS = 102, VC_NORMAL_ROWS = 166, VC_COUNT = 198
};
enum { /* the pixel shader's */
    PC_REGISTERS = 0, PC_KONST = 4,
    PC_ALPHA = 8,        /* references, the constant alpha */
    PC_FOG = 9, PC_FOG_COLOR = 10, PC_DEPTH = 11,
    PC_STAGE = 12,       /* a texture coordinate's scale and offset */
    PC_SIZE = 28,        /* with an indirect offset: 1 / the texture's size, and the coordinate's scale in texels */
    PC_INDIRECT = 44,    /* three matrices of two rows; w is the scale */
    PC_IND_STAGE = 50, PC_COUNT = 54
};
typedef struct { uint32_t words[24000], count; int overflow; } GxSpirv;
uint32_t gx_pixel_reads(const GxPixelKey *k);    /* the OUT_* it needs, for the vertex shader's key */
void gx_pixel_shader(const GxPixelKey *k, GxSpirv *out);
void gx_vertex_shader(const GxVertexKey *k, GxSpirv *out);
uint32_t gx_vertex_layout(uint32_t attributes, GpuAttr attrs[15], uint32_t *count); /* the stride in words */

/* ---- textures ---- */
typedef struct {
    uint32_t addr, width, height, format, levels;
    const uint8_t *palette;
    uint32_t palette_format;
} GxTexture;
typedef struct { GpuTexture *texture; uint8_t kind; float scale[2], offset[2]; } GxTextureUse;
int gx_texture(const GxTexture *t, GxTextureUse *use);
void gx_texture_copied(uint32_t addr, uint32_t bytes, GpuTexture *t, uint8_t kind, const float rect[4]); /* rect: scale, offset */
GpuTexture *gx_texture_copy_target(uint32_t addr, uint32_t rows);
void gx_texture_frame(void);
void gx_texture_changed(void);
void gx_palettes_changed(void);
void gx_texture_part(const GxTexture *t, const uint32_t what[3]); /* in the log, as characters */
void gx_texture_sheet(const GxTexture *t, uint32_t slot); /* keeps a picture of it, for whoever looks for the buttons in it */

/* gx_icon.c */
enum { ICON_NONE, ICON_A, ICON_B, ICON_X, ICON_Y, ICON_START, ICON_BACK, ICON_LB, ICON_RB, ICON_LT, ICON_RT, ICON_DPAD, ICON_CLICK, ICON_COUNT };
GpuTexture *gx_icon(int icon);

/* game.c */
void game_report(void);           /* the game says that its textures' bytes may be new */
uint32_t gx_texture_bytes(uint32_t format, uint32_t width, uint32_t height);
int gx_texture_decode(uint32_t format, uint32_t width, uint32_t height, const uint8_t *from, const uint8_t *palette,
                      uint32_t palette_format, uint8_t *to); /* gives GPU_* */

/* ---- the command stream ---- */
void gx_start(void);
void gx_send(void);                      /* to the GPU with what is held for more to join it: a texture of it may change */
void gx_write(uint64_t v, int size);     /* to the FIFO, from the game's thread */
void gx_publish(void);                   /* lets the renderer see what was written so far */
int gx_busy(void);                       /* the renderer has something to do */
int gx_finished(void);                   /* takes the end-of-frame interrupt */
int gx_token(uint16_t *token);           /* takes the token interrupt, and its value */
void gx_report(void);
void audio_report(void);                 /* rt_audio.c */

/* gx_record.c */
extern int gx_recording;
void gx_record_ask(void);                /* from any thread */
int gx_record_wanted(void);
int gx_record_begin(void);
void gx_record_part(int kind, uint32_t addr, const void *data, uint32_t bytes);
void gx_record_memory(uint32_t addr, uint32_t bytes); /* that a draw needs */
void gx_record_again(void);
void gx_record_end(void);
