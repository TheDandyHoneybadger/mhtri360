/* The watch: a game that has stopped is told of, once each time, and never ended. */
#include "../runtime/rt_watch.c"
#include <stdarg.h>
uint32_t rt_retraces;
static volatile uint32_t steps, shown;
static volatile int waiting;
uint64_t rt_time_base(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * TB_HZ + (uint64_t)t.tv_nsec * (TB_HZ / 10000) / 100000;
}
void rt_log(const char *f, ...) { (void)f; }
int gpu_steps(uint32_t *s, uint32_t *p) { *s = steps; *p = shown; return waiting; }
static volatile int told;
void gpu_report(void) { told++; }
void rt_state_report(void) {}
int rt_files_busy(void) { return 0; }
void achieve_step(uint32_t now, int drawing) { (void)now; (void)drawing; }

/* Four seconds, a watch's 80, in which it stands still for a while: how often that was told of */
static int run(int from, int to, int still_to_come)
{
    told = 0;
    for (int i = 0; i < 400; i++) {
        if (i < from || i >= to) rt_retraces++;
        steps++;
        if (!still_to_come) shown++;
        rest(10);
    }
    return told;
}
int main(void)
{
    static const int cases[][4] = {{0, 0, 1, 0}, {0, 0, 0, 0}, {100, 150, 0, 0}, {100, 250, 0, 1}, {100, 400, 0, 1}}; /* 0.5 s is half of its patience */
    setenv("MHTRI360_WATCH", "20", 1);
    waiting = 1;
    rt_watch_start();
    for (int i = 0; i < 5; i++) {
        int got = run(cases[i][0], cases[i][1], cases[i][2]);
        if (got != cases[i][3]) { printf("the watch, case %d: told of %d times\n", i, got); return 1; }
    }
    return rt_stops == 2 ? 0 : 1;
}
