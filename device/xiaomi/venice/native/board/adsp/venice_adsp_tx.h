/* SPDX-License-Identifier: APSL-2.0 */
/*
 * SM8950 ("venice") AudioReach TX capture graph + /dev/hakios-mic (48 kHz S16_LE mono).
 *
 * Strictly opt-in via boot-arg adsp_tx=1 (default 0: zero allocations, zero devfs
 * node, zero SMMU entries, zero GPR traffic, 100% identical RX write trace to adsp-v71).
 *
 * Stock SM8950 firmware (adsp.b44 / adsp.b29 / adsp.b53) verified module/event IDs:
 *   - RD_SH_MEM_EP    = 0x07001001u (adsp.b44)
 *   - PCM_CONVERTER   = 0x07001003u (adsp.b44)
 *   - MFC             = 0x07001015u (adsp.b44)
 *   - CODEC_DMA_TX    = 0x07001024u (adsp.b44)
 *   - QAIF_TX         = 0x0700117du (adsp.b44)
 *   - EVT_RD_DONE_V2  = 0x05001005u (adsp.b29, adsp.b53)
 *   - DATA_CMD_RD_V2  = 0x0400100bu (DATA_WR_V2 + 1)
 *
 * Note: Exact ODM ACDB TX subgraph/instance IDs (from odm:/etc/audio/sku_pebble/)
 * are parameterizable via boot-args (adsp_tx_sg, adsp_tx_be_sg, adsp_tx_ep_iid,
 * adsp_tx_be_mod, adsp_tx_be_iid) so verified IDs can be supplied without rebuild.
 *
 * Privacy & real-time guarantees:
 *   - Zero raw PCM sample logging.
 *   - Lock-free SPSC 48 kHz mono S16_LE ring (16,384 frames = 341.33 ms).
 *   - Non-blocking read() (returns EAGAIN when empty, never stalls CoreAudio RT).
 *   - Zero collision with mic.o (row 880), which is skipped on SM8950 (no WCD938X).
 */
#ifndef VENICE_ADSP_TX_H
#define VENICE_ADSP_TX_H

#define VENICE_AR_MOD_RD_SHMEM_EP          0x07001001u
#define VENICE_AR_MOD_CODEC_DMA_TX         0x07001024u
#define VENICE_AR_MOD_QAIF_TX              0x0700117du
#define VENICE_DATA_CMD_RD_SHMEM_EP_V2     0x0400100bu
#define VENICE_DATA_EVT_RD_SHMEM_DONE_V2   0x05001005u

#define VENICE_AR_SG_TX_DEF                0xb0000101u
#define VENICE_AR_SG_TX_BE_DEF             0xb0000102u
#define VENICE_AR_CONT_TX_DEF              0xe0000101u
#define VENICE_AR_CONT_TX_BE_DEF           0xe0000102u
#define VENICE_AR_IID_RD_SHMEM_EP_DEF      0x00005001u
#define VENICE_AR_IID_TX_PCM_CONV_DEF      0x00005004u
#define VENICE_AR_IID_TX_BE_DEF            0x00005a23u

#define VENICE_TX_RATE_HZ                  48000u
#define VENICE_TX_PERIOD_FRAMES            480u       /* 10.000 ms @ 48 kHz mono */
#define VENICE_TX_FRAME_BYTES              (VENICE_TX_PERIOD_FRAMES * 2u) /* 960 B */
#define VENICE_TX_SLOTS                    8u         /* 8 x 2 KiB = 16 KiB DMA buffer */
#define VENICE_TX_SLOT_STRIDE              2048u
#define VENICE_TX_BUF_BYTES                (VENICE_TX_SLOTS * VENICE_TX_SLOT_STRIDE) /* 16384 B */
#define VENICE_TX_RING_FRAMES              16384u     /* power of 2: 341.33 ms @ 48 kHz */
#define VENICE_TX_RING_MASK                (VENICE_TX_RING_FRAMES - 1u)
#define VENICE_TX_SMMU_IOVA                0x10020000ULL /* disjoint from RX 0x10000000..0x10013fff */

_Static_assert((VENICE_TX_RING_FRAMES & VENICE_TX_RING_MASK) == 0u,
    "TX capture ring size must be a power of 2");
_Static_assert(VENICE_TX_SLOT_STRIDE >= VENICE_TX_FRAME_BYTES,
    "TX DMA slot stride must hold one 10 ms mono period");

struct venice_adsp_tx_state {
	uint32_t enabled;          /* 1 iff boot-arg adsp_tx=1 */
	uint32_t devfs_ready;      /* 1 iff /dev/hakios-mic created */
	uint32_t active;           /* 1 while capture open/streaming */
	uint32_t sg_tx;
	uint32_t sg_be;
	uint32_t ep_iid;
	uint32_t conv_iid;
	uint32_t be_mod;
	uint32_t be_iid;
	uint32_t mem_handle;
	uint64_t dsp_addr;
	vm_offset_t buf_va;
	int16_t *ring;
	uint64_t head;             /* single producer: GPR RD_DONE */
	uint64_t tail;             /* single consumer: /dev/hakios-mic read() */
	uint64_t frames_in;
	uint64_t frames_out;
	uint64_t dropped;
	uint32_t rd_posted;
	uint32_t rd_done;
	uint32_t rd_err;
	uint32_t open_count;
	uint32_t reader_busy;      /* atomic single-consumer guard on read() */
	uint32_t rd_in_flight;     /* atomic GPR RD_DONE active reader guard for safe teardown */
	uint32_t live_enabled;     /* 1 iff boot-arg adsp_tx_live=1 (explicit q6apm TX graph gate) */
	uint32_t consumer_pid;
};

static struct venice_adsp_tx_state v_tx;

static inline uint32_t
venice_tx_ring_write(const int16_t *src, uint32_t frames)
{
	int16_t *ring = __atomic_load_n(&v_tx.ring, __ATOMIC_ACQUIRE);
	if (ring == NULL || src == NULL || frames == 0u) {
		return 0u;
	}
	uint64_t head = __atomic_load_n(&v_tx.head, __ATOMIC_RELAXED);
	uint64_t tail = __atomic_load_n(&v_tx.tail, __ATOMIC_ACQUIRE);
	uint64_t used = head - tail;
	if (used >= VENICE_TX_RING_FRAMES) {
		__atomic_fetch_add(&v_tx.dropped, frames, __ATOMIC_RELAXED);
		return 0u;
	}
	uint32_t space = (uint32_t)(VENICE_TX_RING_FRAMES - used);
	uint32_t take = frames < space ? frames : space;
	uint32_t drop = frames - take;
	uint32_t idx = (uint32_t)(head & VENICE_TX_RING_MASK);
	uint32_t first = VENICE_TX_RING_FRAMES - idx;
	if (first > take) {
		first = take;
	}
	memcpy(ring + idx, src, (size_t)first * sizeof(int16_t));
	if (take > first) {
		memcpy(ring, src + first, (size_t)(take - first) * sizeof(int16_t));
	}
	__atomic_store_n(&v_tx.head, head + take, __ATOMIC_RELEASE);
	__atomic_fetch_add(&v_tx.frames_in, take, __ATOMIC_RELAXED);
	if (drop > 0u) {
		__atomic_fetch_add(&v_tx.dropped, drop, __ATOMIC_RELAXED);
	}
	return take;
}

static inline uint32_t
venice_tx_ring_read(int16_t *dst, uint32_t max_frames)
{
	const int16_t *ring = __atomic_load_n(&v_tx.ring, __ATOMIC_ACQUIRE);
	uint32_t expected = 0u;
	if (ring == NULL || dst == NULL || max_frames == 0u) {
		return 0u;
	}
	if (!__atomic_compare_exchange_n(&v_tx.reader_busy, &expected, 1u, false,
	    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		return 0u;
	}
	uint64_t tail = __atomic_load_n(&v_tx.tail, __ATOMIC_RELAXED);
	uint64_t head = __atomic_load_n(&v_tx.head, __ATOMIC_ACQUIRE);
	uint64_t avail = head - tail;
	if (avail == 0u) {
		__atomic_store_n(&v_tx.reader_busy, 0u, __ATOMIC_RELEASE);
		return 0u;
	}
	if (avail > VENICE_TX_RING_FRAMES) {
		/* Resync safely without exposing stale capture memory. */
		__atomic_store_n(&v_tx.tail, head, __ATOMIC_RELEASE);
		__atomic_fetch_add(&v_tx.dropped, VENICE_TX_RING_FRAMES, __ATOMIC_RELAXED);
		__atomic_store_n(&v_tx.reader_busy, 0u, __ATOMIC_RELEASE);
		return 0u;
	}
	uint32_t take = avail < (uint64_t)max_frames ? (uint32_t)avail : max_frames;
	uint32_t idx = (uint32_t)(tail & VENICE_TX_RING_MASK);
	uint32_t first = VENICE_TX_RING_FRAMES - idx;
	if (first > take) {
		first = take;
	}
	memcpy(dst, ring + idx, (size_t)first * sizeof(int16_t));
	if (take > first) {
		memcpy(dst + first, ring, (size_t)(take - first) * sizeof(int16_t));
	}
	__atomic_store_n(&v_tx.tail, tail + take, __ATOMIC_RELEASE);
	__atomic_fetch_add(&v_tx.frames_out, take, __ATOMIC_RELAXED);
	__atomic_store_n(&v_tx.reader_busy, 0u, __ATOMIC_RELEASE);
	return take;
}

static inline void
venice_tx_put_u32(uint8_t *dst, uint32_t *off, uint32_t val)
{
	memcpy(dst + *off, &val, 4u);
	*off += 4u;
}

static inline void
venice_tx_put_prop32(uint8_t *dst, uint32_t *off, uint32_t pid, uint32_t val)
{
	venice_tx_put_u32(dst, off, pid);
	venice_tx_put_u32(dst, off, 4u);
	venice_tx_put_u32(dst, off, val);
}

static inline void
venice_tx_put_prop64(uint8_t *dst, uint32_t *off, uint32_t pid, uint32_t w0, uint32_t w1)
{
	venice_tx_put_u32(dst, off, pid);
	venice_tx_put_u32(dst, off, 8u);
	venice_tx_put_u32(dst, off, w0);
	venice_tx_put_u32(dst, off, w1);
}

/*
 * Build AudioReach TX capture APM_CMD_GRAPH_OPEN payload (direction=TX=1):
 *   TX_BE (QAIF_TX / CODEC_DMA_TX) -> PCM_CONVERTER -> RD_SH_MEM_EP
 */
static inline uint32_t
venice_adsp_tx_build_open(uint8_t *buf, uint32_t cap)
{
	uint32_t off = 16u;
	uint32_t sz_off = 0u, pay_sz = 0u;
	if (cap < 768u) {
		return 0u;
	}
	bzero(buf, cap);

	/* 1. SUB_GRAPH_CONFIG (2 subgraphs: TX host capture + TX backend) */
	venice_tx_put_u32(buf, &off, VENICE_AR_MOD_APM);
	venice_tx_put_u32(buf, &off, VENICE_AR_PID_SUBGRAPH_CFG);
	sz_off = off;
	venice_tx_put_u32(buf, &off, 0u);
	venice_tx_put_u32(buf, &off, 0u);
	venice_tx_put_u32(buf, &off, 2u);
	/* SG TX host */
	venice_tx_put_u32(buf, &off, v_tx.sg_tx);
	venice_tx_put_u32(buf, &off, 5u);
	venice_tx_put_prop32(buf, &off, VENICE_AR_PID_SG_PERF_MODE, 1u);
	venice_tx_put_prop32(buf, &off, VENICE_AR_PID_SG_DIRECTION, 1u);   /* TX */
	venice_tx_put_prop32(buf, &off, VENICE_AR_PID_SG_SCENARIO_ID, 2u); /* AUDIO_RECORD */
	venice_tx_put_prop64(buf, &off, VENICE_AR_PID_SG_HEAP_ID, 0x100000u, 0x10u);
	venice_tx_put_prop32(buf, &off, VENICE_AR_PID_SG_VOTABLE, 0x10u);
	/* SG TX backend */
	venice_tx_put_u32(buf, &off, v_tx.sg_be);
	venice_tx_put_u32(buf, &off, 5u);
	venice_tx_put_prop32(buf, &off, VENICE_AR_PID_SG_PERF_MODE, 2u);
	venice_tx_put_prop32(buf, &off, VENICE_AR_PID_SG_DIRECTION, 1u);   /* TX */
	venice_tx_put_prop32(buf, &off, VENICE_AR_PID_SG_SCENARIO_ID, 0xffffffffu);
	venice_tx_put_prop64(buf, &off, VENICE_AR_PID_SG_HEAP_ID, 0x100000u, 0x10u);
	venice_tx_put_prop32(buf, &off, VENICE_AR_PID_SG_VOTABLE, 0x10u);
	if ((off & 7u) != 0u) venice_tx_put_u32(buf, &off, 0u);
	pay_sz = off - (sz_off + 8u);
	memcpy(buf + sz_off, &pay_sz, 4u);

	/* 2. CONTAINER_CONFIG (2 containers) */
	venice_tx_put_u32(buf, &off, VENICE_AR_MOD_APM);
	venice_tx_put_u32(buf, &off, VENICE_AR_PID_CONTAINER_CFG);
	sz_off = off;
	venice_tx_put_u32(buf, &off, 0u);
	venice_tx_put_u32(buf, &off, 0u);
	venice_tx_put_u32(buf, &off, 2u);
	venice_tx_put_u32(buf, &off, VENICE_AR_CONT_TX_DEF);
	venice_tx_put_u32(buf, &off, 8u);
	venice_tx_put_prop64(buf, &off, VENICE_AR_PID_CONT_CAP_ID, 1u, 0x0b001001u);
	venice_tx_put_prop32(buf, &off, VENICE_AR_PID_CONT_GRAPH_POS, 1u);
	venice_tx_put_prop32(buf, &off, VENICE_AR_PID_CONT_STACK_SZ, 0x1000u);
	venice_tx_put_prop32(buf, &off, VENICE_AR_PID_CONT_PROC_DOM, 2u);
	venice_tx_put_prop32(buf, &off, VENICE_AR_PID_CONT_POS, 0xffffffffu);
	venice_tx_put_prop32(buf, &off, VENICE_AR_PID_CONT_HEAP, 1u);
	venice_tx_put_prop32(buf, &off, VENICE_AR_PID_CONT_FRAME_INFO, 1u);
	venice_tx_put_prop64(buf, &off, VENICE_AR_PID_CONT_THREAD_INFO, 0u, 0u);
	venice_tx_put_u32(buf, &off, VENICE_AR_CONT_TX_BE_DEF);
	venice_tx_put_u32(buf, &off, 8u);
	venice_tx_put_prop64(buf, &off, VENICE_AR_PID_CONT_CAP_ID, 1u, 0x0b001001u);
	venice_tx_put_prop32(buf, &off, VENICE_AR_PID_CONT_GRAPH_POS, 4u);
	venice_tx_put_prop32(buf, &off, VENICE_AR_PID_CONT_STACK_SZ, 0x1800u);
	venice_tx_put_prop32(buf, &off, VENICE_AR_PID_CONT_PROC_DOM, 2u);
	venice_tx_put_prop32(buf, &off, VENICE_AR_PID_CONT_POS, 0xffffffffu);
	venice_tx_put_prop32(buf, &off, VENICE_AR_PID_CONT_HEAP, 1u);
	venice_tx_put_prop32(buf, &off, VENICE_AR_PID_CONT_FRAME_INFO, 1u);
	venice_tx_put_prop64(buf, &off, VENICE_AR_PID_CONT_THREAD_INFO, 0u, 0u);
	if ((off & 7u) != 0u) venice_tx_put_u32(buf, &off, 0u);
	pay_sz = off - (sz_off + 8u);
	memcpy(buf + sz_off, &pay_sz, 4u);

	/* 3. MODULE_LIST_CONFIG (PCM_CONV + RD_SH_MEM_EP in host, BE_TX in backend) */
	venice_tx_put_u32(buf, &off, VENICE_AR_MOD_APM);
	venice_tx_put_u32(buf, &off, VENICE_AR_PID_MODULE_LIST_CFG);
	sz_off = off;
	venice_tx_put_u32(buf, &off, 0u);
	venice_tx_put_u32(buf, &off, 0u);
	venice_tx_put_u32(buf, &off, 2u);
	venice_tx_put_u32(buf, &off, v_tx.sg_tx);
	venice_tx_put_u32(buf, &off, VENICE_AR_CONT_TX_DEF);
	venice_tx_put_u32(buf, &off, 2u);
	venice_tx_put_u32(buf, &off, VENICE_AR_MOD_PCM_CONVERTER);
	venice_tx_put_u32(buf, &off, v_tx.conv_iid);
	venice_tx_put_u32(buf, &off, VENICE_AR_MOD_RD_SHMEM_EP);
	venice_tx_put_u32(buf, &off, v_tx.ep_iid);
	venice_tx_put_u32(buf, &off, v_tx.sg_be);
	venice_tx_put_u32(buf, &off, VENICE_AR_CONT_TX_BE_DEF);
	venice_tx_put_u32(buf, &off, 1u);
	venice_tx_put_u32(buf, &off, v_tx.be_mod);
	venice_tx_put_u32(buf, &off, v_tx.be_iid);
	if ((off & 7u) != 0u) venice_tx_put_u32(buf, &off, 0u);
	pay_sz = off - (sz_off + 8u);
	memcpy(buf + sz_off, &pay_sz, 4u);

	/* 4. MOD_PROP (ports: BE_TX out=1/in=0, PCM_CONV in=1/out=1, RD_EP in=1/out=0) */
	venice_tx_put_u32(buf, &off, VENICE_AR_MOD_APM);
	venice_tx_put_u32(buf, &off, VENICE_AR_PID_MOD_PROP);
	sz_off = off;
	venice_tx_put_u32(buf, &off, 0u);
	venice_tx_put_u32(buf, &off, 0u);
	venice_tx_put_u32(buf, &off, 3u);
	venice_tx_put_u32(buf, &off, v_tx.be_iid);
	venice_tx_put_u32(buf, &off, 1u);
	venice_tx_put_prop64(buf, &off, VENICE_AR_PID_MOD_PORT_INFO, 0u, 1u);
	venice_tx_put_u32(buf, &off, v_tx.conv_iid);
	venice_tx_put_u32(buf, &off, 1u);
	venice_tx_put_prop64(buf, &off, VENICE_AR_PID_MOD_PORT_INFO, 1u, 1u);
	venice_tx_put_u32(buf, &off, v_tx.ep_iid);
	venice_tx_put_u32(buf, &off, 1u);
	venice_tx_put_prop64(buf, &off, VENICE_AR_PID_MOD_PORT_INFO, 1u, 0u);
	if ((off & 7u) != 0u) venice_tx_put_u32(buf, &off, 0u);
	pay_sz = off - (sz_off + 8u);
	memcpy(buf + sz_off, &pay_sz, 4u);

	/* 5. MOD_DATA_LINK: BE_TX(1) -> PCM_CONV(2), PCM_CONV(1) -> RD_SH_MEM_EP(2) */
	venice_tx_put_u32(buf, &off, VENICE_AR_MOD_APM);
	venice_tx_put_u32(buf, &off, VENICE_AR_PID_MOD_DATA_LINK);
	sz_off = off;
	venice_tx_put_u32(buf, &off, 0u);
	venice_tx_put_u32(buf, &off, 0u);
	venice_tx_put_u32(buf, &off, 2u);
	venice_tx_put_u32(buf, &off, v_tx.be_iid);
	venice_tx_put_u32(buf, &off, 1u);
	venice_tx_put_u32(buf, &off, v_tx.conv_iid);
	venice_tx_put_u32(buf, &off, 2u);
	venice_tx_put_u32(buf, &off, v_tx.conv_iid);
	venice_tx_put_u32(buf, &off, 1u);
	venice_tx_put_u32(buf, &off, v_tx.ep_iid);
	venice_tx_put_u32(buf, &off, 2u);
	if ((off & 7u) != 0u) venice_tx_put_u32(buf, &off, 0u);
	pay_sz = off - (sz_off + 8u);
	memcpy(buf + sz_off, &pay_sz, 4u);

	pay_sz = off - 16u;
	memcpy(buf + 12u, &pay_sz, 4u);
	return off;
}

/*
 * Build TX capture APM_CMD_SET_CFG payload:
 *   - PCM_CONVERTER (48 kHz, 16-bit LE mono PCM_CHANNEL_C=3)
 *   - BE TX HW_INTF_CFG (48 kHz, 1 ch 16-bit fixed-point)
 */
static inline uint32_t
venice_adsp_tx_build_cfg(uint8_t *buf, uint32_t cap)
{
	uint32_t off = 16u;
	uint32_t pay_sz = 0u;
	static const uint8_t mono_fmt[32] = {
		0x01u, 0x00u, 0x00u, 0x00u, /* FIXED_POINT */
		0x00u, 0x10u, 0x00u, 0x09u, /* MEDIA_FMT_ID_PCM */
		0x11u, 0x00u, 0x00u, 0x00u, /* payload_size = 17 */
		0x10u, 0x00u,               /* bit_width = 16 */
		0x01u, 0x00u,               /* LSB aligned */
		0x10u, 0x00u,               /* bits_per_sample = 16 */
		0x0fu, 0x00u,               /* q_factor = 15 */
		0x01u, 0x00u,               /* little-endian */
		0x03u, 0x00u, 0x00u, 0x00u, /* interleaved = 3 */
		0x01u, 0x00u,               /* num_channels = 1 */
		0x03u, 0x00u, 0x00u, 0x00u, /* PCM_CHANNEL_C */
	};
	if (cap < 160u) {
		return 0u;
	}
	bzero(buf, cap);
	venice_tx_put_u32(buf, &off, v_tx.conv_iid);
	venice_tx_put_u32(buf, &off, VENICE_AR_PID_PCM_CONV_CFG);
	venice_tx_put_u32(buf, &off, 4u);
	venice_tx_put_u32(buf, &off, 0u);
	venice_tx_put_u32(buf, &off, 0u);
	venice_tx_put_u32(buf, &off, 0u);

	venice_tx_put_u32(buf, &off, v_tx.conv_iid);
	venice_tx_put_u32(buf, &off, VENICE_AR_PID_PCM_OUT_FMT);
	venice_tx_put_u32(buf, &off, 29u);
	venice_tx_put_u32(buf, &off, 0u);
	memcpy(buf + off, mono_fmt, sizeof(mono_fmt));
	off += (uint32_t)sizeof(mono_fmt);

	venice_tx_put_u32(buf, &off, v_tx.be_iid);
	venice_tx_put_u32(buf, &off, VENICE_AR_PID_HW_INTF_CFG);
	venice_tx_put_u32(buf, &off, 12u);
	venice_tx_put_u32(buf, &off, 0u);
	venice_tx_put_u32(buf, &off, VENICE_TX_RATE_HZ);
	venice_tx_put_u32(buf, &off, (1u << 16) | 16u);
	venice_tx_put_u32(buf, &off, 1u);
	venice_tx_put_u32(buf, &off, 0u);

	pay_sz = off - 16u;
	memcpy(buf + 12u, &pay_sz, 4u);
	return off;
}

/*
 * Handle DATA_EVENT_RD_SH_MEM_EP_DATA_BUFFER_DONE_V2 (0x05001005) from GPR link thread.
 * Payload layout matches libar-gsl.so:
 *   +0x00 buf_addr_lsw, +0x04 buf_addr_msw, +0x08 mem_map_handle,
 *   +0x0c status (0=AR_EOK), +0x10 offset, +0x14 size_bytes
 */
static inline void
venice_adsp_tx_on_rd_done(const uint8_t *pay, uint32_t pay_len)
{
	if (!__atomic_load_n(&v_tx.active, __ATOMIC_ACQUIRE) || pay == NULL || pay_len < 16u) {
		return;
	}
	__atomic_add_fetch(&v_tx.rd_in_flight, 1u, __ATOMIC_ACQ_REL);
	if (!__atomic_load_n(&v_tx.active, __ATOMIC_ACQUIRE)) {
		__atomic_sub_fetch(&v_tx.rd_in_flight, 1u, __ATOMIC_ACQ_REL);
		return;
	}
	uint32_t lsw = 0u, msw = 0u, hdl = 0u, st = 0u, pay_off = 0u, data_bytes = VENICE_TX_FRAME_BYTES;
	memcpy(&lsw, pay + 0u, 4u);
	memcpy(&msw, pay + 4u, 4u);
	memcpy(&hdl, pay + 8u, 4u);
	memcpy(&st, pay + 12u, 4u);
	if (pay_len >= 20u) {
		memcpy(&pay_off, pay + 16u, 4u);
	}
	if (pay_len >= 24u) {
		memcpy(&data_bytes, pay + 20u, 4u);
	}
	if (st != 0u) {
		__atomic_store_n(&v_tx.rd_err, st, __ATOMIC_RELEASE);
		__atomic_add_fetch(&v_tx.rd_done, 1u, __ATOMIC_RELEASE);
		__atomic_sub_fetch(&v_tx.rd_in_flight, 1u, __ATOMIC_ACQ_REL);
		return;
	}
	vm_offset_t buf_va = __atomic_load_n(&v_tx.buf_va, __ATOMIC_ACQUIRE);
	uint32_t mem_hdl = __atomic_load_n(&v_tx.mem_handle, __ATOMIC_ACQUIRE);
	uint64_t dsp_base = __atomic_load_n(&v_tx.dsp_addr, __ATOMIC_ACQUIRE);
	if (buf_va != 0 && mem_hdl != 0u && hdl == mem_hdl && (pay_off & 1u) == 0u && (data_bytes & 1u) == 0u &&
	    pay_off <= VENICE_TX_SLOT_STRIDE && data_bytes <= VENICE_TX_SLOT_STRIDE - pay_off) {
		uint64_t addr = ((uint64_t)msw << 32) | lsw;
		if (addr >= dsp_base && (addr - dsp_base) <= VENICE_TX_BUF_BYTES &&
		    (pay_off + data_bytes) <= VENICE_TX_BUF_BYTES - (uint32_t)(addr - dsp_base)) {
			uint32_t off = (uint32_t)(addr - dsp_base) + pay_off;
			uint32_t frames = data_bytes / 2u;
			if (frames > 0u) {
				const int16_t *pcm = (const int16_t *)(buf_va + off);
				(void)venice_tx_ring_write(pcm, frames);
			}
		}
	}
	__atomic_add_fetch(&v_tx.rd_done, 1u, __ATOMIC_RELEASE);
	__atomic_sub_fetch(&v_tx.rd_in_flight, 1u, __ATOMIC_ACQ_REL);
}

static inline int
venice_adsp_tx_is_active(void)
{
	return __atomic_load_n(&v_tx.active, __ATOMIC_ACQUIRE) != 0u ? 1 : 0;
}

static inline void
venice_adsp_tx_configure_from_bootargs(void)
{
	uint32_t tx_on = 0u;
	uint32_t tx_live = 0u;
	PE_parse_boot_argn("adsp_tx", &tx_on, sizeof(tx_on));
	PE_parse_boot_argn("adsp_tx_live", &tx_live, sizeof(tx_live));
	v_tx.enabled = (tx_on != 0u) ? 1u : 0u;
	v_tx.live_enabled = (tx_on != 0u && tx_live != 0u) ? 1u : 0u;
	v_tx.sg_tx = VENICE_AR_SG_TX_DEF;
	v_tx.sg_be = VENICE_AR_SG_TX_BE_DEF;
	v_tx.ep_iid = VENICE_AR_IID_RD_SHMEM_EP_DEF;
	v_tx.conv_iid = VENICE_AR_IID_TX_PCM_CONV_DEF;
	v_tx.be_mod = VENICE_AR_MOD_QAIF_TX;
	v_tx.be_iid = VENICE_AR_IID_TX_BE_DEF;
	PE_parse_boot_argn("adsp_tx_sg", &v_tx.sg_tx, sizeof(v_tx.sg_tx));
	PE_parse_boot_argn("adsp_tx_be_sg", &v_tx.sg_be, sizeof(v_tx.sg_be));
	PE_parse_boot_argn("adsp_tx_ep_iid", &v_tx.ep_iid, sizeof(v_tx.ep_iid));
	PE_parse_boot_argn("adsp_tx_be_mod", &v_tx.be_mod, sizeof(v_tx.be_mod));
	PE_parse_boot_argn("adsp_tx_be_iid", &v_tx.be_iid, sizeof(v_tx.be_iid));
}

#ifndef HAKIOS_MMIO_TEST
static int
venice_tx_cdev_open(__unused dev_t dev, __unused int flags, __unused int devtype, struct proc *p)
{
	if (!__atomic_load_n(&v_tx.enabled, __ATOMIC_ACQUIRE) ||
	    __atomic_load_n(&v_tx.ring, __ATOMIC_ACQUIRE) == NULL) {
		return ENODEV;
	}
	uint32_t pid = (p != NULL) ? (uint32_t)proc_pid(p) : 0u;
	uint32_t exp_pid = 0u;
	if (pid != 0u && !__atomic_compare_exchange_n(&v_tx.consumer_pid, &exp_pid, pid, false,
	    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) && exp_pid != pid) {
		return EBUSY;
	}
	uint32_t prev = __atomic_fetch_add(&v_tx.open_count, 1u, __ATOMIC_ACQ_REL);
	if (prev == 0u) {
		__atomic_store_n(&v_tx.tail, __atomic_load_n(&v_tx.head, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
		__atomic_store_n(&v_tx.active, 1u, __ATOMIC_RELEASE);
	}
	return 0;
}

static int
venice_tx_cdev_close(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	uint32_t cur = __atomic_load_n(&v_tx.open_count, __ATOMIC_ACQUIRE);
	while (cur > 0u) {
		if (__atomic_compare_exchange_n(&v_tx.open_count, &cur, cur - 1u, true,
		    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
			if (cur == 1u) {
				__atomic_store_n(&v_tx.active, 0u, __ATOMIC_RELEASE);
				__atomic_store_n(&v_tx.consumer_pid, 0u, __ATOMIC_RELEASE);
			}
			break;
		}
	}
	return 0;
}

static int
venice_tx_cdev_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	int16_t chunk[VENICE_TX_PERIOD_FRAMES];
	user_ssize_t resid = uio_resid(uio);
	if (resid < 2) {
		return 0;
	}
	uint32_t max_frames = (uint32_t)(resid / 2);
	if (max_frames > VENICE_TX_PERIOD_FRAMES) {
		max_frames = VENICE_TX_PERIOD_FRAMES;
	}
	uint32_t got = venice_tx_ring_read(chunk, max_frames);
	if (got == 0u) {
		return EAGAIN;
	}
	return uiomove((caddr_t)chunk, (int)(got * 2u), uio);
}

static const struct cdevsw venice_tx_cdevsw = {
	.d_open = venice_tx_cdev_open,
	.d_close = venice_tx_cdev_close,
	.d_read = venice_tx_cdev_read,
	.d_write = eno_rdwrt,
	.d_ioctl = eno_ioctl,
	.d_stop = eno_stop,
	.d_reset = eno_reset,
	.d_select = eno_select,
	.d_mmap = eno_mmap,
	.d_strategy = eno_strat,
	.d_type = 0,
};

static inline void
venice_adsp_tx_init_if_enabled(void)
{
	venice_adsp_tx_configure_from_bootargs();
	if (!v_tx.enabled || v_tx.devfs_ready) {
		return;
	}
	vm_offset_t ring_va = 0;
	if (kmem_alloc(kernel_map, &ring_va, VENICE_TX_RING_FRAMES * sizeof(int16_t),
	    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS || ring_va == 0) {
		tell("VENICE-ADSP-TX: ring alloc failed\n");
		return;
	}
	int major = cdevsw_add(-1, &venice_tx_cdevsw);
	if (major < 0 || devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-mic") == NULL) {
		kmem_free(kernel_map, ring_va, VENICE_TX_RING_FRAMES * sizeof(int16_t));
		tell("VENICE-ADSP-TX: /dev/hakios-mic create failed\n");
		return;
	}
	__atomic_store_n(&v_tx.ring, (int16_t *)ring_va, __ATOMIC_RELEASE);
	v_tx.devfs_ready = 1u;
	tell("VENICE-ADSP-TX: /dev/hakios-mic ready (major=%d rate=48000 sg=0x%x be=0x%x mod=0x%x)\n",
	    major, v_tx.sg_tx, v_tx.sg_be, v_tx.be_mod);
}

static inline void
venice_adsp_tx_quiesce(bool quiesce)
{
	__atomic_store_n(&v_tx.active, 0u, __ATOMIC_RELEASE);
	if (!quiesce) {
		int16_t *r = __atomic_exchange_n(&v_tx.ring, NULL, __ATOMIC_ACQ_REL);
		vm_offset_t bva = __atomic_exchange_n(&v_tx.buf_va, 0, __ATOMIC_ACQ_REL);
		__atomic_store_n(&v_tx.mem_handle, 0u, __ATOMIC_RELEASE);
		for (uint32_t ms = 0u; ms < 50u &&
		    (__atomic_load_n(&v_tx.reader_busy, __ATOMIC_ACQUIRE) != 0u ||
		     __atomic_load_n(&v_tx.rd_in_flight, __ATOMIC_ACQUIRE) != 0u); ms++) {
			sleep_ms(1);
		}
		if (__atomic_load_n(&v_tx.reader_busy, __ATOMIC_ACQUIRE) == 0u &&
		    __atomic_load_n(&v_tx.rd_in_flight, __ATOMIC_ACQUIRE) == 0u) {
			if (r != NULL) {
				kmem_free(kernel_map, (vm_offset_t)r, VENICE_TX_RING_FRAMES * sizeof(int16_t));
			}
			if (bva != 0) {
				kmem_free(kernel_map, bva, VENICE_TX_BUF_BYTES);
			}
		}
		v_tx.devfs_ready = 0u;
	}
}
#else
static inline void venice_adsp_tx_init_if_enabled(void) { venice_adsp_tx_configure_from_bootargs(); }
static inline void venice_adsp_tx_quiesce(bool quiesce) {
	(void)quiesce;
	__atomic_store_n(&v_tx.active, 0u, __ATOMIC_RELEASE);
}
#endif

#endif /* VENICE_ADSP_TX_H */
