/* Time and hardware registers.
 * Registers are plain storage, apart from the few that code waits on. The first use of each is in the log. */
#include "gx.h"
#include "rt_audio.h"
#include <stdlib.h>
#include <time.h>

#define UNIX_TO_2000 946684800ull
#define RETRACE_TICKS (TB_HZ * 1001 / 60000)

static uint8_t regs[2][0x10000];      /* 0xCC000000 and 0xCD000000 (or its mirror at 0xCD800000) */
static uint8_t seen[2][0x10000 / 32];
static uint32_t sprs[1024];
static uint64_t dec_at = ~0ull, next_retrace;
static uint16_t pe_token;
uint32_t rt_retraces;

uint64_t rt_time_base(void) /* ticks since 2000: the game's clock gives the real date */
{
    static uint64_t start, base;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    uint64_t now = (uint64_t)t.tv_sec * TB_HZ + (uint64_t)t.tv_nsec * (TB_HZ / 10000) / 100000;
    if (!base) {
        uint64_t unix_now = (uint64_t)time(NULL);
        start = now;
        base = (unix_now > UNIX_TO_2000 ? unix_now - UNIX_TO_2000 : 1) * TB_HZ;
    }
    return base + (now - start);
}

uint32_t rt_mfspr(Ctx *c, int n)
{
    (void)c;
    switch (n) {
    case 268: return (uint32_t)rt_time_base();
    case 269: return (uint32_t)(rt_time_base() >> 32);
    case 22: return dec_at == ~0ull ? 0x7FFFFFFFu : (uint32_t)(dec_at - rt_time_base());
    case 287: return 0x00087102u; /* PVR: Broadway */
    default: return sprs[n & 1023];
    }
}

void rt_mtspr(Ctx *c, int n, uint32_t v)
{
    (void)c;
    sprs[n & 1023] = v;
    if (n == 22) dec_at = rt_time_base() + v;
}

int rt_dec_due(void)
{
    if (rt_time_base() < dec_at) return 0;
    dec_at = ~0ull;
    return 1;
}

static uint32_t get(int bank, uint32_t off, int size)
{
    uint32_t v = 0;
    while (size--) v = v << 8 | regs[bank][off++ & 0xFFFF];
    return v;
}
static void put(int bank, uint32_t off, uint64_t v, int size)
{
    while (size--) { regs[bank][(off + size) & 0xFFFF] = (uint8_t)v; v >>= 8; }
}

int rt_vi_due(void)
{
    uint64_t now = rt_time_base();
    if (!next_retrace) next_retrace = now + RETRACE_TICKS;
    if (now < next_retrace) return 0;
    next_retrace += RETRACE_TICKS;
    if (next_retrace < now) next_retrace = now + RETRACE_TICKS; /* the host fell behind: no burst of retraces */
    rt_retraces++;
    int any = 0;
    for (uint32_t r = 0x2030; r <= 0x203C; r += 4) /* four display interrupts: bit 12 enables, bit 15 says it fired */
        if (get(0, r, 2) & 0x1000) { put(0, r, get(0, r, 2) | 0x8000, 2); any = 1; }
    return any;
}

int rt_token_due(void) { return gx_token(&pe_token); }

/* ---- audio: the DSP and the output's DMA ----
 * The DSP answers the SDK's task protocol; the mixer's command lists run in rt_audio.c. */
enum { DSP_CSR = 0x500A, AI_ADDR = 0x5030, AI_LEN = 0x5036, MAILS = 8 };
static struct { uint32_t mail; uint64_t at; int raised; } mails[MAILS];
static unsigned mail_head, mail_tail;
static uint32_t mail_hi;
static int dsp_running, dsp_expect; /* mails still to come of a sequence; negative: a task switch */
static uint32_t dsp_last;
static uint64_t next_ai;
static uint64_t list_out;           /* when a command list was sent, while the game hasn't heard that it is done; else 0 */

static void dsp_send(uint32_t mail, uint32_t delay_us)
{
    if (mail_tail - mail_head == MAILS) return;
    mails[mail_tail % MAILS].mail = mail;
    mails[mail_tail % MAILS].raised = 0;
    mails[mail_tail++ % MAILS].at = rt_time_base() + delay_us * (TB_HZ / 1000000);
}
static int dsp_ready(void)
{
    return mail_head != mail_tail && rt_time_base() >= mails[mail_head % MAILS].at
        && (mails[mail_head % MAILS].mail != 0xDCD10002u || audio_mixed()); /* "the list is done" waits for the mixer */
}

static uint32_t take_mail(void)
{
    uint32_t mail = mails[mail_head++ % MAILS].mail;
    if (mail == 0xDCD10002u) list_out = 0;
    return mail;
}

static void dsp_receive(uint32_t mail)
{
    uint32_t before = dsp_last;
    dsp_last = mail;
    if (dsp_expect < 0) { /* a switch: ten words, the seventh on being the start; zeros follow it for a new task */
        if (++dsp_expect == 0) dsp_send(mail || before ? 0xDCD10001u : 0xDCD10000u, 20);
        return;
    }
    if (before == 0x80F3D001u) { dsp_running = 1; dsp_send(0xDCD10000u, 20); }             /* the first task starts */
    else if ((before & 0xFFFF0000u) == 0xBABE0000u) { audio_mix(mail, before & 0xFFFF); dsp_send(0xDCD10002u, 200); dsp_last = 0; list_out = rt_time_base(); }
    else if (mail == 0xCDD10001u) dsp_expect = -10;
    else if (mail == 0xCDD10002u) dsp_running = 0;
}

int rt_dsp_due(void)
{
    if (!dsp_ready() || mails[mail_head % MAILS].raised || !(get(0, DSP_CSR, 2) & 0x100)) return 0;
    mails[mail_head % MAILS].raised = 1;
    put(0, DSP_CSR, get(0, DSP_CSR, 2) | 0x80, 2);
    return 1;
}

/* The output takes a block of sound every 3 ms, and as it begins the game has the next one mixed. A Wii is never late
 * for that. Here the game's thread may be, by some 20 ms in a scene with much to do, and then the blocks it owes are taken
 * one right after another. They must not go before the list for the next one is done: the game's library would leave a
 * mix out and the block before be heard again, which sounds like a tremor. Nor inside the game's work for the block
 * before, which it does with the interrupts on: the SDK does nothing then, and crackles were heard with many voices. The
 * speakers' queue bridges the time. */
int rt_sound_inside;                 /* rt_os.c counts them */
enum { OWED = 32, PATIENCE = TB_HZ / 25 }; /* blocks to catch up with; and how long to wait for a list, should one get lost */
int rt_ai_due(void)
{
    uint32_t len = get(0, AI_LEN, 2);
    uint64_t now = rt_time_base(), period = (len & 0x7FFF) * 8ull * TB_HZ / 32000; /* 8 stereo samples a block */
    if (!(len & 0x8000) || !period) { next_ai = 0; return 0; }
    if (!next_ai) next_ai = now;
    if (now < next_ai || !(get(0, DSP_CSR, 2) & 0x10)) return 0;
    if (rt_sound_inside || (list_out && now - list_out < PATIENCE)) return 0;
    next_ai = now - next_ai > OWED * period ? now + period : next_ai + period;
    put(0, DSP_CSR, get(0, DSP_CSR, 2) | 0x08, 2);
    audio_play(get(0, AI_ADDR, 4), (len & 0x7FFF) * 32); /* the block that starts now; the interrupt asks for the next one */
    return 1;
}

uint8_t *rt_cache_ptr(uint32_t addr, uint32_t size)
{
    uint32_t off = addr - 0xE0000000u;
    return size <= 0x4000 && off <= 0x4000 - size ? rt_ptr(addr) : NULL;
}

static int bank_of(uint32_t addr, int write)
{
    uint32_t top = addr >> 16;
    int bank = top == 0xCC00 ? 0 : top == 0xCD00 || top == 0xCD80 ? 1 : -1;
    if (bank < 0) {
        rt_wrong_access(addr, write);
        return -1;
    }
    uint32_t w = (addr & 0xFFFF) >> 2;
    if (!(seen[bank][w >> 3] & (1 << (w & 7)))) {
        seen[bank][w >> 3] |= (uint8_t)(1 << (w & 7));
        rt_log("[hw] first %s of %08X\n", write ? "write" : "read", addr);
    }
    return bank;
}

uint64_t rt_io_read(uint32_t addr, int size)
{
    if (addr >> 24 == 0xC8) return 0; /* the frame buffer's pixels, which stay on the GPU: black */
    int bank = bank_of(addr, 0);
    if (bank < 0) return 0;
    uint32_t off = addr & 0xFFFF;
    if (size == 8) return (uint64_t)get(bank, off, 4) << 32 | get(bank, off + 4, 4);
    if (!bank && off == 0x202C) { /* the line being drawn */
        uint64_t left = next_retrace - rt_time_base();
        return left > RETRACE_TICKS ? 1 : 1 + (RETRACE_TICKS - left) * 524 / RETRACE_TICKS;
    }
    if (!bank && off == 0x3000) return get(bank, off, size) | 0x10000u; /* the reset button isn't held */
    if (!bank && off == 0x5000) return 0;                               /* the DSP has taken the last mail */
    if (!bank && off == 0x5004) {                                       /* a mail from the DSP, or its greeting */
        uint32_t mail = dsp_ready() ? mails[mail_head % MAILS].mail : dsp_running ? 0 : 0x8071FEEDu;
        if (size == 2) return mail >> 16;
        if (dsp_ready()) (void)take_mail();
        return mail;
    }
    if (!bank && off == 0x5006) {                                       /* reading the low half takes it */
        if (dsp_ready()) return take_mail() & 0xFFFF;
        return dsp_running ? 0 : 0xFEED;
    }
    if (!bank && off == 0x0000 && size == 2) return get(bank, off, 2) | 0x0C; /* the command processor is idle, its FIFO read */
    if (!bank && off == 0x100E && size == 2) return pe_token;
    if (bank && off == 0x6C08) return (uint32_t)(rt_time_base() * 48000 / TB_HZ); /* audio samples played */
    return get(bank, off, size);
}

void rt_io_write(uint32_t addr, uint64_t v, int size)
{
    if (addr - 0xCC008000u < 0x20) { gx_write(v, size); return; } /* the graphics FIFO */
    if (addr >> 24 == 0xC8) return;
    int bank = bank_of(addr, 1);
    if (bank < 0) return;
    uint32_t off = addr & 0xFFFF;
    if (!bank && off == 0x5000) {
        mail_hi = (uint32_t)(size == 4 ? v >> 16 : v);
        if (size == 4) dsp_receive((uint32_t)v);
        return;
    }
    if (!bank && off == 0x5002) { dsp_receive(mail_hi << 16 | (uint32_t)v); return; }
    if (!bank && off == DSP_CSR && (v & 1)) { dsp_running = dsp_expect = list_out = 0; mail_head = mail_tail; }
    if (!bank && off == DSP_CSR) /* DSP control: writing 1 clears an interrupt; reset ends at once */
        v = (v & ~0xA9ull & 0xFFFF) | (get(0, off, 2) & ~v & 0xA8);
    if (bank && off >= 0x6800 && off < 0x683C && (off - 0x6800) % 0x14 == 0x0C) v &= ~1ull; /* EXI transfers end at once */
    if (bank && off == 0x6434) v &= ~1ull;                                                 /* and serial ones */
    put(bank, off, v, size);
}
