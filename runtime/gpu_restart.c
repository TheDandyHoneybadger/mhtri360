/* xsdk's gpu.c and gpu_setup.c, and one thing that they don't have: the GPU started anew by itself, after it has stopped
 * for good. Both are taken in whole, as that needs what they keep to themselves; the linker then has no use for the
 * library's own.
 *
 * The steps are those with which libxenon (drivers/xenos/xe.c: Xe_pReset, Xe_pResetCP) starts the same GPU, and Linux
 * one of its family (drivers/gpu/drm/msm/adreno/a2xx_gpu.c): the command processor is halted, what draws is reset, then
 * the command processor, and it gets the ring and its first commands again. The memory's side and the display are left
 * alone, so the picture stays, and textures and shaders are where they were. */
#include "gpu.c"
#include "gpu_setup.c"
#include "gpu_restart.h"

enum {
	AT_SOFT_RESET = 0xF0 / 4, AT_ME_CONTROL = 0x7D8 / 4, AT_STATUS = 0x1740 / 4,
	ME_HALT = 1 << 28,
	RESET_COMMANDS = 1, RESET_SHADERS = 0x8064, RESET_VERTICES = 0x11800,
	RESTART_MS = 1000,
};
static const uint32_t STATUS_BUSY = 0x80000000u;

/* What libxenon sets once and a reset may lose; the first four are its Xe_pInit1's, the others its Xe_pResetCP's */
static const uint16_t kept[] = { 0x0E6C / 4, 0x3300 / 4, 0x3400 / 4, 0x340C / 4, 0x3214 / 4, 0x3294 / 4, 0x3408 / 4 };

static void set_register(uint32_t at, uint32_t value)
{
	__asm__ volatile("sync" ::: "memory");
	gpu_registers[at] = value;
	__asm__ volatile("sync" ::: "memory");
}
static void pulse(uint32_t what)
{
	set_register(AT_SOFT_RESET, what);
	(void)gpu_registers[AT_SOFT_RESET];
	set_register(AT_SOFT_RESET, 0);
}

/* For the thread that gives the GPU its commands. What it was given and hasn't done is lost, and counts as done. */
int gpu_restart(uint32_t *before, uint32_t *after)
{
	uint32_t values[sizeof kept / sizeof *kept];
	assert(ring && !recording);
	close_window();
	*before = gpu_registers[AT_STATUS];
	const uint32_t control = gpu_registers[AT_ME_CONTROL] & ~(uint32_t)ME_HALT;
	for (uint32_t i = 0; i < sizeof kept / sizeof *kept; i++)
		values[i] = gpu_registers[kept[i]];
	set_register(AT_ME_CONTROL, control | ME_HALT);
	(void)xsdk_thread_sleep(2);
	for (int i = 0; i < 20; i++) {
		pulse(RESET_SHADERS);
		pulse(RESET_VERTICES);
		(void)xsdk_thread_sleep(1);
		if (!(gpu_registers[AT_STATUS] & STATUS_BUSY))
			break;
	}
	set_register(AT_SOFT_RESET, RESET_COMMANDS);
	(void)gpu_registers[AT_SOFT_RESET];
	(void)xsdk_thread_sleep(1);
	set_register(AT_SOFT_RESET, 0);
	(void)xsdk_thread_sleep(1);
	for (uint32_t i = 0; i < sizeof kept / sizeof *kept; i++)
		set_register(kept[i], values[i]);

	write_index = 0;
	stream_write = segment_start = 0;
	segment_dwords = SEGMENT_FIRST_DWORDS;
	block = 0;
	for (uint32_t i = 0; i < STREAM_BLOCKS; i++)
		block_fences[i] = last_block_fence;
	writeback[RPTR_OFFSET / 4] = 0;
	writeback[FENCE_OFFSET / 4] = last_fence;
	writeback[BLOCK_FENCE_OFFSET / 4] = last_block_fence;
	writeback[SYSTEM_FENCE_OFFSET / 4] = ring_stats.swap_fence;
	__asm__ volatile("sync" ::: "memory");
	VdInitializeRingBuffer(MmGetPhysicalAddress((const void *)ring), RING_SIZE_LOG2);
	VdEnableRingBufferRPtrWriteBack(writeback_physical + RPTR_OFFSET, RPTR_BLOCK_SIZE_LOG2);
	set_register(AT_ME_CONTROL, control);
	(void)xsdk_thread_sleep(1);

	/* xsdk_gpu_set_up, but for the registers it keeps for the console's menus: those are from before the game */
	direct = true;
	GpuPackets packets = { .dwords = set_up_dwords, .count = 0, .capacity = SET_UP_MAX_DWORDS };
	put_me_init(&packets);
	put_clock(&packets);
	put_state(&packets);
	xsdk_gpu_write(&packets);
	xsdk_gpu_put_frag_coord_top(0);
	xsdk_gpu_forget_shaders();
	const NTSTATUS status = xsdk_gpu_wait(xsdk_gpu_fence(), RESTART_MS);
	direct = false;
	open_window();
	xsdk_gpu_forget_clip_control();
	xsdk_gpu_undo_target();
	xsdk_gpu_hiz_drop();
	*after = gpu_registers[AT_STATUS];
	return NT_SUCCESS(status);
}

/* Whether some draws can be given without xsdk waiting for the GPU: it does so without an end, and without a rest */
int gpu_has_room(void)
{
	return block_free((block + 1) % STREAM_BLOCKS) && block_free((block + 2) % STREAM_BLOCKS) && free_dwords() > RING_DWORDS / 8;
}
