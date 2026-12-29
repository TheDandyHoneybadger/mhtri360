/* Sound around the mixer: a thread that runs the DSP's command lists, and the way out. On the console the game's 32 kHz
 * goes to the speakers at 48 kHz from a thread of its own; on a PC MHTRI360_SHOTS=<folder> keeps the first minute of
 * sound there in som.wav. */
#include "rt_audio.h"
#include <pthread.h>
#include <stdio.h>
#include <time.h>
#ifdef MHTRI360_XENON
#include <xsdk/audio.h>
#include <xsdk/thread.h>
#endif

#define LOAD(v) __atomic_load_n(&(v), __ATOMIC_ACQUIRE)
#define STORE(v, x) __atomic_store_n(&(v), (x), __ATOMIC_RELEASE)

/* ---- the mixer's thread ---- */
enum { MAX_LIST = 512 };
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;
static uint16_t list[MAX_LIST];
static uint32_t list_words;
static int busy, threaded;      /* busy: from audio_mix until the list is done */
/* What there is to do, in order: a list, or an effect on what an earlier list left for it */
enum { MAX_WORK = 16 };
static struct { AxEffect *run; uint32_t a, b; } work[MAX_WORK];
static uint32_t work_in, work_out;
static struct { uint32_t mixes, voices, most, us, longest, effects, effects_us; } count;
static uint32_t loudest, played, gaps;

static uint64_t now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}
static void mix_now(void)
{
    static int told;
    uint64_t t = now_us();
    int n = ax_run(list, list_words);
    uint32_t us = (uint32_t)(now_us() - t);
    if (n < 0) {
        if (!told) rt_log("[sound] command %d in a list isn't known\n", -1 - n);
        told = 1;
        n = 0;
    }
    count.mixes++;
    count.voices += (uint32_t)n;
    count.us += us;
    if ((uint32_t)n > count.most) count.most = (uint32_t)n;
    if (us > count.longest) count.longest = us;
}
static void *mixer(void *arg)
{
    (void)arg;
#ifdef MHTRI360_XENON
    (void)xsdk_thread_move(4); /* the third core: the game has the first and the renderer the second */
    (void)xsdk_thread_set_priority(XSDK_CURRENT_THREAD, 2, NULL); /* before the GPU's thread there, which can be busy for 14 ms */
#endif
    for (;;) {
        pthread_mutex_lock(&lock);
        while (work_in == work_out) pthread_cond_wait(&wake, &lock);
        pthread_mutex_unlock(&lock);
        uint32_t i = work_out % MAX_WORK;
        if (work[i].run) {
            uint64_t t = now_us();
            work[i].run(work[i].a, work[i].b);
            count.effects++;
            count.effects_us += (uint32_t)(now_us() - t);
        } else {
            mix_now();
            STORE(busy, 0);
        }
        STORE(work_out, work_out + 1);
    }
    return NULL;
}
static void give(AxEffect *run, uint32_t a, uint32_t b)
{
    while (work_in - LOAD(work_out) == MAX_WORK) { struct timespec t = {0, 100000}; nanosleep(&t, NULL); }
    pthread_mutex_lock(&lock);
    work[work_in % MAX_WORK].run = run;
    work[work_in % MAX_WORK].a = a;
    work[work_in % MAX_WORK].b = b;
    work_in++;
    pthread_cond_signal(&wake);
    pthread_mutex_unlock(&lock);
}
static int start(void *(*run)(void *))
{
    pthread_attr_t a;
    pthread_t id;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 256 * 1024);
    int ok = !pthread_create(&id, &a, run, NULL);
    if (ok) pthread_detach(id);
    return ok;
}

int audio_mixed(void) { return !LOAD(busy); }

void audio_mix(uint32_t from, uint32_t words)
{
    if (!threaded) threaded = start(mixer) ? 1 : -1;
    while (!audio_mixed()) { struct timespec t = {0, 100000}; nanosleep(&t, NULL); } /* the game waits for the last one: not usual */
    from &= 0x3FFFFFFF;
    list_words = words < MAX_LIST ? words : MAX_LIST;
    if (!rt_range(from, list_words * 2)) { rt_log("[sound] a list at %08X, outside memory\n", (unsigned)from); return; }
    for (uint32_t i = 0; i < list_words; i++) list[i] = rt_r16(0x80000000u + from + i * 2);
    if (threaded < 0) { mix_now(); return; }
    STORE(busy, 1);
    give(NULL, 0, 0);
}

/* The game's effects work on what the last list but one left, for the next one: with the lists in between they are in order */
void audio_effect(AxEffect *run, uint32_t a, uint32_t b)
{
    if (threaded > 0) give(run, a, b);
    else run(a, b);
}
void audio_effects_done(void)
{
    while (threaded > 0 && LOAD(work_out) != work_in) { struct timespec t = {0, 100000}; nanosleep(&t, NULL); }
}

/* ---- the way out ---- */
#ifdef MHTRI360_XENON
enum { QUEUE = 8192, AHEAD = 1536 };   /* stereo samples; 48 ms kept ready */
static int16_t queue[QUEUE][2];
static uint32_t in, out;
static volatile uint32_t reopened;
static volatile int silence;           /* 1: the speakers are to be given back; 2: they were */

static void *speakers(void *arg)
{
    static const int back = 3;         /* the resampler looks at four samples */
    uint32_t pos = 0;                  /* 16 bits of fraction */
    int filling = 1;
    (void)arg;
    (void)xsdk_thread_move(5);
    (void)xsdk_thread_set_priority(XSDK_CURRENT_THREAD, 2, NULL); /* the renderer's work there can wait */
    NTSTATUS s = xsdk_audio_open(0);
    if (s < 0) { rt_log("[sound] can't open the speakers: %08X\n", (unsigned)s); return NULL; }
    int usual = 0;                     /* how far the queue is from AHEAD, over a second or so, times 256 */
    for (;;) {
        float *f;
        if (LOAD(silence)) {
            (void)xsdk_audio_close();
            STORE(silence, 2);
            for (;;) (void)xsdk_thread_sleep(1000);
        }
        s = xsdk_audio_next_frame(500, &f);
        if (s < 0) {                   /* a piece lasts 5 ms: nobody takes them any more, as Xenia after some minutes */
            (void)xsdk_audio_close();
            if (xsdk_audio_open(0) < 0) (void)xsdk_thread_sleep(500); /* and tries again */
            uint32_t n = LOAD(in);     /* what waited meanwhile is late */
            if (n - out > AHEAD) STORE(out, n - AHEAD);
            pos = 0;
            STORE(reopened, reopened + 1);
            continue;
        }
        memset(f, 0, XSDK_AUDIO_FRAME_FLOATS * sizeof *f);
        uint32_t rd = out, have = LOAD(in) - rd;
        if (filling && have >= AHEAD) filling = 0;
        /* Two samples in for three out, up to 1.5% faster or slower to keep the queue where it should be: the two clocks
         * differ, by 0.6% in Xenia. The game's blocks come in bursts, a picture's at a time: to follow each would be heard
         * as a tremor of the pitch */
        if (filling) usual = 0; else usual += ((int)have - AHEAD) - usual / 256;
        int off = usual / 256 / 3;
        uint32_t step = (uint32_t)(43691 + (off > 655 ? 655 : off < -655 ? -655 : off));
        for (int i = 0; i < XSDK_AUDIO_FRAME_SAMPLES && !filling; i++) {
            if (have <= (uint32_t)back + 1) { filling = 1; gaps++; break; }
            const int16_t *a = queue[rd % QUEUE], *b = queue[(rd + 1) % QUEUE], *c = queue[(rd + 2) % QUEUE], *d = queue[(rd + 3) % QUEUE];
            float x = (float)pos * (1.f / 65536);
            for (int ch = 0; ch < 2; ch++) { /* a cubic through the four */
                float p = a[ch], q = b[ch], r = c[ch], t = d[ch];
                float v = q + .5f * x * (r - p + x * (2 * p - 5 * q + 4 * r - t + x * (3 * (q - r) + t - p)));
                f[(ch ? XSDK_AUDIO_FRONT_LEFT : XSDK_AUDIO_FRONT_RIGHT) * XSDK_AUDIO_FRAME_SAMPLES + i] = v * (1.f / 32768);
            }
            pos += step;
            rd += pos >> 16;
            have -= pos >> 16;
            pos &= 0xFFFF;
        }
        STORE(out, rd);
        xsdk_audio_queue_frame();
    }
}
static void send(const uint16_t *s, uint32_t n)
{
    static int started;
    if (!started) started = start(speakers) ? 1 : -1;
    uint32_t w = in;
    if (started < 0 || QUEUE - (w - LOAD(out)) < n) return;
    for (uint32_t i = 0; i < n; i++, w++) { queue[w % QUEUE][0] = (int16_t)RT_BE(16, s[i * 2]); queue[w % QUEUE][1] = (int16_t)RT_BE(16, s[i * 2 + 1]); }
    STORE(in, w);
}
void audio_stop(void)
{
    if (!LOAD(in)) return;                 /* they were never opened */
    STORE(silence, 1);
    for (int i = 0; i < 600 && LOAD(silence) != 2; i++) (void)xsdk_thread_sleep(1);
}
#else
void audio_stop(void) {}
static void send(const uint16_t *s, uint32_t n)
{
    enum { MOST = 60 * 32000 };
    static FILE *f;
    static uint32_t written;
    static int tried;
    if (!tried) {
        const char *folder = getenv("MHTRI360_SHOTS");
        char path[1024];
        tried = 1;
        if (folder && snprintf(path, sizeof path, "%s/som.wav", folder) < (int)sizeof path) f = fopen(path, "wb");
    }
    if (!f || (!written && !loudest) || written >= MOST) return; /* from the first sound on */
    uint8_t block[1024];
    for (uint32_t i = 0; i < n;) {
        uint32_t k = 0;
        for (; k < sizeof block && i < n; k += 4, i++) { /* left first, low bytes first */
            const uint8_t *r = (const uint8_t *)(s + i * 2), *l = r + 2;
            block[k] = l[1]; block[k + 1] = l[0]; block[k + 2] = r[1]; block[k + 3] = r[0];
        }
        if (!written) fseek(f, 44, SEEK_SET);
        fwrite(block, 1, k, f);
        written += k / 4;
    }
    if (written % 8000 < n || written >= MOST) { /* the header says what is there so far: the run may end at any time */
        uint32_t bytes = written * 4, words[11] = {0x46464952, bytes + 36, 0x45564157, 0x20746D66, 16, 2 << 16 | 1, 32000, 128000, 16 << 16 | 4, 0x61746164, bytes};
        uint8_t head[44];
        for (int i = 0; i < 44; i++) head[i] = (uint8_t)(words[i / 4] >> (i % 4 * 8));
        fseek(f, 0, SEEK_SET);
        fwrite(head, 1, 44, f);
        fseek(f, 0, SEEK_END);
        fflush(f);
    }
}
#endif

void audio_play(uint32_t samples, uint32_t bytes)
{
    samples &= 0x3FFFFFFF;
    if (!bytes || !rt_range(samples, bytes)) return;
    const uint16_t *s = (const uint16_t *)rt_ptr(samples);
    for (uint32_t i = 0; i < bytes / 2; i++) {
        int v = (int16_t)RT_BE(16, s[i]);
        uint32_t a = (uint32_t)(v < 0 ? -v : v);
        if (a > loudest) { if (!loudest) rt_log("[sound] the first sound\n"); loudest = a; }
    }
    played += bytes / 4;
    send(s, bytes / 4);
}

void audio_report(void)
{
    if (!count.mixes) return;
    rt_log("[sound] %u mixes of %u voices, at most %u; %u us each, at most %u; %u samples out, the loudest %u; %u gaps\n",
           (unsigned)count.mixes, (unsigned)(count.voices / count.mixes), (unsigned)count.most, (unsigned)(count.us / count.mixes),
           (unsigned)count.longest, (unsigned)played, (unsigned)loudest, (unsigned)gaps);
    if (count.effects) rt_log("[sound] %u effects of %u us each\n", (unsigned)count.effects, (unsigned)(count.effects_us / count.effects));
#ifdef MHTRI360_XENON
    static XsdkAudioStats old;
    XsdkAudioStats now;
    static uint64_t then;
    uint64_t t = now_us();
    xsdk_audio_stats(&now);
    if (now.played < old.played) memset(&old, 0, sizeof old); /* opened again */
    if (reopened) rt_log("[sound] the speakers had stopped: opened %u times again\n", (unsigned)LOAD(reopened));
    if (then) rt_log("[sound] the speakers took %u pieces in %u ms, 187.5/s expected, %u of them silent; %u samples wait\n", (unsigned)(now.played + now.silent - old.played - old.silent),
                     (unsigned)((t - then) / 1000), (unsigned)(now.silent - old.silent), (unsigned)(LOAD(in) - LOAD(out)));
    old = now;
    then = t;
#endif
    memset(&count, 0, sizeof count);
    played = gaps = 0;
    loudest = loudest ? 1 : 0;
}
