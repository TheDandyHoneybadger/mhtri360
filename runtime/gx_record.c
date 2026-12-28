/* A picture as the game asked for it, in a file: the registers before it, the commands, and the parts of the memory that
 * they lead to. With the file, tests/gx_replay.c draws that picture again on a PC, where what is wrong in it can be looked
 * into draw by draw. Both sticks pressed at once ask for it.
 *
 * The file is a row of parts, each a letter, 3 spare bytes, its bytes' count and an address, big-endian, and the bytes.
 * The renderer's thread writes it, each page of the memory when it is first needed: the game, which waits for the
 * renderer once a picture, hasn't written there again by then. What isn't in it is a copy of the screen made before it,
 * like a hunter's face: that is only on the GPU, and what shows it comes out black. 'Y' tells of each use of a copy. */
#include "gx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PAGE = 4096, PAGES = 0x20000000 / PAGE };
int gx_recording;
static volatile int asked;
static FILE *file;
static char path[400];
static uint8_t *seen;                        /* a bit for each page */
static uint32_t total, failed;

void gx_record_ask(void) { __atomic_store_n(&asked, 1, __ATOMIC_RELEASE); }

void gx_record_part(int kind, uint32_t addr, const void *data, uint32_t bytes)
{
    const uint8_t head[12] = {(uint8_t)kind, 0, 0, 0, (uint8_t)(bytes >> 24), (uint8_t)(bytes >> 16), (uint8_t)(bytes >> 8), (uint8_t)bytes,
                              (uint8_t)(addr >> 24), (uint8_t)(addr >> 16), (uint8_t)(addr >> 8), (uint8_t)addr};
    if (!file) return;
    if (fwrite(head, 1, sizeof head, file) != sizeof head || (bytes && fwrite(data, 1, bytes, file) != bytes)) failed = 1;
    total += bytes + (uint32_t)sizeof head;
}
void gx_record_memory(uint32_t addr, uint32_t bytes)
{
    if (!bytes || !rt_range(addr, bytes)) return;
    for (uint32_t p = (addr & 0x1FFFFFFF) / PAGE, end = ((addr & 0x1FFFFFFF) + bytes - 1) / PAGE; p <= end; p++) {
        if (seen[p >> 3] >> (p & 7) & 1) continue;
        seen[p >> 3] |= (uint8_t)(1 << (p & 7));
        gx_record_part('M', 0x80000000u + p * PAGE, rt_ptr(0x80000000u + p * PAGE), PAGE);
    }
}
void gx_record_again(void) { memset(seen, 0, PAGES / 8); } /* the next picture: the game writes anew where it did for this one */
int gx_record_wanted(void) { return asked; }
int gx_record_begin(void) /* 1 if it can be made */
{
    __atomic_store_n(&asked, 0, __ATOMIC_RELEASE);
    if (!seen && !(seen = malloc(PAGES / 8))) return 0;
    if (!rt_kept_file("quadro.bin", path, sizeof path) || !(file = fopen(path, "wb"))) { rt_log("[record] can't write quadro.bin\n"); return 0; }
    static char buffer[1 << 16];
    setvbuf(file, buffer, _IOFBF, sizeof buffer);
    memset(seen, 0, PAGES / 8);
    total = failed = 0;
    gx_recording = 1;
    return 1;
}
void gx_record_end(void)
{
    gx_record_part('E', 0, NULL, 0);
    if (fclose(file)) failed = 1;
    file = NULL;
    gx_recording = 0;
    rt_log(failed ? "[record] %s wasn't written whole, %u KB\n" : "[record] a picture is in %s, %u KB\n", path, (unsigned)(total >> 10));
}
