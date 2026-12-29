/* The watch: a game that goes on is left alone, one that has stopped is ended, and a GPU that has starts the console anew. */
#include "../runtime/rt_watch.c"
#include <stdarg.h>
#include <sys/wait.h>
#include <unistd.h>
uint32_t rt_retraces;
volatile uint32_t gpu_late;
volatile int gpu_emulated;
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
void gpu_report(void) {}
void rt_state_report(void) {}
int rt_files_busy(void) { return 0; }

/* What stops after a second: 0 nothing, 1 the game, 2 the GPU with work left, 3 the pictures, 4 the GPU with none left */
static int run(int what)
{
    pid_t id = fork();
    if (!id) {
        rt_watch_start();
        for (int i = 0; i < 400; i++) { /* four seconds, a watch's 80 */
            int stop = i > 100;
            if (!(stop && what == 1)) rt_retraces++;
            if (!(stop && (what == 2 || what == 4))) steps++;
            if (!(stop && what == 3)) shown++;
            waiting = what != 4;
            rest(10);
        }
        _exit(0);
    }
    int status;
    waitpid(id, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}
int main(void)
{
    static const int want[] = {0, 74, 75, 0, 0};
    setenv("MHTRI360_WATCH", "20", 1);
    for (int i = 0; i < 5; i++) {
        int got = run(i);
        if (got != want[i]) { printf("the watch, case %d: %d\n", i, got); return 1; }
    }
    setenv("MHTRI360_WATCH", "60", 1); /* pictures are given longer */
    if (run(3) != 74) { printf("the watch leaves a black screen\n"); return 1; }
    return 0;
}
