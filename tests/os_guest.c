/* A guest program for the system layer: a small scheduler of its own, with the names and the low-memory variables the
 * host relies on, then threads, sleeps, the decrementer, retraces, the disc and the NAND. Prints with __write_console. */
typedef unsigned u32; typedef int s32; typedef unsigned char u8; typedef unsigned short u16; typedef unsigned long long u64;
#define STUB __attribute__((noipa)) /* callers must not count on what the replaced bodies do */
#define CURCTX (*(u32 volatile *)0x800000D4)
#define CURTHREAD (*(struct Thread *volatile *)0x800000E4)
#define VI(o) (*(volatile u16 *)(0xCC002000 + (o)))

typedef struct { u32 gpr[32], cr, lr, ctr, xer; double fpr[32]; u32 pad[2], srr0, srr1; u16 mode, state; u32 gqr[8], pad2; double ps[32]; } Context;
typedef struct Thread { Context ctx; int ready, prio; u32 waiting; u32 tag; } Thread;
_Static_assert(__builtin_offsetof(Context, srr0) == 0x198 && __builtin_offsetof(Context, gqr) == 0x1A4
               && __builtin_offsetof(Context, ps) == 0x1C8, "the console's layout");

/* replaced by the host */
STUB u32 OSSaveContext(Context *c) { __asm__ volatile(""); return (u32)c; }
STUB void OSLoadContext(Context *c) { __asm__ volatile("" : : "r"(c)); }
STUB void OSInitContext(Context *c, u32 pc, u32 sp)
{
    for (u32 *p = (u32 *)c; p < (u32 *)(c + 1); p++) *p = 0;
    c->srr0 = pc; c->srr1 = 0x9032; c->gpr[1] = sp;
}
STUB void OSClearContext(Context *c) { c->mode = c->state = 0; }
STUB void __write_console(u32 h, const char *s, u32 *n, u32 idle) { __asm__ volatile("" : : "r"(h), "r"(s), "r"(n), "r"(idle)); }
#define IOS(name, ...) STUB s32 name(__VA_ARGS__) { __asm__ volatile("" : : : "memory"); return -99; }
IOS(IPCCltInit, void)
IOS(IOS_Open, const char *path, u32 mode)
IOS(IOS_Close, s32 fd)
IOS(IOS_Read, s32 fd, void *p, u32 n)
IOS(IOS_Write, s32 fd, const void *p, u32 n)
IOS(IOS_Ioctl, s32 fd, s32 cmd, void *in, u32 inlen, void *out, u32 outlen)
IOS(IOS_IoctlAsync, s32 fd, s32 cmd, void *in, u32 inlen, void *out, u32 outlen, void *cb, void *arg)

STUB void WPADInit(void) { __asm__ volatile("" : : : "memory"); }
IOS(WPADProbe, s32 chan, u32 *type)
IOS(WPADSetConnectCallback, s32 chan, void (*cb)(s32, s32))
IOS(WPADSetSamplingCallback, s32 chan, void (*cb)(s32))
IOS(WPADSetDataFormat, s32 chan, u32 format)
STUB void WPADSetAutoSamplingBuf(s32 chan, void *b, u32 n) { __asm__ volatile("" : : "r"(chan), "r"(b), "r"(n) : "memory"); }
IOS(WPADGetLatestIndexInBuf, s32 chan)

STUB void LCEnable(void) { __asm__ volatile("" : : : "memory"); }
STUB void LCDisable(void) { __asm__ volatile("" : : : "memory"); }
STUB void LCStoreBlocks(void *to, void *from, u32 n) { __asm__ volatile("" : : "r"(to), "r"(from), "r"(n) : "memory"); }
STUB void LCLoadBlocks(void *to, void *from, u32 n) { __asm__ volatile("" : : "r"(to), "r"(from), "r"(n) : "memory"); }
static u32 hid2(void) { u32 v; __asm__ volatile("mfspr %0,920" : "=r"(v)); return v; }

static void say(const char *s) { u32 n = 0; while (s[n]) n++; __write_console(1, s, &n, 0); }
static void say_num(const char *s, u32 v)
{
    char b[12]; int i = 11;
    say(s); b[i] = 0; b[--i] = '\n';
    do b[--i] = (char)('0' + v % 10); while (v /= 10);
    say(b + i);
}
static u32 msr(void) { u32 v; __asm__ volatile("mfmsr %0" : "=r"(v)); return v; }
static void set_msr(u32 v) { __asm__ volatile("mtmsr %0" : : "r"(v) : "memory"); }
static u32 off(void) { u32 v = msr(); set_msr(v & ~0x8000u); return v; }
static u64 now(void)
{
    u32 h, l, h2;
    do __asm__ volatile("mftbu %0\n mftb %1\n mftbu %2" : "=r"(h), "=r"(l), "=r"(h2)); while (h != h2);
    return (u64)h << 32 | l;
}

/* ---- scheduler ---- */
static Thread threads[4];
static volatile int locked;
static Context idle;
static volatile int ready_count;
static void enqueue(Thread *t) { if (!t->ready) { t->ready = 1; ready_count++; } }
static STUB void select_thread(void)
{
    Thread *cur = CURTHREAD, *best = 0;
    if (cur && !cur->waiting) enqueue(cur);
    if (cur && OSSaveContext(&cur->ctx)) return;
    CURTHREAD = 0;
    if (!ready_count) {
        CURCTX = (u32)&idle;
        do { set_msr(msr() | 0x8000); while (!ready_count) {} set_msr(msr() & ~0x8000u); } while (!ready_count);
    }
    for (int i = 0; i < 4; i++) if (threads[i].ready && (!best || threads[i].prio < best->prio)) best = &threads[i];
    best->ready = 0; ready_count--;
    CURTHREAD = best; CURCTX = (u32)&best->ctx;
    OSLoadContext(&best->ctx);
}
STUB void OSDisableScheduler(void) { locked++; }
STUB void OSEnableScheduler(void) { locked--; }
STUB void __OSReschedule(void)
{
    if (locked || !ready_count) return;
    for (int i = 0; i < 4; i++) if (threads[i].ready && threads[i].prio < CURTHREAD->prio) { select_thread(); return; }
}
static void wait_for(u32 what) { u32 m = off(); CURTHREAD->waiting = what; select_thread(); set_msr(m); }
static void wake(u32 what)
{
    for (int i = 0; i < 4; i++) if (threads[i].waiting == what) { threads[i].waiting = 0; enqueue(&threads[i]); }
}
STUB void exit_thread(void)
{
    off();
    OSClearContext(&CURTHREAD->ctx);
    CURTHREAD->waiting = ~0u;
    wake((u32)CURTHREAD);
    select_thread();
}
static __attribute__((noinline)) u32 deep(u32 n) { u32 v = n ? deep(n - 1) + 1 : 0; __asm__ volatile("" : "+r"(v)); return v; }
static u8 stacks[4][0x4000];
static void start(int i, void (*fn)(u32), u32 arg, int prio)
{
    Thread *t = &threads[i];
    OSInitContext(&t->ctx, (u32)fn, (u32)(stacks[i] + 0x3FF0));
    t->ctx.gpr[3] = arg; t->ctx.lr = (u32)exit_thread; t->prio = prio; t->waiting = 0; t->tag = arg;
    u32 m = off(); enqueue(t); set_msr(m);
}

/* ---- interrupts ---- */
static volatile u32 retraces, alarms;
static void retrace(u32 n, u32 ctx) { (void)ctx; if (n == 24) { VI(0x30) &= 0x7FFF; retraces++; wake(1); } }
#define DSP(o) (*(volatile u16 *)(0xCC005000 + (o)))
static volatile u32 mails, last_mail, buffers, list_done;
static void dsp(u32 n, u32 ctx)
{
    (void)n; (void)ctx;
    DSP(0xA) = (u16)((DSP(0xA) & ~0x28) | 0x80);
    while (!(DSP(4) & 0x8000)) {}
    last_mail = (u32)DSP(4) << 16; last_mail |= DSP(6);
    if (last_mail == 0xDCD10002) list_done = 1;
    mails++; wake(4);
}
static void send(u32 m) { DSP(0) = (u16)(m >> 16); DSP(2) = (u16)m; while (DSP(0) & 0x8000) {} }
/* As the SDK's handler and the game's sound driver: a block has the next one mixed, with the interrupts on for the
 * driver's own work. One that comes before it is over, or before the list is done, is lost: the block before is heard again */
static volatile u32 a_list, in_driver, lost, work_;
static void audio(u32 n, u32 ctx)
{
    (void)n; (void)ctx;
    DSP(0xA) = (u16)((DSP(0xA) & ~0xA0) | 8);
    buffers++;
    if (a_list && (in_driver || !list_done)) lost++;
    else if (a_list) {
        in_driver = 1; list_done = 0;
        send(0xBABE0000 | 32); send(a_list);
        set_msr(msr() | 0x8000);
        for (int i = 0; i < 2400; i++) work_ += (u32)i;
        set_msr(msr() & ~0x8000u);
        in_driver = 0;
    }
    wake(5);
}
#define FIFO8 (*(volatile u8 *)0xCC008000)
#define FIFO16 (*(volatile u16 *)0xCC008000)
#define FIFO32 (*(volatile u32 *)0xCC008000)
#define FIFOF (*(volatile float *)0xCC008000)
static volatile u32 finished, token;
static void graphics(u32 n, u32 ctx) { (void)ctx; if (n == 18) token = *(volatile u16 *)0xCC00100E; else finished++; wake(6); }
static void bp(u32 v) { FIFO8 = 0x61; FIFO32 = v; }
static void cp(u8 r, u32 v) { FIFO8 = 8; FIFO8 = r; FIFO32 = v; }
static void xf(u16 r, u32 v) { FIFO8 = 0x10; FIFO16 = 0; FIFO16 = r; FIFO32 = v; }
static void xff(u16 r, float v) { union { float f; u32 u; } x; x.f = v; xf(r, x.u); }
STUB void GXPeekARGB(u16 x, u16 y, u32 *color) { *color = *(volatile u32 *)(0xC8000000 | (u32)y << 12 | (u32)x << 2); }
STUB void GXPokeARGB(u16 x, u16 y, u32 color) { *(volatile u32 *)(0xC8000000 | (u32)y << 12 | (u32)x << 2) = color; }
static u32 greys, tail, made;
STUB void GXSetTexCopySrc(u32 x, u32 y, u32 w, u32 h) { tail = tail * 31 + x + y + w + h; }
STUB void GXSetTexCopyDst(u32 w, u32 h, u32 f, u32 half) { tail = tail * 31 + w + h + f + half; }
STUB void GXCopyTex(void *to, u32 clear) { tail = tail * 31 + (u32)to + clear; }
STUB void GXInvalidateTexAll(void) { tail++; }
STUB void GXDrawDone(void) { greys += 1000000; }
STUB u8 SCGetAspectRatio(void) { return 0; }
typedef struct { u32 pad[2], to, pad1; s32 times; short made_w, made_h; u32 shift; short w, h; u32 pad3[2], dark, bright; float dark_by, bright_by; u32 pad4; } Glare;
STUB void glare_filter_capture(Glare *g) /* the game's loop over the pixels, which the host has the GPU do */
{
    register u32 kept __asm__("r30") = 77; /* what the caller has there must come back */
    __asm__ volatile("" : "+r"(kept));
    GXDrawDone();
    __asm__ volatile("" : "+r"(kept));
    for (u16 y = 0; y < g->h * 2; y++)
        for (u16 x = 0; x < g->w * 2; x++) { u32 v = 0; GXPeekARGB(x, y, &v); greys++; GXPokeARGB(x, y, v); }
}
static u32 glares;
STUB void glare_filter_draw(u8 *enable) { glares = glares * 10 + *enable; } /* without brilho.txt it sees 0 */
typedef struct { u32 pad[2]; short w, h; u32 pad2; u8 pad3[2], slot, pad4; short uv[4]; u32 color, anim; } Sprite;
static Sprite table[420];                    /* the game's, which says where the guides' buttons are */
static u8 sheet[256 * 256] __attribute__((aligned(32)));
STUB void draw_sprite__FRC10_SPR_DATA_PC10_mh_ivec2_(const Sprite *s, const int *at) /* a part of a grey sheet */
{
    for (u32 i = 0; i < sizeof sheet; i++) sheet[i] = 0x40;
    for (u32 i = 0; i < 12; i++) xff((u16)(0xF0 + i), i % 5 == 0);
    xf(0x1018, 0x3CF3CF00u); xf(0x103F, 1); xf(0x1040, 5 << 7);
    bp(1 | 1 << 4); bp(0x28000040); bp(0xC008FFF8); bp(0xC108FFC0);
    bp(0x80000000); bp(0x84000000); bp(0x88000000 | 1 << 20 | 255 << 10 | 255); bp(0x94000000 | ((u32)sheet & 0x3FFFFFFF) >> 5); bp(0x300000FF); bp(0x310000FF);
    cp(0x50, 1 << 9); cp(0x60, 1); cp(0x70, 3 << 1 | 1 << 21 | 8 << 25 | 1 << 30);
    FIFO8 = 0x80; FIFO16 = 4;
    for (int i = 0; i < 4; i++) {
        int r = i == 1 || i == 2, b = i > 1;
        FIFO16 = (u16)(at[0] + (r ? s->w : 0)); FIFO16 = (u16)(at[1] + (b ? s->h : 0));
        FIFO8 = (u8)s->uv[r ? 2 : 0]; FIFO8 = (u8)s->uv[b ? 3 : 1];
    }
    xf(0x103F, 0); cp(0x60, 0);
}
static u8 options[36];
STUB u8 get_option_cfg__FUc(u8 i) { return options[i]; }
STUB u8 get_arena_cfg__FUcUc(u8 player, u8 i) { (void)player; return options[i]; }
STUB u8 ainpc_page_dpd_ready_ck(void) { return (u8)(get_option_cfg__FUc(4) + 1); } /* the lists' pointer asks how it moves */
static u32 strap_steps;                      /* the notice's: shown in 2 and 3, left in 4 once its count is past 20 */
static u32 windows;                          /* of the save's check: only what went wrong is shown */
STUB void save_msg_window_draw(s32 id, s32 flag) { (void)id; (void)flag; windows += 100; }
STUB void subTransSet__FUllPUl(u32 fn, s32 n, u32 *args) { (void)n; (void)args; windows += fn == 0x8005A648 ? 10 : 1; }
static volatile u32 answers;
static s32 save_di;
static u32 save_words[16] __attribute__((aligned(32)));
static void answer(u32 a, u32 b) { (void)a; (void)b; answers++; }
STUB void strap_task(u8 *task)
{
    if (task[8] == 5) {                      /* parts 0, 1, 3 at its last step, 4 and 5: two requests each; and 2, an error, the last */
        static u32 asked;
        save_msg_window_draw(0, 0);
        subTransSet__FUllPUl(0x8005A648, 1, 0);
        if (task[9] == 2) subTransSet__FUllPUl(0x80001234, 1, 0);
        if (task[9] == 3 && *(short *)(task + 12) > 0) { --*(short *)(task + 12); return; }
        if (task[9] == 2) return;
        if (asked == answers) { asked++; if (!save_di) save_di = IOS_Open("/dev/di", 0); IOS_IoctlAsync(save_di, 0x88, save_words, 32, save_words + 8, 32, answer, 0); return; }
        if (answers % 2) return;
        task[9] = task[9] == 1 ? 3 : task[9] == 5 ? 2 : (u8)(task[9] + 1);
        if (task[9] == 3) { task[10] = 10; *(short *)(task + 12) = 30000; }
        return;
    }
    strap_steps = strap_steps * 10 + task[8];
    if (task[8] == 4 ? ++*(short *)(task + 12) > 20 : task[8] < 5) task[8]++;
}
static u32 faces_drawn;                     /* a changed face is drawn once, and then again for a while */
STUB void face_draw(void) { volatile u8 *f = (volatile u8 *)0x806694E8; if (*f == 1 && f[0x13] && f[0x4B0]) { faces_drawn++; f[0x4B0] = 0; } }
STUB void face_tex_load(u8 sex, u32 face, u8 mode) { (void)sex; (void)face; (void)mode; *(volatile u8 *)0x806694E8 = 1; }
STUB void yure_step(void *owner, u8 player, s32 i, s32 kind) { (void)kind; u8 *r = (u8 *)owner + (player ? 0x674 : 0x590) + i * 0x90; r[3] = 1; *(volatile u32 *)(r + 0x3C) += 0x10; }
STUB u8 ck_option_cfg__FUc(u8 i) { return options[i]; }
STUB u8 ck_arena_cfg(u8 player, u8 i) { (void)player; return options[i]; }
STUB float sqrtf(float x) { static volatile float none; return x * none; } /* the host's is another */
STUB u32 option_cfg_eq_ck(u8 player, u8 i, u8 v) { (void)player; return get_option_cfg__FUc(i) == v ? 1 : 0; }

static void picture(void) /* the left half red, the right half green, by indexed 16-bit positions */
{
    static const u32 regs[] = {0x00000010, 0x4000000E, 0x41000018, 0x43000001, 0xF33F0000, 0x28000000, 0xC008FFFA, 0xC108FFD0, 0x5902ACAB, 0xF6000004, 0xF700000E, 0x49000000, 0x4A000000 | 455 << 10 | 639};
    static short corners[8][2] __attribute__((aligned(32))) = {{0, 0}, {320, 0}, {320, 456}, {0, 456}, {320, 0}, {640, 0}, {640, 456}, {320, 456}};
    for (u32 i = 0; i < sizeof regs / 4; i++) bp(regs[i]);
    bp(0x20000000 | 342 << 12 | 342); bp(0x21000000 | (342 + 639) << 12 | (342 + 455));
    for (int i = 0; i < 12; i++) xff((u16)i, i % 5 == 0);
    xff(0x101A, 320); xff(0x101B, -228); xff(0x101C, 16777215); xff(0x101D, 662); xff(0x101E, 570); xff(0x101F, 16777215);
    xff(0x1020, 2.f / 640); xff(0x1021, -1); xff(0x1022, -2.f / 456); xff(0x1023, 1); xff(0x1024, -.01f); xff(0x1025, -.5f); xf(0x1026, 1);
    xf(0x1018, 0); xf(0x1009, 1); xf(0x100E, 0x401); xf(0x1010, 0x401);
    cp(0x50, 2 << 9 | 1 << 13); cp(0x60, 0); cp(0x70, 3 << 1 | 1 << 13 | 5 << 14); cp(0xA0, (u32)corners & 0x3FFFFFFF); cp(0xB0, 4);
    FIFO8 = 0x80; FIFO16 = 8;
    for (int i = 0; i < 8; i++) { FIFO8 = (u8)i; FIFO32 = i < 4 ? 0xFF0000FF : 0x00FF00FF; }
    static Glare g = {.to = 5, .shift = 1, .w = 40, .h = 30, .dark = 100, .bright = 180, .dark_by = .5f, .bright_by = .25f};
    static u8 enable = 1;
    glare_filter_draw(&enable);
    glares = glares * 10 + enable;
    glare_filter_capture(&g);
    made = (u32)g.made_w * 1000 + g.made_h;
    static const Sprite sprites[2] = {{.w = 64, .h = 64, .slot = 8, .uv = {189, 52, 215, 78}}, {.w = 64, .h = 64, .slot = 8, .uv = {10, 20, 30, 40}}};
    table[0x33].slot = 8; table[0x33].uv[0] = 10; table[0x33].uv[1] = 20; table[0x33].uv[2] = 30; table[0x33].uv[3] = 40;
    *(volatile u32 *)0x80794B80 = (u32)table;
    static const int places[2][2] = {{400, 200}, {500, 200}};
    for (int i = 0; i < 2; i++) draw_sprite__FRC10_SPR_DATA_PC10_mh_ivec2_(&sprites[i], places[i]); /* the first is a button */
    bp(0x52000000 | 1 << 14 | 1 << 11);
}
static volatile u32 connected, samples;
static void connect_cb(s32 chan, s32 r) { if (!chan && !r) connected = 1; wake(7); }
static void sampling_cb(s32 chan) { (void)chan; samples++; wake(8); }
STUB u32 __OSGetInterruptHandler(u32 n)
{
    return n == 24 ? (u32)retrace : n == 7 ? (u32)dsp : n == 5 ? (u32)audio : n == 18 || n == 19 ? (u32)graphics : 0;
}
STUB void DecrementerExceptionCallback(u32 e, Context *ctx)
{
    (void)e;
    locked++; alarms++; wake(2); locked--;
    if (CURTHREAD) __OSReschedule();
    OSLoadContext(ctx);
}
static void sleep_ticks(u32 t) { u32 m = off(); __asm__ volatile("mtdec %0" : : "r"(t)); wait_for(2); set_msr(m); }

/* ---- the program ---- */
static volatile u32 log_[64], logged, spin_stop;
static void worker(u32 id) /* takes turns on retraces; its registers must survive the others */
{
    double x = id; u32 h = id;
    for (int i = 0; i < 5; i++) { wait_for(1); x = x * 1.5 + i; h = h * 31 + (u32)x; }
    log_[id] = h; logged++;
}
static void spinner(u32 id) { while (!spin_stop) {} log_[id] = 777; } /* never yields: only interrupts stop it */
static volatile u32 cb_result, cb_arg;
static void done(s32 r, void *arg) { cb_result = (u32)r; cb_arg = (u32)arg; wake(3); }

static u8 buf[0x2000] __attribute__((aligned(32)));
void guest_main(void)
{
    set_msr(msr() | 0x2000);
    threads[0].prio = 5; CURTHREAD = &threads[0]; CURCTX = (u32)&threads[0].ctx;
    IPCCltInit();
    say("start\n");
    VI(0x30) = 0x1001;
    set_msr(msr() | 0x8000);

    start(1, worker, 1, 3); start(2, worker, 2, 4);
    wait_for((u32)&threads[2]);
    say_num("workers ", logged); say_num("a ", log_[1]); say_num("b ", log_[2]);
    for (int round = 0; round < 20; round++) { start(1, worker, 1, 3); wait_for((u32)&threads[1]); if (round < 17) round++; }
    say_num("again ", log_[1]);

    u64 t = now();
    sleep_ticks(60750000 / 10);
    u32 ms = (u32)((now() - t) / 60750);
    say(ms >= 100 && ms < 400 ? "slept\n" : "slept badly\n");
    say_num("alarms ", alarms);

    start(3, spinner, 3, 9);          /* lower priority: runs while this thread sleeps, and is interrupted */
    sleep_ticks(60750000 / 50);
    spin_stop = 1;
    wait_for((u32)&threads[3]);
    say_num("spinner ", log_[3]);

    u32 k = off();                    /* the DSP starts a task, takes a command list; audio buffers go by */
    DSP(0xA) = 0x110;
    while (!(DSP(4) & 0x8000)) {}
    say(DSP(6) == 0xFEED ? "dsp\n" : "no dsp\n");
    send(0x80F3D001); send(0x30);
    wait_for(4);
    say_num("task ", last_mail - 0xDCD10000);
    static u16 voice_[0xA0] __attribute__((aligned(32))), list[32] __attribute__((aligned(32))), none[60] __attribute__((aligned(32)));
    static short wave[64] __attribute__((aligned(32)));
    static u32 surround[288] __attribute__((aligned(32)));
    static short out[192] __attribute__((aligned(32)));
    u32 from = ((u32)wave & 0x3FFFFFFF) / 2;
    for (int i = 0; i < 64; i++) wave[i] = (short)(i < 32 ? i * 600 : (64 - i) * 600);   /* a 500 Hz triangle, for ever */
    voice_[4] = 1; voice_[7] = 3; voice_[8] = 1; voice_[10] = 0x8000; voice_[12] = 0x4000; voice_[53] = 0x8000;
    voice_[55] = 1; voice_[56] = 0x0A; voice_[57] = voice_[61] = (u16)(from >> 16); voice_[58] = voice_[62] = (u16)from;
    voice_[59] = (u16)((from + 63) >> 16); voice_[60] = (u16)(from + 63); voice_[79] = 0x800; voice_[83] = 1;
    u32 l = 0;
#define ADDRESS(a) (list[l++] = (u16)((u32)(a) >> 16), list[l++] = (u16)(u32)(a))
    list[l++] = 0; ADDRESS(none); list[l++] = 1; ADDRESS(surround); list[l++] = 4; ADDRESS(voice_);
    list[l++] = 11; list[l++] = 0x8000; ADDRESS(surround); ADDRESS(out); list[l++] = 14;
    for (int i = 0; i < 2; i++) {
        send(0xBABE0000 | 32); send((u32)list);
        wait_for(4);
    }
    say_num("mixed ", last_mail - 0xDCD10000);
    int top = 0;
    for (int i = 1; i < 192; i += 2) if (out[i] > top) top = out[i];
    say_num("left ", (u32)top);
    for (top = 0, l = 0; l < 192; l += 2) if (out[l] > top) top = out[l];
    say_num("right ", (u32)top);
    DSP(0x30) = (u16)((u32)out >> 16); DSP(0x32) = (u16)(u32)out;
    t = now();
    DSP(0x36) = 0x8000 | 12;          /* 96 samples: 3 ms at 32 kHz */
    while (buffers < 21) wait_for(5);
    DSP(0x36) = 0;
    ms = (u32)((now() - t) / 60750);
    say(ms >= 55 && ms < 200 ? "audio\n" : "audio out of step\n");
    a_list = (u32)list; list_done = 1; buffers = 0;
    t = now();
    DSP(0x36) = 0x8000 | 12;
    while (buffers < 60) {            /* late now and then, by a few blocks, and resting between */
        u64 late = now();
        while (now() - late < 60750 * 12) {}
        for (u32 until = buffers + 10; buffers < until;) wait_for(5);
    }
    DSP(0x36) = 0;
    while (!list_done) wait_for(4);
    a_list = 0;
    ms = (u32)((now() - t) / 60750);
    say(ms >= 150 && ms < 400 ? "in step\n" : "out of step\n");
    say_num("lost ", lost);
    set_msr(k);

    k = off();
    *(volatile u16 *)0xCC00100A = 3;
    picture();
    bp(0x48001234); bp(0x47001234); bp(0x45000002);
    while (!finished || !token) wait_for(6);
    u32 copied = tail;
    say(token == 0x1234 ? "picture\n" : "wrong token\n");
    say_num("copied ", copied);
    say_num("size ", made);
    say_num("greys ", greys);
    say_num("wide ", SCGetAspectRatio());
    say_num("buttons ", get_option_cfg__FUc(7) * 10u + option_cfg_eq_ck(0, 7, 0)); /* the Classic's style 1, and it rumbles */
    say_num("arena ", get_arena_cfg__FUcUc(0, 7) * 100u + glares);
    say_num("style ", ck_option_cfg__FUc(7) * 1000u + ck_arena_cfg(0, 7) * 100u + option_cfg_eq_ck(0, 7, 1) * 10u + option_cfg_eq_ck(0, 7, 2));
    options[7] = 2;
    say_num("buttons ", get_option_cfg__FUc(7) * 10u + option_cfg_eq_ck(0, 7, 0) + get_option_cfg__FUc(6) + option_cfg_eq_ck(0, 7, 1));
    say_num("root ", (u32)(sqrtf(2.25f) * 1000 + sqrtf(1e10f)));
    say_num("pointer ", ainpc_page_dpd_ready_ck() * 10u + get_option_cfg__FUc(4));
    static u8 task[32] __attribute__((aligned(4)));
    while (task[8] < 5) strap_task(task);
    say_num("strap ", strap_steps);
    strap_task(task);                        /* the whole of the save's check, in one picture */
    say_num("save ", task[9] * 10000u + windows);
    strap_task(task);
    say_num("save ", task[9] * 10000u + windows);
    IOS_Close(save_di);
    volatile u8 *face = (volatile u8 *)0x806694E8;
    for (u32 i = 0; i < 0x4D0; i++) face[i] = 0;
    face[0] = face[0x13] = face[0x4B0] = 1;
    for (int i = 0; i < 200; i++) face_draw(); /* 1 and 15 more */
    face[0x4B0] = 1;
    face_draw();
    face_tex_load(0, 1, 0);                  /* other files: that one isn't drawn again */
    for (int i = 0; i < 200; i++) face_draw();
    static u32 body[0x2C8];                  /* a hunter's sixth chain: a speed, and then one that isn't a number */
    volatile u32 *chain = &body[(0x674 + 5 * 0x90) / 4];
    chain[0x3C / 4] = 0x3F800000;
    yure_step(body, 1, 5, 4);
    u32 hair = chain[0x3C / 4] == 0x3F800010 && ((volatile u8 *)chain)[3] == 1;
    chain[0x3C / 4] = 0x7FC00000;
    yure_step(body, 1, 5, 4);
    say_num("hair ", hair && !chain[0x3C / 4] && !((volatile u8 *)chain)[3]);
    say_num("faces ", (faces_drawn == 17) * 1000 + faces_drawn - 1);
    static u8 samples_[10][0x36] __attribute__((aligned(4)));
    u32 type = 0;
    WPADInit();
    WPADSetConnectCallback(0, connect_cb);
    WPADSetSamplingCallback(0, sampling_cb);
    say_num("no pad ", -(u32)WPADProbe(0, &type));
    while (!connected) wait_for(7);
    say_num("pad ", (u32)WPADProbe(0, &type)); say_num("kind ", type);
    WPADSetDataFormat(0, 8);
    WPADSetAutoSamplingBuf(0, samples_, 10);
    for (u32 n = samples; samples < n + 25;) wait_for(8);
    say(samples_[WPADGetLatestIndexInBuf(0)][0x28] == 2 && samples_[9][0x28] == 2 && !samples_[9][0x29] ? "samples\n" : "no samples\n");
    say_num("remote ", *(volatile u16 *)samples_[WPADGetLatestIndexInBuf(0)]);
    set_msr(k);

    LCEnable();                       /* the movie decoder's checks and its way out of the locked cache */
    u32 on = hid2() & 0x10000000;
    volatile u32 *lc = (volatile u32 *)0xE0000000;
    for (int i = 0; i < 1024; i++) lc[i] = (u32)i * 0x01010101;
    LCStoreBlocks(buf, (void *)0xE0000000, 0);
    LCLoadBlocks((void *)0xE0002000, buf + 32, 2);
    u32 same = lc[0x800] == 8 * 0x01010101 && lc[0x80F] == 23 * 0x01010101 && !lc[0x810];
    for (int i = 0; i < 1024; i++) same &= ((u32 *)buf)[i] == (u32)i * 0x01010101;
    LCDisable();
    say(on && same && !(hid2() & 0x10000000) ? "locked cache\n" : "no locked cache\n");

    volatile u32 *wrong = (volatile u32 *)0x4C000074; /* a bad pointer and a bad function are told, and passed over */
    *wrong = 1;
    say_num("wrong ", *wrong + ((u32 (*)(u32))0x80000004)(5));
    u32 null = *(volatile u32 *)(hid2() & 0x10000000);
    (void)null;
    u32 depth = deep(3000000);        /* far more calls than fit: those too deep are left out, and the rest return */
    say(depth > 1000 && depth < 3000000 && deep(1000) == 1000 ? "deep\n" : "not deep\n");

    s32 di = IOS_Open("/dev/di", 0);
    u32 cmd[8] = {0x71000000, 0x20, 0, 0}, sum = 0;
    cmd[2] = *(u32 *)0x80000038 ? ((u32 *)*(u32 *)0x80000038)[3 * 2 + 1] : 0; /* the file at entry 2 */
    cmd[1] = 0x1800;
    u32 m = off();
    IOS_IoctlAsync(di, 0x71, cmd, 32, buf, 0x1800, done, (void *)42);
    wait_for(3);
    set_msr(m);
    for (int i = 0; i < 0x1800; i++) sum = sum * 33 + buf[i];
    say_num("read ", cb_result); say_num("arg ", cb_arg); say_num("sum ", sum);
    say_num("bad read ", (u32)IOS_Ioctl(di, 0x71, cmd, 32, (void *)0x817FFFF0, 0x1800));
    cmd[1] = 0x20; cmd[2] = 0x460A0000;  /* past the end of the disc, as the SDK tries when it starts */
    say_num("past the end ", (u32)IOS_Ioctl(di, 0x8D, cmd, 32, buf, 0x20));
    IOS_Ioctl(di, 0xE0, cmd, 32, buf, 0x20);
    say_num("error ", *(u32 *)buf);
    IOS_Close(di);

    s32 hid = IOS_Open("/dev/usb/hid", 0); /* it starts, and nothing is ever plugged in */
    cb_result = 0;
    m = off();
    IOS_IoctlAsync(hid, 6, 0, 0, buf, 0x20, done, (void *)7);
    wait_for(3);
    set_msr(m);
    say_num("hid ", cb_result);
    IOS_Close(hid);

    s32 fs = IOS_Open("/dev/fs", 0);
    static u8 attr[80] __attribute__((aligned(32)));
    const char *name = "/tmp/save.bin";
    for (int i = 0; name[i]; i++) attr[6 + i] = (u8)name[i];
    say_num("create ", (u32)IOS_Ioctl(fs, 9, attr, 0x4C, 0, 0));
    say_num("exists ", -(u32)IOS_Ioctl(fs, 9, attr, 0x4C, 0, 0));
    s32 f = IOS_Open(name, 3);
    say_num("wrote ", (u32)IOS_Write(f, "monster", 8)); IOS_Close(f);
    f = IOS_Open(name, 1);
    say_num("got ", (u32)IOS_Read(f, buf, 100)); say((char *)buf); say("\n"); IOS_Close(f);
    static u8 names[128] __attribute__((aligned(32)));
    const char *kept = "/title/kept";
    for (int i = 0; name[i]; i++) names[i] = (u8)name[i];
    for (int i = 0; kept[i]; i++) names[64 + i] = (u8)kept[i];
    say_num("moved ", (u32)IOS_Ioctl(fs, 8, names, 128, 0, 0)); /* as a save is finished */
    IOS_Ioctl(fs, 9, attr, 0x4C, 0, 0);     /* and saved again, over the last one */
    f = IOS_Open(name, 3); IOS_Write(f, "hunter!", 8); IOS_Close(f);
    say_num("again ", (u32)IOS_Ioctl(fs, 8, names, 128, 0, 0));
    f = IOS_Open(kept, 1);
    buf[0] = 0;
    say_num("kept ", (u32)IOS_Read(f, buf, 100)); say((char *)buf); say("\n"); IOS_Close(f);
    say_num("none ", -(u32)IOS_Open("/tmp/none", 1));
    say_num("escape ", -(u32)IOS_Open("/../x", 1));
    say(retraces > 10 ? "retraces\n" : "too few retraces\n");
    say("end\n");
}
