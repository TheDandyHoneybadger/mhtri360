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
static volatile u32 mails, last_mail, buffers;
static void dsp(u32 n, u32 ctx)
{
    (void)n; (void)ctx;
    DSP(0xA) = (u16)((DSP(0xA) & ~0x28) | 0x80);
    while (!(DSP(4) & 0x8000)) {}
    last_mail = (u32)DSP(4) << 16; last_mail |= DSP(6);
    mails++; wake(4);
}
static void audio(u32 n, u32 ctx) { (void)n; (void)ctx; DSP(0xA) = (u16)((DSP(0xA) & ~0xA0) | 8); buffers++; wake(5); }
static void send(u32 m) { DSP(0) = (u16)(m >> 16); DSP(2) = (u16)m; while (DSP(0) & 0x8000) {} }
STUB u32 __OSGetInterruptHandler(u32 n)
{
    return n == 24 ? (u32)retrace : n == 7 ? (u32)dsp : n == 5 ? (u32)audio : 0;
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
    send(0xBABE0080); send(0x80100000);
    wait_for(4);
    say_num("mixed ", last_mail - 0xDCD10000);
    t = now();
    DSP(0x36) = 0x8000 | 12;          /* 96 samples: 3 ms at 32 kHz */
    while (buffers < 21) wait_for(5);
    DSP(0x36) = 0;
    ms = (u32)((now() - t) / 60750);
    say(ms >= 55 && ms < 200 ? "audio\n" : "audio out of step\n");
    set_msr(k);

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
    say_num("none ", -(u32)IOS_Open("/tmp/none", 1));
    say_num("escape ", -(u32)IOS_Open("/../x", 1));
    say(retraces > 10 ? "retraces\n" : "too few retraces\n");
    say("end\n");
}
