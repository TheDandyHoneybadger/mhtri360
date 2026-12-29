/* What looks after the rest, from a thread of its own: the pad's motors, an end that leaves the console well, and a look
 * at whether the game goes on.
 *
 * The console's GPU takes commands from memory. If the title ends while one of its threads still writes them, the GPU
 * runs whatever is there, and then the whole console stops and has to be unplugged. So everything here that ends the
 * title goes through rt_end, which first has the GPU's and the speakers' threads stop.
 *
 * A game that has stopped isn't ended, and the console never starts anew because of one: the log is told what it was
 * at, once, and it may go on when it can. A GPU that has stopped is seen to by the thread that uses it (recover in
 * gpu_xenos.c). */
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
enum { TICK_MS = 10, MOTOR_MS = 40, GAME_STOPPED = 20, GPU_LEAVES = 4000 }; /* GAME_STOPPED: seconds */

volatile int rt_motor;                       /* what the game wants */
static volatile int ending;
volatile uint32_t rt_stops;                  /* how often the game had stopped */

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
#else
static void motors(int on) { (void)on; }
#endif

_Noreturn void rt_end(int status)
{
    if (__atomic_exchange_n(&ending, 1, __ATOMIC_ACQ_REL)) for (;;) rest(1000); /* another thread is at it */
    motors(0);
    for (int i = 0; i < 300 && rt_files_busy(); i++) rest(10); /* a save */
#ifdef MHTRI360_XENON
    audio_stop();
    if (!gpu_stop(GPU_LEAVES)) rt_log("[end] the GPU's thread is still at work\n");
    exit(status);
#else
    fflush(NULL);
    _Exit(status);                           /* the renderer is still drawing: nothing may be taken down under it */
#endif
}

static void *report(void *arg) /* on its own: whoever stopped may have the log's lock */
{
    (void)arg;
    rt_log("[watch] the game has stood still for %u seconds\n", (unsigned)GAME_STOPPED);
    gpu_report();
    rt_state_report();
    return NULL;
}
static void start(void *(*what)(void *), uint32_t stack)
{
    pthread_attr_t a;
    pthread_t id;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, stack);
    if (!pthread_create(&id, &a, what, NULL)) pthread_detach(id);
}

static void *watch(void *arg)
{
    int motor = 0, told = 0;
    uint32_t moved = 0, scale = 1, before = now_ms(), since = before, retraces = 0;
    (void)arg;
#ifdef MHTRI360_XENON
    (void)xsdk_thread_move(1);
    (void)xsdk_thread_set_priority(XSDK_CURRENT_THREAD, 2, NULL); /* it hardly runs; and then it has to */
#else
    const char *fast = getenv("MHTRI360_WATCH"); /* tests: that many times sooner */
    if (fast && atoi(fast) > 0) scale = (uint32_t)atoi(fast);
#endif
    while (!LOAD(ending)) {
        rest(TICK_MS);
        uint32_t now = now_ms(), steps, pictures;
        int on = LOAD(rt_motor) && !told;    /* they aren't to go on in a game that stands still */
        if (on != motor && now - moved >= MOTOR_MS) { motors(on); motor = on; moved = now; }
        (void)gpu_steps(&steps, &pictures);
        if (rt_retraces != retraces || !pictures || now - before > 2000) { /* the last: all of it stood still, as under a debugger */
            if (told) rt_log("[watch] the game goes on\n");
            retraces = rt_retraces;
            since = now;
            told = 0;
        } else if (!told && (now - since) / 1000 * scale >= GAME_STOPPED) {
            told = 1;
            if (rt_stops++ < 3) start(report, 256 * 1024);
        }
        before = now;
    }
    return NULL;
}
void rt_watch_start(void) { start(watch, 256 * 1024); }
