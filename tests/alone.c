/* What the parts tested here ask of those that aren't linked in. */
#include "../runtime/gx.h"
void game_report(void) {}
const char *rt_extras(void) { return NULL; }
volatile uint32_t rt_idle_us, rt_renderer_wait_us;
