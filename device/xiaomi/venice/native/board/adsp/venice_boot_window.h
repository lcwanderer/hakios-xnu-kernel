// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef VENICE_BOOT_WINDOW_H
#define VENICE_BOOT_WINDOW_H
/* Boot arbitration only. No MMIO, waits, callbacks, or cross-driver locks here.
 * A registered HFI MFB may be several seconds ahead of its first real frame.
 * OFFER is a hint. No frame, pointer, DMA, or cookie is retained here. */
enum venice_boot_op {
	VBOOT_READ, VBOOT_REGISTER, VBOOT_PRESENT, VBOOT_PRESENT_DONE, VBOOT_UNREGISTER,
	VBOOT_GLINK, VBOOT_GLINK_EXPIRE, VBOOT_GLINK_DONE, VBOOT_STOP, VBOOT_PRESENT_EXPIRE,
	VBOOT_RX_PHASE, VBOOT_RX_DCP5, VBOOT_RX_DCP6, VBOOT_GLINK_EXPECT
};
enum {
	VBOOT_OFFERED = 1u, VBOOT_DISPLAY = 2u, VBOOT_AUDIO = 4u,
	VBOOT_CLOSED = 8u, VBOOT_STOPPED = 16u, VBOOT_DISP_DONE = 32u
};
uint32_t venice_hfi_adsp_rx_handoff(enum venice_boot_op op);

#ifdef VENICE_BOOT_WINDOW_PROVIDER
static uint32_t vboot_phase;
static uint32_t vboot_rx_phase, vboot_dcp5, vboot_dcp6;

/* Only count reads the existing LPASS loop has ALREADY performed. The same
 * head may be sampled more than once. Never acknowledge a foreign word. */
static inline void
vboot_observe_rx(uint32_t word)
{
	if (word == 0x000d0005u) (void)__atomic_add_fetch(&vboot_dcp5, 1u, __ATOMIC_RELEASE);
	if (word == 0x000d0006u) (void)__atomic_add_fetch(&vboot_dcp6, 1u, __ATOMIC_RELEASE);
}

/* Return the PREVIOUS state. The CAS is the linearization point on the two
 * acquisition paths, including the initial check before SMMU setup. */
uint32_t
venice_hfi_adsp_rx_handoff(enum venice_boot_op op)
{
	uint32_t old = __atomic_load_n(&vboot_phase, __ATOMIC_ACQUIRE);
	for (;;) {
		uint32_t next;
		switch (op) {
		case VBOOT_RX_PHASE: return __atomic_load_n(&vboot_rx_phase, __ATOMIC_ACQUIRE);
		case VBOOT_RX_DCP5: return __atomic_load_n(&vboot_dcp5, __ATOMIC_ACQUIRE);
		case VBOOT_RX_DCP6: return __atomic_load_n(&vboot_dcp6, __ATOMIC_ACQUIRE);
		case VBOOT_REGISTER:
			next = (old & ~VBOOT_CLOSED) | VBOOT_OFFERED;
			break;
		case VBOOT_PRESENT:
		case VBOOT_PRESENT_EXPIRE:
			/* Expiry ends a wait; it never transfers a live lease. */
			if (old & (VBOOT_CLOSED | VBOOT_DISPLAY | VBOOT_AUDIO | VBOOT_STOPPED)) return old;
			next = (old & ~VBOOT_OFFERED) | VBOOT_DISPLAY;
			break;
		case VBOOT_PRESENT_DONE:
			next = (old & ~(VBOOT_OFFERED | VBOOT_DISPLAY)) | VBOOT_DISP_DONE;
			break;
		case VBOOT_UNREGISTER:
			next = (old & ~VBOOT_OFFERED) | VBOOT_CLOSED;
			break;
		case VBOOT_GLINK:
			if (old & (VBOOT_OFFERED | VBOOT_DISPLAY | VBOOT_STOPPED | VBOOT_AUDIO)) return old;
			next = old | VBOOT_AUDIO;
			break;
		case VBOOT_GLINK_EXPECT:
			if (old & (VBOOT_STOPPED | VBOOT_DISPLAY | VBOOT_AUDIO)) return old;
			if (!(old & (VBOOT_DISP_DONE | VBOOT_CLOSED))) return old;
			next = old | VBOOT_AUDIO;
			break;
		case VBOOT_GLINK_EXPIRE:
			if (old & (VBOOT_STOPPED | VBOOT_DISPLAY | VBOOT_AUDIO)) return old;
			next = (old & ~VBOOT_OFFERED) | VBOOT_AUDIO;
			break;
		case VBOOT_GLINK_DONE:
			next = old & ~VBOOT_AUDIO;
			break;
		case VBOOT_STOP:
			next = old | VBOOT_STOPPED;
			break;
		default:
			return old;
		}
		if (__atomic_compare_exchange_n(&vboot_phase, &old, next, false,
		    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return old;
	}
}
#endif
#endif
