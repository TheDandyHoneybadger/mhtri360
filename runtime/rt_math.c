/* The game's most used matrix routines, a row at a time: three rows of four floats, as the SDK's Mtx. The recompiled ones
 * give the same bits, but each of the console's vector instructions does what takes them four. */
#include "rt_rows.h"

void rt_mtx_concat(uint32_t a, uint32_t b, uint32_t ab)
{
    Rows m = load(rt_ptr(a));
    store(rt_ptr(ab), concat(&m, load(rt_ptr(b))));
}

void rt_mtx_concat_array(uint32_t a, uint32_t from, uint32_t to, uint32_t n)
{
    Rows m = load(rt_ptr(a));
    for (; n--; from += 48, to += 48) store(rt_ptr(to), concat(&m, load(rt_ptr(from))));
}

void rt_mtx_copy(uint32_t from, uint32_t to) { store(rt_ptr(to), load(rt_ptr(from))); }
