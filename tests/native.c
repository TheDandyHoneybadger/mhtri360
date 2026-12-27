#include <stdio.h>
#include "guest.c"
int main(void) { guest_main(); for (int i = 0; i < 64; i++) printf("%08X\n", results[i]); return 0; }
