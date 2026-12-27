/* What the parts tested here ask of those that aren't linked in. */
#include <stdlib.h>
#include "../runtime/gx.h"
void game_report(void) {}
const char *rt_extras(void) { return getenv("MHTRI360_SHOTS"); }
__attribute__((weak)) void rt_rest(uint32_t *since) { (void)since; } /* some tests link the real one */
volatile uint32_t rt_idle_us, rt_renderer_wait_us;
