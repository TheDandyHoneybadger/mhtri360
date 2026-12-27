/* The title: the game's folder is the argument, or the current one (on the console, the .xex's own). A second
 * argument is the number of seconds to run for. */
#include "rt_sys.h"
#include <stdlib.h>

int main(int argc, char **argv)
{
    return rt_boot(argc > 1 ? argv[1] : ".", argc > 2 ? (unsigned)atoi(argv[2]) : 0);
}
