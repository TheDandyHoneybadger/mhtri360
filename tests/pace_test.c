/* The sound output's pace. The game's library, in short: at each of the output's interrupts it has the next block mixed if
 * the last list is done, and else leaves one out, so that a block is heard again. The game's thread here looks for
 * interrupts only now and then, as in a heavy scene: no block may be left out for that, nor the sound fall behind. */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
static unsigned long long now = 1000000; /* us */
static int clock_here(clockid_t id, struct timespec *t)
{
    (void)id;
    t->tv_sec = (time_t)(now / 1000000);
    t->tv_nsec = (long)(now % 1000000) * 1000;
    return 0;
}
#define clock_gettime clock_here
#include "../runtime/rt_hw.c"

static uint64_t mixed_at;
static uint32_t lists, blocks, left_out;
uint8_t *rt_mem;
void rt_log(const char *f, ...) { (void)f; }
void rt_wrong_access(uint32_t a, int w) { (void)a; (void)w; }
void gx_write(uint64_t v, int n) { (void)v; (void)n; }
int gx_token(uint16_t *t) { (void)t; return 0; }
int audio_mixed(void) { return now >= mixed_at; }
void audio_mix(uint32_t list, uint32_t words) { (void)list; (void)words; lists++; mixed_at = now + (rand() % 50 ? 200 + (unsigned)rand() % 700 : 8000); }
void audio_play(uint32_t samples, uint32_t bytes) { (void)samples; (void)bytes; blocks++; }

static int ready = 1;
static void look(void) /* as rt_poll does, until nothing is left */
{
    for (;;) {
        if (rt_dsp_due()) {
            rt_io_write(0xCC00500A, 0x80 | 0x110, 2);
            (void)rt_io_read(0xCC005004, 2);
            if (rt_io_read(0xCC005006, 2) == 2) ready = 1;
        } else if (rt_ai_due()) {
            rt_io_write(0xCC00500A, 0x08 | 0x110, 2);
            if (!ready) { left_out++; continue; }
            ready = 0;
            dsp_receive(0xBABE0010u);
            dsp_receive(0x80001000u);
        } else return;
        now += 5;
    }
}

int main(void)
{
    rt_io_write(0xCC00500A, 0x110, 2);
    rt_io_write(0xCC005030, 0x1000, 4);
    rt_io_write(0xCC005036, 0x8000 | 12, 2);
    uint64_t start = now, end = now + 20 * 1000000;
    while (now < end) {
        look();
        unsigned busy = rand() % 4 ? 200 : 1000 + (unsigned)rand() % 45000; /* a picture's work, without a look */
        now += busy;
        for (int i = 0; i < 200 && busy > 200; i++) { look(); now += 100; }
    }
    long want = (long)((now - start) / 3000);
    printf("%u blocks of %ld, %u lists, %u left out\n", blocks, want, lists, left_out);
    if (left_out || labs((long)blocks - want) > 12) return 1;
    /* a list whose end never comes: the sound goes on all the same */
    mixed_at = ~0ull;
    uint32_t before = blocks;
    for (int i = 0; i < 20000; i++) { if (rt_ai_due()) rt_io_write(0xCC00500A, 0x08 | 0x110, 2); now += 100; }
    if (blocks - before < 500) { printf("the sound stopped: %u\n", blocks - before); return 1; }
    return 0;
}
