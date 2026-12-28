/* Reads a picture that runtime/gx_record.c wrote, and puts it through the renderer: for files that include gx_fifo.c. */
#include <stdio.h>
#include <stdlib.h>
static void words_of(uint32_t *to, const uint8_t *p, uint32_t bytes) { for (uint32_t i = 0; i < bytes / 4; i++) to[i] = be4(p + 4 * i); }
static int replay(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) { printf("can't read %s\n", path); return 0; }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    uint8_t *all = malloc((size_t)size + 1), *stream_ = malloc((size_t)size + 1);
    uint32_t have = 0, commands = 0, pages = 0, copies_ = 0, end = 0;
    if (fread(all, 1, (size_t)size, f) != (size_t)size) size = 0;
    fclose(f);
    flush();
    for (long at = 0; at + 12 <= size && !end;) {
        const uint8_t *p = all + at + 12;
        uint32_t bytes = be4(all + at + 4), addr = be4(all + at + 8);
        if (bytes > (uint32_t)(size - at - 12)) break;
        switch (all[at]) {
        case 'C': words_of(cp, p, bytes); dirty = D_ALL; fmt_vat = -1; sources_old = 1; gx_palettes_changed(); break;
        case 'B': words_of(&bp[addr], p, bytes); break;
        case 'b': words_of(&bp_mask, p, bytes); break;
        case 'X': words_of(&xf[addr], p, bytes); break;
        case 'R': words_of((uint32_t *)(void *)tev_reg, p, bytes); break;
        case 'K': words_of((uint32_t *)(void *)tev_konst, p, bytes); break;
        case 'S': { uint32_t w[2]; words_of(w, p, 8); scale_x = rt_f32(w[0]); scale_y = rt_f32(w[1]); break; }
        case 'T': memcpy(tmem, p, bytes); break;
        case 'M': memcpy(rt_ptr(addr), p, bytes); pages++; break;
        case 'G': { /* the memory before it is what it needs */
            memcpy(stream_ + have, p, bytes);
            have += bytes;
            commands += bytes;
            uint32_t left = run(stream_, have, 0);
            memmove(stream_, stream_ + have - left, left);
            have = left;
            flush();
            finish_jobs();
            gx_texture_changed();
            break;
        }
        case 'Y': copies_++; break;
        case 'E': end = 1; break;
        }
        at += 12 + bytes;
    }
    free(all);
    if (!end) printf("%s isn't whole\n", path);
    if (have || copies_) printf("replay: %u KB of commands, %u bytes left over, %u pages of memory, %u uses of copies of the picture\n", commands >> 10, have, pages, copies_);
    free(stream_);
    return (int)end;
}
