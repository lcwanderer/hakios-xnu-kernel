/* SPDX-License-Identifier: APSL-2.0 */
struct loader_live {
	uint64_t magic;                 /* "XNULIVE!" */
	uint64_t heartbeat;             /* goes up every HV_WDT_PET_SECONDS while the kernel is alive */
	const char *log;                /* loader_log */
	const uint32_t *log_len;        /* how much of it is in use */
	const uint32_t *log_ring_at;    /* where the ring part is being written */
	const bool *log_wrapped;        /* the ring has gone round */
	uint64_t log_head, log_ring;    /* sizes of the two parts */
	const uint64_t *recording;      /* loader_recording: { physical address, length } of a screen recording */
	volatile uint64_t stop;         /* the loader's to write: the host has asked for the run to end */
	uint64_t magic2;                /* "XNULIVE2": what follows is there (a loader may meet an older kernel) */
	const uint64_t *sound;          /* loader_sound: the same for a recording of the sound */
	volatile uint64_t crumb;        /* the last loader_checkpoint(n) passed, for a watching loader */
	uint64_t magic3;                /* "XNULIVE3": what follows is there */
	/* the physical address of the frame the panel shows, when the display driver shows frames by address (flipping,
	 * iokit/Kernel/MiniIOMobileFramebuffer.cpp); 0: the firmware's framebuffer, as the loader knows it. "oem screenshot" */
	volatile uint64_t screen;
	uint64_t magic4;                /* "XNULIVE4": what follows is there */
	/* ...and the frame's own geometry when it is not of the panel's: width | height << 16 | bytes per row << 32 (a surface
	 * of the window server's, which the pipe stretches to the panel: scanout); 0: the panel's. SCREEN_SEQ is odd while the
	 * two change, so that the loader never takes one frame's address with another's geometry */
	volatile uint64_t screen_seq;
	volatile uint64_t screen_geometry;
};
extern struct loader_live loader_live;
_Static_assert(__builtin_offsetof(struct loader_live,stop)==72, "v15 stop ABI");
