/* The title: the game's folder is the argument, or the current one (on the console, the .xex's own). */
#include "rt_sys.h"
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char **argv)
{
#ifndef __XSDK__
    if (argc > 2) alarm((unsigned)atoi(argv[2])); /* on a PC: stop after this many seconds */
#endif
    return rt_boot(argc > 1 ? argv[1] : ".");
}
