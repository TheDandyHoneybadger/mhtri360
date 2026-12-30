/* What the parts of the system layer share. */
#pragma once
#include "ppc_rt.h"

#define TB_HZ 60750000ull /* the time base: a quarter of the 243 MHz bus */

enum { INT_AI_DMA = 5, INT_DSP = 7, INT_PE_TOKEN = 18, INT_PE_FINISH = 19, INT_VI = 24 };

/* rt_hw.c: time and hardware registers */
uint64_t rt_time_base(void);
int rt_dec_due(void);          /* takes the decrementer's interrupt, once each time it runs out */
int rt_vi_due(void);           /* a retrace has begun and the game wants its interrupt */
int rt_token_due(void);        /* the GPU reached a token the game wants to hear of; its register has it */
int rt_ai_due(void);           /* the audio output wants its next buffer */
extern int rt_sound_inside;    /* handlers of the sound's interrupts that are not over */
int rt_dsp_due(void);          /* the DSP has sent a mail with an interrupt */
uint8_t *rt_cache_ptr(uint32_t addr, uint32_t size); /* in the locked cache, or NULL */
extern uint32_t rt_retraces;

/* rt_os.c */
extern volatile uint32_t rt_idle_us, rt_renderer_wait_us; /* with no thread to run, and of that, while the renderer was busy */
void rt_call_back(uint32_t fn, uint32_t a, uint32_t b); /* runs fn(a, b) as an interrupt, at the next poll */
int rt_call_waits(uint32_t fn);                         /* one to fn is still to come */
int rt_boot(const char *dir, unsigned seconds); /* 0 seconds: until the game ends */

/* What the game's threads are doing, for the log: each moment counts for one of these */
enum { STAGE_OTHER, STAGE_LOGIC, STAGE_WORLD, STAGE_MATERIAL, STAGE_VIEW, STAGE_MODELS, STAGE_DRAW, STAGE_SOUND, STAGE_INTERRUPT, STAGE_REST, STAGES };
int rt_stage(int now);                                  /* returns the one before, to be set back */
void rt_stage_report(uint32_t pictures);
void rt_state_report(void);                             /* what each of the game's threads is doing */

/* rt_ios.c */
int rt_disc_open(const char *dir);                      /* the folder with sys/ and files/ */
void rt_disc_read(uint64_t off, uint32_t addr, uint32_t size);
void rt_nand_init(void);
void rt_ios_tick(void);                                 /* the callbacks of the reads and writes that are done */
int rt_ios_busy(void);                                  /* with some of them still to do */
int rt_files_busy(void);                                /* the same, for another thread to ask: the files' own part */
void rt_rest(uint32_t *since);                           /* for a loop that waits; *since starts at 0 */
int rt_kept_file(const char *name, char *out, size_t room); /* the path of a file of the port's own, beside the NAND's folder; once that is there */
int rt_option(const char *name);                        /* whether <name>.txt is in the game's folder */
const char *rt_extras(void);                            /* a folder for what helps development, or NULL */
void rt_disc_boot_info(void);                           /* what the console's loader leaves in low memory */

/* rt_watch.c */
_Noreturn void rt_end(int status);                      /* ends the title, and leaves the console well: nothing else does */
void rt_watch_start(void);
extern volatile int rt_motor;                           /* the pad's motors, for the watch's thread */

/* achieve.c */
void achieve_frame(Ctx *c);                             /* once a picture, on the game's own thread */
void achieve_step(uint32_t now_ms, int drawing);        /* on the watch's: the console's part */
int achieve_undecided(void);                            /* the player hasn't said yet whether they want them */

/* rt_pad.c */
void rt_pad_tick(void);
