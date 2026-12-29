/* Guest threads, interrupts and start-up.
 *
 * The SDK's scheduler runs as the game has it; what it can't do in C is change stacks. OSLoadContext is where it
 * leaves one thread for another, so each guest context that gets loaded has a host thread of its own, and exactly one
 * of them runs: a switch wakes the other and sleeps. OSSaveContext then has nothing to save, since a thread that is
 * loaded again goes on by returning from the OSLoadContext it left through, up to the caller the real one returns to.
 *
 * Interrupts are taken at polls (RT_LOOP), on the running thread and with a copy of its registers. */
#include "gx.h"
#include "rt_audio.h"
#include "rt_trap.h"
#include "funcs.h"
#include <pthread.h>
#include <semaphore.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef MHTRI360_XENON
#include <xsdk/thread.h>
#endif

void guest_OSDisableScheduler(Ctx *c);
void guest_OSEnableScheduler(Ctx *c);
void guest___OSReschedule(Ctx *c);
void guest___OSGetInterruptHandler(Ctx *c);
void guest_DecrementerExceptionCallback(Ctx *c);

/* What a guest thread's calls need here is several times what they need on the Wii, and a stack that runs over stops the
 * whole console, without a word in the log. So there is plenty, and calls are left out before its last part (rt_call, and
 * the functions that call themselves). */
#define HOST_STACK (2 * 1024 * 1024)
#define LAST_PART (256 * 1024)
#define MSR_EE 0x8000u
#define CURRENT_CONTEXT 0x800000D4u
#define CURRENT_THREAD 0x800000E4u

typedef struct Thread {
    struct Thread *next;
    uint32_t context;      /* the guest's OSContext; 0 for the first thread until it is saved */
    uint32_t interrupted;  /* the context an interrupt in progress on this thread will load to return */
    int ending;            /* its context was cleared: it isn't coming back */
    int stage;             /* where it was left */
    sem_t wake;
    char *stack_end;       /* where the last part of its stack starts */
    Ctx c;
} Thread;

static Thread *threads, *current;

static int stage;
static uint32_t stage_since, stage_ticks[STAGES];
int rt_stage(int now)
{
    uint32_t t = (uint32_t)rt_time_base();
    int before = stage;
    stage_ticks[before] += t - stage_since;
    stage_since = t;
    stage = now;
    return before;
}

static void unlink_thread(Thread *t)
{
    for (Thread **p = &threads; *p; p = &(*p)->next)
        if (*p == t) { *p = t->next; break; }
}

static Thread *find(uint32_t context)
{
    for (Thread *t = threads; t; t = t->next)
        if (t->context == context && !t->ending) return t;
    return NULL;
}

static Thread *new_thread(uint32_t context)
{
    Thread *t = calloc(1, sizeof *t);
    if (!t || sem_init(&t->wake, 0, 0)) { rt_log("[fault] no memory for a thread\n"); rt_end(72); }
    t->context = context;
    t->next = threads;
    return threads = t;
}

static void wait_turn(Thread *t)
{
    while (sem_wait(&t->wake)) {}
    if (t->ending) { /* its context was reused or cancelled while it slept */
        sem_destroy(&t->wake);
        free(t);
        pthread_exit(NULL);
    }
}

static void *thread_main(void *arg)
{
    Thread *t = arg;
    t->stack_end = (char *)__builtin_frame_address(0) - HOST_STACK + LAST_PART;
    wait_turn(t);
    rt_stack_end = t->stack_end;
    Ctx *c = &t->c;
    uint32_t k = t->context, pc = rt_r32(k + 0x198);
    for (int i = 0; i < 32; i++) {
        c->r[i] = rt_r32(k + 4 * i);
        c->f[i].u = rt_r64(k + 0x90 + 8 * i);
        c->ps1[i].u = rt_r64(k + 0x1C8 + 8 * i);
    }
    for (int i = 0; i < 8; i++) c->gqr[i] = rt_r32(k + 0x1A4 + 4 * i);
    rt_mtcrf(c, 255, rt_r32(k + 0x80));
    uint32_t ret = c->lr = rt_r32(k + 0x84);
    c->ctr = rt_r32(k + 0x88);
    rt_mtxer(c, rt_r32(k + 0x8C));
    c->msr = rt_r32(k + 0x19C);
    rt_call(c, pc);
    rt_call(c, ret); /* OSExitThread, which doesn't return */
    rt_fault(c, "a thread ran past its end", pc);
    rt_end(71);
}

static void forget(uint32_t context) /* the context starts anew, or is gone */
{
    Thread *t = find(context);
    if (!t) return;
    t->ending = 1;
    if (t != current) { unlink_thread(t); sem_post(&t->wake); }
}

static void switch_to(Thread *t)
{
    Thread *from = current;
    current = t;
    from->stage = rt_stage(t->stage);
    rt_running = &t->c;
    rt_stack_end = t->stack_end;
    if (from->ending) {
        unlink_thread(from);
        sem_post(&t->wake);
        sem_destroy(&from->wake);
        free(from);
        pthread_exit(NULL);
    }
    sem_post(&t->wake);
    wait_turn(from);
}

void hle_OSSaveContext(Ctx *c)
{
    if (!current->context) current->context = c->r[3];
    c->r[3] = 0;
}

void hle_OSLoadContext(Ctx *c)
{
    uint32_t k = c->r[3];
    if (!current->ending && (k == current->context || k == current->interrupted)) return;
    Thread *t = find(k);
    if (!t) {
        pthread_attr_t a;
        pthread_t id;
        t = new_thread(k);
        pthread_attr_init(&a);
        pthread_attr_setstacksize(&a, HOST_STACK);
        if (pthread_create(&id, &a, thread_main, t)) { rt_fault(c, "no host thread for a context", k); rt_end(72); }
        pthread_attr_destroy(&a);
        pthread_detach(id);
    }
    switch_to(t);
}

void hle_OSInitContext(Ctx *c) { forget(c->r[3]); orig_OSInitContext(c); }
void hle_OSClearContext(Ctx *c) { forget(c->r[3]); orig_OSClearContext(c); }

static void on_stack(Ctx *c, uint32_t pc, uint32_t sp)
{
    uint32_t old = c->r[1];
    c->r[1] = (sp & ~15u) - 16;
    rt_w32(c->r[1], 0);
    rt_call(c, pc);
    c->r[1] = old;
}
void hle_OSSwitchFiber(Ctx *c) { on_stack(c, c->r[3], c->r[4]); }
void hle_OSSwitchFiberEx(Ctx *c) { on_stack(c, c->r[7], c->r[8]); }

/* ---- interrupts ---- */
enum { CALLBACKS = 1024 };
static struct { uint32_t fn, a, b; } callbacks[CALLBACKS];
static unsigned cb_head, cb_tail;

void rt_call_back(uint32_t fn, uint32_t a, uint32_t b)
{
    if (!fn) return;
    if (cb_tail - cb_head == CALLBACKS) { static int told; if (!told++) rt_log("[wrong] too many callbacks wait: the newest are left out\n"); return; }
    callbacks[cb_tail % CALLBACKS].fn = fn;
    callbacks[cb_tail % CALLBACKS].a = a;
    callbacks[cb_tail++ % CALLBACKS].b = b;
}

int rt_call_waits(uint32_t fn)
{
    for (unsigned i = cb_head; i != cb_tail; i++) if (callbacks[i % CALLBACKS].fn == fn) return 1;
    return 0;
}

/* kind: a hardware interrupt's number, or one of these */
enum { DECREMENTER = -1, CALLBACK = -2 };
/* How many handlers are not over: one may turn the interrupts on, and others come inside it. The game's sound driver
 * does. No thread is switched meanwhile, so one count is for all of them. */
static int inside;

static void interrupt(Ctx *c, int kind)
{
    if (RT_DEEP(c)) return;                  /* it waits */
    Ctx saved = *c;
    Thread *self = current;
    uint32_t outer = self->interrupted, context = rt_r32(CURRENT_CONTEXT);
    /* With no current thread the scheduler is waiting for one to be ready. It looks again by itself after the
     * interrupt; switching from here would leave its wait half done. */
    int idle = !rt_r32(CURRENT_THREAD), was = rt_stage(kind == INT_DSP || kind == INT_AI_DMA ? STAGE_SOUND : STAGE_INTERRUPT);
    self->interrupted = context;
    c->msr &= ~MSR_EE;
    c->r[1] = (c->r[1] - 0x200) & ~15u;
    rt_w32(c->r[1], saved.r[1]);
    uint32_t handler = 0;
    if (kind >= 0) {
        c->r[3] = (uint32_t)kind;
        guest___OSGetInterruptHandler(c);
        handler = c->r[3];
    }
    guest_OSDisableScheduler(c);
    if (kind == DECREMENTER) {
        if (!idle) guest_OSEnableScheduler(c); /* it does the same around the alarm's handler, and reschedules */
        c->r[3] = 8;
        c->r[4] = context;
        inside += idle;                      /* otherwise it may go to another thread from in there */
        guest_DecrementerExceptionCallback(c);
        inside -= idle;
        if (idle) guest_OSEnableScheduler(c);
    } else {
        int sound = kind == INT_DSP || kind == INT_AI_DMA;
        inside++;
        rt_sound_inside += sound;
        if (kind == CALLBACK) {
            unsigned i = cb_head++ % CALLBACKS;
            c->r[3] = callbacks[i].a;
            c->r[4] = callbacks[i].b;
            rt_call(c, callbacks[i].fn);
        } else if (handler) {
            c->r[3] = (uint32_t)kind;
            c->r[4] = context;
            rt_call(c, handler);
        }
        inside--;
        rt_sound_inside -= sound;
        rt_w32(CURRENT_CONTEXT, context);
        guest_OSEnableScheduler(c);
        if (!idle) guest___OSReschedule(c);
    }
    (void)rt_stage(was);
    rt_w32(CURRENT_CONTEXT, context);
    self->interrupted = outer;
    *c = saved;
}

/* ---- where the time goes ----
 * A thread of the host looks every millisecond at where the running guest thread last called from. That is the function
 * that runs, or the one that it was called by when it calls nothing itself. */
static volatile int resting;
static struct { uint32_t at, times; } places[4096];
static uint32_t looks, rests;
static void *look(void *arg)
{
    (void)arg;
#ifdef MHTRI360_XENON
    (void)xsdk_thread_move(3); /* where the game's code isn't: beside it this would only run when it rests */
    (void)xsdk_thread_set_priority(XSDK_CURRENT_THREAD, 2, NULL);
#endif
    for (;;) {
        struct timespec t = {0, 1000000};
        nanosleep(&t, NULL);
        Ctx *c = rt_running;
        if (!c) continue;
        looks++;
        if (resting) { rests++; continue; }
        uint32_t at = c->lr;
        for (uint32_t i = 0, k = (at >> 2) * 2654435761u >> 20; i < 16; i++, k = (k + 1) & 4095)
            if (places[k].at == at || !places[k].times) { places[k].at = at; places[k].times++; break; }
    }
    return NULL;
}
void rt_profile_report(void)
{
    uint32_t n = looks;
    rt_stray();
    rt_trap_report();
    if (n < 100) return;
    rt_log("[slow] of %u looks, %u%% while nothing ran\n", (unsigned)n, (unsigned)(rests * 100 / n));
    for (int k = 0; k < 40; k++) {
        uint32_t best = 0;
        for (uint32_t i = 1; i < 4096; i++) if (places[i].times > places[best].times) best = i;
        if (places[best].times * 400 < n) break;
        uint32_t at = places[best].at, w = at - 4 >= 0x80000000u && rt_is_ram(at) ? rt_mem_word(at - 4) : 0;
        rt_log("[slow] %4.1f%% %s%s%s\n", (double)places[best].times * 100 / n, rt_name(at),
               w >> 26 == 18 ? ", last called " : "", w >> 26 == 18 ? rt_name(rt_branch_target(w, at - 4)) : "");
        places[best].times = 0;
    }
    memset(places, 0, sizeof places);
    looks = rests = 0;
}

/* Of the game's time for a picture, by what it was doing; without pictures only a start */
void rt_stage_report(uint32_t pictures)
{
    static const char *const names[STAGES] = {"the rest of it", "the game itself", "the models' joints", "their materials", "their view", "their drawing", "the rest of the drawing", "sound", "interrupts", "waiting"};
    static uint32_t before[STAGES];
    char line[400];
    int at = 0;
    for (int i = 0; i < STAGES; i++) {
        uint32_t now = stage_ticks[i];
        at += snprintf(line + at, sizeof line - (size_t)at, "%s%s %u", i ? ", " : "", names[i], (unsigned)((uint64_t)(now - before[i]) * 4 / 243 / (pictures ? pictures : 1)));
        before[i] = now;
    }
    if (pictures) rt_log("[time] of the game, us a picture: %s\n", line);
}

volatile uint32_t rt_idle_us, rt_renderer_wait_us;
void rt_poll(Ctx *c)
{
    rt_poll_count = RT_POLL_EVERY;
    if (!(c->msr & MSR_EE)) return;
    int any = 1;
    gx_publish();
    rt_pad_tick();
    rt_ios_tick();
    if (rt_dec_due()) interrupt(c, DECREMENTER);
    else if (cb_head != cb_tail) interrupt(c, CALLBACK);
    else if (rt_token_due()) interrupt(c, INT_PE_TOKEN);
    else if (gx_finished()) interrupt(c, INT_PE_FINISH);
    else if (rt_dsp_due()) interrupt(c, INT_DSP);
    else if (rt_ai_due()) interrupt(c, INT_AI_DMA);
    else if (rt_vi_due()) interrupt(c, INT_VI);
    else any = 0;
    /* Idle: leave the CPU to the host. Not in the middle of a handler: the sound driver's took a hundred such rests */
    if (!any && !inside && !rt_r32(CURRENT_THREAD) && rt_r32(CURRENT_CONTEXT)) {
        static uint32_t since;
        struct timespec t = {0, 200000};
        uint64_t from = rt_time_base();
        int behind = gx_busy(), was = rt_stage(STAGE_REST);
        resting = 1;
        if (behind) rt_rest(&since);         /* soon over */
        else { nanosleep(&t, NULL); since = 0; }
        resting = 0;
        (void)rt_stage(was);
        uint32_t us = (uint32_t)((rt_time_base() - from) * 4 / 243);
        rt_idle_us += us;
        if (behind) rt_renderer_wait_us += us;
        rt_poll_count = 0;
    }
}

/* ---- the rest of the SDK's low level ---- */
#define NOTHING(name) void hle_##name(Ctx *c) { (void)c; }
#define ZERO(name) void hle_##name(Ctx *c) { c->r[3] = 0; }
NOTHING(__OSLoadFPUContext) NOTHING(__OSSaveFPUContext) NOTHING(OSSaveFPUContext) NOTHING(OSSwitchFPUContext)
NOTHING(BATConfig) NOTHING(__OSInitMemoryProtection) NOTHING(__OSRestoreCodeExecOnMEM1) NOTHING(__OSCacheInit)
NOTHING(DCEnable) NOTHING(DCInvalidateRange) NOTHING(DCFlushRange) NOTHING(DCStoreRange) NOTHING(DCFlushRangeNoSync)
NOTHING(DCStoreRangeNoSync) NOTHING(ICInvalidateRange) NOTHING(ICFlashInvalidate) NOTHING(ICEnable)
NOTHING(LCQueueWait) ZERO(LCQueueLength)
NOTHING(__AIClockInit) NOTHING(__AI_SRC_INIT) NOTHING(__OSInitAudioSystem) NOTHING(__OSStopAudioSystem)
void hle___VISendI2CData(Ctx *c) { c->r[3] = 1; }
void hle_PPCHalt(Ctx *c) { rt_fault(c, "the game halted", c->lr); }

/* HID2's bits say that the locked cache is on: the movie decoder refuses to work without them */
void hle___LCEnable(Ctx *c)
{
    uint8_t *p = rt_cache_ptr(0xE0000000u, 0x4000);
    rt_mtspr(c, 920, rt_mfspr(c, 920) | 0x100F0000u);
    if (p) memset(p, 0, 0x4000);
}
void hle_LCEnable(Ctx *c) { hle___LCEnable(c); }
void hle_LCDisable(Ctx *c) { rt_mtspr(c, 920, rt_mfspr(c, 920) & ~0x10000000u); }

static uint8_t *block_ptr(uint32_t a, uint32_t n) { return rt_range(a, n) ? rt_ptr(a) : rt_cache_ptr(a, n); }
static void copy_blocks(Ctx *c) /* (to, from, 32-byte blocks; 0 is 128) */
{
    uint32_t n = c->r[5] ? c->r[5] * 32 : 4096;
    uint8_t *to = block_ptr(c->r[3], n), *from = block_ptr(c->r[4], n);
    if (to && from) { memmove(to, from, n); return; }
    for (uint32_t i = 0; i < n; i += 4) rt_w32(c->r[3] + i, rt_r32(c->r[4] + i));
}
void hle_LCLoadBlocks(Ctx *c) { copy_blocks(c); }
void hle_LCStoreBlocks(Ctx *c) { copy_blocks(c); }

static void print(uint32_t p, uint32_t n)
{
    while (n--) {
        char ch = (char)rt_r8(p++);
        putchar(ch == '\r' ? '\n' : ch);
    }
    fflush(stdout);
}
void hle___write_console(Ctx *c) { print(c->r[4], rt_r32(c->r[5])); c->r[3] = 0; }
void hle_WriteUARTN(Ctx *c) { print(c->r[3], c->r[4]); c->r[3] = 0; }

/* What every guest thread is doing: read while they run, so a snapshot may be a little torn */
void rt_state_report(void)
{
    gx_report();
    audio_report();
    rt_profile_report();
    rt_log("[state] %u retraces; the current thread is %08X\n", (unsigned)rt_retraces, rt_r32(CURRENT_THREAD));
    for (Thread *t = threads; t; t = t->next) {
        uint32_t k = t->context;
        rt_log("[state] thread %08X%s: state %u, priority %u, waits on %08X\n    %s\n", k, t == current ? " (running)" : "",
               k ? rt_r16(k + 0x2C8) : 0, k ? rt_r32(k + 0x2D0) : 0, k ? rt_r32(k + 0x2DC) : 0, rt_name(t->c.lr));
        rt_backtrace(t->c.r[1]);
    }
}

void hle_RSONotifyModuleLoaded(Ctx *c) { rt_module_loaded(c->r[3]); }

/* ---- start-up ---- */
static _Noreturn void quit(void)
{
    game_report();
    rt_end(0);
}

static void *first_thread(void *arg)
{
    Thread *t = arg;
    rt_stack_end = t->stack_end = (char *)__builtin_frame_address(0) - 2 * HOST_STACK + LAST_PART;
    t->c.r[1] = 0x816FFFF0u; /* the game sets its own stack at once */
    t->c.msr = 0x2032;       /* interrupts off, as the console's loader leaves them */
    rt_call(&t->c, rt_entry);
    rt_log("[boot] the game returned\n");
    quit();
}

int rt_boot(const char *dir, unsigned seconds)
{
    char path[512];
    pthread_attr_t a;
    pthread_t id;
    snprintf(path, sizeof path, "%s/image.bin", dir);
    rt_trap_start();
    if (!rt_init() || !rt_load_image(path)) { rt_log("[boot] can't read %s\n", path); return 1; }
    rt_log("[boot] the game's memory is at %08X\n", (unsigned)(uintptr_t)rt_mem);
    if (!rt_disc_open(dir)) return 1;
    rt_disc_boot_info();
    rt_nand_init();
    gx_start();
    rt_watch_start();
    rt_log("[boot] %u functions, entry %08X\n", (unsigned)rt_func_count, rt_entry);
    current = new_thread(0);
    rt_running = &current->c;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 2 * HOST_STACK);
    if (pthread_create(&id, &a, first_thread, current)) return 1;
    pthread_detach(id);
    if (!pthread_create(&id, NULL, look, NULL)) pthread_detach(id);
    for (unsigned s = 1;; s++) { /* reports go to the log early, and when a test ends */
        struct timespec t = {1, 0};
        nanosleep(&t, NULL);
        if (s == 30 || s == seconds) rt_state_report();
        if (s == seconds) quit();
    }
}
