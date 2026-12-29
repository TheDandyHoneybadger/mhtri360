/* What looks after the rest, from a thread of its own: the pad's motors, an end that leaves the console well, and a watch
 * for a game or a GPU that has stopped.
 *
 * The console's GPU takes commands from memory. If the title ends while one of its threads still writes them, the GPU
 * runs whatever is there, and then the whole console stops and has to be unplugged. So everything here that ends the
 * title goes through rt_end, which first has the GPU's and the speakers' threads stop.
 *
 * A GPU that hangs can't be had back, and the console's own menus need it: not even the power button does anything then.
 * After GPU_STOPPED seconds of that the log is told what was being drawn, and the console starts anew. */
#include "gx.h"
#include "rt_audio.h"
#include <pthread.h>
#include <stdio.h>
#include <time.h>
#ifdef MHTRI360_XENON
#include <xsdk/kernel.h>
#include <xsdk/thread.h>
#endif

#define LOAD(v) __atomic_load_n(&(v), __ATOMIC_ACQUIRE)
#define STORE(v, x) __atomic_store_n(&(v), (x), __ATOMIC_RELEASE)
enum { TICK_MS = 10, MOTOR_MS = 40, GPU_STOPPED = 15, GAME_STOPPED = 25, PICTURES_STOPPED = 90, TO_REPORT = 5, TO_END = 15 }; /* seconds, but the first two */

volatile int rt_motor;                       /* what the game wants */
static volatile int ending, reported;
static int gpu_gone;

static void rest(uint32_t ms) { struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000}; nanosleep(&t, NULL); }
static uint32_t now_ms(void) { return (uint32_t)(rt_time_base() / (TB_HZ / 1000)); }

#ifdef MHTRI360_XENON
/* xam.xex takes six arguments, though xsdk's kernel.h has three: with those the driver got whatever the last call left in
 * the other registers as its amplitude, frequency and offset, at each hit */
static void motors(int on)
{
    static INPUT_VIBRATION v;
    v = (INPUT_VIBRATION){on ? 40000 : 0, on ? 30000 : 0};
    uint32_t (*set)(uint32_t, uint32_t, const INPUT_VIBRATION *, uint32_t, uint32_t, uint32_t) = (void *)XamInputSetState;
    (void)set(0, 0, &v, 0, 0, 0);
}
static void (*send_smc)(const uint8_t *message, uint8_t *answer);
static void (*to_firmware)(uint32_t how);
static void find_reboot(void) /* while all is well */
{
    enum { TO_FIRMWARE = 0x28, SEND_SMC = 0x29 };
    HANDLE kernel = 0;
    void *p = NULL;
    if (XexGetModuleHandle("xboxkrnl.exe", &kernel)) return;
    if (XexGetProcedureAddress(kernel, SEND_SMC, &p) >= 0) send_smc = p;
    p = NULL;
    if (XexGetProcedureAddress(kernel, TO_FIRMWARE, &p) >= 0) to_firmware = p;
}
static _Noreturn void start_anew(void)
{
    static const uint8_t reboot[16] = {0x82, 0x04, 0x30}; /* the chip that has the power button; needs no GPU */
    if (send_smc) send_smc(reboot, NULL);
    rest(3000);
    if (to_firmware) to_firmware(1);
    for (;;) rest(1000);
}
#else
static void motors(int on) { (void)on; }
static void find_reboot(void) {}
static _Noreturn void start_anew(void) { fflush(NULL); _Exit(75); }
#endif

_Noreturn void rt_end(int status)
{
    if (__atomic_exchange_n(&ending, 1, __ATOMIC_ACQ_REL)) for (;;) rest(1000); /* another thread is at it */
    motors(0);
    for (int i = 0; i < 300 && rt_files_busy(); i++) rest(10); /* a save */
#ifdef MHTRI360_XENON
    audio_stop();
    if (!gpu_stop(4000)) {
        rt_log("[end] the GPU doesn't answer: the console starts anew\n");
        start_anew();
    }
    exit(status);
#else
    fflush(NULL);
    _Exit(status);                           /* the renderer is still drawing: nothing may be taken down under it */
#endif
}

static void *report(void *what) /* on its own: whoever stopped may have the log's lock */
{
    rt_log("[watch] %s\n", (const char *)what);
    gpu_report();
    rt_state_report();
    STORE(reported, 1);
    if (!gpu_gone) rt_end(74);
    return NULL;
}
static _Noreturn void give_up(const char *why)
{
    pthread_attr_t a;
    pthread_t id;
    motors(0);
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 256 * 1024);
    if (!pthread_create(&id, &a, report, (void *)why)) {
        pthread_detach(id);
        for (int i = 0; i < TO_REPORT * 100 && !LOAD(reported); i++) rest(10);
        if (!gpu_gone) rest(TO_END * 1000);  /* the title is gone before that */
    }
    start_anew();
}

/* Seconds for which a number has been the same */
typedef struct { uint32_t value, since; } Still;
static uint32_t still(Still *s, uint32_t value, uint32_t now, int may)
{
    if (value != s->value || !may) { s->value = value; s->since = now; }
    return (now - s->since) / 1000;
}

static void *watch(void *arg)
{
    Still gpu = {0}, game = {0}, picture = {0};
    int motor = 0;
    uint32_t moved = 0, scale = 1, before = now_ms();
    (void)arg;
#ifdef MHTRI360_XENON
    (void)xsdk_thread_move(1);
    (void)xsdk_thread_set_priority(XSDK_CURRENT_THREAD, 2, NULL); /* it hardly runs; and then it has to */
#else
    const char *fast = getenv("MHTRI360_WATCH"); /* tests: that many times sooner */
    if (fast && atoi(fast) > 0) scale = (uint32_t)atoi(fast);
#endif
    find_reboot();
    for (;;) {
        rest(TICK_MS);
        uint32_t now = now_ms(), pictures;
        if (LOAD(ending)) return NULL;
        int on = LOAD(rt_motor);
        if (on != motor && now - moved >= MOTOR_MS) { motors(on); motor = on; moved = now; }
        if (now - before > 2000) gpu.since = game.since = picture.since = now; /* all of it stood still, as under a debugger */
        before = now;
        if (gpu_emulated) continue;          /* nothing there needs to be unplugged */
        uint32_t steps, busy = gpu_steps(&steps, &pictures);
        uint32_t a = still(&gpu, steps, now, busy && pictures), b = still(&game, rt_retraces, now, pictures != 0), c = still(&picture, pictures, now, pictures != 0);
        if (a * scale >= GPU_STOPPED || LOAD(gpu_late) >= GPU_STOPPED) {
            gpu_gone = 1;
            give_up("the GPU has stopped; the console starts anew");
        }
        if (b * scale >= GAME_STOPPED) give_up("the game has stopped, and is ended");
        if (c * scale >= PICTURES_STOPPED) give_up("no picture for too long: the game is ended");
    }
}
void rt_watch_start(void)
{
    pthread_attr_t a;
    pthread_t id;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 128 * 1024);
    if (!pthread_create(&id, &a, watch, NULL)) pthread_detach(id);
}
