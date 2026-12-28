/* What the parts tested here ask of those that aren't linked in. */
#include <stddef.h>
#include "../runtime/gx.h"
void game_report(void) {}
const char *rt_extras(void) { return NULL; }
__attribute__((weak)) void rt_rest(uint32_t *since) { (void)since; } /* some tests link the real one */
volatile uint32_t rt_idle_us, rt_renderer_wait_us;
void rt_stage_report(uint32_t n) { (void)n; }
